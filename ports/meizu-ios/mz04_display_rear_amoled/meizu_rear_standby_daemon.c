/*
 * meizu_rear_standby_daemon.c
 *
 * iOS / POSIX userland StandBy, Dynamic Island & Rear-Camera Selfie Daemon
 * for the Meizu PRO 7 1.91" 240x536 Rear AMOLED (/dev/meizu-rear-fb).
 *
 * Features:
 *   - Zero-allocation ping-pong double-buffer (static 2 x 240x536 RGB565)
 *   - Live iOS StandBy big clock + date + battery % widget
 *   - Dynamic Island / notification pill updates
 *   - Rear-camera selfie viewfinder blit from NV12 frame (mirrored + countdown)
 *   - AMOLED burn-in pixel-shift orbit (+/-4 px X, +/-6 px Y) + APL limiter
 *   - Automatic idle dim (15s) and RM67162 sleep-in (45s) power management
 *   - Host-testable via `--dry-run --frames N [--dump-ppm out.ppm]`
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "mtk_meizu_display_logic.h"

/* Zero-allocation static ping-pong double buffers (2 x 257,280 B) */
static uint16_t g_rear_buffers[2][MEIZU_REAR_PIXELS];

/* Synthetic NV12 camera preview test buffer (160x120) for selfie mode fallback */
#define SELFIE_TEST_W 160U
#define SELFIE_TEST_H 120U
static uint8_t g_selfie_y[SELFIE_TEST_W * SELFIE_TEST_H];
static uint8_t g_selfie_uv[(SELFIE_TEST_W * SELFIE_TEST_H) / 2U];

static volatile sig_atomic_t g_stop = 0;

static void
on_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static void
generate_test_nv12_frame(uint32_t tick)
{
	uint32_t y;
	uint32_t x;
	for (y = 0U; y < SELFIE_TEST_H; y++) {
		for (x = 0U; x < SELFIE_TEST_W; x++) {
			uint32_t dx = (x > 80U) ? (x - 80U) : (80U - x);
			uint32_t dy = (y > 60U) ? (y - 60U) : (60U - y);
			uint32_t luma = ((dx * dx + dy * dy) < 900U) ? 210U : (40U + ((x + tick * 3U) & 0x5FU));
			g_selfie_y[y * SELFIE_TEST_W + x] = (uint8_t)(luma > 235U ? 235U : luma);
		}
	}
	for (y = 0U; y < SELFIE_TEST_H / 2U; y++) {
		for (x = 0U; x < SELFIE_TEST_W; x += 2U) {
			g_selfie_uv[y * SELFIE_TEST_W + x]      = (uint8_t)(110U + ((tick * 2U) & 0x1FU)); /* U */
			g_selfie_uv[y * SELFIE_TEST_W + x + 1U] = (uint8_t)(145U);                         /* V */
		}
	}
}

static int
dump_rgb565_ppm(const char *path, const uint16_t *fb)
{
	FILE *fp = fopen(path, "wb");
	uint32_t i;

	if (fp == NULL) {
		return -1;
	}
	fprintf(fp, "P6\n%u %u\n255\n", MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT);
	for (i = 0U; i < MEIZU_REAR_PIXELS; i++) {
		uint32_t bgra = mtk_rgb565_to_bgra8888(fb[i]);
		uint8_t rgb[3];
		rgb[0] = (uint8_t)((bgra >> 16) & 0xFFU);
		rgb[1] = (uint8_t)((bgra >> 8) & 0xFFU);
		rgb[2] = (uint8_t)(bgra & 0xFFU);
		if (fwrite(rgb, 1U, 3U, fp) != 3U) {
			fclose(fp);
			return -1;
		}
	}
	fclose(fp);
	return 0;
}

static void
format_date_str(const struct tm *tm_now, char out[20])
{
	static const char *const days[7]   = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
	static const char *const months[12] = {
		"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
		"JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
	};
	int d = (tm_now->tm_wday >= 0 && tm_now->tm_wday < 7) ? tm_now->tm_wday : 0;
	int m = (tm_now->tm_mon >= 0 && tm_now->tm_mon < 12) ? tm_now->tm_mon : 0;
	snprintf(out, 20U, "%s %s %02d", days[d], months[m], tm_now->tm_mday);
}

int
main(int argc, char **argv)
{
	const char *dev_path   = "/dev/meizu-rear-fb";
	const char *ppm_path   = NULL;
	bool        dry_run    = false;
	uint32_t    max_frames = 0U; /* 0 = run until SIGINT/SIGTERM */
	uint32_t    mode       = MEIZU_STANDBY_CLOCK;
	uint8_t     brightness = 140U;
	int         fd         = -1;
	int         arg;
	uint32_t    tick       = 0U;
	uint32_t    buf_idx    = 0U;
	uint32_t    idle_sec   = 0U;
	mtk_rear_burnin_pm_t pm;
	meizu_rear_power_t   prev_power = MEIZU_REAR_POWER_ON;

	for (arg = 1; arg < argc; arg++) {
		if (strcmp(argv[arg], "--dry-run") == 0) {
			dry_run = true;
		} else if (strcmp(argv[arg], "--frames") == 0 && arg + 1 < argc) {
			max_frames = (uint32_t)strtoul(argv[++arg], NULL, 10);
		} else if (strcmp(argv[arg], "--mode") == 0 && arg + 1 < argc) {
			mode = (uint32_t)strtoul(argv[++arg], NULL, 10);
		} else if (strcmp(argv[arg], "--brightness") == 0 && arg + 1 < argc) {
			brightness = (uint8_t)strtoul(argv[++arg], NULL, 10);
		} else if (strcmp(argv[arg], "--dump-ppm") == 0 && arg + 1 < argc) {
			ppm_path = argv[++arg];
		} else if (strcmp(argv[arg], "--dev") == 0 && arg + 1 < argc) {
			dev_path = argv[++arg];
		}
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	mtk_rear_burnin_pm_init(&pm, brightness);

	if (!dry_run) {
		meizu_rear_info_t info;
		uint32_t bl_val = pm.effective_bl;

		fd = open(dev_path, O_RDWR);
		if (fd < 0) {
			fprintf(stderr, "meizu_rear_standby: open(%s) failed: %s\n", dev_path, strerror(errno));
			return 1;
		}
		memset(&info, 0, sizeof(info));
		if (ioctl(fd, (unsigned long)MEIZU_REAR_IOC_INFO, &info) == 0) {
			fprintf(stderr,
			        "meizu_rear_standby: %ux%u @ %u dpi (DSI1=0x%llx hw_enabled=%u)\n",
			        info.width, info.height, info.dpi,
			        (unsigned long long)info.dsi1_base, info.hw_enabled);
		}
		(void)ioctl(fd, (unsigned long)MEIZU_REAR_IOC_SET_BRIGHTNESS, &bl_val);
	}

	while (!g_stop) {
		meizu_rear_standby_req_t req;
		mtk_rear_canvas_t        canvas;
		time_t                   now = time(NULL);
		struct tm                tm_now;
		uint32_t                 apl;
		meizu_rear_power_t       new_power;

		memset(&tm_now, 0, sizeof(tm_now));
		if (localtime_r(&now, &tm_now) == NULL) {
			tm_now.tm_hour = 12;
			tm_now.tm_min  = 34;
		}

		memset(&req, 0, sizeof(req));
		req.mode          = mode % 3U;
		req.hour          = (uint8_t)tm_now.tm_hour;
		req.minute        = (uint8_t)tm_now.tm_min;
		req.second        = (uint8_t)tm_now.tm_sec;
		req.battery_pct   = 87U;
		req.charging      = 1U;
		req.unread_count  = 2U;
		req.countdown_sec = (req.mode == MEIZU_STANDBY_SELFIE) ? (uint8_t)(3U - (tick % 3U)) : 0U;
		req.tick          = tick;
		format_date_str(&tm_now, req.date_str);
		snprintf(req.title, sizeof(req.title), "IMESSAGE");
		snprintf(req.body, sizeof(req.body), "PRO 7 IOS READY!");

		canvas.fb_rgb565 = g_rear_buffers[buf_idx];
		canvas.width     = MEIZU_REAR_WIDTH;
		canvas.height    = MEIZU_REAR_HEIGHT;

		if (req.mode == MEIZU_STANDBY_SELFIE) {
			generate_test_nv12_frame(tick);
			mtk_rear_render_standby(&canvas, &req,
			                        g_selfie_y, g_selfie_uv,
			                        SELFIE_TEST_W, SELFIE_TEST_H);
		} else {
			mtk_rear_render_standby(&canvas, &req, NULL, NULL, 0U, 0U);
		}

		apl       = mtk_rear_compute_apl(&canvas);
		new_power = mtk_rear_burnin_pm_step(&pm, idle_sec, apl);

		if (!dry_run && fd >= 0) {
			if (new_power != prev_power) {
				uint32_t pwr = (uint32_t)new_power;
				(void)ioctl(fd, (unsigned long)MEIZU_REAR_IOC_SET_POWER, &pwr);
				prev_power = new_power;
			}
			if (new_power != MEIZU_REAR_POWER_OFF) {
				ssize_t wr = write(fd, g_rear_buffers[buf_idx], MEIZU_REAR_RGB565_BYTES);
				if (wr != (ssize_t)MEIZU_REAR_RGB565_BYTES) {
					fprintf(stderr, "meizu_rear_standby: short write (%zd)\n", wr);
				}
			}
		} else if (ppm_path != NULL && tick == 0U) {
			(void)dump_rgb565_ppm(ppm_path, g_rear_buffers[buf_idx]);
		}

		buf_idx ^= 1U;
		tick++;
		idle_sec++;

		if (max_frames > 0U && tick >= max_frames) {
			break;
		}
		if (!dry_run) {
			struct timespec ts = { 1, 0 };
			nanosleep(&ts, NULL);
		}
	}

	if (fd >= 0) {
		close(fd);
	}
	if (dry_run) {
		printf("meizu_rear_standby: dry-run rendered %u frame(s) OK (final power=%u bl=%u)\n",
		       tick, (unsigned)pm.power_state, (unsigned)pm.effective_bl);
	}
	return 0;
}

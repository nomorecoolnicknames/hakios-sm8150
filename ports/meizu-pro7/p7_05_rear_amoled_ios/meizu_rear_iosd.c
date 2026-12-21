/*
 * meizu_rear_iosd.c
 *
 * Native iOS 16.5 LaunchDaemon (com.meizu.reard) for the Meizu PRO 7 Rear 1.91"
 * AMOLED (RM67162, 240x536 RGB565).
 *
 * Connects cleanly to:
 *   - /dev/meizu-rear-fb      (Wave-1 mz04 RGB565 framebuffer & DCS 0x51 power/bl)
 *   - /dev/meizu-rear-touch   (Wave-1 mz07 FocalTech 240x536 touch + 0xD3 double-tap)
 *   - /dev/meizu-sensors      (flip-to-wake accel + pocket proximity guard)
 *   - /var/run/meizu-rear.sock (non-blocking AF_UNIX SOCK_DGRAM IPC from SpringBoard/Camera)
 *   - /var/run/meizu-rear-selfie.shm (optional mmap NV12/RGB888 viewfinder frame ring)
 *
 * Graceful fallback: if any kernel device node is not yet enabled, logs once
 * and continues serving IPC / UI state cleanly without crashing or spinning.
 *
 * Boot-arg control (iOS/XNU):
 *   meizu_rear_iosd=0  -> clean exit(0) (launchd SuccessfulExit=false won't respawn)
 *
 * Host dry-run smoke:
 *   ./meizu_rear_iosd --dry-run --frames 50 --mode 0 [--dump-ppm out.ppm]
 *
 * Strict peripheral hygiene. ZERO secrets. ZERO runtime heap allocations.
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#else
#define _DARWIN_C_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <notify.h>
#include <sys/sysctl.h>
#endif

#include "meizu_rear_ui_logic.h"

/* Static 4 KiB-aligned ping-pong 240x536 RGB565 framebuffers (zero heap alloc) */
static uint16_t g_rear_fb[2][MEIZU_REAR_PIXELS] __attribute__((aligned(4096)));

/* Synthetic 160x120 NV12 frame used only in --dry-run selfie smoke mode */
#define DRYRUN_CAM_W 160U
#define DRYRUN_CAM_H 120U
static uint8_t g_dryrun_y[DRYRUN_CAM_W * DRYRUN_CAM_H];
static uint8_t g_dryrun_uv[(DRYRUN_CAM_W * DRYRUN_CAM_H) / 2U];

/* Optional mmap header for /var/run/meizu-rear-selfie.shm */
#define MEIZU_SELFIE_SHM_MAGIC 0x4D5A5346U /* "MZSF" */
typedef struct {
	uint32_t magic;
	uint32_t seq;
	uint32_t fmt;        /* MEIZU_SELFIE_FMT_NV12 or RGB888 */
	uint16_t width;
	uint16_t height;
	uint32_t stride0;
	uint32_t stride1;
	uint32_t plane0_off;
	uint32_t plane1_off;
	uint32_t total_size;
	uint32_t reserved;
} meizu_selfie_shm_hdr_t;

static volatile sig_atomic_t g_stop = 0;

static void
on_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static uint64_t
monotonic_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
		return 0ULL;
	}
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

#ifdef __APPLE__
static bool
bootarg_disabled(void)
{
	char args[4096];
	size_t len = sizeof(args) - 1U;
	const char *p;

	memset(args, 0, sizeof(args));
	if (sysctlbyname("kern.bootargs", args, &len, NULL, 0) != 0) {
		return false;
	}
	p = strstr(args, "meizu_rear_iosd=0");
	if (p != NULL && (p == args || p[-1] == ' ')) {
		return true;
	}
	return false;
}

static int
read_sysctl_int(const char *name, int fallback)
{
	int val = fallback;
	size_t sz = sizeof(val);
	if (sysctlbyname(name, &val, &sz, NULL, 0) != 0) {
		return fallback;
	}
	return val;
}
#endif

static void
sync_clock_and_sysctls(meizu_rear_ui_state_t *st, bool have_sb_status)
{
	static const char *const days[7]   = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
	static const char *const months[12] = {
		"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
		"JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
	};
	time_t now = time(NULL);
	struct tm tm_now;

	memset(&tm_now, 0, sizeof(tm_now));
	if (localtime_r(&now, &tm_now) != NULL) {
		int d = (tm_now.tm_wday >= 0 && tm_now.tm_wday < 7) ? tm_now.tm_wday : 0;
		int m = (tm_now.tm_mon >= 0 && tm_now.tm_mon < 12) ? tm_now.tm_mon : 0;
		st->hour   = (uint8_t)tm_now.tm_hour;
		st->minute = (uint8_t)tm_now.tm_min;
		st->second = (uint8_t)tm_now.tm_sec;
		snprintf(st->date_str, sizeof(st->date_str), "%s %s %02d",
		         days[d], months[m], tm_now.tm_mday);
	}

#ifdef __APPLE__
	if (!have_sb_status) {
		int soc  = read_sysctl_int("kern.hakios.battery_soc", -1);
		int chg  = read_sysctl_int("kern.hakios.battery_charging", -1);
		int bars = read_sysctl_int("kern.hakios.cellular_bars", -1);
		if (soc >= 0 && soc <= 100) st->status.battery_pct = (uint8_t)soc;
		if (chg >= 0)               st->status.charging    = (uint8_t)(chg != 0 ? 1 : 0);
		if (bars >= 0 && bars <= 4) st->status.cell_bars   = (uint8_t)bars;
	}
#else
	(void)have_sb_status;
#endif
}

static int
bind_ipc_socket(const char *sock_path)
{
	struct sockaddr_un addr;
	int fd;
	int flags;

	if (sock_path == NULL || sock_path[0] == '\0') {
		return -1;
	}
	fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	if (fd < 0) {
		return -1;
	}
	flags = fcntl(fd, F_GETFL, 0);
	if (flags >= 0) {
		(void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	}
	(void)unlink(sock_path);

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (strlen(sock_path) >= sizeof(addr.sun_path)) {
		close(fd);
		return -1;
	}
	memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1U);

	if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
		fprintf(stderr, "meizu_rear_iosd: bind(%s) failed: %s\n", sock_path, strerror(errno));
		close(fd);
		return -1;
	}
	(void)chmod(sock_path, 0666);
	return fd;
}

static void
dispatch_outbound_action(int ipc_fd,
                         const char *action_sock_path,
                         meizu_rear_action_t action,
                         uint32_t arg0,
                         uint32_t *seq_io)
{
	const char *darwin_name = NULL;

	switch (action) {
	case MEIZU_ACTION_CALL_ANSWER:      darwin_name = MEIZU_NOTIFY_CALL_ANSWER;    break;
	case MEIZU_ACTION_CALL_DECLINE:     darwin_name = MEIZU_NOTIFY_CALL_DECLINE;   break;
	case MEIZU_ACTION_DISMISS_NOTIF:    darwin_name = MEIZU_NOTIFY_NOTIF_DISMISS;  break;
	case MEIZU_ACTION_SELFIE_SHUTTER:   darwin_name = MEIZU_NOTIFY_CAMERA_SHUTTER; break;
	case MEIZU_ACTION_MEDIA_PREV:       darwin_name = MEIZU_NOTIFY_MEDIA_PREV;     break;
	case MEIZU_ACTION_MEDIA_PLAY_PAUSE: darwin_name = MEIZU_NOTIFY_MEDIA_TOGGLE;   break;
	case MEIZU_ACTION_MEDIA_NEXT:       darwin_name = MEIZU_NOTIFY_MEDIA_NEXT;     break;
	case MEIZU_ACTION_NONE:
	case MEIZU_ACTION_WAKE:
	case MEIZU_ACTION_MODE_CYCLED:
	default:
		return;
	}

#ifdef __APPLE__
	if (darwin_name != NULL) {
		(void)notify_post(darwin_name);
	}
#else
	(void)darwin_name;
#endif

	/* Also emit non-blocking datagram to action listener socket if present */
	if (ipc_fd >= 0 && action_sock_path != NULL && action_sock_path[0] != '\0') {
		struct sockaddr_un dst;
		meizu_rear_ipc_msg_t msg;

		memset(&dst, 0, sizeof(dst));
		dst.sun_family = AF_UNIX;
		if (strlen(action_sock_path) < sizeof(dst.sun_path)) {
			memcpy(dst.sun_path, action_sock_path, strlen(action_sock_path) + 1U);
			meizu_ui_memzero(&msg, sizeof(msg));
			msg.magic               = MEIZU_REAR_IPC_MAGIC;
			msg.version             = MEIZU_REAR_IPC_VERSION;
			msg.msg_type            = (uint16_t)MEIZU_IPC_ACTION_OUT;
			msg.seq                 = (*seq_io)++;
			msg.payload_len         = (uint32_t)sizeof(meizu_ipc_action_out_t);
			msg.u.action_out.action = (uint32_t)action;
			msg.u.action_out.arg0   = arg0;
			(void)sendto(ipc_fd, &msg,
			             meizu_rear_ipc_header_size() + sizeof(meizu_ipc_action_out_t),
			             MSG_DONTWAIT,
			             (const struct sockaddr *)&dst, sizeof(dst));
		}
	}
}

static void
generate_dryrun_nv12(uint32_t tick)
{
	uint32_t y, x;
	for (y = 0U; y < DRYRUN_CAM_H; y++) {
		for (x = 0U; x < DRYRUN_CAM_W; x++) {
			uint32_t dx = (x > 80U) ? (x - 80U) : (80U - x);
			uint32_t dy = (y > 60U) ? (y - 60U) : (60U - y);
			uint32_t luma = ((dx * dx + dy * dy) < 900U) ? 210U : (44U + ((x + tick * 4U) & 0x5FU));
			g_dryrun_y[y * DRYRUN_CAM_W + x] = (uint8_t)(luma > 235U ? 235U : luma);
		}
	}
	for (y = 0U; y < DRYRUN_CAM_H / 2U; y++) {
		for (x = 0U; x < DRYRUN_CAM_W; x += 2U) {
			g_dryrun_uv[y * DRYRUN_CAM_W + x]      = (uint8_t)(112U + ((tick * 3U) & 0x1FU));
			g_dryrun_uv[y * DRYRUN_CAM_W + x + 1U] = 144U;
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
		uint8_t rgb[3];
		meizu_ui_rgb565_unpack(fb[i], &rgb[0], &rgb[1], &rgb[2]);
		if (fwrite(rgb, 1U, 3U, fp) != 3U) {
			fclose(fp);
			return -1;
		}
	}
	fclose(fp);
	return 0;
}

static bool
try_map_selfie_shm(const char *path,
                   const void **map_ptr_io,
                   size_t *map_len_io,
                   meizu_rear_selfie_frame_t *out_frame)
{
	struct stat st;
	int fd;
	const meizu_selfie_shm_hdr_t *hdr;

	if (*map_ptr_io == NULL) {
		fd = open(path, O_RDONLY);
		if (fd < 0) {
			return false;
		}
		if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(meizu_selfie_shm_hdr_t)) {
			close(fd);
			return false;
		}
		*map_ptr_io = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
		close(fd);
		if (*map_ptr_io == MAP_FAILED) {
			*map_ptr_io = NULL;
			return false;
		}
		*map_len_io = (size_t)st.st_size;
	}

	hdr = (const meizu_selfie_shm_hdr_t *)(*map_ptr_io);
	if (hdr->magic != MEIZU_SELFIE_SHM_MAGIC || hdr->width < 2U || hdr->height < 2U) {
		return false;
	}
	if (hdr->plane0_off >= *map_len_io || hdr->total_size > *map_len_io) {
		return false;
	}
	out_frame->fmt     = (meizu_rear_selfie_fmt_t)hdr->fmt;
	out_frame->width   = hdr->width;
	out_frame->height  = hdr->height;
	out_frame->stride0 = hdr->stride0;
	out_frame->stride1 = hdr->stride1;
	out_frame->plane0  = ((const uint8_t *)(*map_ptr_io)) + hdr->plane0_off;
	out_frame->plane1  = (hdr->fmt == MEIZU_SELFIE_FMT_NV12 && hdr->plane1_off < *map_len_io)
	                   ? (((const uint8_t *)(*map_ptr_io)) + hdr->plane1_off)
	                   : NULL;
	return true;
}

int
main(int argc, char **argv)
{
	const char *fb_path     = "/dev/meizu-rear-fb";
	const char *touch_path  = "/dev/meizu-rear-touch";
	const char *sensor_path = "/dev/meizu-sensors";
	const char *sock_path   = MEIZU_REAR_SOCK_PATH;
	const char *act_path    = MEIZU_REAR_ACTION_SOCK_PATH;
	const char *shm_path    = MEIZU_REAR_SELFIE_SHM_PATH;
	const char *ppm_path    = NULL;
	bool        dry_run     = false;
	uint32_t    max_frames  = 0U;
	uint32_t    init_mode   = (uint32_t)MEIZU_UI_MODE_STANDBY;
	uint8_t     brightness  = 148U;

	int fb_fd     = -1;
	int touch_fd  = -1;
	int sensor_fd = -1;
	int ipc_fd    = -1;

	const void *selfie_shm_map = NULL;
	size_t      selfie_shm_len = 0U;

	meizu_rear_ui_state_t    ui;
	meizu_rear_pm_t          pm;
	meizu_rear_gesture_fsm_t gest_fsm;
	meizu_rear_flip_det_t    flip_det;
	meizu_rear_power_t       prev_power = MEIZU_REAR_POWER_ON;
	uint8_t                  prev_bl    = 0U;
	uint32_t                 buf_idx    = 0U;
	uint32_t                 frames     = 0U;
	uint32_t                 action_seq = 1U;
	uint64_t                 last_wake_ms;
	bool                     have_sb_status = false;
	int                      i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dry-run") == 0) {
			dry_run = true;
		} else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
			max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
			init_mode = (uint32_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--brightness") == 0 && i + 1 < argc) {
			brightness = (uint8_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--sock") == 0 && i + 1 < argc) {
			sock_path = argv[++i];
		} else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
			ppm_path = argv[++i];
		} else if (strcmp(argv[i], "--fb") == 0 && i + 1 < argc) {
			fb_path = argv[++i];
		} else if (strcmp(argv[i], "--touch") == 0 && i + 1 < argc) {
			touch_path = argv[++i];
		} else if (strcmp(argv[i], "--sensors") == 0 && i + 1 < argc) {
			sensor_path = argv[++i];
		}
	}

#ifdef __APPLE__
	if (!dry_run && bootarg_disabled()) {
		fprintf(stderr, "meizu_rear_iosd: disabled via meizu_rear_iosd=0; exiting cleanly\n");
		return 0;
	}
#endif

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);

	meizu_rear_ui_state_init(&ui);
	if (init_mode < (uint32_t)MEIZU_UI_MODE_COUNT) {
		ui.mode = (meizu_rear_mode_t)init_mode;
	}
	meizu_rear_pm_init(&pm, brightness);
	meizu_rear_gesture_init(&gest_fsm, true); /* mz07 kernel tracker emits 0..65535 normalized coords */
	meizu_rear_flip_init(&flip_det);

	if (!dry_run) {
		fb_fd = open(fb_path, O_RDWR);
		if (fb_fd >= 0) {
			meizu_rear_info_t info;
			uint32_t bl = pm.effective_bl;
			memset(&info, 0, sizeof(info));
			if (ioctl(fb_fd, (unsigned long)MEIZU_REAR_IOC_INFO, &info) == 0) {
				fprintf(stderr, "meizu_rear_iosd: %s online (%ux%u @ %u dpi, hw=%u)\n",
				        fb_path, info.width, info.height, info.dpi, info.hw_enabled);
			}
			(void)ioctl(fb_fd, (unsigned long)MEIZU_REAR_IOC_SET_BRIGHTNESS, &bl);
			prev_bl = pm.effective_bl;
		} else {
			fprintf(stderr, "meizu_rear_iosd: %s unavailable (%s); running in graceful fallback\n",
			        fb_path, strerror(errno));
		}

		touch_fd = open(touch_path, O_RDONLY | O_NONBLOCK);
		if (touch_fd < 0) {
			fprintf(stderr, "meizu_rear_iosd: %s unavailable (%s); touch disabled\n",
			        touch_path, strerror(errno));
		}

		sensor_fd = open(sensor_path, O_RDONLY | O_NONBLOCK);
		if (sensor_fd < 0) {
			fprintf(stderr, "meizu_rear_iosd: %s unavailable (%s); flip-to-wake disabled\n",
			        sensor_path, strerror(errno));
		}

		ipc_fd = bind_ipc_socket(sock_path);
	}

	last_wake_ms = monotonic_ms();

	while (!g_stop) {
		struct pollfd pfds[3];
		nfds_t nfds = 0U;
		int idx_ipc = -1, idx_touch = -1, idx_sens = -1;
		int timeout_ms;
		uint64_t now_ms;
		uint32_t idle_sec;
		bool keep_awake;
		meizu_rear_canvas_t canvas;
		meizu_rear_selfie_frame_t sframe;
		const meizu_rear_selfie_frame_t *sframe_ptr = NULL;
		uint32_t apl;
		meizu_rear_power_t new_power;

		if (!dry_run) {
			if (ipc_fd >= 0) {
				idx_ipc = (int)nfds;
				pfds[nfds].fd = ipc_fd;
				pfds[nfds].events = POLLIN;
				pfds[nfds].revents = 0;
				nfds++;
			}
			if (touch_fd >= 0) {
				idx_touch = (int)nfds;
				pfds[nfds].fd = touch_fd;
				pfds[nfds].events = POLLIN;
				pfds[nfds].revents = 0;
				nfds++;
			}
			if (sensor_fd >= 0) {
				idx_sens = (int)nfds;
				pfds[nfds].fd = sensor_fd;
				pfds[nfds].events = POLLIN;
				pfds[nfds].revents = 0;
				nfds++;
			}

			if (ui.mode == MEIZU_UI_MODE_SELFIE_VIEWFINDER) {
				timeout_ms = 33;  /* ~30 fps viewfinder */
			} else if (ui.mode == MEIZU_UI_MODE_INCOMING_CALL) {
				timeout_ms = 120; /* smooth pulsing call buttons */
			} else if (pm.power_state == MEIZU_REAR_POWER_ON) {
				timeout_ms = 250;
			} else {
				timeout_ms = 1000;
			}

			if (nfds > 0U) {
				(void)poll(pfds, nfds, timeout_ms);
			} else {
				struct timespec ts;
				ts.tv_sec  = timeout_ms / 1000;
				ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
				(void)nanosleep(&ts, NULL);
			}

			now_ms = monotonic_ms();

			/* 1. Drain non-blocking SpringBoard / Camera IPC datagrams */
			if (idx_ipc >= 0 && (pfds[idx_ipc].revents & POLLIN) != 0) {
				uint8_t rx[sizeof(meizu_rear_ipc_msg_t)];
				for (;;) {
					ssize_t n = recv(ipc_fd, rx, sizeof(rx), MSG_DONTWAIT);
					meizu_rear_ipc_msg_t msg;
					if (n <= 0) {
						break;
					}
					if (meizu_rear_ipc_validate(rx, (size_t)n, &msg)) {
						if (msg.msg_type == MEIZU_IPC_LOCK_STATE) {
							have_sb_status = true;
						}
						if (meizu_rear_ui_apply_ipc(&ui, &msg)) {
							meizu_rear_pm_wake(&pm);
							last_wake_ms = now_ms;
						}
					}
				}
			}

			/* 2. Drain /dev/meizu-sensors (flip-to-wake + pocket guard) */
			if (idx_sens >= 0 && (pfds[idx_sens].revents & POLLIN) != 0) {
				meizu_rear_sensor_sample_t samp;
				for (;;) {
					ssize_t n = read(sensor_fd, &samp, sizeof(samp));
					if (n != (ssize_t)sizeof(samp)) {
						break;
					}
					if (meizu_rear_flip_update(&flip_det, &samp)) {
						meizu_rear_pm_wake(&pm);
						last_wake_ms = now_ms;
					}
					gest_fsm.prox_near = flip_det.prox_near;
				}
			}

			/* 3. Drain /dev/meizu-rear-touch events */
			if (idx_touch >= 0 && (pfds[idx_touch].revents & POLLIN) != 0) {
				mz07_rear_touch_event_t ev;
				for (;;) {
					ssize_t n = read(touch_fd, &ev, sizeof(ev));
					meizu_rear_gesture_t g;
					meizu_rear_action_t act;
					if (n != (ssize_t)sizeof(ev)) {
						break;
					}
					g = meizu_rear_gesture_feed(&gest_fsm, &ev, now_ms);
					if (g.type != MEIZU_GESTURE_NONE) {
						act = meizu_rear_ui_handle_gesture(&ui, &pm, g);
						if (act != MEIZU_ACTION_NONE) {
							last_wake_ms = now_ms;
							dispatch_outbound_action(ipc_fd, act_path, act,
							                         ui.call.call_id, &action_seq);
						}
					}
				}
			}
		} else {
			now_ms = (uint64_t)frames * 1000ULL;
		}

		sync_clock_and_sysctls(&ui, have_sb_status);
		ui.tick = frames;
		if (ui.shutter_flash_ticks > 0U) {
			ui.shutter_flash_ticks--;
		}

		if (ui.mode == MEIZU_UI_MODE_SELFIE_VIEWFINDER) {
			if (dry_run) {
				generate_dryrun_nv12(frames);
				sframe.fmt     = MEIZU_SELFIE_FMT_NV12;
				sframe.plane0  = g_dryrun_y;
				sframe.plane1  = g_dryrun_uv;
				sframe.width   = DRYRUN_CAM_W;
				sframe.height  = DRYRUN_CAM_H;
				sframe.stride0 = DRYRUN_CAM_W;
				sframe.stride1 = DRYRUN_CAM_W;
				sframe_ptr     = &sframe;
			} else if (try_map_selfie_shm(shm_path, &selfie_shm_map, &selfie_shm_len, &sframe)) {
				sframe_ptr = &sframe;
			}
		}

		idle_sec   = dry_run ? frames : (uint32_t)((now_ms >= last_wake_ms) ? ((now_ms - last_wake_ms) / 1000ULL) : 0ULL);
		keep_awake = (ui.mode == MEIZU_UI_MODE_INCOMING_CALL || ui.mode == MEIZU_UI_MODE_SELFIE_VIEWFINDER);

		canvas.fb     = g_rear_fb[buf_idx];
		canvas.width  = MEIZU_REAR_WIDTH;
		canvas.height = MEIZU_REAR_HEIGHT;

		meizu_rear_ui_render(&canvas, &ui, sframe_ptr);
		apl       = meizu_ui_compute_apl(&canvas);
		new_power = meizu_rear_pm_step(&pm, idle_sec, apl, keep_awake);

		if (!dry_run && fb_fd >= 0) {
			if (new_power != prev_power) {
				uint32_t pwr = (uint32_t)new_power;
				(void)ioctl(fb_fd, (unsigned long)MEIZU_REAR_IOC_SET_POWER, &pwr);
				prev_power = new_power;
			}
			if (new_power != MEIZU_REAR_POWER_OFF && pm.effective_bl != prev_bl) {
				uint32_t bl = pm.effective_bl;
				(void)ioctl(fb_fd, (unsigned long)MEIZU_REAR_IOC_SET_BRIGHTNESS, &bl);
				prev_bl = pm.effective_bl;
			}
			if (new_power != MEIZU_REAR_POWER_OFF) {
				ssize_t wr = write(fb_fd, g_rear_fb[buf_idx], MEIZU_REAR_RGB565_BYTES);
				if (wr != (ssize_t)MEIZU_REAR_RGB565_BYTES && errno != EAGAIN) {
					fprintf(stderr, "meizu_rear_iosd: fb write returned %zd (%s)\n",
					        wr, strerror(errno));
				}
			}
		} else if (dry_run && ppm_path != NULL && frames == 0U) {
			(void)dump_rgb565_ppm(ppm_path, g_rear_fb[buf_idx]);
		}

		buf_idx ^= 1U;
		frames++;

		if (max_frames > 0U && frames >= max_frames) {
			break;
		}
	}

	if (selfie_shm_map != NULL && selfie_shm_len > 0U) {
		(void)munmap((void *)(uintptr_t)selfie_shm_map, selfie_shm_len);
	}
	if (ipc_fd >= 0) {
		close(ipc_fd);
		(void)unlink(sock_path);
	}
	if (sensor_fd >= 0) close(sensor_fd);
	if (touch_fd >= 0)  close(touch_fd);
	if (fb_fd >= 0)     close(fb_fd);

	if (dry_run) {
		printf("meizu_rear_iosd: dry-run rendered %u frame(s) OK (mode=%u power=%u bl=%u)\n",
		       frames, (unsigned)ui.mode, (unsigned)pm.power_state, (unsigned)pm.effective_bl);
	}
	return 0;
}

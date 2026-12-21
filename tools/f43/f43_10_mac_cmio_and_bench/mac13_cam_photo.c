/*
 * mac13_cam_photo.c -- Safe macOS 13.4 (arm64) Flash-Photo CLI tool for HakiOS on POCO X3 Pro (vayu, SM8150).
 *
 * Interfaces directly with the mac-f12 XNU kernel character devices:
 *   - /dev/hakios-torch   (bsd/dev/hakios.torch.c, boot-arg torch=3 [vayu_torch_fix=1])
 *                         write(uint32_t level 0..1000), read(uint32_t current_level)
 *   - /dev/hakios-camera  (bsd/dev/vayu_camera.c, boot-arg vayu_camera=6 vayu_camera_xnu_tlmm=1 [vayu_cam_uw=1])
 *                         ABI defined in bsd/sys/hakios.camera.h:
 *                           magic   = "RWFRAME1"
 *                           cmd     = struct hakios_camera_command (24 bytes, HAKIOS_CAMERA_SENSOR = 3)
 *                           frame   = struct hakios_camera_frame   (120 bytes + MIPI RAW10 payload)
 *
 * Safety invariants:
 *   1. PM8150L flash/torch is ALWAYS extinguished via atexit() + async-signal-safe handlers
 *      (SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGPIPE, SIGALRM, SIGABRT) + hard alarm() leash (<= 15 s).
 *   2. Front sensor (S5K3T2, sensor 2) refuses torch > 0 unless explicitly forced (--allow-front-torch).
 *   3. All MIPI RAW10 unpacking, Bayer demosaicing, and PPM P6 writing are strictly bounds-checked.
 *
 * Compile for host C11 ASan+UBSan testing:
 *   clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -DMAC13_CAM_PHOTO_LIB ...
 * Compile for macOS 13.4 arm64:
 *   See build_f43_10_mac_cmio.sh
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifdef __APPLE__
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- Exact kernel ABI from bsd/sys/hakios.camera.h & bsd/dev/hakios.torch.c ------------------- */

#define HAKIOS_CAMERA_DEVICE       "/dev/hakios-camera"
#define HAKIOS_CAMERA_MAGIC        "RWFRAME1"
#define HAKIOS_CAMERA_NO_FOCUS     0xffffffffu
#define HAKIOS_TORCH_DEVICE        "/dev/hakios-torch"
#define HAKIOS_TORCH_MAX_LEVEL     1000u
#define MAC13_MAX_TORCH_SEC_LIMIT  15u
#define MAC13_MAX_WARMUP_FRAMES    30u
#define MAC13_MAX_FRAME_DIM        8192u

enum {
	HAKIOS_CAMERA_EXPOSURE = 1,
	HAKIOS_CAMERA_KEEP     = 2,
	HAKIOS_CAMERA_SENSOR   = 3,
	HAKIOS_CAMERA_FOCUS    = 4,
};

enum {
	VAYU_SENSOR_MACRO = 0,
	VAYU_SENSOR_REAR  = 1, /* IMX582 1x wide */
	VAYU_SENSOR_FRONT = 2, /* S5K3T2 front */
	VAYU_SENSOR_UW    = 3, /* OV8856 0.5x ultrawide (requires vayu_cam_uw=1) */
};

struct hakios_camera_frame {
	char     magic[8];        /* HAKIOS_CAMERA_MAGIC ("RWFRAME1") */
	uint32_t header_bytes;    /* sizeof(struct hakios_camera_frame) == 120 */
	uint32_t width;
	uint32_t height;
	uint32_t stride;          /* bytes per RAW10 line */
	uint32_t format;          /* 1: MIPI RAW10, 4 pixels in 5 bytes */
	uint32_t bayer;           /* 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR */
	uint32_t black;           /* black level in 10-bit steps */
	uint64_t sequence;
	uint64_t time;
	uint32_t exposure_lines;
	uint32_t line_ns;
	uint32_t gain;
	uint32_t gain_unity;
	uint32_t gain_max;
	uint32_t frame_lines;
	uint32_t frame_lines_min;
	uint32_t frame_lines_max;
	uint32_t margin;
	uint32_t sensor;
	uint32_t mode;
	uint32_t focus;
	uint32_t reserved[4];
};

struct hakios_camera_command {
	uint32_t command;
	uint32_t bytes;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
};

_Static_assert(sizeof(struct hakios_camera_frame) == 120,
    "hakios_camera_frame ABI size must be 120 bytes");
_Static_assert(sizeof(struct hakios_camera_command) == 24,
    "hakios_camera_command ABI size must be 24 bytes");

typedef struct {
	uint32_t width;
	uint32_t height;
	double   mean_r;
	double   mean_g;
	double   mean_b;
	double   mean_y;
	double   p01_y;
	double   p50_y;
	double   p99_y;
	uint8_t  min_y;
	uint8_t  max_y;
	double   nonzero_pct;
	uint32_t raw_mean_above_black;
} mac13_frame_stats_t;

/* ---- Async-signal-safe torch safety guard ----------------------------------------------------- */

static volatile sig_atomic_t g_torch_fd = -1;
static volatile sig_atomic_t g_torch_armed = 0;
static volatile sig_atomic_t g_torch_off_calls = 0;
static char g_torch_dev_path[256] = HAKIOS_TORCH_DEVICE;
static bool g_atexit_registered = false;

static void
mac13_sleep_ms(uint32_t ms)
{
	struct timespec ts;
	ts.tv_sec = (time_t)(ms / 1000u);
	ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
	while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
		/* retry remaining duration */
	}
}

/* Strictly POSIX async-signal-safe: uses only open/write/close on static state. */
static void
mac13_torch_force_off_async_safe(void)
{
	uint32_t zero = 0u;
	int fd = (int)g_torch_fd;
	bool opened_here = false;

	if (fd < 0 && g_torch_armed) {
		fd = open(g_torch_dev_path, O_WRONLY | O_NONBLOCK);
		opened_here = (fd >= 0);
	}
	if (fd >= 0) {
		for (int tries = 0; tries < 4; tries++) {
			ssize_t n = write(fd, &zero, sizeof(zero));
			if (n == (ssize_t)sizeof(zero)) {
				break;
			}
			if (n < 0 && errno == EINTR) {
				continue;
			}
			break;
		}
		if (opened_here) {
			(void)close(fd);
		}
	}
	g_torch_armed = 0;
	g_torch_off_calls++;
}

static void
mac13_torch_atexit_handler(void)
{
	if (g_torch_armed || g_torch_fd >= 0) {
		mac13_torch_force_off_async_safe();
		if (g_torch_fd >= 0) {
			(void)close((int)g_torch_fd);
			g_torch_fd = -1;
		}
	}
}

static void
mac13_torch_signal_handler(int sig)
{
	mac13_torch_force_off_async_safe();
	/* Restore default disposition and exit with standard 128 + sig code */
	(void)signal(sig, SIG_DFL);
	_exit(128 + (sig & 0x7f));
}

static void
mac13_torch_install_guards(const char *torch_dev_path)
{
	static const int kSigs[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGPIPE, SIGALRM, SIGABRT };

	if (torch_dev_path != NULL && torch_dev_path[0] != '\0') {
		size_t n = strlen(torch_dev_path);
		if (n >= sizeof(g_torch_dev_path)) {
			n = sizeof(g_torch_dev_path) - 1u;
		}
		memcpy(g_torch_dev_path, torch_dev_path, n);
		g_torch_dev_path[n] = '\0';
	}
	if (!g_atexit_registered) {
		(void)atexit(mac13_torch_atexit_handler);
		g_atexit_registered = true;
	}
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = mac13_torch_signal_handler;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	for (size_t i = 0; i < sizeof(kSigs) / sizeof(kSigs[0]); i++) {
		(void)sigaction(kSigs[i], &sa, NULL);
	}
}

static int
mac13_torch_set(const char *torch_dev_path, uint32_t level, uint32_t max_sec)
{
	if (level > HAKIOS_TORCH_MAX_LEVEL) {
		level = HAKIOS_TORCH_MAX_LEVEL;
	}
	if (max_sec > MAC13_MAX_TORCH_SEC_LIMIT) {
		max_sec = MAC13_MAX_TORCH_SEC_LIMIT;
	}
	mac13_torch_install_guards(torch_dev_path);

	if (g_torch_fd < 0) {
		int fd = open(g_torch_dev_path, O_RDWR);
		if (fd < 0) {
			fd = open(g_torch_dev_path, O_WRONLY);
		}
		if (fd < 0) {
			return -errno;
		}
		g_torch_fd = fd;
	}

	if (level > 0u) {
		g_torch_armed = 1;
		if (max_sec > 0u) {
			(void)alarm(max_sec);
		}
	}

	ssize_t n;
	do {
		n = write((int)g_torch_fd, &level, sizeof(level));
	} while (n < 0 && errno == EINTR);

	if (n != (ssize_t)sizeof(level)) {
		int err = (n < 0) ? errno : EIO;
		if (level > 0u) {
			mac13_torch_force_off_async_safe();
			(void)alarm(0u);
		}
		return -err;
	}

	if (level == 0u) {
		(void)alarm(0u);
		g_torch_armed = 0;
	}
	return 0;
}

static int
mac13_torch_read_level(const char *torch_dev_path, uint32_t *out_level)
{
	if (out_level == NULL) {
		return -EINVAL;
	}
	const char *path = (torch_dev_path != NULL && torch_dev_path[0] != '\0')
	    ? torch_dev_path : HAKIOS_TORCH_DEVICE;
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		return -errno;
	}
	uint32_t v = 0u;
	ssize_t n;
	do {
		n = read(fd, &v, sizeof(v));
	} while (n < 0 && errno == EINTR);
	int saved = errno;
	(void)close(fd);
	if (n != (ssize_t)sizeof(v)) {
		return (n < 0) ? -saved : -EIO;
	}
	*out_level = v;
	return 0;
}

static void
mac13_torch_close_safely(void)
{
	if (g_torch_armed) {
		mac13_torch_force_off_async_safe();
	}
	(void)alarm(0u);
	if (g_torch_fd >= 0) {
		uint32_t zero = 0u;
		ssize_t n = write((int)g_torch_fd, &zero, sizeof(zero));
		(void)n;
		(void)close((int)g_torch_fd);
		g_torch_fd = -1;
	}
}

/* ---- MIPI RAW10 unpacking & Bayer-to-RGB888 demosaic ------------------------------------------ */

/* Minimum stride in bytes for MIPI RAW10: 4 pixels packed into 5 bytes. */
static inline size_t
mac13_raw10_min_stride(uint32_t width)
{
	return ((size_t)width * 5u + 3u) / 4u;
}

/* Unpack 4 consecutive MIPI RAW10 pixels from a 5-byte group (exact camera_isp.c convention). */
static inline void
mac13_raw10_unpack4(const uint8_t g[5], uint16_t out[4])
{
	uint8_t lsbs = g[4];
	out[0] = (uint16_t)(((uint16_t)g[0] << 2) | ((lsbs >> 0) & 3u));
	out[1] = (uint16_t)(((uint16_t)g[1] << 2) | ((lsbs >> 2) & 3u));
	out[2] = (uint16_t)(((uint16_t)g[2] << 2) | ((lsbs >> 4) & 3u));
	out[3] = (uint16_t)(((uint16_t)g[3] << 2) | ((lsbs >> 6) & 3u));
}

/* Unpack a full RAW10 row of `width` pixels into `dst` (must hold `width` uint16_t entries). */
static int
mac13_raw10_unpack_row(const uint8_t *src, size_t src_bytes, uint32_t width, uint16_t *dst)
{
	if (src == NULL || dst == NULL || width == 0u || width > MAC13_MAX_FRAME_DIM) {
		return -EINVAL;
	}
	if (src_bytes < mac13_raw10_min_stride(width)) {
		return -EINVAL;
	}
	uint32_t x = 0u;
	size_t off = 0u;
	while (x + 4u <= width) {
		mac13_raw10_unpack4(src + off, dst + x);
		x += 4u;
		off += 5u;
	}
	if (x < width) {
		uint32_t rem = width - x;
		uint8_t lsbs = src[off + 4u];
		for (uint32_t k = 0u; k < rem; k++) {
			dst[x + k] = (uint16_t)(((uint16_t)src[off + k] << 2) | ((lsbs >> (k * 2u)) & 3u));
		}
	}
	return 0;
}

/* Integer sRGB gamma LUT (0..1023 linear 10-bit -> 0..255 sRGB 8-bit) without requiring libm. */
static uint8_t g_srgb_lut[1024];
static bool g_srgb_lut_ready = false;

static uint32_t
mac13_isqrt32(uint32_t v)
{
	uint32_t res = 0u;
	uint32_t bit = 1u << 30;
	while (bit > v) {
		bit >>= 2;
	}
	while (bit != 0u) {
		if (v >= res + bit) {
			v -= res + bit;
			res = (res >> 1) + bit;
		} else {
			res >>= 1;
		}
		bit >>= 2;
	}
	return res;
}

static void
mac13_init_srgb_lut(void)
{
	if (g_srgb_lut_ready) {
		return;
	}
	/*
	 * Pure-integer piecewise sRGB approximation:
	 *   x in [0..1023]: sqrt(x/1023) is gamma ~2.0, close to sRGB 2.2 with linear toe.
	 *   Blend 3/4 * sqrt + 1/4 * linear for balanced midtones and crisp blacks.
	 */
	for (uint32_t i = 0u; i < 1024u; i++) {
		if (i == 0u) {
			g_srgb_lut[i] = 0u;
			continue;
		}
		if (i <= 8u) {
			uint32_t v = (i * 12u + 4u) / 8u;
			g_srgb_lut[i] = (uint8_t)(v > 255u ? 255u : v);
			continue;
		}
		/* sqrt(i * 65535 / 1023) -> 0..255 */
		uint32_t sq = mac13_isqrt32(i * 65535u / 1023u);
		uint32_t lin = (i * 255u + 511u) / 1023u;
		uint32_t y = (sq * 4u + lin) / 5u;
		g_srgb_lut[i] = (uint8_t)(y > 255u ? 255u : y);
	}
	g_srgb_lut_ready = true;
}

static inline uint8_t
mac13_linear10_to_srgb8(uint32_t v10)
{
	if (v10 > 1023u) {
		v10 = 1023u;
	}
	return g_srgb_lut[v10];
}

/*
 * Validate frame header and payload length before touching any pixel bytes.
 */
static int
mac13_validate_frame(const struct hakios_camera_frame *hdr, size_t payload_bytes)
{
	if (hdr == NULL) {
		return -EINVAL;
	}
	if (memcmp(hdr->magic, HAKIOS_CAMERA_MAGIC, 8) != 0) {
		return -EBADMSG;
	}
	if (hdr->header_bytes < sizeof(struct hakios_camera_frame)) {
		return -EBADMSG;
	}
	if (hdr->format != 1u) {
		return -ENOTSUP;
	}
	if (hdr->width < 4u || hdr->height < 2u ||
	    hdr->width > MAC13_MAX_FRAME_DIM || hdr->height > MAC13_MAX_FRAME_DIM) {
		return -EINVAL;
	}
	if ((hdr->width & 1u) != 0u || (hdr->height & 1u) != 0u) {
		return -EINVAL;
	}
	if (hdr->bayer > 3u || hdr->black >= 1023u) {
		return -EINVAL;
	}
	size_t min_stride = mac13_raw10_min_stride(hdr->width);
	if (hdr->stride < min_stride) {
		return -EINVAL;
	}
	if (payload_bytes / hdr->stride < hdr->height) {
		return -ENOBUFS;
	}
	return 0;
}

/*
 * Demosaic MIPI RAW10 into RGB888 using 2x2 Bayer cells (half-res: width/2 x height/2)
 * or full-res (width x height, duplicating each 2x2 cell cleanly with zero edge OOB).
 * Applies black-level subtraction, bounded gray-world AWB, and sRGB gamma LUT.
 *
 * Caller allocates `rgb_out` of size `out_w * out_h * 3`.
 */
static int
mac13_raw10_demosaic_rgb(const struct hakios_camera_frame *hdr,
    const uint8_t *raw, size_t payload_bytes,
    bool full_res, uint8_t *rgb_out, size_t rgb_out_bytes,
    uint32_t *out_w, uint32_t *out_h, uint32_t *out_raw_mean_above_black)
{
	int rc = mac13_validate_frame(hdr, payload_bytes);
	if (rc != 0) {
		return rc;
	}
	if (raw == NULL || rgb_out == NULL || out_w == NULL || out_h == NULL) {
		return -EINVAL;
	}

	uint32_t cw = hdr->width / 2u;
	uint32_t ch = hdr->height / 2u;
	uint32_t ow = full_res ? hdr->width : cw;
	uint32_t oh = full_res ? hdr->height : ch;
	size_t need = (size_t)ow * (size_t)oh * 3u;
	if (rgb_out_bytes < need) {
		return -ENOBUFS;
	}

	mac13_init_srgb_lut();

	uint16_t *row0 = (uint16_t *)malloc((size_t)hdr->width * sizeof(uint16_t));
	uint16_t *row1 = (uint16_t *)malloc((size_t)hdr->width * sizeof(uint16_t));
	if (row0 == NULL || row1 == NULL) {
		free(row0);
		free(row1);
		return -ENOMEM;
	}

	/* Bayer cell indices: 0=RGGB, 1=GRBG, 2=GBRG, 3=BGGR */
	static const int kRedIdx[4]  = { 0, 1, 2, 3 };
	static const int kBlueIdx[4] = { 3, 2, 1, 0 };
	static const int kG0Idx[4]   = { 1, 0, 0, 1 };
	static const int kG1Idx[4]   = { 2, 3, 3, 2 };
	int ri = kRedIdx[hdr->bayer & 3u];
	int bi = kBlueIdx[hdr->bayer & 3u];
	int g0i = kG0Idx[hdr->bayer & 3u];
	int g1i = kG1Idx[hdr->bayer & 3u];
	uint32_t black = hdr->black;
	uint32_t range = 1023u - black;
	if (range == 0u) {
		range = 1u;
	}

	/* Pass 1: measure channel sums on 4x4-subsampled cells for bounded gray-world AWB */
	uint64_t sum_r = 0, sum_g = 0, sum_b = 0, samples = 0;
	uint32_t step_y = (ch >= 128u) ? 4u : 1u;
	uint32_t step_x = (cw >= 128u) ? 4u : 1u;
	for (uint32_t cy = 0u; cy < ch; cy += step_y) {
		const uint8_t *s0 = raw + (size_t)(cy * 2u) * hdr->stride;
		const uint8_t *s1 = raw + (size_t)(cy * 2u + 1u) * hdr->stride;
		(void)mac13_raw10_unpack_row(s0, hdr->stride, hdr->width, row0);
		(void)mac13_raw10_unpack_row(s1, hdr->stride, hdr->width, row1);
		for (uint32_t cx = 0u; cx < cw; cx += step_x) {
			uint32_t x2 = cx * 2u;
			uint32_t c[4];
			c[0] = (row0[x2]     > black) ? (uint32_t)(row0[x2]     - black) : 0u;
			c[1] = (row0[x2 + 1] > black) ? (uint32_t)(row0[x2 + 1] - black) : 0u;
			c[2] = (row1[x2]     > black) ? (uint32_t)(row1[x2]     - black) : 0u;
			c[3] = (row1[x2 + 1] > black) ? (uint32_t)(row1[x2 + 1] - black) : 0u;
			sum_r += c[ri];
			sum_g += (c[g0i] + c[g1i]) / 2u;
			sum_b += c[bi];
			samples++;
		}
	}

	uint32_t raw_mean = (samples > 0u) ? (uint32_t)((sum_r + 2u * sum_g + sum_b) / (4u * samples)) : 0u;
	if (out_raw_mean_above_black != NULL) {
		*out_raw_mean_above_black = raw_mean;
	}

	/* Fixed-point 8.8 AWB gains, conservatively clamped to [0.75x, 2.0x] to avoid amplifying black noise */
	uint32_t r_gain = 256u;
	uint32_t b_gain = 256u;
	if (sum_g > samples * 4u) {
		if (sum_r > samples * 2u) {
			uint64_t rg = (sum_g * 256u) / sum_r;
			if (rg < 192u) rg = 192u;
			if (rg > 512u) rg = 512u;
			r_gain = (uint32_t)rg;
		}
		if (sum_b > samples * 2u) {
			uint64_t bg = (sum_g * 256u) / sum_b;
			if (bg < 192u) bg = 192u;
			if (bg > 512u) bg = 512u;
			b_gain = (uint32_t)bg;
		}
	}

	/* Pass 2: demosaic all cells */
	for (uint32_t cy = 0u; cy < ch; cy++) {
		const uint8_t *s0 = raw + (size_t)(cy * 2u) * hdr->stride;
		const uint8_t *s1 = raw + (size_t)(cy * 2u + 1u) * hdr->stride;
		(void)mac13_raw10_unpack_row(s0, hdr->stride, hdr->width, row0);
		(void)mac13_raw10_unpack_row(s1, hdr->stride, hdr->width, row1);

		for (uint32_t cx = 0u; cx < cw; cx++) {
			uint32_t x2 = cx * 2u;
			uint32_t c[4];
			c[0] = (row0[x2]     > black) ? (uint32_t)(row0[x2]     - black) : 0u;
			c[1] = (row0[x2 + 1] > black) ? (uint32_t)(row0[x2 + 1] - black) : 0u;
			c[2] = (row1[x2]     > black) ? (uint32_t)(row1[x2]     - black) : 0u;
			c[3] = (row1[x2 + 1] > black) ? (uint32_t)(row1[x2 + 1] - black) : 0u;

			uint32_t r10 = ((c[ri] * 1023u) / range * r_gain) >> 8;
			uint32_t g10 = (((c[g0i] + c[g1i]) / 2u) * 1023u) / range;
			uint32_t b10 = ((c[bi] * 1023u) / range * b_gain) >> 8;

			uint8_t r8 = mac13_linear10_to_srgb8(r10);
			uint8_t g8 = mac13_linear10_to_srgb8(g10);
			uint8_t b8 = mac13_linear10_to_srgb8(b10);

			if (!full_res) {
				uint8_t *p = rgb_out + ((size_t)cy * cw + cx) * 3u;
				p[0] = r8;
				p[1] = g8;
				p[2] = b8;
			} else {
				uint8_t *p00 = rgb_out + ((size_t)(cy * 2u) * ow + x2) * 3u;
				uint8_t *p01 = p00 + 3u;
				uint8_t *p10 = rgb_out + ((size_t)(cy * 2u + 1u) * ow + x2) * 3u;
				uint8_t *p11 = p10 + 3u;
				p00[0] = r8; p00[1] = g8; p00[2] = b8;
				p01[0] = r8; p01[1] = g8; p01[2] = b8;
				p10[0] = r8; p10[1] = g8; p10[2] = b8;
				p11[0] = r8; p11[1] = g8; p11[2] = b8;
			}
		}
	}

	free(row0);
	free(row1);
	*out_w = ow;
	*out_h = oh;
	return 0;
}

static void
mac13_compute_rgb_stats(const uint8_t *rgb, uint32_t w, uint32_t h,
    uint32_t raw_mean_above_black, mac13_frame_stats_t *st)
{
	memset(st, 0, sizeof(*st));
	st->width = w;
	st->height = h;
	st->raw_mean_above_black = raw_mean_above_black;
	if (rgb == NULL || w == 0u || h == 0u) {
		return;
	}

	size_t n = (size_t)w * (size_t)h;
	uint64_t sr = 0, sg = 0, sb = 0, sy = 0, nonzero = 0;
	uint64_t hist[256];
	memset(hist, 0, sizeof(hist));
	uint8_t min_y = 255u, max_y = 0u;

	for (size_t i = 0u; i < n; i++) {
		uint8_t r = rgb[i * 3u + 0u];
		uint8_t g = rgb[i * 3u + 1u];
		uint8_t b = rgb[i * 3u + 2u];
		/* Integer BT.601 luma: (77*R + 150*G + 29*B + 128) >> 8 */
		uint8_t y = (uint8_t)((77u * r + 150u * g + 29u * b + 128u) >> 8);
		sr += r;
		sg += g;
		sb += b;
		sy += y;
		hist[y]++;
		if (y < min_y) min_y = y;
		if (y > max_y) max_y = y;
		if (y > 2u) nonzero++;
	}

	st->mean_r = (double)sr / (double)n;
	st->mean_g = (double)sg / (double)n;
	st->mean_b = (double)sb / (double)n;
	st->mean_y = (double)sy / (double)n;
	st->min_y = min_y;
	st->max_y = max_y;
	st->nonzero_pct = 100.0 * (double)nonzero / (double)n;

	uint64_t t01 = (n * 1u) / 100u;
	uint64_t t50 = (n * 50u) / 100u;
	uint64_t t99 = (n * 99u) / 100u;
	uint64_t acc = 0u;
	bool got01 = false, got50 = false, got99 = false;
	for (uint32_t v = 0u; v < 256u; v++) {
		acc += hist[v];
		if (!got01 && acc > t01) { st->p01_y = (double)v; got01 = true; }
		if (!got50 && acc > t50) { st->p50_y = (double)v; got50 = true; }
		if (!got99 && acc > t99) { st->p99_y = (double)v; got99 = true; }
	}
}

/* Write binary PPM (P6) strictly and completely. */
static int
mac13_write_ppm(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h)
{
	if (path == NULL || path[0] == '\0' || rgb == NULL || w == 0u || h == 0u) {
		return -EINVAL;
	}
	FILE *fp = fopen(path, "wb");
	if (fp == NULL) {
		return -errno;
	}
	int hlen = fprintf(fp, "P6\n%u %u\n255\n", w, h);
	if (hlen < 0) {
		int err = errno ? errno : EIO;
		(void)fclose(fp);
		return -err;
	}
	size_t total = (size_t)w * (size_t)h * 3u;
	size_t written = fwrite(rgb, 1u, total, fp);
	if (written != total) {
		int err = errno ? errno : EIO;
		(void)fclose(fp);
		return -err;
	}
	if (fflush(fp) != 0 || fclose(fp) != 0) {
		return -(errno ? errno : EIO);
	}
	return 0;
}

/* ---- /dev/hakios-camera capture driver -------------------------------------------------------- */

static int
mac13_camera_select_sensor(int cam_fd, uint32_t sensor, uint32_t mode)
{
	struct hakios_camera_command cmd;
	memset(&cmd, 0, sizeof(cmd));
	cmd.command = HAKIOS_CAMERA_SENSOR;
	cmd.bytes = 0u;
	cmd.a = sensor;
	cmd.b = mode;

	ssize_t n;
	do {
		n = write(cam_fd, &cmd, sizeof(cmd));
	} while (n < 0 && errno == EINTR);
	if (n != (ssize_t)sizeof(cmd)) {
		return (n < 0) ? -errno : -EIO;
	}
	return 0;
}

static int
mac13_camera_capture_fd(int fd, uint32_t sensor, uint32_t mode,
    uint32_t warmup_frames, bool full_res, const char *out_ppm,
    struct hakios_camera_frame *out_hdr, mac13_frame_stats_t *out_stats)
{
	int rc = mac13_camera_select_sensor(fd, sensor, mode);
	if (rc != 0) {
		return rc;
	}

	/* Probe header to learn exact frame dimensions & stride */
	struct hakios_camera_frame probe;
	memset(&probe, 0, sizeof(probe));
	bool got_probe = false;
	for (int attempt = 0; attempt < 25; attempt++) {
		ssize_t n = read(fd, &probe, sizeof(probe));
		if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
			mac13_sleep_ms(50u);
			continue;
		}
		if (n < (ssize_t)sizeof(probe)) {
			return (n < 0) ? -errno : -EIO;
		}
		if (memcmp(probe.magic, HAKIOS_CAMERA_MAGIC, 8) != 0) {
			mac13_sleep_ms(20u);
			continue;
		}
		if (probe.sensor != sensor && attempt < 15) {
			/* Wait for kernel session switch to complete */
			mac13_sleep_ms(50u);
			continue;
		}
		got_probe = true;
		break;
	}
	if (!got_probe) {
		return -ETIMEDOUT;
	}

	size_t payload_need = (size_t)probe.stride * (size_t)probe.height;
	if (probe.width == 0u || probe.height == 0u || probe.width > MAC13_MAX_FRAME_DIM ||
	    probe.height > MAC13_MAX_FRAME_DIM || probe.header_bytes < sizeof(probe)) {
		return -EBADMSG;
	}
	size_t buf_sz = (size_t)probe.header_bytes + payload_need;
	uint8_t *buf = (uint8_t *)malloc(buf_sz);
	if (buf == NULL) {
		return -ENOMEM;
	}

	/* Drain warmup frames + capture final frame */
	uint32_t total_reads = warmup_frames + 1u;
	struct hakios_camera_frame last_hdr;
	memset(&last_hdr, 0, sizeof(last_hdr));
	size_t last_payload = 0u;
	bool captured = false;

	for (uint32_t i = 0u; i < total_reads; i++) {
		ssize_t n = -1;
		for (int retry = 0; retry < 15; retry++) {
			n = read(fd, buf, buf_sz);
			if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
				mac13_sleep_ms(40u);
				continue;
			}
			break;
		}
		if (n < (ssize_t)sizeof(struct hakios_camera_frame)) {
			rc = (n < 0) ? -errno : -EIO;
			free(buf);
			return rc;
		}
		memcpy(&last_hdr, buf, sizeof(last_hdr));
		if (memcmp(last_hdr.magic, HAKIOS_CAMERA_MAGIC, 8) != 0 ||
		    (size_t)n < last_hdr.header_bytes) {
			continue;
		}
		last_payload = (size_t)n - (size_t)last_hdr.header_bytes;
		captured = true;
	}

	if (!captured) {
		free(buf);
		return -ETIMEDOUT;
	}

	uint32_t ow = full_res ? last_hdr.width : (last_hdr.width / 2u);
	uint32_t oh = full_res ? last_hdr.height : (last_hdr.height / 2u);
	size_t rgb_sz = (size_t)ow * (size_t)oh * 3u;
	uint8_t *rgb = (uint8_t *)malloc(rgb_sz);
	if (rgb == NULL) {
		free(buf);
		return -ENOMEM;
	}

	uint32_t actual_w = 0u, actual_h = 0u, raw_mean = 0u;
	rc = mac13_raw10_demosaic_rgb(&last_hdr, buf + last_hdr.header_bytes, last_payload,
	    full_res, rgb, rgb_sz, &actual_w, &actual_h, &raw_mean);
	free(buf);
	if (rc != 0) {
		free(rgb);
		return rc;
	}

	mac13_frame_stats_t stats;
	mac13_compute_rgb_stats(rgb, actual_w, actual_h, raw_mean, &stats);

	if (out_ppm != NULL && out_ppm[0] != '\0') {
		rc = mac13_write_ppm(out_ppm, rgb, actual_w, actual_h);
	}
	free(rgb);
	if (rc != 0) {
		return rc;
	}
	if (out_hdr != NULL) {
		*out_hdr = last_hdr;
	}
	if (out_stats != NULL) {
		*out_stats = stats;
	}
	return 0;
}

static int
mac13_camera_capture_one(const char *cam_dev_path, uint32_t sensor, uint32_t mode,
    uint32_t warmup_frames, bool full_res, const char *out_ppm,
    struct hakios_camera_frame *out_hdr, mac13_frame_stats_t *out_stats)
{
	const char *path = (cam_dev_path != NULL && cam_dev_path[0] != '\0')
	    ? cam_dev_path : HAKIOS_CAMERA_DEVICE;
	int fd = open(path, O_RDWR);
	if (fd < 0) {
		return -errno;
	}
	int rc = mac13_camera_capture_fd(fd, sensor, mode, warmup_frames, full_res, out_ppm, out_hdr, out_stats);
	(void)close(fd);
	return rc;
}

#ifndef MAC13_CAM_PHOTO_LIB

static int
parse_sensor_arg(const char *s, uint32_t *out)
{
	if (strcmp(s, "1") == 0 || strcmp(s, "rear") == 0 || strcmp(s, "wide") == 0 || strcmp(s, "imx582") == 0) {
		*out = VAYU_SENSOR_REAR;
		return 0;
	}
	if (strcmp(s, "2") == 0 || strcmp(s, "front") == 0 || strcmp(s, "s5k3t2") == 0) {
		*out = VAYU_SENSOR_FRONT;
		return 0;
	}
	if (strcmp(s, "3") == 0 || strcmp(s, "uw") == 0 || strcmp(s, "0.5x") == 0 || strcmp(s, "ov8856") == 0) {
		*out = VAYU_SENSOR_UW;
		return 0;
	}
	return -1;
}

static void
usage(const char *prog)
{
	fprintf(stderr,
	    "Usage: %s [options]\n"
	    "  --sensor <1|2|3|rear|front|uw>  Sensor (1=IMX582, 2=S5K3T2, 3=OV8856; default: 1)\n"
	    "  --mode <0|1>                    Sensor mode (0=usual, 1=full stills; default: 0)\n"
	    "  --torch <0..1000>               PM8150L torch level during capture (auto-OFF on exit/signal)\n"
	    "  --torch-off                     Unconditionally turn /dev/hakios-torch OFF and exit\n"
	    "  --torch-status                  Print current /dev/hakios-torch level and exit\n"
	    "  --allow-front-torch             Allow non-zero torch even with front sensor\n"
	    "  --warmup <N>                    Warmup frames before capture (default: 4, max: 30)\n"
	    "  --max-torch-sec <S>             Hard SIGALRM leash while torch is ON (default: 8, max: 15)\n"
	    "  --full-res                      Emit full WxH PPM instead of 2x2 cell W/2 x H/2\n"
	    "  --out <PATH.ppm>                Output binary PPM (P6) path\n"
	    "  --cam-dev <PATH>                Camera device path (default: /dev/hakios-camera)\n"
	    "  --torch-dev <PATH>              Torch device path (default: /dev/hakios-torch)\n"
	    "  --json                          Print JSON summary line to stdout\n",
	    prog);
}

int
main(int argc, char **argv)
{
	uint32_t sensor = VAYU_SENSOR_REAR;
	uint32_t mode = 0u;
	uint32_t torch_level = 0u;
	uint32_t warmup = 4u;
	uint32_t max_torch_sec = 8u;
	bool torch_off_only = false;
	bool torch_status_only = false;
	bool allow_front_torch = false;
	bool full_res = false;
	bool json_out = false;
	const char *out_ppm = NULL;
	const char *cam_dev = HAKIOS_CAMERA_DEVICE;
	const char *torch_dev = HAKIOS_TORCH_DEVICE;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--sensor") == 0 && i + 1 < argc) {
			if (parse_sensor_arg(argv[++i], &sensor) != 0) {
				fprintf(stderr, "mac13_cam_photo: invalid --sensor '%s'\n", argv[i]);
				return 2;
			}
		} else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
			mode = (uint32_t)strtoul(argv[++i], NULL, 10);
			if (mode > 1u) {
				fprintf(stderr, "mac13_cam_photo: --mode must be 0 or 1\n");
				return 2;
			}
		} else if (strcmp(argv[i], "--torch") == 0 && i + 1 < argc) {
			torch_level = (uint32_t)strtoul(argv[++i], NULL, 10);
			if (torch_level > HAKIOS_TORCH_MAX_LEVEL) {
				torch_level = HAKIOS_TORCH_MAX_LEVEL;
			}
		} else if (strcmp(argv[i], "--torch-off") == 0) {
			torch_off_only = true;
		} else if (strcmp(argv[i], "--torch-status") == 0) {
			torch_status_only = true;
		} else if (strcmp(argv[i], "--allow-front-torch") == 0) {
			allow_front_torch = true;
		} else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) {
			warmup = (uint32_t)strtoul(argv[++i], NULL, 10);
			if (warmup > MAC13_MAX_WARMUP_FRAMES) {
				warmup = MAC13_MAX_WARMUP_FRAMES;
			}
		} else if (strcmp(argv[i], "--max-torch-sec") == 0 && i + 1 < argc) {
			max_torch_sec = (uint32_t)strtoul(argv[++i], NULL, 10);
			if (max_torch_sec == 0u || max_torch_sec > MAC13_MAX_TORCH_SEC_LIMIT) {
				max_torch_sec = MAC13_MAX_TORCH_SEC_LIMIT;
			}
		} else if (strcmp(argv[i], "--full-res") == 0) {
			full_res = true;
		} else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
			out_ppm = argv[++i];
		} else if (strcmp(argv[i], "--cam-dev") == 0 && i + 1 < argc) {
			cam_dev = argv[++i];
		} else if (strcmp(argv[i], "--torch-dev") == 0 && i + 1 < argc) {
			torch_dev = argv[++i];
		} else if (strcmp(argv[i], "--json") == 0) {
			json_out = true;
		} else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			usage(argv[0]);
			return 0;
		} else {
			fprintf(stderr, "mac13_cam_photo: unknown option '%s'\n", argv[i]);
			usage(argv[0]);
			return 2;
		}
	}

	if (torch_status_only) {
		uint32_t cur = 0u;
		int rc = mac13_torch_read_level(torch_dev, &cur);
		if (rc != 0) {
			fprintf(stderr, "mac13_cam_photo: read %s failed: %s\n", torch_dev, strerror(-rc));
			return 1;
		}
		if (json_out) {
			printf("{\"torch_dev\":\"%s\",\"level\":%u}\n", torch_dev, cur);
		} else {
			printf("torch_level=%u\n", cur);
		}
		return 0;
	}

	if (torch_off_only) {
		int rc = mac13_torch_set(torch_dev, 0u, 0u);
		mac13_torch_close_safely();
		if (rc != 0) {
			fprintf(stderr, "mac13_cam_photo: torch OFF %s failed: %s\n", torch_dev, strerror(-rc));
			return 1;
		}
		if (json_out) {
			printf("{\"torch_dev\":\"%s\",\"level\":0,\"status\":\"off\"}\n", torch_dev);
		} else {
			printf("torch_off=ok\n");
		}
		return 0;
	}

	if (sensor == VAYU_SENSOR_FRONT && torch_level > 0u && !allow_front_torch) {
		fprintf(stderr, "mac13_cam_photo: clamping torch=0 for front sensor (pass --allow-front-torch to override)\n");
		torch_level = 0u;
	}

	bool torch_was_set = false;
	if (torch_level > 0u) {
		int trc = mac13_torch_set(torch_dev, torch_level, max_torch_sec);
		if (trc != 0) {
			fprintf(stderr, "mac13_cam_photo: failed to set torch=%u on %s: %s\n",
			    torch_level, torch_dev, strerror(-trc));
			mac13_torch_close_safely();
			return 1;
		}
		torch_was_set = true;
		/* Give PM8150L flash driver 120 ms to stabilize LED current before first frame */
		mac13_sleep_ms(120u);
	}

	struct hakios_camera_frame hdr;
	mac13_frame_stats_t st;
	int rc = mac13_camera_capture_one(cam_dev, sensor, mode, warmup, full_res, out_ppm, &hdr, &st);

	/* Unconditional torch OFF immediately after capture regardless of capture result */
	if (torch_was_set) {
		(void)mac13_torch_set(torch_dev, 0u, 0u);
		mac13_torch_close_safely();
	}

	if (rc != 0) {
		fprintf(stderr, "mac13_cam_photo: capture sensor=%u mode=%u failed: %s\n",
		    sensor, mode, strerror(-rc));
		return 1;
	}

	if (json_out) {
		printf("{\"sensor\":%u,\"mode\":%u,\"raw_w\":%u,\"raw_h\":%u,\"out_w\":%u,\"out_h\":%u,"
		       "\"seq\":%llu,\"bayer\":%u,\"black\":%u,\"torch\":%u,"
		       "\"mean_y\":%.2f,\"p01_y\":%.1f,\"p50_y\":%.1f,\"p99_y\":%.1f,"
		       "\"mean_r\":%.2f,\"mean_g\":%.2f,\"mean_b\":%.2f,"
		       "\"nonzero_pct\":%.2f,\"raw_mean\":%u,\"out\":\"%s\"}\n",
		    hdr.sensor, hdr.mode, hdr.width, hdr.height, st.width, st.height,
		    (unsigned long long)hdr.sequence, hdr.bayer, hdr.black, torch_level,
		    st.mean_y, st.p01_y, st.p50_y, st.p99_y,
		    st.mean_r, st.mean_g, st.mean_b,
		    st.nonzero_pct, st.raw_mean_above_black,
		    out_ppm != NULL ? out_ppm : "");
	} else {
		printf("sensor=%u mode=%u raw=%ux%u out=%ux%u seq=%llu bayer=%u black=%u torch=%u "
		       "mean_y=%.2f p99=%.1f rgb=(%.1f,%.1f,%.1f) nonzero=%.1f%% out=%s\n",
		    hdr.sensor, hdr.mode, hdr.width, hdr.height, st.width, st.height,
		    (unsigned long long)hdr.sequence, hdr.bayer, hdr.black, torch_level,
		    st.mean_y, st.p99_y, st.mean_r, st.mean_g, st.mean_b, st.nonzero_pct,
		    out_ppm != NULL ? out_ppm : "(none)");
	}
	return 0;
}

#endif /* !MAC13_CAM_PHOTO_LIB */

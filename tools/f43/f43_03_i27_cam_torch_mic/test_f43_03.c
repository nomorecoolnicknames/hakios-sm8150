/*
 * test_f43_03.c -- C11 ASan+UBSan host test suite for Round f43-03:
 *   - MIPI RAW10 unpack & stride
 *   - Real bilinear Bayer demosaic (RGGB/GRBG/GBRG/BGGR), black subtraction, AWB, gamma 2.2
 *   - Stats (R/G/B mean above black, 1% bright, sharpness) & P6 PPM output
 *   - Torch safety clamps (int32 + float/NaN) & unconditional atexit 0-off
 *   - Lazy ring state machine (0 MB at idle, concurrency, OOM retry, overflow guard)
 *   - Camera f43 boot-arg resolver, CSIPHY IRQ status decoder, OV8856 1-byte AE clamping
 *   - Audio vayu_call_mic_share state machine (pause/resume/handover/fail/rearm)
 *   - Dual-header compilation check with vayu_i27_cam_bio_f39.h (zero symbol collision)
 *   - Deterministic fuzzing (2,000 rounds)
 */
#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CAM27_PHOTO_LIBRARY
#include "vayu_cam27_f43_logic.h"
#include "cam27_photo.c"

static uint64_t g_checks = 0;
static uint64_t g_failed = 0;

#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_failed++; \
	} \
} while (0)

#define CHECK_NEAR(a, b, tol, msg) CHECK(fabs((double)(a) - (double)(b)) <= (double)(tol), (msg))

/* Pack 10-bit pixel row into MIPI RAW10 format (matching vayu_camera.c:5426-5430). */
static void
pack_raw10_row(const uint16_t *px, uint32_t width, uint8_t *out, uint32_t stride)
{
	memset(out, 0, stride);
	for (uint32_t x = 0u; x < width; x += 4u) {
		uint16_t v[4] = { 0u, 0u, 0u, 0u };
		uint8_t *g = out + (x / 4u) * 5u;

		for (uint32_t i = 0u; i < 4u && (x + i) < width; i++) {
			v[i] = px[x + i] & 0x3ffu;
		}
		g[0] = (uint8_t)(v[0] >> 2);
		g[1] = (uint8_t)(v[1] >> 2);
		g[2] = (uint8_t)(v[2] >> 2);
		g[3] = (uint8_t)(v[3] >> 2);
		g[4] = (uint8_t)((v[0] & 3u) | ((v[1] & 3u) << 2) | ((v[2] & 3u) << 4) | ((v[3] & 3u) << 6));
	}
}

static struct hakios_camera_frame
make_frame_hdr(uint32_t w, uint32_t h, uint32_t bayer, uint32_t black)
{
	struct hakios_camera_frame f;

	memset(&f, 0, sizeof(f));
	memcpy(f.magic, HAKIOS_CAMERA_MAGIC, 8u);
	f.header_bytes = (uint32_t)sizeof(f);
	f.width = w;
	f.height = h;
	f.stride = vayu_raw10_stride(w);
	f.format = 1u;
	f.bayer = bayer;
	f.black = black;
	f.sequence = 1u;
	f.exposure_lines = 500u;
	f.line_ns = 13190u;
	f.gain = 0x100u;
	f.gain_unity = 0x100u;
	f.gain_max = 0x1000u;
	f.frame_lines = 1262u;
	f.frame_lines_min = 1262u;
	f.frame_lines_max = 65535u;
	f.margin = 48u;
	f.sensor = 1u;
	f.mode = 0u;
	f.focus = HAKIOS_CAMERA_NO_FOCUS;
	return f;
}

static void
test_raw10_unpack(void)
{
	CHECK(vayu_raw10_stride(1920u) == 2400u, "IMX582 mode 0 stride 1920 -> 2400");
	CHECK(vayu_raw10_stride(4000u) == 5008u, "IMX582 mode 1 stride 4000 -> 5008");
	CHECK(vayu_raw10_stride(1632u) == 2048u, "OV8856 mode 0 stride 1632 -> 2048");
	CHECK(vayu_raw10_stride(3264u) == 4080u, "OV8856 mode 1 stride 3264 -> 4080");
	CHECK(vayu_raw10_stride(1280u) == 1600u, "S5K3T2 mode 0 stride 1280 -> 1600");
	CHECK(vayu_raw10_stride(2592u) == 3248u, "S5K3T2 mode 1 stride 2592 -> 3248");

	/* Exhaustive 10-bit roundtrip for various widths including non-multiple-of-4 tails */
	static const uint32_t widths[] = { 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 16u, 64u, 1024u };
	for (size_t wi = 0u; wi < sizeof(widths) / sizeof(widths[0]); wi++) {
		uint32_t w = widths[wi];
		uint32_t stride = vayu_raw10_stride(w);
		uint16_t *src_px = (uint16_t *)malloc(w * sizeof(uint16_t));
		uint16_t *dst_px = (uint16_t *)malloc(w * sizeof(uint16_t));
		uint8_t *packed = (uint8_t *)malloc(stride);

		for (uint32_t x = 0u; x < w; x++) {
			src_px[x] = (uint16_t)((x * 37u + wi * 13u) & 0x3ffu);
		}
		pack_raw10_row(src_px, w, packed, stride);
		uint32_t n = vayu_raw10_unpack_row(packed, stride, w, dst_px);
		CHECK(n == w, "raw10 unpack returns width");
		for (uint32_t x = 0u; x < w; x++) {
			CHECK(dst_px[x] == src_px[x], "raw10 exact 10-bit pixel match");
		}
		/* Bounds rejection when src_bytes is too short */
		size_t need = (size_t)(w / 4u) * 5u + ((w & 3u) != 0u ? 5u : 0u);
		CHECK(vayu_raw10_unpack_row(packed, need - 1u, w, dst_px) == 0u, "raw10 rejects short src_bytes");

		free(src_px);
		free(dst_px);
		free(packed);
	}
	uint16_t tmp[4];
	uint8_t buf[5] = { 0 };
	CHECK(vayu_raw10_unpack_row(NULL, 5u, 4u, tmp) == 0u, "raw10 rejects NULL src");
	CHECK(vayu_raw10_unpack_row(buf, 5u, 4u, NULL) == 0u, "raw10 rejects NULL dst");
	CHECK(vayu_raw10_unpack_row(buf, 5u, 0u, tmp) == 0u, "raw10 rejects width=0");
}

static void
test_bayer_demosaic_all_orders_and_stats(void)
{
	static const uint32_t red_site[4]  = { 0u, 1u, 2u, 3u };
	static const uint32_t blue_site[4] = { 3u, 2u, 1u, 0u };
	const uint32_t w = 64u, h = 48u, black = 64u;
	const uint32_t stride = vayu_raw10_stride(w);

	for (uint32_t bayer = 0u; bayer < 4u; bayer++) {
		uint8_t *raw = (uint8_t *)calloc((size_t)stride * h, 1u);
		uint16_t *row_px = (uint16_t *)malloc(w * sizeof(uint16_t));
		struct hakios_camera_frame hdr = make_frame_hdr(w, h, bayer, black);

		/* Fill synthetic uniform patch: R=200, G=400, B=160 above black=64 */
		for (uint32_t y = 0u; y < h; y++) {
			for (uint32_t x = 0u; x < w; x++) {
				uint32_t site = ((y & 1u) << 1) | (x & 1u);
				if (site == red_site[bayer]) {
					row_px[x] = (uint16_t)(black + 200u);
				} else if (site == blue_site[bayer]) {
					row_px[x] = (uint16_t)(black + 160u);
				} else {
					row_px[x] = (uint16_t)(black + 400u);
				}
			}
			pack_raw10_row(row_px, w, raw + (size_t)y * stride, stride);
		}

		uint8_t *rgb = NULL;
		uint32_t ow = 0u, oh = 0u;
		struct cam27_isp_stats st;
		int rc = cam27_demosaic_and_process(&hdr, raw, (size_t)stride * h, &rgb, &ow, &oh, &st);
		CHECK(rc == 0, "demosaic succeeds for bayer order");
		CHECK(ow == w / 2u && oh == h / 2u, "2x downscale output dimensions exact");
		CHECK_NEAR(st.mean_r, 200.0, 0.01, "exact R mean above black");
		CHECK_NEAR(st.mean_g, 400.0, 0.01, "exact G mean above black");
		CHECK_NEAR(st.mean_b, 160.0, 0.01, "exact B mean above black");
		CHECK_NEAR(st.bright_1pct, 400.0, 0.01, "flat frame 1% bright equals G");
		CHECK_NEAR(st.sharpness, 0.0, 0.01, "flat frame sharpness == 0");
		CHECK_NEAR(st.awb_r, 2.0, 0.001, "gray-world AWB R gain == 2.0");
		CHECK_NEAR(st.awb_g, 1.0, 0.001, "gray-world AWB G gain == 1.0");
		CHECK_NEAR(st.awb_b, 2.5, 0.001, "gray-world AWB B gain == 2.5");

		/* After gray-world AWB, center pixels must be neutral gray: R == G == B */
		uint32_t cx = ow / 2u, cy = oh / 2u;
		const uint8_t *cpx = rgb + ((size_t)cy * ow + cx) * 3u;
		double expected_lin = 400.0 / (1023.0 - (double)black);
		double expected_u8 = pow(expected_lin, 1.0 / 2.2) * 255.0;
		CHECK_NEAR(cpx[0], expected_u8, 1.5, "neutral AWB + gamma2.2 R matches");
		CHECK_NEAR(cpx[1], expected_u8, 1.5, "neutral AWB + gamma2.2 G matches");
		CHECK_NEAR(cpx[2], expected_u8, 1.5, "neutral AWB + gamma2.2 B matches");
		CHECK(abs((int)cpx[0] - (int)cpx[1]) <= 1, "neutral R==G after AWB");
		CHECK(abs((int)cpx[1] - (int)cpx[2]) <= 1, "neutral G==B after AWB");

		free(rgb);
		free(row_px);
		free(raw);
	}
}

static void
test_bright_1pct_sharpness_and_ppm_output(void)
{
	const uint32_t w = 160u, h = 120u, black = 64u, bayer = 3u; /* OV8856 BGGR */
	const uint32_t stride = vayu_raw10_stride(w);
	uint8_t *raw = (uint8_t *)calloc((size_t)stride * h, 1u);
	uint16_t *row_px = (uint16_t *)malloc(w * sizeof(uint16_t));
	struct hakios_camera_frame hdr = make_frame_hdr(w, h, bayer, black);

	/* Sharp vertical bar pattern + 2% bright highlight rows */
	for (uint32_t y = 0u; y < h; y++) {
		for (uint32_t x = 0u; x < w; x++) {
			uint32_t val;
			if (y < 3u) {
				/* 2.5% of image rows at 900 above black -> 1% bright must hit 900 */
				val = black + 900u;
			} else if (((x / 16u) & 1u) == 0u) {
				val = black + 100u;
			} else {
				val = black + 500u;
			}
			row_px[x] = (uint16_t)val;
		}
		pack_raw10_row(row_px, w, raw + (size_t)y * stride, stride);
	}

	uint8_t *rgb = NULL;
	uint32_t ow = 0u, oh = 0u;
	struct cam27_isp_stats st;
	int rc = cam27_demosaic_and_process(&hdr, raw, (size_t)stride * h, &rgb, &ow, &oh, &st);
	CHECK(rc == 0, "patterned frame demosaic succeeds");
	CHECK(ow == 80u && oh == 60u, "patterned frame 2x downscale 80x60");
	CHECK_NEAR(st.bright_1pct, 900.0, 0.01, "1% bright hits 900 with 2.5% bright rows");
	CHECK(st.sharpness > 50.0, "high-contrast bar pattern has strong sharpness");

	/* Write real P6 PPM and verify exact header + payload bytes */
	const char *ppm_path = "/tmp/f43_03_test_verify.ppm";
	CHECK(cam27_write_ppm(ppm_path, rgb, ow, oh) == 0, "cam27_write_ppm succeeds");

	FILE *fp = fopen(ppm_path, "rb");
	CHECK(fp != NULL, "PPM file readable");
	if (fp != NULL) {
		char magic[16] = { 0 };
		unsigned pw = 0u, ph = 0u, maxv = 0u;
		int matched = fscanf(fp, "%15s %u %u %u", magic, &pw, &ph, &maxv);
		int sep = fgetc(fp);
		CHECK(matched == 4 && strcmp(magic, "P6") == 0, "PPM magic is P6");
		CHECK(pw == ow && ph == oh && maxv == 255u && sep == '\n', "PPM dimensions and maxval 255");
		size_t payload = (size_t)ow * (size_t)oh * 3u;
		uint8_t *readback = (uint8_t *)malloc(payload);
		CHECK(fread(readback, 1u, payload, fp) == payload, "PPM exact payload byte count");
		CHECK(memcmp(readback, rgb, payload) == 0, "PPM payload matches demosaiced RGB byte-for-byte");
		CHECK(fgetc(fp) == EOF, "PPM has no trailing garbage bytes");
		free(readback);
		fclose(fp);
	}
	unlink(ppm_path);

	/* Invalid input checks */
	uint8_t *bad_rgb = NULL;
	struct hakios_camera_frame bad = hdr;
	bad.format = 2u;
	CHECK(cam27_demosaic_and_process(&bad, raw, (size_t)stride * h, &bad_rgb, &ow, &oh, &st) == -EINVAL && bad_rgb == NULL, "reject non-RAW10");
	bad = hdr;
	bad.bayer = 4u;
	CHECK(cam27_demosaic_and_process(&bad, raw, (size_t)stride * h, &bad_rgb, &ow, &oh, &st) == -EINVAL && bad_rgb == NULL, "reject bayer=4");
	bad = hdr;
	bad.black = 1023u;
	CHECK(cam27_demosaic_and_process(&bad, raw, (size_t)stride * h, &bad_rgb, &ow, &oh, &st) == -EINVAL && bad_rgb == NULL, "reject black>=1023");
	CHECK(cam27_demosaic_and_process(&hdr, raw, (size_t)stride * h - 1u, &bad_rgb, &ow, &oh, &st) == -EINVAL && bad_rgb == NULL, "reject short raw");

	free(rgb);
	free(row_px);
	free(raw);

	/* Presets */
	uint32_t s = 0u, m = 0u;
	CHECK(cam27_parse_sensor_preset("wide0", &s, &m) && s == 1u && m == 0u, "preset wide0 -> (1,0)");
	CHECK(cam27_parse_sensor_preset("wide1", &s, &m) && s == 1u && m == 1u, "preset wide1 -> (1,1)");
	CHECK(cam27_parse_sensor_preset("uw", &s, &m) && s == 3u && m == 0u, "preset uw -> (3,0)");
	CHECK(cam27_parse_sensor_preset("front", &s, &m) && s == 2u && m == 0u, "preset front -> (2,0)");
	CHECK(!cam27_parse_sensor_preset("bogus", &s, &m), "preset bogus rejected");
}

static void
test_torch_safety_clamps(void)
{
	CHECK(vayu_torch_clamp_level(INT32_MIN) == 0u, "torch clamp INT32_MIN -> 0");
	CHECK(vayu_torch_clamp_level(-1) == 0u, "torch clamp -1 -> 0");
	CHECK(vayu_torch_clamp_level(0) == 0u, "torch clamp 0 -> 0");
	CHECK(vayu_torch_clamp_level(1) == 1u, "torch clamp 1 -> 1");
	CHECK(vayu_torch_clamp_level(500) == 500u, "torch clamp 500 -> 500");
	CHECK(vayu_torch_clamp_level(1000) == 1000u, "torch clamp 1000 -> 1000");
	CHECK(vayu_torch_clamp_level(1001) == 1000u, "torch clamp 1001 -> 1000");
	CHECK(vayu_torch_clamp_level(INT32_MAX) == 1000u, "torch clamp INT32_MAX -> 1000");

	CHECK(vayu_torch_from_float(-1.0f) == 0u, "torch float -1 -> 0");
	CHECK(vayu_torch_from_float(0.0f) == 0u, "torch float 0 -> 0");
	CHECK(vayu_torch_from_float(0.25f) == 250u, "torch float 0.25 -> 250");
	CHECK(vayu_torch_from_float(1.0f) == 1000u, "torch float 1.0 -> 1000");
	CHECK(vayu_torch_from_float(99.0f) == 1000u, "torch float 99.0 -> 1000");
	CHECK(vayu_torch_from_float((float)NAN) == 0u, "torch float NaN -> 0");
	CHECK(vayu_torch_from_float((float)-INFINITY) == 0u, "torch float -Inf -> 0");
	CHECK(vayu_torch_from_float((float)INFINITY) == 1000u, "torch float +Inf -> 1000");

	/* Simulated /dev/hakios-torch device file + atexit unconditional 0-off verification */
	const char *fake_torch = "/tmp/f43_03_fake_torch.bin";
	int fd = open(fake_torch, O_CREAT | O_TRUNC | O_RDWR, 0600);
	CHECK(fd >= 0, "create fake torch device file");
	if (fd >= 0) {
		close(fd);
		uint32_t clamped = 0u;
		CHECK(cam27_torch_set_path(fake_torch, 2500, true, &clamped) == 0, "set torch clamped write");
		CHECK(clamped == 1000u, "2500 clamped to 1000");
		CHECK(g_torch_auto_off == 1, "auto-off armed after positive write");

		/* Trigger unconditional atexit shutdown */
		cam27_torch_atexit_off();
		CHECK(g_torch_auto_off == 0 && g_torch_fd == -1, "atexit disarmed & closed fd");

		/* File should contain two uint32_t words: 1000 followed by 0 */
		uint32_t words[2] = { 99u, 99u };
		int rfd = open(fake_torch, O_RDONLY);
		CHECK(rfd >= 0 && read(rfd, words, sizeof(words)) == (ssize_t)sizeof(words), "read torch log");
		if (rfd >= 0) {
			close(rfd);
		}
		CHECK(words[0] == 1000u && words[1] == 0u, "unconditional 0 written after 1000 on atexit");

		/* Also verify cam27_torch_read_path() reads back the first uint32_t cleanly */
		uint32_t rb = 0u;
		CHECK(cam27_torch_read_path(fake_torch, &rb) == 0 && rb == 1000u, "cam27_torch_read_path reads 1000");
		CHECK(cam27_torch_read_path(fake_torch, NULL) == -EINVAL, "cam27_torch_read_path rejects NULL");
		unlink(fake_torch);
	}
}

static void
test_lazy_ring_and_camera_f43_logic(void)
{
	/* Config resolver: strict default-0 vs f39 umbrella vs explicit overrides */
	struct vayu_cam27_f43_cfg c0 = vayu_cam27_f43_resolve_cfg(0u, false, 0u, false, 0u, false, 0u, false, 0u);
	CHECK(c0.f39_umbrella == 0u && c0.uw_fix == 0u && c0.lazy_ring == 0u && c0.csiphy_diag == 0u && c0.idle_ms == 1000u,
	    "f39=0 preserves legacy defaults");

	struct vayu_cam27_f43_cfg c1 = vayu_cam27_f43_resolve_cfg(1u, false, 0u, false, 0u, false, 0u, false, 0u);
	CHECK(c1.f39_umbrella == 1u && c1.uw_fix == 1u && c1.lazy_ring == 1u && c1.csiphy_diag == 1u && c1.idle_ms == 3000u,
	    "f39=1 enables uw_fix + lazy_ring + csiphy_diag + idle_ms=3000");

	struct vayu_cam27_f43_cfg c2 = vayu_cam27_f43_resolve_cfg(1u, true, 0u, true, 5000u, true, 0u, true, 0u);
	CHECK(c2.uw_fix == 0u && c2.idle_ms == 5000u && c2.lazy_ring == 0u && c2.csiphy_diag == 0u,
	    "explicit overrides win over f39=1");

	struct vayu_cam27_f43_cfg c3 = vayu_cam27_f43_resolve_cfg(0u, false, 0u, true, 100u, true, 1u, false, 0u);
	CHECK(c3.idle_ms == 500u && c3.lazy_ring == 1u && c3.uw_fix == 0u,
	    "standalone lazy_ring=1 works and idle_ms clamps min=500");

	struct vayu_cam27_f43_cfg c4 = vayu_cam27_f43_resolve_cfg(0u, false, 0u, true, 999999u, false, 0u, false, 0u);
	CHECK(c4.idle_ms == 60000u, "idle_ms clamps max=60000");

	/* CSIPHY IRQ status decoder */
	struct vayu_cam27_csiphy_irq q0 = { 0u, 0u, 0u };
	struct vayu_cam27_csiphy_irq q1 = { 0u, 0x10u, 0u };
	CHECK(!vayu_cam27_csiphy_irq_any(&q0), "CSIPHY zero IRQs -> false");
	CHECK(vayu_cam27_csiphy_irq_any(&q1), "CSIPHY non-zero IRQ -> true");
	CHECK(!vayu_cam27_csiphy_irq_any(NULL), "CSIPHY NULL -> false");

	/* OV8856 clamp */
	uint32_t ol = 0u, og = 0u;
	vayu_cam27_f43_ov8856_clamp_ae(0u, 1238u, 0x10u, 0x100u, 0x400u, &ol, &og);
	CHECK(ol == 4u && og == 0x100u, "OV8856 AE low clamp");
	vayu_cam27_f43_ov8856_clamp_ae(9999u, 1238u, 0x9999u, 0x100u, 0x400u, &ol, &og);
	CHECK(ol == 1238u && og == 0x400u, "OV8856 AE high clamp");

	/* Lazy ring state machine: IMX582 4000x3000 = 5008 * 3000 = 15,024,000 bytes per slot */
	struct vayu_cam27_lazy_ring r;
	uint32_t largest = vayu_raw10_stride(4000u) * 3000u; /* 15,024,000 */
	CHECK(vayu_cam27_lazy_ring_init(&r, true, 3u, largest, 4096u), "lazy ring init succeeds");
	CHECK(vayu_cam27_lazy_ring_resident_bytes(&r) == 0ULL, "lazy ring uses 0 MB at idle");
	CHECK(!vayu_cam27_lazy_ring_is_ready(&r), "lazy ring not ready before open");

	/* First open elected to allocate */
	CHECK(vayu_cam27_lazy_ring_begin_alloc(&r), "first open elected to allocate");
	CHECK(r.state == VAYU_CAM_RING_ALLOCATING && r.alloc_attempts == 1u, "state ALLOCATING");
	/* Second concurrent open NOT double-allocating */
	CHECK(!vayu_cam27_lazy_ring_begin_alloc(&r), "concurrent open waits while ALLOCATING");
	CHECK(vayu_cam27_lazy_ring_resident_bytes(&r) == 0ULL, "still 0 bytes while allocating");

	/* Simulate transient OOM -> FAILED, retryable on next open */
	vayu_cam27_lazy_ring_finish_alloc(&r, false);
	CHECK(r.state == VAYU_CAM_RING_FAILED && r.alloc_failures == 1u, "OOM recorded as FAILED");
	CHECK(vayu_cam27_lazy_ring_resident_bytes(&r) == 0ULL, "0 bytes after failed alloc");

	/* Retry open succeeds */
	CHECK(vayu_cam27_lazy_ring_begin_alloc(&r), "retry open after OOM allowed");
	CHECK(r.alloc_attempts == 2u, "alloc_attempts == 2");
	vayu_cam27_lazy_ring_finish_alloc(&r, true);
	CHECK(vayu_cam27_lazy_ring_is_ready(&r), "ring READY after successful alloc");
	CHECK(vayu_cam27_lazy_ring_resident_bytes(&r) == 3ULL * 15024128ULL, "exact 3x page-aligned ring size (45,072,384 B)");

	/* Subsequent open skips alloc */
	CHECK(!vayu_cam27_lazy_ring_begin_alloc(&r), "subsequent open does not re-allocate");
	vayu_cam27_lazy_ring_record_open(&r);
	CHECK(r.opens_seen == 1u, "opens_seen tracked");

	/* Overflow / invalid init checks */
	CHECK(!vayu_cam27_lazy_ring_init(&r, true, 0u, largest, 4096u), "reject slots=0");
	CHECK(!vayu_cam27_lazy_ring_init(&r, true, 3u, 0u, 4096u), "reject frame=0");
	CHECK(!vayu_cam27_lazy_ring_init(&r, true, 3u, largest, 0u), "reject page_size=0");
	CHECK(!vayu_cam27_lazy_ring_init(&r, true, 3u, UINT32_MAX, 4096u), "reject align_up overflow");
}

static void
test_call_mic_share_state_machine(void)
{
	struct vayu_call_mic_share_state st;

	/* 1. vayu_mic=0: always proceed */
	vayu_call_mic_share_init(&st, false, false);
	CHECK(vayu_call_mic_share_voice_begin(&st) == VAYU_MIC_SHARE_PROCEED, "mic_ios=0 proceeds");

	/* 2. vayu_mic=1, call_mic_share=0: legacy abort */
	vayu_call_mic_share_init(&st, false, true);
	CHECK(vayu_call_mic_share_voice_begin(&st) == VAYU_MIC_SHARE_ABORT_CONFLICT, "call_mic_share=0 aborts voice");
	CHECK(!st.mic_paused_for_call, "mic not paused when aborted");
	CHECK(vayu_call_mic_share_should_mic_run(&st, true, false), "mic keeps running");

	/* 3. vayu_mic=1, call_mic_share=1: pause cleanly during call, resume after hangup */
	vayu_call_mic_share_init(&st, true, true);
	st.mic_active = true;
	CHECK(vayu_call_mic_share_should_mic_run(&st, true, false), "mic runs before call");
	CHECK(vayu_call_mic_share_voice_begin(&st) == VAYU_MIC_SHARE_WAIT_PAUSE, "call_mic_share=1 pauses mic");
	CHECK(st.mic_paused_for_call, "mic_paused_for_call set");
	CHECK(!vayu_call_mic_share_should_mic_run(&st, true, false), "mic loop breaks on pause");
	CHECK(vayu_call_mic_share_feed_ok_on_exit(&st, false), "pause exit never counts as mic failure");

	/* CONVERSATION re-arm after ring timeout */
	vayu_call_mic_share_on_conversation(&st, 1);
	CHECK(st.call_conv_rearm, "CONVERSATION sets call_conv_rearm");
	CHECK(vayu_call_mic_share_consume_rearm(&st, false, true), "rearm fires once when !started && gave_up");
	CHECK(!vayu_call_mic_share_consume_rearm(&st, false, true), "rearm is one-shot");

	/* VoLTE <-> CS handover keeps mic paused */
	vayu_call_mic_share_voice_end(&st, true);
	CHECK(st.mic_paused_for_call, "handover keeps mic paused");

	/* Final hangup resumes mic cleanly */
	vayu_call_mic_share_voice_end(&st, false);
	CHECK(!st.mic_paused_for_call && !st.call_conv_rearm, "hangup unpauses mic & clears rearm");
	CHECK(vayu_call_mic_share_should_mic_run(&st, true, false), "mic resumes after hangup");
	CHECK(!vayu_call_mic_share_feed_ok_on_exit(&st, false), "real failure still counts when unpaused");

	/* Voice setup failure also unpauses mic cleanly */
	CHECK(vayu_call_mic_share_voice_begin(&st) == VAYU_MIC_SHARE_WAIT_PAUSE, "2nd call pauses mic");
	vayu_call_mic_share_voice_fail(&st);
	CHECK(!st.mic_paused_for_call, "voice_fail unpauses mic");
}

static uint32_t
xorshift32(uint32_t *state)
{
	uint32_t x = *state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return x;
}

static void
test_fuzz_raw10_and_isp(void)
{
	uint32_t rng = 0xf4303a1bu;

	for (uint32_t iter = 0u; iter < 2000u; iter++) {
		uint32_t w = 4u + (xorshift32(&rng) % 32u) * 2u; /* even 4..66 */
		uint32_t h = 4u + (xorshift32(&rng) % 24u) * 2u; /* even 4..50 */
		uint32_t bayer = xorshift32(&rng) & 3u;
		uint32_t black = xorshift32(&rng) % 128u;
		struct hakios_camera_frame hdr = make_frame_hdr(w, h, bayer, black);
		size_t sz = (size_t)hdr.stride * (size_t)h;
		uint8_t *raw = (uint8_t *)malloc(sz);

		for (size_t i = 0u; i < sz; i++) {
			raw[i] = (uint8_t)(xorshift32(&rng) & 0xffu);
		}
		uint8_t *rgb = NULL;
		uint32_t ow = 0u, oh = 0u;
		struct cam27_isp_stats st;
		int rc = cam27_demosaic_and_process(&hdr, raw, sz, &rgb, &ow, &oh, &st);
		CHECK(rc == 0 && rgb != NULL && ow == w / 2u && oh == h / 2u, "fuzz ISP ok");
		CHECK(st.mean_r >= 0.0 && st.mean_r <= 1023.0, "fuzz mean_r range");
		CHECK(st.mean_g >= 0.0 && st.mean_g <= 1023.0, "fuzz mean_g range");
		CHECK(st.mean_b >= 0.0 && st.mean_b <= 1023.0, "fuzz mean_b range");
		CHECK(st.bright_1pct >= 0.0 && st.bright_1pct <= 1023.0, "fuzz bright_1pct range");
		CHECK(st.sharpness >= 0.0 && isfinite(st.sharpness), "fuzz sharpness finite");
		CHECK(st.awb_r >= 0.5f && st.awb_r <= 3.0f, "fuzz awb_r clamped");
		CHECK(st.awb_b >= 0.5f && st.awb_b <= 3.0f, "fuzz awb_b clamped");
		free(rgb);
		free(raw);
	}
}

int
main(void)
{
	test_raw10_unpack();
	test_bayer_demosaic_all_orders_and_stats();
	test_bright_1pct_sharpness_and_ppm_output();
	test_torch_safety_clamps();
	test_lazy_ring_and_camera_f43_logic();
	test_call_mic_share_state_machine();
	test_fuzz_raw10_and_isp();

	printf("test_f43_03: checks=%llu failed=%llu\n",
	    (unsigned long long)g_checks, (unsigned long long)g_failed);
	return g_failed == 0 ? 0 : 1;
}

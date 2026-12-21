/*
 * test_p7w3_06_camera_isp.c
 *
 * Host & AArch64 NEON C11 ASan/UBSan verification suite (100+ assertions) for
 * P7W3-06: Meizu PRO 7 ARMv8.0-A Camera ISP, Dual-IMX386 RGB+Mono Fusion,
 * Rear-AMOLED Live Selfie SHM ABI (P7-05 compatible), and RT5081 Flash-Sync.
 *
 * When compiled on AArch64 (with __ARM_NEON), also directly cross-validates
 * every ARMv8.0-A NEON kernel against its scalar fallback for 100% bit-exactness
 * (NEON == scalar).
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pro7_camera_isp_logic.h"

/* Exact P7-05 meizu_rear_iosd.c reader struct replicated for binary ABI cross-check */
typedef struct {
	uint32_t magic;
	uint32_t seq;
	uint32_t fmt;
	uint16_t width;
	uint16_t height;
	uint32_t stride0;
	uint32_t stride1;
	uint32_t plane0_off;
	uint32_t plane1_off;
	uint32_t total_size;
	uint32_t reserved;
} p7_05_reader_shm_hdr_t;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

static pro7_isp_line_scratch_t g_scratch;

static uint32_t
rng_next(uint32_t *st)
{
	uint32_t x = *st;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*st = x;
	return x;
}

/* Zero-mean approximate Gaussian noise via sum of 6 uniform samples (Irwin-Hall) */
static double
rng_gaussian(uint32_t *st, double sigma)
{
	double acc = 0.0;
	for (int i = 0; i < 6; i++) {
		acc += ((double)(rng_next(st) & 0xFFFFU) / 65535.0) - 0.5;
	}
	/* Variance of 6 * U(-0.5, 0.5) is 6 / 12 = 0.5 -> std = sqrt(0.5) */
	return acc * (sigma * 1.4142135623730951);
}

static uint64_t
now_us(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0ULL;
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

/* ----------------------------------------------------------------------------
 * Test 1: Kernel & P7-05 Binary ABI Contracts
 * ---------------------------------------------------------------------------- */
static void
test_abi_contracts(void)
{
	CHECK(sizeof(pro7_hakios_camera_frame_t) == 120U, "RWFRAME1 header size == 120 B");
	CHECK(offsetof(pro7_hakios_camera_frame_t, magic) == 0U, "RWFRAME1 magic offset 0");
	CHECK(offsetof(pro7_hakios_camera_frame_t, header_bytes) == 8U, "RWFRAME1 header_bytes offset 8");
	CHECK(offsetof(pro7_hakios_camera_frame_t, width) == 12U, "RWFRAME1 width offset 12");
	CHECK(offsetof(pro7_hakios_camera_frame_t, bayer) == 28U, "RWFRAME1 bayer offset 28");
	CHECK(offsetof(pro7_hakios_camera_frame_t, black) == 32U, "RWFRAME1 black offset 32");
	CHECK(offsetof(pro7_hakios_camera_frame_t, sequence) == 40U, "RWFRAME1 sequence offset 40");
	CHECK(offsetof(pro7_hakios_camera_frame_t, sensor) == 92U, "RWFRAME1 sensor offset 92");
	CHECK(offsetof(pro7_hakios_camera_frame_t, reserved) == 104U, "RWFRAME1 reserved offset 104");

	CHECK(sizeof(meizu_rear_selfie_shm_t) == sizeof(p7_05_reader_shm_hdr_t),
	      "meizu_rear_selfie_shm_t size matches P7-05 meizu_selfie_shm_hdr_t");
	CHECK(sizeof(meizu_rear_selfie_shm_t) == 40U, "SHM header size == 40 B");
	CHECK(offsetof(meizu_rear_selfie_shm_t, magic) == offsetof(p7_05_reader_shm_hdr_t, magic), "SHM magic offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, seq) == offsetof(p7_05_reader_shm_hdr_t, seq), "SHM seq offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, fmt) == offsetof(p7_05_reader_shm_hdr_t, fmt), "SHM fmt offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, width) == offsetof(p7_05_reader_shm_hdr_t, width), "SHM width offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, height) == offsetof(p7_05_reader_shm_hdr_t, height), "SHM height offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, stride0) == offsetof(p7_05_reader_shm_hdr_t, stride0), "SHM stride0 offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, stride1) == offsetof(p7_05_reader_shm_hdr_t, stride1), "SHM stride1 offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, plane0_off) == offsetof(p7_05_reader_shm_hdr_t, plane0_off), "SHM plane0_off offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, plane1_off) == offsetof(p7_05_reader_shm_hdr_t, plane1_off), "SHM plane1_off offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, total_size) == offsetof(p7_05_reader_shm_hdr_t, total_size), "SHM total_size offset");
	CHECK(offsetof(meizu_rear_selfie_shm_t, reserved) == offsetof(p7_05_reader_shm_hdr_t, reserved), "SHM reserved offset");

	CHECK(PRO7_CV_PIXEL_FORMAT_420F == 0x34323066U, "iOS FourCC '420f' matches kCVPixelFormatType_420YpCbCr8BiPlanarFullRange");
	CHECK(PRO7_SELFIE_SHM_MAGIC == 0x4D5A5346U, "SHM magic == 'MZSF'");

	pro7_hakios_camera_frame_t f;
	memset(&f, 0, sizeof(f));
	memcpy(f.magic, PRO7_HAKIOS_CAMERA_MAGIC, 8U);
	f.header_bytes = (uint32_t)sizeof(f);
	f.width = 2016U;
	f.height = 1508U;
	f.stride = pro7_raw10_line_bytes(f.width);
	f.format = PRO7_HAKIOS_FRAME_FMT_RAW10;
	f.bayer = PRO7_BAYER_RGGB;
	f.black = PRO7_IMX386_BLACK_LEVEL;
	CHECK(pro7_validate_rwframe_hdr(&f), "Valid IMX386 RWFRAME1 header passes validation");

	f.magic[0] = 'X';
	CHECK(!pro7_validate_rwframe_hdr(&f), "Corrupt magic rejected");
	f.magic[0] = 'R';
	f.width = 2014U; /* not multiple of 4 */
	CHECK(!pro7_validate_rwframe_hdr(&f), "Non-multiple-of-4 width rejected");
	f.width = 2016U;
	f.stride = 100U;
	CHECK(!pro7_validate_rwframe_hdr(&f), "Undersized stride rejected");
}

/* ----------------------------------------------------------------------------
 * Test 2: MIPI RAW10 Unpack Bit-Exactness + Black-Level Subtraction
 * ---------------------------------------------------------------------------- */
static void
test_raw10_unpack(void)
{
	static const uint32_t widths[6] = { 4U, 12U, 16U, 20U, 68U, 256U };
	uint32_t rng = 0x12345678U;

	/* Boundary 10-bit values round-trip with black=0 and black=64 */
	uint16_t edge_in[16] = {
		0U, 1U, 2U, 3U, 63U, 64U, 65U, 128U,
		255U, 256U, 511U, 512U, 1020U, 1021U, 1022U, 1023U
	};
	uint8_t packed20[20];
	uint16_t out0[16], out64[16];
	CHECK(pro7_raw10_pack_line(edge_in, 16U, packed20), "Pack 16 boundary 10-bit pixels");
	CHECK(pro7_raw10_unpack_line(packed20, 16U, 0U, out0), "Unpack boundary pixels black=0");
	CHECK(memcmp(edge_in, out0, sizeof(edge_in)) == 0, "RAW10 pack->unpack bit-exact for all 10-bit boundaries");

	CHECK(pro7_raw10_unpack_line(packed20, 16U, 64U, out64), "Unpack boundary pixels black=64");
	CHECK(out64[0] == 0U && out64[4] == 0U && out64[5] == 0U, "Values <= 64 clamp cleanly to 0");
	CHECK(out64[6] == 1U, "65 - 64 == 1");
	CHECK(out64[15] == 959U, "1023 - 64 == 959");

	for (size_t wi = 0U; wi < 6U; wi++) {
		uint32_t w = widths[wi];
		uint16_t src[256], dst_sc[256], dst_fn[256];
		uint8_t raw[320];
		for (uint32_t x = 0U; x < w; x++) {
			src[x] = (uint16_t)(rng_next(&rng) & 0x03FFU);
		}
		CHECK(pro7_raw10_pack_line(src, w, raw), "RAW10 pack arbitrary width");
		CHECK(pro7_raw10_unpack_line_scalar(raw, w, PRO7_IMX386_BLACK_LEVEL, dst_sc), "RAW10 scalar unpack");
		CHECK(pro7_raw10_unpack_line(raw, w, PRO7_IMX386_BLACK_LEVEL, dst_fn), "RAW10 dispatch unpack");
		CHECK(memcmp(dst_sc, dst_fn, (size_t)w * sizeof(uint16_t)) == 0,
		      "RAW10 NEON/dispatch == scalar bit-exact");

		bool ok = true;
		for (uint32_t x = 0U; x < w; x++) {
			uint16_t exp = (src[x] > 64U) ? (uint16_t)(src[x] - 64U) : 0U;
			if (dst_fn[x] != exp) ok = false;
		}
		CHECK(ok, "Every unpacked pixel matches (raw10 - 64) clamped to 0");
	}
}

/* ----------------------------------------------------------------------------
 * Test 3: All 4 Bayer Patterns + Edge-Aware Green Demosaic (NEON == Scalar)
 * ---------------------------------------------------------------------------- */
static void
fill_bayer_solid(uint16_t *plane, uint32_t w, uint32_t h, uint32_t bayer,
                 uint16_t r_val, uint16_t g_val, uint16_t b_val)
{
	for (uint32_t y = 0U; y < h; y++) {
		bool row_r = pro7_bayer_row_is_r(bayer, y);
		bool even_ch = pro7_bayer_even_col_is_chroma(bayer, y);
		for (uint32_t x = 0U; x < w; x++) {
			bool is_ch = (((x & 1U) == 0U) == even_ch);
			uint16_t v = is_ch ? (row_r ? r_val : b_val) : g_val;
			plane[y * w + x] = v;
		}
	}
}

static void
test_bayer_demosaic_all4(void)
{
	const uint32_t W = 40U, H = 20U;
	uint16_t bayer_buf[40 * 20];
	uint16_t r_sc[40], g_sc[40], b_sc[40];
	uint16_t r_fn[40], g_fn[40], b_fn[40];

	for (uint32_t pat = 0U; pat < 4U; pat++) {
		/* Pure color with distinct R=700, G=420, B=180 */
		fill_bayer_solid(bayer_buf, W, H, pat, 700U, 420U, 180U);
		bool exact_all = true;
		bool neon_eq_scalar = true;
		for (uint32_t y = 0U; y < H; y++) {
			const uint16_t *cur = bayer_buf + y * W;
			const uint16_t *up  = (y > 0U) ? (bayer_buf + (y - 1U) * W) : (bayer_buf + W);
			const uint16_t *dn  = (y + 1U < H) ? (bayer_buf + (y + 1U) * W) : (bayer_buf + (H - 2U) * W);

			pro7_demosaic_row_scalar(up, cur, dn, W, y, pat, r_sc, g_sc, b_sc);
			pro7_demosaic_row(up, cur, dn, W, y, pat, r_fn, g_fn, b_fn);

			if (memcmp(r_sc, r_fn, sizeof(r_sc)) != 0 ||
			    memcmp(g_sc, g_fn, sizeof(g_sc)) != 0 ||
			    memcmp(b_sc, b_fn, sizeof(b_sc)) != 0) {
				neon_eq_scalar = false;
			}
			for (uint32_t x = 0U; x < W; x++) {
				if (r_fn[x] != 700U || g_fn[x] != 420U || b_fn[x] != 180U) {
					exact_all = false;
				}
			}
		}
		CHECK(exact_all, "Bayer pattern recovers exact uniform (R=700,G=420,B=180) everywhere incl. borders");
		CHECK(neon_eq_scalar, "Bayer demosaic NEON/dispatch == scalar bit-exact");
	}

	/* Edge-aware green interpolation check: sharp horizontal edge (top dark 100, bottom bright 800) */
	for (uint32_t y = 0U; y < H; y++) {
		uint16_t val = (y < 10U) ? 100U : 800U;
		for (uint32_t x = 0U; x < W; x++) {
			bayer_buf[y * W + x] = val;
		}
	}
	/* On row y=10 (RGGB -> R at even x, G at odd x):
	 * At R site x=10: gl=800, gr=800 (dh=0); gu=100, gd=800 (dv=700).
	 * Edge-aware MUST pick horizontal gh=800, NOT vertical 450 or 4-way 625!
	 */
	pro7_demosaic_row(bayer_buf + 9U * W, bayer_buf + 10U * W, bayer_buf + 11U * W,
	                  W, 10U, PRO7_BAYER_RGGB, r_fn, g_fn, b_fn);
	CHECK(g_fn[10] == 800U, "Edge-aware demosaic preserves sharp horizontal edge (G=800, zero zipper)");

	/* Sharp vertical edge (left dark 100, right bright 800) */
	for (uint32_t y = 0U; y < H; y++) {
		for (uint32_t x = 0U; x < W; x++) {
			bayer_buf[y * W + x] = (x < 20U) ? 100U : 800U;
		}
	}
	/* On row y=10, at R site x=20: gl=100, gr=800 (dh=700); gu=800, gd=800 (dv=0).
	 * Edge-aware MUST pick vertical gv=800!
	 */
	pro7_demosaic_row(bayer_buf + 9U * W, bayer_buf + 10U * W, bayer_buf + 11U * W,
	                  W, 10U, PRO7_BAYER_RGGB, r_fn, g_fn, b_fn);
	CHECK(g_fn[20] == 800U, "Edge-aware demosaic preserves sharp vertical edge (G=800, zero zipper)");

	/* Randomized stress test: NEON == scalar bit-exactness across all 4 patterns */
	uint32_t rng = 0xDEADBEEFU;
	for (uint32_t i = 0U; i < W * H; i++) {
		bayer_buf[i] = (uint16_t)(rng_next(&rng) % 960U);
	}
	for (uint32_t pat = 0U; pat < 4U; pat++) {
		bool eq = true;
		for (uint32_t y = 0U; y < H; y++) {
			const uint16_t *cur = bayer_buf + y * W;
			const uint16_t *up  = (y > 0U) ? (bayer_buf + (y - 1U) * W) : (bayer_buf + W);
			const uint16_t *dn  = (y + 1U < H) ? (bayer_buf + (y + 1U) * W) : (bayer_buf + (H - 2U) * W);
			pro7_demosaic_row_scalar(up, cur, dn, W, y, pat, r_sc, g_sc, b_sc);
			pro7_demosaic_row(up, cur, dn, W, y, pat, r_fn, g_fn, b_fn);
			if (memcmp(r_sc, r_fn, sizeof(r_sc)) != 0 ||
			    memcmp(g_sc, g_fn, sizeof(g_sc)) != 0 ||
			    memcmp(b_sc, b_fn, sizeof(b_sc)) != 0) {
				eq = false;
			}
		}
		CHECK(eq, "Random noise Bayer demosaic NEON == scalar bit-exact");
	}
}

/* ----------------------------------------------------------------------------
 * Test 4: Gray-World AWB, 3x3 CCM Neutrality, sRGB Gamma LUT, BT.601 NV12
 * ---------------------------------------------------------------------------- */
static void
test_awb_ccm_gamma_nv12(void)
{
	/* 256-entry sRGB gamma LUT checks */
	const uint8_t *lut = pro7_srgb_gamma_lut256();
	CHECK(lut[0] == 0U, "sRGB LUT[0] == 0");
	CHECK(lut[255] == 255U, "sRGB LUT[255] == 255");
	CHECK(lut[128] >= 186U && lut[128] <= 190U, "sRGB LUT[128] ~= 188 (sRGB OETF mid-gray)");
	bool mono_inc = true;
	for (int i = 0; i < 255; i++) {
		if (lut[i] > lut[i + 1]) mono_inc = false;
	}
	CHECK(mono_inc, "sRGB LUT is strictly monotonic non-decreasing");

	/* CCM row sum neutrality (must equal 256 for zero neutral gray color cast) */
	pro7_ccm_q8_t ccms[3] = {
		pro7_ccm_imx386_d65(),
		pro7_ccm_s5k3p8sp_d65(),
		pro7_ccm_identity()
	};
	for (int c = 0; c < 3; c++) {
		int r0 = ccms[c].m[0] + ccms[c].m[1] + ccms[c].m[2];
		int r1 = ccms[c].m[3] + ccms[c].m[4] + ccms[c].m[5];
		int r2 = ccms[c].m[6] + ccms[c].m[7] + ccms[c].m[8];
		CHECK(r0 == 256 && r1 == 256 && r2 == 256, "CCM row sums strictly == 256");
	}

	/* Gray-World AWB neutralization on warm-tinted gray RAW10 frame */
	const uint32_t W = 64U, H = 32U;
	uint32_t stride = pro7_raw10_line_bytes(W);
	uint8_t raw[80 * 32];
	uint16_t line[64];
	for (uint32_t y = 0U; y < H; y++) {
		for (uint32_t x = 0U; x < W; x++) {
			/* Warm illuminant: R=600, G=400, B=250 above black=64 */
			uint16_t sig = ((y & 1U) == 0U)
			             ? (((x & 1U) == 0U) ? 600U : 400U)
			             : (((x & 1U) == 0U) ? 400U : 250U);
			line[x] = (uint16_t)(PRO7_IMX386_BLACK_LEVEL + sig);
		}
		CHECK(pro7_raw10_pack_line(line, W, raw + y * stride), "Pack warm gray line");
	}

	pro7_isp_config_t cfg;
	pro7_isp_config_init_imx386(&cfg);
	uint8_t y_plane[64 * 32], uv_plane[64 * 16];
	CHECK(pro7_isp_raw10_to_nv12(raw, W, H, stride, PRO7_BAYER_RGGB, &cfg, &g_scratch,
	                             y_plane, W, uv_plane, W),
	      "Full ISP RAW10->NV12 on warm-tinted gray frame");

	/* Expect r_q8 ~= 400*256/600 = 171, b_q8 ~= 400*256/250 = 410 */
	CHECK(cfg.awb.r_q8 >= 168U && cfg.awb.r_q8 <= 174U, "Warm AWB lowers R gain (~171/256)");
	CHECK(cfg.awb.g_q8 == 256U, "AWB keeps G gain at unity (256)");
	CHECK(cfg.awb.b_q8 >= 406U && cfg.awb.b_q8 <= 414U, "Warm AWB raises B gain (~410/256)");
	CHECK(cfg.pixel_format == PRO7_CV_PIXEL_FORMAT_420F, "Output pixel format tagged '420f'");

	/* Output NV12 chroma MUST be neutral (Cb ~= 128, Cr ~= 128) */
	bool chroma_neutral = true;
	for (uint32_t i = 0U; i < (W * H) / 2U; i++) {
		int d = (int)uv_plane[i] - 128;
		if (d < -2 || d > 2) chroma_neutral = false;
	}
	CHECK(chroma_neutral, "AWB + IMX386 CCM neutralizes warm cast to |Cb-128|<=2, |Cr-128|<=2");

	/* Black frame fallback -> AWB unity & Y==0, Cb==128, Cr==128 */
	memset(raw, 0, sizeof(raw));
	pro7_isp_config_init_imx386(&cfg);
	CHECK(pro7_isp_raw10_to_nv12(raw, W, H, stride, PRO7_BAYER_RGGB, &cfg, &g_scratch,
	                             y_plane, W, uv_plane, W),
	      "Full ISP on black frame");
	CHECK(cfg.awb.r_q8 == 256U && cfg.awb.b_q8 == 256U, "Black frame AWB falls back to unity");
	CHECK(y_plane[0] == 0U && uv_plane[0] == 128U && uv_plane[1] == 128U,
	      "Black frame yields Y=0, Cb=128, Cr=128");

	/* BT.601 primary color sanity + NEON == scalar bit-exactness */
	uint8_t r0[32], g0[32], b0[32], r1[32], g1[32], b1[32];
	uint8_t y0_sc[32], y1_sc[32], uv_sc[32];
	uint8_t y0_fn[32], y1_fn[32], uv_fn[32];
	/* 0..1: black, 2..3: white, 4..5: red, 6..7: green, 8..9: blue, 10..31: random */
	uint32_t rng = 0xCAFEBABEU;
	const uint8_t primaries[5][3] = {
		{0,0,0}, {255,255,255}, {255,0,0}, {0,255,0}, {0,0,255}
	};
	for (uint32_t x = 0U; x < 32U; x++) {
		if (x < 10U) {
			uint32_t p = x >> 1;
			r0[x] = r1[x] = primaries[p][0];
			g0[x] = g1[x] = primaries[p][1];
			b0[x] = b1[x] = primaries[p][2];
		} else {
			r0[x] = (uint8_t)rng_next(&rng); g0[x] = (uint8_t)rng_next(&rng); b0[x] = (uint8_t)rng_next(&rng);
			r1[x] = (uint8_t)rng_next(&rng); g1[x] = (uint8_t)rng_next(&rng); b1[x] = (uint8_t)rng_next(&rng);
		}
	}
	pro7_rgb_rows_to_nv12_scalar(r0, g0, b0, r1, g1, b1, 32U, y0_sc, y1_sc, uv_sc);
	pro7_rgb_rows_to_nv12(r0, g0, b0, r1, g1, b1, 32U, y0_fn, y1_fn, uv_fn);
	CHECK(memcmp(y0_sc, y0_fn, 32U) == 0 && memcmp(y1_sc, y1_fn, 32U) == 0 && memcmp(uv_sc, uv_fn, 32U) == 0,
	      "BT.601 RGB->NV12 NEON == scalar bit-exact");
	CHECK(y0_fn[0] == 0U && uv_fn[0] == 128U && uv_fn[1] == 128U, "BT.601 black -> Y=0, Cb=128, Cr=128");
	CHECK(y0_fn[2] == 255U && uv_fn[2] == 128U && uv_fn[3] == 128U, "BT.601 white -> Y=255, Cb=128, Cr=128");
	CHECK(y0_fn[4] == 77U && uv_fn[4] < 90U && uv_fn[5] > 250U, "BT.601 pure red -> Y=77, low Cb, high Cr");
	CHECK(y0_fn[6] == 149U && uv_fn[6] < 50U && uv_fn[7] < 30U, "BT.601 pure green -> Y=149, low Cb, low Cr");
	CHECK(y0_fn[8] == 29U && uv_fn[8] > 250U && uv_fn[9] < 115U, "BT.601 pure blue -> Y=29, high Cb, low Cr");

	/* Color+CCM+Gamma row NEON == scalar bit-exactness on random 10-bit inputs */
	uint16_t lr[40], lg[40], lb[40];
	uint8_t cr_sc[40], cg_sc[40], cb_sc[40], cr_fn[40], cg_fn[40], cb_fn[40];
	for (uint32_t x = 0U; x < 40U; x++) {
		lr[x] = (uint16_t)(rng_next(&rng) % 1024U);
		lg[x] = (uint16_t)(rng_next(&rng) % 1024U);
		lb[x] = (uint16_t)(rng_next(&rng) % 1024U);
	}
	pro7_awb_gains_t awb = { 384U, 256U, 412U, 0U, 100U, 300U, 450U, 280U };
	pro7_ccm_q8_t ccm = pro7_ccm_imx386_d65();
	pro7_color_gamma_row_scalar(lr, lg, lb, 40U, &awb, &ccm, lut, cr_sc, cg_sc, cb_sc);
	pro7_color_gamma_row(lr, lg, lb, 40U, &awb, &ccm, lut, cr_fn, cg_fn, cb_fn);
	CHECK(memcmp(cr_sc, cr_fn, 40U) == 0 && memcmp(cg_sc, cg_fn, 40U) == 0 && memcmp(cb_sc, cb_fn, 40U) == 0,
	      "AWB+CCM+Gamma NEON == scalar bit-exact");
}

/* ----------------------------------------------------------------------------
 * Test 5: Dual-IMX386 RGB + Monochrome Luminance Fusion (+3..+6 dB SNR Gain!)
 * ---------------------------------------------------------------------------- */
static void
test_dual_imx386_fusion(void)
{
	const uint32_t W = 256U, H = 192U;
	const size_t y_sz = (size_t)W * (size_t)H;
	const size_t uv_sz = (size_t)W * (size_t)(H / 2U);

	uint8_t *gt_y    = (uint8_t *)calloc(1U, y_sz);
	uint8_t *rgb_y   = (uint8_t *)calloc(1U, y_sz);
	uint8_t *mono_y  = (uint8_t *)calloc(1U, y_sz);
	uint8_t *rgb_uv  = (uint8_t *)calloc(1U, uv_sz);
	uint8_t *out_y   = (uint8_t *)calloc(1U, y_sz);
	uint8_t *out_uv  = (uint8_t *)calloc(1U, uv_sz);
	uint8_t *sc_y    = (uint8_t *)calloc(1U, y_sz);
	uint8_t *sc_uv   = (uint8_t *)calloc(1U, uv_sz);
	CHECK(gt_y && rgb_y && mono_y && rgb_uv && out_y && out_uv && sc_y && sc_uv, "Allocated fusion test buffers");

	/* Synthetic low-light test chart: smooth mid-dark bands [56..112] + vivid color chroma */
	uint32_t rng = 0x77119933U;
	for (uint32_t y = 0U; y < H; y++) {
		for (uint32_t x = 0U; x < W; x++) {
			uint8_t clean = (uint8_t)(56U + ((x / 32U) * 6U) + ((y / 48U) * 4U));
			gt_y[y * W + x] = clean;

			/* Physical Dual-IMX386 noise model in low light:
			 * RGB (with Bayer CFA ~33% transmission): sigma = 16.0
			 * Mono (no CFA, ~3x photon flux): sigma = 16.0 / sqrt(3) ~= 9.24
			 */
			double nr = rng_gaussian(&rng, 16.0);
			double nm = rng_gaussian(&rng, 9.24);
			int vr = (int)llround((double)clean + nr);
			int vm = (int)llround((double)clean + nm);
			if (vr < 0) vr = 0; else if (vr > 255) vr = 255;
			if (vm < 0) vm = 0; else if (vm > 255) vm = 255;
			rgb_y[y * W + x]  = (uint8_t)vr;
			mono_y[y * W + x] = (uint8_t)vm;
		}
	}
	for (uint32_t y = 0U; y < H / 2U; y++) {
		for (uint32_t x = 0U; x < W; x += 2U) {
			rgb_uv[y * W + x]      = (uint8_t)(70U + (x & 0x7EU));  /* vivid Cb */
			rgb_uv[y * W + x + 1U] = (uint8_t)(190U - (y & 0x3FU)); /* vivid Cr */
		}
	}

	pro7_dual_fusion_cfg_t cfg_hi_iso, cfg_lo_iso;
	pro7_dual_fusion_stats_t st_hi = { 0 }, st_lo = { 0 }, st_sc = { 0 };
	pro7_dual_fusion_cfg_default(&cfg_hi_iso, 512U); /* 8x ISO800 low light */
	pro7_dual_fusion_cfg_default(&cfg_lo_iso, 64U);  /* 1x ISO100 bright */

	CHECK(pro7_dual_imx386_fuse_nv12(rgb_y, rgb_uv, W, W, mono_y, W, W, H,
	                                 &cfg_hi_iso, out_y, W, out_uv, W, &st_hi),
	      "Dual-IMX386 fusion high-ISO succeeds");
	CHECK(pro7_dual_imx386_fuse_nv12_scalar(rgb_y, rgb_uv, W, W, mono_y, W, W, H,
	                                        &cfg_hi_iso, sc_y, W, sc_uv, W, &st_sc),
	      "Dual-IMX386 scalar reference succeeds");
	CHECK(memcmp(out_y, sc_y, y_sz) == 0 && memcmp(out_uv, sc_uv, uv_sz) == 0,
	      "Dual-IMX386 fusion NEON == scalar bit-exact");
	CHECK(st_hi.parallax_clamped_px == st_sc.parallax_clamped_px,
	      "Dual-IMX386 parallax clamp count NEON == scalar exact");

	/* Zero chroma washout: UV plane strictly identical to RGB sensor */
	CHECK(memcmp(out_uv, rgb_uv, uv_sz) == 0, "Dual-IMX386 fusion preserves UV chroma 100% verbatim (zero washout)");

	/* Measure MSE & SNR gain (dB) on noisy low-light chart */
	double mse_rgb = 0.0, mse_fused = 0.0, sig_pow = 0.0;
	for (size_t i = 0U; i < y_sz; i++) {
		double g = (double)gt_y[i];
		double dr = (double)rgb_y[i] - g;
		double df = (double)out_y[i] - g;
		sig_pow   += g * g;
		mse_rgb   += dr * dr;
		mse_fused += df * df;
	}
	mse_rgb   /= (double)y_sz;
	mse_fused /= (double)y_sz;
	sig_pow   /= (double)y_sz;
	double snr_rgb_db   = 10.0 * log10(sig_pow / mse_rgb);
	double snr_fused_db = 10.0 * log10(sig_pow / mse_fused);
	double snr_gain_db  = snr_fused_db - snr_rgb_db;

	printf("  [Dual-IMX386 SNR] RGB=%.2f dB -> Fused=%.2f dB (gain = +%.2f dB, w_eff=%u/256)\n",
	       snr_rgb_db, snr_fused_db, snr_gain_db, st_hi.effective_weight_q8);
	CHECK(snr_gain_db > 3.0, "Dual-IMX386 RGB+Mono fusion achieves > +3.0 dB SNR gain");
	CHECK(snr_gain_db >= 4.5 && snr_gain_db <= 7.0, "Dual-IMX386 low-light SNR gain in physical +4.5..+7.0 dB window");

	/* Adaptive weight check: bright 1x scene gets lower mono weight than dark 8x scene */
	memset(sc_y, 200, y_sz);
	CHECK(pro7_dual_imx386_fuse_nv12(sc_y, rgb_uv, W, W, sc_y, W, W, H,
	                                 &cfg_lo_iso, out_y, W, out_uv, W, &st_lo),
	      "Dual-IMX386 bright 1x fusion succeeds");
	CHECK(st_hi.effective_weight_q8 > st_lo.effective_weight_q8,
	      "Adaptive fusion increases mono weight in low light / high ISO");

	/* Stereo parallax rejection guard: localized foreground object with |mono - rgb| = 150 */
	for (uint32_t y = 40U; y < 60U; y++) {
		for (uint32_t x = 40U; x < 60U; x++) {
			rgb_y[y * W + x]  = 50U;
			mono_y[y * W + x] = 200U; /* diff = 150 >= 2 * 48 -> must trust RGB strictly */
		}
	}
	CHECK(pro7_dual_imx386_fuse_nv12(rgb_y, rgb_uv, W, W, mono_y, W, W, H,
	                                 &cfg_hi_iso, out_y, W, out_uv, W, &st_hi),
	      "Parallax guard fusion succeeds");
	CHECK(st_hi.parallax_clamped_px >= 400U, "Parallax guard flags all 400 disparity pixels");
	bool zero_ghost = true;
	for (uint32_t y = 40U; y < 60U; y++) {
		for (uint32_t x = 40U; x < 60U; x++) {
			if (out_y[y * W + x] != 50U) zero_ghost = false;
		}
	}
	CHECK(zero_ghost, "Parallax guard eliminates double-edge ghosting (out_y == rgb_y == 50)");

	/* In-place fusion matches out-of-place bit-exact */
	memcpy(sc_y, rgb_y, y_sz);
	memcpy(sc_uv, rgb_uv, uv_sz);
	CHECK(pro7_dual_imx386_fuse_nv12(sc_y, sc_uv, W, W, mono_y, W, W, H,
	                                 &cfg_hi_iso, sc_y, W, sc_uv, W, NULL),
	      "In-place dual fusion succeeds");
	CHECK(memcmp(sc_y, out_y, y_sz) == 0 && memcmp(sc_uv, out_uv, uv_sz) == 0,
	      "In-place fusion bit-exact with out-of-place");

	/* Mono RAW10 -> Y8 NEON == scalar bit-exactness */
	uint32_t m_stride = pro7_raw10_line_bytes(W);
	uint8_t *m_raw = (uint8_t *)calloc(1U, (size_t)m_stride * H);
	uint16_t m_line[256];
	for (uint32_t y = 0U; y < H; y++) {
		for (uint32_t x = 0U; x < W; x++) {
			m_line[x] = (uint16_t)(rng_next(&rng) & 0x03FFU);
		}
		(void)pro7_raw10_pack_line(m_line, W, m_raw + (size_t)y * m_stride);
	}
	CHECK(pro7_mono_raw10_to_y8_scalar(m_raw, W, H, m_stride, 64U, 256U, g_scratch.raw_ring[0], sc_y, W),
	      "Mono RAW10->Y8 scalar succeeds");
	CHECK(pro7_mono_raw10_to_y8(m_raw, W, H, m_stride, 64U, 256U, g_scratch.raw_ring[0], out_y, W),
	      "Mono RAW10->Y8 dispatch succeeds");
	CHECK(memcmp(sc_y, out_y, y_sz) == 0, "Mono RAW10->Y8 NEON == scalar bit-exact");

	free(m_raw);
	free(gt_y); free(rgb_y); free(mono_y); free(rgb_uv);
	free(out_y); free(out_uv); free(sc_y); free(sc_uv);
}

/* ----------------------------------------------------------------------------
 * Test 6: Rear-AMOLED Selfie SHM Writer & P7-05 ABI Compatibility
 * ---------------------------------------------------------------------------- */
static void
test_rear_selfie_shm(void)
{
	const uint32_t SW = 640U, SH = 480U;
	uint8_t *src_y  = (uint8_t *)calloc(1U, (size_t)SW * SH);
	uint8_t *src_uv = (uint8_t *)calloc(1U, (size_t)SW * (SH / 2U));
	CHECK(src_y && src_uv, "Allocated selfie source NV12 buffers");

	/* Left half bright warm (Y=220, Cb=90, Cr=190), right half dark cool (Y=40, Cb=180, Cr=100) */
	for (uint32_t y = 0U; y < SH; y++) {
		for (uint32_t x = 0U; x < SW; x++) {
			src_y[y * SW + x] = (x < SW / 2U) ? 220U : 40U;
		}
	}
	for (uint32_t y = 0U; y < SH / 2U; y++) {
		for (uint32_t x = 0U; x < SW; x += 2U) {
			src_uv[y * SW + x]      = (x < SW / 2U) ? 90U : 180U;
			src_uv[y * SW + x + 1U] = (x < SW / 2U) ? 190U : 100U;
		}
	}

	uint32_t req = pro7_selfie_shm_required_bytes(PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H);
	CHECK(req == 64U + 224U * 372U + 224U * 186U, "Required SHM bytes for 224x372 NV12 == 125,056 B");

	uint8_t *shm = (uint8_t *)calloc(1U, req);
	CHECK(shm != NULL, "Allocated SHM buffer");

	/* Reject undersized buffer cleanly */
	CHECK(!pro7_selfie_shm_write_nv12(shm, req - 1U, 1U, src_y, src_uv, SW, SH, SW, SW,
	                                  PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H, false),
	      "Rejects undersized SHM capacity without OOB write");

	/* Write unmirrored frame and validate using P7-05 reader layout */
	CHECK(pro7_selfie_shm_write_nv12(shm, req, 42U, src_y, src_uv, SW, SH, SW, SW,
	                                 PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H, false),
	      "Writes 224x372 NV12 selfie SHM frame");

	const p7_05_reader_shm_hdr_t *p7 = (const p7_05_reader_shm_hdr_t *)shm;
	CHECK(p7->magic == 0x4D5A5346U, "P7-05 reader sees magic 'MZSF'");
	CHECK(p7->seq == 42U, "P7-05 reader sees seq == 42");
	CHECK(p7->fmt == 0U, "P7-05 reader sees fmt == MEIZU_SELFIE_FMT_NV12");
	CHECK(p7->width == 224U && p7->height == 372U, "P7-05 reader sees 224x372");
	CHECK(p7->stride0 == 224U && p7->stride1 == 224U, "P7-05 reader sees 16B-aligned strides");
	CHECK(p7->plane0_off == 64U, "P7-05 reader sees 64B-aligned plane0_off");
	CHECK(p7->plane1_off == 64U + 224U * 372U, "P7-05 reader sees exact plane1_off");
	CHECK(p7->total_size == req && p7->reserved == 0U, "P7-05 reader sees exact total_size & reserved==0");

	const uint8_t *dy = shm + p7->plane0_off;
	const uint8_t *duv = shm + p7->plane1_off;
	CHECK(dy[100U * 224U + 16U] == 220U && dy[100U * 224U + 208U] == 40U,
	      "Unmirrored crop keeps bright left (220) and dark right (40)");
	CHECK(duv[50U * 224U + 16U] == 90U && duv[50U * 224U + 17U] == 190U,
	      "Unmirrored crop preserves left Cb=90, Cr=190");

	/* Write mirrored frame and verify left/right swap */
	CHECK(pro7_selfie_shm_write_nv12(shm, req, 43U, src_y, src_uv, SW, SH, SW, SW,
	                                 PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H, true),
	      "Writes mirrored 224x372 NV12 selfie SHM frame");
	CHECK(p7->seq == 43U, "SHM seq incremented to 43");
	CHECK(dy[100U * 224U + 16U] == 40U && dy[100U * 224U + 208U] == 220U,
	      "Mirrored crop cleanly swaps left/right luma");
	CHECK(duv[50U * 224U + 16U] == 180U && duv[50U * 224U + 17U] == 100U,
	      "Mirrored crop cleanly swaps left/right UV pairs without corrupting Cb/Cr order");

	free(shm); free(src_y); free(src_uv);
}

/* ----------------------------------------------------------------------------
 * Test 7: RT5081 Shutter Flash-Sync Helper (<= 2400 ms Hard Ceiling)
 * ---------------------------------------------------------------------------- */
static void
test_rt5081_flash_sync(void)
{
	pro7_rt5081_flash_sync_t fs;
	pro7_rt5081_reg_write_t regs[4];
	size_t nregs = 0U;

	/* Default-OFF gating */
	pro7_rt5081_flash_init(&fs, false);
	CHECK(!pro7_rt5081_flash_trigger(&fs, 800000U, 600000U, 500U, 1000ULL, regs, 4U, &nregs),
	      "RT5081 flash strictly blocked when boot_arg_meizu_torch==false");
	CHECK(nregs == 0U && fs.state == PRO7_FLASH_IDLE, "Zero I2C writes emitted while disabled");

	/* Hard ceiling clamping tests */
	uint32_t clamped = 0U;
	uint8_t code = pro7_rt5081_strobe_timeout_code_2400(10000U, &clamped);
	CHECK(code == 73U && clamped == 2400U, "10000 ms clamped strictly to code 73 (2400 ms)");
	code = pro7_rt5081_strobe_timeout_code_2400(2432U, &clamped);
	CHECK(code == 73U && clamped == 2400U, "2432 ms clamped strictly to <= 2400 ms hard ceiling");
	code = pro7_rt5081_strobe_timeout_code_2400(0U, &clamped);
	CHECK(code == 73U && clamped == 2400U, "0 ms defaults to safe <= 2400 ms hard ceiling");
	code = pro7_rt5081_strobe_timeout_code_2400(64U, &clamped);
	CHECK(code == 0U && clamped == 64U, "64 ms maps to code 0");

	/* Enabled strobe trigger with oversized duration (5000 ms) & oversized currents */
	pro7_rt5081_flash_init(&fs, true);
	CHECK(pro7_rt5081_flash_trigger(&fs, 2000000U, 2000000U, 5000U, 10000ULL, regs, 4U, &nregs),
	      "RT5081 trigger succeeds when opt-in enabled");
	CHECK(nregs == 4U, "Emits 4 RT5081 register writes (STRBCTRL, CH1, CH2, FLEDEN)");
	CHECK(regs[0].reg == PRO7_RT5081_REG_FLEDSTRBCTRL && regs[0].val == 73U,
	      "Hardware FLEDSTRBCTRL capped to 73 (2400 ms)");
	CHECK(regs[1].val == pro7_rt5081_strobe_ua_to_code(PRO7_RT5081_CH1_STROBE_MAX_UA, 0U),
	      "CH1 strobe current clamped to 1200 mA DTB cap");
	CHECK(regs[2].val == pro7_rt5081_strobe_ua_to_code(PRO7_RT5081_CH2_STROBE_MAX_UA, 1U),
	      "CH2 strobe current clamped to 1000 mA DTB cap");
	CHECK(regs[3].reg == PRO7_RT5081_REG_FLEDEN &&
	      regs[3].val == (PRO7_RT5081_FLEDEN_STROBE_EN | PRO7_RT5081_FLEDEN_CS1 | PRO7_RT5081_FLEDEN_CS2),
	      "FLEDEN enables dual-channel strobe");
	CHECK(fs.clamped_hold_ms <= PRO7_RT5081_FLASH_HARD_CEILING_MS, "clamped_hold_ms <= 2400 ms");

	/* Watchdog boundary: active at +2399 ms, hard auto-OFF at +2400 ms */
	CHECK(!pro7_rt5081_flash_tick(&fs, 12399ULL, regs, 4U, &nregs), "Still active at +2399 ms");
	CHECK(pro7_rt5081_flash_tick(&fs, 12400ULL, regs, 4U, &nregs), "Hard auto-OFF fires at +2400 ms");
	CHECK(nregs == 1U && regs[0].reg == PRO7_RT5081_REG_FLEDEN && regs[0].val == 0x00U,
	      "Auto-OFF clears FLEDEN=0x00");
	CHECK(fs.state == PRO7_FLASH_COOLDOWN && fs.auto_off_count == 1U, "Transitions into cooldown");

	/* Cooldown guard */
	CHECK(!pro7_rt5081_flash_trigger(&fs, 500000U, 0U, 200U, 12500ULL, regs, 4U, &nregs),
	      "Refuses re-trigger during 500 ms thermal cooldown");
	CHECK(!pro7_rt5081_flash_tick(&fs, 12900ULL, regs, 4U, &nregs) && fs.state == PRO7_FLASH_IDLE,
	      "Returns to IDLE cleanly after cooldown expires");
}

/* ----------------------------------------------------------------------------
 * Test 8: Full IMX386 Preview (2016x1508) End-to-End Benchmark
 * ---------------------------------------------------------------------------- */
static void
test_imx386_preview_benchmark(void)
{
	const uint32_t W = 2016U, H = 1508U;
	uint32_t raw_stride = pro7_selfie_align16(pro7_raw10_line_bytes(W));
	uint32_t shm_bytes = pro7_selfie_shm_required_bytes(PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H);

	uint8_t *raw_rgb  = (uint8_t *)calloc(1U, (size_t)raw_stride * H);
	uint8_t *raw_mono = (uint8_t *)calloc(1U, (size_t)raw_stride * H);
	uint8_t *y_buf    = (uint8_t *)calloc(1U, (size_t)W * H);
	uint8_t *uv_buf   = (uint8_t *)calloc(1U, (size_t)W * (H / 2U));
	uint8_t *m_buf    = (uint8_t *)calloc(1U, (size_t)W * H);
	uint8_t *shm_buf  = (uint8_t *)calloc(1U, shm_bytes);
	CHECK(raw_rgb && raw_mono && y_buf && uv_buf && m_buf && shm_buf, "Allocated 2016x1508 benchmark buffers");

	uint16_t line[2016];
	for (uint32_t x = 0U; x < W; x++) {
		line[x] = (uint16_t)(64U + 200U + (x & 0xFFU));
	}
	for (uint32_t y = 0U; y < H; y++) {
		(void)pro7_raw10_pack_line(line, W, raw_rgb + (size_t)y * raw_stride);
		(void)pro7_raw10_pack_line(line, W, raw_mono + (size_t)y * raw_stride);
	}

	pro7_isp_config_t cfg;
	pro7_dual_fusion_cfg_t fcfg;
	pro7_isp_config_init_imx386(&cfg);
	pro7_dual_fusion_cfg_default(&fcfg, 256U);

	uint64_t t0 = now_us();
	CHECK(pro7_isp_raw10_to_nv12(raw_rgb, W, H, raw_stride, PRO7_BAYER_RGGB,
	                             &cfg, &g_scratch, y_buf, W, uv_buf, W),
	      "2016x1508 IMX386 RAW10->NV12 succeeds");
	uint64_t t1 = now_us();
	CHECK(pro7_mono_raw10_to_y8(raw_mono, W, H, raw_stride, 64U, 256U,
	                            g_scratch.raw_ring[0], m_buf, W),
	      "2016x1508 IMX386 Mono RAW10->Y8 succeeds");
	uint64_t t2 = now_us();
	CHECK(pro7_dual_imx386_fuse_nv12(y_buf, uv_buf, W, W, m_buf, W, W, H,
	                                 &fcfg, y_buf, W, uv_buf, W, NULL),
	      "2016x1508 Dual-IMX386 fusion succeeds");
	uint64_t t3 = now_us();
	CHECK(pro7_selfie_shm_write_nv12(shm_buf, shm_bytes, 1U, y_buf, uv_buf, W, H, W, W,
	                                 PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H, false),
	      "2016x1508 -> 224x372 selfie SHM write succeeds");
	uint64_t t4 = now_us();

	printf("  [2016x1508 Bench (%s)] isp=%.2f ms | mono=%.2f ms | fuse=%.2f ms | selfie=%.2f ms | total=%.2f ms\n",
	       PRO7_ISP_HAVE_NEON ? "ARMv8.0-A-NEON" : "scalar",
	       (double)(t1 - t0) / 1000.0,
	       (double)(t2 - t1) / 1000.0,
	       (double)(t3 - t2) / 1000.0,
	       (double)(t4 - t3) / 1000.0,
	       (double)(t4 - t0) / 1000.0);

	free(raw_rgb); free(raw_mono); free(y_buf); free(uv_buf); free(m_buf); free(shm_buf);
}

int
main(void)
{
	printf("=== P7W3-06 Meizu PRO 7 Camera ISP & Dual-IMX386 Fusion Test Suite [%s] ===\n",
	       PRO7_ISP_HAVE_NEON ? "ARMv8.0-A NEON + Scalar Bit-Exact Cross-Check" : "Host Scalar");

	test_abi_contracts();
	test_raw10_unpack();
	test_bayer_demosaic_all4();
	test_awb_ccm_gamma_nv12();
	test_dual_imx386_fusion();
	test_rear_selfie_shm();
	test_rt5081_flash_sync();
	test_imx386_preview_benchmark();

	printf("=== RESULT: %d passed, %d failed ===\n", g_pass, g_fail);
	return (g_fail == 0 && g_pass >= 100) ? 0 : 1;
}

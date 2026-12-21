/*
 * test_p7w4_09_video_neon.c — Host ASan/UBSan & Live AArch64 NEON Test Suite
 *
 * Verifies:
 *   - 100% bit-exact NEON == scalar across ALL 4 kernels on odd/edge strides
 *     including 1080x1920 (stride=4352) and 1920x1080 (non-multiple-of-32 H)
 *   - MT21 16x32 Y + 16x16 UV macroblock tile geometry & exact edge clipping
 *   - BT.601 full-range '420f' neutral gray exactness & round-trip PSNR > 35 dB
 *   - Edge-pixel replication padding (zero green border on 1088x1920, 544x960, 1920x1088)
 *   - Fused 2x2 box-filter anti-aliasing & equivalence to 2-stage reference
 *   - Exhaustive [0..255] clamping corners in NV12 -> BGRA
 *   - Out-of-bounds canary protection across all buffers and stride gaps
 */

#include "pro7_video_neon_logic.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

#define CANARY_PAD 128U
#define CANARY_BYTE 0xA7U

typedef struct {
	uint8_t *raw;
	uint8_t *ptr;
	size_t   len;
} guarded_buf_t;

static guarded_buf_t
guarded_alloc(size_t len, uint8_t fill)
{
	guarded_buf_t g;
	g.len = len;
	g.raw = (uint8_t *)malloc(len + 2U * CANARY_PAD);
	if (g.raw == NULL) {
		fprintf(stderr, "FATAL: OOM allocating %zu bytes\n", len);
		exit(2);
	}
	memset(g.raw, CANARY_BYTE, CANARY_PAD);
	memset(g.raw + CANARY_PAD, fill, len);
	memset(g.raw + CANARY_PAD + len, CANARY_BYTE, CANARY_PAD);
	g.ptr = g.raw + CANARY_PAD;
	return g;
}

static bool
guarded_canaries_intact(const guarded_buf_t *g)
{
	for (size_t i = 0U; i < CANARY_PAD; i++) {
		if (g->raw[i] != CANARY_BYTE || g->raw[CANARY_PAD + g->len + i] != CANARY_BYTE) {
			return false;
		}
	}
	return true;
}

static void
guarded_free(guarded_buf_t *g)
{
	free(g->raw);
	g->raw = NULL;
	g->ptr = NULL;
	g->len = 0U;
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
fill_pattern_bgra(uint8_t *buf, uint32_t w, uint32_t h, uint32_t stride, uint32_t seed)
{
	uint32_t rng = seed ? seed : 0x12345678U;
	for (uint32_t y = 0U; y < h; y++) {
		uint8_t *row = buf + (size_t)y * (size_t)stride;
		for (uint32_t x = 0U; x < w; x++) {
			uint32_t v = xorshift32(&rng);
			row[(size_t)x * 4U + 0U] = (uint8_t)(v & 0xFFU);
			row[(size_t)x * 4U + 1U] = (uint8_t)((v >> 8) & 0xFFU);
			row[(size_t)x * 4U + 2U] = (uint8_t)((v >> 16) & 0xFFU);
			row[(size_t)x * 4U + 3U] = (uint8_t)((v >> 24) & 0xFFU);
		}
	}
}

static void
fill_smooth_bgra(uint8_t *buf, uint32_t w, uint32_t h, uint32_t stride)
{
	for (uint32_t y = 0U; y < h; y++) {
		uint8_t *row = buf + (size_t)y * (size_t)stride;
		uint32_t gy = (h > 1U) ? (y * 255U) / (h - 1U) : 128U;
		for (uint32_t x = 0U; x < w; x++) {
			uint32_t gx = (w > 1U) ? (x * 255U) / (w - 1U) : 128U;
			uint32_t b = (gx * 3U + gy) / 4U;
			uint32_t g = (gy * 3U + (255U - gx)) / 4U;
			uint32_t r = ((255U - gx) * 2U + gy * 2U) / 4U;
			row[(size_t)x * 4U + 0U] = (uint8_t)b;
			row[(size_t)x * 4U + 1U] = (uint8_t)g;
			row[(size_t)x * 4U + 2U] = (uint8_t)r;
			row[(size_t)x * 4U + 3U] = 0xFFU;
		}
	}
}

static double
calc_psnr_bgra(const uint8_t *ref, const uint8_t *tst, uint32_t w, uint32_t h, uint32_t stride)
{
	double sum_sq = 0.0;
	for (uint32_t y = 0U; y < h; y++) {
		const uint8_t *r = ref + (size_t)y * (size_t)stride;
		const uint8_t *t = tst + (size_t)y * (size_t)stride;
		for (uint32_t x = 0U; x < w; x++) {
			int db = (int)r[(size_t)x * 4U + 0U] - (int)t[(size_t)x * 4U + 0U];
			int dg = (int)r[(size_t)x * 4U + 1U] - (int)t[(size_t)x * 4U + 1U];
			int dr = (int)r[(size_t)x * 4U + 2U] - (int)t[(size_t)x * 4U + 2U];
			sum_sq += (double)(db * db + dg * dg + dr * dr);
		}
	}
	if (sum_sq <= 0.0) {
		return 99.99;
	}
	double mse = sum_sq / ((double)w * (double)h * 3.0);
	return 10.0 * log10((255.0 * 255.0) / mse);
}

/* ============================================================================
 * Suite 1: Constants, Alignment Helpers & Defensive Input Validation
 * ============================================================================ */
static void
test_constants_and_validation(void)
{
	uint8_t dummy[256];
	memset(dummy, 0, sizeof(dummy));

	CHECK(PRO7_VIDEO_FOURCC_MT21 == 0x3132544DU, "FourCC 'MT21' matches");
	CHECK(PRO7_VIDEO_FOURCC_420F == 0x34323066U, "FourCC '420f' matches");
	CHECK(PRO7_VIDEO_FOURCC_BGRA == 0x42475241U, "FourCC 'BGRA' matches");
	CHECK(pro7_video_align_up(1080U, 16U) == 1088U, "align_up(1080, 16) == 1088");
	CHECK(pro7_video_align_up(1080U, 32U) == 1088U, "align_up(1080, 32) == 1088");
	CHECK(pro7_video_align_up(1920U, 32U) == 1920U, "align_up(1920, 32) == 1920");
	CHECK(pro7_video_align_up(540U, 16U) == 544U, "align_up(540, 16) == 544");
	CHECK(pro7_mt21_y_plane_size(1080U, 1920U, 0U) == 1088U * 1920U, "MT21 Y size for 1080x1920");
	CHECK(pro7_mt21_uv_plane_size(1080U, 1920U, 0U) == 1088U * 960U, "MT21 UV size for 1080x1920");
	CHECK(pro7_mt21_y_plane_size(1920U, 1080U, 0U) == 1920U * 1088U, "MT21 Y size for 1920x1080 (aligned to 32)");
	CHECK(pro7_mt21_uv_plane_size(1920U, 1080U, 0U) == 1920U * 544U, "MT21 UV size for 1920x1080 (aligned to 16)");
	CHECK(pro7_mt21_y_plane_size(0U, 1080U, 0U) == 0U, "MT21 Y size rejects zero width");
	CHECK(pro7_mt21_uv_plane_size(1080U, 1081U, 0U) == 0U, "MT21 UV size rejects odd height");
	CHECK(pro7_video_backend_name() != NULL, "Backend name string is non-NULL");

	/* MT21 validation */
	CHECK(pro7_mt21_to_nv12(NULL, dummy, 16U, 16U, dummy, dummy, 16U, 16U, 16U, 16U) == PRO7_VIDEO_ERR_NULL,
	      "mt21_to_nv12 rejects NULL mt21_y");
	CHECK(pro7_mt21_to_nv12(dummy, NULL, 16U, 16U, dummy, dummy, 16U, 16U, 16U, 16U) == PRO7_VIDEO_ERR_NULL,
	      "mt21_to_nv12 rejects NULL mt21_uv");
	CHECK(pro7_mt21_to_nv12(dummy, dummy, 16U, 16U, NULL, dummy, 16U, 16U, 16U, 16U) == PRO7_VIDEO_ERR_NULL,
	      "mt21_to_nv12 rejects NULL dst_y");
	CHECK(pro7_mt21_to_nv12(dummy, dummy, 16U, 16U, dummy, dummy, 16U, 16U, 15U, 16U) == PRO7_VIDEO_ERR_DIMS,
	      "mt21_to_nv12 rejects odd width");
	CHECK(pro7_mt21_to_nv12(dummy, dummy, 16U, 16U, dummy, dummy, 16U, 16U, 16U, 0U) == PRO7_VIDEO_ERR_DIMS,
	      "mt21_to_nv12 rejects zero height");
	CHECK(pro7_mt21_to_nv12(dummy, dummy, 12U, 16U, dummy, dummy, 16U, 16U, 16U, 16U) == PRO7_VIDEO_ERR_STRIDE,
	      "mt21_to_nv12 rejects non-16-aligned mt21_y_stride");
	CHECK(pro7_mt21_to_nv12(dummy, dummy, 16U, 16U, dummy, dummy, 14U, 16U, 16U, 16U) == PRO7_VIDEO_ERR_STRIDE,
	      "mt21_to_nv12 rejects dst_y_stride < width");

	/* BGRA -> NV12 validation */
	CHECK(pro7_bgra_to_nv12(NULL, 64U, dummy, dummy, 16U, 16U, 16U, 16U, 16U, 16U) == PRO7_VIDEO_ERR_NULL,
	      "bgra_to_nv12 rejects NULL src");
	CHECK(pro7_bgra_to_nv12(dummy, 64U, dummy, dummy, 16U, 16U, 17U, 16U, 18U, 16U) == PRO7_VIDEO_ERR_DIMS,
	      "bgra_to_nv12 rejects odd width");
	CHECK(pro7_bgra_to_nv12(dummy, 64U, dummy, dummy, 16U, 16U, 16U, 16U, 14U, 16U) == PRO7_VIDEO_ERR_DIMS,
	      "bgra_to_nv12 rejects pad_width < width");
	CHECK(pro7_bgra_to_nv12(dummy, 60U, dummy, dummy, 16U, 16U, 16U, 16U, 16U, 16U) == PRO7_VIDEO_ERR_STRIDE,
	      "bgra_to_nv12 rejects src_stride < width*4");
	CHECK(pro7_bgra_to_nv12(dummy, 64U, dummy, dummy, 16U, 16U, 16U, 16U, 32U, 16U) == PRO7_VIDEO_ERR_STRIDE,
	      "bgra_to_nv12 rejects dst_y_stride < pad_width");

	/* BGRA -> NV12 half validation */
	CHECK(pro7_bgra_to_nv12_half(NULL, 64U, dummy, dummy, 16U, 16U, 16U, 16U, 8U, 8U) == PRO7_VIDEO_ERR_NULL,
	      "bgra_to_nv12_half rejects NULL src");
	CHECK(pro7_bgra_to_nv12_half(dummy, 64U, dummy, dummy, 16U, 16U, 14U, 16U, 8U, 8U) == PRO7_VIDEO_ERR_DIMS,
	      "bgra_to_nv12_half rejects width not multiple of 4");
	CHECK(pro7_bgra_to_nv12_half(dummy, 64U, dummy, dummy, 16U, 16U, 16U, 2U, 8U, 2U) == PRO7_VIDEO_ERR_DIMS,
	      "bgra_to_nv12_half rejects height < 4");
	CHECK(pro7_bgra_to_nv12_half(dummy, 64U, dummy, dummy, 8U, 8U, 16U, 16U, 16U, 8U) == PRO7_VIDEO_ERR_STRIDE,
	      "bgra_to_nv12_half rejects dst_stride < dst_pad_width");

	/* NV12 -> BGRA validation */
	CHECK(pro7_nv12_to_bgra(NULL, dummy, 16U, 16U, dummy, 64U, 16U, 16U) == PRO7_VIDEO_ERR_NULL,
	      "nv12_to_bgra rejects NULL src_y");
	CHECK(pro7_nv12_to_bgra(dummy, dummy, 16U, 16U, dummy, 64U, 16U, 15U) == PRO7_VIDEO_ERR_DIMS,
	      "nv12_to_bgra rejects odd height");
	CHECK(pro7_nv12_to_bgra(dummy, dummy, 16U, 16U, dummy, 60U, 16U, 16U) == PRO7_VIDEO_ERR_STRIDE,
	      "nv12_to_bgra rejects dst_stride < width*4");
}

/* ============================================================================
 * Suite 2: Kernel 1 — MT21 16x32 Y + 16x16 UV Detiler & Edge Clipping
 * ============================================================================ */
static void
verify_mt21_case(uint32_t w, uint32_t h, uint32_t mt21_s, uint32_t dst_y_s, uint32_t dst_uv_s, const char *label)
{
	uint32_t eff_mt21_s = (mt21_s == 0U) ? pro7_video_align_up(w, 16U) : mt21_s;
	size_t mt21_y_sz  = pro7_mt21_y_plane_size(w, h, eff_mt21_s);
	size_t mt21_uv_sz = pro7_mt21_uv_plane_size(w, h, eff_mt21_s);
	size_t dst_y_sz   = (size_t)dst_y_s * (size_t)h;
	size_t dst_uv_sz  = (size_t)dst_uv_s * (size_t)(h >> 1);

	guarded_buf_t src_y   = guarded_alloc(dst_y_sz, 0x11U);
	guarded_buf_t src_uv  = guarded_alloc(dst_uv_sz, 0x22U);
	guarded_buf_t mt21_y  = guarded_alloc(mt21_y_sz, 0x00U);
	guarded_buf_t mt21_uv = guarded_alloc(mt21_uv_sz, 0x80U);
	guarded_buf_t out_y   = guarded_alloc(dst_y_sz, 0x5CU);
	guarded_buf_t out_uv  = guarded_alloc(dst_uv_sz, 0xC5U);
	guarded_buf_t ref_y   = guarded_alloc(dst_y_sz, 0x5CU);
	guarded_buf_t ref_uv  = guarded_alloc(dst_uv_sz, 0xC5U);

	/* Fill linear reference with position-unique bytes */
	for (uint32_t y = 0U; y < h; y++) {
		for (uint32_t x = 0U; x < w; x++) {
			src_y.ptr[(size_t)y * dst_y_s + x] = (uint8_t)((x * 7U + y * 13U + 3U) & 0xFFU);
		}
	}
	for (uint32_t cy = 0U; cy < (h >> 1); cy++) {
		for (uint32_t x = 0U; x < w; x++) {
			src_uv.ptr[(size_t)cy * dst_uv_s + x] = (uint8_t)((x * 11U + cy * 19U + 5U) & 0xFFU);
		}
	}

	CHECK(pro7_nv12_to_mt21_scalar(src_y.ptr, src_uv.ptr, dst_y_s, dst_uv_s,
	                               mt21_y.ptr, mt21_uv.ptr, mt21_s, mt21_s, w, h) == PRO7_VIDEO_OK,
	      label);
	CHECK(pro7_mt21_to_nv12(mt21_y.ptr, mt21_uv.ptr, mt21_s, mt21_s,
	                        out_y.ptr, out_uv.ptr, dst_y_s, dst_uv_s, w, h) == PRO7_VIDEO_OK,
	      label);
	CHECK(pro7_mt21_to_nv12_scalar(mt21_y.ptr, mt21_uv.ptr, mt21_s, mt21_s,
	                               ref_y.ptr, ref_uv.ptr, dst_y_s, dst_uv_s, w, h) == PRO7_VIDEO_OK,
	      label);

	/* Exact pixel match + stride gap preservation */
	bool y_ok = true, uv_ok = true, gap_ok = true;
	for (uint32_t y = 0U; y < h; y++) {
		if (memcmp(out_y.ptr + (size_t)y * dst_y_s, src_y.ptr + (size_t)y * dst_y_s, w) != 0) {
			y_ok = false;
		}
		for (uint32_t x = w; x < dst_y_s; x++) {
			if (out_y.ptr[(size_t)y * dst_y_s + x] != 0x5CU) {
				gap_ok = false;
			}
		}
	}
	for (uint32_t cy = 0U; cy < (h >> 1); cy++) {
		if (memcmp(out_uv.ptr + (size_t)cy * dst_uv_s, src_uv.ptr + (size_t)cy * dst_uv_s, w) != 0) {
			uv_ok = false;
		}
		for (uint32_t x = w; x < dst_uv_s; x++) {
			if (out_uv.ptr[(size_t)cy * dst_uv_s + x] != 0xC5U) {
				gap_ok = false;
			}
		}
	}

	CHECK(y_ok && uv_ok, label);
	CHECK(gap_ok, "MT21 edge clipping never overwrites stride gap bytes");
	CHECK(memcmp(out_y.ptr, ref_y.ptr, dst_y_sz) == 0 &&
	      memcmp(out_uv.ptr, ref_uv.ptr, dst_uv_sz) == 0,
	      "MT21 NEON == scalar bit-exact");
	CHECK(guarded_canaries_intact(&out_y) && guarded_canaries_intact(&out_uv) &&
	      guarded_canaries_intact(&mt21_y) && guarded_canaries_intact(&mt21_uv),
	      "MT21 out-of-bounds canaries intact");

	guarded_free(&src_y);
	guarded_free(&src_uv);
	guarded_free(&mt21_y);
	guarded_free(&mt21_uv);
	guarded_free(&out_y);
	guarded_free(&out_uv);
	guarded_free(&ref_y);
	guarded_free(&ref_uv);
}

static void
test_mt21_detiler(void)
{
	/* Direct coordinate test on a 2x2 tile grid (32x64) verifying exact 16x32 & 16x16 layout */
	uint8_t tile_y[4 * 512];
	uint8_t tile_uv[4 * 256];
	uint8_t lin_y[32 * 64];
	uint8_t lin_uv[32 * 32];
	memset(tile_y, 0, sizeof(tile_y));
	memset(tile_uv, 0, sizeof(tile_uv));

	/* Put marker at tile (tx=1, ty=1), row=17, col=9 -> linear (x=25, y=49) */
	tile_y[((1U * 2U + 1U) * 512U) + (17U * 16U) + 9U] = 0xE7U;
	/* Put UV marker at tile (tx=1, ty=1), row=11, col=14 -> linear (x=30, cy=27) */
	tile_uv[((1U * 2U + 1U) * 256U) + (11U * 16U) + 14U] = 0x9BU;

	CHECK(pro7_mt21_to_nv12(tile_y, tile_uv, 32U, 32U, lin_y, lin_uv, 32U, 32U, 32U, 64U) == PRO7_VIDEO_OK,
	      "MT21 32x64 tile marker detile succeeds");
	CHECK(lin_y[49U * 32U + 25U] == 0xE7U, "MT21 Y 16x32 tile (1,1) r=17 c=9 maps to (25,49)");
	CHECK(lin_uv[27U * 32U + 30U] == 0x9BU, "MT21 UV 16x16 tile (1,1) r=11 c=14 maps to (30,27)");

	/* Edge & canonical dimensions */
	verify_mt21_case(2U, 2U, 16U, 2U, 2U, "MT21 2x2 minimal");
	verify_mt21_case(14U, 18U, 16U, 14U, 14U, "MT21 14x18 (<16 W, <32 H)");
	verify_mt21_case(24U, 34U, 32U, 28U, 30U, "MT21 24x34 (rem_w=8, rem_h=2, padded dst strides)");
	verify_mt21_case(50U, 50U, 128U, 54U, 64U, "MT21 50x50 (rem_w=2, rem_h=18, oversized mt21 stride)");
	verify_mt21_case(74U, 70U, 0U, 74U, 74U, "MT21 74x70 (rem_w=10 > 8, rem_h=6, auto stride)");
	verify_mt21_case(1080U, 1920U, 1088U, 1080U, 1080U, "MT21 1080x1920 portrait tight dst stride");
	verify_mt21_case(1080U, 1920U, 1088U, 1088U, 1088U, "MT21 1080x1920 portrait 1088 dst stride");
	verify_mt21_case(1920U, 1080U, 1920U, 1920U, 1920U, "MT21 1920x1080 landscape non-32-aligned height");
	verify_mt21_case(1080U, 1080U, 1088U, 1088U, 1088U, "MT21 1080x1080 both W%16!=0 and H%32!=0");
}

/* ============================================================================
 * Suite 3: Kernel 2 — BGRA8888 -> NV12 ('420f') + Edge-Pixel Replication
 * ============================================================================ */
static void
verify_bgra_to_nv12_case(uint32_t w, uint32_t h, uint32_t src_s,
                         uint32_t pad_w, uint32_t pad_h,
                         uint32_t dst_y_s, uint32_t dst_uv_s,
                         uint32_t seed, const char *label)
{
	size_t src_sz = (size_t)src_s * (size_t)h;
	size_t y_sz   = (size_t)dst_y_s * (size_t)pad_h;
	size_t uv_sz  = (size_t)dst_uv_s * (size_t)(pad_h >> 1);

	guarded_buf_t src    = guarded_alloc(src_sz, 0x00U);
	guarded_buf_t out_y  = guarded_alloc(y_sz, 0x6DU);
	guarded_buf_t out_uv = guarded_alloc(uv_sz, 0xD6U);
	guarded_buf_t ref_y  = guarded_alloc(y_sz, 0x6DU);
	guarded_buf_t ref_uv = guarded_alloc(uv_sz, 0xD6U);

	fill_pattern_bgra(src.ptr, w, h, src_s, seed);

	CHECK(pro7_bgra_to_nv12(src.ptr, src_s, out_y.ptr, out_uv.ptr,
	                        dst_y_s, dst_uv_s, w, h, pad_w, pad_h) == PRO7_VIDEO_OK,
	      label);
	CHECK(pro7_bgra_to_nv12_scalar(src.ptr, src_s, ref_y.ptr, ref_uv.ptr,
	                               dst_y_s, dst_uv_s, w, h, pad_w, pad_h) == PRO7_VIDEO_OK,
	      label);
	CHECK(memcmp(out_y.ptr, ref_y.ptr, y_sz) == 0 &&
	      memcmp(out_uv.ptr, ref_uv.ptr, uv_sz) == 0,
	      "BGRA->NV12 NEON == scalar bit-exact");

	/* Verify edge replication & untouched stride gap beyond pad_w */
	bool pad_ok = true;
	for (uint32_t y = 0U; y < h; y++) {
		const uint8_t *yr = out_y.ptr + (size_t)y * dst_y_s;
		for (uint32_t x = w; x < pad_w; x++) {
			if (yr[x] != yr[w - 1U]) {
				pad_ok = false;
			}
		}
		for (uint32_t x = pad_w; x < dst_y_s; x++) {
			if (yr[x] != 0x6DU) {
				pad_ok = false;
			}
		}
	}
	for (uint32_t cy = 0U; cy < (h >> 1); cy++) {
		const uint8_t *uvr = out_uv.ptr + (size_t)cy * dst_uv_s;
		for (uint32_t x = w; x < pad_w; x += 2U) {
			if (uvr[x] != uvr[w - 2U] || uvr[x + 1U] != uvr[w - 1U]) {
				pad_ok = false;
			}
		}
		for (uint32_t x = pad_w; x < dst_uv_s; x++) {
			if (uvr[x] != 0xD6U) {
				pad_ok = false;
			}
		}
	}
	for (uint32_t y = h; y < pad_h; y++) {
		if (memcmp(out_y.ptr + (size_t)y * dst_y_s, out_y.ptr + (size_t)(h - 1U) * dst_y_s, pad_w) != 0) {
			pad_ok = false;
		}
	}
	for (uint32_t cy = (h >> 1); cy < (pad_h >> 1); cy++) {
		if (memcmp(out_uv.ptr + (size_t)cy * dst_uv_s, out_uv.ptr + (size_t)((h >> 1) - 1U) * dst_uv_s, pad_w) != 0) {
			pad_ok = false;
		}
	}
	CHECK(pad_ok, "BGRA->NV12 edge replication exact & stride gap untouched");
	CHECK(guarded_canaries_intact(&out_y) && guarded_canaries_intact(&out_uv),
	      "BGRA->NV12 out-of-bounds canaries intact");

	guarded_free(&src);
	guarded_free(&out_y);
	guarded_free(&out_uv);
	guarded_free(&ref_y);
	guarded_free(&ref_uv);
}

static void
test_bgra_to_nv12(void)
{
	/* 1. All 256 neutral gray levels: R=G=B=v => Y=v, Cb=128, Cr=128 exact! */
	uint8_t gray_bgra[256 * 2 * 4];
	uint8_t gray_y[256 * 2];
	uint8_t gray_uv[256];
	for (uint32_t v = 0U; v < 256U; v++) {
		for (uint32_t row = 0U; row < 2U; row++) {
			uint8_t *p = gray_bgra + ((size_t)row * 256U + v) * 4U;
			p[0] = (uint8_t)v;
			p[1] = (uint8_t)v;
			p[2] = (uint8_t)v;
			p[3] = 0xFFU;
		}
	}
	CHECK(pro7_bgra_to_nv12(gray_bgra, 256U * 4U, gray_y, gray_uv, 256U, 256U, 256U, 2U, 256U, 2U) == PRO7_VIDEO_OK,
	      "256-level neutral gray BGRA->NV12 succeeds");
	bool gray_exact = true;
	for (uint32_t v = 0U; v < 256U; v++) {
		if (gray_y[v] != (uint8_t)v || gray_y[256U + v] != (uint8_t)v) {
			gray_exact = false;
		}
	}
	for (uint32_t x = 0U; x < 256U; x += 2U) {
		if (gray_uv[x] != 128U || gray_uv[x + 1U] != 128U) {
			gray_exact = false;
		}
	}
	CHECK(gray_exact, "All 256 neutral gray levels yield exact Y==v and Cb==Cr==128");

	/* 2. Zero-green-border proof: uniform pure-red 1080x4 frame padded to 1088x4 -> decode back to BGRA */
	{
		uint32_t w = 1080U, pw = 1088U, h = 4U;
		guarded_buf_t src = guarded_alloc(4352U * h, 0x00U);
		guarded_buf_t ny  = guarded_alloc(pw * h, 0x00U);
		guarded_buf_t nuv = guarded_alloc(pw * (h >> 1), 0x00U);
		guarded_buf_t dec = guarded_alloc(pw * 4U * h, 0x00U);

		for (uint32_t y = 0U; y < h; y++) {
			for (uint32_t x = 0U; x < w; x++) {
				uint8_t *p = src.ptr + (size_t)y * 4352U + (size_t)x * 4U;
				p[0] = 20U; p[1] = 30U; p[2] = 230U; p[3] = 255U;
			}
		}
		CHECK(pro7_bgra_to_nv12(src.ptr, 4352U, ny.ptr, nuv.ptr, pw, pw, w, h, pw, h) == PRO7_VIDEO_OK,
		      "Zero-green-border 1080->1088 pad encode");
		CHECK(pro7_nv12_to_bgra(ny.ptr, nuv.ptr, pw, pw, dec.ptr, pw * 4U, pw, h) == PRO7_VIDEO_OK,
		      "Zero-green-border 1088 decode back");
		bool no_green = true;
		for (uint32_t y = 0U; y < h; y++) {
			const uint8_t *edge = dec.ptr + (size_t)y * pw * 4U + (size_t)(w - 1U) * 4U;
			for (uint32_t x = w; x < pw; x++) {
				const uint8_t *px = dec.ptr + (size_t)y * pw * 4U + (size_t)x * 4U;
				if (px[0] != edge[0] || px[1] != edge[1] || px[2] != edge[2] || px[1] > 40U) {
					no_green = false;
				}
			}
		}
		CHECK(no_green, "Padded 1080..1087 border matches edge pixel identically (zero green border)");
		guarded_free(&src);
		guarded_free(&ny);
		guarded_free(&nuv);
		guarded_free(&dec);
	}

	/* 3. Odd/edge widths + canonical PRO 7 1080x1920 (stride=4352 -> 1088x1920) & 1920x1080 */
	const uint32_t odd_ws[] = { 2U, 4U, 6U, 8U, 14U, 16U, 18U, 24U, 30U, 32U, 34U };
	for (size_t i = 0U; i < sizeof(odd_ws) / sizeof(odd_ws[0]); i++) {
		uint32_t w = odd_ws[i];
		uint32_t pw = pro7_video_align_up(w, 16U);
		verify_bgra_to_nv12_case(w, 6U, w * 4U + 12U, pw, 8U, pw + 8U, pw + 16U,
		                         (uint32_t)(100U + i), "BGRA->NV12 odd width & H+V pad");
	}
	verify_bgra_to_nv12_case(1080U, 1920U, 4352U, 1088U, 1920U, 1088U, 1088U, 0xCAFE0001U,
	                         "BGRA->NV12 PRO7 1080x1920 stride=4352 -> 1088x1920");
	verify_bgra_to_nv12_case(1920U, 1080U, 7680U, 1920U, 1088U, 1920U, 1920U, 0xCAFE0002U,
	                         "BGRA->NV12 1920x1080 -> 1920x1088 vertical pad");
}

/* ============================================================================
 * Suite 4: Kernel 3 — Fused 2x2 Box-Filter Downsample + BT.601 '420f' NV12
 * ============================================================================ */
static void
verify_half_case(uint32_t sw, uint32_t sh, uint32_t src_s,
                 uint32_t pad_w, uint32_t pad_h,
                 uint32_t dst_y_s, uint32_t dst_uv_s,
                 uint32_t seed, const char *label)
{
	uint32_t ow = sw >> 1;
	uint32_t oh = sh >> 1;
	size_t src_sz = (size_t)src_s * (size_t)sh;
	size_t y_sz   = (size_t)dst_y_s * (size_t)pad_h;
	size_t uv_sz  = (size_t)dst_uv_s * (size_t)(pad_h >> 1);

	guarded_buf_t src    = guarded_alloc(src_sz, 0x00U);
	guarded_buf_t out_y  = guarded_alloc(y_sz, 0x4BU);
	guarded_buf_t out_uv = guarded_alloc(uv_sz, 0xB4U);
	guarded_buf_t ref_y  = guarded_alloc(y_sz, 0x4BU);
	guarded_buf_t ref_uv = guarded_alloc(uv_sz, 0xB4U);

	fill_pattern_bgra(src.ptr, sw, sh, src_s, seed);

	CHECK(pro7_bgra_to_nv12_half(src.ptr, src_s, out_y.ptr, out_uv.ptr,
	                             dst_y_s, dst_uv_s, sw, sh, pad_w, pad_h) == PRO7_VIDEO_OK,
	      label);
	CHECK(pro7_bgra_to_nv12_half_scalar(src.ptr, src_s, ref_y.ptr, ref_uv.ptr,
	                                    dst_y_s, dst_uv_s, sw, sh, pad_w, pad_h) == PRO7_VIDEO_OK,
	      label);
	CHECK(memcmp(out_y.ptr, ref_y.ptr, y_sz) == 0 &&
	      memcmp(out_uv.ptr, ref_uv.ptr, uv_sz) == 0,
	      "BGRA->NV12_half NEON == scalar bit-exact");

	/* Independent 2-stage reference check on smaller sizes */
	if (sw <= 128U) {
		guarded_buf_t ds_bgra = guarded_alloc((size_t)ow * 4U * (size_t)oh, 0xFFU);
		guarded_buf_t s2_y    = guarded_alloc(y_sz, 0x4BU);
		guarded_buf_t s2_uv   = guarded_alloc(uv_sz, 0xB4U);

		for (uint32_t oy = 0U; oy < oh; oy++) {
			const uint8_t *r0 = src.ptr + (size_t)(oy * 2U) * src_s;
			const uint8_t *r1 = r0 + src_s;
			uint8_t *dr = ds_bgra.ptr + (size_t)oy * (size_t)ow * 4U;
			for (uint32_t ox = 0U; ox < ow; ox++) {
				uint32_t rr, gg, bb;
				pro7_box2x2_bgra_px(r0, r1, ox * 2U, &rr, &gg, &bb);
				dr[(size_t)ox * 4U + 0U] = (uint8_t)bb;
				dr[(size_t)ox * 4U + 1U] = (uint8_t)gg;
				dr[(size_t)ox * 4U + 2U] = (uint8_t)rr;
				dr[(size_t)ox * 4U + 3U] = 0xFFU;
			}
		}
		(void)pro7_bgra_to_nv12(ds_bgra.ptr, ow * 4U, s2_y.ptr, s2_uv.ptr,
		                        dst_y_s, dst_uv_s, ow, oh, pad_w, pad_h);
		CHECK(memcmp(out_y.ptr, s2_y.ptr, y_sz) == 0 &&
		      memcmp(out_uv.ptr, s2_uv.ptr, uv_sz) == 0,
		      "Fused BGRA->NV12_half bit-exact with 2-stage box2x2 + BGRA->NV12");
		guarded_free(&ds_bgra);
		guarded_free(&s2_y);
		guarded_free(&s2_uv);
	}

	/* Verify edge replication & stride gap untouched */
	bool pad_ok = true;
	for (uint32_t y = 0U; y < oh; y++) {
		const uint8_t *yr = out_y.ptr + (size_t)y * dst_y_s;
		for (uint32_t x = ow; x < pad_w; x++) {
			if (yr[x] != yr[ow - 1U]) {
				pad_ok = false;
			}
		}
		for (uint32_t x = pad_w; x < dst_y_s; x++) {
			if (yr[x] != 0x4BU) {
				pad_ok = false;
			}
		}
	}
	for (uint32_t cy = 0U; cy < (oh >> 1); cy++) {
		const uint8_t *uvr = out_uv.ptr + (size_t)cy * dst_uv_s;
		for (uint32_t x = ow; x < pad_w; x += 2U) {
			if (uvr[x] != uvr[ow - 2U] || uvr[x + 1U] != uvr[ow - 1U]) {
				pad_ok = false;
			}
		}
	}
	for (uint32_t y = oh; y < pad_h; y++) {
		if (memcmp(out_y.ptr + (size_t)y * dst_y_s, out_y.ptr + (size_t)(oh - 1U) * dst_y_s, pad_w) != 0) {
			pad_ok = false;
		}
	}
	CHECK(pad_ok, "BGRA->NV12_half edge replication exact & stride gap untouched");
	CHECK(guarded_canaries_intact(&out_y) && guarded_canaries_intact(&out_uv),
	      "BGRA->NV12_half out-of-bounds canaries intact");

	guarded_free(&src);
	guarded_free(&out_y);
	guarded_free(&out_uv);
	guarded_free(&ref_y);
	guarded_free(&ref_uv);
}

static void
test_bgra_to_nv12_half(void)
{
	/* High-frequency 1x1 black/white checkerboard -> anti-aliased flat gray Y=128, Cb=128, Cr=128 */
	uint8_t chk_bgra[64 * 8 * 4];
	uint8_t chk_y[32 * 4];
	uint8_t chk_uv[32 * 2];
	for (uint32_t y = 0U; y < 8U; y++) {
		for (uint32_t x = 0U; x < 64U; x++) {
			uint8_t v = ((x ^ y) & 1U) ? 255U : 0U;
			uint8_t *p = chk_bgra + ((size_t)y * 64U + x) * 4U;
			p[0] = v; p[1] = v; p[2] = v; p[3] = 255U;
		}
	}
	CHECK(pro7_bgra_to_nv12_half(chk_bgra, 64U * 4U, chk_y, chk_uv, 32U, 32U, 64U, 8U, 32U, 4U) == PRO7_VIDEO_OK,
	      "Checkerboard 2x2 box-filter half succeeds");
	bool aa_ok = true;
	for (size_t i = 0U; i < sizeof(chk_y); i++) {
		if (chk_y[i] != 128U) {
			aa_ok = false;
		}
	}
	for (size_t i = 0U; i < sizeof(chk_uv); i++) {
		if (chk_uv[i] != 128U) {
			aa_ok = false;
		}
	}
	CHECK(aa_ok, "1x1 B/W checkerboard anti-aliases cleanly to flat Y=128, Cb=Cr=128");

	/* Odd source widths (multiples of 4) covering all NEON 16-out-px + scalar tail paths */
	const uint32_t sws[] = { 4U, 8U, 12U, 28U, 32U, 36U, 60U, 68U };
	for (size_t i = 0U; i < sizeof(sws) / sizeof(sws[0]); i++) {
		uint32_t sw = sws[i];
		uint32_t ow = sw >> 1;
		uint32_t pw = pro7_video_align_up(ow, 16U);
		verify_half_case(sw, 8U, sw * 4U + 16U, pw, 6U, pw + 8U, pw + 8U,
		                 (uint32_t)(300U + i), "BGRA->NV12_half odd width & H+V pad");
	}

	/* Canonical Meizu PRO 7 screen recording targets */
	verify_half_case(1080U, 1920U, 4352U, 544U, 960U, 544U, 544U, 0xBEEF0001U,
	                 "BGRA->NV12_half PRO7 1080x1920 stride=4352 -> 544x960");
	verify_half_case(1920U, 1080U, 7680U, 960U, 544U, 960U, 960U, 0xBEEF0002U,
	                 "BGRA->NV12_half 1920x1080 -> 960x544");
}

/* ============================================================================
 * Suite 5: Kernel 4 — NV12 ('420f') -> BGRA8888 Clamping, PSNR & End-to-End
 * ============================================================================ */
static void
test_nv12_to_bgra_and_roundtrip(void)
{
	/* 1. Exhaustive clamping corners across extreme Y/Cb/Cr combinations */
	const uint8_t vals[5] = { 0U, 1U, 128U, 254U, 255U };
	/* 5*5*5 = 125 chroma/luma combinations -> pack into 250x2 frame (even width, NEON+tail) */
	uint32_t cw = 250U, ch = 2U;
	guarded_buf_t cy   = guarded_alloc(cw * ch, 0x00U);
	guarded_buf_t cuv  = guarded_alloc(cw, 0x80U);
	guarded_buf_t cbgr = guarded_alloc(cw * 4U * ch, 0x55U);
	guarded_buf_t cref = guarded_alloc(cw * 4U * ch, 0x55U);

	uint32_t idx = 0U;
	for (uint32_t iy = 0U; iy < 5U; iy++) {
		for (uint32_t iu = 0U; iu < 5U; iu++) {
			for (uint32_t iv = 0U; iv < 5U; iv++) {
				uint32_t x = idx * 2U;
				cy.ptr[x]          = vals[iy];
				cy.ptr[x + 1U]     = vals[iy];
				cy.ptr[cw + x]     = vals[iy];
				cy.ptr[cw + x + 1U]= vals[iy];
				cuv.ptr[x]         = vals[iu];
				cuv.ptr[x + 1U]    = vals[iv];
				idx++;
			}
		}
	}
	CHECK(pro7_nv12_to_bgra(cy.ptr, cuv.ptr, cw, cw, cbgr.ptr, cw * 4U, cw, ch) == PRO7_VIDEO_OK,
	      "NV12->BGRA exhaustive clamping corners succeed");
	CHECK(pro7_nv12_to_bgra_scalar(cy.ptr, cuv.ptr, cw, cw, cref.ptr, cw * 4U, cw, ch) == PRO7_VIDEO_OK,
	      "NV12->BGRA scalar exhaustive clamping corners succeed");
	CHECK(memcmp(cbgr.ptr, cref.ptr, cw * 4U * ch) == 0,
	      "NV12->BGRA NEON == scalar bit-exact on all 125 extreme clamping corners");

	bool alpha_ok = true;
	for (uint32_t i = 0U; i < cw * ch; i++) {
		if (cbgr.ptr[(size_t)i * 4U + 3U] != 0xFFU) {
			alpha_ok = false;
		}
	}
	CHECK(alpha_ok, "NV12->BGRA sets opaque alpha 0xFF on every pixel");

	/* Check known extreme corners:
	 * (Y=0, Cb=0, Cr=0) -> idx 0 -> R=0, G=136, B=0 (no underflow wrap!)
	 * (Y=255, Cb=255, Cr=255) -> idx 124 -> R=255, G=120, B=255 (no overflow wrap!)
	 * (Y=128, Cb=128, Cr=128) -> idx 62 -> R=128, G=128, B=128 exact!
	 */
	CHECK(cbgr.ptr[0] == 0U && cbgr.ptr[1] == 136U && cbgr.ptr[2] == 0U,
	      "Corner (Y=0,Cb=0,Cr=0) clamps cleanly to (B=0,G=136,R=0) without wrap");
	CHECK(cbgr.ptr[124U * 8U + 0U] == 255U && cbgr.ptr[124U * 8U + 1U] == 120U &&
	      cbgr.ptr[124U * 8U + 2U] == 255U,
	      "Corner (Y=255,Cb=255,Cr=255) clamps cleanly to (B=255,G=120,R=255) without wrap");
	CHECK(cbgr.ptr[62U * 8U + 0U] == 128U && cbgr.ptr[62U * 8U + 1U] == 128U &&
	      cbgr.ptr[62U * 8U + 2U] == 128U,
	      "Neutral (Y=128,Cb=128,Cr=128) decodes to exact (128,128,128)");
	CHECK(guarded_canaries_intact(&cbgr), "NV12->BGRA corner canaries intact");

	guarded_free(&cy);
	guarded_free(&cuv);
	guarded_free(&cbgr);
	guarded_free(&cref);

	/* 2. Odd/edge widths for NV12 -> BGRA NEON == scalar + stride gap protection */
	const uint32_t nws[] = { 2U, 4U, 8U, 14U, 16U, 18U, 30U, 32U, 34U };
	for (size_t i = 0U; i < sizeof(nws) / sizeof(nws[0]); i++) {
		uint32_t w = nws[i], h = 6U;
		uint32_t ys = w + 6U, uvs = w + 10U, ds = w * 4U + 16U;
		guarded_buf_t sy = guarded_alloc((size_t)ys * h, 0x00U);
		guarded_buf_t su = guarded_alloc((size_t)uvs * (h >> 1), 0x80U);
		guarded_buf_t db = guarded_alloc((size_t)ds * h, 0x99U);
		guarded_buf_t rb = guarded_alloc((size_t)ds * h, 0x99U);
		uint32_t rng = 0x55550000U + (uint32_t)i;
		for (size_t k = 0U; k < sy.len; k++) sy.ptr[k] = (uint8_t)xorshift32(&rng);
		for (size_t k = 0U; k < su.len; k++) su.ptr[k] = (uint8_t)xorshift32(&rng);

		CHECK(pro7_nv12_to_bgra(sy.ptr, su.ptr, ys, uvs, db.ptr, ds, w, h) == PRO7_VIDEO_OK,
		      "NV12->BGRA odd width succeeds");
		CHECK(pro7_nv12_to_bgra_scalar(sy.ptr, su.ptr, ys, uvs, rb.ptr, ds, w, h) == PRO7_VIDEO_OK,
		      "NV12->BGRA odd width scalar succeeds");
		CHECK(memcmp(db.ptr, rb.ptr, db.len) == 0 && guarded_canaries_intact(&db),
		      "NV12->BGRA odd width NEON == scalar & canaries intact");
		guarded_free(&sy);
		guarded_free(&su);
		guarded_free(&db);
		guarded_free(&rb);
	}

	/* 3. Full-frame end-to-end pipeline:
	 *    BGRA (1080x1920, 4352 B) -> NV12 (1088x1920) -> MT21 -> NV12 -> BGRA
	 *    plus landscape 1920x1080 (non-multiple-of-32 height)!
	 */
	const struct { uint32_t w, h, bs, pw, ph; const char *tag; } cases[2] = {
		{ 1080U, 1920U, 4352U, 1088U, 1920U, "E2E 1080x1920 portrait" },
		{ 1920U, 1080U, 7680U, 1920U, 1088U, "E2E 1920x1080 landscape" }
	};
	for (int c = 0; c < 2; c++) {
		uint32_t w = cases[c].w, h = cases[c].h, bs = cases[c].bs;
		uint32_t pw = cases[c].pw, ph = cases[c].ph;
		uint32_t ms = pro7_video_align_up(w, 16U);

		guarded_buf_t src   = guarded_alloc((size_t)bs * h, 0x00U);
		guarded_buf_t ny    = guarded_alloc((size_t)pw * ph, 0x00U);
		guarded_buf_t nuv   = guarded_alloc((size_t)pw * (ph >> 1), 0x80U);
		guarded_buf_t my    = guarded_alloc(pro7_mt21_y_plane_size(w, h, ms), 0x00U);
		guarded_buf_t muv   = guarded_alloc(pro7_mt21_uv_plane_size(w, h, ms), 0x80U);
		guarded_buf_t dy    = guarded_alloc((size_t)pw * h, 0xEEU);
		guarded_buf_t duv   = guarded_alloc((size_t)pw * (h >> 1), 0xEEU);
		guarded_buf_t out   = guarded_alloc((size_t)bs * h, 0x22U);
		guarded_buf_t out_s = guarded_alloc((size_t)bs * h, 0x22U);

		fill_smooth_bgra(src.ptr, w, h, bs);

		CHECK(pro7_bgra_to_nv12(src.ptr, bs, ny.ptr, nuv.ptr, pw, pw, w, h, pw, ph) == PRO7_VIDEO_OK,
		      cases[c].tag);
		CHECK(pro7_nv12_to_mt21_scalar(ny.ptr, nuv.ptr, pw, pw, my.ptr, muv.ptr, ms, ms, w, h) == PRO7_VIDEO_OK,
		      cases[c].tag);
		CHECK(pro7_mt21_to_nv12(my.ptr, muv.ptr, ms, ms, dy.ptr, duv.ptr, pw, pw, w, h) == PRO7_VIDEO_OK,
		      cases[c].tag);
		CHECK(pro7_nv12_to_bgra(dy.ptr, duv.ptr, pw, pw, out.ptr, bs, w, h) == PRO7_VIDEO_OK,
		      cases[c].tag);
		CHECK(pro7_nv12_to_bgra_scalar(dy.ptr, duv.ptr, pw, pw, out_s.ptr, bs, w, h) == PRO7_VIDEO_OK,
		      cases[c].tag);

		CHECK(memcmp(out.ptr, out_s.ptr, out.len) == 0, "E2E NV12->BGRA NEON == scalar bit-exact");
		double psnr = calc_psnr_bgra(src.ptr, out.ptr, w, h, bs);
		printf("  [%s] Round-trip BGRA->NV12->MT21->NV12->BGRA PSNR = %.2f dB\n", cases[c].tag, psnr);
		CHECK(psnr > 35.0, "Round-trip color accuracy PSNR > 35 dB");
		CHECK(guarded_canaries_intact(&ny) && guarded_canaries_intact(&nuv) &&
		      guarded_canaries_intact(&dy) && guarded_canaries_intact(&duv) &&
		      guarded_canaries_intact(&out),
		      "E2E all buffer canaries intact");

		guarded_free(&src);
		guarded_free(&ny);
		guarded_free(&nuv);
		guarded_free(&my);
		guarded_free(&muv);
		guarded_free(&dy);
		guarded_free(&duv);
		guarded_free(&out);
		guarded_free(&out_s);
	}
}

int
main(void)
{
	printf("=== P7W4-09 Video Pipeline Test Suite (backend=%s) ===\n", pro7_video_backend_name());
	test_constants_and_validation();
	test_mt21_detiler();
	test_bgra_to_nv12();
	test_bgra_to_nv12_half();
	test_nv12_to_bgra_and_roundtrip();

	printf("SUMMARY: %d passed, %d failed (backend=%s)\n",
	       g_pass, g_fail, pro7_video_backend_name());
	return (g_fail == 0) ? 0 : 1;
}

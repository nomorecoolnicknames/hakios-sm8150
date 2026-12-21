/*
 * pro7_video_neon_bench.c — Native iOS 16.5 ARMv8.0-A Benchmark & Self-Verifier
 * Installed target path: /redwood/bin/pro7_video_neon_bench
 *
 * Build for Meizu PRO 7 (iOS 16.5 arm64, strict ARMv8.0-A):
 *   xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 \
 *     -mno-outline-atomics -O2 -Wall -Wextra -Werror -Wl,-adhoc_codesign \
 *     -o pro7_video_neon_bench pro7_video_neon_bench.c
 *
 * Usage:
 *   pro7_video_neon_bench [--verify] [--bench] [--iters N] [--json]
 */

#define _POSIX_C_SOURCE 200809L

#include "pro7_video_neon_logic.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BENCH_TOOL_VERSION "1.0.0"

static double
now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static void
fill_synthetic_bgra(uint8_t *buf, uint32_t width, uint32_t height, uint32_t stride)
{
	/* Deterministic rich video test pattern: smooth color ramps + skin/sky/bars */
	for (uint32_t y = 0U; y < height; y++) {
		uint8_t *row = buf + (size_t)y * (size_t)stride;
		uint32_t y_band = (y * 255U) / (height > 1U ? height - 1U : 1U);
		for (uint32_t x = 0U; x < width; x++) {
			uint32_t x_band = (x * 255U) / (width > 1U ? width - 1U : 1U);
			uint32_t b = (x_band + ((y_band >> 1) & 0x7FU)) & 0xFFU;
			uint32_t g = (y_band + ((x_band >> 2) & 0x3FU)) & 0xFFU;
			uint32_t r = ((255U - x_band) + ((y_band >> 2) & 0x3FU)) & 0xFFU;
			if (x >= (width * 3U) / 4U && y >= (height * 3U) / 4U) {
				/* Neutral gray corner patch for exact chroma check */
				uint32_t gray = (x + y) & 0xFFU;
				b = gray;
				g = gray;
				r = gray;
			}
			row[(size_t)x * 4U + 0U] = (uint8_t)b;
			row[(size_t)x * 4U + 1U] = (uint8_t)g;
			row[(size_t)x * 4U + 2U] = (uint8_t)r;
			row[(size_t)x * 4U + 3U] = 0xFFU;
		}
	}
}

static double
compute_bgra_psnr_db(const uint8_t *ref,
                     const uint8_t *test,
                     uint32_t width,
                     uint32_t height,
                     uint32_t stride)
{
	double sum_sq = 0.0;
	double samples = (double)width * (double)height * 3.0;
	for (uint32_t y = 0U; y < height; y++) {
		const uint8_t *r = ref + (size_t)y * (size_t)stride;
		const uint8_t *t = test + (size_t)y * (size_t)stride;
		for (uint32_t x = 0U; x < width; x++) {
			int db = (int)r[(size_t)x * 4U + 0U] - (int)t[(size_t)x * 4U + 0U];
			int dg = (int)r[(size_t)x * 4U + 1U] - (int)t[(size_t)x * 4U + 1U];
			int dr = (int)r[(size_t)x * 4U + 2U] - (int)t[(size_t)x * 4U + 2U];
			sum_sq += (double)(db * db + dg * dg + dr * dr);
		}
	}
	if (sum_sq <= 0.0) {
		return 99.99;
	}
	double mse = sum_sq / samples;
	return 10.0 * log10((255.0 * 255.0) / mse);
}

typedef struct {
	const char *name;
	uint32_t width;
	uint32_t height;
	uint32_t bgra_stride;
	uint32_t venc_pad_w;
	uint32_t venc_pad_h;
	uint32_t half_pad_w;
	uint32_t half_pad_h;
} bench_profile_t;

typedef struct {
	bool ok;
	size_t neon_diffs_mt21;
	size_t neon_diffs_bgra2nv12;
	size_t neon_diffs_half;
	size_t neon_diffs_nv122bgra;
	size_t mt21_roundtrip_diffs;
	size_t edge_pad_errors;
	double psnr_db;
} verify_result_t;

typedef struct {
	double mt21_to_nv12_ms;
	double bgra_to_nv12_ms;
	double bgra_to_nv12_half_ms;
	double nv12_to_bgra_ms;
} bench_result_t;

static size_t
count_diffs(const uint8_t *a, const uint8_t *b, size_t n)
{
	size_t d = 0U;
	for (size_t i = 0U; i < n; i++) {
		if (a[i] != b[i]) {
			d++;
		}
	}
	return d;
}

static verify_result_t
run_verify_profile(const bench_profile_t *p)
{
	verify_result_t vr;
	memset(&vr, 0, sizeof(vr));

	uint32_t half_w = p->width >> 1;
	uint32_t half_h = p->height >> 1;
	uint32_t mt21_stride = pro7_video_align_up(p->width, PRO7_MT21_TILE_W);

	size_t bgra_bytes   = (size_t)p->bgra_stride * (size_t)p->height;
	size_t y_bytes      = (size_t)p->venc_pad_w * (size_t)p->venc_pad_h;
	size_t uv_bytes     = (size_t)p->venc_pad_w * (size_t)(p->venc_pad_h >> 1);
	size_t hy_bytes     = (size_t)p->half_pad_w * (size_t)p->half_pad_h;
	size_t huv_bytes    = (size_t)p->half_pad_w * (size_t)(p->half_pad_h >> 1);
	size_t mt21_y_sz    = pro7_mt21_y_plane_size(p->width, p->height, mt21_stride);
	size_t mt21_uv_sz   = pro7_mt21_uv_plane_size(p->width, p->height, mt21_stride);

	uint8_t *bgra_src    = (uint8_t *)malloc(bgra_bytes);
	uint8_t *bgra_out    = (uint8_t *)malloc(bgra_bytes);
	uint8_t *bgra_ref    = (uint8_t *)malloc(bgra_bytes);
	uint8_t *nv12_y      = (uint8_t *)malloc(y_bytes);
	uint8_t *nv12_uv     = (uint8_t *)malloc(uv_bytes);
	uint8_t *nv12_y_ref  = (uint8_t *)malloc(y_bytes);
	uint8_t *nv12_uv_ref = (uint8_t *)malloc(uv_bytes);
	uint8_t *mt21_y      = (uint8_t *)malloc(mt21_y_sz);
	uint8_t *mt21_uv     = (uint8_t *)malloc(mt21_uv_sz);
	uint8_t *det_y       = (uint8_t *)malloc(y_bytes);
	uint8_t *det_uv      = (uint8_t *)malloc(uv_bytes);
	uint8_t *det_y_ref   = (uint8_t *)malloc(y_bytes);
	uint8_t *det_uv_ref  = (uint8_t *)malloc(uv_bytes);
	uint8_t *hy          = (uint8_t *)malloc(hy_bytes);
	uint8_t *huv         = (uint8_t *)malloc(huv_bytes);
	uint8_t *hy_ref      = (uint8_t *)malloc(hy_bytes);
	uint8_t *huv_ref     = (uint8_t *)malloc(huv_bytes);

	if (!bgra_src || !bgra_out || !bgra_ref || !nv12_y || !nv12_uv ||
	    !nv12_y_ref || !nv12_uv_ref || !mt21_y || !mt21_uv || !det_y || !det_uv ||
	    !det_y_ref || !det_uv_ref || !hy || !huv || !hy_ref || !huv_ref) {
		goto cleanup;
	}

	fill_synthetic_bgra(bgra_src, p->width, p->height, p->bgra_stride);
	memset(nv12_y, 0xA5, y_bytes);
	memset(nv12_uv, 0x5A, uv_bytes);
	memset(nv12_y_ref, 0xA5, y_bytes);
	memset(nv12_uv_ref, 0x5A, uv_bytes);
	memset(det_y, 0x33, y_bytes);
	memset(det_uv, 0xCC, uv_bytes);
	memset(det_y_ref, 0x33, y_bytes);
	memset(det_uv_ref, 0xCC, uv_bytes);
	memset(hy, 0x77, hy_bytes);
	memset(huv, 0x88, huv_bytes);
	memset(hy_ref, 0x77, hy_bytes);
	memset(huv_ref, 0x88, huv_bytes);
	memset(bgra_out, 0x11, bgra_bytes);
	memset(bgra_ref, 0x11, bgra_bytes);

	/* 1. BGRA -> NV12 (with edge replication padding) */
	if (pro7_bgra_to_nv12(bgra_src, p->bgra_stride, nv12_y, nv12_uv,
	                      p->venc_pad_w, p->venc_pad_w, p->width, p->height,
	                      p->venc_pad_w, p->venc_pad_h) != PRO7_VIDEO_OK ||
	    pro7_bgra_to_nv12_scalar(bgra_src, p->bgra_stride, nv12_y_ref, nv12_uv_ref,
	                             p->venc_pad_w, p->venc_pad_w, p->width, p->height,
	                             p->venc_pad_w, p->venc_pad_h) != PRO7_VIDEO_OK) {
		goto cleanup;
	}
	vr.neon_diffs_bgra2nv12 = count_diffs(nv12_y, nv12_y_ref, y_bytes) +
	                          count_diffs(nv12_uv, nv12_uv_ref, uv_bytes);

	/* Check edge-pixel replication (zero green border) */
	for (uint32_t y = 0U; y < p->height; y++) {
		const uint8_t *yr = nv12_y + (size_t)y * (size_t)p->venc_pad_w;
		for (uint32_t x = p->width; x < p->venc_pad_w; x++) {
			if (yr[x] != yr[p->width - 1U]) {
				vr.edge_pad_errors++;
			}
		}
	}
	for (uint32_t cy = 0U; cy < (p->height >> 1); cy++) {
		const uint8_t *uvr = nv12_uv + (size_t)cy * (size_t)p->venc_pad_w;
		for (uint32_t x = p->width; x < p->venc_pad_w; x += 2U) {
			if (uvr[x] != uvr[p->width - 2U] || uvr[x + 1U] != uvr[p->width - 1U]) {
				vr.edge_pad_errors++;
			}
		}
	}
	for (uint32_t y = p->height; y < p->venc_pad_h; y++) {
		const uint8_t *yr = nv12_y + (size_t)y * (size_t)p->venc_pad_w;
		const uint8_t *last = nv12_y + (size_t)(p->height - 1U) * (size_t)p->venc_pad_w;
		vr.edge_pad_errors += count_diffs(yr, last, p->venc_pad_w);
	}

	/* 2. NV12 -> MT21 -> NV12 detile verification */
	if (pro7_nv12_to_mt21_scalar(nv12_y, nv12_uv, p->venc_pad_w, p->venc_pad_w,
	                             mt21_y, mt21_uv, mt21_stride, mt21_stride,
	                             p->width, p->height) != PRO7_VIDEO_OK ||
	    pro7_mt21_to_nv12(mt21_y, mt21_uv, mt21_stride, mt21_stride,
	                      det_y, det_uv, p->venc_pad_w, p->venc_pad_w,
	                      p->width, p->height) != PRO7_VIDEO_OK ||
	    pro7_mt21_to_nv12_scalar(mt21_y, mt21_uv, mt21_stride, mt21_stride,
	                             det_y_ref, det_uv_ref, p->venc_pad_w, p->venc_pad_w,
	                             p->width, p->height) != PRO7_VIDEO_OK) {
		goto cleanup;
	}
	vr.neon_diffs_mt21 = count_diffs(det_y, det_y_ref, y_bytes) +
	                     count_diffs(det_uv, det_uv_ref, uv_bytes);
	for (uint32_t y = 0U; y < p->height; y++) {
		vr.mt21_roundtrip_diffs += count_diffs(
			det_y + (size_t)y * (size_t)p->venc_pad_w,
			nv12_y + (size_t)y * (size_t)p->venc_pad_w,
			p->width);
	}
	for (uint32_t cy = 0U; cy < (p->height >> 1); cy++) {
		vr.mt21_roundtrip_diffs += count_diffs(
			det_uv + (size_t)cy * (size_t)p->venc_pad_w,
			nv12_uv + (size_t)cy * (size_t)p->venc_pad_w,
			p->width);
	}

	/* 3. Fused 2x2 box-filter BGRA -> NV12 half */
	if (pro7_bgra_to_nv12_half(bgra_src, p->bgra_stride, hy, huv,
	                           p->half_pad_w, p->half_pad_w, p->width, p->height,
	                           p->half_pad_w, p->half_pad_h) != PRO7_VIDEO_OK ||
	    pro7_bgra_to_nv12_half_scalar(bgra_src, p->bgra_stride, hy_ref, huv_ref,
	                                  p->half_pad_w, p->half_pad_w, p->width, p->height,
	                                  p->half_pad_w, p->half_pad_h) != PRO7_VIDEO_OK) {
		goto cleanup;
	}
	vr.neon_diffs_half = count_diffs(hy, hy_ref, hy_bytes) +
	                     count_diffs(huv, huv_ref, huv_bytes);
	for (uint32_t y = 0U; y < half_h; y++) {
		const uint8_t *yr = hy + (size_t)y * (size_t)p->half_pad_w;
		for (uint32_t x = half_w; x < p->half_pad_w; x++) {
			if (yr[x] != yr[half_w - 1U]) {
				vr.edge_pad_errors++;
			}
		}
	}

	/* 4. NV12 -> BGRA round-trip & PSNR */
	if (pro7_nv12_to_bgra(det_y, det_uv, p->venc_pad_w, p->venc_pad_w,
	                      bgra_out, p->bgra_stride, p->width, p->height) != PRO7_VIDEO_OK ||
	    pro7_nv12_to_bgra_scalar(det_y, det_uv, p->venc_pad_w, p->venc_pad_w,
	                             bgra_ref, p->bgra_stride, p->width, p->height) != PRO7_VIDEO_OK) {
		goto cleanup;
	}
	vr.neon_diffs_nv122bgra = count_diffs(bgra_out, bgra_ref, bgra_bytes);
	vr.psnr_db = compute_bgra_psnr_db(bgra_src, bgra_out, p->width, p->height, p->bgra_stride);

	vr.ok = (vr.neon_diffs_mt21 == 0U &&
	         vr.neon_diffs_bgra2nv12 == 0U &&
	         vr.neon_diffs_half == 0U &&
	         vr.neon_diffs_nv122bgra == 0U &&
	         vr.mt21_roundtrip_diffs == 0U &&
	         vr.edge_pad_errors == 0U &&
	         vr.psnr_db > 35.0);

cleanup:
	free(bgra_src);
	free(bgra_out);
	free(bgra_ref);
	free(nv12_y);
	free(nv12_uv);
	free(nv12_y_ref);
	free(nv12_uv_ref);
	free(mt21_y);
	free(mt21_uv);
	free(det_y);
	free(det_uv);
	free(det_y_ref);
	free(det_uv_ref);
	free(hy);
	free(huv);
	free(hy_ref);
	free(huv_ref);
	return vr;
}

static bench_result_t
run_bench_profile(const bench_profile_t *p, uint32_t iters)
{
	bench_result_t br;
	memset(&br, 0, sizeof(br));

	uint32_t mt21_stride = pro7_video_align_up(p->width, PRO7_MT21_TILE_W);
	size_t bgra_bytes = (size_t)p->bgra_stride * (size_t)p->height;
	size_t y_bytes    = (size_t)p->venc_pad_w * (size_t)p->venc_pad_h;
	size_t uv_bytes   = (size_t)p->venc_pad_w * (size_t)(p->venc_pad_h >> 1);
	size_t hy_bytes   = (size_t)p->half_pad_w * (size_t)p->half_pad_h;
	size_t huv_bytes  = (size_t)p->half_pad_w * (size_t)(p->half_pad_h >> 1);
	size_t mt21_y_sz  = pro7_mt21_y_plane_size(p->width, p->height, mt21_stride);
	size_t mt21_uv_sz = pro7_mt21_uv_plane_size(p->width, p->height, mt21_stride);

	uint8_t *bgra    = (uint8_t *)malloc(bgra_bytes);
	uint8_t *bgra_o  = (uint8_t *)malloc(bgra_bytes);
	uint8_t *nv12_y  = (uint8_t *)malloc(y_bytes);
	uint8_t *nv12_uv = (uint8_t *)malloc(uv_bytes);
	uint8_t *mt21_y  = (uint8_t *)malloc(mt21_y_sz);
	uint8_t *mt21_uv = (uint8_t *)malloc(mt21_uv_sz);
	uint8_t *hy      = (uint8_t *)malloc(hy_bytes);
	uint8_t *huv     = (uint8_t *)malloc(huv_bytes);

	if (!bgra || !bgra_o || !nv12_y || !nv12_uv || !mt21_y || !mt21_uv || !hy || !huv) {
		goto cleanup;
	}

	fill_synthetic_bgra(bgra, p->width, p->height, p->bgra_stride);
	(void)pro7_bgra_to_nv12(bgra, p->bgra_stride, nv12_y, nv12_uv,
	                        p->venc_pad_w, p->venc_pad_w, p->width, p->height,
	                        p->venc_pad_w, p->venc_pad_h);
	(void)pro7_nv12_to_mt21_scalar(nv12_y, nv12_uv, p->venc_pad_w, p->venc_pad_w,
	                               mt21_y, mt21_uv, mt21_stride, mt21_stride,
	                               p->width, p->height);

	/* Warmup */
	(void)pro7_mt21_to_nv12(mt21_y, mt21_uv, mt21_stride, mt21_stride,
	                        nv12_y, nv12_uv, p->venc_pad_w, p->venc_pad_w, p->width, p->height);
	(void)pro7_bgra_to_nv12(bgra, p->bgra_stride, nv12_y, nv12_uv,
	                        p->venc_pad_w, p->venc_pad_w, p->width, p->height,
	                        p->venc_pad_w, p->venc_pad_h);
	(void)pro7_bgra_to_nv12_half(bgra, p->bgra_stride, hy, huv,
	                             p->half_pad_w, p->half_pad_w, p->width, p->height,
	                             p->half_pad_w, p->half_pad_h);
	(void)pro7_nv12_to_bgra(nv12_y, nv12_uv, p->venc_pad_w, p->venc_pad_w,
	                        bgra_o, p->bgra_stride, p->width, p->height);

	double t0 = now_ms();
	for (uint32_t i = 0U; i < iters; i++) {
		(void)pro7_mt21_to_nv12(mt21_y, mt21_uv, mt21_stride, mt21_stride,
		                        nv12_y, nv12_uv, p->venc_pad_w, p->venc_pad_w, p->width, p->height);
	}
	br.mt21_to_nv12_ms = (now_ms() - t0) / (double)iters;

	t0 = now_ms();
	for (uint32_t i = 0U; i < iters; i++) {
		(void)pro7_bgra_to_nv12(bgra, p->bgra_stride, nv12_y, nv12_uv,
		                        p->venc_pad_w, p->venc_pad_w, p->width, p->height,
		                        p->venc_pad_w, p->venc_pad_h);
	}
	br.bgra_to_nv12_ms = (now_ms() - t0) / (double)iters;

	t0 = now_ms();
	for (uint32_t i = 0U; i < iters; i++) {
		(void)pro7_bgra_to_nv12_half(bgra, p->bgra_stride, hy, huv,
		                             p->half_pad_w, p->half_pad_w, p->width, p->height,
		                             p->half_pad_w, p->half_pad_h);
	}
	br.bgra_to_nv12_half_ms = (now_ms() - t0) / (double)iters;

	t0 = now_ms();
	for (uint32_t i = 0U; i < iters; i++) {
		(void)pro7_nv12_to_bgra(nv12_y, nv12_uv, p->venc_pad_w, p->venc_pad_w,
		                        bgra_o, p->bgra_stride, p->width, p->height);
	}
	br.nv12_to_bgra_ms = (now_ms() - t0) / (double)iters;

	/* Prevent dead-code elimination */
	volatile uint8_t sink = nv12_y[0] ^ hy[0] ^ bgra_o[0];
	(void)sink;

cleanup:
	free(bgra);
	free(bgra_o);
	free(nv12_y);
	free(nv12_uv);
	free(mt21_y);
	free(mt21_uv);
	free(hy);
	free(huv);
	return br;
}

static void
usage(const char *prog)
{
	printf("Usage: %s [--verify] [--bench] [--iters N] [--json] [-h|--help]\n", prog);
	printf("  --verify     Run bit-exact NEON==scalar, MT21 detile, edge-pad & PSNR checks\n");
	printf("  --bench      Benchmark all 4 kernels on 1080x1920 and 1920x1080\n");
	printf("  --iters N    Benchmark iterations per kernel (default: 20, range: 1..1000)\n");
	printf("  --json       Emit machine-readable JSON output\n");
}

int
main(int argc, char **argv)
{
	bool do_verify = false;
	bool do_bench  = false;
	bool emit_json = false;
	uint32_t iters = 20U;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--verify") == 0) {
			do_verify = true;
		} else if (strcmp(argv[i], "--bench") == 0) {
			do_bench = true;
		} else if (strcmp(argv[i], "--json") == 0) {
			emit_json = true;
		} else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
			long v = strtol(argv[++i], NULL, 10);
			if (v < 1L || v > 1000L) {
				fprintf(stderr, "Invalid --iters value (must be 1..1000)\n");
				return 2;
			}
			iters = (uint32_t)v;
		} else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			usage(argv[0]);
			return 0;
		} else {
			fprintf(stderr, "Unknown argument: %s\n", argv[i]);
			usage(argv[0]);
			return 2;
		}
	}

	if (!do_verify && !do_bench) {
		do_verify = true;
		do_bench  = true;
	}

	const bench_profile_t profiles[2] = {
		{
			"1080x1920_portrait",
			PRO7_VIDEO_PORTRAIT_W, PRO7_VIDEO_PORTRAIT_H,
			PRO7_VIDEO_PORTRAIT_BGRA_S,
			PRO7_VIDEO_PORTRAIT_VENC_W, PRO7_VIDEO_PORTRAIT_VENC_H,
			PRO7_VIDEO_HALF_VENC_W, PRO7_VIDEO_HALF_H
		},
		{
			"1920x1080_landscape",
			PRO7_VIDEO_LANDSCAPE_W, PRO7_VIDEO_LANDSCAPE_H,
			PRO7_VIDEO_LANDSCAPE_W * 4U,
			PRO7_VIDEO_LANDSCAPE_W, PRO7_VIDEO_LANDSCAPE_VENC_H,
			PRO7_VIDEO_LANDSCAPE_W >> 1, 544U
		}
	};

	verify_result_t vres[2];
	bench_result_t  bres[2];
	memset(vres, 0, sizeof(vres));
	memset(bres, 0, sizeof(bres));

	bool all_ok = true;
	for (int i = 0; i < 2; i++) {
		if (do_verify) {
			vres[i] = run_verify_profile(&profiles[i]);
			if (!vres[i].ok) {
				all_ok = false;
			}
		}
		if (do_bench) {
			bres[i] = run_bench_profile(&profiles[i], iters);
		}
	}

	if (emit_json) {
		printf("{\n");
		printf("  \"tool\": \"pro7_video_neon_bench\",\n");
		printf("  \"version\": \"%s\",\n", BENCH_TOOL_VERSION);
		printf("  \"backend\": \"%s\",\n", pro7_video_backend_name());
		printf("  \"iters\": %u,\n", iters);
		printf("  \"ok\": %s,\n", all_ok ? "true" : "false");
		printf("  \"profiles\": [\n");
		for (int i = 0; i < 2; i++) {
			printf("    {\n");
			printf("      \"name\": \"%s\",\n", profiles[i].name);
			printf("      \"width\": %u,\n", profiles[i].width);
			printf("      \"height\": %u,\n", profiles[i].height);
			printf("      \"bgra_stride\": %u", profiles[i].bgra_stride);
			if (do_verify) {
				printf(",\n      \"verify\": {\n");
				printf("        \"ok\": %s,\n", vres[i].ok ? "true" : "false");
				printf("        \"neon_diffs_mt21\": %zu,\n", vres[i].neon_diffs_mt21);
				printf("        \"neon_diffs_bgra_to_nv12\": %zu,\n", vres[i].neon_diffs_bgra2nv12);
				printf("        \"neon_diffs_bgra_to_nv12_half\": %zu,\n", vres[i].neon_diffs_half);
				printf("        \"neon_diffs_nv12_to_bgra\": %zu,\n", vres[i].neon_diffs_nv122bgra);
				printf("        \"mt21_roundtrip_diffs\": %zu,\n", vres[i].mt21_roundtrip_diffs);
				printf("        \"edge_pad_errors\": %zu,\n", vres[i].edge_pad_errors);
				printf("        \"roundtrip_psnr_db\": %.2f\n", vres[i].psnr_db);
				printf("      }");
			}
			if (do_bench) {
				printf(",\n      \"bench_ms\": {\n");
				printf("        \"mt21_to_nv12\": %.3f,\n", bres[i].mt21_to_nv12_ms);
				printf("        \"bgra_to_nv12\": %.3f,\n", bres[i].bgra_to_nv12_ms);
				printf("        \"bgra_to_nv12_half\": %.3f,\n", bres[i].bgra_to_nv12_half_ms);
				printf("        \"nv12_to_bgra\": %.3f\n", bres[i].nv12_to_bgra_ms);
				printf("      }");
			}
			printf("\n    }%s\n", (i == 0) ? "," : "");
		}
		printf("  ]\n");
		printf("}\n");
	} else {
		printf("=== Meizu PRO 7 ARMv8.0-A Video Pipeline (%s v%s, backend=%s) ===\n",
		       "pro7_video_neon_bench", BENCH_TOOL_VERSION, pro7_video_backend_name());
		for (int i = 0; i < 2; i++) {
			printf("\n[%s] %ux%u (BGRA stride=%u B, VENC pad=%ux%u, half pad=%ux%u)\n",
			       profiles[i].name, profiles[i].width, profiles[i].height,
			       profiles[i].bgra_stride,
			       profiles[i].venc_pad_w, profiles[i].venc_pad_h,
			       profiles[i].half_pad_w, profiles[i].half_pad_h);
			if (do_verify) {
				printf("  VERIFY: %s | NEON==scalar diffs: mt21=%zu bgra2nv12=%zu half=%zu nv122bgra=%zu | "
				       "mt21_rt=%zu edge_pad=%zu | PSNR=%.2f dB\n",
				       vres[i].ok ? "PASS" : "FAIL",
				       vres[i].neon_diffs_mt21, vres[i].neon_diffs_bgra2nv12,
				       vres[i].neon_diffs_half, vres[i].neon_diffs_nv122bgra,
				       vres[i].mt21_roundtrip_diffs, vres[i].edge_pad_errors,
				       vres[i].psnr_db);
			}
			if (do_bench) {
				printf("  BENCH (%u iters):\n", iters);
				printf("    pro7_mt21_to_nv12      : %7.3f ms/frame (%6.1f FPS)\n",
				       bres[i].mt21_to_nv12_ms,
				       bres[i].mt21_to_nv12_ms > 0.0 ? 1000.0 / bres[i].mt21_to_nv12_ms : 0.0);
				printf("    pro7_bgra_to_nv12      : %7.3f ms/frame (%6.1f FPS)\n",
				       bres[i].bgra_to_nv12_ms,
				       bres[i].bgra_to_nv12_ms > 0.0 ? 1000.0 / bres[i].bgra_to_nv12_ms : 0.0);
				printf("    pro7_bgra_to_nv12_half : %7.3f ms/frame (%6.1f FPS)\n",
				       bres[i].bgra_to_nv12_half_ms,
				       bres[i].bgra_to_nv12_half_ms > 0.0 ? 1000.0 / bres[i].bgra_to_nv12_half_ms : 0.0);
				printf("    pro7_nv12_to_bgra      : %7.3f ms/frame (%6.1f FPS)\n",
				       bres[i].nv12_to_bgra_ms,
				       bres[i].nv12_to_bgra_ms > 0.0 ? 1000.0 / bres[i].nv12_to_bgra_ms : 0.0);
			}
		}
	}

	return all_ok ? 0 : 1;
}

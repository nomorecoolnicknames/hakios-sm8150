/*
 * pro7_video_neon_logic.h — Meizu PRO 7 (MT6757CD / 8x Cortex-A53)
 * Strict ARMv8.0-A NEON + 100% Bit-Exact Scalar Video Pipeline Kernels
 *
 * Pure freestanding C11 (zero libc, zero libm, zero heap allocation).
 *
 * Kernels:
 *   1. pro7_mt21_to_nv12      : MediaTek MT21 (16x32 Y tiles + 16x16 UV tiles)
 *                               -> linear Apple '420f' NV12 with exact edge clipping
 *   2. pro7_bgra_to_nv12      : Linear BGRA8888 (e.g. 1080x1920, 4352 B stride)
 *                               -> BT.601 full-range '420f' NV12 with edge-pixel
 *                               replication padding (e.g. 1088x1920, zero green border)
 *   3. pro7_bgra_to_nv12_half : Fused 2x2 box-filter downsample + BT.601 '420f' NV12
 *                               (e.g. 1080x1920 -> crisp 540x960 / 544x960 for VENC)
 *   4. pro7_nv12_to_bgra      : Linear '420f' NV12 -> BGRA8888 with exact [0..255]
 *                               clamping (direct framebuffer / preview fallback)
 *
 * Strict ARMv8.0-A ISA discipline:
 *   - Uses ONLY baseline ARMv8.0-A AdvSIMD instructions:
 *     LD1/ST1, LD2/ST2, LD4/ST4, UMULL/UMLAL, SMULL/SMLAL, UADDLP,
 *     USHLL, SHRN, SQRSHRUN, ZIP1/ZIP2, EOR, ADD/SUB.
 *   - ZERO FEAT_DotProd, ZERO FEAT_FP16, ZERO FEAT_LSE, ZERO FEAT_RDM.
 *   - Every NEON kernel is 100% bit-exact with its scalar reference (memcmp == 0).
 */

#ifndef PRO7_VIDEO_NEON_LOGIC_H
#define PRO7_VIDEO_NEON_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __ARM_NEON
#include <arm_neon.h>
#define PRO7_VIDEO_HAVE_NEON 1
#else
#define PRO7_VIDEO_HAVE_NEON 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Format FourCCs, Geometry Constants & Status Codes
 * ============================================================================ */

#define PRO7_VIDEO_FOURCC_MT21 0x3132544DU /* 'MT21' MediaTek 16x32 tiled NV12 */
#define PRO7_VIDEO_FOURCC_420F 0x34323066U /* '420f' Apple NV12 Full-Range */
#define PRO7_VIDEO_FOURCC_BGRA 0x42475241U /* 'BGRA' 32-bit [B, G, R, A] */

/* MediaTek MT21 macroblock tile dimensions */
#define PRO7_MT21_TILE_W        16U
#define PRO7_MT21_TILE_H_Y      32U
#define PRO7_MT21_TILE_H_UV     16U
#define PRO7_MT21_TILE_BYTES_Y  (PRO7_MT21_TILE_W * PRO7_MT21_TILE_H_Y)  /* 512 B */
#define PRO7_MT21_TILE_BYTES_UV (PRO7_MT21_TILE_W * PRO7_MT21_TILE_H_UV) /* 256 B */

/* Meizu PRO 7 canonical display / VENC / VDEC video pipeline geometry */
#define PRO7_VIDEO_PORTRAIT_W       1080U
#define PRO7_VIDEO_PORTRAIT_H       1920U
#define PRO7_VIDEO_PORTRAIT_BGRA_S  4352U /* 1088 * 4 (64 B aligned) */
#define PRO7_VIDEO_PORTRAIT_VENC_W  1088U /* ALIGN_UP(1080, 16) */
#define PRO7_VIDEO_PORTRAIT_VENC_H  1920U
#define PRO7_VIDEO_HALF_W           540U
#define PRO7_VIDEO_HALF_VENC_W      544U  /* ALIGN_UP(540, 16) */
#define PRO7_VIDEO_HALF_H           960U

#define PRO7_VIDEO_LANDSCAPE_W      1920U
#define PRO7_VIDEO_LANDSCAPE_H      1080U
#define PRO7_VIDEO_LANDSCAPE_VENC_H 1088U /* ALIGN_UP(1080, 16) */
#define PRO7_VIDEO_LANDSCAPE_MT21_H 1088U /* ALIGN_UP(1080, 32) */

/* Safety bounds preventing 32-bit arithmetic wraparound */
#define PRO7_VIDEO_MAX_DIM    16384U
#define PRO7_VIDEO_MAX_STRIDE 65536U

typedef enum {
	PRO7_VIDEO_OK           =  0,
	PRO7_VIDEO_ERR_NULL     = -1,
	PRO7_VIDEO_ERR_DIMS     = -2,
	PRO7_VIDEO_ERR_STRIDE   = -3,
	PRO7_VIDEO_ERR_OVERFLOW = -4
} pro7_video_status_t;

static inline const char *
pro7_video_backend_name(void)
{
#if PRO7_VIDEO_HAVE_NEON
	return "armv8.0-a-neon";
#else
	return "scalar-c11";
#endif
}

static inline uint32_t
pro7_video_align_up(uint32_t value, uint32_t align)
{
	if (align == 0U || (align & (align - 1U)) != 0U) {
		return value;
	}
	uint32_t mask = align - 1U;
	if (value > UINT32_MAX - mask) {
		return 0U;
	}
	return (value + mask) & ~mask;
}

static inline size_t
pro7_mt21_y_plane_size(uint32_t width, uint32_t height, uint32_t mt21_y_stride)
{
	if (width == 0U || height == 0U || width > PRO7_VIDEO_MAX_DIM || height > PRO7_VIDEO_MAX_DIM) {
		return 0U;
	}
	uint32_t stride = (mt21_y_stride == 0U) ? pro7_video_align_up(width, PRO7_MT21_TILE_W) : mt21_y_stride;
	uint32_t aligned_h = pro7_video_align_up(height, PRO7_MT21_TILE_H_Y);
	if (stride < pro7_video_align_up(width, PRO7_MT21_TILE_W) ||
	    (stride & (PRO7_MT21_TILE_W - 1U)) != 0U ||
	    stride > PRO7_VIDEO_MAX_STRIDE || aligned_h == 0U) {
		return 0U;
	}
	return (size_t)stride * (size_t)aligned_h;
}

static inline size_t
pro7_mt21_uv_plane_size(uint32_t width, uint32_t height, uint32_t mt21_uv_stride)
{
	if (width == 0U || height == 0U || (width & 1U) != 0U || (height & 1U) != 0U ||
	    width > PRO7_VIDEO_MAX_DIM || height > PRO7_VIDEO_MAX_DIM) {
		return 0U;
	}
	uint32_t stride = (mt21_uv_stride == 0U) ? pro7_video_align_up(width, PRO7_MT21_TILE_W) : mt21_uv_stride;
	uint32_t aligned_uv_h = pro7_video_align_up(height >> 1, PRO7_MT21_TILE_H_UV);
	if (stride < pro7_video_align_up(width, PRO7_MT21_TILE_W) ||
	    (stride & (PRO7_MT21_TILE_W - 1U)) != 0U ||
	    stride > PRO7_VIDEO_MAX_STRIDE || aligned_uv_h == 0U) {
		return 0U;
	}
	return (size_t)stride * (size_t)aligned_uv_h;
}

/* Freestanding byte copy / fill helpers (zero libc dependency) */
static inline void
pro7_video_copy_bytes(uint8_t *dst, const uint8_t *src, size_t n)
{
	size_t i = 0U;
#if PRO7_VIDEO_HAVE_NEON
	for (; i + 16U <= n; i += 16U) {
		vst1q_u8(dst + i, vld1q_u8(src + i));
	}
#endif
	for (; i < n; i++) {
		dst[i] = src[i];
	}
}

static inline void
pro7_video_fill_u8(uint8_t *dst, uint8_t val, size_t n)
{
	size_t i = 0U;
#if PRO7_VIDEO_HAVE_NEON
	if (n >= 16U) {
		uint8x16_t vv = vdupq_n_u8(val);
		for (; i + 16U <= n; i += 16U) {
			vst1q_u8(dst + i, vv);
		}
	}
#endif
	for (; i < n; i++) {
		dst[i] = val;
	}
}

static inline void
pro7_video_fill_uv_pair(uint8_t *dst, uint8_t u, uint8_t v, size_t byte_count)
{
	for (size_t i = 0U; i + 1U < byte_count; i += 2U) {
		dst[i]      = u;
		dst[i + 1U] = v;
	}
}

/* ============================================================================
 * 2. Kernel 1: MediaTek MT21 (16x32 Y + 16x16 UV) -> Linear NV12 ('420f')
 *
 * MT21 memory layout:
 *   Y plane:
 *     - Tiles of 16 bytes x 32 rows = 512 bytes each (row-major within tile).
 *     - tiles_x = mt21_y_stride / 16 tiles per tile row.
 *     - Tile (tx, ty) starts at ((size_t)ty * tiles_x + tx) * 512.
 *     - Row r (0..31) inside tile is at tile_base + r * 16.
 *   UV plane (interleaved Cb, Cr):
 *     - Tiles of 16 bytes (8 UV pairs) x 16 chroma rows = 256 bytes each.
 *     - uv_tiles_x = mt21_uv_stride / 16 tiles per tile row.
 *     - Tile (tx, ty) starts at ((size_t)ty * uv_tiles_x + tx) * 256.
 *     - Row r (0..15) inside tile is at tile_base + r * 16.
 *
 * Handles non-multiple-of-16 widths (e.g. 1080 = 67*16 + 8) and non-multiple-of-32
 * heights (e.g. 1080 = 33*32 + 24) with exact edge clipping (zero OOB writes).
 * ============================================================================ */

static inline pro7_video_status_t
pro7_mt21_validate(const uint8_t *mt21_y,
                   const uint8_t *mt21_uv,
                   uint32_t *io_y_stride,
                   uint32_t *io_uv_stride,
                   uint8_t *dst_y,
                   uint8_t *dst_uv,
                   uint32_t dst_y_stride,
                   uint32_t dst_uv_stride,
                   uint32_t width,
                   uint32_t height)
{
	if (mt21_y == NULL || mt21_uv == NULL || dst_y == NULL || dst_uv == NULL) {
		return PRO7_VIDEO_ERR_NULL;
	}
	if (width == 0U || height == 0U || (width & 1U) != 0U || (height & 1U) != 0U ||
	    width > PRO7_VIDEO_MAX_DIM || height > PRO7_VIDEO_MAX_DIM) {
		return PRO7_VIDEO_ERR_DIMS;
	}
	uint32_t min_tile_stride = pro7_video_align_up(width, PRO7_MT21_TILE_W);
	uint32_t ys  = (*io_y_stride == 0U) ? min_tile_stride : *io_y_stride;
	uint32_t uvs = (*io_uv_stride == 0U) ? ys : *io_uv_stride;

	if (ys < min_tile_stride || (ys & (PRO7_MT21_TILE_W - 1U)) != 0U ||
	    uvs < min_tile_stride || (uvs & (PRO7_MT21_TILE_W - 1U)) != 0U ||
	    ys > PRO7_VIDEO_MAX_STRIDE || uvs > PRO7_VIDEO_MAX_STRIDE ||
	    dst_y_stride < width || dst_uv_stride < width ||
	    dst_y_stride > PRO7_VIDEO_MAX_STRIDE || dst_uv_stride > PRO7_VIDEO_MAX_STRIDE) {
		return PRO7_VIDEO_ERR_STRIDE;
	}
	*io_y_stride  = ys;
	*io_uv_stride = uvs;
	return PRO7_VIDEO_OK;
}

/* Helper: tile linear NV12 into MT21 (useful for verification, tests & bench) */
static inline pro7_video_status_t
pro7_nv12_to_mt21_scalar(const uint8_t *src_y,
                         const uint8_t *src_uv,
                         uint32_t src_y_stride,
                         uint32_t src_uv_stride,
                         uint8_t *mt21_y,
                         uint8_t *mt21_uv,
                         uint32_t mt21_y_stride,
                         uint32_t mt21_uv_stride,
                         uint32_t width,
                         uint32_t height)
{
	if (src_y == NULL || src_uv == NULL || mt21_y == NULL || mt21_uv == NULL) {
		return PRO7_VIDEO_ERR_NULL;
	}
	if (width == 0U || height == 0U || (width & 1U) != 0U || (height & 1U) != 0U ||
	    width > PRO7_VIDEO_MAX_DIM || height > PRO7_VIDEO_MAX_DIM) {
		return PRO7_VIDEO_ERR_DIMS;
	}
	uint32_t min_tile_stride = pro7_video_align_up(width, PRO7_MT21_TILE_W);
	uint32_t ys  = (mt21_y_stride == 0U) ? min_tile_stride : mt21_y_stride;
	uint32_t uvs = (mt21_uv_stride == 0U) ? ys : mt21_uv_stride;
	if (ys < min_tile_stride || (ys & 15U) != 0U ||
	    uvs < min_tile_stride || (uvs & 15U) != 0U ||
	    ys > PRO7_VIDEO_MAX_STRIDE || uvs > PRO7_VIDEO_MAX_STRIDE ||
	    src_y_stride < width || src_uv_stride < width ||
	    src_y_stride > PRO7_VIDEO_MAX_STRIDE || src_uv_stride > PRO7_VIDEO_MAX_STRIDE) {
		return PRO7_VIDEO_ERR_STRIDE;
	}

	uint32_t tiles_x    = ys >> 4;
	uint32_t uv_tiles_x = uvs >> 4;
	uint32_t tiles_y    = (height + PRO7_MT21_TILE_H_Y - 1U) >> 5;
	uint32_t uv_height  = height >> 1;

	/* Zero-initialize MT21 planes (sentinel padding outside active WxH) */
	pro7_video_fill_u8(mt21_y, 0x00U, (size_t)ys * (size_t)(tiles_y << 5));
	pro7_video_fill_u8(mt21_uv, 0x80U, (size_t)uvs * (size_t)(tiles_y << 4));

	/* Tile Y plane (16x32 tiles) */
	for (uint32_t ty = 0U; ty < tiles_y; ty++) {
		uint32_t y_base = ty << 5;
		uint32_t rows = (y_base + PRO7_MT21_TILE_H_Y <= height)
		                ? PRO7_MT21_TILE_H_Y
		                : (height - y_base);
		for (uint32_t tx = 0U; tx < tiles_x; tx++) {
			uint32_t x_base = tx << 4;
			if (x_base >= width) {
				break;
			}
			uint32_t cols = (x_base + PRO7_MT21_TILE_W <= width)
			                ? PRO7_MT21_TILE_W
			                : (width - x_base);
			uint8_t *tile = mt21_y + (((size_t)ty * (size_t)tiles_x + (size_t)tx) << 9);
			for (uint32_t r = 0U; r < rows; r++) {
				const uint8_t *srow = src_y + (size_t)(y_base + r) * (size_t)src_y_stride + x_base;
				uint8_t *drow = tile + ((size_t)r << 4);
				for (uint32_t c = 0U; c < cols; c++) {
					drow[c] = srow[c];
				}
			}
		}
	}

	/* Tile UV plane (16x16 tiles) */
	for (uint32_t ty = 0U; ty < tiles_y; ty++) {
		uint32_t y_base = ty << 4;
		uint32_t rows = (y_base + PRO7_MT21_TILE_H_UV <= uv_height)
		                ? PRO7_MT21_TILE_H_UV
		                : (uv_height - y_base);
		for (uint32_t tx = 0U; tx < uv_tiles_x; tx++) {
			uint32_t x_base = tx << 4;
			if (x_base >= width) {
				break;
			}
			uint32_t cols = (x_base + PRO7_MT21_TILE_W <= width)
			                ? PRO7_MT21_TILE_W
			                : (width - x_base);
			uint8_t *tile = mt21_uv + (((size_t)ty * (size_t)uv_tiles_x + (size_t)tx) << 8);
			for (uint32_t r = 0U; r < rows; r++) {
				const uint8_t *srow = src_uv + (size_t)(y_base + r) * (size_t)src_uv_stride + x_base;
				uint8_t *drow = tile + ((size_t)r << 4);
				for (uint32_t c = 0U; c < cols; c++) {
					drow[c] = srow[c];
				}
			}
		}
	}

	return PRO7_VIDEO_OK;
}

static inline pro7_video_status_t
pro7_mt21_to_nv12_scalar(const uint8_t *mt21_y,
                         const uint8_t *mt21_uv,
                         uint32_t mt21_y_stride,
                         uint32_t mt21_uv_stride,
                         uint8_t *dst_y,
                         uint8_t *dst_uv,
                         uint32_t dst_y_stride,
                         uint32_t dst_uv_stride,
                         uint32_t width,
                         uint32_t height)
{
	pro7_video_status_t st = pro7_mt21_validate(
		mt21_y, mt21_uv, &mt21_y_stride, &mt21_uv_stride,
		dst_y, dst_uv, dst_y_stride, dst_uv_stride, width, height);
	if (st != PRO7_VIDEO_OK) {
		return st;
	}

	uint32_t tiles_x     = mt21_y_stride >> 4;
	uint32_t uv_tiles_x  = mt21_uv_stride >> 4;
	uint32_t full_tx     = width >> 4;
	uint32_t rem_w       = width & 15U;
	uint32_t tiles_y     = (height + PRO7_MT21_TILE_H_Y - 1U) >> 5;
	uint32_t uv_height   = height >> 1;

	/* Detile Y plane (16x32 macroblocks) */
	for (uint32_t ty = 0U; ty < tiles_y; ty++) {
		uint32_t y_base = ty << 5;
		uint32_t rows = (y_base + PRO7_MT21_TILE_H_Y <= height)
		                ? PRO7_MT21_TILE_H_Y
		                : (height - y_base);
		const uint8_t *tile_row_base = mt21_y + (((size_t)ty * (size_t)tiles_x) << 9);
		uint8_t *dst_band = dst_y + (size_t)y_base * (size_t)dst_y_stride;

		for (uint32_t tx = 0U; tx < full_tx; tx++) {
			const uint8_t *tile = tile_row_base + ((size_t)tx << 9);
			uint8_t *dst_col = dst_band + ((size_t)tx << 4);
			for (uint32_t r = 0U; r < rows; r++) {
				const uint8_t *s = tile + ((size_t)r << 4);
				uint8_t *d = dst_col + (size_t)r * (size_t)dst_y_stride;
				for (uint32_t c = 0U; c < 16U; c++) {
					d[c] = s[c];
				}
			}
		}

		if (rem_w > 0U) {
			const uint8_t *tile = tile_row_base + ((size_t)full_tx << 9);
			uint8_t *dst_col = dst_band + ((size_t)full_tx << 4);
			for (uint32_t r = 0U; r < rows; r++) {
				const uint8_t *s = tile + ((size_t)r << 4);
				uint8_t *d = dst_col + (size_t)r * (size_t)dst_y_stride;
				for (uint32_t c = 0U; c < rem_w; c++) {
					d[c] = s[c];
				}
			}
		}
	}

	/* Detile UV plane (16x16 macroblocks, interleaved Cb/Cr) */
	for (uint32_t ty = 0U; ty < tiles_y; ty++) {
		uint32_t y_base = ty << 4;
		uint32_t rows = (y_base + PRO7_MT21_TILE_H_UV <= uv_height)
		                ? PRO7_MT21_TILE_H_UV
		                : (uv_height - y_base);
		const uint8_t *tile_row_base = mt21_uv + (((size_t)ty * (size_t)uv_tiles_x) << 8);
		uint8_t *dst_band = dst_uv + (size_t)y_base * (size_t)dst_uv_stride;

		for (uint32_t tx = 0U; tx < full_tx; tx++) {
			const uint8_t *tile = tile_row_base + ((size_t)tx << 8);
			uint8_t *dst_col = dst_band + ((size_t)tx << 4);
			for (uint32_t r = 0U; r < rows; r++) {
				const uint8_t *s = tile + ((size_t)r << 4);
				uint8_t *d = dst_col + (size_t)r * (size_t)dst_uv_stride;
				for (uint32_t c = 0U; c < 16U; c++) {
					d[c] = s[c];
				}
			}
		}

		if (rem_w > 0U) {
			const uint8_t *tile = tile_row_base + ((size_t)full_tx << 8);
			uint8_t *dst_col = dst_band + ((size_t)full_tx << 4);
			for (uint32_t r = 0U; r < rows; r++) {
				const uint8_t *s = tile + ((size_t)r << 4);
				uint8_t *d = dst_col + (size_t)r * (size_t)dst_uv_stride;
				for (uint32_t c = 0U; c < rem_w; c++) {
					d[c] = s[c];
				}
			}
		}
	}

	return PRO7_VIDEO_OK;
}

#if PRO7_VIDEO_HAVE_NEON
static inline void
pro7_mt21_detile_plane_neon(const uint8_t *src_tiles,
                            uint32_t tile_stride_bytes,
                            uint32_t tile_h,
                            uint32_t tile_shift,
                            uint8_t *dst,
                            uint32_t dst_stride,
                            uint32_t width,
                            uint32_t plane_height)
{
	uint32_t tiles_x = tile_stride_bytes >> 4;
	uint32_t full_tx = width >> 4;
	uint32_t rem_w   = width & 15U;
	uint32_t tiles_y = (plane_height + tile_h - 1U) / tile_h;
	size_t   dstride = (size_t)dst_stride;

	for (uint32_t ty = 0U; ty < tiles_y; ty++) {
		uint32_t y_base = ty * tile_h;
		uint32_t rows = (y_base + tile_h <= plane_height)
		                ? tile_h
		                : (plane_height - y_base);
		const uint8_t *tile_row_base = src_tiles + (((size_t)ty * (size_t)tiles_x) << tile_shift);
		uint8_t *dst_band = dst + (size_t)y_base * dstride;

		for (uint32_t tx = 0U; tx < full_tx; tx++) {
			const uint8_t *s = tile_row_base + ((size_t)tx << tile_shift);
			uint8_t *d = dst_band + ((size_t)tx << 4);
			uint32_t r = 0U;
			for (; r + 4U <= rows; r += 4U) {
				uint8x16_t v0 = vld1q_u8(s);
				uint8x16_t v1 = vld1q_u8(s + 16);
				uint8x16_t v2 = vld1q_u8(s + 32);
				uint8x16_t v3 = vld1q_u8(s + 48);
				vst1q_u8(d, v0);
				vst1q_u8(d + dstride, v1);
				vst1q_u8(d + dstride * 2U, v2);
				vst1q_u8(d + dstride * 3U, v3);
				s += 64;
				d += dstride * 4U;
			}
			for (; r < rows; r++) {
				vst1q_u8(d, vld1q_u8(s));
				s += 16;
				d += dstride;
			}
		}

		if (rem_w > 0U) {
			const uint8_t *s = tile_row_base + ((size_t)full_tx << tile_shift);
			uint8_t *d = dst_band + ((size_t)full_tx << 4);
			if (rem_w == 8U) {
				/* Fast path for 1080-wide frames (1080 % 16 == 8) */
				for (uint32_t r = 0U; r < rows; r++) {
					vst1_u8(d, vld1_u8(s));
					s += 16;
					d += dstride;
				}
			} else if (rem_w > 8U) {
				uint32_t tail = rem_w - 8U;
				for (uint32_t r = 0U; r < rows; r++) {
					vst1_u8(d, vld1_u8(s));
					for (uint32_t c = 0U; c < tail; c++) {
						d[8U + c] = s[8U + c];
					}
					s += 16;
					d += dstride;
				}
			} else {
				for (uint32_t r = 0U; r < rows; r++) {
					for (uint32_t c = 0U; c < rem_w; c++) {
						d[c] = s[c];
					}
					s += 16;
					d += dstride;
				}
			}
		}
	}
}

static inline pro7_video_status_t
pro7_mt21_to_nv12_neon(const uint8_t *mt21_y,
                       const uint8_t *mt21_uv,
                       uint32_t mt21_y_stride,
                       uint32_t mt21_uv_stride,
                       uint8_t *dst_y,
                       uint8_t *dst_uv,
                       uint32_t dst_y_stride,
                       uint32_t dst_uv_stride,
                       uint32_t width,
                       uint32_t height)
{
	pro7_video_status_t st = pro7_mt21_validate(
		mt21_y, mt21_uv, &mt21_y_stride, &mt21_uv_stride,
		dst_y, dst_uv, dst_y_stride, dst_uv_stride, width, height);
	if (st != PRO7_VIDEO_OK) {
		return st;
	}

	pro7_mt21_detile_plane_neon(
		mt21_y, mt21_y_stride, PRO7_MT21_TILE_H_Y, 9U,
		dst_y, dst_y_stride, width, height);
	pro7_mt21_detile_plane_neon(
		mt21_uv, mt21_uv_stride, PRO7_MT21_TILE_H_UV, 8U,
		dst_uv, dst_uv_stride, width, height >> 1);
	return PRO7_VIDEO_OK;
}
#endif

static inline pro7_video_status_t
pro7_mt21_to_nv12(const uint8_t *mt21_y,
                  const uint8_t *mt21_uv,
                  uint32_t mt21_y_stride,
                  uint32_t mt21_uv_stride,
                  uint8_t *dst_y,
                  uint8_t *dst_uv,
                  uint32_t dst_y_stride,
                  uint32_t dst_uv_stride,
                  uint32_t width,
                  uint32_t height)
{
#if PRO7_VIDEO_HAVE_NEON
	return pro7_mt21_to_nv12_neon(mt21_y, mt21_uv, mt21_y_stride, mt21_uv_stride,
	                               dst_y, dst_uv, dst_y_stride, dst_uv_stride,
	                               width, height);
#else
	return pro7_mt21_to_nv12_scalar(mt21_y, mt21_uv, mt21_y_stride, mt21_uv_stride,
	                                 dst_y, dst_uv, dst_y_stride, dst_uv_stride,
	                                 width, height);
#endif
}

/* ============================================================================
 * 3. Shared BT.601 Full-Range ('420f') RGB -> YCbCr Q8 Fixed-Point Helpers
 *
 * Pure 16-bit unsigned arithmetic: zero overflow, exact gray (R=G=B => Y=R, Cb=Cr=128):
 *   Y  = (77*R + 150*G + 29*B + 128) >> 8                 in [0..255]
 *   Cb = (32896 + 127*B - (43*R + 84*G)) >> 8             in [1..255]
 *   Cr = (32896 + 127*R - (106*G + 21*B)) >> 8            in [1..255]
 * ============================================================================ */

static inline uint8_t
pro7_rgb_to_y_u8(uint32_t r, uint32_t g, uint32_t b)
{
	return (uint8_t)((77U * r + 150U * g + 29U * b + 128U) >> 8);
}

static inline uint8_t
pro7_rgb_to_cb_u8(uint32_t r, uint32_t g, uint32_t b)
{
	return (uint8_t)((32896U + 127U * b - (43U * r + 84U * g)) >> 8);
}

static inline uint8_t
pro7_rgb_to_cr_u8(uint32_t r, uint32_t g, uint32_t b)
{
	return (uint8_t)((32896U + 127U * r - (106U * g + 21U * b)) >> 8);
}

static inline void
pro7_nv12_pad_row_pair_edges(uint8_t *y0,
                             uint8_t *y1,
                             uint8_t *uv,
                             uint32_t active_w,
                             uint32_t pad_w)
{
	if (pad_w <= active_w) {
		return;
	}
	size_t pad_bytes = (size_t)(pad_w - active_w);
	pro7_video_fill_u8(y0 + active_w, y0[active_w - 1U], pad_bytes);
	pro7_video_fill_u8(y1 + active_w, y1[active_w - 1U], pad_bytes);
	pro7_video_fill_uv_pair(uv + active_w, uv[active_w - 2U], uv[active_w - 1U], pad_bytes);
}

static inline void
pro7_nv12_pad_vertical_edges(uint8_t *dst_y,
                             uint8_t *dst_uv,
                             uint32_t dst_y_stride,
                             uint32_t dst_uv_stride,
                             uint32_t pad_w,
                             uint32_t active_h,
                             uint32_t pad_h)
{
	if (pad_h <= active_h) {
		return;
	}
	const uint8_t *last_y = dst_y + (size_t)(active_h - 1U) * (size_t)dst_y_stride;
	for (uint32_t y = active_h; y < pad_h; y++) {
		pro7_video_copy_bytes(dst_y + (size_t)y * (size_t)dst_y_stride, last_y, (size_t)pad_w);
	}
	uint32_t active_uv_h = active_h >> 1;
	uint32_t pad_uv_h    = pad_h >> 1;
	const uint8_t *last_uv = dst_uv + (size_t)(active_uv_h - 1U) * (size_t)dst_uv_stride;
	for (uint32_t cy = active_uv_h; cy < pad_uv_h; cy++) {
		pro7_video_copy_bytes(dst_uv + (size_t)cy * (size_t)dst_uv_stride, last_uv, (size_t)pad_w);
	}
}

#if PRO7_VIDEO_HAVE_NEON
static inline uint8x16_t
pro7_video_rgb_to_y16_neon(uint8x16_t r, uint8x16_t g, uint8x16_t b)
{
	uint8x8_t  c77  = vdup_n_u8(77U);
	uint8x8_t  c150 = vdup_n_u8(150U);
	uint8x8_t  c29  = vdup_n_u8(29U);
	uint16x8_t r128 = vdupq_n_u16(128U);

	uint16x8_t lo = vmlal_u8(vmlal_u8(vmlal_u8(r128, vget_low_u8(r), c77),
	                                  vget_low_u8(g), c150),
	                         vget_low_u8(b), c29);
	uint16x8_t hi = vmlal_u8(vmlal_u8(vmlal_u8(r128, vget_high_u8(r), c77),
	                                  vget_high_u8(g), c150),
	                         vget_high_u8(b), c29);
	return vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8));
}

static inline uint8x8x2_t
pro7_video_rgb2x2_to_uv8_neon(uint8x16_t r0, uint8x16_t g0, uint8x16_t b0,
                              uint8x16_t r1, uint8x16_t g1, uint8x16_t b1)
{
	uint16x8_t v_two  = vdupq_n_u16(2U);
	uint16x8_t v_bias = vdupq_n_u16(32896U);

	uint8x8_t ra = vshrn_n_u16(vaddq_u16(vaddq_u16(vpaddlq_u8(r0), vpaddlq_u8(r1)), v_two), 2);
	uint8x8_t ga = vshrn_n_u16(vaddq_u16(vaddq_u16(vpaddlq_u8(g0), vpaddlq_u8(g1)), v_two), 2);
	uint8x8_t ba = vshrn_n_u16(vaddq_u16(vaddq_u16(vpaddlq_u8(b0), vpaddlq_u8(b1)), v_two), 2);

	uint16x8_t cb_pos = vmlal_u8(v_bias, ba, vdup_n_u8(127U));
	uint16x8_t cb_neg = vmlal_u8(vmull_u8(ra, vdup_n_u8(43U)), ga, vdup_n_u8(84U));
	uint8x8_t  cb     = vshrn_n_u16(vsubq_u16(cb_pos, cb_neg), 8);

	uint16x8_t cr_pos = vmlal_u8(v_bias, ra, vdup_n_u8(127U));
	uint16x8_t cr_neg = vmlal_u8(vmull_u8(ga, vdup_n_u8(106U)), ba, vdup_n_u8(21U));
	uint8x8_t  cr     = vshrn_n_u16(vsubq_u16(cr_pos, cr_neg), 8);

	uint8x8x2_t uv;
	uv.val[0] = cb;
	uv.val[1] = cr;
	return uv;
}
#endif

/* ============================================================================
 * 4. Kernel 2: BGRA8888 -> Linear BT.601 Full-Range '420f' NV12
 *              with Edge-Pixel Replication Padding (Zero Green Border!)
 * ============================================================================ */

static inline pro7_video_status_t
pro7_bgra_to_nv12_validate(const uint8_t *src_bgra,
                           uint32_t src_stride,
                           uint8_t *dst_y,
                           uint8_t *dst_uv,
                           uint32_t dst_y_stride,
                           uint32_t dst_uv_stride,
                           uint32_t width,
                           uint32_t height,
                           uint32_t *io_pad_w,
                           uint32_t *io_pad_h)
{
	if (src_bgra == NULL || dst_y == NULL || dst_uv == NULL) {
		return PRO7_VIDEO_ERR_NULL;
	}
	if (width == 0U || height == 0U || (width & 1U) != 0U || (height & 1U) != 0U ||
	    width > PRO7_VIDEO_MAX_DIM || height > PRO7_VIDEO_MAX_DIM) {
		return PRO7_VIDEO_ERR_DIMS;
	}
	uint32_t pw = (*io_pad_w == 0U) ? width : *io_pad_w;
	uint32_t ph = (*io_pad_h == 0U) ? height : *io_pad_h;
	if (pw < width || ph < height || (pw & 1U) != 0U || (ph & 1U) != 0U ||
	    pw > PRO7_VIDEO_MAX_DIM || ph > PRO7_VIDEO_MAX_DIM) {
		return PRO7_VIDEO_ERR_DIMS;
	}
	if ((size_t)src_stride < (size_t)width * 4U ||
	    src_stride > PRO7_VIDEO_MAX_STRIDE ||
	    dst_y_stride < pw || dst_uv_stride < pw ||
	    dst_y_stride > PRO7_VIDEO_MAX_STRIDE || dst_uv_stride > PRO7_VIDEO_MAX_STRIDE) {
		return PRO7_VIDEO_ERR_STRIDE;
	}
	*io_pad_w = pw;
	*io_pad_h = ph;
	return PRO7_VIDEO_OK;
}

static inline void
pro7_bgra_pair_to_nv12_scalar_range(const uint8_t *s0,
                                    const uint8_t *s1,
                                    uint8_t *y0,
                                    uint8_t *y1,
                                    uint8_t *uv,
                                    uint32_t x_start,
                                    uint32_t x_end)
{
	for (uint32_t x = x_start; x < x_end; x += 2U) {
		const uint8_t *p00 = s0 + (size_t)x * 4U;
		const uint8_t *p01 = p00 + 4;
		const uint8_t *p10 = s1 + (size_t)x * 4U;
		const uint8_t *p11 = p10 + 4;

		uint32_t b00 = p00[0], g00 = p00[1], r00 = p00[2];
		uint32_t b01 = p01[0], g01 = p01[1], r01 = p01[2];
		uint32_t b10 = p10[0], g10 = p10[1], r10 = p10[2];
		uint32_t b11 = p11[0], g11 = p11[1], r11 = p11[2];

		y0[x]      = pro7_rgb_to_y_u8(r00, g00, b00);
		y0[x + 1U] = pro7_rgb_to_y_u8(r01, g01, b01);
		y1[x]      = pro7_rgb_to_y_u8(r10, g10, b10);
		y1[x + 1U] = pro7_rgb_to_y_u8(r11, g11, b11);

		uint32_t ra = (r00 + r01 + r10 + r11 + 2U) >> 2;
		uint32_t ga = (g00 + g01 + g10 + g11 + 2U) >> 2;
		uint32_t ba = (b00 + b01 + b10 + b11 + 2U) >> 2;

		uv[x]      = pro7_rgb_to_cb_u8(ra, ga, ba);
		uv[x + 1U] = pro7_rgb_to_cr_u8(ra, ga, ba);
	}
}

static inline pro7_video_status_t
pro7_bgra_to_nv12_scalar(const uint8_t *src_bgra,
                         uint32_t src_stride,
                         uint8_t *dst_y,
                         uint8_t *dst_uv,
                         uint32_t dst_y_stride,
                         uint32_t dst_uv_stride,
                         uint32_t width,
                         uint32_t height,
                         uint32_t pad_width,
                         uint32_t pad_height)
{
	pro7_video_status_t st = pro7_bgra_to_nv12_validate(
		src_bgra, src_stride, dst_y, dst_uv, dst_y_stride, dst_uv_stride,
		width, height, &pad_width, &pad_height);
	if (st != PRO7_VIDEO_OK) {
		return st;
	}

	for (uint32_t y = 0U; y < height; y += 2U) {
		const uint8_t *s0 = src_bgra + (size_t)y * (size_t)src_stride;
		const uint8_t *s1 = s0 + (size_t)src_stride;
		uint8_t *y0 = dst_y + (size_t)y * (size_t)dst_y_stride;
		uint8_t *y1 = y0 + (size_t)dst_y_stride;
		uint8_t *uv = dst_uv + (size_t)(y >> 1) * (size_t)dst_uv_stride;

		pro7_bgra_pair_to_nv12_scalar_range(s0, s1, y0, y1, uv, 0U, width);
		pro7_nv12_pad_row_pair_edges(y0, y1, uv, width, pad_width);
	}

	pro7_nv12_pad_vertical_edges(dst_y, dst_uv, dst_y_stride, dst_uv_stride,
	                             pad_width, height, pad_height);
	return PRO7_VIDEO_OK;
}

#if PRO7_VIDEO_HAVE_NEON
static inline pro7_video_status_t
pro7_bgra_to_nv12_neon(const uint8_t *src_bgra,
                       uint32_t src_stride,
                       uint8_t *dst_y,
                       uint8_t *dst_uv,
                       uint32_t dst_y_stride,
                       uint32_t dst_uv_stride,
                       uint32_t width,
                       uint32_t height,
                       uint32_t pad_width,
                       uint32_t pad_height)
{
	pro7_video_status_t st = pro7_bgra_to_nv12_validate(
		src_bgra, src_stride, dst_y, dst_uv, dst_y_stride, dst_uv_stride,
		width, height, &pad_width, &pad_height);
	if (st != PRO7_VIDEO_OK) {
		return st;
	}

	for (uint32_t y = 0U; y < height; y += 2U) {
		const uint8_t *s0 = src_bgra + (size_t)y * (size_t)src_stride;
		const uint8_t *s1 = s0 + (size_t)src_stride;
		uint8_t *y0 = dst_y + (size_t)y * (size_t)dst_y_stride;
		uint8_t *y1 = y0 + (size_t)dst_y_stride;
		uint8_t *uv = dst_uv + (size_t)(y >> 1) * (size_t)dst_uv_stride;

		uint32_t x = 0U;
		for (; x + 16U <= width; x += 16U) {
			uint8x16x4_t p0 = vld4q_u8(s0 + (size_t)x * 4U);
			uint8x16x4_t p1 = vld4q_u8(s1 + (size_t)x * 4U);

			vst1q_u8(y0 + x, pro7_video_rgb_to_y16_neon(p0.val[2], p0.val[1], p0.val[0]));
			vst1q_u8(y1 + x, pro7_video_rgb_to_y16_neon(p1.val[2], p1.val[1], p1.val[0]));
			vst2_u8(uv + x, pro7_video_rgb2x2_to_uv8_neon(
				p0.val[2], p0.val[1], p0.val[0],
				p1.val[2], p1.val[1], p1.val[0]));
		}

		if (x < width) {
			pro7_bgra_pair_to_nv12_scalar_range(s0, s1, y0, y1, uv, x, width);
		}
		pro7_nv12_pad_row_pair_edges(y0, y1, uv, width, pad_width);
	}

	pro7_nv12_pad_vertical_edges(dst_y, dst_uv, dst_y_stride, dst_uv_stride,
	                             pad_width, height, pad_height);
	return PRO7_VIDEO_OK;
}
#endif

static inline pro7_video_status_t
pro7_bgra_to_nv12(const uint8_t *src_bgra,
                  uint32_t src_stride,
                  uint8_t *dst_y,
                  uint8_t *dst_uv,
                  uint32_t dst_y_stride,
                  uint32_t dst_uv_stride,
                  uint32_t width,
                  uint32_t height,
                  uint32_t pad_width,
                  uint32_t pad_height)
{
#if PRO7_VIDEO_HAVE_NEON
	return pro7_bgra_to_nv12_neon(src_bgra, src_stride, dst_y, dst_uv,
	                               dst_y_stride, dst_uv_stride,
	                               width, height, pad_width, pad_height);
#else
	return pro7_bgra_to_nv12_scalar(src_bgra, src_stride, dst_y, dst_uv,
	                                 dst_y_stride, dst_uv_stride,
	                                 width, height, pad_width, pad_height);
#endif
}

/* ============================================================================
 * 5. Kernel 3: Fused 2x2 Box-Filter Downsample + BT.601 Full-Range '420f' NV12
 *              (e.g. 1080x1920 BGRA -> crisp anti-aliased 540x960 / 544x960)
 *
 * Streams 4 source BGRA rows -> 2 output Y rows + 1 output UV row in a single
 * pass with zero intermediate frame buffer and exact edge-pixel replication.
 * ============================================================================ */

static inline pro7_video_status_t
pro7_bgra_to_nv12_half_validate(const uint8_t *src_bgra,
                                uint32_t src_stride,
                                uint8_t *dst_y,
                                uint8_t *dst_uv,
                                uint32_t dst_y_stride,
                                uint32_t dst_uv_stride,
                                uint32_t src_width,
                                uint32_t src_height,
                                uint32_t *io_dst_pad_w,
                                uint32_t *io_dst_pad_h)
{
	if (src_bgra == NULL || dst_y == NULL || dst_uv == NULL) {
		return PRO7_VIDEO_ERR_NULL;
	}
	if (src_width < 4U || src_height < 4U ||
	    (src_width & 3U) != 0U || (src_height & 3U) != 0U ||
	    src_width > PRO7_VIDEO_MAX_DIM || src_height > PRO7_VIDEO_MAX_DIM) {
		return PRO7_VIDEO_ERR_DIMS;
	}
	uint32_t out_w = src_width >> 1;
	uint32_t out_h = src_height >> 1;
	uint32_t pw = (*io_dst_pad_w == 0U) ? out_w : *io_dst_pad_w;
	uint32_t ph = (*io_dst_pad_h == 0U) ? out_h : *io_dst_pad_h;

	if (pw < out_w || ph < out_h || (pw & 1U) != 0U || (ph & 1U) != 0U ||
	    pw > PRO7_VIDEO_MAX_DIM || ph > PRO7_VIDEO_MAX_DIM) {
		return PRO7_VIDEO_ERR_DIMS;
	}
	if ((size_t)src_stride < (size_t)src_width * 4U ||
	    src_stride > PRO7_VIDEO_MAX_STRIDE ||
	    dst_y_stride < pw || dst_uv_stride < pw ||
	    dst_y_stride > PRO7_VIDEO_MAX_STRIDE || dst_uv_stride > PRO7_VIDEO_MAX_STRIDE) {
		return PRO7_VIDEO_ERR_STRIDE;
	}
	*io_dst_pad_w = pw;
	*io_dst_pad_h = ph;
	return PRO7_VIDEO_OK;
}

static inline void
pro7_box2x2_bgra_px(const uint8_t *row_a,
                    const uint8_t *row_b,
                    uint32_t sx,
                    uint32_t *out_r,
                    uint32_t *out_g,
                    uint32_t *out_b)
{
	const uint8_t *p00 = row_a + (size_t)sx * 4U;
	const uint8_t *p01 = p00 + 4;
	const uint8_t *p10 = row_b + (size_t)sx * 4U;
	const uint8_t *p11 = p10 + 4;

	*out_b = ((uint32_t)p00[0] + (uint32_t)p01[0] + (uint32_t)p10[0] + (uint32_t)p11[0] + 2U) >> 2;
	*out_g = ((uint32_t)p00[1] + (uint32_t)p01[1] + (uint32_t)p10[1] + (uint32_t)p11[1] + 2U) >> 2;
	*out_r = ((uint32_t)p00[2] + (uint32_t)p01[2] + (uint32_t)p10[2] + (uint32_t)p11[2] + 2U) >> 2;
}

static inline void
pro7_bgra_half_quad_scalar_range(const uint8_t *s0,
                                 const uint8_t *s1,
                                 const uint8_t *s2,
                                 const uint8_t *s3,
                                 uint8_t *y0,
                                 uint8_t *y1,
                                 uint8_t *uv,
                                 uint32_t ox_start,
                                 uint32_t ox_end)
{
	for (uint32_t ox = ox_start; ox < ox_end; ox += 2U) {
		uint32_t r00, g00, b00, r01, g01, b01;
		uint32_t r10, g10, b10, r11, g11, b11;

		pro7_box2x2_bgra_px(s0, s1, ox * 2U,      &r00, &g00, &b00);
		pro7_box2x2_bgra_px(s0, s1, ox * 2U + 2U, &r01, &g01, &b01);
		pro7_box2x2_bgra_px(s2, s3, ox * 2U,      &r10, &g10, &b10);
		pro7_box2x2_bgra_px(s2, s3, ox * 2U + 2U, &r11, &g11, &b11);

		y0[ox]      = pro7_rgb_to_y_u8(r00, g00, b00);
		y0[ox + 1U] = pro7_rgb_to_y_u8(r01, g01, b01);
		y1[ox]      = pro7_rgb_to_y_u8(r10, g10, b10);
		y1[ox + 1U] = pro7_rgb_to_y_u8(r11, g11, b11);

		uint32_t ra = (r00 + r01 + r10 + r11 + 2U) >> 2;
		uint32_t ga = (g00 + g01 + g10 + g11 + 2U) >> 2;
		uint32_t ba = (b00 + b01 + b10 + b11 + 2U) >> 2;

		uv[ox]      = pro7_rgb_to_cb_u8(ra, ga, ba);
		uv[ox + 1U] = pro7_rgb_to_cr_u8(ra, ga, ba);
	}
}

static inline pro7_video_status_t
pro7_bgra_to_nv12_half_scalar(const uint8_t *src_bgra,
                              uint32_t src_stride,
                              uint8_t *dst_y,
                              uint8_t *dst_uv,
                              uint32_t dst_y_stride,
                              uint32_t dst_uv_stride,
                              uint32_t src_width,
                              uint32_t src_height,
                              uint32_t dst_pad_width,
                              uint32_t dst_pad_height)
{
	pro7_video_status_t st = pro7_bgra_to_nv12_half_validate(
		src_bgra, src_stride, dst_y, dst_uv, dst_y_stride, dst_uv_stride,
		src_width, src_height, &dst_pad_width, &dst_pad_height);
	if (st != PRO7_VIDEO_OK) {
		return st;
	}

	uint32_t out_w = src_width >> 1;
	uint32_t out_h = src_height >> 1;

	for (uint32_t oy = 0U; oy < out_h; oy += 2U) {
		const uint8_t *s0 = src_bgra + (size_t)(oy * 2U) * (size_t)src_stride;
		const uint8_t *s1 = s0 + (size_t)src_stride;
		const uint8_t *s2 = s1 + (size_t)src_stride;
		const uint8_t *s3 = s2 + (size_t)src_stride;

		uint8_t *y0 = dst_y + (size_t)oy * (size_t)dst_y_stride;
		uint8_t *y1 = y0 + (size_t)dst_y_stride;
		uint8_t *uv = dst_uv + (size_t)(oy >> 1) * (size_t)dst_uv_stride;

		pro7_bgra_half_quad_scalar_range(s0, s1, s2, s3, y0, y1, uv, 0U, out_w);
		pro7_nv12_pad_row_pair_edges(y0, y1, uv, out_w, dst_pad_width);
	}

	pro7_nv12_pad_vertical_edges(dst_y, dst_uv, dst_y_stride, dst_uv_stride,
	                             dst_pad_width, out_h, dst_pad_height);
	return PRO7_VIDEO_OK;
}

#if PRO7_VIDEO_HAVE_NEON
static inline uint8x16_t
pro7_box2x2_16_neon(uint8x16_t a_lo, uint8x16_t a_hi,
                    uint8x16_t b_lo, uint8x16_t b_hi)
{
	uint16x8_t v_two = vdupq_n_u16(2U);
	uint8x8_t lo = vshrn_n_u16(vaddq_u16(vaddq_u16(vpaddlq_u8(a_lo), vpaddlq_u8(b_lo)), v_two), 2);
	uint8x8_t hi = vshrn_n_u16(vaddq_u16(vaddq_u16(vpaddlq_u8(a_hi), vpaddlq_u8(b_hi)), v_two), 2);
	return vcombine_u8(lo, hi);
}

static inline pro7_video_status_t
pro7_bgra_to_nv12_half_neon(const uint8_t *src_bgra,
                            uint32_t src_stride,
                            uint8_t *dst_y,
                            uint8_t *dst_uv,
                            uint32_t dst_y_stride,
                            uint32_t dst_uv_stride,
                            uint32_t src_width,
                            uint32_t src_height,
                            uint32_t dst_pad_width,
                            uint32_t dst_pad_height)
{
	pro7_video_status_t st = pro7_bgra_to_nv12_half_validate(
		src_bgra, src_stride, dst_y, dst_uv, dst_y_stride, dst_uv_stride,
		src_width, src_height, &dst_pad_width, &dst_pad_height);
	if (st != PRO7_VIDEO_OK) {
		return st;
	}

	uint32_t out_w = src_width >> 1;
	uint32_t out_h = src_height >> 1;

	for (uint32_t oy = 0U; oy < out_h; oy += 2U) {
		const uint8_t *s0 = src_bgra + (size_t)(oy * 2U) * (size_t)src_stride;
		const uint8_t *s1 = s0 + (size_t)src_stride;
		const uint8_t *s2 = s1 + (size_t)src_stride;
		const uint8_t *s3 = s2 + (size_t)src_stride;

		uint8_t *y0 = dst_y + (size_t)oy * (size_t)dst_y_stride;
		uint8_t *y1 = y0 + (size_t)dst_y_stride;
		uint8_t *uv = dst_uv + (size_t)(oy >> 1) * (size_t)dst_uv_stride;

		uint32_t ox = 0U;
		for (; ox + 16U <= out_w; ox += 16U) {
			size_t sx_off = (size_t)ox * 8U; /* 2 src px/out px * 4 B/px */

			/* Top 2 source rows -> 16 downsampled RGB pixels (row 0) */
			uint8x16x4_t a0 = vld4q_u8(s0 + sx_off);
			uint8x16x4_t a1 = vld4q_u8(s0 + sx_off + 64U);
			uint8x16x4_t b0 = vld4q_u8(s1 + sx_off);
			uint8x16x4_t b1 = vld4q_u8(s1 + sx_off + 64U);

			uint8x16_t vb0 = pro7_box2x2_16_neon(a0.val[0], a1.val[0], b0.val[0], b1.val[0]);
			uint8x16_t vg0 = pro7_box2x2_16_neon(a0.val[1], a1.val[1], b0.val[1], b1.val[1]);
			uint8x16_t vr0 = pro7_box2x2_16_neon(a0.val[2], a1.val[2], b0.val[2], b1.val[2]);
			vst1q_u8(y0 + ox, pro7_video_rgb_to_y16_neon(vr0, vg0, vb0));

			/* Bottom 2 source rows -> 16 downsampled RGB pixels (row 1) */
			uint8x16x4_t c0 = vld4q_u8(s2 + sx_off);
			uint8x16x4_t c1 = vld4q_u8(s2 + sx_off + 64U);
			uint8x16x4_t d0 = vld4q_u8(s3 + sx_off);
			uint8x16x4_t d1 = vld4q_u8(s3 + sx_off + 64U);

			uint8x16_t vb1 = pro7_box2x2_16_neon(c0.val[0], c1.val[0], d0.val[0], d1.val[0]);
			uint8x16_t vg1 = pro7_box2x2_16_neon(c0.val[1], c1.val[1], d0.val[1], d1.val[1]);
			uint8x16_t vr1 = pro7_box2x2_16_neon(c0.val[2], c1.val[2], d0.val[2], d1.val[2]);
			vst1q_u8(y1 + ox, pro7_video_rgb_to_y16_neon(vr1, vg1, vb1));

			/* Fused 4:2:0 chroma directly from downsampled RGB registers */
			vst2_u8(uv + ox, pro7_video_rgb2x2_to_uv8_neon(vr0, vg0, vb0, vr1, vg1, vb1));
		}

		if (ox < out_w) {
			pro7_bgra_half_quad_scalar_range(s0, s1, s2, s3, y0, y1, uv, ox, out_w);
		}
		pro7_nv12_pad_row_pair_edges(y0, y1, uv, out_w, dst_pad_width);
	}

	pro7_nv12_pad_vertical_edges(dst_y, dst_uv, dst_y_stride, dst_uv_stride,
	                             dst_pad_width, out_h, dst_pad_height);
	return PRO7_VIDEO_OK;
}
#endif

static inline pro7_video_status_t
pro7_bgra_to_nv12_half(const uint8_t *src_bgra,
                       uint32_t src_stride,
                       uint8_t *dst_y,
                       uint8_t *dst_uv,
                       uint32_t dst_y_stride,
                       uint32_t dst_uv_stride,
                       uint32_t src_width,
                       uint32_t src_height,
                       uint32_t dst_pad_width,
                       uint32_t dst_pad_height)
{
#if PRO7_VIDEO_HAVE_NEON
	return pro7_bgra_to_nv12_half_neon(src_bgra, src_stride, dst_y, dst_uv,
	                                    dst_y_stride, dst_uv_stride,
	                                    src_width, src_height,
	                                    dst_pad_width, dst_pad_height);
#else
	return pro7_bgra_to_nv12_half_scalar(src_bgra, src_stride, dst_y, dst_uv,
	                                      dst_y_stride, dst_uv_stride,
	                                      src_width, src_height,
	                                      dst_pad_width, dst_pad_height);
#endif
}

/* ============================================================================
 * 6. Kernel 4: Linear '420f' NV12 -> BGRA8888 with Exact [0..255] Clamping
 *
 * Q6 signed 16-bit inverse BT.601 full-range (zero int16_t overflow):
 *   D = Cb - 128 in [-128..127], E = Cr - 128 in [-128..127]
 *   R = sat_u8((Y * 64 +  90 * E + 32) >> 6)            max 27782, min -11488
 *   G = sat_u8((Y * 64 -  22 * D - 46 * E + 32) >> 6)   max 25056, min  -8604
 *   B = sat_u8((Y * 64 + 113 * D + 32) >> 6)            max 30703, min -14432
 *   A = 255
 *
 * Bit-exact correspondence with ARMv8.0-A SQRSHRUN (vqrshrun_n_s16(..., 6)).
 * ============================================================================ */

static inline pro7_video_status_t
pro7_nv12_to_bgra_validate(const uint8_t *src_y,
                           const uint8_t *src_uv,
                           uint32_t src_y_stride,
                           uint32_t src_uv_stride,
                           uint8_t *dst_bgra,
                           uint32_t dst_stride,
                           uint32_t width,
                           uint32_t height)
{
	if (src_y == NULL || src_uv == NULL || dst_bgra == NULL) {
		return PRO7_VIDEO_ERR_NULL;
	}
	if (width == 0U || height == 0U || (width & 1U) != 0U || (height & 1U) != 0U ||
	    width > PRO7_VIDEO_MAX_DIM || height > PRO7_VIDEO_MAX_DIM) {
		return PRO7_VIDEO_ERR_DIMS;
	}
	if (src_y_stride < width || src_uv_stride < width ||
	    src_y_stride > PRO7_VIDEO_MAX_STRIDE || src_uv_stride > PRO7_VIDEO_MAX_STRIDE ||
	    (size_t)dst_stride < (size_t)width * 4U || dst_stride > PRO7_VIDEO_MAX_STRIDE) {
		return PRO7_VIDEO_ERR_STRIDE;
	}
	return PRO7_VIDEO_OK;
}

static inline uint8_t
pro7_clamp_q6_u8(int32_t acc_q6)
{
	int32_t v = acc_q6 + 32;
	if (v <= 0) {
		return 0U;
	}
	uint32_t u = (uint32_t)v >> 6;
	return (u > 255U) ? 255U : (uint8_t)u;
}

static inline void
pro7_nv12_pair_to_bgra_scalar_range(const uint8_t *y0,
                                    const uint8_t *y1,
                                    const uint8_t *uv,
                                    uint8_t *d0,
                                    uint8_t *d1,
                                    uint32_t x_start,
                                    uint32_t x_end)
{
	for (uint32_t x = x_start; x < x_end; x += 2U) {
		int32_t d = (int32_t)uv[x] - 128;
		int32_t e = (int32_t)uv[x + 1U] - 128;

		int32_t cr_r = 90 * e;
		int32_t cg_g = -22 * d - 46 * e;
		int32_t cb_b = 113 * d;

		int32_t y00 = (int32_t)y0[x] * 64;
		int32_t y01 = (int32_t)y0[x + 1U] * 64;
		int32_t y10 = (int32_t)y1[x] * 64;
		int32_t y11 = (int32_t)y1[x + 1U] * 64;

		uint8_t *p00 = d0 + (size_t)x * 4U;
		p00[0] = pro7_clamp_q6_u8(y00 + cb_b);
		p00[1] = pro7_clamp_q6_u8(y00 + cg_g);
		p00[2] = pro7_clamp_q6_u8(y00 + cr_r);
		p00[3] = 0xFFU;

		p00[4] = pro7_clamp_q6_u8(y01 + cb_b);
		p00[5] = pro7_clamp_q6_u8(y01 + cg_g);
		p00[6] = pro7_clamp_q6_u8(y01 + cr_r);
		p00[7] = 0xFFU;

		uint8_t *p10 = d1 + (size_t)x * 4U;
		p10[0] = pro7_clamp_q6_u8(y10 + cb_b);
		p10[1] = pro7_clamp_q6_u8(y10 + cg_g);
		p10[2] = pro7_clamp_q6_u8(y10 + cr_r);
		p10[3] = 0xFFU;

		p10[4] = pro7_clamp_q6_u8(y11 + cb_b);
		p10[5] = pro7_clamp_q6_u8(y11 + cg_g);
		p10[6] = pro7_clamp_q6_u8(y11 + cr_r);
		p10[7] = 0xFFU;
	}
}

static inline pro7_video_status_t
pro7_nv12_to_bgra_scalar(const uint8_t *src_y,
                         const uint8_t *src_uv,
                         uint32_t src_y_stride,
                         uint32_t src_uv_stride,
                         uint8_t *dst_bgra,
                         uint32_t dst_stride,
                         uint32_t width,
                         uint32_t height)
{
	pro7_video_status_t st = pro7_nv12_to_bgra_validate(
		src_y, src_uv, src_y_stride, src_uv_stride,
		dst_bgra, dst_stride, width, height);
	if (st != PRO7_VIDEO_OK) {
		return st;
	}

	for (uint32_t y = 0U; y < height; y += 2U) {
		const uint8_t *y0 = src_y + (size_t)y * (size_t)src_y_stride;
		const uint8_t *y1 = y0 + (size_t)src_y_stride;
		const uint8_t *uv = src_uv + (size_t)(y >> 1) * (size_t)src_uv_stride;
		uint8_t *d0 = dst_bgra + (size_t)y * (size_t)dst_stride;
		uint8_t *d1 = d0 + (size_t)dst_stride;

		pro7_nv12_pair_to_bgra_scalar_range(y0, y1, uv, d0, d1, 0U, width);
	}
	return PRO7_VIDEO_OK;
}

#if PRO7_VIDEO_HAVE_NEON
static inline void
pro7_nv12_emit_bgra16_neon(uint8x16_t vy,
                           int16x8_t cb_lo, int16x8_t cb_hi,
                           int16x8_t cg_lo, int16x8_t cg_hi,
                           int16x8_t cr_lo, int16x8_t cr_hi,
                           uint8x16_t v_alpha,
                           uint8_t *dst_bgra16)
{
	int16x8_t y_lo = vreinterpretq_s16_u16(vshll_n_u8(vget_low_u8(vy), 6));
	int16x8_t y_hi = vreinterpretq_s16_u16(vshll_n_u8(vget_high_u8(vy), 6));

	uint8x16x4_t bgra;
	bgra.val[0] = vcombine_u8(vqrshrun_n_s16(vaddq_s16(y_lo, cb_lo), 6),
	                          vqrshrun_n_s16(vaddq_s16(y_hi, cb_hi), 6));
	bgra.val[1] = vcombine_u8(vqrshrun_n_s16(vaddq_s16(y_lo, cg_lo), 6),
	                          vqrshrun_n_s16(vaddq_s16(y_hi, cg_hi), 6));
	bgra.val[2] = vcombine_u8(vqrshrun_n_s16(vaddq_s16(y_lo, cr_lo), 6),
	                          vqrshrun_n_s16(vaddq_s16(y_hi, cr_hi), 6));
	bgra.val[3] = v_alpha;
	vst4q_u8(dst_bgra16, bgra);
}

static inline pro7_video_status_t
pro7_nv12_to_bgra_neon(const uint8_t *src_y,
                       const uint8_t *src_uv,
                       uint32_t src_y_stride,
                       uint32_t src_uv_stride,
                       uint8_t *dst_bgra,
                       uint32_t dst_stride,
                       uint32_t width,
                       uint32_t height)
{
	pro7_video_status_t st = pro7_nv12_to_bgra_validate(
		src_y, src_uv, src_y_stride, src_uv_stride,
		dst_bgra, dst_stride, width, height);
	if (st != PRO7_VIDEO_OK) {
		return st;
	}

	uint8x8_t  v_xor80 = vdup_n_u8(0x80U);
	int8x8_t   c_90    = vdup_n_s8(90);
	int8x8_t   c_m22   = vdup_n_s8(-22);
	int8x8_t   c_m46   = vdup_n_s8(-46);
	int8x8_t   c_113   = vdup_n_s8(113);
	uint8x16_t v_alpha = vdupq_n_u8(0xFFU);

	for (uint32_t y = 0U; y < height; y += 2U) {
		const uint8_t *y0 = src_y + (size_t)y * (size_t)src_y_stride;
		const uint8_t *y1 = y0 + (size_t)src_y_stride;
		const uint8_t *uv = src_uv + (size_t)(y >> 1) * (size_t)src_uv_stride;
		uint8_t *d0 = dst_bgra + (size_t)y * (size_t)dst_stride;
		uint8_t *d1 = d0 + (size_t)dst_stride;

		uint32_t x = 0U;
		for (; x + 16U <= width; x += 16U) {
			uint8x8x2_t vuv = vld2_u8(uv + x);
			int8x8_t d8 = vreinterpret_s8_u8(veor_u8(vuv.val[0], v_xor80));
			int8x8_t e8 = vreinterpret_s8_u8(veor_u8(vuv.val[1], v_xor80));

			int16x8_t cr = vmull_s8(e8, c_90);
			int16x8_t cg = vmlal_s8(vmull_s8(d8, c_m22), e8, c_m46);
			int16x8_t cb = vmull_s8(d8, c_113);

			int16x8_t cr_lo = vzip1q_s16(cr, cr);
			int16x8_t cr_hi = vzip2q_s16(cr, cr);
			int16x8_t cg_lo = vzip1q_s16(cg, cg);
			int16x8_t cg_hi = vzip2q_s16(cg, cg);
			int16x8_t cb_lo = vzip1q_s16(cb, cb);
			int16x8_t cb_hi = vzip2q_s16(cb, cb);

			pro7_nv12_emit_bgra16_neon(vld1q_u8(y0 + x),
			                           cb_lo, cb_hi, cg_lo, cg_hi, cr_lo, cr_hi,
			                           v_alpha, d0 + (size_t)x * 4U);
			pro7_nv12_emit_bgra16_neon(vld1q_u8(y1 + x),
			                           cb_lo, cb_hi, cg_lo, cg_hi, cr_lo, cr_hi,
			                           v_alpha, d1 + (size_t)x * 4U);
		}

		if (x < width) {
			pro7_nv12_pair_to_bgra_scalar_range(y0, y1, uv, d0, d1, x, width);
		}
	}
	return PRO7_VIDEO_OK;
}
#endif

static inline pro7_video_status_t
pro7_nv12_to_bgra(const uint8_t *src_y,
                  const uint8_t *src_uv,
                  uint32_t src_y_stride,
                  uint32_t src_uv_stride,
                  uint8_t *dst_bgra,
                  uint32_t dst_stride,
                  uint32_t width,
                  uint32_t height)
{
#if PRO7_VIDEO_HAVE_NEON
	return pro7_nv12_to_bgra_neon(src_y, src_uv, src_y_stride, src_uv_stride,
	                               dst_bgra, dst_stride, width, height);
#else
	return pro7_nv12_to_bgra_scalar(src_y, src_uv, src_y_stride, src_uv_stride,
	                                 dst_bgra, dst_stride, width, height);
#endif
}

#ifdef __cplusplus
}
#endif

#endif /* PRO7_VIDEO_NEON_LOGIC_H */

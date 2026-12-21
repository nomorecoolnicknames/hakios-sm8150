/*
 * pro7_camera_isp_logic.h
 *
 * Pure freestanding C11 ARMv8.0-A NEON + bit-exact scalar Camera ISP,
 * Dual-IMX386 RGB + Monochrome Luminance Fusion, Rear-AMOLED Live Selfie
 * Crop/Downscaler (/var/run/meizu-rear-selfie.shm), and RT5081 Shutter
 * Flash-Sync Helper (<= 2400 ms hard ceiling) for Meizu PRO 7 (MT6757CD /
 * Cortex-A53, ARMv8.0-A, iOS 16.5).
 *
 * STRICT ARMv8.0-A ISA SAFETY:
 *   - Uses ONLY baseline ARMv8.0-A AdvSIMD (NEON) intrinsics.
 *   - ZERO FEAT_DotProd (UDOT/SDOT), ZERO FEAT_FP16, ZERO FEAT_LSE atomics.
 *   - Every NEON kernel has a bit-exact scalar reference implementation
 *     (define PRO7_ISP_FORCE_SCALAR to disable NEON dispatch).
 *
 * KERNEL & USERLAND ABI ALIGNMENT:
 *   - /dev/hakios-camera (RWFRAME1 MIPI RAW10, Wave-1 mz10 mtk_meizu_camera.c)
 *   - /var/run/meizu-rear-selfie.shm (MZSF NV12, Wave-2 P7-05 meizu_rear_iosd.c)
 *   - iOS CMCapture / CoreVideo kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ('420f')
 *   - RT5081 PMU FLED strobe register map (I2C5 0x34, <= 2400 ms hard ceiling)
 *
 * Freestanding C11: zero libc, zero libm, zero heap allocations.
 * Compiles cleanly with -std=c11 -Wall -Wextra -Werror -Wpedantic.
 */

#ifndef PRO7_CAMERA_ISP_LOGIC_H
#define PRO7_CAMERA_ISP_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__ARM_NEON) && !defined(PRO7_ISP_FORCE_SCALAR)
#include <arm_neon.h>
#define PRO7_ISP_HAVE_NEON 1
#else
#define PRO7_ISP_HAVE_NEON 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Hardware, Kernel & iOS Pixel Format ABI Constants
 * ============================================================================ */

/* iOS CoreVideo kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ('420f') */
#define PRO7_CV_PIXEL_FORMAT_420F       0x34323066U

/* /dev/hakios-camera ABI (exact match to bsd/sys/hakios.camera.h & mz10) */
#define PRO7_HAKIOS_CAMERA_DEVICE       "/dev/hakios-camera"
#define PRO7_HAKIOS_CAMERA_MAGIC        "RWFRAME1"
#define PRO7_HAKIOS_FRAME_FMT_RAW10     1U
#define PRO7_HAKIOS_NO_FOCUS            0xFFFFFFFFU

#define PRO7_BAYER_RGGB                 0U
#define PRO7_BAYER_GRBG                 1U
#define PRO7_BAYER_GBRG                 2U
#define PRO7_BAYER_BGGR                 3U

#define PRO7_SENSOR_WIDE                1U /* Sony IMX386 12 MP RGB (RGGB) */
#define PRO7_SENSOR_FRONT               2U /* Samsung S5K3P8SP 16 MP (GBRG) */
#define PRO7_SENSOR_MONO                3U /* Sony IMX386 12 MP Monochrome */

#define PRO7_MODE_PREVIEW               0U /* 2016x1508 (IMX386) / 2304x1728 (S5K3P8SP) */
#define PRO7_MODE_FULL                  1U /* 4032x3016 (IMX386) / 4608x3456 (S5K3P8SP) */

#define PRO7_IMX386_BLACK_LEVEL         64U
#define PRO7_S5K3P8SP_BLACK_LEVEL       64U
#define PRO7_RAW10_MAX                  1023U
#define PRO7_RAW10_WHITE_SIGNAL         959U /* 1023 - 64 */
#define PRO7_ISP_MAX_WIDTH              4608U

/* Exact 120-byte /dev/hakios-camera RWFRAME1 header */
typedef struct {
	char     magic[8];        /* "RWFRAME1" */
	uint32_t header_bytes;    /* 120 */
	uint32_t width;
	uint32_t height;
	uint32_t stride;          /* bytes per MIPI RAW10 line */
	uint32_t format;          /* 1 = MIPI RAW10 */
	uint32_t bayer;           /* 0=RGGB, 1=GRBG, 2=GBRG, 3=BGGR */
	uint32_t black;           /* black level in 10-bit steps (64) */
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
	uint32_t sensor;          /* 1=wide, 2=front, 3=mono */
	uint32_t mode;            /* 0=preview, 1=full */
	uint32_t focus;
	uint32_t reserved[4];     /* [0]=orientation, [1]=is_mono */
} pro7_hakios_camera_frame_t;

enum {
	PRO7_HAKIOS_CMD_EXPOSURE = 1U,
	PRO7_HAKIOS_CMD_KEEP     = 2U,
	PRO7_HAKIOS_CMD_SENSOR   = 3U,
	PRO7_HAKIOS_CMD_FOCUS    = 4U
};

typedef struct {
	uint32_t command;
	uint32_t bytes;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
} pro7_hakios_camera_cmd_t;

/* Exact /var/run/meizu-rear-selfie.shm ABI (matches P7-05 meizu_rear_iosd.c) */
#define PRO7_SELFIE_SHM_PATH            "/var/run/meizu-rear-selfie.shm"
#define PRO7_SELFIE_SHM_MAGIC           0x4D5A5346U /* "MZSF" */
#define PRO7_SELFIE_FMT_NV12            0U
#define PRO7_SELFIE_FMT_RGB888          1U
#define PRO7_SELFIE_SHM_DATA_OFFSET     64U         /* 64-byte aligned plane0 offset */

/* Rear AMOLED RM67162 panel & P7-05 Mode-4 selfie viewport dimensions */
#define PRO7_REAR_AMOLED_W              240U
#define PRO7_REAR_AMOLED_H              536U
#define PRO7_REAR_VIEWPORT_W            224U
#define PRO7_REAR_VIEWPORT_H            372U

typedef struct {
	uint32_t magic;       /* PRO7_SELFIE_SHM_MAGIC ("MZSF") */
	uint32_t seq;         /* Monotonic frame sequence */
	uint32_t fmt;         /* PRO7_SELFIE_FMT_NV12 (0) or RGB888 (1) */
	uint16_t width;       /* Even pixel width (e.g. 224 or 240) */
	uint16_t height;      /* Even pixel height (e.g. 372 or 536) */
	uint32_t stride0;     /* Y plane row stride in bytes */
	uint32_t stride1;     /* UV plane row stride in bytes */
	uint32_t plane0_off;  /* Byte offset of Y plane from start of SHM */
	uint32_t plane1_off;  /* Byte offset of UV plane from start of SHM */
	uint32_t total_size;  /* Total valid mapped size in bytes */
	uint32_t reserved;    /* Must be 0 */
} meizu_rear_selfie_shm_t;

/* Compile-time ABI size assertions */
typedef char pro7_assert_rwframe_sz[(sizeof(pro7_hakios_camera_frame_t) == 120U) ? 1 : -1];
typedef char pro7_assert_shm_hdr_sz[(sizeof(meizu_rear_selfie_shm_t) == 40U) ? 1 : -1];

/* ============================================================================
 * 2. Portable Fixed-Point & Memory Helpers (Zero libc / Zero UB)
 * ============================================================================ */

static inline void
pro7_isp_memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (size_t i = 0U; i < n; i++) {
		d[i] = s[i];
	}
}

static inline void
pro7_isp_memzero(void *dst, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	for (size_t i = 0U; i < n; i++) {
		d[i] = 0U;
	}
}

/*
 * Bit-exact arithmetic right shift for signed int32_t matching ARMv8 SSHR
 * (floor division by 2^shift) without relying on implementation-defined C
 * signed right-shift behavior.
 */
static inline int32_t
pro7_ashr_s32(int32_t v, unsigned int shift)
{
	if (v >= 0) {
		return (int32_t)((uint32_t)v >> shift);
	}
	/* Compute floor(v / 2^shift) using unsigned magnitude to avoid UB */
	uint32_t mag = (uint32_t)(-(v + 1)) + 1U;
	uint32_t mask = (1U << shift) - 1U;
	uint32_t q = (mag + mask) >> shift;
	return -(int32_t)q;
}

static inline int32_t
pro7_clamp_s32(int32_t v, int32_t lo, int32_t hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

static inline uint16_t
pro7_u16_abs_diff(uint16_t a, uint16_t b)
{
	return (a >= b) ? (uint16_t)(a - b) : (uint16_t)(b - a);
}

static inline uint32_t
pro7_raw10_line_bytes(uint32_t width)
{
	return (width * 10U + 7U) / 8U;
}

static inline bool
pro7_validate_rwframe_hdr(const pro7_hakios_camera_frame_t *hdr)
{
	static const char k_magic[8] = { 'R', 'W', 'F', 'R', 'A', 'M', 'E', '1' };
	if (hdr == NULL) {
		return false;
	}
	for (size_t i = 0U; i < 8U; i++) {
		if (hdr->magic[i] != k_magic[i]) {
			return false;
		}
	}
	if (hdr->header_bytes != (uint32_t)sizeof(pro7_hakios_camera_frame_t)) {
		return false;
	}
	if (hdr->format != PRO7_HAKIOS_FRAME_FMT_RAW10 || hdr->bayer > 3U) {
		return false;
	}
	if (hdr->width < 4U || hdr->height < 2U || (hdr->width & 3U) != 0U || (hdr->height & 1U) != 0U) {
		return false;
	}
	if (hdr->width > PRO7_ISP_MAX_WIDTH || hdr->stride < pro7_raw10_line_bytes(hdr->width)) {
		return false;
	}
	return true;
}

/* ============================================================================
 * 3. Stage 1: MIPI RAW10 Pack & Unpack + Black-Level Subtraction
 *    (5 bytes -> 4 x 10-bit pixels; ARMv8.0-A NEON bit-exact with scalar)
 * ============================================================================ */

static inline bool
pro7_raw10_pack_line(const uint16_t *src_u16, uint32_t width, uint8_t *dst_raw10)
{
	if (src_u16 == NULL || dst_raw10 == NULL || (width & 3U) != 0U) {
		return false;
	}
	uint32_t groups = width >> 2;
	for (uint32_t g = 0U; g < groups; g++) {
		const uint16_t *p = src_u16 + (size_t)g * 4U;
		uint8_t *o = dst_raw10 + (size_t)g * 5U;
		uint16_t p0 = p[0] & 0x03FFU;
		uint16_t p1 = p[1] & 0x03FFU;
		uint16_t p2 = p[2] & 0x03FFU;
		uint16_t p3 = p[3] & 0x03FFU;
		o[0] = (uint8_t)(p0 >> 2);
		o[1] = (uint8_t)(p1 >> 2);
		o[2] = (uint8_t)(p2 >> 2);
		o[3] = (uint8_t)(p3 >> 2);
		o[4] = (uint8_t)((p0 & 3U) | ((p1 & 3U) << 2) | ((p2 & 3U) << 4) | ((p3 & 3U) << 6));
	}
	return true;
}

static inline bool
pro7_raw10_unpack_line_scalar(const uint8_t *src_raw10,
                              uint32_t width,
                              uint16_t black_level,
                              uint16_t *dst_u16)
{
	if (src_raw10 == NULL || dst_u16 == NULL || (width & 3U) != 0U) {
		return false;
	}
	uint32_t groups = width >> 2;
	for (uint32_t g = 0U; g < groups; g++) {
		const uint8_t *s = src_raw10 + (size_t)g * 5U;
		uint16_t *d = dst_u16 + (size_t)g * 4U;
		uint8_t lsb = s[4];
		uint16_t p0 = (uint16_t)(((uint16_t)s[0] << 2) | ((lsb >> 0) & 3U));
		uint16_t p1 = (uint16_t)(((uint16_t)s[1] << 2) | ((lsb >> 2) & 3U));
		uint16_t p2 = (uint16_t)(((uint16_t)s[2] << 2) | ((lsb >> 4) & 3U));
		uint16_t p3 = (uint16_t)(((uint16_t)s[3] << 2) | ((lsb >> 6) & 3U));
		d[0] = (p0 > black_level) ? (uint16_t)(p0 - black_level) : 0U;
		d[1] = (p1 > black_level) ? (uint16_t)(p1 - black_level) : 0U;
		d[2] = (p2 > black_level) ? (uint16_t)(p2 - black_level) : 0U;
		d[3] = (p3 > black_level) ? (uint16_t)(p3 - black_level) : 0U;
	}
	return true;
}

#if PRO7_ISP_HAVE_NEON
/*
 * ARMv8.0-A NEON MIPI RAW10 unpacker + saturating black-level subtraction.
 * Processes 16 pixels (20 bytes) per iteration using baseline TBL + USHL + UXTL + UQSUB.
 * Strictly stays inside the 20-byte window (loads bytes [0..15] and [4..19]).
 */
static inline bool
pro7_raw10_unpack_line_neon(const uint8_t *src_raw10,
                            uint32_t width,
                            uint16_t black_level,
                            uint16_t *dst_u16)
{
	static const uint8_t k_msb_idx[16] = {
		0U,  1U,  2U,  3U,
		5U,  6U,  7U,  8U,
		10U, 11U, 12U, 13U,
		15U, 28U, 29U, 30U
	};
	static const uint8_t k_lsb_idx[16] = {
		4U,  4U,  4U,  4U,
		9U,  9U,  9U,  9U,
		14U, 14U, 14U, 14U,
		31U, 31U, 31U, 31U
	};
	static const int8_t k_lsb_shift[16] = {
		0, -2, -4, -6,
		0, -2, -4, -6,
		0, -2, -4, -6,
		0, -2, -4, -6
	};

	if (src_raw10 == NULL || dst_u16 == NULL || (width & 3U) != 0U) {
		return false;
	}

	uint8x16_t v_msb_idx   = vld1q_u8(k_msb_idx);
	uint8x16_t v_lsb_idx   = vld1q_u8(k_lsb_idx);
	int8x16_t  v_lsb_shift = vld1q_s8(k_lsb_shift);
	uint8x16_t v_mask3     = vdupq_n_u8(3U);
	uint16x8_t v_black     = vdupq_n_u16(black_level);

	uint32_t x = 0U;
	for (; x + 16U <= width; x += 16U) {
		const uint8_t *s = src_raw10 + ((size_t)x >> 2) * 5U;
		uint8x16x2_t tbl;
		tbl.val[0] = vld1q_u8(s);
		tbl.val[1] = vld1q_u8(s + 4U);

		uint8x16_t msbs = vqtbl2q_u8(tbl, v_msb_idx);
		uint8x16_t lsbs = vandq_u8(vshlq_u8(vqtbl2q_u8(tbl, v_lsb_idx), v_lsb_shift), v_mask3);

		uint16x8_t lo = vorrq_u16(vshlq_n_u16(vmovl_u8(vget_low_u8(msbs)), 2),
		                          vmovl_u8(vget_low_u8(lsbs)));
		uint16x8_t hi = vorrq_u16(vshlq_n_u16(vmovl_u8(vget_high_u8(msbs)), 2),
		                          vmovl_u8(vget_high_u8(lsbs)));

		lo = vqsubq_u16(lo, v_black);
		hi = vqsubq_u16(hi, v_black);

		vst1q_u16(dst_u16 + x, lo);
		vst1q_u16(dst_u16 + x + 8U, hi);
	}

	if (x < width) {
		return pro7_raw10_unpack_line_scalar(src_raw10 + ((size_t)x >> 2) * 5U,
		                                     width - x, black_level, dst_u16 + x);
	}
	return true;
}
#endif

static inline bool
pro7_raw10_unpack_line(const uint8_t *src_raw10,
                       uint32_t width,
                       uint16_t black_level,
                       uint16_t *dst_u16)
{
#if PRO7_ISP_HAVE_NEON
	return pro7_raw10_unpack_line_neon(src_raw10, width, black_level, dst_u16);
#else
	return pro7_raw10_unpack_line_scalar(src_raw10, width, black_level, dst_u16);
#endif
}

/* ============================================================================
 * 4. Stage 2: Edge-Aware Bilinear + Green-Channel Bayer Demosaic
 *    Supports all 4 Bayer patterns: RGGB (0), GRBG (1), GBRG (2), BGGR (3).
 *    ARMv8.0-A NEON (LD2/URHADD/UABD/CMHI/BSL/ST2) bit-exact with scalar.
 * ============================================================================ */

/* Returns true if row y contains Red pixels (else Blue pixels). */
static inline bool
pro7_bayer_row_is_r(uint32_t bayer, uint32_t y)
{
	/* RGGB(0): even=R; GRBG(1): even=R; GBRG(2): odd=R; BGGR(3): odd=R */
	uint32_t b = bayer & 3U;
	bool even_y = ((y & 1U) == 0U);
	return (b <= 1U) ? even_y : !even_y;
}

/* Returns true if even columns (x=0,2,4,...) on row y are chroma (R or B), false if Green. */
static inline bool
pro7_bayer_even_col_is_chroma(uint32_t bayer, uint32_t y)
{
	/*
	 * RGGB(0): y even -> R,G (even=chroma); y odd -> G,B (even=G)
	 * GRBG(1): y even -> G,R (even=G);      y odd -> B,G (even=chroma)
	 * GBRG(2): y even -> G,B (even=G);      y odd -> R,G (even=chroma)
	 * BGGR(3): y even -> B,G (even=chroma); y odd -> G,R (even=G)
	 */
	uint32_t b = bayer & 3U;
	bool even_y = ((y & 1U) == 0U);
	if (b == PRO7_BAYER_RGGB || b == PRO7_BAYER_BGGR) {
		return even_y;
	}
	return !even_y;
}

/*
 * Edge-aware green interpolation at a chroma (R or B) site:
 * compares horizontal |gl - gr| vs vertical |gu - gd| gradient and interpolates
 * strictly along the lower-gradient edge, falling back to 4-way bilinear on tie.
 */
static inline uint16_t
pro7_edge_interp_green(uint16_t gl, uint16_t gr, uint16_t gu, uint16_t gd)
{
	uint16_t dh = pro7_u16_abs_diff(gl, gr);
	uint16_t dv = pro7_u16_abs_diff(gu, gd);
	if (dh < dv) {
		return (uint16_t)(((uint32_t)gl + (uint32_t)gr + 1U) >> 1);
	}
	if (dv < dh) {
		return (uint16_t)(((uint32_t)gu + (uint32_t)gd + 1U) >> 1);
	}
	return (uint16_t)(((uint32_t)gl + (uint32_t)gr + (uint32_t)gu + (uint32_t)gd + 2U) >> 2);
}

static inline void
pro7_demosaic_pixel_scalar(const uint16_t *up,
                           const uint16_t *cur,
                           const uint16_t *dn,
                           uint32_t width,
                           uint32_t x,
                           bool row_is_r,
                           bool even_is_chroma,
                           uint16_t *out_r,
                           uint16_t *out_g,
                           uint16_t *out_b)
{
	/* Mirror-clamp x=0 -> (1,1) and x=w-1 -> (w-2,w-2) to preserve exact Bayer parity */
	uint32_t xl = (x > 0U) ? (x - 1U) : 1U;
	uint32_t xr = (x + 1U < width) ? (x + 1U) : (width - 2U);
	bool is_chroma = (((x & 1U) == 0U) == even_is_chroma);
	uint16_t c = cur[x];

	if (is_chroma) {
		uint16_t g_interp = pro7_edge_interp_green(cur[xl], cur[xr], up[x], dn[x]);
		uint16_t opp = (uint16_t)(((uint32_t)up[xl] + (uint32_t)up[xr] +
		                           (uint32_t)dn[xl] + (uint32_t)dn[xr] + 2U) >> 2);
		if (row_is_r) {
			out_r[x] = c;
			out_g[x] = g_interp;
			out_b[x] = opp;
		} else {
			out_r[x] = opp;
			out_g[x] = g_interp;
			out_b[x] = c;
		}
	} else {
		uint16_t horiz = (uint16_t)(((uint32_t)cur[xl] + (uint32_t)cur[xr] + 1U) >> 1);
		uint16_t vert  = (uint16_t)(((uint32_t)up[x] + (uint32_t)dn[x] + 1U) >> 1);
		out_g[x] = c;
		if (row_is_r) {
			out_r[x] = horiz;
			out_b[x] = vert;
		} else {
			out_r[x] = vert;
			out_b[x] = horiz;
		}
	}
}

static inline void
pro7_demosaic_row_scalar(const uint16_t *up,
                         const uint16_t *cur,
                         const uint16_t *dn,
                         uint32_t width,
                         uint32_t y,
                         uint32_t bayer,
                         uint16_t *out_r,
                         uint16_t *out_g,
                         uint16_t *out_b)
{
	if (up == NULL || cur == NULL || dn == NULL ||
	    out_r == NULL || out_g == NULL || out_b == NULL || width < 4U) {
		return;
	}
	bool row_is_r = pro7_bayer_row_is_r(bayer, y);
	bool even_is_chroma = pro7_bayer_even_col_is_chroma(bayer, y);
	for (uint32_t x = 0U; x < width; x++) {
		pro7_demosaic_pixel_scalar(up, cur, dn, width, x, row_is_r, even_is_chroma,
		                           out_r, out_g, out_b);
	}
}

#if PRO7_ISP_HAVE_NEON
/*
 * ARMv8.0-A NEON edge-aware Bayer demosaic row kernel.
 * De-interleaves 16 interior pixels via vld2q_u16 into 8 chroma sites + 8 green sites,
 * evaluates edge-directed green (URHADD/UABD/CMHI/BSL) and diagonal bilinear (ADD/USHR),
 * and re-interleaves via vst2q_u16. 100% bit-exact with pro7_demosaic_row_scalar.
 */
static inline void
pro7_demosaic_row_neon(const uint16_t *up,
                       const uint16_t *cur,
                       const uint16_t *dn,
                       uint32_t width,
                       uint32_t y,
                       uint32_t bayer,
                       uint16_t *out_r,
                       uint16_t *out_g,
                       uint16_t *out_b)
{
	if (up == NULL || cur == NULL || dn == NULL ||
	    out_r == NULL || out_g == NULL || out_b == NULL || width < 4U) {
		return;
	}
	bool row_is_r = pro7_bayer_row_is_r(bayer, y);
	bool even_is_chroma = pro7_bayer_even_col_is_chroma(bayer, y);

	/* Left border (x = 0, 1) via scalar mirror-clamped kernel */
	pro7_demosaic_pixel_scalar(up, cur, dn, width, 0U, row_is_r, even_is_chroma, out_r, out_g, out_b);
	pro7_demosaic_pixel_scalar(up, cur, dn, width, 1U, row_is_r, even_is_chroma, out_r, out_g, out_b);

	uint16x8_t v_two = vdupq_n_u16(2U);
	uint32_t x = 2U; /* Strictly even starting x so val[0]=even cols, val[1]=odd cols */

	for (; x + 16U <= width - 1U; x += 16U) {
		uint16x8x2_t c_m1 = vld2q_u16(cur + x - 1U);
		uint16x8x2_t c_0  = vld2q_u16(cur + x);
		uint16x8x2_t c_p1 = vld2q_u16(cur + x + 1U);

		uint16x8x2_t u_m1 = vld2q_u16(up + x - 1U);
		uint16x8x2_t u_0  = vld2q_u16(up + x);
		uint16x8x2_t u_p1 = vld2q_u16(up + x + 1U);

		uint16x8x2_t d_m1 = vld2q_u16(dn + x - 1U);
		uint16x8x2_t d_0  = vld2q_u16(dn + x);
		uint16x8x2_t d_p1 = vld2q_u16(dn + x + 1U);

		/*
		 * For lane k (k=0 -> even cols x+2i; k=1 -> odd cols x+2i+1):
		 *   center = c_0.val[k], left = c_m1.val[k], right = c_p1.val[k]
		 *   up_c   = u_0.val[k], up_l = u_m1.val[k], up_r  = u_p1.val[k]
		 *   dn_c   = d_0.val[k], dn_l = d_m1.val[k], dn_r  = d_p1.val[k]
		 */
		int ch_lane = even_is_chroma ? 0 : 1;
		int g_lane  = even_is_chroma ? 1 : 0;

		/* --- Chroma sites (8 pixels in ch_lane) --- */
		uint16x8_t ch_self = c_0.val[ch_lane];
		uint16x8_t gl      = c_m1.val[ch_lane];
		uint16x8_t gr      = c_p1.val[ch_lane];
		uint16x8_t gu      = u_0.val[ch_lane];
		uint16x8_t gd      = d_0.val[ch_lane];

		uint16x8_t gh      = vrhaddq_u16(gl, gr);
		uint16x8_t gv      = vrhaddq_u16(gu, gd);
		uint16x8_t dh      = vabdq_u16(gl, gr);
		uint16x8_t dv      = vabdq_u16(gu, gd);
		uint16x8_t g4      = vshrq_n_u16(vaddq_u16(vaddq_u16(vaddq_u16(gl, gr),
		                                                     vaddq_u16(gu, gd)), v_two), 2);
		uint16x8_t m_h     = vcltq_u16(dh, dv);
		uint16x8_t m_v     = vcltq_u16(dv, dh);
		uint16x8_t ch_g    = vbslq_u16(m_h, gh, vbslq_u16(m_v, gv, g4));

		uint16x8_t ch_opp  = vshrq_n_u16(vaddq_u16(vaddq_u16(vaddq_u16(u_m1.val[ch_lane], u_p1.val[ch_lane]),
		                                                     vaddq_u16(d_m1.val[ch_lane], d_p1.val[ch_lane])),
		                                           v_two), 2);

		/* --- Green sites (8 pixels in g_lane) --- */
		uint16x8_t g_self  = c_0.val[g_lane];
		uint16x8_t g_horiz = vrhaddq_u16(c_m1.val[g_lane], c_p1.val[g_lane]);
		uint16x8_t g_vert  = vrhaddq_u16(u_0.val[g_lane], d_0.val[g_lane]);

		uint16x8x2_t st_r, st_g, st_b;
		st_g.val[ch_lane] = ch_g;
		st_g.val[g_lane]  = g_self;

		if (row_is_r) {
			st_r.val[ch_lane] = ch_self;
			st_b.val[ch_lane] = ch_opp;
			st_r.val[g_lane]  = g_horiz;
			st_b.val[g_lane]  = g_vert;
		} else {
			st_r.val[ch_lane] = ch_opp;
			st_b.val[ch_lane] = ch_self;
			st_r.val[g_lane]  = g_vert;
			st_b.val[g_lane]  = g_horiz;
		}

		vst2q_u16(out_r + x, st_r);
		vst2q_u16(out_g + x, st_g);
		vst2q_u16(out_b + x, st_b);
	}

	/* Scalar tail + right border */
	for (; x < width; x++) {
		pro7_demosaic_pixel_scalar(up, cur, dn, width, x, row_is_r, even_is_chroma,
		                           out_r, out_g, out_b);
	}
}
#endif

static inline void
pro7_demosaic_row(const uint16_t *up,
                  const uint16_t *cur,
                  const uint16_t *dn,
                  uint32_t width,
                  uint32_t y,
                  uint32_t bayer,
                  uint16_t *out_r,
                  uint16_t *out_g,
                  uint16_t *out_b)
{
#if PRO7_ISP_HAVE_NEON
	pro7_demosaic_row_neon(up, cur, dn, width, y, bayer, out_r, out_g, out_b);
#else
	pro7_demosaic_row_scalar(up, cur, dn, width, y, bayer, out_r, out_g, out_b);
#endif
}

/* ============================================================================
 * 5. Stage 3: Fixed-Point Gray-World AWB + 3x3 sRGB CCM + 256-Entry Gamma LUT
 * ============================================================================ */

#define PRO7_AWB_UNITY_Q8               256U
#define PRO7_AWB_MIN_GAIN_Q8            128U  /* 0.5x */
#define PRO7_AWB_MAX_GAIN_Q8            1024U /* 4.0x */

/* Scale factor mapping linear [0..959] -> [0..255]: round(255 * 65536 / 959) = 17426 */
#define PRO7_LIN10_TO_8_MUL             17426U

typedef struct {
	uint16_t r_q8;        /* Q8.8 fixed-point R gain (256 = 1.0x) */
	uint16_t g_q8;        /* Q8.8 fixed-point G gain (256 = 1.0x) */
	uint16_t b_q8;        /* Q8.8 fixed-point B gain (256 = 1.0x) */
	uint16_t reserved;
	uint32_t valid_cells; /* Non-saturated, above-noise cells measured */
	uint32_t mean_r;      /* Mean R in 10-bit steps */
	uint32_t mean_g;      /* Mean G in 10-bit steps */
	uint32_t mean_b;      /* Mean B in 10-bit steps */
} pro7_awb_gains_t;

typedef struct {
	int16_t m[9]; /* Q8.8 row-major 3x3 sRGB CCM; each row sums to 256 for neutral gray */
} pro7_ccm_q8_t;

static inline pro7_awb_gains_t
pro7_awb_unity(void)
{
	pro7_awb_gains_t g;
	g.r_q8 = PRO7_AWB_UNITY_Q8;
	g.g_q8 = PRO7_AWB_UNITY_Q8;
	g.b_q8 = PRO7_AWB_UNITY_Q8;
	g.reserved = 0U;
	g.valid_cells = 0U;
	g.mean_r = 0U;
	g.mean_g = 0U;
	g.mean_b = 0U;
	return g;
}

/* Calibrated Sony IMX386 D65 sRGB CCM (Q8; rows sum to exactly 256) */
static inline pro7_ccm_q8_t
pro7_ccm_imx386_d65(void)
{
	pro7_ccm_q8_t c = {{
		 399, -113,  -30, /* sum = 256 */
		 -46,  364,  -62, /* sum = 256 */
		   5,  -87,  338  /* sum = 256 */
	}};
	return c;
}

/* Calibrated Samsung S5K3P8SP Front D65 sRGB CCM (Q8; rows sum to exactly 256) */
static inline pro7_ccm_q8_t
pro7_ccm_s5k3p8sp_d65(void)
{
	pro7_ccm_q8_t c = {{
		 374,  -92,  -26, /* sum = 256 */
		 -38,  346,  -52, /* sum = 256 */
		   8,  -72,  320  /* sum = 256 */
	}};
	return c;
}

static inline pro7_ccm_q8_t
pro7_ccm_identity(void)
{
	pro7_ccm_q8_t c = {{
		256,   0,   0,
		  0, 256,   0,
		  0,   0, 256
	}};
	return c;
}

/* Exact 256-entry IEC 61966-2-1 sRGB OETF LUT (zero libm dependency) */
static inline const uint8_t *
pro7_srgb_gamma_lut256(void)
{
	static const uint8_t k_srgb_lut[256] = {
		  0U,  13U,  22U,  28U,  34U,  38U,  42U,  46U,  50U,  53U,  56U,  59U,  61U,  64U,  66U,  69U,
		 71U,  73U,  75U,  77U,  79U,  81U,  83U,  85U,  86U,  88U,  90U,  92U,  93U,  95U,  96U,  98U,
		 99U, 101U, 102U, 104U, 105U, 106U, 108U, 109U, 110U, 112U, 113U, 114U, 115U, 117U, 118U, 119U,
		120U, 121U, 122U, 124U, 125U, 126U, 127U, 128U, 129U, 130U, 131U, 132U, 133U, 134U, 135U, 136U,
		137U, 138U, 139U, 140U, 141U, 142U, 143U, 144U, 145U, 146U, 147U, 148U, 148U, 149U, 150U, 151U,
		152U, 153U, 154U, 155U, 155U, 156U, 157U, 158U, 159U, 159U, 160U, 161U, 162U, 163U, 163U, 164U,
		165U, 166U, 167U, 167U, 168U, 169U, 170U, 170U, 171U, 172U, 173U, 173U, 174U, 175U, 175U, 176U,
		177U, 178U, 178U, 179U, 180U, 180U, 181U, 182U, 182U, 183U, 184U, 185U, 185U, 186U, 187U, 187U,
		188U, 189U, 189U, 190U, 190U, 191U, 192U, 192U, 193U, 194U, 194U, 195U, 196U, 196U, 197U, 197U,
		198U, 199U, 199U, 200U, 200U, 201U, 202U, 202U, 203U, 203U, 204U, 205U, 205U, 206U, 206U, 207U,
		208U, 208U, 209U, 209U, 210U, 210U, 211U, 212U, 212U, 213U, 213U, 214U, 214U, 215U, 215U, 216U,
		216U, 217U, 218U, 218U, 219U, 219U, 220U, 220U, 221U, 221U, 222U, 222U, 223U, 223U, 224U, 224U,
		225U, 226U, 226U, 227U, 227U, 228U, 228U, 229U, 229U, 230U, 230U, 231U, 231U, 232U, 232U, 233U,
		233U, 234U, 234U, 235U, 235U, 236U, 236U, 237U, 237U, 238U, 238U, 238U, 239U, 239U, 240U, 240U,
		241U, 241U, 242U, 242U, 243U, 243U, 244U, 244U, 245U, 245U, 246U, 246U, 246U, 247U, 247U, 248U,
		248U, 249U, 249U, 250U, 250U, 251U, 251U, 251U, 252U, 252U, 253U, 253U, 254U, 254U, 255U, 255U
	};
	return k_srgb_lut;
}

/*
 * Fixed-point Gray-World AWB estimator directly on packed MIPI RAW10.
 * Subsamples 2x2 Bayer cells with highlight (>= 900) and shadow (<= 16) gating,
 * falling back to full-frame means when gated cells are sparse.
 */
static inline void
pro7_awb_measure_raw10(const uint8_t *raw10,
                       uint32_t width,
                       uint32_t height,
                       uint32_t stride,
                       uint32_t bayer,
                       uint16_t black_level,
                       pro7_awb_gains_t *out)
{
	static const uint8_t k_r_idx[4] = { 0U, 1U, 2U, 3U };
	static const uint8_t k_b_idx[4] = { 3U, 2U, 1U, 0U };

	if (out == NULL) {
		return;
	}
	*out = pro7_awb_unity();
	if (raw10 == NULL || width < 4U || height < 2U || (width & 3U) != 0U ||
	    (height & 1U) != 0U || stride < pro7_raw10_line_bytes(width)) {
		return;
	}

	uint32_t cells_w = width >> 1;
	uint32_t cells_h = height >> 1;
	uint32_t step = (cells_w >= 64U && cells_h >= 64U) ? 4U : 1U;
	uint8_t r_pos = k_r_idx[bayer & 3U];
	uint8_t b_pos = k_b_idx[bayer & 3U];

	uint64_t sum_r = 0ULL, sum_g = 0ULL, sum_b = 0ULL;
	uint64_t all_r = 0ULL, all_g = 0ULL, all_b = 0ULL;
	uint32_t valid = 0U, total = 0U;

	for (uint32_t cy = 0U; cy < cells_h; cy += step) {
		const uint8_t *top = raw10 + (size_t)(cy * 2U) * (size_t)stride;
		const uint8_t *bot = top + stride;
		for (uint32_t cx = 0U; cx < cells_w; cx += step) {
			const uint8_t *g0 = top + (size_t)(cx >> 1) * 5U;
			const uint8_t *g1 = bot + (size_t)(cx >> 1) * 5U;
			unsigned int o = (cx & 1U) * 2U;
			uint16_t raw_v[4];
			uint16_t v[4];
			raw_v[0] = (uint16_t)(((uint16_t)g0[o] << 2) | ((g0[4] >> (o * 2U)) & 3U));
			raw_v[1] = (uint16_t)(((uint16_t)g0[o + 1U] << 2) | ((g0[4] >> (o * 2U + 2U)) & 3U));
			raw_v[2] = (uint16_t)(((uint16_t)g1[o] << 2) | ((g1[4] >> (o * 2U)) & 3U));
			raw_v[3] = (uint16_t)(((uint16_t)g1[o + 1U] << 2) | ((g1[4] >> (o * 2U + 2U)) & 3U));

			uint16_t vmax = 0U;
			for (int k = 0; k < 4; k++) {
				v[k] = (raw_v[k] > black_level) ? (uint16_t)(raw_v[k] - black_level) : 0U;
				if (v[k] > vmax) vmax = v[k];
			}
			uint32_t cr = v[r_pos];
			uint32_t cb = v[b_pos];
			uint32_t cg = 0U;
			for (int k = 0; k < 4; k++) {
				if ((uint8_t)k != r_pos && (uint8_t)k != b_pos) {
					cg += v[k];
				}
			}
			cg = (cg + 1U) >> 1;

			all_r += cr;
			all_g += cg;
			all_b += cb;
			total++;

			if (vmax < 900U && cg >= 16U) {
				sum_r += cr;
				sum_g += cg;
				sum_b += cb;
				valid++;
			}
		}
	}

	uint64_t use_r, use_g, use_b;
	uint32_t denom;
	if (valid >= 8U || (valid > 0U && valid * 8U >= total)) {
		use_r = sum_r; use_g = sum_g; use_b = sum_b; denom = valid;
	} else if (total > 0U) {
		use_r = all_r; use_g = all_g; use_b = all_b; denom = total;
	} else {
		return;
	}

	out->valid_cells = valid;
	out->mean_r = (uint32_t)(use_r / denom);
	out->mean_g = (uint32_t)(use_g / denom);
	out->mean_b = (uint32_t)(use_b / denom);

	if (use_r > 0ULL && use_g > 0ULL && use_b > 0ULL) {
		uint64_t gr = (use_g * PRO7_AWB_UNITY_Q8 + (use_r >> 1)) / use_r;
		uint64_t gb = (use_g * PRO7_AWB_UNITY_Q8 + (use_b >> 1)) / use_b;
		if (gr < PRO7_AWB_MIN_GAIN_Q8) gr = PRO7_AWB_MIN_GAIN_Q8;
		if (gr > PRO7_AWB_MAX_GAIN_Q8) gr = PRO7_AWB_MAX_GAIN_Q8;
		if (gb < PRO7_AWB_MIN_GAIN_Q8) gb = PRO7_AWB_MIN_GAIN_Q8;
		if (gb > PRO7_AWB_MAX_GAIN_Q8) gb = PRO7_AWB_MAX_GAIN_Q8;
		out->r_q8 = (uint16_t)gr;
		out->g_q8 = PRO7_AWB_UNITY_Q8;
		out->b_q8 = (uint16_t)gb;
	}
}

static inline void
pro7_color_gamma_row_scalar(const uint16_t *in_r,
                            const uint16_t *in_g,
                            const uint16_t *in_b,
                            uint32_t width,
                            const pro7_awb_gains_t *awb,
                            const pro7_ccm_q8_t *ccm,
                            const uint8_t *gamma_lut,
                            uint8_t *out_r8,
                            uint8_t *out_g8,
                            uint8_t *out_b8)
{
	if (in_r == NULL || in_g == NULL || in_b == NULL ||
	    out_r8 == NULL || out_g8 == NULL || out_b8 == NULL) {
		return;
	}
	uint32_t gr = (awb != NULL) ? awb->r_q8 : PRO7_AWB_UNITY_Q8;
	uint32_t gg = (awb != NULL) ? awb->g_q8 : PRO7_AWB_UNITY_Q8;
	uint32_t gb = (awb != NULL) ? awb->b_q8 : PRO7_AWB_UNITY_Q8;
	pro7_ccm_q8_t id = pro7_ccm_identity();
	const int16_t *m = (ccm != NULL) ? ccm->m : id.m;
	const uint8_t *lut = (gamma_lut != NULL) ? gamma_lut : pro7_srgb_gamma_lut256();

	for (uint32_t x = 0U; x < width; x++) {
		uint32_t rw = ((uint32_t)in_r[x] * gr + 128U) >> 8;
		uint32_t gw = ((uint32_t)in_g[x] * gg + 128U) >> 8;
		uint32_t bw = ((uint32_t)in_b[x] * gb + 128U) >> 8;
		if (rw > PRO7_RAW10_MAX) rw = PRO7_RAW10_MAX;
		if (gw > PRO7_RAW10_MAX) gw = PRO7_RAW10_MAX;
		if (bw > PRO7_RAW10_MAX) bw = PRO7_RAW10_MAX;

		int32_t r32 = (int32_t)rw;
		int32_t g32 = (int32_t)gw;
		int32_t b32 = (int32_t)bw;

		int32_t rc = pro7_ashr_s32((int32_t)m[0] * r32 + (int32_t)m[1] * g32 + (int32_t)m[2] * b32 + 128, 8U);
		int32_t gc = pro7_ashr_s32((int32_t)m[3] * r32 + (int32_t)m[4] * g32 + (int32_t)m[5] * b32 + 128, 8U);
		int32_t bc = pro7_ashr_s32((int32_t)m[6] * r32 + (int32_t)m[7] * g32 + (int32_t)m[8] * b32 + 128, 8U);

		uint32_t r_cl = (uint32_t)pro7_clamp_s32(rc, 0, (int32_t)PRO7_RAW10_WHITE_SIGNAL);
		uint32_t g_cl = (uint32_t)pro7_clamp_s32(gc, 0, (int32_t)PRO7_RAW10_WHITE_SIGNAL);
		uint32_t b_cl = (uint32_t)pro7_clamp_s32(bc, 0, (int32_t)PRO7_RAW10_WHITE_SIGNAL);

		uint32_t ri = (r_cl * PRO7_LIN10_TO_8_MUL + 32768U) >> 16;
		uint32_t gi = (g_cl * PRO7_LIN10_TO_8_MUL + 32768U) >> 16;
		uint32_t bi = (b_cl * PRO7_LIN10_TO_8_MUL + 32768U) >> 16;

		out_r8[x] = lut[ri];
		out_g8[x] = lut[gi];
		out_b8[x] = lut[bi];
	}
}

#if PRO7_ISP_HAVE_NEON
/*
 * ARMv8.0-A NEON AWB + 3x3 CCM + 10-to-8 scale + 256-entry sRGB gamma LUT.
 * Processes 8 pixels per iteration using baseline UMULL/SMULL/SMLAL/RSHRN/MIN/MAX.
 * 100% bit-exact with pro7_color_gamma_row_scalar.
 */
static inline void
pro7_color_gamma_row_neon(const uint16_t *in_r,
                          const uint16_t *in_g,
                          const uint16_t *in_b,
                          uint32_t width,
                          const pro7_awb_gains_t *awb,
                          const pro7_ccm_q8_t *ccm,
                          const uint8_t *gamma_lut,
                          uint8_t *out_r8,
                          uint8_t *out_g8,
                          uint8_t *out_b8)
{
	if (in_r == NULL || in_g == NULL || in_b == NULL ||
	    out_r8 == NULL || out_g8 == NULL || out_b8 == NULL) {
		return;
	}
	uint16_t gr = (awb != NULL) ? awb->r_q8 : (uint16_t)PRO7_AWB_UNITY_Q8;
	uint16_t gg = (awb != NULL) ? awb->g_q8 : (uint16_t)PRO7_AWB_UNITY_Q8;
	uint16_t gb = (awb != NULL) ? awb->b_q8 : (uint16_t)PRO7_AWB_UNITY_Q8;
	pro7_ccm_q8_t id = pro7_ccm_identity();
	const int16_t *m = (ccm != NULL) ? ccm->m : id.m;
	const uint8_t *lut = (gamma_lut != NULL) ? gamma_lut : pro7_srgb_gamma_lut256();

	uint16x8_t v_max10 = vdupq_n_u16(PRO7_RAW10_MAX);
	int32x4_t  v_r128  = vdupq_n_s32(128);
	int32x4_t  v_zero  = vdupq_n_s32(0);
	int32x4_t  v_white = vdupq_n_s32((int32_t)PRO7_RAW10_WHITE_SIGNAL);

	uint32_t x = 0U;
	for (; x + 8U <= width; x += 8U) {
		uint16x8_t r_in = vld1q_u16(in_r + x);
		uint16x8_t g_in = vld1q_u16(in_g + x);
		uint16x8_t b_in = vld1q_u16(in_b + x);

		/* AWB: (in * gain + 128) >> 8, clamped to [0..1023] */
		uint16x4_t rw_lo = vqrshrn_n_u32(vmull_n_u16(vget_low_u16(r_in), gr), 8);
		uint16x4_t rw_hi = vqrshrn_n_u32(vmull_n_u16(vget_high_u16(r_in), gr), 8);
		uint16x4_t gw_lo = vqrshrn_n_u32(vmull_n_u16(vget_low_u16(g_in), gg), 8);
		uint16x4_t gw_hi = vqrshrn_n_u32(vmull_n_u16(vget_high_u16(g_in), gg), 8);
		uint16x4_t bw_lo = vqrshrn_n_u32(vmull_n_u16(vget_low_u16(b_in), gb), 8);
		uint16x4_t bw_hi = vqrshrn_n_u32(vmull_n_u16(vget_high_u16(b_in), gb), 8);

		int16x8_t rw = vreinterpretq_s16_u16(vminq_u16(vcombine_u16(rw_lo, rw_hi), v_max10));
		int16x8_t gw = vreinterpretq_s16_u16(vminq_u16(vcombine_u16(gw_lo, gw_hi), v_max10));
		int16x8_t bw = vreinterpretq_s16_u16(vminq_u16(vcombine_u16(bw_lo, bw_hi), v_max10));

		int16x4_t r0 = vget_low_s16(rw), r1 = vget_high_s16(rw);
		int16x4_t g0 = vget_low_s16(gw), g1 = vget_high_s16(gw);
		int16x4_t b0 = vget_low_s16(bw), b1 = vget_high_s16(bw);

		/* 3x3 CCM in exact 32-bit signed arithmetic */
		int32x4_t rc0 = vmlal_n_s16(vmlal_n_s16(vmlal_n_s16(v_r128, r0, m[0]), g0, m[1]), b0, m[2]);
		int32x4_t rc1 = vmlal_n_s16(vmlal_n_s16(vmlal_n_s16(v_r128, r1, m[0]), g1, m[1]), b1, m[2]);
		int32x4_t gc0 = vmlal_n_s16(vmlal_n_s16(vmlal_n_s16(v_r128, r0, m[3]), g0, m[4]), b0, m[5]);
		int32x4_t gc1 = vmlal_n_s16(vmlal_n_s16(vmlal_n_s16(v_r128, r1, m[3]), g1, m[4]), b1, m[5]);
		int32x4_t bc0 = vmlal_n_s16(vmlal_n_s16(vmlal_n_s16(v_r128, r0, m[6]), g0, m[7]), b0, m[8]);
		int32x4_t bc1 = vmlal_n_s16(vmlal_n_s16(vmlal_n_s16(v_r128, r1, m[6]), g1, m[7]), b1, m[8]);

		rc0 = vminq_s32(vmaxq_s32(vshrq_n_s32(rc0, 8), v_zero), v_white);
		rc1 = vminq_s32(vmaxq_s32(vshrq_n_s32(rc1, 8), v_zero), v_white);
		gc0 = vminq_s32(vmaxq_s32(vshrq_n_s32(gc0, 8), v_zero), v_white);
		gc1 = vminq_s32(vmaxq_s32(vshrq_n_s32(gc1, 8), v_zero), v_white);
		bc0 = vminq_s32(vmaxq_s32(vshrq_n_s32(bc0, 8), v_zero), v_white);
		bc1 = vminq_s32(vmaxq_s32(vshrq_n_s32(bc1, 8), v_zero), v_white);

		/* Map [0..959] -> [0..255] via (val * 17426 + 32768) >> 16 */
		uint16x4_t ri0 = vrshrn_n_u32(vmull_n_u16(vqmovun_s32(rc0), PRO7_LIN10_TO_8_MUL), 16);
		uint16x4_t ri1 = vrshrn_n_u32(vmull_n_u16(vqmovun_s32(rc1), PRO7_LIN10_TO_8_MUL), 16);
		uint16x4_t gi0 = vrshrn_n_u32(vmull_n_u16(vqmovun_s32(gc0), PRO7_LIN10_TO_8_MUL), 16);
		uint16x4_t gi1 = vrshrn_n_u32(vmull_n_u16(vqmovun_s32(gc1), PRO7_LIN10_TO_8_MUL), 16);
		uint16x4_t bi0 = vrshrn_n_u32(vmull_n_u16(vqmovun_s32(bc0), PRO7_LIN10_TO_8_MUL), 16);
		uint16x4_t bi1 = vrshrn_n_u32(vmull_n_u16(vqmovun_s32(bc1), PRO7_LIN10_TO_8_MUL), 16);

		uint16_t ri_arr[8], gi_arr[8], bi_arr[8];
		vst1q_u16(ri_arr, vcombine_u16(ri0, ri1));
		vst1q_u16(gi_arr, vcombine_u16(gi0, gi1));
		vst1q_u16(bi_arr, vcombine_u16(bi0, bi1));

		for (uint32_t k = 0U; k < 8U; k++) {
			out_r8[x + k] = lut[ri_arr[k]];
			out_g8[x + k] = lut[gi_arr[k]];
			out_b8[x + k] = lut[bi_arr[k]];
		}
	}

	if (x < width) {
		pro7_color_gamma_row_scalar(in_r + x, in_g + x, in_b + x, width - x,
		                            awb, ccm, lut, out_r8 + x, out_g8 + x, out_b8 + x);
	}
}
#endif

static inline void
pro7_color_gamma_row(const uint16_t *in_r,
                     const uint16_t *in_g,
                     const uint16_t *in_b,
                     uint32_t width,
                     const pro7_awb_gains_t *awb,
                     const pro7_ccm_q8_t *ccm,
                     const uint8_t *gamma_lut,
                     uint8_t *out_r8,
                     uint8_t *out_g8,
                     uint8_t *out_b8)
{
#if PRO7_ISP_HAVE_NEON
	pro7_color_gamma_row_neon(in_r, in_g, in_b, width, awb, ccm, gamma_lut, out_r8, out_g8, out_b8);
#else
	pro7_color_gamma_row_scalar(in_r, in_g, in_b, width, awb, ccm, gamma_lut, out_r8, out_g8, out_b8);
#endif
}

/* ============================================================================
 * 6. Stage 4: BT.601 Full-Range RGB -> NV12 ('420f') Converter
 *    Pure 16-bit unsigned arithmetic: zero overflow, exact gray Cb=Cr=128.
 *    ARMv8.0-A NEON (UMULL/UMLAL/UADDLP/ST2) bit-exact with scalar.
 * ============================================================================ */

static inline void
pro7_rgb_rows_to_nv12_scalar(const uint8_t *r0,
                             const uint8_t *g0,
                             const uint8_t *b0,
                             const uint8_t *r1,
                             const uint8_t *g1,
                             const uint8_t *b1,
                             uint32_t width,
                             uint8_t *out_y0,
                             uint8_t *out_y1,
                             uint8_t *out_uv)
{
	if (r0 == NULL || g0 == NULL || b0 == NULL ||
	    r1 == NULL || g1 == NULL || b1 == NULL ||
	    out_y0 == NULL || out_y1 == NULL || out_uv == NULL || (width & 1U) != 0U) {
		return;
	}

	for (uint32_t x = 0U; x < width; x++) {
		uint32_t y0 = (77U * (uint32_t)r0[x] + 150U * (uint32_t)g0[x] + 29U * (uint32_t)b0[x] + 128U) >> 8;
		uint32_t y1 = (77U * (uint32_t)r1[x] + 150U * (uint32_t)g1[x] + 29U * (uint32_t)b1[x] + 128U) >> 8;
		out_y0[x] = (uint8_t)y0;
		out_y1[x] = (uint8_t)y1;
	}

	for (uint32_t x = 0U; x < width; x += 2U) {
		uint32_t ra = ((uint32_t)r0[x] + (uint32_t)r0[x + 1U] + (uint32_t)r1[x] + (uint32_t)r1[x + 1U] + 2U) >> 2;
		uint32_t ga = ((uint32_t)g0[x] + (uint32_t)g0[x + 1U] + (uint32_t)g1[x] + (uint32_t)g1[x + 1U] + 2U) >> 2;
		uint32_t ba = ((uint32_t)b0[x] + (uint32_t)b0[x + 1U] + (uint32_t)b1[x] + (uint32_t)b1[x + 1U] + 2U) >> 2;

		/* Exact neutral-preserving BT.601 full-range ('420f'):
		 *   Cb = (32896 + 127*B - 43*R - 84*G) >> 8  (in [1..255], gray -> 128)
		 *   Cr = (32896 + 127*R - 106*G - 21*B) >> 8 (in [1..255], gray -> 128)
		 */
		uint32_t cb = (32896U + 127U * ba - (43U * ra + 84U * ga)) >> 8;
		uint32_t cr = (32896U + 127U * ra - (106U * ga + 21U * ba)) >> 8;
		out_uv[x]      = (uint8_t)cb;
		out_uv[x + 1U] = (uint8_t)cr;
	}
}

#if PRO7_ISP_HAVE_NEON
static inline uint8x16_t
pro7_rgb_to_y16_neon(uint8x16_t r, uint8x16_t g, uint8x16_t b)
{
	uint8x8_t c77  = vdup_n_u8(77U);
	uint8x8_t c150 = vdup_n_u8(150U);
	uint8x8_t c29  = vdup_n_u8(29U);
	uint16x8_t r128 = vdupq_n_u16(128U);

	uint16x8_t lo = vmlal_u8(vmlal_u8(vmlal_u8(r128, vget_low_u8(r), c77),
	                                  vget_low_u8(g), c150),
	                         vget_low_u8(b), c29);
	uint16x8_t hi = vmlal_u8(vmlal_u8(vmlal_u8(r128, vget_high_u8(r), c77),
	                                  vget_high_u8(g), c150),
	                         vget_high_u8(b), c29);
	return vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8));
}

static inline void
pro7_rgb_rows_to_nv12_neon(const uint8_t *r0,
                           const uint8_t *g0,
                           const uint8_t *b0,
                           const uint8_t *r1,
                           const uint8_t *g1,
                           const uint8_t *b1,
                           uint32_t width,
                           uint8_t *out_y0,
                           uint8_t *out_y1,
                           uint8_t *out_uv)
{
	if (r0 == NULL || g0 == NULL || b0 == NULL ||
	    r1 == NULL || g1 == NULL || b1 == NULL ||
	    out_y0 == NULL || out_y1 == NULL || out_uv == NULL || (width & 1U) != 0U) {
		return;
	}

	uint16x8_t v_two   = vdupq_n_u16(2U);
	uint16x8_t v_bias  = vdupq_n_u16(32896U);
	uint8x8_t  c127    = vdup_n_u8(127U);
	uint8x8_t  c43     = vdup_n_u8(43U);
	uint8x8_t  c84     = vdup_n_u8(84U);
	uint8x8_t  c106    = vdup_n_u8(106U);
	uint8x8_t  c21     = vdup_n_u8(21U);

	uint32_t x = 0U;
	for (; x + 16U <= width; x += 16U) {
		uint8x16_t vr0 = vld1q_u8(r0 + x);
		uint8x16_t vg0 = vld1q_u8(g0 + x);
		uint8x16_t vb0 = vld1q_u8(b0 + x);
		uint8x16_t vr1 = vld1q_u8(r1 + x);
		uint8x16_t vg1 = vld1q_u8(g1 + x);
		uint8x16_t vb1 = vld1q_u8(b1 + x);

		vst1q_u8(out_y0 + x, pro7_rgb_to_y16_neon(vr0, vg0, vb0));
		vst1q_u8(out_y1 + x, pro7_rgb_to_y16_neon(vr1, vg1, vb1));

		/* 2x2 box average into 8 chroma samples (exact (a+b+c+d+2)>>2) */
		uint8x8_t ra = vshrn_n_u16(vaddq_u16(vaddq_u16(vpaddlq_u8(vr0), vpaddlq_u8(vr1)), v_two), 2);
		uint8x8_t ga = vshrn_n_u16(vaddq_u16(vaddq_u16(vpaddlq_u8(vg0), vpaddlq_u8(vg1)), v_two), 2);
		uint8x8_t ba = vshrn_n_u16(vaddq_u16(vaddq_u16(vpaddlq_u8(vb0), vpaddlq_u8(vb1)), v_two), 2);

		uint16x8_t cb_pos = vmlal_u8(v_bias, ba, c127);
		uint16x8_t cb_neg = vmlal_u8(vmull_u8(ra, c43), ga, c84);
		uint8x8_t  cb     = vshrn_n_u16(vsubq_u16(cb_pos, cb_neg), 8);

		uint16x8_t cr_pos = vmlal_u8(v_bias, ra, c127);
		uint16x8_t cr_neg = vmlal_u8(vmull_u8(ga, c106), ba, c21);
		uint8x8_t  cr     = vshrn_n_u16(vsubq_u16(cr_pos, cr_neg), 8);

		uint8x8x2_t uv;
		uv.val[0] = cb;
		uv.val[1] = cr;
		vst2_u8(out_uv + x, uv);
	}

	if (x < width) {
		pro7_rgb_rows_to_nv12_scalar(r0 + x, g0 + x, b0 + x,
		                             r1 + x, g1 + x, b1 + x,
		                             width - x,
		                             out_y0 + x, out_y1 + x, out_uv + x);
	}
}
#endif

static inline void
pro7_rgb_rows_to_nv12(const uint8_t *r0,
                      const uint8_t *g0,
                      const uint8_t *b0,
                      const uint8_t *r1,
                      const uint8_t *g1,
                      const uint8_t *b1,
                      uint32_t width,
                      uint8_t *out_y0,
                      uint8_t *out_y1,
                      uint8_t *out_uv)
{
#if PRO7_ISP_HAVE_NEON
	pro7_rgb_rows_to_nv12_neon(r0, g0, b0, r1, g1, b1, width, out_y0, out_y1, out_uv);
#else
	pro7_rgb_rows_to_nv12_scalar(r0, g0, b0, r1, g1, b1, width, out_y0, out_y1, out_uv);
#endif
}

/* ============================================================================
 * 7. Full-Frame Streaming RAW10 -> NV12 ('420f') ISP & Monochrome RAW10 -> Y8
 *    Row-ring architecture: fits in L1/L2 cache (~64 KiB scratch, zero heap!)
 * ============================================================================ */

/* Caller-owned line scratch for streaming ISP (no heap allocation in header) */
typedef struct {
	uint16_t raw_ring[3][PRO7_ISP_MAX_WIDTH];
	uint16_t lin_r[PRO7_ISP_MAX_WIDTH];
	uint16_t lin_g[PRO7_ISP_MAX_WIDTH];
	uint16_t lin_b[PRO7_ISP_MAX_WIDTH];
	uint8_t  rgb_r[2][PRO7_ISP_MAX_WIDTH];
	uint8_t  rgb_g[2][PRO7_ISP_MAX_WIDTH];
	uint8_t  rgb_b[2][PRO7_ISP_MAX_WIDTH];
} pro7_isp_line_scratch_t;

typedef struct {
	uint32_t         pixel_format; /* PRO7_CV_PIXEL_FORMAT_420F ('420f') */
	pro7_awb_gains_t awb;
	pro7_ccm_q8_t    ccm;
	bool             auto_awb;
	uint16_t         black_level;
} pro7_isp_config_t;

static inline void
pro7_isp_config_init_imx386(pro7_isp_config_t *cfg)
{
	if (cfg == NULL) return;
	cfg->pixel_format = PRO7_CV_PIXEL_FORMAT_420F;
	cfg->awb          = pro7_awb_unity();
	cfg->ccm          = pro7_ccm_imx386_d65();
	cfg->auto_awb     = true;
	cfg->black_level  = PRO7_IMX386_BLACK_LEVEL;
}

static inline void
pro7_isp_config_init_s5k3p8sp(pro7_isp_config_t *cfg)
{
	if (cfg == NULL) return;
	cfg->pixel_format = PRO7_CV_PIXEL_FORMAT_420F;
	cfg->awb          = pro7_awb_unity();
	cfg->ccm          = pro7_ccm_s5k3p8sp_d65();
	cfg->auto_awb     = true;
	cfg->black_level  = PRO7_S5K3P8SP_BLACK_LEVEL;
}

static inline bool
pro7_isp_raw10_to_nv12(const uint8_t *raw10,
                       uint32_t width,
                       uint32_t height,
                       uint32_t raw_stride,
                       uint32_t bayer,
                       pro7_isp_config_t *cfg,
                       pro7_isp_line_scratch_t *scratch,
                       uint8_t *dst_y,
                       uint32_t dst_y_stride,
                       uint8_t *dst_uv,
                       uint32_t dst_uv_stride)
{
	if (raw10 == NULL || cfg == NULL || scratch == NULL || dst_y == NULL || dst_uv == NULL) {
		return false;
	}
	if (width < 4U || height < 2U || (width & 3U) != 0U || (height & 1U) != 0U ||
	    width > PRO7_ISP_MAX_WIDTH || raw_stride < pro7_raw10_line_bytes(width) ||
	    dst_y_stride < width || dst_uv_stride < width) {
		return false;
	}

	if (cfg->auto_awb) {
		pro7_awb_measure_raw10(raw10, width, height, raw_stride, bayer, cfg->black_level, &cfg->awb);
	}
	const uint8_t *lut = pro7_srgb_gamma_lut256();

	/* Preload row 0 and row 1 into the 3-line sliding ring */
	if (!pro7_raw10_unpack_line(raw10, width, cfg->black_level, scratch->raw_ring[0])) {
		return false;
	}
	if (!pro7_raw10_unpack_line(raw10 + raw_stride, width, cfg->black_level, scratch->raw_ring[1])) {
		return false;
	}

	for (uint32_t y = 0U; y < height; y++) {
		if (y + 1U < height && y >= 1U) {
			if (!pro7_raw10_unpack_line(raw10 + (size_t)(y + 1U) * (size_t)raw_stride,
			                            width, cfg->black_level,
			                            scratch->raw_ring[(y + 1U) % 3U])) {
				return false;
			}
		}

		const uint16_t *cur = scratch->raw_ring[y % 3U];
		/* Mirror-clamp row 0 -> up=row[1] and row h-1 -> dn=row[h-2] to keep exact Bayer parity */
		const uint16_t *up  = (y > 0U) ? scratch->raw_ring[(y - 1U) % 3U]
		                               : scratch->raw_ring[1U];
		const uint16_t *dn  = (y + 1U < height) ? scratch->raw_ring[(y + 1U) % 3U]
		                                        : scratch->raw_ring[(height - 2U) % 3U];

		uint32_t pair_slot = y & 1U;
		pro7_demosaic_row(up, cur, dn, width, y, bayer,
		                  scratch->lin_r, scratch->lin_g, scratch->lin_b);
		pro7_color_gamma_row(scratch->lin_r, scratch->lin_g, scratch->lin_b, width,
		                     &cfg->awb, &cfg->ccm, lut,
		                     scratch->rgb_r[pair_slot],
		                     scratch->rgb_g[pair_slot],
		                     scratch->rgb_b[pair_slot]);

		if (pair_slot == 1U) {
			uint32_t y_even = y - 1U;
			pro7_rgb_rows_to_nv12(scratch->rgb_r[0], scratch->rgb_g[0], scratch->rgb_b[0],
			                      scratch->rgb_r[1], scratch->rgb_g[1], scratch->rgb_b[1],
			                      width,
			                      dst_y + (size_t)y_even * (size_t)dst_y_stride,
			                      dst_y + (size_t)y * (size_t)dst_y_stride,
			                      dst_uv + (size_t)(y_even >> 1) * (size_t)dst_uv_stride);
		}
	}

	cfg->pixel_format = PRO7_CV_PIXEL_FORMAT_420F;
	return true;
}

/*
 * Fast Monochrome IMX386 RAW10 -> 8-bit sRGB-gamma Luminance (zero Bayer demosaic!).
 * Preserves full 12 MP monochrome sharpness & 3x photon flux SNR advantage.
 */
static inline bool
pro7_mono_raw10_to_y8_scalar(const uint8_t *raw10,
                             uint32_t width,
                             uint32_t height,
                             uint32_t raw_stride,
                             uint16_t black_level,
                             uint16_t scale_q8,
                             uint16_t *line_tmp,
                             uint8_t *dst_y,
                             uint32_t dst_y_stride)
{
	if (raw10 == NULL || line_tmp == NULL || dst_y == NULL || (width & 3U) != 0U ||
	    raw_stride < pro7_raw10_line_bytes(width) || dst_y_stride < width) {
		return false;
	}
	const uint8_t *lut = pro7_srgb_gamma_lut256();
	uint32_t sc = (scale_q8 == 0U) ? 256U : (uint32_t)scale_q8;

	for (uint32_t y = 0U; y < height; y++) {
		if (!pro7_raw10_unpack_line_scalar(raw10 + (size_t)y * (size_t)raw_stride,
		                                   width, black_level, line_tmp)) {
			return false;
		}
		uint8_t *out = dst_y + (size_t)y * (size_t)dst_y_stride;
		for (uint32_t x = 0U; x < width; x++) {
			uint32_t v = ((uint32_t)line_tmp[x] * sc + 128U) >> 8;
			if (v > PRO7_RAW10_WHITE_SIGNAL) v = PRO7_RAW10_WHITE_SIGNAL;
			uint32_t idx = (v * PRO7_LIN10_TO_8_MUL + 32768U) >> 16;
			out[x] = lut[idx];
		}
	}
	return true;
}

#if PRO7_ISP_HAVE_NEON
static inline bool
pro7_mono_raw10_to_y8_neon(const uint8_t *raw10,
                           uint32_t width,
                           uint32_t height,
                           uint32_t raw_stride,
                           uint16_t black_level,
                           uint16_t scale_q8,
                           uint16_t *line_tmp,
                           uint8_t *dst_y,
                           uint32_t dst_y_stride)
{
	if (raw10 == NULL || line_tmp == NULL || dst_y == NULL || (width & 3U) != 0U ||
	    raw_stride < pro7_raw10_line_bytes(width) || dst_y_stride < width) {
		return false;
	}
	const uint8_t *lut = pro7_srgb_gamma_lut256();
	uint16_t sc = (scale_q8 == 0U) ? 256U : scale_q8;
	uint16x8_t v_white = vdupq_n_u16(PRO7_RAW10_WHITE_SIGNAL);

	for (uint32_t y = 0U; y < height; y++) {
		if (!pro7_raw10_unpack_line_neon(raw10 + (size_t)y * (size_t)raw_stride,
		                                 width, black_level, line_tmp)) {
			return false;
		}
		uint8_t *out = dst_y + (size_t)y * (size_t)dst_y_stride;
		uint32_t x = 0U;
		for (; x + 8U <= width; x += 8U) {
			uint16x8_t in = vld1q_u16(line_tmp + x);
			uint16x4_t lo = vqrshrn_n_u32(vmull_n_u16(vget_low_u16(in), sc), 8);
			uint16x4_t hi = vqrshrn_n_u32(vmull_n_u16(vget_high_u16(in), sc), 8);
			uint16x8_t cl = vminq_u16(vcombine_u16(lo, hi), v_white);
			uint16x4_t i0 = vrshrn_n_u32(vmull_n_u16(vget_low_u16(cl), PRO7_LIN10_TO_8_MUL), 16);
			uint16x4_t i1 = vrshrn_n_u32(vmull_n_u16(vget_high_u16(cl), PRO7_LIN10_TO_8_MUL), 16);
			uint16_t idx[8];
			vst1q_u16(idx, vcombine_u16(i0, i1));
			for (uint32_t k = 0U; k < 8U; k++) {
				out[x + k] = lut[idx[k]];
			}
		}
		for (; x < width; x++) {
			uint32_t v = ((uint32_t)line_tmp[x] * (uint32_t)sc + 128U) >> 8;
			if (v > PRO7_RAW10_WHITE_SIGNAL) v = PRO7_RAW10_WHITE_SIGNAL;
			uint32_t idx = (v * PRO7_LIN10_TO_8_MUL + 32768U) >> 16;
			out[x] = lut[idx];
		}
	}
	return true;
}
#endif

static inline bool
pro7_mono_raw10_to_y8(const uint8_t *raw10,
                      uint32_t width,
                      uint32_t height,
                      uint32_t raw_stride,
                      uint16_t black_level,
                      uint16_t scale_q8,
                      uint16_t *line_tmp,
                      uint8_t *dst_y,
                      uint32_t dst_y_stride)
{
#if PRO7_ISP_HAVE_NEON
	return pro7_mono_raw10_to_y8_neon(raw10, width, height, raw_stride,
	                                  black_level, scale_q8, line_tmp, dst_y, dst_y_stride);
#else
	return pro7_mono_raw10_to_y8_scalar(raw10, width, height, raw_stride,
	                                    black_level, scale_q8, line_tmp, dst_y, dst_y_stride);
#endif
}

/* ============================================================================
 * 8. Dual-IMX386 RGB + Monochrome Luminance Fusion (pro7_dual_imx386_fuse_nv12)
 *
 * Blends high-SNR Monochrome IMX386 luma into RGB IMX386 NV12 luma using an
 * ISO- and shadow-adaptive Wiener weight with per-pixel stereo parallax
 * rejection, while keeping chroma UV strictly from the RGB sensor (zero
 * color washout, +3..+6 dB low-light SNR gain).
 * ARMv8.0-A NEON bit-exact with scalar fallback.
 * ============================================================================ */

typedef struct {
	uint32_t iso_gain_q6;     /* Sensor analog gain in Q6 (64 = 1x .. 1024 = 16x) */
	uint16_t base_weight_q8;  /* Base mono weight at 1x bright [0..255] (default 128) */
	uint16_t max_weight_q8;   /* Peak low-light mono weight [0..255] (default 212) */
	uint8_t  parallax_thresh; /* |mono_y - rgb_y| full-trust ceiling (default 48) */
	uint8_t  reserved[3];
} pro7_dual_fusion_cfg_t;

typedef struct {
	uint16_t effective_weight_q8; /* Adaptive mono blend weight selected [0..255] */
	uint16_t reserved;
	uint32_t mean_rgb_y;          /* Measured scene mean RGB luma [0..255] */
	uint32_t parallax_clamped_px; /* Pixels attenuated by parallax guard */
	uint32_t total_px;
} pro7_dual_fusion_stats_t;

static inline void
pro7_dual_fusion_cfg_default(pro7_dual_fusion_cfg_t *cfg, uint32_t iso_gain_q6)
{
	if (cfg == NULL) return;
	cfg->iso_gain_q6     = (iso_gain_q6 < 64U) ? 64U : iso_gain_q6;
	cfg->base_weight_q8  = 128U; /* 50% mono at 1x bright */
	cfg->max_weight_q8   = 212U; /* ~82.8% mono in deep low light (near Wiener optimum for 3x flux) */
	cfg->parallax_thresh = 48U;
	cfg->reserved[0] = 0U;
	cfg->reserved[1] = 0U;
	cfg->reserved[2] = 0U;
}

static inline uint16_t
pro7_dual_compute_adaptive_weight(const pro7_dual_fusion_cfg_t *cfg, uint32_t mean_rgb_y)
{
	uint32_t w_base = cfg->base_weight_q8;
	uint32_t w_max  = cfg->max_weight_q8;
	if (w_max > 255U) w_max = 255U;
	if (w_base > w_max) w_base = w_max;

	/* ISO ramp: 64 (1x) -> 0%, 512 (8x) -> 100% of [w_base..w_max] span */
	uint32_t iso = cfg->iso_gain_q6;
	uint32_t iso_t = 0U; /* Q8 [0..256] */
	if (iso > 64U) {
		uint32_t num = (iso >= 512U) ? 448U : (iso - 64U);
		iso_t = (num * 256U + 224U) / 448U;
	}

	/* Shadow boost: mean_rgb_y < 112 pushes toward max_weight_q8 (up to +128 Q8) */
	uint32_t dark_t = 0U;
	if (mean_rgb_y < 112U) {
		dark_t = ((112U - mean_rgb_y) * 128U + 56U) / 112U;
	}

	uint32_t t = iso_t + dark_t;
	if (t > 256U) t = 256U;

	uint32_t w = w_base + (((w_max - w_base) * t + 128U) >> 8);
	if (w > 255U) w = 255U;
	return (uint16_t)w;
}

static inline uint32_t
pro7_measure_mean_y(const uint8_t *y_plane, uint32_t width, uint32_t height, uint32_t stride)
{
	uint64_t sum = 0ULL;
	uint32_t cnt = 0U;
	uint32_t step = (width >= 64U && height >= 64U) ? 4U : 1U;
	for (uint32_t y = 0U; y < height; y += step) {
		const uint8_t *row = y_plane + (size_t)y * (size_t)stride;
		for (uint32_t x = 0U; x < width; x += step) {
			sum += row[x];
			cnt++;
		}
	}
	return (cnt > 0U) ? (uint32_t)(sum / cnt) : 0U;
}

static inline bool
pro7_dual_imx386_fuse_nv12_scalar(const uint8_t *rgb_y,
                                  const uint8_t *rgb_uv,
                                  uint32_t rgb_y_stride,
                                  uint32_t rgb_uv_stride,
                                  const uint8_t *mono_y,
                                  uint32_t mono_y_stride,
                                  uint32_t width,
                                  uint32_t height,
                                  const pro7_dual_fusion_cfg_t *cfg,
                                  uint8_t *out_y,
                                  uint32_t out_y_stride,
                                  uint8_t *out_uv,
                                  uint32_t out_uv_stride,
                                  pro7_dual_fusion_stats_t *stats_out)
{
	if (rgb_y == NULL || rgb_uv == NULL || mono_y == NULL ||
	    out_y == NULL || out_uv == NULL || cfg == NULL) {
		return false;
	}
	if (width < 2U || height < 2U || (width & 1U) != 0U || (height & 1U) != 0U ||
	    rgb_y_stride < width || rgb_uv_stride < width || mono_y_stride < width ||
	    out_y_stride < width || out_uv_stride < width) {
		return false;
	}

	uint32_t mean_y = pro7_measure_mean_y(rgb_y, width, height, rgb_y_stride);
	uint16_t w_eff  = pro7_dual_compute_adaptive_weight(cfg, mean_y);
	uint8_t  thresh = cfg->parallax_thresh;
	uint16_t slope  = (thresh > 0U) ? (uint16_t)(((uint32_t)w_eff * 256U + ((uint32_t)thresh >> 1)) / (uint32_t)thresh) : 0U;
	uint32_t clamped = 0U;

	for (uint32_t y = 0U; y < height; y++) {
		const uint8_t *ry = rgb_y + (size_t)y * (size_t)rgb_y_stride;
		const uint8_t *my = mono_y + (size_t)y * (size_t)mono_y_stride;
		uint8_t *oy       = out_y + (size_t)y * (size_t)out_y_stride;

		for (uint32_t x = 0U; x < width; x++) {
			uint16_t r = ry[x];
			uint16_t m = my[x];
			uint16_t diff = (m >= r) ? (uint16_t)(m - r) : (uint16_t)(r - m);
			uint16_t w_px = w_eff;

			if (thresh > 0U && diff > thresh) {
				clamped++;
				uint16_t excess = (uint16_t)(diff - thresh);
				if (excess > thresh) {
					excess = thresh;
				}
				uint16_t atten = (uint16_t)(((uint32_t)excess * (uint32_t)slope) >> 8);
				w_px = (w_eff > atten) ? (uint16_t)(w_eff - atten) : 0U;
			}
			uint16_t inv_w = (uint16_t)(256U - w_px);
			uint32_t fused = ((uint32_t)r * (uint32_t)inv_w + (uint32_t)m * (uint32_t)w_px + 128U) >> 8;
			oy[x] = (uint8_t)fused;
		}
	}

	/* Preserve UV chroma strictly verbatim from RGB sensor (zero color washout!) */
	if (out_uv != rgb_uv || out_uv_stride != rgb_uv_stride) {
		for (uint32_t y = 0U; y < (height >> 1); y++) {
			pro7_isp_memcpy(out_uv + (size_t)y * (size_t)out_uv_stride,
			                rgb_uv + (size_t)y * (size_t)rgb_uv_stride,
			                width);
		}
	}

	if (stats_out != NULL) {
		stats_out->effective_weight_q8 = w_eff;
		stats_out->reserved            = 0U;
		stats_out->mean_rgb_y          = mean_y;
		stats_out->parallax_clamped_px = clamped;
		stats_out->total_px            = width * height;
	}
	return true;
}

#if PRO7_ISP_HAVE_NEON
/*
 * ARMv8.0-A NEON Dual-IMX386 RGB+Mono Luminance Fusion.
 * Processes 16 luma pixels/iteration in pure 16-bit unsigned NEON (UABD/UQSUB/UMIN/MUL/MLA/SHRN).
 * 100% bit-exact with pro7_dual_imx386_fuse_nv12_scalar.
 */
static inline bool
pro7_dual_imx386_fuse_nv12_neon(const uint8_t *rgb_y,
                                const uint8_t *rgb_uv,
                                uint32_t rgb_y_stride,
                                uint32_t rgb_uv_stride,
                                const uint8_t *mono_y,
                                uint32_t mono_y_stride,
                                uint32_t width,
                                uint32_t height,
                                const pro7_dual_fusion_cfg_t *cfg,
                                uint8_t *out_y,
                                uint32_t out_y_stride,
                                uint8_t *out_uv,
                                uint32_t out_uv_stride,
                                pro7_dual_fusion_stats_t *stats_out)
{
	if (rgb_y == NULL || rgb_uv == NULL || mono_y == NULL ||
	    out_y == NULL || out_uv == NULL || cfg == NULL) {
		return false;
	}
	if (width < 2U || height < 2U || (width & 1U) != 0U || (height & 1U) != 0U ||
	    rgb_y_stride < width || rgb_uv_stride < width || mono_y_stride < width ||
	    out_y_stride < width || out_uv_stride < width) {
		return false;
	}

	uint32_t mean_y = pro7_measure_mean_y(rgb_y, width, height, rgb_y_stride);
	uint16_t w_eff  = pro7_dual_compute_adaptive_weight(cfg, mean_y);
	uint8_t  thresh = cfg->parallax_thresh;
	uint16_t slope  = (thresh > 0U) ? (uint16_t)(((uint32_t)w_eff * 256U + ((uint32_t)thresh >> 1)) / (uint32_t)thresh) : 0U;
	uint32_t clamped = 0U;

	uint8x16_t v_thresh = vdupq_n_u8(thresh);
	uint16x8_t v_weff   = vdupq_n_u16(w_eff);
	uint16x8_t v_slope  = vdupq_n_u16(slope);
	uint16x8_t v_256    = vdupq_n_u16(256U);
	uint16x8_t v_128    = vdupq_n_u16(128U);
	uint8x16_t v_one    = vdupq_n_u8(1U);

	for (uint32_t y = 0U; y < height; y++) {
		const uint8_t *ry = rgb_y + (size_t)y * (size_t)rgb_y_stride;
		const uint8_t *my = mono_y + (size_t)y * (size_t)mono_y_stride;
		uint8_t *oy       = out_y + (size_t)y * (size_t)out_y_stride;

		uint32_t x = 0U;
		for (; x + 16U <= width; x += 16U) {
			uint8x16_t vr = vld1q_u8(ry + x);
			uint8x16_t vm = vld1q_u8(my + x);

			uint16x8_t w_lo = v_weff;
			uint16x8_t w_hi = v_weff;

			if (thresh > 0U) {
				uint8x16_t diff   = vabdq_u8(vm, vr);
				uint8x16_t gt_msk = vcgtq_u8(diff, v_thresh);
				if (stats_out != NULL) {
					uint8x16_t hits = vandq_u8(gt_msk, v_one);
					clamped += (uint32_t)vaddvq_u8(hits);
				}
				uint8x16_t excess = vminq_u8(vqsubq_u8(diff, v_thresh), v_thresh);
				uint16x8_t att_lo = vshrq_n_u16(vmulq_u16(vmovl_u8(vget_low_u8(excess)), v_slope), 8);
				uint16x8_t att_hi = vshrq_n_u16(vmulq_u16(vmovl_u8(vget_high_u8(excess)), v_slope), 8);
				w_lo = vqsubq_u16(v_weff, att_lo);
				w_hi = vqsubq_u16(v_weff, att_hi);
			}

			uint16x8_t inv_lo = vsubq_u16(v_256, w_lo);
			uint16x8_t inv_hi = vsubq_u16(v_256, w_hi);

			uint16x8_t acc_lo = vmlaq_u16(vmlaq_u16(v_128, vmovl_u8(vget_low_u8(vr)), inv_lo),
			                              vmovl_u8(vget_low_u8(vm)), w_lo);
			uint16x8_t acc_hi = vmlaq_u16(vmlaq_u16(v_128, vmovl_u8(vget_high_u8(vr)), inv_hi),
			                              vmovl_u8(vget_high_u8(vm)), w_hi);

			vst1q_u8(oy + x, vcombine_u8(vshrn_n_u16(acc_lo, 8), vshrn_n_u16(acc_hi, 8)));
		}

		for (; x < width; x++) {
			uint16_t r = ry[x];
			uint16_t m = my[x];
			uint16_t diff = (m >= r) ? (uint16_t)(m - r) : (uint16_t)(r - m);
			uint16_t w_px = w_eff;
			if (thresh > 0U && diff > thresh) {
				clamped++;
				uint16_t excess = (uint16_t)(diff - thresh);
				if (excess > thresh) excess = thresh;
				uint16_t atten = (uint16_t)(((uint32_t)excess * (uint32_t)slope) >> 8);
				w_px = (w_eff > atten) ? (uint16_t)(w_eff - atten) : 0U;
			}
			uint16_t inv_w = (uint16_t)(256U - w_px);
			oy[x] = (uint8_t)(((uint32_t)r * (uint32_t)inv_w + (uint32_t)m * (uint32_t)w_px + 128U) >> 8);
		}
	}

	if (out_uv != rgb_uv || out_uv_stride != rgb_uv_stride) {
		for (uint32_t y = 0U; y < (height >> 1); y++) {
			pro7_isp_memcpy(out_uv + (size_t)y * (size_t)out_uv_stride,
			                rgb_uv + (size_t)y * (size_t)rgb_uv_stride,
			                width);
		}
	}

	if (stats_out != NULL) {
		stats_out->effective_weight_q8 = w_eff;
		stats_out->reserved            = 0U;
		stats_out->mean_rgb_y          = mean_y;
		stats_out->parallax_clamped_px = clamped;
		stats_out->total_px            = width * height;
	}
	return true;
}
#endif

static inline bool
pro7_dual_imx386_fuse_nv12(const uint8_t *rgb_y,
                           const uint8_t *rgb_uv,
                           uint32_t rgb_y_stride,
                           uint32_t rgb_uv_stride,
                           const uint8_t *mono_y,
                           uint32_t mono_y_stride,
                           uint32_t width,
                           uint32_t height,
                           const pro7_dual_fusion_cfg_t *cfg,
                           uint8_t *out_y,
                           uint32_t out_y_stride,
                           uint8_t *out_uv,
                           uint32_t out_uv_stride,
                           pro7_dual_fusion_stats_t *stats_out)
{
#if PRO7_ISP_HAVE_NEON
	return pro7_dual_imx386_fuse_nv12_neon(rgb_y, rgb_uv, rgb_y_stride, rgb_uv_stride,
	                                       mono_y, mono_y_stride, width, height, cfg,
	                                       out_y, out_y_stride, out_uv, out_uv_stride, stats_out);
#else
	return pro7_dual_imx386_fuse_nv12_scalar(rgb_y, rgb_uv, rgb_y_stride, rgb_uv_stride,
	                                         mono_y, mono_y_stride, width, height, cfg,
	                                         out_y, out_y_stride, out_uv, out_uv_stride, stats_out);
#endif
}

/* ============================================================================
 * 9. Fast Rear-AMOLED Live Selfie Crop/Downscaler & SHM Writer
 *    Exact binary compatibility with P7-05 /var/run/meizu-rear-selfie.shm
 * ============================================================================ */

static inline uint32_t
pro7_selfie_align16(uint32_t v)
{
	return (v + 15U) & ~15U;
}

static inline uint32_t
pro7_selfie_shm_required_bytes(uint16_t dst_w, uint16_t dst_h)
{
	uint32_t stride = pro7_selfie_align16((uint32_t)dst_w);
	uint32_t y_bytes = stride * (uint32_t)dst_h;
	uint32_t uv_bytes = stride * ((uint32_t)dst_h >> 1);
	return PRO7_SELFIE_SHM_DATA_OFFSET + y_bytes + uv_bytes;
}

static inline void
pro7_selfie_compute_aspect_crop(uint32_t src_w,
                                uint32_t src_h,
                                uint32_t dst_w,
                                uint32_t dst_h,
                                uint32_t *crop_x,
                                uint32_t *crop_y,
                                uint32_t *crop_w,
                                uint32_t *crop_h)
{
	uint64_t lhs = (uint64_t)src_w * (uint64_t)dst_h;
	uint64_t rhs = (uint64_t)src_h * (uint64_t)dst_w;
	uint32_t cw, ch, cx, cy;

	if (lhs > rhs) {
		ch = src_h;
		cw = (uint32_t)(((uint64_t)src_h * (uint64_t)dst_w) / (uint64_t)dst_h);
		if (cw < 2U) cw = 2U;
		if (cw > src_w) cw = src_w;
		cw &= ~1U;
		cx = ((src_w - cw) >> 1) & ~1U;
		cy = 0U;
	} else {
		cw = src_w;
		ch = (uint32_t)(((uint64_t)src_w * (uint64_t)dst_h) / (uint64_t)dst_w);
		if (ch < 2U) ch = 2U;
		if (ch > src_h) ch = src_h;
		ch &= ~1U;
		cx = 0U;
		cy = ((src_h - ch) >> 1) & ~1U;
	}
	*crop_x = cx;
	*crop_y = cy;
	*crop_w = cw;
	*crop_h = ch;
}

/*
 * Fast 16.16 fixed-point aspect-cropped NV12 downscaler with 2x2 area box
 * pre-averaging when downscale ratio >= 2x (anti-aliased live 30 FPS viewfinder).
 */
static inline bool
pro7_selfie_crop_downscale_nv12(const uint8_t *src_y,
                                const uint8_t *src_uv,
                                uint32_t src_w,
                                uint32_t src_h,
                                uint32_t src_y_stride,
                                uint32_t src_uv_stride,
                                uint8_t *dst_y,
                                uint8_t *dst_uv,
                                uint16_t dst_w,
                                uint16_t dst_h,
                                uint32_t dst_y_stride,
                                uint32_t dst_uv_stride,
                                bool mirror_x)
{
	if (src_y == NULL || src_uv == NULL || dst_y == NULL || dst_uv == NULL) {
		return false;
	}
	if (src_w < 2U || src_h < 2U || (src_w & 1U) != 0U || (src_h & 1U) != 0U ||
	    dst_w < 2U || dst_h < 2U || (dst_w & 1U) != 0U || (dst_h & 1U) != 0U ||
	    src_y_stride < src_w || src_uv_stride < src_w ||
	    dst_y_stride < dst_w || dst_uv_stride < dst_w) {
		return false;
	}

	uint32_t crop_x, crop_y, crop_w, crop_h;
	pro7_selfie_compute_aspect_crop(src_w, src_h, dst_w, dst_h, &crop_x, &crop_y, &crop_w, &crop_h);

	uint32_t step_x_fp = (crop_w << 16) / (uint32_t)dst_w;
	uint32_t step_y_fp = (crop_h << 16) / (uint32_t)dst_h;
	bool box2 = (crop_w >= (uint32_t)dst_w * 2U && crop_h >= (uint32_t)dst_h * 2U);

	/* Y plane */
	for (uint32_t dy = 0U; dy < (uint32_t)dst_h; dy++) {
		uint32_t sy = crop_y + ((dy * step_y_fp) >> 16);
		if (sy >= src_h) sy = src_h - 1U;
		uint32_t sy1 = (sy + 1U < src_h) ? (sy + 1U) : sy;

		const uint8_t *y_row0 = src_y + (size_t)sy * (size_t)src_y_stride;
		const uint8_t *y_row1 = src_y + (size_t)sy1 * (size_t)src_y_stride;
		uint8_t *d_row = dst_y + (size_t)dy * (size_t)dst_y_stride;
		uint32_t acc_x = 0U;

		for (uint32_t dx = 0U; dx < (uint32_t)dst_w; dx++) {
			uint32_t rel_x = acc_x >> 16;
			acc_x += step_x_fp;
			if (rel_x >= crop_w) rel_x = crop_w - 1U;
			uint32_t sx = mirror_x ? (crop_x + (crop_w - 1U - rel_x)) : (crop_x + rel_x);
			if (sx >= src_w) sx = src_w - 1U;
			if (box2) {
				uint32_t sx1 = (sx + 1U < src_w) ? (sx + 1U) : sx;
				d_row[dx] = (uint8_t)(((uint32_t)y_row0[sx] + (uint32_t)y_row0[sx1] +
				                       (uint32_t)y_row1[sx] + (uint32_t)y_row1[sx1] + 2U) >> 2);
			} else {
				d_row[dx] = y_row0[sx];
			}
		}
	}

	/* UV interleaved plane (half width pairs, half height) */
	uint32_t dst_uv_h = (uint32_t)dst_h >> 1;
	uint32_t dst_uv_pairs = (uint32_t)dst_w >> 1;
	uint32_t crop_uv_x = crop_x >> 1;
	uint32_t crop_uv_y = crop_y >> 1;
	uint32_t crop_uv_w = crop_w >> 1;
	uint32_t crop_uv_h = crop_h >> 1;
	uint32_t src_uv_w_pairs = src_w >> 1;
	uint32_t src_uv_h = src_h >> 1;
	uint32_t step_uv_x = (crop_uv_w << 16) / dst_uv_pairs;
	uint32_t step_uv_y = (crop_uv_h << 16) / dst_uv_h;

	for (uint32_t dy = 0U; dy < dst_uv_h; dy++) {
		uint32_t sy = crop_uv_y + ((dy * step_uv_y) >> 16);
		if (sy >= src_uv_h) sy = src_uv_h - 1U;
		const uint8_t *uv_row = src_uv + (size_t)sy * (size_t)src_uv_stride;
		uint8_t *d_row = dst_uv + (size_t)dy * (size_t)dst_uv_stride;
		uint32_t acc_x = 0U;

		for (uint32_t dx = 0U; dx < dst_uv_pairs; dx++) {
			uint32_t rel_x = acc_x >> 16;
			acc_x += step_uv_x;
			if (rel_x >= crop_uv_w) rel_x = crop_uv_w - 1U;
			uint32_t sx = mirror_x ? (crop_uv_x + (crop_uv_w - 1U - rel_x)) : (crop_uv_x + rel_x);
			if (sx >= src_uv_w_pairs) sx = src_uv_w_pairs - 1U;
			d_row[dx * 2U]      = uv_row[sx * 2U];
			d_row[dx * 2U + 1U] = uv_row[sx * 2U + 1U];
		}
	}
	return true;
}

/*
 * Populate a mapped /var/run/meizu-rear-selfie.shm buffer with exact
 * meizu_rear_selfie_shm_t header + cropped NV12 payload.
 */
static inline bool
pro7_selfie_shm_write_nv12(void *shm_base,
                           size_t shm_capacity,
                           uint32_t seq,
                           const uint8_t *src_y,
                           const uint8_t *src_uv,
                           uint32_t src_w,
                           uint32_t src_h,
                           uint32_t src_y_stride,
                           uint32_t src_uv_stride,
                           uint16_t dst_w,
                           uint16_t dst_h,
                           bool mirror_x)
{
	if (shm_base == NULL || dst_w < 2U || dst_h < 2U || (dst_w & 1U) != 0U || (dst_h & 1U) != 0U) {
		return false;
	}
	uint32_t stride = pro7_selfie_align16((uint32_t)dst_w);
	uint32_t plane0_off = PRO7_SELFIE_SHM_DATA_OFFSET;
	uint32_t plane1_off = plane0_off + stride * (uint32_t)dst_h;
	uint32_t total_size = plane1_off + stride * ((uint32_t)dst_h >> 1);
	if ((size_t)total_size > shm_capacity) {
		return false;
	}

	uint8_t *base = (uint8_t *)shm_base;
	if (!pro7_selfie_crop_downscale_nv12(src_y, src_uv, src_w, src_h,
	                                     src_y_stride, src_uv_stride,
	                                     base + plane0_off, base + plane1_off,
	                                     dst_w, dst_h, stride, stride, mirror_x)) {
		return false;
	}

	meizu_rear_selfie_shm_t hdr;
	hdr.magic      = PRO7_SELFIE_SHM_MAGIC;
	hdr.seq        = seq;
	hdr.fmt        = PRO7_SELFIE_FMT_NV12;
	hdr.width      = dst_w;
	hdr.height     = dst_h;
	hdr.stride0    = stride;
	hdr.stride1    = stride;
	hdr.plane0_off = plane0_off;
	hdr.plane1_off = plane1_off;
	hdr.total_size = total_size;
	hdr.reserved   = 0U;

	pro7_isp_memcpy(base, &hdr, sizeof(hdr));
	return true;
}

/* ============================================================================
 * 10. Shutter Flash-Sync Helper (RT5081 / MT6370 PMU FLED, <= 2400 ms Hard Cap)
 *     Matches Wave-1 mz10 RT5081 registers (I2C5 0x34) with strict thermal cap
 * ============================================================================ */

#define PRO7_RT5081_I2C_BUS                 5U
#define PRO7_RT5081_I2C_ADDR                0x34U
#define PRO7_RT5081_REG_FLEDSTRBCTRL        0x73U
#define PRO7_RT5081_REG_FLED1STRBCTRL       0x74U
#define PRO7_RT5081_REG_FLED2STRBCTRL2      0x78U
#define PRO7_RT5081_REG_FLEDEN              0x7EU

#define PRO7_RT5081_FLEDEN_STROBE_EN        (1U << 2)
#define PRO7_RT5081_FLEDEN_CS1              (1U << 1)
#define PRO7_RT5081_FLEDEN_CS2              (1U << 0)

/* Hard safety ceiling: <= 2400 ms (code 73 -> 64 + 73*32 = 2400 ms, never bypassable!) */
#define PRO7_RT5081_FLASH_HARD_CEILING_MS   2400U
#define PRO7_RT5081_STRB_TO_MIN_MS          64U
#define PRO7_RT5081_STRB_TO_STEP_MS         32U
#define PRO7_RT5081_STRB_TO_MAX_CODE        73U /* 64 + 73 * 32 = 2400 ms */

#define PRO7_RT5081_STROBE_MIN_UA           100000U
#define PRO7_RT5081_STROBE_STEP_UA          12500U
#define PRO7_RT5081_CH1_STROBE_MAX_UA       1200000U
#define PRO7_RT5081_CH2_STROBE_MAX_UA       1000000U
#define PRO7_RT5081_COOLDOWN_MS             500U

typedef enum {
	PRO7_FLASH_IDLE    = 0,
	PRO7_FLASH_STROBE  = 1,
	PRO7_FLASH_COOLDOWN = 2,
	PRO7_FLASH_FAULT   = 3
} pro7_flash_state_t;

typedef struct {
	uint8_t reg;
	uint8_t val;
} pro7_rt5081_reg_write_t;

typedef struct {
	bool               boot_enabled;    /* Strict opt-in: meizu_torch=1 */
	pro7_flash_state_t state;
	uint64_t           fired_at_ms;
	uint64_t           cooldown_until_ms;
	uint32_t           clamped_hold_ms; /* Guaranteed <= 2400 ms */
	uint8_t            last_to_code;    /* Guaranteed <= 73 */
	uint8_t            ch1_code;
	uint8_t            ch2_code;
	uint8_t            reserved;
	uint32_t           strobe_count;
	uint32_t           auto_off_count;
} pro7_rt5081_flash_sync_t;

static inline uint8_t
pro7_rt5081_strobe_timeout_code_2400(uint32_t duration_ms, uint32_t *clamped_ms_out)
{
	uint32_t ms = duration_ms;
	if (ms == 0U || ms > PRO7_RT5081_FLASH_HARD_CEILING_MS) {
		ms = PRO7_RT5081_FLASH_HARD_CEILING_MS;
	}
	uint32_t code = 0U;
	if (ms > PRO7_RT5081_STRB_TO_MIN_MS) {
		code = (ms - PRO7_RT5081_STRB_TO_MIN_MS) / PRO7_RT5081_STRB_TO_STEP_MS;
	}
	if (code > PRO7_RT5081_STRB_TO_MAX_CODE) {
		code = PRO7_RT5081_STRB_TO_MAX_CODE;
	}
	uint32_t actual_ms = PRO7_RT5081_STRB_TO_MIN_MS + code * PRO7_RT5081_STRB_TO_STEP_MS;
	if (actual_ms > PRO7_RT5081_FLASH_HARD_CEILING_MS) {
		actual_ms = PRO7_RT5081_FLASH_HARD_CEILING_MS;
	}
	if (clamped_ms_out != NULL) {
		*clamped_ms_out = actual_ms;
	}
	return (uint8_t)code;
}

static inline uint8_t
pro7_rt5081_strobe_ua_to_code(uint32_t ua, uint8_t channel)
{
	uint32_t cap = (channel == 0U) ? PRO7_RT5081_CH1_STROBE_MAX_UA : PRO7_RT5081_CH2_STROBE_MAX_UA;
	uint32_t clamped = (ua > cap) ? cap : ua;
	if (clamped <= PRO7_RT5081_STROBE_MIN_UA) {
		return 0U;
	}
	uint32_t code = (clamped - PRO7_RT5081_STROBE_MIN_UA) / PRO7_RT5081_STROBE_STEP_UA;
	if (code > 112U) code = 112U;
	return (uint8_t)code;
}

static inline void
pro7_rt5081_flash_init(pro7_rt5081_flash_sync_t *fs, bool boot_arg_meizu_torch)
{
	if (fs == NULL) return;
	pro7_isp_memzero(fs, sizeof(*fs));
	fs->boot_enabled = boot_arg_meizu_torch;
	fs->state        = PRO7_FLASH_IDLE;
}

/*
 * Arm and fire a shutter-synchronized RT5081 strobe, strictly enforcing:
 *   - default-OFF boot-arg gating
 *   - cooldown guard
 *   - hardware & software timeout strictly <= 2400 ms (PRO7_RT5081_FLASH_HARD_CEILING_MS)
 */
static inline bool
pro7_rt5081_flash_trigger(pro7_rt5081_flash_sync_t *fs,
                          uint32_t ch1_ua,
                          uint32_t ch2_ua,
                          uint32_t requested_ms,
                          uint64_t now_ms,
                          pro7_rt5081_reg_write_t *regs_out,
                          size_t regs_cap,
                          size_t *n_regs_out)
{
	if (n_regs_out != NULL) *n_regs_out = 0U;
	if (fs == NULL || regs_out == NULL || regs_cap < 4U) {
		return false;
	}
	if (!fs->boot_enabled || fs->state == PRO7_FLASH_FAULT || fs->state == PRO7_FLASH_STROBE) {
		return false;
	}
	if (fs->state == PRO7_FLASH_COOLDOWN && now_ms < fs->cooldown_until_ms) {
		return false;
	}
	if (ch1_ua == 0U && ch2_ua == 0U) {
		return false;
	}

	uint32_t clamped_ms = 0U;
	uint8_t to_code = pro7_rt5081_strobe_timeout_code_2400(requested_ms, &clamped_ms);
	uint8_t c1 = (ch1_ua > 0U) ? pro7_rt5081_strobe_ua_to_code(ch1_ua, 0U) : 0U;
	uint8_t c2 = (ch2_ua > 0U) ? pro7_rt5081_strobe_ua_to_code(ch2_ua, 1U) : 0U;
	uint8_t en = (uint8_t)(PRO7_RT5081_FLEDEN_STROBE_EN |
	                       ((ch1_ua > 0U) ? PRO7_RT5081_FLEDEN_CS1 : 0U) |
	                       ((ch2_ua > 0U) ? PRO7_RT5081_FLEDEN_CS2 : 0U));

	regs_out[0].reg = PRO7_RT5081_REG_FLEDSTRBCTRL;
	regs_out[0].val = to_code;
	regs_out[1].reg = PRO7_RT5081_REG_FLED1STRBCTRL;
	regs_out[1].val = c1;
	regs_out[2].reg = PRO7_RT5081_REG_FLED2STRBCTRL2;
	regs_out[2].val = c2;
	regs_out[3].reg = PRO7_RT5081_REG_FLEDEN;
	regs_out[3].val = en;

	fs->state           = PRO7_FLASH_STROBE;
	fs->fired_at_ms     = now_ms;
	fs->clamped_hold_ms = clamped_ms;
	fs->last_to_code    = to_code;
	fs->ch1_code        = c1;
	fs->ch2_code        = c2;
	fs->strobe_count++;
	if (n_regs_out != NULL) *n_regs_out = 4U;
	return true;
}

static inline size_t
pro7_rt5081_flash_force_off(pro7_rt5081_flash_sync_t *fs,
                            uint64_t now_ms,
                            pro7_rt5081_reg_write_t *regs_out,
                            size_t regs_cap)
{
	if (fs != NULL && fs->state == PRO7_FLASH_STROBE) {
		fs->state             = PRO7_FLASH_COOLDOWN;
		fs->cooldown_until_ms = now_ms + PRO7_RT5081_COOLDOWN_MS;
	}
	if (regs_out == NULL || regs_cap < 1U) {
		return 0U;
	}
	regs_out[0].reg = PRO7_RT5081_REG_FLEDEN;
	regs_out[0].val = 0x00U;
	return 1U;
}

/* Returns true when the <= 2400 ms watchdog expired and emitted an OFF register write. */
static inline bool
pro7_rt5081_flash_tick(pro7_rt5081_flash_sync_t *fs,
                       uint64_t now_ms,
                       pro7_rt5081_reg_write_t *regs_out,
                       size_t regs_cap,
                       size_t *n_regs_out)
{
	if (n_regs_out != NULL) *n_regs_out = 0U;
	if (fs == NULL) return false;

	if (fs->state == PRO7_FLASH_COOLDOWN && now_ms >= fs->cooldown_until_ms) {
		fs->state = PRO7_FLASH_IDLE;
		return false;
	}
	if (fs->state != PRO7_FLASH_STROBE) {
		return false;
	}
	uint64_t elapsed = (now_ms >= fs->fired_at_ms) ? (now_ms - fs->fired_at_ms) : 0ULL;
	if (elapsed >= (uint64_t)fs->clamped_hold_ms ||
	    elapsed >= (uint64_t)PRO7_RT5081_FLASH_HARD_CEILING_MS) {
		size_t n = pro7_rt5081_flash_force_off(fs, now_ms, regs_out, regs_cap);
		fs->auto_off_count++;
		if (n_regs_out != NULL) *n_regs_out = n;
		return true;
	}
	return false;
}

#ifdef __cplusplus
}
#endif

#endif /* PRO7_CAMERA_ISP_LOGIC_H */

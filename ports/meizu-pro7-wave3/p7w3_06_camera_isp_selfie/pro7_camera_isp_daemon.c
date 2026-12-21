/*
 * pro7_camera_isp_daemon.c
 *
 * Native iOS 16.5 ARMv8.0-A Camera ISP, Dual-IMX386 RGB+Mono Fusion &
 * Live Rear-AMOLED Selfie Viewfinder Daemon (/redwood/bin/pro7_camera_isp_daemon)
 * for Meizu PRO 7 (MT6757CD / Cortex-A53).
 *
 * Pipeline:
 *   /dev/hakios-camera (RWFRAME1 MIPI RAW10: Wide IMX386 RGB + Mono IMX386 + Front S5K3P8SP)
 *     -> ARMv8.0-A NEON RAW10 unpack + black subtraction (64)
 *     -> Edge-aware Bayer demosaic (RGGB/GRBG/GBRG/BGGR)
 *     -> Fixed-point Gray-World AWB + 3x3 sRGB CCM + 256-entry sRGB gamma LUT
 *     -> BT.601 Full-Range NV12 ('420f' / kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)
 *     -> Dual-IMX386 RGB + Monochrome Luminance Fusion (adaptive low-light weight, zero UV washout)
 *     -> Fast Rear-AMOLED Selfie Crop/Downscaler -> /var/run/meizu-rear-selfie.shm (P7-05 ABI)
 *     -> Baseline JFIF 4:2:0 JPEG still capture (on SIGUSR1 or --dump-jpeg)
 *
 * Boot-arg control (iOS/XNU):
 *   pro7_cam_isp=0 -> clean exit(0)
 *
 * Host benchmark / dry-run smoke:
 *   ./pro7_camera_isp_daemon --dry-run [--width 2016 --height 1508 --frames 5]
 *                            [--shm-out /tmp/selfie.shm] [--dump-jpeg /tmp/out.jpg]
 *
 * Strict ARMv8.0-A ISA hygiene: ZERO DotProd, ZERO FP16, ZERO LSE atomics.
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#else
#define _DARWIN_C_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

#include "pro7_camera_isp_logic.h"

/* Static cache-friendly streaming ISP line scratch (~74 KiB, zero per-frame alloc) */
static pro7_isp_line_scratch_t g_isp_scratch;

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_want_jpeg = 0;

static void
on_stop_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static void
on_shutter_signal(int sig)
{
	(void)sig;
	g_want_jpeg = 1;
}

static uint64_t
now_monotonic_us(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
		return 0ULL;
	}
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

#ifdef __APPLE__
static bool
bootarg_has_flag(const char *needle)
{
	char args[4096];
	size_t len = sizeof(args) - 1U;
	const char *p;

	memset(args, 0, sizeof(args));
	if (sysctlbyname("kern.bootargs", args, &len, NULL, 0) != 0) {
		return false;
	}
	p = strstr(args, needle);
	return (p != NULL && (p == args || p[-1] == ' '));
}
#endif

/* ============================================================================
 * Minimal Self-Contained Baseline JFIF 4:2:0 JPEG Encoder (Zero libm / Zero Ext Libs)
 * Directly encodes full-range NV12 ('420f') Y + interleaved UV planes!
 * ============================================================================ */

static const int16_t k_dct_c[8][8] = {
	{  1448,  1448,  1448,  1448,  1448,  1448,  1448,  1448 },
	{  2009,  1703,  1138,   400,  -400, -1138, -1703, -2009 },
	{  1892,   784,  -784, -1892, -1892,  -784,   784,  1892 },
	{  1703,  -400, -2009, -1138,  1138,  2009,   400, -1703 },
	{  1448, -1448, -1448,  1448,  1448, -1448, -1448,  1448 },
	{  1138, -2009,   400,  1703, -1703,  -400,  2009, -1138 },
	{   784, -1892,  1892,  -784,  -784,  1892, -1892,   784 },
	{   400, -1138,  1703, -2009,  2009, -1703,  1138,  -400 }
};

static const uint8_t k_zigzag[64] = {
	 0,  1,  8, 16,  9,  2,  3, 10,
	17, 24, 32, 25, 18, 11,  4,  5,
	12, 19, 26, 33, 40, 48, 41, 34,
	27, 20, 13,  6,  7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36,
	29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46,
	53, 60, 61, 54, 47, 55, 62, 63
};

/* Standard ITU-T T.81 Annex K quantization tables (natural order, scaled for Q~85) */
static const uint8_t k_qtable_y_base[64] = {
	16, 11, 10, 16, 24, 40, 51, 61,
	12, 12, 14, 19, 26, 58, 60, 55,
	14, 13, 16, 24, 40, 57, 69, 56,
	14, 17, 22, 29, 51, 87, 80, 62,
	18, 22, 37, 56, 68,109,103, 77,
	24, 35, 55, 64, 81,104,113, 92,
	49, 64, 78, 87,103,121,120,101,
	72, 92, 95, 98,112,100,103, 99
};

static const uint8_t k_qtable_c_base[64] = {
	17, 18, 24, 47, 99, 99, 99, 99,
	18, 21, 26, 66, 99, 99, 99, 99,
	24, 26, 56, 99, 99, 99, 99, 99,
	47, 66, 99, 99, 99, 99, 99, 99,
	99, 99, 99, 99, 99, 99, 99, 99,
	99, 99, 99, 99, 99, 99, 99, 99,
	99, 99, 99, 99, 99, 99, 99, 99,
	99, 99, 99, 99, 99, 99, 99, 99
};

/* Standard ITU-T T.81 Annex K Huffman tables */
static const uint8_t k_dc_lum_bits[16] = { 0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0 };
static const uint8_t k_dc_lum_vals[12] = { 0,1,2,3,4,5,6,7,8,9,10,11 };

static const uint8_t k_dc_chr_bits[16] = { 0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0 };
static const uint8_t k_dc_chr_vals[12] = { 0,1,2,3,4,5,6,7,8,9,10,11 };

static const uint8_t k_ac_lum_bits[16] = { 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,125 };
static const uint8_t k_ac_lum_vals[162] = {
	0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
	0x22,0x71,0x14,0x32,0x81,0x91,0xA1,0x08,0x23,0x42,0xB1,0xC1,0x15,0x52,0xD1,0xF0,
	0x24,0x33,0x62,0x72,0x82,0x09,0x0A,0x16,0x17,0x18,0x19,0x1A,0x25,0x26,0x27,0x28,
	0x29,0x2A,0x34,0x35,0x36,0x37,0x38,0x39,0x3A,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
	0x4A,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5A,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
	0x6A,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7A,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
	0x8A,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9A,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,
	0xA8,0xA9,0xAA,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,0xB9,0xBA,0xC2,0xC3,0xC4,0xC5,
	0xC6,0xC7,0xC8,0xC9,0xCA,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8,0xD9,0xDA,0xE1,0xE2,
	0xE3,0xE4,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xF1,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,
	0xF9,0xFA
};

static const uint8_t k_ac_chr_bits[16] = { 0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,119 };
static const uint8_t k_ac_chr_vals[162] = {
	0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
	0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xA1,0xB1,0xC1,0x09,0x23,0x33,0x52,0xF0,
	0x15,0x62,0x72,0xD1,0x0A,0x16,0x24,0x34,0xE1,0x25,0xF1,0x17,0x18,0x19,0x1A,0x26,
	0x27,0x28,0x29,0x2A,0x35,0x36,0x37,0x38,0x39,0x3A,0x43,0x44,0x45,0x46,0x47,0x48,
	0x49,0x4A,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5A,0x63,0x64,0x65,0x66,0x67,0x68,
	0x69,0x6A,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7A,0x82,0x83,0x84,0x85,0x86,0x87,
	0x88,0x89,0x8A,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9A,0xA2,0xA3,0xA4,0xA5,
	0xA6,0xA7,0xA8,0xA9,0xAA,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,0xB9,0xBA,0xC2,0xC3,
	0xC4,0xC5,0xC6,0xC7,0xC8,0xC9,0xCA,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8,0xD9,0xDA,
	0xE2,0xE3,0xE4,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,
	0xF9,0xFA
};

typedef struct {
	uint16_t code[256];
	uint8_t  len[256];
} jpeg_huff_lut_t;

typedef struct {
	FILE    *fp;
	uint32_t bitbuf;
	int      bitcnt;
	bool     err;
} jpeg_bitwriter_t;

static void
jpeg_build_huff(const uint8_t bits[16], const uint8_t *vals, jpeg_huff_lut_t *lut)
{
	uint32_t code = 0U;
	uint32_t idx = 0U;
	memset(lut, 0, sizeof(*lut));
	for (uint32_t len = 1U; len <= 16U; len++) {
		for (uint32_t i = 0U; i < bits[len - 1U]; i++) {
			uint8_t sym = vals[idx++];
			lut->code[sym] = (uint16_t)code;
			lut->len[sym]  = (uint8_t)len;
			code++;
		}
		code <<= 1;
	}
}

static void
jpeg_put_u8(jpeg_bitwriter_t *bw, uint8_t b)
{
	if (bw->err) return;
	if (fputc((int)b, bw->fp) == EOF) {
		bw->err = true;
	}
}

static void
jpeg_put_be16(jpeg_bitwriter_t *bw, uint16_t v)
{
	jpeg_put_u8(bw, (uint8_t)(v >> 8));
	jpeg_put_u8(bw, (uint8_t)(v & 0xFFU));
}

static void
jpeg_write_bits(jpeg_bitwriter_t *bw, uint32_t bits, int nbits)
{
	bw->bitbuf = (bw->bitbuf << nbits) | (bits & ((1U << nbits) - 1U));
	bw->bitcnt += nbits;
	while (bw->bitcnt >= 8) {
		bw->bitcnt -= 8;
		uint8_t byte = (uint8_t)((bw->bitbuf >> bw->bitcnt) & 0xFFU);
		jpeg_put_u8(bw, byte);
		if (byte == 0xFFU) {
			jpeg_put_u8(bw, 0x00U); /* Byte stuffing */
		}
	}
}

static void
jpeg_flush_bits(jpeg_bitwriter_t *bw)
{
	if (bw->bitcnt > 0) {
		int pad = 8 - bw->bitcnt;
		jpeg_write_bits(bw, (1U << pad) - 1U, pad);
	}
}

static int
jpeg_bit_cat(int v)
{
	int av = (v < 0) ? -v : v;
	int cat = 0;
	while (av > 0) {
		av >>= 1;
		cat++;
	}
	return cat;
}

static int32_t
jpeg_round_div(int32_t num, int32_t den)
{
	if (num >= 0) {
		return (num + (den >> 1)) / den;
	}
	return -((-num + (den >> 1)) / den);
}

static void
jpeg_fdct_quant_8x8(const uint8_t block[64], const uint8_t qt[64], int16_t zz_out[64])
{
	int32_t tmp[64];
	/* Row 1D DCT (scaled by 2^12, shifted by 2^10 -> keeps 2 fractional bits) */
	for (int r = 0; r < 8; r++) {
		for (int k = 0; k < 8; k++) {
			int32_t sum = 0;
			for (int n = 0; n < 8; n++) {
				sum += ((int32_t)block[r * 8 + n] - 128) * (int32_t)k_dct_c[k][n];
			}
			tmp[r * 8 + k] = jpeg_round_div(sum, 1024);
		}
	}
	/* Column 1D DCT (total shift 2^10 * 2^14 = 2^24 = (2^12)^2) + quantize */
	for (int v = 0; v < 8; v++) {
		for (int u = 0; u < 8; u++) {
			int32_t sum = 0;
			for (int r = 0; r < 8; r++) {
				sum += tmp[r * 8 + v] * (int32_t)k_dct_c[u][r];
			}
			int32_t coeff = jpeg_round_div(sum, 16384);
			int idx = u * 8 + v;
			int32_t q = jpeg_round_div(coeff, (int32_t)qt[idx]);
			if (q < -1023) q = -1023;
			if (q > 1023)  q = 1023;
			zz_out[idx] = (int16_t)q;
		}
	}
}

static void
jpeg_encode_block(jpeg_bitwriter_t *bw,
                  const uint8_t block[64],
                  const uint8_t qt[64],
                  const jpeg_huff_lut_t *dc_lut,
                  const jpeg_huff_lut_t *ac_lut,
                  int *prev_dc)
{
	int16_t qnat[64];
	int16_t zz[64];

	jpeg_fdct_quant_8x8(block, qt, qnat);
	for (int i = 0; i < 64; i++) {
		zz[i] = qnat[k_zigzag[i]];
	}

	/* DC coefficient */
	int diff = (int)zz[0] - *prev_dc;
	*prev_dc = (int)zz[0];
	int cat = jpeg_bit_cat(diff);
	jpeg_write_bits(bw, dc_lut->code[cat], (int)dc_lut->len[cat]);
	if (cat > 0) {
		uint32_t bits = (diff > 0) ? (uint32_t)diff : (uint32_t)(diff + ((1 << cat) - 1));
		jpeg_write_bits(bw, bits, cat);
	}

	/* AC coefficients */
	int last_nz = 63;
	while (last_nz > 0 && zz[last_nz] == 0) {
		last_nz--;
	}
	int run = 0;
	for (int i = 1; i <= last_nz; i++) {
		if (zz[i] == 0) {
			run++;
			if (run == 16) {
				jpeg_write_bits(bw, ac_lut->code[0xF0], (int)ac_lut->len[0xF0]);
				run = 0;
			}
		} else {
			int ac = (int)zz[i];
			int ac_cat = jpeg_bit_cat(ac);
			uint8_t sym = (uint8_t)((run << 4) | ac_cat);
			jpeg_write_bits(bw, ac_lut->code[sym], (int)ac_lut->len[sym]);
			uint32_t bits = (ac > 0) ? (uint32_t)ac : (uint32_t)(ac + ((1 << ac_cat) - 1));
			jpeg_write_bits(bw, bits, ac_cat);
			run = 0;
		}
	}
	if (last_nz < 63) {
		jpeg_write_bits(bw, ac_lut->code[0x00], (int)ac_lut->len[0x00]); /* EOB */
	}
}

static void
jpeg_write_dht(jpeg_bitwriter_t *bw, uint8_t tc_th, const uint8_t bits[16], const uint8_t *vals, uint16_t nvals)
{
	jpeg_put_u8(bw, 0xFFU);
	jpeg_put_u8(bw, 0xC4U);
	jpeg_put_be16(bw, (uint16_t)(2U + 1U + 16U + nvals));
	jpeg_put_u8(bw, tc_th);
	for (int i = 0; i < 16; i++) jpeg_put_u8(bw, bits[i]);
	for (uint16_t i = 0U; i < nvals; i++) jpeg_put_u8(bw, vals[i]);
}

static bool
pro7_write_nv12_jfif_jpeg(const char *path,
                          const uint8_t *y_plane,
                          const uint8_t *uv_plane,
                          uint32_t width,
                          uint32_t height,
                          uint32_t y_stride,
                          uint32_t uv_stride,
                          uint32_t quality)
{
	if (path == NULL || y_plane == NULL || uv_plane == NULL || width < 2U || height < 2U) {
		return false;
	}
	FILE *fp = fopen(path, "wb");
	if (fp == NULL) {
		return false;
	}

	uint32_t q = (quality < 10U) ? 10U : (quality > 98U ? 98U : quality);
	uint32_t scale = (q < 50U) ? (5000U / q) : (200U - 2U * q);
	uint8_t qt_y[64], qt_c[64];
	for (int i = 0; i < 64; i++) {
		uint32_t vy = ((uint32_t)k_qtable_y_base[i] * scale + 50U) / 100U;
		uint32_t vc = ((uint32_t)k_qtable_c_base[i] * scale + 50U) / 100U;
		qt_y[i] = (uint8_t)(vy < 1U ? 1U : (vy > 255U ? 255U : vy));
		qt_c[i] = (uint8_t)(vc < 1U ? 1U : (vc > 255U ? 255U : vc));
	}

	jpeg_huff_lut_t dc_lum, dc_chr, ac_lum, ac_chr;
	jpeg_build_huff(k_dc_lum_bits, k_dc_lum_vals, &dc_lum);
	jpeg_build_huff(k_dc_chr_bits, k_dc_chr_vals, &dc_chr);
	jpeg_build_huff(k_ac_lum_bits, k_ac_lum_vals, &ac_lum);
	jpeg_build_huff(k_ac_chr_bits, k_ac_chr_vals, &ac_chr);

	jpeg_bitwriter_t bw;
	bw.fp = fp;
	bw.bitbuf = 0U;
	bw.bitcnt = 0;
	bw.err = false;

	/* SOI */
	jpeg_put_u8(&bw, 0xFFU); jpeg_put_u8(&bw, 0xD8U);

	/* APP0 JFIF 1.01 */
	static const uint8_t k_jfif[18] = {
		0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00,
		0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00
	};
	for (size_t i = 0U; i < sizeof(k_jfif); i++) jpeg_put_u8(&bw, k_jfif[i]);

	/* DQT (table 0 = Y, table 1 = CbCr, zigzag order) */
	jpeg_put_u8(&bw, 0xFFU); jpeg_put_u8(&bw, 0xDBU); jpeg_put_be16(&bw, 67U); jpeg_put_u8(&bw, 0x00U);
	for (int i = 0; i < 64; i++) jpeg_put_u8(&bw, qt_y[k_zigzag[i]]);
	jpeg_put_u8(&bw, 0xFFU); jpeg_put_u8(&bw, 0xDBU); jpeg_put_be16(&bw, 67U); jpeg_put_u8(&bw, 0x01U);
	for (int i = 0; i < 64; i++) jpeg_put_u8(&bw, qt_c[k_zigzag[i]]);

	/* SOF0 Baseline DCT 4:2:0 */
	jpeg_put_u8(&bw, 0xFFU); jpeg_put_u8(&bw, 0xC0U); jpeg_put_be16(&bw, 17U);
	jpeg_put_u8(&bw, 8U);
	jpeg_put_be16(&bw, (uint16_t)height);
	jpeg_put_be16(&bw, (uint16_t)width);
	jpeg_put_u8(&bw, 3U);
	jpeg_put_u8(&bw, 1U); jpeg_put_u8(&bw, 0x22U); jpeg_put_u8(&bw, 0U); /* Y: 2x2 */
	jpeg_put_u8(&bw, 2U); jpeg_put_u8(&bw, 0x11U); jpeg_put_u8(&bw, 1U); /* Cb: 1x1 */
	jpeg_put_u8(&bw, 3U); jpeg_put_u8(&bw, 0x11U); jpeg_put_u8(&bw, 1U); /* Cr: 1x1 */

	/* DHT */
	jpeg_write_dht(&bw, 0x00U, k_dc_lum_bits, k_dc_lum_vals, 12U);
	jpeg_write_dht(&bw, 0x10U, k_ac_lum_bits, k_ac_lum_vals, 162U);
	jpeg_write_dht(&bw, 0x01U, k_dc_chr_bits, k_dc_chr_vals, 12U);
	jpeg_write_dht(&bw, 0x11U, k_ac_chr_bits, k_ac_chr_vals, 162U);

	/* SOS */
	jpeg_put_u8(&bw, 0xFFU); jpeg_put_u8(&bw, 0xDAU); jpeg_put_be16(&bw, 12U);
	jpeg_put_u8(&bw, 3U);
	jpeg_put_u8(&bw, 1U); jpeg_put_u8(&bw, 0x00U);
	jpeg_put_u8(&bw, 2U); jpeg_put_u8(&bw, 0x11U);
	jpeg_put_u8(&bw, 3U); jpeg_put_u8(&bw, 0x11U);
	jpeg_put_u8(&bw, 0U); jpeg_put_u8(&bw, 63U); jpeg_put_u8(&bw, 0U);

	/* 16x16 MCU loop (4 Y blocks + 1 Cb block + 1 Cr block) */
	int prev_y = 0, prev_cb = 0, prev_cr = 0;
	uint32_t uv_w = width >> 1;
	uint32_t uv_h = height >> 1;

	for (uint32_t my = 0U; my < height; my += 16U) {
		for (uint32_t mx = 0U; mx < width; mx += 16U) {
			uint8_t blk[64];
			/* 4 Y 8x8 blocks: TL, TR, BL, BR */
			for (uint32_t by = 0U; by < 2U; by++) {
				for (uint32_t bx = 0U; bx < 2U; bx++) {
					for (uint32_t r = 0U; r < 8U; r++) {
						uint32_t sy = my + by * 8U + r;
						if (sy >= height) sy = height - 1U;
						const uint8_t *row = y_plane + (size_t)sy * (size_t)y_stride;
						for (uint32_t c = 0U; c < 8U; c++) {
							uint32_t sx = mx + bx * 8U + c;
							if (sx >= width) sx = width - 1U;
							blk[r * 8U + c] = row[sx];
						}
					}
					jpeg_encode_block(&bw, blk, qt_y, &dc_lum, &ac_lum, &prev_y);
				}
			}

			/* Cb 8x8 block */
			for (uint32_t r = 0U; r < 8U; r++) {
				uint32_t sy = (my >> 1) + r;
				if (sy >= uv_h) sy = uv_h - 1U;
				const uint8_t *row = uv_plane + (size_t)sy * (size_t)uv_stride;
				for (uint32_t c = 0U; c < 8U; c++) {
					uint32_t sx = (mx >> 1) + c;
					if (sx >= uv_w) sx = uv_w - 1U;
					blk[r * 8U + c] = row[sx * 2U];
				}
			}
			jpeg_encode_block(&bw, blk, qt_c, &dc_chr, &ac_chr, &prev_cb);

			/* Cr 8x8 block */
			for (uint32_t r = 0U; r < 8U; r++) {
				uint32_t sy = (my >> 1) + r;
				if (sy >= uv_h) sy = uv_h - 1U;
				const uint8_t *row = uv_plane + (size_t)sy * (size_t)uv_stride;
				for (uint32_t c = 0U; c < 8U; c++) {
					uint32_t sx = (mx >> 1) + c;
					if (sx >= uv_w) sx = uv_w - 1U;
					blk[r * 8U + c] = row[sx * 2U + 1U];
				}
			}
			jpeg_encode_block(&bw, blk, qt_c, &dc_chr, &ac_chr, &prev_cr);
		}
	}

	jpeg_flush_bits(&bw);
	/* EOI */
	jpeg_put_u8(&bw, 0xFFU); jpeg_put_u8(&bw, 0xD9U);

	bool ok = !bw.err && (fclose(fp) == 0);
	return ok;
}

/* ============================================================================
 * Synthetic Dual-IMX386 Chart Generator for --dry-run Benchmark Mode
 * ============================================================================ */

static uint32_t
xorshift32(uint32_t *st)
{
	uint32_t x = *st;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*st = x;
	return x;
}

static void
generate_synthetic_imx386_pair(uint8_t *rgb_raw10,
                               uint8_t *mono_raw10,
                               uint32_t width,
                               uint32_t height,
                               uint32_t stride,
                               uint32_t frame_idx)
{
	uint16_t rgb_line[PRO7_ISP_MAX_WIDTH];
	uint16_t mono_line[PRO7_ISP_MAX_WIDTH];
	uint32_t rng = 0x51A7C3E1U ^ (frame_idx * 0x9E3779B9U);

	for (uint32_t y = 0U; y < height; y++) {
		for (uint32_t x = 0U; x < width; x++) {
			/* Color checkerboard + portrait gradient */
			uint32_t bx = (x * 4U) / width;
			uint32_t by = (y * 4U) / height;
			uint32_t base_r = 220U + ((bx * 90U + frame_idx * 4U) & 0x1FFU);
			uint32_t base_g = 260U + ((by * 80U) & 0x1FFU);
			uint32_t base_b = 200U + (((bx ^ by) * 110U) & 0x1FFU);
			if (base_r > 780U) base_r = 780U;
			if (base_g > 780U) base_g = 780U;
			if (base_b > 780U) base_b = 780U;

			/* Deterministic shot noise: RGB has ~sqrt(3)x higher noise than mono */
			int32_t n_rgb  = (int32_t)(xorshift32(&rng) & 31U) - 16;
			int32_t n_mono = (int32_t)(xorshift32(&rng) & 15U) - 8;

			uint32_t ch;
			if ((y & 1U) == 0U) {
				ch = ((x & 1U) == 0U) ? base_r : base_g;
			} else {
				ch = ((x & 1U) == 0U) ? base_g : base_b;
			}
			int32_t rv = (int32_t)PRO7_IMX386_BLACK_LEVEL + (int32_t)ch + n_rgb;
			if (rv < 0) rv = 0; else if (rv > 1023) rv = 1023;
			rgb_line[x] = (uint16_t)rv;

			uint32_t luma = (77U * base_r + 150U * base_g + 29U * base_b) >> 8;
			int32_t mv = (int32_t)PRO7_IMX386_BLACK_LEVEL + (int32_t)luma + n_mono;
			if (mv < 0) mv = 0; else if (mv > 1023) mv = 1023;
			mono_line[x] = (uint16_t)mv;
		}
		(void)pro7_raw10_pack_line(rgb_line, width, rgb_raw10 + (size_t)y * (size_t)stride);
		(void)pro7_raw10_pack_line(mono_line, width, mono_raw10 + (size_t)y * (size_t)stride);
	}
}

/* ============================================================================
 * /var/run/meizu-rear-selfie.shm Mapping Helper
 * ============================================================================ */

static void *
open_selfie_shm(const char *path, size_t shm_bytes, int *fd_out)
{
	int fd = open(path, O_RDWR | O_CREAT, 0666);
	if (fd < 0) {
		return NULL;
	}
	if (ftruncate(fd, (off_t)shm_bytes) != 0) {
		close(fd);
		return NULL;
	}
	void *p = mmap(NULL, shm_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED) {
		close(fd);
		return NULL;
	}
	*fd_out = fd;
	return p;
}

static int
run_dry_run(uint32_t width,
            uint32_t height,
            uint32_t frames,
            const char *shm_path,
            const char *jpeg_path)
{
	if (width < 16U || height < 16U || (width & 3U) != 0U || (height & 1U) != 0U ||
	    width > PRO7_ISP_MAX_WIDTH) {
		fprintf(stderr, "pro7_camera_isp_daemon: invalid dry-run geometry %ux%u\n", width, height);
		return 1;
	}

	uint32_t raw_stride = pro7_selfie_align16(pro7_raw10_line_bytes(width));
	size_t raw_bytes = (size_t)raw_stride * (size_t)height;
	size_t y_bytes   = (size_t)width * (size_t)height;
	size_t uv_bytes  = (size_t)width * (size_t)(height >> 1);
	size_t shm_bytes = (size_t)pro7_selfie_shm_required_bytes(PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H);

	uint8_t *rgb_raw  = (uint8_t *)calloc(1U, raw_bytes);
	uint8_t *mono_raw = (uint8_t *)calloc(1U, raw_bytes);
	uint8_t *nv12_y   = (uint8_t *)calloc(1U, y_bytes);
	uint8_t *nv12_uv  = (uint8_t *)calloc(1U, uv_bytes);
	uint8_t *mono_y   = (uint8_t *)calloc(1U, y_bytes);
	uint8_t *shm_buf  = NULL;
	int      shm_fd   = -1;
	bool     shm_is_mmap = false;

	if (rgb_raw == NULL || mono_raw == NULL || nv12_y == NULL || nv12_uv == NULL || mono_y == NULL) {
		fprintf(stderr, "pro7_camera_isp_daemon: OOM allocating dry-run buffers\n");
		free(rgb_raw); free(mono_raw); free(nv12_y); free(nv12_uv); free(mono_y);
		return 1;
	}

	if (shm_path != NULL && shm_path[0] != '\0') {
		shm_buf = (uint8_t *)open_selfie_shm(shm_path, shm_bytes, &shm_fd);
		if (shm_buf != NULL) {
			shm_is_mmap = true;
		}
	}
	if (shm_buf == NULL) {
		shm_buf = (uint8_t *)calloc(1U, shm_bytes);
		if (shm_buf == NULL) {
			free(rgb_raw); free(mono_raw); free(nv12_y); free(nv12_uv); free(mono_y);
			return 1;
		}
	}

	pro7_isp_config_t isp_cfg;
	pro7_dual_fusion_cfg_t fuse_cfg;
	pro7_dual_fusion_stats_t fuse_stats;
	pro7_rt5081_flash_sync_t flash_fsm;

	pro7_isp_config_init_imx386(&isp_cfg);
	pro7_dual_fusion_cfg_default(&fuse_cfg, 256U); /* 4x ISO400 low light */
	pro7_rt5081_flash_init(&flash_fsm, false);     /* Safe default OFF */
	memset(&fuse_stats, 0, sizeof(fuse_stats));

	generate_synthetic_imx386_pair(rgb_raw, mono_raw, width, height, raw_stride, 0U);

	uint64_t t0_us = now_monotonic_us();
	uint64_t isp_us = 0ULL, mono_us = 0ULL, fuse_us = 0ULL, selfie_us = 0ULL;

	for (uint32_t f = 0U; f < frames; f++) {
		uint64_t a = now_monotonic_us();
		if (!pro7_isp_raw10_to_nv12(rgb_raw, width, height, raw_stride, PRO7_BAYER_RGGB,
		                            &isp_cfg, &g_isp_scratch, nv12_y, width, nv12_uv, width)) {
			fprintf(stderr, "pro7_camera_isp_daemon: ISP failed at frame %u\n", f);
			goto fail;
		}
		uint64_t b = now_monotonic_us();
		if (!pro7_mono_raw10_to_y8(mono_raw, width, height, raw_stride,
		                           PRO7_IMX386_BLACK_LEVEL, 256U,
		                           g_isp_scratch.raw_ring[0], mono_y, width)) {
			fprintf(stderr, "pro7_camera_isp_daemon: Mono Y8 failed at frame %u\n", f);
			goto fail;
		}
		uint64_t c = now_monotonic_us();
		if (!pro7_dual_imx386_fuse_nv12(nv12_y, nv12_uv, width, width,
		                                mono_y, width, width, height,
		                                &fuse_cfg, nv12_y, width, nv12_uv, width,
		                                &fuse_stats)) {
			fprintf(stderr, "pro7_camera_isp_daemon: Dual fusion failed at frame %u\n", f);
			goto fail;
		}
		uint64_t d = now_monotonic_us();
		if (!pro7_selfie_shm_write_nv12(shm_buf, shm_bytes, f + 1U,
		                                nv12_y, nv12_uv, width, height, width, width,
		                                PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H, false)) {
			fprintf(stderr, "pro7_camera_isp_daemon: Selfie SHM write failed at frame %u\n", f);
			goto fail;
		}
		uint64_t e = now_monotonic_us();

		isp_us    += (b - a);
		mono_us   += (c - b);
		fuse_us   += (d - c);
		selfie_us += (e - d);
	}
	uint64_t total_us = now_monotonic_us() - t0_us;

	if (jpeg_path != NULL && jpeg_path[0] != '\0') {
		if (!pro7_write_nv12_jfif_jpeg(jpeg_path, nv12_y, nv12_uv, width, height, width, width, 88U)) {
			fprintf(stderr, "pro7_camera_isp_daemon: failed writing JPEG %s\n", jpeg_path);
			goto fail;
		}
	}

	meizu_rear_selfie_shm_t hdr;
	memcpy(&hdr, shm_buf, sizeof(hdr));

	double avg_total_ms = (frames > 0U) ? ((double)total_us / 1000.0 / (double)frames) : 0.0;
	double fps = (avg_total_ms > 0.001) ? (1000.0 / avg_total_ms) : 0.0;
	printf("pro7_camera_isp_daemon: dry-run %ux%u x %u frame(s) OK [backend=%s, fmt=0x%08x '420f']\n",
	       width, height, frames, PRO7_ISP_HAVE_NEON ? "ARMv8.0-A-NEON" : "scalar",
	       isp_cfg.pixel_format);
	printf("  timing: total=%.2f ms/frame (%.1f FPS) | isp=%.2f ms | mono=%.2f ms | fuse=%.2f ms | selfie=%.2f ms\n",
	       avg_total_ms, fps,
	       (double)isp_us / 1000.0 / (double)frames,
	       (double)mono_us / 1000.0 / (double)frames,
	       (double)fuse_us / 1000.0 / (double)frames,
	       (double)selfie_us / 1000.0 / (double)frames);
	printf("  awb: r_q8=%u g_q8=%u b_q8=%u | fusion: w_eff=%u/256 mean_y=%u parallax_clamped=%u\n",
	       isp_cfg.awb.r_q8, isp_cfg.awb.g_q8, isp_cfg.awb.b_q8,
	       fuse_stats.effective_weight_q8, fuse_stats.mean_rgb_y, fuse_stats.parallax_clamped_px);
	printf("  selfie_shm: magic=0x%08x seq=%u %ux%u stride=%u total=%u bytes\n",
	       hdr.magic, hdr.seq, hdr.width, hdr.height, hdr.stride0, hdr.total_size);

	if (shm_is_mmap) {
		(void)munmap(shm_buf, shm_bytes);
		close(shm_fd);
	} else {
		free(shm_buf);
	}
	free(rgb_raw); free(mono_raw); free(nv12_y); free(nv12_uv); free(mono_y);
	return 0;

fail:
	if (shm_is_mmap) {
		(void)munmap(shm_buf, shm_bytes);
		close(shm_fd);
	} else {
		free(shm_buf);
	}
	free(rgb_raw); free(mono_raw); free(nv12_y); free(nv12_uv); free(mono_y);
	return 1;
}

static int
run_live_daemon(const char *cam_dev,
                const char *shm_path,
                const char *jpeg_dir)
{
	size_t shm_bytes = (size_t)pro7_selfie_shm_required_bytes(PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H);
	int shm_fd = -1;
	void *shm_map = open_selfie_shm(shm_path, shm_bytes, &shm_fd);
	if (shm_map == NULL) {
		fprintf(stderr, "pro7_camera_isp_daemon: cannot map %s (%s)\n", shm_path, strerror(errno));
		return 1;
	}

	uint8_t *io_buf    = NULL;
	size_t   io_cap    = 0U;
	uint8_t *nv12_y    = NULL;
	uint8_t *nv12_uv   = NULL;
	uint8_t *mono_y    = NULL;
	uint32_t alloc_w   = 0U;
	uint32_t alloc_h   = 0U;
	bool     have_mono = false;
	uint32_t mono_w    = 0U;
	uint32_t mono_h    = 0U;
	uint32_t shm_seq   = 1U;
	uint32_t shot_idx  = 1U;

	pro7_isp_config_t isp_cfg;
	pro7_dual_fusion_cfg_t fuse_cfg;
	pro7_rt5081_flash_sync_t flash_fsm;
	pro7_isp_config_init_imx386(&isp_cfg);
	pro7_dual_fusion_cfg_default(&fuse_cfg, 64U);
	pro7_rt5081_flash_init(&flash_fsm, false);

	int cam_fd = -1;
	bool logged_missing = false;

	while (!g_stop) {
		if (cam_fd < 0) {
			cam_fd = open(cam_dev, O_RDWR);
			if (cam_fd < 0) {
				if (!logged_missing) {
					fprintf(stderr, "pro7_camera_isp_daemon: %s unavailable (%s); waiting cleanly\n",
					        cam_dev, strerror(errno));
					logged_missing = true;
				}
				struct timespec ts = { 0, 250000000L };
				(void)nanosleep(&ts, NULL);
				continue;
			}
			logged_missing = false;
			fprintf(stderr, "pro7_camera_isp_daemon: attached to %s -> %s\n", cam_dev, shm_path);
		}

		/* Probe header first (or read full frame once geometry is known) */
		pro7_hakios_camera_frame_t hdr;
		if (io_buf == NULL) {
			ssize_t n = read(cam_fd, &hdr, sizeof(hdr));
			if (n != (ssize_t)sizeof(hdr)) {
				if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
					continue;
				}
				close(cam_fd);
				cam_fd = -1;
				continue;
			}
			if (!pro7_validate_rwframe_hdr(&hdr)) {
				continue;
			}
			size_t need = sizeof(hdr) + (size_t)hdr.stride * (size_t)hdr.height;
			io_buf = (uint8_t *)malloc(need);
			if (io_buf == NULL) {
				break;
			}
			io_cap = need;
		}

		ssize_t n = read(cam_fd, io_buf, io_cap);
		if (n < (ssize_t)sizeof(hdr)) {
			if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
				continue;
			}
			close(cam_fd);
			cam_fd = -1;
			continue;
		}

		memcpy(&hdr, io_buf, sizeof(hdr));
		if (!pro7_validate_rwframe_hdr(&hdr)) {
			continue;
		}
		size_t frame_bytes = (size_t)hdr.stride * (size_t)hdr.height;
		if ((size_t)n < sizeof(hdr) + frame_bytes) {
			size_t need = sizeof(hdr) + frame_bytes;
			uint8_t *nb = (uint8_t *)realloc(io_buf, need);
			if (nb == NULL) {
				break;
			}
			io_buf = nb;
			io_cap = need;
			continue;
		}

		if (hdr.width != alloc_w || hdr.height != alloc_h) {
			free(nv12_y); free(nv12_uv); free(mono_y);
			nv12_y  = (uint8_t *)calloc(1U, (size_t)hdr.width * (size_t)hdr.height);
			nv12_uv = (uint8_t *)calloc(1U, (size_t)hdr.width * (size_t)(hdr.height >> 1));
			mono_y  = (uint8_t *)calloc(1U, (size_t)hdr.width * (size_t)hdr.height);
			if (nv12_y == NULL || nv12_uv == NULL || mono_y == NULL) {
				break;
			}
			alloc_w = hdr.width;
			alloc_h = hdr.height;
			have_mono = false;
		}

		const uint8_t *raw_payload = io_buf + sizeof(hdr);
		bool is_mono = (hdr.sensor == PRO7_SENSOR_MONO || hdr.reserved[1] != 0U);
		uint16_t black = (hdr.black > 0U && hdr.black < 512U) ? (uint16_t)hdr.black : (uint16_t)PRO7_IMX386_BLACK_LEVEL;

		if (is_mono) {
			if (pro7_mono_raw10_to_y8(raw_payload, hdr.width, hdr.height, hdr.stride,
			                          black, 256U, g_isp_scratch.raw_ring[0], mono_y, hdr.width)) {
				have_mono = true;
				mono_w = hdr.width;
				mono_h = hdr.height;
			}
			continue;
		}

		if (hdr.sensor == PRO7_SENSOR_FRONT) {
			pro7_isp_config_init_s5k3p8sp(&isp_cfg);
		} else {
			pro7_isp_config_init_imx386(&isp_cfg);
		}
		isp_cfg.black_level = black;

		if (!pro7_isp_raw10_to_nv12(raw_payload, hdr.width, hdr.height, hdr.stride, hdr.bayer,
		                            &isp_cfg, &g_isp_scratch, nv12_y, hdr.width, nv12_uv, hdr.width)) {
			continue;
		}

		/* Apply Dual-IMX386 RGB+Mono luminance fusion when rear wide + fresh mono luma match */
		if (hdr.sensor == PRO7_SENSOR_WIDE && have_mono && mono_w == hdr.width && mono_h == hdr.height) {
			uint32_t gain_q6 = (hdr.gain_unity > 0U)
			                 ? ((uint32_t)(((uint64_t)hdr.gain * 64ULL) / (uint64_t)hdr.gain_unity))
			                 : 64U;
			pro7_dual_fusion_cfg_default(&fuse_cfg, gain_q6);
			(void)pro7_dual_imx386_fuse_nv12(nv12_y, nv12_uv, hdr.width, hdr.width,
			                                 mono_y, hdr.width, hdr.width, hdr.height,
			                                 &fuse_cfg, nv12_y, hdr.width, nv12_uv, hdr.width,
			                                 NULL);
		}

		(void)pro7_selfie_shm_write_nv12(shm_map, shm_bytes, shm_seq++,
		                                 nv12_y, nv12_uv, hdr.width, hdr.height,
		                                 hdr.width, hdr.width,
		                                 PRO7_REAR_VIEWPORT_W, PRO7_REAR_VIEWPORT_H, false);

		/* Enforce <= 2400 ms RT5081 flash watchdog if active */
		{
			pro7_rt5081_reg_write_t regs[2];
			size_t nregs = 0U;
			(void)pro7_rt5081_flash_tick(&flash_fsm, now_monotonic_us() / 1000ULL, regs, 2U, &nregs);
		}

		if (g_want_jpeg) {
			char out_path[256];
			g_want_jpeg = 0;
			snprintf(out_path, sizeof(out_path), "%s/pro7_shot_%04u.jpg",
			         (jpeg_dir != NULL) ? jpeg_dir : "/var/tmp", shot_idx++);
			if (pro7_write_nv12_jfif_jpeg(out_path, nv12_y, nv12_uv,
			                              hdr.width, hdr.height, hdr.width, hdr.width, 90U)) {
				fprintf(stderr, "pro7_camera_isp_daemon: captured %s (%ux%u)\n",
				        out_path, hdr.width, hdr.height);
			}
		}
	}

	if (cam_fd >= 0) close(cam_fd);
	(void)munmap(shm_map, shm_bytes);
	close(shm_fd);
	free(io_buf); free(nv12_y); free(nv12_uv); free(mono_y);
	return 0;
}

int
main(int argc, char **argv)
{
	bool        dry_run   = false;
	uint32_t    width     = 2016U;
	uint32_t    height    = 1508U;
	uint32_t    frames    = 5U;
	const char *cam_dev   = PRO7_HAKIOS_CAMERA_DEVICE;
	const char *shm_path  = PRO7_SELFIE_SHM_PATH;
	const char *shm_out   = NULL;
	const char *jpeg_path = NULL;
	const char *jpeg_dir  = "/var/tmp";

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dry-run") == 0) {
			dry_run = true;
		} else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
			width = (uint32_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
			height = (uint32_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
			frames = (uint32_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--camera") == 0 && i + 1 < argc) {
			cam_dev = argv[++i];
		} else if (strcmp(argv[i], "--shm") == 0 && i + 1 < argc) {
			shm_path = argv[++i];
		} else if (strcmp(argv[i], "--shm-out") == 0 && i + 1 < argc) {
			shm_out = argv[++i];
		} else if (strcmp(argv[i], "--dump-jpeg") == 0 && i + 1 < argc) {
			jpeg_path = argv[++i];
		} else if (strcmp(argv[i], "--jpeg-dir") == 0 && i + 1 < argc) {
			jpeg_dir = argv[++i];
		}
	}

#ifdef __APPLE__
	if (!dry_run && bootarg_has_flag("pro7_cam_isp=0")) {
		fprintf(stderr, "pro7_camera_isp_daemon: disabled via pro7_cam_isp=0; exiting cleanly\n");
		return 0;
	}
#endif

	signal(SIGINT, on_stop_signal);
	signal(SIGTERM, on_stop_signal);
	signal(SIGUSR1, on_shutter_signal);
	signal(SIGPIPE, SIG_IGN);

	if (dry_run) {
		return run_dry_run(width, height, frames, shm_out, jpeg_path);
	}
	return run_live_daemon(cam_dev, shm_path, jpeg_dir);
}

/*
 * pro7_vcodec_vt_logic.h
 *
 * Pure freestanding C11 (ZERO heap allocation, ZERO libc dependency) hardware
 * codec ABI, fail-safe VideoToolbox SW fallback policy, AVCC <-> Annex-B
 * bitstream converter, spec-compliant H.264 Baseline I-PCM frame encoder, and
 * streaming ISO BMFF (.mp4) muxer + box integrity validator for Meizu PRO 7
 * (MT6757CD / Helio P25, ARMv8.0-A) iOS 16.5.
 *
 * Shared directly by:
 *   - libpro7_vcodec_vt.m          (/redwood/lib/libpro7_vcodec_vt.dylib)
 *   - pro7_screenrec.c             (/redwood/bin/pro7_screenrec)
 *   - test_p7w4_08_vt_screenrec.c  (GCC + Clang ASan/UBSan host test suite)
 *
 * SAFETY INVARIANTS:
 *   - Zero heap allocations anywhere in this header.
 *   - Hardware VDEC/VENC strictly opt-in via boot-args meizu_vdec=1 / meizu_venc=1.
 *   - Any ENODEV/EIO/ETIMEDOUT/BAD_ABI/UNSUPPORTED_PROFILE falls back cleanly to
 *     Apple SW VCPH264/VCPHEVC (0 crashes, 0 -12912, 0 -12100).
 *   - Deterministic XNU Darwin ioctl bit layout identical on host & iOS arm64.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef PRO7_VCODEC_VT_LOGIC_H
#define PRO7_VCODEC_VT_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Freestanding Memory & String Utilities (Zero libc / Zero heap)
 * ============================================================================ */

static inline void
pro7_vc_memset(void *dst, uint8_t val, size_t n)
{
	uint8_t *p = (uint8_t *)dst;
	for (size_t i = 0u; i < n; i++) {
		p[i] = val;
	}
}

static inline void
pro7_vc_memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (size_t i = 0u; i < n; i++) {
		d[i] = s[i];
	}
}

static inline int
pro7_vc_memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *pa = (const uint8_t *)a;
	const uint8_t *pb = (const uint8_t *)b;
	for (size_t i = 0u; i < n; i++) {
		if (pa[i] != pb[i]) {
			return (int)pa[i] - (int)pb[i];
		}
	}
	return 0;
}

static inline size_t
pro7_vc_strlen(const char *s)
{
	size_t n = 0u;
	if (s == NULL) {
		return 0u;
	}
	while (s[n] != '\0') {
		n++;
	}
	return n;
}

static inline size_t
pro7_vc_strlcpy(char *dst, const char *src, size_t cap)
{
	size_t slen = pro7_vc_strlen(src);
	if (dst == NULL || cap == 0u) {
		return slen;
	}
	size_t copy = slen < (cap - 1u) ? slen : (cap - 1u);
	for (size_t i = 0u; i < copy; i++) {
		dst[i] = src[i];
	}
	dst[copy] = '\0';
	return slen;
}

static inline bool
pro7_vc_streq(const char *a, const char *b)
{
	if (a == NULL || b == NULL) {
		return false;
	}
	while (*a != '\0' && *b != '\0') {
		if (*a != *b) {
			return false;
		}
		a++;
		b++;
	}
	return *a == *b;
}

static inline void
pro7_vc_put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)((v >> 8) & 0xFFu);
	p[1] = (uint8_t)(v & 0xFFu);
}

static inline void
pro7_vc_put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xFFu);
	p[1] = (uint8_t)((v >> 16) & 0xFFu);
	p[2] = (uint8_t)((v >> 8) & 0xFFu);
	p[3] = (uint8_t)(v & 0xFFu);
}

static inline void
pro7_vc_put_be64(uint8_t *p, uint64_t v)
{
	pro7_vc_put_be32(p, (uint32_t)(v >> 32));
	pro7_vc_put_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

static inline uint16_t
pro7_vc_get_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t
pro7_vc_get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint64_t
pro7_vc_get_be64(const uint8_t *p)
{
	return ((uint64_t)pro7_vc_get_be32(p) << 32) | (uint64_t)pro7_vc_get_be32(p + 4);
}

#define PRO7_FOURCC(a, b, c, d) \
	(((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
	 ((uint32_t)(uint8_t)(c) << 8)  | (uint32_t)(uint8_t)(d))

/* ============================================================================
 * 2. Shared /dev/meizu-vdec & /dev/meizu-venc Kernel/User Ioctl ABI (v1)
 * ============================================================================ */

#define MEIZU_VDEC_DEV_PATH             "/dev/meizu-vdec"
#define MEIZU_VENC_DEV_PATH             "/dev/meizu-venc"

#define MEIZU_VDEC_MAGIC                0x4D5A5644u /* "MZVD" */
#define MEIZU_VENC_MAGIC                0x4D5A5645u /* "MZVE" */
#define MEIZU_VCODEC_ABI_VER            1u
#define MEIZU_PRO7_SOC_ID               0x6757u     /* MT6757CD Helio P25 */

/* Hardware state codes */
#define MEIZU_VCODEC_STATE_OFF          0u
#define MEIZU_VCODEC_STATE_READY        1u
#define MEIZU_VCODEC_STATE_BUSY         2u
#define MEIZU_VCODEC_STATE_FAULT        3u

/* Supported codec bitmask */
#define MEIZU_VCODEC_FMT_H264           (1u << 0)
#define MEIZU_VCODEC_FMT_HEVC           (1u << 1)
#define MEIZU_VCODEC_FMT_MPEG4          (1u << 2)
#define MEIZU_VCODEC_FMT_VP8            (1u << 3)

/* Supported pixel format bitmask */
#define MEIZU_VCODEC_PIXFMT_NV12        (1u << 0)
#define MEIZU_VCODEC_PIXFMT_NV21        (1u << 1)
#define MEIZU_VCODEC_PIXFMT_MT21        (1u << 2)
#define MEIZU_VCODEC_PIXFMT_BGRA        (1u << 3)

/* H.264 / HEVC profile_idc constants */
#define MEIZU_H264_PROFILE_BASELINE     66u
#define MEIZU_H264_PROFILE_MAIN         77u
#define MEIZU_H264_PROFILE_EXTENDED     88u
#define MEIZU_H264_PROFILE_HIGH         100u
#define MEIZU_H264_PROFILE_HIGH10       110u
#define MEIZU_H264_PROFILE_HIGH422      122u
#define MEIZU_H264_PROFILE_HIGH444      244u

#define MEIZU_HEVC_PROFILE_MAIN         1u
#define MEIZU_HEVC_PROFILE_MAIN10       2u

/* MT6757CD hardware dimension & rate bounds (supports 1080x1920 & 1920x1080) */
#define MEIZU_VCODEC_MIN_WIDTH          64u
#define MEIZU_VCODEC_MIN_HEIGHT         64u
#define MEIZU_VCODEC_MAX_WIDTH          1920u
#define MEIZU_VCODEC_MAX_HEIGHT         1920u
#define MEIZU_VCODEC_MAX_PIXELS         (1920ull * 1088ull) /* 2,088,960 px */
#define MEIZU_VCODEC_MAX_H264_LEVEL     42u                 /* Level 4.2 */
#define MEIZU_VCODEC_MIN_FPS            1u
#define MEIZU_VCODEC_MAX_FPS            60u
#define MEIZU_VCODEC_DEFAULT_FPS        30u
#define MEIZU_VCODEC_DEFAULT_BITRATE    4000000u            /* 4 Mbps */
#define MEIZU_VCODEC_MAX_BITRATE        20000000u           /* 20 Mbps */
#define MEIZU_VCODEC_DEFAULT_TIMEOUT_MS 1500u

/* Frame flags */
#define MEIZU_VCODEC_FRAME_KEYFRAME     (1u << 0)
#define MEIZU_VCODEC_FRAME_CSD          (1u << 1)
#define MEIZU_VCODEC_FRAME_EOS          (1u << 2)
#define MEIZU_VCODEC_FRAME_CORRUPT      (1u << 3)

/* Encoder rate-control modes */
#define MEIZU_VENC_RC_CBR               0u
#define MEIZU_VENC_RC_VBR               1u
#define MEIZU_VENC_RC_CQP               2u

/* Portable XNU Darwin ioctl command encoding (identical across Linux host & iOS arm64) */
#define PRO7_IOC_VOID                   0x20000000u
#define PRO7_IOC_OUT                    0x40000000u
#define PRO7_IOC_IN                     0x80000000u
#define PRO7_IOC_INOUT                  (PRO7_IOC_IN | PRO7_IOC_OUT)
#define PRO7_IOC_ENCODE(dir, grp, num, sz) \
	((uint32_t)(dir) | (((uint32_t)(sz) & 0x1FFFu) << 16) | \
	 (((uint32_t)(uint8_t)(grp)) << 8) | ((uint32_t)(num) & 0xFFu))

/* ---- VDEC (/dev/meizu-vdec) ABI structs ---- */

struct meizu_vdec_caps {
	uint32_t magic;
	uint32_t abi_version;
	uint32_t state;
	uint32_t codecs_mask;
	uint32_t pixfmts_mask;
	uint32_t max_width;
	uint32_t max_height;
	uint32_t max_fps;
	uint32_t max_sessions;
	uint32_t hw_id;
	uint32_t flags;
	uint32_t max_level_idc;
	uint32_t reserved[4];
};

struct meizu_vdec_session_cfg {
	uint32_t magic;
	uint32_t abi_version;
	uint32_t session_id;
	uint32_t codec;
	uint32_t profile_idc;
	uint32_t level_idc;
	uint32_t width;
	uint32_t height;
	uint32_t out_pixfmt;
	uint32_t bit_depth;
	uint32_t flags;
	uint32_t out_min_bytes;
	uint32_t reserved[4];
};

struct meizu_vdec_frame {
	uint32_t magic;
	uint32_t abi_version;
	uint32_t session_id;
	uint32_t flags;
	uint64_t pts_us;
	uint64_t in_ptr;
	uint32_t in_bytes;
	uint32_t in_reserved;
	uint64_t out_ptr;
	uint32_t out_capacity;
	uint32_t out_bytes;
	uint32_t out_width;
	uint32_t out_height;
	uint32_t out_stride_y;
	uint32_t timeout_ms;
	int32_t  status;
	uint32_t reserved;
};

struct meizu_vdec_session_ctl {
	uint32_t magic;
	uint32_t abi_version;
	uint32_t session_id;
	uint32_t flags;
};

/* ---- VENC (/dev/meizu-venc) ABI structs ---- */

struct meizu_venc_caps {
	uint32_t magic;
	uint32_t abi_version;
	uint32_t state;
	uint32_t codecs_mask;
	uint32_t pixfmts_mask;
	uint32_t max_width;
	uint32_t max_height;
	uint32_t max_fps;
	uint32_t max_sessions;
	uint32_t hw_id;
	uint32_t flags;
	uint32_t max_bitrate;
	uint32_t reserved[4];
};

struct meizu_venc_session_cfg {
	uint32_t magic;
	uint32_t abi_version;
	uint32_t session_id;
	uint32_t codec;
	uint32_t profile_idc;
	uint32_t level_idc;
	uint32_t width;
	uint32_t height;
	uint32_t in_pixfmt;
	uint32_t fps;
	uint32_t bitrate;
	uint32_t gop_interval;
	uint32_t rc_mode;
	uint32_t out_min_bytes;
	uint32_t reserved[2];
};

struct meizu_venc_frame {
	uint32_t magic;
	uint32_t abi_version;
	uint32_t session_id;
	uint32_t flags;
	uint64_t pts_us;
	uint64_t in_ptr;
	uint32_t in_bytes;
	uint32_t in_stride_y;
	uint64_t out_ptr;
	uint32_t out_capacity;
	uint32_t out_bytes;
	uint32_t out_flags;
	uint32_t iosurface_id;
	uint32_t qp;
	uint32_t timeout_ms;
	int32_t  status;
	uint32_t reserved;
};

struct meizu_venc_session_ctl {
	uint32_t magic;
	uint32_t abi_version;
	uint32_t session_id;
	uint32_t flags;
};

/* Ioctl command codes */
#define MEIZU_VDEC_IOC_GET_CAPS      PRO7_IOC_ENCODE(PRO7_IOC_OUT,   'D', 1u, sizeof(struct meizu_vdec_caps))
#define MEIZU_VDEC_IOC_SESSION_OPEN  PRO7_IOC_ENCODE(PRO7_IOC_INOUT, 'D', 2u, sizeof(struct meizu_vdec_session_cfg))
#define MEIZU_VDEC_IOC_SESSION_CLOSE PRO7_IOC_ENCODE(PRO7_IOC_INOUT, 'D', 3u, sizeof(struct meizu_vdec_session_ctl))
#define MEIZU_VDEC_IOC_DECODE_FRAME  PRO7_IOC_ENCODE(PRO7_IOC_INOUT, 'D', 4u, sizeof(struct meizu_vdec_frame))
#define MEIZU_VDEC_IOC_FLUSH         PRO7_IOC_ENCODE(PRO7_IOC_INOUT, 'D', 5u, sizeof(struct meizu_vdec_session_ctl))
#define MEIZU_VDEC_IOC_RESET         PRO7_IOC_ENCODE(PRO7_IOC_VOID,  'D', 6u, 0u)

#define MEIZU_VENC_IOC_GET_CAPS      PRO7_IOC_ENCODE(PRO7_IOC_OUT,   'E', 1u, sizeof(struct meizu_venc_caps))
#define MEIZU_VENC_IOC_SESSION_OPEN  PRO7_IOC_ENCODE(PRO7_IOC_INOUT, 'E', 2u, sizeof(struct meizu_venc_session_cfg))
#define MEIZU_VENC_IOC_SESSION_CLOSE PRO7_IOC_ENCODE(PRO7_IOC_INOUT, 'E', 3u, sizeof(struct meizu_venc_session_ctl))
#define MEIZU_VENC_IOC_ENCODE_FRAME  PRO7_IOC_ENCODE(PRO7_IOC_INOUT, 'E', 4u, sizeof(struct meizu_venc_frame))
#define MEIZU_VENC_IOC_FLUSH         PRO7_IOC_ENCODE(PRO7_IOC_INOUT, 'E', 5u, sizeof(struct meizu_venc_session_ctl))
#define MEIZU_VENC_IOC_RESET         PRO7_IOC_ENCODE(PRO7_IOC_VOID,  'E', 6u, 0u)

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__cplusplus)
_Static_assert(sizeof(struct meizu_vdec_caps) == 64u, "meizu_vdec_caps must be 64 bytes");
_Static_assert(sizeof(struct meizu_vdec_session_cfg) == 64u, "meizu_vdec_session_cfg must be 64 bytes");
_Static_assert(sizeof(struct meizu_vdec_frame) == 80u, "meizu_vdec_frame must be 80 bytes");
_Static_assert(sizeof(struct meizu_vdec_session_ctl) == 16u, "meizu_vdec_session_ctl must be 16 bytes");
_Static_assert(sizeof(struct meizu_venc_caps) == 64u, "meizu_venc_caps must be 64 bytes");
_Static_assert(sizeof(struct meizu_venc_session_cfg) == 64u, "meizu_venc_session_cfg must be 64 bytes");
_Static_assert(sizeof(struct meizu_venc_frame) == 80u, "meizu_venc_frame must be 80 bytes");
_Static_assert(sizeof(struct meizu_venc_session_ctl) == 16u, "meizu_venc_session_ctl must be 16 bytes");
_Static_assert(offsetof(struct meizu_vdec_frame, pts_us) == 16u, "vdec pts_us 8B aligned");
_Static_assert(offsetof(struct meizu_vdec_frame, in_ptr) == 24u, "vdec in_ptr 8B aligned");
_Static_assert(offsetof(struct meizu_vdec_frame, out_ptr) == 40u, "vdec out_ptr 8B aligned");
_Static_assert(offsetof(struct meizu_venc_frame, pts_us) == 16u, "venc pts_us 8B aligned");
_Static_assert(offsetof(struct meizu_venc_frame, in_ptr) == 24u, "venc in_ptr 8B aligned");
_Static_assert(offsetof(struct meizu_venc_frame, out_ptr) == 40u, "venc out_ptr 8B aligned");
_Static_assert(MEIZU_VDEC_IOC_GET_CAPS == 0x40404401u, "MEIZU_VDEC_IOC_GET_CAPS code");
_Static_assert(MEIZU_VDEC_IOC_SESSION_OPEN == 0xC0404402u, "MEIZU_VDEC_IOC_SESSION_OPEN code");
_Static_assert(MEIZU_VDEC_IOC_SESSION_CLOSE == 0xC0104403u, "MEIZU_VDEC_IOC_SESSION_CLOSE code");
_Static_assert(MEIZU_VDEC_IOC_DECODE_FRAME == 0xC0504404u, "MEIZU_VDEC_IOC_DECODE_FRAME code");
_Static_assert(MEIZU_VDEC_IOC_FLUSH == 0xC0104405u, "MEIZU_VDEC_IOC_FLUSH code");
_Static_assert(MEIZU_VDEC_IOC_RESET == 0x20004406u, "MEIZU_VDEC_IOC_RESET code");
_Static_assert(MEIZU_VENC_IOC_GET_CAPS == 0x40404501u, "MEIZU_VENC_IOC_GET_CAPS code");
_Static_assert(MEIZU_VENC_IOC_SESSION_OPEN == 0xC0404502u, "MEIZU_VENC_IOC_SESSION_OPEN code");
_Static_assert(MEIZU_VENC_IOC_SESSION_CLOSE == 0xC0104503u, "MEIZU_VENC_IOC_SESSION_CLOSE code");
_Static_assert(MEIZU_VENC_IOC_ENCODE_FRAME == 0xC0504504u, "MEIZU_VENC_IOC_ENCODE_FRAME code");
_Static_assert(MEIZU_VENC_IOC_FLUSH == 0xC0104505u, "MEIZU_VENC_IOC_FLUSH code");
_Static_assert(MEIZU_VENC_IOC_RESET == 0x20004506u, "MEIZU_VENC_IOC_RESET code");
#endif

/* ============================================================================
 * 3. Error Codes, VideoToolbox Status Constants & Boot-Args Configuration
 * ============================================================================ */

#define PRO7_VC_OK                      0
#define PRO7_VC_ERR_INVAL               (-1)
#define PRO7_VC_ERR_NOBUF               (-2)
#define PRO7_VC_ERR_OVERFLOW            (-3)
#define PRO7_VC_ERR_NO_NALS             (-4)
#define PRO7_VC_ERR_BAD_NAL             (-5)
#define PRO7_VC_ERR_UNSUPPORTED_PROFILE (-6)
#define PRO7_VC_ERR_UNSUPPORTED_DIM     (-7)
#define PRO7_VC_ERR_BAD_ABI             (-8)
#define PRO7_VC_ERR_IO                  (-9)
#define PRO7_VC_ERR_STATE               (-10)
#define PRO7_VC_ERR_BAD_BOX             (-11)

/* Portable POSIX errno subset for freestanding policy evaluation */
#define PRO7_ERRNO_EIO                  5
#define PRO7_ERRNO_EBUSY                16
#define PRO7_ERRNO_ENODEV               19
#define PRO7_ERRNO_EINVAL               22
#define PRO7_ERRNO_ENOSYS               78
#define PRO7_ERRNO_ETIMEDOUT            60   /* Darwin ETIMEDOUT */
#define PRO7_ERRNO_LINUX_ETIMEDOUT      110  /* Linux ETIMEDOUT */

/* Apple VideoToolbox / CoreMedia / Fig error codes */
#define PRO7_VT_NO_ERR                  0
#define PRO7_FIG_ERR_PROP_NOT_SUPPORTED (-12100)
#define PRO7_VT_ERR_PROP_NOT_SUPPORTED  (-12900)
#define PRO7_VT_ERR_PROP_READ_ONLY      (-12901)
#define PRO7_VT_ERR_PARAM               (-12902)
#define PRO7_VT_ERR_NO_DECODER          (-12906)
#define PRO7_VT_ERR_DECODER_MALFUNCTION (-12909)
#define PRO7_VT_ERR_NO_ENCODER          (-12910)
#define PRO7_VT_ERR_ENCODER_MALFUNCTION (-12912)

struct pro7_vcodec_bootargs {
	uint8_t  meizu_vdec;        /* meizu_vdec=1 (default 0 = off, 0 overhead) */
	uint8_t  meizu_venc;        /* meizu_venc=1 (default 0 = off, 0 overhead) */
	uint8_t  replay_compat;     /* pro7_replay_compat=1 (default 1 when active) */
	uint8_t  sw_threads;        /* pro7_vt_sw_threads=N (default 2 on 8x A53) */
	uint32_t max_sw_bitrate;    /* pro7_vt_max_bitrate=N (default 6 Mbps) */
};

static inline bool
pro7_vc_is_ws(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static inline bool
pro7_vc_parse_u32_token(const char *bootargs, const char *key, uint32_t *out_val)
{
	size_t klen;
	const char *p;
	bool found = false;

	if (bootargs == NULL || key == NULL || out_val == NULL) {
		return false;
	}
	klen = pro7_vc_strlen(key);
	if (klen == 0u) {
		return false;
	}
	p = bootargs;
	while (*p != '\0') {
		while (*p != '\0' && pro7_vc_is_ws(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		const char *tok = p;
		while (*p != '\0' && !pro7_vc_is_ws(*p)) {
			p++;
		}
		size_t tlen = (size_t)(p - tok);
		if (tlen > klen + 1u && tok[klen] == '=' &&
		    pro7_vc_memcmp(tok, key, klen) == 0) {
			const char *vp = tok + klen + 1u;
			uint64_t acc = 0u;
			bool any = false;
			while (vp < p && *vp >= '0' && *vp <= '9') {
				any = true;
				acc = acc * 10u + (uint64_t)(*vp - '0');
				if (acc > 0xFFFFFFFFull) {
					acc = 0xFFFFFFFFull;
				}
				vp++;
			}
			if (any && vp == p) {
				*out_val = (uint32_t)acc;
				found = true;
			}
		}
	}
	return found;
}

static inline void
pro7_vcodec_parse_bootargs(const char *bootargs, struct pro7_vcodec_bootargs *cfg)
{
	uint32_t v = 0u;
	if (cfg == NULL) {
		return;
	}
	pro7_vc_memset(cfg, 0, sizeof(*cfg));
	cfg->meizu_vdec = 0u;
	cfg->meizu_venc = 0u;
	cfg->replay_compat = 1u;
	cfg->sw_threads = 2u; /* Calm default on 8x Cortex-A53 */
	cfg->max_sw_bitrate = 6000000u;

	if (bootargs == NULL) {
		return;
	}
	if (pro7_vc_parse_u32_token(bootargs, "meizu_vdec", &v)) {
		cfg->meizu_vdec = (v != 0u) ? 1u : 0u;
	}
	if (pro7_vc_parse_u32_token(bootargs, "meizu_venc", &v)) {
		cfg->meizu_venc = (v != 0u) ? 1u : 0u;
	}
	if (pro7_vc_parse_u32_token(bootargs, "pro7_replay_compat", &v)) {
		cfg->replay_compat = (v != 0u) ? 1u : 0u;
	}
	if (pro7_vc_parse_u32_token(bootargs, "pro7_vt_sw_threads", &v)) {
		if (v < 1u) {
			v = 1u;
		}
		if (v > 4u) {
			v = 4u;
		}
		cfg->sw_threads = (uint8_t)v;
	}
	if (pro7_vc_parse_u32_token(bootargs, "pro7_vt_max_bitrate", &v)) {
		if (v >= 500000u && v <= MEIZU_VCODEC_MAX_BITRATE) {
			cfg->max_sw_bitrate = v;
		}
	}
}

/* Check whether a process name is an authorized VideoToolbox bridge host */
static inline bool
pro7_vcodec_target_process(const char *prog)
{
	if (prog == NULL || prog[0] == '\0') {
		return false;
	}
	return pro7_vc_streq(prog, "mediaserverd") ||
	       pro7_vc_streq(prog, "replayd") ||
	       pro7_vc_streq(prog, "Camera") ||
	       pro7_vc_streq(prog, "MobileSafari") ||
	       pro7_vc_streq(prog, "VTDecoderXPCService") ||
	       pro7_vc_streq(prog, "VTEncoderXPCService");
}

static inline bool
pro7_vcodec_is_replay_process(const char *prog)
{
	return pro7_vc_streq(prog, "replayd");
}

/* ============================================================================
 * 4. Capability Validation, Profile Check & Fail-Safe SW Fallback State Machine
 * ============================================================================ */

static inline bool
pro7_vc_nv12_bytes(uint32_t width, uint32_t stride_y, uint32_t height, uint64_t *out_bytes)
{
	uint64_t y_sz, uv_sz;
	if (out_bytes != NULL) {
		*out_bytes = 0u;
	}
	if (width < MEIZU_VCODEC_MIN_WIDTH || height < MEIZU_VCODEC_MIN_HEIGHT ||
	    (width & 1u) != 0u || (height & 1u) != 0u || stride_y < width) {
		return false;
	}
	y_sz = (uint64_t)stride_y * (uint64_t)height;
	uv_sz = (uint64_t)stride_y * (uint64_t)(height / 2u);
	if (y_sz > UINT64_MAX - uv_sz) {
		return false;
	}
	if (out_bytes != NULL) {
		*out_bytes = y_sz + uv_sz;
	}
	return true;
}

static inline bool
pro7_vdec_caps_valid(const struct meizu_vdec_caps *caps)
{
	if (caps == NULL) {
		return false;
	}
	if (caps->magic != MEIZU_VDEC_MAGIC ||
	    caps->abi_version != MEIZU_VCODEC_ABI_VER ||
	    caps->state != MEIZU_VCODEC_STATE_READY) {
		return false;
	}
	if ((caps->codecs_mask & (MEIZU_VCODEC_FMT_H264 | MEIZU_VCODEC_FMT_HEVC)) == 0u) {
		return false;
	}
	if ((caps->pixfmts_mask & MEIZU_VCODEC_PIXFMT_NV12) == 0u) {
		return false;
	}
	if (caps->max_width < MEIZU_VCODEC_MIN_WIDTH ||
	    caps->max_height < MEIZU_VCODEC_MIN_HEIGHT ||
	    caps->max_sessions == 0u) {
		return false;
	}
	return true;
}

static inline bool
pro7_venc_caps_valid(const struct meizu_venc_caps *caps)
{
	if (caps == NULL) {
		return false;
	}
	if (caps->magic != MEIZU_VENC_MAGIC ||
	    caps->abi_version != MEIZU_VCODEC_ABI_VER ||
	    caps->state != MEIZU_VCODEC_STATE_READY) {
		return false;
	}
	if ((caps->codecs_mask & MEIZU_VCODEC_FMT_H264) == 0u) {
		return false;
	}
	if ((caps->pixfmts_mask & MEIZU_VCODEC_PIXFMT_NV12) == 0u) {
		return false;
	}
	if (caps->max_width < MEIZU_VCODEC_MIN_WIDTH ||
	    caps->max_height < MEIZU_VCODEC_MIN_HEIGHT ||
	    caps->max_sessions == 0u) {
		return false;
	}
	return true;
}

static inline int
pro7_vcodec_check_dims(uint32_t width, uint32_t height, uint32_t max_w, uint32_t max_h)
{
	uint64_t px;
	if (max_w == 0u || max_w > MEIZU_VCODEC_MAX_WIDTH) {
		max_w = MEIZU_VCODEC_MAX_WIDTH;
	}
	if (max_h == 0u || max_h > MEIZU_VCODEC_MAX_HEIGHT) {
		max_h = MEIZU_VCODEC_MAX_HEIGHT;
	}
	if (width < MEIZU_VCODEC_MIN_WIDTH || width > max_w || (width & 1u) != 0u) {
		return PRO7_VC_ERR_UNSUPPORTED_DIM;
	}
	if (height < MEIZU_VCODEC_MIN_HEIGHT || height > max_h || (height & 1u) != 0u) {
		return PRO7_VC_ERR_UNSUPPORTED_DIM;
	}
	px = (uint64_t)width * (uint64_t)height;
	if (px == 0u || px > MEIZU_VCODEC_MAX_PIXELS) {
		return PRO7_VC_ERR_UNSUPPORTED_DIM;
	}
	return PRO7_VC_OK;
}

static inline int
pro7_vcodec_check_profile(bool is_encoder, uint32_t codec, uint32_t profile_idc,
    uint32_t level_idc, uint32_t bit_depth, uint32_t caps_codecs_mask,
    uint32_t max_level_idc)
{
	if ((caps_codecs_mask & codec) == 0u) {
		return PRO7_VC_ERR_UNSUPPORTED_PROFILE;
	}
	if (bit_depth != 0u && bit_depth != 8u) {
		return PRO7_VC_ERR_UNSUPPORTED_PROFILE;
	}
	if (codec == MEIZU_VCODEC_FMT_H264) {
		if (profile_idc != 0u &&
		    profile_idc != MEIZU_H264_PROFILE_BASELINE &&
		    profile_idc != MEIZU_H264_PROFILE_MAIN &&
		    profile_idc != MEIZU_H264_PROFILE_HIGH) {
			return PRO7_VC_ERR_UNSUPPORTED_PROFILE;
		}
		uint32_t lim = (max_level_idc != 0u) ? max_level_idc : MEIZU_VCODEC_MAX_H264_LEVEL;
		if (level_idc != 0u && level_idc > lim) {
			return PRO7_VC_ERR_UNSUPPORTED_PROFILE;
		}
		return PRO7_VC_OK;
	}
	if (codec == MEIZU_VCODEC_FMT_HEVC) {
		/* MT6757CD VENC is H.264-only; HEVC encode cleanly falls back to SW VCPHEVC. */
		if (is_encoder) {
			return PRO7_VC_ERR_UNSUPPORTED_PROFILE;
		}
		if (profile_idc != 0u && profile_idc != MEIZU_HEVC_PROFILE_MAIN) {
			return PRO7_VC_ERR_UNSUPPORTED_PROFILE;
		}
		return PRO7_VC_OK;
	}
	return PRO7_VC_ERR_UNSUPPORTED_PROFILE;
}

typedef enum {
	PRO7_VT_REASON_OK = 0,
	PRO7_VT_REASON_DISABLED = 1,
	PRO7_VT_REASON_ENODEV = 2,
	PRO7_VT_REASON_EIO = 3,
	PRO7_VT_REASON_ETIMEDOUT = 4,
	PRO7_VT_REASON_EBUSY = 5,
	PRO7_VT_REASON_UNSUPPORTED_PROFILE = 6,
	PRO7_VT_REASON_UNSUPPORTED_DIM = 7,
	PRO7_VT_REASON_BAD_ABI = 8,
	PRO7_VT_REASON_BAD_BITSTREAM = 9
} pro7_vt_reason_t;

typedef enum {
	PRO7_VT_ACT_USE_HW = 0,
	PRO7_VT_ACT_SW_ONLY = 1,
	PRO7_VT_ACT_FALLBACK_SW_SESSION = 2,
	PRO7_VT_ACT_FALLBACK_SW_LATCH = 3
} pro7_vt_action_t;

typedef enum {
	PRO7_VT_SW_H264 = 0,  /* Apple built-in VCPH264 / H264SW */
	PRO7_VT_SW_HEVC = 1   /* Apple VCPHEVC.videocodec */
} pro7_vt_sw_target_t;

struct pro7_vt_fallback_decision {
	pro7_vt_action_t    action;
	pro7_vt_reason_t    reason;
	pro7_vt_sw_target_t sw_target;
	int32_t             vt_status_out; /* Always 0 (handled) or clean VT fallback code, NEVER -12912 */
};

static inline pro7_vt_reason_t
pro7_vt_reason_from_errno(int err)
{
	if (err == 0) {
		return PRO7_VT_REASON_OK;
	}
	if (err == PRO7_ERRNO_ENODEV || err == PRO7_ERRNO_ENOSYS) {
		return PRO7_VT_REASON_ENODEV;
	}
	if (err == PRO7_ERRNO_EIO) {
		return PRO7_VT_REASON_EIO;
	}
	if (err == PRO7_ERRNO_ETIMEDOUT || err == PRO7_ERRNO_LINUX_ETIMEDOUT) {
		return PRO7_VT_REASON_ETIMEDOUT;
	}
	if (err == PRO7_ERRNO_EBUSY) {
		return PRO7_VT_REASON_EBUSY;
	}
	return PRO7_VT_REASON_UNSUPPORTED_PROFILE;
}

static inline struct pro7_vt_fallback_decision
pro7_vt_decide_fallback(bool bootarg_enabled, bool hw_ready, bool hw_latched_fault,
    uint32_t codec, pro7_vt_reason_t reason)
{
	struct pro7_vt_fallback_decision d;
	d.reason = reason;
	d.sw_target = (codec == MEIZU_VCODEC_FMT_HEVC) ? PRO7_VT_SW_HEVC : PRO7_VT_SW_H264;
	d.vt_status_out = PRO7_VT_NO_ERR;

	if (!bootarg_enabled) {
		d.action = PRO7_VT_ACT_SW_ONLY;
		d.reason = PRO7_VT_REASON_DISABLED;
		return d;
	}
	if (hw_latched_fault || !hw_ready) {
		d.action = PRO7_VT_ACT_FALLBACK_SW_LATCH;
		if (d.reason == PRO7_VT_REASON_OK) {
			d.reason = PRO7_VT_REASON_ENODEV;
		}
		return d;
	}
	switch (reason) {
	case PRO7_VT_REASON_OK:
		d.action = PRO7_VT_ACT_USE_HW;
		break;
	case PRO7_VT_REASON_DISABLED:
		d.action = PRO7_VT_ACT_SW_ONLY;
		break;
	case PRO7_VT_REASON_ENODEV:
	case PRO7_VT_REASON_EIO:
	case PRO7_VT_REASON_ETIMEDOUT:
	case PRO7_VT_REASON_BAD_ABI:
		d.action = PRO7_VT_ACT_FALLBACK_SW_LATCH;
		break;
	case PRO7_VT_REASON_EBUSY:
	case PRO7_VT_REASON_UNSUPPORTED_PROFILE:
	case PRO7_VT_REASON_UNSUPPORTED_DIM:
	case PRO7_VT_REASON_BAD_BITSTREAM:
	default:
		d.action = PRO7_VT_ACT_FALLBACK_SW_SESSION;
		break;
	}
	return d;
}

/* Session lifecycle tracker (zero heap, embedded directly in HW bridge/CLI state) */
typedef enum {
	PRO7_SESS_IDLE = 0,
	PRO7_SESS_HW_OPEN = 1,
	PRO7_SESS_SW_FALLBACK = 2,
	PRO7_SESS_CLOSED = 3
} pro7_sess_state_t;

struct pro7_vt_bridge_state {
	bool             bootarg_enabled;
	bool             hw_probed;
	bool             hw_ready;
	bool             hw_fault_latched;
	uint32_t         active_hw_sessions;
	uint32_t         sw_fallback_count;
	uint32_t         hw_frames_ok;
	uint32_t         sw_frames_ok;
	pro7_vt_reason_t last_reason;
};

static inline void
pro7_vt_bridge_init(struct pro7_vt_bridge_state *st, bool bootarg_enabled)
{
	if (st == NULL) {
		return;
	}
	pro7_vc_memset(st, 0, sizeof(*st));
	st->bootarg_enabled = bootarg_enabled;
	st->last_reason = bootarg_enabled ? PRO7_VT_REASON_OK : PRO7_VT_REASON_DISABLED;
}

static inline struct pro7_vt_fallback_decision
pro7_vt_bridge_record_event(struct pro7_vt_bridge_state *st, uint32_t codec,
    pro7_vt_reason_t reason)
{
	struct pro7_vt_fallback_decision d;
	if (st == NULL) {
		return pro7_vt_decide_fallback(false, false, true, codec, PRO7_VT_REASON_DISABLED);
	}
	d = pro7_vt_decide_fallback(st->bootarg_enabled, st->hw_ready,
	    st->hw_fault_latched, codec, reason);
	st->last_reason = d.reason;
	if (d.action == PRO7_VT_ACT_FALLBACK_SW_LATCH) {
		st->hw_fault_latched = true;
		st->sw_fallback_count++;
	} else if (d.action == PRO7_VT_ACT_FALLBACK_SW_SESSION) {
		st->sw_fallback_count++;
	}
	return d;
}

/*
 * Sanitize VTSessionSetProperty / VTSessionSetProperties return codes so
 * replayd / AVAssetWriter never aborts with -12100 or -12900 on HW-only keys.
 */
static inline int32_t
pro7_vt_sanitize_property_status(int32_t st)
{
	if (st == PRO7_FIG_ERR_PROP_NOT_SUPPORTED ||
	    st == PRO7_VT_ERR_PROP_NOT_SUPPORTED ||
	    st == PRO7_VT_ERR_PROP_READ_ONLY) {
		return PRO7_VT_NO_ERR;
	}
	return st;
}

/*
 * Clamp excessive HW-sized bitrates (e.g. RPMovieWriter's 19.4 Mbps) when
 * encoding on software VCPH264/VCPHEVC on 8x Cortex-A53 so recording never
 * stalls or triggers -12912.
 */
static inline uint32_t
pro7_vt_clamp_sw_bitrate(uint32_t requested_bps, uint32_t width, uint32_t height,
    uint32_t fps, uint32_t max_cap_bps)
{
	uint64_t px = (uint64_t)width * (uint64_t)height;
	uint32_t safe_fps = (fps >= 1u && fps <= 60u) ? fps : 30u;
	uint32_t target_cap;

	if (max_cap_bps < 500000u) {
		max_cap_bps = 6000000u;
	}
	/* ~0.12 bits/pixel/frame budget scaled cleanly for A53 SW real-time encode */
	uint64_t calc = (px * (uint64_t)safe_fps * 12ull) / 100ull;
	if (calc < 1500000ull) {
		calc = 1500000ull;
	}
	if (calc > (uint64_t)max_cap_bps) {
		calc = (uint64_t)max_cap_bps;
	}
	target_cap = (uint32_t)calc;
	if (requested_bps == 0u) {
		return target_cap;
	}
	return (requested_bps > target_cap) ? target_cap : requested_bps;
}

/* ============================================================================
 * 5. Bitstream AVCC (4-Byte Length) <-> Annex-B (00 00 00 01) Converter
 * ============================================================================ */

#define PRO7_H264_NAL_SLICE             1u
#define PRO7_H264_NAL_IDR               5u
#define PRO7_H264_NAL_SEI               6u
#define PRO7_H264_NAL_SPS               7u
#define PRO7_H264_NAL_PPS               8u
#define PRO7_H264_NAL_AUD               9u

struct pro7_nal_stats {
	uint32_t total_nals;
	uint32_t vcl_nals;
	uint32_t ps_nals;
	uint32_t sps_count;
	uint32_t pps_count;
	uint32_t idr_count;
};

struct pro7_h264_ps {
	bool   has_sps;
	bool   has_pps;
	size_t sps_off;
	size_t sps_len;
	size_t pps_off;
	size_t pps_len;
};

static inline size_t
pro7_find_start_code3(const uint8_t *in, size_t in_len, size_t from)
{
	if (in == NULL || from >= in_len || in_len - from < 3u) {
		return in_len;
	}
	for (size_t i = from; i + 3u <= in_len; i++) {
		if (in[i] == 0x00u && in[i + 1u] == 0x00u && in[i + 2u] == 0x01u) {
			return i;
		}
	}
	return in_len;
}

static inline bool
pro7_next_annexb_nal(const uint8_t *in, size_t in_len, size_t *cursor,
    size_t *nal_off, size_t *nal_len)
{
	while (*cursor < in_len) {
		size_t sc = pro7_find_start_code3(in, in_len, *cursor);
		if (sc >= in_len || sc + 3u >= in_len) {
			*cursor = in_len;
			return false;
		}
		size_t start = sc + 3u;
		size_t next_sc = pro7_find_start_code3(in, in_len, start);
		size_t end = next_sc;
		while (end > start && in[end - 1u] == 0x00u) {
			end--;
		}
		*cursor = next_sc;
		if (end > start) {
			*nal_off = start;
			*nal_len = end - start;
			return true;
		}
	}
	return false;
}

/*
 * Convert AVCC (4-byte BE length-prefixed NALUs) -> Annex-B (00 00 00 01 prefixed).
 * Strictly bounds-checked against integer overflow, zero-length NALs, and truncation.
 * Passing out == NULL computes required *out_len without writing.
 */
static inline int
pro7_avcc_to_annexb(const uint8_t *in, size_t in_len,
    uint8_t *out, size_t out_cap, size_t *out_len, struct pro7_nal_stats *stats)
{
	size_t pos = 0u;
	size_t written = 0u;
	struct pro7_nal_stats st;

	pro7_vc_memset(&st, 0, sizeof(st));
	if (out_len != NULL) {
		*out_len = 0u;
	}
	if (stats != NULL) {
		*stats = st;
	}
	if (in == NULL || in_len < 5u) {
		return PRO7_VC_ERR_INVAL;
	}

	while (pos < in_len) {
		if (in_len - pos < 4u) {
			return PRO7_VC_ERR_BAD_NAL;
		}
		uint32_t nlen = pro7_vc_get_be32(in + pos);
		pos += 4u;
		if (nlen == 0u || (size_t)nlen > in_len - pos) {
			return PRO7_VC_ERR_BAD_NAL;
		}
		uint8_t b0 = in[pos];
		if ((b0 & 0x80u) != 0u) {
			return PRO7_VC_ERR_BAD_NAL;
		}
		uint8_t nt = (uint8_t)(b0 & 0x1Fu);
		st.total_nals++;
		if (nt == PRO7_H264_NAL_SPS) {
			st.sps_count++;
			st.ps_nals++;
		} else if (nt == PRO7_H264_NAL_PPS) {
			st.pps_count++;
			st.ps_nals++;
		} else if (nt == PRO7_H264_NAL_AUD) {
			st.ps_nals++;
		} else {
			st.vcl_nals++;
			if (nt == PRO7_H264_NAL_IDR) {
				st.idr_count++;
			}
		}

		if (written > SIZE_MAX - 4u || written + 4u > SIZE_MAX - (size_t)nlen) {
			return PRO7_VC_ERR_OVERFLOW;
		}
		size_t need = written + 4u + (size_t)nlen;
		if (out != NULL) {
			if (need > out_cap) {
				return PRO7_VC_ERR_NOBUF;
			}
			out[written + 0u] = 0x00u;
			out[written + 1u] = 0x00u;
			out[written + 2u] = 0x00u;
			out[written + 3u] = 0x01u;
			pro7_vc_memcpy(out + written + 4u, in + pos, (size_t)nlen);
		}
		written = need;
		pos += (size_t)nlen;
	}

	if (st.total_nals == 0u) {
		return PRO7_VC_ERR_NO_NALS;
	}
	if (out_len != NULL) {
		*out_len = written;
	}
	if (stats != NULL) {
		*stats = st;
	}
	return PRO7_VC_OK;
}

/*
 * Convert Annex-B (00 00 01 or 00 00 00 01 prefixed) -> AVCC (4-byte BE length prefixed).
 * When strip_ps == true, SPS(7)/PPS(8)/AUD(9) are omitted (ISO 14496-15 'avc1' sample format).
 * Passing out == NULL computes required *out_len without writing.
 */
static inline int
pro7_annexb_to_avcc(const uint8_t *in, size_t in_len, bool strip_ps,
    uint8_t *out, size_t out_cap, size_t *out_len, struct pro7_nal_stats *stats)
{
	size_t cursor = 0u, written = 0u, nal_off = 0u, nal_len = 0u;
	struct pro7_nal_stats st;

	pro7_vc_memset(&st, 0, sizeof(st));
	if (out_len != NULL) {
		*out_len = 0u;
	}
	if (stats != NULL) {
		*stats = st;
	}
	if (in == NULL || in_len < 4u) {
		return PRO7_VC_ERR_NO_NALS;
	}

	while (pro7_next_annexb_nal(in, in_len, &cursor, &nal_off, &nal_len)) {
		uint8_t b0 = in[nal_off];
		bool is_ps = false;
		if ((b0 & 0x80u) != 0u) {
			return PRO7_VC_ERR_BAD_NAL;
		}
		uint8_t nt = (uint8_t)(b0 & 0x1Fu);
		st.total_nals++;
		if (nt == PRO7_H264_NAL_SPS) {
			st.sps_count++;
			st.ps_nals++;
			is_ps = true;
		} else if (nt == PRO7_H264_NAL_PPS) {
			st.pps_count++;
			st.ps_nals++;
			is_ps = true;
		} else if (nt == PRO7_H264_NAL_AUD) {
			st.ps_nals++;
			is_ps = true;
		} else {
			st.vcl_nals++;
			if (nt == PRO7_H264_NAL_IDR) {
				st.idr_count++;
			}
		}

		if (strip_ps && is_ps) {
			continue;
		}
		if (nal_len > 0xFFFFFFFFu || written > SIZE_MAX - 4u ||
		    written + 4u > SIZE_MAX - nal_len) {
			return PRO7_VC_ERR_OVERFLOW;
		}
		size_t need = written + 4u + nal_len;
		if (out != NULL) {
			if (need > out_cap) {
				return PRO7_VC_ERR_NOBUF;
			}
			pro7_vc_put_be32(out + written, (uint32_t)nal_len);
			pro7_vc_memcpy(out + written + 4u, in + nal_off, nal_len);
		}
		written = need;
	}

	if (st.total_nals == 0u) {
		return PRO7_VC_ERR_NO_NALS;
	}
	if (out_len != NULL) {
		*out_len = written;
	}
	if (stats != NULL) {
		*stats = st;
	}
	return PRO7_VC_OK;
}

static inline int
pro7_extract_h264_ps(const uint8_t *annexb, size_t len, struct pro7_h264_ps *ps)
{
	size_t cursor = 0u, nal_off = 0u, nal_len = 0u;
	if (annexb == NULL || ps == NULL || len < 4u) {
		return PRO7_VC_ERR_INVAL;
	}
	pro7_vc_memset(ps, 0, sizeof(*ps));
	while (pro7_next_annexb_nal(annexb, len, &cursor, &nal_off, &nal_len)) {
		uint8_t b0 = annexb[nal_off];
		if ((b0 & 0x80u) != 0u) {
			continue;
		}
		uint8_t nt = (uint8_t)(b0 & 0x1Fu);
		if (nt == PRO7_H264_NAL_SPS && !ps->has_sps && nal_len >= 4u) {
			ps->has_sps = true;
			ps->sps_off = nal_off;
			ps->sps_len = nal_len;
		} else if (nt == PRO7_H264_NAL_PPS && !ps->has_pps && nal_len >= 1u) {
			ps->has_pps = true;
			ps->pps_off = nal_off;
			ps->pps_len = nal_len;
		}
	}
	return (ps->has_sps && ps->has_pps) ? PRO7_VC_OK : PRO7_VC_ERR_NO_NALS;
}

/* Build ISO/IEC 14496-15 AVCDecoderConfigurationRecord (avcC payload) from raw SPS/PPS */
static inline int
pro7_build_avcc_record(const uint8_t *sps, size_t sps_len,
    const uint8_t *pps, size_t pps_len,
    uint8_t *out, size_t out_cap, size_t *out_len)
{
	size_t need;
	if (out_len != NULL) {
		*out_len = 0u;
	}
	if (sps == NULL || pps == NULL || sps_len < 4u || pps_len < 1u ||
	    sps_len > 0xFFFFu || pps_len > 0xFFFFu) {
		return PRO7_VC_ERR_INVAL;
	}
	need = 11u + sps_len + pps_len;
	if (out_len != NULL) {
		*out_len = need;
	}
	if (out == NULL) {
		return PRO7_VC_OK;
	}
	if (need > out_cap) {
		return PRO7_VC_ERR_NOBUF;
	}
	out[0] = 1u;                                  /* configurationVersion */
	out[1] = sps[1];                              /* AVCProfileIndication */
	out[2] = sps[2];                              /* profile_compatibility */
	out[3] = sps[3];                              /* AVCLevelIndication */
	out[4] = 0xFFu;                               /* reserved(6b=1) + lengthSizeMinusOne=3 */
	out[5] = 0xE1u;                               /* reserved(3b=1) + numOfSPS=1 */
	pro7_vc_put_be16(out + 6u, (uint16_t)sps_len);
	pro7_vc_memcpy(out + 8u, sps, sps_len);
	out[8u + sps_len] = 1u;                       /* numOfPPS=1 */
	pro7_vc_put_be16(out + 9u + sps_len, (uint16_t)pps_len);
	pro7_vc_memcpy(out + 11u + sps_len, pps, pps_len);
	return PRO7_VC_OK;
}

/* ============================================================================
 * 6. Spec-Compliant H.264 Baseline I-PCM Encoder & Synthetic Test-Bar Generator
 *    (ISO/IEC 14496-10 Constrained Baseline Profile, Zero Heap)
 * ============================================================================ */

struct pro7_h264_bw {
	uint8_t *buf;
	size_t   cap;
	size_t   len;
	uint8_t  cur_byte;
	uint8_t  bit_cnt;   /* bits accumulated in cur_byte (0..7) */
	uint8_t  zero_run;  /* consecutive 0x00 bytes emitted in current NAL RBSP */
	bool     epb_active;
	bool     overflow;
};

static inline void
pro7_bw_init(struct pro7_h264_bw *bw, uint8_t *buf, size_t cap)
{
	bw->buf = buf;
	bw->cap = cap;
	bw->len = 0u;
	bw->cur_byte = 0u;
	bw->bit_cnt = 0u;
	bw->zero_run = 0u;
	bw->epb_active = false;
	bw->overflow = false;
}

static inline void
pro7_bw_put_raw_byte(struct pro7_h264_bw *bw, uint8_t b)
{
	if (bw->overflow || bw->len >= bw->cap) {
		bw->overflow = true;
		return;
	}
	bw->buf[bw->len++] = b;
}

static inline void
pro7_bw_put_rbsp_byte(struct pro7_h264_bw *bw, uint8_t b)
{
	if (bw->overflow) {
		return;
	}
	if (bw->epb_active && bw->zero_run >= 2u && b <= 0x03u) {
		pro7_bw_put_raw_byte(bw, 0x03u);
		bw->zero_run = 0u;
	}
	pro7_bw_put_raw_byte(bw, b);
	if (bw->epb_active) {
		if (b == 0x00u) {
			if (bw->zero_run < 2u) {
				bw->zero_run++;
			}
		} else {
			bw->zero_run = 0u;
		}
	}
}

static inline void
pro7_bw_begin_nal(struct pro7_h264_bw *bw, uint8_t nal_hdr)
{
	bw->epb_active = false;
	bw->zero_run = 0u;
	bw->cur_byte = 0u;
	bw->bit_cnt = 0u;
	pro7_bw_put_raw_byte(bw, 0x00u);
	pro7_bw_put_raw_byte(bw, 0x00u);
	pro7_bw_put_raw_byte(bw, 0x00u);
	pro7_bw_put_raw_byte(bw, 0x01u);
	pro7_bw_put_raw_byte(bw, nal_hdr);
	bw->epb_active = true;
	bw->zero_run = 0u;
}

static inline void
pro7_bw_put_bit(struct pro7_h264_bw *bw, uint32_t bit)
{
	bw->cur_byte = (uint8_t)((bw->cur_byte << 1) | (uint8_t)(bit & 1u));
	bw->bit_cnt++;
	if (bw->bit_cnt == 8u) {
		pro7_bw_put_rbsp_byte(bw, bw->cur_byte);
		bw->cur_byte = 0u;
		bw->bit_cnt = 0u;
	}
}

static inline void
pro7_bw_put_bits(struct pro7_h264_bw *bw, uint32_t val, uint32_t nbits)
{
	for (uint32_t i = nbits; i > 0u; i--) {
		pro7_bw_put_bit(bw, (val >> (i - 1u)) & 1u);
	}
}

static inline void
pro7_bw_put_ue(struct pro7_h264_bw *bw, uint32_t val)
{
	uint32_t code = val + 1u;
	uint32_t nbits = 0u;
	uint32_t tmp = code;
	while (tmp != 0u) {
		nbits++;
		tmp >>= 1;
	}
	for (uint32_t i = 1u; i < nbits; i++) {
		pro7_bw_put_bit(bw, 0u);
	}
	pro7_bw_put_bits(bw, code, nbits);
}

static inline void
pro7_bw_put_se(struct pro7_h264_bw *bw, int32_t val)
{
	uint32_t code = (val <= 0) ? (uint32_t)(-2 * val) : (uint32_t)(2 * val - 1);
	pro7_bw_put_ue(bw, code);
}

static inline void
pro7_bw_align_zero(struct pro7_h264_bw *bw)
{
	while (bw->bit_cnt != 0u) {
		pro7_bw_put_bit(bw, 0u);
	}
}

static inline void
pro7_bw_rbsp_trailing(struct pro7_h264_bw *bw)
{
	pro7_bw_put_bit(bw, 1u);
	pro7_bw_align_zero(bw);
}

/* Compute safe worst-case buffer size (bytes) for an Annex-B SPS+PPS+IDR I-PCM frame */
static inline size_t
pro7_h264_ipcm_max_frame_bytes(uint32_t width, uint32_t height)
{
	uint32_t mb_w = (width + 15u) / 16u;
	uint32_t mb_h = (height + 15u) / 16u;
	/* 256B SPS/PPS/slice hdr + per MB: 2B mb_type/align + 384B raw * 1.5 worst-case EPB */
	return 256u + (size_t)mb_w * (size_t)mb_h * 584u;
}

/* Emit Annex-B H.264 Constrained Baseline SPS (0x67) + PPS (0x68) */
static inline int
pro7_h264_write_sps_pps_annexb(uint32_t width, uint32_t height, uint32_t fps,
    uint8_t *out, size_t out_cap, size_t *out_len)
{
	struct pro7_h264_bw bw;
	uint32_t mb_w, mb_h, crop_r, crop_b, level_idc, safe_fps;

	if (out_len != NULL) {
		*out_len = 0u;
	}
	if (out == NULL || width < MEIZU_VCODEC_MIN_WIDTH || height < MEIZU_VCODEC_MIN_HEIGHT ||
	    width > MEIZU_VCODEC_MAX_WIDTH || height > MEIZU_VCODEC_MAX_HEIGHT ||
	    (width & 1u) != 0u || (height & 1u) != 0u) {
		return PRO7_VC_ERR_INVAL;
	}
	safe_fps = (fps >= MEIZU_VCODEC_MIN_FPS && fps <= MEIZU_VCODEC_MAX_FPS) ? fps : 30u;
	mb_w = (width + 15u) / 16u;
	mb_h = (height + 15u) / 16u;
	crop_r = (mb_w * 16u - width) / 2u;
	crop_b = (mb_h * 16u - height) / 2u;
	level_idc = ((mb_w * mb_h) <= 3600u) ? 31u : 40u;

	pro7_bw_init(&bw, out, out_cap);

	/* ---- SPS NAL (0x67) ---- */
	pro7_bw_begin_nal(&bw, 0x67u);
	pro7_bw_put_bits(&bw, MEIZU_H264_PROFILE_BASELINE, 8u); /* profile_idc = 66 */
	pro7_bw_put_bits(&bw, 0xC0u, 8u);                       /* constraint_set0=1, set1=1 */
	pro7_bw_put_bits(&bw, level_idc, 8u);                   /* level_idc = 3.1 or 4.0 */
	pro7_bw_put_ue(&bw, 0u);                                /* seq_parameter_set_id */
	pro7_bw_put_ue(&bw, 0u);                                /* log2_max_frame_num_minus4 */
	pro7_bw_put_ue(&bw, 2u);                                /* pic_order_cnt_type = 2 */
	pro7_bw_put_ue(&bw, 0u);                                /* max_num_ref_frames = 0 */
	pro7_bw_put_bit(&bw, 0u);                               /* gaps_in_frame_num_allowed = 0 */
	pro7_bw_put_ue(&bw, mb_w - 1u);                         /* pic_width_in_mbs_minus1 */
	pro7_bw_put_ue(&bw, mb_h - 1u);                         /* pic_height_in_map_units_minus1 */
	pro7_bw_put_bit(&bw, 1u);                               /* frame_mbs_only_flag = 1 */
	pro7_bw_put_bit(&bw, 1u);                               /* direct_8x8_inference_flag = 1 */
	if (crop_r > 0u || crop_b > 0u) {
		pro7_bw_put_bit(&bw, 1u);                       /* frame_cropping_flag = 1 */
		pro7_bw_put_ue(&bw, 0u);                        /* left */
		pro7_bw_put_ue(&bw, crop_r);                    /* right */
		pro7_bw_put_ue(&bw, 0u);                        /* top */
		pro7_bw_put_ue(&bw, crop_b);                    /* bottom */
	} else {
		pro7_bw_put_bit(&bw, 0u);
	}
	/* Minimal VUI with exact timing_info for fps */
	pro7_bw_put_bit(&bw, 1u);                               /* vui_parameters_present_flag = 1 */
	pro7_bw_put_bit(&bw, 0u);                               /* aspect_ratio_info_present = 0 */
	pro7_bw_put_bit(&bw, 0u);                               /* overscan_info_present = 0 */
	pro7_bw_put_bit(&bw, 0u);                               /* video_signal_type_present = 0 */
	pro7_bw_put_bit(&bw, 0u);                               /* chroma_loc_info_present = 0 */
	pro7_bw_put_bit(&bw, 1u);                               /* timing_info_present_flag = 1 */
	pro7_bw_put_bits(&bw, 1u, 32u);                         /* num_units_in_tick = 1 */
	pro7_bw_put_bits(&bw, safe_fps * 2u, 32u);              /* time_scale = 2 * fps */
	pro7_bw_put_bit(&bw, 1u);                               /* fixed_frame_rate_flag = 1 */
	pro7_bw_put_bit(&bw, 0u);                               /* nal_hrd_parameters_present = 0 */
	pro7_bw_put_bit(&bw, 0u);                               /* vcl_hrd_parameters_present = 0 */
	pro7_bw_put_bit(&bw, 0u);                               /* pic_struct_present_flag = 0 */
	pro7_bw_put_bit(&bw, 0u);                               /* bitstream_restriction_flag = 0 */
	pro7_bw_rbsp_trailing(&bw);

	/* ---- PPS NAL (0x68) ---- */
	pro7_bw_begin_nal(&bw, 0x68u);
	pro7_bw_put_ue(&bw, 0u);                                /* pic_parameter_set_id */
	pro7_bw_put_ue(&bw, 0u);                                /* seq_parameter_set_id */
	pro7_bw_put_bit(&bw, 0u);                               /* entropy_coding_mode_flag (CAVLC) */
	pro7_bw_put_bit(&bw, 0u);                               /* bottom_field_pic_order = 0 */
	pro7_bw_put_ue(&bw, 0u);                                /* num_slice_groups_minus1 = 0 */
	pro7_bw_put_ue(&bw, 0u);                                /* num_ref_idx_l0_default_active_m1 */
	pro7_bw_put_ue(&bw, 0u);                                /* num_ref_idx_l1_default_active_m1 */
	pro7_bw_put_bit(&bw, 0u);                               /* weighted_pred_flag = 0 */
	pro7_bw_put_bits(&bw, 0u, 2u);                          /* weighted_bipred_idc = 0 */
	pro7_bw_put_se(&bw, 0);                                 /* pic_init_qp_minus26 = 0 */
	pro7_bw_put_se(&bw, 0);                                 /* pic_init_qs_minus26 = 0 */
	pro7_bw_put_se(&bw, 0);                                 /* chroma_qp_index_offset = 0 */
	pro7_bw_put_bit(&bw, 1u);                               /* deblocking_filter_ctrl_present */
	pro7_bw_put_bit(&bw, 0u);                               /* constrained_intra_pred_flag */
	pro7_bw_put_bit(&bw, 0u);                               /* redundant_pic_cnt_present_flag */
	pro7_bw_rbsp_trailing(&bw);

	if (bw.overflow) {
		return PRO7_VC_ERR_NOBUF;
	}
	if (out_len != NULL) {
		*out_len = bw.len;
	}
	return PRO7_VC_OK;
}

/*
 * Encode a linear NV12 frame into a 100% spec-compliant H.264 Baseline IDR I-PCM
 * Annex-B access unit (optionally prepending SPS+PPS).
 */
static inline int
pro7_h264_encode_ipcm_nv12(const uint8_t *nv12, uint32_t width, uint32_t height,
    uint32_t fps, uint32_t frame_idx, bool include_sps_pps,
    uint8_t *out, size_t out_cap, size_t *out_len)
{
	struct pro7_h264_bw bw;
	const uint8_t *y_plane;
	const uint8_t *uv_plane;
	uint32_t mb_w, mb_h;
	size_t prefix_len = 0u;

	if (out_len != NULL) {
		*out_len = 0u;
	}
	if (nv12 == NULL || out == NULL ||
	    width < MEIZU_VCODEC_MIN_WIDTH || height < MEIZU_VCODEC_MIN_HEIGHT ||
	    width > MEIZU_VCODEC_MAX_WIDTH || height > MEIZU_VCODEC_MAX_HEIGHT ||
	    (width & 1u) != 0u || (height & 1u) != 0u) {
		return PRO7_VC_ERR_INVAL;
	}

	if (include_sps_pps) {
		int rc = pro7_h264_write_sps_pps_annexb(width, height, fps, out, out_cap, &prefix_len);
		if (rc != PRO7_VC_OK) {
			return rc;
		}
	}

	pro7_bw_init(&bw, out + prefix_len, out_cap - prefix_len);
	y_plane = nv12;
	uv_plane = nv12 + (size_t)width * (size_t)height;
	mb_w = (width + 15u) / 16u;
	mb_h = (height + 15u) / 16u;

	/* ---- IDR Slice NAL (0x65) ---- */
	pro7_bw_begin_nal(&bw, 0x65u);
	pro7_bw_put_ue(&bw, 0u);                                /* first_mb_in_slice = 0 */
	pro7_bw_put_ue(&bw, 7u);                                /* slice_type = 7 (all-I) */
	pro7_bw_put_ue(&bw, 0u);                                /* pic_parameter_set_id = 0 */
	pro7_bw_put_bits(&bw, 0u, 4u);                          /* frame_num = 0 (IDR) */
	pro7_bw_put_ue(&bw, frame_idx & 1u);                    /* idr_pic_id alternating 0/1 */
	pro7_bw_put_bit(&bw, 0u);                               /* no_output_of_prior_pics_flag */
	pro7_bw_put_bit(&bw, 0u);                               /* long_term_reference_flag */
	pro7_bw_put_se(&bw, 0);                                 /* slice_qp_delta = 0 */
	pro7_bw_put_ue(&bw, 1u);                                /* disable_deblocking_filter_idc=1 */

	for (uint32_t mby = 0u; mby < mb_h && !bw.overflow; mby++) {
		for (uint32_t mbx = 0u; mbx < mb_w && !bw.overflow; mbx++) {
			/* mb_type = 25 (I_PCM) + zero-bit alignment */
			pro7_bw_put_ue(&bw, 25u);
			pro7_bw_align_zero(&bw);

			/* 16x16 Luma (Y) */
			for (uint32_t r = 0u; r < 16u; r++) {
				uint32_t sy = mby * 16u + r;
				if (sy >= height) {
					sy = height - 1u;
				}
				const uint8_t *row_y = y_plane + (size_t)sy * (size_t)width;
				for (uint32_t c = 0u; c < 16u; c++) {
					uint32_t sx = mbx * 16u + c;
					if (sx >= width) {
						sx = width - 1u;
					}
					pro7_bw_put_rbsp_byte(&bw, row_y[sx]);
				}
			}

			/* 8x8 Chroma Cb (U) */
			uint32_t uv_h = height / 2u;
			uint32_t uv_w = width / 2u;
			for (uint32_t r = 0u; r < 8u; r++) {
				uint32_t sy = mby * 8u + r;
				if (sy >= uv_h) {
					sy = uv_h - 1u;
				}
				const uint8_t *row_uv = uv_plane + (size_t)sy * (size_t)width;
				for (uint32_t c = 0u; c < 8u; c++) {
					uint32_t sx = mbx * 8u + c;
					if (sx >= uv_w) {
						sx = uv_w - 1u;
					}
					pro7_bw_put_rbsp_byte(&bw, row_uv[sx * 2u]);
				}
			}

			/* 8x8 Chroma Cr (V) */
			for (uint32_t r = 0u; r < 8u; r++) {
				uint32_t sy = mby * 8u + r;
				if (sy >= uv_h) {
					sy = uv_h - 1u;
				}
				const uint8_t *row_uv = uv_plane + (size_t)sy * (size_t)width;
				for (uint32_t c = 0u; c < 8u; c++) {
					uint32_t sx = mbx * 8u + c;
					if (sx >= uv_w) {
						sx = uv_w - 1u;
					}
					pro7_bw_put_rbsp_byte(&bw, row_uv[sx * 2u + 1u]);
				}
			}
		}
	}

	pro7_bw_rbsp_trailing(&bw);
	if (bw.overflow) {
		return PRO7_VC_ERR_NOBUF;
	}
	if (out_len != NULL) {
		*out_len = prefix_len + bw.len;
	}
	return PRO7_VC_OK;
}

/* Generate animated SMPTE-style video-range BT.601 color bars + moving scan bar into NV12 */
static inline bool
pro7_generate_testbars_nv12(uint8_t *nv12, size_t nv12_cap,
    uint32_t width, uint32_t height, uint32_t frame_idx)
{
	/* 7 classic SMPTE video-range YUV bars: White, Yellow, Cyan, Green, Magenta, Red, Blue */
	static const uint8_t bar_y[7] = { 235u, 210u, 170u, 145u, 106u, 81u, 41u };
	static const uint8_t bar_u[7] = { 128u,  16u, 166u,  54u, 202u, 90u, 240u };
	static const uint8_t bar_v[7] = { 128u, 146u,  16u,  34u, 222u, 240u, 110u };

	uint64_t need = 0u;
	if (nv12 == NULL || !pro7_vc_nv12_bytes(width, width, height, &need) ||
	    need > (uint64_t)nv12_cap) {
		return false;
	}

	uint8_t *y_plane = nv12;
	uint8_t *uv_plane = nv12 + (size_t)width * (size_t)height;
	uint32_t sweep_y = (frame_idx * 16u) % height;
	uint32_t sweep_x = (frame_idx * 12u) % width;

	for (uint32_t r = 0u; r < height; r++) {
		uint8_t *yr = y_plane + (size_t)r * (size_t)width;
		bool in_horiz = (r >= sweep_y && r < sweep_y + 12u);
		for (uint32_t c = 0u; c < width; c++) {
			uint32_t bar = ((c + (frame_idx * 4u)) * 7u / width) % 7u;
			uint8_t yv = bar_y[bar];
			if (in_horiz || (c >= sweep_x && c < sweep_x + 12u)) {
				yv = 235u;
			}
			yr[c] = yv;
		}
	}
	uint32_t uv_h = height / 2u;
	uint32_t uv_w = width / 2u;
	for (uint32_t r = 0u; r < uv_h; r++) {
		uint8_t *uvr = uv_plane + (size_t)r * (size_t)width;
		for (uint32_t c = 0u; c < uv_w; c++) {
			uint32_t px_x = c * 2u;
			uint32_t bar = ((px_x + (frame_idx * 4u)) * 7u / width) % 7u;
			uvr[c * 2u + 0u] = bar_u[bar];
			uvr[c * 2u + 1u] = bar_v[bar];
		}
	}
	return true;
}

/* Bounds-checked BGRA8888 -> linear NV12 (video-range BT.601) converter */
static inline bool
pro7_bgra_to_nv12(const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t bgra_stride,
    uint8_t *nv12, size_t nv12_cap)
{
	uint64_t need = 0u;
	if (bgra == NULL || nv12 == NULL || (uint64_t)width * 4ull > (uint64_t)bgra_stride ||
	    !pro7_vc_nv12_bytes(width, width, height, &need) || need > (uint64_t)nv12_cap) {
		return false;
	}
	uint8_t *y_dst = nv12;
	uint8_t *uv_dst = nv12 + (size_t)width * (size_t)height;

	for (uint32_t r = 0u; r < height; r += 2u) {
		const uint8_t *s0 = bgra + (size_t)r * (size_t)bgra_stride;
		const uint8_t *s1 = bgra + (size_t)(r + 1u) * (size_t)bgra_stride;
		uint8_t *y0 = y_dst + (size_t)r * (size_t)width;
		uint8_t *y1 = y_dst + (size_t)(r + 1u) * (size_t)width;
		uint8_t *uv = uv_dst + (size_t)(r / 2u) * (size_t)width;
		for (uint32_t c = 0u; c < width; c += 2u) {
			const uint8_t *p00 = s0 + (size_t)c * 4u;
			const uint8_t *p01 = p00 + 4u;
			const uint8_t *p10 = s1 + (size_t)c * 4u;
			const uint8_t *p11 = p10 + 4u;
			int32_t yv;

			yv = ((66 * p00[2] + 129 * p00[1] + 25 * p00[0] + 128) >> 8) + 16;
			y0[c + 0u] = (uint8_t)(yv < 16 ? 16 : (yv > 235 ? 235 : yv));
			yv = ((66 * p01[2] + 129 * p01[1] + 25 * p01[0] + 128) >> 8) + 16;
			y0[c + 1u] = (uint8_t)(yv < 16 ? 16 : (yv > 235 ? 235 : yv));
			yv = ((66 * p10[2] + 129 * p10[1] + 25 * p10[0] + 128) >> 8) + 16;
			y1[c + 0u] = (uint8_t)(yv < 16 ? 16 : (yv > 235 ? 235 : yv));
			yv = ((66 * p11[2] + 129 * p11[1] + 25 * p11[0] + 128) >> 8) + 16;
			y1[c + 1u] = (uint8_t)(yv < 16 ? 16 : (yv > 235 ? 235 : yv));

			int32_t r_avg = (p00[2] + p01[2] + p10[2] + p11[2] + 2) >> 2;
			int32_t g_avg = (p00[1] + p01[1] + p10[1] + p11[1] + 2) >> 2;
			int32_t b_avg = (p00[0] + p01[0] + p10[0] + p11[0] + 2) >> 2;
			int32_t u = ((-38 * r_avg - 74 * g_avg + 112 * b_avg + 128) >> 8) + 128;
			int32_t v = ((112 * r_avg - 94 * g_avg - 18 * b_avg + 128) >> 8) + 128;
			uv[c + 0u] = (uint8_t)(u < 16 ? 16 : (u > 240 ? 240 : u));
			uv[c + 1u] = (uint8_t)(v < 16 ? 16 : (v > 240 ? 240 : v));
		}
	}
	return true;
}

/* ============================================================================
 * 7. Freestanding Zero-Heap ISO BMFF (.mp4) Streaming Muxer & Box Validator
 *    Produces real playable H.264 ('avc1' + 'avcC') .mp4 files:
 *      [ftyp] + [free]+[mdat] (or 16B largesize mdat) + [moov]
 *      moov -> mvhd + trak -> (tkhd + mdia -> (mdhd + hdlr + minf ->
 *              (vmhd + dinf->dref->url + stbl->(stsd->avc1->(avcC+pasp+colr),
 *               stts, stss, stsc, stsz, stco/co64))))
 * ============================================================================ */

#define PRO7_MP4_TIMESCALE          90000u
#define PRO7_MP4_FTYP_SIZE          32u
#define PRO7_MP4_MDAT_RESERVE       16u
#define PRO7_MP4_MAX_AVCC_BYTES     256u

typedef int (*pro7_mp4_write_cb)(void *ctx, uint64_t offset, const uint8_t *data, size_t len);

struct pro7_mp4_sample {
	uint64_t offset;
	uint32_t size;
	uint32_t duration; /* in 90 kHz timescale ticks */
	uint8_t  is_sync;
	uint8_t  pad[7];
};

struct pro7_mp4_mux {
	pro7_mp4_write_cb        write_cb;
	void                    *io_ctx;
	uint32_t                 width;
	uint32_t                 height;
	uint32_t                 timescale;
	uint32_t                 default_frame_dur;
	uint64_t                 creation_time;
	bool                     full_range;
	bool                     started;
	bool                     finished;

	uint64_t                 mdat_header_offset;
	uint64_t                 mdat_payload_offset;
	uint64_t                 mdat_payload_bytes;
	uint64_t                 file_offset;

	uint8_t                  avcc[PRO7_MP4_MAX_AVCC_BYTES];
	size_t                   avcc_len;

	struct pro7_mp4_sample  *samples;    /* caller-owned table (ZERO heap!) */
	size_t                   sample_cap;
	size_t                   sample_count;
};

struct pro7_mp4_sbuf {
	uint8_t *data;
	size_t   cap;
	size_t   len;
	bool     overflow;
};

static inline void
pro7_sbuf_init(struct pro7_mp4_sbuf *b, uint8_t *buf, size_t cap)
{
	b->data = buf;
	b->cap = cap;
	b->len = 0u;
	b->overflow = false;
}

static inline void
pro7_sbuf_bytes(struct pro7_mp4_sbuf *b, const void *src, size_t n)
{
	if (b->overflow || n > b->cap - b->len) {
		b->overflow = true;
		return;
	}
	pro7_vc_memcpy(b->data + b->len, src, n);
	b->len += n;
}

static inline void
pro7_sbuf_zeros(struct pro7_mp4_sbuf *b, size_t n)
{
	if (b->overflow || n > b->cap - b->len) {
		b->overflow = true;
		return;
	}
	pro7_vc_memset(b->data + b->len, 0u, n);
	b->len += n;
}

static inline void
pro7_sbuf_u16(struct pro7_mp4_sbuf *b, uint16_t v)
{
	uint8_t t[2];
	pro7_vc_put_be16(t, v);
	pro7_sbuf_bytes(b, t, 2u);
}

static inline void
pro7_sbuf_u32(struct pro7_mp4_sbuf *b, uint32_t v)
{
	uint8_t t[4];
	pro7_vc_put_be32(t, v);
	pro7_sbuf_bytes(b, t, 4u);
}

static inline void
pro7_sbuf_u64(struct pro7_mp4_sbuf *b, uint64_t v)
{
	uint8_t t[8];
	pro7_vc_put_be64(t, v);
	pro7_sbuf_bytes(b, t, 8u);
}

static inline size_t
pro7_box_begin(struct pro7_mp4_sbuf *b, uint32_t fourcc)
{
	size_t start = b->len;
	pro7_sbuf_u32(b, 0u);
	pro7_sbuf_u32(b, fourcc);
	return start;
}

static inline size_t
pro7_fullbox_begin(struct pro7_mp4_sbuf *b, uint32_t fourcc, uint8_t ver, uint32_t flags)
{
	size_t start = pro7_box_begin(b, fourcc);
	pro7_sbuf_u32(b, ((uint32_t)ver << 24) | (flags & 0x00FFFFFFu));
	return start;
}

static inline void
pro7_box_end(struct pro7_mp4_sbuf *b, size_t start)
{
	if (b->overflow || b->len < start) {
		b->overflow = true;
		return;
	}
	size_t sz = b->len - start;
	if (sz > 0xFFFFFFFFu) {
		b->overflow = true;
		return;
	}
	pro7_vc_put_be32(b->data + start, (uint32_t)sz);
}

static inline void
pro7_mp4_format_ftyp(uint8_t out[PRO7_MP4_FTYP_SIZE])
{
	pro7_vc_put_be32(out + 0u, 32u);
	pro7_vc_put_be32(out + 4u, PRO7_FOURCC('f', 't', 'y', 'p'));
	pro7_vc_put_be32(out + 8u, PRO7_FOURCC('m', 'p', '4', '2'));
	pro7_vc_put_be32(out + 12u, 0u);
	pro7_vc_put_be32(out + 16u, PRO7_FOURCC('m', 'p', '4', '2'));
	pro7_vc_put_be32(out + 20u, PRO7_FOURCC('i', 's', 'o', 'm'));
	pro7_vc_put_be32(out + 24u, PRO7_FOURCC('m', 'p', '4', '1'));
	pro7_vc_put_be32(out + 28u, PRO7_FOURCC('a', 'v', 'c', '1'));
}

static inline int
pro7_mp4_format_mdat_hdr(uint64_t payload_bytes, uint8_t out[PRO7_MP4_MDAT_RESERVE])
{
	if (payload_bytes > UINT64_MAX - 16ull) {
		return PRO7_VC_ERR_OVERFLOW;
	}
	if (payload_bytes <= 0xFFFFFFFFull - 8ull) {
		pro7_vc_put_be32(out + 0u, 8u);
		pro7_vc_put_be32(out + 4u, PRO7_FOURCC('f', 'r', 'e', 'e'));
		pro7_vc_put_be32(out + 8u, (uint32_t)(8ull + payload_bytes));
		pro7_vc_put_be32(out + 12u, PRO7_FOURCC('m', 'd', 'a', 't'));
	} else {
		pro7_vc_put_be32(out + 0u, 1u);
		pro7_vc_put_be32(out + 4u, PRO7_FOURCC('m', 'd', 'a', 't'));
		pro7_vc_put_be64(out + 8u, 16ull + payload_bytes);
	}
	return PRO7_VC_OK;
}

static inline int
pro7_mp4_mux_begin(struct pro7_mp4_mux *mux, pro7_mp4_write_cb write_cb, void *io_ctx,
    struct pro7_mp4_sample *samples, size_t sample_cap,
    uint32_t width, uint32_t height, uint32_t fps, bool full_range, uint64_t creation_time)
{
	uint8_t ftyp[PRO7_MP4_FTYP_SIZE];
	uint8_t mdat_ph[PRO7_MP4_MDAT_RESERVE];
	uint32_t safe_fps;

	if (mux == NULL || write_cb == NULL || samples == NULL || sample_cap == 0u ||
	    width == 0u || height == 0u || width > 0xFFFFu || height > 0xFFFFu) {
		return PRO7_VC_ERR_INVAL;
	}
	pro7_vc_memset(mux, 0, sizeof(*mux));
	safe_fps = (fps >= 1u && fps <= 60u) ? fps : 30u;
	mux->write_cb = write_cb;
	mux->io_ctx = io_ctx;
	mux->width = width;
	mux->height = height;
	mux->timescale = PRO7_MP4_TIMESCALE;
	mux->default_frame_dur = PRO7_MP4_TIMESCALE / safe_fps;
	mux->creation_time = creation_time;
	mux->full_range = full_range;
	mux->samples = samples;
	mux->sample_cap = sample_cap;

	pro7_mp4_format_ftyp(ftyp);
	if (mux->write_cb(mux->io_ctx, 0u, ftyp, sizeof(ftyp)) != 0) {
		return PRO7_VC_ERR_IO;
	}
	mux->mdat_header_offset = sizeof(ftyp);
	pro7_vc_put_be32(mdat_ph + 0u, 1u);
	pro7_vc_put_be32(mdat_ph + 4u, PRO7_FOURCC('m', 'd', 'a', 't'));
	pro7_vc_put_be64(mdat_ph + 8u, PRO7_MP4_MDAT_RESERVE);
	if (mux->write_cb(mux->io_ctx, mux->mdat_header_offset, mdat_ph, sizeof(mdat_ph)) != 0) {
		return PRO7_VC_ERR_IO;
	}
	mux->mdat_payload_offset = mux->mdat_header_offset + PRO7_MP4_MDAT_RESERVE;
	mux->file_offset = mux->mdat_payload_offset;
	mux->started = true;
	return PRO7_VC_OK;
}

static inline int
pro7_mp4_mux_set_avcc(struct pro7_mp4_mux *mux, const uint8_t *avcc, size_t avcc_len)
{
	if (mux == NULL || avcc == NULL || avcc_len < 11u || avcc_len > PRO7_MP4_MAX_AVCC_BYTES) {
		return PRO7_VC_ERR_INVAL;
	}
	pro7_vc_memcpy(mux->avcc, avcc, avcc_len);
	mux->avcc_len = avcc_len;
	return PRO7_VC_OK;
}

static inline int
pro7_mp4_mux_write_sample(struct pro7_mp4_mux *mux, const uint8_t *avcc_sample, size_t size,
    uint32_t duration_ticks, bool is_sync)
{
	if (mux == NULL || !mux->started || mux->finished) {
		return PRO7_VC_ERR_STATE;
	}
	if (avcc_sample == NULL || size == 0u || size > 0xFFFFFFFFu) {
		return PRO7_VC_ERR_INVAL;
	}
	if (mux->sample_count >= mux->sample_cap) {
		return PRO7_VC_ERR_NOBUF;
	}
	if (mux->mdat_payload_bytes > UINT64_MAX - (uint64_t)size ||
	    mux->file_offset > UINT64_MAX - (uint64_t)size) {
		return PRO7_VC_ERR_OVERFLOW;
	}
	if (mux->write_cb(mux->io_ctx, mux->file_offset, avcc_sample, size) != 0) {
		return PRO7_VC_ERR_IO;
	}
	struct pro7_mp4_sample *s = &mux->samples[mux->sample_count++];
	s->offset = mux->file_offset;
	s->size = (uint32_t)size;
	s->duration = (duration_ticks > 0u) ? duration_ticks : mux->default_frame_dur;
	s->is_sync = is_sync ? 1u : 0u;
	mux->mdat_payload_bytes += (uint64_t)size;
	mux->file_offset += (uint64_t)size;
	return PRO7_VC_OK;
}

/* Estimate required moov scratch buffer size for N samples (caller-allocated, zero heap) */
static inline size_t
pro7_mp4_moov_max_bytes(size_t sample_count, size_t avcc_len)
{
	/* Fixed box headers (~1024B) + avcC + stts(8B/entry) + stss(4B) + stsz(4B) + co64(8B) */
	return 1536u + avcc_len + sample_count * 24u;
}

static inline int
pro7_mp4_build_moov(const struct pro7_mp4_mux *mux, uint8_t *moov_buf, size_t moov_cap,
    size_t *out_len)
{
	struct pro7_mp4_sbuf b;
	uint64_t total_dur = 0u;
	bool need_co64 = false;
	bool use_v1 = false;
	uint32_t sync_count = 0u;
	size_t n;

	if (out_len != NULL) {
		*out_len = 0u;
	}
	if (mux == NULL || moov_buf == NULL || mux->sample_count == 0u || mux->avcc_len == 0u) {
		return PRO7_VC_ERR_INVAL;
	}
	n = mux->sample_count;
	for (size_t i = 0u; i < n; i++) {
		uint32_t d = mux->samples[i].duration ? mux->samples[i].duration : mux->default_frame_dur;
		if (total_dur > UINT64_MAX - (uint64_t)d) {
			return PRO7_VC_ERR_OVERFLOW;
		}
		total_dur += (uint64_t)d;
		if (mux->samples[i].offset > 0xFFFFFFFFull) {
			need_co64 = true;
		}
		if (mux->samples[i].is_sync != 0u) {
			sync_count++;
		}
	}
	if (total_dur > 0xFFFFFFFFull || mux->creation_time > 0xFFFFFFFFull) {
		use_v1 = true;
	}

	pro7_sbuf_init(&b, moov_buf, moov_cap);
	size_t moov_pos = pro7_box_begin(&b, PRO7_FOURCC('m', 'o', 'o', 'v'));

	/* [mvhd] */
	{
		size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('m', 'v', 'h', 'd'), use_v1 ? 1u : 0u, 0u);
		if (use_v1) {
			pro7_sbuf_u64(&b, mux->creation_time);
			pro7_sbuf_u64(&b, mux->creation_time);
			pro7_sbuf_u32(&b, mux->timescale);
			pro7_sbuf_u64(&b, total_dur);
		} else {
			pro7_sbuf_u32(&b, (uint32_t)mux->creation_time);
			pro7_sbuf_u32(&b, (uint32_t)mux->creation_time);
			pro7_sbuf_u32(&b, mux->timescale);
			pro7_sbuf_u32(&b, (uint32_t)total_dur);
		}
		pro7_sbuf_u32(&b, 0x00010000u); /* rate 1.0 */
		pro7_sbuf_u16(&b, 0x0100u);     /* volume 1.0 */
		pro7_sbuf_zeros(&b, 10u);
		pro7_sbuf_u32(&b, 0x00010000u); pro7_sbuf_u32(&b, 0u); pro7_sbuf_u32(&b, 0u);
		pro7_sbuf_u32(&b, 0u); pro7_sbuf_u32(&b, 0x00010000u); pro7_sbuf_u32(&b, 0u);
		pro7_sbuf_u32(&b, 0u); pro7_sbuf_u32(&b, 0u); pro7_sbuf_u32(&b, 0x40000000u);
		pro7_sbuf_zeros(&b, 24u);
		pro7_sbuf_u32(&b, 2u);          /* next_track_ID */
		pro7_box_end(&b, p);
	}

	/* [trak] */
	{
		size_t trak_p = pro7_box_begin(&b, PRO7_FOURCC('t', 'r', 'a', 'k'));

		/* [tkhd] flags = 0x03 (enabled | in_movie) */
		{
			size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('t', 'k', 'h', 'd'),
			    use_v1 ? 1u : 0u, 0x000003u);
			if (use_v1) {
				pro7_sbuf_u64(&b, mux->creation_time);
				pro7_sbuf_u64(&b, mux->creation_time);
				pro7_sbuf_u32(&b, 1u);
				pro7_sbuf_u32(&b, 0u);
				pro7_sbuf_u64(&b, total_dur);
			} else {
				pro7_sbuf_u32(&b, (uint32_t)mux->creation_time);
				pro7_sbuf_u32(&b, (uint32_t)mux->creation_time);
				pro7_sbuf_u32(&b, 1u);
				pro7_sbuf_u32(&b, 0u);
				pro7_sbuf_u32(&b, (uint32_t)total_dur);
			}
			pro7_sbuf_zeros(&b, 8u);
			pro7_sbuf_u16(&b, 0u); pro7_sbuf_u16(&b, 0u);
			pro7_sbuf_u16(&b, 0u); pro7_sbuf_u16(&b, 0u);
			pro7_sbuf_u32(&b, 0x00010000u); pro7_sbuf_u32(&b, 0u); pro7_sbuf_u32(&b, 0u);
			pro7_sbuf_u32(&b, 0u); pro7_sbuf_u32(&b, 0x00010000u); pro7_sbuf_u32(&b, 0u);
			pro7_sbuf_u32(&b, 0u); pro7_sbuf_u32(&b, 0u); pro7_sbuf_u32(&b, 0x40000000u);
			pro7_sbuf_u32(&b, mux->width << 16);
			pro7_sbuf_u32(&b, mux->height << 16);
			pro7_box_end(&b, p);
		}

		/* [mdia] */
		{
			size_t mdia_p = pro7_box_begin(&b, PRO7_FOURCC('m', 'd', 'i', 'a'));

			/* [mdhd] */
			{
				size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('m', 'd', 'h', 'd'),
				    use_v1 ? 1u : 0u, 0u);
				if (use_v1) {
					pro7_sbuf_u64(&b, mux->creation_time);
					pro7_sbuf_u64(&b, mux->creation_time);
					pro7_sbuf_u32(&b, mux->timescale);
					pro7_sbuf_u64(&b, total_dur);
				} else {
					pro7_sbuf_u32(&b, (uint32_t)mux->creation_time);
					pro7_sbuf_u32(&b, (uint32_t)mux->creation_time);
					pro7_sbuf_u32(&b, mux->timescale);
					pro7_sbuf_u32(&b, (uint32_t)total_dur);
				}
				pro7_sbuf_u16(&b, 0x55C4u); /* "und" */
				pro7_sbuf_u16(&b, 0u);
				pro7_box_end(&b, p);
			}

			/* [hdlr] */
			{
				static const char hname[] = "VideoHandler";
				size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('h', 'd', 'l', 'r'), 0u, 0u);
				pro7_sbuf_u32(&b, 0u);
				pro7_sbuf_u32(&b, PRO7_FOURCC('v', 'i', 'd', 'e'));
				pro7_sbuf_zeros(&b, 12u);
				pro7_sbuf_bytes(&b, hname, sizeof(hname));
				pro7_box_end(&b, p);
			}

			/* [minf] */
			{
				size_t minf_p = pro7_box_begin(&b, PRO7_FOURCC('m', 'i', 'n', 'f'));

				/* [vmhd] */
				{
					size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('v', 'm', 'h', 'd'), 0u, 1u);
					pro7_sbuf_zeros(&b, 8u);
					pro7_box_end(&b, p);
				}

				/* [dinf] -> [dref] -> [url ] */
				{
					size_t dinf_p = pro7_box_begin(&b, PRO7_FOURCC('d', 'i', 'n', 'f'));
					size_t dref_p = pro7_fullbox_begin(&b, PRO7_FOURCC('d', 'r', 'e', 'f'), 0u, 0u);
					pro7_sbuf_u32(&b, 1u);
					size_t url_p = pro7_fullbox_begin(&b, PRO7_FOURCC('u', 'r', 'l', ' '), 0u, 1u);
					pro7_box_end(&b, url_p);
					pro7_box_end(&b, dref_p);
					pro7_box_end(&b, dinf_p);
				}

				/* [stbl] */
				{
					size_t stbl_p = pro7_box_begin(&b, PRO7_FOURCC('s', 't', 'b', 'l'));

					/* [stsd] -> [avc1] -> [avcC] + [pasp] + [colr] */
					{
						size_t stsd_p = pro7_fullbox_begin(&b, PRO7_FOURCC('s', 't', 's', 'd'), 0u, 0u);
						pro7_sbuf_u32(&b, 1u);

						size_t avc1_p = pro7_box_begin(&b, PRO7_FOURCC('a', 'v', 'c', '1'));
						pro7_sbuf_zeros(&b, 6u);
						pro7_sbuf_u16(&b, 1u);            /* data_reference_index */
						pro7_sbuf_zeros(&b, 16u);
						pro7_sbuf_u16(&b, (uint16_t)mux->width);
						pro7_sbuf_u16(&b, (uint16_t)mux->height);
						pro7_sbuf_u32(&b, 0x00480000u);   /* 72 dpi */
						pro7_sbuf_u32(&b, 0x00480000u);   /* 72 dpi */
						pro7_sbuf_u32(&b, 0u);
						pro7_sbuf_u16(&b, 1u);            /* frame_count */
						pro7_sbuf_zeros(&b, 32u);         /* compressorname */
						pro7_sbuf_u16(&b, 0x0018u);       /* depth = 24 */
						pro7_sbuf_u16(&b, 0xFFFFu);

						/* [avcC] */
						{
							size_t cp = pro7_box_begin(&b, PRO7_FOURCC('a', 'v', 'c', 'C'));
							pro7_sbuf_bytes(&b, mux->avcc, mux->avcc_len);
							pro7_box_end(&b, cp);
						}
						/* [pasp] 1:1 */
						{
							size_t pp = pro7_box_begin(&b, PRO7_FOURCC('p', 'a', 's', 'p'));
							pro7_sbuf_u32(&b, 1u);
							pro7_sbuf_u32(&b, 1u);
							pro7_box_end(&b, pp);
						}
						/* [colr] nclx BT.601 (6, 1, 6) */
						{
							size_t clp = pro7_box_begin(&b, PRO7_FOURCC('c', 'o', 'l', 'r'));
							pro7_sbuf_u32(&b, PRO7_FOURCC('n', 'c', 'l', 'x'));
							pro7_sbuf_u16(&b, 1u);
							pro7_sbuf_u16(&b, 1u);
							pro7_sbuf_u16(&b, 1u);
							uint8_t fr = mux->full_range ? 0x80u : 0x00u;
							pro7_sbuf_bytes(&b, &fr, 1u);
							pro7_box_end(&b, clp);
						}
						pro7_box_end(&b, avc1_p);
						pro7_box_end(&b, stsd_p);
					}

					/* [stts] RLE decoding time-to-sample */
					{
						size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('s', 't', 't', 's'), 0u, 0u);
						size_t cnt_off = b.len;
						uint32_t runs = 0u;
						pro7_sbuf_u32(&b, 0u);
						size_t i = 0u;
						while (i < n) {
							uint32_t d = mux->samples[i].duration ?
							    mux->samples[i].duration : mux->default_frame_dur;
							uint32_t c = 1u;
							while (i + c < n) {
								uint32_t dn = mux->samples[i + c].duration ?
								    mux->samples[i + c].duration : mux->default_frame_dur;
								if (dn != d) {
									break;
								}
								c++;
							}
							pro7_sbuf_u32(&b, c);
							pro7_sbuf_u32(&b, d);
							runs++;
							i += c;
						}
						if (!b.overflow) {
							pro7_vc_put_be32(b.data + cnt_off, runs);
						}
						pro7_box_end(&b, p);
					}

					/* [stss] 1-indexed sync sample numbers */
					if (sync_count > 0u) {
						size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('s', 't', 's', 's'), 0u, 0u);
						pro7_sbuf_u32(&b, sync_count);
						for (size_t i = 0u; i < n; i++) {
							if (mux->samples[i].is_sync != 0u) {
								pro7_sbuf_u32(&b, (uint32_t)(i + 1u));
							}
						}
						pro7_box_end(&b, p);
					}

					/* [stsc] 1 sample per chunk */
					{
						size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('s', 't', 's', 'c'), 0u, 0u);
						pro7_sbuf_u32(&b, 1u);
						pro7_sbuf_u32(&b, 1u); /* first_chunk */
						pro7_sbuf_u32(&b, 1u); /* samples_per_chunk */
						pro7_sbuf_u32(&b, 1u); /* sample_description_index */
						pro7_box_end(&b, p);
					}

					/* [stsz] per-sample byte sizes */
					{
						size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('s', 't', 's', 'z'), 0u, 0u);
						pro7_sbuf_u32(&b, 0u); /* sample_size=0 -> table */
						pro7_sbuf_u32(&b, (uint32_t)n);
						for (size_t i = 0u; i < n; i++) {
							pro7_sbuf_u32(&b, mux->samples[i].size);
						}
						pro7_box_end(&b, p);
					}

					/* [stco] or [co64] chunk offsets */
					if (need_co64) {
						size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('c', 'o', '6', '4'), 0u, 0u);
						pro7_sbuf_u32(&b, (uint32_t)n);
						for (size_t i = 0u; i < n; i++) {
							pro7_sbuf_u64(&b, mux->samples[i].offset);
						}
						pro7_box_end(&b, p);
					} else {
						size_t p = pro7_fullbox_begin(&b, PRO7_FOURCC('s', 't', 'c', 'o'), 0u, 0u);
						pro7_sbuf_u32(&b, (uint32_t)n);
						for (size_t i = 0u; i < n; i++) {
							pro7_sbuf_u32(&b, (uint32_t)mux->samples[i].offset);
						}
						pro7_box_end(&b, p);
					}

					pro7_box_end(&b, stbl_p);
				}
				pro7_box_end(&b, minf_p);
			}
			pro7_box_end(&b, mdia_p);
		}
		pro7_box_end(&b, trak_p);
	}

	pro7_box_end(&b, moov_pos);
	if (b.overflow) {
		return PRO7_VC_ERR_NOBUF;
	}
	if (out_len != NULL) {
		*out_len = b.len;
	}
	return PRO7_VC_OK;
}

static inline int
pro7_mp4_mux_finish(struct pro7_mp4_mux *mux, uint8_t *moov_scratch, size_t moov_cap)
{
	uint8_t mdat_hdr[PRO7_MP4_MDAT_RESERVE];
	size_t moov_len = 0u;
	int rc;

	if (mux == NULL || !mux->started || mux->finished) {
		return PRO7_VC_ERR_STATE;
	}
	rc = pro7_mp4_format_mdat_hdr(mux->mdat_payload_bytes, mdat_hdr);
	if (rc != PRO7_VC_OK) {
		return rc;
	}
	rc = pro7_mp4_build_moov(mux, moov_scratch, moov_cap, &moov_len);
	if (rc != PRO7_VC_OK) {
		return rc;
	}
	/* Patch mdat header in-place, then append moov at end of stream */
	if (mux->write_cb(mux->io_ctx, mux->mdat_header_offset, mdat_hdr, sizeof(mdat_hdr)) != 0) {
		return PRO7_VC_ERR_IO;
	}
	if (mux->write_cb(mux->io_ctx, mux->file_offset, moov_scratch, moov_len) != 0) {
		return PRO7_VC_ERR_IO;
	}
	mux->file_offset += (uint64_t)moov_len;
	mux->finished = true;
	return PRO7_VC_OK;
}

/* ---- Freestanding Recursive ISO BMFF Box Integrity Validator ---- */

struct pro7_mp4_inspect {
	bool     has_ftyp;
	bool     has_mdat;
	bool     has_moov;
	bool     has_mvhd;
	bool     has_trak;
	bool     has_tkhd;
	bool     has_mdia;
	bool     has_mdhd;
	bool     has_hdlr;
	bool     has_minf;
	bool     has_vmhd;
	bool     has_dinf;
	bool     has_stbl;
	bool     has_stsd;
	bool     has_avc1;
	bool     has_avcc;
	bool     has_stts;
	bool     has_stss;
	bool     has_stsc;
	bool     has_stsz;
	bool     has_stco;
	bool     has_co64;
	uint32_t width;
	uint32_t height;
	uint32_t timescale;
	uint32_t sample_count;
	uint32_t sync_count;
	uint64_t mdat_data_start;
	uint64_t mdat_data_end;
	uint8_t  avcc_profile;
	uint8_t  avcc_level;
};

static inline bool
pro7_mp4_read_box_hdr(const uint8_t *buf, size_t end, size_t off,
    uint32_t *fourcc, uint64_t *box_size, size_t *hdr_len)
{
	if (off > end || end - off < 8u) {
		return false;
	}
	uint32_t sz32 = pro7_vc_get_be32(buf + off);
	*fourcc = pro7_vc_get_be32(buf + off + 4u);
	if (sz32 == 1u) {
		if (end - off < 16u) {
			return false;
		}
		*box_size = pro7_vc_get_be64(buf + off + 8u);
		*hdr_len = 16u;
	} else if (sz32 == 0u) {
		*box_size = (uint64_t)(end - off);
		*hdr_len = 8u;
	} else {
		*box_size = (uint64_t)sz32;
		*hdr_len = 8u;
	}
	if (*box_size < (uint64_t)(*hdr_len) || *box_size > (uint64_t)(end - off)) {
		return false;
	}
	return true;
}

static inline int
pro7_mp4_validate_stbl(const uint8_t *buf, size_t start, size_t end,
    struct pro7_mp4_inspect *info)
{
	size_t p = start;
	size_t stsz_off = 0u, stco_off = 0u, co64_off = 0u;
	size_t stsz_end = 0u, stco_end = 0u, co64_end = 0u;

	while (p < end) {
		uint32_t cc = 0u;
		uint64_t sz = 0u;
		size_t hl = 0u;
		if (!pro7_mp4_read_box_hdr(buf, end, p, &cc, &sz, &hl)) {
			return PRO7_VC_ERR_BAD_BOX;
		}
		size_t pay = p + hl;
		size_t bend = p + (size_t)sz;

		if (cc == PRO7_FOURCC('s', 't', 's', 'd')) {
			info->has_stsd = true;
			if (bend - pay < 8u) {
				return PRO7_VC_ERR_BAD_BOX;
			}
			uint32_t ec = pro7_vc_get_be32(buf + pay + 4u);
			if (ec < 1u) {
				return PRO7_VC_ERR_BAD_BOX;
			}
			size_t ep = pay + 8u;
			uint32_t ecc = 0u;
			uint64_t esz = 0u;
			size_t ehl = 0u;
			if (!pro7_mp4_read_box_hdr(buf, bend, ep, &ecc, &esz, &ehl)) {
				return PRO7_VC_ERR_BAD_BOX;
			}
			if (ecc == PRO7_FOURCC('a', 'v', 'c', '1') && esz >= 86u) {
				info->has_avc1 = true;
				info->width = pro7_vc_get_be16(buf + ep + 32u);
				info->height = pro7_vc_get_be16(buf + ep + 34u);
				size_t cp = ep + 86u;
				size_t eend = ep + (size_t)esz;
				while (cp < eend) {
					uint32_t ccc = 0u;
					uint64_t csz = 0u;
					size_t chl = 0u;
					if (!pro7_mp4_read_box_hdr(buf, eend, cp, &ccc, &csz, &chl)) {
						return PRO7_VC_ERR_BAD_BOX;
					}
					if (ccc == PRO7_FOURCC('a', 'v', 'c', 'C') && csz >= chl + 11u) {
						info->has_avcc = true;
						info->avcc_profile = buf[cp + chl + 1u];
						info->avcc_level = buf[cp + chl + 3u];
					}
					cp += (size_t)csz;
				}
			}
		} else if (cc == PRO7_FOURCC('s', 't', 't', 's')) {
			info->has_stts = true;
		} else if (cc == PRO7_FOURCC('s', 't', 's', 's')) {
			info->has_stss = true;
			if (bend - pay >= 8u) {
				info->sync_count = pro7_vc_get_be32(buf + pay + 4u);
			}
		} else if (cc == PRO7_FOURCC('s', 't', 's', 'c')) {
			info->has_stsc = true;
		} else if (cc == PRO7_FOURCC('s', 't', 's', 'z')) {
			info->has_stsz = true;
			stsz_off = pay;
			stsz_end = bend;
			if (bend - pay < 12u) {
				return PRO7_VC_ERR_BAD_BOX;
			}
			info->sample_count = pro7_vc_get_be32(buf + pay + 8u);
		} else if (cc == PRO7_FOURCC('s', 't', 'c', 'o')) {
			info->has_stco = true;
			stco_off = pay;
			stco_end = bend;
		} else if (cc == PRO7_FOURCC('c', 'o', '6', '4')) {
			info->has_co64 = true;
			co64_off = pay;
			co64_end = bend;
		}
		p = bend;
	}

	/* Verify every sample offset + size lies strictly within mdat payload */
	if (info->has_stsz && info->sample_count > 0u && info->has_mdat) {
		if (stsz_end - stsz_off < 12u + (size_t)info->sample_count * 4u) {
			return PRO7_VC_ERR_BAD_BOX;
		}
		if (info->has_stco) {
			if (stco_end - stco_off < 8u + (size_t)info->sample_count * 4u) {
				return PRO7_VC_ERR_BAD_BOX;
			}
			for (uint32_t i = 0u; i < info->sample_count; i++) {
				uint32_t ssz = pro7_vc_get_be32(buf + stsz_off + 12u + (size_t)i * 4u);
				uint64_t off = (uint64_t)pro7_vc_get_be32(buf + stco_off + 8u + (size_t)i * 4u);
				if (ssz == 0u || off < info->mdat_data_start ||
				    off > info->mdat_data_end || (uint64_t)ssz > info->mdat_data_end - off) {
					return PRO7_VC_ERR_BAD_BOX;
				}
			}
		} else if (info->has_co64) {
			if (co64_end - co64_off < 8u + (size_t)info->sample_count * 8u) {
				return PRO7_VC_ERR_BAD_BOX;
			}
			for (uint32_t i = 0u; i < info->sample_count; i++) {
				uint32_t ssz = pro7_vc_get_be32(buf + stsz_off + 12u + (size_t)i * 4u);
				uint64_t off = pro7_vc_get_be64(buf + co64_off + 8u + (size_t)i * 8u);
				if (ssz == 0u || off < info->mdat_data_start ||
				    off > info->mdat_data_end || (uint64_t)ssz > info->mdat_data_end - off) {
					return PRO7_VC_ERR_BAD_BOX;
				}
			}
		}
	}
	return PRO7_VC_OK;
}

static inline int
pro7_mp4_validate_container(const uint8_t *buf, size_t start, size_t end,
    int depth, struct pro7_mp4_inspect *info)
{
	size_t p = start;
	if (depth > 8) {
		return PRO7_VC_ERR_BAD_BOX;
	}
	while (p < end) {
		uint32_t cc = 0u;
		uint64_t sz = 0u;
		size_t hl = 0u;
		if (!pro7_mp4_read_box_hdr(buf, end, p, &cc, &sz, &hl)) {
			return PRO7_VC_ERR_BAD_BOX;
		}
		size_t pay = p + hl;
		size_t bend = p + (size_t)sz;
		int rc = PRO7_VC_OK;

		if (cc == PRO7_FOURCC('f', 't', 'y', 'p')) {
			info->has_ftyp = true;
		} else if (cc == PRO7_FOURCC('m', 'd', 'a', 't')) {
			info->has_mdat = true;
			info->mdat_data_start = (uint64_t)pay;
			info->mdat_data_end = (uint64_t)bend;
		} else if (cc == PRO7_FOURCC('m', 'o', 'o', 'v')) {
			info->has_moov = true;
			rc = pro7_mp4_validate_container(buf, pay, bend, depth + 1, info);
		} else if (cc == PRO7_FOURCC('m', 'v', 'h', 'd')) {
			info->has_mvhd = true;
			if (bend - pay >= 16u) {
				uint8_t ver = buf[pay];
				size_t ts_off = (ver == 1u) ? (pay + 20u) : (pay + 12u);
				if (ts_off + 4u <= bend) {
					info->timescale = pro7_vc_get_be32(buf + ts_off);
				}
			}
		} else if (cc == PRO7_FOURCC('t', 'r', 'a', 'k')) {
			info->has_trak = true;
			rc = pro7_mp4_validate_container(buf, pay, bend, depth + 1, info);
		} else if (cc == PRO7_FOURCC('t', 'k', 'h', 'd')) {
			info->has_tkhd = true;
		} else if (cc == PRO7_FOURCC('m', 'd', 'i', 'a')) {
			info->has_mdia = true;
			rc = pro7_mp4_validate_container(buf, pay, bend, depth + 1, info);
		} else if (cc == PRO7_FOURCC('m', 'd', 'h', 'd')) {
			info->has_mdhd = true;
		} else if (cc == PRO7_FOURCC('h', 'd', 'l', 'r')) {
			info->has_hdlr = true;
		} else if (cc == PRO7_FOURCC('m', 'i', 'n', 'f')) {
			info->has_minf = true;
			rc = pro7_mp4_validate_container(buf, pay, bend, depth + 1, info);
		} else if (cc == PRO7_FOURCC('v', 'm', 'h', 'd')) {
			info->has_vmhd = true;
		} else if (cc == PRO7_FOURCC('d', 'i', 'n', 'f')) {
			info->has_dinf = true;
		} else if (cc == PRO7_FOURCC('s', 't', 'b', 'l')) {
			info->has_stbl = true;
			rc = pro7_mp4_validate_stbl(buf, pay, bend, info);
		}
		if (rc != PRO7_VC_OK) {
			return rc;
		}
		p = bend;
	}
	return PRO7_VC_OK;
}

static inline int
pro7_mp4_validate_buffer(const uint8_t *buf, size_t len, struct pro7_mp4_inspect *info)
{
	int rc;
	if (buf == NULL || info == NULL || len < PRO7_MP4_FTYP_SIZE) {
		return PRO7_VC_ERR_BAD_BOX;
	}
	pro7_vc_memset(info, 0, sizeof(*info));
	rc = pro7_mp4_validate_container(buf, 0u, len, 0, info);
	if (rc != PRO7_VC_OK) {
		return rc;
	}
	if (!info->has_ftyp || !info->has_mdat || !info->has_moov ||
	    !info->has_mvhd || !info->has_trak || !info->has_tkhd ||
	    !info->has_mdia || !info->has_mdhd || !info->has_hdlr ||
	    !info->has_minf || !info->has_vmhd || !info->has_dinf ||
	    !info->has_stbl || !info->has_stsd || !info->has_avc1 ||
	    !info->has_avcc || !info->has_stts || !info->has_stsc ||
	    !info->has_stsz || (!info->has_stco && !info->has_co64)) {
		return PRO7_VC_ERR_BAD_BOX;
	}
	return PRO7_VC_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* PRO7_VCODEC_VT_LOGIC_H */

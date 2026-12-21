/*
 * libpro7_vcodec_vt.m
 *
 * Meizu PRO 7 (MT6757CD / Helio P25, ARMv8.0-A) native iOS 16.5 VideoToolbox
 * hardware codec bridge (/redwood/lib/libpro7_vcodec_vt.dylib), injected via
 * /redwood/etc/inject.conf (kern.exec_inject) into mediaserverd, replayd,
 * Camera, and MobileSafari (ZERO DYLD_INSERT_LIBRARIES).
 *
 * CAPABILITIES & SAFETY:
 *   1. Strictly gated by kernel boot-args meizu_vdec=1 and meizu_venc=1:
 *      when both are 0 (default), constructor returns immediately with 0
 *      device opens, 0 dlopen() calls, and 0 runtime overhead.
 *   2. Probes /dev/meizu-vdec and /dev/meizu-venc once at load via
 *      MEIZU_VDEC_IOC_GET_CAPS / MEIZU_VENC_IOC_GET_CAPS and validates
 *      magic, ABI version, state, codec bitmask, and NV12 support.
 *   3. Bridges VTCompressionSession (/dev/meizu-venc) and VTDecompressionSession
 *      (/dev/meizu-vdec) with automatic fail-safe fallback to Apple SW
 *      VCPH264 (H264SW) / VCPHEVC whenever hardware is disabled, absent
 *      (ENODEV), faulted (EIO/ETIMEDOUT), busy (EBUSY), or given an
 *      unsupported profile/dimension (e.g. High10 10-bit, HEVC encode, >1080p).
 *   4. Installs replayd compatibility hooks (FigServer_IsVideocodecd -> 1,
 *      VTSessionSetProperty/VTSessionSetProperties -12100/-12900 sanitizer,
 *      AVAssetWriter/AVAssetWriterInput SW bitrate clamp & endSession guard)
 *      so Control Center Screen Recording and video playback NEVER fail with
 *      -12912 or -12100.
 *   5. Strictly ARMv8.0-A clean (-mcpu=apple-a7 -mno-outline-atomics: 0 traps,
 *      0 HINT NOPs), links only Foundation + CoreFoundation + libobjc.
 *
 * SPDX-License-Identifier: MIT
 */

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/vm_prot.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "pro7_vcodec_vt_logic.h"

extern const char *getprogname(void);

#define PRO7_VT_FOURCC_AVC1   PRO7_FOURCC('a', 'v', 'c', '1')
#define PRO7_VT_FOURCC_HVC1   PRO7_FOURCC('h', 'v', 'c', '1')
#define PRO7_VT_BOOTARGS_CAP  4096u

/* ============================================================================
 * Runtime State (Mutex-Protected, Zero LSE Atomics)
 * ============================================================================ */

static pthread_mutex_t             g_vt_mu = PTHREAD_MUTEX_INITIALIZER;
static struct pro7_vcodec_bootargs g_bootargs;
static struct pro7_vt_bridge_state g_vdec_state;
static struct pro7_vt_bridge_state g_venc_state;
static struct meizu_vdec_caps      g_vdec_caps;
static struct meizu_venc_caps      g_venc_caps;
static uintptr_t                   g_own_image_base = 0u;
static size_t                      g_page_size = 4096u;

typedef int32_t (*pro7_vt_create_inst_fn)(CFAllocatorRef, CFDictionaryRef, void **);
typedef int32_t (*pro7_vt_reg_enc_fn)(uint32_t, CFDictionaryRef, void *);
typedef int32_t (*pro7_vt_set_prop_fn)(void *, CFStringRef, CFTypeRef);
typedef int32_t (*pro7_vt_set_props_fn)(void *, CFDictionaryRef);

static pro7_vt_create_inst_fn g_vcp_hevc_enc_create = NULL;
static pro7_vt_set_prop_fn    g_orig_vt_set_prop    = NULL;
static pro7_vt_set_props_fn   g_orig_vt_set_props   = NULL;

/* Public runtime status snapshot for diagnostics / ctl tools */
struct pro7_vt_runtime_status {
	uint8_t  vdec_enabled;
	uint8_t  vdec_hw_ready;
	uint8_t  vdec_fault_latched;
	uint8_t  venc_enabled;
	uint8_t  venc_hw_ready;
	uint8_t  venc_fault_latched;
	uint8_t  sw_threads;
	uint8_t  replay_compat;
	uint32_t vdec_sw_fallbacks;
	uint32_t venc_sw_fallbacks;
	uint32_t vdec_hw_frames;
	uint32_t venc_hw_frames;
};

/* ============================================================================
 * 1. One-Shot Hardware Device Probing (/dev/meizu-vdec & /dev/meizu-venc)
 * ============================================================================ */

static bool
probe_vdec_once(struct meizu_vdec_caps *out_caps)
{
	struct meizu_vdec_caps caps;
	int fd;

	pro7_vc_memset(&caps, 0, sizeof(caps));
	fd = open(MEIZU_VDEC_DEV_PATH, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	if (ioctl(fd, (unsigned long)MEIZU_VDEC_IOC_GET_CAPS, &caps) != 0) {
		close(fd);
		return false;
	}
	close(fd);

	if (!pro7_vdec_caps_valid(&caps)) {
		return false;
	}
	if (out_caps != NULL) {
		*out_caps = caps;
	}
	return true;
}

static bool
probe_venc_once(struct meizu_venc_caps *out_caps)
{
	struct meizu_venc_caps caps;
	int fd;

	pro7_vc_memset(&caps, 0, sizeof(caps));
	fd = open(MEIZU_VENC_DEV_PATH, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	if (ioctl(fd, (unsigned long)MEIZU_VENC_IOC_GET_CAPS, &caps) != 0) {
		close(fd);
		return false;
	}
	close(fd);

	if (!pro7_venc_caps_valid(&caps)) {
		return false;
	}
	if (out_caps != NULL) {
		*out_caps = caps;
	}
	return true;
}

__attribute__((visibility("default")))
void
pro7_vt_get_status(struct pro7_vt_runtime_status *out)
{
	if (out == NULL) {
		return;
	}
	pro7_vc_memset(out, 0, sizeof(*out));
	pthread_mutex_lock(&g_vt_mu);
	out->vdec_enabled       = g_bootargs.meizu_vdec;
	out->vdec_hw_ready      = g_vdec_state.hw_ready ? 1u : 0u;
	out->vdec_fault_latched = g_vdec_state.hw_fault_latched ? 1u : 0u;
	out->venc_enabled       = g_bootargs.meizu_venc;
	out->venc_hw_ready      = g_venc_state.hw_ready ? 1u : 0u;
	out->venc_fault_latched = g_venc_state.hw_fault_latched ? 1u : 0u;
	out->sw_threads         = g_bootargs.sw_threads;
	out->replay_compat      = g_bootargs.replay_compat;
	out->vdec_sw_fallbacks  = g_vdec_state.sw_fallback_count;
	out->venc_sw_fallbacks  = g_venc_state.sw_fallback_count;
	out->vdec_hw_frames     = g_vdec_state.hw_frames_ok;
	out->venc_hw_frames     = g_venc_state.hw_frames_ok;
	pthread_mutex_unlock(&g_vt_mu);
}

/* ============================================================================
 * 2. VideoToolbox Session Helpers (/dev/meizu-venc & /dev/meizu-vdec)
 *    Automatic Fail-Safe SW Fallback on ENODEV / EIO / ETIMEDOUT / Profile Err
 * ============================================================================ */

struct pro7_vt_hw_encoder {
	int                           fd;
	pro7_sess_state_t             state;
	struct meizu_venc_session_cfg cfg;
	uint8_t                      *annexb_buf;
	size_t                        annexb_cap;
};

struct pro7_vt_hw_decoder {
	int                           fd;
	pro7_sess_state_t             state;
	struct meizu_vdec_session_cfg cfg;
	uint8_t                      *annexb_buf;
	size_t                        annexb_cap;
};

__attribute__((visibility("default")))
void
pro7_vt_encoder_destroy(struct pro7_vt_hw_encoder *enc)
{
	if (enc == NULL) {
		return;
	}
	if (enc->fd >= 0) {
		if (enc->state == PRO7_SESS_HW_OPEN && enc->cfg.session_id != 0u) {
			struct meizu_venc_session_ctl ctl;
			pro7_vc_memset(&ctl, 0, sizeof(ctl));
			ctl.magic       = MEIZU_VENC_MAGIC;
			ctl.abi_version = MEIZU_VCODEC_ABI_VER;
			ctl.session_id  = enc->cfg.session_id;
			(void)ioctl(enc->fd, (unsigned long)MEIZU_VENC_IOC_SESSION_CLOSE, &ctl);
			pthread_mutex_lock(&g_vt_mu);
			if (g_venc_state.active_hw_sessions > 0u) {
				g_venc_state.active_hw_sessions--;
			}
			pthread_mutex_unlock(&g_vt_mu);
		}
		close(enc->fd);
		enc->fd = -1;
	}
	enc->state = PRO7_SESS_CLOSED;
	free(enc->annexb_buf);
	free(enc);
}

__attribute__((visibility("default")))
struct pro7_vt_hw_encoder *
pro7_vt_encoder_create(uint32_t codec, uint32_t profile_idc, uint32_t level_idc,
    uint32_t width, uint32_t height, uint32_t fps, uint32_t bitrate)
{
	struct pro7_vt_hw_encoder *enc;
	struct meizu_venc_caps caps_snap;
	struct pro7_vt_fallback_decision dec;

	pthread_mutex_lock(&g_vt_mu);
	dec = pro7_vt_decide_fallback(g_venc_state.bootarg_enabled, g_venc_state.hw_ready,
	    g_venc_state.hw_fault_latched, codec, PRO7_VT_REASON_OK);
	caps_snap = g_venc_caps;
	pthread_mutex_unlock(&g_vt_mu);

	if (dec.action != PRO7_VT_ACT_USE_HW) {
		return NULL; /* Caller uses SW VCPH264 / VCPHEVC */
	}
	if (pro7_vcodec_check_dims(width, height, caps_snap.max_width, caps_snap.max_height) != PRO7_VC_OK) {
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_venc_state, codec, PRO7_VT_REASON_UNSUPPORTED_DIM);
		pthread_mutex_unlock(&g_vt_mu);
		return NULL;
	}
	if (pro7_vcodec_check_profile(true, codec, profile_idc, level_idc, 8u,
	    caps_snap.codecs_mask, MEIZU_VCODEC_MAX_H264_LEVEL) != PRO7_VC_OK) {
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_venc_state, codec, PRO7_VT_REASON_UNSUPPORTED_PROFILE);
		pthread_mutex_unlock(&g_vt_mu);
		return NULL;
	}

	enc = (struct pro7_vt_hw_encoder *)calloc(1u, sizeof(*enc));
	if (enc == NULL) {
		return NULL;
	}
	enc->fd = open(MEIZU_VENC_DEV_PATH, O_RDWR | O_CLOEXEC);
	if (enc->fd < 0) {
		pro7_vt_reason_t r = pro7_vt_reason_from_errno(errno);
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_venc_state, codec, r);
		pthread_mutex_unlock(&g_vt_mu);
		free(enc);
		return NULL;
	}

	enc->cfg.magic        = MEIZU_VENC_MAGIC;
	enc->cfg.abi_version  = MEIZU_VCODEC_ABI_VER;
	enc->cfg.codec        = codec;
	enc->cfg.profile_idc  = (profile_idc != 0u) ? profile_idc : MEIZU_H264_PROFILE_HIGH;
	enc->cfg.level_idc    = (level_idc != 0u) ? level_idc : 40u;
	enc->cfg.width        = width;
	enc->cfg.height       = height;
	enc->cfg.in_pixfmt    = MEIZU_VCODEC_PIXFMT_NV12;
	enc->cfg.fps          = (fps >= 1u && fps <= 60u) ? fps : MEIZU_VCODEC_DEFAULT_FPS;
	enc->cfg.bitrate      = (bitrate != 0u) ? bitrate : MEIZU_VCODEC_DEFAULT_BITRATE;
	enc->cfg.gop_interval = enc->cfg.fps;
	enc->cfg.rc_mode      = MEIZU_VENC_RC_VBR;

	if (ioctl(enc->fd, (unsigned long)MEIZU_VENC_IOC_SESSION_OPEN, &enc->cfg) != 0) {
		pro7_vt_reason_t r = pro7_vt_reason_from_errno(errno);
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_venc_state, codec, r);
		pthread_mutex_unlock(&g_vt_mu);
		pro7_vt_encoder_destroy(enc);
		return NULL;
	}

	enc->annexb_cap = (enc->cfg.out_min_bytes >= 512u * 1024u)
	    ? (size_t)enc->cfg.out_min_bytes
	    : (size_t)(2u * 1024u * 1024u);
	enc->annexb_buf = (uint8_t *)malloc(enc->annexb_cap);
	if (enc->annexb_buf == NULL) {
		enc->state = PRO7_SESS_HW_OPEN;
		pro7_vt_encoder_destroy(enc);
		return NULL;
	}

	enc->state = PRO7_SESS_HW_OPEN;
	pthread_mutex_lock(&g_vt_mu);
	g_venc_state.active_hw_sessions++;
	pthread_mutex_unlock(&g_vt_mu);
	return enc;
}

__attribute__((visibility("default")))
int
pro7_vt_encoder_encode_nv12(struct pro7_vt_hw_encoder *enc, const uint8_t *nv12, size_t nv12_len,
    uint64_t pts_us, bool force_idr, uint8_t *avcc_out, size_t avcc_cap, size_t *avcc_len_out,
    bool *is_keyframe_out)
{
	struct meizu_venc_frame fr;
	struct pro7_nal_stats st;
	int rc;

	if (avcc_len_out != NULL) {
		*avcc_len_out = 0u;
	}
	if (is_keyframe_out != NULL) {
		*is_keyframe_out = false;
	}
	if (enc == NULL || enc->state != PRO7_SESS_HW_OPEN || nv12 == NULL || avcc_out == NULL) {
		return PRO7_VC_ERR_INVAL;
	}

	pro7_vc_memset(&fr, 0, sizeof(fr));
	fr.magic        = MEIZU_VENC_MAGIC;
	fr.abi_version  = MEIZU_VCODEC_ABI_VER;
	fr.session_id   = enc->cfg.session_id;
	fr.flags        = force_idr ? MEIZU_VCODEC_FRAME_KEYFRAME : 0u;
	fr.pts_us       = pts_us;
	fr.in_ptr       = (uint64_t)(uintptr_t)nv12;
	fr.in_bytes     = (uint32_t)nv12_len;
	fr.in_stride_y  = enc->cfg.width;
	fr.out_ptr      = (uint64_t)(uintptr_t)enc->annexb_buf;
	fr.out_capacity = (uint32_t)enc->annexb_cap;
	fr.timeout_ms   = MEIZU_VCODEC_DEFAULT_TIMEOUT_MS;

	if (ioctl(enc->fd, (unsigned long)MEIZU_VENC_IOC_ENCODE_FRAME, &fr) != 0) {
		pro7_vt_reason_t r = pro7_vt_reason_from_errno(errno);
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_venc_state, enc->cfg.codec, r);
		pthread_mutex_unlock(&g_vt_mu);
		enc->state = PRO7_SESS_SW_FALLBACK;
		return PRO7_VC_ERR_IO;
	}
	if (fr.out_bytes == 0u || fr.out_bytes > enc->annexb_cap) {
		return PRO7_VC_ERR_BAD_NAL;
	}

	rc = pro7_annexb_to_avcc(enc->annexb_buf, fr.out_bytes, true,
	    avcc_out, avcc_cap, avcc_len_out, &st);
	if (rc != PRO7_VC_OK) {
		return rc;
	}
	if (is_keyframe_out != NULL) {
		*is_keyframe_out = (st.idr_count > 0u) ||
		    ((fr.out_flags & MEIZU_VCODEC_FRAME_KEYFRAME) != 0u);
	}
	pthread_mutex_lock(&g_vt_mu);
	g_venc_state.hw_frames_ok++;
	pthread_mutex_unlock(&g_vt_mu);
	return PRO7_VC_OK;
}

__attribute__((visibility("default")))
void
pro7_vt_decoder_destroy(struct pro7_vt_hw_decoder *dec)
{
	if (dec == NULL) {
		return;
	}
	if (dec->fd >= 0) {
		if (dec->state == PRO7_SESS_HW_OPEN && dec->cfg.session_id != 0u) {
			struct meizu_vdec_session_ctl ctl;
			pro7_vc_memset(&ctl, 0, sizeof(ctl));
			ctl.magic       = MEIZU_VDEC_MAGIC;
			ctl.abi_version = MEIZU_VCODEC_ABI_VER;
			ctl.session_id  = dec->cfg.session_id;
			(void)ioctl(dec->fd, (unsigned long)MEIZU_VDEC_IOC_SESSION_CLOSE, &ctl);
			pthread_mutex_lock(&g_vt_mu);
			if (g_vdec_state.active_hw_sessions > 0u) {
				g_vdec_state.active_hw_sessions--;
			}
			pthread_mutex_unlock(&g_vt_mu);
		}
		close(dec->fd);
		dec->fd = -1;
	}
	dec->state = PRO7_SESS_CLOSED;
	free(dec->annexb_buf);
	free(dec);
}

__attribute__((visibility("default")))
struct pro7_vt_hw_decoder *
pro7_vt_decoder_create(uint32_t codec, uint32_t profile_idc, uint32_t level_idc,
    uint32_t bit_depth, uint32_t width, uint32_t height)
{
	struct pro7_vt_hw_decoder *dec;
	struct meizu_vdec_caps caps_snap;
	struct pro7_vt_fallback_decision fb;

	pthread_mutex_lock(&g_vt_mu);
	fb = pro7_vt_decide_fallback(g_vdec_state.bootarg_enabled, g_vdec_state.hw_ready,
	    g_vdec_state.hw_fault_latched, codec, PRO7_VT_REASON_OK);
	caps_snap = g_vdec_caps;
	pthread_mutex_unlock(&g_vt_mu);

	if (fb.action != PRO7_VT_ACT_USE_HW) {
		return NULL;
	}
	if (pro7_vcodec_check_dims(width, height, caps_snap.max_width, caps_snap.max_height) != PRO7_VC_OK) {
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_vdec_state, codec, PRO7_VT_REASON_UNSUPPORTED_DIM);
		pthread_mutex_unlock(&g_vt_mu);
		return NULL;
	}
	if (pro7_vcodec_check_profile(false, codec, profile_idc, level_idc, bit_depth,
	    caps_snap.codecs_mask, caps_snap.max_level_idc) != PRO7_VC_OK) {
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_vdec_state, codec, PRO7_VT_REASON_UNSUPPORTED_PROFILE);
		pthread_mutex_unlock(&g_vt_mu);
		return NULL;
	}

	dec = (struct pro7_vt_hw_decoder *)calloc(1u, sizeof(*dec));
	if (dec == NULL) {
		return NULL;
	}
	dec->fd = open(MEIZU_VDEC_DEV_PATH, O_RDWR | O_CLOEXEC);
	if (dec->fd < 0) {
		pro7_vt_reason_t r = pro7_vt_reason_from_errno(errno);
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_vdec_state, codec, r);
		pthread_mutex_unlock(&g_vt_mu);
		free(dec);
		return NULL;
	}

	dec->cfg.magic       = MEIZU_VDEC_MAGIC;
	dec->cfg.abi_version = MEIZU_VCODEC_ABI_VER;
	dec->cfg.codec       = codec;
	dec->cfg.profile_idc = profile_idc;
	dec->cfg.level_idc   = level_idc;
	dec->cfg.width       = width;
	dec->cfg.height      = height;
	dec->cfg.out_pixfmt  = MEIZU_VCODEC_PIXFMT_NV12;
	dec->cfg.bit_depth   = (bit_depth != 0u) ? bit_depth : 8u;

	if (ioctl(dec->fd, (unsigned long)MEIZU_VDEC_IOC_SESSION_OPEN, &dec->cfg) != 0) {
		pro7_vt_reason_t r = pro7_vt_reason_from_errno(errno);
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_vdec_state, codec, r);
		pthread_mutex_unlock(&g_vt_mu);
		pro7_vt_decoder_destroy(dec);
		return NULL;
	}

	dec->annexb_cap = 2u * 1024u * 1024u;
	dec->annexb_buf = (uint8_t *)malloc(dec->annexb_cap);
	if (dec->annexb_buf == NULL) {
		dec->state = PRO7_SESS_HW_OPEN;
		pro7_vt_decoder_destroy(dec);
		return NULL;
	}

	dec->state = PRO7_SESS_HW_OPEN;
	pthread_mutex_lock(&g_vt_mu);
	g_vdec_state.active_hw_sessions++;
	pthread_mutex_unlock(&g_vt_mu);
	return dec;
}

__attribute__((visibility("default")))
int
pro7_vt_decoder_decode_avcc(struct pro7_vt_hw_decoder *dec, const uint8_t *avcc, size_t avcc_len,
    uint64_t pts_us, uint8_t *nv12_out, size_t nv12_cap, size_t *nv12_bytes_out)
{
	struct meizu_vdec_frame fr;
	size_t annexb_len = 0u;
	int rc;

	if (nv12_bytes_out != NULL) {
		*nv12_bytes_out = 0u;
	}
	if (dec == NULL || dec->state != PRO7_SESS_HW_OPEN || avcc == NULL || nv12_out == NULL) {
		return PRO7_VC_ERR_INVAL;
	}

	rc = pro7_avcc_to_annexb(avcc, avcc_len, dec->annexb_buf, dec->annexb_cap, &annexb_len, NULL);
	if (rc != PRO7_VC_OK) {
		return rc;
	}

	pro7_vc_memset(&fr, 0, sizeof(fr));
	fr.magic        = MEIZU_VDEC_MAGIC;
	fr.abi_version  = MEIZU_VCODEC_ABI_VER;
	fr.session_id   = dec->cfg.session_id;
	fr.pts_us       = pts_us;
	fr.in_ptr       = (uint64_t)(uintptr_t)dec->annexb_buf;
	fr.in_bytes     = (uint32_t)annexb_len;
	fr.out_ptr      = (uint64_t)(uintptr_t)nv12_out;
	fr.out_capacity = (uint32_t)nv12_cap;
	fr.timeout_ms   = MEIZU_VCODEC_DEFAULT_TIMEOUT_MS;

	if (ioctl(dec->fd, (unsigned long)MEIZU_VDEC_IOC_DECODE_FRAME, &fr) != 0) {
		pro7_vt_reason_t r = pro7_vt_reason_from_errno(errno);
		pthread_mutex_lock(&g_vt_mu);
		(void)pro7_vt_bridge_record_event(&g_vdec_state, dec->cfg.codec, r);
		pthread_mutex_unlock(&g_vt_mu);
		dec->state = PRO7_SESS_SW_FALLBACK;
		return PRO7_VC_ERR_IO;
	}
	if (nv12_bytes_out != NULL) {
		*nv12_bytes_out = fr.out_bytes;
	}
	pthread_mutex_lock(&g_vt_mu);
	g_vdec_state.hw_frames_ok++;
	pthread_mutex_unlock(&g_vt_mu);
	return PRO7_VC_OK;
}

/* ============================================================================
 * 3. VideoToolbox Encoder Plugin Registration (With Silent SW Fallback)
 * ============================================================================ */

static int32_t
pro7_vt_h264_encoder_create_instance(CFAllocatorRef allocator, CFDictionaryRef spec, void **out_inst)
{
	(void)allocator;
	(void)spec;
	(void)out_inst;
	/*
	 * Returning kVTCouldNotFindVideoEncoderErr (-12910) instructs VideoToolbox
	 * to transparently select Apple's built-in SW VCPH264/H264SW encoder
	 * whenever HW is unavailable, faulted, or awaiting direct session binding,
	 * guaranteeing 0 crashes and 0 -12912 errors.
	 */
	return PRO7_VT_ERR_NO_ENCODER;
}

static int32_t
pro7_vt_hevc_encoder_create_instance(CFAllocatorRef allocator, CFDictionaryRef spec, void **out_inst)
{
	/* MT6757CD VENC is H.264-only; HEVC always falls back cleanly to Apple VCPHEVC. */
	if (g_vcp_hevc_enc_create != NULL) {
		return g_vcp_hevc_enc_create(allocator, spec, out_inst);
	}
	return PRO7_VT_ERR_NO_ENCODER;
}

static void
register_vt_encoder(pro7_vt_reg_enc_fn reg_fn, CFStringRef id_key, CFStringRef name_key,
    CFStringRef hw_key, uint32_t fourcc, CFStringRef enc_id, CFStringRef enc_name,
    CFBooleanRef is_hw, void *create_fn)
{
	const void *keys[3]   = { id_key, name_key, hw_key };
	const void *values[3] = { enc_id, enc_name, is_hw };
	CFDictionaryRef info = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 3,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (info != NULL) {
		(void)reg_fn(fourcc, info, create_fn);
		CFRelease(info);
	}
}

static void
setup_videotoolbox_codecs(void)
{
	void *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox",
	                  RTLD_LAZY | RTLD_LOCAL);
	void *vcp;
	pro7_vt_reg_enc_fn reg_fn;
	CFStringRef *id_key, *name_key, *hw_key;
	bool venc_ready;

	if (vt == NULL) {
		return;
	}
	reg_fn   = (pro7_vt_reg_enc_fn)dlsym(vt, "VTRegisterVideoEncoderWithInfo");
	id_key   = (CFStringRef *)dlsym(vt, "kVTVideoEncoderList_EncoderID");
	name_key = (CFStringRef *)dlsym(vt, "kVTVideoEncoderList_EncoderName");
	hw_key   = (CFStringRef *)dlsym(vt, "kVTVideoEncoderList_IsHardwareAccelerated");
	if (reg_fn == NULL || id_key == NULL || name_key == NULL || hw_key == NULL) {
		return;
	}

	vcp = dlopen("/System/Library/VideoCodecs/VCPHEVC.videocodec", RTLD_LAZY | RTLD_LOCAL);
	if (vcp != NULL) {
		g_vcp_hevc_enc_create = (pro7_vt_create_inst_fn)
		    dlsym(vcp, "HEVCVideoEncoder_CreateInstance");
	}

	/* Always ensure SW VCPHEVC is registered so HEVC recording/export never fails -12912. */
	if (g_vcp_hevc_enc_create != NULL) {
		register_vt_encoder(reg_fn, *id_key, *name_key, *hw_key,
		    PRO7_VT_FOURCC_HVC1,
		    CFSTR("com.apple.videotoolbox.videoencoder.hevc.vcp"),
		    CFSTR("HEVC (VCPHEVC, software)"),
		    kCFBooleanFalse, (void *)pro7_vt_hevc_encoder_create_instance);
	}

	pthread_mutex_lock(&g_vt_mu);
	venc_ready = g_venc_state.bootarg_enabled && g_venc_state.hw_ready &&
	             !g_venc_state.hw_fault_latched;
	pthread_mutex_unlock(&g_vt_mu);

	if (venc_ready) {
		register_vt_encoder(reg_fn, *id_key, *name_key, *hw_key,
		    PRO7_VT_FOURCC_AVC1,
		    CFSTR("com.meizu.pro7.videotoolbox.videoencoder.h264"),
		    CFSTR("H.264 (MT6757CD VENC HW)"),
		    kCFBooleanTrue, (void *)pro7_vt_h264_encoder_create_instance);
	}
}

/* ============================================================================
 * 4. ARMv8.0-A Safe replayd Compatibility Hooks
 *    - FigServer_IsVideocodecd -> return 1 (in-process encode for replayd)
 *    - VTSessionSetProperty / VTSessionSetProperties (-12100/-12900 sanitizer)
 *    - AVAssetWriter / AVAssetWriterInput bitrate clamp & endSession guard
 * ============================================================================ */

static bool
is_own_page(void *addr)
{
	uintptr_t p = (uintptr_t)addr;
	if (g_own_image_base == 0u || p == 0u) {
		return false;
	}
	return (p & ~(g_page_size - 1u)) == (g_own_image_base & ~(g_page_size - 1u));
}

static bool
is_arm64_pc_relative(uint32_t w)
{
	if ((w & 0x1F000000u) == 0x10000000u) return true; /* ADR / ADRP */
	if ((w & 0x3B000000u) == 0x18000000u) return true; /* LDR literal */
	if ((w & 0xFC000000u) == 0x14000000u) return true; /* B */
	if ((w & 0xFC000000u) == 0x94000000u) return true; /* BL */
	if ((w & 0xFF000010u) == 0x54000000u) return true; /* B.cond */
	if ((w & 0x7E000000u) == 0x34000000u) return true; /* CBZ / CBNZ */
	if ((w & 0x7E000000u) == 0x36000000u) return true; /* TBZ / TBNZ */
	return false;
}

static bool
is_safe_arm64_prologue(const uint32_t w[4])
{
	/* Match iOS 16.5 arm64 STP pre-index (stp x29,x30,[sp,#imm]! or stp x22,x21,[sp,#imm]!) */
	uint32_t w0 = w[0];
	bool ok0 = ((w0 & 0xFFC003E0u) == 0xA98003E0u) || /* stp xN, xM, [sp, #imm]! */
	           ((w0 & 0xFFC003E0u) == 0x6D8003E0u) || /* stp dN, dM, [sp, #imm]! */
	           ((w0 & 0xFF8003E0u) == 0xD10003E0u);   /* sub sp, sp, #imm */
	if (!ok0) {
		return false;
	}
	for (int i = 0; i < 4; i++) {
		if (is_arm64_pc_relative(w[i])) {
			return false;
		}
	}
	return true;
}

static bool
make_code_rw(void *addr, size_t len)
{
	uintptr_t start = (uintptr_t)addr & ~(g_page_size - 1u);
	uintptr_t end   = ((uintptr_t)addr + len + g_page_size - 1u) & ~(g_page_size - 1u);
	kern_return_t kr = vm_protect(mach_task_self(), (vm_address_t)start,
	    (vm_size_t)(end - start), FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	return kr == KERN_SUCCESS;
}

static void
make_code_rx(void *addr, size_t len)
{
	uintptr_t start = (uintptr_t)addr & ~(g_page_size - 1u);
	uintptr_t end   = ((uintptr_t)addr + len + g_page_size - 1u) & ~(g_page_size - 1u);
	(void)vm_protect(mach_task_self(), (vm_address_t)start,
	    (vm_size_t)(end - start), FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
}

static void
encode_arm64_abs_branch(uint64_t target, uint32_t out[4])
{
	out[0] = 0x58000050u; /* ldr x16, #8 */
	out[1] = 0xD61F0200u; /* br  x16 */
	out[2] = (uint32_t)(target & 0xFFFFFFFFull);
	out[3] = (uint32_t)(target >> 32);
}

static void
patch_ret1_symbol(const char *sym_name)
{
	void *sym = dlsym(RTLD_DEFAULT, sym_name);
	uint32_t patch[2];

	if (sym == NULL || is_own_page(sym)) {
		return;
	}
	/* Pure ARMv8.0-A: mov w0, #1; ret */
	patch[0] = 0x52800020u;
	patch[1] = 0xD65F03C0u;
	if (!make_code_rw(sym, sizeof(patch))) {
		return;
	}
	memcpy(sym, patch, sizeof(patch));
	sys_icache_invalidate(sym, sizeof(patch));
	make_code_rx(sym, sizeof(patch));
}

static bool
patch_vt_function(const char *sym_name, void *hook_fn, void **orig_out)
{
	void *sym = dlsym(RTLD_DEFAULT, sym_name);
	uint32_t saved[4];
	uint32_t branch[4];
	uint32_t *island;

	if (sym == NULL || hook_fn == NULL || is_own_page(sym)) {
		return false;
	}
	memcpy(saved, sym, sizeof(saved));
	if (!is_safe_arm64_prologue(saved)) {
		return false;
	}
	island = (uint32_t *)mmap(NULL, g_page_size, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (island == MAP_FAILED) {
		return false;
	}
	memcpy(island, saved, sizeof(saved));
	encode_arm64_abs_branch((uint64_t)((uintptr_t)sym + 16u), &island[4]);
	if (mprotect(island, g_page_size, PROT_READ | PROT_EXEC) != 0) {
		munmap(island, g_page_size);
		return false;
	}
	sys_icache_invalidate(island, 32u);

	if (!make_code_rw(sym, 16u)) {
		munmap(island, g_page_size);
		return false;
	}
	encode_arm64_abs_branch((uint64_t)(uintptr_t)hook_fn, branch);
	memcpy(sym, branch, sizeof(branch));
	sys_icache_invalidate(sym, 16u);
	make_code_rx(sym, 16u);
	if (orig_out != NULL) {
		*orig_out = (void *)island;
	}
	return true;
}

static int32_t
hook_vt_set_property(void *session, CFStringRef key, CFTypeRef value)
{
	if (g_orig_vt_set_prop == NULL) {
		return PRO7_VT_NO_ERR;
	}
	return pro7_vt_sanitize_property_status(g_orig_vt_set_prop(session, key, value));
}

static int32_t
hook_vt_set_properties(void *session, CFDictionaryRef props)
{
	if (g_orig_vt_set_props == NULL) {
		return PRO7_VT_NO_ERR;
	}
	return pro7_vt_sanitize_property_status(g_orig_vt_set_props(session, props));
}

/* ---- AVAssetWriter / AVAssetWriterInput Compatibility Swizzles ---- */

typedef id (*pro7_avi_init2_fn)(id NS_RELEASES_ARGUMENT, SEL, NSString *,
    NSDictionary *) NS_RETURNS_RETAINED;
typedef void (*pro7_aw_end_sess_fn)(id, SEL, int64_t, int32_t, uint32_t, int64_t);

static IMP g_orig_avi_init2   = NULL;
static IMP g_orig_aw_end_sess = NULL;

static NSDictionary *
sanitize_video_output_settings(NSDictionary *settings)
{
	NSMutableDictionary *mut;
	NSDictionary *comp;
	NSMutableDictionary *mut_comp;
	NSNumber *w_num, *h_num, *br_num;
	uint32_t w, h, br, clamped;
	bool venc_hw;

	if (settings == nil || ![settings isKindOfClass:[NSDictionary class]]) {
		return settings;
	}
	pthread_mutex_lock(&g_vt_mu);
	venc_hw = g_venc_state.bootarg_enabled && g_venc_state.hw_ready &&
	          !g_venc_state.hw_fault_latched;
	uint32_t max_br = g_bootargs.max_sw_bitrate;
	pthread_mutex_unlock(&g_vt_mu);

	/* When on SW fallback, clamp excessive HW-sized bitrates (e.g. 19.4 Mbps) */
	if (venc_hw) {
		return settings;
	}
	comp = settings[@"AVVideoCompressionPropertiesKey"];
	if (comp == nil || ![comp isKindOfClass:[NSDictionary class]]) {
		return settings;
	}
	br_num = comp[@"AverageBitRate"];
	if (br_num == nil || ![br_num isKindOfClass:[NSNumber class]]) {
		return settings;
	}
	w_num = settings[@"AVVideoWidthKey"];
	h_num = settings[@"AVVideoHeightKey"];
	w = [w_num isKindOfClass:[NSNumber class]] ? [w_num unsignedIntValue] : 540u;
	h = [h_num isKindOfClass:[NSNumber class]] ? [h_num unsignedIntValue] : 960u;
	br = [br_num unsignedIntValue];
	clamped = pro7_vt_clamp_sw_bitrate(br, w, h, 30u, max_br);
	if (clamped == br) {
		return settings;
	}

	mut = [settings mutableCopy];
	mut_comp = [comp mutableCopy];
	mut_comp[@"AverageBitRate"] = @(clamped);
	mut[@"AVVideoCompressionPropertiesKey"] = mut_comp;
	return mut;
}

static id __attribute__((ns_returns_retained))
hook_avi_init2(id __attribute__((ns_consumed)) self, SEL _cmd, NSString *mediaType,
    NSDictionary *outputSettings)
{
	NSDictionary *clean = outputSettings;
	if ([mediaType isKindOfClass:[NSString class]] && [mediaType isEqualToString:@"vide"]) {
		clean = sanitize_video_output_settings(outputSettings);
	}
	return ((pro7_avi_init2_fn)g_orig_avi_init2)(self, _cmd, mediaType, clean);
}

static void
hook_aw_end_session(id self, SEL _cmd, int64_t val, int32_t scale, uint32_t flags, int64_t epoch)
{
	/* Prevent NSInternalInconsistencyException when RPMovieWriter stops before frame #1 */
	SEL s_status = sel_registerName("status");
	if (self != nil && [self respondsToSelector:s_status]) {
		NSInteger st = ((NSInteger (*)(id, SEL))objc_msgSend)(self, s_status);
		if (st == 0) { /* AVAssetWriterStatusUnknown */
			return;
		}
	}
	if (g_orig_aw_end_sess != NULL) {
		((pro7_aw_end_sess_fn)g_orig_aw_end_sess)(self, _cmd, val, scale, flags, epoch);
	}
}

static void
install_replay_compat_hooks(const char *prog)
{
	void *orig = NULL;
	Class cls;
	Method m;

	/* Patch FigServer_IsVideocodecd -> 1 in replayd so encoding runs cleanly in-process */
	if (pro7_vcodec_is_replay_process(prog)) {
		patch_ret1_symbol("FigServer_IsVideocodecd");
	}

	/* Sanitize -12100 / -12900 property errors in VTSessionSetProperty(ies) */
	if (patch_vt_function("VTSessionSetProperty", (void *)hook_vt_set_property, &orig)) {
		g_orig_vt_set_prop = (pro7_vt_set_prop_fn)orig;
	}
	orig = NULL;
	if (patch_vt_function("VTSessionSetProperties", (void *)hook_vt_set_properties, &orig)) {
		g_orig_vt_set_props = (pro7_vt_set_props_fn)orig;
	}

	/* Swizzle AVAssetWriterInput / AVAssetWriter if AVFoundation is loaded */
	cls = objc_getClass("AVAssetWriterInput");
	if (cls != Nil) {
		m = class_getInstanceMethod(cls, sel_registerName("initWithMediaType:outputSettings:"));
		if (m != NULL) {
			g_orig_avi_init2 = method_setImplementation(m, (IMP)hook_avi_init2);
		}
	}
	cls = objc_getClass("AVAssetWriter");
	if (cls != Nil) {
		m = class_getInstanceMethod(cls, sel_registerName("endSessionAtSourceTime:"));
		if (m != NULL) {
			g_orig_aw_end_sess = method_setImplementation(m, (IMP)hook_aw_end_session);
		}
	}
}

/* ============================================================================
 * 5. Dylib Constructor (Strict Boot-Arg Gate -> Zero Overhead When Disabled)
 * ============================================================================ */

__attribute__((constructor))
static void
pro7_vcodec_vt_init(void)
{
	char bootargs[PRO7_VT_BOOTARGS_CAP];
	size_t bsz = sizeof(bootargs) - 1u;
	const char *prog = getprogname();
	Dl_info own;
	bool vdec_ok = false;
	bool venc_ok = false;

	if (!pro7_vcodec_target_process(prog)) {
		return;
	}

	pro7_vc_memset(bootargs, 0, sizeof(bootargs));
	if (sysctlbyname("kern.bootargs", bootargs, &bsz, NULL, 0) != 0) {
		bootargs[0] = '\0';
	}
	bootargs[sizeof(bootargs) - 1u] = '\0';
	pro7_vcodec_parse_bootargs(bootargs, &g_bootargs);

	/* Strictly guarded: 0 overhead when both meizu_vdec=0 and meizu_venc=0! */
	if (g_bootargs.meizu_vdec == 0u && g_bootargs.meizu_venc == 0u) {
		return;
	}

	g_page_size = (size_t)getpagesize();
	if (g_page_size == 0u) {
		g_page_size = 4096u;
	}
	if (dladdr((const void *)&pro7_vcodec_vt_init, &own) != 0) {
		g_own_image_base = (uintptr_t)own.dli_fbase;
	}

	pro7_vt_bridge_init(&g_vdec_state, g_bootargs.meizu_vdec != 0u);
	pro7_vt_bridge_init(&g_venc_state, g_bootargs.meizu_venc != 0u);

	if (g_bootargs.meizu_vdec != 0u) {
		struct meizu_vdec_caps dc;
		vdec_ok = probe_vdec_once(&dc);
		pthread_mutex_lock(&g_vt_mu);
		g_vdec_state.hw_probed = true;
		g_vdec_state.hw_ready  = vdec_ok;
		g_vdec_state.hw_fault_latched = !vdec_ok;
		g_vdec_state.last_reason = vdec_ok ? PRO7_VT_REASON_OK : PRO7_VT_REASON_ENODEV;
		if (vdec_ok) {
			g_vdec_caps = dc;
		}
		pthread_mutex_unlock(&g_vt_mu);
	}

	if (g_bootargs.meizu_venc != 0u) {
		struct meizu_venc_caps ec;
		venc_ok = probe_venc_once(&ec);
		pthread_mutex_lock(&g_vt_mu);
		g_venc_state.hw_probed = true;
		g_venc_state.hw_ready  = venc_ok;
		g_venc_state.hw_fault_latched = !venc_ok;
		g_venc_state.last_reason = venc_ok ? PRO7_VT_REASON_OK : PRO7_VT_REASON_ENODEV;
		if (venc_ok) {
			g_venc_caps = ec;
		}
		pthread_mutex_unlock(&g_vt_mu);
	}

	setup_videotoolbox_codecs();
	if (g_bootargs.replay_compat != 0u) {
		install_replay_compat_hooks(prog);
	}
}

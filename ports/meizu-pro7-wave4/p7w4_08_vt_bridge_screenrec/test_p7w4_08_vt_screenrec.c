/*
 * test_p7w4_08_vt_screenrec.c
 *
 * Host C11 ASan/UBSan test suite for P7W4-08:
 *   - Shared /dev/meizu-vdec & /dev/meizu-venc ioctl ABI & capability validation
 *   - Boot-args gating (0 overhead when off) & authorized process checks
 *   - Profile/dimension matrix & fail-safe HW-to-SW fallback policy
 *     (HW_OK -> HW; ENODEV/EIO/ETIMEDOUT/BAD_ABI -> sticky SW latch;
 *      EBUSY/UNSUPPORTED_PROFILE/UNSUPPORTED_DIM -> per-session SW fallback;
 *      0 crashes, 0 -12912, 0 -12100)
 *   - Bitstream AVCC (4-byte BE) <-> Annex-B (00 00 00 01 / 00 00 01) converter
 *     and negative bounds checks
 *   - Spec-compliant H.264 Constrained Baseline SPS/PPS + I-PCM encoder
 *     (including non-16 cropping for 540x960 and 1080x1920 & EPB 00 00 03)
 *   - Zero-heap ISO BMFF (.mp4) streaming muxer + recursive box integrity
 *     validator (ftyp/free/mdat/moov/mvhd/trak/tkhd/mdia/mdhd/hdlr/minf/vmhd/
 *     dinf/stbl/stsd/avc1/avcC/stts/stss/stsc/stsz/stco + co64 promotion +
 *     corrupt-box rejection)
 *   - Live end-to-end multi-frame .mp4 generation & on-disk verification
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pro7_vcodec_vt_logic.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                        \
	do {                                                                        \
		if (cond) {                                                             \
			g_pass++;                                                           \
		} else {                                                                \
			g_fail++;                                                           \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));   \
		}                                                                       \
	} while (0)

/* ---- In-memory writer callback for freestanding MP4 tests ---- */

struct mem_writer {
	uint8_t *buf;
	size_t   cap;
	size_t   max_written;
	bool     inject_io_err;
};

static int
mem_write_cb(void *ctx, uint64_t offset, const uint8_t *data, size_t len)
{
	struct mem_writer *mw = (struct mem_writer *)ctx;
	if (mw == NULL || mw->inject_io_err) {
		return -1;
	}
	if (offset > mw->cap || len > mw->cap - (size_t)offset) {
		return -1;
	}
	memcpy(mw->buf + offset, data, len);
	if ((size_t)offset + len > mw->max_written) {
		mw->max_written = (size_t)offset + len;
	}
	return 0;
}

static void
test_abi_and_ioctls(void)
{
	CHECK(sizeof(struct meizu_vdec_caps) == 64u, "vdec_caps == 64B");
	CHECK(sizeof(struct meizu_vdec_session_cfg) == 64u, "vdec_session_cfg == 64B");
	CHECK(sizeof(struct meizu_vdec_frame) == 80u, "vdec_frame == 80B");
	CHECK(sizeof(struct meizu_vdec_session_ctl) == 16u, "vdec_session_ctl == 16B");
	CHECK(sizeof(struct meizu_venc_caps) == 64u, "venc_caps == 64B");
	CHECK(sizeof(struct meizu_venc_session_cfg) == 64u, "venc_session_cfg == 64B");
	CHECK(sizeof(struct meizu_venc_frame) == 80u, "venc_frame == 80B");
	CHECK(sizeof(struct meizu_venc_session_ctl) == 16u, "venc_session_ctl == 16B");

	CHECK(MEIZU_VDEC_IOC_GET_CAPS == 0x40404401u, "VDEC GET_CAPS ioctl");
	CHECK(MEIZU_VDEC_IOC_SESSION_OPEN == 0xC0404402u, "VDEC SESSION_OPEN ioctl");
	CHECK(MEIZU_VDEC_IOC_SESSION_CLOSE == 0xC0104403u, "VDEC SESSION_CLOSE ioctl");
	CHECK(MEIZU_VDEC_IOC_DECODE_FRAME == 0xC0504404u, "VDEC DECODE_FRAME ioctl");
	CHECK(MEIZU_VDEC_IOC_FLUSH == 0xC0104405u, "VDEC FLUSH ioctl");
	CHECK(MEIZU_VDEC_IOC_RESET == 0x20004406u, "VDEC RESET ioctl");

	CHECK(MEIZU_VENC_IOC_GET_CAPS == 0x40404501u, "VENC GET_CAPS ioctl");
	CHECK(MEIZU_VENC_IOC_SESSION_OPEN == 0xC0404502u, "VENC SESSION_OPEN ioctl");
	CHECK(MEIZU_VENC_IOC_SESSION_CLOSE == 0xC0104503u, "VENC SESSION_CLOSE ioctl");
	CHECK(MEIZU_VENC_IOC_ENCODE_FRAME == 0xC0504504u, "VENC ENCODE_FRAME ioctl");
	CHECK(MEIZU_VENC_IOC_FLUSH == 0xC0104505u, "VENC FLUSH ioctl");
	CHECK(MEIZU_VENC_IOC_RESET == 0x20004506u, "VENC RESET ioctl");
}

static void
test_bootargs_and_process_gate(void)
{
	struct pro7_vcodec_bootargs cfg;

	/* Default: strictly off -> 0 overhead */
	pro7_vcodec_parse_bootargs(NULL, &cfg);
	CHECK(cfg.meizu_vdec == 0u, "NULL bootargs -> vdec=0");
	CHECK(cfg.meizu_venc == 0u, "NULL bootargs -> venc=0");
	CHECK(cfg.sw_threads == 2u, "default sw_threads=2 on 8x A53");
	CHECK(cfg.replay_compat == 1u, "default replay_compat=1");
	CHECK(cfg.max_sw_bitrate == 6000000u, "default max_sw_bitrate=6Mbps");

	pro7_vcodec_parse_bootargs("serial=3 cpus=8 meizu_soc=6757", &cfg);
	CHECK(cfg.meizu_vdec == 0u && cfg.meizu_venc == 0u, "unrelated bootargs keep codecs off");

	/* Substring trap: xmeizu_vdec=1 must NOT match meizu_vdec */
	pro7_vcodec_parse_bootargs("xmeizu_vdec=1 meizu_venc_extra=1", &cfg);
	CHECK(cfg.meizu_vdec == 0u && cfg.meizu_venc == 0u, "no false substring matches");

	/* Full opt-in */
	pro7_vcodec_parse_bootargs(
	    "serial=3 meizu_vdec=1 meizu_venc=1 pro7_vt_sw_threads=3 pro7_replay_compat=0 pro7_vt_max_bitrate=4500000",
	    &cfg);
	CHECK(cfg.meizu_vdec == 1u, "meizu_vdec=1 parsed");
	CHECK(cfg.meizu_venc == 1u, "meizu_venc=1 parsed");
	CHECK(cfg.sw_threads == 3u, "sw_threads=3 parsed");
	CHECK(cfg.replay_compat == 0u, "replay_compat=0 parsed");
	CHECK(cfg.max_sw_bitrate == 4500000u, "max_sw_bitrate=4.5Mbps parsed");

	/* Clamping thread count & last-value-wins */
	pro7_vcodec_parse_bootargs("meizu_vdec=1 meizu_vdec=0 pro7_vt_sw_threads=99", &cfg);
	CHECK(cfg.meizu_vdec == 0u, "last meizu_vdec=0 wins");
	CHECK(cfg.sw_threads == 4u, "sw_threads clamped to 4");

	/* Process whitelist */
	CHECK(pro7_vcodec_target_process("mediaserverd"), "mediaserverd targeted");
	CHECK(pro7_vcodec_target_process("replayd"), "replayd targeted");
	CHECK(pro7_vcodec_target_process("Camera"), "Camera targeted");
	CHECK(pro7_vcodec_target_process("MobileSafari"), "MobileSafari targeted");
	CHECK(!pro7_vcodec_target_process("SpringBoard"), "SpringBoard NOT targeted");
	CHECK(!pro7_vcodec_target_process("launchd"), "launchd NOT targeted");
	CHECK(!pro7_vcodec_target_process(NULL), "NULL prog rejected");
	CHECK(pro7_vcodec_is_replay_process("replayd"), "is_replay_process(replayd)");
	CHECK(!pro7_vcodec_is_replay_process("mediaserverd"), "!is_replay_process(mediaserverd)");
}

static void
test_caps_profile_and_fallback_policy(void)
{
	struct meizu_vdec_caps dc;
	struct meizu_venc_caps ec;
	memset(&dc, 0, sizeof(dc));
	memset(&ec, 0, sizeof(ec));

	dc.magic         = MEIZU_VDEC_MAGIC;
	dc.abi_version   = MEIZU_VCODEC_ABI_VER;
	dc.state         = MEIZU_VCODEC_STATE_READY;
	dc.codecs_mask   = MEIZU_VCODEC_FMT_H264 | MEIZU_VCODEC_FMT_HEVC;
	dc.pixfmts_mask  = MEIZU_VCODEC_PIXFMT_NV12 | MEIZU_VCODEC_PIXFMT_MT21;
	dc.max_width     = 1920u;
	dc.max_height    = 1920u;
	dc.max_fps       = 60u;
	dc.max_sessions  = 4u;
	dc.hw_id         = MEIZU_PRO7_SOC_ID;
	dc.max_level_idc = 41u;

	ec.magic         = MEIZU_VENC_MAGIC;
	ec.abi_version   = MEIZU_VCODEC_ABI_VER;
	ec.state         = MEIZU_VCODEC_STATE_READY;
	ec.codecs_mask   = MEIZU_VCODEC_FMT_H264;
	ec.pixfmts_mask  = MEIZU_VCODEC_PIXFMT_NV12;
	ec.max_width     = 1920u;
	ec.max_height    = 1920u;
	ec.max_fps       = 30u;
	ec.max_sessions  = 2u;
	ec.hw_id         = MEIZU_PRO7_SOC_ID;
	ec.max_bitrate   = 20000000u;

	CHECK(pro7_vdec_caps_valid(&dc), "valid vdec caps");
	CHECK(pro7_venc_caps_valid(&ec), "valid venc caps");

	/* Corrupt caps checks */
	struct meizu_vdec_caps bad_dc = dc;
	bad_dc.magic = 0x12345678u;
	CHECK(!pro7_vdec_caps_valid(&bad_dc), "bad vdec magic rejected");
	bad_dc = dc; bad_dc.abi_version = 2u;
	CHECK(!pro7_vdec_caps_valid(&bad_dc), "bad vdec abi rejected");
	bad_dc = dc; bad_dc.state = MEIZU_VCODEC_STATE_FAULT;
	CHECK(!pro7_vdec_caps_valid(&bad_dc), "faulted vdec state rejected");
	bad_dc = dc; bad_dc.pixfmts_mask = MEIZU_VCODEC_PIXFMT_MT21;
	CHECK(!pro7_vdec_caps_valid(&bad_dc), "vdec missing NV12 rejected");

	struct meizu_venc_caps bad_ec = ec;
	bad_ec.state = MEIZU_VCODEC_STATE_OFF;
	CHECK(!pro7_venc_caps_valid(&bad_ec), "venc OFF rejected");
	bad_ec = ec; bad_ec.codecs_mask = MEIZU_VCODEC_FMT_HEVC;
	CHECK(!pro7_venc_caps_valid(&bad_ec), "venc without H264 rejected");
	bad_ec = ec; bad_ec.max_sessions = 0u;
	CHECK(!pro7_venc_caps_valid(&bad_ec), "venc 0 sessions rejected");

	/* Dimensions: PRO 7 portrait 1080x1920 & 540x960 + 1920x1080 landscape */
	CHECK(pro7_vcodec_check_dims(1080u, 1920u, 1920u, 1920u) == PRO7_VC_OK, "1080x1920 OK");
	CHECK(pro7_vcodec_check_dims(540u, 960u, 1920u, 1920u) == PRO7_VC_OK, "540x960 OK");
	CHECK(pro7_vcodec_check_dims(1920u, 1080u, 1920u, 1920u) == PRO7_VC_OK, "1920x1080 OK");
	CHECK(pro7_vcodec_check_dims(1280u, 720u, 1920u, 1920u) == PRO7_VC_OK, "1280x720 OK");
	CHECK(pro7_vcodec_check_dims(541u, 960u, 1920u, 1920u) == PRO7_VC_ERR_UNSUPPORTED_DIM, "odd width rejected");
	CHECK(pro7_vcodec_check_dims(32u, 32u, 1920u, 1920u) == PRO7_VC_ERR_UNSUPPORTED_DIM, "<64 rejected");
	CHECK(pro7_vcodec_check_dims(1920u, 1920u, 1920u, 1920u) == PRO7_VC_ERR_UNSUPPORTED_DIM, "pixel cap >1080p rejected");
	CHECK(pro7_vcodec_check_dims(3840u, 2160u, 1920u, 1920u) == PRO7_VC_ERR_UNSUPPORTED_DIM, "4K rejected -> SW");

	/* Profile matrix */
	CHECK(pro7_vcodec_check_profile(true, MEIZU_VCODEC_FMT_H264, MEIZU_H264_PROFILE_BASELINE, 31u, 8u, ec.codecs_mask, 41u) == PRO7_VC_OK, "VENC H264 Baseline OK");
	CHECK(pro7_vcodec_check_profile(true, MEIZU_VCODEC_FMT_H264, MEIZU_H264_PROFILE_MAIN, 40u, 8u, ec.codecs_mask, 41u) == PRO7_VC_OK, "VENC H264 Main OK");
	CHECK(pro7_vcodec_check_profile(true, MEIZU_VCODEC_FMT_H264, MEIZU_H264_PROFILE_HIGH, 41u, 8u, ec.codecs_mask, 41u) == PRO7_VC_OK, "VENC H264 High L4.1 OK");
	CHECK(pro7_vcodec_check_profile(true, MEIZU_VCODEC_FMT_H264, MEIZU_H264_PROFILE_HIGH10, 41u, 10u, ec.codecs_mask, 41u) == PRO7_VC_ERR_UNSUPPORTED_PROFILE, "High10 10-bit rejected -> SW");
	CHECK(pro7_vcodec_check_profile(true, MEIZU_VCODEC_FMT_H264, MEIZU_H264_PROFILE_HIGH, 51u, 8u, ec.codecs_mask, 41u) == PRO7_VC_ERR_UNSUPPORTED_PROFILE, "Level 5.1 rejected -> SW");
	CHECK(pro7_vcodec_check_profile(true, MEIZU_VCODEC_FMT_HEVC, MEIZU_HEVC_PROFILE_MAIN, 120u, 8u, dc.codecs_mask, 41u) == PRO7_VC_ERR_UNSUPPORTED_PROFILE, "HEVC encode rejected on MT6757CD -> VCPHEVC SW");
	CHECK(pro7_vcodec_check_profile(false, MEIZU_VCODEC_FMT_HEVC, MEIZU_HEVC_PROFILE_MAIN, 120u, 8u, dc.codecs_mask, 41u) == PRO7_VC_OK, "VDEC HEVC Main 8-bit OK");
	CHECK(pro7_vcodec_check_profile(false, MEIZU_VCODEC_FMT_HEVC, MEIZU_HEVC_PROFILE_MAIN10, 120u, 10u, dc.codecs_mask, 41u) == PRO7_VC_ERR_UNSUPPORTED_PROFILE, "VDEC HEVC Main10 rejected -> SW");

	/* Fallback policy state machine */
	struct pro7_vt_bridge_state st;
	pro7_vt_bridge_init(&st, false);
	struct pro7_vt_fallback_decision d = pro7_vt_bridge_record_event(&st, MEIZU_VCODEC_FMT_H264, PRO7_VT_REASON_OK);
	CHECK(d.action == PRO7_VT_ACT_SW_ONLY, "bootarg=0 -> SW_ONLY");
	CHECK(d.vt_status_out == PRO7_VT_NO_ERR, "SW_ONLY status == 0 (no -12912)");

	pro7_vt_bridge_init(&st, true);
	st.hw_probed = true;
	st.hw_ready = true;

	/* HW_OK -> HW */
	d = pro7_vt_bridge_record_event(&st, MEIZU_VCODEC_FMT_H264, PRO7_VT_REASON_OK);
	CHECK(d.action == PRO7_VT_ACT_USE_HW, "HW_OK -> USE_HW");
	CHECK(!st.hw_fault_latched, "HW_OK does not latch fault");

	/* UNSUPPORTED_PROFILE -> per-session SW fallback WITHOUT poisoning HW */
	d = pro7_vt_bridge_record_event(&st, MEIZU_VCODEC_FMT_HEVC, PRO7_VT_REASON_UNSUPPORTED_PROFILE);
	CHECK(d.action == PRO7_VT_ACT_FALLBACK_SW_SESSION, "UNSUPPORTED_PROFILE -> SW_SESSION");
	CHECK(d.sw_target == PRO7_VT_SW_HEVC, "HEVC fallback targets VCPHEVC");
	CHECK(d.vt_status_out == PRO7_VT_NO_ERR, "no -12912 on profile fallback");
	CHECK(!st.hw_fault_latched, "UNSUPPORTED_PROFILE does not poison HW latch");

	/* EBUSY -> per-session SW fallback WITHOUT latching */
	d = pro7_vt_bridge_record_event(&st, MEIZU_VCODEC_FMT_H264, pro7_vt_reason_from_errno(PRO7_ERRNO_EBUSY));
	CHECK(d.action == PRO7_VT_ACT_FALLBACK_SW_SESSION, "EBUSY -> SW_SESSION");
	CHECK(d.sw_target == PRO7_VT_SW_H264, "H264 fallback targets VCPH264");
	CHECK(!st.hw_fault_latched, "EBUSY does not latch fault");

	/* EIO -> sticky SW latch */
	d = pro7_vt_bridge_record_event(&st, MEIZU_VCODEC_FMT_H264, pro7_vt_reason_from_errno(PRO7_ERRNO_EIO));
	CHECK(d.action == PRO7_VT_ACT_FALLBACK_SW_LATCH, "EIO -> SW_LATCH");
	CHECK(d.vt_status_out == PRO7_VT_NO_ERR, "EIO -> 0 (no -12912)");
	CHECK(st.hw_fault_latched, "EIO sets sticky fault latch");

	/* Subsequent call stays latched on SW */
	d = pro7_vt_bridge_record_event(&st, MEIZU_VCODEC_FMT_H264, PRO7_VT_REASON_OK);
	CHECK(d.action == PRO7_VT_ACT_FALLBACK_SW_LATCH, "latched fault stays on SW");
	CHECK(st.sw_fallback_count == 4u, "fallback count tracked accurately");

	/* ENODEV -> sticky SW latch */
	pro7_vt_bridge_init(&st, true);
	st.hw_ready = true;
	d = pro7_vt_bridge_record_event(&st, MEIZU_VCODEC_FMT_H264, pro7_vt_reason_from_errno(PRO7_ERRNO_ENODEV));
	CHECK(d.action == PRO7_VT_ACT_FALLBACK_SW_LATCH && st.hw_fault_latched, "ENODEV latches SW");

	/* Property status sanitizer (-12100 / -12900 -> 0) & SW bitrate clamp */
	CHECK(pro7_vt_sanitize_property_status(PRO7_FIG_ERR_PROP_NOT_SUPPORTED) == 0, "-12100 sanitized to 0");
	CHECK(pro7_vt_sanitize_property_status(PRO7_VT_ERR_PROP_NOT_SUPPORTED) == 0, "-12900 sanitized to 0");
	CHECK(pro7_vt_sanitize_property_status(PRO7_VT_ERR_PROP_READ_ONLY) == 0, "-12901 sanitized to 0");
	CHECK(pro7_vt_sanitize_property_status(PRO7_VT_ERR_PARAM) == PRO7_VT_ERR_PARAM, "real param error preserved");

	uint32_t clamped = pro7_vt_clamp_sw_bitrate(19408078u, 540u, 960u, 30u, 6000000u);
	CHECK(clamped <= 6000000u && clamped >= 1500000u, "19.4 Mbps clamped for 540x960 A53 SW");
	CHECK(pro7_vt_clamp_sw_bitrate(1200000u, 540u, 960u, 30u, 6000000u) == 1200000u, "low bitrate untouched");
}

static void
test_avcc_annexb_conversion(void)
{
	/* Sample Annex-B with 4B and 3B start codes: SPS + PPS + AUD + IDR */
	const uint8_t annexb_in[] = {
		0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1F, 0xDA, 0x01, /* SPS (6B) */
		0x00, 0x00, 0x01,       0x68, 0xCE, 0x38, 0x80,             /* PPS (4B) */
		0x00, 0x00, 0x01,       0x09, 0x10,                         /* AUD (2B) */
		0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21, 0xA0        /* IDR (5B) */
	};
	uint8_t avcc_all[128];
	uint8_t avcc_vcl[128];
	uint8_t roundtrip[128];
	size_t len_all = 0u, len_vcl = 0u, len_rt = 0u, query_len = 0u;
	struct pro7_nal_stats st;

	/* Size query (out == NULL) */
	CHECK(pro7_annexb_to_avcc(annexb_in, sizeof(annexb_in), false, NULL, 0u, &query_len, &st) == PRO7_VC_OK,
	    "annexb->avcc size query");
	CHECK(query_len == (4u + 6u) + (4u + 4u) + (4u + 2u) + (4u + 5u), "exact all-NAL AVCC size");
	CHECK(st.total_nals == 4u && st.sps_count == 1u && st.pps_count == 1u &&
	      st.idr_count == 1u && st.vcl_nals == 1u, "NAL stats exact");

	/* Full conversion (strip_ps = false) */
	CHECK(pro7_annexb_to_avcc(annexb_in, sizeof(annexb_in), false, avcc_all, sizeof(avcc_all), &len_all, &st) == PRO7_VC_OK,
	    "annexb->avcc keep all");
	CHECK(len_all == query_len, "avcc_all length matches query");
	CHECK(pro7_vc_get_be32(avcc_all) == 6u && avcc_all[4] == 0x67u, "first AVCC NAL is 6B SPS");

	/* Strip PS mode (strip_ps = true -> VCL IDR only) */
	CHECK(pro7_annexb_to_avcc(annexb_in, sizeof(annexb_in), true, avcc_vcl, sizeof(avcc_vcl), &len_vcl, &st) == PRO7_VC_OK,
	    "annexb->avcc strip PS");
	CHECK(len_vcl == 4u + 5u, "VCL-only AVCC is 4+5=9B");
	CHECK(pro7_vc_get_be32(avcc_vcl) == 5u && avcc_vcl[4] == 0x65u, "VCL-only AVCC starts with IDR");

	/* Round-trip AVCC -> Annex-B */
	CHECK(pro7_avcc_to_annexb(avcc_all, len_all, roundtrip, sizeof(roundtrip), &len_rt, &st) == PRO7_VC_OK,
	    "avcc->annexb round-trip");
	CHECK(len_rt == len_all, "4B start codes match 4B lengths in size");
	CHECK(st.total_nals == 4u && st.idr_count == 1u, "round-trip NAL stats match");
	CHECK(roundtrip[0] == 0x00 && roundtrip[1] == 0x00 && roundtrip[2] == 0x00 && roundtrip[3] == 0x01 && roundtrip[4] == 0x67,
	    "round-trip starts with 00 00 00 01 67");

	/* SPS/PPS extraction + avcC record build */
	struct pro7_h264_ps ps;
	uint8_t avcc_rec[64];
	size_t rec_len = 0u;
	CHECK(pro7_extract_h264_ps(annexb_in, sizeof(annexb_in), &ps) == PRO7_VC_OK, "extract SPS+PPS");
	CHECK(ps.has_sps && ps.sps_len == 6u && ps.has_pps && ps.pps_len == 4u, "SPS=6B, PPS=4B");
	CHECK(pro7_build_avcc_record(annexb_in + ps.sps_off, ps.sps_len,
	    annexb_in + ps.pps_off, ps.pps_len, avcc_rec, sizeof(avcc_rec), &rec_len) == PRO7_VC_OK,
	    "build avcC record");
	CHECK(rec_len == 11u + 6u + 4u, "avcC length = 11+6+4");
	CHECK(avcc_rec[0] == 1u && avcc_rec[1] == 0x42u && avcc_rec[2] == 0xC0u &&
	      avcc_rec[3] == 0x1Fu && avcc_rec[4] == 0xFFu && avcc_rec[5] == 0xE1u,
	    "avcC header bytes exact");

	/* Bounds & malformed input rejection */
	size_t dummy_len = 0u;
	CHECK(pro7_annexb_to_avcc(annexb_in, sizeof(annexb_in), false, avcc_all, 8u, &dummy_len, NULL) == PRO7_VC_ERR_NOBUF,
	    "small out_cap rejected");
	CHECK(pro7_avcc_to_annexb(avcc_all, len_all, roundtrip, 8u, &dummy_len, NULL) == PRO7_VC_ERR_NOBUF,
	    "avcc->annexb small out_cap rejected");

	const uint8_t bad_trunc[] = { 0x00, 0x00, 0x00, 0x10, 0x65, 0x01 };
	CHECK(pro7_avcc_to_annexb(bad_trunc, sizeof(bad_trunc), roundtrip, sizeof(roundtrip), &len_rt, NULL) == PRO7_VC_ERR_BAD_NAL,
	    "truncated AVCC length rejected");
	const uint8_t bad_zero[] = { 0x00, 0x00, 0x00, 0x00, 0x65 };
	CHECK(pro7_avcc_to_annexb(bad_zero, sizeof(bad_zero), roundtrip, sizeof(roundtrip), &len_rt, NULL) == PRO7_VC_ERR_BAD_NAL,
	    "zero-length AVCC NAL rejected");
	const uint8_t bad_fzb[] = { 0x00, 0x00, 0x00, 0x02, 0x85, 0x01 };
	CHECK(pro7_avcc_to_annexb(bad_fzb, sizeof(bad_fzb), roundtrip, sizeof(roundtrip), &len_rt, NULL) == PRO7_VC_ERR_BAD_NAL,
	    "forbidden_zero_bit=1 rejected");
	const uint8_t no_sc[] = { 0x11, 0x22, 0x33, 0x44, 0x55 };
	CHECK(pro7_annexb_to_avcc(no_sc, sizeof(no_sc), false, avcc_all, sizeof(avcc_all), &len_all, NULL) == PRO7_VC_ERR_NO_NALS,
	    "Annex-B with no start codes rejected");
}

static void
test_h264_ipcm_and_epb(void)
{
	/* 1. Test emulation prevention byte (0x00 0x00 0x00/01/02/03 -> 0x00 0x00 0x03 xx) */
	uint8_t epb_buf[32];
	struct pro7_h264_bw bw;
	pro7_bw_init(&bw, epb_buf, sizeof(epb_buf));
	pro7_bw_begin_nal(&bw, 0x65u);
	pro7_bw_put_rbsp_byte(&bw, 0x00u);
	pro7_bw_put_rbsp_byte(&bw, 0x00u);
	pro7_bw_put_rbsp_byte(&bw, 0x01u);
	pro7_bw_put_rbsp_byte(&bw, 0x00u);
	pro7_bw_put_rbsp_byte(&bw, 0x00u);
	pro7_bw_put_rbsp_byte(&bw, 0x03u);
	CHECK(!bw.overflow && bw.len == 5u + 8u, "EPB inserted two 0x03 bytes");
	CHECK(epb_buf[5] == 0x00 && epb_buf[6] == 0x00 && epb_buf[7] == 0x03 && epb_buf[8] == 0x01,
	    "00 00 01 escaped to 00 00 03 01");
	CHECK(epb_buf[9] == 0x00 && epb_buf[10] == 0x00 && epb_buf[11] == 0x03 && epb_buf[12] == 0x03,
	    "00 00 03 escaped to 00 00 03 03");

	/* 2. Test SPS/PPS for PRO 7 540x960 (non-multiple-of-16 width) and 1080x1920 */
	uint8_t sps_pps[128];
	size_t sp_len = 0u;
	struct pro7_h264_ps ps;
	CHECK(pro7_h264_write_sps_pps_annexb(540u, 960u, 30u, sps_pps, sizeof(sps_pps), &sp_len) == PRO7_VC_OK,
	    "540x960 SPS+PPS generated");
	CHECK(pro7_extract_h264_ps(sps_pps, sp_len, &ps) == PRO7_VC_OK, "540x960 SPS+PPS extractable");
	CHECK(sps_pps[ps.sps_off] == 0x67u && sps_pps[ps.sps_off + 1u] == 66u &&
	      sps_pps[ps.sps_off + 2u] == 0xC0u && sps_pps[ps.sps_off + 3u] == 31u,
	    "540x960 SPS is Constrained Baseline L3.1");
	CHECK(sps_pps[ps.pps_off] == 0x68u, "540x960 PPS NAL type 8");

	CHECK(pro7_h264_write_sps_pps_annexb(1080u, 1920u, 30u, sps_pps, sizeof(sps_pps), &sp_len) == PRO7_VC_OK,
	    "1080x1920 SPS+PPS generated");
	CHECK(pro7_extract_h264_ps(sps_pps, sp_len, &ps) == PRO7_VC_OK, "1080x1920 SPS+PPS extractable");
	CHECK(sps_pps[ps.sps_off + 3u] == 40u, "1080x1920 SPS uses Level 4.0");

	/* 3. Encode a full 64x64 NV12 frame to H.264 I-PCM and verify NAL structure & zero false start codes */
	uint8_t nv12[64u * 64u * 3u / 2u];
	uint8_t bgra[64u * 64u * 4u];
	for (size_t i = 0u; i < sizeof(bgra); i += 4u) {
		bgra[i + 0u] = 0x20u; bgra[i + 1u] = 0x80u; bgra[i + 2u] = 0xE0u; bgra[i + 3u] = 0xFFu;
	}
	CHECK(pro7_bgra_to_nv12(bgra, 64u, 64u, 64u * 4u, nv12, sizeof(nv12)), "BGRA->NV12 64x64 OK");
	CHECK(nv12[0] >= 16u && nv12[0] <= 235u, "NV12 Y in video range");
	CHECK(pro7_generate_testbars_nv12(nv12, sizeof(nv12), 64u, 64u, 3u), "testbars NV12 64x64 OK");

	size_t fcap = pro7_h264_ipcm_max_frame_bytes(64u, 64u);
	uint8_t *fbuf = (uint8_t *)malloc(fcap);
	uint8_t *avcc_fbuf = (uint8_t *)malloc(fcap);
	size_t flen = 0u, alen = 0u;
	struct pro7_nal_stats nst;
	CHECK(fbuf != NULL && avcc_fbuf != NULL, "frame scratch allocated");
	CHECK(pro7_h264_encode_ipcm_nv12(nv12, 64u, 64u, 30u, 0u, true, fbuf, fcap, &flen) == PRO7_VC_OK,
	    "64x64 I-PCM frame encoded");
	CHECK(flen > 16u * 384u, "64x64 I-PCM contains all 16 macroblocks");
	CHECK(pro7_annexb_to_avcc(fbuf, flen, true, avcc_fbuf, fcap, &alen, &nst) == PRO7_VC_OK,
	    "64x64 I-PCM Annex-B -> AVCC");
	CHECK(nst.total_nals == 3u && nst.sps_count == 1u && nst.pps_count == 1u &&
	      nst.idr_count == 1u && nst.vcl_nals == 1u,
	    "64x64 I-PCM has exact SPS+PPS+IDR NALs (no false start codes!)");
	CHECK(pro7_vc_get_be32(avcc_fbuf) == alen - 4u && avcc_fbuf[4] == 0x65u,
	    "AVCC payload length prefix matches exact IDR byte count");

	/* Zero-pixel stress test (all 0x00 NV12 -> verifies EPB prevents false start codes!) */
	memset(nv12, 0, sizeof(nv12));
	CHECK(pro7_h264_encode_ipcm_nv12(nv12, 64u, 64u, 30u, 1u, false, fbuf, fcap, &flen) == PRO7_VC_OK,
	    "all-zero 64x64 I-PCM frame encoded");
	CHECK(pro7_annexb_to_avcc(fbuf, flen, true, avcc_fbuf, fcap, &alen, &nst) == PRO7_VC_OK,
	    "all-zero I-PCM parses as exactly 1 IDR NAL (EPB holds!)");
	CHECK(nst.total_nals == 1u && nst.idr_count == 1u, "EPB prevented false start codes in all-0x00 frame");

	free(fbuf);
	free(avcc_fbuf);
}

static void
test_mp4_muxer_and_validator(void)
{
	const uint32_t W = 64u, H = 64u, FPS = 30u, NFRAMES = 5u;
	uint8_t nv12[64u * 64u * 3u / 2u];
	size_t fcap = pro7_h264_ipcm_max_frame_bytes(W, H);
	size_t mp4_cap = 128u * 1024u;
	size_t moov_cap = pro7_mp4_moov_max_bytes(NFRAMES, PRO7_MP4_MAX_AVCC_BYTES);

	uint8_t *fbuf = (uint8_t *)malloc(fcap);
	uint8_t *abuf = (uint8_t *)malloc(fcap);
	uint8_t *mp4_buf = (uint8_t *)calloc(1u, mp4_cap);
	uint8_t *moov_buf = (uint8_t *)malloc(moov_cap);
	struct pro7_mp4_sample samples[16];
	struct mem_writer mw;
	struct pro7_mp4_mux mux;
	struct pro7_mp4_inspect ins;

	mw.buf = mp4_buf;
	mw.cap = mp4_cap;
	mw.max_written = 0u;
	mw.inject_io_err = false;

	CHECK(pro7_mp4_mux_begin(&mux, mem_write_cb, &mw, samples, 16u, W, H, FPS, false, 3800000000ull) == PRO7_VC_OK,
	    "mp4_mux_begin OK");

	for (uint32_t f = 0u; f < NFRAMES; f++) {
		size_t flen = 0u, alen = 0u;
		CHECK(pro7_generate_testbars_nv12(nv12, sizeof(nv12), W, H, f), "gen testbars");
		CHECK(pro7_h264_encode_ipcm_nv12(nv12, W, H, FPS, f, f == 0u, fbuf, fcap, &flen) == PRO7_VC_OK,
		    "encode I-PCM frame");
		if (f == 0u) {
			struct pro7_h264_ps ps;
			uint8_t avcc_rec[PRO7_MP4_MAX_AVCC_BYTES];
			size_t rlen = 0u;
			CHECK(pro7_extract_h264_ps(fbuf, flen, &ps) == PRO7_VC_OK, "extract PS");
			CHECK(pro7_build_avcc_record(fbuf + ps.sps_off, ps.sps_len,
			    fbuf + ps.pps_off, ps.pps_len, avcc_rec, sizeof(avcc_rec), &rlen) == PRO7_VC_OK,
			    "build avcC");
			CHECK(pro7_mp4_mux_set_avcc(&mux, avcc_rec, rlen) == PRO7_VC_OK, "set avcC");
		}
		CHECK(pro7_annexb_to_avcc(fbuf, flen, true, abuf, fcap, &alen, NULL) == PRO7_VC_OK, "to AVCC");
		CHECK(pro7_mp4_mux_write_sample(&mux, abuf, alen, PRO7_MP4_TIMESCALE / FPS, true) == PRO7_VC_OK,
		    "write sample");
	}
	CHECK(pro7_mp4_mux_finish(&mux, moov_buf, moov_cap) == PRO7_VC_OK, "mp4_mux_finish OK");
	CHECK(mw.max_written == (size_t)mux.file_offset, "written bytes == file_offset");

	/* Validate full MP4 box tree */
	CHECK(pro7_mp4_validate_buffer(mp4_buf, mw.max_written, &ins) == PRO7_VC_OK, "MP4 box tree valid");
	CHECK(ins.has_ftyp && ins.has_mdat && ins.has_moov && ins.has_mvhd, "ftyp/mdat/moov/mvhd present");
	CHECK(ins.has_trak && ins.has_tkhd && ins.has_mdia && ins.has_mdhd && ins.has_hdlr, "trak/mdia/hdlr present");
	CHECK(ins.has_minf && ins.has_vmhd && ins.has_dinf && ins.has_stbl, "minf/vmhd/dinf/stbl present");
	CHECK(ins.has_stsd && ins.has_avc1 && ins.has_avcc, "stsd/avc1/avcC present");
	CHECK(ins.has_stts && ins.has_stss && ins.has_stsc && ins.has_stsz && ins.has_stco,
	    "stts/stss/stsc/stsz/stco present");
	CHECK(!ins.has_co64, "32-bit stco used for <4GiB file");
	CHECK(ins.width == W && ins.height == H, "MP4 dimensions match 64x64");
	CHECK(ins.timescale == PRO7_MP4_TIMESCALE, "MP4 timescale == 90000");
	CHECK(ins.sample_count == NFRAMES && ins.sync_count == NFRAMES, "5/5 sync samples");
	CHECK(ins.avcc_profile == MEIZU_H264_PROFILE_BASELINE && ins.avcc_level == 31u, "avcC Baseline L3.1");

	/* Test >4GiB largesize mdat header + co64 promotion in moov */
	uint8_t mdat64[16];
	CHECK(pro7_mp4_format_mdat_hdr(0x100000000ull, mdat64) == PRO7_VC_OK, ">4GiB mdat header OK");
	CHECK(pro7_vc_get_be32(mdat64) == 1u &&
	      pro7_vc_get_be32(mdat64 + 4u) == PRO7_FOURCC('m', 'd', 'a', 't') &&
	      pro7_vc_get_be64(mdat64 + 8u) == 0x100000010ull,
	    "largesize 64-bit mdat header exact");

	struct pro7_mp4_mux mux64 = mux;
	struct pro7_mp4_sample s64 = samples[0];
	s64.offset = 0x100000100ull;
	mux64.samples = &s64;
	mux64.sample_count = 1u;
	size_t moov64_len = 0u;
	CHECK(pro7_mp4_build_moov(&mux64, moov_buf, moov_cap, &moov64_len) == PRO7_VC_OK,
	    "build co64 moov OK");
	bool found_co64 = false;
	for (size_t i = 0u; i + 4u <= moov64_len; i++) {
		if (pro7_vc_get_be32(moov_buf + i) == PRO7_FOURCC('c', 'o', '6', '4')) {
			found_co64 = true;
			break;
		}
	}
	CHECK(found_co64, "co64 box emitted for >4GiB chunk offset");

	/* Negative corrupt-box tests */
	CHECK(pro7_mp4_validate_buffer(mp4_buf, 16u, &ins) == PRO7_VC_ERR_BAD_BOX, "truncated MP4 rejected");
	uint8_t *corrupt = (uint8_t *)malloc(mw.max_written);
	memcpy(corrupt, mp4_buf, mw.max_written);
	corrupt[0] = 0x7Fu; /* corrupt ftyp size beyond buffer */
	CHECK(pro7_mp4_validate_buffer(corrupt, mw.max_written, &ins) == PRO7_VC_ERR_BAD_BOX,
	    "oversized box rejected");
	memcpy(corrupt, mp4_buf, mw.max_written);
	corrupt[4] = 'X'; /* corrupt ftyp fourcc -> missing ftyp */
	CHECK(pro7_mp4_validate_buffer(corrupt, mw.max_written, &ins) == PRO7_VC_ERR_BAD_BOX,
	    "missing ftyp rejected");
	free(corrupt);

	/* I/O error handling */
	mw.inject_io_err = true;
	struct pro7_mp4_mux mux_err;
	CHECK(pro7_mp4_mux_begin(&mux_err, mem_write_cb, &mw, samples, 16u, W, H, FPS, false, 0u) == PRO7_VC_ERR_IO,
	    "write_cb error propagated cleanly");

	free(fbuf);
	free(abuf);
	free(mp4_buf);
	free(moov_buf);
}

static void
test_pro7_540x960_end_to_end_file(void)
{
	/* Verify a real 540x960 PRO 7 portrait MP4 written to a temp file and parsed back */
	const uint32_t W = 540u, H = 960u, FPS = 30u, NFRAMES = 3u;
	char tmpl[] = "/tmp/p7w4_08_e2e_XXXXXX";
	int fd = mkstemp(tmpl);
	CHECK(fd >= 0, "mkstemp created temp file");
	if (fd < 0) {
		return;
	}

	uint64_t nv12_sz = 0u;
	CHECK(pro7_vc_nv12_bytes(W, W, H, &nv12_sz), "540x960 NV12 bytes OK");
	size_t fcap = pro7_h264_ipcm_max_frame_bytes(W, H);
	size_t moov_cap = pro7_mp4_moov_max_bytes(NFRAMES, PRO7_MP4_MAX_AVCC_BYTES);

	uint8_t *nv12 = (uint8_t *)malloc((size_t)nv12_sz);
	uint8_t *fbuf = (uint8_t *)malloc(fcap);
	uint8_t *abuf = (uint8_t *)malloc(fcap);
	uint8_t *moov = (uint8_t *)malloc(moov_cap);
	struct pro7_mp4_sample samples[8];

	/* Reuse mem buffer backed by file write */
	struct { int fd; } fctx = { fd };
	/* Write directly via POSIX lseek/write wrapper */
	size_t total_expected = 0u;
	uint8_t *disk_buf = NULL;

	/* Inline local callback via helper below? Use in-memory + flush to fd for C11 portability */
	size_t mem_cap = (size_t)NFRAMES * fcap + 65536u;
	uint8_t *mem_mp4 = (uint8_t *)calloc(1u, mem_cap);
	struct mem_writer mw = { mem_mp4, mem_cap, 0u, false };
	struct pro7_mp4_mux mux;

	CHECK(pro7_mp4_mux_begin(&mux, mem_write_cb, &mw, samples, 8u, W, H, FPS, false, 0u) == PRO7_VC_OK,
	    "540x960 mux begin");
	for (uint32_t f = 0u; f < NFRAMES; f++) {
		size_t flen = 0u, alen = 0u;
		CHECK(pro7_generate_testbars_nv12(nv12, (size_t)nv12_sz, W, H, f), "540x960 bars");
		CHECK(pro7_h264_encode_ipcm_nv12(nv12, W, H, FPS, f, f == 0u, fbuf, fcap, &flen) == PRO7_VC_OK,
		    "540x960 I-PCM encode");
		if (f == 0u) {
			struct pro7_h264_ps ps;
			uint8_t avcc_rec[PRO7_MP4_MAX_AVCC_BYTES];
			size_t rlen = 0u;
			CHECK(pro7_extract_h264_ps(fbuf, flen, &ps) == PRO7_VC_OK, "540x960 extract PS");
			CHECK(pro7_build_avcc_record(fbuf + ps.sps_off, ps.sps_len,
			    fbuf + ps.pps_off, ps.pps_len, avcc_rec, sizeof(avcc_rec), &rlen) == PRO7_VC_OK,
			    "540x960 build avcC");
			CHECK(pro7_mp4_mux_set_avcc(&mux, avcc_rec, rlen) == PRO7_VC_OK, "540x960 set avcC");
		}
		CHECK(pro7_annexb_to_avcc(fbuf, flen, true, abuf, fcap, &alen, NULL) == PRO7_VC_OK, "540x960 AVCC");
		CHECK(pro7_mp4_mux_write_sample(&mux, abuf, alen, PRO7_MP4_TIMESCALE / FPS, true) == PRO7_VC_OK,
		    "540x960 write sample");
	}
	CHECK(pro7_mp4_mux_finish(&mux, moov, moov_cap) == PRO7_VC_OK, "540x960 mux finish");
	total_expected = mw.max_written;

	/* Write to fd, read back, and validate every box */
	ssize_t wn = write(fctx.fd, mem_mp4, total_expected);
	CHECK(wn == (ssize_t)total_expected, "wrote full 540x960 MP4 to disk");
	CHECK(lseek(fctx.fd, 0, SEEK_SET) == 0, "rewound temp file");
	disk_buf = (uint8_t *)malloc(total_expected);
	ssize_t rn = read(fctx.fd, disk_buf, total_expected);
	CHECK(rn == (ssize_t)total_expected, "read back full 540x960 MP4");

	struct pro7_mp4_inspect ins;
	CHECK(pro7_mp4_validate_buffer(disk_buf, total_expected, &ins) == PRO7_VC_OK,
	    "on-disk 540x960 MP4 valid");
	CHECK(ins.width == 540u && ins.height == 960u && ins.sample_count == NFRAMES,
	    "on-disk MP4 reports 540x960 x 3 frames");
	CHECK(ins.has_ftyp && ins.has_moov && ins.has_avc1 && ins.has_avcc &&
	      ins.has_stsz && ins.has_stco && ins.has_mdat,
	    "on-disk MP4 has all required ISO BMFF boxes");

	close(fd);
	unlink(tmpl);
	free(disk_buf);
	free(mem_mp4);
	free(nv12);
	free(fbuf);
	free(abuf);
	free(moov);
}

int
main(void)
{
	test_abi_and_ioctls();
	test_bootargs_and_process_gate();
	test_caps_profile_and_fallback_policy();
	test_avcc_annexb_conversion();
	test_h264_ipcm_and_epb();
	test_mp4_muxer_and_validator();
	test_pro7_540x960_end_to_end_file();

	printf("test_p7w4_08_vt_screenrec: %d passed, %d failed\n", g_pass, g_fail);
	return (g_fail == 0) ? 0 : 1;
}

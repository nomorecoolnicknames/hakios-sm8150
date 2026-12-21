/*
 * test_f45_07_vt_e2e.c -- Comprehensive Host C11 ASan + UBSan End-to-End Test Suite
 * for Round F45-07 (SM8150 Venus Hardware VideoToolbox & vayu_screenrec on iOS 27).
 *
 * Compiles & passes with ZERO warnings under BOTH GCC and Clang:
 *   gcc -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wshadow -fsanitize=address,undefined \
 *       -I . -I ../../f40-work/n03_venus_hw_vt -I ../../f40-work/n01_i27_replay_mux \
 *       -I ../../f44-work/f44_09_i27_vt_and_calm \
 *       test_f45_07_vt_e2e.c ../../f40-work/n03_venus_hw_vt/venus_vt_conv.c -o test_f45_07_gcc
 *
 *   python-zig cc -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wshadow -fsanitize=address,undefined \
 *       -I . -I ../../f40-work/n03_venus_hw_vt -I ../../f40-work/n01_i27_replay_mux \
 *       -I ../../f44-work/f44_09_i27_vt_and_calm \
 *       test_f45_07_vt_e2e.c ../../f40-work/n03_venus_hw_vt/venus_vt_conv.c -o test_f45_07_clang
 *
 * SPDX-License-Identifier: MIT
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "vayu_venus_ioctl.h"
#include "venus_vt_conv.h"
#include "vayu_venus_vt_f44_logic.h"
#include "vayu_venus_vt_e2e.h"
#include "vayu_mp4_mux.h"

static uint64_t g_pass = 0u;
static uint64_t g_fail = 0u;

#define CHECK(cond) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

/* ---- 1. Kernel <-> Userland ABI & Portrait/Landscape Dimension Validation --------------------- */

static void
test_abi_and_dimensions(void)
{
	CHECK(sizeof(struct vayu_venus_caps) == 128u);
	CHECK(sizeof(struct vayu_venus_session_cfg) == 64u);
	CHECK(sizeof(struct vayu_venus_frame) == 80u);
	CHECK(sizeof(struct vayu_venus_session_ctl) == 16u);
	CHECK(offsetof(struct vayu_venus_frame, pts_us) == 16u);
	CHECK(offsetof(struct vayu_venus_frame, in_ptr) == 24u);
	CHECK(offsetof(struct vayu_venus_frame, out_ptr) == 40u);
	CHECK(offsetof(struct vayu_venus_frame, out_height) == 76u);

	CHECK(VAYU_VENUS_IOC_GET_CAPS == 0x40805601u);
	CHECK(VAYU_VENUS_IOC_SESSION_OPEN == 0xc0405602u);
	CHECK(VAYU_VENUS_IOC_SESSION_CLOSE == 0xc0105603u);
	CHECK(VAYU_VENUS_IOC_PROCESS_FRAME == 0xc0505604u);
	CHECK(VAYU_VENUS_IOC_FLUSH == 0xc0105605u);
	CHECK(VAYU_VENUS_IOC_RESET == 0x20005606u);

	/* POCO X3 Pro portrait & landscape targets */
	CHECK(vayu_venus_e2e_dims_ok(540u, 1200u, 0u, 0u, 0u));
	CHECK(vayu_venus_e2e_dims_ok(720u, 1600u, 0u, 0u, 0u));
	CHECK(vayu_venus_e2e_dims_ok(1080u, 1920u, 0u, 0u, 0u));
	CHECK(vayu_venus_e2e_dims_ok(1080u, 2400u, 0u, 0u, 0u));
	CHECK(vayu_venus_e2e_dims_ok(1280u, 720u, 0u, 0u, 0u));
	CHECK(vayu_venus_e2e_dims_ok(1920u, 1080u, 0u, 0u, 0u));

	/* Reject odd, too-small, oversized, or exceeding pixel budget */
	CHECK(!vayu_venus_e2e_dims_ok(541u, 1200u, 0u, 0u, 0u));
	CHECK(!vayu_venus_e2e_dims_ok(540u, 1201u, 0u, 0u, 0u));
	CHECK(!vayu_venus_e2e_dims_ok(64u, 1200u, 0u, 0u, 0u));
	CHECK(!vayu_venus_e2e_dims_ok(1920u, 2400u, 0u, 0u, 0u)); /* 4.6 MP > 2.59 MP Phase-1 budget */
	CHECK(!vayu_venus_e2e_dims_ok(1080u, 2402u, 0u, 0u, 0u));
}

/* ---- 2. Registration Gating (vayu_venus_vt=0/1/2) & Timing Preservation ----------------------- */

static void
test_registration_and_timing(void)
{
	uint32_t both = VAYU_VENUS_CODEC_HEVC | VAYU_VENUS_CODEC_H264;

	/* Mode 0 & Mode 1 MUST NOT register HW encoders in VTCopyVideoEncoderList */
	CHECK(!vayu_venus_e2e_should_register_hw(0u, true, both, VAYU_VENUS_CODEC_HEVC));
	CHECK(!vayu_venus_e2e_should_register_hw(0u, true, both, VAYU_VENUS_CODEC_H264));
	CHECK(!vayu_venus_e2e_should_register_hw(1u, true, both, VAYU_VENUS_CODEC_HEVC));
	CHECK(!vayu_venus_e2e_should_register_hw(1u, true, both, VAYU_VENUS_CODEC_H264));

	/* Mode 2 with HW unavailable MUST NOT register HW encoders */
	CHECK(!vayu_venus_e2e_should_register_hw(2u, false, both, VAYU_VENUS_CODEC_HEVC));
	CHECK(!vayu_venus_e2e_should_register_hw(2u, false, both, VAYU_VENUS_CODEC_H264));

	/* Mode 2 + READY registers advertised codecs only */
	CHECK(vayu_venus_e2e_should_register_hw(2u, true, both, VAYU_VENUS_CODEC_HEVC));
	CHECK(vayu_venus_e2e_should_register_hw(2u, true, both, VAYU_VENUS_CODEC_H264));
	CHECK(vayu_venus_e2e_should_register_hw(2u, true, VAYU_VENUS_CODEC_HEVC, VAYU_VENUS_CODEC_HEVC));
	CHECK(!vayu_venus_e2e_should_register_hw(2u, true, VAYU_VENUS_CODEC_HEVC, VAYU_VENUS_CODEC_H264));

	/* Exact CMTime PTS + duration preservation */
	struct vayu_venus_e2e_timing t1 = vayu_venus_e2e_plan_timing(
	    90000, 90000, true, 3000, 90000, true, 30u, 30u);
	CHECK(t1.pts_val == 90000 && t1.pts_scale == 90000);
	CHECK(t1.dur_val == 3000 && t1.dur_scale == 90000);
	CHECK(t1.pts_us == 1000000ull);

	/* Invalid duration falls back to 1/fps while preserving valid PTS */
	struct vayu_venus_e2e_timing t2 = vayu_venus_e2e_plan_timing(
	    300, 600, true, 0, 0, false, 15u, 60u);
	CHECK(t2.pts_val == 300 && t2.pts_scale == 600 && t2.pts_us == 500000ull);
	CHECK(t2.dur_val == 1 && t2.dur_scale == 60);

	/* Invalid/negative PTS falls back cleanly to monotonic frame_index/fps */
	struct vayu_venus_e2e_timing t3 = vayu_venus_e2e_plan_timing(
	    -1, 90000, true, -5, 90000, true, 10u, 25u);
	CHECK(t3.pts_us == 400000ull && t3.pts_val == 400000 && t3.pts_scale == 1000000);
	CHECK(t3.dur_val == 1 && t3.dur_scale == 25);
}

/* ---- 3. 32BGRA -> NV12 Conversion Accuracy & Bounds ------------------------------------------- */

static void
test_bgra_to_nv12(void)
{
	const uint32_t w = 16u, h = 16u, stride = 80u; /* padded stride > w*4 (64) */
	uint8_t bgra[16u * 80u];
	uint8_t nv12[16u * 16u * 3u / 2u];
	size_t out_n = 0u;

	/* Pure white BGRA (255,255,255,255) -> video range Y=235, U=128, V=128 */
	memset(bgra, 0xaa, sizeof(bgra));
	for (uint32_t r = 0u; r < h; r++) {
		for (uint32_t c = 0u; c < w; c++) {
			uint8_t *p = bgra + r * stride + c * 4u;
			p[0] = 255u; p[1] = 255u; p[2] = 255u; p[3] = 255u;
		}
	}
	CHECK(venus_e2e_bgra_to_nv12(bgra, w, h, stride, false, nv12, sizeof(nv12), &out_n));
	CHECK(out_n == sizeof(nv12));
	CHECK(nv12[0] == 235u && nv12[w * h - 1u] == 235u);
	CHECK(nv12[w * h] == 128u && nv12[w * h + 1u] == 128u);

	/* Pure white -> full range Y=255, U=128, V=128 */
	CHECK(venus_e2e_bgra_to_nv12(bgra, w, h, stride, true, nv12, sizeof(nv12), &out_n));
	CHECK(nv12[0] == 255u && nv12[w * h] == 128u && nv12[w * h + 1u] == 128u);

	/* Pure black BGRA (0,0,0,255) -> video range Y=16, U=128, V=128 */
	for (uint32_t r = 0u; r < h; r++) {
		for (uint32_t c = 0u; c < w; c++) {
			uint8_t *p = bgra + r * stride + c * 4u;
			p[0] = 0u; p[1] = 0u; p[2] = 0u; p[3] = 255u;
		}
	}
	CHECK(venus_e2e_bgra_to_nv12(bgra, w, h, stride, false, nv12, sizeof(nv12), &out_n));
	CHECK(nv12[0] == 16u && nv12[w * h] == 128u && nv12[w * h + 1u] == 128u);

	/* Pure red BGRA (B=0, G=0, R=255, A=255) -> V > 200, U < 100 */
	for (uint32_t r = 0u; r < h; r++) {
		for (uint32_t c = 0u; c < w; c++) {
			uint8_t *p = bgra + r * stride + c * 4u;
			p[0] = 0u; p[1] = 0u; p[2] = 255u; p[3] = 255u;
		}
	}
	CHECK(venus_e2e_bgra_to_nv12(bgra, w, h, stride, false, nv12, sizeof(nv12), &out_n));
	CHECK(nv12[0] >= 75u && nv12[0] <= 90u);
	CHECK(nv12[w * h + 0u] < 100u); /* U (Cb) */
	CHECK(nv12[w * h + 1u] > 230u); /* V (Cr) */

	/* Reject invalid params: odd dims, small stride, tiny dst */
	CHECK(!venus_e2e_bgra_to_nv12(NULL, w, h, stride, false, nv12, sizeof(nv12), &out_n));
	CHECK(!venus_e2e_bgra_to_nv12(bgra, 15u, h, stride, false, nv12, sizeof(nv12), &out_n));
	CHECK(!venus_e2e_bgra_to_nv12(bgra, w, h, w * 4u - 1u, false, nv12, sizeof(nv12), &out_n));
	CHECK(!venus_e2e_bgra_to_nv12(bgra, w, h, stride, false, nv12, sizeof(nv12) - 1u, &out_n));
}

/* ---- 4. Kernel Multi-Buffer FTB Ring Tracker (Zero Double-Ownership) -------------------------- */

static void
test_ftb_ring_tracker(void)
{
	struct vayu_venus_e2e_ftb_tracker tr;

	vayu_venus_e2e_ftb_reset(&tr, 4u);
	for (uint32_t i = 0u; i < 4u; i++) {
		CHECK(vayu_venus_e2e_ftb_queue(&tr, i));
	}
	CHECK(tr.fw_queued_count == 4u);
	/* Double-queuing an already-owned buffer MUST fail */
	CHECK(!vayu_venus_e2e_ftb_queue(&tr, 0u));
	CHECK(!vayu_venus_e2e_ftb_queue(&tr, 4u)); /* OOB */

	/* Simulate 200 frames returning out-of-order and re-queuing strictly the returned slot */
	for (uint32_t f = 0u; f < 200u; f++) {
		uint32_t slot = (f * 3u + 1u) % 4u;
		CHECK(vayu_venus_e2e_ftb_complete(&tr, slot));
		CHECK(tr.fw_queued_count == 3u);
		CHECK(!vayu_venus_e2e_ftb_complete(&tr, slot)); /* double-complete rejected */
		CHECK(vayu_venus_e2e_ftb_queue(&tr, slot));
		CHECK(tr.fw_queued_count == 4u);
	}
}

/* ---- 5. Mock /dev/vayu-venus Device Simulator (Multi-Session + Pool + Fault + ES/MP4 E2E) ----- */

/* Realistic H.264 & HEVC Annex-B parameter sets (including EPB 00 00 03 inside SPS) */
static const uint8_t k_h264_sps[] = {
	0x67, 0x64, 0x00, 0x2a, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27, 0xe5, 0xc0, 0x44, 0x00, 0x00, 0x03, 0x00, 0x04
};
static const uint8_t k_h264_pps[] = {
	0x68, 0xeb, 0xe3, 0xcb, 0x22, 0xc0
};
static const uint8_t k_hevc_vps[] = {
	0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0xb0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x99, 0xac, 0x09
};
static const uint8_t k_hevc_sps[] = {
	0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0xb0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x99, 0xa0, 0x03, 0xc0, 0x80, 0x10, 0xe5, 0x96
};
static const uint8_t k_hevc_pps[] = {
	0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40
};

struct mock_venus_dev {
	bool ready;
	int inject_open_err;
	int inject_frame_err;
	int inject_flush_err;
	bool buggy_fw_stale_kf_flag; /* simulates firmware setting KEYFRAME flag on a P-frame! */
	bool emit_csd_only_first;     /* simulates firmware emitting VPS/SPS/PPS before first slice */
	int open_fds;
	int next_fd;
	bool session_active;
	uint32_t active_sid;
	struct vayu_venus_session_cfg active_cfg;
	struct vayu_venus_pool pool;
	struct vayu_venus_e2e_ftb_tracker ftb;
	uint32_t frame_num;
	uint32_t sessions_opened;
	uint32_t sessions_closed;
	uint32_t flushes_done;
};

static size_t
append_nal4(uint8_t *dst, size_t cap, size_t pos, const uint8_t *nal, size_t len)
{
	if (pos + 4u + len > cap) {
		return 0u;
	}
	dst[pos + 0u] = 0x00u;
	dst[pos + 1u] = 0x00u;
	dst[pos + 2u] = 0x00u;
	dst[pos + 3u] = 0x01u;
	memcpy(dst + pos + 4u, nal, len);
	return pos + 4u + len;
}

static int
mock_open(const char *path, int flags, void *ctx)
{
	struct mock_venus_dev *d = (struct mock_venus_dev *)ctx;
	(void)flags;
	if (strcmp(path, VAYU_VENUS_DEV_PATH) != 0) {
		errno = ENOENT;
		return -1;
	}
	if (!d->ready) {
		errno = ENODEV;
		return -1;
	}
	d->open_fds++;
	return ++d->next_fd;
}

static int
mock_close(int fd, void *ctx)
{
	struct mock_venus_dev *d = (struct mock_venus_dev *)ctx;
	if (fd < 0) {
		errno = EBADF;
		return -1;
	}
	if (d->open_fds > 0) {
		d->open_fds--;
	}
	return 0;
}

static int
mock_ioctl(int fd, unsigned long req, void *arg, void *ctx)
{
	struct mock_venus_dev *d = (struct mock_venus_dev *)ctx;
	(void)fd;

	if (req == (unsigned long)VAYU_VENUS_IOC_GET_CAPS) {
		struct vayu_venus_caps *c = (struct vayu_venus_caps *)arg;
		memset(c, 0, sizeof(*c));
		c->magic = VAYU_VENUS_MAGIC;
		c->abi_version = VAYU_VENUS_ABI_VER;
		c->state = d->ready ? VAYU_VENUS_STATE_READY : VAYU_VENUS_STATE_FAULT;
		c->codecs = VAYU_VENUS_CODEC_H264 | VAYU_VENUS_CODEC_HEVC;
		c->dirs = VAYU_VENUS_DIR_ENC | VAYU_VENUS_DIR_DEC;
		c->pixfmts = VAYU_VENUS_PIXFMT_NV12;
		c->flags = VAYU_VENUS_CAP_POLL_ONLY | VAYU_VENUS_CAP_ANNEXB;
		c->max_width = VAYU_VENUS_E2E_MAX_WIDTH;
		c->max_height = VAYU_VENUS_E2E_MAX_HEIGHT;
		c->max_sessions = 1u;
		c->pool_bytes = (uint32_t)d->pool.capacity;
		c->hw_version = 0x05010000u;
		c->active_sessions = d->session_active ? 1u : 0u;
		snprintf(c->fw_version, sizeof(c->fw_version), "VIDEO.VE.5.4-00051-SM8150");
		return 0;
	}

	if (req == (unsigned long)VAYU_VENUS_IOC_SESSION_OPEN) {
		struct vayu_venus_session_cfg *cfg = (struct vayu_venus_session_cfg *)arg;
		if (d->inject_open_err != 0) {
			errno = d->inject_open_err;
			return -1;
		}
		if (d->session_active) {
			errno = EBUSY;
			return -1;
		}
		if (!vayu_venus_e2e_dims_ok(cfg->width, cfg->height, 0u, 0u, 0u)) {
			errno = EINVAL;
			return -1;
		}
		vayu_venus_pool_reset(&d->pool);
		uint32_t io = 0u;
		uint64_t kv = 0u;
		/* Allocate input + 4 output + internal scratch from pool */
		if (!vayu_venus_pool_alloc(&d->pool, 4u * 1024u * 1024u, 4096u, &io, &kv) ||
		    !vayu_venus_pool_alloc(&d->pool, 4u * 1024u * 1024u, 4096u, &io, &kv) ||
		    !vayu_venus_pool_alloc(&d->pool, 8u * 1024u * 1024u, 4096u, &io, &kv)) {
			errno = ENOMEM;
			return -1;
		}
		vayu_venus_e2e_ftb_reset(&d->ftb, 4u);
		d->session_active = true;
		d->active_sid = 0x5e551001u + d->sessions_opened;
		cfg->session_id = d->active_sid;
		cfg->out_min_buf_bytes = 512u * 1024u;
		d->active_cfg = *cfg;
		d->frame_num = 0u;
		d->sessions_opened++;
		return 0;
	}

	if (req == (unsigned long)VAYU_VENUS_IOC_PROCESS_FRAME) {
		struct vayu_venus_frame *f = (struct vayu_venus_frame *)arg;
		if (d->inject_frame_err != 0) {
			errno = d->inject_frame_err;
			return -1;
		}
		if (!d->session_active || f->session_id != d->active_sid) {
			errno = ENODEV;
			return -1;
		}
		if (!d->ftb.primed) {
			for (uint32_t oi = 0u; oi < d->ftb.count; oi++) {
				if (!vayu_venus_e2e_ftb_queue(&d->ftb, oi)) {
					errno = EIO;
					return -1;
				}
			}
			d->ftb.primed = true;
		}
		uint32_t ret_slot = d->frame_num % d->ftb.count;
		if (!vayu_venus_e2e_ftb_complete(&d->ftb, ret_slot)) {
			errno = EIO;
			return -1;
		}

		uint32_t in_flags = f->flags;
		f->flags = 0u; /* F45-07 kernel fix: clear input request flags first */

		bool is_idr = (d->frame_num == 0u) || ((in_flags & VAYU_VENUS_FRAME_KEYFRAME) != 0u);
		uint8_t *out = (uint8_t *)(uintptr_t)f->out_ptr;
		size_t pos = 0u;
		uint8_t slice[32];

		if (d->emit_csd_only_first && d->frame_num == 0u) {
			if (d->active_cfg.codec == VAYU_VENUS_CODEC_HEVC) {
				pos = append_nal4(out, f->out_capacity, pos, k_hevc_vps, sizeof(k_hevc_vps));
				pos = append_nal4(out, f->out_capacity, pos, k_hevc_sps, sizeof(k_hevc_sps));
				pos = append_nal4(out, f->out_capacity, pos, k_hevc_pps, sizeof(k_hevc_pps));
			} else {
				pos = append_nal4(out, f->out_capacity, pos, k_h264_sps, sizeof(k_h264_sps));
				pos = append_nal4(out, f->out_capacity, pos, k_h264_pps, sizeof(k_h264_pps));
			}
			f->flags |= VAYU_VENUS_FRAME_CSD;
		} else if (d->active_cfg.codec == VAYU_VENUS_CODEC_HEVC) {
			if (is_idr) {
				pos = append_nal4(out, f->out_capacity, pos, k_hevc_vps, sizeof(k_hevc_vps));
				pos = append_nal4(out, f->out_capacity, pos, k_hevc_sps, sizeof(k_hevc_sps));
				pos = append_nal4(out, f->out_capacity, pos, k_hevc_pps, sizeof(k_hevc_pps));
				/* HEVC IDR_W_RADL (type 19 -> (19 << 1) = 0x26, 0x01) */
				slice[0] = 0x26u;
				slice[1] = 0x01u;
				f->flags |= VAYU_VENUS_FRAME_KEYFRAME | VAYU_VENUS_FRAME_CSD;
			} else {
				/* HEVC TRAIL_R (type 1 -> (1 << 1) = 0x02, 0x01) */
				slice[0] = 0x02u;
				slice[1] = 0x01u;
				if (d->buggy_fw_stale_kf_flag) {
					f->flags |= VAYU_VENUS_FRAME_KEYFRAME;
				}
			}
			for (size_t k = 2u; k < sizeof(slice); k++) {
				slice[k] = (uint8_t)((d->frame_num + k) ^ 0x5au);
			}
			pos = append_nal4(out, f->out_capacity, pos, slice, sizeof(slice));
		} else {
			if (is_idr) {
				pos = append_nal4(out, f->out_capacity, pos, k_h264_sps, sizeof(k_h264_sps));
				pos = append_nal4(out, f->out_capacity, pos, k_h264_pps, sizeof(k_h264_pps));
				slice[0] = 0x65u; /* H.264 IDR (type 5) */
				f->flags |= VAYU_VENUS_FRAME_KEYFRAME | VAYU_VENUS_FRAME_CSD;
			} else {
				slice[0] = 0x41u; /* H.264 non-IDR slice (type 1) */
				if (d->buggy_fw_stale_kf_flag) {
					f->flags |= VAYU_VENUS_FRAME_KEYFRAME;
				}
			}
			for (size_t k = 1u; k < sizeof(slice); k++) {
				slice[k] = (uint8_t)((d->frame_num + k) ^ 0x3cu);
			}
			pos = append_nal4(out, f->out_capacity, pos, slice, sizeof(slice));
		}

		if (pos == 0u) {
			errno = ENOSPC;
			return -1;
		}
		/* Re-queue exact returned FTB slot */
		if (!vayu_venus_e2e_ftb_queue(&d->ftb, ret_slot)) {
			errno = EIO;
			return -1;
		}
		f->out_bytes = (uint32_t)pos;
		f->out_width = d->active_cfg.width;
		f->out_height = d->active_cfg.height;
		d->frame_num++;
		return 0;
	}

	if (req == (unsigned long)VAYU_VENUS_IOC_FLUSH) {
		struct vayu_venus_session_ctl *ctl = (struct vayu_venus_session_ctl *)arg;
		if (d->inject_flush_err != 0) {
			errno = d->inject_flush_err;
			return -1;
		}
		if (!d->session_active || ctl->session_id != d->active_sid) {
			errno = ENODEV;
			return -1;
		}
		vayu_venus_e2e_ftb_reset(&d->ftb, 4u);
		d->flushes_done++;
		return 0;
	}

	if (req == (unsigned long)VAYU_VENUS_IOC_SESSION_CLOSE) {
		struct vayu_venus_session_ctl *ctl = (struct vayu_venus_session_ctl *)arg;
		if (!d->session_active || ctl->session_id != d->active_sid) {
			errno = ENODEV;
			return -1;
		}
		d->session_active = false;
		d->active_sid = 0u;
		vayu_venus_pool_reset(&d->pool);
		vayu_venus_e2e_ftb_reset(&d->ftb, 4u);
		d->sessions_closed++;
		return 0;
	}

	errno = ENOTTY;
	return -1;
}

static void
test_e2e_es_and_mp4_mux(uint32_t codec_ioctl, uint32_t width, uint32_t height, bool buggy_kf_flag)
{
	struct mock_venus_dev dev;
	struct vayu_vt_ioctl_ops ops;
	struct vayu_vt_encoder_core core;
	struct vayu_mp4_mux mux;
	char mp4_path[128];
	uint64_t nv12_sz = 0u;
	int err = 0;

	memset(&dev, 0, sizeof(dev));
	dev.ready = true;
	dev.buggy_fw_stale_kf_flag = buggy_kf_flag;
	vayu_venus_pool_init(&dev.pool, 0x10000000ull, 0x25b00000u, 64u * 1024u * 1024u);

	ops.open_dev = mock_open;
	ops.ioctl_dev = mock_ioctl;
	ops.close_dev = mock_close;
	ops.ctx = &dev;

	vayu_vt_core_init(&core, codec_ioctl);
	core.max_keyframe_interval = 10u; /* IDR at frames 0, 10, 20 */
	CHECK(vayu_vt_core_begin_session(&core, &ops, width, height, 30u, 6000000u, &err));
	CHECK(err == 0 && dev.open_fds == 1);

	CHECK(vayu_venus_nv12_bytes(width, width, height, height, &nv12_sz));
	uint8_t *nv12 = (uint8_t *)calloc(1u, (size_t)nv12_sz);
	uint8_t *annexb = (uint8_t *)calloc(1u, 64u * 1024u);
	uint8_t *vcl_avcc = (uint8_t *)calloc(1u, 64u * 1024u);
	CHECK(nv12 != NULL && annexb != NULL && vcl_avcc != NULL);

	snprintf(mp4_path, sizeof(mp4_path), "/tmp/f45_07_test_%s_%ux%u_%d.mp4",
	    codec_ioctl == VAYU_VENUS_CODEC_HEVC ? "hevc" : "h264", width, height, (int)getpid());
	unlink(mp4_path);

	uint32_t fourcc = (codec_ioctl == VAYU_VENUS_CODEC_HEVC) ?
	    VAYU_MP4_CODEC_HVC1 : VAYU_MP4_CODEC_AVC1;
	memset(&mux, 0, sizeof(mux));
	mux.fd = -1;
	CHECK(vayu_mp4_mux_open_path(&mux, mp4_path, fourcc, width, height, false, 3800000000ull) ==
	    VAYU_MP4_OK);

	bool cfg_set = false;
	for (uint32_t i = 0u; i < 30u; i++) {
		struct vayu_venus_frame fr;
		struct venus_e2e_sample_stats vst;
		size_t vcl_len = 0u;
		bool has_idr = false;

		/* First invoke core submit (using dummy scan=false to get raw Annex-B, then classify!) */
		CHECK(vayu_vt_core_submit_frame(&core, &ops,
		    (uint64_t)(uintptr_t)nv12, (uint32_t)nv12_sz, width,
		    (uint64_t)(uintptr_t)annexb, 64u * 1024u,
		    (uint64_t)i * 33333ull, false, 0u, false, false, &fr, &err));

		CHECK(venus_e2e_annexb_to_avcc_vcl(annexb, fr.out_bytes, codec_ioctl,
		    vcl_avcc, 64u * 1024u, &vcl_len, &vst) == VENUS_CONV_OK);
		CHECK(vst.vcl_nals == 1u && vcl_len > 4u);

		if (codec_ioctl == VAYU_VENUS_CODEC_HEVC) {
			struct venus_hevc_ps ps;
			CHECK(venus_conv_extract_hevc_ps(annexb, fr.out_bytes, &ps) == VENUS_CONV_OK);
			has_idr = ps.has_idr;
			if (!cfg_set && ps.has_vps && ps.has_sps && ps.has_pps) {
				uint8_t hvcc[512];
				size_t hvcc_len = 0u;
				CHECK(venus_e2e_build_hvcc_config(
				    annexb + ps.vps.offset, ps.vps.length,
				    annexb + ps.sps.offset, ps.sps.length,
				    annexb + ps.pps.offset, ps.pps.length,
				    hvcc, sizeof(hvcc), &hvcc_len) == VENUS_CONV_OK);
				CHECK(hvcc_len > 23u && hvcc[0] == 1u && hvcc[22] == 3u);
				/* Verify PTL extracted from SPS RBSP (EPB stripped: level_idc=153 -> 0x99) */
				CHECK(hvcc[12] == 0x99u);
				CHECK(vayu_mp4_mux_set_config(&mux, hvcc, hvcc_len) == VAYU_MP4_OK);
				cfg_set = true;
			}
			/* On keyframes, VPS+SPS+PPS (3 PS NALs) MUST be stripped from VCL sample payload */
			if (i % 10u == 0u) {
				CHECK(vst.ps_nals == 3u && has_idr);
			} else {
				CHECK(vst.ps_nals == 0u && !has_idr);
			}
		} else {
			struct venus_h264_ps ps;
			CHECK(venus_conv_extract_h264_ps(annexb, fr.out_bytes, &ps) == VENUS_CONV_OK);
			has_idr = ps.has_idr;
			if (!cfg_set && ps.has_sps && ps.has_pps) {
				uint8_t avcc_cfg[512];
				size_t avcc_cfg_len = 0u;
				CHECK(venus_e2e_build_avcc_config(
				    annexb + ps.sps.offset, ps.sps.length,
				    annexb + ps.pps.offset, ps.pps.length,
				    avcc_cfg, sizeof(avcc_cfg), &avcc_cfg_len) == VENUS_CONV_OK);
				CHECK(avcc_cfg_len == 11u + ps.sps.length + ps.pps.length);
				CHECK(avcc_cfg[0] == 1u && avcc_cfg[1] == 0x64u && avcc_cfg[3] == 0x2au);
				CHECK(vayu_mp4_mux_set_config(&mux, avcc_cfg, avcc_cfg_len) == VAYU_MP4_OK);
				cfg_set = true;
			}
			if (i % 10u == 0u) {
				CHECK(vst.ps_nals == 2u && has_idr);
			} else {
				CHECK(vst.ps_nals == 0u && !has_idr);
			}
		}

		/* Bitstream ground truth MUST override buggy firmware stale KEYFRAME flag! */
		struct vayu_vt_sync_decision sdec = vayu_venus_vt_classify_sync(fr.flags, has_idr, true);
		if (i % 10u == 0u) {
			CHECK(sdec.is_keyframe && !sdec.attach_not_sync_true && sdec.attach_depends_on_others_false);
		} else {
			CHECK(!sdec.is_keyframe && sdec.attach_not_sync_true);
		}

		CHECK(vayu_mp4_mux_write_sample(&mux, vcl_avcc, vcl_len,
		    (int64_t)i * 3000, (int64_t)i * 3000, 3000u, sdec.is_keyframe) == VAYU_MP4_OK);
	}

	CHECK(cfg_set);
	CHECK(vayu_vt_core_flush(&core, &ops, &err) && err == 0);
	vayu_vt_core_end_session(&core, &ops);
	CHECK(dev.open_fds == 0 && !dev.session_active && dev.sessions_closed == 1u);

	CHECK(vayu_mp4_mux_finish(&mux) == VAYU_MP4_OK);

	/* Read back and recursively validate every ISO BMFF atom */
	int mfd = open(mp4_path, O_RDONLY);
	CHECK(mfd >= 0);
	struct stat st;
	CHECK(fstat(mfd, &st) == 0 && st.st_size > 200);
	uint8_t *mbuf = (uint8_t *)malloc((size_t)st.st_size);
	CHECK(mbuf != NULL && read(mfd, mbuf, (size_t)st.st_size) == st.st_size);
	close(mfd);
	unlink(mp4_path);

	struct vayu_mp4_validate_info info;
	CHECK(vayu_mp4_validate_boxes_ex(mbuf, (size_t)st.st_size, &info, true) == VAYU_MP4_OK);
	CHECK(info.codec_fourcc == fourcc);
	CHECK(info.width == width && info.height == height);
	CHECK(info.sample_count == 30u && info.sync_count == 3u); /* frames 0, 10, 20 */
	if (codec_ioctl == VAYU_VENUS_CODEC_HEVC) {
		CHECK(info.has_hvcc && !info.has_avcc);
	} else {
		CHECK(info.has_avcc && !info.has_hvcc);
	}

	free(mbuf);
	free(nv12);
	free(annexb);
	free(vcl_avcc);
}

/* ---- 6. CSD-Only Packet Handling, Multi-Session Reuse & Fault/Fallback Zero-FD-Leak Tests ----- */

static void
test_csd_multisession_and_fallbacks(void)
{
	struct mock_venus_dev dev;
	struct vayu_vt_ioctl_ops ops;
	struct vayu_vt_encoder_core core;
	int err = 0;

	/* 6A. CSD-only Annex-B packet yields vcl_nals==0, has_csd==true, out_len==0 */
	{
		uint8_t csd[256];
		uint8_t out[256];
		size_t pos = 0u, out_len = 99u;
		struct venus_e2e_sample_stats st;

		pos = append_nal4(csd, sizeof(csd), pos, k_hevc_vps, sizeof(k_hevc_vps));
		pos = append_nal4(csd, sizeof(csd), pos, k_hevc_sps, sizeof(k_hevc_sps));
		pos = append_nal4(csd, sizeof(csd), pos, k_hevc_pps, sizeof(k_hevc_pps));
		CHECK(venus_e2e_annexb_to_avcc_vcl(csd, pos, VAYU_VENUS_CODEC_HEVC,
		    out, sizeof(out), &out_len, &st) == VENUS_CONV_OK);
		CHECK(out_len == 0u && st.vcl_nals == 0u && st.ps_nals == 3u && st.has_csd && !st.has_idr);
	}

	/* 6B. Multi-session reuse (5 consecutive sessions: pool reset, FTB reset, zero fd leaks) */
	memset(&dev, 0, sizeof(dev));
	dev.ready = true;
	vayu_venus_pool_init(&dev.pool, 0x10000000ull, 0x25b00000u, 32u * 1024u * 1024u);
	ops.open_dev = mock_open;
	ops.ioctl_dev = mock_ioctl;
	ops.close_dev = mock_close;
	ops.ctx = &dev;

	uint8_t *nv12 = (uint8_t *)calloc(1u, 540u * 1200u * 3u / 2u);
	uint8_t *annexb = (uint8_t *)calloc(1u, 64u * 1024u);
	CHECK(nv12 != NULL && annexb != NULL);

	for (uint32_t s = 0u; s < 5u; s++) {
		uint32_t codec = (s & 1u) ? VAYU_VENUS_CODEC_H264 : VAYU_VENUS_CODEC_HEVC;
		vayu_vt_core_init(&core, codec);
		CHECK(vayu_vt_core_begin_session(&core, &ops, 540u, 1200u, 30u, 4000000u, &err));
		CHECK(dev.open_fds == 1);
		for (uint32_t f = 0u; f < 10u; f++) {
			struct vayu_venus_frame fr;
			CHECK(vayu_vt_core_submit_frame(&core, &ops,
			    (uint64_t)(uintptr_t)nv12, 540u * 1200u * 3u / 2u, 540u,
			    (uint64_t)(uintptr_t)annexb, 64u * 1024u,
			    (uint64_t)f * 33333ull, false, 0u, f == 0u, true, &fr, &err));
		}
		CHECK(vayu_vt_core_flush(&core, &ops, &err));
		vayu_vt_core_end_session(&core, &ops);
		vayu_vt_core_end_session(&core, &ops); /* idempotent double-close */
		CHECK(dev.open_fds == 0);
	}
	CHECK(dev.sessions_opened == 5u && dev.sessions_closed == 5u && dev.flushes_done == 5u);

	/* 6C. Transient EBUSY: falls back without latching sticky SW fallback, zero fd leak */
	dev.inject_open_err = EBUSY;
	vayu_vt_core_init(&core, VAYU_VENUS_CODEC_HEVC);
	CHECK(!vayu_vt_core_begin_session(&core, &ops, 540u, 1200u, 30u, 4000000u, &err));
	CHECK(err == EBUSY && !core.fallback_latched && dev.open_fds == 0);
	CHECK(vayu_venus_vt_decide_fallback(err, VAYU_VENUS_CODEC_HEVC, true) == VAYU_VT_FB_USE_VCPHEVC);

	/* 6D. Fatal ETIMEDOUT mid-stream: latches sticky SW fallback, closes fd cleanly */
	dev.inject_open_err = 0;
	CHECK(vayu_vt_core_begin_session(&core, &ops, 540u, 1200u, 30u, 4000000u, &err));
	dev.inject_frame_err = ETIMEDOUT;
	CHECK(!vayu_vt_core_submit_frame(&core, &ops,
	    (uint64_t)(uintptr_t)nv12, 540u * 1200u * 3u / 2u, 540u,
	    (uint64_t)(uintptr_t)annexb, 64u * 1024u,
	    0ull, true, 0u, false, false, NULL, &err));
	CHECK(err == ETIMEDOUT && core.fallback_latched && core.state == VAYU_VT_STATE_FALLBACK_SW);
	CHECK(dev.open_fds == 0);
	CHECK(vayu_venus_vt_decide_fallback(err, VAYU_VENUS_CODEC_HEVC, true) ==
	    VAYU_VT_FB_LATCH_AND_VCPHEVC);

	/* 6E. Absent /dev/vayu-venus (ENODEV): latches sticky SW fallback, zero fd leak */
	dev.ready = false;
	dev.inject_frame_err = 0;
	vayu_vt_core_init(&core, VAYU_VENUS_CODEC_H264);
	CHECK(!vayu_vt_core_begin_session(&core, &ops, 1280u, 720u, 30u, 4000000u, &err));
	CHECK(err == ENODEV && core.fallback_latched && dev.open_fds == 0);
	CHECK(vayu_venus_vt_decide_fallback(err, VAYU_VENUS_CODEC_H264, true) ==
	    VAYU_VT_FB_LATCH_AND_H264SW);

	free(nv12);
	free(annexb);
}

/* ---- 7. Randomized ASan + UBSan Fuzzing of VCL Converter + Config Builders -------------------- */

static uint32_t
xorshift32(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*s = x;
	return x;
}

static void
test_fuzz_bitstream_and_configs(void)
{
	uint32_t rng = 0x4507cafeu;

	for (uint32_t it = 0u; it < 5000u; it++) {
		size_t n = (size_t)(xorshift32(&rng) % 256u);
		uint8_t *in = (uint8_t *)malloc(n > 0u ? n : 1u);
		uint8_t *out = (uint8_t *)malloc(n + 64u);
		size_t out_len = 0u;
		struct venus_e2e_sample_stats st;

		CHECK(in != NULL && out != NULL);
		for (size_t i = 0u; i < n; i++) {
			uint32_t r = xorshift32(&rng);
			if ((r & 7u) == 0u) {
				in[i] = 0x00u;
			} else if ((r & 15u) == 1u) {
				in[i] = 0x01u;
			} else if ((r & 15u) == 2u) {
				in[i] = 0x03u;
			} else {
				in[i] = (uint8_t)(r & 0xffu);
			}
		}

		uint32_t codec = (it & 1u) ? VAYU_VENUS_CODEC_HEVC : VAYU_VENUS_CODEC_H264;
		size_t query_len = 0u;
		int rc_q = venus_e2e_annexb_to_avcc_vcl(in, n, codec, NULL, 0u, &query_len, &st);
		int rc_w = venus_e2e_annexb_to_avcc_vcl(in, n, codec, out, n + 64u, &out_len, &st);
		if (rc_q == VENUS_CONV_OK) {
			CHECK(rc_w == VENUS_CONV_OK && out_len == query_len);
		} else {
			CHECK(rc_w == rc_q);
		}

		/* Exercise avcC / hvcC builders on fuzzed short slices */
		if (n >= 16u) {
			uint8_t cfg_buf[512];
			size_t cfg_len = 0u;
			(void)venus_e2e_build_avcc_config(in, n / 2u, in + n / 2u, n - n / 2u,
			    cfg_buf, sizeof(cfg_buf), &cfg_len);
			(void)venus_e2e_build_hvcc_config(in, n / 3u, in + n / 3u, n / 3u,
			    in + 2u * (n / 3u), n - 2u * (n / 3u), cfg_buf, sizeof(cfg_buf), &cfg_len);
		}

		free(in);
		free(out);
	}
}

int
main(void)
{
	test_abi_and_dimensions();
	test_registration_and_timing();
	test_bgra_to_nv12();
	test_ftb_ring_tracker();

	/* Full E2E mock /dev/vayu-venus -> ES -> VCL AVCC/HVCC -> avcC/hvcC -> MP4 + box verify */
	test_e2e_es_and_mp4_mux(VAYU_VENUS_CODEC_HEVC, 1920u, 1080u, false);
	test_e2e_es_and_mp4_mux(VAYU_VENUS_CODEC_HEVC, 540u, 1200u, true);  /* portrait + buggy FW flag */
	test_e2e_es_and_mp4_mux(VAYU_VENUS_CODEC_H264, 1280u, 720u, false);
	test_e2e_es_and_mp4_mux(VAYU_VENUS_CODEC_H264, 1080u,
	    VAYU_VENUS_MAX_HEIGHT >= 2400u ? 2400u : 1920u, true); /* full portrait + buggy FW flag */

	test_csd_multisession_and_fallbacks();
	test_fuzz_bitstream_and_configs();

	printf("[F45-07 E2E TEST] %llu PASS, %llu FAIL\n",
	    (unsigned long long)g_pass, (unsigned long long)g_fail);
	return g_fail == 0u ? 0 : 1;
}

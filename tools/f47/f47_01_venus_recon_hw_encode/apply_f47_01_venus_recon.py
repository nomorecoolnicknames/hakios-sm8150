#!/usr/bin/env python3
"""
F47-01: 2-pass idempotent, brace-checked patcher for SM8150 Venus VPU5 Frame 0+ Hardware Encode.

Targets:
  --vayu-shared <dir>  XNU-12377 (iOS 27): installs bsd/sys/vayu_venus_f47_recon_logic.h and
                       patches bsd/dev/vayu_venus.c (12 hunks)
  --xnu8796 <dir>      XNU-8796 (iOS 16.5 i16-f12 / macOS 13.4 mac-f12): installs
                       bsd/sys/vayu_venus_f47_recon_logic.h and patches bsd/dev/vayu_venus.c (9 hunks)
  --check              Strictly read-only dry-run (verifies anchors + 2-pass idempotency + C brace balance)
  --apply              Apply patches atomically (creates header + updates vayu_venus.c)

Safety:
  - Every new HW/protocol behavior is gated behind opt-in boot-args (vayu_venus_f47=1 umbrella,
    or individual vayu_venus_mvs0_sw / vayu_venus_core_usage / vayu_venus_work_mode /
    vayu_venus_work_route / vayu_venus_out_ftb_min / vayu_venus_recon_setbuf).
  - Always-on zero-risk improvements: HFI debug queue (queue 2) + SFR + HW reg/NoC timeout dump,
    any-order EBD+FBD tracking with EBD error fail-fast, input slot cycling, RECON type 9 logging.
"""

import argparse
import os
import shutil
import sys
import tempfile
from pathlib import Path
from typing import List, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
HEADER_NAME = "vayu_venus_f47_recon_logic.h"
HEADER_SRC = SCRIPT_DIR / HEADER_NAME


def check_c_delimiters(source: str, label: str) -> None:
    """Lexer-aware C/C++ delimiter balance check ({}, (), []) ignoring strings/chars/comments."""
    stack: List[Tuple[str, int]] = []
    pairs = {"{": "}", "(": ")", "[": "]"}
    closers = {"}", ")", "]"}
    i = 0
    n = len(source)
    line = 1
    while i < n:
        ch = source[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        if ch == "/" and i + 1 < n and source[i + 1] == "/":
            i += 2
            while i < n and source[i] != "\n":
                i += 1
            continue
        if ch == "/" and i + 1 < n and source[i + 1] == "*":
            i += 2
            while i + 1 < n and not (source[i] == "*" and source[i + 1] == "/"):
                if source[i] == "\n":
                    line += 1
                i += 1
            i += 2
            continue
        if ch in ('"', "'"):
            quote = ch
            i += 1
            while i < n:
                if source[i] == "\\" and i + 1 < n:
                    if source[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if source[i] == "\n":
                    line += 1
                if source[i] == quote:
                    i += 1
                    break
                i += 1
            continue
        if ch in pairs:
            stack.append((ch, line))
        elif ch in closers:
            if not stack:
                raise RuntimeError(f"{label}:{line}: unexpected closing '{ch}'")
            open_ch, open_line = stack.pop()
            if pairs[open_ch] != ch:
                raise RuntimeError(
                    f"{label}:{line}: mismatched '{ch}' for '{open_ch}' opened at line {open_line}"
                )
        i += 1
    if stack:
        open_ch, open_line = stack[-1]
        raise RuntimeError(f"{label}: unclosed '{open_ch}' opened at line {open_line}")


def apply_hunk(text: str, marker: str, old: str, new: str, label: str) -> Tuple[str, bool]:
    """Idempotent single-occurrence hunk replacement guarded by a unique marker."""
    if marker in text:
        return text, False
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"{label}: anchor for {marker} matched {count} times (expected 1)")
    return text.replace(old, new, 1), True


# ---- Shared Hunks (identical in XNU-12377 vayu-shared AND XNU-8796 i16-f12/mac-f12) -----------

HUNK_1_OLD = """/* F46_08_VENUS_M2_INCLUDE */
#include <sys/vayu_venus_m2_f46_logic.h>
static uint32_t g_vpu5_m2;"""

HUNK_1_NEW = """/* F46_08_VENUS_M2_INCLUDE */
#include <sys/vayu_venus_m2_f46_logic.h>
static uint32_t g_vpu5_m2;
/* F47_01_VENUS_RECON_INCLUDE */
#include <sys/vayu_venus_f47_recon_logic.h>
static struct vayu_venus_f47_cfg g_f47_cfg;"""

HUNK_2_OLD = """	if ((g_gdsc_mask & g->mask) == 0 || g->ctrl == 0) {
		return true;
	}
	g_wrapper_old[index] = rd(venus_va + WRAPPER_BASE + g->ctrl);"""

HUNK_2_NEW = """	if ((g_gdsc_mask & g->mask) == 0 || g->ctrl == 0) {
		return true;
	}
	/* F47_01_MVS0_SW_HANDSHAKE: keep mvs0 GDSC SW-powered (PWR_ON=1, no HW_CONTROL collapse) */
	if (g_f47_cfg.mvs0_sw && index == 1u) {
		say("vayu-venus: 1: %s MMCC/HW_CONTROL skipped (vayu_venus_mvs0_sw=1: keeping SW PWR_ON, "
		    "gdscr %#x, mmcc status %#x ctrl %#x)\\n", g->name,
		    rd(videoc_va + g->offset), rd(venus_va + WRAPPER_BASE + g->status),
		    rd(venus_va + WRAPPER_BASE + g->ctrl));
		return true;
	}
	g_wrapper_old[index] = rd(venus_va + WRAPPER_BASE + g->ctrl);"""

HUNK_3_OLD = """static bool
hfi_exchange(void)"""

HUNK_3_NEW = """/* F47_01_DBGQ_AND_TIMEOUT_DIAG: drain HFI debug queue (queue 2) + full HW/queue/NoC timeout dump */
static uint32_t
hfi_read_dbg(void *packet, uint32_t max)
{
	volatile uint32_t *qhdr;
	uint32_t base = queue_data_off(VAYU_HFI_QUEUE_DBG);
	uint32_t *to = packet;
	uint32_t rd_idx, wr_idx, qsize, dwords, first;

	if (!g_queues_ready || !table_for_cpu()) {
		return 0u;
	}
	__asm__ volatile ("dmb sy" : : : "memory");
	qhdr = shared32(queue_header_off(VAYU_HFI_QUEUE_DBG));
	rd_idx = qhdr[12];
	wr_idx = qhdr[13];
	qsize = qhdr[3];
	if (rd_idx == wr_idx || qsize == 0u ||
	    !vayu_hfi_ring_index_ok(qsize, rd_idx) || !vayu_hfi_ring_index_ok(qsize, wr_idx)) {
		return 0u;
	}
	if (!shared_for_cpu(base + (rd_idx << 2), sizeof(uint32_t))) {
		return 0u;
	}
	__asm__ volatile ("dmb sy" : : : "memory");
	dwords = shared32(base + (rd_idx << 2))[0] >> 2;
	if (dwords < 2u || dwords > VAYU_HFI_MESSAGE_MAX / 4u || dwords > max / 4u) {
		qhdr[12] = wr_idx;
		(void)table_for_device();
		return 0u;
	}
	first = qsize - rd_idx;
	if (first > dwords) {
		first = dwords;
	}
	if (!shared_for_cpu(base + (rd_idx << 2), (uint64_t)first << 2) ||
	    (dwords > first && !shared_for_cpu(base, (uint64_t)(dwords - first) << 2))) {
		return 0u;
	}
	__asm__ volatile ("dmb sy" : : : "memory");
	for (uint32_t i = 0u; i < first; i++) {
		to[i] = shared32(base + ((rd_idx + i) << 2))[0];
	}
	for (uint32_t i = first; i < dwords; i++) {
		to[i] = shared32(base + ((i - first) << 2))[0];
	}
	__asm__ volatile ("dmb sy" : : : "memory");
	qhdr[12] = vayu_hfi_ring_advance(qsize, rd_idx, dwords);
	__asm__ volatile ("dmb sy" : : : "memory");
	(void)table_for_device();
	return dwords << 2;
}

static uint32_t
hfi_drain_dbgq(void)
{
	static uint32_t dbg_pkt[256];
	uint32_t count = 0u, size;

	while (count < 16u && (size = hfi_read_dbg(dbg_pkt, sizeof(dbg_pkt))) != 0u) {
		struct vayu_hfi_f47_debug_msg dm;

		count++;
		if (vayu_hfi_f47_parse_debug_msg(dbg_pkt, size, &dm)) {
			char text[200];

			printable(text, sizeof(text),
			    ((const uint8_t *)dbg_pkt) + dm.text_offset, dm.text_len);
			say("vayu-venus: 2: FW_DBG[%u] type=%#x: \\"%s\\"\\n", count, dm.msg_type, text);
		} else if (size >= 8u) {
			say("vayu-venus: 2: FW_DBG[%u] hdr=%#x size=%u\\n", count, dbg_pkt[1], size);
		}
	}
	return count;
}

static struct vayu_hfi_f47_frame_tracker g_f47_tr;

static void
venus_f47_dump_timeout_diag(const char *stage, uint32_t sid)
{
	struct vayu_hfi_f47_timeout_snap s;
	uint32_t dbg_n, cause;

	memset(&s, 0, sizeof(s));
	dbg_n = hfi_drain_dbgq();
	show_sfr();
	if (g_queues_ready && table_for_cpu()) {
		volatile uint32_t *q0 = shared32(queue_header_off(VAYU_HFI_QUEUE_CMD));
		volatile uint32_t *q1 = shared32(queue_header_off(VAYU_HFI_QUEUE_MSG));
		volatile uint32_t *q2 = shared32(queue_header_off(VAYU_HFI_QUEUE_DBG));

		s.cmdq_rd = q0[12];
		s.cmdq_wr = q0[13];
		s.msgq_rd = q1[12];
		s.msgq_wr = q1[13];
		s.dbgq_rd = q2[12];
		s.dbgq_wr = q2[13];
	}
	if (videoc_va != 0) {
		s.gdscr_mvsc = rd(videoc_va + 0x814);
		s.gdscr_mvs0 = rd(videoc_va + 0x874);
	}
	if (venus_va != 0) {
		uint32_t gdscr_mvs1 = videoc_va != 0 ? rd(videoc_va + 0x8b4) : 0u;

		s.ctrl_status = rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0);
		s.cpu_status = rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_STATUS);
		s.intr_status = rd(venus_va + WRAPPER_BASE + WRAPPER_INTR_STATUS);
		s.mmcc0_status = rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC0_STATUS);
		s.mmcc0_ctrl = rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC0_CTRL);
		/* Only probe Video NoC registers when their owning GDSC reports PWR_ON (bit 31) to avoid SError! */
		if ((s.gdscr_mvs0 & 0x80000000u) != 0u) {
			s.vcodec0_noc_vld = rd(venus_va + VAYU_HFI_F47_VCODEC0_NOC_BASE +
			    VAYU_HFI_F47_NOC_ERRVLD_LOW);
		}
		if ((gdscr_mvs1 & 0x80000000u) != 0u) {
			s.cvp_noc_vld = rd(venus_va + VAYU_HFI_F47_CVP_NOC_BASE +
			    VAYU_HFI_F47_NOC_ERRVLD_LOW);
		}
	}
	s.ebd_seen = g_f47_tr.ebd_seen;
	s.ebd_error = g_f47_tr.ebd_error;
	cause = vayu_hfi_f47_classify_timeout(&s);
	say("vayu-venus: 2: F47 TIMEOUT_DIAG[%s] sid=%#x cause=%s cmdq=%u/%u msgq=%u/%u dbgq=%u/%u "
	    "dbg_drained=%u ctrl=%#x cpu=%#x intr=%#x mvsc=%#x mvs0=%#x mmcc0=%#x/%#x "
	    "noc0=%#x noc_cvp=%#x rx=%u drop=%u last_hdr=%#x ebd=%u/%#x\\n",
	    stage, sid, vayu_hfi_f47_timeout_cause_name(cause),
	    s.cmdq_rd, s.cmdq_wr, s.msgq_rd, s.msgq_wr, s.dbgq_rd, s.dbgq_wr, dbg_n,
	    s.ctrl_status, s.cpu_status, s.intr_status, s.gdscr_mvsc, s.gdscr_mvs0,
	    s.mmcc0_status, s.mmcc0_ctrl, s.vcodec0_noc_vld, s.cvp_noc_vld,
	    g_f47_tr.rx_packets, g_f47_tr.dropped_packets, g_f47_tr.last_msg_hdr,
	    s.ebd_seen ? 1u : 0u, s.ebd_error);
	if (venus_va != 0 && s.vcodec0_noc_vld != 0u && s.vcodec0_noc_vld != 0xffffffffu) {
		say("vayu-venus: 2: F47 VCODEC0_NOC errlog0=%#x/%#x errlog1=%#x/%#x errlog2=%#x/%#x\\n",
		    rd(venus_va + VAYU_HFI_F47_VCODEC0_NOC_BASE + VAYU_HFI_F47_NOC_ERRLOG0_LOW),
		    rd(venus_va + VAYU_HFI_F47_VCODEC0_NOC_BASE + VAYU_HFI_F47_NOC_ERRLOG0_HIGH),
		    rd(venus_va + VAYU_HFI_F47_VCODEC0_NOC_BASE + VAYU_HFI_F47_NOC_ERRLOG1_LOW),
		    rd(venus_va + VAYU_HFI_F47_VCODEC0_NOC_BASE + VAYU_HFI_F47_NOC_ERRLOG1_HIGH),
		    rd(venus_va + VAYU_HFI_F47_VCODEC0_NOC_BASE + VAYU_HFI_F47_NOC_ERRLOG2_LOW),
		    rd(venus_va + VAYU_HFI_F47_VCODEC0_NOC_BASE + VAYU_HFI_F47_NOC_ERRLOG2_HIGH));
	}
}

static bool
hfi_exchange(void)"""

HUNK_4_OLD = """#define VENUS_INTERNAL_MAX      5u"""

HUNK_4_NEW = """/* F47_01_INTERNAL_MAX_6: 5 scratch/persist + optional type 9 RECON slot */
#define VENUS_INTERNAL_MAX      6u"""

HUNK_5_OLD = """			if (type == VAYU_HFI_MSG_SESSION_EMPTY_BUFFER) {
				uint32_t session = 0, error = 0, filled = 0, buffer = 0;

				if (vayu_hfi_session_empty_done(p, size, &session, &error, &filled, &buffer)) {
					say("vayu-venus: 2: HFI: EMPTY_BUFFER done: session %#x, error %u, filled_len %u, buffer %#x\\n",
					    session, error, filled, buffer);
				}
				continue;
			}
			if (type == want) {
				if (got_size != NULL) {
					*got_size = size;
				}
				return true;
			}
			say("vayu-venus: 2: HFI: while waiting for %#x: message %#x, %u bytes (dropped)\\n",
			    want, type, size);"""

HUNK_5_NEW = """			/* F47_01_HFI_WAIT_EBD_AND_RX_TRACK */
			if (type == VAYU_HFI_MSG_SESSION_EMPTY_BUFFER) {
				struct vayu_hfi_f47_ebd_info ebd;

				if (vayu_hfi_f47_parse_ebd(p, size, &ebd)) {
					bool ebd_err = vayu_hfi_f47_tracker_on_ebd(&g_f47_tr, &ebd);

					say("vayu-venus: 2: HFI: EMPTY_BUFFER done: session %#x, err %#x(%s), "
					    "filled %u, tag %u, buffer %#x\\n",
					    ebd.session_id, ebd.error_type,
					    vayu_hfi_vpu5_err_name(ebd.error_type),
					    ebd.filled_len, ebd.input_tag, ebd.packet_buffer);
					if (ebd_err) {
						vayu_hfi_vpu5_record_msg_error(&g_hfi_diag, g_hfi_diag.stage,
						    type, size, ebd.session_id, ebd.error_type);
						return false;
					}
				}
				continue;
			}
			g_f47_tr.rx_packets++;
			g_f47_tr.last_msg_hdr = type;
			if (type == want) {
				if (got_size != NULL) {
					*got_size = size;
				}
				return true;
			}
			g_f47_tr.dropped_packets++;
			say("vayu-venus: 2: HFI: while waiting for %#x: message %#x, %u bytes w2=%#x w3=%#x (dropped)\\n",
			    want, type, size, size >= 12u ? p[2] : 0u, size >= 16u ? p[3] : 0u);"""

HUNK_6_OLD = """	       hfi_property("work route 2", VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE,
	           vayu_hfi_vpu5_session_work_route((uint32_t *)g_packet, packet_words, g_session,
	           VAYU_HFI_VPU5_WORK_ROUTE_2)) &&
	       hfi_property("work mode 2", VAYU_HFI_VPU5_PROP_PARAM_WORK_MODE,
	           vayu_hfi_vpu5_session_work_mode((uint32_t *)g_packet, packet_words, g_session,
	           VAYU_HFI_VPU5_WORK_MODE_2));"""

HUNK_6_NEW = """	       /* F47_01_SESSION_PROPS_VPU5 */
	       hfi_property("work route", VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE,
	           vayu_hfi_vpu5_session_work_route((uint32_t *)g_packet, packet_words, g_session,
	           g_f47_cfg.work_route != 0u ? g_f47_cfg.work_route : VAYU_HFI_VPU5_WORK_ROUTE_2)) &&
	       hfi_property("work mode", VAYU_HFI_VPU5_PROP_PARAM_WORK_MODE,
	           vayu_hfi_vpu5_session_work_mode((uint32_t *)g_packet, packet_words, g_session,
	           g_f47_cfg.work_mode != 0u ? g_f47_cfg.work_mode : VAYU_HFI_VPU5_WORK_MODE_2)) &&
	       (!g_f47_cfg.low_latency ||
	           hfi_property("venc low_latency", VAYU_HFI_F47_PROP_PARAM_VENC_LOW_LATENCY,
	               vayu_hfi_f47_build_venc_low_latency((uint32_t *)g_packet, packet_words, g_session, true))) &&
	       (!g_f47_cfg.core_usage || (
	           hfi_property("vpe rotation", VAYU_HFI_F47_PROP_PARAM_VPE_ROTATION,
	               vayu_hfi_f47_build_vpe_rotation((uint32_t *)g_packet, packet_words, g_session,
	               VAYU_HFI_F47_ROTATE_NONE, VAYU_HFI_F47_FLIP_NONE)) &&
	           hfi_property("operating rate", VAYU_HFI_F47_PROP_CONFIG_OPERATING_RATE,
	               vayu_hfi_f47_build_operating_rate((uint32_t *)g_packet, packet_words, g_session, g_fps)) &&
	           hfi_property("venc perf_mode", VAYU_HFI_F47_PROP_CONFIG_VENC_PERF_MODE,
	               vayu_hfi_f47_build_venc_perf_mode((uint32_t *)g_packet, packet_words, g_session,
	               VAYU_HFI_F47_PERFMODE_MAX_QUALITY)) &&
	           hfi_property("videocores usage", VAYU_HFI_F47_PROP_CONFIG_VIDEOCORES_USAGE,
	               vayu_hfi_f47_build_videocores_usage((uint32_t *)g_packet, packet_words, g_session,
	               VAYU_HFI_F47_CORE_ID_1))));"""

HUNK_7_OLD = """	in_count = vayu_hfi_vpu5_port_buf_count(&in_req, 2u, VENUS_INPUT_MAX, &in_min_host);
	out_count = vayu_hfi_vpu5_port_buf_count(&out_req, 2u, VENUS_OUTPUT_MAX, &out_min_host);"""

HUNK_7_NEW = """	/* F47_01_OUT_FTB_MIN */
	in_count = vayu_hfi_vpu5_port_buf_count(&in_req, 2u, VENUS_INPUT_MAX, &in_min_host);
	out_count = vayu_hfi_vpu5_port_buf_count(&out_req,
	    g_f47_cfg.out_ftb_min >= 2u ? g_f47_cfg.out_ftb_min : 2u, VENUS_OUTPUT_MAX, &out_min_host);"""

HUNK_8_OLD = """	say("vayu-venus: 2: HFI: %u output buffers of %u bytes at %#x (dynamic=%u)\\n", g_output_n, out_size,
	    g_output[0].iova, g_vpu5_m2);
	return true;
}

/* The firmware's own scratch/persistent buffers: one SET_BUFFERS per buffer, as vayu-r-oss does. */
static bool
venus_internal_buffers(const struct vayu_hfi_buffer_requirement *req)
{
	static const uint32_t types[VENUS_INTERNAL_MAX] = {
		VAYU_HFI_BUFFER_INTERNAL_SCRATCH, VAYU_HFI_BUFFER_INTERNAL_SCRATCH_1,
		VAYU_HFI_BUFFER_INTERNAL_SCRATCH_2, VAYU_HFI_BUFFER_INTERNAL_PERSIST,
		VAYU_HFI_BUFFER_INTERNAL_PERSIST_1,
	};

	g_hfi_diag.stage = VAYU_HFI_STAGE_SET_INTERNAL_BUFS;
	g_internal_n = 0;
	for (uint32_t t = 0; t < VENUS_INTERNAL_MAX; t++) {
		struct venus_internal_set *set = &g_internal[g_internal_n];
		uint32_t type = types[t];
		struct vayu_hfi_vpu5_buf_req v5;
		uint32_t count, alloc_sz;

		v5.type = type;
		v5.size = req[type].size;
		v5.region_size = req[type].region_size;
		v5.count_min = req[type].hold_count;
		v5.count_min_host = req[type].count_min;
		v5.count_actual = req[type].count_actual;
		v5.contiguous = req[type].contiguous;
		v5.alignment = req[type].alignment;
		count = vayu_hfi_vpu5_internal_buf_count(&v5, VENUS_INTERNAL_COUNT_MAX);
		if (v5.size == 0u || count == 0u) {
			continue;
		}
		alloc_sz = venus_align_up(v5.size, v5.alignment);
		set->type = type;
		set->count = 0;
		for (uint32_t i = 0; i < count; i++) {
			uint32_t address;

			if (!pool_take(alloc_sz, v5.alignment, &address,
			    &set->buffer[i].kva)) {
				return false;
			}
			set->buffer[i].iova = address;
			set->buffer[i].bytes = alloc_sz;
			set->buffer[i].type = type;
			if (!hfi_command("SET_BUFFERS internal",
			    vayu_hfi_vpu5_session_set_internal_buffer((uint32_t *)g_packet,
			    sizeof(g_packet) / 4u, g_session, type, v5.size, address), true)) {
				return false;
			}
			set->count++;
		}
		say("vayu-venus: 2: HFI: %u internal buffers of type %u, %u bytes each (alloc %u)\\n",
		    set->count, type, v5.size, alloc_sz);
		g_internal_n++;
	}
	return true;
}"""

HUNK_8_NEW = """	say("vayu-venus: 2: HFI: %u output buffers of %u bytes at %#x (dynamic=%u)\\n", g_output_n, out_size,
	    g_output[0].iova, g_vpu5_m2);
	/* F47_01_TRACKER_AND_RECON_BUFFERS */
	{
		uint32_t in_iovas[VENUS_INPUT_MAX], out_iovas[VENUS_OUTPUT_MAX];

		for (uint32_t i = 0u; i < g_input_n && i < VENUS_INPUT_MAX; i++) {
			in_iovas[i] = g_input[i].iova;
		}
		for (uint32_t i = 0u; i < g_output_n && i < VENUS_OUTPUT_MAX; i++) {
			out_iovas[i] = g_output[i].iova;
		}
		vayu_hfi_f47_tracker_init(&g_f47_tr, in_iovas, g_input_n, out_iovas, g_output_n);
	}
	return true;
}

/*
 * Firmware internal buffers: types {6,7,8,4,5} always via SET_BUFFERS (one per buffer).
 * Type 9 (HFI_BUFFER_COMMON_INTERNAL_RECON) is host-only stats metadata in vayu-r-oss
 * (msm_comm_set_recon_buffers() never sends SET_BUFFERS), so it is logged & skipped by
 * default unless opt-in vayu_venus_recon_setbuf=1 is explicitly set for A/B testing.
 */
static bool
venus_internal_buffers(const struct vayu_hfi_buffer_requirement *req)
{
	static const uint32_t types[VENUS_INTERNAL_MAX] = {
		VAYU_HFI_BUFFER_INTERNAL_SCRATCH, VAYU_HFI_BUFFER_INTERNAL_SCRATCH_1,
		VAYU_HFI_BUFFER_INTERNAL_SCRATCH_2, VAYU_HFI_BUFFER_INTERNAL_PERSIST,
		VAYU_HFI_BUFFER_INTERNAL_PERSIST_1, VAYU_HFI_F47_BUF_INTERNAL_RECON,
	};

	g_hfi_diag.stage = VAYU_HFI_STAGE_SET_INTERNAL_BUFS;
	g_internal_n = 0;
	if (req[VAYU_HFI_F47_BUF_INTERNAL_RECON].size != 0u) {
		say("vayu-venus: 2: HFI: recon type 9: size %u, min %u, actual %u (%s)\\n",
		    req[VAYU_HFI_F47_BUF_INTERNAL_RECON].size,
		    req[VAYU_HFI_F47_BUF_INTERNAL_RECON].hold_count,
		    req[VAYU_HFI_F47_BUF_INTERNAL_RECON].count_actual,
		    g_f47_cfg.recon_setbuf ? "vayu_venus_recon_setbuf=1: sending SET_BUFFERS" :
		    "host stats metadata per vayu-r-oss: SET_BUFFERS skipped");
	}
	for (uint32_t t = 0; t < VENUS_INTERNAL_MAX; t++) {
		struct venus_internal_set *set = &g_internal[g_internal_n];
		uint32_t type = types[t];
		uint32_t req_size = req[type].size;
		uint32_t req_min = req[type].hold_count;
		uint32_t req_actual = req[type].count_actual;
		uint32_t req_align = req[type].alignment;
		uint32_t count, alloc_sz;

		count = vayu_hfi_f47_plan_internal_count(type, req_size, req_min, req_actual,
		    VENUS_INTERNAL_COUNT_MAX, g_f47_cfg.recon_setbuf);
		if (req_size == 0u || count == 0u) {
			continue;
		}
		alloc_sz = venus_align_up(req_size, req_align);
		set->type = type;
		set->count = 0;
		for (uint32_t i = 0; i < count; i++) {
			uint32_t address;

			if (!pool_take(alloc_sz, req_align, &address,
			    &set->buffer[i].kva)) {
				return false;
			}
			set->buffer[i].iova = address;
			set->buffer[i].bytes = alloc_sz;
			set->buffer[i].type = type;
			if (!hfi_command("SET_BUFFERS internal",
			    vayu_hfi_f47_build_set_internal_buffer((uint32_t *)g_packet,
			    sizeof(g_packet) / 4u, g_session, type, req_size, address,
			    g_f47_cfg.recon_setbuf), true)) {
				return false;
			}
			set->count++;
		}
		say("vayu-venus: 2: HFI: %u internal buffers of type %u, %u bytes each (alloc %u)\\n",
		    set->count, type, req_size, alloc_sz);
		g_internal_n++;
	}
	return true;
}"""

HUNK_9_OLD = """	for (uint32_t i = 0; i < g_output_n; i++) {
		if (!hfi_command("FILL_BUFFER",
		    vayu_hfi_session_fill_buffer((uint32_t *)g_packet, sizeof(g_packet) / 4, g_session,
		    0, g_output[i].iova, g_output[i].bytes, i), true)) {
			return false;
		}
	}
	say("vayu-venus: 2: HFI: %u FILL_BUFFER commands; the output buffers are the firmware's\\n", g_output_n);
	venus_fill_gradient(&g_input[0], frame);
	if (!hfi_command("EMPTY_BUFFER",
	    vayu_hfi_session_empty_buffer((uint32_t *)g_packet, sizeof(g_packet) / 4, g_session,
	    g_input[0].iova, g_input[0].bytes, frame, 0), true)) {
		return false;
	}
	say("vayu-venus: 2: HFI: EMPTY_BUFFER: %u bytes of NV12 at %#x, %ux%u, %u fps, %u bit/s\\n",
	    frame, g_input[0].iova, g_width, g_height, g_fps, g_bitrate);
	if (!hfi_wait(HFI_MSG_SESSION_FILL_BUFFER, g_frame_ms, &size)) {
		say("vayu-venus: 2: FAILED: no FILL_BUFFER done in %u ms\\n", g_frame_ms);
		return false;
	}"""

HUNK_9_NEW = """	/* F47_01_M2_ENCODE_DIAG */
	vayu_hfi_f47_tracker_begin_frame(&g_f47_tr);
	for (uint32_t i = 0; i < g_output_n; i++) {
		struct vayu_hfi_f47_ftb_params fp;

		memset(&fp, 0, sizeof(fp));
		fp.session_id = g_session;
		fp.output_buffer_type = VAYU_HFI_F47_BUF_OUTPUT;
		fp.alloc_len = g_output[i].bytes;
		fp.output_tag = i;
		fp.packet_buffer = g_output[i].iova;
		if (!hfi_command("FILL_BUFFER",
		    vayu_hfi_f47_build_ftb((uint32_t *)g_packet, sizeof(g_packet) / 4u, &fp), true)) {
			return false;
		}
		vayu_hfi_f47_tracker_mark_ftb_sent(&g_f47_tr, i);
	}
	say("vayu-venus: 2: HFI: %u FILL_BUFFER commands; the output buffers are the firmware's\\n", g_output_n);
	venus_fill_gradient(&g_input[0], frame);
	{
		struct vayu_hfi_f47_etb_params ep;

		memset(&ep, 0, sizeof(ep));
		ep.session_id = g_session;
		ep.alloc_len = g_input[0].bytes;
		ep.filled_len = frame;
		ep.input_tag = 0u;
		ep.packet_buffer = g_input[0].iova;
		if (!hfi_command("EMPTY_BUFFER",
		    vayu_hfi_f47_build_etb_uncompressed((uint32_t *)g_packet, sizeof(g_packet) / 4u, &ep),
		    true)) {
			return false;
		}
	}
	say("vayu-venus: 2: HFI: EMPTY_BUFFER: %u bytes of NV12 at %#x, %ux%u, %u fps, %u bit/s\\n",
	    frame, g_input[0].iova, g_width, g_height, g_fps, g_bitrate);
	if (!hfi_wait(HFI_MSG_SESSION_FILL_BUFFER, g_frame_ms, &size)) {
		venus_f47_dump_timeout_diag("M2_FBD", g_session);
		say("vayu-venus: 2: FAILED: no FILL_BUFFER done in %u ms\\n", g_frame_ms);
		return false;
	}"""

# ---- XNU-12377 (vayu-shared) VT Service Hunks --------------------------------------------------

VT_HUNK_10_OLD = """	if (!hfi_command("VT SESSION_INIT", size, true) ||
	    !hfi_wait(HFI_MSG_SYS_SESSION_INIT, 2000u, &size)) {
		bool fault_core = vayu_hfi_vpu5_should_fault_core(&g_hfi_diag, smmu_faults());"""

VT_HUNK_10_NEW = """	if (!hfi_command("VT SESSION_INIT", size, true) ||
	    !hfi_wait(HFI_MSG_SYS_SESSION_INIT, 2000u, &size)) {
		bool fault_core = vayu_hfi_vpu5_should_fault_core(&g_hfi_diag, smmu_faults());
		/* F47_01_VT_SESSION_INIT_DIAG */
		venus_f47_dump_timeout_diag("VT_SESSION_INIT", g_session);"""

VT_HUNK_11_OLD = """		    !hfi_property("vt work_route", VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE,
		    vayu_hfi_vpu5_session_work_route((uint32_t *)g_packet, packet_words, g_session,
		    VAYU_HFI_VPU5_WORK_ROUTE_2)) ||
		    !hfi_property("vt work_mode", VAYU_HFI_VPU5_PROP_PARAM_WORK_MODE,
		    vayu_hfi_vpu5_session_work_mode((uint32_t *)g_packet, packet_words, g_session,
		    VAYU_HFI_VPU5_WORK_MODE_2))) {
			venus_session_close();
			return EIO;
		}"""

VT_HUNK_11_NEW = """		    /* F47_01_VT_ENC_PROPS */
		    !hfi_property("vt work_route", VAYU_HFI_VPU5_PROP_PARAM_WORK_ROUTE,
		    vayu_hfi_vpu5_session_work_route((uint32_t *)g_packet, packet_words, g_session,
		    g_f47_cfg.work_route != 0u ? g_f47_cfg.work_route : VAYU_HFI_VPU5_WORK_ROUTE_2)) ||
		    !hfi_property("vt work_mode", VAYU_HFI_VPU5_PROP_PARAM_WORK_MODE,
		    vayu_hfi_vpu5_session_work_mode((uint32_t *)g_packet, packet_words, g_session,
		    g_f47_cfg.work_mode != 0u ? g_f47_cfg.work_mode : VAYU_HFI_VPU5_WORK_MODE_2)) ||
		    (g_f47_cfg.low_latency &&
		    !hfi_property("vt low_latency", VAYU_HFI_F47_PROP_PARAM_VENC_LOW_LATENCY,
		    vayu_hfi_f47_build_venc_low_latency((uint32_t *)g_packet, packet_words, g_session, true))) ||
		    (g_f47_cfg.core_usage && (
		    !hfi_property("vt vpe_rotation", VAYU_HFI_F47_PROP_PARAM_VPE_ROTATION,
		    vayu_hfi_f47_build_vpe_rotation((uint32_t *)g_packet, packet_words, g_session,
		    VAYU_HFI_F47_ROTATE_NONE, VAYU_HFI_F47_FLIP_NONE)) ||
		    !hfi_property("vt operating_rate", VAYU_HFI_F47_PROP_CONFIG_OPERATING_RATE,
		    vayu_hfi_f47_build_operating_rate((uint32_t *)g_packet, packet_words, g_session, cfg->fps)) ||
		    !hfi_property("vt perf_mode", VAYU_HFI_F47_PROP_CONFIG_VENC_PERF_MODE,
		    vayu_hfi_f47_build_venc_perf_mode((uint32_t *)g_packet, packet_words, g_session,
		    VAYU_HFI_F47_PERFMODE_MAX_QUALITY)) ||
		    !hfi_property("vt videocores_usage", VAYU_HFI_F47_PROP_CONFIG_VIDEOCORES_USAGE,
		    vayu_hfi_f47_build_videocores_usage((uint32_t *)g_packet, packet_words, g_session,
		    VAYU_HFI_F47_CORE_ID_1))))) {
			venus_session_close();
			return EIO;
		}"""

VT_HUNK_12_OLD = """	timeout_ms = vayu_venus_clamp_timeout_ms(f->timeout_ms);
	in_buf = &g_input[0];
	f->out_bytes = 0u;"""

VT_HUNK_12_NEW = """	/* F47_01_VT_INPUT_SLOT_CYCLE */
	timeout_ms = vayu_venus_clamp_timeout_ms(f->timeout_ms);
	vayu_hfi_f47_tracker_begin_frame(&g_f47_tr);
	{
		uint32_t in_slot = 0u;
		if (!vayu_hfi_f47_tracker_acquire_in_slot(&g_f47_tr, &in_slot) || in_slot >= g_input_n) {
			in_slot = 0u;
		}
		in_buf = &g_input[in_slot];
	}
	f->out_bytes = 0u;"""

VT_HUNK_13_OLD = """	/* F45-07: prime all g_output[] buffers once (or post-FLUSH), then re-queue only returned slot */
	g_hfi_diag.stage = VAYU_HFI_STAGE_FTB;
	if (!g_vt_out_primed) {
		for (uint32_t oi = 0u; oi < g_output_n; oi++) {
			if (!hfi_command("VT FILL_BUFFER_PRIME",
			    vayu_hfi_vpu5_session_ftb((uint32_t *)g_packet, packet_words, g_session,
			    0u, g_output[oi].iova, g_output[oi].bytes, oi), true)) {
				return EIO;
			}
		}
		g_vt_out_primed = true;
		g_vt_need_requeue = false;
	} else if (g_vt_need_requeue && g_vt_requeue_idx < g_output_n) {
		uint32_t ri = g_vt_requeue_idx;
		if (!hfi_command("VT FILL_BUFFER",
		    vayu_hfi_vpu5_session_ftb((uint32_t *)g_packet, packet_words, g_session,
		    0u, g_output[ri].iova, g_output[ri].bytes, ri), true)) {
			return EIO;
		}
		g_vt_need_requeue = false;
	}

	g_hfi_diag.stage = VAYU_HFI_STAGE_ETB;
	if (g_vt_cfg.dir == VAYU_VENUS_DIR_ENC) {
		if ((in_flags & VAYU_VENUS_FRAME_KEYFRAME) != 0u) {
			(void)hfi_property("vt req_sync", VAYU_HFI_VPU5_PROP_CONFIG_VENC_REQ_SYNC_FRAME,
			    vayu_hfi_vpu5_session_request_sync_frame((uint32_t *)g_packet, packet_words, g_session));
		}
		if (!hfi_command("VT EMPTY_BUFFER",
		    vayu_hfi_vpu5_session_etb_uncompressed((uint32_t *)g_packet, packet_words, g_session,
		    f->pts_us, hfi_flags, in_buf->bytes, etb_filled_len, 0u, g_session_frames, in_buf->iova),
		    true)) {
			return EIO;
		}
	} else {
		if (!hfi_command("VT EMPTY_BUFFER_COMP",
		    vayu_hfi_vpu5_session_etb_compressed((uint32_t *)g_packet, packet_words,
		    g_session, f->pts_us, hfi_flags, 0u, in_buf->bytes, f->in_bytes, g_session_frames,
		    in_buf->iova), true)) {
			return EIO;
		}
	}

	g_hfi_diag.stage = VAYU_HFI_STAGE_FBD;
	if (!hfi_wait(HFI_MSG_SESSION_FILL_BUFFER, timeout_ms, &size)) {
		bool fault_core = vayu_hfi_vpu5_should_fault_core(&g_hfi_diag, smmu_faults());"""

VT_HUNK_13_NEW = """	/* F47_01_VT_FTB_ETB_FBD: prime all g_output[] slots, exact 44B FTB + 64B ETB, full timeout diag */
	g_hfi_diag.stage = VAYU_HFI_STAGE_FTB;
	{
		uint32_t ftb_slots[VENUS_OUTPUT_MAX];
		uint32_t ftb_n = vayu_hfi_f47_tracker_collect_ftb_slots(&g_f47_tr, ftb_slots, VENUS_OUTPUT_MAX);

		for (uint32_t fi = 0u; fi < ftb_n; fi++) {
			uint32_t oi = ftb_slots[fi];
			struct vayu_hfi_f47_ftb_params fp;

			memset(&fp, 0, sizeof(fp));
			fp.session_id = g_session;
			fp.output_buffer_type = VAYU_HFI_F47_BUF_OUTPUT;
			fp.alloc_len = g_output[oi].bytes;
			fp.output_tag = oi;
			fp.packet_buffer = g_output[oi].iova;
			if (!hfi_command("VT FILL_BUFFER",
			    vayu_hfi_f47_build_ftb((uint32_t *)g_packet, packet_words, &fp), true)) {
				return EIO;
			}
			vayu_hfi_f47_tracker_mark_ftb_sent(&g_f47_tr, oi);
		}
		g_vt_out_primed = g_f47_tr.out_primed;
		g_vt_need_requeue = false;
	}

	g_hfi_diag.stage = VAYU_HFI_STAGE_ETB;
	if (g_vt_cfg.dir == VAYU_VENUS_DIR_ENC) {
		struct vayu_hfi_f47_etb_params ep;

		if ((in_flags & VAYU_VENUS_FRAME_KEYFRAME) != 0u) {
			(void)hfi_property("vt req_sync", VAYU_HFI_VPU5_PROP_CONFIG_VENC_REQ_SYNC_FRAME,
			    vayu_hfi_vpu5_session_request_sync_frame((uint32_t *)g_packet, packet_words, g_session));
		}
		memset(&ep, 0, sizeof(ep));
		ep.session_id = g_session;
		ep.timestamp_us = f->pts_us;
		ep.flags = hfi_flags;
		ep.alloc_len = in_buf->bytes;
		ep.filled_len = etb_filled_len;
		ep.input_tag = g_session_frames;
		ep.packet_buffer = in_buf->iova;
		if (!hfi_command("VT EMPTY_BUFFER",
		    vayu_hfi_f47_build_etb_uncompressed((uint32_t *)g_packet, packet_words, &ep), true)) {
			return EIO;
		}
	} else {
		if (!hfi_command("VT EMPTY_BUFFER_COMP",
		    vayu_hfi_vpu5_session_etb_compressed((uint32_t *)g_packet, packet_words,
		    g_session, f->pts_us, hfi_flags, 0u, in_buf->bytes, f->in_bytes, g_session_frames,
		    in_buf->iova), true)) {
			return EIO;
		}
	}

	g_hfi_diag.stage = VAYU_HFI_STAGE_FBD;
	if (!hfi_wait(HFI_MSG_SESSION_FILL_BUFFER, timeout_ms, &size)) {
		bool fault_core = vayu_hfi_vpu5_should_fault_core(&g_hfi_diag, smmu_faults());
		venus_f47_dump_timeout_diag("VT_FBD", g_session);"""

VT_HUNK_14_OLD = """		for (uint32_t i = 0u; i < g_output_n; i++) {
			if (g_output[i].iova == fbd.packet_buffer) {
				out_buf = &g_output[i];
				g_vt_requeue_idx = i;
				g_vt_need_requeue = true;
				break;
			}
		}"""

# Note: VT_HUNK_14 appears twice (ENC and DEC), so we anchor with surrounding ENC + DEC context cleanly.
VT_HUNK_14_ENC_OLD = """		if (fbd.error != 0u) {
			return EIO;
		}
		for (uint32_t i = 0u; i < g_output_n; i++) {
			if (g_output[i].iova == fbd.packet_buffer) {
				out_buf = &g_output[i];
				g_vt_requeue_idx = i;
				g_vt_need_requeue = true;
				break;
			}
		}
		if (out_buf == NULL || fbd.offset > out_buf->bytes ||
		    fbd.filled_len > out_buf->bytes - fbd.offset) {
			return EIO;
		}
		if (fbd.filled_len > f->out_capacity) {
			f->out_bytes = fbd.filled_len;
			return ENOSPC;
		}
		cache_invalidate(out_buf->kva, out_buf->bytes);
		if (fbd.filled_len > 0u) {
			err = copyout((const void *)(out_buf->kva + fbd.offset),
			    (user_addr_t)f->out_ptr, (size_t)fbd.filled_len);
			if (err != 0) {
				return err;
			}
		}
		f->out_bytes = fbd.filled_len;
		if ((fbd.picture_type & VAYU_HFI_PICTURE_IDR) != 0u) {"""

VT_HUNK_14_ENC_NEW = """		if (fbd.error != 0u) {
			return EIO;
		}
		/* F47_01_VT_ENC_FBD_TRACK */
		{
			uint32_t fbd_slot = VENUS_OUTPUT_MAX;
			if (vayu_hfi_f47_tracker_on_fbd(&g_f47_tr, fbd.packet_buffer, fbd.error,
			    fbd.filled_len, &fbd_slot) && fbd_slot < g_output_n) {
				out_buf = &g_output[fbd_slot];
				g_vt_requeue_idx = fbd_slot;
				g_vt_need_requeue = true;
			}
		}
		if (out_buf == NULL || fbd.offset > out_buf->bytes ||
		    fbd.filled_len > out_buf->bytes - fbd.offset) {
			return EIO;
		}
		if (fbd.filled_len > f->out_capacity) {
			f->out_bytes = fbd.filled_len;
			return ENOSPC;
		}
		cache_invalidate(out_buf->kva, out_buf->bytes);
		if (fbd.filled_len > 0u) {
			err = copyout((const void *)(out_buf->kva + fbd.offset),
			    (user_addr_t)f->out_ptr, (size_t)fbd.filled_len);
			if (err != 0) {
				return err;
			}
		}
		f->out_bytes = fbd.filled_len;
		if ((fbd.picture_type & VAYU_HFI_PICTURE_IDR) != 0u) {"""

VT_HUNK_14_DEC_OLD = """		if (fbd.error != 0u) {
			return EIO;
		}
		for (uint32_t i = 0u; i < g_output_n; i++) {
			if (g_output[i].iova == fbd.packet_buffer) {
				out_buf = &g_output[i];
				g_vt_requeue_idx = i;
				g_vt_need_requeue = true;
				break;
			}
		}
		if (out_buf == NULL || fbd.offset > out_buf->bytes ||
		    fbd.filled_len > out_buf->bytes - fbd.offset) {
			return EIO;
		}
		if (fbd.filled_len > f->out_capacity) {
			f->out_bytes = fbd.filled_len;
			return ENOSPC;
		}
		cache_invalidate(out_buf->kva, out_buf->bytes);
		if (fbd.filled_len > 0u) {
			err = copyout((const void *)(out_buf->kva + fbd.offset),
			    (user_addr_t)f->out_ptr, (size_t)fbd.filled_len);
			if (err != 0) {
				return err;
			}
		}
		f->out_bytes = fbd.filled_len;
	}"""

VT_HUNK_14_DEC_NEW = """		if (fbd.error != 0u) {
			return EIO;
		}
		/* F47_01_VT_DEC_FBD_TRACK */
		{
			uint32_t fbd_slot = VENUS_OUTPUT_MAX;
			if (vayu_hfi_f47_tracker_on_fbd(&g_f47_tr, fbd.packet_buffer, fbd.error,
			    fbd.filled_len, &fbd_slot) && fbd_slot < g_output_n) {
				out_buf = &g_output[fbd_slot];
				g_vt_requeue_idx = fbd_slot;
				g_vt_need_requeue = true;
			}
		}
		if (out_buf == NULL || fbd.offset > out_buf->bytes ||
		    fbd.filled_len > out_buf->bytes - fbd.offset) {
			return EIO;
		}
		if (fbd.filled_len > f->out_capacity) {
			f->out_bytes = fbd.filled_len;
			return ENOSPC;
		}
		cache_invalidate(out_buf->kva, out_buf->bytes);
		if (fbd.filled_len > 0u) {
			err = copyout((const void *)(out_buf->kva + fbd.offset),
			    (user_addr_t)f->out_ptr, (size_t)fbd.filled_len);
			if (err != 0) {
				return err;
			}
		}
		f->out_bytes = fbd.filled_len;
	}"""

VT_HUNK_15_OLD = """		g_vt_out_primed = false;
		g_vt_need_requeue = false;
		if (!hfi_wait(VAYU_HFI_MSG_SESSION_FLUSH, 1000u, &sz)) {"""

VT_HUNK_15_NEW = """		/* F47_01_VT_FLUSH_TRACK */
		vayu_hfi_f47_tracker_on_flush(&g_f47_tr);
		g_vt_out_primed = false;
		g_vt_need_requeue = false;
		if (!hfi_wait(VAYU_HFI_MSG_SESSION_FLUSH, 1000u, &sz)) {"""

# ---- Boot-arg Hunks (slightly different surrounding line in vayu-shared vs xnu8796) ------------

BOOTARG_PARSE_BODY = """	/* F47_01_BOOTARGS: opt-in single-variable VPU5 Frame 0+ encode knobs */
	{
		struct vayu_venus_f47_raw_args raw;

		memset(&raw, 0, sizeof(raw));
		(void)PE_parse_boot_argn("vayu_venus_f47", &raw.f47_umbrella, sizeof(raw.f47_umbrella));
		raw.has_mvs0_sw = PE_parse_boot_argn("vayu_venus_mvs0_sw", &raw.mvs0_sw, sizeof(raw.mvs0_sw));
		raw.has_core_usage = PE_parse_boot_argn("vayu_venus_core_usage", &raw.core_usage, sizeof(raw.core_usage));
		raw.has_work_mode = PE_parse_boot_argn("vayu_venus_work_mode", &raw.work_mode, sizeof(raw.work_mode));
		raw.has_work_route = PE_parse_boot_argn("vayu_venus_work_route", &raw.work_route, sizeof(raw.work_route));
		raw.has_out_ftb_min = PE_parse_boot_argn("vayu_venus_out_ftb_min", &raw.out_ftb_min, sizeof(raw.out_ftb_min));
		raw.has_recon_setbuf = PE_parse_boot_argn("vayu_venus_recon_setbuf", &raw.recon_setbuf, sizeof(raw.recon_setbuf));
		vayu_venus_f47_resolve_cfg(&raw, &g_f47_cfg);
		say("vayu-venus: F47-01: f47=%u mvs0_sw=%u core_usage=%u work_mode=%u low_lat=%u "
		    "work_route=%u out_ftb_min=%u recon_setbuf=%u\\n",
		    g_f47_cfg.umbrella ? 1u : 0u, g_f47_cfg.mvs0_sw ? 1u : 0u,
		    g_f47_cfg.core_usage ? 1u : 0u, g_f47_cfg.work_mode,
		    g_f47_cfg.low_latency ? 1u : 0u, g_f47_cfg.work_route,
		    g_f47_cfg.out_ftb_min, g_f47_cfg.recon_setbuf ? 1u : 0u);
	}"""

BOOTARG_SHARED_OLD = """	/* F44_01_VENUS_NC_BOOTARG + F46_08_VENUS_M2_BOOTARG */
	PE_parse_boot_argn("vayu_venus_nc", &g_nc_req, sizeof(g_nc_req));
	PE_parse_boot_argn("vayu_venus_vpu5_m2", &g_vpu5_m2, sizeof(g_vpu5_m2));"""

BOOTARG_SHARED_NEW = BOOTARG_SHARED_OLD + "\n" + BOOTARG_PARSE_BODY

BOOTARG_8796_OLD = """	/* F46_08_VENUS_M2_BOOTARG */
	PE_parse_boot_argn("vayu_venus_vpu5_m2", &g_vpu5_m2, sizeof(g_vpu5_m2));"""

BOOTARG_8796_NEW = BOOTARG_8796_OLD + "\n" + BOOTARG_PARSE_BODY


def patch_tree(tree_dir: Path, mode: str, do_apply: bool) -> int:
    venus_c = tree_dir / "bsd" / "dev" / "vayu_venus.c"
    hdr_dst = tree_dir / "bsd" / "sys" / HEADER_NAME
    if not venus_c.is_file():
        raise FileNotFoundError(f"Missing {venus_c}")
    if not HEADER_SRC.is_file():
        raise FileNotFoundError(f"Missing {HEADER_SRC}")

    orig = venus_c.read_text(encoding="utf-8")
    hunks: List[Tuple[str, str, str]] = [
        ("F47_01_VENUS_RECON_INCLUDE", HUNK_1_OLD, HUNK_1_NEW),
        ("F47_01_MVS0_SW_HANDSHAKE", HUNK_2_OLD, HUNK_2_NEW),
        ("F47_01_DBGQ_AND_TIMEOUT_DIAG", HUNK_3_OLD, HUNK_3_NEW),
        ("F47_01_INTERNAL_MAX_6", HUNK_4_OLD, HUNK_4_NEW),
        ("F47_01_HFI_WAIT_EBD_AND_RX_TRACK", HUNK_5_OLD, HUNK_5_NEW),
        ("F47_01_SESSION_PROPS_VPU5", HUNK_6_OLD, HUNK_6_NEW),
        ("F47_01_OUT_FTB_MIN", HUNK_7_OLD, HUNK_7_NEW),
        ("F47_01_TRACKER_AND_RECON_BUFFERS", HUNK_8_OLD, HUNK_8_NEW),
        ("F47_01_M2_ENCODE_DIAG", HUNK_9_OLD, HUNK_9_NEW),
    ]
    if mode == "vayu-shared":
        hunks.extend([
            ("F47_01_VT_SESSION_INIT_DIAG", VT_HUNK_10_OLD, VT_HUNK_10_NEW),
            ("F47_01_VT_ENC_PROPS", VT_HUNK_11_OLD, VT_HUNK_11_NEW),
            ("F47_01_VT_INPUT_SLOT_CYCLE", VT_HUNK_12_OLD, VT_HUNK_12_NEW),
            ("F47_01_VT_FTB_ETB_FBD", VT_HUNK_13_OLD, VT_HUNK_13_NEW),
            ("F47_01_VT_ENC_FBD_TRACK", VT_HUNK_14_ENC_OLD, VT_HUNK_14_ENC_NEW),
            ("F47_01_VT_DEC_FBD_TRACK", VT_HUNK_14_DEC_OLD, VT_HUNK_14_DEC_NEW),
            ("F47_01_VT_FLUSH_TRACK", VT_HUNK_15_OLD, VT_HUNK_15_NEW),
            ("F47_01_BOOTARGS", BOOTARG_SHARED_OLD, BOOTARG_SHARED_NEW),
        ])
    else:
        hunks.append(("F47_01_BOOTARGS", BOOTARG_8796_OLD, BOOTARG_8796_NEW))

    # Pass 1
    pass1 = orig
    applied1 = 0
    for marker, old, new in hunks:
        pass1, did = apply_hunk(pass1, marker, old, new, str(venus_c))
        if did:
            applied1 += 1

    # Brace/delimiter balance check on Pass 1 output
    check_c_delimiters(pass1, str(venus_c))
    hdr_text = HEADER_SRC.read_text(encoding="utf-8")
    check_c_delimiters(hdr_text, str(HEADER_SRC))

    # Pass 2 idempotency verification (in memory!)
    pass2 = pass1
    applied2 = 0
    for marker, old, new in hunks:
        pass2, did = apply_hunk(pass2, marker, old, new, str(venus_c))
        if did:
            applied2 += 1
    if applied2 != 0 or pass2 != pass1:
        raise RuntimeError(f"{venus_c}: Pass 2 NOT idempotent (applied2={applied2})")

    if do_apply:
        hdr_dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(HEADER_SRC, hdr_dst)
        if pass1 != orig:
            tmp_path = venus_c.with_suffix(".c.f47tmp")
            tmp_path.write_text(pass1, encoding="utf-8")
            os.replace(tmp_path, venus_c)
        print(
            f"APPLY_OK [{mode}] {venus_c}: {applied1}/{len(hunks)} hunks applied, "
            f"pass2=0 (byte-identical), delimiters balanced, installed {hdr_dst}"
        )
    else:
        print(
            f"CHECK_OK [{mode}] {venus_c}: {applied1}/{len(hunks)} hunks ready, "
            f"pass2=0 (byte-identical), delimiters balanced (read-only)"
        )
    return applied1


def main() -> int:
    ap = argparse.ArgumentParser(description="F47-01 SM8150 Venus VPU5 Frame 0+ Encode Patcher")
    ap.add_argument("--vayu-shared", type=Path, help="Path to XNU-12377 vayu-shared tree")
    ap.add_argument("--xnu8796", type=Path, action="append", help="Path to XNU-8796 tree (repeatable)")
    ap.add_argument("--check", action="store_true", help="Strictly read-only dry-run check")
    ap.add_argument("--apply", action="store_true", help="Apply patches to target tree(s)")
    args = ap.parse_args()

    if not args.vayu_shared and not args.xnu8796:
        ap.error("Specify at least one of --vayu-shared or --xnu8796")
    if args.check and args.apply:
        ap.error("Specify either --check or --apply, not both")
    do_apply = bool(args.apply)

    if args.vayu_shared:
        patch_tree(args.vayu_shared, "vayu-shared", do_apply)
    if args.xnu8796:
        for t in args.xnu8796:
            patch_tree(t, "xnu8796", do_apply)
    return 0


if __name__ == "__main__":
    sys.exit(main())

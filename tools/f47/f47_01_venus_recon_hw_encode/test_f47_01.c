/*
 * Host ASan+UBSan unit test suite for F47-01 SM8150 Venus VPU5 Frame 0+ Encode Fix.
 *
 * Build & run (GCC & Clang):
 *   gcc -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -Wshadow \
 *       -fsanitize=address,undefined test_f47_01.c -o /tmp/test_f47_01_gcc && /tmp/test_f47_01_gcc
 *   clang -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -Wshadow \
 *       -fsanitize=address,undefined test_f47_01.c -o /tmp/test_f47_01_clang && /tmp/test_f47_01_clang
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_venus_f47_recon_logic.h"

static unsigned g_pass = 0;
static unsigned g_fail = 0;

#define CHECK(cond, msg)                                                              \
	do {                                                                          \
		if (cond) {                                                           \
			g_pass++;                                                     \
		} else {                                                              \
			g_fail++;                                                     \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
		}                                                                     \
	} while (0)

static void
test_recon_0x9_policy_and_setbuf(void)
{
	uint32_t pkt[16];
	uint32_t sz;

	/* Types 4..8 are always internal DMA types; 1..3 are never. */
	CHECK(!vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_INPUT, false), "INPUT never SET_BUFFERS");
	CHECK(!vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_OUTPUT, false), "OUTPUT never SET_BUFFERS");
	CHECK(!vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_OUTPUT2, true), "OUTPUT2 never SET_BUFFERS");
	CHECK(vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_INTERNAL_PERSIST, false), "PERSIST=4 always");
	CHECK(vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_INTERNAL_PERSIST_1, false), "PERSIST_1=5 always");
	CHECK(vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_INTERNAL_SCRATCH, false), "SCRATCH=6 always");
	CHECK(vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_INTERNAL_SCRATCH_1, false), "SCRATCH_1=7 always");
	CHECK(vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_INTERNAL_SCRATCH_2, false), "SCRATCH_2=8 always");

	/* RECON (0x9): disabled by default (vayu-r-oss ground truth), enabled when opt-in true. */
	CHECK(!vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_INTERNAL_RECON, false),
	    "RECON=9 skipped by default per vayu-r-oss");
	CHECK(vayu_hfi_f47_is_internal_dma_type(VAYU_HFI_F47_BUF_INTERNAL_RECON, true),
	    "RECON=9 enabled with opt-in flag");

	/* Live i27_f46_final_5140.log:12681 record: type 9, size 1445888, min 2, min_host 2, actual 2. */
	CHECK(vayu_hfi_f47_plan_internal_count(VAYU_HFI_F47_BUF_INTERNAL_RECON, 1445888u, 2u, 2u, 8u, false) == 0u,
	    "RECON count=0 when recon_setbuf=false");
	CHECK(vayu_hfi_f47_plan_internal_count(VAYU_HFI_F47_BUF_INTERNAL_RECON, 1445888u, 2u, 2u, 8u, true) == 2u,
	    "RECON count=2 when recon_setbuf=true");
	CHECK(vayu_hfi_f47_plan_internal_count(VAYU_HFI_F47_BUF_INTERNAL_RECON, 1445888u, 3u, 0u, 8u, true) == 3u,
	    "RECON uses max(min, actual)");
	CHECK(vayu_hfi_f47_plan_internal_count(VAYU_HFI_F47_BUF_INTERNAL_SCRATCH_2, 7651328u, 1u, 1u, 8u, false) == 1u,
	    "SCRATCH_2 count=1");
	CHECK(vayu_hfi_f47_plan_internal_count(VAYU_HFI_F47_BUF_INTERNAL_SCRATCH_2, 0u, 1u, 1u, 8u, false) == 0u,
	    "size=0 yields count=0");

	/* Build SET_BUFFERS for RECON (0x9): rejected when false, exact 36B when true. */
	memset(pkt, 0xaa, sizeof(pkt));
	sz = vayu_hfi_f47_build_set_internal_buffer(pkt, 16u, 0x5e551001u,
	    VAYU_HFI_F47_BUF_INTERNAL_RECON, 1445888u, 0x27000000u, false);
	CHECK(sz == 0u, "SET_BUFFERS(RECON) refused when opt-in false");

	memset(pkt, 0xaa, sizeof(pkt));
	sz = vayu_hfi_f47_build_set_internal_buffer(pkt, 16u, 0x5e551001u,
	    VAYU_HFI_F47_BUF_INTERNAL_RECON, 1445888u, 0x27000000u, true);
	CHECK(sz == 36u, "SET_BUFFERS(RECON) exact 36 bytes");
	CHECK(pkt[0] == 36u, "SET_BUFFERS[0] size");
	CHECK(pkt[1] == 0x00011002u, "SET_BUFFERS[1] cmd");
	CHECK(pkt[2] == 0x5e551001u, "SET_BUFFERS[2] session_id");
	CHECK(pkt[3] == 0x00000009u, "SET_BUFFERS[3] HFI_BUFFER_COMMON_INTERNAL_RECON");
	CHECK(pkt[4] == 1445888u, "SET_BUFFERS[4] buffer_size");
	CHECK(pkt[5] == 0u, "SET_BUFFERS[5] extra_data_size");
	CHECK(pkt[6] == 1445888u, "SET_BUFFERS[6] min_buffer_size");
	CHECK(pkt[7] == 1u, "SET_BUFFERS[7] num_buffers");
	CHECK(pkt[8] == 0x27000000u, "SET_BUFFERS[8] device_addr");

	/* Reject INPUT/OUTPUT even when allow_recon_setbuf=true. */
	CHECK(vayu_hfi_f47_build_set_internal_buffer(pkt, 16u, 0x5e551001u,
	    VAYU_HFI_F47_BUF_INPUT, 1417216u, 0x25b00000u, true) == 0u, "SET_BUFFERS(INPUT) always rejected");
	CHECK(vayu_hfi_f47_build_set_internal_buffer(pkt, 16u, 0x5e551001u,
	    VAYU_HFI_F47_BUF_OUTPUT, 1048576u, 0x25f0e000u, true) == 0u, "SET_BUFFERS(OUTPUT) always rejected");
}

static void
test_etb_64b_and_ftb_44b_exact_layout(void)
{
	uint32_t pkt[20];
	struct vayu_hfi_f47_etb_params ep;
	struct vayu_hfi_f47_ftb_params fp;
	uint32_t sz;

	/* Exact 64B uncompressed ETB vs vayu-r-oss vidc_hfi.h:429-446. */
	memset(&ep, 0, sizeof(ep));
	ep.session_id = 0x5e551001u;
	ep.view_id = 0u;
	ep.timestamp_us = 0x0000000100008235ull;
	ep.flags = 0x00000001u; /* HFI_BUFFERFLAG_EOS */
	ep.mark_target = 0x11223344u;
	ep.mark_data = 0x55667788u;
	ep.alloc_len = 1417216u;
	ep.filled_len = 1413120u;
	ep.offset = 0u;
	ep.input_tag = 7u;
	ep.packet_buffer = 0x25b00000u;
	ep.extradata_buffer = 0x25c5a000u;

	memset(pkt, 0xcc, sizeof(pkt));
	sz = vayu_hfi_f47_build_etb_uncompressed(pkt, 20u, &ep);
	CHECK(sz == 64u, "ETB uncompressed exact 64 bytes");
	CHECK(vayu_hfi_f47_verify_etb_uncompressed(pkt, sz), "ETB verify ok");
	CHECK(pkt[0] == 64u, "ETB[0] size");
	CHECK(pkt[1] == 0x00211004u, "ETB[1] HFI_CMD_SESSION_EMPTY_BUFFER");
	CHECK(pkt[2] == 0x5e551001u, "ETB[2] session_id");
	CHECK(pkt[3] == 0u, "ETB[3] view_id");
	CHECK(pkt[4] == 0x00000001u, "ETB[4] time_stamp_hi");
	CHECK(pkt[5] == 0x00008235u, "ETB[5] time_stamp_lo");
	CHECK(pkt[6] == 0x00000001u, "ETB[6] flags");
	CHECK(pkt[7] == 0x11223344u, "ETB[7] mark_target");
	CHECK(pkt[8] == 0x55667788u, "ETB[8] mark_data");
	CHECK(pkt[9] == 1417216u, "ETB[9] alloc_len");
	CHECK(pkt[10] == 1413120u, "ETB[10] filled_len");
	CHECK(pkt[11] == 0u, "ETB[11] offset");
	CHECK(pkt[12] == 7u, "ETB[12] input_tag");
	CHECK(pkt[13] == 0x25b00000u, "ETB[13] packet_buffer");
	CHECK(pkt[14] == 0x25c5a000u, "ETB[14] extra_data_buffer");
	CHECK(pkt[15] == 0u, "ETB[15] rgData[0]");

	/* Negative ETB checks: short buffer, OOB offset+filled_len, zero IOVA. */
	CHECK(vayu_hfi_f47_build_etb_uncompressed(pkt, 15u, &ep) == 0u, "ETB rejects <16 words");
	ep.filled_len = ep.alloc_len + 1u;
	CHECK(vayu_hfi_f47_build_etb_uncompressed(pkt, 20u, &ep) == 0u, "ETB rejects filled_len > alloc_len");
	ep.filled_len = 100u;
	ep.offset = ep.alloc_len;
	CHECK(vayu_hfi_f47_build_etb_uncompressed(pkt, 20u, &ep) == 0u, "ETB rejects offset+filled > alloc");
	ep.offset = 0u;
	ep.packet_buffer = 0u;
	CHECK(vayu_hfi_f47_build_etb_uncompressed(pkt, 20u, &ep) == 0u, "ETB rejects zero IOVA");

	/* Exact 44B FTB vs vayu-r-oss vidc_hfi.h:466-478. */
	memset(&fp, 0, sizeof(fp));
	fp.session_id = 0x5e551001u;
	fp.output_buffer_type = VAYU_HFI_F47_BUF_OUTPUT; /* type 2 -> stream_id 0 */
	fp.offset = 0u;
	fp.alloc_len = 1048576u;
	fp.filled_len = 0u;
	fp.output_tag = 3u;
	fp.packet_buffer = 0x25f0e000u;
	fp.extradata_buffer = 0u;
	fp.extradata_size = 0u;

	memset(pkt, 0xdd, sizeof(pkt));
	sz = vayu_hfi_f47_build_ftb(pkt, 20u, &fp);
	CHECK(sz == 44u, "FTB exact 44 bytes");
	CHECK(vayu_hfi_f47_verify_ftb(pkt, sz), "FTB verify ok");
	CHECK(pkt[0] == 44u, "FTB[0] size");
	CHECK(pkt[1] == 0x00211005u, "FTB[1] HFI_CMD_SESSION_FILL_BUFFER");
	CHECK(pkt[2] == 0x5e551001u, "FTB[2] session_id");
	CHECK(pkt[3] == 0u, "FTB[3] stream_id=0 for HFI_BUFFER_OUTPUT");
	CHECK(pkt[4] == 0u, "FTB[4] offset");
	CHECK(pkt[5] == 1048576u, "FTB[5] alloc_len");
	CHECK(pkt[6] == 0u, "FTB[6] filled_len");
	CHECK(pkt[7] == 3u, "FTB[7] output_tag");
	CHECK(pkt[8] == 0x25f0e000u, "FTB[8] packet_buffer");
	CHECK(pkt[9] == 0u, "FTB[9] extra_data_buffer");
	CHECK(pkt[10] == 0u, "FTB[10] rgData[0]");

	/* OUTPUT2 -> stream_id 1; invalid buffer type rejected. */
	fp.output_buffer_type = VAYU_HFI_F47_BUF_OUTPUT2;
	sz = vayu_hfi_f47_build_ftb(pkt, 20u, &fp);
	CHECK(sz == 44u && pkt[3] == 1u, "FTB OUTPUT2 maps to stream_id=1");
	fp.output_buffer_type = VAYU_HFI_F47_BUF_INPUT;
	CHECK(vayu_hfi_f47_build_ftb(pkt, 20u, &fp) == 0u, "FTB rejects INPUT buffer type");
	fp.output_buffer_type = VAYU_HFI_F47_BUF_OUTPUT;
	CHECK(vayu_hfi_f47_build_ftb(pkt, 10u, &fp) == 0u, "FTB rejects <11 words");
}

static void
test_vpu5_encoder_properties(void)
{
	uint32_t pkt[16];
	uint32_t sz;

	/* VIDEOCORES_USAGE (0x00002002) */
	sz = vayu_hfi_f47_build_videocores_usage(pkt, 16u, 0x5e551001u, VAYU_HFI_F47_CORE_ID_1);
	CHECK(sz == 24u, "VIDEOCORES_USAGE 24 bytes");
	CHECK(pkt[0] == 24u && pkt[1] == 0x00011001u && pkt[2] == 0x5e551001u &&
	    pkt[3] == 1u && pkt[4] == 0x00002002u && pkt[5] == 1u, "VIDEOCORES_USAGE exact words");
	CHECK(vayu_hfi_f47_build_videocores_usage(pkt, 16u, 0x5e551001u, 0u) == 0u, "VIDEOCORES_USAGE rejects 0");

	/* OPERATING_RATE (0x00002003) */
	sz = vayu_hfi_f47_build_operating_rate(pkt, 16u, 0x5e551001u, 30u);
	CHECK(sz == 24u && pkt[4] == 0x00002003u && pkt[5] == (30u << 16), "OPERATING_RATE 30fps Q16.16");
	CHECK(vayu_hfi_f47_build_operating_rate(pkt, 16u, 0x5e551001u, 0u) == 0u, "OPERATING_RATE rejects 0");

	/* VENC_LOW_LATENCY_MODE (0x02005022) */
	sz = vayu_hfi_f47_build_venc_low_latency(pkt, 16u, 0x5e551001u, true);
	CHECK(sz == 24u && pkt[4] == 0x02005022u && pkt[5] == 1u, "VENC_LOW_LATENCY enable=1");

	/* VENC_PERF_MODE (0x0200600e) */
	sz = vayu_hfi_f47_build_venc_perf_mode(pkt, 16u, 0x5e551001u, VAYU_HFI_F47_PERFMODE_MAX_QUALITY);
	CHECK(sz == 24u && pkt[4] == 0x0200600eu && pkt[5] == 1u, "VENC_PERF_MODE MAX_QUALITY");
	sz = vayu_hfi_f47_build_venc_perf_mode(pkt, 16u, 0x5e551001u, VAYU_HFI_F47_PERFMODE_POWER_SAVE);
	CHECK(sz == 24u && pkt[4] == 0x0200600eu && pkt[5] == 2u, "VENC_PERF_MODE POWER_SAVE");
	CHECK(vayu_hfi_f47_build_venc_perf_mode(pkt, 16u, 0x5e551001u, 99u) == 0u, "VENC_PERF_MODE rejects invalid");

	/* VPE_ROTATION (0x03007001): HFI_ROTATE_NONE=1, HFI_FLIP_NONE=1 */
	sz = vayu_hfi_f47_build_vpe_rotation(pkt, 16u, 0x5e551001u,
	    VAYU_HFI_F47_ROTATE_NONE, VAYU_HFI_F47_FLIP_NONE);
	CHECK(sz == 28u && pkt[4] == 0x03007001u && pkt[5] == 1u && pkt[6] == 1u, "VPE_ROTATION NONE/NONE");
	CHECK(vayu_hfi_f47_build_vpe_rotation(pkt, 16u, 0x5e551001u, 0u, 0u) == 0u, "VPE_ROTATION rejects 0/0");
}

static void
test_multi_ftb_and_ebd_fbd_any_order(void)
{
	static const uint32_t in_iovas[3] = { 0x25b00000u, 0x25c5a000u, 0x25db4000u };
	static const uint32_t out_iovas[4] = { 0x25f0e000u, 0x2600e000u, 0x2610e000u, 0x2620e000u };
	struct vayu_hfi_f47_frame_tracker tr;
	uint32_t slots[8];
	uint32_t n, in_slot = 99u, fbd_slot = 99u;
	uint32_t ebd_pkt[10];
	struct vayu_hfi_f47_ebd_info ebd;

	vayu_hfi_f47_tracker_init(&tr, in_iovas, 3u, out_iovas, 4u);

	/* Frame 0: prime ALL 4 FTBs! */
	vayu_hfi_f47_tracker_begin_frame(&tr);
	n = vayu_hfi_f47_tracker_collect_ftb_slots(&tr, slots, 8u);
	CHECK(n == 4u && slots[0] == 0u && slots[1] == 1u && slots[2] == 2u && slots[3] == 3u,
	    "Frame 0 primes all 4 output FTBs");
	for (uint32_t i = 0u; i < n; i++) {
		vayu_hfi_f47_tracker_mark_ftb_sent(&tr, slots[i]);
	}
	CHECK(tr.out_primed && tr.out_inflight_mask == 0xfu, "all 4 FTBs inflight & primed");

	CHECK(vayu_hfi_f47_tracker_acquire_in_slot(&tr, &in_slot) && in_slot == 0u, "Frame 0 acquires in_slot 0");

	/* Order A: FBD arrives BEFORE EBD! */
	CHECK(vayu_hfi_f47_tracker_on_fbd(&tr, out_iovas[2], 0u, 48123u, &fbd_slot) && fbd_slot == 2u,
	    "FBD matched out_slot 2 before EBD");
	CHECK(tr.in_inflight_mask == 0x1u, "in_slot 0 still inflight before late EBD");
	CHECK(tr.out_inflight_mask == 0xbu, "out_slot 2 released, slots 0,1,3 remain inflight");

	/* Frame 1 starts before Frame 0's late EBD arrives -> MUST pick in_slot 1 (no DMA clobber!) */
	vayu_hfi_f47_tracker_begin_frame(&tr);
	n = vayu_hfi_f47_tracker_collect_ftb_slots(&tr, slots, 8u);
	CHECK(n == 1u && slots[0] == 2u, "Frame 1 re-queues ONLY returned out_slot 2");
	vayu_hfi_f47_tracker_mark_ftb_sent(&tr, slots[0]);
	CHECK(tr.out_inflight_mask == 0xfu, "all 4 FTBs inflight again");

	CHECK(vayu_hfi_f47_tracker_acquire_in_slot(&tr, &in_slot) && in_slot == 1u,
	    "Frame 1 picks free in_slot 1 while slot 0 is still inflight");

	/* Late EBD for Frame 0 arrives now (EBD before Frame 1's FBD). */
	ebd_pkt[0] = 40u;
	ebd_pkt[1] = VAYU_HFI_F47_MSG_SESSION_EBD;
	ebd_pkt[2] = 0x5e551001u;
	ebd_pkt[3] = 0u; /* HFI_ERR_NONE */
	ebd_pkt[4] = 0u;
	ebd_pkt[5] = 1417216u;
	ebd_pkt[6] = 0u;
	ebd_pkt[7] = in_iovas[0];
	ebd_pkt[8] = 0u;
	ebd_pkt[9] = 0u;
	CHECK(vayu_hfi_f47_parse_ebd(ebd_pkt, 40u, &ebd), "parse EBD ok");
	CHECK(!vayu_hfi_f47_tracker_on_ebd(&tr, &ebd), "EBD err=0 is non-fatal");
	CHECK(tr.in_inflight_mask == 0x2u, "late EBD freed in_slot 0, slot 1 remains inflight");

	/* Order B: EBD with non-zero error fails fast! */
	ebd_pkt[3] = 0x1002u; /* HFI_ERR_SESSION_INVALID_PARAMETER */
	ebd_pkt[7] = in_iovas[1];
	CHECK(vayu_hfi_f47_parse_ebd(ebd_pkt, 40u, &ebd), "parse error EBD ok");
	CHECK(vayu_hfi_f47_tracker_on_ebd(&tr, &ebd), "EBD non-zero error signals fail-fast");
	CHECK(tr.ebd_error == 0x1002u && tr.in_inflight_mask == 0u, "EBD error captured & slot 1 freed");

	/* Post-FLUSH: re-primes ALL 4 FTBs. */
	vayu_hfi_f47_tracker_on_flush(&tr);
	n = vayu_hfi_f47_tracker_collect_ftb_slots(&tr, slots, 8u);
	CHECK(n == 4u && !tr.out_primed, "post-FLUSH re-primes all 4 FTBs");
}

static void
test_debug_queue_and_timeout_classifier(void)
{
	uint32_t dbg_pkt[16];
	struct vayu_hfi_f47_debug_msg dm;
	const char *msg = "VENC: mvs0 core power fail";
	size_t mlen = strlen(msg);
	struct vayu_hfi_f47_timeout_snap s;

	memset(dbg_pkt, 0, sizeof(dbg_pkt));
	dbg_pkt[0] = 52u;
	dbg_pkt[1] = VAYU_HFI_F47_MSG_SYS_DEBUG;
	dbg_pkt[2] = 0x10u; /* FATAL */
	dbg_pkt[3] = (uint32_t)mlen;
	dbg_pkt[4] = 0x00000002u;
	dbg_pkt[5] = 0x12345678u;
	memcpy(&dbg_pkt[6], msg, mlen);

	CHECK(vayu_hfi_f47_parse_debug_msg(dbg_pkt, 52u, &dm), "parse HFI_MSG_SYS_DEBUG ok");
	CHECK(dm.msg_type == 0x10u && dm.text_offset == 24u && dm.text_len == mlen, "debug msg fields");
	CHECK(dm.timestamp == 0x0000000212345678ull, "debug msg 64-bit timestamp");
	CHECK(memcmp(((const uint8_t *)dbg_pkt) + dm.text_offset, msg, dm.text_len) == 0, "debug msg payload");

	/* Exact i27_f46_final_5140.log:2697-2698 hardware snapshot -> MVS0_GDSC_COLLAPSED! */
	memset(&s, 0, sizeof(s));
	s.gdscr_mvsc = 0xf8226000u;
	s.gdscr_mvs0 = 0x00226002u; /* PWR_ON bit 31 == 0! */
	s.mmcc0_status = 0x5u;
	s.mmcc0_ctrl = 0x1u;
	s.ctrl_status = 0x1u;
	CHECK(vayu_hfi_f47_classify_timeout(&s) == VAYU_F47_CAUSE_MVS0_GDSC_COLLAPSED,
	    "i27-f46 snapshot classified as MVS0_GDSC_COLLAPSED");

	/* Video NoC error takes priority over GDSC collapse. */
	s.vcodec0_noc_vld = 0x1u;
	CHECK(vayu_hfi_f47_classify_timeout(&s) == VAYU_F47_CAUSE_NOC_ERROR, "NoC error classified");

	/* EBD error takes top priority. */
	s.ebd_seen = true;
	s.ebd_error = 0x1002u;
	CHECK(vayu_hfi_f47_classify_timeout(&s) == VAYU_F47_CAUSE_EBD_ERROR, "EBD error classified");

	/* Healthy mvs0 + unread CMDQ -> CMDQ_UNREAD_ARM9_HUNG. */
	memset(&s, 0, sizeof(s));
	s.gdscr_mvsc = 0xf8226000u;
	s.gdscr_mvs0 = 0xf8226000u;
	s.ctrl_status = 0x1u;
	s.cmdq_rd = 100u;
	s.cmdq_wr = 116u;
	CHECK(vayu_hfi_f47_classify_timeout(&s) == VAYU_F47_CAUSE_CMDQ_UNREAD, "unread CMDQ classified");

	/* Healthy mvs0 + read CMDQ + WFI -> ARM9_WFI_NO_FBD. */
	s.cmdq_rd = 116u;
	s.cpu_status = 0x1u;
	CHECK(vayu_hfi_f47_classify_timeout(&s) == VAYU_F47_CAUSE_ARM9_WFI_NO_FBD, "ARM9 WFI classified");

	/* Healthy mvs0 + read CMDQ + active -> ARM9_BUSY_STALL. */
	s.cpu_status = 0x0u;
	CHECK(vayu_hfi_f47_classify_timeout(&s) == VAYU_F47_CAUSE_ARM9_BUSY_STALL, "ARM9 busy stall classified");

	/* CTRL error bits -> HFI_CTRL_ERROR. */
	s.ctrl_status = 0x5u;
	CHECK(vayu_hfi_f47_classify_timeout(&s) == VAYU_F47_CAUSE_CTRL_ERROR, "CTRL error classified");
	CHECK(strcmp(vayu_hfi_f47_timeout_cause_name(VAYU_F47_CAUSE_MVS0_GDSC_COLLAPSED),
	    "MVS0_GDSC_COLLAPSED") == 0, "cause name string");
}

static void
test_bootarg_resolver(void)
{
	struct vayu_venus_f47_raw_args raw;
	struct vayu_venus_f47_cfg cfg;

	/* Default (all 0): preserves F46-08 behavior verbatim. */
	memset(&raw, 0, sizeof(raw));
	vayu_venus_f47_resolve_cfg(&raw, &cfg);
	CHECK(!cfg.umbrella && !cfg.mvs0_sw && !cfg.core_usage && !cfg.recon_setbuf &&
	    cfg.work_mode == 2u && !cfg.low_latency && cfg.work_route == 2u && cfg.out_ftb_min == 2u,
	    "default cfg preserves F46-08 behavior");

	/* Umbrella vayu_venus_f47=1: activates proven vayu-r-oss Frame 0+ bundle (recon_setbuf stays false!). */
	raw.f47_umbrella = 1u;
	vayu_venus_f47_resolve_cfg(&raw, &cfg);
	CHECK(cfg.umbrella && cfg.mvs0_sw && cfg.core_usage && !cfg.recon_setbuf &&
	    cfg.work_mode == 1u && cfg.low_latency && cfg.work_route == 2u && cfg.out_ftb_min == 4u,
	    "umbrella=1 activates F47-01 fix bundle");

	/* Single-variable override: disable mvs0_sw, force work_mode=2, enable recon_setbuf=1. */
	raw.has_mvs0_sw = true;
	raw.mvs0_sw = 0u;
	raw.has_work_mode = true;
	raw.work_mode = 2u;
	raw.has_recon_setbuf = true;
	raw.recon_setbuf = 1u;
	vayu_venus_f47_resolve_cfg(&raw, &cfg);
	CHECK(!cfg.mvs0_sw && cfg.core_usage && cfg.recon_setbuf &&
	    cfg.work_mode == 2u && !cfg.low_latency && cfg.out_ftb_min == 4u,
	    "single-variable overrides work cleanly over umbrella");
}

int
main(void)
{
	test_recon_0x9_policy_and_setbuf();
	test_etb_64b_and_ftb_44b_exact_layout();
	test_vpu5_encoder_properties();
	test_multi_ftb_and_ebd_fbd_any_order();
	test_debug_queue_and_timeout_classifier();
	test_bootarg_resolver();

	printf("test_f47_01: PASS=%u FAIL=%u\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}

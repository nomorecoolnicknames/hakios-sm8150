/*
 * Copyright (c) 2026 HakiOS (vayu port). All rights reserved.
 *
 * test_f44_02.c -- Track F44-02 C11 ASan+UBSan Host Test Suite
 * SM8150 Venus Multi-OS Backport for XNU-8796 (iOS 16.5 & macOS 13.4).
 *
 * Compile & run (GCC 11+ or Clang 14+):
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g \
 *       test_f44_02.c -o test_f44_02 && ./test_f44_02
 *   clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g \
 *       test_f44_02.c -o test_f44_02 && ./test_f44_02
 *
 * Optional header parity check against patched bsd/sys/vayu_venus_pwr.h:
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g \
 *       -DF44_02_CHECK_PATCHED_PWR_H -I/path/to/patched/bsd/sys \
 *       test_f44_02.c -o test_f44_02 && ./test_f44_02
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_venus_xnu8796_f44_logic.h"

#ifdef F44_02_CHECK_PATCHED_PWR_H
#include "vayu_venus_pwr.h"
#endif

static unsigned g_pass = 0u;
static unsigned g_fail = 0u;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

/* ---- 1. F42-06 Power Plan & Mode 4 Hardware State-Machine Tests --------------------------------- */

static void
test_power_plans_and_mode4(void)
{
	uint8_t plan[VAYU_V8796_STEP_COUNT];
	uint8_t down[VAYU_V8796_STEP_COUNT];
	struct vayu_v8796_hw hw;

	/* Modes 0..3 unchanged: 15 steps each, mmcc_control = -1, 1, 0, 1 */
	CHECK(vayu_v8796_power_plan(0u, plan, sizeof(plan)) == 15u, "mode 0 has 15 steps");
	CHECK(vayu_v8796_power_plan(1u, plan, sizeof(plan)) == 15u, "mode 1 has 15 steps");
	CHECK(vayu_v8796_power_plan(2u, plan, sizeof(plan)) == 15u, "mode 2 has 15 steps");
	CHECK(vayu_v8796_power_plan(3u, plan, sizeof(plan)) == 15u, "mode 3 has 15 steps");
	CHECK(vayu_v8796_mmcc_control(0u) == -1, "mode 0 mmcc=-1 (fatal)");
	CHECK(vayu_v8796_mmcc_control(1u) == 1, "mode 1 mmcc=1");
	CHECK(vayu_v8796_mmcc_control(2u) == 0, "mode 2 mmcc=0");
	CHECK(vayu_v8796_mmcc_control(3u) == 1, "mode 3 mmcc=1");
	CHECK(vayu_v8796_mmcc_control(4u) == 1, "mode 4 mmcc=1 (tolerant)");
	CHECK(!vayu_v8796_mmcc_deferred(0u) && !vayu_v8796_mmcc_deferred(1u) &&
	      !vayu_v8796_mmcc_deferred(2u) && !vayu_v8796_mmcc_deferred(3u), "modes 0..3 not deferred");
	CHECK(vayu_v8796_mmcc_deferred(4u), "mode 4 mmcc deferred");

	/* Mode 4: exact 19-step forward sequence & 17-step reverse teardown */
	unsigned n4 = vayu_v8796_power_plan(VAYU_V8796_MODE_GDSC_THEN_REST, plan, sizeof(plan));
	CHECK(n4 == 19u, "mode 4 has exact 19 steps");
	CHECK(plan[0] == VAYU_V8796_STEP_RAILS, "m4[0] RAILS");
	CHECK(plan[1] == VAYU_V8796_STEP_BCM, "m4[1] BCM");
	CHECK(plan[2] == VAYU_V8796_STEP_GCC_AHB, "m4[2] GCC_AHB");
	CHECK(plan[3] == VAYU_V8796_STEP_CC_XO, "m4[3] CC_XO");
	CHECK(plan[4] == VAYU_V8796_STEP_GCC_XO, "m4[4] GCC_XO");
	CHECK(plan[5] == VAYU_V8796_STEP_PLL0, "m4[5] PLL0");
	CHECK(plan[6] == VAYU_V8796_STEP_IRIS_RCG, "m4[6] IRIS_RCG");
	CHECK(plan[7] == VAYU_V8796_STEP_IRIS_AHB, "m4[7] IRIS_AHB");
	CHECK(plan[8] == VAYU_V8796_STEP_GDSC_MVSC, "m4[8] GDSC_MVSC");
	CHECK(plan[9] == VAYU_V8796_STEP_MVSC_CORE, "m4[9] MVSC_CORE");
	CHECK(plan[10] == VAYU_V8796_STEP_GCC_AXIC, "m4[10] GCC_AXIC");
	CHECK(plan[11] == VAYU_V8796_STEP_GDSC_MVS0, "m4[11] GDSC_MVS0");
	CHECK(plan[12] == VAYU_V8796_STEP_MVS0_CORE, "m4[12] MVS0_CORE");
	CHECK(plan[13] == VAYU_V8796_STEP_GCC_AXI0, "m4[13] GCC_AXI0");
	CHECK(plan[14] == VAYU_V8796_STEP_GDSC_MVS1, "m4[14] GDSC_MVS1");
	CHECK(plan[15] == VAYU_V8796_STEP_MVS1_CORE, "m4[15] MVS1_CORE");
	CHECK(plan[16] == VAYU_V8796_STEP_GCC_AXI1, "m4[16] GCC_AXI1");
	CHECK(plan[17] == VAYU_V8796_STEP_MMCC_HANDSHAKE, "m4[17] MMCC_HANDSHAKE");
	CHECK(plan[18] == VAYU_V8796_STEP_RESETS, "m4[18] RESETS");

	unsigned d4 = vayu_v8796_teardown_plan(VAYU_V8796_MODE_GDSC_THEN_REST, down, sizeof(down));
	CHECK(d4 == 17u, "mode 4 teardown has exact 17 steps");
	CHECK(down[0] == VAYU_V8796_STEP_MMCC_HANDSHAKE, "down[0] MMCC first");
	CHECK(down[16] == VAYU_V8796_STEP_BCM, "down[16] BCM last");
	CHECK(vayu_v8796_power_plan(4u, plan, 5u) == 0u, "small buffer rejected");
	CHECK(vayu_v8796_power_plan(4u, NULL, 32u) == 0u, "NULL buffer rejected");

	/* Reproduce pre-fix Mode 1 failure: gcc video_axi0 (0xb024) stuck at 0x80004221 before GDSC_MVS0 */
	vayu_v8796_hw_init(&hw, true, true);
	CHECK(!vayu_v8796_power_up(&hw, VAYU_V8796_MODE_CLOCKS_FIRST_1, 0x3u, 1u), "mode 1 fails before GDSC");
	CHECK(hw.fail_reason == VAYU_V8796_PWR_ERR_GCC_AXIC_CLK_OFF, "mode 1 fails on AXI before GDSC_MVSC");

	/* Mode 4 with g_voted=0 fails on SM8150 voted branch (0x8f4 reads 0) */
	vayu_v8796_hw_init(&hw, true, true);
	CHECK(!vayu_v8796_power_up(&hw, VAYU_V8796_MODE_GDSC_THEN_REST, 0x3u, 0u), "mode 4 requires g_voted=1");
	CHECK(hw.fail_reason == VAYU_V8796_PWR_ERR_VOTED_CLK, "fails on voted branch when g_voted=0");
	CHECK(hw.failed_step == VAYU_V8796_STEP_IRIS_AHB, "failed at IRIS_AHB");
	vayu_v8796_power_down(&hw, VAYU_V8796_MODE_GDSC_THEN_REST);
	CHECK(!hw.teardown_order_violation, "rollback after IRIS_AHB has no order violation");

	/* Mode 4 with mask=0x3, g_voted=1, MMCC ACK: FULL SUCCESS */
	vayu_v8796_hw_init(&hw, true, true);
	CHECK(vayu_v8796_power_up(&hw, VAYU_V8796_MODE_GDSC_THEN_REST, 0x3u, 1u), "mode 4 mask=0x3 succeeds");
	CHECK(hw.up_trace_len == 19u, "19 steps executed");
	CHECK(hw.pll0_on && hw.iris_rcg_set, "PLL0 + RCG up");
	CHECK((hw.gdscr_mvsc & VAYU_V8796_GDSCR_PWR_ON) != 0u, "GDSC mvsc PWR_ON");
	CHECK((hw.gdscr_mvs0 & VAYU_V8796_GDSCR_PWR_ON) != 0u, "GDSC mvs0 PWR_ON");
	CHECK((hw.gdscr_mvs0 & VAYU_V8796_GDSCR_HW_CONTROL) != 0u, "GDSC mvs0 HW_CONTROL set after MMCC ACK");
	CHECK(hw.cbcr_gcc_axi0 == 0x00004221u, "gcc video_axi0 0xb024 -> 0x4221 (CLK_OFF=0)");
	CHECK(hw.mmcc0_acked && hw.mmcc0_ctrl == 1u, "MMCC0 acked with ctrl=1");
	CHECK(!hw.mvs1_touched && !hw.axi1_touched && hw.reset_axi1_cnt == 0u, "mask=0x3 never touches mvs1/axi1");
	CHECK(hw.reset_axic_cnt == 1u && hw.reset_mvsc_cnt == 1u && hw.reset_axi0_cnt == 1u, "active resets pulsed");
	CHECK(hw.wrapper_intr_mask == 0u, "resets step masks wrapper intr to 0");

	/* Safe reverse teardown of Mode 4 */
	vayu_v8796_power_down(&hw, VAYU_V8796_MODE_GDSC_THEN_REST);
	CHECK(!hw.teardown_order_violation, "mode 4 reverse teardown zero order violations");
	CHECK(hw.fail_reason == VAYU_V8796_PWR_OK, "teardown clean");
	CHECK(!hw.ours_gcc_ahb && !hw.ours_gcc_axic && !hw.ours_gcc_axi0 && !hw.ours_pll0 &&
	      !hw.ours_iris_ahb && !hw.ours_mvsc_core && !hw.ours_mvs0_core &&
	      !hw.ours_gdsc[0] && !hw.ours_gdsc[1] && !hw.ours_wrapper[1], "all owned resources released");
	CHECK(!hw.bcm_mm3_on, "MM3 BCM given back");
	CHECK(hw.rails_on && hw.bcm_shared_on, "shared rails & SH0/MC0/ACV stay up");

	/* Mode 4 with MMCC NO ACK -> tolerant fallback keeps SW control (HW_CONTROL == 0) */
	vayu_v8796_hw_init(&hw, false, false);
	CHECK(vayu_v8796_power_up(&hw, VAYU_V8796_MODE_GDSC_THEN_REST, 0x3u, 1u), "mode 4 tolerates MMCC no-ack");
	CHECK(!hw.mmcc0_acked, "MMCC0 recorded no-ack");
	CHECK((hw.gdscr_mvs0 & VAYU_V8796_GDSCR_PWR_ON) != 0u, "mvs0 remains PWR_ON");
	CHECK((hw.gdscr_mvs0 & VAYU_V8796_GDSCR_HW_CONTROL) == 0u, "mvs0 stays SW-controlled (HW_CONTROL=0)");
	vayu_v8796_power_down(&hw, VAYU_V8796_MODE_GDSC_THEN_REST);
	CHECK(!hw.teardown_order_violation, "no-ack teardown clean");

	/* Mode 4 with mask=0x7 (all 3 GDSCs) */
	vayu_v8796_hw_init(&hw, true, true);
	CHECK(vayu_v8796_power_up(&hw, VAYU_V8796_MODE_GDSC_THEN_REST, 0x7u, 1u), "mode 4 mask=0x7 succeeds");
	CHECK(hw.mvs1_touched && hw.axi1_touched && hw.reset_axi1_cnt == 1u && hw.mmcc1_acked, "mvs1/axi1 active");
	CHECK(hw.cbcr_gcc_axi1 == 0x00004221u, "gcc video_axi1 0xb028 -> 0x4221");
	vayu_v8796_power_down(&hw, VAYU_V8796_MODE_GDSC_THEN_REST);
	CHECK(!hw.teardown_order_violation, "mask=0x7 teardown clean");

	/* Mode 4 with mask=0x1 (mvsc only) */
	vayu_v8796_hw_init(&hw, true, true);
	CHECK(vayu_v8796_power_up(&hw, VAYU_V8796_MODE_GDSC_THEN_REST, 0x1u, 1u), "mode 4 mask=0x1 succeeds");
	CHECK(!hw.ours_gcc_axi0 && !hw.ours_mvs0_core && !hw.ours_gdsc[1] && hw.reset_axi0_cnt == 0u,
	      "mask=0x1 leaves mvs0/axi0 untouched");
	vayu_v8796_power_down(&hw, VAYU_V8796_MODE_GDSC_THEN_REST);
	CHECK(!hw.teardown_order_violation, "mask=0x1 teardown clean");

	/* Partial-failure rollback test at every step 1..19 of Mode 4 */
	for (unsigned s = 0u; s < n4; s++) {
		vayu_v8796_hw_init(&hw, true, true);
		hw.inject_fail_step = plan[s];
		CHECK(!vayu_v8796_power_up(&hw, VAYU_V8796_MODE_GDSC_THEN_REST, 0x7u, 1u),
		      "injected failure stops power-up");
		vayu_v8796_power_down(&hw, VAYU_V8796_MODE_GDSC_THEN_REST);
		CHECK(!hw.teardown_order_violation, "partial-failure rollback has zero order violation");
	}
}

/* ---- 2. Strictly Opt-In Boot-Arg Resolution Tests ----------------------------------------------- */

static void
test_boot_args(void)
{
	struct vayu_v8796_boot_args in;
	struct vayu_v8796_boot_cfg out;

	/* Default (no vayu_venus): strictly OFF */
	memset(&in, 0, sizeof(in));
	vayu_v8796_resolve_boot(&in, &out);
	CHECK(!out.active && out.level == 0u, "absent vayu_venus -> inactive");

	/* Explicit vayu_venus=0 with other args: still strictly OFF */
	memset(&in, 0, sizeof(in));
	in.have_venus = true; in.venus = 0u;
	in.have_pwr = true; in.pwr = 4u;
	vayu_v8796_resolve_boot(&in, &out);
	CHECK(!out.active, "vayu_venus=0 -> strictly inactive even with pwr=4");

	/* vayu_venus=1 vayu_venus_pwr=4: auto-enables g_voted=1, safe WB default (wcomb=0), imask=0x8 */
	memset(&in, 0, sizeof(in));
	in.have_venus = true; in.venus = 1u;
	in.have_pwr = true; in.pwr = 4u;
	vayu_v8796_resolve_boot(&in, &out);
	CHECK(out.active && out.level == 1u && out.pwr == 4u, "vayu_venus=1 pwr=4 active");
	CHECK(out.voted == 1u, "pwr=4 auto-defaults g_voted=1");
	CHECK(out.intr_mask == 0x8u, "default intr_mask=0x8");
	CHECK(out.wcomb == 0u, "default wcomb=0 (safe WB + sync)");
	CHECK(out.gdsc_mask == 1u, "level 1 default gdsc_mask=1");

	/* Explicit vayu_venus_voted=0 overrides Mode 4 auto-voted */
	in.have_voted = true; in.voted = 0u;
	in.have_imask = true; in.imask = 0x0u;
	in.have_wcomb = true; in.wcomb = 1u;
	in.have_memprot = true; in.memprot = 1u;
	vayu_v8796_resolve_boot(&in, &out);
	CHECK(out.voted == 0u && out.intr_mask == 0x0u && out.wcomb == 1u && out.memprot == 1u,
	      "explicit overrides honored");

	/* vayu_venus=2 auto-adds mvs0 bit (gdsc_mask |= 2) */
	memset(&in, 0, sizeof(in));
	in.have_venus = true; in.venus = 2u;
	vayu_v8796_resolve_boot(&in, &out);
	CHECK(out.active && out.level == 2u && out.gdsc_mask == 3u && out.pwr == 0u && out.voted == 0u,
	      "vayu_venus=2 adds mvs0 and keeps legacy pwr=0 default");

	/* Out-of-range pwr and memprot clamp safely to 0 */
	memset(&in, 0, sizeof(in));
	in.have_venus = true; in.venus = 99u;
	in.have_pwr = true; in.pwr = 5u;
	in.have_memprot = true; in.memprot = 3u;
	vayu_v8796_resolve_boot(&in, &out);
	CHECK(out.level == 2u && out.pwr == 0u && out.memprot == 0u, "out-of-range clamped safely");
}

/* ---- 3. F43-02 Apps-SMMU, Overlap Brute-Force, CB Skip, SCM & VIDC_CTRL_INIT -------------------- */

static bool
brute_force_overlap_15bit(uint32_t sid_a, uint32_t mask_a, uint32_t sid_b, uint32_t mask_b)
{
	uint32_t ma = ~mask_a & 0x7fffu;
	uint32_t mb = ~mask_b & 0x7fffu;
	uint32_t ta = sid_a & ma;
	uint32_t tb = sid_b & mb;

	for (uint32_t s = 0u; s < 32768u; s++) {
		if ((s & ma) == ta && (s & mb) == tb) {
			return true;
		}
	}
	return false;
}

static void
test_smmu_scm_and_ctrl_init(void)
{
	uint32_t smr[256];
	uint32_t s2cr[256];
	uint32_t sctlr[256];
	struct vayu_v8796_smmu_scan_result res;

	/* SMR construction & SM8150 HYP denylist */
	uint32_t live_sees = vayu_v8796_smmu_build_smr(VAYU_V8796_SMMU_SID_LIVE, VAYU_V8796_SMMU_SID_MASK);
	uint32_t vend_sees = vayu_v8796_smmu_build_smr(VAYU_V8796_SMMU_SID_VENDOR, VAYU_V8796_SMMU_SID_MASK);
	CHECK(live_sees == 0x80602300u, "live DT Venus SMR == 0x80602300");
	CHECK(vend_sees == 0x80601300u, "vendor DT Venus SMR == 0x80601300");
	CHECK(vayu_v8796_smmu_smr_allowed(0x2300u, 0x60u, live_sees), "0x80602300 allowed");
	CHECK(vayu_v8796_smmu_smr_allowed(0x1300u, 0x60u, vend_sees), "0x80601300 allowed");
	CHECK(vayu_v8796_smmu_is_hyp_denylisted(0x80000000u), "0x80000000 denylisted");
	CHECK(vayu_v8796_smmu_is_hyp_denylisted(0x80600000u), "0x80600000 denylisted");
	CHECK(vayu_v8796_smmu_is_hyp_denylisted(0x800002e0u), "0x800002e0 denylisted");
	CHECK(vayu_v8796_smmu_is_hyp_denylisted(0x806002e0u), "0x806002e0 denylisted");
	CHECK(!vayu_v8796_smmu_smr_allowed(0u, 0u, 0x80000000u), "pre-fix R43-06 0x80000000 rejected");
	CHECK(!vayu_v8796_smmu_smr_allowed(0x2e0u, 0x60u, 0x806002e0u), "0x2e0/0x60 rejected");
	CHECK(!vayu_v8796_smmu_smr_allowed(0x8000u, 0u, 0x80000000u), "16-bit SID rejected");

	/* Bidirectional 15-bit overlap: subset case that 1-way check missed! */
	CHECK(vayu_v8796_smmu_streams_overlap(0x2320u, 0x0u, 0x2300u, 0x60u), "0x2320/0 overlaps 0x2300/0x60");
	CHECK(vayu_v8796_smmu_streams_overlap(0x2360u, 0x0u, 0x2300u, 0x60u), "0x2360/0 overlaps 0x2300/0x60");
	CHECK(!vayu_v8796_smmu_streams_overlap(0x2301u, 0x0u, 0x2300u, 0x60u), "0x2301/0 disjoint from 0x2300/0x60");
	CHECK(!vayu_v8796_smmu_streams_overlap(0x1300u, 0x60u, 0x2300u, 0x60u), "0x1300/0x60 disjoint from 0x2300/0x60");

	/* Exhaustive brute-force verification across 64 pairs against all 32768 15-bit SIDs */
	static const uint32_t test_sids[8]  = { 0x0001u, 0x02e0u, 0x1300u, 0x2300u, 0x2320u, 0x2341u, 0x4000u, 0x7fffu };
	static const uint32_t test_masks[8] = { 0x0000u, 0x0001u, 0x0020u, 0x0060u, 0x00ffu, 0x1000u, 0x3000u, 0x7fffu };
	for (unsigned i = 0u; i < 8u; i++) {
		for (unsigned j = 0u; j < 8u; j++) {
			bool fast = vayu_v8796_smmu_streams_overlap(test_sids[i], test_masks[i],
			                                            test_sids[j], test_masks[j]);
			bool exact = brute_force_overlap_15bit(test_sids[i], test_masks[i],
			                                       test_sids[j], test_masks[j]);
			CHECK(fast == exact, "bidirectional 15-bit overlap matches brute-force");
		}
	}

	/* Active-CB skipping & clean selection */
	memset(smr, 0, sizeof(smr));
	memset(s2cr, 0, sizeof(s2cr));
	memset(sctlr, 0, sizeof(sctlr));
	for (uint32_t i = 0u; i < 8u; i++) {
		smr[i] = vayu_v8796_smmu_build_smr(0x0400u + i, 0u);
		s2cr[i] = i;
		sctlr[i] = 1u;
	}
	/* CBs 8, 9, 10 are unreferenced in SMRs but ALREADY ENABLED (SCTLR.M == 1)! */
	sctlr[8] = 1u;
	sctlr[9] = 0x125u;
	sctlr[10] = 1u;
	sctlr[11] = 0u; /* first truly free disabled CB */

	CHECK(vayu_v8796_smmu_select_match_and_cb(0u, 48u, 24u, smr, s2cr, sctlr,
	      0x2300u, 0x60u, &res), "selects free SMR 8 and skips active CBs 8..10 -> picks CB 11");
	CHECK(res.match_idx == 8u && res.cb_idx == 11u && res.skipped_active_cbs == 3u,
	      "exact match=8, cb=11, skipped=3");

	/* Subset overlap in SMR 3 (0x2320/0) -> rejected cleanly with match_idx=~0u */
	smr[3] = vayu_v8796_smmu_build_smr(0x2320u, 0u);
	CHECK(!vayu_v8796_smmu_select_match_and_cb(0u, 48u, 24u, smr, s2cr, sctlr,
	      0x2300u, 0x60u, &res), "subset SMR overlap rejected");
	CHECK(res.err == VAYU_V8796_SMMU_ERR_OVERLAP && res.conflict_smr_idx == 3u &&
	      res.match_idx == VAYU_V8796_SMMU_INVALID_IDX && res.cb_idx == VAYU_V8796_SMMU_INVALID_IDX,
	      "overlap failure leaves clean ~0u state");

	/* EXIDS=1 rejected */
	smr[3] = vayu_v8796_smmu_build_smr(0x0403u, 0u);
	CHECK(!vayu_v8796_smmu_select_match_and_cb(VAYU_V8796_SMMU_SCR0_EXIDS, 48u, 24u,
	      smr, s2cr, sctlr, 0x2300u, 0x60u, &res), "EXIDS=1 rejected");
	CHECK(res.err == VAYU_V8796_SMMU_ERR_EXIDS, "EXIDS error code");

	/* All CBs enabled -> ERR_NO_CB with clean ~0u */
	for (uint32_t i = 0u; i < 24u; i++) {
		sctlr[i] = 1u;
	}
	CHECK(!vayu_v8796_smmu_select_match_and_cb(0u, 48u, 24u, smr, s2cr, sctlr,
	      0x2300u, 0x60u, &res), "no disabled CB rejected");
	CHECK(res.err == VAYU_V8796_SMMU_ERR_NO_CB && res.match_idx == VAYU_V8796_SMMU_INVALID_IDX,
	      "ERR_NO_CB leaves clean ~0u state");

	/* Table PA validator */
	CHECK(vayu_v8796_smmu_table_pa_ok(0x80001000ULL), "valid 4K-aligned PA");
	CHECK(!vayu_v8796_smmu_table_pa_ok(0ULL), "zero PA rejected");
	CHECK(!vayu_v8796_smmu_table_pa_ok(0x80001004ULL), "unaligned PA rejected");
	CHECK(!vayu_v8796_smmu_table_pa_ok(0x0001000000001000ULL), ">48-bit PA rejected");

	/* SCM_FOUR_VALUES = 4ULL fix (vs broken 0x11114ULL) */
	uint64_t arginfo = vayu_v8796_scm_arginfo4(
	    VAYU_V8796_SCM_TYPE_VAL, VAYU_V8796_SCM_TYPE_VAL,
	    VAYU_V8796_SCM_TYPE_VAL, VAYU_V8796_SCM_TYPE_VAL);
	CHECK(arginfo == VAYU_V8796_SCM_FOUR_VALUES && arginfo == 4ULL, "SCM_FOUR_VALUES == 4ULL");
	CHECK(arginfo != VAYU_V8796_SCM_OLD_BROKEN, "SCM_FOUR_VALUES != broken 0x11114ULL");

	/* VIDC_CTRL_INIT status decode + show_sfr() trigger */
	CHECK(vayu_v8796_ctrl_init_decode(1u) == VAYU_V8796_CTRL_INIT_OK, "arg0=1 -> OK");
	CHECK(!vayu_v8796_ctrl_init_should_show_sfr(1u), "arg0=1 does not dump SFR");
	CHECK(vayu_v8796_ctrl_init_decode(0u) == VAYU_V8796_CTRL_INIT_TIMEOUT, "arg0=0 -> TIMEOUT");
	CHECK(vayu_v8796_ctrl_init_decode(0xffffffffu) == VAYU_V8796_CTRL_INIT_TIMEOUT, "arg0=0xffffffff -> TIMEOUT");
	CHECK(vayu_v8796_ctrl_init_decode(4u) == VAYU_V8796_CTRL_INIT_BAD_UC_REGION, "arg0=4 -> BAD_UC_REGION");
	CHECK(vayu_v8796_ctrl_init_decode(5u) == VAYU_V8796_CTRL_INIT_BAD_UC_REGION, "arg0=5 -> BAD_UC_REGION");
	CHECK(vayu_v8796_ctrl_init_decode(2u) == VAYU_V8796_CTRL_INIT_FW_ERROR, "arg0=2 -> FW_ERROR");
	CHECK(vayu_v8796_ctrl_init_decode(0x10u) == VAYU_V8796_CTRL_INIT_FW_ERROR, "arg0=0x10 -> FW_ERROR");
	CHECK(vayu_v8796_ctrl_init_should_show_sfr(0u) &&
	      vayu_v8796_ctrl_init_should_show_sfr(0xffffffffu) &&
	      vayu_v8796_ctrl_init_should_show_sfr(4u) &&
	      vayu_v8796_ctrl_init_should_show_sfr(2u), "show_sfr() called on all error/timeout paths");
}

/* ---- 4. R44-01 Exact 3 MiB HFI Layout & SMMU L3 Page-Table Mapping Math ------------------------- */

static void
test_hfi_layout_and_smmu_l3(void)
{
	struct vayu_v8796_hfi_boot_regs regs;
	struct vayu_v8796_smmu_l3_geom geom;
	uint32_t l2 = 0u, l3 = 0u;
	uint64_t pa = 0ULL;
	const uint64_t shared_pa = 0x100000000ULL;
	const uint64_t pool_pa = 0x120000000ULL;

	CHECK(vayu_v8796_hfi_layout_valid(), "R44-01 3 MiB HFI layout valid");
	CHECK(VAYU_V8796_TABLE_OFF == 0x0u, "TABLE_OFF == 0x0");
	CHECK(VAYU_V8796_QUEUES_OFF == 0xc0u, "QUEUES_OFF == 0xc0");
	CHECK(VAYU_V8796_SFR_OFF == 0x259000u, "SFR_OFF == 0x259000");
	CHECK(VAYU_V8796_SHARED_BYTES == 0x300000u, "SHARED_BYTES == 0x300000 (3 MiB)");
	CHECK(VAYU_V8796_POOL_IOVA == 0x25b00000ULL, "POOL_IOVA == 0x25b00000");

	vayu_v8796_build_hfi_boot_regs(VAYU_V8796_INTR_MASK_BOOT, &regs);
	CHECK(regs.uc_region_addr == 0x25800000u, "UC_REGION_ADDR == 0x25800000");
	CHECK(regs.sciacmdarg2 == 0x25800000u, "CPU_CS_SCIACMDARG2 == 0x25800000");
	CHECK(regs.uc_region_addr == regs.sciacmdarg2, "UC_REGION_ADDR == SCIACMDARG2");
	CHECK(regs.uc_region_size == 0x300000u, "UC_REGION_SIZE == 0x300000");
	CHECK(regs.sciacmdarg1 == 1u, "SCIACMDARG1 == 1");
	CHECK(regs.sfr_addr == 0x25a59000u, "SFR_ADDR == 0x25a59000");
	CHECK(regs.sfr_addr != regs.uc_region_addr, "SFR_ADDR does not collide with UC_REGION_ADDR");
	CHECK(regs.sciacmdarg0_preclear == 0u, "SCIACMDARG0 pre-cleared to 0");
	CHECK(regs.wrapper_intr_mask == 0x8u, "WRAPPER_INTR_MASK == 0x8");
	CHECK(regs.vidc_ctrl_init == 1u, "VIDC_CTRL_INIT == 1");

	/* M1 SMMU L3 geometry: 3 MiB shared, 0 pool */
	CHECK(vayu_v8796_smmu_l3_plan(VAYU_V8796_SHARED_BYTES, 0ULL, &geom), "M1 L3 plan valid");
	CHECK(geom.l1_idx == 0u && geom.l2_start == 300u && geom.l2_count == 2u, "M1 uses L2[300..301]");
	CHECK(geom.total_pages == 768u && geom.shared_pages == 768u && geom.pool_pages == 0u, "M1 = 768 4K pages");
	CHECK(geom.table_bytes_raw == 16384ULL, "M1 tables = 16 KiB");

	/* M1 translations */
	CHECK(vayu_v8796_smmu_l3_translate(0x25800000ULL, shared_pa, 0x300000ULL, 0ULL, 0ULL, &l2, &l3, &pa) &&
	      l2 == 300u && l3 == 0u && pa == shared_pa, "0x25800000 -> L2[300],L3[0]");
	CHECK(vayu_v8796_smmu_l3_translate(0x25a59000ULL, shared_pa, 0x300000ULL, 0ULL, 0ULL, &l2, &l3, &pa) &&
	      l2 == 301u && l3 == 89u && pa == shared_pa + 0x259000ULL, "SFR 0x25a59000 -> L2[301],L3[89]");
	CHECK(vayu_v8796_smmu_l3_translate(0x25aff000ULL, shared_pa, 0x300000ULL, 0ULL, 0ULL, &l2, &l3, &pa) &&
	      l2 == 301u && l3 == 255u && pa == shared_pa + 0x2ff000ULL, "0x25aff000 -> L2[301],L3[255]");
	CHECK(!vayu_v8796_smmu_l3_translate(0x25b00000ULL, shared_pa, 0x300000ULL, 0ULL, 0ULL, &l2, &l3, &pa),
	      "0x25b00000 unmapped in M1");

	/* M2/M3 SMMU L3 geometry: 3 MiB shared + 64 MiB pool = 67 MiB (crosses 2 MiB boundary inside L2[301]!) */
	CHECK(vayu_v8796_smmu_l3_plan(VAYU_V8796_SHARED_BYTES, 0x4000000ULL, &geom), "M2 L3 plan valid");
	CHECK(geom.l1_idx == 0u && geom.l2_start == 300u && geom.l2_count == 34u, "M2 uses L2[300..333]");
	CHECK(geom.total_pages == 17152u && geom.shared_pages == 768u && geom.pool_pages == 16384u,
	      "M2 = 768 shared + 16384 pool = 17152 pages");

	/* Boundary handoff right at L2[301]: L3[255] = shared end, L3[256] = pool start (0x25b00000)! */
	CHECK(vayu_v8796_smmu_l3_translate(0x25aff000ULL, shared_pa, 0x300000ULL, pool_pa, 0x4000000ULL,
	      &l2, &l3, &pa) && l2 == 301u && l3 == 255u && pa == shared_pa + 0x2ff000ULL,
	      "M2 last shared page -> L2[301],L3[255]");
	CHECK(vayu_v8796_smmu_l3_translate(0x25b00000ULL, shared_pa, 0x300000ULL, pool_pa, 0x4000000ULL,
	      &l2, &l3, &pa) && l2 == 301u && l3 == 256u && pa == pool_pa,
	      "M2 first pool page 0x25b00000 -> L2[301],L3[256] == pool_pa");
	CHECK(vayu_v8796_smmu_l3_translate(0x29aff000ULL, shared_pa, 0x300000ULL, pool_pa, 0x4000000ULL,
	      &l2, &l3, &pa) && l2 == 333u && l3 == 255u && pa == pool_pa + 0x3fff000ULL,
	      "M2 last pool page 0x29aff000 -> L2[333],L3[255]");
	CHECK(!vayu_v8796_smmu_l3_translate(0x29b00000ULL, shared_pa, 0x300000ULL, pool_pa, 0x4000000ULL,
	      &l2, &l3, &pa), "0x29b00000 past 64 MiB pool rejected");

	/* Also check 48 MiB and 32 MiB fallback pool sizes */
	CHECK(vayu_v8796_smmu_l3_plan(0x300000ULL, 0x3000000ULL, &geom) && geom.l2_count == 26u, "48 MiB pool valid");
	CHECK(vayu_v8796_smmu_l3_plan(0x300000ULL, 0x2000000ULL, &geom) && geom.l2_count == 18u, "32 MiB pool valid");
	/* Overflow past 1 GiB L1 slot rejected */
	CHECK(!vayu_v8796_smmu_l3_plan(0x300000ULL, 0x20000000ULL, &geom), "overflow past L2[511] rejected");
}

/* ---- 5. R44-08 Cache-Sync, Ring-Wrap & PIL Invariant Tests -------------------------------------- */

static void
test_cache_sync_and_pil(void)
{
	uint32_t start = 0u;
	uint64_t bytes = 0ULL;
	struct vayu_v8796_ring_spans spans;

	/* CTR_EL0: DminLine=4 (4<<4 = 64B), CWG=4 (4<<4 = 64B) */
	uint64_t sm8150_ctr = (4ULL << 16) | (4ULL << 24);
	uint64_t ctr_cwg0   = (4ULL << 16) | (0ULL << 24);
	uint64_t ctr_bad128 = (5ULL << 16) | (4ULL << 24);
	uint64_t ctr_badcwg = (4ULL << 16) | (5ULL << 24);
	CHECK(vayu_v8796_cache_line_ok(sm8150_ctr), "SM8150 64B DminLine/CWG passes");
	CHECK(vayu_v8796_cache_line_ok(ctr_cwg0), "64B DminLine with CWG=0 passes");
	CHECK(!vayu_v8796_cache_line_ok(ctr_bad128), "128B DminLine rejected");
	CHECK(!vayu_v8796_cache_line_ok(ctr_badcwg), "128B CWG rejected");

	/* Sync spans for table, SFR, unaligned sub-line, and OOB */
	CHECK(vayu_v8796_sync_span(VAYU_V8796_TABLE_OFF, VAYU_V8796_TABLE_BYTES,
	      VAYU_V8796_SHARED_BYTES, &start, &bytes) && start == 0u && bytes == 0xc0u,
	      "table sync span == [0, 0xc0)");
	CHECK(vayu_v8796_sync_span(VAYU_V8796_SFR_OFF, VAYU_V8796_SFR_BYTES,
	      VAYU_V8796_SHARED_BYTES, &start, &bytes) && start == 0x259000u && bytes == 0x1000u,
	      "SFR sync span == [0x259000, 0x25a000)");
	CHECK(vayu_v8796_sync_span(0xc4u, 12u, VAYU_V8796_SHARED_BYTES, &start, &bytes) &&
	      start == 0xc0u && bytes == 64u, "sub-line rounds cleanly to 64B line");
	CHECK(!vayu_v8796_sync_span(0u, 0u, VAYU_V8796_SHARED_BYTES, &start, &bytes), "zero len rejected");
	CHECK(!vayu_v8796_sync_span(0x2ffff0u, 32u, VAYU_V8796_SHARED_BYTES, &start, &bytes), "OOB rejected");

	/* Ring wrap sync spans */
	uint32_t cmd_base = VAYU_V8796_QUEUES_OFF;
	uint32_t qsize_dw = VAYU_V8796_QUEUE_BYTES / 4u; /* 0x32000 dwords */
	CHECK(vayu_v8796_ring_sync_spans(cmd_base, qsize_dw, 0u, 4u, &spans) &&
	      spans.count == 1u && spans.off[0] == 0xc0u && spans.len[0] == 16u,
	      "non-wrapping ring span");
	CHECK(vayu_v8796_ring_sync_spans(cmd_base, qsize_dw, qsize_dw - 2u, 6u, &spans) &&
	      spans.count == 2u &&
	      spans.off[0] == cmd_base + ((qsize_dw - 2u) << 2) && spans.len[0] == 8u &&
	      spans.off[1] == cmd_base && spans.len[1] == 16u,
	      "wrapping ring produces 2 exact spans");
	CHECK(vayu_v8796_sync_span(spans.off[0], spans.len[0], VAYU_V8796_SHARED_BYTES, &start, &bytes) &&
	      vayu_v8796_sync_span(spans.off[1], spans.len[1], VAYU_V8796_SHARED_BYTES, &start, &bytes),
	      "both wrapped ring spans fit cleanly inside 3 MiB HFI block");

	/* PIL region invariants */
	CHECK(vayu_v8796_pil_region_valid(9u, 0x97600000u, 0x500000u), "PIL 0x97600000/5MiB/pas=9 valid");
	CHECK(!vayu_v8796_pil_region_valid(9u, 0x96e00000u, 0x500000u), "forbidden 0x96e00000 rejected");
}

#ifdef F44_02_CHECK_PATCHED_PWR_H
static void
test_patched_pwr_h_abi_parity(void)
{
	uint8_t a[VAYU_V8796_STEP_COUNT];
	uint8_t b[VAYU_VENUS_POWER_STEPS];

	CHECK(VAYU_VENUS_POWER_MODES == VAYU_V8796_MODES, "patched pwr.h MODES == 5");
	CHECK(VAYU_VENUS_POWER_GDSC_THEN_REST == VAYU_V8796_MODE_GDSC_THEN_REST, "patched pwr.h MODE4 == 4");
	CHECK((unsigned)VAYU_VENUS_POWER_STEPS == (unsigned)VAYU_V8796_STEP_COUNT, "patched pwr.h STEP count matches");
	for (uint32_t m = 0u; m < VAYU_VENUS_POWER_MODES; m++) {
		unsigned na = vayu_v8796_power_plan(m, a, sizeof(a));
		unsigned nb = vayu_venus_power_plan(m, b, sizeof(b));
		CHECK(na == nb && memcmp(a, b, na) == 0, "patched pwr.h plan matches logic header");
		CHECK(vayu_venus_mmcc_control(m) == vayu_v8796_mmcc_control(m), "mmcc_control parity");
		CHECK((vayu_venus_mmcc_deferred(m) != 0) == vayu_v8796_mmcc_deferred(m), "mmcc_deferred parity");
	}
}
#endif

int
main(void)
{
	test_power_plans_and_mode4();
	test_boot_args();
	test_smmu_scm_and_ctrl_init();
	test_hfi_layout_and_smmu_l3();
	test_cache_sync_and_pil();
#ifdef F44_02_CHECK_PATCHED_PWR_H
	test_patched_pwr_h_abi_parity();
#endif
	printf("test_f44_02: PASS=%u FAIL=%u\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}

/*
 * Copyright (c) 2026 HakiOS (vayu port). All rights reserved.
 *
 * test_f45_03.c -- Track F45-03 C11 ASan+UBSan Host Test Suite
 * Official Xiaomi POCO X3 Pro (vayu, SM8150) VPU5 Venus Backport for XNU-8796
 * (iOS 16.5 i16-f12 & macOS 13.4 mac-f12).
 *
 * Compile & run (GCC 11+ and Clang 14+):
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g \
 *       test_f45_03.c -o test_f45_03_gcc && ./test_f45_03_gcc
 *   clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g \
 *       test_f45_03.c -o test_f45_03_clang && ./test_f45_03_clang
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_venus_vpu5_f45_logic.h"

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

/* ---- 1. Register Offset, SCM ID & Constant Verification ----------------------------------------- */

static void
test_vpu5_constants_and_scm(void)
{
	struct vayu_vpu5_memprot_range r;

	/* Exact SM8150 VPU5 HW version & register offsets */
	CHECK(VAYU_VPU5_HW_VERSION == 0x5010002fu, "SM8150 VPU5 WRAPPER_HW_VERSION == 0x5010002f");
	CHECK(VAYU_VPU5_WRAPPER_BASE + VAYU_VPU5_WRAPPER_CPU_CLOCK_CONFIG == 0x000e2000u,
	      "VIDC_WRAPPER_CPU_CLOCK_CONFIG == WRAPPER_BASE + 0x2000");
	CHECK(VAYU_VPU5_WRAPPER_BASE + VAYU_VPU5_WRAPPER_CPU_CGC_DIS == 0x000e2010u,
	      "VIDC_WRAPPER_CPU_CGC_DIS == WRAPPER_BASE + 0x2010");
	CHECK(VAYU_VPU5_CPU_CS_BASE + VAYU_VPU5_HFI_DSP_QTBL_ADDR == 0x000d2034u,
	      "HFI_DSP_QTBL_ADDR == CPU_CS_BASE + 0x34");
	CHECK(VAYU_VPU5_CPU_CS_BASE + VAYU_VPU5_HFI_DSP_UC_REGION_ADDR == 0x000d2038u,
	      "HFI_DSP_UC_REGION_ADDR == CPU_CS_BASE + 0x38");
	CHECK(VAYU_VPU5_CPU_CS_BASE + VAYU_VPU5_HFI_DSP_UC_REGION_SIZE == 0x000d203cu,
	      "HFI_DSP_UC_REGION_SIZE == CPU_CS_BASE + 0x3c");

	/* Fix #1: QCOM_SCM_MP_VIDEO_VAR = (0x0c, 0x08), NOT (0x0c, 0x02) and NOT (0x04, 0x0d) */
	CHECK(VAYU_VPU5_SCM_MP_VIDEO_VAR == 0x0c08ULL, "QCOM_SCM_MP_VIDEO_VAR == SCM_CALL(0x0c, 0x08)");
	CHECK(vayu_vpu5_scm_command_valid(VAYU_VPU5_SCM_MP_VIDEO_VAR), "SCM_CALL(0x0c, 0x08) accepted");
	CHECK(!vayu_vpu5_scm_command_valid(VAYU_VPU5_SCM_BROKEN_RESTORE_SECCFG),
	      "broken RESTORE_SEC_CFG (0x0c, 0x02) rejected");
	CHECK(!vayu_vpu5_scm_command_valid(VAYU_VPU5_SCM_BROKEN_MAINLINE_MP),
	      "broken mainline (0x04, 0x0d) rejected");
	CHECK(VAYU_VPU5_SCM_FOUR_VALUES == 4ULL, "SCM_FOUR_VALUES == 4ULL");

	/* Memprot range lookup */
	CHECK(vayu_vpu5_memprot_range_for_mode(VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, &r), "mode 2 range found");
	CHECK(r.cp_start == 0u && r.cp_size == 0x25800000u &&
	      r.nonpixel_start == 0x01000000u && r.nonpixel_size == 0x24800000u,
	      "SM8150 VPU5 range == (0, 0x25800000, 0x01000000, 0x24800000)");
	CHECK(vayu_vpu5_memprot_range_for_mode(VAYU_VPU5_MEMPROT_MODE_LEGACY_4XX, &r), "mode 1 legacy range found");
	CHECK(r.cp_size == 0x70800000u, "legacy mode 1 cp_size == 0x70800000");
	CHECK(!vayu_vpu5_memprot_range_for_mode(VAYU_VPU5_MEMPROT_MODE_OFF, &r), "mode 0 has no range");
	CHECK(!vayu_vpu5_memprot_range_for_mode(3u, &r), "mode 3 rejected");
	CHECK(!vayu_vpu5_memprot_range_for_mode(2u, NULL), "NULL out rejected");
}

/* ---- 2. Fix #4: interrupt_init_vpu5() Bit-Mask Exactness Tests ---------------------------------- */

static void
test_interrupt_init_vpu5(void)
{
	/* Nominal reset value 0x1f6 -> clear ONLY (0x10 | 0x04) -> 0x1e2 */
	uint32_t m = vayu_vpu5_compute_intr_mask(0x1f6u, false, 0u);
	CHECK(m == 0x1e2u, "0x1f6 & ~(0x10 | 0x04) == 0x1e2");
	CHECK((m & VAYU_VPU5_INTR_MASK_A2HWD) == 0u, "A2HWD bit 4 (0x10) cleared");
	CHECK((m & VAYU_VPU5_INTR_MASK_A2HCPU) == 0u, "A2HCPU bit 2 (0x04) cleared");
	CHECK((m & 0x1e0u) == 0x1e0u, "upper bits [8:5] preserved masked");
	CHECK((m & 0x002u) == 0x002u, "bit 1 preserved masked");
	CHECK(m != 0x8u, "never writes legacy 0x8");
	CHECK(vayu_vpu5_intr_mask_is_clean(0x1e2u), "0x1e2 passes clean check");
	CHECK(!vayu_vpu5_intr_mask_is_clean(0x8u), "legacy 0x8 rejected by clean check");
	CHECK(!vayu_vpu5_intr_mask_is_clean(0x0u), "0x0 rejected by clean check");
	CHECK(!vayu_vpu5_intr_mask_is_clean(0x1f6u), "unmodified 0x1f6 still has A2HWD|A2HCPU masked");

	/* Idempotency: running interrupt_init_vpu5() twice on 0x1f6 -> 0x1e2 -> 0x1e2 */
	CHECK(vayu_vpu5_compute_intr_mask(m, false, 0u) == 0x1e2u, "RMW is idempotent on 0x1e2");

	/* Extra upper masked bits are preserved untouched */
	CHECK(vayu_vpu5_compute_intr_mask(0x3f6u, false, 0u) == 0x3e2u, "0x3f6 -> 0x3e2 preserves bit 9");
	CHECK(vayu_vpu5_intr_mask_is_clean(0x3e2u), "0x3e2 clean");

	/* Zero / all-ones seed safely back to 0x1f6 -> 0x1e2 */
	CHECK(vayu_vpu5_compute_intr_mask(0u, false, 0u) == 0x1e2u, "zero current_mask seeds 0x1f6 -> 0x1e2");
	CHECK(vayu_vpu5_compute_intr_mask(0xffffffffu, false, 0u) == 0x1e2u, "0xffffffff seeds 0x1f6 -> 0x1e2");

	/* Explicit vayu_venus_imask override honored verbatim */
	CHECK(vayu_vpu5_compute_intr_mask(0x1f6u, true, 0x1f6u) == 0x1f6u, "explicit override 0x1f6 honored");
	CHECK(vayu_vpu5_compute_intr_mask(0x1f6u, true, 0x0u) == 0x0u, "explicit override 0x0 honored");
}

/* ---- 3. Bounds & clk_cfg Diagnostic Verification Tests ------------------------------------------ */

static void
test_bounds_and_clk_cfg_diags(void)
{
	struct vayu_vpu5_memprot_range mp_vpu5, mp_legacy;
	struct vayu_vpu5_bounds_diag bd;
	struct vayu_vpu5_clk_cfg_diag cd;

	CHECK(vayu_vpu5_memprot_range_for_mode(VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, &mp_vpu5), "load vpu5 mp");
	CHECK(vayu_vpu5_memprot_range_for_mode(VAYU_VPU5_MEMPROT_MODE_LEGACY_4XX, &mp_legacy), "load legacy mp");

	/* Nominal M1 bounds (no M2 pool) */
	CHECK(vayu_vpu5_check_bounds(&mp_vpu5,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_SFR_IOVA, VAYU_VPU5_SFR_BYTES,
	      VAYU_VPU5_POOL_IOVA, 0ULL, &bd), "M1 VPU5 bounds clean");
	CHECK(bd.ok && !bd.cp_overlaps_ns && bd.nonpixel_aligned_to_ns &&
	      bd.uc_matches_table && bd.dsp_matches_uc && bd.sfr_inside_uc && bd.pool_adjacent,
	      "all M1 bounds flags true");
	CHECK(bd.cp_end == 0x25800000ULL && bd.nonpixel_end == 0x25800000ULL &&
	      bd.uc_end == 0x25b00000ULL, "exact M1 boundary addresses");

	/* Nominal M2/M3 bounds (with 64 MiB pool at 0x25b00000) */
	CHECK(vayu_vpu5_check_bounds(&mp_vpu5,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_SFR_IOVA, VAYU_VPU5_SFR_BYTES,
	      VAYU_VPU5_POOL_IOVA, 0x4000000ULL, &bd), "M2 VPU5 bounds clean");
	CHECK(bd.pool_end == 0x29b00000ULL, "M2 pool_end == 0x29b00000");

	/* Legacy 0x70800000 CP size overlaps VENUS_IOVA 0x25800000 -> flagged! */
	CHECK(!vayu_vpu5_check_bounds(&mp_legacy,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_SFR_IOVA, VAYU_VPU5_SFR_BYTES,
	      VAYU_VPU5_POOL_IOVA, 0ULL, &bd), "legacy 0x70800000 CP overlap rejected");
	CHECK(bd.cp_overlaps_ns && bd.cp_end == 0x70800000ULL, "cp_overlaps_ns set");

	/* Missing DSP UC memmap -> flagged! */
	CHECK(!vayu_vpu5_check_bounds(&mp_vpu5,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      0u, 0u, 0u,
	      VAYU_VPU5_SFR_IOVA, VAYU_VPU5_SFR_BYTES,
	      VAYU_VPU5_POOL_IOVA, 0ULL, &bd), "zero DSP regs rejected");
	CHECK(!bd.dsp_matches_uc, "dsp_matches_uc == false when DSP regs are 0");

	/* SFR colliding with table at 0x25800000 -> flagged! */
	CHECK(!vayu_vpu5_check_bounds(&mp_vpu5,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SFR_BYTES,
	      VAYU_VPU5_POOL_IOVA, 0ULL, &bd), "SFR colliding with table rejected");
	CHECK(!bd.sfr_inside_uc, "sfr_inside_uc == false on collision");

	/* Misaligned pool -> flagged! */
	CHECK(!vayu_vpu5_check_bounds(&mp_vpu5,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_TABLE_IOVA, VAYU_VPU5_SHARED_BYTES,
	      VAYU_VPU5_SFR_IOVA, VAYU_VPU5_SFR_BYTES,
	      0x27e00000u, 0x4000000ULL, &bd), "legacy 0x27e00000 pool rejected");
	CHECK(!bd.pool_adjacent, "pool_adjacent == false for 0x27e00000");

	/* clk_cfg diagnostic verification */
	CHECK(vayu_vpu5_clk_cfg_verify(0x1u, 0x1u, 0x0u, 0x0u, &cd), "clk_cfg 1->0 passes");
	CHECK(cd.ok && cd.cgc_dis_before == 1u && cd.clk_cfg_before == 1u &&
	      cd.cgc_dis_after == 0u && cd.clk_cfg_after == 0u, "clk_cfg before/after recorded");
	CHECK(!vayu_vpu5_clk_cfg_verify(0x1u, 0x1u, 0x1u, 0x0u, &cd), "stuck cgc_dis fails");
	CHECK(!vayu_vpu5_clk_cfg_verify(0x1u, 0x1u, 0x0u, 0x1u, &cd), "stuck clk_cfg fails");
	CHECK(!vayu_vpu5_clk_cfg_verify(0u, 0u, 0u, 0u, NULL), "NULL clk_cfg diag rejected");
	CHECK(!vayu_vpu5_check_bounds(&mp_vpu5, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0ULL, NULL),
	      "NULL bounds diag rejected");
}

/* ---- 4. Boot-Arg Resolution Tests (Strictly Opt-In vayu_venus=0 Default) ------------------------ */

static void
test_boot_args(void)
{
	struct vayu_vpu5_boot_args in;
	struct vayu_vpu5_boot_cfg out;

	/* Absent vayu_venus -> strictly OFF */
	memset(&in, 0, sizeof(in));
	vayu_vpu5_resolve_boot(&in, &out);
	CHECK(!out.active && out.level == 0u, "absent vayu_venus -> strictly inactive");

	/* Explicit vayu_venus=0 -> strictly OFF */
	memset(&in, 0, sizeof(in));
	in.have_venus = true; in.venus = 0u;
	in.have_memprot = true; in.memprot = 2u;
	vayu_vpu5_resolve_boot(&in, &out);
	CHECK(!out.active, "vayu_venus=0 -> strictly inactive");

	/* vayu_venus=1 default: memprot=2 (SM8150 VPU5 0x25800000), imask=0x1e2, override=false */
	memset(&in, 0, sizeof(in));
	in.have_venus = true; in.venus = 1u;
	vayu_vpu5_resolve_boot(&in, &out);
	CHECK(out.active && out.level == 1u, "vayu_venus=1 active");
	CHECK(out.memprot == VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, "default memprot == 2 (SM8150 VPU5)");
	CHECK(out.intr_mask == 0x1e2u && !out.intr_mask_override, "default imask == 0x1e2 (no override)");

	/* Explicit single-variable overrides */
	in.have_memprot = true; in.memprot = 0u;
	in.have_imask = true; in.imask = 0x1f6u;
	vayu_vpu5_resolve_boot(&in, &out);
	CHECK(out.memprot == 0u && out.intr_mask == 0x1f6u && out.intr_mask_override,
	      "explicit memprot=0 and imask=0x1f6 honored");

	/* Out-of-range memprot clamps safely to 2 (SM8150 VPU5) */
	memset(&in, 0, sizeof(in));
	in.have_venus = true; in.venus = 7u;
	in.have_memprot = true; in.memprot = 9u;
	vayu_vpu5_resolve_boot(&in, &out);
	CHECK(out.level == 2u && out.memprot == VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5,
	      "out-of-range level clamps to 2, memprot clamps to 2");
}

/* ---- 5. Full SM8150 VPU5 End-to-End Bring-Up Simulator + Negative Fault-Injection Tests --------- */

static int
find_event_pos(const struct vayu_vpu5_hw_sim *s, enum vayu_vpu5_event ev)
{
	for (unsigned i = 0u; i < s->event_count; i++) {
		if (s->events[i] == (uint8_t)ev) {
			return (int)i;
		}
	}
	return -1;
}

static void
test_vpu5_full_simulator(void)
{
	struct vayu_vpu5_hw_sim s;

	/* A. Nominal VPU5 M1 bring-up: ALL 4 fixes + post-auth ordering -> PASS (arg0 == 1) */
	vayu_vpu5_sim_init(&s);
	vayu_vpu5_sim_resets(&s);
	CHECK(s.wrapper_intr_mask == 0x1f6u, "resets mask wrapper_intr_mask to 0x1f6 (NOT 0)");
	CHECK(s.clk_diag_post_resets.ok && s.wrapper_cpu_cgc_dis == 0u && s.wrapper_cpu_clock_config == 0u,
	      "clock_config_on_enable_vpu5 cleared 0x2010 and 0x2000 after resets");

	CHECK(vayu_vpu5_sim_firmware_up(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5), "firmware_up succeeds");
	CHECK(s.authenticated && s.memprot_called && s.memprot_called_after_auth && s.memprot_ok,
	      "QCOM_SCM_MP_VIDEO_VAR succeeded AFTER auth_and_reset()");
	CHECK(s.last_scm_cmd == 0x0c08ULL && s.last_scm_arginfo == 4ULL && s.last_scm_ret == 0,
	      "SCM called (0x0c, 0x08) with arginfo=4 and returned 0");
	/* Confirm AUTH_AND_RESET re-dirtied clk_cfg before venus_run(), proving Fix #2 pre-init is needed */
	CHECK(s.wrapper_cpu_cgc_dis == 1u && s.wrapper_cpu_clock_config == 1u,
	      "AUTH_AND_RESET reset 0x2000/0x2010 to non-zero prior to venus_run()");

	CHECK(vayu_vpu5_sim_venus_run(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, false, 0u, 0ULL),
	      "nominal VPU5 venus_run() PASSES VIDC_CTRL_INIT");
	CHECK(s.sciacmdarg0 == 1u && s.fail_reason == VAYU_VPU5_FAIL_NONE, "arg0 == 1, no failure");
	CHECK(s.clk_diag_pre_init.ok && s.wrapper_cpu_cgc_dis == 0u && s.wrapper_cpu_clock_config == 0u,
	      "clk_cfg cleared to 0 before VIDC_CTRL_INIT");
	CHECK(s.hfi_dsp_qtbl_addr == 0x25800000u &&
	      s.hfi_dsp_uc_region_addr == 0x25800000u &&
	      s.hfi_dsp_uc_region_size == 0x300000u,
	      "all 3 DSP UC memmap registers programmed accurately");
	CHECK(s.wrapper_intr_mask == 0x1e2u, "WRAPPER_INTR_MASK == 0x1e2");
	CHECK(s.bounds_diag.ok, "bounds diagnostic reports OK");

	/* Strict ordering verification across event trace */
	int ev_resets = find_event_pos(&s, VAYU_VPU5_EV_RESETS);
	int ev_clk_res = find_event_pos(&s, VAYU_VPU5_EV_CLK_CFG_POST_RESETS);
	int ev_auth = find_event_pos(&s, VAYU_VPU5_EV_AUTH_AND_RESET);
	int ev_mp = find_event_pos(&s, VAYU_VPU5_EV_MEM_PROTECT);
	int ev_clk_pre = find_event_pos(&s, VAYU_VPU5_EV_CLK_CFG_PRE_INIT);
	int ev_dsp = find_event_pos(&s, VAYU_VPU5_EV_DSP_UC_MEMMAP);
	int ev_intr = find_event_pos(&s, VAYU_VPU5_EV_INTR_INIT);
	int ev_ctrl = find_event_pos(&s, VAYU_VPU5_EV_CTRL_INIT);
	CHECK(ev_resets >= 0 && ev_clk_res > ev_resets && ev_auth > ev_clk_res &&
	      ev_mp > ev_auth && ev_clk_pre > ev_mp && ev_dsp > ev_clk_pre &&
	      ev_intr > ev_dsp && ev_ctrl > ev_intr,
	      "strict VPU5 event ordering: resets -> clk_cfg -> auth -> memprot -> clk_cfg -> dsp -> intr -> ctrl_init");

	/* Clean teardown masks wrapper_intr_mask back to 0x1f6 (NOT 0) */
	vayu_vpu5_sim_down(&s);
	CHECK(s.wrapper_intr_mask == 0x1f6u && !s.authenticated, "venus_down masks back to 0x1f6");

	/* B. Negative Test #1a: broken SCM (0x0c, 0x02) RESTORE_SEC_CFG -> returns -5, boot fails */
	vayu_vpu5_sim_init(&s);
	s.inject_scm_cmd_override = VAYU_VPU5_SCM_BROKEN_RESTORE_SECCFG;
	vayu_vpu5_sim_resets(&s);
	vayu_vpu5_sim_firmware_up(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5);
	CHECK(s.last_scm_ret == -5 && !s.memprot_ok, "(0x0c, 0x02) reproduces -5 failure");
	CHECK(!vayu_vpu5_sim_venus_run(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, false, 0u, 0ULL),
	      "boot fails with wrong SCM (0x0c, 0x02)");
	CHECK(s.fail_reason == VAYU_VPU5_FAIL_SCM_WRONG_CMD && s.sciacmdarg0 == 0u, "FAIL_SCM_WRONG_CMD");

	/* C. Negative Test #1b: broken SCM (0x04, 0x0d) -> returns -1, boot fails */
	vayu_vpu5_sim_init(&s);
	s.inject_scm_cmd_override = VAYU_VPU5_SCM_BROKEN_MAINLINE_MP;
	vayu_vpu5_sim_resets(&s);
	vayu_vpu5_sim_firmware_up(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5);
	CHECK(s.last_scm_ret == -1 && !s.memprot_ok, "(0x04, 0x0d) reproduces -1 failure");
	CHECK(!vayu_vpu5_sim_venus_run(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, false, 0u, 0ULL),
	      "boot fails with wrong SCM (0x04, 0x0d)");

	/* D. Negative Test #1c: calling venus_mem_protect() BEFORE auth_and_reset() -> fails! */
	vayu_vpu5_sim_init(&s);
	s.inject_memprot_before_auth = true;
	vayu_vpu5_sim_resets(&s);
	vayu_vpu5_sim_firmware_up(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5);
	CHECK(!s.memprot_called_after_auth && !s.memprot_ok, "pre-auth memprot detected as out-of-order");
	CHECK(!vayu_vpu5_sim_venus_run(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, false, 0u, 0ULL),
	      "pre-auth memprot fails VIDC_CTRL_INIT");
	CHECK(s.fail_reason == VAYU_VPU5_FAIL_SCM_BEFORE_AUTH, "FAIL_SCM_BEFORE_AUTH");

	/* E. Negative Test #1d: legacy 0x70800000 range -> rejected & flagged in bounds_diag */
	vayu_vpu5_sim_init(&s);
	vayu_vpu5_sim_resets(&s);
	vayu_vpu5_sim_firmware_up(&s, VAYU_VPU5_MEMPROT_MODE_LEGACY_4XX);
	CHECK(!s.memprot_ok, "legacy 0x70800000 rejected by SM8150 TZ");
	CHECK(!vayu_vpu5_sim_venus_run(&s, VAYU_VPU5_MEMPROT_MODE_LEGACY_4XX, false, 0u, 0ULL),
	      "legacy range fails VIDC_CTRL_INIT");
	CHECK(s.bounds_diag.cp_overlaps_ns && s.fail_reason == VAYU_VPU5_FAIL_SCM_BAD_BOUNDS,
	      "FAIL_SCM_BAD_BOUNDS + cp_overlaps_ns");

	/* F. Negative Test #2: skipping clock_config_on_enable_vpu5() before VIDC_CTRL_INIT -> arg0=0 timeout! */
	vayu_vpu5_sim_init(&s);
	s.inject_skip_clk_cfg_pre_init = true;
	vayu_vpu5_sim_resets(&s);
	vayu_vpu5_sim_firmware_up(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5);
	CHECK(!vayu_vpu5_sim_venus_run(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, false, 0u, 0ULL),
	      "skipping pre-init clk_cfg fails VIDC_CTRL_INIT");
	CHECK(s.fail_reason == VAYU_VPU5_FAIL_CLK_CFG_NOT_CLEARED && !s.clk_diag_pre_init.ok &&
	      s.sciacmdarg0 == 0u, "FAIL_CLK_CFG_NOT_CLEARED");

	/* G. Negative Test #3: skipping setup_dsp_uc_memmap_vpu5() -> arg0=0x4 error! */
	vayu_vpu5_sim_init(&s);
	s.inject_skip_dsp_memmap = true;
	vayu_vpu5_sim_resets(&s);
	vayu_vpu5_sim_firmware_up(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5);
	CHECK(!vayu_vpu5_sim_venus_run(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, false, 0u, 0ULL),
	      "skipping DSP UC memmap fails VIDC_CTRL_INIT");
	CHECK(s.fail_reason == VAYU_VPU5_FAIL_DSP_MEMMAP_MISSING && !s.bounds_diag.dsp_matches_uc &&
	      s.sciacmdarg0 == VAYU_VPU5_ARG0_ERR_UC_REGION, "FAIL_DSP_MEMMAP_MISSING + arg0=4");

	/* H. Negative Test #4: writing legacy 0x8 directly to WRAPPER_INTR_MASK -> fails! */
	vayu_vpu5_sim_init(&s);
	s.inject_legacy_intr_mask_0x8 = true;
	vayu_vpu5_sim_resets(&s);
	vayu_vpu5_sim_firmware_up(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5);
	CHECK(!vayu_vpu5_sim_venus_run(&s, VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5, false, 0u, 0ULL),
	      "writing legacy 0x8 to WRAPPER_INTR_MASK fails");
	CHECK(s.fail_reason == VAYU_VPU5_FAIL_INTR_MASK_CORRUPTED && s.wrapper_intr_mask == 0x8u,
	      "FAIL_INTR_MASK_CORRUPTED");
}

int
main(void)
{
	test_vpu5_constants_and_scm();
	test_interrupt_init_vpu5();
	test_bounds_and_clk_cfg_diags();
	test_boot_args();
	test_vpu5_full_simulator();
	printf("test_f45_03: PASS=%u FAIL=%u\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}

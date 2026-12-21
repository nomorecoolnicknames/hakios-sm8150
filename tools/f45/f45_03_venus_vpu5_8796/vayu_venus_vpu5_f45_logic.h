/*
 * Copyright (c) 2026 HakiOS (vayu port). All rights reserved.
 *
 * vayu_venus_vpu5_f45_logic.h -- Track F45-03
 * Official Xiaomi POCO X3 Pro (vayu, SM8150) VPU5 (WRAPPER_HW_VERSION = 0x5010002f)
 * Venus fixes backported onto XNU-8796 (iOS 16.5 i16-f12 & macOS 13.4 mac-f12).
 *
 * Pure C11, zero-float, freestanding host-testable logic header (only <stdbool.h>,
 * <stddef.h>, <stdint.h>) covering all four official Xiaomi vayu-r-oss VPU5 fixes,
 * post-auth_and_reset() ordering, and bounds / clk_cfg diagnostics:
 *
 *   1. QCOM_SCM_MP_VIDEO_VAR = SCM_CALL(0x0c, 0x08) (QCOM_SCM_SVC_MP = 0x0c,
 *      QCOM_SCM_MP_VIDEO_VAR = 0x08) -- NOT (0x0c, 0x02) (RESTORE_SEC_CFG -> -5)
 *      and NOT (0x04, 0x0d) (-1) -- called AFTER auth_and_reset() with
 *      (0, 0x25800000, 0x01000000, 0x24800000) and SCM_FOUR_VALUES = 4ULL.
 *   2. clock_config_on_enable_vpu5(): writes VIDC_WRAPPER_CPU_CGC_DIS
 *      (WRAPPER_BASE + 0x2010) = 0 AND VIDC_WRAPPER_CPU_CLOCK_CONFIG
 *      (WRAPPER_BASE + 0x2000) = 0 after clocks/resets are enabled AND before
 *      VIDC_CTRL_INIT, with readback clk_cfg diagnostics.
 *   3. setup_dsp_uc_memmap_vpu5(): writes inside venus_run() before VIDC_CTRL_INIT:
 *        - HFI_DSP_QTBL_ADDR      (CPU_CS_BASE + 0x34) = g_table_iova (0x25800000)
 *        - HFI_DSP_UC_REGION_ADDR (CPU_CS_BASE + 0x38) = g_table_iova (0x25800000)
 *        - HFI_DSP_UC_REGION_SIZE (CPU_CS_BASE + 0x3c) = VENUS_SHARED_BYTES (0x300000)
 *   4. interrupt_init_vpu5(): reset value of WRAPPER_INTR_MASK is 0x1f6 (all masked);
 *      VPU5 clears ONLY 0x10 | 0x04 (A2HWD | A2HCPU) -> 0x1e2, leaving A2HVCODEC
 *      bit 3 and upper bits masked (NEVER writing 0x8 directly; teardown/resets mask
 *      back to 0x1f6, NOT 0).
 */
#ifndef _VAYU_VENUS_VPU5_F45_LOGIC_H_
#define _VAYU_VENUS_VPU5_F45_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ============================================================================
 * 1. Official Xiaomi vayu-r-oss SM8150 VPU5 Register & Hardware Constants
 * ============================================================================ */

#define VAYU_VPU5_HW_VERSION                0x5010002fu

#define VAYU_VPU5_VENUS_PHYS                0x0aa00000u
#define VAYU_VPU5_WRAPPER_BASE              0x000e0000u
#define VAYU_VPU5_WRAPPER_HW_VERSION        0x0000u
#define VAYU_VPU5_WRAPPER_INTR_STATUS       0x000cu
#define VAYU_VPU5_WRAPPER_INTR_MASK         0x0010u
#define VAYU_VPU5_WRAPPER_INTR_CLEAR        0x0014u
#define VAYU_VPU5_WRAPPER_CPU_CLOCK_CONFIG  0x2000u     /* WRAPPER_BASE + 0x2000 = 0xe2000 */
#define VAYU_VPU5_WRAPPER_CPU_CGC_DIS       0x2010u     /* WRAPPER_BASE + 0x2010 = 0xe2010 */
#define VAYU_VPU5_WRAPPER_CPU_STATUS        0x2014u     /* WRAPPER_BASE + 0x2014 = 0xe2014 */
#define VAYU_VPU5_WRAPPER_CPU_STATUS_WFI    (1u << 0)

#define VAYU_VPU5_CPU_BASE                  0x000c0000u
#define VAYU_VPU5_CPU_CS_BASE               (VAYU_VPU5_CPU_BASE + 0x12000u) /* 0xd2000 */
#define VAYU_VPU5_CPU_IC_BASE               (VAYU_VPU5_CPU_BASE + 0x1f000u) /* 0xdf000 */
#define VAYU_VPU5_CPU_CS_A2HSOFTINTCLR      0x1cu
#define VAYU_VPU5_HFI_DSP_QTBL_ADDR         0x34u       /* CPU_CS_BASE + 0x34 = 0xd2034 */
#define VAYU_VPU5_HFI_DSP_UC_REGION_ADDR    0x38u       /* CPU_CS_BASE + 0x38 = 0xd2038 */
#define VAYU_VPU5_HFI_DSP_UC_REGION_SIZE    0x3cu       /* CPU_CS_BASE + 0x3c = 0xd203c */
#define VAYU_VPU5_VIDC_CTRL_INIT            0x48u
#define VAYU_VPU5_CPU_CS_SCIACMDARG0        0x4cu
#define VAYU_VPU5_CPU_CS_SCIACMDARG1        0x50u
#define VAYU_VPU5_CPU_CS_SCIACMDARG2        0x54u
#define VAYU_VPU5_SFR_ADDR                  0x5cu
#define VAYU_VPU5_UC_REGION_ADDR            0x64u
#define VAYU_VPU5_UC_REGION_SIZE            0x68u

/* Absolute register offsets inside VENUS_PHYS (0x0aa00000) */
#define VAYU_VPU5_ABS_CPU_CLOCK_CONFIG      (VAYU_VPU5_WRAPPER_BASE + VAYU_VPU5_WRAPPER_CPU_CLOCK_CONFIG)
#define VAYU_VPU5_ABS_CPU_CGC_DIS           (VAYU_VPU5_WRAPPER_BASE + VAYU_VPU5_WRAPPER_CPU_CGC_DIS)
#define VAYU_VPU5_ABS_DSP_QTBL_ADDR         (VAYU_VPU5_CPU_CS_BASE + VAYU_VPU5_HFI_DSP_QTBL_ADDR)
#define VAYU_VPU5_ABS_DSP_UC_REGION_ADDR    (VAYU_VPU5_CPU_CS_BASE + VAYU_VPU5_HFI_DSP_UC_REGION_ADDR)
#define VAYU_VPU5_ABS_DSP_UC_REGION_SIZE    (VAYU_VPU5_CPU_CS_BASE + VAYU_VPU5_HFI_DSP_UC_REGION_SIZE)

/* VPU5 Interrupt Mask Constants (bit=1: masked, bit=0: unmasked) */
#define VAYU_VPU5_INTR_ALL                  0x01cu      /* A2HWD | A2HVCODEC | A2HCPU */
#define VAYU_VPU5_INTR_MASK_A2HCPU          0x004u      /* bit 2 */
#define VAYU_VPU5_INTR_MASK_A2HVCODEC       0x008u      /* bit 3 */
#define VAYU_VPU5_INTR_MASK_A2HWD           0x010u      /* bit 4 */
#define VAYU_VPU5_INTR_MASK_RESET           0x1f6u      /* VPU5 hardware reset value (all masked) */
#define VAYU_VPU5_INTR_UNMASK_BITS          (VAYU_VPU5_INTR_MASK_A2HWD | VAYU_VPU5_INTR_MASK_A2HCPU) /* 0x14 */
#define VAYU_VPU5_INTR_MASK_BOOT            (VAYU_VPU5_INTR_MASK_RESET & ~VAYU_VPU5_INTR_UNMASK_BITS) /* 0x1e2 */
#define VAYU_VPU5_INTR_MASK_LEGACY_BROKEN   0x008u      /* old F44-02 write that unmasked upper bits */

/* HFI 3 MiB Non-Secure Shared Memory Geometry (R44-01 + VPU5) */
#define VAYU_VPU5_IOVA                      0x25800000u
#define VAYU_VPU5_TABLE_OFF                 0x00000000u
#define VAYU_VPU5_SFR_OFF                   0x00259000u
#define VAYU_VPU5_SFR_BYTES                 0x00001000u
#define VAYU_VPU5_SHARED_BYTES              0x00300000u /* 3 MiB */
#define VAYU_VPU5_TABLE_IOVA                (VAYU_VPU5_IOVA + VAYU_VPU5_TABLE_OFF) /* 0x25800000 */
#define VAYU_VPU5_SFR_IOVA                  (VAYU_VPU5_IOVA + VAYU_VPU5_SFR_OFF)   /* 0x25a59000 */
#define VAYU_VPU5_POOL_IOVA                 (VAYU_VPU5_IOVA + VAYU_VPU5_SHARED_BYTES) /* 0x25b00000 */

/* TrustZone SCM Constants (Fix #1) */
#define VAYU_VPU5_SCM_64                    (1ULL << 30)
#define VAYU_VPU5_SCM_SIP                   (2ULL << 24)
#define VAYU_VPU5_SCM_CALL(svc, cmd)        (((uint64_t)(svc) << 8) | (uint64_t)(cmd))
#define VAYU_VPU5_SCM_SVC_MP                0x0cu
#define VAYU_VPU5_SCM_CMD_MP_VIDEO_VAR      0x08u
#define VAYU_VPU5_SCM_MP_VIDEO_VAR          VAYU_VPU5_SCM_CALL(VAYU_VPU5_SCM_SVC_MP, VAYU_VPU5_SCM_CMD_MP_VIDEO_VAR)
#define VAYU_VPU5_SCM_FOUR_VALUES           4ULL

/* Known broken SCM commands that MUST NOT be called */
#define VAYU_VPU5_SCM_BROKEN_RESTORE_SECCFG VAYU_VPU5_SCM_CALL(0x0cu, 0x02u) /* RESTORE_SEC_CFG -> -5 */
#define VAYU_VPU5_SCM_BROKEN_MAINLINE_MP    VAYU_VPU5_SCM_CALL(0x04u, 0x0du) /* unsupported -> -1 */

/* Official SM8150 VPU5 TrustZone CP / Non-Pixel Bounds (vayu-r-oss) */
#define VAYU_VPU5_MEMPROT_CP_START          0x00000000u
#define VAYU_VPU5_MEMPROT_CP_SIZE           0x25800000u
#define VAYU_VPU5_MEMPROT_NONPIXEL_START    0x01000000u
#define VAYU_VPU5_MEMPROT_NONPIXEL_SIZE     0x24800000u
#define VAYU_VPU5_MEMPROT_LEGACY_CP_SIZE    0x70800000u

#define VAYU_VPU5_MEMPROT_MODE_OFF          0u
#define VAYU_VPU5_MEMPROT_MODE_LEGACY_4XX   1u
#define VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5  2u /* default on vayu */

#define VAYU_VPU5_ARG0_ERR_MASK             0x000000feu
#define VAYU_VPU5_ARG0_ERR_UC_REGION        0x00000004u

/* Compile-time invariants */
_Static_assert(VAYU_VPU5_ABS_CPU_CLOCK_CONFIG == 0x000e2000u, "WRAPPER_CPU_CLOCK_CONFIG offset");
_Static_assert(VAYU_VPU5_ABS_CPU_CGC_DIS == 0x000e2010u, "WRAPPER_CPU_CGC_DIS offset");
_Static_assert(VAYU_VPU5_ABS_DSP_QTBL_ADDR == 0x000d2034u, "HFI_DSP_QTBL_ADDR offset");
_Static_assert(VAYU_VPU5_ABS_DSP_UC_REGION_ADDR == 0x000d2038u, "HFI_DSP_UC_REGION_ADDR offset");
_Static_assert(VAYU_VPU5_ABS_DSP_UC_REGION_SIZE == 0x000d203cu, "HFI_DSP_UC_REGION_SIZE offset");
_Static_assert(VAYU_VPU5_SCM_MP_VIDEO_VAR == 0x0c08ULL, "QCOM_SCM_MP_VIDEO_VAR == (0x0c, 0x08)");
_Static_assert(VAYU_VPU5_INTR_UNMASK_BITS == 0x14u, "A2HWD | A2HCPU == 0x14");
_Static_assert(VAYU_VPU5_INTR_MASK_BOOT == 0x1e2u, "0x1f6 & ~(0x10 | 0x04) == 0x1e2");
_Static_assert(VAYU_VPU5_MEMPROT_NONPIXEL_START + VAYU_VPU5_MEMPROT_NONPIXEL_SIZE == VAYU_VPU5_IOVA,
    "nonpixel end must match VENUS_IOVA 0x25800000");
_Static_assert(VAYU_VPU5_MEMPROT_CP_START + VAYU_VPU5_MEMPROT_CP_SIZE == VAYU_VPU5_IOVA,
    "VPU5 CP end must match VENUS_IOVA 0x25800000");

/* ============================================================================
 * 2. Fix #1: QCOM_SCM_MP_VIDEO_VAR Range Lookup & Bounds Diagnostics
 * ============================================================================ */

struct vayu_vpu5_memprot_range {
	uint32_t cp_start;
	uint32_t cp_size;
	uint32_t nonpixel_start;
	uint32_t nonpixel_size;
};

static inline bool
vayu_vpu5_memprot_range_for_mode(uint32_t mode, struct vayu_vpu5_memprot_range *out)
{
	if (out == NULL) {
		return false;
	}
	if (mode == VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5) {
		out->cp_start = VAYU_VPU5_MEMPROT_CP_START;
		out->cp_size = VAYU_VPU5_MEMPROT_CP_SIZE;
		out->nonpixel_start = VAYU_VPU5_MEMPROT_NONPIXEL_START;
		out->nonpixel_size = VAYU_VPU5_MEMPROT_NONPIXEL_SIZE;
		return true;
	}
	if (mode == VAYU_VPU5_MEMPROT_MODE_LEGACY_4XX) {
		out->cp_start = VAYU_VPU5_MEMPROT_CP_START;
		out->cp_size = VAYU_VPU5_MEMPROT_LEGACY_CP_SIZE;
		out->nonpixel_start = VAYU_VPU5_MEMPROT_NONPIXEL_START;
		out->nonpixel_size = VAYU_VPU5_MEMPROT_NONPIXEL_SIZE;
		return true;
	}
	return false;
}

static inline bool
vayu_vpu5_scm_command_valid(uint64_t cmd)
{
	return cmd == VAYU_VPU5_SCM_MP_VIDEO_VAR &&
	       cmd != VAYU_VPU5_SCM_BROKEN_RESTORE_SECCFG &&
	       cmd != VAYU_VPU5_SCM_BROKEN_MAINLINE_MP;
}

struct vayu_vpu5_bounds_diag {
	bool     ok;
	bool     cp_overlaps_ns;
	bool     nonpixel_aligned_to_ns;
	bool     uc_matches_table;
	bool     dsp_matches_uc;
	bool     sfr_inside_uc;
	bool     pool_adjacent;
	uint64_t cp_end;
	uint64_t nonpixel_end;
	uint64_t uc_end;
	uint64_t pool_end;
};

static inline bool
vayu_vpu5_check_bounds(
    const struct vayu_vpu5_memprot_range *mp,
    uint32_t table_iova,
    uint32_t uc_base,
    uint32_t uc_size,
    uint32_t dsp_qtbl,
    uint32_t dsp_uc_base,
    uint32_t dsp_uc_size,
    uint32_t sfr_iova,
    uint32_t sfr_bytes,
    uint32_t pool_iova,
    uint64_t pool_bytes,
    struct vayu_vpu5_bounds_diag *out)
{
	if (out == NULL) {
		return false;
	}
	out->ok = false;
	out->cp_overlaps_ns = false;
	out->nonpixel_aligned_to_ns = false;
	out->uc_matches_table = false;
	out->dsp_matches_uc = false;
	out->sfr_inside_uc = false;
	out->pool_adjacent = false;
	out->cp_end = 0ULL;
	out->nonpixel_end = 0ULL;
	out->uc_end = 0ULL;
	out->pool_end = 0ULL;

	if (uc_size == 0u || sfr_bytes == 0u) {
		return false;
	}
	out->uc_end = (uint64_t)uc_base + (uint64_t)uc_size;
	out->uc_matches_table =
	    (table_iova == VAYU_VPU5_TABLE_IOVA) &&
	    (uc_base == table_iova) &&
	    ((uc_base & 0xfffffu) == 0u) &&
	    (uc_size == VAYU_VPU5_SHARED_BYTES);

	out->dsp_matches_uc =
	    (dsp_qtbl == table_iova) &&
	    (dsp_uc_base == uc_base) &&
	    (dsp_uc_size == uc_size);

	out->sfr_inside_uc =
	    (sfr_iova > table_iova) &&
	    (sfr_iova >= uc_base) &&
	    ((uint64_t)sfr_iova + (uint64_t)sfr_bytes <= out->uc_end);

	if (pool_bytes == 0ULL) {
		out->pool_adjacent = true;
		out->pool_end = out->uc_end;
	} else {
		out->pool_adjacent = ((uint64_t)pool_iova == out->uc_end);
		out->pool_end = (uint64_t)pool_iova + pool_bytes;
	}

	if (mp != NULL) {
		out->cp_end = (uint64_t)mp->cp_start + (uint64_t)mp->cp_size;
		out->nonpixel_end = (uint64_t)mp->nonpixel_start + (uint64_t)mp->nonpixel_size;
		out->cp_overlaps_ns = (out->cp_end > (uint64_t)uc_base);
		out->nonpixel_aligned_to_ns = (out->nonpixel_end == (uint64_t)uc_base);
	} else {
		out->nonpixel_aligned_to_ns = true;
	}

	out->ok = out->uc_matches_table &&
	          out->dsp_matches_uc &&
	          out->sfr_inside_uc &&
	          out->pool_adjacent &&
	          !out->cp_overlaps_ns &&
	          out->nonpixel_aligned_to_ns;
	return out->ok;
}

/* ============================================================================
 * 3. Fix #2: clock_config_on_enable_vpu5() & clk_cfg Diagnostics
 * ============================================================================ */

struct vayu_vpu5_clk_cfg_diag {
	uint32_t cgc_dis_before;
	uint32_t clk_cfg_before;
	uint32_t cgc_dis_after;
	uint32_t clk_cfg_after;
	bool     ok;
};

static inline bool
vayu_vpu5_clk_cfg_verify(uint32_t cgc_before, uint32_t clk_before,
    uint32_t cgc_after, uint32_t clk_after,
    struct vayu_vpu5_clk_cfg_diag *out)
{
	if (out == NULL) {
		return false;
	}
	out->cgc_dis_before = cgc_before;
	out->clk_cfg_before = clk_before;
	out->cgc_dis_after = cgc_after;
	out->clk_cfg_after = clk_after;
	out->ok = (cgc_after == 0u && clk_after == 0u);
	return out->ok;
}

/* ============================================================================
 * 4. Fix #4: interrupt_init_vpu5() Read-Modify-Write Logic
 * ============================================================================ */

static inline uint32_t
vayu_vpu5_compute_intr_mask(uint32_t current_mask, bool has_override, uint32_t override_val)
{
	uint32_t seed;

	if (has_override) {
		return override_val;
	}
	seed = (current_mask == 0u || current_mask == 0xffffffffu)
	    ? VAYU_VPU5_INTR_MASK_RESET
	    : current_mask;
	return seed & ~VAYU_VPU5_INTR_UNMASK_BITS;
}

static inline bool
vayu_vpu5_intr_mask_is_clean(uint32_t mask_val)
{
	/* A2HWD (0x10) and A2HCPU (0x04) unmasked (0); upper/reserved reset bits (0x1e2) preserved (1). */
	if ((mask_val & VAYU_VPU5_INTR_UNMASK_BITS) != 0u) {
		return false;
	}
	if ((mask_val & VAYU_VPU5_INTR_MASK_BOOT) != VAYU_VPU5_INTR_MASK_BOOT) {
		return false;
	}
	return mask_val != VAYU_VPU5_INTR_MASK_LEGACY_BROKEN;
}

/* ============================================================================
 * 5. XNU-8796 VPU5 Opt-In Boot-Arg Resolution
 * ============================================================================ */

struct vayu_vpu5_boot_args {
	bool     have_venus;
	uint32_t venus;
	bool     have_memprot;
	uint32_t memprot;
	bool     have_imask;
	uint32_t imask;
};

struct vayu_vpu5_boot_cfg {
	bool     active;
	uint32_t level;
	uint32_t memprot;
	uint32_t intr_mask;
	bool     intr_mask_override;
};

static inline void
vayu_vpu5_resolve_boot(const struct vayu_vpu5_boot_args *in, struct vayu_vpu5_boot_cfg *out)
{
	uint32_t level = (in != NULL && in->have_venus) ? in->venus : 0u;
	uint32_t memprot = VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5;
	uint32_t imask = VAYU_VPU5_INTR_MASK_BOOT;
	bool imask_override = false;

	if (out == NULL) {
		return;
	}
	out->active = false;
	out->level = 0u;
	out->memprot = VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5;
	out->intr_mask = VAYU_VPU5_INTR_MASK_BOOT;
	out->intr_mask_override = false;

	if (in == NULL || !in->have_venus || level == 0u) {
		return;
	}
	if (level > 2u) {
		level = 2u;
	}
	if (in->have_memprot) {
		memprot = in->memprot <= 2u ? in->memprot : VAYU_VPU5_MEMPROT_MODE_SM8150_VPU5;
	}
	if (in->have_imask) {
		imask = in->imask;
		imask_override = true;
	}

	out->active = true;
	out->level = level;
	out->memprot = memprot;
	out->intr_mask = imask;
	out->intr_mask_override = imask_override;
}

/* ============================================================================
 * 6. Full SM8150 VPU5 Hardware Bring-Up State-Machine Simulator
 * ============================================================================ */

enum vayu_vpu5_event {
	VAYU_VPU5_EV_RESETS = 1,
	VAYU_VPU5_EV_CLK_CFG_POST_RESETS,
	VAYU_VPU5_EV_PAS_LOAD,
	VAYU_VPU5_EV_AUTH_AND_RESET,
	VAYU_VPU5_EV_MEM_PROTECT,
	VAYU_VPU5_EV_CLK_CFG_PRE_INIT,
	VAYU_VPU5_EV_UC_MEMMAP,
	VAYU_VPU5_EV_DSP_UC_MEMMAP,
	VAYU_VPU5_EV_INTR_INIT,
	VAYU_VPU5_EV_CTRL_INIT,
	VAYU_VPU5_EV_DOWN,
};

enum vayu_vpu5_fail_reason {
	VAYU_VPU5_FAIL_NONE = 0,
	VAYU_VPU5_FAIL_SCM_WRONG_CMD,
	VAYU_VPU5_FAIL_SCM_BEFORE_AUTH,
	VAYU_VPU5_FAIL_SCM_BAD_BOUNDS,
	VAYU_VPU5_FAIL_CLK_CFG_NOT_CLEARED,
	VAYU_VPU5_FAIL_DSP_MEMMAP_MISSING,
	VAYU_VPU5_FAIL_UC_MEMMAP_BAD,
	VAYU_VPU5_FAIL_INTR_MASK_CORRUPTED,
	VAYU_VPU5_FAIL_NOT_AUTHENTICATED,
};

#define VAYU_VPU5_EVENT_LOG_MAX 32u

struct vayu_vpu5_hw_sim {
	/* Hardware registers */
	uint32_t wrapper_hw_version;
	uint32_t wrapper_intr_mask;
	uint32_t wrapper_intr_clear;
	uint32_t wrapper_cpu_cgc_dis;
	uint32_t wrapper_cpu_clock_config;
	uint32_t wrapper_cpu_status;

	uint32_t cpu_cs_a2hsoftintclr;
	uint32_t hfi_dsp_qtbl_addr;
	uint32_t hfi_dsp_uc_region_addr;
	uint32_t hfi_dsp_uc_region_size;
	uint32_t vidc_ctrl_init;
	uint32_t sciacmdarg0;
	uint32_t sciacmdarg1;
	uint32_t sciacmdarg2;
	uint32_t sfr_addr;
	uint32_t uc_region_addr;
	uint32_t uc_region_size;

	/* Subsystem state */
	bool     resets_done;
	bool     clk_cfg_post_resets_done;
	bool     pas_loaded;
	bool     authenticated;
	bool     memprot_called;
	bool     memprot_called_after_auth;
	bool     memprot_ok;
	uint64_t last_scm_cmd;
	uint64_t last_scm_arginfo;
	int32_t  last_scm_ret;

	/* Fault injection switches (all false for nominal VPU5 flow) */
	bool     inject_auth_resets_clk_cfg;    /* models real silicon where AUTH_AND_RESET resets 0x2000/0x2010 */
	bool     inject_skip_clk_cfg_pre_init;
	bool     inject_skip_dsp_memmap;
	bool     inject_legacy_intr_mask_0x8;
	bool     inject_memprot_before_auth;
	uint64_t inject_scm_cmd_override;       /* 0 = use official SCM_CALL(0x0c, 0x08) */

	/* Diagnostics */
	enum vayu_vpu5_fail_reason fail_reason;
	struct vayu_vpu5_clk_cfg_diag clk_diag_post_resets;
	struct vayu_vpu5_clk_cfg_diag clk_diag_pre_init;
	struct vayu_vpu5_bounds_diag bounds_diag;
	uint8_t  events[VAYU_VPU5_EVENT_LOG_MAX];
	unsigned event_count;
};

static inline void
vayu_vpu5_sim_record(struct vayu_vpu5_hw_sim *s, enum vayu_vpu5_event ev)
{
	if (s->event_count < VAYU_VPU5_EVENT_LOG_MAX) {
		s->events[s->event_count++] = (uint8_t)ev;
	}
}

static inline void
vayu_vpu5_sim_init(struct vayu_vpu5_hw_sim *s)
{
	const struct vayu_vpu5_hw_sim zero = { 0 };
	*s = zero;
	s->wrapper_hw_version = VAYU_VPU5_HW_VERSION;
	s->wrapper_intr_mask = VAYU_VPU5_INTR_MASK_RESET; /* 0x1f6 */
	/* Non-zero reset values on SM8150 VPU5 before clock_config_on_enable_vpu5() */
	s->wrapper_cpu_cgc_dis = 0x1u;
	s->wrapper_cpu_clock_config = 0x1u;
	s->inject_auth_resets_clk_cfg = true;
}

static inline void
vayu_vpu5_sim_resets(struct vayu_vpu5_hw_sim *s)
{
	uint32_t cgc_before, clk_before;

	vayu_vpu5_sim_record(s, VAYU_VPU5_EV_RESETS);
	s->resets_done = true;
	/* Reset puts wrapper_intr_mask at 0x1f6 (all masked), NOT 0 */
	s->wrapper_intr_mask = VAYU_VPU5_INTR_MASK_RESET;
	s->cpu_cs_a2hsoftintclr = 1u;
	s->wrapper_intr_clear = VAYU_VPU5_INTR_ALL;

	/* clock_config_on_enable_vpu5("after resets") */
	cgc_before = s->wrapper_cpu_cgc_dis;
	clk_before = s->wrapper_cpu_clock_config;
	s->wrapper_cpu_cgc_dis = 0u;
	s->wrapper_cpu_clock_config = 0u;
	(void)vayu_vpu5_clk_cfg_verify(cgc_before, clk_before,
	    s->wrapper_cpu_cgc_dis, s->wrapper_cpu_clock_config, &s->clk_diag_post_resets);
	s->clk_cfg_post_resets_done = true;
	vayu_vpu5_sim_record(s, VAYU_VPU5_EV_CLK_CFG_POST_RESETS);
}

static inline bool
vayu_vpu5_sim_scm_memprot(struct vayu_vpu5_hw_sim *s, uint32_t memprot_mode)
{
	struct vayu_vpu5_memprot_range range;
	uint64_t cmd = s->inject_scm_cmd_override != 0ULL
	    ? s->inject_scm_cmd_override
	    : VAYU_VPU5_SCM_MP_VIDEO_VAR;

	if (memprot_mode == VAYU_VPU5_MEMPROT_MODE_OFF) {
		return true;
	}
	if (!vayu_vpu5_memprot_range_for_mode(memprot_mode, &range)) {
		return false;
	}
	vayu_vpu5_sim_record(s, VAYU_VPU5_EV_MEM_PROTECT);
	s->memprot_called = true;
	s->memprot_called_after_auth = s->authenticated;
	s->last_scm_cmd = cmd;
	s->last_scm_arginfo = VAYU_VPU5_SCM_FOUR_VALUES;

	/* Exact SM8150 TrustZone behavior observed on vayu */
	if (cmd == VAYU_VPU5_SCM_BROKEN_RESTORE_SECCFG) {
		s->last_scm_ret = -5;
		s->memprot_ok = false;
		s->fail_reason = VAYU_VPU5_FAIL_SCM_WRONG_CMD;
		return false;
	}
	if (cmd == VAYU_VPU5_SCM_BROKEN_MAINLINE_MP || cmd != VAYU_VPU5_SCM_MP_VIDEO_VAR) {
		s->last_scm_ret = -1;
		s->memprot_ok = false;
		s->fail_reason = VAYU_VPU5_FAIL_SCM_WRONG_CMD;
		return false;
	}
	if (!s->authenticated) {
		/* Called before auth_and_reset(): TZ rejects or resets on subsequent auth */
		s->last_scm_ret = -2;
		s->memprot_ok = false;
		s->fail_reason = VAYU_VPU5_FAIL_SCM_BEFORE_AUTH;
		return false;
	}
	if (range.cp_start != VAYU_VPU5_MEMPROT_CP_START ||
	    range.cp_size != VAYU_VPU5_MEMPROT_CP_SIZE ||
	    range.nonpixel_start != VAYU_VPU5_MEMPROT_NONPIXEL_START ||
	    range.nonpixel_size != VAYU_VPU5_MEMPROT_NONPIXEL_SIZE) {
		s->last_scm_ret = -22;
		s->memprot_ok = false;
		s->fail_reason = VAYU_VPU5_FAIL_SCM_BAD_BOUNDS;
		return false;
	}
	s->last_scm_ret = 0;
	s->memprot_ok = true;
	return true;
}

static inline bool
vayu_vpu5_sim_firmware_up(struct vayu_vpu5_hw_sim *s, uint32_t memprot_mode)
{
	vayu_vpu5_sim_record(s, VAYU_VPU5_EV_PAS_LOAD);
	s->pas_loaded = true;

	if (s->inject_memprot_before_auth) {
		(void)vayu_vpu5_sim_scm_memprot(s, memprot_mode);
	}

	vayu_vpu5_sim_record(s, VAYU_VPU5_EV_AUTH_AND_RESET);
	s->authenticated = true;
	s->wrapper_intr_mask = VAYU_VPU5_INTR_MASK_RESET;
	if (s->inject_auth_resets_clk_cfg) {
		/* Model Venus subsystem reset restoring clock config registers */
		s->wrapper_cpu_cgc_dis = 0x1u;
		s->wrapper_cpu_clock_config = 0x1u;
	}

	if (!s->inject_memprot_before_auth) {
		(void)vayu_vpu5_sim_scm_memprot(s, memprot_mode);
	}
	return true;
}

static inline bool
vayu_vpu5_sim_venus_run(struct vayu_vpu5_hw_sim *s, uint32_t memprot_mode,
    bool imask_override, uint32_t imask_val, uint64_t pool_bytes)
{
	struct vayu_vpu5_memprot_range mp;
	const struct vayu_vpu5_memprot_range *mp_ptr = NULL;

	/* Fix #2: clock_config_on_enable_vpu5() before VIDC_CTRL_INIT */
	if (!s->inject_skip_clk_cfg_pre_init) {
		uint32_t cgc_before = s->wrapper_cpu_cgc_dis;
		uint32_t clk_before = s->wrapper_cpu_clock_config;

		s->wrapper_cpu_cgc_dis = 0u;
		s->wrapper_cpu_clock_config = 0u;
		(void)vayu_vpu5_clk_cfg_verify(cgc_before, clk_before,
		    s->wrapper_cpu_cgc_dis, s->wrapper_cpu_clock_config, &s->clk_diag_pre_init);
		vayu_vpu5_sim_record(s, VAYU_VPU5_EV_CLK_CFG_PRE_INIT);
	} else {
		(void)vayu_vpu5_clk_cfg_verify(s->wrapper_cpu_cgc_dis, s->wrapper_cpu_clock_config,
		    s->wrapper_cpu_cgc_dis, s->wrapper_cpu_clock_config, &s->clk_diag_pre_init);
	}

	/* Standard HFI UC memmap registers */
	s->uc_region_addr = VAYU_VPU5_TABLE_IOVA;
	s->uc_region_size = VAYU_VPU5_SHARED_BYTES;
	s->sciacmdarg2 = VAYU_VPU5_TABLE_IOVA;
	s->sciacmdarg1 = 1u;
	s->sfr_addr = VAYU_VPU5_SFR_IOVA;
	vayu_vpu5_sim_record(s, VAYU_VPU5_EV_UC_MEMMAP);

	/* Fix #3: setup_dsp_uc_memmap_vpu5() */
	if (!s->inject_skip_dsp_memmap) {
		s->hfi_dsp_qtbl_addr = VAYU_VPU5_TABLE_IOVA;
		s->hfi_dsp_uc_region_addr = VAYU_VPU5_TABLE_IOVA;
		s->hfi_dsp_uc_region_size = VAYU_VPU5_SHARED_BYTES;
		vayu_vpu5_sim_record(s, VAYU_VPU5_EV_DSP_UC_MEMMAP);
	}

	if (vayu_vpu5_memprot_range_for_mode(memprot_mode, &mp)) {
		mp_ptr = &mp;
	}
	(void)vayu_vpu5_check_bounds(
	    mp_ptr,
	    VAYU_VPU5_TABLE_IOVA,
	    s->uc_region_addr, s->uc_region_size,
	    s->hfi_dsp_qtbl_addr, s->hfi_dsp_uc_region_addr, s->hfi_dsp_uc_region_size,
	    s->sfr_addr, VAYU_VPU5_SFR_BYTES,
	    VAYU_VPU5_POOL_IOVA, pool_bytes,
	    &s->bounds_diag);

	/* Pre-clear SCIACMDARG0 */
	s->sciacmdarg0 = 0u;

	/* Fix #4: interrupt_init_vpu5() */
	if (s->inject_legacy_intr_mask_0x8) {
		s->wrapper_intr_mask = VAYU_VPU5_INTR_MASK_LEGACY_BROKEN;
	} else {
		s->wrapper_intr_mask = vayu_vpu5_compute_intr_mask(
		    s->wrapper_intr_mask, imask_override, imask_val);
	}
	vayu_vpu5_sim_record(s, VAYU_VPU5_EV_INTR_INIT);

	/* Trigger VIDC_CTRL_INIT */
	s->vidc_ctrl_init = 1u;
	vayu_vpu5_sim_record(s, VAYU_VPU5_EV_CTRL_INIT);

	/* Evaluate VPU5 hardware preconditions for firmware boot answer */
	if (!s->authenticated) {
		s->sciacmdarg0 = 0u;
		s->fail_reason = VAYU_VPU5_FAIL_NOT_AUTHENTICATED;
		return false;
	}
	if (!s->memprot_ok) {
		s->sciacmdarg0 = 0u;
		if (s->fail_reason == VAYU_VPU5_FAIL_NONE) {
			s->fail_reason = VAYU_VPU5_FAIL_SCM_BAD_BOUNDS;
		}
		return false;
	}
	if (s->wrapper_cpu_cgc_dis != 0u || s->wrapper_cpu_clock_config != 0u) {
		s->sciacmdarg0 = 0u;
		s->fail_reason = VAYU_VPU5_FAIL_CLK_CFG_NOT_CLEARED;
		return false;
	}
	if (s->uc_region_addr != VAYU_VPU5_TABLE_IOVA ||
	    s->uc_region_size != VAYU_VPU5_SHARED_BYTES ||
	    s->sciacmdarg2 != VAYU_VPU5_TABLE_IOVA ||
	    s->sfr_addr != VAYU_VPU5_SFR_IOVA) {
		s->sciacmdarg0 = VAYU_VPU5_ARG0_ERR_UC_REGION;
		s->fail_reason = VAYU_VPU5_FAIL_UC_MEMMAP_BAD;
		return false;
	}
	if (s->hfi_dsp_qtbl_addr != VAYU_VPU5_TABLE_IOVA ||
	    s->hfi_dsp_uc_region_addr != VAYU_VPU5_TABLE_IOVA ||
	    s->hfi_dsp_uc_region_size != VAYU_VPU5_SHARED_BYTES) {
		s->sciacmdarg0 = VAYU_VPU5_ARG0_ERR_UC_REGION;
		s->fail_reason = VAYU_VPU5_FAIL_DSP_MEMMAP_MISSING;
		return false;
	}
	if (!imask_override && !vayu_vpu5_intr_mask_is_clean(s->wrapper_intr_mask)) {
		s->sciacmdarg0 = 0u;
		s->fail_reason = VAYU_VPU5_FAIL_INTR_MASK_CORRUPTED;
		return false;
	}

	/* All 4 VPU5 invariants satisfied: firmware boots and answers VIDC_CTRL_INIT! */
	s->sciacmdarg0 = 1u;
	s->wrapper_cpu_status = VAYU_VPU5_WRAPPER_CPU_STATUS_WFI;
	s->fail_reason = VAYU_VPU5_FAIL_NONE;
	return true;
}

static inline void
vayu_vpu5_sim_down(struct vayu_vpu5_hw_sim *s)
{
	/* Mask all wrapper interrupts cleanly back to 0x1f6 (NOT 0) */
	s->wrapper_intr_mask = VAYU_VPU5_INTR_MASK_RESET;
	s->cpu_cs_a2hsoftintclr = 1u;
	s->wrapper_intr_clear = VAYU_VPU5_INTR_ALL;
	s->authenticated = false;
	vayu_vpu5_sim_record(s, VAYU_VPU5_EV_DOWN);
}

#endif /* _VAYU_VENUS_VPU5_F45_LOGIC_H_ */

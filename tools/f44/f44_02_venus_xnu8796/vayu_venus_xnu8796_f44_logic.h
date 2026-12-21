/*
 * Copyright (c) 2026 HakiOS (vayu port). All rights reserved.
 *
 * vayu_venus_xnu8796_f44_logic.h -- Track F44-02
 * SM8150 Venus Multi-OS Backport Logic for XNU-8796 (iOS 16.5 & macOS 13.4).
 *
 * Pure C11, zero-float, host-testable logic header (only <stdbool.h>, <stddef.h>,
 * <stdint.h>) combining all four verified pillars:
 *
 *   1. F42-06: 19-step Power Mode 4 (vayu_venus_pwr=4: PLL0, mvsc/mvs0/mvs1 GDSC,
 *      gcc video_axi0 0xb024 -> 0x4221, deferred tolerant wrapper MMCC handshake,
 *      g_voted branch handling, and exact 17-step reverse safe teardown).
 *   2. F43-02: Apps-SMMU (qcom,qsmmu-v500) bidirectional 15-bit overlap mask,
 *      active-CB skipping, sees computed AFTER smmu_find() with HYP denylist guard
 *      (0x80000000 / 0x800002e0), SCM_FOUR_VALUES = 4ULL (fixing 0x11114ULL),
 *      show_sfr() cache-invalidate + dmb sy order, and 500 ms VIDC_CTRL_INIT poll
 *      with full (arg0 & 0xfe) error check + show_sfr() on error/timeout.
 *   3. R44-01: Exact SM8150 HFI 3 MiB shared layout (VENUS_TABLE_OFF = 0x0,
 *      VENUS_QUEUES_OFF = 0xc0, VENUS_SFR_OFF = 0x259000, VENUS_SHARED_BYTES =
 *      0x300000, UC_REGION_ADDR = CPU_CS_SCIACMDARG2 = 0x25800000, UC_REGION_SIZE
 *      = 0x300000, SFR_ADDR = 0x25a59000, CPU_CS_SCIACMDARG0 = 0 pre-clear,
 *      WRAPPER_INTR_MASK = 0x8, exact SMMU L3 4 KiB mapping for 3 MiB + pool at
 *      0x25b00000).
 *   4. R44-08: XNU-8796 cacheability safety (XNU_MONITOR=0 / __ARM_PTE_PHYSMAP__=0
 *      L2-block WB physmap): default safe WB + explicit 64-byte-line cache sync
 *      (dc civac / dc ivac, zero WB/NC alias crash), with optional opt-in diagnostic
 *      vayu_venus_wcomb=1 A/B toggle. Strictly opt-in (vayu_venus=0 default).
 */
#ifndef _VAYU_VENUS_XNU8796_F44_LOGIC_H_
#define _VAYU_VENUS_XNU8796_F44_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ============================================================================
 * 1. SM8150 Hardware Register Constants & Bit Definitions
 * ============================================================================ */

#define VAYU_V8796_GCC_BASE             0x00100000u
#define VAYU_V8796_GCC_AHB_OFF          0x0000b004u     /* 0x10b004 */
#define VAYU_V8796_GCC_XO_OFF           0x0000b040u     /* 0x10b040 */
#define VAYU_V8796_GCC_AXIC_OFF         0x0000b02cu     /* 0x10b02c */
#define VAYU_V8796_GCC_AXI0_OFF         0x0000b024u     /* 0x10b024 */
#define VAYU_V8796_GCC_AXI1_OFF         0x0000b028u     /* 0x10b028 */

#define VAYU_V8796_VIDEOC_BASE          0x0ab00000u
#define VAYU_V8796_PLL0_OFF             0x0000042cu     /* 0xab0042c */
#define VAYU_V8796_IRIS_CMD_OFF         0x000007f0u     /* 0xab007f0 */
#define VAYU_V8796_IRIS_CFG_OFF         0x000007f4u     /* 0xab007f4 */
#define VAYU_V8796_GDSC_MVSC_OFF        0x00000814u     /* 0xab00814 */
#define VAYU_V8796_MVSC_CORE_OFF        0x00000850u     /* 0xab00850 */
#define VAYU_V8796_GDSC_MVS0_OFF        0x00000874u     /* 0xab00874 */
#define VAYU_V8796_MVS0_CORE_OFF        0x00000890u     /* 0xab00890 */
#define VAYU_V8796_GDSC_MVS1_OFF        0x000008b4u     /* 0xab008b4 */
#define VAYU_V8796_MVS1_CORE_OFF        0x000008d0u     /* 0xab008d0 */
#define VAYU_V8796_IRIS_AHB_OFF         0x000008f4u     /* 0xab008f4 */
#define VAYU_V8796_CC_XO_OFF            0x00000984u     /* 0xab00984 */

#define VAYU_V8796_VENUS_PHYS           0x0aa00000u
#define VAYU_V8796_WRAPPER_OFF          0x000e0000u
#define VAYU_V8796_CPU_CS_OFF           0x000d2000u
#define VAYU_V8796_WRAPPER_INTR_MASK    0x10u
#define VAYU_V8796_WRAPPER_INTR_CLEAR   0x14u
#define VAYU_V8796_WRAPPER_VCODEC0_STAT 0x90u
#define VAYU_V8796_WRAPPER_VCODEC0_CTRL 0x94u
#define VAYU_V8796_WRAPPER_VCODEC1_STAT 0x110u
#define VAYU_V8796_WRAPPER_VCODEC1_CTRL 0x114u
#define VAYU_V8796_CPU_CS_A2HSOFTINTCLR 0x1cu
#define VAYU_V8796_VIDC_CTRL_INIT       0x48u
#define VAYU_V8796_CPU_CS_SCIACMDARG0   0x4cu
#define VAYU_V8796_CPU_CS_SCIACMDARG1   0x50u
#define VAYU_V8796_CPU_CS_SCIACMDARG2   0x54u
#define VAYU_V8796_SFR_ADDR             0x5cu
#define VAYU_V8796_UC_REGION_ADDR       0x64u
#define VAYU_V8796_UC_REGION_SIZE       0x68u

#define VAYU_V8796_INTR_ALL             0x1cu
#define VAYU_V8796_INTR_MASK_BOOT       0x08u   /* WRAPPER_INTR_MASK_A2HVCODEC_MASK */

#define VAYU_V8796_CBCR_ENABLE          (1u << 0)
#define VAYU_V8796_CBCR_ARES            (1u << 2)
#define VAYU_V8796_CBCR_CLK_OFF         (1u << 31)

#define VAYU_V8796_GDSCR_SW_COLLAPSE    (1u << 0)
#define VAYU_V8796_GDSCR_HW_CONTROL     (1u << 1)
#define VAYU_V8796_GDSCR_SW_OVERRIDE    (1u << 2)
#define VAYU_V8796_GDSCR_PWR_ON         (1u << 31)
#define VAYU_V8796_MMCC_STATUS_ACK      (1u << 1)

#define VAYU_V8796_GDSC_MASK_MVSC       (1u << 0)
#define VAYU_V8796_GDSC_MASK_MVS0       (1u << 1)
#define VAYU_V8796_GDSC_MASK_MVS1       (1u << 2)

/* PIL & PAS invariants */
#define VAYU_V8796_PAS_ID               9u
#define VAYU_V8796_PIL_PHYS             0x97600000u
#define VAYU_V8796_PIL_SIZE             0x00500000u
#define VAYU_V8796_PIL_FORBIDDEN_PHYS   0x96e00000u

/* ============================================================================
 * 2. R44-01 Exact SM8150 HFI 3 MiB Shared Layout & R44-08 Cache-Sync Constants
 * ============================================================================ */

#define VAYU_V8796_IOVA                 0x25800000ULL
#define VAYU_V8796_TABLE_OFF            0x00000000u
#define VAYU_V8796_TABLE_BYTES          0x000000c0u
#define VAYU_V8796_QHDR_OFF             0x00000018u
#define VAYU_V8796_QHDR_BYTES           0x00000038u
#define VAYU_V8796_QUEUE_COUNT          3u
#define VAYU_V8796_QUEUE_BYTES          0x000c8000u     /* 1024 * 50 * 16 */
#define VAYU_V8796_QUEUES_OFF           (VAYU_V8796_TABLE_OFF + VAYU_V8796_TABLE_BYTES) /* 0xc0 */
#define VAYU_V8796_QUEUE_AREA_BYTES     \
	((VAYU_V8796_QUEUES_OFF + VAYU_V8796_QUEUE_COUNT * VAYU_V8796_QUEUE_BYTES + 0xfffu) & ~0xfffu) /* 0x259000 */
#define VAYU_V8796_SFR_OFF              VAYU_V8796_QUEUE_AREA_BYTES                     /* 0x259000 */
#define VAYU_V8796_SFR_BYTES            0x00001000u
#define VAYU_V8796_QDSS_OFF             (VAYU_V8796_SFR_OFF + VAYU_V8796_SFR_BYTES)     /* 0x25a000 */
#define VAYU_V8796_QDSS_BYTES           0x00001000u
#define VAYU_V8796_SHARED_BYTES         0x00300000u     /* 3 MiB = Linux SHARED_QSIZE */
#define VAYU_V8796_POOL_IOVA            (VAYU_V8796_IOVA + (uint64_t)VAYU_V8796_SHARED_BYTES) /* 0x25b00000 */

#define VAYU_V8796_TABLE_IOVA           ((uint32_t)VAYU_V8796_IOVA + VAYU_V8796_TABLE_OFF) /* 0x25800000 */
#define VAYU_V8796_SFR_IOVA             ((uint32_t)VAYU_V8796_IOVA + VAYU_V8796_SFR_OFF)   /* 0x25a59000 */
#define VAYU_V8796_DMA_LINE             64u

/* ============================================================================
 * 3. F43-02 Apps-SMMU (qcom,qsmmu-v500) & Qualcomm SCM Constants
 * ============================================================================ */

#define VAYU_V8796_SMMU_SID_LIVE        0x2300u
#define VAYU_V8796_SMMU_SID_VENDOR      0x1300u
#define VAYU_V8796_SMMU_SID_MASK        0x0060u

#define VAYU_V8796_SMMU_SMR_VALID       0x80000000u
#define VAYU_V8796_SMMU_SID_BITS        0x00007fffu
#define VAYU_V8796_SMMU_SCR0_EXIDS      (1u << 3)
#define VAYU_V8796_SMMU_CB_SCTLR_M      (1u << 0)
#define VAYU_V8796_SMMU_S2CR_CB_MASK    0x000000ffu

#define VAYU_V8796_SMMU_HYP_CHECK_MASK  0x80007fffu
#define VAYU_V8796_SMMU_HYP_DENY_SID0   0x80000000u
#define VAYU_V8796_SMMU_HYP_DENY_SID2E0 0x800002e0u

#define VAYU_V8796_SMMU_MAX_MATCHES     256u
#define VAYU_V8796_SMMU_MAX_CONTEXTS    256u
#define VAYU_V8796_SMMU_INVALID_IDX     (~0u)
#define VAYU_V8796_SMMU_PTE_ADDR_MASK   0x0000fffffffff000ULL
#define VAYU_V8796_VENUS_PTE            (3ULL | (1ULL << 6) | (2ULL << 8) | (1ULL << 10) | (1ULL << 11))

#define VAYU_V8796_ARG0_ERR_MASK        0x000000feu
#define VAYU_V8796_ARG0_ERR_UC_REGION   0x00000004u

#define VAYU_V8796_SCM_TYPE_VAL         0u
#define VAYU_V8796_SCM_TYPE_RO          1u
#define VAYU_V8796_SCM_TYPE_RW          2u
#define VAYU_V8796_SCM_TYPE_BUFVAL      3u
#define VAYU_V8796_SCM_FOUR_VALUES      4ULL
#define VAYU_V8796_SCM_OLD_BROKEN       0x11114ULL

/* ============================================================================
 * 4. F42-06 Power Plan Mode 4 & Reverse Teardown (ABI-identical to vayu_venus_pwr.h)
 * ============================================================================ */

enum vayu_v8796_power_step {
	VAYU_V8796_STEP_RAILS = 1,
	VAYU_V8796_STEP_BCM,
	VAYU_V8796_STEP_GCC_AHB,
	VAYU_V8796_STEP_GCC_REST,
	VAYU_V8796_STEP_CC_XO,
	VAYU_V8796_STEP_PLL0,
	VAYU_V8796_STEP_IRIS_RCG,
	VAYU_V8796_STEP_IRIS_AHB,
	VAYU_V8796_STEP_MVSC_CORE,
	VAYU_V8796_STEP_MVS0_CORE,
	VAYU_V8796_STEP_MVS1_CORE,
	VAYU_V8796_STEP_GDSC_MVSC,
	VAYU_V8796_STEP_GDSC_MVS0,
	VAYU_V8796_STEP_GDSC_MVS1,
	VAYU_V8796_STEP_RESETS,
	VAYU_V8796_STEP_GCC_XO,
	VAYU_V8796_STEP_GCC_AXIC,
	VAYU_V8796_STEP_GCC_AXI0,
	VAYU_V8796_STEP_GCC_AXI1,
	VAYU_V8796_STEP_MMCC_HANDSHAKE,
	VAYU_V8796_STEP_COUNT
};

#define VAYU_V8796_MODE_LEGACY          0u
#define VAYU_V8796_MODE_CLOCKS_FIRST_1  1u
#define VAYU_V8796_MODE_CLOCKS_FIRST_0  2u
#define VAYU_V8796_MODE_LEGACY_1        3u
#define VAYU_V8796_MODE_GDSC_THEN_REST  4u
#define VAYU_V8796_MODES                5u

static inline int
vayu_v8796_mmcc_control(uint32_t mode)
{
	switch (mode) {
	case VAYU_V8796_MODE_CLOCKS_FIRST_1:
	case VAYU_V8796_MODE_LEGACY_1:
	case VAYU_V8796_MODE_GDSC_THEN_REST:
		return 1;
	case VAYU_V8796_MODE_CLOCKS_FIRST_0:
		return 0;
	default:
		return -1;
	}
}

static inline bool
vayu_v8796_clocks_first(uint32_t mode)
{
	return mode == VAYU_V8796_MODE_CLOCKS_FIRST_1 ||
	       mode == VAYU_V8796_MODE_CLOCKS_FIRST_0;
}

static inline bool
vayu_v8796_mmcc_deferred(uint32_t mode)
{
	return mode == VAYU_V8796_MODE_GDSC_THEN_REST;
}

static inline bool
vayu_v8796_need_mvs0(uint32_t gdsc_mask)
{
	return (gdsc_mask & VAYU_V8796_GDSC_MASK_MVS0) != 0u;
}

static inline bool
vayu_v8796_need_mvs1(uint32_t gdsc_mask)
{
	return (gdsc_mask & VAYU_V8796_GDSC_MASK_MVS1) != 0u;
}

static inline unsigned
vayu_v8796_power_plan(uint32_t mode, uint8_t *steps, unsigned capacity)
{
	static const uint8_t legacy[] = {
		VAYU_V8796_STEP_RAILS, VAYU_V8796_STEP_BCM, VAYU_V8796_STEP_GCC_AHB,
		VAYU_V8796_STEP_GDSC_MVSC, VAYU_V8796_STEP_GDSC_MVS0, VAYU_V8796_STEP_GDSC_MVS1,
		VAYU_V8796_STEP_GCC_REST, VAYU_V8796_STEP_CC_XO, VAYU_V8796_STEP_PLL0,
		VAYU_V8796_STEP_IRIS_RCG, VAYU_V8796_STEP_IRIS_AHB, VAYU_V8796_STEP_MVSC_CORE,
		VAYU_V8796_STEP_MVS0_CORE, VAYU_V8796_STEP_MVS1_CORE, VAYU_V8796_STEP_RESETS,
	};
	static const uint8_t clocks_first[] = {
		VAYU_V8796_STEP_RAILS, VAYU_V8796_STEP_BCM, VAYU_V8796_STEP_GCC_AHB,
		VAYU_V8796_STEP_GCC_REST, VAYU_V8796_STEP_CC_XO, VAYU_V8796_STEP_PLL0,
		VAYU_V8796_STEP_IRIS_RCG, VAYU_V8796_STEP_IRIS_AHB, VAYU_V8796_STEP_MVSC_CORE,
		VAYU_V8796_STEP_MVS0_CORE, VAYU_V8796_STEP_MVS1_CORE, VAYU_V8796_STEP_GDSC_MVSC,
		VAYU_V8796_STEP_GDSC_MVS0, VAYU_V8796_STEP_GDSC_MVS1, VAYU_V8796_STEP_RESETS,
	};
	static const uint8_t gdsc_then_rest[] = {
		VAYU_V8796_STEP_RAILS, VAYU_V8796_STEP_BCM, VAYU_V8796_STEP_GCC_AHB,
		VAYU_V8796_STEP_CC_XO, VAYU_V8796_STEP_GCC_XO,
		VAYU_V8796_STEP_PLL0, VAYU_V8796_STEP_IRIS_RCG, VAYU_V8796_STEP_IRIS_AHB,
		VAYU_V8796_STEP_GDSC_MVSC, VAYU_V8796_STEP_MVSC_CORE, VAYU_V8796_STEP_GCC_AXIC,
		VAYU_V8796_STEP_GDSC_MVS0, VAYU_V8796_STEP_MVS0_CORE, VAYU_V8796_STEP_GCC_AXI0,
		VAYU_V8796_STEP_GDSC_MVS1, VAYU_V8796_STEP_MVS1_CORE, VAYU_V8796_STEP_GCC_AXI1,
		VAYU_V8796_STEP_MMCC_HANDSHAKE, VAYU_V8796_STEP_RESETS,
	};
	const uint8_t *from;
	unsigned count;

	if (mode == VAYU_V8796_MODE_GDSC_THEN_REST) {
		from = gdsc_then_rest;
		count = (unsigned)(sizeof(gdsc_then_rest) / sizeof(gdsc_then_rest[0]));
	} else if (vayu_v8796_clocks_first(mode)) {
		from = clocks_first;
		count = (unsigned)(sizeof(clocks_first) / sizeof(clocks_first[0]));
	} else {
		from = legacy;
		count = (unsigned)(sizeof(legacy) / sizeof(legacy[0]));
	}
	if (steps == NULL || capacity < count) {
		return 0u;
	}
	for (unsigned i = 0u; i < count; i++) {
		steps[i] = from[i];
	}
	return count;
}

static inline unsigned
vayu_v8796_teardown_plan(uint32_t mode, uint8_t *steps, unsigned capacity)
{
	static const uint8_t mode4_down[] = {
		VAYU_V8796_STEP_MMCC_HANDSHAKE,
		VAYU_V8796_STEP_GCC_AXI1, VAYU_V8796_STEP_MVS1_CORE, VAYU_V8796_STEP_GDSC_MVS1,
		VAYU_V8796_STEP_GCC_AXI0, VAYU_V8796_STEP_MVS0_CORE, VAYU_V8796_STEP_GDSC_MVS0,
		VAYU_V8796_STEP_GCC_AXIC, VAYU_V8796_STEP_MVSC_CORE, VAYU_V8796_STEP_GDSC_MVSC,
		VAYU_V8796_STEP_IRIS_AHB, VAYU_V8796_STEP_IRIS_RCG, VAYU_V8796_STEP_PLL0,
		VAYU_V8796_STEP_GCC_XO, VAYU_V8796_STEP_CC_XO, VAYU_V8796_STEP_GCC_AHB,
		VAYU_V8796_STEP_BCM,
	};
	static const uint8_t legacy_down[] = {
		VAYU_V8796_STEP_MVS1_CORE, VAYU_V8796_STEP_MVS0_CORE, VAYU_V8796_STEP_MVSC_CORE,
		VAYU_V8796_STEP_IRIS_AHB, VAYU_V8796_STEP_CC_XO,
		VAYU_V8796_STEP_IRIS_RCG, VAYU_V8796_STEP_PLL0,
		VAYU_V8796_STEP_GDSC_MVS1, VAYU_V8796_STEP_GDSC_MVS0, VAYU_V8796_STEP_GDSC_MVSC,
		VAYU_V8796_STEP_GCC_REST, VAYU_V8796_STEP_GCC_AHB, VAYU_V8796_STEP_BCM,
	};
	const uint8_t *from = vayu_v8796_mmcc_deferred(mode) ? mode4_down : legacy_down;
	unsigned count = vayu_v8796_mmcc_deferred(mode)
	    ? (unsigned)(sizeof(mode4_down) / sizeof(mode4_down[0]))
	    : (unsigned)(sizeof(legacy_down) / sizeof(legacy_down[0]));

	if (steps == NULL || capacity < count) {
		return 0u;
	}
	for (unsigned i = 0u; i < count; i++) {
		steps[i] = from[i];
	}
	return count;
}

/* ============================================================================
 * 5. XNU-8796 Opt-In Boot-Arg Resolution (Strictly vayu_venus=0 Default)
 * ============================================================================ */

struct vayu_v8796_boot_args {
	bool     have_venus;
	uint32_t venus;
	bool     have_gdsc;
	uint32_t gdsc;
	bool     have_pwr;
	uint32_t pwr;
	bool     have_voted;
	uint32_t voted;
	bool     have_imask;
	uint32_t imask;
	bool     have_wcomb;
	uint32_t wcomb;
	bool     have_memprot;
	uint32_t memprot;
};

struct vayu_v8796_boot_cfg {
	bool     active;
	uint32_t level;
	uint32_t gdsc_mask;
	uint32_t pwr;
	uint32_t voted;
	uint32_t intr_mask;
	uint32_t wcomb;
	uint32_t memprot;
};

static inline void
vayu_v8796_resolve_boot(const struct vayu_v8796_boot_args *in,
    struct vayu_v8796_boot_cfg *out)
{
	uint32_t level = in->have_venus ? in->venus : 0u;
	uint32_t gdsc_mask = 1u;
	uint32_t pwr = VAYU_V8796_MODE_LEGACY;
	uint32_t voted = 0u;
	uint32_t imask = VAYU_V8796_INTR_MASK_BOOT;
	uint32_t wcomb = 0u;
	uint32_t memprot = 0u;

	out->active = false;
	out->level = 0u;
	out->gdsc_mask = 0u;
	out->pwr = VAYU_V8796_MODE_LEGACY;
	out->voted = 0u;
	out->intr_mask = VAYU_V8796_INTR_MASK_BOOT;
	out->wcomb = 0u;
	out->memprot = 0u;

	if (!in->have_venus || level == 0u) {
		return;
	}
	if (level > 2u) {
		level = 2u;
	}
	if (in->have_gdsc) {
		gdsc_mask = in->gdsc;
	}
	gdsc_mask &= 7u;
	if (gdsc_mask == 0u) {
		gdsc_mask = 1u;
	}
	if (level >= 2u) {
		gdsc_mask |= VAYU_V8796_GDSC_MASK_MVS0;
	}

	if (in->have_pwr) {
		pwr = in->pwr;
	}
	if (pwr >= VAYU_V8796_MODES) {
		pwr = VAYU_V8796_MODE_LEGACY;
	}

	if (in->have_voted) {
		voted = in->voted;
	} else if (pwr == VAYU_V8796_MODE_GDSC_THEN_REST) {
		voted = 1u;
	}

	if (in->have_imask) {
		imask = in->imask;
	}
	if (in->have_wcomb) {
		wcomb = in->wcomb != 0u ? 1u : 0u;
	}
	if (in->have_memprot) {
		memprot = in->memprot <= 2u ? in->memprot : 0u;
	}

	out->active = true;
	out->level = level;
	out->gdsc_mask = gdsc_mask;
	out->pwr = pwr;
	out->voted = voted;
	out->intr_mask = imask;
	out->wcomb = wcomb;
	out->memprot = memprot;
}

/* ============================================================================
 * 6. SM8150 Power / Mode 4 Hardware Simulator (Forward + Reverse Teardown)
 * ============================================================================ */

#define VAYU_V8796_TRACE_MAX 64u

enum vayu_v8796_pwr_err {
	VAYU_V8796_PWR_OK = 0,
	VAYU_V8796_PWR_ERR_BAD_PLAN,
	VAYU_V8796_PWR_ERR_GCC_AXIC_CLK_OFF,
	VAYU_V8796_PWR_ERR_GCC_AXI0_CLK_OFF,
	VAYU_V8796_PWR_ERR_GCC_AXI1_CLK_OFF,
	VAYU_V8796_PWR_ERR_VOTED_CLK,
	VAYU_V8796_PWR_ERR_GDSC_NO_PWR_ON,
	VAYU_V8796_PWR_ERR_MMCC_FATAL_NO_ACK,
	VAYU_V8796_PWR_ERR_TEARDOWN_ORDER,
};

struct vayu_v8796_hw {
	bool     mmcc0_will_ack;
	bool     mmcc1_will_ack;
	uint8_t  inject_fail_step;

	bool     rails_on;
	bool     bcm_mm3_on;
	bool     bcm_shared_on;

	uint32_t cbcr_gcc_ahb;
	uint32_t cbcr_gcc_xo;
	uint32_t cbcr_gcc_axic;
	uint32_t cbcr_gcc_axi0;
	uint32_t cbcr_gcc_axi1;
	uint32_t cbcr_cc_xo;
	bool     pll0_on;
	bool     iris_rcg_set;
	uint32_t cbcr_iris_ahb;
	uint32_t cbcr_mvsc_core;
	uint32_t cbcr_mvs0_core;
	uint32_t cbcr_mvs1_core;

	uint32_t gdscr_mvsc;
	uint32_t gdscr_mvs0;
	uint32_t gdscr_mvs1;

	uint32_t mmcc0_ctrl;
	uint32_t mmcc0_status;
	uint32_t mmcc1_ctrl;
	uint32_t mmcc1_status;

	uint32_t wrapper_intr_mask;
	uint32_t cpu_a2h_clr;
	uint32_t wrapper_intr_clr;

	uint32_t reset_axic_cnt;
	uint32_t reset_mvsc_cnt;
	uint32_t reset_axi0_cnt;
	uint32_t reset_axi1_cnt;

	bool     ours_gcc_ahb, ours_gcc_xo, ours_gcc_axic, ours_gcc_axi0, ours_gcc_axi1;
	bool     ours_cc_xo, ours_iris_ahb, ours_mvsc_core, ours_mvs0_core, ours_mvs1_core;
	bool     ours_pll0, ours_rcg;
	bool     ours_gdsc[3];
	bool     ours_wrapper[3];
	bool     gdsc_hw_old[3];
	uint32_t wrapper_old[3];

	bool     mmcc0_acked;
	bool     mmcc1_acked;
	bool     axi1_touched;
	bool     mvs1_touched;
	bool     teardown_order_violation;
	enum vayu_v8796_pwr_err fail_reason;
	uint8_t  failed_step;

	uint8_t  up_trace[VAYU_V8796_TRACE_MAX];
	unsigned up_trace_len;
	uint8_t  down_trace[VAYU_V8796_TRACE_MAX];
	unsigned down_trace_len;
};

static inline void
vayu_v8796_hw_init(struct vayu_v8796_hw *hw, bool mmcc0_ack, bool mmcc1_ack)
{
	const struct vayu_v8796_hw zero = { 0 };
	*hw = zero;
	hw->mmcc0_will_ack = mmcc0_ack;
	hw->mmcc1_will_ack = mmcc1_ack;
	hw->cbcr_gcc_ahb = VAYU_V8796_CBCR_CLK_OFF;
	hw->cbcr_gcc_xo = VAYU_V8796_CBCR_CLK_OFF;
	hw->cbcr_gcc_axic = 0x80004220u;
	hw->cbcr_gcc_axi0 = 0x80004220u;        /* -> 0x00004221 once GDSC_MVS0 PWR_ON + enable */
	hw->cbcr_gcc_axi1 = 0x80004220u;
	hw->cbcr_cc_xo = VAYU_V8796_CBCR_CLK_OFF;
	hw->cbcr_iris_ahb = 0u;                 /* SM8150 voted branch reads 0 (CLK_OFF=0) */
	hw->cbcr_mvsc_core = VAYU_V8796_CBCR_CLK_OFF;
	hw->cbcr_mvs0_core = 0u;
	hw->cbcr_mvs1_core = 0u;
	hw->gdscr_mvsc = VAYU_V8796_GDSCR_SW_COLLAPSE;
	hw->gdscr_mvs0 = VAYU_V8796_GDSCR_SW_COLLAPSE | VAYU_V8796_GDSCR_HW_CONTROL;
	hw->gdscr_mvs1 = VAYU_V8796_GDSCR_SW_COLLAPSE | VAYU_V8796_GDSCR_HW_CONTROL;
	hw->wrapper_intr_mask = VAYU_V8796_INTR_ALL;
}

static inline bool
vayu_v8796_sim_mmcc(struct vayu_v8796_hw *hw, unsigned idx, uint32_t mode, uint32_t gdsc_mask)
{
	int mmcc = vayu_v8796_mmcc_control(mode);
	uint32_t req = mmcc < 0 ? 0u : (uint32_t)mmcc;
	uint32_t *ctrl = (idx == 1u) ? &hw->mmcc0_ctrl : &hw->mmcc1_ctrl;
	uint32_t *stat = (idx == 1u) ? &hw->mmcc0_status : &hw->mmcc1_status;
	uint32_t *gdscr = (idx == 1u) ? &hw->gdscr_mvs0 : &hw->gdscr_mvs1;
	bool will_ack = (idx == 1u) ? hw->mmcc0_will_ack : hw->mmcc1_will_ack;
	bool *acked_out = (idx == 1u) ? &hw->mmcc0_acked : &hw->mmcc1_acked;
	uint32_t bit = (idx == 1u) ? VAYU_V8796_GDSC_MASK_MVS0 : VAYU_V8796_GDSC_MASK_MVS1;

	if ((gdsc_mask & bit) == 0u) {
		return true;
	}
	hw->wrapper_old[idx] = *ctrl;
	hw->ours_wrapper[idx] = true;
	*ctrl = req;

	bool ready = (idx == 1u)
	    ? (((hw->gdscr_mvs0 & VAYU_V8796_GDSCR_PWR_ON) != 0u) && hw->ours_mvs0_core &&
	       ((hw->cbcr_gcc_axi0 & VAYU_V8796_CBCR_CLK_OFF) == 0u))
	    : (((hw->gdscr_mvs1 & VAYU_V8796_GDSCR_PWR_ON) != 0u) && hw->ours_mvs1_core &&
	       ((hw->cbcr_gcc_axi1 & VAYU_V8796_CBCR_CLK_OFF) == 0u));

	bool acked = will_ack && ready && (req == 1u);
	*stat = acked ? VAYU_V8796_MMCC_STATUS_ACK : 0u;
	*acked_out = acked;

	if (!acked) {
		if (mmcc < 0) {
			hw->fail_reason = VAYU_V8796_PWR_ERR_MMCC_FATAL_NO_ACK;
			return false;
		}
		return true;
	}
	if (mmcc >= 0 && hw->ours_gdsc[idx]) {
		*gdscr |= VAYU_V8796_GDSCR_HW_CONTROL;
	}
	return true;
}

static inline bool
vayu_v8796_sim_gdsc_up(struct vayu_v8796_hw *hw, unsigned idx, uint32_t mode, uint32_t gdsc_mask)
{
	uint32_t bit = 1u << idx;
	uint32_t *gdscr = (idx == 0u) ? &hw->gdscr_mvsc : ((idx == 1u) ? &hw->gdscr_mvs0 : &hw->gdscr_mvs1);
	bool hw_trig = (idx != 0u);
	int mmcc = vayu_v8796_mmcc_control(mode);

	if ((gdsc_mask & bit) == 0u) {
		return true;
	}
	if (idx == 2u) {
		hw->mvs1_touched = true;
	}
	if ((*gdscr & VAYU_V8796_GDSCR_PWR_ON) == 0u) {
		hw->ours_gdsc[idx] = true;
		if (hw_trig) {
			hw->gdsc_hw_old[idx] = (*gdscr & VAYU_V8796_GDSCR_HW_CONTROL) != 0u;
			*gdscr &= ~VAYU_V8796_GDSCR_HW_CONTROL;
		}
		*gdscr &= ~(VAYU_V8796_GDSCR_SW_COLLAPSE | VAYU_V8796_GDSCR_SW_OVERRIDE);
		if ((*gdscr & VAYU_V8796_GDSCR_HW_CONTROL) != 0u) {
			hw->fail_reason = VAYU_V8796_PWR_ERR_GDSC_NO_PWR_ON;
			return false;
		}
		*gdscr |= VAYU_V8796_GDSCR_PWR_ON;
		if (hw_trig && mmcc < 0) {
			*gdscr |= VAYU_V8796_GDSCR_HW_CONTROL;
		}
	}
	if (idx != 0u && !vayu_v8796_mmcc_deferred(mode)) {
		return vayu_v8796_sim_mmcc(hw, idx, mode, gdsc_mask);
	}
	return true;
}

static inline bool
vayu_v8796_sim_gcc_axic_up(struct vayu_v8796_hw *hw)
{
	hw->ours_gcc_axic = true;
	hw->cbcr_gcc_axic |= VAYU_V8796_CBCR_ENABLE;
	if ((hw->gdscr_mvsc & VAYU_V8796_GDSCR_PWR_ON) == 0u) {
		hw->fail_reason = VAYU_V8796_PWR_ERR_GCC_AXIC_CLK_OFF;
		return false;
	}
	hw->cbcr_gcc_axic &= ~VAYU_V8796_CBCR_CLK_OFF;
	return true;
}

static inline bool
vayu_v8796_sim_gcc_axi0_up(struct vayu_v8796_hw *hw, uint32_t gdsc_mask)
{
	if (!vayu_v8796_need_mvs0(gdsc_mask)) {
		return true;
	}
	hw->ours_gcc_axi0 = true;
	hw->cbcr_gcc_axi0 |= VAYU_V8796_CBCR_ENABLE;
	if ((hw->gdscr_mvs0 & VAYU_V8796_GDSCR_PWR_ON) == 0u) {
		hw->fail_reason = VAYU_V8796_PWR_ERR_GCC_AXI0_CLK_OFF;
		return false;
	}
	hw->cbcr_gcc_axi0 &= ~VAYU_V8796_CBCR_CLK_OFF; /* 0x80004221 -> 0x00004221 */
	return true;
}

static inline bool
vayu_v8796_sim_gcc_axi1_up(struct vayu_v8796_hw *hw, uint32_t gdsc_mask)
{
	if (!vayu_v8796_need_mvs1(gdsc_mask)) {
		return true;
	}
	hw->axi1_touched = true;
	hw->ours_gcc_axi1 = true;
	hw->cbcr_gcc_axi1 |= VAYU_V8796_CBCR_ENABLE;
	if ((hw->gdscr_mvs1 & VAYU_V8796_GDSCR_PWR_ON) == 0u) {
		hw->fail_reason = VAYU_V8796_PWR_ERR_GCC_AXI1_CLK_OFF;
		return false;
	}
	hw->cbcr_gcc_axi1 &= ~VAYU_V8796_CBCR_CLK_OFF;
	return true;
}

static inline bool
vayu_v8796_exec_step(struct vayu_v8796_hw *hw, uint8_t step,
    uint32_t mode, uint32_t gdsc_mask, uint32_t voted)
{
	if (hw->up_trace_len < VAYU_V8796_TRACE_MAX) {
		hw->up_trace[hw->up_trace_len++] = step;
	}
	if (hw->inject_fail_step != 0u && hw->inject_fail_step == step) {
		hw->fail_reason = VAYU_V8796_PWR_ERR_GDSC_NO_PWR_ON;
		hw->failed_step = step;
		return false;
	}
	switch (step) {
	case VAYU_V8796_STEP_RAILS:
		hw->rails_on = true;
		return true;
	case VAYU_V8796_STEP_BCM:
		hw->bcm_mm3_on = true;
		hw->bcm_shared_on = true;
		return true;
	case VAYU_V8796_STEP_GCC_AHB:
		hw->ours_gcc_ahb = true;
		hw->cbcr_gcc_ahb = VAYU_V8796_CBCR_ENABLE;
		return true;
	case VAYU_V8796_STEP_GCC_XO:
		hw->ours_gcc_xo = true;
		hw->cbcr_gcc_xo = VAYU_V8796_CBCR_ENABLE;
		return true;
	case VAYU_V8796_STEP_GCC_AXIC:
		if (!vayu_v8796_sim_gcc_axic_up(hw)) {
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_GCC_AXI0:
		if (!vayu_v8796_sim_gcc_axi0_up(hw, gdsc_mask)) {
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_GCC_AXI1:
		if (!vayu_v8796_sim_gcc_axi1_up(hw, gdsc_mask)) {
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_GCC_REST:
		hw->ours_gcc_xo = true;
		hw->cbcr_gcc_xo = VAYU_V8796_CBCR_ENABLE;
		if (!vayu_v8796_sim_gcc_axic_up(hw) ||
		    !vayu_v8796_sim_gcc_axi0_up(hw, gdsc_mask) ||
		    !vayu_v8796_sim_gcc_axi1_up(hw, gdsc_mask)) {
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_CC_XO:
		hw->ours_cc_xo = true;
		hw->cbcr_cc_xo = VAYU_V8796_CBCR_ENABLE;
		return true;
	case VAYU_V8796_STEP_PLL0:
		hw->ours_pll0 = true;
		hw->pll0_on = true;
		return true;
	case VAYU_V8796_STEP_IRIS_RCG:
		hw->ours_rcg = true;
		hw->iris_rcg_set = true;
		return true;
	case VAYU_V8796_STEP_IRIS_AHB:
		hw->ours_iris_ahb = true;
		if (voted == 0u) {
			hw->fail_reason = VAYU_V8796_PWR_ERR_VOTED_CLK;
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_MVSC_CORE:
		hw->ours_mvsc_core = true;
		hw->cbcr_mvsc_core = VAYU_V8796_CBCR_ENABLE;
		return true;
	case VAYU_V8796_STEP_MVS0_CORE:
		if (!vayu_v8796_need_mvs0(gdsc_mask)) {
			return true;
		}
		hw->ours_mvs0_core = true;
		if (voted == 0u) {
			hw->fail_reason = VAYU_V8796_PWR_ERR_VOTED_CLK;
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_MVS1_CORE:
		if (!vayu_v8796_need_mvs1(gdsc_mask)) {
			return true;
		}
		hw->mvs1_touched = true;
		hw->ours_mvs1_core = true;
		if (voted == 0u) {
			hw->fail_reason = VAYU_V8796_PWR_ERR_VOTED_CLK;
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_GDSC_MVSC:
		if (!vayu_v8796_sim_gdsc_up(hw, 0u, mode, gdsc_mask)) {
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_GDSC_MVS0:
		if (!vayu_v8796_sim_gdsc_up(hw, 1u, mode, gdsc_mask)) {
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_GDSC_MVS1:
		if (!vayu_v8796_sim_gdsc_up(hw, 2u, mode, gdsc_mask)) {
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_MMCC_HANDSHAKE:
		if (!vayu_v8796_sim_mmcc(hw, 1u, mode, gdsc_mask) ||
		    !vayu_v8796_sim_mmcc(hw, 2u, mode, gdsc_mask)) {
			hw->failed_step = step;
			return false;
		}
		return true;
	case VAYU_V8796_STEP_RESETS:
		hw->reset_axic_cnt++;
		hw->reset_mvsc_cnt++;
		if (vayu_v8796_need_mvs0(gdsc_mask)) {
			hw->reset_axi0_cnt++;
		}
		if (vayu_v8796_need_mvs1(gdsc_mask)) {
			hw->reset_axi1_cnt++;
			hw->axi1_touched = true;
		}
		hw->wrapper_intr_mask = 0u;
		hw->cpu_a2h_clr = 1u;
		hw->wrapper_intr_clr = VAYU_V8796_INTR_ALL;
		return true;
	default:
		hw->fail_reason = VAYU_V8796_PWR_ERR_BAD_PLAN;
		hw->failed_step = step;
		return false;
	}
}

static inline bool
vayu_v8796_power_up(struct vayu_v8796_hw *hw, uint32_t mode,
    uint32_t gdsc_mask, uint32_t voted)
{
	uint8_t plan[VAYU_V8796_STEP_COUNT];
	unsigned n = vayu_v8796_power_plan(mode, plan, (unsigned)sizeof(plan));

	if (n == 0u) {
		hw->fail_reason = VAYU_V8796_PWR_ERR_BAD_PLAN;
		return false;
	}
	for (unsigned i = 0u; i < n; i++) {
		if (!vayu_v8796_exec_step(hw, plan[i], mode, gdsc_mask, voted)) {
			return false;
		}
	}
	return true;
}

static inline void
vayu_v8796_sim_mmcc_down(struct vayu_v8796_hw *hw, unsigned idx)
{
	if (!hw->ours_wrapper[idx]) {
		return;
	}
	if (!hw->ours_gcc_ahb || !hw->ours_iris_ahb ||
	    (hw->gdscr_mvsc & VAYU_V8796_GDSCR_PWR_ON) == 0u) {
		hw->teardown_order_violation = true;
	}
	if (idx == 1u) {
		hw->mmcc0_ctrl = hw->wrapper_old[idx];
		hw->mmcc0_status = 0u;
	} else {
		hw->mmcc1_ctrl = hw->wrapper_old[idx];
		hw->mmcc1_status = 0u;
	}
	hw->ours_wrapper[idx] = false;
}

static inline void
vayu_v8796_sim_gdsc_down(struct vayu_v8796_hw *hw, unsigned idx)
{
	uint32_t *gdscr = (idx == 0u) ? &hw->gdscr_mvsc : ((idx == 1u) ? &hw->gdscr_mvs0 : &hw->gdscr_mvs1);

	if (idx != 0u) {
		vayu_v8796_sim_mmcc_down(hw, idx);
	}
	if (!hw->ours_gdsc[idx]) {
		return;
	}
	if (idx == 2u && (hw->ours_gcc_axi1 || hw->ours_mvs1_core)) {
		hw->teardown_order_violation = true;
	}
	if (idx == 1u && (hw->ours_gcc_axi0 || hw->ours_mvs0_core)) {
		hw->teardown_order_violation = true;
	}
	if (idx == 0u && (hw->ours_gcc_axic || hw->ours_mvsc_core)) {
		hw->teardown_order_violation = true;
	}
	if (idx != 0u) {
		*gdscr &= ~VAYU_V8796_GDSCR_HW_CONTROL;
	}
	*gdscr |= VAYU_V8796_GDSCR_SW_COLLAPSE;
	*gdscr &= ~VAYU_V8796_GDSCR_PWR_ON;
	if (idx != 0u && hw->gdsc_hw_old[idx]) {
		*gdscr |= VAYU_V8796_GDSCR_HW_CONTROL;
	}
	hw->ours_gdsc[idx] = false;
}

static inline void
vayu_v8796_power_down(struct vayu_v8796_hw *hw, uint32_t mode)
{
	uint8_t plan[VAYU_V8796_STEP_COUNT];
	unsigned n = vayu_v8796_teardown_plan(mode, plan, (unsigned)sizeof(plan));

	for (unsigned i = 0u; i < n; i++) {
		uint8_t step = plan[i];

		if (hw->down_trace_len < VAYU_V8796_TRACE_MAX) {
			hw->down_trace[hw->down_trace_len++] = step;
		}
		switch (step) {
		case VAYU_V8796_STEP_MMCC_HANDSHAKE:
			vayu_v8796_sim_mmcc_down(hw, 2u);
			vayu_v8796_sim_mmcc_down(hw, 1u);
			break;
		case VAYU_V8796_STEP_GCC_AXI1:
			if (hw->ours_gcc_axi1) {
				hw->cbcr_gcc_axi1 = (hw->cbcr_gcc_axi1 & ~VAYU_V8796_CBCR_ENABLE) | VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_gcc_axi1 = false;
			}
			break;
		case VAYU_V8796_STEP_MVS1_CORE:
			hw->ours_mvs1_core = false;
			break;
		case VAYU_V8796_STEP_GDSC_MVS1:
			vayu_v8796_sim_gdsc_down(hw, 2u);
			break;
		case VAYU_V8796_STEP_GCC_AXI0:
			if (hw->ours_gcc_axi0) {
				hw->cbcr_gcc_axi0 = (hw->cbcr_gcc_axi0 & ~VAYU_V8796_CBCR_ENABLE) | VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_gcc_axi0 = false;
			}
			break;
		case VAYU_V8796_STEP_MVS0_CORE:
			hw->ours_mvs0_core = false;
			break;
		case VAYU_V8796_STEP_GDSC_MVS0:
			vayu_v8796_sim_gdsc_down(hw, 1u);
			break;
		case VAYU_V8796_STEP_GCC_AXIC:
			if (hw->ours_gcc_axic) {
				hw->cbcr_gcc_axic = (hw->cbcr_gcc_axic & ~VAYU_V8796_CBCR_ENABLE) | VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_gcc_axic = false;
			}
			break;
		case VAYU_V8796_STEP_MVSC_CORE:
			if (hw->ours_mvsc_core) {
				hw->cbcr_mvsc_core = VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_mvsc_core = false;
			}
			break;
		case VAYU_V8796_STEP_GDSC_MVSC:
			vayu_v8796_sim_gdsc_down(hw, 0u);
			break;
		case VAYU_V8796_STEP_IRIS_AHB:
			hw->ours_iris_ahb = false;
			break;
		case VAYU_V8796_STEP_IRIS_RCG:
			if (hw->ours_rcg) {
				hw->iris_rcg_set = false;
				hw->ours_rcg = false;
			}
			break;
		case VAYU_V8796_STEP_PLL0:
			if (hw->ours_pll0) {
				hw->pll0_on = false;
				hw->ours_pll0 = false;
			}
			break;
		case VAYU_V8796_STEP_GCC_XO:
			if (hw->ours_gcc_xo) {
				hw->cbcr_gcc_xo = VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_gcc_xo = false;
			}
			break;
		case VAYU_V8796_STEP_CC_XO:
			if (hw->ours_cc_xo) {
				hw->cbcr_cc_xo = VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_cc_xo = false;
			}
			break;
		case VAYU_V8796_STEP_GCC_REST:
			if (hw->ours_gcc_axi1) {
				hw->cbcr_gcc_axi1 = (hw->cbcr_gcc_axi1 & ~VAYU_V8796_CBCR_ENABLE) | VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_gcc_axi1 = false;
			}
			if (hw->ours_gcc_axi0) {
				hw->cbcr_gcc_axi0 = (hw->cbcr_gcc_axi0 & ~VAYU_V8796_CBCR_ENABLE) | VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_gcc_axi0 = false;
			}
			if (hw->ours_gcc_axic) {
				hw->cbcr_gcc_axic = (hw->cbcr_gcc_axic & ~VAYU_V8796_CBCR_ENABLE) | VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_gcc_axic = false;
			}
			if (hw->ours_gcc_xo) {
				hw->cbcr_gcc_xo = VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_gcc_xo = false;
			}
			break;
		case VAYU_V8796_STEP_GCC_AHB:
			if (hw->ours_gcc_ahb) {
				hw->cbcr_gcc_ahb = VAYU_V8796_CBCR_CLK_OFF;
				hw->ours_gcc_ahb = false;
			}
			break;
		case VAYU_V8796_STEP_BCM:
			hw->bcm_mm3_on = false;
			break;
		default:
			break;
		}
	}
	if (hw->teardown_order_violation && hw->fail_reason == VAYU_V8796_PWR_OK) {
		hw->fail_reason = VAYU_V8796_PWR_ERR_TEARDOWN_ORDER;
	}
}

/* ============================================================================
 * 7. F43-02 Apps-SMMU Selection, Overlap, HYP Denylist, SCM & VIDC_CTRL_INIT
 * ============================================================================ */

enum vayu_v8796_smmu_err {
	VAYU_V8796_SMMU_OK = 0,
	VAYU_V8796_SMMU_ERR_NULL_ARG,
	VAYU_V8796_SMMU_ERR_BAD_SID,
	VAYU_V8796_SMMU_ERR_HYP_DENY,
	VAYU_V8796_SMMU_ERR_EXIDS,
	VAYU_V8796_SMMU_ERR_BAD_GEOMETRY,
	VAYU_V8796_SMMU_ERR_OVERLAP,
	VAYU_V8796_SMMU_ERR_NO_SMR,
	VAYU_V8796_SMMU_ERR_NO_CB
};

struct vayu_v8796_smmu_scan_result {
	bool                     ok;
	enum vayu_v8796_smmu_err err;
	uint32_t                 match_idx;
	uint32_t                 old_smr;
	uint32_t                 old_s2cr;
	uint32_t                 cb_idx;
	uint32_t                 old_sctlr;
	uint32_t                 conflict_smr_idx;
	uint32_t                 skipped_active_cbs;
};

static inline uint32_t
vayu_v8796_smmu_build_smr(uint32_t sid, uint32_t sid_mask)
{
	return VAYU_V8796_SMMU_SMR_VALID |
	       ((sid_mask & VAYU_V8796_SMMU_SID_BITS) << 16) |
	       (sid & VAYU_V8796_SMMU_SID_BITS);
}

static inline bool
vayu_v8796_smmu_is_hyp_denylisted(uint32_t smr)
{
	uint32_t key = smr & VAYU_V8796_SMMU_HYP_CHECK_MASK;

	return key == VAYU_V8796_SMMU_HYP_DENY_SID0 ||
	       key == VAYU_V8796_SMMU_HYP_DENY_SID2E0;
}

static inline bool
vayu_v8796_smmu_smr_allowed(uint32_t sid, uint32_t sid_mask, uint32_t sees)
{
	if (sid == 0u ||
	    (sid & ~VAYU_V8796_SMMU_SID_BITS) != 0u ||
	    (sid_mask & ~VAYU_V8796_SMMU_SID_BITS) != 0u) {
		return false;
	}
	if ((sees & VAYU_V8796_SMMU_SMR_VALID) == 0u) {
		return false;
	}
	if (sees != vayu_v8796_smmu_build_smr(sid, sid_mask)) {
		return false;
	}
	return !vayu_v8796_smmu_is_hyp_denylisted(sees);
}

static inline bool
vayu_v8796_smmu_streams_overlap(uint32_t sid_a, uint32_t mask_a,
    uint32_t sid_b, uint32_t mask_b)
{
	return (((sid_a ^ sid_b) & ~(mask_a | mask_b) & VAYU_V8796_SMMU_SID_BITS) == 0u);
}

static inline bool
vayu_v8796_smmu_smr_overlaps(uint32_t smr, uint32_t sid, uint32_t sid_mask)
{
	if ((smr & VAYU_V8796_SMMU_SMR_VALID) == 0u) {
		return false;
	}
	return vayu_v8796_smmu_streams_overlap(
	    smr & VAYU_V8796_SMMU_SID_BITS,
	    (smr >> 16) & VAYU_V8796_SMMU_SID_BITS,
	    sid, sid_mask);
}

static inline bool
vayu_v8796_smmu_select_match_and_cb(
    uint32_t scr0,
    uint32_t matches,
    uint32_t contexts,
    const uint32_t *smr_regs,
    const uint32_t *s2cr_regs,
    const uint32_t *cb_sctlr_regs,
    uint32_t sid,
    uint32_t sid_mask,
    struct vayu_v8796_smmu_scan_result *out)
{
	bool used[VAYU_V8796_SMMU_MAX_CONTEXTS];
	uint32_t sees;
	uint32_t eff_matches, eff_contexts;
	uint32_t match_idx = VAYU_V8796_SMMU_INVALID_IDX;
	uint32_t old_smr = 0u, old_s2cr = 0u, skipped = 0u;

	if (out == NULL) {
		return false;
	}
	out->ok = false;
	out->err = VAYU_V8796_SMMU_ERR_NULL_ARG;
	out->match_idx = VAYU_V8796_SMMU_INVALID_IDX;
	out->old_smr = 0u;
	out->old_s2cr = 0u;
	out->cb_idx = VAYU_V8796_SMMU_INVALID_IDX;
	out->old_sctlr = 0u;
	out->conflict_smr_idx = VAYU_V8796_SMMU_INVALID_IDX;
	out->skipped_active_cbs = 0u;

	if (smr_regs == NULL || s2cr_regs == NULL || cb_sctlr_regs == NULL) {
		return false;
	}
	if ((scr0 & VAYU_V8796_SMMU_SCR0_EXIDS) != 0u) {
		out->err = VAYU_V8796_SMMU_ERR_EXIDS;
		return false;
	}
	if (sid == 0u ||
	    (sid & ~VAYU_V8796_SMMU_SID_BITS) != 0u ||
	    (sid_mask & ~VAYU_V8796_SMMU_SID_BITS) != 0u) {
		out->err = VAYU_V8796_SMMU_ERR_BAD_SID;
		return false;
	}
	sees = vayu_v8796_smmu_build_smr(sid, sid_mask);
	if (vayu_v8796_smmu_is_hyp_denylisted(sees)) {
		out->err = VAYU_V8796_SMMU_ERR_HYP_DENY;
		return false;
	}
	if (matches == 0u || contexts == 0u) {
		out->err = VAYU_V8796_SMMU_ERR_BAD_GEOMETRY;
		return false;
	}

	eff_matches = matches > VAYU_V8796_SMMU_MAX_MATCHES ? VAYU_V8796_SMMU_MAX_MATCHES : matches;
	eff_contexts = contexts > VAYU_V8796_SMMU_MAX_CONTEXTS ? VAYU_V8796_SMMU_MAX_CONTEXTS : contexts;

	for (uint32_t i = 0u; i < VAYU_V8796_SMMU_MAX_CONTEXTS; i++) {
		used[i] = false;
	}
	for (uint32_t n = 0u; n < eff_matches; n++) {
		uint32_t smr = smr_regs[n];
		uint32_t s2cr = s2cr_regs[n];

		if ((smr & VAYU_V8796_SMMU_SMR_VALID) != 0u) {
			used[s2cr & VAYU_V8796_SMMU_S2CR_CB_MASK] = true;
			if (vayu_v8796_smmu_smr_overlaps(smr, sid, sid_mask)) {
				out->err = VAYU_V8796_SMMU_ERR_OVERLAP;
				out->conflict_smr_idx = n;
				return false;
			}
		} else if (match_idx == VAYU_V8796_SMMU_INVALID_IDX) {
			match_idx = n;
			old_smr = smr;
			old_s2cr = s2cr;
		}
	}
	if (match_idx == VAYU_V8796_SMMU_INVALID_IDX) {
		out->err = VAYU_V8796_SMMU_ERR_NO_SMR;
		return false;
	}
	for (uint32_t cb = 0u; cb < eff_contexts; cb++) {
		uint32_t sctlr;

		if (used[cb]) {
			continue;
		}
		sctlr = cb_sctlr_regs[cb];
		if ((sctlr & VAYU_V8796_SMMU_CB_SCTLR_M) != 0u) {
			skipped++;
			continue;
		}
		out->ok = true;
		out->err = VAYU_V8796_SMMU_OK;
		out->match_idx = match_idx;
		out->old_smr = old_smr;
		out->old_s2cr = old_s2cr;
		out->cb_idx = cb;
		out->old_sctlr = sctlr;
		out->skipped_active_cbs = skipped;
		return true;
	}
	out->err = VAYU_V8796_SMMU_ERR_NO_CB;
	out->skipped_active_cbs = skipped;
	return false;
}

static inline bool
vayu_v8796_smmu_table_pa_ok(uint64_t pa)
{
	return pa != 0ULL && (pa & VAYU_V8796_SMMU_PTE_ADDR_MASK) == pa;
}

static inline uint64_t
vayu_v8796_scm_arginfo4(uint32_t t0, uint32_t t1, uint32_t t2, uint32_t t3)
{
	return 4ULL |
	       ((uint64_t)(t0 & 3u) << 4) |
	       ((uint64_t)(t1 & 3u) << 6) |
	       ((uint64_t)(t2 & 3u) << 8) |
	       ((uint64_t)(t3 & 3u) << 10);
}

enum vayu_v8796_ctrl_init_status {
	VAYU_V8796_CTRL_INIT_OK = 0,
	VAYU_V8796_CTRL_INIT_TIMEOUT,
	VAYU_V8796_CTRL_INIT_BAD_UC_REGION,
	VAYU_V8796_CTRL_INIT_FW_ERROR,
};

static inline enum vayu_v8796_ctrl_init_status
vayu_v8796_ctrl_init_decode(uint32_t arg0)
{
	if (arg0 == 0u || arg0 == 0xffffffffu) {
		return VAYU_V8796_CTRL_INIT_TIMEOUT;
	}
	if ((arg0 & VAYU_V8796_ARG0_ERR_MASK) == VAYU_V8796_ARG0_ERR_UC_REGION) {
		return VAYU_V8796_CTRL_INIT_BAD_UC_REGION;
	}
	if ((arg0 & VAYU_V8796_ARG0_ERR_MASK) != 0u) {
		return VAYU_V8796_CTRL_INIT_FW_ERROR;
	}
	return VAYU_V8796_CTRL_INIT_OK;
}

static inline bool
vayu_v8796_ctrl_init_should_show_sfr(uint32_t arg0)
{
	return vayu_v8796_ctrl_init_decode(arg0) != VAYU_V8796_CTRL_INIT_OK;
}

/* ============================================================================
 * 8. R44-01 Exact HFI Layout & SMMU L3 Mapping Math + R44-08 Cache Sync Helpers
 * ============================================================================ */

struct vayu_v8796_hfi_boot_regs {
	uint32_t uc_region_addr;
	uint32_t uc_region_size;
	uint32_t sciacmdarg2;
	uint32_t sciacmdarg1;
	uint32_t sfr_addr;
	uint32_t sciacmdarg0_preclear;
	uint32_t wrapper_intr_mask;
	uint32_t vidc_ctrl_init;
};

static inline void
vayu_v8796_build_hfi_boot_regs(uint32_t intr_mask, struct vayu_v8796_hfi_boot_regs *out)
{
	out->uc_region_addr = VAYU_V8796_TABLE_IOVA;
	out->uc_region_size = VAYU_V8796_SHARED_BYTES;
	out->sciacmdarg2 = VAYU_V8796_TABLE_IOVA;
	out->sciacmdarg1 = 1u;
	out->sfr_addr = VAYU_V8796_SFR_IOVA;
	out->sciacmdarg0_preclear = 0u;
	out->wrapper_intr_mask = intr_mask;
	out->vidc_ctrl_init = 1u;
}

static inline bool
vayu_v8796_hfi_layout_valid(void)
{
	uint32_t queues_end = VAYU_V8796_QUEUES_OFF +
	                      VAYU_V8796_QUEUE_COUNT * VAYU_V8796_QUEUE_BYTES;

	/* 1 MiB alignment of UC_REGION_ADDR == table IOVA */
	if ((VAYU_V8796_TABLE_IOVA & 0xfffffu) != 0u) {
		return false;
	}
	if (VAYU_V8796_TABLE_OFF != 0u || VAYU_V8796_QUEUES_OFF != 0xc0u) {
		return false;
	}
	/* 64-byte cache-line alignment of table, queues, SFR */
	if ((VAYU_V8796_TABLE_OFF % VAYU_V8796_DMA_LINE) != 0u ||
	    (VAYU_V8796_TABLE_BYTES % VAYU_V8796_DMA_LINE) != 0u ||
	    (VAYU_V8796_QUEUES_OFF % VAYU_V8796_DMA_LINE) != 0u ||
	    (VAYU_V8796_SFR_OFF % VAYU_V8796_DMA_LINE) != 0u) {
		return false;
	}
	/* Non-overlapping ordering: table -> queues -> SFR -> QDSS <= 3 MiB */
	if (VAYU_V8796_SFR_OFF < queues_end || (VAYU_V8796_SFR_OFF & 0xfffu) != 0u) {
		return false;
	}
	if (VAYU_V8796_SFR_IOVA == VAYU_V8796_TABLE_IOVA) {
		return false;
	}
	if (VAYU_V8796_QDSS_OFF + VAYU_V8796_QDSS_BYTES > VAYU_V8796_SHARED_BYTES) {
		return false;
	}
	if (VAYU_V8796_SHARED_BYTES != 0x300000u ||
	    VAYU_V8796_SFR_OFF != 0x259000u ||
	    VAYU_V8796_SFR_IOVA != 0x25a59000u ||
	    VAYU_V8796_POOL_IOVA != 0x25b00000ULL) {
		return false;
	}
	return true;
}

struct vayu_v8796_smmu_l3_geom {
	bool     valid;
	uint32_t l1_idx;
	uint32_t l2_start;
	uint32_t l2_count;      /* thirds */
	uint32_t total_pages;
	uint32_t shared_pages;
	uint32_t pool_pages;
	uint64_t table_bytes_raw;
};

static inline bool
vayu_v8796_smmu_l3_plan(uint64_t shared_bytes, uint64_t pool_bytes,
    struct vayu_v8796_smmu_l3_geom *out)
{
	uint64_t total;
	uint32_t l1_idx, l2_start, thirds, pages, shared_pages, pool_pages;

	if (out == NULL) {
		return false;
	}
	out->valid = false;
	if (shared_bytes == 0ULL || (shared_bytes & 0xfffULL) != 0ULL ||
	    (pool_bytes & 0xfffULL) != 0ULL) {
		return false;
	}
	if ((VAYU_V8796_IOVA & 0x1fffffULL) != 0ULL) {
		return false;
	}
	total = shared_bytes + pool_bytes;
	if (total < shared_bytes || total > (1ULL << 30)) {
		return false;
	}
	l1_idx = (uint32_t)((VAYU_V8796_IOVA >> 30) & 0x1ffULL);
	l2_start = (uint32_t)((VAYU_V8796_IOVA >> 21) & 0x1ffULL);
	thirds = (uint32_t)((total + 0x1fffffULL) >> 21);
	if (l2_start + thirds > 512u) {
		return false;
	}
	pages = (uint32_t)(total >> 12);
	shared_pages = (uint32_t)(shared_bytes >> 12);
	pool_pages = (uint32_t)(pool_bytes >> 12);

	out->valid = true;
	out->l1_idx = l1_idx;
	out->l2_start = l2_start;
	out->l2_count = thirds;
	out->total_pages = pages;
	out->shared_pages = shared_pages;
	out->pool_pages = pool_pages;
	out->table_bytes_raw = (uint64_t)(2u + thirds) * 4096ULL;
	return true;
}

/* Translate any 4 KiB-aligned IOVA in [VENUS_IOVA, VENUS_IOVA + shared + pool) via the exact L3 walk. */
static inline bool
vayu_v8796_smmu_l3_translate(uint64_t iova, uint64_t shared_pa, uint64_t shared_bytes,
    uint64_t pool_pa, uint64_t pool_bytes,
    uint32_t *out_l2_idx, uint32_t *out_l3_idx, uint64_t *out_pa)
{
	struct vayu_v8796_smmu_l3_geom g;
	uint64_t rel;
	uint32_t index, t, p;
	uint64_t pa;

	if (!vayu_v8796_smmu_l3_plan(shared_bytes, pool_bytes, &g)) {
		return false;
	}
	if (!vayu_v8796_smmu_table_pa_ok(shared_pa)) {
		return false;
	}
	if (pool_bytes != 0ULL && !vayu_v8796_smmu_table_pa_ok(pool_pa)) {
		return false;
	}
	if ((iova & 0xfffULL) != 0ULL || iova < VAYU_V8796_IOVA) {
		return false;
	}
	rel = iova - VAYU_V8796_IOVA;
	if (rel >= shared_bytes + pool_bytes) {
		return false;
	}
	index = (uint32_t)(rel >> 12);
	t = index / 512u;
	p = index % 512u;
	if (t >= g.l2_count || index >= g.total_pages) {
		return false;
	}
	if (index < g.shared_pages) {
		pa = shared_pa + 4096ULL * (uint64_t)index;
	} else {
		pa = pool_pa + 4096ULL * (uint64_t)(index - g.shared_pages);
	}
	if (out_l2_idx != NULL) {
		*out_l2_idx = g.l2_start + t;
	}
	if (out_l3_idx != NULL) {
		*out_l3_idx = p;
	}
	if (out_pa != NULL) {
		*out_pa = pa;
	}
	return true;
}

/* R44-08 cache-line helpers (64-byte D-cache line isolation). */
static inline bool
vayu_v8796_cache_line_ok(uint64_t ctr_el0)
{
	uint32_t dline = 4u << ((ctr_el0 >> 16) & 0xfu);
	uint32_t cwg_field = (uint32_t)((ctr_el0 >> 24) & 0xfu);
	uint32_t cwg = cwg_field != 0u ? (4u << cwg_field) : 0u;

	if (dline != VAYU_V8796_DMA_LINE) {
		return false;
	}
	if (cwg != 0u && cwg > VAYU_V8796_DMA_LINE) {
		return false;
	}
	return (VAYU_V8796_TABLE_OFF % VAYU_V8796_DMA_LINE) == 0u &&
	       (VAYU_V8796_TABLE_BYTES % VAYU_V8796_DMA_LINE) == 0u &&
	       (VAYU_V8796_QUEUES_OFF % VAYU_V8796_DMA_LINE) == 0u &&
	       (VAYU_V8796_SFR_OFF % VAYU_V8796_DMA_LINE) == 0u;
}

static inline uint32_t
vayu_v8796_line_start(uint32_t offset)
{
	return offset & ~(VAYU_V8796_DMA_LINE - 1u);
}

static inline bool
vayu_v8796_sync_span(uint32_t offset, uint64_t bytes, uint64_t total_bytes,
    uint32_t *out_start, uint64_t *out_bytes)
{
	uint64_t start, end;

	if (bytes == 0ULL || total_bytes == 0ULL) {
		return false;
	}
	if ((uint64_t)offset > total_bytes || bytes > total_bytes - (uint64_t)offset) {
		return false;
	}
	start = (uint64_t)vayu_v8796_line_start(offset);
	end = ((uint64_t)offset + bytes + (uint64_t)(VAYU_V8796_DMA_LINE - 1u)) &
	      ~(uint64_t)(VAYU_V8796_DMA_LINE - 1u);
	if (end > total_bytes || end <= start) {
		return false;
	}
	if (out_start != NULL) {
		*out_start = (uint32_t)start;
	}
	if (out_bytes != NULL) {
		*out_bytes = end - start;
	}
	return true;
}

struct vayu_v8796_ring_spans {
	uint32_t count;         /* 1 (no wrap) or 2 (wrapped) */
	uint32_t off[2];
	uint32_t len[2];
};

static inline bool
vayu_v8796_ring_sync_spans(uint32_t ring_base_off, uint32_t qsize_dwords,
    uint32_t idx_dwords, uint32_t dwords, struct vayu_v8796_ring_spans *out)
{
	uint32_t first;

	if (out == NULL || qsize_dwords == 0u || idx_dwords >= qsize_dwords ||
	    dwords == 0u || dwords > qsize_dwords) {
		return false;
	}
	first = qsize_dwords - idx_dwords;
	if (first > dwords) {
		first = dwords;
	}
	out->off[0] = ring_base_off + (idx_dwords << 2);
	out->len[0] = first << 2;
	if (dwords > first) {
		out->count = 2u;
		out->off[1] = ring_base_off;
		out->len[1] = (dwords - first) << 2;
	} else {
		out->count = 1u;
		out->off[1] = 0u;
		out->len[1] = 0u;
	}
	return true;
}

static inline bool
vayu_v8796_pil_region_valid(uint32_t pas_id, uint32_t phys, uint32_t size)
{
	return pas_id == VAYU_V8796_PAS_ID &&
	       phys == VAYU_V8796_PIL_PHYS &&
	       phys != VAYU_V8796_PIL_FORBIDDEN_PHYS &&
	       size == VAYU_V8796_PIL_SIZE;
}

#endif /* _VAYU_VENUS_XNU8796_F44_LOGIC_H_ */

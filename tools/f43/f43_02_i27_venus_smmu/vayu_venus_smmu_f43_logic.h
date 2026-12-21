/*
 * Copyright (c) 2026 HakiOS (vayu port). All rights reserved.
 *
 * Track F43-02: SM8150 Venus Apps-SMMU (qcom,qsmmu-v500) pure C11 logic.
 *
 * Pure C11 header (only <stdbool.h>, <stddef.h>, <stdint.h>) implementing:
 *  1. SMR construction and HYP denylist validation (preventing invalid SID
 *     writes such as 0x80000000 / 0x800002e0 that qsmmu-v500 silently drops).
 *  2. Bidirectional 15-bit masked stream-ID overlap detection matching
 *     vayu_ipa_smmu.c:168 / vayu_wifi_smmu.c:174 generalized to both masks:
 *     ((stream ^ sid) & ~(mask | sid_mask) & 0x7fffu) == 0.
 *  3. Free SMR and disabled-CB scan matching vayu_wifi_smmu.c:204-212
 *     (iterating free CBs and skipping any unreferenced CB with SCTLR.M == 1
 *     instead of aborting on the first enabled CB).
 *  4. Secondary post-smmu_up() validators: page-table PA alignment,
 *     VIDC_CTRL_INIT status decode, and Qualcomm SCM 2-bit arginfo encoding.
 */
#ifndef _VAYU_VENUS_SMMU_F43_LOGIC_H_
#define _VAYU_VENUS_SMMU_F43_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* SM8150 Venus stream-ID families (live.dts:25268 vs vendor sm8150-vidc.dtsi:95-101). */
#define VAYU_VENUS_SMMU_SID_LIVE           0x2300u
#define VAYU_VENUS_SMMU_SID_VENDOR         0x1300u
#define VAYU_VENUS_SMMU_SID_MASK           0x0060u

/* Arm SMMUv2 / qcom,qsmmu-v500 architectural fields (15-bit SMR mode, EXIDS=0). */
#define VAYU_VENUS_SMMU_SMR_VALID          0x80000000u
#define VAYU_VENUS_SMMU_SID_BITS           0x00007fffu
#define VAYU_VENUS_SMMU_SCR0_EXIDS         (1u << 3)
#define VAYU_VENUS_SMMU_CB_SCTLR_M         (1u << 0)
#define VAYU_VENUS_SMMU_S2CR_CB_MASK       0x000000ffu
#define VAYU_VENUS_SMMU_S2CR_TYPE_MASK     0x00030000u
#define VAYU_VENUS_SMMU_S2CR_TYPE_SHIFT    16u
#define VAYU_VENUS_SMMU_S2CR_TYPE_TRANS    0u
#define VAYU_VENUS_SMMU_S2CR_TYPE_BYPASS   1u
#define VAYU_VENUS_SMMU_S2CR_TYPE_FAULT    2u

/*
 * SM8150 qsmmu-v500 hypervisor denylisted SMR patterns (IMEM HYP log:
 * "SMMU Virt SMR: Invalid SID=0x800002e0 / 0x80000000"). Checking under
 * 0x80007fffu rejects SID 0 (and 0x2e0) under any mask when VALID=1.
 */
#define VAYU_VENUS_SMMU_HYP_CHECK_MASK     0x80007fffu
#define VAYU_VENUS_SMMU_HYP_DENY_SID0      0x80000000u
#define VAYU_VENUS_SMMU_HYP_DENY_SID2E0    0x800002e0u

/* SMMU geometry limits (IDR0.NUMSMRG / IDR1.NUMCB are 8-bit fields; SMR space 0x800..0xbfc = 256). */
#define VAYU_VENUS_SMMU_MAX_MATCHES        256u
#define VAYU_VENUS_SMMU_MAX_CONTEXTS       256u
#define VAYU_VENUS_SMMU_INVALID_IDX        (~0u)

/* Stage-1 4 KiB translation table physical address mask (bits [47:12]). */
#define VAYU_VENUS_SMMU_PTE_ADDR_MASK      0x0000fffffffff000ULL

/* Venus CPU_CS_SCIACMDARG0 (0x4c) status fields (HFI 4xx). */
#define VAYU_VENUS_ARG0_ERR_MASK           0x000000feu
#define VAYU_VENUS_ARG0_ERR_UC_REGION      0x00000004u

/* Qualcomm SCM arginfo: 4-bit count + 2-bit type per arg (VAL=0, RO=1, RW=2, BUFVAL=3). */
#define VAYU_VENUS_SCM_TYPE_VAL            0u
#define VAYU_VENUS_SCM_TYPE_RO             1u
#define VAYU_VENUS_SCM_TYPE_RW             2u
#define VAYU_VENUS_SCM_TYPE_BUFVAL         3u
#define VAYU_VENUS_SCM_FOUR_VALUES         4ULL

enum vayu_venus_smmu_err {
	VAYU_VENUS_SMMU_OK = 0,
	VAYU_VENUS_SMMU_ERR_NULL_ARG,
	VAYU_VENUS_SMMU_ERR_BAD_SID,
	VAYU_VENUS_SMMU_ERR_HYP_DENY,
	VAYU_VENUS_SMMU_ERR_EXIDS,
	VAYU_VENUS_SMMU_ERR_BAD_GEOMETRY,
	VAYU_VENUS_SMMU_ERR_OVERLAP,
	VAYU_VENUS_SMMU_ERR_NO_SMR,
	VAYU_VENUS_SMMU_ERR_NO_CB
};

struct vayu_venus_smmu_scan_result {
	bool                     ok;
	enum vayu_venus_smmu_err err;
	uint32_t                 match_idx;
	uint32_t                 old_smr;
	uint32_t                 old_s2cr;
	uint32_t                 cb_idx;
	uint32_t                 old_sctlr;
	uint32_t                 conflict_smr_idx;
	uint32_t                 skipped_active_cbs;
};

/* Construct an Arm SMMUv2 15-bit valid SMR register value from (sid, sid_mask). */
static inline uint32_t
vayu_venus_smmu_build_smr(uint32_t sid, uint32_t sid_mask)
{
	return VAYU_VENUS_SMMU_SMR_VALID |
	       ((sid_mask & VAYU_VENUS_SMMU_SID_BITS) << 16) |
	       (sid & VAYU_VENUS_SMMU_SID_BITS);
}

/* True if `smr' hits a known SM8150 qsmmu-v500 HYP-denylisted valid SID. */
static inline bool
vayu_venus_smmu_is_hyp_denylisted(uint32_t smr)
{
	uint32_t key = smr & VAYU_VENUS_SMMU_HYP_CHECK_MASK;

	return key == VAYU_VENUS_SMMU_HYP_DENY_SID0 ||
	       key == VAYU_VENUS_SMMU_HYP_DENY_SID2E0;
}

/*
 * Validate that (sid, sid_mask) and the constructed SMR `sees' are legal 15-bit
 * non-zero values and not on the SM8150 HYP denylist.
 */
static inline bool
vayu_venus_smmu_smr_allowed(uint32_t sid, uint32_t sid_mask, uint32_t sees)
{
	if (sid == 0u ||
	    (sid & ~VAYU_VENUS_SMMU_SID_BITS) != 0u ||
	    (sid_mask & ~VAYU_VENUS_SMMU_SID_BITS) != 0u) {
		return false;
	}
	if ((sees & VAYU_VENUS_SMMU_SMR_VALID) == 0u) {
		return false;
	}
	if (sees != vayu_venus_smmu_build_smr(sid, sid_mask)) {
		return false;
	}
	if (vayu_venus_smmu_is_hyp_denylisted(sees)) {
		return false;
	}
	return true;
}

/* Construct and validate `sees' atomically; writes *out_smr only on success. */
static inline bool
vayu_venus_smmu_make_valid_smr(uint32_t sid, uint32_t sid_mask, uint32_t *out_smr)
{
	uint32_t sees;

	if (out_smr == NULL) {
		return false;
	}
	sees = vayu_venus_smmu_build_smr(sid, sid_mask);
	if (!vayu_venus_smmu_smr_allowed(sid, sid_mask, sees)) {
		return false;
	}
	*out_smr = sees;
	return true;
}

/*
 * Bidirectional 15-bit masked stream-ID overlap test:
 * True iff there exists at least one 15-bit SID `s' matched by both
 * (sid_a, mask_a) and (sid_b, mask_b).
 */
static inline bool
vayu_venus_smmu_streams_overlap(uint32_t sid_a, uint32_t mask_a,
    uint32_t sid_b, uint32_t mask_b)
{
	return (((sid_a ^ sid_b) & ~(mask_a | mask_b) & VAYU_VENUS_SMMU_SID_BITS) == 0u);
}

/* True iff valid hardware SMR `smr' overlaps target (sid, sid_mask). */
static inline bool
vayu_venus_smmu_smr_overlaps(uint32_t smr, uint32_t sid, uint32_t sid_mask)
{
	uint32_t stream;
	uint32_t mask;

	if ((smr & VAYU_VENUS_SMMU_SMR_VALID) == 0u) {
		return false;
	}
	stream = smr & VAYU_VENUS_SMMU_SID_BITS;
	mask = (smr >> 16) & VAYU_VENUS_SMMU_SID_BITS;
	return vayu_venus_smmu_streams_overlap(stream, mask, sid, sid_mask);
}

/*
 * Pure C11 SMR + Context Bank selection matching patched vayu_venus.c:smmu_find()
 * and vayu_wifi_smmu.c:204-212:
 *  - Rejects EXIDS (16-bit stream IDs) and invalid / HYP-denylisted (sid, sid_mask).
 *  - Scans all active SMRs, marking referenced CBs used and checking bidirectional
 *    overlap against (sid, sid_mask).
 *  - Picks the first invalid SMR slot.
 *  - Iterates unreferenced CBs, skipping any with (SCTLR & 1) != 0 rather than
 *    aborting on the first enabled CB.
 *  - On any failure, leaves match_idx == ~0u and cb_idx == ~0u so teardown will
 *    never touch unowned hardware state.
 */
static inline bool
vayu_venus_smmu_select_match_and_cb(
    uint32_t scr0,
    uint32_t matches,
    uint32_t contexts,
    const uint32_t *smr_regs,
    const uint32_t *s2cr_regs,
    const uint32_t *cb_sctlr_regs,
    uint32_t sid,
    uint32_t sid_mask,
    struct vayu_venus_smmu_scan_result *out)
{
	bool used[VAYU_VENUS_SMMU_MAX_CONTEXTS];
	uint32_t sees;
	uint32_t eff_matches;
	uint32_t eff_contexts;
	uint32_t match_idx = VAYU_VENUS_SMMU_INVALID_IDX;
	uint32_t old_smr = 0u;
	uint32_t old_s2cr = 0u;
	uint32_t skipped = 0u;

	if (out == NULL) {
		return false;
	}
	out->ok = false;
	out->err = VAYU_VENUS_SMMU_ERR_NULL_ARG;
	out->match_idx = VAYU_VENUS_SMMU_INVALID_IDX;
	out->old_smr = 0u;
	out->old_s2cr = 0u;
	out->cb_idx = VAYU_VENUS_SMMU_INVALID_IDX;
	out->old_sctlr = 0u;
	out->conflict_smr_idx = VAYU_VENUS_SMMU_INVALID_IDX;
	out->skipped_active_cbs = 0u;

	if (smr_regs == NULL || s2cr_regs == NULL || cb_sctlr_regs == NULL) {
		return false;
	}
	if ((scr0 & VAYU_VENUS_SMMU_SCR0_EXIDS) != 0u) {
		out->err = VAYU_VENUS_SMMU_ERR_EXIDS;
		return false;
	}
	if (sid == 0u ||
	    (sid & ~VAYU_VENUS_SMMU_SID_BITS) != 0u ||
	    (sid_mask & ~VAYU_VENUS_SMMU_SID_BITS) != 0u) {
		out->err = VAYU_VENUS_SMMU_ERR_BAD_SID;
		return false;
	}
	sees = vayu_venus_smmu_build_smr(sid, sid_mask);
	if (vayu_venus_smmu_is_hyp_denylisted(sees)) {
		out->err = VAYU_VENUS_SMMU_ERR_HYP_DENY;
		return false;
	}
	if (matches == 0u || contexts == 0u) {
		out->err = VAYU_VENUS_SMMU_ERR_BAD_GEOMETRY;
		return false;
	}

	eff_matches = matches > VAYU_VENUS_SMMU_MAX_MATCHES ? VAYU_VENUS_SMMU_MAX_MATCHES : matches;
	eff_contexts = contexts > VAYU_VENUS_SMMU_MAX_CONTEXTS ? VAYU_VENUS_SMMU_MAX_CONTEXTS : contexts;

	for (uint32_t i = 0u; i < VAYU_VENUS_SMMU_MAX_CONTEXTS; i++) {
		used[i] = false;
	}

	for (uint32_t n = 0u; n < eff_matches; n++) {
		uint32_t smr = smr_regs[n];
		uint32_t s2cr = s2cr_regs[n];

		if ((smr & VAYU_VENUS_SMMU_SMR_VALID) != 0u) {
			used[s2cr & VAYU_VENUS_SMMU_S2CR_CB_MASK] = true;
			if (vayu_venus_smmu_smr_overlaps(smr, sid, sid_mask)) {
				out->err = VAYU_VENUS_SMMU_ERR_OVERLAP;
				out->conflict_smr_idx = n;
				return false;
			}
		} else if (match_idx == VAYU_VENUS_SMMU_INVALID_IDX) {
			match_idx = n;
			old_smr = smr;
			old_s2cr = s2cr;
		}
	}

	if (match_idx == VAYU_VENUS_SMMU_INVALID_IDX) {
		out->err = VAYU_VENUS_SMMU_ERR_NO_SMR;
		return false;
	}

	for (uint32_t cb = 0u; cb < eff_contexts; cb++) {
		uint32_t sctlr;

		if (used[cb]) {
			continue;
		}
		sctlr = cb_sctlr_regs[cb];
		if ((sctlr & VAYU_VENUS_SMMU_CB_SCTLR_M) != 0u) {
			skipped++;
			continue;
		}
		out->ok = true;
		out->err = VAYU_VENUS_SMMU_OK;
		out->match_idx = match_idx;
		out->old_smr = old_smr;
		out->old_s2cr = old_s2cr;
		out->cb_idx = cb;
		out->old_sctlr = sctlr;
		out->skipped_active_cbs = skipped;
		return true;
	}

	out->err = VAYU_VENUS_SMMU_ERR_NO_CB;
	out->skipped_active_cbs = skipped;
	return false;
}

/* Validate stage-1 page table root physical address (non-zero, 4 KiB-aligned, <= 48-bit PA). */
static inline bool
vayu_venus_smmu_table_pa_ok(uint64_t pa)
{
	return pa != 0ULL && (pa & VAYU_VENUS_SMMU_PTE_ADDR_MASK) == pa;
}

/* Validate CPU_CS_SCIACMDARG0 after VIDC_CTRL_INIT: non-zero, not 0xffffffff, error bits [7:1] == 0. */
static inline bool
vayu_venus_ctrl_init_status_ok(uint32_t arg0)
{
	return arg0 != 0u && arg0 != 0xffffffffu && (arg0 & VAYU_VENUS_ARG0_ERR_MASK) == 0u;
}

/* Encode Qualcomm SCM 4-argument descriptor word (4-bit count + 2 bits per arg type). */
static inline uint64_t
vayu_venus_scm_arginfo4(uint32_t t0, uint32_t t1, uint32_t t2, uint32_t t3)
{
	return 4ULL |
	       ((uint64_t)(t0 & 3u) << 4) |
	       ((uint64_t)(t1 & 3u) << 6) |
	       ((uint64_t)(t2 & 3u) << 8) |
	       ((uint64_t)(t3 & 3u) << 10);
}

#endif /* _VAYU_VENUS_SMMU_F43_LOGIC_H_ */

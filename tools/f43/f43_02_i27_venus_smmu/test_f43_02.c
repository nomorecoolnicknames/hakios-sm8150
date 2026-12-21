/*
 * Track F43-02 Host Test Suite: SM8150 Venus Apps-SMMU (qcom,qsmmu-v500) Fix
 *
 * Compiles and runs under:
 *   cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_f43_02.c -o test_f43_02
 *
 * Simulates SM8150 qcom,qsmmu-v500 SMR/S2CR/CB hardware registers + hypervisor
 * trap-and-emulate behavior (silently dropping HYP-denylisted 0x80000000 /
 * 0x800002e0 SMR writes and substituting FAULT for BYPASS S2CR writes).
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_venus_smmu_f43_logic.h"

static uint32_t g_pass = 0u;
static uint32_t g_fail = 0u;

#define EXPECT(cond, msg, ...)                                                    \
	do {                                                                      \
		if (cond) {                                                       \
			g_pass++;                                                 \
		} else {                                                          \
			g_fail++;                                                 \
			fprintf(stderr, "FAIL [%s:%d]: " msg "\n",                \
			    __FILE__, __LINE__, ##__VA_ARGS__);                   \
		}                                                                 \
	} while (0)

/* ---- Simulated SM8150 qcom,qsmmu-v500 + Hypervisor Emulation ------------------------------- */

#define SIM_MAX_SMR 256u
#define SIM_MAX_CB  256u

struct qsmmu_v500_sim {
	uint32_t scr0;
	uint32_t num_smr;
	uint32_t num_cb;
	uint32_t smr[SIM_MAX_SMR];
	uint32_t s2cr[SIM_MAX_SMR];
	uint32_t cb_sctlr[SIM_MAX_CB];
	uint32_t cb_cbar[SIM_MAX_CB];
	uint32_t cb_cba2r[SIM_MAX_CB];
	uint64_t cb_ttbr0[SIM_MAX_CB];
	uint32_t cb_tcr[SIM_MAX_CB];
	uint32_t cb_mair0[SIM_MAX_CB];
	uint32_t hyp_dropped_smr_writes;
	uint32_t total_smr_writes;
	uint32_t total_s2cr_writes;
	uint32_t total_cb_writes;
};

static void
sim_init(struct qsmmu_v500_sim *hw, uint32_t num_smr, uint32_t num_cb)
{
	memset(hw, 0, sizeof(*hw));
	hw->scr0 = 0x00000400u; /* USFCFG=1, EXIDS=0 */
	hw->num_smr = num_smr;
	hw->num_cb = num_cb;
}

static void
sim_seed_smr(struct qsmmu_v500_sim *hw, uint32_t idx, uint32_t sid, uint32_t mask,
    uint32_t type, uint32_t cb, bool cb_active)
{
	hw->smr[idx] = VAYU_VENUS_SMMU_SMR_VALID | ((mask & 0x7fffu) << 16) | (sid & 0x7fffu);
	hw->s2cr[idx] = ((type & 3u) << 16) | (cb & 0xffu);
	if (cb_active) {
		hw->cb_sctlr[cb] = 0x1127u; /* SCTLR.M=1 */
	}
}

/* Simulate qsmmu-v500 HYP-emulated SMR write: drops denylisted 0x80000000 / 0x800002e0 to 0. */
static void
sim_wr_smr(struct qsmmu_v500_sim *hw, uint32_t idx, uint32_t val)
{
	hw->total_smr_writes++;
	if (vayu_venus_smmu_is_hyp_denylisted(val)) {
		hw->hyp_dropped_smr_writes++;
		hw->smr[idx] = 0u; /* HYP silently drops invalid SID write */
		return;
	}
	hw->smr[idx] = val;
}

/* Simulate qsmmu-v500 HYP-emulated S2CR write: substitutes FAULT (2) if BYPASS (1) requested. */
static void
sim_wr_s2cr(struct qsmmu_v500_sim *hw, uint32_t idx, uint32_t val)
{
	uint32_t type = (val >> 16) & 3u;

	hw->total_s2cr_writes++;
	if (type == VAYU_VENUS_SMMU_S2CR_TYPE_BYPASS) {
		val = (val & ~VAYU_VENUS_SMMU_S2CR_TYPE_MASK) |
		      (VAYU_VENUS_SMMU_S2CR_TYPE_FAULT << VAYU_VENUS_SMMU_S2CR_TYPE_SHIFT);
	}
	hw->s2cr[idx] = val;
}

/* Simulate hardware SMR lookup for an incoming 15-bit transaction SID. Returns matched CB or -1, -2 on multi-hit. */
static int
sim_route_sid(const struct qsmmu_v500_sim *hw, uint32_t incoming_sid)
{
	int matched_cb = -1;

	for (uint32_t n = 0u; n < hw->num_smr; n++) {
		uint32_t smr = hw->smr[n];

		if ((smr & VAYU_VENUS_SMMU_SMR_VALID) == 0u) {
			continue;
		}
		if (vayu_venus_smmu_smr_overlaps(smr, incoming_sid & 0x7fffu, 0u)) {
			uint32_t s2cr = hw->s2cr[n];
			uint32_t type = (s2cr >> 16) & 3u;

			if (matched_cb >= 0) {
				return -2; /* multi-hit conflict */
			}
			if (type == VAYU_VENUS_SMMU_S2CR_TYPE_TRANS) {
				matched_cb = (int)(s2cr & 0xffu);
			} else {
				matched_cb = -3; /* fault/bypass */
			}
		}
	}
	return matched_cb;
}

/* Seed realistic SM8150 apps-SMMU state with 8 active drivers in SMR[0..7] (so SMR[8] is first free). */
static void
sim_seed_sm8150_baseline(struct qsmmu_v500_sim *hw)
{
	sim_init(hw, 128u, 64u);
	sim_seed_smr(hw, 0u, 0x1b21u, 0x0000u, 0u, 0u, true);  /* audio */
	sim_seed_smr(hw, 1u, 0x0640u, 0x0001u, 0u, 1u, true);  /* WLAN */
	sim_seed_smr(hw, 2u, 0x0520u, 0x0000u, 0u, 2u, true);  /* IPA AP */
	sim_seed_smr(hw, 3u, 0x0521u, 0x0000u, 0u, 3u, true);  /* IPA WLAN */
	sim_seed_smr(hw, 4u, 0x0522u, 0x0000u, 0u, 4u, true);  /* IPA uC */
	sim_seed_smr(hw, 5u, 0x05a0u, 0x0003u, 0u, 5u, true);  /* FastRPC */
	sim_seed_smr(hw, 6u, 0x0840u, 0x0620u, 0u, 6u, true);  /* Camera IFE */
	sim_seed_smr(hw, 7u, 0x07b6u, 0x0000u, 0u, 7u, true);  /* QUPv3 south */
}

/* Simulated driver state modeling vayu_venus.c's smmu_find() + smmu_up(). */
struct venus_driver_sim {
	uint32_t g_smmu_sid;
	uint32_t g_smmu_sid_mask;
	uint32_t g_smmu_match;
	uint32_t g_smmu_context_n;
	bool     g_smmu_on;
};

/* Old BUGGY smmu_up() behavior (computes `sees` BEFORE smmu_find initializes g_smmu_sid). */
static bool
run_buggy_smmu_up(struct qsmmu_v500_sim *hw, struct venus_driver_sim *drv, uint64_t table_pa)
{
	/* BUG from vayu_venus.c:1566: sees computed BEFORE smmu_find()! */
	uint32_t sees = (1u << 31) | (drv->g_smmu_sid_mask << 16) | drv->g_smmu_sid;
	struct vayu_venus_smmu_scan_result scan;

	if (drv->g_smmu_sid_mask == 0u) {
		drv->g_smmu_sid = VAYU_VENUS_SMMU_SID_LIVE;
		drv->g_smmu_sid_mask = VAYU_VENUS_SMMU_SID_MASK;
	}
	if (!vayu_venus_smmu_select_match_and_cb(hw->scr0, hw->num_smr, hw->num_cb,
	    hw->smr, hw->s2cr, hw->cb_sctlr, drv->g_smmu_sid, drv->g_smmu_sid_mask, &scan)) {
		return false;
	}
	drv->g_smmu_match = scan.match_idx;
	drv->g_smmu_context_n = scan.cb_idx;
	hw->cb_ttbr0[scan.cb_idx] = table_pa | ((uint64_t)scan.cb_idx << 48);
	hw->cb_sctlr[scan.cb_idx] = 0x1127u;
	hw->total_cb_writes++;
	sim_wr_s2cr(hw, scan.match_idx, scan.cb_idx);
	sim_wr_smr(hw, scan.match_idx, sees);
	if (hw->smr[scan.match_idx] != sees) {
		return false;
	}
	drv->g_smmu_on = true;
	return true;
}

/* Fixed F43-02 smmu_up(): calls smmu_find() FIRST, then builds+validates `sees` before writing HW. */
static bool
run_fixed_smmu_up(struct qsmmu_v500_sim *hw, struct venus_driver_sim *drv, uint64_t table_pa,
    bool auto_default_sid)
{
	uint32_t sees = 0u;
	struct vayu_venus_smmu_scan_result scan;

	if (auto_default_sid && drv->g_smmu_sid_mask == 0u) {
		drv->g_smmu_sid = VAYU_VENUS_SMMU_SID_LIVE;
		drv->g_smmu_sid_mask = VAYU_VENUS_SMMU_SID_MASK;
	}
	if (!vayu_venus_smmu_select_match_and_cb(hw->scr0, hw->num_smr, hw->num_cb,
	    hw->smr, hw->s2cr, hw->cb_sctlr, drv->g_smmu_sid, drv->g_smmu_sid_mask, &scan)) {
		drv->g_smmu_match = VAYU_VENUS_SMMU_INVALID_IDX;
		return false;
	}
	if (!vayu_venus_smmu_make_valid_smr(drv->g_smmu_sid, drv->g_smmu_sid_mask, &sees)) {
		drv->g_smmu_match = VAYU_VENUS_SMMU_INVALID_IDX;
		return false;
	}
	if (!vayu_venus_smmu_table_pa_ok(table_pa)) {
		drv->g_smmu_match = VAYU_VENUS_SMMU_INVALID_IDX;
		return false;
	}
	drv->g_smmu_match = scan.match_idx;
	drv->g_smmu_context_n = scan.cb_idx;
	hw->cb_cba2r[scan.cb_idx] = 1u;
	hw->cb_cbar[scan.cb_idx] = (1u << 16) | (3u << 8) | (0xfu << 12);
	hw->cb_tcr[scan.cb_idx] = 25u | (1u << 8) | (1u << 10) | (3u << 12) | (1u << 23);
	hw->cb_mair0[scan.cb_idx] = 0xf404ff44u;
	hw->cb_ttbr0[scan.cb_idx] = table_pa | ((uint64_t)scan.cb_idx << 48);
	hw->cb_sctlr[scan.cb_idx] = 0x1127u;
	hw->total_cb_writes++;
	sim_wr_s2cr(hw, scan.match_idx, scan.cb_idx);
	sim_wr_smr(hw, scan.match_idx, sees);
	if (hw->smr[scan.match_idx] != sees ||
	    (hw->s2cr[scan.match_idx] & 0x300ffu) != scan.cb_idx ||
	    (hw->cb_sctlr[scan.cb_idx] & 1u) == 0u ||
	    (uint32_t)hw->cb_ttbr0[scan.cb_idx] != (uint32_t)table_pa) {
		return false;
	}
	drv->g_smmu_on = true;
	return true;
}

/* ---- Test Group 1: SMR Construction & HYP Denylist ----------------------------------------- */

static void
test_smr_construction_and_hyp_denylist(void)
{
	uint32_t smr = 0xdeadbeefu;

	EXPECT(vayu_venus_smmu_build_smr(0x2300u, 0x60u) == 0x80602300u,
	    "live DT Venus SMR must be 0x80602300");
	EXPECT(vayu_venus_smmu_build_smr(0x1300u, 0x60u) == 0x80601300u,
	    "vendor DT Venus SMR must be 0x80601300");
	EXPECT(vayu_venus_smmu_build_smr(0u, 0u) == 0x80000000u,
	    "0/0 builds 0x80000000");

	EXPECT(vayu_venus_smmu_is_hyp_denylisted(0x80000000u),
	    "0x80000000 must be HYP-denylisted");
	EXPECT(vayu_venus_smmu_is_hyp_denylisted(0x80600000u),
	    "0x80600000 (SID=0 with mask=0x60) must be HYP-denylisted");
	EXPECT(vayu_venus_smmu_is_hyp_denylisted(0x800002e0u),
	    "0x800002e0 must be HYP-denylisted");
	EXPECT(vayu_venus_smmu_is_hyp_denylisted(0x806002e0u),
	    "0x806002e0 must be HYP-denylisted");
	EXPECT(!vayu_venus_smmu_is_hyp_denylisted(0x80602300u),
	    "0x80602300 must NOT be HYP-denylisted");
	EXPECT(!vayu_venus_smmu_is_hyp_denylisted(0x80601300u),
	    "0x80601300 must NOT be HYP-denylisted");
	EXPECT(!vayu_venus_smmu_is_hyp_denylisted(0x00000000u),
	    "invalid SMR 0x0 is not a valid HYP-denylisted SID");

	EXPECT(vayu_venus_smmu_make_valid_smr(0x2300u, 0x60u, &smr) && smr == 0x80602300u,
	    "make_valid_smr(0x2300, 0x60) -> 0x80602300");
	EXPECT(vayu_venus_smmu_make_valid_smr(0x1300u, 0x60u, &smr) && smr == 0x80601300u,
	    "make_valid_smr(0x1300, 0x60) -> 0x80601300");

	smr = 0x12345678u;
	EXPECT(!vayu_venus_smmu_make_valid_smr(0u, 0u, &smr) && smr == 0x12345678u,
	    "make_valid_smr(0, 0) must fail without modifying out_smr");
	EXPECT(!vayu_venus_smmu_make_valid_smr(0u, 0x60u, &smr) && smr == 0x12345678u,
	    "make_valid_smr(0, 0x60) must fail");
	EXPECT(!vayu_venus_smmu_make_valid_smr(0x2e0u, 0u, &smr),
	    "make_valid_smr(0x2e0, 0) must fail (HYP denylist)");
	EXPECT(!vayu_venus_smmu_make_valid_smr(0x8000u, 0x60u, &smr),
	    "16-bit SID 0x8000 must fail");
	EXPECT(!vayu_venus_smmu_make_valid_smr(0x2300u, 0x8000u, &smr),
	    "16-bit mask 0x8000 must fail");
	EXPECT(!vayu_venus_smmu_make_valid_smr(0x2300u, 0x60u, NULL),
	    "NULL out_smr must fail");
	EXPECT(!vayu_venus_smmu_smr_allowed(0x2300u, 0x60u, 0x00602300u),
	    "SMR without VALID bit must fail");
	EXPECT(!vayu_venus_smmu_smr_allowed(0x2300u, 0x60u, 0x80601300u),
	    "mismatched SMR for sid/mask must fail");
}

/* ---- Test Group 2: qsmmu-v500 Simulation (0x80000000 Reject vs 0x80602300/0x80601300 Accept) */

static void
test_qsmmu_v500_bug_repro_and_fix(void)
{
	struct qsmmu_v500_sim hw;
	struct venus_driver_sim drv;

	/* 2A: Reproduce pre-fix R43-06 bug: default sid=0/mask=0 writes 0x80000000 to SMR[8] -> reads back 0! */
	sim_seed_sm8150_baseline(&hw);
	memset(&drv, 0, sizeof(drv));
	drv.g_smmu_match = VAYU_VENUS_SMMU_INVALID_IDX;
	EXPECT(!run_buggy_smmu_up(&hw, &drv, 0x9a000000ULL),
	    "pre-fix buggy smmu_up MUST fail when HYP drops SMR[8]=0x80000000");
	EXPECT(hw.hyp_dropped_smr_writes == 1u,
	    "HYP must have dropped 1 SMR write (0x80000000), got %u", hw.hyp_dropped_smr_writes);
	EXPECT(hw.smr[8] == 0u,
	    "SMR[8] must read back 0 after HYP dropped 0x80000000, got %#x", hw.smr[8]);

	/* 2B: Fixed smmu_up with default live DT (g_smmu_sid=0, mask=0 before smmu_find) -> 0x80602300! */
	sim_seed_sm8150_baseline(&hw);
	memset(&drv, 0, sizeof(drv));
	drv.g_smmu_match = VAYU_VENUS_SMMU_INVALID_IDX;
	EXPECT(run_fixed_smmu_up(&hw, &drv, 0x9a000000ULL, true),
	    "fixed smmu_up MUST succeed on default live DT 0x2300/0x60");
	EXPECT(hw.hyp_dropped_smr_writes == 0u,
	    "zero HYP-dropped SMR writes expected");
	EXPECT(drv.g_smmu_match == 8u && drv.g_smmu_context_n == 8u,
	    "expected SMR[8] and CB[8], got SMR[%u] CB[%u]", drv.g_smmu_match, drv.g_smmu_context_n);
	EXPECT(hw.smr[8] == 0x80602300u,
	    "SMR[8] must hold 0x80602300, got %#x", hw.smr[8]);
	EXPECT((hw.s2cr[8] & 0x300ffu) == 8u,
	    "S2CR[8] must route translate -> CB 8, got %#x", hw.s2cr[8]);

	/* All 4 streams of 0x2300/0x60 route to CB 8; outside streams do not. */
	EXPECT(sim_route_sid(&hw, 0x2300u) == 8, "SID 0x2300 -> CB 8");
	EXPECT(sim_route_sid(&hw, 0x2320u) == 8, "SID 0x2320 -> CB 8");
	EXPECT(sim_route_sid(&hw, 0x2340u) == 8, "SID 0x2340 -> CB 8");
	EXPECT(sim_route_sid(&hw, 0x2360u) == 8, "SID 0x2360 -> CB 8");
	EXPECT(sim_route_sid(&hw, 0x2301u) == -1, "SID 0x2301 must not match Venus");
	EXPECT(sim_route_sid(&hw, 0x2310u) == -1, "SID 0x2310 must not match Venus");
	EXPECT(sim_route_sid(&hw, 0x1300u) == -1, "SID 0x1300 must not match live Venus");

	/* 2C: Fixed smmu_up with vayu_venus_real=2 vendor family 0x1300/0x60 -> 0x80601300! */
	sim_seed_sm8150_baseline(&hw);
	memset(&drv, 0, sizeof(drv));
	drv.g_smmu_sid = VAYU_VENUS_SMMU_SID_VENDOR;
	drv.g_smmu_sid_mask = VAYU_VENUS_SMMU_SID_MASK;
	drv.g_smmu_match = VAYU_VENUS_SMMU_INVALID_IDX;
	EXPECT(run_fixed_smmu_up(&hw, &drv, 0x9b000000ULL, true),
	    "fixed smmu_up MUST succeed on vendor family 0x1300/0x60");
	EXPECT(hw.smr[8] == 0x80601300u,
	    "SMR[8] must hold 0x80601300, got %#x", hw.smr[8]);
	EXPECT(sim_route_sid(&hw, 0x1300u) == 8, "SID 0x1300 -> CB 8");
	EXPECT(sim_route_sid(&hw, 0x1320u) == 8, "SID 0x1320 -> CB 8");
	EXPECT(sim_route_sid(&hw, 0x1340u) == 8, "SID 0x1340 -> CB 8");
	EXPECT(sim_route_sid(&hw, 0x1360u) == 8, "SID 0x1360 -> CB 8");
	EXPECT(sim_route_sid(&hw, 0x2300u) == -1, "SID 0x2300 must not match vendor Venus");

	/* 2D: Guard refuses sid=0 or sid=0x2e0 WITHOUT touching any SMR/S2CR/CB register! */
	sim_seed_sm8150_baseline(&hw);
	memset(&drv, 0, sizeof(drv));
	drv.g_smmu_sid = 0u;
	drv.g_smmu_sid_mask = 0u;
	drv.g_smmu_match = VAYU_VENUS_SMMU_INVALID_IDX;
	EXPECT(!run_fixed_smmu_up(&hw, &drv, 0x9a000000ULL, false),
	    "sid=0 must be refused before HW touch");
	EXPECT(hw.total_smr_writes == 0u && hw.total_s2cr_writes == 0u && hw.total_cb_writes == 0u,
	    "zero HW writes allowed on rejected sid=0");
	EXPECT(drv.g_smmu_match == VAYU_VENUS_SMMU_INVALID_IDX,
	    "g_smmu_match must stay ~0u after rejected sid=0");

	sim_seed_sm8150_baseline(&hw);
	memset(&drv, 0, sizeof(drv));
	drv.g_smmu_sid = 0x2e0u;
	drv.g_smmu_sid_mask = 0u;
	drv.g_smmu_match = VAYU_VENUS_SMMU_INVALID_IDX;
	EXPECT(!run_fixed_smmu_up(&hw, &drv, 0x9a000000ULL, false),
	    "HYP-denylisted sid=0x2e0 must be refused before HW touch");
	EXPECT(hw.total_smr_writes == 0u && hw.total_cb_writes == 0u,
	    "zero HW writes allowed on rejected sid=0x2e0");

	/* 2E: Invalid table PA (0 or unaligned) refused before touching CB/SMR. */
	sim_seed_sm8150_baseline(&hw);
	memset(&drv, 0, sizeof(drv));
	drv.g_smmu_match = VAYU_VENUS_SMMU_INVALID_IDX;
	EXPECT(!run_fixed_smmu_up(&hw, &drv, 0ULL, true), "table_pa == 0 must fail");
	EXPECT(hw.total_smr_writes == 0u && hw.total_cb_writes == 0u, "zero HW writes on bad PA");
	EXPECT(drv.g_smmu_match == VAYU_VENUS_SMMU_INVALID_IDX, "match reset on bad PA");
}

/* ---- Test Group 3: Bidirectional Mask Overlap Detection ------------------------------------ */

static bool
brute_force_overlap_15bit(uint32_t sid_a, uint32_t mask_a, uint32_t sid_b, uint32_t mask_b)
{
	uint32_t a = sid_a & 0x7fffu, ma = mask_a & 0x7fffu;
	uint32_t b = sid_b & 0x7fffu, mb = mask_b & 0x7fffu;

	for (uint32_t s = 0u; s <= 0x7fffu; s++) {
		if ((((s ^ a) & ~ma & 0x7fffu) == 0u) && (((s ^ b) & ~mb & 0x7fffu) == 0u)) {
			return true;
		}
	}
	return false;
}

static void
test_bidirectional_overlap_detection(void)
{
	/* Exact bug from vayu_venus.c:1515: existing single-SID SMR inside Venus's masked range! */
	uint32_t existing_2320 = vayu_venus_smmu_build_smr(0x2320u, 0x0u);
	uint32_t existing_2340 = vayu_venus_smmu_build_smr(0x2340u, 0x0u);
	uint32_t existing_2360 = vayu_venus_smmu_build_smr(0x2360u, 0x0u);
	uint32_t existing_partial = vayu_venus_smmu_build_smr(0x2340u, 0x0080u);
	uint32_t existing_superset = vayu_venus_smmu_build_smr(0x2300u, 0x00ffu);
	uint32_t existing_disjoint = vayu_venus_smmu_build_smr(0x2301u, 0x0060u);
	uint32_t existing_vendor = vayu_venus_smmu_build_smr(0x1300u, 0x0060u);
	uint32_t invalid_same = 0x00602300u; /* VALID=0 */

	/* Demonstrate old unidirectional formula failed on existing_2320 */
	EXPECT((((0x2320u ^ 0x2300u) & ~0x0u) != 0u),
	    "sanity: old unidirectional formula missed 0x2320/0 vs 0x2300/0x60");

	/* New bidirectional formula catches all subset, partial, and superset overlaps */
	EXPECT(vayu_venus_smmu_smr_overlaps(existing_2320, 0x2300u, 0x60u),
	    "must detect 0x2320/0 overlapping 0x2300/0x60");
	EXPECT(vayu_venus_smmu_smr_overlaps(existing_2340, 0x2300u, 0x60u),
	    "must detect 0x2340/0 overlapping 0x2300/0x60");
	EXPECT(vayu_venus_smmu_smr_overlaps(existing_2360, 0x2300u, 0x60u),
	    "must detect 0x2360/0 overlapping 0x2300/0x60");
	EXPECT(vayu_venus_smmu_smr_overlaps(existing_partial, 0x2300u, 0x60u),
	    "must detect partial mask overlap 0x2340/0x80 vs 0x2300/0x60");
	EXPECT(vayu_venus_smmu_smr_overlaps(existing_superset, 0x2300u, 0x60u),
	    "must detect superset 0x2300/0xff vs 0x2300/0x60");
	EXPECT(!vayu_venus_smmu_smr_overlaps(existing_disjoint, 0x2300u, 0x60u),
	    "0x2301/0x60 must NOT overlap 0x2300/0x60");
	EXPECT(!vayu_venus_smmu_smr_overlaps(existing_vendor, 0x2300u, 0x60u),
	    "0x1300/0x60 must NOT overlap 0x2300/0x60");
	EXPECT(!vayu_venus_smmu_smr_overlaps(invalid_same, 0x2300u, 0x60u),
	    "invalid SMR (VALID=0) must NOT overlap");

	/* Brute-force mathematical proof against representative SM8150 + tricky mask pairs */
	static const struct {
		uint32_t sid;
		uint32_t mask;
	} cases[] = {
		{ 0x2300u, 0x0060u }, { 0x2320u, 0x0000u }, { 0x2340u, 0x0080u },
		{ 0x2360u, 0x0000u }, { 0x2301u, 0x0060u }, { 0x1300u, 0x0060u },
		{ 0x1360u, 0x0000u }, { 0x0520u, 0x0000u }, { 0x0522u, 0x0000u },
		{ 0x0640u, 0x0001u }, { 0x0641u, 0x0000u }, { 0x0840u, 0x0620u },
		{ 0x0800u, 0x0420u }, { 0x1001u, 0x0460u }, { 0x7fffu, 0x0000u },
		{ 0x0001u, 0x7ffeu }
	};
	size_t n_cases = sizeof(cases) / sizeof(cases[0]);
	for (size_t i = 0; i < n_cases; i++) {
		for (size_t j = 0; j < n_cases; j++) {
			bool fast = vayu_venus_smmu_streams_overlap(
			    cases[i].sid, cases[i].mask, cases[j].sid, cases[j].mask);
			bool sym = vayu_venus_smmu_streams_overlap(
			    cases[j].sid, cases[j].mask, cases[i].sid, cases[i].mask);
			bool ref = brute_force_overlap_15bit(
			    cases[i].sid, cases[i].mask, cases[j].sid, cases[j].mask);
			EXPECT(fast == ref && fast == sym,
			    "overlap mismatch (%#x/%#x vs %#x/%#x): fast=%d sym=%d ref=%d",
			    cases[i].sid, cases[i].mask, cases[j].sid, cases[j].mask,
			    fast, sym, ref);
		}
	}

	/* End-to-end smmu_find scan must abort on SMR[9] = 0x2320/0 conflict and leave match_idx == ~0u */
	struct qsmmu_v500_sim hw;
	struct vayu_venus_smmu_scan_result res;
	sim_seed_sm8150_baseline(&hw);
	sim_seed_smr(&hw, 9u, 0x2320u, 0x0000u, 0u, 9u, true);
	EXPECT(!vayu_venus_smmu_select_match_and_cb(hw.scr0, hw.num_smr, hw.num_cb,
	    hw.smr, hw.s2cr, hw.cb_sctlr, 0x2300u, 0x60u, &res),
	    "select must reject overlap with SMR[9]=0x2320/0");
	EXPECT(res.err == VAYU_VENUS_SMMU_ERR_OVERLAP && res.conflict_smr_idx == 9u,
	    "expected ERR_OVERLAP at SMR[9], got err=%d idx=%u", res.err, res.conflict_smr_idx);
	EXPECT(res.match_idx == VAYU_VENUS_SMMU_INVALID_IDX &&
	    res.cb_idx == VAYU_VENUS_SMMU_INVALID_IDX,
	    "failed scan must leave match_idx and cb_idx == ~0u");
}

/* ---- Test Group 4: Active-CB Skipping & Boundary Conditions -------------------------------- */

static void
test_active_cb_skipping_and_boundaries(void)
{
	struct qsmmu_v500_sim hw;
	struct vayu_venus_smmu_scan_result res;

	/* 4A: SMR[0..7] use CB[0..7]; unreferenced CB[8], CB[9], CB[10] have SCTLR.M=1 -> must pick CB[11]! */
	sim_seed_sm8150_baseline(&hw);
	hw.cb_sctlr[8] = 0x00000001u;
	hw.cb_sctlr[9] = 0x00001127u;
	hw.cb_sctlr[10] = 0x00000005u;
	hw.cb_sctlr[11] = 0x00000000u;

	EXPECT(vayu_venus_smmu_select_match_and_cb(hw.scr0, hw.num_smr, hw.num_cb,
	    hw.smr, hw.s2cr, hw.cb_sctlr, 0x2300u, 0x60u, &res),
	    "must skip unreferenced active CB[8..10] and select CB[11]");
	EXPECT(res.ok && res.err == VAYU_VENUS_SMMU_OK, "status OK");
	EXPECT(res.match_idx == 8u, "expected SMR[8], got %u", res.match_idx);
	EXPECT(res.cb_idx == 11u, "expected CB[11], got %u", res.cb_idx);
	EXPECT(res.skipped_active_cbs == 3u, "expected 3 skipped active CBs, got %u",
	    res.skipped_active_cbs);
	EXPECT((res.old_sctlr & 1u) == 0u, "selected CB must have SCTLR.M == 0");

	/* 4B: Every unreferenced CB is enabled -> ERR_NO_CB and match_idx/cb_idx stay ~0u */
	sim_seed_sm8150_baseline(&hw);
	for (uint32_t cb = 8u; cb < hw.num_cb; cb++) {
		hw.cb_sctlr[cb] = 1u;
	}
	EXPECT(!vayu_venus_smmu_select_match_and_cb(hw.scr0, hw.num_smr, hw.num_cb,
	    hw.smr, hw.s2cr, hw.cb_sctlr, 0x2300u, 0x60u, &res),
	    "all unreferenced CBs active must fail");
	EXPECT(res.err == VAYU_VENUS_SMMU_ERR_NO_CB && res.skipped_active_cbs == 56u,
	    "expected ERR_NO_CB with 56 skipped, got err=%d skipped=%u",
	    res.err, res.skipped_active_cbs);
	EXPECT(res.match_idx == VAYU_VENUS_SMMU_INVALID_IDX &&
	    res.cb_idx == VAYU_VENUS_SMMU_INVALID_IDX,
	    "must not leak match_idx or cb_idx on ERR_NO_CB");

	/* 4C: No free SMR slots */
	sim_init(&hw, 4u, 8u);
	for (uint32_t i = 0u; i < 4u; i++) {
		sim_seed_smr(&hw, i, 0x0520u + i, 0u, 0u, i, true);
	}
	EXPECT(!vayu_venus_smmu_select_match_and_cb(hw.scr0, hw.num_smr, hw.num_cb,
	    hw.smr, hw.s2cr, hw.cb_sctlr, 0x2300u, 0x60u, &res),
	    "full SMR table must fail");
	EXPECT(res.err == VAYU_VENUS_SMMU_ERR_NO_SMR, "expected ERR_NO_SMR, got %d", res.err);

	/* 4D: EXIDS=1 in SCR0 must fail */
	sim_seed_sm8150_baseline(&hw);
	hw.scr0 |= VAYU_VENUS_SMMU_SCR0_EXIDS;
	EXPECT(!vayu_venus_smmu_select_match_and_cb(hw.scr0, hw.num_smr, hw.num_cb,
	    hw.smr, hw.s2cr, hw.cb_sctlr, 0x2300u, 0x60u, &res),
	    "EXIDS=1 must be rejected");
	EXPECT(res.err == VAYU_VENUS_SMMU_ERR_EXIDS, "expected ERR_EXIDS, got %d", res.err);

	/* 4E: Full 256 SMR / 256 CB boundary with only slot 255 & CB 255 free */
	sim_init(&hw, 256u, 256u);
	for (uint32_t i = 0u; i < 255u; i++) {
		sim_seed_smr(&hw, i, 0x0100u + i, 0u, 0u, i, true);
	}
	EXPECT(vayu_venus_smmu_select_match_and_cb(hw.scr0, 256u, 256u,
	    hw.smr, hw.s2cr, hw.cb_sctlr, 0x2300u, 0x60u, &res),
	    "256x256 boundary with only index 255 free must succeed");
	EXPECT(res.match_idx == 255u && res.cb_idx == 255u,
	    "expected SMR[255] CB[255], got SMR[%u] CB[%u]", res.match_idx, res.cb_idx);
}

/* ---- Test Group 5: Secondary Post-smmu_up() Validators ------------------------------------- */

static void
test_secondary_post_smmu_fixes(void)
{
	/* Table PA validation */
	EXPECT(vayu_venus_smmu_table_pa_ok(0x80001000ULL), "valid 4K-aligned low PA");
	EXPECT(vayu_venus_smmu_table_pa_ok(0x000000027ffff000ULL), "valid 4K-aligned high DDR PA");
	EXPECT(!vayu_venus_smmu_table_pa_ok(0ULL), "PA 0 must fail");
	EXPECT(!vayu_venus_smmu_table_pa_ok(0x80001040ULL), "unaligned PA must fail");
	EXPECT(!vayu_venus_smmu_table_pa_ok(0x0001000000001000ULL), ">48-bit PA must fail");

	/* VIDC_CTRL_INIT CPU_CS_SCIACMDARG0 status validation */
	EXPECT(vayu_venus_ctrl_init_status_ok(0x00000001u), "arg0=0x1 (init ok) must pass");
	EXPECT(vayu_venus_ctrl_init_status_ok(0x40000001u), "arg0=0x40000001 (init+idle) must pass");
	EXPECT(vayu_venus_ctrl_init_status_ok(0x00000101u), "arg0=0x101 (init+pc_ready) must pass");
	EXPECT(!vayu_venus_ctrl_init_status_ok(0x00000000u), "arg0=0 (timeout) must fail");
	EXPECT(!vayu_venus_ctrl_init_status_ok(0xffffffffu), "arg0=0xffffffff (unpowered) must fail");
	EXPECT(!vayu_venus_ctrl_init_status_ok(0x00000004u), "arg0=0x4 (invalid UC region) must fail");
	EXPECT(!vayu_venus_ctrl_init_status_ok(0x00000005u), "arg0=0x5 (error bit set) must fail");
	EXPECT(!vayu_venus_ctrl_init_status_ok(0x00000002u), "arg0=0x2 (error code 2) must fail");
	EXPECT(!vayu_venus_ctrl_init_status_ok(0x00000080u), "arg0=0x80 (error bit 7) must fail");

	/* Qualcomm SCM 2-bit arginfo encoding (fixing SCM_FOUR_VALUES 0x11114ull -> 4ull) */
	uint64_t four_vals = vayu_venus_scm_arginfo4(
	    VAYU_VENUS_SCM_TYPE_VAL, VAYU_VENUS_SCM_TYPE_VAL,
	    VAYU_VENUS_SCM_TYPE_VAL, VAYU_VENUS_SCM_TYPE_VAL);
	EXPECT(four_vals == VAYU_VENUS_SCM_FOUR_VALUES && four_vals == 4ULL,
	    "4 VAL SCM args must encode to 4ULL (not 0x11114ULL), got %#" PRIx64, four_vals);
	EXPECT(vayu_venus_scm_arginfo4(
	    VAYU_VENUS_SCM_TYPE_RO, VAYU_VENUS_SCM_TYPE_VAL,
	    VAYU_VENUS_SCM_TYPE_RO, VAYU_VENUS_SCM_TYPE_VAL) == 0x114ULL,
	    "cross-check 2-bit arginfo layout (RO,VAL,RO,VAL) == 0x114ULL");
}

int
main(void)
{
	test_smr_construction_and_hyp_denylist();
	test_qsmmu_v500_bug_repro_and_fix();
	test_bidirectional_overlap_detection();
	test_active_cb_skipping_and_boundaries();
	test_secondary_post_smmu_fixes();

	printf("test_f43_02: PASS=%u FAIL=%u\n", g_pass, g_fail);
	return g_fail == 0u ? EXIT_SUCCESS : EXIT_FAILURE;
}

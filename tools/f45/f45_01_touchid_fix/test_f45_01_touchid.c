/*
 * test_f45_01_touchid.c -- Host ASan+UBSan unit test suite for Round F45-01 Touch ID fix.
 *
 * Verifies:
 *   - Default-OFF invariance & explicit `=0` override precedence over umbrellas
 *   - SPI / DMA / SFS all-0x00 and all-0xFF bus-garbage rejection
 *   - GPIO 120 IRQ edge-debounce, power-button lock bounce immunity, stuck-HIGH fault
 *     isolation (0 false wrong-finger triggers), and mandatory finger-lift gate
 *   - Goodix GF_CMD_IRQ multi-step accumulator (kills best_fid=0 freeze & ta_rc_err poison)
 *   - Clean-air FDT drift storm detector & recalibration trigger
 *   - GPFILE late-mount active-group template reload trigger
 *   - vayu_biod strict no-phantom classifier (both Linux host & exact Darwin/XNU errnos)
 *   - 50-cycle end-to-end lock/air/noise/wrong-finger/enrolled-finger simulation
 *
 * Build & run with BOTH GCC and Clang:
 *   gcc   -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined test_f45_01_touchid.c -o test_f45_gcc && ./test_f45_gcc
 *   clang -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic test_f45_01_touchid.c -o test_f45_clang && ./test_f45_clang
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_fp_f45_logic.h"

static uint32_t g_pass = 0;
static uint32_t g_fail = 0;

#define CHECK(expr)                                                               \
	do {                                                                      \
		if (expr) {                                                       \
			g_pass++;                                                 \
		} else {                                                          \
			g_fail++;                                                 \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,   \
			    #expr);                                               \
		}                                                                 \
	} while (0)

/* Exact Darwin / XNU (iOS 16.5 & iOS 27) errno table */
static const struct vayu_fp_f45_errno_map kDarwinErrnos = {
	.e_noent    = 2,   /* ENOENT */
	.e_again    = 35,  /* EAGAIN */
	.e_canceled = 89,  /* ECANCELED */
	.e_io       = 5,   /* EIO */
	.e_timedout = 60,  /* ETIMEDOUT */
	.e_busy     = 16,  /* EBUSY */
	.e_inval    = 22,  /* EINVAL */
	.e_notconn  = 57,  /* ENOTCONN */
	.e_acces    = 13,  /* EACCES */
	.e_notty    = 25,  /* ENOTTY */
	.e_perm     = 1,   /* EPERM */
	.e_nosys    = 78,  /* ENOSYS */
	.e_nodev    = 19,  /* ENODEV */
	.e_badf     = 9,   /* EBADF */
	.e_nxio     = 6,   /* ENXIO */
};

static void
test_boot_args_and_overrides(void)
{
	struct vayu_fp_f45_boot_inputs in;
	struct vayu_fp_f45_cfg cfg;

	/* 1. Default-OFF invariance */
	memset(&in, 0, sizeof(in));
	vayu_fp_f45_resolve_cfg(&in, &cfg);
	CHECK(!cfg.f45_enabled);
	CHECK(!cfg.bio_sleep_fix);
	CHECK(!cfg.fdt_auto_recal);
	CHECK(cfg.lift_low_samples == 2u);
	CHECK(cfg.edge_high_samples == 2u);
	CHECK(cfg.max_pre_drains == 2u);
	CHECK(cfg.biod_max_retries == 6u);

	/* 2. vayu_f45=1 umbrella turns on f45, fdt_auto_recal, and bio_sleep_fix */
	memset(&in, 0, sizeof(in));
	in.has_f45 = true;
	in.f45 = 1u;
	vayu_fp_f45_resolve_cfg(&in, &cfg);
	CHECK(cfg.f45_enabled);
	CHECK(cfg.fdt_auto_recal);
	CHECK(cfg.bio_sleep_fix);

	/* 3. Explicit vayu_fp_f45=0 ALWAYS overrides vayu_f45=1 */
	in.has_fp_f45 = true;
	in.fp_f45 = 0u;
	vayu_fp_f45_resolve_cfg(&in, &cfg);
	CHECK(!cfg.f45_enabled);
	CHECK(!cfg.fdt_auto_recal);
	CHECK(!cfg.bio_sleep_fix);

	/* 4. Explicit vayu_fp_f45=1 works standalone */
	memset(&in, 0, sizeof(in));
	in.has_fp_f45 = true;
	in.fp_f45 = 1u;
	vayu_fp_f45_resolve_cfg(&in, &cfg);
	CHECK(cfg.f45_enabled);
	CHECK(cfg.fdt_auto_recal);
	CHECK(cfg.bio_sleep_fix);

	/* 5. Explicit vayu_bio_sleep_fix=0 & vayu_fp_fdt_recal=0 override vayu_fp_f45=1 */
	in.has_bio_sleep_fix = true;
	in.bio_sleep_fix = 0u;
	in.has_fdt_recal = true;
	in.fdt_recal = 0u;
	vayu_fp_f45_resolve_cfg(&in, &cfg);
	CHECK(cfg.f45_enabled);
	CHECK(!cfg.bio_sleep_fix);
	CHECK(!cfg.fdt_auto_recal);

	/* 6. iOS 27 vayu_bio27=1 and iOS 16.5 vayu_f43=1 arm bio_sleep_fix without f45 */
	memset(&in, 0, sizeof(in));
	in.has_bio27 = true;
	in.bio27 = 1u;
	vayu_fp_f45_resolve_cfg(&in, &cfg);
	CHECK(!cfg.f45_enabled);
	CHECK(cfg.bio_sleep_fix);

	memset(&in, 0, sizeof(in));
	in.has_f43 = true;
	in.f43 = 1u;
	vayu_fp_f45_resolve_cfg(&in, &cfg);
	CHECK(!cfg.f45_enabled);
	CHECK(cfg.bio_sleep_fix);

	/* Null safety */
	vayu_fp_f45_resolve_cfg(NULL, &cfg);
	CHECK(!cfg.f45_enabled);
	vayu_fp_f45_resolve_cfg(&in, NULL);
}

static void
test_bus_garbage_rejection(void)
{
	uint8_t zeros[80];
	uint8_t ones[80];
	uint8_t valid[80];

	memset(zeros, 0x00, sizeof(zeros));
	memset(ones, 0xff, sizeof(ones));
	memset(valid, 0x00, sizeof(valid));
	valid[0] = 0x36;
	valid[1] = 0x26;

	CHECK(vayu_fp_f45_buf_is_bus_garbage(NULL, 16));
	CHECK(vayu_fp_f45_buf_is_bus_garbage(valid, 0));
	CHECK(vayu_fp_f45_buf_is_bus_garbage(zeros, sizeof(zeros)));
	CHECK(vayu_fp_f45_buf_is_bus_garbage(ones, sizeof(ones)));
	CHECK(!vayu_fp_f45_buf_is_bus_garbage(valid, sizeof(valid)));

	CHECK(!vayu_fp_f45_chip_id_valid(0x00000000u));
	CHECK(!vayu_fp_f45_chip_id_valid(0xffffffffu));
	CHECK(vayu_fp_f45_chip_id_valid(0x36260001u));

	CHECK(!vayu_fp_f45_finger_id_valid(0u));
	CHECK(!vayu_fp_f45_finger_id_valid(0xffffffffu));
	CHECK(vayu_fp_f45_finger_id_valid(1u));
	CHECK(vayu_fp_f45_finger_id_valid(5u));

	CHECK(!vayu_fp_f45_sfs_blob_valid(zeros, 80, 4));
	CHECK(!vayu_fp_f45_sfs_blob_valid(ones, 80, 4));
	CHECK(!vayu_fp_f45_sfs_blob_valid(valid, 3, 4));
	CHECK(vayu_fp_f45_sfs_blob_valid(valid, 80, 4));
}

static void
test_irq_air_noise_stuck_and_lift(void)
{
	struct vayu_fp_f45_irq_sm sm;
	uint32_t captures = 0;
	uint32_t drains = 0;
	uint32_t faults = 0;

	/* 1. 10,000 samples of pure empty air (GPIO 120 LOW): ZERO captures/drains/faults */
	vayu_fp_f45_irq_init(&sm, 2u, 2u, 2u, 5u);
	for (uint32_t i = 0; i < 10000u; i++) {
		enum vayu_fp_f45_irq_action a = vayu_fp_f45_irq_sample(&sm, 0);
		if (a == VAYU_FP_F45_ACT_CAPTURE) captures++;
		if (a == VAYU_FP_F45_ACT_DRAIN) drains++;
		if (a == VAYU_FP_F45_ACT_FAULT_BACKOFF) faults++;
	}
	CHECK(sm.state == VAYU_FP_F45_IRQ_ARMED);
	CHECK(captures == 0u);
	CHECK(drains == 0u);
	CHECK(faults == 0u);

	/* 2. 1,000 single-sample EMI/noise glitches (0 -> 1 -> 0): ZERO false captures */
	for (uint32_t i = 0; i < 1000u; i++) {
		CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_NONE);
		CHECK(sm.state == VAYU_FP_F45_IRQ_DEBOUNCING);
		CHECK(vayu_fp_f45_irq_sample(&sm, 0) == VAYU_FP_F45_ACT_NONE);
		CHECK(sm.state == VAYU_FP_F45_IRQ_ARMED);
	}

	/* 3. Power-button lock press (IRQ starts HIGH for 3 samples, then finger lifts): ZERO false triggers */
	vayu_fp_f45_irq_init(&sm, 2u, 2u, 2u, 5u);
	CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_DRAIN);
	CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_NONE);
	CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_NONE);
	/* User lifts off power button */
	CHECK(vayu_fp_f45_irq_sample(&sm, 0) == VAYU_FP_F45_ACT_NONE);
	CHECK(sm.state == VAYU_FP_F45_IRQ_WAIT_LIFT);
	CHECK(vayu_fp_f45_irq_sample(&sm, 0) == VAYU_FP_F45_ACT_NONE);
	CHECK(sm.state == VAYU_FP_F45_IRQ_ARMED);

	/* 4. Stuck-HIGH floating/faulty IRQ pin across 500 samples: bounded <=2 drains, 0 CAPTUREs! */
	vayu_fp_f45_irq_init(&sm, 2u, 2u, 2u, 5u);
	captures = drains = faults = 0;
	for (uint32_t i = 0; i < 500u; i++) {
		enum vayu_fp_f45_irq_action a = vayu_fp_f45_irq_sample(&sm, 1);
		if (a == VAYU_FP_F45_ACT_CAPTURE) captures++;
		if (a == VAYU_FP_F45_ACT_DRAIN) drains++;
		if (a == VAYU_FP_F45_ACT_FAULT_BACKOFF) faults++;
	}
	CHECK(sm.state == VAYU_FP_F45_IRQ_STUCK_HIGH);
	CHECK(captures == 0u);
	CHECK(drains == 2u);
	CHECK(faults > 0u);

	/* Pin recovers to LOW -> cleanly transitions back to ARMED after 2 LOW samples */
	CHECK(vayu_fp_f45_irq_sample(&sm, 0) == VAYU_FP_F45_ACT_NONE);
	CHECK(sm.state == VAYU_FP_F45_IRQ_WAIT_LIFT);
	CHECK(vayu_fp_f45_irq_sample(&sm, 0) == VAYU_FP_F45_ACT_NONE);
	CHECK(sm.state == VAYU_FP_F45_IRQ_ARMED);

	/* 5. Genuine finger touch -> triggers ONCE -> held finger does NOT double-trigger until lifted */
	CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_NONE);
	CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_CAPTURE);
	CHECK(sm.state == VAYU_FP_F45_IRQ_TRIGGERED);
	for (uint32_t i = 0; i < 50u; i++) {
		CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_NONE);
	}
	vayu_fp_f45_irq_require_lift(&sm);
	/* Finger still resting on sensor -> drained, NEVER triggers capture */
	CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_DRAIN);
	CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_NONE);
	/* Finger lifted -> 2 LOW samples -> re-armed -> 2nd touch works cleanly */
	CHECK(vayu_fp_f45_irq_sample(&sm, 0) == VAYU_FP_F45_ACT_NONE);
	CHECK(vayu_fp_f45_irq_sample(&sm, 0) == VAYU_FP_F45_ACT_NONE);
	CHECK(sm.state == VAYU_FP_F45_IRQ_ARMED);
	CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_NONE);
	CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_CAPTURE);
}

static void
test_gf_irq_accumulator(void)
{
	struct vayu_fp_f45_gf_irq_acc acc;
	uint32_t irq_out = 0, fid_out = 0;
	int32_t rc_out = -1;
	enum vayu_fp_f45_gf_outcome out;

	/* 1. Regression for best_fid=0 freeze: pass 0 GET_IRQ (fid=0) -> pass 2 PROCESS (fid=2) -> pass 3 CLEAR_IRQ (irq=0,fid=0) */
	vayu_fp_f45_gf_acc_init(&acc);
	vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 0, 0, 0);
	vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 0, 0, 0);
	vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 2, 0, 0);
	vayu_fp_f45_gf_acc_feed(&acc, 0u, 1, 1, 0, 0, 0, 0);
	out = vayu_fp_f45_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
	CHECK(out == VAYU_FP_F45_GF_MATCH);
	CHECK(fid_out == 2u);
	CHECK(rc_out == 0);
	CHECK((irq_out & VAYU_FP_F45_GF_IRQ_IMAGE) != 0u);

	/* 2. Regression for ta_rc_err poisoning: intermediate pass rc=1094 does NOT poison final match fid=3, rc=0 */
	vayu_fp_f45_gf_acc_init(&acc);
	vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 0, 0, 1094);
	vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 3, 0, 0);
	out = vayu_fp_f45_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
	CHECK(out == VAYU_FP_F45_GF_MATCH);
	CHECK(fid_out == 3u);
	CHECK(rc_out == 0);

	/* 3. Non-image IRQs (RESET, FDT_UP, NAV, UPDATE_BASE) NEVER classify as mismatch */
	const uint32_t non_img[] = {
		0u,
		VAYU_FP_F45_GF_IRQ_RESET,
		VAYU_FP_F45_GF_IRQ_FDT_UP,
		VAYU_FP_F45_GF_IRQ_NAV,
		VAYU_FP_F45_GF_IRQ_UPDATE_BASE,
	};
	for (size_t i = 0; i < sizeof(non_img) / sizeof(non_img[0]); i++) {
		vayu_fp_f45_gf_acc_init(&acc);
		vayu_fp_f45_gf_acc_feed(&acc, non_img[i], 1, 1, 0, 0, 0, 0);
		out = vayu_fp_f45_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
		CHECK(out == VAYU_FP_F45_GF_NON_IMAGE);
		CHECK(fid_out == 0u);
	}

	/* 4. All-0xFF DMA/SPI garbage -> GARBAGE, never MATCH or MISMATCH */
	vayu_fp_f45_gf_acc_init(&acc);
	vayu_fp_f45_gf_acc_feed(&acc, 0xffffffffu, 1, 1, 0, 0xffffffffu, 0, 0);
	out = vayu_fp_f45_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
	CHECK(out == VAYU_FP_F45_GF_GARBAGE);
	CHECK(fid_out == 0u);

	/* 5. Goodix quality codes (1094..1099, 1062) -> QUALITY_RETRY, NEVER MISMATCH */
	const int32_t qual_codes[] = { 1062, 1094, 1095, 1096, 1097, 1098, 1099, 0 };
	for (size_t i = 0; i < sizeof(qual_codes) / sizeof(qual_codes[0]); i++) {
		vayu_fp_f45_gf_acc_init(&acc);
		vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 0, 0, qual_codes[i]);
		out = vayu_fp_f45_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
		CHECK(out == VAYU_FP_F45_GF_QUALITY_RETRY);
		CHECK(fid_out == 0u);
	}

	/* 6. Genuine wrong finger (IMAGE + 1064) -> MISMATCH */
	vayu_fp_f45_gf_acc_init(&acc);
	vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 0, 0, 0);
	vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 0, 0, VAYU_FP_F45_GF_ERR_NOT_MATCH);
	out = vayu_fp_f45_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
	CHECK(out == VAYU_FP_F45_GF_MISMATCH);
	CHECK(rc_out == VAYU_FP_F45_GF_ERR_NOT_MATCH);
	CHECK(fid_out == 0u);
}

static void
test_fdt_drift_and_late_mount(void)
{
	struct vayu_fp_f45_fdt_guard g;

	/* 1. Air-drift storm: 3 rapid mismatches within 2s without clean idle -> recal_needed! */
	vayu_fp_f45_fdt_init(&g);
	CHECK(vayu_fp_f45_fdt_accept_mismatch(&g, 1000000ULL, false, 0u));
	CHECK(!g.recal_needed);
	CHECK(vayu_fp_f45_fdt_accept_mismatch(&g, 1200000ULL, false, 0u));
	CHECK(!g.recal_needed);
	CHECK(!vayu_fp_f45_fdt_accept_mismatch(&g, 1400000ULL, false, 0u));
	CHECK(g.recal_needed);

	vayu_fp_f45_fdt_note_recalibrated(&g);
	CHECK(!g.recal_needed);
	CHECK(g.recal_count == 1u);

	/* 2. Genuine user trying 3 wrong fingers WITH clean idle gap -> all 3 truthfully reported */
	CHECK(vayu_fp_f45_fdt_accept_mismatch(&g, 5000000ULL, true, 0u));
	CHECK(vayu_fp_f45_fdt_accept_mismatch(&g, 5500000ULL, true, 0u));
	CHECK(vayu_fp_f45_fdt_accept_mismatch(&g, 6000000ULL, true, 0u));
	CHECK(!g.recal_needed);

	/* 3. Optional blank-frame energy filter rejects empty-air frames immediately */
	g.min_frame_nonzero = 64u;
	CHECK(!vayu_fp_f45_fdt_accept_mismatch(&g, 7000000ULL, true, 4u));
	CHECK(g.recal_needed);
	vayu_fp_f45_fdt_note_recalibrated(&g);
	CHECK(vayu_fp_f45_fdt_accept_mismatch(&g, 8000000ULL, true, 512u));
	CHECK(!g.recal_needed);

	/* 4. Late-mount GPFILE template reload trigger */
	CHECK(!vayu_fp_f45_need_group_reload(false, true, 4u, false)); /* early preload before bringup */
	CHECK(vayu_fp_f45_need_group_reload(true, true, 4u, false));   /* late mount after bringup -> RELOAD */
	CHECK(!vayu_fp_f45_need_group_reload(true, true, 0u, false));  /* 0 files -> no reload needed */
	CHECK(!vayu_fp_f45_need_group_reload(true, true, 4u, true));   /* already reloaded -> idempotent */
}

static void
test_biod_no_phantom_classifier(void)
{
	uint32_t faults = 0;

	/* 1. Fatal errnos on BOTH Darwin/XNU and host Linux NEVER emit NO_MATCH */
	const int32_t darwin_fatals[] = {
		-kDarwinErrnos.e_inval,
		-kDarwinErrnos.e_notconn,
		-kDarwinErrnos.e_acces,
		-kDarwinErrnos.e_notty,
		-kDarwinErrnos.e_perm,
		-kDarwinErrnos.e_nosys,
		-kDarwinErrnos.e_nodev,
		-kDarwinErrnos.e_badf,
		-kDarwinErrnos.e_nxio,
		-999,
		(-2147483647 - 1),
	};
	for (size_t i = 0; i < sizeof(darwin_fatals) / sizeof(darwin_fatals[0]); i++) {
		faults = 0;
		enum vayu_fp_f45_biod_action a = vayu_fp_f45_biod_classify_ex(
		    darwin_fatals[i], 0u, false, true, &faults, 6u, &kDarwinErrnos);
		CHECK(a == VAYU_FP_F45_BIOD_ABORT_QUIET);
	}

	/* 2. Transient errnos (-EIO, -EBUSY, -ETIMEDOUT, positive 1094..1099):
	 *    6 silent retries -> ABORT_QUIET, ZERO NO_MATCH across 100 consecutive hits! */
	const int32_t transients[] = {
		-kDarwinErrnos.e_io,
		-kDarwinErrnos.e_busy,
		-kDarwinErrnos.e_timedout,
		1094, 1095, 1099,
	};
	for (size_t t = 0; t < sizeof(transients) / sizeof(transients[0]); t++) {
		faults = 0;
		for (uint32_t step = 0; step < 100u; step++) {
			enum vayu_fp_f45_biod_action a = vayu_fp_f45_biod_classify_ex(
			    transients[t], 0u, false, true, &faults, 6u, &kDarwinErrnos);
			CHECK(a != VAYU_FP_F45_BIOD_NO_MATCH);
			if (step < 6u) {
				CHECK(a == VAYU_FP_F45_BIOD_RETRY_SILENT);
			} else {
				CHECK(a == VAYU_FP_F45_BIOD_ABORT_QUIET);
			}
		}
	}

	/* 3. Idle -EAGAIN resets faults and keeps waiting silently */
	faults = 5;
	CHECK(vayu_fp_f45_biod_classify_ex(-kDarwinErrnos.e_again, 0u, false, true, &faults, 6u,
	    &kDarwinErrnos) == VAYU_FP_F45_BIOD_WAIT_AGAIN);
	CHECK(faults == 0u);

	/* 4. -ECANCELED -> CANCELED */
	CHECK(vayu_fp_f45_biod_classify_ex(-kDarwinErrnos.e_canceled, 0u, false, true, &faults, 6u,
	    &kDarwinErrnos) == VAYU_FP_F45_BIOD_CANCELED);

	/* 5. Genuine -ENOENT -> NO_MATCH */
	CHECK(vayu_fp_f45_biod_classify_ex(-kDarwinErrnos.e_noent, 0u, false, true, &faults, 6u,
	    &kDarwinErrnos) == VAYU_FP_F45_BIOD_NO_MATCH);

	/* 6. Valid match vs garbage fid=0 / fid=0xffffffff */
	CHECK(vayu_fp_f45_biod_classify_ex(0, 0u, false, true, &faults, 6u,
	    &kDarwinErrnos) == VAYU_FP_F45_BIOD_ABORT_QUIET);
	CHECK(vayu_fp_f45_biod_classify_ex(0, 0xffffffffu, false, true, &faults, 6u,
	    &kDarwinErrnos) == VAYU_FP_F45_BIOD_ABORT_QUIET);
	CHECK(vayu_fp_f45_biod_classify_ex(0, 1u, false, true, &faults, 6u,
	    &kDarwinErrnos) == VAYU_FP_F45_BIOD_MATCH);

	/* 7. Host platform macro wrapper sanity */
	faults = 0;
	CHECK(vayu_fp_f45_biod_classify(-EINVAL, 0u, false, true, &faults, 6u) == VAYU_FP_F45_BIOD_ABORT_QUIET);
	CHECK(vayu_fp_f45_biod_classify(-ENOENT, 0u, false, true, &faults, 6u) == VAYU_FP_F45_BIOD_NO_MATCH);
	CHECK(vayu_fp_f45_biod_classify(0, 2u, false, true, &faults, 6u) == VAYU_FP_F45_BIOD_MATCH);
}

static void
test_50_cycle_lock_air_wrong_and_real_finger_e2e(void)
{
	struct vayu_fp_f45_irq_sm sm;
	struct vayu_fp_f45_fdt_guard fdt;
	uint32_t false_on_air_or_lock = 0;
	uint32_t wrong_finger_ok = 0;
	uint32_t real_finger_ok = 0;
	uint64_t now_us = 10000000ULL;

	vayu_fp_f45_fdt_init(&fdt);

	for (uint32_t cycle = 0; cycle < 50u; cycle++) {
		uint32_t biod_faults = 0;
		bool clean_idle = false;

		/* Step A: Screen locks via side power button -> IRQ initially HIGH for 3 samples */
		vayu_fp_f45_irq_init(&sm, 2u, 2u, 2u, 5u);
		for (int s = 0; s < 3; s++) {
			enum vayu_fp_f45_irq_action a = vayu_fp_f45_irq_sample(&sm, 1);
			if (a == VAYU_FP_F45_ACT_CAPTURE) false_on_air_or_lock++;
		}
		/* User releases power button -> 200 samples of empty air + periodic 1-sample EMI spikes */
		for (int s = 0; s < 200; s++) {
			int lvl = (s > 5 && (s % 25) == 0) ? 1 : 0; /* 1-sample EMI spike */
			enum vayu_fp_f45_irq_action a = vayu_fp_f45_irq_sample(&sm, lvl);
			if (a == VAYU_FP_F45_ACT_CAPTURE) false_on_air_or_lock++;
			if (sm.state == VAYU_FP_F45_IRQ_ARMED) clean_idle = true;
		}
		CHECK(sm.state == VAYU_FP_F45_IRQ_ARMED);
		CHECK(clean_idle);

		/* Step B: User touches with WRONG finger (sustained HIGH) -> 1 clean NO_MATCH */
		CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_NONE);
		CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_CAPTURE);
		{
			struct vayu_fp_f45_gf_irq_acc acc;
			uint32_t irq_t = 0, fid = 0;
			int32_t ta_rc = 0;
			vayu_fp_f45_gf_acc_init(&acc);
			vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 0, 0, 0);
			vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 0, 0, 1064);
			enum vayu_fp_f45_gf_outcome o = vayu_fp_f45_gf_acc_finalize(&acc, &irq_t, &fid, &ta_rc);
			CHECK(o == VAYU_FP_F45_GF_MISMATCH);
			now_us += 1000000ULL;
			bool accept = vayu_fp_f45_fdt_accept_mismatch(&fdt, now_us, clean_idle, 0u);
			CHECK(accept);
			enum vayu_fp_f45_biod_action ba = vayu_fp_f45_biod_classify_ex(
			    -kDarwinErrnos.e_noent, fid, false, true, &biod_faults, 6u, &kDarwinErrnos);
			if (ba == VAYU_FP_F45_BIOD_NO_MATCH) wrong_finger_ok++;
		}
		/* Mandatory finger lift before next touch */
		vayu_fp_f45_irq_require_lift(&sm);
		CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_DRAIN);
		CHECK(vayu_fp_f45_irq_sample(&sm, 0) == VAYU_FP_F45_ACT_NONE);
		CHECK(vayu_fp_f45_irq_sample(&sm, 0) == VAYU_FP_F45_ACT_NONE);
		CHECK(sm.state == VAYU_FP_F45_IRQ_ARMED);

		/* Step C: User touches with ENROLLED real finger (fid = 1 + (cycle % 5)) -> 100% MATCH! */
		CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_NONE);
		CHECK(vayu_fp_f45_irq_sample(&sm, 1) == VAYU_FP_F45_ACT_CAPTURE);
		{
			struct vayu_fp_f45_gf_irq_acc acc;
			uint32_t expected_fid = 1u + (cycle % 5u);
			uint32_t irq_t = 0, fid = 0;
			int32_t ta_rc = 0;
			vayu_fp_f45_gf_acc_init(&acc);
			vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, 0, 0, 0);
			vayu_fp_f45_gf_acc_feed(&acc, VAYU_FP_F45_GF_IRQ_IMAGE, 1, 1, 0, expected_fid, 0, 0);
			vayu_fp_f45_gf_acc_feed(&acc, 0u, 1, 1, 0, 0, 0, 0); /* CLEAR_IRQ pass */
			enum vayu_fp_f45_gf_outcome o = vayu_fp_f45_gf_acc_finalize(&acc, &irq_t, &fid, &ta_rc);
			CHECK(o == VAYU_FP_F45_GF_MATCH);
			CHECK(fid == expected_fid);
			CHECK(ta_rc == 0);
			enum vayu_fp_f45_biod_action ba = vayu_fp_f45_biod_classify_ex(
			    0, fid, false, true, &biod_faults, 6u, &kDarwinErrnos);
			if (ba == VAYU_FP_F45_BIOD_MATCH) real_finger_ok++;
		}
	}

	CHECK(false_on_air_or_lock == 0u);
	CHECK(wrong_finger_ok == 50u);
	CHECK(real_finger_ok == 50u);
}

int
main(void)
{
	test_boot_args_and_overrides();
	test_bus_garbage_rejection();
	test_irq_air_noise_stuck_and_lift();
	test_gf_irq_accumulator();
	test_fdt_drift_and_late_mount();
	test_biod_no_phantom_classifier();
	test_50_cycle_lock_air_wrong_and_real_finger_e2e();

	printf("test_f45_01_touchid: %u PASS, %u FAIL\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}

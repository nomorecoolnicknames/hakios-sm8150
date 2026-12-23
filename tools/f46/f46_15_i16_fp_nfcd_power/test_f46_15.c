/*
 * test_f46_15.c -- Host C11 ASan+UBSan unit test suite for Round F46-15:
 *   1. Touch ID F45-01 Refinements (R46-01 P0-4 Bugs A, B, C, D)
 *   2. com.apple.nfcd Non-Crash Gate (R46-01 P0-2, vayu_nfc_nodl_loop=1)
 *   3. com.hakios.jbreg Native Plan (R46-01 P1-5, exit(78) fix)
 *   4. vayu_nvt.c Adaptive Idle Backoff & Instant Wake (R46-05 P1-2, vayu_nvt_idle_hz=60)
 *   5. AirDrop f38 Overlay Resolution Helper (R46-01 P1-4)
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "vayu_i16_f46_15_logic.h"

static unsigned g_pass = 0u;
static unsigned g_fail = 0u;

#define CHECK(expr) do { \
	if (expr) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); \
	} \
} while (0)

/* --------------------------------------------------------------------------
 * 1. Touch ID Bug A: Power-button holds (150 ms / 500 ms) vs 2000 ms stuck-HIGH
 *    and NEVER-recal-while-GPIO-HIGH invariant
 * -------------------------------------------------------------------------- */
static void
test_fp_bug_a_power_button_holds(void)
{
	struct vayu_f46_15_fp_hold_sm sm;
	uint64_t t = 1000000ULL; /* 1.0 s */
	unsigned drains = 0u;

	/* Hard invariant: NEVER allow recal while GPIO 120 is HIGH */
	CHECK(!vayu_f46_15_fp_recal_allowed(true, true, 0u, 500u));
	CHECK(!vayu_f46_15_fp_recal_allowed(true, true, 10000u, 500u));
	CHECK(!vayu_f46_15_fp_recal_allowed(false, false, 5000u, 500u));
	CHECK(!vayu_f46_15_fp_recal_allowed(true, false, 499u, 500u));
	CHECK(vayu_f46_15_fp_recal_allowed(true, false, 500u, 500u));
	CHECK(vayu_f46_15_fp_recal_allowed(true, false, 1200u, 0u));

	/* Scenario 1: 150 ms power-button press (15 samples @ 10 ms) */
	vayu_f46_15_fp_hold_init(&sm, 2u, 2u, 2u, 2000u, 500u);
	for (unsigned i = 0u; i <= 15u; i++) {
		enum vayu_f46_15_fp_hold_action act = vayu_f46_15_fp_hold_sample(&sm, 1, t + (uint64_t)i * 10000ULL);
		CHECK(act != VAYU_F46_15_FP_ACT_STUCK_BACKOFF_NO_RECAL);
		CHECK(act != VAYU_F46_15_FP_ACT_CAPTURE);
		CHECK(act != VAYU_F46_15_FP_ACT_DEFERRED_RECAL_AIR);
		if (act == VAYU_F46_15_FP_ACT_DRAIN) {
			drains++;
		}
	}
	CHECK(drains == 2u); /* initial drain @0ms + second drain @150ms */
	CHECK(sm.state == VAYU_F46_15_FP_WAIT_LIFT);
	CHECK(!sm.recal_pending);

	/* Scenario 2: 500 ms power-button hold (50 samples @ 10 ms) */
	vayu_f46_15_fp_hold_init(&sm, 2u, 2u, 2u, 2000u, 500u);
	drains = 0u;
	for (unsigned i = 0u; i <= 50u; i++) {
		enum vayu_f46_15_fp_hold_action act = vayu_f46_15_fp_hold_sample(&sm, 1, t + (uint64_t)i * 10000ULL);
		CHECK(act != VAYU_F46_15_FP_ACT_STUCK_BACKOFF_NO_RECAL);
		CHECK(act != VAYU_F46_15_FP_ACT_CAPTURE);
		CHECK(act != VAYU_F46_15_FP_ACT_DEFERRED_RECAL_AIR);
		if (act == VAYU_F46_15_FP_ACT_DRAIN) {
			drains++;
		}
	}
	CHECK(drains == 2u); /* bounded to max_drains=2 */
	CHECK(sm.state == VAYU_F46_15_FP_WAIT_LIFT);
	CHECK(!sm.recal_pending);

	/* Now user lifts thumb after 500 ms hold -> 2 LOW samples arm sensor */
	uint64_t lift_t = t + 510000ULL;
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 0, lift_t) == VAYU_F46_15_FP_ACT_NONE);
	CHECK(sm.state == VAYU_F46_15_FP_WAIT_LIFT);
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 0, lift_t + 10000ULL) == VAYU_F46_15_FP_ACT_NONE);
	CHECK(sm.state == VAYU_F46_15_FP_ARMED);

	/* Single-sample EMI glitch -> rejected cleanly */
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 1, lift_t + 20000ULL) == VAYU_F46_15_FP_ACT_NONE);
	CHECK(sm.state == VAYU_F46_15_FP_DEBOUNCING);
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 0, lift_t + 22000ULL) == VAYU_F46_15_FP_ACT_NONE);
	CHECK(sm.state == VAYU_F46_15_FP_ARMED);

	/* Genuine debounced rising edge -> CAPTURE exactly once */
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 1, lift_t + 30000ULL) == VAYU_F46_15_FP_ACT_NONE);
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 1, lift_t + 32000ULL) == VAYU_F46_15_FP_ACT_CAPTURE);
	CHECK(sm.state == VAYU_F46_15_FP_TRIGGERED);
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 1, lift_t + 34000ULL) == VAYU_F46_15_FP_ACT_NONE);

	/* Scenario 3: True sustained 2000 ms stuck-HIGH HW fault -> backoff WITHOUT recal while HIGH,
	 * then deferred clean-air recal ONLY after >= 500 ms continuous LOW! */
	vayu_f46_15_fp_hold_init(&sm, 2u, 2u, 2u, 2000u, 500u);
	enum vayu_f46_15_fp_hold_action last_act = VAYU_F46_15_FP_ACT_NONE;
	for (unsigned ms = 0u; ms < 2000u; ms += 10u) {
		last_act = vayu_f46_15_fp_hold_sample(&sm, 1, t + (uint64_t)ms * 1000ULL);
		CHECK(last_act != VAYU_F46_15_FP_ACT_STUCK_BACKOFF_NO_RECAL);
	}
	/* At 2000 ms continuous HIGH -> STUCK_BACKOFF_NO_RECAL, recal_pending=true */
	last_act = vayu_f46_15_fp_hold_sample(&sm, 1, t + 2000000ULL);
	CHECK(last_act == VAYU_F46_15_FP_ACT_STUCK_BACKOFF_NO_RECAL);
	CHECK(sm.state == VAYU_F46_15_FP_STUCK_HIGH);
	CHECK(sm.recal_pending);
	/* Continuing HIGH still returns BACKOFF_NO_RECAL, NEVER recal */
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 1, t + 2100000ULL) == VAYU_F46_15_FP_ACT_STUCK_BACKOFF_NO_RECAL);

	/* Line drops LOW -> must stay continuously LOW for full 500 ms before DEFERRED_RECAL_AIR */
	uint64_t low0 = t + 2200000ULL;
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 0, low0) == VAYU_F46_15_FP_ACT_NONE);
	CHECK(sm.state == VAYU_F46_15_FP_WAIT_LIFT);
	/* At 490 ms LOW -> NOT yet */
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 0, low0 + 490000ULL) == VAYU_F46_15_FP_ACT_NONE);
	CHECK(sm.recal_pending);
	/* Brief touch HIGH at 495 ms resets clean-air timer! */
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 1, low0 + 495000ULL) == VAYU_F46_15_FP_ACT_DRAIN);
	CHECK(sm.recal_pending);
	/* Now genuine 500 ms clean LOW -> triggers DEFERRED_RECAL_AIR cleanly */
	uint64_t low1 = low0 + 520000ULL;
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 0, low1) == VAYU_F46_15_FP_ACT_NONE);
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 0, low1 + 499000ULL) == VAYU_F46_15_FP_ACT_NONE);
	CHECK(vayu_f46_15_fp_hold_sample(&sm, 0, low1 + 500000ULL) == VAYU_F46_15_FP_ACT_DEFERRED_RECAL_AIR);
	CHECK(!sm.recal_pending);
	CHECK(sm.state == VAYU_F46_15_FP_ARMED);
}

/* --------------------------------------------------------------------------
 * 2. Touch ID Bug B: FDT drift-storm detector sustained clean-idle window
 * -------------------------------------------------------------------------- */
static void
test_fp_bug_b_fdt_storm_escalation(void)
{
	struct vayu_f46_15_fp_fdt_guard g;
	uint64_t t = 5000000ULL;

	vayu_f46_15_fp_fdt_init(&g);

	/* Bug B reproducer: 20 ms LOW gap between spurious air-drift IRQs every 120 ms!
	 * Old F45-01 reset rapid_mismatches=1 on every 20 ms LOW so storm_limit=3 was unreachable.
	 * Fixed F46-15 MUST escalate 1 -> 2 -> 3 and suppress phantom -ENOENT on #3! */
	CHECK(vayu_f46_15_fp_fdt_accept_mismatch(&g, t, 20000ULL, 0u) == true);
	CHECK(g.rapid_mismatches == 1u);
	CHECK(!g.recal_needed);

	/* 20 ms clean LOW sample does NOT clear rapid_mismatches */
	CHECK(!vayu_f46_15_fp_fdt_note_clean_low(&g, t + 10000ULL));
	CHECK(!vayu_f46_15_fp_fdt_note_clean_low(&g, t + 30000ULL));
	CHECK(g.rapid_mismatches == 1u);

	/* Second spurious mismatch after 200 ms LOW gap -> escalates to 2 */
	CHECK(vayu_f46_15_fp_fdt_accept_mismatch(&g, t + 250000ULL, 200000ULL, 0u) == true);
	CHECK(g.rapid_mismatches == 2u);
	CHECK(!g.recal_needed);

	/* Third spurious mismatch after 400 ms LOW gap -> escalates to 3 -> STORM DETECTED! */
	CHECK(vayu_f46_15_fp_fdt_accept_mismatch(&g, t + 700000ULL, 400000ULL, 0u) == false);
	CHECK(g.rapid_mismatches == 3u);
	CHECK(g.recal_needed);

	/* Note recalibrated clears storm state and increments recal_count */
	vayu_f46_15_fp_fdt_note_recalibrated(&g);
	CHECK(!g.recal_needed);
	CHECK(g.rapid_mismatches == 0u);
	CHECK(g.recal_count == 1u);

	/* Calm user wrong-finger touches separated by >= 1500 ms clean air idle:
	 * MUST decay rapid_mismatches and accept genuine wrong-finger mismatches! */
	CHECK(vayu_f46_15_fp_fdt_accept_mismatch(&g, t + 1000000ULL, 0ULL, 0u) == true);
	CHECK(g.rapid_mismatches == 1u);
	CHECK(vayu_f46_15_fp_fdt_accept_mismatch(&g, t + 1500000ULL, 400000ULL, 0u) == true);
	CHECK(g.rapid_mismatches == 2u);
	/* 1500 ms continuous clean LOW resets storm counter */
	CHECK(!vayu_f46_15_fp_fdt_note_clean_low(&g, t + 1600000ULL));
	CHECK(!vayu_f46_15_fp_fdt_note_clean_low(&g, t + 3099000ULL));
	CHECK(g.rapid_mismatches == 2u);
	CHECK(vayu_f46_15_fp_fdt_note_clean_low(&g, t + 3100000ULL));
	CHECK(g.rapid_mismatches == 0u);
	/* Next wrong-finger touch after 1600 ms clean idle -> accepted with rapid_mismatches=1 */
	CHECK(vayu_f46_15_fp_fdt_accept_mismatch(&g, t + 3200000ULL, 1600000ULL, 0u) == true);
	CHECK(g.rapid_mismatches == 1u);
	CHECK(!g.recal_needed);

	/* Real match resets storm state immediately */
	CHECK(vayu_f46_15_fp_fdt_accept_mismatch(&g, t + 3400000ULL, 100000ULL, 0u) == true);
	CHECK(g.rapid_mismatches == 2u);
	vayu_f46_15_fp_fdt_note_match(&g);
	CHECK(g.rapid_mismatches == 0u);
	CHECK(!g.recal_needed);

	/* Optional blank-frame energy filter */
	g.min_frame_nonzero = 64u;
	CHECK(vayu_f46_15_fp_fdt_accept_mismatch(&g, t + 4000000ULL, 2000000ULL, 10u) == false);
	CHECK(g.recal_needed);
}

/* --------------------------------------------------------------------------
 * 3. Touch ID Bugs C & D: AUTH_START error propagation + post-lift deadline
 * -------------------------------------------------------------------------- */
static void
test_fp_bugs_c_and_d(void)
{
	int ioctl_rc = 0;
	int auth_res = -EAGAIN;

	/* Bug C: success continues polling */
	CHECK(vayu_f46_15_fp_quality_retry_ok(0, &ioctl_rc, &auth_res) == true);
	CHECK(ioctl_rc == 0);
	CHECK(auth_res == -EAGAIN);

	/* Bug C: positive errno propagated cleanly (never swallowed as 0/-EAGAIN!) */
	CHECK(vayu_f46_15_fp_quality_retry_ok(EIO, &ioctl_rc, &auth_res) == false);
	CHECK(ioctl_rc == EIO);
	CHECK(auth_res == -EIO);

	/* Bug C: negative errno normalized cleanly */
	CHECK(vayu_f46_15_fp_quality_retry_ok(-ETIMEDOUT, &ioctl_rc, &auth_res) == false);
	CHECK(ioctl_rc == ETIMEDOUT);
	CHECK(auth_res == -ETIMEDOUT);

	/* Bug D: deadline computed AFTER 400 ms lift wait preserves full wait_ms budget */
	uint64_t t_entry = 10000000ULL;
	uint64_t t_after_lift = t_entry + 400000ULL;
	uint64_t end_us = vayu_f46_15_fp_compute_auth_deadline(t_after_lift, 5000u);
	CHECK(end_us - t_after_lift == 5000000ULL);
	CHECK(end_us == t_entry + 5400000ULL);

	/* Clamping and overflow safety */
	CHECK(vayu_f46_15_fp_compute_auth_deadline(1000ULL, 9999999u) == 1000ULL + 600000000ULL);
	CHECK(vayu_f46_15_fp_compute_auth_deadline(UINT64_MAX - 500ULL, 5000u) == UINT64_MAX);
}

/* --------------------------------------------------------------------------
 * 4. com.apple.nfcd Non-Crash Gate (R46-01 P0-2, vayu_nfc_nodl_loop=1)
 * -------------------------------------------------------------------------- */
static void
test_nfcd_nodl_loop_gate(void)
{
	struct vayu_f46_15_nfcd_gate g;
	uint64_t t = 2000000ULL;

	/* Default OFF (vayu_nfc_nodl_loop=0): exact legacy behavior */
	vayu_f46_15_nfcd_gate_init(&g);
	CHECK(vayu_f46_15_nfcd_fwver_payload_len(1u, 0u) == 0x0bu);
	CHECK(vayu_f46_15_nfcd_fwver_payload_len(2u, 0u) == 0x0eu);
	for (unsigned i = 0u; i < 6u; i++) {
		CHECK(vayu_f46_15_nfcd_on_dl_request(&g, t + (uint64_t)i * 10000000ULL, 0u)
		    == VAYU_F46_15_NFCD_DL_REFUSE_LOG);
	}
	CHECK(!g.quiesced);
	CHECK(!vayu_f46_15_nfcd_should_park_exit(&g, 1, t + 50000000ULL, 0u));

	/* Opt-in ON (vayu_nfc_nodl_loop=1): fixes fwver length, stops 33x log spam & exit(1) loop */
	vayu_f46_15_nfcd_gate_init(&g);
	CHECK(vayu_f46_15_nfcd_fwver_payload_len(1u, 1u) == 0x0eu);
	CHECK(vayu_f46_15_nfcd_on_dl_request(&g, t + 0ULL, 1u) == VAYU_F46_15_NFCD_DL_REFUSE_LOG);
	CHECK(vayu_f46_15_nfcd_on_dl_request(&g, t + 10000000ULL, 1u) == VAYU_F46_15_NFCD_DL_REFUSE_LOG);
	CHECK(!g.quiesced);
	/* 3rd refusal within 60 s -> enters quiesce with 1 summary log */
	CHECK(vayu_f46_15_nfcd_on_dl_request(&g, t + 20000000ULL, 1u) == VAYU_F46_15_NFCD_DL_REFUSE_QUIESCE_LOG);
	CHECK(g.quiesced);
	/* Refusals 4..36 -> SILENT refusal (zero log spam, PN553 download ALWAYS refused!) */
	for (unsigned i = 3u; i < 36u; i++) {
		CHECK(vayu_f46_15_nfcd_on_dl_request(&g, t + (uint64_t)i * 10000000ULL, 1u)
		    == VAYU_F46_15_NFCD_DL_REFUSE_SILENT);
	}
	CHECK(g.logs_emitted == 3u);
	CHECK(g.dl_refusals_total == 36u);

	/* Userland libnfcrestore exit() park gate */
	struct vayu_f46_15_nfcd_gate ug;
	vayu_f46_15_nfcd_gate_init(&ug);
	/* No refusal yet -> never mask unrelated crash */
	CHECK(!vayu_f46_15_nfcd_should_park_exit(&ug, 1, t, 1u));
	/* Refusal observed -> exit(1) within 30 s parks cleanly! */
	vayu_f46_15_nfcd_note_dl_refused(&ug, t);
	CHECK(vayu_f46_15_nfcd_should_park_exit(&ug, 1, t + 500000ULL, 1u));
	/* Clean exit(0) is NEVER parked */
	CHECK(!vayu_f46_15_nfcd_should_park_exit(&ug, 0, t + 500000ULL, 1u));
	/* Disabled opt-in -> NEVER parked */
	CHECK(!vayu_f46_15_nfcd_should_park_exit(&ug, 1, t + 500000ULL, 0u));
	/* Stale refusal (> 30 s ago) -> not parked */
	CHECK(!vayu_f46_15_nfcd_should_park_exit(&ug, 1, t + 31000000ULL, 1u));
}

/* --------------------------------------------------------------------------
 * 5. com.hakios.jbreg Native Plan (R46-01 P1-5)
 * -------------------------------------------------------------------------- */
static void
test_jbreg_plan(void)
{
	struct vayu_f46_15_jbreg_plan p;

	/* Without /var/jb prefix: still writes HakiosMetal.clients & runs ls_rebuild, exit 0 (never 78!) */
	vayu_f46_15_jbreg_plan_build(false, false, true, &p);
	CHECK(p.write_metal_clients);
	CHECK(!p.run_uicache);
	CHECK(p.run_ls_rebuild);
	CHECK(p.exit_code == 0);

	/* With /var/jb prefix + apps + uicache */
	vayu_f46_15_jbreg_plan_build(true, true, true, &p);
	CHECK(p.write_metal_clients);
	CHECK(p.run_uicache);
	CHECK(p.run_ls_rebuild);
	CHECK(p.exit_code == 0);

	/* Apps dir present, uicache missing -> skip uicache cleanly, exit 0 */
	vayu_f46_15_jbreg_plan_build(true, false, false, &p);
	CHECK(p.write_metal_clients);
	CHECK(!p.run_uicache);
	CHECK(!p.run_ls_rebuild);
	CHECK(p.exit_code == 0);
}

/* --------------------------------------------------------------------------
 * 6. vayu_nvt.c Adaptive Idle Backoff & Instant Wake (R46-05 P1-2)
 * -------------------------------------------------------------------------- */
static void
test_nvt_adaptive_idle_backoff(void)
{
	struct vayu_f46_15_nvt_idle sm;
	bool snap = false;
	uint64_t t = 1000000ULL;

	/* Default 0 -> disabled (100% legacy 240 Hz) */
	vayu_f46_15_nvt_idle_init(&sm, 240u, 0u, 500u, 1000u);
	CHECK(!sm.enabled);
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t, 0u, false, false, 0u, &snap) == 240u);
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t + 5000000ULL, 0u, false, false, 0u, &snap) == 240u);
	CHECK(!snap);

	/* Invalid out-of-range values -> safely disabled */
	vayu_f46_15_nvt_idle_init(&sm, 240u, 10u, 500u, 1000u);
	CHECK(!sm.enabled);
	vayu_f46_15_nvt_idle_init(&sm, 240u, 240u, 500u, 1000u);
	CHECK(!sm.enabled);

	/* Opt-in vayu_nvt_idle_hz=60: 240 -> 120 @500ms -> 60 @1000ms -> INSTANT wake to 240! */
	vayu_f46_15_nvt_idle_init(&sm, 240u, 60u, 500u, 1000u);
	CHECK(sm.enabled);
	CHECK(sm.active_hz == 240u);
	CHECK(sm.mid_hz == 120u);
	CHECK(sm.idle_hz == 60u);

	/* Start idle at t */
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t, 0u, false, false, 0u, &snap) == 240u);
	CHECK(!snap);
	/* 499 ms idle -> still 240 Hz */
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t + 499000ULL, 0u, false, false, 0u, &snap) == 240u);
	CHECK(sm.backoff_count == 0u);
	/* 500 ms idle -> smooth step down to 120 Hz */
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t + 500000ULL, 0u, false, false, 0u, &snap) == 120u);
	CHECK(sm.backoff_count == 1u);
	CHECK(!snap);
	/* 999 ms idle -> still 120 Hz */
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t + 999000ULL, 0u, false, false, 0u, &snap) == 120u);
	/* 1000 ms idle -> smooth step down to 60 Hz (4x idle CPU reduction!) */
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t + 1000000ULL, 0u, false, false, 0u, &snap) == 60u);
	CHECK(sm.backoff_count == 2u);
	CHECK(!snap);

	/* First touch contact -> INSTANT snap to 240 Hz with snap_wake=true! */
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t + 1016666ULL, 1u, false, false, 0u, &snap) == 240u);
	CHECK(snap);
	CHECK(sm.wake_count == 1u);

	/* Sustained touch -> stays 240 Hz, snap=false */
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t + 1020833ULL, 1u, true, false, 0u, &snap) == 240u);
	CHECK(!snap);

	/* Lift -> idle 1000 ms -> 60 Hz -> wake via fresh_report! */
	uint64_t t2 = t + 2000000ULL;
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t2, 0u, false, false, 0u, &snap) == 240u);
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t2 + 1000000ULL, 0u, false, false, 0u, &snap) == 60u);
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t2 + 1010000ULL, 0u, true, false, 0u, &snap) == 240u);
	CHECK(snap);
	CHECK(sm.wake_count == 2u);

	/* Lift -> idle 1000 ms -> 60 Hz -> wake via hardware IRQ! */
	uint64_t t3 = t2 + 2000000ULL;
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t3, 0u, false, false, 0u, &snap) == 240u);
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t3 + 1000000ULL, 0u, false, false, 0u, &snap) == 60u);
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t3 + 1005000ULL, 0u, false, true, 0u, &snap) == 240u);
	CHECK(snap);
	CHECK(sm.wake_count == 3u);

	/* Display-off touch_off_hz=5 ALWAYS takes precedence */
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t3 + 1010000ULL, 1u, true, true, 5u, &snap) == 5u);
	CHECK(!snap);

	/* opt_idle_hz=120 -> single step 240 -> 120 @500ms */
	vayu_f46_15_nvt_idle_init(&sm, 240u, 120u, 500u, 1000u);
	CHECK(sm.enabled && sm.mid_hz == 120u && sm.idle_hz == 120u);
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t, 0u, false, false, 0u, &snap) == 240u);
	CHECK(vayu_f46_15_nvt_idle_step(&sm, t + 500000ULL, 0u, false, false, 0u, &snap) == 120u);
}

/* --------------------------------------------------------------------------
 * 7. AirDrop f38 Overlay Resolution & NULL Pointer Defensive Tests
 * -------------------------------------------------------------------------- */
static void
test_airdrop_and_null_guards(void)
{
	CHECK(!vayu_f46_15_airdrop_overlay_enabled(false, 0u, false, 0u));
	CHECK(vayu_f46_15_airdrop_overlay_enabled(true, 1u, false, 0u));
	CHECK(!vayu_f46_15_airdrop_overlay_enabled(true, 1u, true, 0u));
	CHECK(vayu_f46_15_airdrop_overlay_enabled(true, 0u, true, 1u));

	/* NULL defensive checks */
	vayu_f46_15_fp_hold_init(NULL, 2u, 2u, 2u, 2000u, 500u);
	vayu_f46_15_fp_hold_require_lift(NULL);
	CHECK(vayu_f46_15_fp_hold_sample(NULL, 1, 1000ULL) == VAYU_F46_15_FP_ACT_NONE);
	vayu_f46_15_fp_fdt_init(NULL);
	CHECK(!vayu_f46_15_fp_fdt_note_clean_low(NULL, 1000ULL));
	vayu_f46_15_fp_fdt_note_match(NULL);
	vayu_f46_15_fp_fdt_note_recalibrated(NULL);
	CHECK(vayu_f46_15_fp_fdt_accept_mismatch(NULL, 1000ULL, 0ULL, 0u) == true);
	CHECK(vayu_f46_15_fp_quality_retry_ok(EIO, NULL, NULL) == false);
	vayu_f46_15_nfcd_gate_init(NULL);
	CHECK(vayu_f46_15_nfcd_on_dl_request(NULL, 1000ULL, 1u) == VAYU_F46_15_NFCD_DL_REFUSE_LOG);
	vayu_f46_15_nfcd_note_dl_refused(NULL, 1000ULL);
	CHECK(!vayu_f46_15_nfcd_should_park_exit(NULL, 1, 1000ULL, 1u));
	vayu_f46_15_jbreg_plan_build(true, true, true, NULL);
	vayu_f46_15_nvt_idle_init(NULL, 240u, 60u, 500u, 1000u);
	CHECK(vayu_f46_15_nvt_idle_step(NULL, 1000ULL, 0u, false, false, 0u, NULL) == 240u);
}

int
main(void)
{
	test_fp_bug_a_power_button_holds();
	test_fp_bug_b_fdt_storm_escalation();
	test_fp_bugs_c_and_d();
	test_nfcd_nodl_loop_gate();
	test_jbreg_plan();
	test_nvt_adaptive_idle_backoff();
	test_airdrop_and_null_guards();

	printf("test_f46_15: %u passed, %u failed\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}

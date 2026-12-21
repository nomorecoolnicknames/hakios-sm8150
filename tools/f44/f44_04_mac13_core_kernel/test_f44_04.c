/*
 * test_f44_04.c -- C11 ASan+UBSan host test suite for Round F44-04
 * (vayu_mac13_core_f44_logic.h: SDP Hold CPU Unlock + BT 'BluT' Heartbeat +
 *  Battery deci-Kelvin / TimeRemaining / BatteryData health calculations).
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_mac13_core_f44_logic.h"

static int g_passed = 0;
static int g_failed = 0;

#define EXPECT(cond, msg)                                                      \
	do {                                                                   \
		if (cond) {                                                    \
			g_passed++;                                            \
		} else {                                                       \
			g_failed++;                                            \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__,        \
			    __LINE__, (msg));                                  \
		}                                                              \
	} while (0)

/* ============================================================================
 * Group 1: SDP Hold CPU Unlock Policy (bsd/dev/vayu_cpufreq.c)
 * ============================================================================ */

static void
test_sdp_legacy_defaults(void)
{
	vayu_sdp_input_t in = {
		.sdp_on = true,
		.sdp_below = VAYU_SDP_BELOW_DEFAULT,
		.sdp_icl_lift = false,
		.held = false,
		.plugged = true,
		.sdp = true,
		.percent = 4u,
		.icl_valid = true,
		.icl_ma = 900u,
		.vbat_valid = true,
		.vbat_mv = 3700u,
	};

	/* Default sdp_icl_lift=0 MUST preserve legacy behavior: 4% < 50% holds even if ICL=900mA */
	vayu_sdp_result_t r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == true, "legacy default holds at 4% < 50%");
	EXPECT(r.reason == VAYU_SDP_REASON_LEGACY_HOLD, "legacy default reason");

	/* Hysteresis band 50..54% stays held */
	in.held = true;
	in.percent = 54u;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == true, "legacy hysteresis holds at 54%");

	/* Releases at 55% (sdp_below + 5) */
	in.percent = 55u;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == false, "legacy releases at 55%");
	EXPECT(r.reason == VAYU_SDP_REASON_LEGACY_RELEASE, "legacy release reason");

	/* Unplugged or DCP releases immediately */
	in.held = true;
	in.percent = 4u;
	in.sdp = false;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == false, "non-SDP (DCP/CDP/PD) never holds");
	EXPECT(r.reason == VAYU_SDP_REASON_UNPLUGGED_OR_NON_SDP, "non-SDP reason");

	/* vayu_sdp_slow=0 disables hold completely */
	in.sdp = true;
	in.sdp_on = false;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == false, "vayu_sdp_slow=0 disables hold");
	EXPECT(r.reason == VAYU_SDP_REASON_DISABLED, "disabled reason");

	/* Clamp sdp_below > 95 -> 95 */
	EXPECT(vayu_sdp_clamp_below(200u) == 95u, "sdp_below clamps to 95");
	EXPECT(vayu_sdp_clamp_below(10u) == 10u, "sdp_below keeps 10");
	EXPECT(vayu_sdp_clamp_below(0u) == 0u, "sdp_below allows 0");
}

static void
test_sdp_below_tuning_and_icl_lift(void)
{
	/* Decode SPMI registers: 0x12 -> 900 mA, 0x0a -> 500 mA */
	EXPECT(vayu_sdp_decode_icl_ma(0x0au) == 500u, "ICL 0x0a == 500 mA");
	EXPECT(vayu_sdp_decode_icl_ma(0x12u) == 900u, "ICL 0x12 == 900 mA");

	/* Decode PM8150B FG VBAT: 30024 * 122070 / 1e6 == 3665 mV */
	uint32_t mv = 0u;
	EXPECT(vayu_sdp_decode_vbat_mv(30024u, &mv) && mv == 3665u, "FG VBAT 30024 -> 3665 mV");
	EXPECT(!vayu_sdp_decode_vbat_mv(0u, &mv) && mv == 0u, "FG VBAT 0 rejected");
	EXPECT(!vayu_sdp_decode_vbat_mv(65535u, &mv) && mv == 0u, "FG VBAT 65535 (>5000mV) rejected");

	/* Live mac13-f43 boot scenario: 4% SOC, sdp_below=10, sdp_icl_lift=1 */
	vayu_sdp_input_t in = {
		.sdp_on = true,
		.sdp_below = 10u,
		.sdp_icl_lift = true,
		.held = false,
		.plugged = true,
		.sdp = true,
		.percent = 4u,
		.icl_valid = true,
		.icl_ma = 500u,
		.vbat_valid = true,
		.vbat_mv = 3665u,
	};

	/* Before vayu_chg raises ICL: 500 mA + 4% < 10% -> holds */
	vayu_sdp_result_t r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == true, "holds while ICL is still 500 mA and 4% < 10%");

	/* vayu_chg raises ICL to 900 mA with VBAT 3665 mV >= 3600 mV -> LIFTS hold! */
	in.held = true;
	in.icl_ma = 900u;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == false, "ICL=900 mA + VBAT=3665 mV lifts SDP hold");
	EXPECT(r.reason == VAYU_SDP_REASON_ICL_LIFT, "ICL lift reason");

	/* Verify effective_level allows cpufreq_busy_floor=1500 (level 0, NOT forced to 2) */
	EXPECT(vayu_sdp_effective_level(0u, 0u, r.next_hold, false) == 0u,
	    "lifted SDP hold yields effective_level 0 for busy_floor=1500");

	/* Thermal throttle (vayu_thermal_hot=80 -> level 1, 90 -> level 2) STILL enforced! */
	EXPECT(vayu_sdp_effective_level(1u, 0u, r.next_hold, false) == 1u,
	    "thermal level 1 still enforced when SDP hold lifted");
	EXPECT(vayu_sdp_effective_level(2u, 0u, r.next_hold, false) == 2u,
	    "thermal level 2 still enforced when SDP hold lifted");
	EXPECT(vayu_sdp_effective_level(0u, 0u, r.next_hold, true) == 2u,
	    "screen_hold still enforced when SDP hold lifted");

	/* Hysteresis band [3500, 3599] mV while already lifted: does NOT chatter */
	in.held = false;
	in.vbat_mv = 3550u;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == false, "3550 mV transient sag stays lifted (no chatter)");

	/* Emergency low-battery guard: VBAT < 3500 mV FORCES hold even with ICL=900 mA and 80% SOC! */
	in.percent = 80u;
	in.vbat_mv = 3499u;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == true, "VBAT 3499 mV triggers emergency low-battery hold");
	EXPECT(r.reason == VAYU_SDP_REASON_EMERG_LOW_VBAT, "emergency VBAT reason");
	EXPECT(vayu_sdp_effective_level(0u, 0u, r.next_hold, false) == 2u,
	    "emergency low-battery hold forces effective_level 2");

	/* Recovery from emergency hold: 3550 mV stays held (if SOC < sdp_below+5), 3600 mV lifts */
	in.held = true;
	in.percent = 4u;
	in.vbat_mv = 3550u;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == true, "recovery stays held at 3550 mV (< 3600 mV)");
	in.vbat_mv = 3600u;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == false, "recovery lifts cleanly at 3600 mV");

	/* vayu_sdp_below=1 at 4% SOC does not hold even at 500 mA ICL (unless VBAT < 3500 mV) */
	in.held = false;
	in.sdp_below = 1u;
	in.icl_ma = 500u;
	in.vbat_mv = 3665u;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == false, "vayu_sdp_below=1 does not hold at 4%");
	in.vbat_mv = 3450u;
	r = vayu_sdp_hold_eval(&in);
	EXPECT(r.next_hold == true, "vayu_sdp_below=1 + icl_lift=1 still enforces < 3500 mV guard");
}

/* ============================================================================
 * Group 2: Bluetooth 'BluT' Heartbeat State Machine (iokit/Kernel/vayu.bt.dt.cpp)
 * ============================================================================ */

static void
test_bt_hb_disabled_default(void)
{
	vayu_bt_hb_state_t st;
	uint32_t slot = 99u;
	bool arm = true, cancel = true;

	vayu_bt_hb_init(&st, VAYU_BT_HB_MODE_OFF, 0u);
	EXPECT(st.period_ms == 30000u, "default heartbeat period is 30000 ms");

	uint64_t old = vayu_bt_hb_register(&st, 0x1001ULL, VAYU_BT_NOTIFY_TYPE_BLUT,
	    0x4e4c6995ULL, &slot, &arm, &cancel);
	EXPECT(old == 0u && slot == 0u, "BluT registered in slot 0");
	EXPECT(!arm && !cancel && !st.timer_armed, "mode=0 never arms timer");

	vayu_bt_hb_tick_plan_t plan = vayu_bt_hb_prepare_tick(&st);
	EXPECT(!plan.should_send, "mode=0 never sends");

	uint32_t rel = vayu_bt_hb_teardown(&st, true);
	EXPECT(rel == 1u && st.ports_acquired == st.ports_released, "mode=0 exact 1:1 port release");
}

static void
test_bt_hb_lifecycle_and_modes(void)
{
	vayu_bt_hb_state_t st;
	uint32_t slot = 99u;
	bool arm = false, cancel = false;

	/* Period clamping */
	EXPECT(vayu_bt_hb_clamp_period_ms(0u) == 30000u, "0 -> default 30000 ms");
	EXPECT(vayu_bt_hb_clamp_period_ms(100u) == 1000u, "100 -> clamped 1000 ms");
	EXPECT(vayu_bt_hb_clamp_period_ms(120000u) == 60000u, "120000 -> clamped 60000 ms");
	EXPECT(vayu_bt_hb_clamp_period_ms(25000u) == 25000u, "25000 kept");

	/* Mode 1 (IODataQueue / msgh_id=0) */
	vayu_bt_hb_init(&st, VAYU_BT_HB_MODE_DATAQUEUE, 30000u);

	/* Register unrelated type 0 first: must NOT arm heartbeat */
	uint64_t old = vayu_bt_hb_register(&st, 0x2000ULL, 0u, 0x1111ULL, &slot, &arm, &cancel);
	EXPECT(old == 0u && slot == 0u && !arm && !st.timer_armed, "non-BluT type does not arm hb");

	/* Register 'BluT' (0x426c7554) in slot 1: MUST arm timer */
	old = vayu_bt_hb_register(&st, 0x2001ULL, VAYU_BT_NOTIFY_TYPE_BLUT, 0x4e4c6995ULL, &slot, &arm, &cancel);
	EXPECT(old == 0u && slot == 1u && arm && !cancel && st.timer_armed, "BluT arms 30s timer");

	/* Simulate 20 ticks (600 seconds = 5x past 120s BT_RESTART watchdog!) */
	for (uint32_t i = 0; i < 20u; i++) {
		vayu_bt_hb_tick_plan_t plan = vayu_bt_hb_prepare_tick(&st);
		EXPECT(plan.should_send && plan.target_port == 0x2001ULL && plan.msgh_id == 0u &&
		    plan.period_ms == 30000u, "tick plan valid for mode 1");
		vayu_bt_send_status_t status = (i == 5u) ? VAYU_BT_SEND_TIMED_OUT : VAYU_BT_SEND_OK;
		bool rearm = vayu_bt_hb_finish_tick(&st, status);
		EXPECT(rearm && st.timer_armed, "OK/TIMED_OUT keeps heartbeat armed");
	}
	EXPECT(st.sent_count == 20u && st.consec_errs == 0u, "20 heartbeats delivered cleanly");

	/* Replace 'BluT' port: returns old port for release, keeps timer armed on new port */
	old = vayu_bt_hb_register(&st, 0x2002ULL, VAYU_BT_NOTIFY_TYPE_BLUT, 0x4e4c6a96ULL, &slot, &arm, &cancel);
	EXPECT(old == 0x2001ULL && slot == 1u && arm, "port replacement returns old right and rearms");
	vayu_bt_hb_tick_plan_t plan = vayu_bt_hb_prepare_tick(&st);
	EXPECT(plan.should_send && plan.target_port == 0x2002ULL && plan.target_refcon == 0x4e4c6a96ULL,
	    "next tick targets replaced port");

	/* Unregister 'BluT' with port=0: returns old port, cancels timer */
	old = vayu_bt_hb_register(&st, 0u, VAYU_BT_NOTIFY_TYPE_BLUT, 0u, &slot, &arm, &cancel);
	EXPECT(old == 0x2002ULL && !arm && cancel && !st.timer_armed, "NULL port cancels timer");
	plan = vayu_bt_hb_prepare_tick(&st);
	EXPECT(!plan.should_send, "no send after BluT unregistered");

	/* Re-register and test idempotent stop() -> clientClose() -> free() teardown */
	old = vayu_bt_hb_register(&st, 0x2003ULL, VAYU_BT_NOTIFY_TYPE_BLUT, 0x4e4c6b6aULL, &slot, &arm, &cancel);
	EXPECT(old == 0u && arm, "re-register BluT succeeds");
	EXPECT(vayu_bt_hb_teardown(&st, false) == 0u, "stop() tears down timer without dropping ports yet");
	EXPECT(!st.timer_armed && st.closing, "stop() sets closing & disarms timer");
	EXPECT(!vayu_bt_hb_prepare_tick(&st).should_send, "tick after stop() is no-op");
	EXPECT(vayu_bt_hb_teardown(&st, true) == 2u, "clientClose() releases both remaining ports (0x2000 & 0x2003)");
	EXPECT(vayu_bt_hb_teardown(&st, true) == 0u, "free() teardown is idempotent (0 double-releases)");
	EXPECT(st.ports_acquired == st.ports_released && st.ports_acquired == 4u,
	    "exact 1:1 port acquire/release balance (4 == 4)");
}

static void
test_bt_hb_error_bounding_and_alt_modes(void)
{
	vayu_bt_hb_state_t st;
	bool arm = false, cancel = false;

	/* Mode 2: msgh_id == 'BluT' (0x426c7554) + immediate stop on INVALID_DEST */
	vayu_bt_hb_init(&st, VAYU_BT_HB_MODE_BLUT_ID, 30000u);
	(void)vayu_bt_hb_register(&st, 0x3001ULL, VAYU_BT_NOTIFY_TYPE_BLUT, 0xabcULL, NULL, &arm, &cancel);
	vayu_bt_hb_tick_plan_t plan = vayu_bt_hb_prepare_tick(&st);
	EXPECT(plan.should_send && plan.msgh_id == VAYU_BT_NOTIFY_TYPE_BLUT, "mode 2 uses msgh_id 'BluT'");
	EXPECT(!vayu_bt_hb_finish_tick(&st, VAYU_BT_SEND_INVALID_DEST), "INVALID_DEST stops immediately");
	EXPECT(!st.timer_armed, "timer disarmed on dead port");

	/* Mode 3: msgh_id == kOSNotificationMessageID (53) + bounded 8 consecutive fatal errors */
	vayu_bt_hb_init(&st, VAYU_BT_HB_MODE_OSNOTIFY, 15000u);
	(void)vayu_bt_hb_register(&st, 0x4001ULL, VAYU_BT_NOTIFY_TYPE_BLUT, 0xdefULL, NULL, &arm, &cancel);
	plan = vayu_bt_hb_prepare_tick(&st);
	EXPECT(plan.should_send && plan.msgh_id == 53u && plan.period_ms == 15000u,
	    "mode 3 uses kOSNotificationMessageID (53)");
	for (uint32_t i = 0; i < VAYU_BT_HB_MAX_CONSEC_ERRS - 1u; i++) {
		EXPECT(vayu_bt_hb_finish_tick(&st, VAYU_BT_SEND_OTHER_ERR), "bounded retry before cap");
	}
	EXPECT(!vayu_bt_hb_finish_tick(&st, VAYU_BT_SEND_OTHER_ERR), "stops at VAYU_BT_HB_MAX_CONSEC_ERRS (8)");
	EXPECT(!st.timer_armed && st.consec_errs == 8u, "timer disarmed after 8 consecutive errors");
	(void)vayu_bt_hb_teardown(&st, true);
	EXPECT(st.ports_acquired == st.ports_released, "mode 3 exact port balance");
}

/* ============================================================================
 * Group 3: Battery Temperature (deci-K), TimeRemaining & Health
 * ============================================================================ */

static void
test_battery_temp_and_time_and_health(void)
{
	/* Temperature: centi-C -> deci-Kelvin */
	EXPECT(vayu_batt_temp_centic_to_dk(3300) == 3061, "33.00 C (3300) -> 3061 deci-K");
	EXPECT(vayu_batt_temp_centic_to_dk(0) == 2731, "0.00 C -> 2731 deci-K");
	EXPECT(vayu_batt_temp_centic_to_dk(-1000) == 2631, "-10.00 C -> 2631 deci-K");
	EXPECT(vayu_batt_temp_centic_to_dk(4500) == 3181, "45.00 C -> 3181 deci-K");
	EXPECT(vayu_batt_temp_centic_to_dk(-27300) == 2981, "-273 C unknown sentinel -> 2981 fallback");
	EXPECT(vayu_batt_temp_centic_to_dk(20000) == 2981, "200 C bogus -> 2981 fallback");

	/* Live mac13-f43 charging at 4%, 5160 mAh design, +158 mA -> ~1881 min (NOT Time:0!) */
	vayu_batt_times_t t = vayu_batt_calc_times(4, true, 1, 158000, 0, 0, 0);
	EXPECT(t.time_remaining_min == 1881, "4% @ +158 mA charging -> 1881 min");
	EXPECT(t.avg_time_to_full == 1881u, "AvgTimeToFull == 1881");
	EXPECT(t.avg_time_to_empty == 65535u, "AvgTimeToEmpty == 65535 while charging");

	/* Live mac13-f43 boot t=0s: plugged in, charging status 1, net drain -6 mA -> unknown (-1), NOT Time:0 */
	t = vayu_batt_calc_times(4, true, 1, -6000, 0, 0, 0);
	EXPECT(t.time_remaining_min == -1, "charging with net drain -> TimeRemaining -1");
	EXPECT(t.avg_time_to_full == 65535u && t.avg_time_to_empty == 65535u, "indeterminate -> 65535");

	/* Fully charged on AC */
	t = vayu_batt_calc_times(100, true, 4, 0, 5160000, 5160000, 5160000);
	EXPECT(t.time_remaining_min == 0 && t.avg_time_to_full == 0u && t.avg_time_to_empty == 65535u,
	    "fully charged -> TimeRemaining 0, AvgTimeToFull 0, AvgTimeToEmpty 65535");

	/* Discharging at 50% (2580 mAh), -500 mA -> 310 min */
	t = vayu_batt_calc_times(50, false, 2, -500000, 2580000, 5160000, 5160000);
	EXPECT(t.time_remaining_min == 310, "50% @ -500 mA discharging -> 310 min");
	EXPECT(t.avg_time_to_empty == 310u && t.avg_time_to_full == 65535u,
	    "AvgTimeToEmpty == 310, AvgTimeToFull == 65535");

	/* Tiny current inside 10 mA deadband -> -1 (no division explosion) */
	t = vayu_batt_calc_times(50, false, 2, -5000, 2580000, 5160000, 5160000);
	EXPECT(t.time_remaining_min == -1 && t.avg_time_to_empty == 65535u, "deadband < 10 mA -> unknown");

	/* Very small charging current 10 mA on 4953.6 mAh -> capped at 14400 min (no overflow) */
	t = vayu_batt_calc_times(4, true, 1, 10000, 0, 5160000, 5160000);
	EXPECT(t.time_remaining_min == 14400 && t.avg_time_to_full == 14400u, "capped at 14400 min");

	/* Nearly full 99% fast charging at +3000 mA -> minimum 1 min (not 0) */
	t = vayu_batt_calc_times(99, true, 1, 3000000, 5159000, 5160000, 5160000);
	EXPECT(t.time_remaining_min == 1 && t.avg_time_to_full == 1u, "non-zero remaining clamps min 1");

	/* Health condition strings */
	EXPECT(strcmp(vayu_batt_health_condition(5160u, 5160u, 0u), "Normal") == 0, "100% health -> Normal");
	EXPECT(strcmp(vayu_batt_health_condition(4128u, 5160u, 0u), "Normal") == 0, "80% boundary -> Normal");
	EXPECT(strcmp(vayu_batt_health_condition(4127u, 5160u, 0u), "Check Battery") == 0, "<80% -> Check Battery");
	EXPECT(strcmp(vayu_batt_health_condition(5160u, 5160u, 1u), "Permanent Failure") == 0,
	    "perm failure -> Permanent Failure");
}

int
main(void)
{
	test_sdp_legacy_defaults();
	test_sdp_below_tuning_and_icl_lift();
	test_bt_hb_disabled_default();
	test_bt_hb_lifecycle_and_modes();
	test_bt_hb_error_bounding_and_alt_modes();
	test_battery_temp_and_time_and_health();

	printf("test_f44_04: %d passed, %d failed\n", g_passed, g_failed);
	return g_failed == 0 ? 0 : 1;
}

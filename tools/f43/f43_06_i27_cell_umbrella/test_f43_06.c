/*
 * test_f43_06.c — Thorough C11 ASan + UBSan host test suite for Track F43-06
 * (iOS 27 Cmdline Umbrella + Cellular LTE / IPA flt_lift / SMS / Voice / en0-Safe Failover).
 *
 * Build & run:
 *   cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -I. -I/home/vlad/brawl2/f42-work/f42_03_i16_cell_hotspot_voice \
 *      -I/home/vlad/brawl2/f39-work/m06_i27_hw_parity \
 *      test_f43_06.c -o test_f43_06 && ./test_f43_06
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_i27_f43_umbrella.h"
#include "vayu_f42_03_logic.h"
#include "vayu_i27_cell_wda_f39.h"

static unsigned g_pass = 0U;
static unsigned g_fail = 0U;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

/* --------------------------------------------------------------------------
 * 1. Cmdline Umbrella Activation & Default-OFF Safety
 * -------------------------------------------------------------------------- */
static void
test_umbrella_defaults_and_gates(void)
{
	struct vayu_i27_f43_flags f;

	/* Empty / NULL cmdline: everything strictly OFF, WDA default QMAP (5) */
	vayu_i27_f43_resolve_cmdline(NULL, &f);
	CHECK(!f.vayu27 && !f.cell27 && !f.i27_f43 && !f.cell27_data, "NULL cmdline: all gates OFF");
	CHECK(!f.bt_ble_fix && !f.bt_ssp_fix && !f.bt_airpods && f.bt_adv_bridge == 0U, "NULL: BT flags OFF");
	CHECK(f.venus_vt == 0U && !f.venus_regs && !f.prefs27_f41 && !f.wallpaper27_f41 && !f.sleep_f41,
	    "NULL: Venus/UI/sleep flags OFF");
	CHECK(!f.ipa && !f.ipa_data && !f.wds && !f.wds_default && !f.ipa_filter_accept &&
	    !f.ipa_qmi_vendor_acks && !f.ipa_flt_lift && !f.cell_failover, "NULL: cell data flags OFF");
	CHECK(f.wda_dl_agg == 5U && !f.wda_norm && !f.rx_mru_floor_1500, "NULL: WDA QMAP=5, MRU floor OFF");

	/* Without vayu27=1, umbrellas NEVER activate */
	vayu_i27_f43_resolve_cmdline("vayu_i27_f43=1 vayu_cell27=1 vayu_cell27_data=1", &f);
	CHECK(!f.vayu27 && !f.i27_f43 && !f.cell27_data, "umbrellas stay OFF without vayu27=1");
	CHECK(!f.bt_ble_fix && !f.sleep_f41 && !f.ipa && !f.wds, "implied flags stay OFF without vayu27=1");

	/* vayu_cell27_data=1 WITHOUT vayu_cell27=1 MUST stay OFF! */
	vayu_i27_f43_resolve_cmdline("vayu27=1 vayu_cell27_data=1", &f);
	CHECK(f.vayu27 && !f.cell27 && !f.cell27_data, "cell27_data requires vayu_cell27=1");
	CHECK(!f.ipa && !f.ipa_data && !f.wds && !f.wds_default && !f.ipa_filter_accept &&
	    !f.ipa_qmi_vendor_acks && !f.ipa_flt_lift && !f.cell_failover,
	    "no cellular flag implied when vayu_cell27=1 is absent");

	/* vayu_cell27=2 (non-1) MUST NOT activate cell27_data */
	vayu_i27_f43_resolve_cmdline("vayu27=1 vayu_cell27=2 vayu_cell27_data=1", &f);
	CHECK(!f.cell27 && !f.cell27_data && !f.ipa && !f.wds, "vayu_cell27=2 refused");

	/* vayu27=1 vayu_i27_f43=1 implies all 9 system flags + voice_f41, NOT cellular data flags */
	vayu_i27_f43_resolve_cmdline("vayu27=1 vayu_i27_f43=1", &f);
	CHECK(f.i27_f43 && !f.cell27_data, "vayu_i27_f43=1 active alone");
	CHECK(f.bt_ble_fix && f.bt_ssp_fix && f.bt_airpods && f.bt_adv_bridge == 1U,
	    "vayu_i27_f43=1 implies all 4 BT flags");
	CHECK(f.venus_vt == 1U && f.venus_regs, "vayu_i27_f43=1 implies venus_vt & venus_regs");
	CHECK(f.prefs27_f41 && f.wallpaper27_f41 && f.sleep_f41,
	    "vayu_i27_f43=1 implies prefs27_f41, wallpaper27_f41, sleep_f41");
	CHECK(f.voice_f41 && f.voice_route_fix, "vayu_i27_f43=1 implies voice_f41 & route_fix");
	CHECK(!f.ipa && !f.ipa_data && !f.wds && !f.wds_default && !f.ipa_flt_lift,
	    "vayu_i27_f43=1 alone does NOT turn on cellular data flags");

	/* vayu27=1 vayu_cell27=1 vayu_cell27_data=1 implies all 8 cellular data flags + WDA/MRU */
	vayu_i27_f43_resolve_cmdline("vayu27=1 vayu_cell27=1 vayu_cell27_data=1", &f);
	CHECK(!f.i27_f43 && f.cell27 && f.cell27_data, "vayu_cell27_data=1 active with vayu_cell27=1");
	CHECK(f.ipa && f.ipa_data && f.wds && f.wds_default, "implies ipa, ipa_data, wds, wds_default");
	CHECK(f.ipa_filter_accept && f.ipa_qmi_vendor_acks && f.ipa_flt_lift && f.cell_failover,
	    "implies filter_accept, vendor_acks, flt_lift, cell_failover");
	CHECK(f.wda_dl_agg == 0U && f.wda_norm && f.rx_mru_floor_1500 && f.hotspot_fix,
	    "implies wda_dl_agg=0, wda_norm, rx_mru_floor_1500, hotspot_fix");
	CHECK(!f.bt_ble_fix && !f.venus_regs && !f.sleep_f41, "cell27_data alone does NOT imply i27_f43 flags");
}

/* --------------------------------------------------------------------------
 * 2. Explicit `=0` Override Precedence (EVERY SINGLE IMPLIED FLAG!)
 * -------------------------------------------------------------------------- */
static void
test_explicit_zero_overrides(void)
{
	struct vayu_i27_f43_flags f;

	/* Explicit =0 on all 9 i27_f43 flags + voice_f41 */
	vayu_i27_f43_resolve_cmdline(
	    "vayu27=1 vayu_i27_f43=1 "
	    "vayu_bt_ble_fix=0 vayu_bt_ssp_fix=0 vayu_bt_airpods=0 vayu_bt_adv_bridge=0 "
	    "vayu_venus_vt=0 vayu_venus_regs=0 "
	    "vayu_prefs27_f41=0 vayu_wallpaper27_f41=0 vayu_sleep_f41=0 vayu_voice_f41=0",
	    &f);
	CHECK(f.i27_f43, "umbrella itself stays on");
	CHECK(!f.bt_ble_fix, "explicit vayu_bt_ble_fix=0 wins");
	CHECK(!f.bt_ssp_fix, "explicit vayu_bt_ssp_fix=0 wins");
	CHECK(!f.bt_airpods, "explicit vayu_bt_airpods=0 wins");
	CHECK(f.bt_adv_bridge == 0U, "explicit vayu_bt_adv_bridge=0 wins");
	CHECK(f.venus_vt == 0U, "explicit vayu_venus_vt=0 wins");
	CHECK(!f.venus_regs, "explicit vayu_venus_regs=0 wins");
	CHECK(!f.prefs27_f41, "explicit vayu_prefs27_f41=0 wins");
	CHECK(!f.wallpaper27_f41, "explicit vayu_wallpaper27_f41=0 wins");
	CHECK(!f.sleep_f41, "explicit vayu_sleep_f41=0 wins");
	CHECK(!f.voice_f41 && !f.voice_route_fix, "explicit vayu_voice_f41=0 wins");

	/* Explicit =0 placed BEFORE umbrella token ALSO wins! */
	vayu_i27_f43_resolve_cmdline("vayu_bt_ble_fix=0 vayu_sleep_f41=0 vayu27=1 vayu_i27_f43=1", &f);
	CHECK(f.i27_f43 && !f.bt_ble_fix && !f.sleep_f41 && f.bt_ssp_fix,
	    "explicit =0 before umbrella still overrides that flag only");

	/* Explicit multi-value override (adv_bridge=2, wda_dl_agg=5) preserved under umbrella */
	vayu_i27_f43_resolve_cmdline(
	    "vayu27=1 vayu_i27_f43=1 vayu_cell27=1 vayu_cell27_data=1 "
	    "vayu_bt_adv_bridge=2 vayu_cell_wda_dl_agg=5 vayu_cell_wda_norm=0",
	    &f);
	CHECK(f.bt_adv_bridge == 2U, "explicit vayu_bt_adv_bridge=2 preserved under umbrella");
	CHECK(f.wda_dl_agg == 5U && !f.wda_norm, "explicit wda_dl_agg=5 and wda_norm=0 override umbrella");

	/* Explicit =0 on all 8 cell27_data flags */
	vayu_i27_f43_resolve_cmdline(
	    "vayu27=1 vayu_cell27=1 vayu_cell27_data=1 "
	    "vayu_ipa=0 vayu_ipa_data=0 vayu_wds=0 vayu_wds_default=0 "
	    "vayu_ipa_filter_accept=0 vayu_ipa_qmi_vendor_acks=0 "
	    "vayu_ipa_flt_lift=0 vayu_cell_failover=0 vayu_hotspot_fix=0",
	    &f);
	CHECK(f.cell27_data, "cell27_data umbrella on");
	CHECK(!f.ipa, "explicit vayu_ipa=0 wins");
	CHECK(!f.ipa_data, "explicit vayu_ipa_data=0 wins");
	CHECK(!f.wds, "explicit vayu_wds=0 wins");
	CHECK(!f.wds_default, "explicit vayu_wds_default=0 wins");
	CHECK(!f.ipa_filter_accept, "explicit vayu_ipa_filter_accept=0 wins");
	CHECK(!f.ipa_qmi_vendor_acks, "explicit vayu_ipa_qmi_vendor_acks=0 wins");
	CHECK(!f.ipa_flt_lift, "explicit vayu_ipa_flt_lift=0 wins even under cell27_data=1");
	CHECK(!f.cell_failover, "explicit vayu_cell_failover=0 wins");
	CHECK(!f.hotspot_fix, "explicit vayu_hotspot_fix=0 wins");

	/* Explicit vayu_ipa_flt_lift=0 STILL wins when BOTH cell27_data=1 AND vayu_cell_failover=1! */
	vayu_i27_f43_resolve_cmdline(
	    "vayu27=1 vayu_cell27=1 vayu_cell27_data=1 vayu_cell_failover=1 vayu_ipa_flt_lift=0",
	    &f);
	CHECK(f.cell27_data && f.cell_failover && !f.ipa_flt_lift,
	    "explicit vayu_ipa_flt_lift=0 overrides BOTH cell27_data=1 and cell_failover=1");

	/* Last occurrence wins if same arg repeated (XNU PE_parse_boot_argn semantics) */
	vayu_i27_f43_resolve_cmdline("vayu27=1 vayu_i27_f43=1 vayu_i27_f43=0", &f);
	CHECK(!f.i27_f43 && !f.bt_ble_fix, "trailing vayu_i27_f43=0 disables umbrella");

	/* Substring key isolation: vayu_ipa_data=1 must NOT match vayu_ipa */
	uint32_t out_v = 99U;
	CHECK(!vayu_f43_find_u32_arg("vayu_ipa_data=1 foo_vayu_ipa=1", "vayu_ipa", &out_v),
	    "substring key isolation rejects vayu_ipa_data and foo_vayu_ipa");
	CHECK(!vayu_f43_find_u32_arg("vayu_ipa=999999999999999", "vayu_ipa", &out_v),
	    "uint32 overflow value rejected safely");
	CHECK(!vayu_f43_find_u32_arg("vayu_ipa=1abc", "vayu_ipa", &out_v),
	    "non-numeric suffix rejected safely");
}

/* --------------------------------------------------------------------------
 * 3. CRITICAL IPA flt_lift Policy, Banner & Filter-Error Latch vs No-Latch
 * -------------------------------------------------------------------------- */
static void
test_ipa_flt_lift_and_banner(void)
{
	char banner[256];

	/* Resolution matrix */
	CHECK(vayu_f43_ipa_resolve_flt_lift(false, 0U, false, 0U) == 0U,
	    "flt_lift default OFF when both cell27_data & cell_failover are 0");
	CHECK(vayu_f43_ipa_resolve_flt_lift(false, 1U, false, 0U) == 1U,
	    "flt_lift default ON via vayu_cell_failover=1");
	CHECK(vayu_f43_ipa_resolve_flt_lift(true, 0U, false, 0U) == 1U,
	    "flt_lift default ON via vayu_cell27_data=1");
	CHECK(vayu_f43_ipa_resolve_flt_lift(true, 1U, true, 0U) == 0U,
	    "explicit vayu_ipa_flt_lift=0 ALWAYS disables");
	CHECK(vayu_f43_ipa_resolve_flt_lift(false, 0U, true, 1U) == 1U,
	    "explicit vayu_ipa_flt_lift=1 enables even without failover/umbrella");
	CHECK(vayu_f43_ipa_resolve_flt_lift(true, 1U, true, 2U) == 0U,
	    "explicit vayu_ipa_flt_lift=2 clamped to 0 (refused)");

	/* Fail-closed path (flt_lift=0): latches filter_failed=true, ready=false on first error */
	bool filter_failed = false;
	bool ready = true;
	uint64_t lifted = 0ULL;
	CHECK(vayu_f43_ipa_filter_error_should_poison(0U), "flt_lift=0 should poison");
	CHECK(vayu_f43_ipa_filter_error_step(0U, &filter_failed, &ready, &lifted) == true,
	    "flt_lift=0 first error logs once");
	CHECK(filter_failed == true && ready == false && lifted == 0ULL,
	    "flt_lift=0 latches filter_failed=true, ready=false");
	CHECK(vayu_f43_ipa_filter_error_step(0U, &filter_failed, &ready, &lifted) == false,
	    "flt_lift=0 subsequent error does not spam log");

	/* Lifted path (flt_lift=1): NEVER latches filter_failed, keeps ready=true, rate-limits log */
	filter_failed = false;
	ready = true;
	lifted = 0ULL;
	CHECK(!vayu_f43_ipa_filter_error_should_poison(1U), "flt_lift=1 must NOT poison");
	CHECK(vayu_f43_ipa_filter_error_step(1U, &filter_failed, &ready, &lifted) == true,
	    "flt_lift=1 event #1 logs");
	CHECK(filter_failed == false && ready == true && lifted == 1ULL,
	    "flt_lift=1 keeps filter_failed=false and ready=true");
	unsigned logged_2_to_31 = 0U;
	for (unsigned k = 2U; k <= 31U; k++) {
		if (vayu_f43_ipa_filter_error_step(1U, &filter_failed, &ready, &lifted)) {
			logged_2_to_31++;
		}
	}
	CHECK(logged_2_to_31 == 0U && lifted == 31ULL && !filter_failed && ready,
	    "flt_lift=1 suppresses events #2..#31 and keeps data path READY");
	CHECK(vayu_f43_ipa_filter_error_step(1U, &filter_failed, &ready, &lifted) == true,
	    "flt_lift=1 logs again at event #32");
	CHECK(lifted == 32ULL && !filter_failed && ready, "flt_lift=1 still READY after 32 events");

	/* Banner accuracy (no hardcoded flt_lift=0!) */
	(void)vayu_f42_ipa_format_banner(true, true, true, false, banner, sizeof(banner));
	CHECK(strstr(banner, "ACCEPTED") != NULL && strstr(banner, "flt_lift=1") != NULL &&
	    strstr(banner, "filter_failed=0") != NULL,
	    "banner reports ACCEPTED with flt_lift=1 filter_failed=0");
	(void)vayu_f42_ipa_format_banner(false, false, true, false, banner, sizeof(banner));
	CHECK(strstr(banner, "LIFTED") != NULL && strstr(banner, "flt_lift=1") != NULL,
	    "banner reports LIFTED when flt_lift=1 without accept+acks");
	(void)vayu_f42_ipa_format_banner(false, false, false, true, banner, sizeof(banner));
	CHECK(strstr(banner, "filter_failed=1") != NULL && strstr(banner, "flt_lift=0") != NULL,
	    "banner reports filter_failed=1 when closed");
}

/* --------------------------------------------------------------------------
 * 4. WDA DL agg=0, RX MRU 1500 Floor, en0-Safe Failover, SMS Err 47, Voice F42
 * -------------------------------------------------------------------------- */
static void
test_cell_data_net_sms_voice(void)
{
	/* WDA 0x0020 normalize policy */
	struct vayu_i27_wda_state wda;
	vayu_i27_wda_state_init(&wda, true, false, 0U, false, false);
	CHECK(wda.wda_dl_agg == 0U && wda.wda_norm == true, "WDA umbrella sets dl_agg=0, norm=true");
	CHECK(vayu_i27_wda_decide(&wda, 0U, true, 0U, true, 0x3fU) == VAYU_WDA_ACT_ACCEPT_BENIGN_DL0,
	    "WDA dl_agg=0 treats small 0x3f TLV 0x16 as benign (no retry loop)");
	CHECK(vayu_i27_wda_decide(&wda, 5U, true, 5U, true, 0x3fU) == VAYU_WDA_ACT_ACCEPT,
	    "WDA 1-shot latch prevents second resend");

	vayu_i27_wda_state_init(&wda, true, true, 5U, false, false);
	CHECK(wda.wda_dl_agg == 5U, "explicit WDA dl_agg=5 overrides umbrella");
	CHECK(vayu_i27_wda_decide(&wda, 5U, true, 5U, true, 0x3fU) == VAYU_WDA_ACT_RESEND_DL0_2048,
	    "WDA dl_agg=5 with dl_size=0x3f triggers 1-shot resend (0, 1 x 2048)");

	/* RX MRU 1500 floor (opt-in) vs base */
	CHECK(vayu_f43_cell_rx_limit(1280U, false) == 1280U, "MRU floor OFF keeps if_mtu=1280");
	CHECK(vayu_f43_cell_rx_limit(1280U, true) == 1500U, "MRU floor ON raises 1280 -> 1500");
	CHECK(vayu_f43_cell_rx_limit(1420U, true) == 1500U, "MRU floor ON raises 1420 -> 1500");
	CHECK(vayu_f43_cell_rx_limit(1500U, true) == 1500U, "MRU floor ON preserves 1500");
	CHECK(vayu_f43_cell_rx_limit(1600U, true) == 1600U, "MRU floor ON preserves >1500");
	CHECK(vayu_f43_cell_tx_limit(1280U) == 1280U, "TX limit stays strictly at if_mtu");

	/* en0-safe default route failover (BOTH vayu_i27_route_reassert_plan AND vayu_f43_plan_default_route) */
	CHECK(vayu_i27_route_reassert_plan(true, true, true, 0x0a000001U, true, "en0", "pdp_ip0")
	    == VAYU_ROUTE_ACT_SKIP_OTHER_IF,
	    "pdp_ip0 NEVER hijacks active Wi-Fi en0 default route!");
	CHECK(vayu_f43_plan_default_route(true, true, true, 0x0a000001U, true, "en0", "pdp_ip0")
	    == VAYU_F43_ROUTE_KEEP_OTHER_IF,
	    "f43 route plan keeps en0 intact");
	CHECK(vayu_i27_route_reassert_plan(true, true, true, 0x0a000001U, false, "", "pdp_ip0")
	    == VAYU_ROUTE_ACT_ADD_ONLY,
	    "adds pdp_ip0 default route when Wi-Fi en0 drops (no existing default)");
	CHECK(vayu_i27_route_reassert_plan(true, true, true, 0x0a000001U, true, "pdp_ip0", "pdp_ip0")
	    == VAYU_ROUTE_ACT_DELETE_AND_ADD,
	    "replaces stale pdp_ip0 default route cleanly");
	CHECK(vayu_i27_route_reassert_plan(true, true, true, 0x0a000001U, true, "en2", "pdp_ip0")
	    == VAYU_ROUTE_ACT_SKIP_OTHER_IF,
	    "pdp_ip0 also never hijacks USB en2 default route");
	CHECK(vayu_i27_route_reassert_plan(false, true, true, 0x0a000001U, false, "", "pdp_ip0")
	    == VAYU_ROUTE_ACT_NONE,
	    "default_route=false does nothing");

	/* SMS WMS QMI error 47 (DEVICE_NOT_READY) bounded 5s retry + quiet 0-count dedup */
	struct vayu_i27_sms_refresh_state sms_st;
	vayu_i27_sms_refresh_init(&sms_st);
	bool sched = false;
	uint64_t next_ms = 0ULL;
	for (unsigned r = 1U; r <= VAYU_SMS_NOT_READY_MAX_RETRIES; r++) {
		bool skip = vayu_i27_sms_on_list_reply(&sms_st, -1, 47U, (uint64_t)r * 10000ULL, &sched, &next_ms);
		CHECK(skip && sched && next_ms == (uint64_t)r * 10000ULL + 5000ULL,
		    "SMS err 47 skips sweep and schedules 5s retry");
	}
	/* 7th err 47 stops scheduling fast retries (bounded) */
	CHECK(vayu_i27_sms_on_list_reply(&sms_st, -1, 47U, 70000ULL, &sched, &next_ms) == true && !sched,
	    "SMS err 47 stops fast retry after max retries (6)");
	/* Success resets retry counter */
	CHECK(vayu_i27_sms_on_list_reply(&sms_st, 0, 0U, 80000ULL, &sched, &next_ms) == false &&
	    sms_st.not_ready_retries == 0U && !sms_st.store_not_ready,
	    "SMS success clears err 47 backoff state");
	CHECK(vayu_i27_sms_should_log_count(&sms_st, true, 0U) == true, "quiet 0 logged first time");
	CHECK(vayu_i27_sms_should_log_count(&sms_st, true, 0U) == false, "quiet 0 deduped second time");
	CHECK(vayu_i27_sms_should_log_count(&sms_st, true, 2U) == true, "quiet non-zero logged");
	CHECK(vayu_i27_sms_should_log_count(&sms_st, true, 0U) == true, "quiet 0 logged again after non-zero");

	/* Voice F42-03 VoLTE vs CSFB audio path selection */
	CHECK(vayu_f42_voice_select_audio_path(true, VAYU_F42_VC_STATE_ORIGINATION,
	    VAYU_F42_VC_MODE_LTE, VAYU_F42_VC_TYPE_VOICE, 1U, false) == VAYU_F42_Q6VOICE_PATH_CS,
	    "CSFB origination on LTE (non-VOICE_IP) selects CS path 3");
	CHECK(vayu_f42_voice_select_audio_path(true, VAYU_F42_VC_STATE_CONVERSATION,
	    VAYU_F42_VC_MODE_LTE, VAYU_F42_VC_TYPE_VOICE, 1U, true) == VAYU_F42_Q6VOICE_PATH_VOLTE,
	    "genuine active VoLTE on LTE selects VoLTE path 2 even with call_type_arg=1");
	CHECK(vayu_f42_voice_select_audio_path(true, VAYU_F42_VC_STATE_ORIGINATION,
	    VAYU_F42_VC_MODE_LTE, VAYU_F42_VC_TYPE_VOICE_IP, 1U, false) == VAYU_F42_Q6VOICE_PATH_VOLTE,
	    "VOICE_IP call always selects VoLTE path 2");
	CHECK(vayu_f42_voice_select_audio_path(true, VAYU_F42_VC_STATE_CONVERSATION,
	    VAYU_F42_VC_MODE_UMTS, VAYU_F42_VC_TYPE_VOICE, 2U, false) == VAYU_F42_Q6VOICE_PATH_CS,
	    "UMTS CSFB conversation selects CS path 3");

	/* apphangd dial refusal record_generation++ ends immediately instead of 12s hang */
	CHECK(vayu_f42_apphang_should_end_call(true, true, true, true, 500ULL, 0ULL, 0U,
	    false, false, true, 10U, 10U) == false,
	    "normal CSFB dial within 12s grace window waits for modem");
	CHECK(vayu_f42_apphang_should_end_call(true, true, true, true, 500ULL, 0ULL, 0U,
	    false, false, true, 10U, 11U) == true,
	    "bumped record_generation on dial refusal terminates immediately (no 12s hang)");
}

/* --------------------------------------------------------------------------
 * 5. Cmdline Byte-Savings Proof (~284 B core 17 flags / ~343 B full parity!)
 * -------------------------------------------------------------------------- */
static void
test_cmdline_byte_savings_proof(void)
{
	/* Core 17 explicitly replaced flags */
	const char *expanded_17 =
	    "vayu_bt_ble_fix=1 vayu_bt_ssp_fix=1 vayu_bt_airpods=1 vayu_bt_adv_bridge=1 "
	    "vayu_venus_vt=1 vayu_venus_regs=1 vayu_prefs27_f41=1 vayu_wallpaper27_f41=1 vayu_sleep_f41=1 "
	    "vayu_ipa=1 vayu_ipa_data=1 vayu_wds=1 vayu_wds_default=1 "
	    "vayu_ipa_filter_accept=1 vayu_ipa_qmi_vendor_acks=1 vayu_ipa_flt_lift=1 vayu_cell_failover=1";

	/* Full parity expanded set (core 17 + voice_f41 + wda_dl_agg=0 + hotspot_fix=1) */
	const char *expanded_full =
	    "vayu_bt_ble_fix=1 vayu_bt_ssp_fix=1 vayu_bt_airpods=1 vayu_bt_adv_bridge=1 "
	    "vayu_venus_vt=1 vayu_venus_regs=1 vayu_prefs27_f41=1 vayu_wallpaper27_f41=1 vayu_sleep_f41=1 "
	    "vayu_voice_f41=1 "
	    "vayu_ipa=1 vayu_ipa_data=1 vayu_wds=1 vayu_wds_default=1 "
	    "vayu_ipa_filter_accept=1 vayu_ipa_qmi_vendor_acks=1 vayu_ipa_flt_lift=1 vayu_cell_failover=1 "
	    "vayu_cell_wda_dl_agg=0 vayu_hotspot_fix=1";

	const char *umbrella_pair = "vayu_i27_f43=1 vayu_cell27_data=1";

	/* Verify semantic equivalence between expanded_full and umbrella_pair (with vayu27=1 vayu_cell27=1) */
	char cmd_exp[1024];
	char cmd_umb[256];
	struct vayu_i27_f43_flags f_exp, f_umb;
	snprintf(cmd_exp, sizeof(cmd_exp), "vayu27=1 vayu_cell27=1 %s", expanded_full);
	snprintf(cmd_umb, sizeof(cmd_umb), "vayu27=1 vayu_cell27=1 %s", umbrella_pair);
	vayu_i27_f43_resolve_cmdline(cmd_exp, &f_exp);
	vayu_i27_f43_resolve_cmdline(cmd_umb, &f_umb);

	CHECK(f_exp.bt_ble_fix == f_umb.bt_ble_fix && f_umb.bt_ble_fix, "equiv: bt_ble_fix");
	CHECK(f_exp.bt_ssp_fix == f_umb.bt_ssp_fix && f_umb.bt_ssp_fix, "equiv: bt_ssp_fix");
	CHECK(f_exp.bt_airpods == f_umb.bt_airpods && f_umb.bt_airpods, "equiv: bt_airpods");
	CHECK(f_exp.bt_adv_bridge == f_umb.bt_adv_bridge && f_umb.bt_adv_bridge == 1U, "equiv: bt_adv_bridge");
	CHECK(f_exp.venus_vt == f_umb.venus_vt && f_umb.venus_vt == 1U, "equiv: venus_vt");
	CHECK(f_exp.venus_regs == f_umb.venus_regs && f_umb.venus_regs, "equiv: venus_regs");
	CHECK(f_exp.prefs27_f41 == f_umb.prefs27_f41 && f_umb.prefs27_f41, "equiv: prefs27_f41");
	CHECK(f_exp.wallpaper27_f41 == f_umb.wallpaper27_f41 && f_umb.wallpaper27_f41, "equiv: wallpaper27_f41");
	CHECK(f_exp.sleep_f41 == f_umb.sleep_f41 && f_umb.sleep_f41, "equiv: sleep_f41");
	CHECK(f_exp.voice_f41 == f_umb.voice_f41 && f_umb.voice_f41, "equiv: voice_f41");
	CHECK(f_exp.ipa == f_umb.ipa && f_umb.ipa, "equiv: ipa");
	CHECK(f_exp.ipa_data == f_umb.ipa_data && f_umb.ipa_data, "equiv: ipa_data");
	CHECK(f_exp.wds == f_umb.wds && f_umb.wds, "equiv: wds");
	CHECK(f_exp.wds_default == f_umb.wds_default && f_umb.wds_default, "equiv: wds_default");
	CHECK(f_exp.ipa_filter_accept == f_umb.ipa_filter_accept && f_umb.ipa_filter_accept, "equiv: filter_accept");
	CHECK(f_exp.ipa_qmi_vendor_acks == f_umb.ipa_qmi_vendor_acks && f_umb.ipa_qmi_vendor_acks, "equiv: vendor_acks");
	CHECK(f_exp.ipa_flt_lift == f_umb.ipa_flt_lift && f_umb.ipa_flt_lift, "equiv: flt_lift");
	CHECK(f_exp.cell_failover == f_umb.cell_failover && f_umb.cell_failover, "equiv: cell_failover");
	CHECK(f_exp.wda_dl_agg == f_umb.wda_dl_agg && f_umb.wda_dl_agg == 0U, "equiv: wda_dl_agg=0");
	CHECK(f_exp.hotspot_fix == f_umb.hotspot_fix && f_umb.hotspot_fix, "equiv: hotspot_fix");

	/* Byte savings proof */
	struct vayu_f43_cmdline_budget b17 = vayu_f43_compute_cmdline_savings("vayu27=1 vayu_cell27=1",
	    expanded_17, umbrella_pair);
	struct vayu_f43_cmdline_budget bfull = vayu_f43_compute_cmdline_savings("vayu27=1 vayu_cell27=1",
	    expanded_full, umbrella_pair);

	CHECK(b17.expanded_bytes == 317U && b17.umbrella_bytes == 33U && b17.saved_bytes == 284U,
	    "core 17 flags: 317 B -> 33 B = 284 B saved");
	CHECK(bfull.expanded_bytes == 376U && bfull.umbrella_bytes == 33U && bfull.saved_bytes == 343U,
	    "full 20 flags (+voice_f41+wda_dl_agg=0+hotspot_fix): 376 B -> 33 B = 343 B saved");
	CHECK(b17.fits_live_budget && bfull.fits_live_budget, "umbrella cmdline fits 3950 B i27 live budget");

	/* Realistic i27-f42 base (~3480 B image + 355 B prefix = 3835 B) would overflow with expanded_full,
	 * but fits with huge headroom using umbrella_pair! */
	char big_base[3481];
	memset(big_base, 'a', 3480);
	big_base[3480] = '\0';
	size_t exp_live = strlen(big_base) + 1U + strlen(expanded_full) + VAYU_F43_I27_BOOTLOADER_PREFIX;
	struct vayu_f43_cmdline_budget b_real = vayu_f43_compute_cmdline_savings(big_base, expanded_full, umbrella_pair);
	CHECK(exp_live > VAYU_F43_I27_CMDLINE_LIVE_MAX, "expanded flags overflow 3950 B budget on realistic i27 base");
	CHECK(b_real.fits_live_budget && b_real.total_live_bytes == 3869U,
	    "umbrella pair keeps realistic i27 cmdline at 3869 / 3950 B (81 B free headroom)");

	printf("[cmdline proof] core 17 flags: %zu B -> %zu B (saved %zu B); "
	    "full 20 flags: %zu B -> %zu B (saved %zu B)\n",
	    b17.expanded_bytes, b17.umbrella_bytes, b17.saved_bytes,
	    bfull.expanded_bytes, bfull.umbrella_bytes, bfull.saved_bytes);
}

int
main(void)
{
	test_umbrella_defaults_and_gates();
	test_explicit_zero_overrides();
	test_ipa_flt_lift_and_banner();
	test_cell_data_net_sms_voice();
	test_cmdline_byte_savings_proof();

	printf("test_f43_06: %u PASS, %u FAIL\n", g_pass, g_fail);
	return g_fail == 0U ? 0 : 1;
}

/*
 * test_f45_09.c — Comprehensive host unit test suite for F45-09 iOS 27 outdoor fixes
 * (`vayu_i27_outdoor_f45_logic.h`).
 *
 * Verified with zero warnings under both gcc and clang:
 *   -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow -std=c11
 *   and under AddressSanitizer + UndefinedBehaviorSanitizer.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_i27_outdoor_f45_logic.h"

static unsigned g_pass = 0;
static unsigned g_fail = 0;

#define CHECK(expr) do { \
	if (expr) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); \
	} \
} while (0)

static void
test_bootarg_resolution(void)
{
	/* Strict default OFF = 0, explicit =0 ALWAYS overrides umbrella */
	CHECK(vayu_f45_resolve_flag(0U, false, 0U) == 0U);
	CHECK(vayu_f45_resolve_flag(1U, false, 0U) == 1U);
	CHECK(vayu_f45_resolve_flag(1U, true, 0U) == 0U);
	CHECK(vayu_f45_resolve_flag(0U, true, 1U) == 1U);
	CHECK(vayu_f45_resolve_flag(0U, true, 2U) == 1U);

	CHECK(vayu_f45_resolve_u32(500U, 0U, 400U, false, 0U) == 500U);
	CHECK(vayu_f45_resolve_u32(500U, 1U, 400U, false, 0U) == 400U);
	CHECK(vayu_f45_resolve_u32(500U, 1U, 400U, true, 0U) == 0U);
	CHECK(vayu_f45_resolve_u32(500U, 1U, 400U, true, 750U) == 750U);

	CHECK(vayu_f45_str_eq("en0", "en0"));
	CHECK(!vayu_f45_str_eq("en0", "en2"));
	CHECK(!vayu_f45_str_eq("en0", "en00"));
	CHECK(!vayu_f45_str_eq(NULL, "en0"));
	CHECK(!vayu_f45_str_eq("en0", NULL));
}

static void
test_wifi_tx_unicast_filter(void)
{
	uint8_t frame[32];

	memset(frame, 0, sizeof(frame));
	/* Valid STA unicast Data frame: Type=Data(0x08), ToDS=1/FromDS=0 (0x01) */
	frame[0] = 0x08U;
	frame[1] = 0x01U;
	/* Addr1 (BSSID) unicast */
	frame[4] = 0xaaU; frame[5] = 0xbbU; frame[6] = 0xccU;
	frame[7] = 0xddU; frame[8] = 0xeeU; frame[9] = 0x01U;
	/* Addr3 (DA) unicast */
	frame[16] = 0x02U; frame[17] = 0x11U; frame[18] = 0x22U;
	frame[19] = 0x33U; frame[20] = 0x44U; frame[21] = 0x55U;
	CHECK(vayu_f45_tx_is_sta_unicast(0U, frame, 32U));

	/* QoS Data (subtype 8 -> 0x88) is still Data type (0x08) */
	frame[0] = 0x88U;
	CHECK(vayu_f45_tx_is_sta_unicast(0U, frame, 24U));

	/* Broadcast ARP (DA ff:ff:ff:ff:ff:ff) MUST return false */
	memset(frame + 16, 0xff, 6);
	CHECK(!vayu_f45_tx_is_sta_unicast(0U, frame, 32U));

	/* IPv4 mDNS multicast (01:00:5e:00:00:fb) MUST return false */
	frame[16] = 0x01U; frame[17] = 0x00U; frame[18] = 0x5eU;
	CHECK(!vayu_f45_tx_is_sta_unicast(0U, frame, 32U));

	/* IPv6 ND multicast (33:33:00:00:00:01) MUST return false */
	frame[16] = 0x33U; frame[17] = 0x33U;
	CHECK(!vayu_f45_tx_is_sta_unicast(0U, frame, 32U));

	/* Restore unicast DA, test SoftAP vdev 1 -> MUST return false */
	frame[16] = 0x02U;
	CHECK(!vayu_f45_tx_is_sta_unicast(1U, frame, 32U));

	/* FromDS=1 (AP->STA frame) -> MUST return false */
	frame[1] = 0x02U;
	CHECK(!vayu_f45_tx_is_sta_unicast(0U, frame, 32U));

	/* Management frame (type 0x00) -> MUST return false */
	frame[0] = 0x80U;
	frame[1] = 0x01U;
	CHECK(!vayu_f45_tx_is_sta_unicast(0U, frame, 32U));

	/* Group Addr1 BSSID -> MUST return false */
	frame[0] = 0x08U;
	frame[4] = 0x01U;
	CHECK(!vayu_f45_tx_is_sta_unicast(0U, frame, 32U));

	/* Truncated / NULL frame -> MUST return false */
	frame[4] = 0xaaU;
	CHECK(!vayu_f45_tx_is_sta_unicast(0U, frame, 23U));
	CHECK(!vayu_f45_tx_is_sta_unicast(0U, NULL, 32U));
}

static void
test_wifi_wmi_disconnect_and_bmiss(void)
{
	const uint8_t bssid[6] = { 0x10U, 0x20U, 0x30U, 0x40U, 0x50U, 0x60U };
	const uint8_t other[6] = { 0x10U, 0x20U, 0x30U, 0x40U, 0x50U, 0x61U };
	uint32_t reason = 0U;

	/* VDEV_STOPPED: only vdev 0 drops STA, vdev 1 (ap1) ignored */
	CHECK(vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_VDEV_STOPPED, 0U, 0U, NULL, bssid, &reason));
	CHECK(reason == 3U);
	CHECK(!vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_VDEV_STOPPED, 1U, 0U, NULL, bssid, &reason));
	CHECK(reason == 0U);

	/* PEER_STA_KICKOUT: exact BSSID match required when peer_mac present */
	CHECK(vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_PEER_STA_KICKOUT, 0U, 0U, bssid, bssid, &reason));
	CHECK(reason == 4U);
	CHECK(!vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_PEER_STA_KICKOUT, 0U, 0U, other, bssid, &reason));
	CHECK(vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_PEER_STA_KICKOUT, 0U, 0U, NULL, bssid, &reason));

	/* EV_ROAM: vdev 0 + disconnect reasons {1,2,5,6}, NOT low-RSSI (3) / suitable AP (4) / vdev 1 */
	CHECK(vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_ROAM, 0U, VAYU_F45_ROAM_REASON_BMISS, NULL, bssid, &reason));
	CHECK(reason == 4U);
	CHECK(vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_ROAM, 0U, VAYU_F45_ROAM_REASON_BEACON_MISS, NULL, bssid, &reason));
	CHECK(vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_ROAM, 0U, VAYU_F45_ROAM_REASON_DEAUTH, NULL, bssid, &reason));
	CHECK(vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_ROAM, 0U, VAYU_F45_ROAM_REASON_HO_FAILED, NULL, bssid, &reason));
	CHECK(!vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_ROAM, 0U, VAYU_F45_ROAM_REASON_LOW_RSSI, NULL, bssid, &reason));
	CHECK(!vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_ROAM, 0U, VAYU_F45_ROAM_REASON_SUITABLE_AP, NULL, bssid, &reason));
	CHECK(!vayu_f45_wmi_event_is_sta_disconnect(VAYU_F45_WMI_EV_ROAM, 1U, VAYU_F45_ROAM_REASON_BEACON_MISS, NULL, bssid, &reason));

	/* Unknown event ignored */
	CHECK(!vayu_f45_wmi_event_is_sta_disconnect(0x9999U, 0U, 0U, NULL, bssid, &reason));

	/* WMI-TLV VDEV_SET_PARAM builder (BMISS_FIRST=10, BMISS_FINAL=25) */
	uint8_t buf[VAYU_F45_WMI_VDEV_SET_PARAM_LEN];
	memset(buf, 0xaa, sizeof(buf));
	CHECK(vayu_f45_wifi_build_vdev_set_param(NULL, sizeof(buf), 0U, VAYU_F45_VDEV_PARAM_BMISS_FIRST_BCNT, 10U) == 0U);
	CHECK(vayu_f45_wifi_build_vdev_set_param(buf, 19U, 0U, VAYU_F45_VDEV_PARAM_BMISS_FIRST_BCNT, 10U) == 0U);
	CHECK(vayu_f45_wifi_build_vdev_set_param(buf, sizeof(buf), 0U,
	    VAYU_F45_VDEV_PARAM_BMISS_FIRST_BCNT, VAYU_F45_WIFI_BMISS_FIRST_DEFAULT) == 20U);
	CHECK(buf[0] == 0x08U && buf[1] == 0x50U && buf[2] == 0x00U && buf[3] == 0x00U); /* 0x5008 */
	CHECK(buf[4] == 12U && buf[5] == 0U && buf[6] == 0x5fU && buf[7] == 0U);         /* len=12, tag=0x5f */
	CHECK(buf[8] == 0U && buf[12] == 0x2cU && buf[16] == 10U);

	CHECK(vayu_f45_wifi_build_vdev_set_param(buf, sizeof(buf), 0U,
	    VAYU_F45_VDEV_PARAM_BMISS_FINAL_BCNT, VAYU_F45_WIFI_BMISS_FINAL_DEFAULT) == 20U);
	CHECK(buf[12] == 0x2dU && buf[16] == 25U);
}

static void
test_wifi_link_eval_and_iff_running(void)
{
	/* IFF_RUNNING sync: default-off preserves legacy (iff_up only); linkloss=1 requires iff_up && link_up */
	CHECK(vayu_f45_ifnet_should_run(false, true, false));
	CHECK(!vayu_f45_ifnet_should_run(false, false, true));
	CHECK(!vayu_f45_ifnet_should_run(true, true, false));
	CHECK(vayu_f45_ifnet_should_run(true, true, true));
	CHECK(!vayu_f45_ifnet_should_run(true, false, true));

	/* Silence limits */
	CHECK(vayu_f45_wifi_silence_limit_ms(100U, true) == 8000U);
	CHECK(vayu_f45_wifi_silence_limit_ms(0U, true) == 8000U);
	CHECK(vayu_f45_wifi_silence_limit_ms(100U, false) == 24000U);
	CHECK(vayu_f45_wifi_silence_limit_ms(5000U, true) == 20000U);
	CHECK(vayu_f45_wifi_silence_limit_ms(5000U, false) == 24000U);

	/* Default OFF (linkloss_en=false): only ap_left drops, does NOT flush/reassert via linkloss */
	struct vayu_f45_wifi_link_actions a = vayu_f45_wifi_link_eval(false, true, false, 20U, 50000ULL, 1000ULL, 100U, true);
	CHECK(!a.drop_link && a.cause == VAYU_F45_WIFI_LOSS_NONE);

	a = vayu_f45_wifi_link_eval(false, true, true, 0U, 5000ULL, 4000ULL, 100U, true);
	CHECK(a.drop_link && a.cause == VAYU_F45_WIFI_LOSS_AP_LEFT && !a.flush_en0_route_and_ip);

	/* linkloss_en=true: TX-fail threshold (>=8 failures + >=3s silence) */
	a = vayu_f45_wifi_link_eval(true, true, false, 7U, 5000ULL, 1000ULL, 100U, true);
	CHECK(!a.drop_link);
	a = vayu_f45_wifi_link_eval(true, true, false, 8U, 3999ULL, 1000ULL, 100U, true);
	CHECK(!a.drop_link);
	a = vayu_f45_wifi_link_eval(true, true, false, 8U, 4000ULL, 1000ULL, 100U, true);
	CHECK(a.drop_link && a.cause == VAYU_F45_WIFI_LOSS_TX_FAIL);
	CHECK(a.clear_iff_running && a.flush_en0_route_and_ip && a.emit_sta_lost && a.reassert_cell_default);

	/* linkloss_en=true: silence timeout (8s proven, 24s unproven) */
	a = vayu_f45_wifi_link_eval(true, true, false, 0U, 8999ULL, 1000ULL, 100U, true);
	CHECK(!a.drop_link);
	a = vayu_f45_wifi_link_eval(true, true, false, 0U, 9000ULL, 1000ULL, 100U, true);
	CHECK(a.drop_link && a.cause == VAYU_F45_WIFI_LOSS_SILENCE);
	a = vayu_f45_wifi_link_eval(true, true, false, 0U, 24999ULL, 1000ULL, 100U, false);
	CHECK(!a.drop_link);
	a = vayu_f45_wifi_link_eval(true, true, false, 0U, 25000ULL, 1000ULL, 100U, false);
	CHECK(a.drop_link && a.cause == VAYU_F45_WIFI_LOSS_SILENCE);

	/* Not linked -> always NONE */
	a = vayu_f45_wifi_link_eval(true, false, true, 99U, 99999ULL, 0ULL, 100U, true);
	CHECK(!a.drop_link);
}

static void
test_cell_outdoor_route_and_wds_recovery(void)
{
	/* Route eviction policy */
	/* Default OFF (outdoor_en=false): never evicts stale en0 or en2 */
	CHECK(vayu_f45_cell_outdoor_route_plan(false, true, true, true, 0x0a000001U,
	    true, "en0", "pdp_ip0", false, true) == VAYU_F45_ROUTE_KEEP_OTHER_IF);
	CHECK(vayu_f45_cell_outdoor_route_plan(false, true, true, true, 0x0a000001U,
	    true, "en2", "pdp_ip0", false, true) == VAYU_F45_ROUTE_KEEP_OTHER_IF);

	/* outdoor_en=true: NEVER hijacks active Wi-Fi en0 */
	CHECK(vayu_f45_cell_outdoor_route_plan(true, true, true, true, 0x0a000001U,
	    true, "en0", "pdp_ip0", true, true) == VAYU_F45_ROUTE_KEEP_OTHER_IF);

	/* outdoor_en=true: EVICTS stale en0 when Wi-Fi is down */
	CHECK(vayu_f45_cell_outdoor_route_plan(true, true, true, true, 0x0a000001U,
	    true, "en0", "pdp_ip0", false, false) == VAYU_F45_ROUTE_EVICT_STALE_AND_ADD);

	/* outdoor_en=true: EVICTS en2 when en2_isolated=true, keeps when en2_isolated=false */
	CHECK(vayu_f45_cell_outdoor_route_plan(true, true, true, true, 0x0a000001U,
	    true, "en2", "pdp_ip0", false, true) == VAYU_F45_ROUTE_EVICT_STALE_AND_ADD);
	CHECK(vayu_f45_cell_outdoor_route_plan(true, true, true, true, 0x0a000001U,
	    true, "en2", "pdp_ip0", false, false) == VAYU_F45_ROUTE_KEEP_OTHER_IF);

	/* Existing route is pdp_ip0 -> REPLACE_OURS; no existing route -> ADD_ONLY */
	CHECK(vayu_f45_cell_outdoor_route_plan(true, true, true, true, 0x0a000001U,
	    true, "pdp_ip0", "pdp_ip0", false, true) == VAYU_F45_ROUTE_REPLACE_OURS);
	CHECK(vayu_f45_cell_outdoor_route_plan(true, true, true, true, 0x0a000001U,
	    false, "", "pdp_ip0", false, true) == VAYU_F45_ROUTE_ADD_ONLY);

	/* Unconfigured or zero gateway -> NONE */
	CHECK(vayu_f45_cell_outdoor_route_plan(true, true, true, true, 0U,
	    false, "", "pdp_ip0", false, true) == VAYU_F45_ROUTE_NONE);
	CHECK(vayu_f45_cell_outdoor_route_plan(true, false, true, true, 0x0a000001U,
	    false, "", "pdp_ip0", false, true) == VAYU_F45_ROUTE_NONE);

	/* WDS 0x0022 DISCONNECTED auto-reconnect predicate */
	CHECK(vayu_f45_wds_ind_should_reconnect(true, true, 0x0022U, 1U, 1U, true, false, false));
	CHECK(!vayu_f45_wds_ind_should_reconnect(false, true, 0x0022U, 1U, 1U, true, false, false));
	CHECK(!vayu_f45_wds_ind_should_reconnect(true, true, 0x0022U, 1U, 2U, true, false, false));
	CHECK(!vayu_f45_wds_ind_should_reconnect(true, true, 0x0001U, 1U, 1U, true, false, false));
	CHECK(!vayu_f45_wds_ind_should_reconnect(true, true, 0x0022U, 0U, 1U, true, false, false));
	CHECK(!vayu_f45_wds_ind_should_reconnect(true, true, 0x0022U, 1U, 1U, false, false, false));
	CHECK(!vayu_f45_wds_ind_should_reconnect(true, true, 0x0022U, 1U, 1U, true, true, false));
	CHECK(!vayu_f45_wds_ind_should_reconnect(true, true, 0x0022U, 1U, 1U, true, false, true));

	/* DATA_FAILED PSS recovery */
	CHECK(vayu_f45_cell_data_failed_decide(false, false, true, 0, true, 1U) == VAYU_F45_DATA_REC_NONE);
	CHECK(vayu_f45_cell_data_failed_decide(true, true, true, 0, true, 1U) == VAYU_F45_DATA_REC_NONE);
	CHECK(vayu_f45_cell_data_failed_decide(true, false, false, 0, true, 1U) == VAYU_F45_DATA_REC_NONE);
	CHECK(vayu_f45_cell_data_failed_decide(true, false, true, 0, true, 1U) == VAYU_F45_DATA_REC_RESTART_DPM_2S);
	CHECK(vayu_f45_cell_data_failed_decide(true, false, true, 0, true, 2U) == VAYU_F45_DATA_REC_ADOPT_SETTINGS_NOW);
	CHECK(vayu_f45_cell_data_failed_decide(true, false, true, -5, false, 0U) == VAYU_F45_DATA_REC_RETRY_10S);
	CHECK(vayu_f45_cell_data_failed_decide(true, false, true, 0, true, 4U) == VAYU_F45_DATA_REC_RETRY_10S);
}

static void
test_voice_csfb_and_cs_reattach(void)
{
	/* 15 s CSFB DIAL_CALL timeout vs 5 s base */
	CHECK(vayu_f45_voice_dial_timeout_ms(false) == 5000U);
	CHECK(vayu_f45_voice_dial_timeout_ms(true) == 15000U);

	/* NAS CS-detach (cs_attach_state == 2) recovery & counter reset on attach (1) */
	struct vayu_f45_cs_attach_result r;

	r = vayu_f45_voice_cs_attach_step(false, true, 2U, 0U, 5U, 100000ULL, 0ULL);
	CHECK(!r.send_nas_ssp && !r.reset_counter);

	r = vayu_f45_voice_cs_attach_step(true, false, 2U, 0U, 5U, 100000ULL, 0ULL);
	CHECK(!r.send_nas_ssp && !r.reset_counter);

	/* Attached (1) with prior retries resets counter */
	r = vayu_f45_voice_cs_attach_step(true, true, 1U, 3U, 5U, 100000ULL, 0ULL);
	CHECK(!r.send_nas_ssp && r.reset_counter);

	r = vayu_f45_voice_cs_attach_step(true, true, 1U, 0U, 5U, 100000ULL, 0ULL);
	CHECK(!r.send_nas_ssp && !r.reset_counter);

	/* Detached (2) within budget & cooldown elapsed -> sends NAS SSP */
	r = vayu_f45_voice_cs_attach_step(true, true, 2U, 0U, 5U, 60000ULL, 60000ULL);
	CHECK(r.send_nas_ssp && !r.reset_counter);

	/* Cooldown not elapsed -> waits */
	r = vayu_f45_voice_cs_attach_step(true, true, 2U, 1U, 5U, 59999ULL, 60000ULL);
	CHECK(!r.send_nas_ssp && !r.reset_counter);

	/* Budget exhausted (5/5) -> stops until re-attached */
	r = vayu_f45_voice_cs_attach_step(true, true, 2U, 5U, 5U, 999999ULL, 0ULL);
	CHECK(!r.send_nas_ssp && !r.reset_counter);
}

static void
test_idle_power_save(void)
{
	/* Screen-off cpufreq floor relaxation */
	CHECK(!vayu_f45_cpufreq_should_relax_screen_off_floor(false, true, false));
	CHECK(vayu_f45_cpufreq_should_relax_screen_off_floor(true, true, false));
	/* Wake boost overrides relaxation so unlock stays instant */
	CHECK(!vayu_f45_cpufreq_should_relax_screen_off_floor(true, true, true));
	/* Screen ON keeps busy_floor active */
	CHECK(!vayu_f45_cpufreq_should_relax_screen_off_floor(true, false, false));

	/* GPU idle poll period */
	CHECK(vayu_f45_gpu_idle_poll_ms(false, true, true) == 100U);
	CHECK(vayu_f45_gpu_idle_poll_ms(true, false, true) == 100U);
	CHECK(vayu_f45_gpu_idle_poll_ms(true, true, false) == 100U);
	CHECK(vayu_f45_gpu_idle_poll_ms(true, true, true) == 1000U);

	/* Power budget comparison: default OFF vs screen-off unplugged outdoors */
	struct vayu_f45_power_profile base = vayu_f45_power_compute(false, true, false, false, 120000ULL, 200U);
	struct vayu_f45_power_profile pocket = vayu_f45_power_compute(true, true, false, false, 120000ULL, 200U);
	struct vayu_f45_power_profile plugged = vayu_f45_power_compute(true, false, true, true, 120000ULL, 200U);
	struct vayu_f45_power_profile early = vayu_f45_power_compute(true, true, false, false, 30000ULL, 200U);

	CHECK(!base.gpu_idle_en && !base.l3_low_en && !base.wifi_ps_en);
	CHECK(vayu_f45_power_est_wakeups_per_sec(&base) == 4210U);

	CHECK(pocket.gpu_idle_en && pocket.gpu_idle_ms == 400U && pocket.gpu_poll_sleep_ms == 1000U);
	CHECK(pocket.gpu_allow_cold_idle && pocket.l3_low_en && pocket.screen_off_cpufreq_en);
	CHECK(pocket.screen_off_floor_relax && pocket.display_off_intf && pocket.touch_off_hz == 5U);
	CHECK(pocket.usb_sleep_ms == 200U && pocket.wifi_ps_en && pocket.awdl_pause);
	CHECK(pocket.glink_sleep_ms == 25U && pocket.ipa_sleep_ms == 50U && pocket.wifi_htc_sleep_ms == 50U);
	CHECK(pocket.nfc_idle_ms == 50U && pocket.voice_poll_idle_s == 60U);
	/* 2000/25(80) + 1000/50(20) + 1000/50(20) + 1000/200(5) + 1000/50(20) + 1000/1000(1) = 146 wakeups/s */
	CHECK(vayu_f45_power_est_wakeups_per_sec(&pocket) == 146U);

	/* Plugged USB stays at 5 ms so host SET_CONFIGURATION / SSH never breaks */
	CHECK(plugged.usb_sleep_ms == 5U && !plugged.awdl_pause && !plugged.screen_off_floor_relax);
	CHECK(plugged.glink_sleep_ms == 10U && plugged.ipa_sleep_ms == 20U && plugged.wifi_htc_sleep_ms == 20U);

	/* Boot warmup safety: GLINK stays 1 ms until uptime >= 90 s */
	CHECK(early.glink_sleep_ms == 1U);
	CHECK(vayu_f45_power_est_wakeups_per_sec(NULL) == 0U);
}

int
main(void)
{
	test_bootarg_resolution();
	test_wifi_tx_unicast_filter();
	test_wifi_wmi_disconnect_and_bmiss();
	test_wifi_link_eval_and_iff_running();
	test_cell_outdoor_route_and_wds_recovery();
	test_voice_csfb_and_cs_reattach();
	test_idle_power_save();

	printf("test_f45_09: %u passed, %u failed\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

/*
 * test_f45_10.c — Host C11 unit test suite for Track F45-10 (iOS 16.5 outdoor daily-driver fixes)
 *
 * Compiles & runs cleanly with BOTH GCC and Clang under:
 *   -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_i16_outdoor_f45_logic.h"

static unsigned g_checks = 0U;
static unsigned g_fails = 0U;

#define CHECK(expr)                                                                 \
	do {                                                                        \
		g_checks++;                                                         \
		if (!(expr)) {                                                      \
			g_fails++;                                                  \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,     \
			    #expr);                                                 \
		}                                                                   \
	} while (0)

static void
test_wifi_sta_fail_closed(void)
{
	/* CRITICAL F45-06 bug: sysctlbyname failure MUST fail CLOSED (false), never true! */
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(-1, NULL, 0U));
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(-1, "state=4", 7U));
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(1, "state=4", 7U));
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(0, NULL, 0U));
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(0, "", 0U));
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(0, "state=0", 7U));
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(0, "state=3 assoc=0", 15U));

	/* Token boundary protection: state=40 / xstate=4 must NOT falsely match state=4 */
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(0, "state=40 bssid=aa:bb", 20U));
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(0, "xstate=4", 8U));
	CHECK(!vayu_f45_wifi_sta_linked_from_sysctl(0, "state=42", 8U));

	/* Valid linked outputs */
	CHECK(vayu_f45_wifi_sta_linked_from_sysctl(0, "state=4", 7U));
	CHECK(vayu_f45_wifi_sta_linked_from_sysctl(0, "vdev=0 state=4 rssi=-52\n", 24U));
	CHECK(vayu_f45_wifi_sta_linked_from_sysctl(0, "iface=en0,state=4,ch=36", 23U));
	CHECK(vayu_f45_wifi_sta_linked_from_sysctl(0, "(state=4)", 9U));
	CHECK(vayu_f45_wifi_sta_linked_from_sysctl(0, "state=4;up=1", 12U));
}

static void
test_wifi_configd_scrub_fsm(void)
{
	struct vayu_f45_wifi_scrub_state st;
	struct vayu_f45_wifi_scrub_actions act;

	/* Service UUID guard: only en0 Wi-Fi services, never kCellSvc or pdp_ip0 or en2 */
	const char *cell_svc = "5EE7C0DE-0000-4000-8000-000000000002";
	CHECK(vayu_f45_service_is_en0_wifi("AAAA-WIFI-1111", cell_svc, "en0"));
	CHECK(!vayu_f45_service_is_en0_wifi(cell_svc, cell_svc, "en0"));
	CHECK(!vayu_f45_service_is_en0_wifi("AAAA-CELL-1111", cell_svc, "pdp_ip0"));
	CHECK(!vayu_f45_service_is_en0_wifi("AAAA-USB-1111", cell_svc, "en2"));
	CHECK(!vayu_f45_service_is_en0_wifi("", cell_svc, "en0"));
	CHECK(!vayu_f45_service_is_en0_wifi(NULL, cell_svc, "en0"));

	/* Strict opt-in: failover_en=false must be a complete no-op */
	vayu_f45_wifi_scrub_state_init(&st);
	act = vayu_f45_wifi_configd_scrub_step(false, &st, false, true, true, true);
	CHECK(!act.scrub_now);
	CHECK(!act.force_cell_republish);
	CHECK(st.total_scrubs == 0U);

	/* Scenario A: Connected at home -> walk outdoors -> immediate 0-delay scrub on drop edge */
	vayu_f45_wifi_scrub_state_init(&st);
	act = vayu_f45_wifi_configd_scrub_step(true, &st, true, true, true, true);
	CHECK(!act.scrub_now);
	CHECK(st.prev_sta_linked);

	/* Link drops while configd still holds stale Link=Active, en0/IPv4, Service/<wifi>/IPv4 */
	act = vayu_f45_wifi_configd_scrub_step(true, &st, false, true, true, true);
	CHECK(act.scrub_now);
	CHECK(act.link_drop_edge);
	CHECK(act.set_en0_link_inactive);
	CHECK(act.remove_en0_ipv4);
	CHECK(act.remove_wifi_svc_ipv4_dns);
	CHECK(act.demote_wifi_rank_fallback);
	CHECK(act.force_cell_republish);
	CHECK(st.total_scrubs == 1U);

	/* Next tick: configd cleared -> no redundant scrub */
	act = vayu_f45_wifi_configd_scrub_step(true, &st, false, false, false, false);
	CHECK(!act.scrub_now);
	CHECK(st.total_scrubs == 1U);

	/* Scenario B: configd re-asserts stale keys while still unlinked -> rate-limited by cooldown */
	vayu_f45_wifi_scrub_state_init(&st);
	/* Tick 1 (no prior linked edge): debounce waits 1 tick */
	act = vayu_f45_wifi_configd_scrub_step(true, &st, false, true, true, true);
	CHECK(!act.scrub_now);
	/* Tick 2: debounce threshold reached -> scrub! */
	act = vayu_f45_wifi_configd_scrub_step(true, &st, false, true, true, true);
	CHECK(act.scrub_now);
	CHECK(!act.link_drop_edge);
	CHECK(st.total_scrubs == 1U);
	/* Ticks 3..7 (5 cooldown ticks): suppressed to avoid hammering configd */
	for (unsigned t = 0U; t < VAYU_F45_WIFI_SCRUB_COOLDOWN_TICKS; t++) {
		act = vayu_f45_wifi_configd_scrub_step(true, &st, false, true, false, true);
		CHECK(!act.scrub_now);
	}
	/* Tick 8: cooldown expired & stale still present -> scrubs again */
	act = vayu_f45_wifi_configd_scrub_step(true, &st, false, true, false, true);
	CHECK(act.scrub_now);
	CHECK(st.total_scrubs == 2U);

	/* Return home: sta_linked=true resets state cleanly */
	act = vayu_f45_wifi_configd_scrub_step(true, &st, true, true, true, true);
	CHECK(!act.scrub_now);
	CHECK(st.prev_sta_linked);
	CHECK(st.unlinked_stale_ticks == 0U);
	CHECK(st.scrub_cooldown_ticks == 0U);
}

static void
test_wda_dl_agg_cell_failover(void)
{
	const uint32_t QMAP = 5U;
	const uint32_t BASE_DG = 16U;
	const uint32_t BASE_SZ = 0x3800U;
	const uint32_t FIX_SZ = 16384U;
	struct vayu_f45_wda_cfg c;

	/* Default OFF: all flags 0 -> preserves legacy QMAP 16 x 0x3800 */
	c = vayu_f45_resolve_wda_dl_cfg(QMAP, BASE_DG, BASE_SZ, FIX_SZ,
	    0U, 0U, 0U, false, 0U, false, false, false, 0U);
	CHECK(c.wda_dl_agg == QMAP);
	CHECK(c.wda_dl_datagrams == BASE_DG);
	CHECK(c.wda_dl_size == BASE_SZ);
	CHECK(c.cell_lte_fix == 0U);

	/* CRITICAL F45-06 bug fix: vayu_cell_failover=1 ALONE (vayu_f37=0, vayu_f38=0)
	 * MUST enforce wda_dl_agg=0 and 1 x 16384! */
	c = vayu_f45_resolve_wda_dl_cfg(QMAP, BASE_DG, BASE_SZ, FIX_SZ,
	    0U, 0U, 1U, false, 0U, false, false, false, 0U);
	CHECK(c.wda_dl_agg == 0U);
	CHECK(c.wda_dl_datagrams == 1U);
	CHECK(c.wda_dl_size == FIX_SZ);
	CHECK(c.cell_lte_fix == 1U);

	/* CRITICAL edge case: vayu_cell_failover=1 + vayu_f37=0 + explicit vayu_lte_fix=0
	 * MUST STILL enforce wda_dl_agg=0 (previously leaked QMAP=5)! */
	c = vayu_f45_resolve_wda_dl_cfg(QMAP, BASE_DG, BASE_SZ, FIX_SZ,
	    0U, 0U, 1U, true, 0U, false, false, false, 0U);
	CHECK(c.wda_dl_agg == 0U);
	CHECK(c.cell_lte_fix == 0U);
	CHECK(c.wda_dl_datagrams == BASE_DG);
	CHECK(c.wda_dl_size == BASE_SZ);

	/* Explicit per-knob vayu_cell_wda_dl_agg=5 override still wins */
	c = vayu_f45_resolve_wda_dl_cfg(QMAP, BASE_DG, BASE_SZ, FIX_SZ,
	    1U, 1U, 1U, false, 0U, false, false, true, 5U);
	CHECK(c.wda_dl_agg == 5U);

	/* Out-of-range vayu_cell_wda_dl_agg=0x99 is ignored */
	c = vayu_f45_resolve_wda_dl_cfg(QMAP, BASE_DG, BASE_SZ, FIX_SZ,
	    0U, 0U, 1U, false, 0U, false, false, true, 0x99U);
	CHECK(c.wda_dl_agg == 0U);

	/* Explicit datagrams/size overrides are preserved when cell_lte_fix=1 */
	c = vayu_f45_resolve_wda_dl_cfg(QMAP, 4U, 4096U, FIX_SZ,
	    0U, 0U, 1U, false, 0U, true, true, false, 0U);
	CHECK(c.wda_dl_agg == 0U);
	CHECK(c.wda_dl_datagrams == 4U);
	CHECK(c.wda_dl_size == 4096U);
}

static void
test_apphang_xpc_class_scan_and_ranking(void)
{
	/* Class candidate filtering: TU*, CSD*, CX*, NSXPCInterface, and telephony images */
	CHECK(vayu_f45_xpc_class_candidate("TUCallCenter", "/usr/lib/foo", false));
	CHECK(vayu_f45_xpc_class_candidate("TUCallServicesInterface", NULL, false));
	CHECK(vayu_f45_xpc_class_candidate("CSDCallStateController", NULL, false));
	CHECK(vayu_f45_xpc_class_candidate("CSDCallCenter", NULL, false));
	CHECK(vayu_f45_xpc_class_candidate("CXCallController", NULL, false));
	CHECK(vayu_f45_xpc_class_candidate("NSXPCInterface", NULL, true));
	CHECK(vayu_f45_xpc_class_candidate("SomePrivateHelper",
	    "/System/Library/PrivateFrameworks/TelephonyUtilities.framework/TelephonyUtilities", false));
	CHECK(vayu_f45_xpc_class_candidate("OtherHelper",
	    "/System/Library/PrivateFrameworks/CallServicesDaemon.framework/CallServicesDaemon", false));
	CHECK(!vayu_f45_xpc_class_candidate("UIApplication", "/System/Library/Frameworks/UIKit.framework/UIKit", false));
	CHECK(!vayu_f45_xpc_class_candidate("NSString", "/System/Library/Frameworks/Foundation.framework/Foundation", false));
	CHECK(!vayu_f45_xpc_class_candidate(NULL, NULL, false));

	/* Selector classification (case-insensitive, 0-arg only, Apple daemonDelegate=server / daemonObserver=client) */
	CHECK(vayu_f45_xpc_selector_side("callServicesServerXPCInterface") == VAYU_F45_XPC_SIDE_SERVER);
	CHECK(vayu_f45_xpc_selector_side("callServicesClientXPCInterface") == VAYU_F45_XPC_SIDE_CLIENT);
	CHECK(vayu_f45_xpc_selector_side("callServicesDaemonDelegateXPCInterface") == VAYU_F45_XPC_SIDE_SERVER);
	CHECK(vayu_f45_xpc_selector_side("callServicesDaemonObserverXPCInterface") == VAYU_F45_XPC_SIDE_CLIENT);
	CHECK(vayu_f45_xpc_protocol_side("TUCallServicesDaemonObserver") == VAYU_F45_XPC_SIDE_CLIENT);
	CHECK(vayu_f45_xpc_protocol_side("TUCallServicesDaemonDelegate") == VAYU_F45_XPC_SIDE_SERVER);
	CHECK(vayu_f45_xpc_selector_side("serverXPCInterface") == VAYU_F45_XPC_SIDE_SERVER);
	CHECK(vayu_f45_xpc_selector_side("clientXPCInterface") == VAYU_F45_XPC_SIDE_CLIENT);
	CHECK(vayu_f45_xpc_selector_side("serverInterface") == VAYU_F45_XPC_SIDE_SERVER);
	CHECK(vayu_f45_xpc_selector_side("clientInterface") == VAYU_F45_XPC_SIDE_CLIENT);
	CHECK(vayu_f45_xpc_selector_side("callStateControllerServerXPCInterface") == VAYU_F45_XPC_SIDE_SERVER);
	CHECK(vayu_f45_xpc_selector_side("xpcInterface") == VAYU_F45_XPC_SIDE_UNKNOWN);
	CHECK(vayu_f45_xpc_selector_side("interfaceWithProtocol:") == VAYU_F45_XPC_SIDE_NONE);
	CHECK(vayu_f45_xpc_selector_side("setInterface:") == VAYU_F45_XPC_SIDE_NONE);
	CHECK(vayu_f45_xpc_selector_side("interface") == VAYU_F45_XPC_SIDE_NONE);
	CHECK(vayu_f45_xpc_selector_side("description") == VAYU_F45_XPC_SIDE_NONE);

	/* NSXPCInterface category scoping prevents unrelated system categories from running */
	CHECK(vayu_f45_xpc_selector_is_telephony_nsxpc("tu_callServicesServerXPCInterface"));
	CHECK(vayu_f45_xpc_selector_is_telephony_nsxpc("csd_callStateControllerServerXPCInterface"));
	CHECK(vayu_f45_xpc_selector_is_telephony_nsxpc("callCenterServerXPCInterface"));
	CHECK(!vayu_f45_xpc_selector_is_telephony_nsxpc("ls_serverXPCInterface"));
	CHECK(!vayu_f45_xpc_selector_is_telephony_nsxpc("bs_clientXPCInterface"));

	/* Ranking & side non-confusion for callstatecontroller (TUCallServicesXPCServer / TUCallCenterXPCServer) */
	int r_exact = vayu_f45_xpc_rank_candidate(
	    "TUCallServicesXPCServer", "TUCallCenterXPCServer", VAYU_F45_XPC_SIDE_SERVER,
	    "TUCallServicesInterface", "callServicesServerXPCInterface", "TUCallServicesXPCServer",
	    true, true, true);
	int r_callcenter_fb = vayu_f45_xpc_rank_candidate(
	    "TUCallServicesXPCServer", "TUCallCenterXPCServer", VAYU_F45_XPC_SIDE_SERVER,
	    "TUCallCenter", "callCenterServerXPCInterface", "TUCallCenterXPCServer",
	    false, true, true);
	int r_csd_family = vayu_f45_xpc_rank_candidate(
	    "TUCallServicesXPCServer", "TUCallCenterXPCServer", VAYU_F45_XPC_SIDE_SERVER,
	    "CSDCallStateController", "serverXPCInterface", "CSDCallStateControllerXPCServer",
	    false, false, false);
	int r_subproto = vayu_f45_xpc_rank_candidate(
	    "TUCallServicesXPCServer", "TUCallCenterXPCServer", VAYU_F45_XPC_SIDE_SERVER,
	    "TURouteController", "routeControllerServerXPCInterface", "TURouteControllerXPCServer",
	    false, false, true);
	int r_wrong_side = vayu_f45_xpc_rank_candidate(
	    "TUCallServicesXPCServer", "TUCallCenterXPCServer", VAYU_F45_XPC_SIDE_SERVER,
	    "TUCallServicesInterface", "callServicesClientXPCInterface", "TUCallServicesXPCClient",
	    false, false, false);
	int r_unrelated = vayu_f45_xpc_rank_candidate(
	    "TUCallServicesXPCServer", "TUCallCenterXPCServer", VAYU_F45_XPC_SIDE_SERVER,
	    "TUConversationManagerXPCClient", "conversationManagerServerXPCInterface", "TUConversationManagerXPCServer",
	    false, false, false);

	CHECK(r_exact > r_callcenter_fb);
	CHECK(r_callcenter_fb > r_csd_family);
	CHECK(r_csd_family > r_subproto);
	CHECK(r_subproto > 0);
	CHECK(r_wrong_side == 0);
	CHECK(r_unrelated == 0);

	/* Client side ranking for TUCallServicesXPCClient / TUCallCenterXPCClient */
	int r_cli_exact = vayu_f45_xpc_rank_candidate(
	    "TUCallServicesXPCClient", "TUCallCenterXPCClient", VAYU_F45_XPC_SIDE_CLIENT,
	    "TUCallServicesInterface", "callServicesDaemonObserverXPCInterface", "TUCallServicesXPCClient",
	    true, true, true);
	int r_cli_csd = vayu_f45_xpc_rank_candidate(
	    "TUCallServicesXPCClient", "TUCallCenterXPCClient", VAYU_F45_XPC_SIDE_CLIENT,
	    "CSDCallStateController", "clientXPCInterface", "CSDCallStateControllerXPCClient",
	    false, false, false);
	int r_cli_wrong = vayu_f45_xpc_rank_candidate(
	    "TUCallServicesXPCClient", "TUCallCenterXPCClient", VAYU_F45_XPC_SIDE_CLIENT,
	    "TUCallServicesInterface", "callServicesServerXPCInterface", "TUCallServicesXPCServer",
	    false, false, false);
	CHECK(r_cli_exact > r_cli_csd);
	CHECK(r_cli_csd > 0);
	CHECK(r_cli_wrong == 0);

	/* Fallback NSSecureCoding class whitelist */
	CHECK(vayu_f45_xpc_secure_class_allowed("TUProxyCall"));
	CHECK(vayu_f45_xpc_secure_class_allowed("CSDCall"));
	CHECK(vayu_f45_xpc_secure_class_allowed("CXCallUpdate"));
	CHECK(vayu_f45_xpc_secure_class_allowed("CNContact"));
	CHECK(vayu_f45_xpc_secure_class_allowed("IMHandle"));
	CHECK(!vayu_f45_xpc_secure_class_allowed("UIView"));
	CHECK(!vayu_f45_xpc_secure_class_allowed(NULL));
}

static void
test_i16_cmdline_en2_and_budget(void)
{
	/* Exact live flashed i16-f43b/f44 payload cmdline (3539 B) + vayu_en2_isolate=1 (+19 B),
	 * without the four arguments of the removed App Store code (3506 B) */
	static const char kLiveF45Cmdline[] =
	    "ufs=2 root_apfs=ufs_darwin ufs_write=1 var_store=1 bootcpu=7 cpus=8 vtimer_intid=19 "
	    "vayu_fp_f15=2 touchscreen=1 nvt_qup=1 gpu=1 vayu_gpu=1 vayu_cmd_db=0x85f20000 battery=1 "
	    "buttons=1 cpufreq=1 cpufreq_vayu=1 vayu_wled=2 usb_handover=1 usbnet_static=1 usbnet_cmd=1 "
	    "bcb_reboot=1 sweetd=1 stop_deadline=10 var_hfs=1 vayu_audio_mi2s=1 vayu_audio=4 vayu_jack=3 "
	    "vayu_jack_pins=1 vayu_sound=5 vayu_audio_amp=1 vayu_audio_xnu_tlmm=1 vayu_sound_keep=1 "
	    "cam=5 vayu_cam_f15=2 vayu_camera=6 vayu_camera_af=1 vayu_camera_fps=30 "
	    "vayu_camera_xnu_tlmm=1 vayu_cam_pins=1 motion_orient=2 fb_120=1 fb_early=1 t120=1 "
	    "t120_vel=1 touch_hz=240 vayu_ddr=1 vayu_vsync=2 msgbuf=1048576 wlan.debug.generate-mac "
	    "vayu_bt_loader=2 vayu_bt=9 vayu_bt_keep=1 vayu_bt_wait=8 vayu_bt_vsc=2 vayu_modem=3 "
	    "vayu_modem_listen=3600 vayu_modem_chan=1 vayu_wifi=2 vayu_rmtfs=2 vayu_cell_wait=60 "
	    "vayu_cell_online=1 vayu_cell_provision=1 vayu_cell_register=1 vayu_wifi_qdss=1 "
	    "vayu_wifi_wmi=8 vayu_wifi_mac=1 vayu_wifi_pmk_file=1 vayu_wifi_bdf_name=bd_j20s.bin "
	    "vayu_sms=1 vayu_sms_routes=1 vayu_wifi_dhcp=2 vayu_nfc_pins=1 vayu_nfc_xnu_tlmm=1 "
	    "vayu_nfc_ios=2 vayu_nfc_f15=1 ct_policy=1 vayu_cell_ntp=1 vayu_wifi_a80211=2 "
	    "vayu_fp_gf_real=1 vayu_thermal_hot=80 vayu_cell_apn=internet vayu_bb=1 fw_part=1 "
	    "vayu_modem_fw_wait=60 vayu_modem_keep=1 vayu_cam_uw=1 vayu_cam_uw_pin=1 cam_uw_dev=1 "
	    "vayu_bt_vsc_dup=16 vayu_haptic=3 torch=3 torch_ma=125 var_fsck=1 vayu_hfs_clean_unmount=1 "
	    "jb_prep=1 persona_lax=1 vayu_ui_f15=1 gnss_xtra=1 "
	    "ufs_var_native=1 var_apfs=1 vayu_chg_enable=1 vayu_wifi_var_persist=1 vayu_ipa=1 "
	    "vayu_ipa_qmi=4 vayu_ipa_seq=3 vayu_ipa_post_auth_ms=8000 vayu_ipa_data=1 vayu_wds=1 "
	    "vayu_ipv4_only=1 vayu_ipa_qmi_vendor_acks=1 vayu_cell_start_retry=1 "
	    "vayu_cell_start_timeout_ms=120000 vayu_ipa_filter_accept=1 vayu_ipa_excp_route=1 "
	    "vayu_cell_wds_sub=1 vayu_ipa_ap_wan_route=1 vayu_ipa_dl_fix5=2 vayu_wds_default=1 "
	    "vayu_call=2 vayu_call_dial=2 vayu_call_type=1 vayu_call_bind_sub=1 vayu_call_audio=1 "
	    "vayu_voice_real=1 vayu_sms_real=1 vayu_fp_real=2 vayu_fp_tz_only=1 vayu_fp_bio_ta=1 "
	    "vayu_cell_configd=1 vayu_fps_fix2=1 t120_scroll=3 ct_lte=1 vayu_cell_mg=1 vayu_ctshim=1 "
	    "vayu_cell_data_ctl=1 vayu_bio_mg=1 vayu_bio=1 vayu_fp_biometrickit=2 fb_rf=1 vayu_fp_pwr=1 "
	    "vayu_fp_rst=2 vayu_passcode=1 fb_strip=1 vayu_cell_lte_pref=1 cam_beauty=2 cam_nr=1 "
	    "cam_still_settle=1 vayu_cam_rec_fix=1 vayu_mic=1 vayu_fp_gf_op_id=1 cam_merge=1 "
	    "fb_off_quiet=1 fb_surface_wait_ms=12 fb_surface_wait_l0=1 vayu_bio_unlock=1 ct_rat_fix=1 "
	    "vayu_bt_ble_pay=1 vayu_bt_dt=1 vayu_pay_dblclick=1 vayu_cam_photo_jpeg=1 fb_queue=3 "
	    "vayu_l3_hyst=1 icons_fix=1 vayu_cam_rec_audio=1 vayu_modem_delay=15 vayu_cam_look=1 "
	    "vayu_cam_05x=1 vayu_usb_recover=1 vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1 vayu_replay_enc=1 "
	    "vayu_fbstream=1 vayu_memfloor=128 vayu_gpu_fair_ms=30 t120_link=2 fb_threads=4 "
	    "fb_120_idle=1 cpu_suspend=2 vayu_usb_stable=1 vayu_chg_sdp_cap=1 boot_menu=1 "
	    "boot_menu_efi=1 boot_menu_multi=1 boot_menu29=1 vayu_cam_05x_harden=1 "
	    "vayu_gcam_hdrplus=1 vayu_replay_local_mux=2 vayu_replay_dcim_mirror=1 vayu_replay_fb_feed=1 "
	    "vayu_sdp_below=10 vayu_f37=1 vayu_f38=1 vayu_f39_hw=1 vayu_f41_conn=1 vayu_bt_airpods=1 "
	    "vayu_usb_mux=1 vayu_usb_apple_vid=1 vayu_lockdown_f39=1 vayu_fb_cap_sid=1 "
	    "vayu_cam_05x_f41=1 vayu_cam_05x_f42=1 vayu_bio_unlock_f41=1 vayu_wifi_linkloss=1 "
	    "vayu_cell_failover=1 vayu_voice_f41=1 vayu_i16_power_save=1 vayu_ruca_scoped=2 "
	    "usbnet_log=1 vayu_f43=1 vayu_f20=1 vayu_fp_ta_no_assign=1 vayu_cam_flash=1 "
	    "vayu_torch_fix=2 vayu_cam_torch_sync=1 vayu_en2_isolate=1";

	struct vayu_f45_cmdline_audit a = vayu_f45_cmdline_audit_eval(kLiveF45Cmdline);
	CHECK(a.raw_len == 3506U);
	CHECK(a.total_with_suffix == 3861U);
	CHECK(a.pack_margin == 89);
	CHECK(a.xnu_margin == 234);
	CHECK(a.within_pack_cap);
	CHECK(a.within_xnu_cap);
	CHECK(a.has_en2_isolate);
	CHECK(a.has_wifi_linkloss);
	CHECK(a.has_cell_failover);
	CHECK(a.has_voice_f41);
	CHECK(a.has_power_save);
	CHECK(a.outdoor_ready);

	/* Missing vayu_en2_isolate=1 -> outdoor_ready MUST be false */
	struct vayu_f45_cmdline_audit b = vayu_f45_cmdline_audit_eval(
	    "vayu_wifi_linkloss=1 vayu_cell_failover=1 vayu_voice_f41=1 vayu_i16_power_save=1");
	CHECK(!b.has_en2_isolate);
	CHECK(!b.outdoor_ready);

	/* Substring trap: vayu_en2_isolate=10 or xvayu_en2_isolate=1 must NOT match */
	CHECK(!vayu_f45_cmdline_has_token("vayu_en2_isolate=10", "vayu_en2_isolate=1"));
	CHECK(!vayu_f45_cmdline_has_token("xvayu_en2_isolate=1", "vayu_en2_isolate=1"));

	/* Over-budget check (> 3595 B raw -> +355 > 3950 B) */
	char big[3620];
	memset(big, 'a', sizeof(big) - 1U);
	big[sizeof(big) - 1U] = '\0';
	struct vayu_f45_cmdline_audit c = vayu_f45_cmdline_audit_eval(big);
	CHECK(!c.within_pack_cap);
	CHECK(c.pack_margin < 0);
	CHECK(!c.outdoor_ready);
}

int
main(void)
{
	test_wifi_sta_fail_closed();
	test_wifi_configd_scrub_fsm();
	test_wda_dl_agg_cell_failover();
	test_apphang_xpc_class_scan_and_ranking();
	test_i16_cmdline_en2_and_budget();

	printf("[test_f45_10] checks=%u fails=%u\n", g_checks, g_fails);
	return g_fails == 0U ? 0 : 1;
}

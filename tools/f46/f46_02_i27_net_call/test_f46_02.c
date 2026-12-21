/*
 * test_f46_02.c — Host C11 unit test suite for Track F46-02
 * (iOS 27 net_test + ctshimd + apphangd native XPC callstatecontroller + launchd registration)
 *
 * Build & run with BOTH GCC and Clang:
 *   gcc   -std=c11 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -O1 -g \
 *         -I . -I ../../f41-work/f41_04_i16_street_cell_wifi_power -I ../../f45-work/f45_10_i16_outdoor_fixes \
 *         test_f46_02.c -o test_f46_02_gcc && ./test_f46_02_gcc
 *   clang -std=c11 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -O1 -g \
 *         -I . -I ../../f41-work/f41_04_i16_street_cell_wifi_power -I ../../f45-work/f45_10_i16_outdoor_fixes \
 *         test_f46_02.c -o test_f46_02_clang && ./test_f46_02_clang
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_street_net_power_logic.h"
#include "vayu_i16_outdoor_f45_logic.h"
#include "vayu_i27_net_call_f46_logic.h"

static unsigned g_checks = 0U;
static unsigned g_fails = 0U;

#define CHECK(cond) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

static void
test_bootarg_parser_and_umbrellas(void)
{
	uint32_t v = 99U;

	/* Strict token boundaries */
	CHECK(!vayu_f46_bootarg_u32(NULL, "vayu_cell27", &v));
	CHECK(!vayu_f46_bootarg_u32("", "vayu_cell27", &v));
	CHECK(!vayu_f46_bootarg_u32("my_vayu_cell27=1 vayu_cell27_extra=1", "vayu_cell27", &v));
	CHECK(!vayu_f46_bootarg_u32("vayu_cell27=abc", "vayu_cell27", &v));
	CHECK(vayu_f46_bootarg_u32("vayu_cell27=1", "vayu_cell27", &v) && v == 1U);
	/* Last occurrence wins (matches XNU PE_parse_boot_argn override semantics) */
	CHECK(vayu_f46_bootarg_u32("vayu_cell_failover=1 foo=2 vayu_cell_failover=0", "vayu_cell_failover", &v) && v == 0U);

	/* 1. net_test default OFF */
	{
		struct vayu_f46_net_test_cfg c = vayu_f46_resolve_net_test_cfg("xnu=12377 vayu27=1");
		CHECK(!c.cell_configd);
		CHECK(!c.cell_failover);
		CHECK(!c.lte_fix);
		CHECK(!c.selftest);
		CHECK(!c.ntp_en);
		CHECK(!c.i27_umbrella_active);
	}
	/* 2. net_test iOS 27 live daily cmdline (vayu_cell27=1 vayu_cell27_data=1 vayu_i27_f43=1) */
	{
		struct vayu_f46_net_test_cfg c = vayu_f46_resolve_net_test_cfg(
		    "xnu=12377 vayu27=1 vayu_cell27=1 vayu_i27_f43=1 vayu_cell27_data=1");
		CHECK(c.i27_umbrella_active);
		CHECK(c.cell_configd);
		CHECK(c.cell_failover);
		CHECK(c.lte_fix);
		CHECK(!c.selftest);
		CHECK(!c.ntp_en);
	}
	/* 3. net_test iOS 27 outdoor umbrella (vayu_cell27=1 vayu_cell27_outdoor=1) */
	{
		struct vayu_f46_net_test_cfg c = vayu_f46_resolve_net_test_cfg(
		    "vayu_cell27=1 vayu_cell27_outdoor=1 vayu_cell_ntp=1");
		CHECK(c.i27_umbrella_active);
		CHECK(c.cell_configd);
		CHECK(c.cell_failover);
		CHECK(c.lte_fix);
		CHECK(c.ntp_en);
	}
	/* 4. Explicit =0 ALWAYS wins over i27 umbrella */
	{
		struct vayu_f46_net_test_cfg c = vayu_f46_resolve_net_test_cfg(
		    "vayu_cell_configd=0 vayu_cell_failover=0 vayu_lte_fix=0 vayu_cell27=1 vayu_cell27_data=1 vayu_i27_f43=1");
		CHECK(c.i27_umbrella_active);
		CHECK(!c.cell_configd);
		CHECK(!c.cell_failover);
		CHECK(!c.lte_fix);
	}
	/* 5. vayu_cell27_data=1 WITHOUT vayu_cell27=1 stays OFF */
	{
		struct vayu_f46_net_test_cfg c = vayu_f46_resolve_net_test_cfg("vayu_cell27_data=1");
		CHECK(!c.i27_umbrella_active);
		CHECK(!c.cell_configd);
		CHECK(!c.cell_failover);
	}
	/* 6. ctshimd umbrella & explicit =0 override */
	{
		struct vayu_f46_ctshim_cfg def = vayu_f46_resolve_ctshim_cfg("xnu=12377");
		CHECK(!def.hotspot_fix && !def.voice_f41);

		struct vayu_f46_ctshim_cfg i27 = vayu_f46_resolve_ctshim_cfg(
		    "vayu_cell27=1 vayu_i27_f43=1 vayu_cell27_data=1");
		CHECK(i27.hotspot_fix && i27.voice_f41);

		struct vayu_f46_ctshim_cfg out = vayu_f46_resolve_ctshim_cfg(
		    "vayu_cell27=1 vayu_cell27_outdoor=1");
		CHECK(out.hotspot_fix && out.voice_f41);

		struct vayu_f46_ctshim_cfg ovr = vayu_f46_resolve_ctshim_cfg(
		    "vayu_cell27=1 vayu_i27_f43=1 vayu_hotspot_fix=0 vayu_voice_f41=0");
		CHECK(!ovr.hotspot_fix && !ovr.voice_f41);
	}
	/* 7. apphangd umbrella & explicit =0 override */
	{
		struct vayu_f46_apphang_cfg def = vayu_f46_resolve_apphang_cfg("xnu=12377");
		CHECK(!def.calls_fix && !def.voice_f41);

		struct vayu_f46_apphang_cfg i27 = vayu_f46_resolve_apphang_cfg("vayu_i27_f43=1");
		CHECK(i27.calls_fix && i27.voice_f41);

		struct vayu_f46_apphang_cfg out = vayu_f46_resolve_apphang_cfg(
		    "vayu_cell27=1 vayu_cell27_outdoor=1");
		CHECK(out.calls_fix && out.voice_f41);

		struct vayu_f46_apphang_cfg ovr = vayu_f46_resolve_apphang_cfg(
		    "vayu_i27_f43=1 vayu_calls_fix=0 vayu_voice_f41=0");
		CHECK(!ovr.calls_fix && !ovr.voice_f41);
	}
}

static void
test_i27_wifi_sta_fail_closed_and_enoent_fallback(void)
{
	enum vayu_f46_wifi_sta_source src = 0;

	/* 1. sysctl present & state=4 -> UP */
	{
		const char *s = "state=4 active=1 mode=2 have=1 chan=36 band=5 rssi=-52\n";
		bool ok4 = vayu_f45_wifi_sta_linked_from_sysctl(0, s, strlen(s));
		CHECK(ok4);
		CHECK(vayu_f46_i27_wifi_sta_linked(0, false, ok4, false, 0U, &src));
		CHECK(src == VAYU_F46_WIFI_SRC_SYSCTL_UP);
	}
	/* 2. sysctl present & state=0 / state=40 -> DOWN even if en0 flags look UP|RUNNING! */
	{
		const char *s0 = "state=0 active=0 mode=2";
		const char *s40 = "state=40 active=1";
		bool ok0 = vayu_f45_wifi_sta_linked_from_sysctl(0, s0, strlen(s0));
		bool ok40 = vayu_f45_wifi_sta_linked_from_sysctl(0, s40, strlen(s40));
		CHECK(!ok0 && !ok40);
		CHECK(!vayu_f46_i27_wifi_sta_linked(0, false, ok0, true,
		    VAYU_F46_IFF_UP_BIT | VAYU_F46_IFF_RUNNING_BIT, &src));
		CHECK(src == VAYU_F46_WIFI_SRC_SYSCTL_DOWN);
	}
	/* 3. sysctl EPERM (non-ENOENT error) -> STRICTLY FAIL-CLOSED even if en0 flags look UP|RUNNING */
	{
		CHECK(!vayu_f46_i27_wifi_sta_linked(-1, false, false, true,
		    VAYU_F46_IFF_UP_BIT | VAYU_F46_IFF_RUNNING_BIT, &src));
		CHECK(src == VAYU_F46_WIFI_SRC_SYSCTL_ERR_CLOSE);
	}
	/* 4. sysctl ENOENT (unpatched i27 kernel) -> kernel SIOCGIFFLAGS(en0) fallback */
	{
		/* Home Wi-Fi UP + RUNNING (F45-09 W2 n->up == true) -> UP */
		CHECK(vayu_f46_i27_wifi_sta_linked(-1, true, false, true,
		    VAYU_F46_IFF_UP_BIT | VAYU_F46_IFF_RUNNING_BIT, &src));
		CHECK(src == VAYU_F46_WIFI_SRC_IF_RUNNING_UP);

		/* Outdoors: F45-09 W2 cleared IFF_RUNNING (IFF_UP only) -> DOWN */
		CHECK(!vayu_f46_i27_wifi_sta_linked(-1, true, false, true,
		    VAYU_F46_IFF_UP_BIT, &src));
		CHECK(src == VAYU_F46_WIFI_SRC_IF_RUNNING_DOWN);

		/* Admin down (IFF_RUNNING without IFF_UP) -> DOWN */
		CHECK(!vayu_f46_i27_wifi_sta_linked(-1, true, false, true,
		    VAYU_F46_IFF_RUNNING_BIT, &src));
		CHECK(src == VAYU_F46_WIFI_SRC_IF_RUNNING_DOWN);

		/* SIOCGIFFLAGS failed -> FAIL-CLOSED */
		CHECK(!vayu_f46_i27_wifi_sta_linked(-1, true, false, false, 0U, &src));
		CHECK(src == VAYU_F46_WIFI_SRC_IF_ERR_CLOSE);
	}
}

static void
test_outdoor_failover_and_configd_scrub_e2e(void)
{
	struct vayu_f45_wifi_scrub_state scrub;
	struct vayu_f45_wifi_scrub_actions sact;
	struct vayu_f41_failover_decision dec;
	uint32_t ip_h = 0U;

	vayu_f45_wifi_scrub_state_init(&scrub);

	/* Service UUID guard: en0 Wi-Fi only, NEVER cellular service or pdp_ip0 or en2 */
	CHECK(vayu_f45_service_is_en0_wifi("WIFI-UUID-1", "5EE7C0DE-0000-4000-8000-000000000002", "en0"));
	CHECK(!vayu_f45_service_is_en0_wifi("5EE7C0DE-0000-4000-8000-000000000002",
	    "5EE7C0DE-0000-4000-8000-000000000002", "en0"));
	CHECK(!vayu_f45_service_is_en0_wifi("CELL-UUID", "5EE7C0DE-0000-4000-8000-000000000002", "pdp_ip0"));
	CHECK(!vayu_f45_service_is_en0_wifi("USB-UUID", "5EE7C0DE-0000-4000-8000-000000000002", "en2"));

	/* Tick 1 (at home on Wi-Fi): no scrub, pdp_ip0 stays PrimaryRank=Last */
	sact = vayu_f45_wifi_configd_scrub_step(true, &scrub, true, true, true, true);
	CHECK(!sact.scrub_now);
	dec = vayu_f41_cell_failover_eval(true, VAYU_F41_RANK_LAST, VAYU_F41_PRIM_EN0,
	    true, true, true, 1U, true, 2U);
	CHECK(!dec.force_republish && dec.target_rank == VAYU_F41_RANK_LAST);

	/* Tick 2 (walk outdoors -> staUp drops true -> false while configd still holds stale en0 keys):
	 * 0-tick drop edge triggers immediate scrub + pdp_ip0 PrimaryRank="First" promotion! */
	sact = vayu_f45_wifi_configd_scrub_step(true, &scrub, false, true, true, true);
	CHECK(sact.scrub_now && sact.link_drop_edge);
	CHECK(sact.set_en0_link_inactive && sact.remove_en0_ipv4 && sact.remove_wifi_svc_ipv4_dns);
	CHECK(sact.demote_wifi_rank_fallback && sact.force_cell_republish);

	dec = vayu_f41_cell_failover_eval(true, VAYU_F41_RANK_LAST, VAYU_F41_PRIM_EN0,
	    true, true, false, 1U, true, 2U);
	CHECK(dec.force_republish);
	CHECK(dec.target_rank == VAYU_F41_RANK_FIRST);
	CHECK(dec.stale_private_dns_detected);

	/* RFC1918 DNS guard check */
	CHECK(vayu_f41_parse_ipv4_host("192.168.1.1", &ip_h) && vayu_f41_ipv4_is_private(ip_h));
	CHECK(vayu_f41_parse_ipv4_host("10.0.0.1", &ip_h) && vayu_f41_ipv4_is_private(ip_h));
	CHECK(vayu_f41_parse_ipv4_host("169.254.1.2", &ip_h) && vayu_f41_ipv4_is_private(ip_h));
	CHECK(vayu_f41_parse_ipv4_host("77.88.8.8", &ip_h) && !vayu_f41_ipv4_is_private(ip_h));
	CHECK(vayu_f41_parse_ipv4_host("8.8.8.8", &ip_h) && !vayu_f41_ipv4_is_private(ip_h));

	/* Tick 3 (back home -> Wi-Fi linked & en0 active with IPv4): restores pdp_ip0 PrimaryRank=Last */
	sact = vayu_f45_wifi_configd_scrub_step(true, &scrub, true, true, true, true);
	CHECK(!sact.scrub_now);
	dec = vayu_f41_cell_failover_eval(true, VAYU_F41_RANK_FIRST, VAYU_F41_PRIM_PDP,
	    true, true, true, 2U, false, 2U);
	CHECK(dec.force_republish && dec.target_rank == VAYU_F41_RANK_LAST);
}

static void
test_apphang_native_xpc_callstatecontroller(void)
{
	/* Class candidate filtering (TU*, CSD*, CX*, CallKit/CallServices/TelephonyUtilities images) */
	CHECK(vayu_f45_xpc_class_candidate("TUCallServicesInterface", NULL, false));
	CHECK(vayu_f45_xpc_class_candidate("CSDCallStateController", NULL, false));
	CHECK(vayu_f45_xpc_class_candidate("CXCallController", NULL, false));
	CHECK(vayu_f45_xpc_class_candidate("CustomHelper", "/System/Library/Frameworks/CallKit.framework/CallKit", false));
	CHECK(!vayu_f45_xpc_class_candidate("UIView", "/System/Library/PrivateFrameworks/UIKitCore.framework/UIKitCore", false));

	/* "observer" contains "server" — MUST classify as CLIENT, never SERVER! */
	CHECK(vayu_f45_xpc_selector_side("callServicesDaemonObserverXPCInterface") == VAYU_F45_XPC_SIDE_CLIENT);
	CHECK(vayu_f45_xpc_selector_side("callServicesDaemonDelegateXPCInterface") == VAYU_F45_XPC_SIDE_SERVER);
	CHECK(vayu_f45_xpc_protocol_side("TUCallServicesXPCClient") == VAYU_F45_XPC_SIDE_CLIENT);
	CHECK(vayu_f45_xpc_protocol_side("TUCallServicesXPCServer") == VAYU_F45_XPC_SIDE_SERVER);
	CHECK(vayu_f45_xpc_protocol_side("CSDCallStateControllerObserver") == VAYU_F45_XPC_SIDE_CLIENT);

	/* Ranking & strict side non-confusion */
	int s_exact = vayu_f45_xpc_rank_candidate("TUCallServicesXPCServer", "TUCallCenterXPCServer",
	    VAYU_F45_XPC_SIDE_SERVER, "TUCallServicesInterface", "callServicesServerXPCInterface",
	    "TUCallServicesXPCServer", true, true, true);
	int s_fb = vayu_f45_xpc_rank_candidate("TUCallServicesXPCServer", "TUCallCenterXPCServer",
	    VAYU_F45_XPC_SIDE_SERVER, "TUCallCenter", "callCenterServerXPCInterface",
	    "TUCallCenterXPCServer", false, true, false);
	int s_family = vayu_f45_xpc_rank_candidate("TUCallServicesXPCServer", "TUCallCenterXPCServer",
	    VAYU_F45_XPC_SIDE_SERVER, "CSDCallStateController", "callServicesDaemonDelegateXPCInterface",
	    "CSDCallStateControllerDaemonDelegate", false, false, false);
	int s_wrong_side = vayu_f45_xpc_rank_candidate("TUCallServicesXPCServer", "TUCallCenterXPCServer",
	    VAYU_F45_XPC_SIDE_SERVER, "TUCallServicesInterface", "callServicesClientXPCInterface",
	    "TUCallServicesXPCClient", false, false, false);

	CHECK(s_exact > s_fb);
	CHECK(s_fb > s_family);
	CHECK(s_family >= 650);
	CHECK(s_wrong_side == 0);

	/* Expanded NSSecureCoding fallback whitelist */
	CHECK(vayu_f45_xpc_secure_class_allowed("TUCall"));
	CHECK(vayu_f45_xpc_secure_class_allowed("CSDCall"));
	CHECK(vayu_f45_xpc_secure_class_allowed("CXHandle"));
	CHECK(vayu_f45_xpc_secure_class_allowed("NWEndpoint"));
	CHECK(!vayu_f45_xpc_secure_class_allowed("UIApplication"));
}

static void
test_launchd_registration_and_mach_invariants(void)
{
	/* Self-validate F46-02 MachServices table */
	CHECK(vayu_f46_validate_mach_tables() == 0U);
	CHECK(VAYU_F46_CTSHIMD_MACH_COUNT == 2U);
	CHECK(VAYU_F46_APPHANGD_MACH_COUNT == 10U);

	/* Claimed service lookup */
	CHECK(vayu_f46_is_claimed_mach_service("com.apple.commcenter.coretelephony.xpc"));
	CHECK(vayu_f46_is_claimed_mach_service("com.apple.commcenter.xpc"));
	CHECK(vayu_f46_is_claimed_mach_service("com.apple.telephonyutilities.callservicesdaemon.callstatecontroller"));
	CHECK(!vayu_f46_is_claimed_mach_service("com.apple.identityservicesd.embedded.auth"));
	CHECK(!vayu_f46_is_claimed_mach_service("com.apple.bluetooth.xpc"));

	/* Strict opt-in boot-arg gate for vayu_launchd_merge registration */
	CHECK(!vayu_f46_launchd_daemons_enabled(NULL));
	CHECK(!vayu_f46_launchd_daemons_enabled("xnu=12377 nbdroot_launchd_merge=1"));
	CHECK(!vayu_f46_launchd_daemons_enabled("xnu=12377 vayu_cell27=1"));
	CHECK(vayu_f46_launchd_daemons_enabled("xnu=12377 vayu_cell27=1 vayu_cell27_data=1"));
	CHECK(vayu_f46_launchd_daemons_enabled("xnu=12377 vayu_cell27=1 vayu_cell27_outdoor=1"));
	CHECK(vayu_f46_launchd_daemons_enabled("xnu=12377 vayu_cell27=1 vayu_i27_f43=1"));
	CHECK(vayu_f46_launchd_daemons_enabled("xnu=12377 vayu_cell27_daemons=1"));
	/* Explicit =0 ALWAYS wins */
	CHECK(!vayu_f46_launchd_daemons_enabled("xnu=12377 vayu_cell27=1 vayu_cell27_data=1 vayu_cell27_daemons=0"));
}

int
main(void)
{
	test_bootarg_parser_and_umbrellas();
	test_i27_wifi_sta_fail_closed_and_enoent_fallback();
	test_outdoor_failover_and_configd_scrub_e2e();
	test_apphang_native_xpc_callstatecontroller();
	test_launchd_registration_and_mach_invariants();

	printf("[test_f46_02] checks=%u fails=%u\n", g_checks, g_fails);
	return g_fails == 0U ? 0 : 1;
}

/*
 * test_f47_06.c -- Host C11 ASan+UBSan unit + fuzz test suite for Track F47-06
 * (vayu_i27_f47_launchd_logic.h).
 *
 * Build & run (GCC and Clang):
 *   gcc   -std=c11 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -O1 -g test_f47_06.c -o test_f47_06_gcc && ./test_f47_06_gcc
 *   clang -std=c11 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -O1 -g test_f47_06.c -o test_f47_06_clang && ./test_f47_06_clang
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_i27_f47_launchd_logic.h"

static unsigned g_checks = 0U;
static unsigned g_fails = 0U;

#define CHECK(expr) do { \
	g_checks++; \
	if (!(expr)) { \
		g_fails++; \
		fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr); \
	} \
} while (0)

static void
test_static_tables(void)
{
	CHECK(vf47_self_validate() == 0U);
	CHECK(vf47_is_ctshimd_mach_service("com.apple.commcenter.xpc"));
	CHECK(vf47_is_ctshimd_mach_service("com.apple.commcenter.coretelephony.xpc"));
	CHECK(!vf47_is_ctshimd_mach_service("com.apple.commcenter.other"));
	CHECK(!vf47_is_ctshimd_mach_service(NULL));
	CHECK(!vf47_is_ctshimd_mach_service(""));

	CHECK(vf47_is_apphangd_mach_service("com.apple.telephonyutilities.callservicesdaemon.callstatecontroller"));
	CHECK(vf47_is_apphangd_mach_service("com.apple.telephonyutilities.callservicesdaemon.neighborhood-activities"));
	CHECK(!vf47_is_apphangd_mach_service("com.apple.identityservicesd.desktop.auth"));
	CHECK(!vf47_is_apphangd_mach_service("com.apple.telephonyutilities.callservicesdaemon.voip"));
	CHECK(vf47_is_claimed_mach_service("com.apple.commcenter.xpc"));
	CHECK(vf47_is_claimed_mach_service("com.apple.telephonyutilities.callservicesdaemon.callcapabilities"));
	CHECK(!vf47_is_claimed_mach_service("com.apple.SpringBoard"));

	CHECK(vf47_is_conflict_stock_label("com.apple.CommCenter"));
	CHECK(vf47_is_conflict_stock_label("com.apple.telephonyutilities.callservicesd"));
	CHECK(!vf47_is_conflict_stock_label("com.apple.identityservicesd"));
	CHECK(vf47_is_conflict_stock_key("/System/Library/LaunchDaemons/com.apple.CommCenter.plist"));
	CHECK(vf47_is_conflict_stock_key("/System/Library/LaunchDaemons/com.apple.telephonyutilities.callservicesd.plist"));
	CHECK(!vf47_is_conflict_stock_key("/System/Library/LaunchDaemons/com.hakios.ctshimd.plist"));
}

static void
test_bootarg_parser(void)
{
	int64_t v = 0;

	CHECK(!vf47_bootarg_get_int(NULL, "vayu_ir", &v));
	CHECK(!vf47_bootarg_get_int("", "vayu_ir", &v));
	CHECK(!vf47_bootarg_get_int("vayu_ir27=1", "vayu_ir", &v));
	CHECK(!vf47_bootarg_get_int("my_vayu_ir=1", "vayu_ir", &v));
	CHECK(!vf47_bootarg_get_int("vayu_ir=1abc", "vayu_ir", &v));
	CHECK(!vf47_bootarg_get_int("vayu_ir=", "vayu_ir", &v));

	CHECK(vf47_bootarg_get_int("vayu_ir=1", "vayu_ir", &v) && v == 1);
	CHECK(vf47_bootarg_get_int("foo=1\tvayu_ir=0x2a\nbar=2", "vayu_ir", &v) && v == 42);
	/* Last-wins semantics */
	CHECK(vf47_bootarg_get_int("sapd=2 vayu_i27_f38=1 sapd=0", "sapd", &v) && v == 0);
	CHECK(vf47_bootarg_get_int("sapd=0 sapd=2", "sapd", &v) && v == 2);
	CHECK(vf47_bootarg_get_int("x=-5", "x", &v) && v == -5);
	CHECK(vf47_bootarg_get_int("x=+7", "x", &v) && v == 7);
}

static void
test_pid1_safe_launchd_merge_policy(void)
{
	/* Exact live i27-f46 daily cmdline snippet: MUST NOT auto-inject cell daemons or lsreg into PID 1! */
	const char *daily_i27 =
	    "xnu=12377 vayu_i27_f38=1 nbdroot_launchd_merge=1 sapd=2 vayu_preboot=1 "
	    "vayu_prefs27=1 vayu_cell27=1 vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1 "
	    "vayu_i27_f43=1 vayu_cell27_data=1 vayu_cell27_outdoor=1";

	struct vf47_launchd_merge_policy p = vf47_resolve_launchd_merge_policy(daily_i27);
	CHECK(p.merge_enabled);
	CHECK(!p.register_cell_daemons);
	CHECK(!p.register_lsreg_in_launchd);
	CHECK(p.require_roundtrip_validate);
	CHECK(p.require_zero_mach_dups);
	CHECK(p.strip_all_disabled_mach);

	/* Explicit opt-in ONLY */
	p = vf47_resolve_launchd_merge_policy("nbdroot_launchd_merge=1 vayu_f47_cell_daemons=1");
	CHECK(p.merge_enabled);
	CHECK(p.register_cell_daemons);
	CHECK(!p.register_lsreg_in_launchd);

	/* Explicit =0 wins over earlier =1 */
	p = vf47_resolve_launchd_merge_policy("nbdroot_launchd_merge=1 vayu_f47_cell_daemons=1 vayu_f47_cell_daemons=0");
	CHECK(!p.register_cell_daemons);

	p = vf47_resolve_launchd_merge_policy("nbdroot_launchd_merge=1 vayu_f47_lsreg_launchd=1");
	CHECK(p.register_lsreg_in_launchd);
	CHECK(!p.register_cell_daemons);
}

static void
test_preboot_spawn_policy(void)
{
	/* Daily i27 with vayu_preboot=1 + vayu_ir=1 + sapd=2 -> spawns sapd + lsreg, NOT net_test */
	struct vf47_preboot_spawn_policy s = vf47_resolve_preboot_spawns(
	    "vayu_preboot=1 vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1 sapd=2 vayu_cell27=1");
	CHECK(s.preboot_enabled);
	CHECK(s.spawn_lsreg);
	CHECK(!s.spawn_net_test);
	CHECK(s.spawn_sapd);
	CHECK(s.sapd_trigger == VF47_SAPD_BY_SAPD2);

	/* sapd=0 overrides vayu_i27_f38=1 and earlier sapd=2 */
	s = vf47_resolve_preboot_spawns("vayu_preboot=1 vayu_i27_f38=1 sapd=2 sapd=0");
	CHECK(!s.spawn_sapd);
	CHECK(s.sapd_trigger == VF47_SAPD_OFF);

	/* vayu_sapd27=1 and vayu_i27_f38=1 fallbacks */
	s = vf47_resolve_preboot_spawns("vayu_preboot=1 vayu_sapd27=1");
	CHECK(s.spawn_sapd && s.sapd_trigger == VF47_SAPD_BY_VAYU_SAPD27);
	s = vf47_resolve_preboot_spawns("vayu_preboot=1 vayu_i27_f38=1");
	CHECK(s.spawn_sapd && s.sapd_trigger == VF47_SAPD_BY_I27_F38);

	/* Explicit vayu_lsreg27=0 disables preboot lsreg even if vayu_ir=1 */
	s = vf47_resolve_preboot_spawns("vayu_preboot=1 vayu_ir=1 vayu_lsreg27=0");
	CHECK(!s.spawn_lsreg);

	/* No double spawn if launchd handles lsreg or net_test */
	s = vf47_resolve_preboot_spawns("vayu_preboot=1 vayu_ir=1 vayu_f47_lsreg_launchd=1");
	CHECK(!s.spawn_lsreg);
	s = vf47_resolve_preboot_spawns("vayu_preboot=1 vayu_f47_preboot_net_test=1");
	CHECK(s.spawn_net_test);
	s = vf47_resolve_preboot_spawns("vayu_preboot=1 vayu_f47_preboot_net_test=1 vayu_f47_cell_daemons=1");
	CHECK(!s.spawn_net_test);

	/* preboot OFF -> neither lsreg nor net_test spawns */
	s = vf47_resolve_preboot_spawns("vayu_ir=1 vayu_f47_preboot_net_test=1");
	CHECK(!s.preboot_enabled && !s.spawn_lsreg && !s.spawn_net_test);
}

static void
test_ir_and_prefs27(void)
{
	/* Exact vayu_ir.c:801-809 mirror */
	struct vf47_ir_cfg ir = vf47_resolve_ir_cfg("vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1");
	CHECK(ir.clk_enabled && ir.pins_enabled && ir.dev_enabled && ir.hw_fully_wired);

	/* Missing vayu_ir_pins=1 -> dev enabled, hw_fully_wired false */
	ir = vf47_resolve_ir_cfg("vayu_ir_clk=1 vayu_ir27=1");
	CHECK(ir.clk_enabled && !ir.pins_enabled && ir.dev_enabled && !ir.hw_fully_wired);

	/* Explicit vayu_ir27=0 wins over vayu_ir=1 (matches vayu_ir.c:806!) */
	ir = vf47_resolve_ir_cfg("vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1 vayu_ir27=0");
	CHECK(!ir.dev_enabled && !ir.hw_fully_wired);

	/* Default OFF */
	ir = vf47_resolve_ir_cfg("");
	CHECK(!ir.clk_enabled && !ir.pins_enabled && !ir.dev_enabled && !ir.hw_fully_wired);

	/* Settings -> About (libprefs27): SEID & Postponement guards stay ON even when vayu_cell27=1! */
	struct vf47_prefs27_cfg pr = vf47_resolve_prefs27_cfg("vayu_prefs27=1 vayu_cell27=1");
	CHECK(pr.enabled && pr.cell27_active && pr.guard_seid && pr.guard_postponement && !pr.mg_patch);

	pr = vf47_resolve_prefs27_cfg("vayu_prefs27=1 vayu_prefs27_f46=0");
	CHECK(!pr.enabled && !pr.guard_seid && !pr.guard_postponement);

	pr = vf47_resolve_prefs27_cfg("vayu_prefs27=1 vayu_about27_mg_patch=1");
	CHECK(pr.enabled && pr.mg_patch);
}

static void
test_fail_closed_mach_and_write_gates(void)
{
	/* Clean precheck passes */
	struct vf47_mach_install_precheck pre = {
		.bin_executable = true,
		.cache_conflicts_neutralized = true,
		.remaining_stock_mach_on_disabled = 0U,
		.standalone_plist_exists = true,
		.standalone_plist_neutralized = true,
	};
	CHECK(vf47_check_safe_mach_install(&pre) == VF47_PRE_OK);

	/* Standalone CommCenter.plist active (NOT moved aside) -> FAIL-CLOSED! */
	pre.standalone_plist_neutralized = false;
	CHECK((vf47_check_safe_mach_install(&pre) & VF47_PRE_ERR_STANDALONE_ACTIVE) != 0U);

	/* Dangling 25 MachServices left on disabled callservicesd (exact f46 bug!) -> FAIL! */
	pre.standalone_plist_neutralized = true;
	pre.remaining_stock_mach_on_disabled = 25U;
	CHECK((vf47_check_safe_mach_install(&pre) & VF47_PRE_ERR_DANGLING_MACH) != 0U);

	/* Missing binary -> FAIL */
	pre.remaining_stock_mach_on_disabled = 0U;
	pre.bin_executable = false;
	CHECK((vf47_check_safe_mach_install(&pre) & VF47_PRE_ERR_NO_BINARY) != 0U);

	/* Write gate: clean 718 -> 720 passes */
	struct vf47_plist_write_gate wg = {
		.roundtrip_parsed_ok = true,
		.jobs_before = 718U,
		.jobs_after = 718U,
		.dup_claimed_mach_owners = 0U,
		.disabled_stock_with_mach = 0U,
	};
	CHECK(vf47_validate_plist_write_gate(&wg) == VF47_WG_OK);

	/* Round-trip fail -> refused */
	wg.roundtrip_parsed_ok = false;
	CHECK((vf47_validate_plist_write_gate(&wg) & VF47_WG_ERR_PARSE) != 0U);

	/* Truncation -> refused */
	wg.roundtrip_parsed_ok = true;
	wg.jobs_after = 100U;
	CHECK((vf47_validate_plist_write_gate(&wg) & VF47_WG_ERR_TRUNCATED) != 0U);

	/* Duplicate MachServices -> refused */
	wg.jobs_after = 720U;
	wg.dup_claimed_mach_owners = 2U;
	CHECK((vf47_validate_plist_write_gate(&wg) & VF47_WG_ERR_DUP_MACH) != 0U);

	/* Disabled stock with dangling MachServices -> refused */
	wg.dup_claimed_mach_owners = 0U;
	wg.disabled_stock_with_mach = 1U;
	CHECK((vf47_validate_plist_write_gate(&wg) & VF47_WG_ERR_DANGLING_MACH) != 0U);
}

static void
test_macho_and_miremote_validators(void)
{
	/* Valid Apple codesign Zero-PAC arm64e binary */
	struct vf47_macho_audit mo = {
		.is_arm64e = true,
		.pac_ret_count = 0U,
		.pac_call_count = 0U,
		.has_codesig = true,
		.cd_flags = 0x2U,
		.cd_hash_type = 2U,
		.cd_page_size = 16384U,
		.cd_count = 1U,
	};
	CHECK(vf47_validate_macho_audit(&mo) == VF47_MO_OK);

	/* Exact ldid signature observed in i27-f46-ab-nofp.img (flags=0x0, SHA1+SHA256, 4K, 2 CDs) -> REJECTED! */
	struct vf47_macho_audit ldid_mo = {
		.is_arm64e = true,
		.pac_ret_count = 0U,
		.pac_call_count = 0U,
		.has_codesig = true,
		.cd_flags = 0x0U,
		.cd_hash_type = 1U,
		.cd_page_size = 4096U,
		.cd_count = 2U,
	};
	uint32_t lm = vf47_validate_macho_audit(&ldid_mo);
	CHECK((lm & VF47_MO_ERR_LDID_FLAGS) != 0U);
	CHECK((lm & VF47_MO_ERR_HASH_TYPE) != 0U);
	CHECK((lm & VF47_MO_ERR_PAGE_SIZE) != 0U);
	CHECK((lm & VF47_MO_ERR_DUAL_CD) != 0U);

	/* Non-zero PAC -> REJECTED */
	mo.pac_call_count = 12U;
	CHECK((vf47_validate_macho_audit(&mo) & VF47_MO_ERR_PAC_CALL) != 0U);
	mo.pac_call_count = 0U;
	mo.pac_ret_count = 3U;
	CHECK((vf47_validate_macho_audit(&mo) & VF47_MO_ERR_PAC_RET) != 0U);

	/* MiRemote Info.plist: valid hardened ATS=false, ver=29 */
	struct vf47_miremote_plist_audit mr = {
		.bundle_id = "com.hakios.miremote",
		.bundle_version = 29U,
		.ats_present = true,
		.ats_allows_arbitrary_loads = false,
		.has_icon_2x = true,
		.has_icon_3x = true,
		.has_category_utilities = true,
	};
	CHECK(vf47_validate_miremote_plist(&mr) == VF47_MR_OK);

	/* Exact f46 bug caught in MiRemote.f46.Info.plist: NSAllowsArbitraryLoads=true -> REJECTED! */
	mr.ats_allows_arbitrary_loads = true;
	CHECK((vf47_validate_miremote_plist(&mr) & VF47_MR_ERR_ATS_OPEN) != 0U);
	mr.ats_allows_arbitrary_loads = false;
	mr.bundle_version = 28U;
	CHECK((vf47_validate_miremote_plist(&mr) & VF47_MR_ERR_VERSION) != 0U);
}

static void
test_deterministic_fuzz(void)
{
	uint32_t rng = 0x4706CAFEU;
	for (unsigned trial = 0U; trial < 500U; trial++) {
		char buf[256];
		size_t pos = 0U;
		static const char *const toks[] = {
			"nbdroot_launchd_merge=1", "vayu_cell27=1", "vayu_i27_f43=1",
			"vayu_cell27_data=1", "vayu_cell27_outdoor=1", "vayu_preboot=1",
			"vayu_ir_clk=1", "vayu_ir_pins=1", "vayu_ir=1", "vayu_ir27=0",
			"vayu_ir27=1", "sapd=2", "sapd=0", "vayu_prefs27=1",
			"vayu_f47_cell_daemons=0", "vayu_f47_lsreg_launchd=0",
			"vayu_lsreg27=1", "vayu_lsreg27=0", "vayu_f47_preboot_net_test=1",
		};
		size_t ntok = sizeof(toks) / sizeof(toks[0]);
		unsigned count = 1U + (trial % 7U);
		buf[0] = '\0';
		for (unsigned k = 0U; k < count; k++) {
			rng = rng * 1664525U + 1013904223U;
			const char *t = toks[(rng >> 16) % ntok];
			size_t tl = strlen(t);
			if (pos + tl + 2U < sizeof(buf)) {
				if (pos > 0U) buf[pos++] = ' ';
				memcpy(buf + pos, t, tl);
				pos += tl;
				buf[pos] = '\0';
			}
		}
		/* Invariant: without explicit vayu_f47_cell_daemons=1, PID 1 cell daemons MUST stay OFF! */
		struct vf47_launchd_merge_policy mp = vf47_resolve_launchd_merge_policy(buf);
		CHECK(!mp.register_cell_daemons);
		CHECK(!mp.register_lsreg_in_launchd);
		CHECK(mp.require_roundtrip_validate);
		CHECK(mp.require_zero_mach_dups);

		/* Invariant: preboot spawns never trigger without vayu_preboot=1 */
		struct vf47_preboot_spawn_policy sp = vf47_resolve_preboot_spawns(buf);
		if (!sp.preboot_enabled) {
			CHECK(!sp.spawn_lsreg && !sp.spawn_net_test);
		}
	}
}

int
main(void)
{
	test_static_tables();
	test_bootarg_parser();
	test_pid1_safe_launchd_merge_policy();
	test_preboot_spawn_policy();
	test_ir_and_prefs27();
	test_fail_closed_mach_and_write_gates();
	test_macho_and_miremote_validators();
	test_deterministic_fuzz();

	printf("[test_f47_06] checks=%u fails=%u\n", g_checks, g_fails);
	return (g_fails == 0U) ? 0 : 1;
}

/*
 * test_f46_10.c -- Host C11 ASan + UBSan test suite for Round f46 (Track F46-10):
 *   iOS 27 MiRemote.app Home Screen LaunchServices Registration & Settings -> General -> About Polish.
 *
 * Build & run (GCC + Clang, 0 warnings, 0 fails; use `setarch $(uname -m) -R` on Ubuntu 22.04 Clang 14):
 *   gcc   -std=c11 -O2 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined test_f46_10.c -o test_f46_10_gcc && ./test_f46_10_gcc
 *   clang -std=c11 -O2 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined test_f46_10.c -o test_f46_10_clang && setarch $(uname -m) -R ./test_f46_10_clang
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_i27_miremote_ls_f46_logic.h"

static uint32_t g_checks = 0u;
static uint32_t g_fails = 0u;

#define CHECK(cond) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

static struct vmls_bundle_desc
make_valid_bundle(const char *const *icons, size_t nicons)
{
	struct vmls_bundle_desc d;
	memset(&d, 0, sizeof(d));
	d.app_dir = VMLS_APP_DIR;
	d.cf_bundle_identifier = VMLS_BUNDLE_ID;
	d.cf_bundle_executable = VMLS_EXEC_NAME;
	d.cf_bundle_package_type = VMLS_PACKAGE_TYPE_APPL;
	d.ls_app_category_type = VMLS_CATEGORY_UTILITIES;
	d.ir_dev_path = VMLS_IR_DEV_PATH;
	d.icon_files = icons;
	d.icon_files_count = nicons;
	d.ls_requires_iphone_os = true;
	d.has_icon_2x_png = true;
	d.icon_2x_width = 120u;
	d.icon_2x_height = 120u;
	d.icon_2x_bytes = 13469u;
	d.has_icon_3x_png = true;
	d.icon_3x_width = 180u;
	d.icon_3x_height = 180u;
	d.icon_3x_bytes = 20731u;
	d.is_arm64e = true;
	d.pac_ret_count = 0u;
	d.pac_call_count = 0u;
	d.codesign_ok = true;
	d.has_code_resources = true;
	d.exec_mode = 0755u;
	d.exec_bytes = 252400u;
	return d;
}

static void
test_bundle_validation(void)
{
	static const char *const good_icons[2] = { "AppIcon60x60@2x.png", "AppIcon60x60@3x.png" };
	static const char *const base_icon[1] = { "AppIcon60x60" };
	static const char *const bad_trav_icon[1] = { "../AppIcon60x60@2x.png" };
	static const char *const wrong_icon[1] = { "OtherIcon.png" };

	struct vmls_bundle_desc d = make_valid_bundle(good_icons, 2u);
	CHECK(vmls_validate_bundle(&d) == VMLS_OK);
	CHECK(vmls_validate_bundle(NULL) == VMLS_ERR_NULL_DESC);

	/* CFBundleIconFiles base name also accepted */
	d = make_valid_bundle(base_icon, 1u);
	CHECK(vmls_validate_bundle(&d) == VMLS_OK);

	/* Bad CFBundleIdentifier */
	d = make_valid_bundle(good_icons, 2u);
	d.cf_bundle_identifier = "com.example.other";
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_BUNDLE_ID) != 0u);
	d.cf_bundle_identifier = NULL;
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_BUNDLE_ID) != 0u);

	/* Bad CFBundleExecutable (wrong name or path traversal) */
	d = make_valid_bundle(good_icons, 2u);
	d.cf_bundle_executable = "../MiRemote";
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_EXECUTABLE_KEY) != 0u);
	d.cf_bundle_executable = "MiRemote/bin";
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_EXECUTABLE_KEY) != 0u);

	/* Bad CFBundleIconFiles */
	d = make_valid_bundle(NULL, 0u);
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_ICON_FILES_KEY) != 0u);
	d = make_valid_bundle(bad_trav_icon, 1u);
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_ICON_FILES_KEY) != 0u);
	d = make_valid_bundle(wrong_icon, 1u);
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_ICON_FILES_KEY) != 0u);

	/* Missing / bad LSApplicationCategoryType */
	d = make_valid_bundle(good_icons, 2u);
	d.ls_app_category_type = NULL;
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_CATEGORY_KEY) != 0u);
	d.ls_app_category_type = "public.app-category.";
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_CATEGORY_KEY) != 0u);
	d.ls_app_category_type = "utilities";
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_CATEGORY_KEY) != 0u);

	/* Bad package type or LSRequiresIPhoneOS */
	d = make_valid_bundle(good_icons, 2u);
	d.cf_bundle_package_type = "FMWK";
	d.ls_requires_iphone_os = false;
	vmls_bundle_err_t e = vmls_validate_bundle(&d);
	CHECK((e & VMLS_ERR_PACKAGE_TYPE) != 0u);
	CHECK((e & VMLS_ERR_REQUIRES_IOS) != 0u);

	/* Bad /dev/vayu-ir path */
	CHECK(vmls_validate_ir_dev_path("/dev/vayu-ir"));
	CHECK(!vmls_validate_ir_dev_path("/dev/vayu-ir2"));
	CHECK(!vmls_validate_ir_dev_path("/dev/../dev/vayu-ir"));
	CHECK(!vmls_validate_ir_dev_path(""));
	CHECK(!vmls_validate_ir_dev_path(NULL));
	d = make_valid_bundle(good_icons, 2u);
	d.ir_dev_path = "/dev/null";
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_IR_DEV_PATH) != 0u);

	/* arm64e + PAC=0 enforcement (catches f43 pac_call=103 & old pac_ret=419!) */
	d = make_valid_bundle(good_icons, 2u);
	d.is_arm64e = false;
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_NOT_ARM64E) != 0u);

	d = make_valid_bundle(good_icons, 2u);
	d.pac_ret_count = 4u;
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_PAC_RET_NONZERO) != 0u);

	d = make_valid_bundle(good_icons, 2u);
	d.pac_call_count = 103u;
	CHECK((vmls_validate_bundle(&d) & VMLS_ERR_PAC_CALL_NONZERO) != 0u);

	/* Codesign, CodeResources, permissions, icon dimensions */
	d = make_valid_bundle(good_icons, 2u);
	d.codesign_ok = false;
	d.has_code_resources = false;
	d.exec_mode = 0644u;
	d.icon_2x_width = 60u;
	d.app_dir = "/var/mobile/MiRemote.app";
	e = vmls_validate_bundle(&d);
	CHECK((e & VMLS_ERR_CODESIGN_INVALID) != 0u);
	CHECK((e & VMLS_ERR_CODE_RESOURCES) != 0u);
	CHECK((e & VMLS_ERR_EXEC_PERM_OR_SIZE) != 0u);
	CHECK((e & VMLS_ERR_ICONS_MISSING) != 0u);
	CHECK((e & VMLS_ERR_APP_DIR_PATH) != 0u);
}

static void
test_bootargs_and_gates(void)
{
	int32_t v = 0;

	/* Token boundaries & last-wins */
	CHECK(!vmls_bootarg_get_int(NULL, "vayu_lsreg27", &v));
	CHECK(!vmls_bootarg_get_int("xvayu_lsreg27=1", "vayu_lsreg27", &v));
	CHECK(!vmls_bootarg_get_int("vayu_lsreg27_extra=1", "vayu_lsreg27", &v));
	CHECK(vmls_bootarg_get_int("foo=1 vayu_lsreg27=1 vayu_lsreg27=0", "vayu_lsreg27", &v) && v == 0);
	CHECK(vmls_bootarg_get_int("vayu_lsreg27=0\tvayu_lsreg27=1\n", "vayu_lsreg27", &v) && v == 1);

	/* lsreg27 enable policy */
	CHECK(!vmls_lsreg_enabled(""));
	CHECK(!vmls_lsreg_enabled("vayu_preboot=1"));
	CHECK(vmls_lsreg_enabled("vayu_preboot=1 vayu_ir27=1"));
	CHECK(vmls_lsreg_enabled("vayu_preboot=1 vayu_ir=1"));
	CHECK(!vmls_lsreg_enabled("vayu_preboot=1 vayu_ir27=1 vayu_lsreg27=0"));
	CHECK(vmls_lsreg_enabled("vayu_i27_f46=1"));
	CHECK(!vmls_lsreg_enabled("vayu_i27_f46=1 vayu_lsreg27=0"));
	CHECK(vmls_lsreg_enabled("vayu_lsreg27=1"));
}

static void
test_ls_fsm_paths(void)
{
	struct vmls_ls_fsm fsm;
	struct vmls_ls_obs obs;
	struct vmls_ls_decision dec;

	/* 1. Fast-path: already installed on first check */
	vmls_ls_fsm_init(&fsm);
	memset(&obs, 0, sizeof(obs));
	obs.effective_uid = 501u;
	obs.preboot_done = true;
	obs.bundle_present = true;
	obs.lsd_workspace_ready = true;
	obs.app_installed = true;

	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_CHECK_INSTALLED);
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_FINISH_OK);
	CHECK(fsm.registered_ok && fsm.used_fast_path && fsm.attempt == 0u && fsm.elapsed_sec == 0u);

	/* 2. Bad UID (root=0 instead of mobile=501) immediately fails cleanly */
	vmls_ls_fsm_init(&fsm);
	obs.effective_uid = 0u;
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_FINISH_FAIL);
	CHECK(fsm.fail_reason == VMLS_FAIL_BAD_UID);

	/* 3. Tier 1 (registerApplicationDictionary:) succeeds on attempt 1 */
	vmls_ls_fsm_init(&fsm);
	memset(&obs, 0, sizeof(obs));
	obs.effective_uid = 501u;
	obs.preboot_done = true;
	obs.bundle_present = true;
	obs.lsd_workspace_ready = true;
	obs.app_installed = false;

	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_CHECK_INSTALLED);
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_CALL_REG_DICT && fsm.attempt == 1u);
	obs.app_installed = true;
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_FINISH_OK && fsm.registered_ok && !fsm.used_fast_path);
	CHECK(fsm.tier_tried_mask == (1u << 0));

	/* 4. Full 4-tier escalation: succeeds at Tier 4 (rebuild+sync) */
	vmls_ls_fsm_init(&fsm);
	memset(&obs, 0, sizeof(obs));
	obs.effective_uid = 501u;
	obs.preboot_done = true;
	obs.bundle_present = true;
	obs.lsd_workspace_ready = true;
	obs.app_installed = false;

	CHECK(vmls_ls_fsm_step(&fsm, &obs).action == VMLS_ACT_CHECK_INSTALLED);
	CHECK(vmls_ls_fsm_step(&fsm, &obs).action == VMLS_ACT_CALL_REG_DICT);
	CHECK(vmls_ls_fsm_step(&fsm, &obs).action == VMLS_ACT_CALL_REG_URL);
	CHECK(vmls_ls_fsm_step(&fsm, &obs).action == VMLS_ACT_CALL_MI_UPDATE);
	CHECK(vmls_ls_fsm_step(&fsm, &obs).action == VMLS_ACT_CALL_REBUILD_SYNC);
	obs.app_installed = true;
	CHECK(vmls_ls_fsm_step(&fsm, &obs).action == VMLS_ACT_FINISH_OK);
	CHECK(fsm.registered_ok && fsm.attempt == 1u && fsm.tier_tried_mask == 0x0fu);

	/* 5. Wait for preboot, then settle, then transient lsd failure, then succeed on attempt 2 */
	vmls_ls_fsm_init(&fsm);
	memset(&obs, 0, sizeof(obs));
	obs.effective_uid = 501u;
	obs.preboot_done = false;
	obs.bundle_present = false;
	obs.lsd_workspace_ready = false;

	for (int i = 0; i < 3; i++) {
		dec = vmls_ls_fsm_step(&fsm, &obs);
		CHECK(dec.action == VMLS_ACT_SLEEP && dec.sleep_sec == 1u);
	}
	obs.preboot_done = true;
	obs.bundle_present = true;
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_SLEEP && dec.sleep_sec == VMLS_INIT_SETTLE_SEC);
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_CHECK_INSTALLED);
	/* lsd still not ready on attempt 1 -> clean backoff */
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_SLEEP && dec.sleep_sec == 5u && fsm.attempt == 1u);
	/* Backoff expires -> re-check; now lsd is ready */
	obs.lsd_workspace_ready = true;
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_CHECK_INSTALLED);
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_CALL_REG_DICT && fsm.attempt == 2u);
	obs.app_installed = true;
	dec = vmls_ls_fsm_step(&fsm, &obs);
	CHECK(dec.action == VMLS_ACT_FINISH_OK && fsm.elapsed_sec <= VMLS_TOTAL_BUDGET_SEC);

	/* 6. Worst-case permanent failure MUST terminate within VMLS_TOTAL_BUDGET_SEC & VMLS_MAX_ATTEMPTS */
	vmls_ls_fsm_init(&fsm);
	memset(&obs, 0, sizeof(obs));
	obs.effective_uid = 501u;
	obs.preboot_done = true;
	obs.bundle_present = true;
	obs.lsd_workspace_ready = true;
	obs.app_installed = false;

	uint32_t iter = 0u;
	while (!vmls_ls_fsm_is_terminal(&fsm) && iter < 200u) {
		(void)vmls_ls_fsm_step(&fsm, &obs);
		iter++;
	}
	CHECK(vmls_ls_fsm_is_terminal(&fsm));
	CHECK(!fsm.registered_ok);
	CHECK(fsm.attempt == VMLS_MAX_ATTEMPTS);
	CHECK(fsm.elapsed_sec <= VMLS_TOTAL_BUDGET_SEC);
	CHECK(fsm.fail_reason == VMLS_FAIL_MAX_RETRIES);

	/* 7. Missing bundle after preboot_wait_max fails cleanly without touching lsd */
	vmls_ls_fsm_init(&fsm);
	memset(&obs, 0, sizeof(obs));
	obs.effective_uid = 501u;
	obs.preboot_done = false;
	obs.bundle_present = false;
	iter = 0u;
	while (!vmls_ls_fsm_is_terminal(&fsm) && iter < 64u) {
		(void)vmls_ls_fsm_step(&fsm, &obs);
		iter++;
	}
	CHECK(fsm.state == VMLS_ST_DONE_FAILED);
	CHECK(fsm.fail_reason == VMLS_FAIL_BUNDLE_MISSING);
	CHECK(fsm.preboot_wait_sec == VMLS_PREBOOT_WAIT_MAX_SEC);
	CHECK(fsm.tier_tried_mask == 0u);
}

static void
test_daemon_plist_validator(void)
{
	struct vmls_daemon_cfg c;
	c.label = VMLS_LSREG_LABEL;
	c.program = VMLS_LSREG_BIN_PATH;
	c.user_name = "root";
	c.run_at_load = true;
	c.keep_alive = false;
	c.abandon_process_group = true;
	c.mach_service_count = 0u;
	c.throttle_interval = 30u;
	CHECK(vmls_validate_lsreg_daemon_cfg(&c));

	/* KeepAlive=true MUST be rejected (prevents launchd CPU loop) */
	c.keep_alive = true;
	CHECK(!vmls_validate_lsreg_daemon_cfg(&c));
	c.keep_alive = false;

	/* Claiming MachServices MUST be rejected */
	c.mach_service_count = 1u;
	CHECK(!vmls_validate_lsreg_daemon_cfg(&c));
	c.mach_service_count = 0u;

	/* Invalid user / throttle / binary path */
	c.user_name = "_bluetooth";
	CHECK(!vmls_validate_lsreg_daemon_cfg(&c));
	c.user_name = "mobile";
	CHECK(vmls_validate_lsreg_daemon_cfg(&c));
	c.throttle_interval = 5u;
	CHECK(!vmls_validate_lsreg_daemon_cfg(&c));
}

static void
test_about_f46_policy(void)
{
	struct vmls_about_f46_policy p;

	/* Default OFF when no prefs27 bootarg */
	p = vmls_resolve_about_f46_policy(0, "vayu27=1 vayu_cell27=1");
	CHECK(!p.on && !p.about_fix && !p.mg_patch && p.cell27 && p.mg_force_no_se);

	/* Live i27-f45/f46 daily cmdline with vayu_prefs27=1 AND vayu_cell27=1:
	 * MUST keep skip_seid=true, skip_postponement=true, guard_empty_sim=true, mg_patch=false! */
	p = vmls_resolve_about_f46_policy(0, "vayu_prefs27=1 vayu_cell27=1 vayu_i27_f43=1");
	CHECK(p.on && p.about_fix && p.native_push && !p.mg_patch && p.cell27);
	CHECK(p.skip_seid);
	CHECK(p.skip_postponement);
	CHECK(p.guard_empty_sim);
	CHECK(p.mg_force_no_se);
	CHECK(p.large_title_never);
	CHECK(p.clean_overlay_bg);

	/* Explicit vayu_prefs27_f46=0 overrides vayu_prefs27=1 */
	p = vmls_resolve_about_f46_policy(0, "vayu_prefs27=1 vayu_prefs27_f46=0");
	CHECK(!p.on && !p.about_fix);

	/* Explicit opt-in vayu_about27_allow_postpone=1 re-enables postponement ONLY */
	p = vmls_resolve_about_f46_policy(0, "vayu_prefs27_f46=1 vayu_cell27=1 vayu_about27_allow_postpone=1");
	CHECK(p.on && p.skip_seid && !p.skip_postponement && p.guard_empty_sim && !p.mg_patch);

	/* Fail-open on sysctl EPERM inside Preferences sandbox; mg_patch stays strictly false */
	p = vmls_resolve_about_f46_policy(-1, "");
	CHECK(p.on && p.failed_open && p.about_fix && p.native_push && !p.mg_patch);
	CHECK(p.skip_seid && p.skip_postponement && p.guard_empty_sim && p.large_title_never && p.clean_overlay_bg);
}

static void
test_deterministic_fuzz(void)
{
	uint32_t rng = 0x4610A55Au;
	for (uint32_t trial = 0u; trial < 500u; trial++) {
		struct vmls_ls_fsm fsm;
		vmls_ls_fsm_init(&fsm);
		uint32_t steps = 0u;
		while (!vmls_ls_fsm_is_terminal(&fsm) && steps < 256u) {
			rng = rng * 1664525u + 1013904223u;
			struct vmls_ls_obs obs;
			obs.effective_uid = ((rng & 31u) == 0u) ? 0u : 501u;
			obs.preboot_done = ((rng >> 5) & 1u) != 0u;
			obs.bundle_present = ((rng >> 6) & 3u) != 0u;
			obs.lsd_workspace_ready = ((rng >> 8) & 1u) != 0u;
			obs.app_installed = ((rng >> 9) & 15u) == 0u;
			obs.last_call_ok = ((rng >> 13) & 1u) != 0u;
			(void)vmls_ls_fsm_step(&fsm, &obs);
			steps++;
		}
		CHECK(vmls_ls_fsm_is_terminal(&fsm));
		CHECK(fsm.elapsed_sec <= VMLS_TOTAL_BUDGET_SEC);
		CHECK(fsm.attempt <= VMLS_MAX_ATTEMPTS);
		CHECK(fsm.steps <= VMLS_MAX_FSM_STEPS);
	}
}

int
main(void)
{
	test_bundle_validation();
	test_bootargs_and_gates();
	test_ls_fsm_paths();
	test_daemon_plist_validator();
	test_about_f46_policy();
	test_deterministic_fuzz();

	printf("[test_f46_10] checks=%u fails=%u\n", g_checks, g_fails);
	return g_fails == 0u ? 0 : 1;
}

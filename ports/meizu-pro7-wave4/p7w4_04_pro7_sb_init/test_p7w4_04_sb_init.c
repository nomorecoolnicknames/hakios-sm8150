/*
 * test_p7w4_04_sb_init.c — Comprehensive Host C11 ASan/UBSan Test Suite
 * for Meizu PRO 7 Stage-3+ SpringBoard Bootstrapper & Watchdog (P7W4-04).
 *
 * Covers (180+ assertions):
 *   1. kern.bootargs parser (all 12 PRO 7 flags, exact token boundaries, last-wins,
 *      overflow/invalid-number safety, NULL/empty, real pro7_profile.json presets)
 *   2. Stage inference & explicit pro7_sb_stage=1..5 override across all 5 stages
 *   3. Conditional /redwood/etc/inject.conf filter:
 *        - STRICT vayu_ruca_scoped=2 guard (0/1/3/-1/missing/wildcard all blocked!)
 *        - libmeizu_rear_inject.dylib gated on meizu_rear_amoled=1
 *        - libpro7_a53_boost.dylib gated on pro7_a53_fast_blur=1
 *        - libpro7_sb_bridge.dylib ALWAYS in Stage 3..5 (and synthesized if omitted)
 *        - libpro7_vcodec_vt.dylib gated on (meizu_vdec==1 || meizu_venc==1)
 *        - semicolon kern.exec_inject format, comments, malformed lines, file_exists hook
 *   4. osmesa_ext=1 symlink planner (libOSMesa.8.dylib, HakiosMetal, libredwoodair.dylib)
 *   5. pro7_launchd_calm disabled.plist auditor & safe fallback generator
 *      (mediaremoted MUST stay alive to avoid 220% SpringBoard CPU spin)
 *   6. Core PRO 7 daemon spawn plan (sweetd, meizu_rear_iosd, pro7_camera_isp_daemon,
 *      mtk_at_ctshim_adapter — device AND bootarg gating)
 *   7. Full ordered pre-launchd bootstrap planner for Stages 1..5
 *   8. Missing-xnusys & missing-core-binary graceful rescue fallback (NEVER panics!)
 *   9. kern.maxvnodes calculation for 4 GB LPDDR4X & edge memory sizes
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pro7_sb_init_logic.h"

static uint32_t g_passed = 0;
static uint32_t g_failed = 0;

#define CHECK(cond) do {                                                        \
	if (cond) {                                                             \
		g_passed++;                                                     \
	} else {                                                                \
		g_failed++;                                                     \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
	}                                                                       \
} while (0)

#define CHECK_EQ_I32(a, b) do {                                                 \
	int32_t _va = (a), _vb = (b);                                           \
	if (_va == _vb) {                                                       \
		g_passed++;                                                     \
	} else {                                                                \
		g_failed++;                                                     \
		fprintf(stderr, "FAIL %s:%d: %s (%d) != %s (%d)\n",             \
		    __FILE__, __LINE__, #a, _va, #b, _vb);                      \
	}                                                                       \
} while (0)

#define CHECK_EQ_U32(a, b) do {                                                 \
	uint32_t _va = (a), _vb = (b);                                          \
	if (_va == _vb) {                                                       \
		g_passed++;                                                     \
	} else {                                                                \
		g_failed++;                                                     \
		fprintf(stderr, "FAIL %s:%d: %s (%u) != %s (%u)\n",             \
		    __FILE__, __LINE__, #a, _va, #b, _vb);                      \
	}                                                                       \
} while (0)

static pro7_env_probe_t
make_full_env(void)
{
	pro7_env_probe_t e;

	memset(&e, 0, sizeof(e));
	e.xnusys_mounted = true;
	e.xnusys_can_mount = true;
	e.var_mounted = false;
	e.emmc_osmesa_exists = true;
	e.ram_osmesa_exists = false;
	e.emmc_metal_exists = true;
	e.ram_metal_exists = false;
	e.ram_air_link_exists = false;
	e.bin_launchd_exists = true;
	e.bin_springboard_exists = true;
	e.bin_backboardd_exists = true;
	e.bin_mediaremoted_exists = true;
	e.dev_rear_fb_exists = false;
	e.dev_camera_exists = false;
	e.dev_mtk_at_exists = false;
	e.bin_sweetd_exists = true;
	e.bin_rear_iosd_exists = true;
	e.bin_camera_isp_exists = true;
	e.bin_at_ctshim_exists = true;
	e.bin_panfrost_prewarm_exists = true;
	e.bin_rescue_sh_exists = true;
	e.disabled_plist_exists = true;
	e.inject_conf_exists = true;
	return e;
}

static bool
plan_has_step(const pro7_bootstrap_plan_t *p, pro7_step_kind_t k)
{
	uint32_t i;

	for (i = 0; i < p->step_count; i++) {
		if (p->steps[i].kind == k) {
			return true;
		}
	}
	return false;
}

static int32_t
plan_step_index(const pro7_bootstrap_plan_t *p, pro7_step_kind_t k)
{
	uint32_t i;

	for (i = 0; i < p->step_count; i++) {
		if (p->steps[i].kind == k) {
			return (int32_t)i;
		}
	}
	return -1;
}

static const pro7_daemon_entry_t *
find_daemon(const pro7_daemon_plan_t *dp, const char *name)
{
	uint32_t i;

	for (i = 0; i < dp->count; i++) {
		if (strcmp(dp->entries[i].name, name) == 0) {
			return &dp->entries[i];
		}
	}
	return NULL;
}

/* --------------------------------------------------------------------------
 * Test 1: kern.bootargs parser
 * -------------------------------------------------------------------------- */
static void
test_bootargs_parser(void)
{
	pro7_bootargs_t b;

	/* NULL and empty strings */
	pro7_parse_bootargs(NULL, &b);
	CHECK_EQ_I32(b.emmc_root, 0);
	CHECK_EQ_I32(b.osmesa_ext, 0);
	CHECK_EQ_I32(b.vayu_ruca_scoped, 0);
	CHECK_EQ_I32((int32_t)b.effective_stage, (int32_t)PRO7_STAGE_1_HELLO);
	CHECK(!b.stage_explicit);
	CHECK_EQ_U32(b.parsed_token_count, 0u);

	pro7_parse_bootargs("   \t\r\n  ", &b);
	CHECK_EQ_U32(b.parsed_token_count, 0u);
	CHECK_EQ_I32((int32_t)b.effective_stage, (int32_t)PRO7_STAGE_1_HELLO);

	/* All 12 required PRO 7 flags + root_apfs + -v */
	pro7_parse_bootargs(
	    " -v emmc_root=1 osmesa_ext=1 meizu_fb=1 meizu_mali=1 "
	    "meizu_rear_amoled=1 meizu_cam=1 meizu_ccci=2 meizu_vdec=1 meizu_venc=1 "
	    "vayu_ruca_scoped=2 pro7_a53_fast_blur=1 pro7_sb_stage=5 root_apfs=disk0s1s1 ",
	    &b);
	CHECK(b.verbose);
	CHECK_EQ_I32(b.emmc_root, 1);
	CHECK_EQ_I32(b.osmesa_ext, 1);
	CHECK_EQ_I32(b.meizu_fb, 1);
	CHECK_EQ_I32(b.meizu_mali, 1);
	CHECK_EQ_I32(b.meizu_rear_amoled, 1);
	CHECK_EQ_I32(b.meizu_cam, 1);
	CHECK_EQ_I32(b.meizu_ccci, 2);
	CHECK_EQ_I32(b.meizu_vdec, 1);
	CHECK_EQ_I32(b.meizu_venc, 1);
	CHECK_EQ_I32(b.vayu_ruca_scoped, 2);
	CHECK_EQ_I32(b.pro7_a53_fast_blur, 1);
	CHECK_EQ_I32(b.pro7_sb_stage, 5);
	CHECK(b.has_root_apfs);
	CHECK(strcmp(b.root_apfs, "disk0s1s1") == 0);
	CHECK(b.stage_explicit);
	CHECK_EQ_I32((int32_t)b.effective_stage, (int32_t)PRO7_STAGE_5_FULL_DAILY);

	/* Strict key boundary: prefix collisions must NOT match */
	pro7_parse_bootargs(
	    "emmc_root_extra=1 meizu_fb_flip=1 meizu_mali_sync=1 "
	    "meizu_rear_amoled_test=1 vayu_ruca_scoped2=2 pro7_a53_fast_blur_x=1",
	    &b);
	CHECK_EQ_I32(b.emmc_root, 0);
	CHECK_EQ_I32(b.meizu_fb, 0);
	CHECK_EQ_I32(b.meizu_mali, 0);
	CHECK_EQ_I32(b.meizu_rear_amoled, 0);
	CHECK_EQ_I32(b.vayu_ruca_scoped, 0);
	CHECK_EQ_I32(b.pro7_a53_fast_blur, 0);

	/* Last occurrence wins (XNU PE_parse_boot_argn semantics) */
	pro7_parse_bootargs("vayu_ruca_scoped=1 meizu_mali=1 vayu_ruca_scoped=2 meizu_mali=0", &b);
	CHECK_EQ_I32(b.vayu_ruca_scoped, 2);
	CHECK_EQ_I32(b.meizu_mali, 0);

	/* Non-numeric & overflow values safely ignored without UB */
	pro7_parse_bootargs(
	    "emmc_root=abc meizu_fb=99999999999999999999 vayu_ruca_scoped=-999999999999999999 "
	    "meizu_ccci=1x pro7_sb_stage=99 meizu_vdec=-1",
	    &b);
	CHECK_EQ_I32(b.emmc_root, 0);
	CHECK_EQ_I32(b.meizu_fb, 0);
	CHECK_EQ_I32(b.vayu_ruca_scoped, 0);
	CHECK_EQ_I32(b.meizu_ccci, 0);
	CHECK_EQ_I32(b.meizu_vdec, -1);
	CHECK(!b.stage_explicit);
	CHECK_EQ_I32((int32_t)b.effective_stage, (int32_t)PRO7_STAGE_1_HELLO);

	/* Exact presets from pro7_profile.json -> stage inference */
	pro7_parse_bootargs("serial=3 -v cpus=8 vtimer_intid=27 meizu_soc=6757 rd=md0 meizu_emmc_ro=1 meizu_fb=0 meizu_usb=0 meizu_mali=0 meizu_audio=0 meizu_rear_amoled=0", &b);
	CHECK_EQ_I32((int32_t)b.effective_stage, (int32_t)PRO7_STAGE_1_HELLO);

	pro7_parse_bootargs("serial=3 -v emmc_root=1 meizu_emmc_ro=1 meizu_emmc_cow_mb=64 meizu_usb=1 jetsam_mem_mb=4096 sweetd=1 meizu_fb=0 meizu_mali=0", &b);
	CHECK_EQ_I32((int32_t)b.effective_stage, (int32_t)PRO7_STAGE_2_USB_EMMC);

	pro7_parse_bootargs("serial=3 -v emmc_root=1 meizu_usb=1 meizu_fb=1 meizu_fb_flip=1 osmesa_ext=1 vayu_ruca_scoped=2 sweetd=1 meizu_mali=0", &b);
	CHECK_EQ_I32((int32_t)b.effective_stage, (int32_t)PRO7_STAGE_3_OSMESA_SB);

	pro7_parse_bootargs("serial=3 -v emmc_root=1 meizu_fb=1 osmesa_ext=1 meizu_mali=1 meizu_mali_sync=1 vayu_ruca_scoped=2 meizu_audio=0 meizu_rear_amoled=0", &b);
	CHECK_EQ_I32((int32_t)b.effective_stage, (int32_t)PRO7_STAGE_4_MALI_PANFROST);

	pro7_parse_bootargs("serial=3 -v emmc_root=1 meizu_fb=1 osmesa_ext=1 meizu_mali=1 meizu_audio=1 meizu_rear_amoled=1 vayu_ruca_scoped=2", &b);
	CHECK_EQ_I32((int32_t)b.effective_stage, (int32_t)PRO7_STAGE_5_FULL_DAILY);
}

/* --------------------------------------------------------------------------
 * Test 2: Conditional /redwood/etc/inject.conf filter & strict RUCA=2 guard
 * -------------------------------------------------------------------------- */
static bool
mock_missing_rear_cb(const char *path, void *ctx)
{
	(void)ctx;
	return strcmp(path, PRO7_DYLIB_REAR_INJECT) != 0;
}

static void
test_inject_conf_filter(void)
{
	static const char *FULL_CONF =
	    "# Comment header\n"
	    "\n"
	    "/redwood/lib/libhakios.dylib backboardd containermanagerd\n"
	    "/redwood/lib/libhakios.gl.dylib backboardd\n"
	    "/redwood/lib/libhakios.sb.dylib SpringBoard\n"
	    "/redwood/lib/libhakios.ruca.dylib @apps MobileSafari trustd nsurlsessiond\n"
	    "/redwood/lib/libmeizu_rear_inject.dylib SpringBoard Camera\n"
	    "/redwood/lib/libpro7_a53_boost.dylib SpringBoard backboardd\n"
	    "/redwood/lib/libpro7_sb_bridge.dylib SpringBoard backboardd\n"
	    "/redwood/lib/libpro7_vcodec_vt.dylib mediaserverd SpringBoard Camera\n";

	pro7_bootargs_t args;
	pro7_inject_plan_t plan;
	pro7_inject_filter_opts_t opts;

	/* Strict vayu_ruca_scoped=2 guard: 0, 1, 3, -1 MUST ALL BLOCK libhakios.ruca.dylib */
	{
		const char *cases[] = {
			"emmc_root=1 meizu_fb=1",
			"emmc_root=1 meizu_fb=1 vayu_ruca_scoped=0",
			"emmc_root=1 meizu_fb=1 vayu_ruca_scoped=1",
			"emmc_root=1 meizu_fb=1 vayu_ruca_scoped=3",
			"emmc_root=1 meizu_fb=1 vayu_ruca_scoped=-1"
		};
		size_t ci;
		for (ci = 0; ci < sizeof(cases) / sizeof(cases[0]); ci++) {
			pro7_parse_bootargs(cases[ci], &args);
			pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
			CHECK(!plan.ruca_injected);
			CHECK(strstr(plan.sysctl_value, "libhakios.ruca.dylib") == NULL);
			/* libpro7_sb_bridge.dylib MUST be injected in Stage 3 */
			CHECK(plan.sb_bridge_injected);
			CHECK(strstr(plan.sysctl_value, "libpro7_sb_bridge.dylib SpringBoard backboardd") != NULL);
			/* Conditional libs off when bootargs are 0 */
			CHECK(!plan.rear_injected);
			CHECK(!plan.a53_boost_injected);
			CHECK(!plan.vcodec_vt_injected);
		}
	}

	/* vayu_ruca_scoped=2 allows libhakios.ruca.dylib with scoped targets */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 vayu_ruca_scoped=2", &args);
	pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
	CHECK(plan.ruca_injected);
	CHECK(strstr(plan.sysctl_value,
	    "/redwood/lib/libhakios.ruca.dylib @apps MobileSafari trustd nsurlsessiond") != NULL);
	CHECK(!plan.rear_injected);
	CHECK(!plan.a53_boost_injected);
	CHECK(plan.sb_bridge_injected);
	CHECK(!plan.vcodec_vt_injected);
	CHECK_EQ_U32(plan.allowed_count, 5u); /* hakios, gl, sb, ruca, sb_bridge */
	CHECK_EQ_U32(plan.dropped_count, 3u); /* rear, a53_boost, vcodec_vt */

	/* Wildcard target on libhakios.ruca.dylib MUST BE REJECTED even when vayu_ruca_scoped=2 */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 vayu_ruca_scoped=2", &args);
	pro7_filter_inject_conf("/redwood/lib/libhakios.ruca.dylib *\n/redwood/lib/libhakios.ruca.dylib @all\n",
	    &args, NULL, &plan);
	CHECK(!plan.ruca_injected);
	CHECK(strstr(plan.sysctl_value, "libhakios.ruca.dylib") == NULL);
	/* sb_bridge auto-synthesized in Stage 3 when omitted from inject.conf */
	CHECK(plan.sb_bridge_injected);
	CHECK_EQ_U32(plan.synthesized_count, 1u);

	/* Rear AMOLED + A53 fast blur gating */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_rear_amoled=1 pro7_a53_fast_blur=1", &args);
	pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
	CHECK(!plan.ruca_injected);
	CHECK(plan.rear_injected);
	CHECK(plan.a53_boost_injected);
	CHECK(plan.sb_bridge_injected);
	CHECK(!plan.vcodec_vt_injected);

	/* Rear AMOLED=2 does NOT enable rear inject (must be == 1) */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_rear_amoled=2 pro7_a53_fast_blur=2", &args);
	pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
	CHECK(!plan.rear_injected);
	CHECK(!plan.a53_boost_injected);

	/* VideoToolbox VCodec truth table: (0,0)->0, (1,0)->1, (0,1)->1, (1,1)->1 */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_vdec=0 meizu_venc=0", &args);
	pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
	CHECK(!plan.vcodec_vt_injected);

	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_vdec=1 meizu_venc=0", &args);
	pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
	CHECK(plan.vcodec_vt_injected);

	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_vdec=0 meizu_venc=1", &args);
	pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
	CHECK(plan.vcodec_vt_injected);

	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_vdec=1 meizu_venc=1", &args);
	pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
	CHECK(plan.vcodec_vt_injected);

	/* Auto-synthesis of both sb_bridge and vcodec_vt when inject.conf is minimal */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_vdec=1", &args);
	pro7_filter_inject_conf("/redwood/lib/libhakios.sb.dylib SpringBoard\n", &args, NULL, &plan);
	CHECK(plan.sb_bridge_injected);
	CHECK(plan.vcodec_vt_injected);
	CHECK_EQ_U32(plan.synthesized_count, 2u);
	CHECK_EQ_U32(plan.allowed_count, 3u);

	/* Non-SpringBoard stages (Stage 1 & Stage 2): NOTHING injected (not even RUCA=2 or sb_bridge) */
	pro7_parse_bootargs("meizu_fb=0 vayu_ruca_scoped=2 meizu_rear_amoled=1 pro7_a53_fast_blur=1 meizu_vdec=1", &args);
	CHECK_EQ_I32((int32_t)args.effective_stage, (int32_t)PRO7_STAGE_1_HELLO);
	pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
	CHECK_EQ_U32(plan.allowed_count, 0u);
	CHECK_EQ_U32(plan.synthesized_count, 0u);
	CHECK(!plan.ruca_injected);
	CHECK(!plan.sb_bridge_injected);
	CHECK(plan.sysctl_len == 0u);

	pro7_parse_bootargs("emmc_root=1 meizu_usb=1 meizu_fb=0 vayu_ruca_scoped=2", &args);
	CHECK_EQ_I32((int32_t)args.effective_stage, (int32_t)PRO7_STAGE_2_USB_EMMC);
	pro7_filter_inject_conf(FULL_CONF, &args, NULL, &plan);
	CHECK_EQ_U32(plan.allowed_count, 0u);
	CHECK(!plan.sb_bridge_injected);
	CHECK(!plan.ruca_injected);

	/* File-exists callback & drop_gl_if_no_osmesa */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_rear_amoled=1 vayu_ruca_scoped=2", &args);
	pro7_inject_filter_opts_default(&opts);
	opts.file_exists = mock_missing_rear_cb;
	opts.drop_gl_if_no_osmesa = true;
	opts.osmesa_available = false;
	pro7_filter_inject_conf(FULL_CONF, &args, &opts, &plan);
	CHECK(!plan.rear_injected);
	CHECK(plan.ruca_injected);
	CHECK(plan.sb_bridge_injected);
	CHECK(strstr(plan.sysctl_value, "libhakios.gl.dylib") == NULL);

	/* Malformed lines (relative path, missing targets, embedded semicolon) rejected */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1", &args);
	pro7_filter_inject_conf(
	    "relative/libbad.dylib SpringBoard\n"
	    "/redwood/lib/libnotarget.dylib\n"
	    "/redwood/lib/libsemi.dylib SpringBoard;evil\n",
	    &args, NULL, &plan);
	CHECK(strstr(plan.sysctl_value, "libbad") == NULL);
	CHECK(strstr(plan.sysctl_value, "libnotarget") == NULL);
	CHECK(strstr(plan.sysctl_value, "libsemi") == NULL);
	CHECK_EQ_U32(plan.dropped_count, 3u);
}

/* --------------------------------------------------------------------------
 * Test 3: osmesa_ext=1 symlink planner
 * -------------------------------------------------------------------------- */
static void
test_osmesa_symlink_plan(void)
{
	pro7_bootargs_t args;
	pro7_env_probe_t env;
	pro7_osmesa_plan_t op;

	/* Stage 3 with osmesa_ext=1: creates libOSMesa.8.dylib + optional HakiosMetal, skips libredwoodair */
	pro7_parse_bootargs("emmc_root=1 osmesa_ext=1 meizu_fb=1 meizu_mali=0", &args);
	env = make_full_env();
	pro7_plan_osmesa_symlinks(&args, &env, &op);
	CHECK_EQ_U32(op.count, 3u);
	CHECK(op.osmesa_ready);
	CHECK(op.metal_ready);
	CHECK_EQ_I32((int32_t)op.entries[0].action, (int32_t)PRO7_SYMLINK_CREATE);
	CHECK(strcmp(op.entries[0].link_path, PRO7_PATH_RAM_OSMESA) == 0);
	CHECK(strcmp(op.entries[0].target_path, PRO7_PATH_EMMC_OSMESA) == 0);
	CHECK_EQ_I32((int32_t)op.entries[1].action, (int32_t)PRO7_SYMLINK_CREATE);
	CHECK_EQ_I32((int32_t)op.entries[2].action, (int32_t)PRO7_SYMLINK_SKIP);

	/* Stage 4 (meizu_mali=1) with osmesa_ext=1: creates all 3 symlinks including libredwoodair.dylib */
	pro7_parse_bootargs("emmc_root=1 osmesa_ext=1 meizu_fb=1 meizu_mali=1", &args);
	pro7_plan_osmesa_symlinks(&args, &env, &op);
	CHECK(op.osmesa_ready);
	CHECK(op.metal_ready);
	CHECK_EQ_I32((int32_t)op.entries[0].action, (int32_t)PRO7_SYMLINK_CREATE);
	CHECK_EQ_I32((int32_t)op.entries[1].action, (int32_t)PRO7_SYMLINK_CREATE);
	CHECK_EQ_I32((int32_t)op.entries[2].action, (int32_t)PRO7_SYMLINK_CREATE);
	CHECK(strcmp(op.entries[2].link_path, PRO7_PATH_RAM_AIR_LINK) == 0);

	/* Already present on ramdisk -> ALREADY_OK */
	env.ram_osmesa_exists = true;
	env.ram_metal_exists = true;
	env.ram_air_link_exists = true;
	pro7_plan_osmesa_symlinks(&args, &env, &op);
	CHECK_EQ_I32((int32_t)op.entries[0].action, (int32_t)PRO7_SYMLINK_ALREADY_OK);
	CHECK_EQ_I32((int32_t)op.entries[1].action, (int32_t)PRO7_SYMLINK_ALREADY_OK);
	CHECK_EQ_I32((int32_t)op.entries[2].action, (int32_t)PRO7_SYMLINK_ALREADY_OK);

	/* Missing eMMC targets -> MISSING_TARGET & osmesa_ready=false */
	env = make_full_env();
	env.emmc_osmesa_exists = false;
	env.emmc_metal_exists = false;
	pro7_plan_osmesa_symlinks(&args, &env, &op);
	CHECK(!op.osmesa_ready);
	CHECK(!op.metal_ready);
	CHECK_EQ_I32((int32_t)op.entries[0].action, (int32_t)PRO7_SYMLINK_MISSING_TARGET);
	CHECK_EQ_I32((int32_t)op.entries[1].action, (int32_t)PRO7_SYMLINK_MISSING_TARGET);
	CHECK_EQ_I32((int32_t)op.entries[2].action, (int32_t)PRO7_SYMLINK_MISSING_TARGET);

	/* osmesa_ext=0 -> all skipped */
	pro7_parse_bootargs("emmc_root=1 osmesa_ext=0 meizu_fb=1 meizu_mali=1", &args);
	env = make_full_env();
	pro7_plan_osmesa_symlinks(&args, &env, &op);
	CHECK_EQ_I32((int32_t)op.entries[0].action, (int32_t)PRO7_SYMLINK_SKIP);
	CHECK_EQ_I32((int32_t)op.entries[1].action, (int32_t)PRO7_SYMLINK_SKIP);
	CHECK_EQ_I32((int32_t)op.entries[2].action, (int32_t)PRO7_SYMLINK_SKIP);
}

/* --------------------------------------------------------------------------
 * Test 4: pro7_launchd_calm disabled.plist auditor & mediaremoted protection
 * -------------------------------------------------------------------------- */
static void
test_launchd_calm_audit(void)
{
	static char xml[8192];
	size_t xml_len = 0;
	pro7_calm_audit_t audit;

	CHECK(pro7_calm_emit_disabled_plist(xml, sizeof(xml), &xml_len));
	CHECK(xml_len > 1000u);

	pro7_calm_audit_disabled_plist(xml, xml_len, &audit);
	CHECK(audit.xml_plausible);
	CHECK(audit.safe_to_install);
	CHECK(!audit.mediaremoted_disabled);
	CHECK(!audit.springboard_disabled);
	CHECK(!audit.backboardd_disabled);
	CHECK(!audit.mediaserverd_disabled);
	CHECK_EQ_U32(audit.protected_disabled_count, 0u);
	CHECK_EQ_U32(audit.disabled_hogs_present, (uint32_t)PRO7_CALM_DISABLED_COUNT);
	CHECK_EQ_U32((uint32_t)PRO7_CALM_DISABLED_COUNT, 49u);
	CHECK_EQ_U32((uint32_t)PRO7_CALM_UNDISABLE_COUNT, 16u);
	CHECK_EQ_I32((int32_t)pro7_plist_lookup_bool(xml, xml_len, "com.apple.mediaremoted"),
	    (int32_t)PRO7_PLIST_VAL_FALSE);
	CHECK_EQ_I32((int32_t)pro7_plist_lookup_bool(xml, xml_len, "com.apple.photoanalysisd"),
	    (int32_t)PRO7_PLIST_VAL_TRUE);

	/* Poisoned plist disabling com.apple.mediaremoted MUST BE REJECTED (prevents 220% SB CPU spin) */
	{
		static const char *POISON_MEDIAREMOTED =
		    "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict>"
		    "<key>com.apple.fileindexerd</key><true/>"
		    "<key>com.apple.corespotlightd</key><true/>"
		    "<key>com.apple.searchd</key><true/>"
		    "<key>com.apple.photoanalysisd</key><true/>"
		    "<key>com.apple.mediaanalysisd</key><true/>"
		    "<key>com.apple.aned</key><true/>"
		    "<key>com.apple.cloudd</key><true/>"
		    "<key>com.apple.assistantd</key><true/>"
		    "<key>com.apple.duetexpertd</key><true/>"
		    "<key>com.apple.watchdogd</key><true/>"
		    "<key>com.apple.mediaremoted</key><true/>"
		    "</dict></plist>";
		pro7_calm_audit_disabled_plist(POISON_MEDIAREMOTED, strlen(POISON_MEDIAREMOTED), &audit);
		CHECK(audit.xml_plausible);
		CHECK(audit.mediaremoted_disabled);
		CHECK_EQ_U32(audit.protected_disabled_count, 1u);
		CHECK(!audit.safe_to_install);
	}

	/* Poisoned plist disabling SpringBoard MUST BE REJECTED */
	{
		static const char *POISON_SB =
		    "<plist version=\"1.0\"><dict>"
		    "<key>com.apple.SpringBoard</key>\n\t<true/>\n"
		    "</dict></plist>";
		pro7_calm_audit_disabled_plist(POISON_SB, strlen(POISON_SB), &audit);
		CHECK(audit.springboard_disabled);
		CHECK(!audit.safe_to_install);
	}

	/* Truncated / corrupt XML rejected */
	pro7_calm_audit_disabled_plist("not xml", 7u, &audit);
	CHECK(!audit.xml_plausible);
	CHECK(!audit.safe_to_install);
}

/* --------------------------------------------------------------------------
 * Test 5: Core PRO 7 daemon spawn plan (device AND bootarg gating)
 * -------------------------------------------------------------------------- */
static void
test_daemon_plan(void)
{
	pro7_bootargs_t args;
	pro7_env_probe_t env;
	pro7_daemon_plan_t dp;
	const pro7_daemon_entry_t *d;

	/* Stage 3 with no extra hardware devices -> only sweetd enabled */
	pro7_parse_bootargs("emmc_root=1 osmesa_ext=1 meizu_fb=1", &args);
	env = make_full_env();
	pro7_plan_daemons(&args, &env, &dp);
	CHECK_EQ_U32(dp.count, 4u);
	CHECK_EQ_U32(dp.enabled_count, 1u);
	d = find_daemon(&dp, "sweetd");
	CHECK(d != NULL && d->enabled);
	d = find_daemon(&dp, "meizu_rear_iosd");
	CHECK(d != NULL && !d->enabled);
	d = find_daemon(&dp, "pro7_camera_isp_daemon");
	CHECK(d != NULL && !d->enabled);
	d = find_daemon(&dp, "mtk_at_ctshim_adapter");
	CHECK(d != NULL && !d->enabled);

	/* Devices present, but bootargs still 0 -> hardware daemons MUST NOT spawn */
	env.dev_rear_fb_exists = true;
	env.dev_camera_exists = true;
	env.dev_mtk_at_exists = true;
	pro7_plan_daemons(&args, &env, &dp);
	CHECK_EQ_U32(dp.enabled_count, 1u);

	/* Bootargs enabled, but devices missing -> hardware daemons MUST NOT spawn */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_mali=1 meizu_rear_amoled=1 meizu_cam=1 meizu_ccci=2", &args);
	env = make_full_env();
	pro7_plan_daemons(&args, &env, &dp);
	CHECK_EQ_U32(dp.enabled_count, 1u);

	/* Both bootargs AND devices present -> all 4 PRO 7 daemons spawn */
	env.dev_rear_fb_exists = true;
	env.dev_camera_exists = true;
	env.dev_mtk_at_exists = true;
	pro7_plan_daemons(&args, &env, &dp);
	CHECK_EQ_U32(dp.enabled_count, 4u);
	d = find_daemon(&dp, "meizu_rear_iosd");
	CHECK(d != NULL && d->enabled && strcmp(d->arg2, PRO7_DEV_REAR_FB) == 0);
	d = find_daemon(&dp, "pro7_camera_isp_daemon");
	CHECK(d != NULL && d->enabled);
	d = find_daemon(&dp, "mtk_at_ctshim_adapter");
	CHECK(d != NULL && d->enabled);
}

/* --------------------------------------------------------------------------
 * Test 6: Ordered pre-launchd bootstrap planner (All 5 stages + Rescue fallbacks)
 * -------------------------------------------------------------------------- */
static void
test_bootstrap_planner_all_stages(void)
{
	pro7_bootargs_t args;
	pro7_env_probe_t env;
	pro7_bootstrap_plan_t plan;

	/* Stage 1 (hello): NEVER mounts xnusys, NEVER execs launchd, enters rescue watchdog */
	pro7_parse_bootargs("serial=3 -v cpus=8 meizu_soc=6757 rd=md0 meizu_fb=0", &args);
	env = make_full_env();
	env.xnusys_mounted = false;
	env.xnusys_can_mount = false;
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.stage, (int32_t)PRO7_STAGE_1_HELLO);
	CHECK_EQ_I32((int32_t)plan.handoff, (int32_t)PRO7_HANDOFF_STAGE1_HELLO_RESCUE);
	CHECK(!plan.will_exec_launchd);
	CHECK(plan.fallback_to_rescue);
	CHECK(!plan_has_step(&plan, PRO7_STEP_MOUNT_XNUSYS));
	CHECK(!plan_has_step(&plan, PRO7_STEP_EXEC_LAUNCHD));
	CHECK(plan_has_step(&plan, PRO7_STEP_RESCUE_SHELL_WATCHDOG));

	/* Stage 2 (USB + RO eMMC): mounts xnusys if unmounted, spawns sweetd, NEVER execs launchd */
	pro7_parse_bootargs("serial=3 -v emmc_root=1 meizu_usb=1 sweetd=1 meizu_fb=0", &args);
	env = make_full_env();
	env.xnusys_mounted = false;
	env.xnusys_can_mount = true;
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.stage, (int32_t)PRO7_STAGE_2_USB_EMMC);
	CHECK_EQ_I32((int32_t)plan.handoff, (int32_t)PRO7_HANDOFF_STAGE2_USB_EMMC_RESCUE);
	CHECK(!plan.will_exec_launchd);
	CHECK(plan.fallback_to_rescue);
	CHECK(plan_has_step(&plan, PRO7_STEP_MOUNT_XNUSYS));
	CHECK(plan_has_step(&plan, PRO7_STEP_RESCUE_SPAWN_SWEETD));
	CHECK(plan_has_step(&plan, PRO7_STEP_RESCUE_SHELL_WATCHDOG));
	CHECK(!plan_has_step(&plan, PRO7_STEP_EXEC_LAUNCHD));

	/* Stage 3 (OSMesa eMMC split + SpringBoard): exact ordering verified */
	pro7_parse_bootargs("serial=3 -v emmc_root=1 osmesa_ext=1 meizu_fb=1 vayu_ruca_scoped=2 sweetd=1", &args);
	env = make_full_env();
	env.xnusys_mounted = false;
	env.xnusys_can_mount = true;
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.stage, (int32_t)PRO7_STAGE_3_OSMESA_SB);
	CHECK_EQ_I32((int32_t)plan.handoff, (int32_t)PRO7_HANDOFF_LAUNCHD);
	CHECK(plan.will_exec_launchd);
	CHECK(!plan.fallback_to_rescue);
	CHECK(!plan.degraded_no_osmesa);
	CHECK(!plan_has_step(&plan, PRO7_STEP_PANFROST_PREWARM));
	/* Verify strict ordering: mount_var < mount_xnusys < osmesa < disabled < inject < verify < daemons < launchd */
	CHECK(plan_step_index(&plan, PRO7_STEP_MOUNT_VAR_RAMFS) <
	      plan_step_index(&plan, PRO7_STEP_MOUNT_XNUSYS));
	CHECK(plan_step_index(&plan, PRO7_STEP_MOUNT_XNUSYS) <
	      plan_step_index(&plan, PRO7_STEP_VERIFY_OSMESA_SYMLINKS));
	CHECK(plan_step_index(&plan, PRO7_STEP_VERIFY_OSMESA_SYMLINKS) <
	      plan_step_index(&plan, PRO7_STEP_INSTALL_DISABLED_PLISTS));
	CHECK(plan_step_index(&plan, PRO7_STEP_INSTALL_DISABLED_PLISTS) <
	      plan_step_index(&plan, PRO7_STEP_PROGRAM_EXEC_INJECT));
	CHECK(plan_step_index(&plan, PRO7_STEP_PROGRAM_EXEC_INJECT) <
	      plan_step_index(&plan, PRO7_STEP_VERIFY_CORE_BINARIES));
	CHECK(plan_step_index(&plan, PRO7_STEP_VERIFY_CORE_BINARIES) <
	      plan_step_index(&plan, PRO7_STEP_SPAWN_CORE_DAEMONS));
	CHECK(plan_step_index(&plan, PRO7_STEP_SPAWN_CORE_DAEMONS) <
	      plan_step_index(&plan, PRO7_STEP_EXEC_LAUNCHD));

	/* Stage 4 (Mali-T880 Panfrost): includes pro7_panfrost_sb_prewarm BEFORE execve(launchd) */
	pro7_parse_bootargs("serial=3 -v emmc_root=1 osmesa_ext=1 meizu_fb=1 meizu_mali=1 vayu_ruca_scoped=2", &args);
	env = make_full_env();
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.stage, (int32_t)PRO7_STAGE_4_MALI_PANFROST);
	CHECK(plan.will_exec_launchd);
	CHECK(plan_has_step(&plan, PRO7_STEP_PANFROST_PREWARM));
	CHECK(plan_step_index(&plan, PRO7_STEP_SPAWN_CORE_DAEMONS) <
	      plan_step_index(&plan, PRO7_STEP_PANFROST_PREWARM));
	CHECK(plan_step_index(&plan, PRO7_STEP_PANFROST_PREWARM) <
	      plan_step_index(&plan, PRO7_STEP_EXEC_LAUNCHD));

	/* Stage 4 with pro7_prewarm=0 skips prewarm cleanly */
	pro7_parse_bootargs("emmc_root=1 osmesa_ext=1 meizu_fb=1 meizu_mali=1 pro7_prewarm=0", &args);
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK(plan.will_exec_launchd);
	CHECK(!plan_has_step(&plan, PRO7_STEP_PANFROST_PREWARM));

	/* Stage 5 (Full Daily): all daemons + prewarm + launchd handoff */
	pro7_parse_bootargs(
	    "emmc_root=1 osmesa_ext=1 meizu_fb=1 meizu_mali=1 meizu_rear_amoled=1 "
	    "meizu_cam=1 meizu_ccci=2 meizu_vdec=1 vayu_ruca_scoped=2 pro7_a53_fast_blur=1",
	    &args);
	env = make_full_env();
	env.dev_rear_fb_exists = true;
	env.dev_camera_exists = true;
	env.dev_mtk_at_exists = true;
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.stage, (int32_t)PRO7_STAGE_5_FULL_DAILY);
	CHECK(plan.will_exec_launchd);
	CHECK_EQ_U32(plan.daemons.enabled_count, 4u);
	CHECK(plan_has_step(&plan, PRO7_STEP_PANFROST_PREWARM));
	CHECK(plan_has_step(&plan, PRO7_STEP_EXEC_LAUNCHD));
}

/* --------------------------------------------------------------------------
 * Test 7: Missing-xnusys & missing-binary graceful rescue fallbacks
 * -------------------------------------------------------------------------- */
static void
test_graceful_rescue_fallbacks(void)
{
	pro7_bootargs_t args;
	pro7_env_probe_t env;
	pro7_bootstrap_plan_t plan;

	/* Stage 3 requested, but xnusys is NOT mounted and cannot mount -> safe rescue fallback */
	pro7_parse_bootargs("emmc_root=1 osmesa_ext=1 meizu_fb=1 pro7_sb_stage=3", &args);
	env = make_full_env();
	env.xnusys_mounted = false;
	env.xnusys_can_mount = false;
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.handoff, (int32_t)PRO7_HANDOFF_FALLBACK_NO_XNUSYS);
	CHECK(!plan.will_exec_launchd);
	CHECK(plan.fallback_to_rescue);
	CHECK(plan_has_step(&plan, PRO7_STEP_RESCUE_SPAWN_SWEETD));
	CHECK(plan_has_step(&plan, PRO7_STEP_RESCUE_SHELL_WATCHDOG));
	CHECK(!plan_has_step(&plan, PRO7_STEP_EXEC_LAUNCHD));

	/* Missing /sbin/launchd -> rescue fallback */
	env = make_full_env();
	env.bin_launchd_exists = false;
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.handoff, (int32_t)PRO7_HANDOFF_FALLBACK_MISSING_CORE_BIN);
	CHECK(!plan.will_exec_launchd);
	CHECK(plan.fallback_to_rescue);

	/* Missing SpringBoard -> rescue fallback */
	env = make_full_env();
	env.bin_springboard_exists = false;
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.handoff, (int32_t)PRO7_HANDOFF_FALLBACK_MISSING_CORE_BIN);
	CHECK(!plan.will_exec_launchd);
	CHECK(plan.fallback_to_rescue);

	/* Missing backboardd -> rescue fallback */
	env = make_full_env();
	env.bin_backboardd_exists = false;
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.handoff, (int32_t)PRO7_HANDOFF_FALLBACK_MISSING_CORE_BIN);
	CHECK(!plan.will_exec_launchd);
	CHECK(plan.fallback_to_rescue);

	/* Missing mediaremoted -> mediaremoted_warning=true + safe rescue fallback */
	env = make_full_env();
	env.bin_mediaremoted_exists = false;
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK(plan.mediaremoted_warning);
	CHECK_EQ_I32((int32_t)plan.handoff, (int32_t)PRO7_HANDOFF_FALLBACK_MISSING_CORE_BIN);
	CHECK(!plan.will_exec_launchd);
	CHECK(plan.fallback_to_rescue);

	/* Explicit pro7_rescue=1 overrides Stage 5 */
	pro7_parse_bootargs("emmc_root=1 meizu_fb=1 meizu_mali=1 pro7_sb_stage=5 pro7_rescue=1", &args);
	env = make_full_env();
	pro7_build_bootstrap_plan(&args, &env, &plan);
	CHECK_EQ_I32((int32_t)plan.handoff, (int32_t)PRO7_HANDOFF_FALLBACK_EXPLICIT_RESCUE);
	CHECK(!plan.will_exec_launchd);
	CHECK(plan.fallback_to_rescue);

	/* vnodes calculation for 4 GB LPDDR4X and smaller/edge sizes */
	CHECK_EQ_I32(pro7_maxvnodes_for_memsize(4ULL * 1024ULL * 1024ULL * 1024ULL), 32768);
	CHECK_EQ_I32(pro7_maxvnodes_for_memsize(512ULL * 1024ULL * 1024ULL), 9216);
	CHECK_EQ_I32(pro7_maxvnodes_for_memsize(0ULL), 1024);

	/* String/enum name helpers return non-empty strings */
	CHECK(strcmp(pro7_stage_name(PRO7_STAGE_3_OSMESA_SB), "stage3_osmesa_sb") == 0);
	CHECK(strcmp(pro7_step_name(PRO7_STEP_EXEC_LAUNCHD), "exec_launchd") == 0);
	CHECK(strcmp(pro7_handoff_name(PRO7_HANDOFF_LAUNCHD), "execve(/sbin/launchd)") == 0);
	CHECK(strcmp(pro7_inject_decision_name(PRO7_INJECT_DROP_RUCA_NOT_2), "drop:vayu_ruca_scoped!=2") == 0);
}

int
main(void)
{
	test_bootargs_parser();
	test_inject_conf_filter();
	test_osmesa_symlink_plan();
	test_launchd_calm_audit();
	test_daemon_plan();
	test_bootstrap_planner_all_stages();
	test_graceful_rescue_fallbacks();

	printf("test_p7w4_04_sb_init: %u passed, %u failed\n", g_passed, g_failed);
	return g_failed == 0 ? 0 : 1;
}

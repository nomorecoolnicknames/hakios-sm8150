/*
 * test_p7w3_10_a53_tune.c
 *
 * Host C11 ASan+UBSan verification suite (200+ assertions) for P7W3-10:
 *   1. Zero-overhead bypass guarantee when meizu_a53_tune=0 (vayu/QEMU safety)
 *   2. Asymmetric MT6757CD Cortex-A53 cluster classification (LL 0..3 vs L 4..7) & burst limiter
 *   3. 4 GB LPDDR4X Jetsam band & 16 KB page budget calculator + sum & eviction invariants
 *   4. CoreAnimation Gaussian blur clamp (<= 8.0) & 1/4-res downsample fillrate math
 *   5. Live frame-time p50/p95/p99 ms histogram tracker
 *   6. Backported F46-01 strict Russian CA allowlist / 100% foreign-domain reject
 *   7. Backported F45-10 outdoor Wi-Fi fail-CLOSED & stale configd scrubbing FSM
 *   8. Live pro7_ruca_outdoor_policy.json manifest validator (all allow/reject domains & pins)
 *
 * Build & run with GCC and Clang:
 *   cc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined \
 *      test_p7w3_10_a53_tune.c -o test_p7w3_10_a53_tune && ./test_p7w3_10_a53_tune pro7_ruca_outdoor_policy.json
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_a53_sched_jetsam_logic.h"

static uint32_t g_checks = 0U;
static uint32_t g_fails  = 0U;

#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		g_fails++; \
		fprintf(stderr, "[FAIL] line %d: %s\n", __LINE__, (msg)); \
	} \
} while (0)

#define CHECK_EQ_U32(got, exp, msg) do { \
	uint32_t _g = (uint32_t)(got); \
	uint32_t _e = (uint32_t)(exp); \
	g_checks++; \
	if (_g != _e) { \
		g_fails++; \
		fprintf(stderr, "[FAIL] line %d: %s (got=%u expect=%u)\n", __LINE__, (msg), _g, _e); \
	} \
} while (0)

#define CHECK_NEAR_DBL(got, exp, eps, msg) do { \
	double _g = (got); \
	double _e = (exp); \
	double _d = (_g >= _e) ? (_g - _e) : (_e - _g); \
	g_checks++; \
	if (!(_d <= (eps))) { \
		g_fails++; \
		fprintf(stderr, "[FAIL] line %d: %s (got=%.4f expect=%.4f)\n", __LINE__, (msg), _g, _e); \
	} \
} while (0)

/* ============================================================================
 * 1. Zero-Overhead Guarantee when meizu_a53_tune=0 + Boot-Arg Parser
 * ============================================================================ */

static void
test_zero_overhead_and_bootargs(void)
{
	pro7_sched_decision_t dec;
	pro7_burst_limiter_t bl;
	uint32_t val = 99U;

	/* Last-wins boot-arg parser */
	CHECK(!pro7_parse_bootarg_u32("serial=3 cpus=8", "meizu_a53_tune", &val),
	    "missing meizu_a53_tune returns false");
	CHECK(pro7_parse_bootarg_u32("meizu_a53_tune=1 serial=3 meizu_a53_tune=0",
	    "meizu_a53_tune", &val), "last-wins parse succeeds");
	CHECK_EQ_U32(val, 0U, "last-wins meizu_a53_tune=0 wins over =1");

	CHECK(pro7_parse_bootarg_u32("meizu_a53_tune=0 pro7_a53_fast_blur=1 meizu_a53_tune=1",
	    "meizu_a53_tune", &val), "last-wins meizu_a53_tune=1");
	CHECK_EQ_U32(val, 1U, "value is 1");

	CHECK(!pro7_parse_bootarg_u32("xmeizu_a53_tune=1 meizu_a53_tune=abc",
	    "meizu_a53_tune", &val), "reject prefix collision & non-numeric value");

	/* When tune_enabled=false (meizu_a53_tune=0), EVERY process is strict BYPASS */
	const char *const procs[] = {
		"SpringBoard", "backboardd", "mediaserverd", "meizu_rear_iosd",
		"Camera", "MobileSafari", "fileindexerd", "cloudd", "MyBankApp"
	};
	pro7_burst_limiter_init(&bl);
	for (size_t i = 0U; i < sizeof(procs) / sizeof(procs[0]); i++) {
		dec = pro7_classify_process(false, procs[i], true, 250U);
		CHECK_EQ_U32(dec.tier, PRO7_TIER_BYPASS, "tune=0 -> PRO7_TIER_BYPASS");
		CHECK_EQ_U32(dec.preferred_cpu_mask, PRO7_ALL_CPU_MASK, "tune=0 -> 0xFF mask");
		CHECK_EQ_U32(dec.burst_duration_ms, 0U, "tune=0 -> 0 ms burst");
		CHECK(!dec.trigger_cpufreq_boost, "tune=0 -> never triggers cpufreq boost");
		CHECK_EQ_U32(pro7_burst_limiter_eval(false, &bl, &dec, 1000ULL + i * 100ULL, 0U, false),
		    0U, "burst limiter returns 0 when tune=0");
	}
	CHECK_EQ_U32(bl.total_boosts, 0U, "0 total boosts when meizu_a53_tune=0");
}

/* ============================================================================
 * 2. Asymmetric Cortex-A53 Cluster Policy & Burst Limiter
 * ============================================================================ */

static void
test_a53_cluster_policy(void)
{
	const char *const cluster_l_ui[] = {
		"SpringBoard", "backboardd", "Camera", "MobileSafari",
		"AppStore", "Preferences", "MobilePhone", "MobileSMS"
	};
	const char *const cluster_l_media[] = {
		"mediaserverd", "mediaremoted", "meizu_rear_iosd", "cameracaptured", "replayd"
	};
	const char *const cluster_ll_eco[] = {
		"fileindexerd", "corespotlightd", "searchd", "photoanalysisd",
		"mediaanalysisd", "cloudd", "duetexpertd", "coreduetd",
		"biomed", "ReportCrash", "assistantd", "chronod"
	};
	const char *const balanced_sys[] = {
		"launchd", "runningboardd", "trustd", "wifid", "configd",
		"bluetoothd", "CommCenter", "sweetd", "ctshimd", "apphangd"
	};

	for (size_t i = 0U; i < sizeof(cluster_l_ui) / sizeof(cluster_l_ui[0]); i++) {
		pro7_sched_decision_t d = pro7_classify_process(true, cluster_l_ui[i], false, 250U);
		CHECK_EQ_U32(d.tier, PRO7_TIER_CLUSTER_L_HIGH, "UI proc -> CLUSTER_L_HIGH");
		CHECK_EQ_U32(d.preferred_cpu_mask, PRO7_CLUSTER_L_CPU_MASK, "UI proc -> cpu 4..7 (0xF0)");
		CHECK_EQ_U32(d.burst_duration_ms, 250U, "UI proc -> 250 ms burst");
		CHECK_EQ_U32(d.qos_hint, PRO7_QOS_USER_INTERACTIVE, "UI proc -> USER_INTERACTIVE");
		CHECK(d.trigger_cpufreq_boost, "UI proc triggers cpufreq boost");
	}

	for (size_t i = 0U; i < sizeof(cluster_l_media) / sizeof(cluster_l_media[0]); i++) {
		pro7_sched_decision_t d = pro7_classify_process(true, cluster_l_media[i], false, 250U);
		CHECK_EQ_U32(d.tier, PRO7_TIER_CLUSTER_L_HIGH, "media proc -> CLUSTER_L_HIGH");
		CHECK_EQ_U32(d.preferred_cpu_mask, PRO7_CLUSTER_L_CPU_MASK, "media proc -> cpu 4..7");
		CHECK_EQ_U32(d.burst_duration_ms, 150U, "media proc -> 150 ms burst");
		CHECK(d.trigger_cpufreq_boost, "media proc triggers cpufreq boost");
	}

	for (size_t i = 0U; i < sizeof(cluster_ll_eco) / sizeof(cluster_ll_eco[0]); i++) {
		pro7_sched_decision_t d = pro7_classify_process(true, cluster_ll_eco[i], false, 250U);
		CHECK_EQ_U32(d.tier, PRO7_TIER_CLUSTER_LL_ECO, "eco daemon -> CLUSTER_LL_ECO");
		CHECK_EQ_U32(d.preferred_cpu_mask, PRO7_CLUSTER_LL_CPU_MASK, "eco daemon -> cpu 0..3 (0x0F)");
		CHECK_EQ_U32(d.burst_duration_ms, 0U, "eco daemon -> 0 ms burst");
		CHECK(!d.trigger_cpufreq_boost, "eco daemon NEVER triggers cpufreq boost");
	}

	for (size_t i = 0U; i < sizeof(balanced_sys) / sizeof(balanced_sys[0]); i++) {
		pro7_sched_decision_t d = pro7_classify_process(true, balanced_sys[i], false, 250U);
		CHECK_EQ_U32(d.tier, PRO7_TIER_CLUSTER_BALANCED, "sys daemon -> CLUSTER_BALANCED");
		CHECK_EQ_U32(d.preferred_cpu_mask, PRO7_ALL_CPU_MASK, "sys daemon -> 0xFF");
		CHECK(!d.trigger_cpufreq_boost, "sys daemon does not force burst");
	}

	/* Unknown 3rd-party app: foreground -> Cluster L, background -> Cluster LL */
	{
		pro7_sched_decision_t fg = pro7_classify_process(true, "SberbankOnline", true, 300U);
		pro7_sched_decision_t bg = pro7_classify_process(true, "SberbankOnline", false, 300U);
		CHECK_EQ_U32(fg.tier, PRO7_TIER_CLUSTER_L_HIGH, "FG 3rd-party app -> CLUSTER_L_HIGH");
		CHECK_EQ_U32(fg.burst_duration_ms, 300U, "custom burst duration respected");
		CHECK_EQ_U32(bg.tier, PRO7_TIER_CLUSTER_LL_ECO, "BG cached app -> CLUSTER_LL_ECO");
		CHECK_EQ_U32(bg.preferred_cpu_mask, PRO7_CLUSTER_LL_CPU_MASK, "BG app pinned to LL");
	}

	/* Burst rate-limiter, thermal suppression (>= stage 2), and display-off suppression */
	{
		pro7_burst_limiter_t bl;
		pro7_sched_decision_t sb = pro7_classify_process(true, "SpringBoard", true, 250U);
		pro7_sched_decision_t eco = pro7_classify_process(true, "cloudd", false, 250U);
		pro7_burst_limiter_init(&bl);

		CHECK_EQ_U32(pro7_burst_limiter_eval(true, &bl, &sb, 1000ULL, 0U, false),
		    250U, "first burst triggers 250 ms");
		CHECK_EQ_U32(pro7_burst_limiter_eval(true, &bl, &sb, 1020ULL, 0U, false),
		    0U, "rate-limited within 40 ms window");
		CHECK_EQ_U32(bl.suppressed_rate, 1U, "suppressed_rate incremented");
		CHECK_EQ_U32(pro7_burst_limiter_eval(true, &bl, &sb, 1045ULL, 1U, false),
		    250U, "burst allowed after 45 ms at thermal stage 1 (warm)");
		CHECK_EQ_U32(pro7_burst_limiter_eval(true, &bl, &sb, 1200ULL, 2U, false),
		    0U, "burst suppressed at thermal stage 2 (>=80 C hot)");
		CHECK_EQ_U32(bl.suppressed_thermal, 1U, "suppressed_thermal incremented");
		CHECK_EQ_U32(pro7_burst_limiter_eval(true, &bl, &sb, 1400ULL, 0U, true),
		    0U, "burst suppressed when display_off=true");
		CHECK_EQ_U32(bl.suppressed_display_off, 1U, "suppressed_display_off incremented");
		CHECK_EQ_U32(pro7_burst_limiter_eval(true, &bl, &eco, 1600ULL, 0U, false),
		    0U, "eco daemon never boosts");
		CHECK_EQ_U32(bl.total_boosts, 2U, "exactly 2 boosts granted");
	}
}

/* ============================================================================
 * 3. 4 GB LPDDR4X Jetsam Band & 16 KB Page Budget Calculator
 * ============================================================================ */

static void
test_jetsam_4gb_budgets(void)
{
	pro7_jetsam_budget_t b;
	pro7_jetsam_proc_limit_t lim;

	CHECK(pro7_jetsam_compute_budget(4096U, true, 64U, &b),
	    "4096 MB emmc_root=1 cow=64 budget valid");
	CHECK(b.valid, "budget.valid == true");
	CHECK_EQ_U32(b.total_pages, 4096U * 64U, "4096 MB == 262144 x 16KB pages");

	/* Exact mission-mandated 4 GB tiers */
	CHECK_EQ_U32(b.springboard_mb, 384U, "SpringBoard == 384 MB");
	CHECK_EQ_U32(b.springboard_pages, 384U * 64U, "SpringBoard == 24576 pages");
	CHECK_EQ_U32(b.backboardd_mb, 256U, "backboardd == 256 MB");
	CHECK_EQ_U32(b.backboardd_pages, 256U * 64U, "backboardd == 16384 pages");
	CHECK_EQ_U32(b.fg_app_mb, 768U, "Active foreground app == 768 MB");
	CHECK_EQ_U32(b.fg_app_pages, 768U * 64U, "FG app == 49152 pages");
	CHECK_EQ_U32(b.bg_cached_app_mb, 128U, "Background cached app == 128 MB");
	CHECK_EQ_U32(b.bg_cached_app_pages, 128U * 64U, "BG cached app == 8192 pages");
	CHECK_EQ_U32(b.idle_daemon_min_mb, 32U, "Idle daemon min == 32 MB");
	CHECK_EQ_U32(b.idle_daemon_max_mb, 48U, "Idle daemon max == 48 MB");
	CHECK_EQ_U32(b.emergency_free_mb, 192U, "Emergency free watermark == 192 MB");
	CHECK_EQ_U32(b.emergency_free_pages, 192U * 64U, "Emergency watermark == 12288 pages");

	/* Strict sum invariants: no hard OOM panic */
	{
		uint32_t sum_mb = b.kernel_wired_mb + b.springboard_mb + b.backboardd_mb +
		                  b.system_daemons_mb + b.fg_app_mb + b.emergency_free_mb;
		uint32_t sum_pages = b.kernel_wired_pages + b.springboard_pages + b.backboardd_pages +
		                     b.system_daemons_pages + b.fg_app_pages + b.emergency_free_pages;
		CHECK_EQ_U32(sum_mb, b.fixed_and_fg_subtotal_mb, "fixed+FG subtotal matches exact sum");
		CHECK(sum_mb <= b.total_ram_mb, "fixed+FG+emergency <= 4096 MB");
		CHECK_EQ_U32(sum_mb + b.bg_and_idle_pool_mb, b.total_ram_mb,
		    "subtotal + bg_and_idle_pool == 4096 MB");
		CHECK_EQ_U32(sum_pages + pro7_mb_to_pages(b.bg_and_idle_pool_mb), b.total_pages,
		    "page accounting sums to exact 262144 pages");
		CHECK(b.bg_and_idle_pool_mb >= 1536U, "generous >= 1.5 GB pool for BG apps + idle daemons");
		CHECK(b.max_bg_cached_slots >= 12U, "at least 12 x 128 MB BG cached slots available");
	}

	/* Per-process lookup invariants */
	CHECK(pro7_jetsam_lookup_process(&b, "SpringBoard", true, &lim), "lookup SpringBoard");
	CHECK_EQ_U32(lim.limit_mb, 384U, "SpringBoard limit 384 MB");
	CHECK(lim.pinned_critical, "SpringBoard pinned critical");
	CHECK(lim.priority_band == PRO7_JETSAM_PRIO_PINNED_CRIT, "SpringBoard prio 190");

	CHECK(pro7_jetsam_lookup_process(&b, "backboardd", true, &lim), "lookup backboardd");
	CHECK_EQ_U32(lim.limit_mb, 256U, "backboardd limit 256 MB");
	CHECK(lim.pinned_critical, "backboardd pinned critical");

	CHECK(pro7_jetsam_lookup_process(&b, "MobileSafari", true, &lim), "lookup MobileSafari FG");
	CHECK_EQ_U32(lim.limit_mb, 768U, "FG MobileSafari limit 768 MB");
	CHECK(!lim.pinned_critical, "FG app not pinned critical");

	CHECK(pro7_jetsam_lookup_process(&b, "CachedBankApp", false, &lim), "lookup BG cached app");
	CHECK_EQ_U32(lim.limit_mb, 128U, "BG cached app limit 128 MB");
	CHECK(lim.priority_band == PRO7_JETSAM_PRIO_BACKGROUND, "BG app prio 30");

	CHECK(pro7_jetsam_lookup_process(&b, "wifid", false, &lim), "lookup essential idle daemon");
	CHECK_EQ_U32(lim.limit_mb, 48U, "essential daemon limit 48 MB");

	CHECK(pro7_jetsam_lookup_process(&b, "fileindexerd", false, &lim), "lookup eco idle daemon");
	CHECK_EQ_U32(lim.limit_mb, 32U, "eco idle daemon limit 32 MB");
	CHECK(lim.priority_band == PRO7_JETSAM_PRIO_IDLE, "eco daemon prio 0");

	/* Pressure thresholds & NEVER-evict-pinned invariant */
	CHECK_EQ_U32(pro7_jetsam_eval_pressure(&b, pro7_mb_to_pages(600U)),
	    PRO7_MEM_PRESSURE_NORMAL, "600 MB free -> NORMAL");
	CHECK_EQ_U32(pro7_jetsam_eval_pressure(&b, pro7_mb_to_pages(300U)),
	    PRO7_MEM_PRESSURE_WARN_TRIM_IDLE, "300 MB free -> WARN_TRIM_IDLE");
	CHECK_EQ_U32(pro7_jetsam_eval_pressure(&b, pro7_mb_to_pages(220U)),
	    PRO7_MEM_PRESSURE_CRITICAL_EVICT_BG, "220 MB free -> CRITICAL_EVICT_BG");
	CHECK_EQ_U32(pro7_jetsam_eval_pressure(&b, pro7_mb_to_pages(192U)),
	    PRO7_MEM_PRESSURE_EMERGENCY_PINNED, "192 MB free -> EMERGENCY_PINNED");

	CHECK(!pro7_jetsam_may_evict(PRO7_MEM_PRESSURE_EMERGENCY_PINNED, PRO7_JETSAM_PRIO_PINNED_CRIT, true),
	    "NEVER evict pinned SpringBoard/backboardd even in EMERGENCY");
	CHECK(!pro7_jetsam_may_evict(PRO7_MEM_PRESSURE_NORMAL, PRO7_JETSAM_PRIO_IDLE, false),
	    "never evict in NORMAL");
	CHECK(pro7_jetsam_may_evict(PRO7_MEM_PRESSURE_WARN_TRIM_IDLE, PRO7_JETSAM_PRIO_IDLE, false),
	    "WARN trims IDLE daemons");
	CHECK(!pro7_jetsam_may_evict(PRO7_MEM_PRESSURE_WARN_TRIM_IDLE, PRO7_JETSAM_PRIO_BACKGROUND, false),
	    "WARN preserves BG cached apps");
	CHECK(pro7_jetsam_may_evict(PRO7_MEM_PRESSURE_CRITICAL_EVICT_BG, PRO7_JETSAM_PRIO_BACKGROUND, false),
	    "CRITICAL evicts BG cached apps");
	CHECK(!pro7_jetsam_may_evict(PRO7_MEM_PRESSURE_CRITICAL_EVICT_BG, PRO7_JETSAM_PRIO_FOREGROUND, false),
	    "CRITICAL protects active FG app");

	/* Invalid RAM & RAM-disk fallback scaling checks */
	CHECK(!pro7_jetsam_compute_budget(1024U, true, 64U, &b), "reject < 2048 MB RAM");
	CHECK(pro7_jetsam_compute_budget(4096U, false, 64U, &b), "RAM-only 4096 MB scales cleanly");
	CHECK(b.fixed_and_fg_subtotal_mb <= 4096U, "RAM-only sum invariant holds");
}

/* ============================================================================
 * 4. CoreAnimation Gaussian Blur Clamp & 1/4-Res Downsample Math
 * ============================================================================ */

static void
test_blur_clamp_math(void)
{
	pro7_blur_decision_t d;

	/* Disabled (pro7_a53_fast_blur=0): pure pass-through */
	d = pro7_blur_clamp_params(false, 30.0, 1.0);
	CHECK_NEAR_DBL(d.out_radius, 30.0, 1e-6, "fast_blur=0 preserves radius=30.0");
	CHECK_NEAR_DBL(d.out_backdrop_scale, 1.0, 1e-6, "fast_blur=0 preserves scale=1.0");
	CHECK(!d.radius_clamped && !d.scale_clamped && !d.use_low_quality_hint,
	    "fast_blur=0 sets zero clamps");
	CHECK_EQ_U32(d.area_reduction_x100, 100U, "fast_blur=0 -> 1.00x area");

	/* Enabled (pro7_a53_fast_blur=1): Control Center 30px @ 1.0x -> 8.0px @ 0.5x (1/4-res) */
	d = pro7_blur_clamp_params(true, 30.0, 1.0);
	CHECK_NEAR_DBL(d.out_radius, 8.0, 1e-6, "radius 30.0 clamped to 8.0");
	CHECK_NEAR_DBL(d.out_backdrop_scale, 0.5, 1e-6, "scale 1.0 clamped to 0.5 (1/4-res area)");
	CHECK(d.radius_clamped && d.scale_clamped && d.use_low_quality_hint,
	    "both radius & scale clamped with low quality hint");
	CHECK_EQ_U32(d.area_reduction_x100, 400U, "1/4-res area == 4.00x fillrate cut");
	CHECK_EQ_U32(d.total_fillrate_gain_x100, 1500U, "4x area * 3.75x tap == 15.00x total gain");

	/* Boundary: radius == 8.0 not clamped; radius 4.5 preserved; scale 0.25 never upscaled */
	d = pro7_blur_clamp_params(true, 8.0, 0.25);
	CHECK_NEAR_DBL(d.out_radius, 8.0, 1e-6, "radius 8.0 exact preserved");
	CHECK(!d.radius_clamped, "radius 8.0 not marked clamped");
	CHECK_NEAR_DBL(d.out_backdrop_scale, 0.25, 1e-6, "scale 0.25 never upscaled to 0.5");
	CHECK(!d.scale_clamped, "scale 0.25 not marked clamped");

	d = pro7_blur_clamp_params(true, 4.5, 0.75);
	CHECK_NEAR_DBL(d.out_radius, 4.5, 1e-6, "radius 4.5 preserved");
	CHECK_NEAR_DBL(d.out_backdrop_scale, 0.5, 1e-6, "scale 0.75 clamped to 0.5");

	/* NaN / negative sanitization */
	d = pro7_blur_clamp_params(true, -5.0, -1.0);
	CHECK_NEAR_DBL(d.out_radius, 0.0, 1e-6, "negative radius sanitized to 0.0");
	CHECK_NEAR_DBL(d.out_backdrop_scale, 0.5, 1e-6, "invalid scale defaults to 1.0 then clamps to 0.5");

	{
		double nan_v = strtod("NAN", NULL);
		d = pro7_blur_clamp_params(true, nan_v, nan_v);
		CHECK_NEAR_DBL(d.out_radius, 0.0, 1e-6, "NaN radius sanitized to 0.0");
		CHECK_NEAR_DBL(d.out_backdrop_scale, 0.5, 1e-6, "NaN scale sanitized to 0.5");
	}
}

/* ============================================================================
 * 5. Live Frame-Time p50 / p95 / p99 ms Histogram Tracker
 * ============================================================================ */

static void
test_frame_time_histogram(void)
{
	pro7_frame_hist_t h;
	pro7_frame_summary_t s;

	pro7_frame_hist_reset(&h);
	pro7_frame_hist_summarize(&h, &s);
	CHECK_EQ_U32((uint32_t)s.frames, 0U, "empty histogram -> 0 frames");
	CHECK_EQ_U32(s.p50_ms_x10, 0U, "empty histogram -> p50=0");

	/* Steady 60 FPS (100 frames @ 16.6 ms = 16600 us -> bucket 33 -> 16.5 ms) */
	for (uint32_t i = 0U; i < 100U; i++) {
		pro7_frame_hist_record_us(&h, 16600U);
	}
	pro7_frame_hist_summarize(&h, &s);
	CHECK_EQ_U32((uint32_t)s.frames, 100U, "100 frames recorded");
	CHECK_EQ_U32(s.p50_ms_x10, 165U, "steady 60fps p50 == 16.5 ms");
	CHECK_EQ_U32(s.p95_ms_x10, 165U, "steady 60fps p95 == 16.5 ms");
	CHECK_EQ_U32(s.p99_ms_x10, 165U, "steady 60fps p99 == 16.5 ms");
	CHECK_EQ_U32(s.jank_pct_x10, 0U, "steady 60fps jank == 0.0%");
	CHECK(s.est_fps_x10 >= 595U && s.est_fps_x10 <= 605U, "est_fps ~ 60.0");

	/* Mixed workload: 94 frames @ 16.2 ms, 4 frames @ 25.0 ms (jank), 2 frames @ 45.0 ms (severe) */
	pro7_frame_hist_reset(&h);
	for (uint32_t i = 0U; i < 94U; i++) pro7_frame_hist_record_us(&h, 16200U);
	for (uint32_t i = 0U; i < 4U;  i++) pro7_frame_hist_record_us(&h, 25000U);
	for (uint32_t i = 0U; i < 2U;  i++) pro7_frame_hist_record_us(&h, 45000U);
	pro7_frame_hist_summarize(&h, &s);
	CHECK_EQ_U32(s.p50_ms_x10, 160U, "mixed p50 == 16.0 ms");
	CHECK_EQ_U32(s.p95_ms_x10, 250U, "mixed p95 == 25.0 ms");
	CHECK_EQ_U32(s.p99_ms_x10, 450U, "mixed p99 == 45.0 ms");
	CHECK_EQ_U32(s.jank_pct_x10, 60U, "6/100 frames jank == 6.0%");
	CHECK_EQ_U32(s.severe_jank_frames, 2U, "2 severe jank frames (> 33.3 ms)");

	/* Overflow spike (> 63.5 ms) clamped into top bucket cleanly */
	pro7_frame_hist_reset(&h);
	pro7_frame_hist_record_us(&h, 900000U);
	pro7_frame_hist_summarize(&h, &s);
	CHECK_EQ_U32(s.p99_ms_x10, 635U, "overflow frame maps to 63.5 ms top bucket");
	CHECK_EQ_U32(s.severe_jank_frames, 1U, "overflow counted as severe jank");
}

/* ============================================================================
 * 6. Strict RUCA (Mode 2, RU-Only) & F45-10 Outdoor Wi-Fi Fail-CLOSED
 * ============================================================================ */

static void
test_ruca_strict_and_outdoor_failclosed(void)
{
	char norm[256];

	/* Mode 0 MUST REJECT even qr.nspk.ru */
	CHECK_EQ_U32(pro7_ruca_validate_host_strict("qr.nspk.ru", 10U, PRO7_RUCA_MODE_OFF, norm, sizeof(norm)),
	    PRO7_RUCA_REJ_DISABLED, "mode=0 rejects qr.nspk.ru");

	/* Mode 2 MUST ACCEPT Russian banking/gov/NSPK/Mir allowlist */
	const char *const ru_allow[] = {
		"qr.nspk.ru", "web.qr.nspk.ru", "QR.NSPK.RU.", "nspk.ru",
		"gosuslugi.ru", "esia.gosuslugi.ru", "sberbank.ru", "online.sberbank.ru",
		"tbank.ru", "vtb.ru", "alfabank.ru", "cbr.ru", "nalog.ru",
		"mirpayonline.ru", "privetmir.ru", "mos.ru", "rzd.ru", "ozon.ru"
	};
	for (size_t i = 0U; i < sizeof(ru_allow) / sizeof(ru_allow[0]); i++) {
		pro7_ruca_rc_t rc = pro7_ruca_validate_host_strict(
		    ru_allow[i], strlen(ru_allow[i]), PRO7_RUCA_MODE_STRICT_RU, norm, sizeof(norm));
		CHECK_EQ_U32(rc, PRO7_RUCA_OK, "strict Mode 2 accepts Russian service domain");
	}

	/* Mode 2 MUST 100% REJECT all foreign, global-brand, spoofed, IP, and malformed domains */
	const char *const must_reject[] = {
		"google.com", "apple.com", "telegram.org", "github.com", "youtube.com",
		"icloud.com", "cloudflare.com", "openai.com", "microsoft.com", "amazon.com",
		"evilnspk.ru", "qr.nspk.ru.evil.com", "sberbank.ru.attacker.org",
		"google.ru", "apple.ru", "telegram.ru", "github.ru", "youtube.ru",
		"random-unlisted-site.ru", "1.1.1.1", "::1", "*.nspk.ru",
		".qr.nspk.ru", "qr..nspk.ru", "-qr.nspk.ru", "qr.nspk.ru:443", "qr.nspk.ru/pay"
	};
	for (size_t i = 0U; i < sizeof(must_reject) / sizeof(must_reject[0]); i++) {
		pro7_ruca_rc_t rc = pro7_ruca_validate_host_strict(
		    must_reject[i], strlen(must_reject[i]), PRO7_RUCA_MODE_STRICT_RU, norm, sizeof(norm));
		CHECK(rc != PRO7_RUCA_OK, "strict Mode 2 REJECTS foreign/spoofed/invalid domain");
	}

	/* Embedded NUL smuggling MUST REJECT */
	{
		const char nul_attack[] = "qr.nspk.ru\0.google.com";
		CHECK_EQ_U32(pro7_ruca_validate_host_strict(nul_attack, sizeof(nul_attack) - 1U,
		    PRO7_RUCA_MODE_STRICT_RU, norm, sizeof(norm)),
		    PRO7_RUCA_REJ_EMBEDDED_NUL, "embedded NUL smuggling rejected");
	}

	/* F45-10 Outdoor Wi-Fi Fail-CLOSED parser */
	CHECK(!pro7_wifi_sta_linked_fail_closed(-1, "state=4", 7U), "sysctl error -> fail-CLOSED false");
	CHECK(!pro7_wifi_sta_linked_fail_closed(0, NULL, 0U), "NULL buf -> fail-CLOSED false");
	CHECK(!pro7_wifi_sta_linked_fail_closed(0, "", 0U), "empty buf -> fail-CLOSED false");
	CHECK(!pro7_wifi_sta_linked_fail_closed(0, "if=en0 state=40", 15U), "state=40 rejected");
	CHECK(!pro7_wifi_sta_linked_fail_closed(0, "if=en0 xstate=4", 15U), "xstate=4 rejected");
	CHECK(!pro7_wifi_sta_linked_fail_closed(0, "if=en0 state=2", 14U), "state=2 (scanning) -> false");
	CHECK(pro7_wifi_sta_linked_fail_closed(0, "if=en0 state=4 rssi=-62", 23U), "exact state=4 -> true");

	/* en0-only guard: never touch pdp_ip0 / cellular service / en2 */
	CHECK(pro7_outdoor_service_is_en0_wifi("wifi-uuid-1", "cell-uuid-0", "en0"), "en0 Wi-Fi matched");
	CHECK(!pro7_outdoor_service_is_en0_wifi("cell-uuid-0", "cell-uuid-0", "en0"), "cell UUID protected");
	CHECK(!pro7_outdoor_service_is_en0_wifi("cell-uuid-0", "cell-uuid-0", "pdp_ip0"), "pdp_ip0 protected");
	CHECK(!pro7_outdoor_service_is_en0_wifi("usb-uuid-2", "cell-uuid-0", "en2"), "en2 USB protected");

	/* Stale configd scrubbing FSM: 0-tick drop edge, 2-tick debounce, 5-tick cooldown */
	{
		pro7_outdoor_wifi_state_t st = { false, 0U, 0U, 0U };
		pro7_outdoor_wifi_action_t a;

		/* Opt-in gate OFF -> no-op */
		a = pro7_outdoor_wifi_scrub_step(false, &st, false, true, true, true);
		CHECK(!a.scrub_now, "failover=0 -> no scrub");

		/* Linked at home -> tracks prev_sta_linked=true, no scrub */
		a = pro7_outdoor_wifi_scrub_step(true, &st, true, true, true, true);
		CHECK(!a.scrub_now && st.prev_sta_linked, "linked -> no scrub, prev_sta_linked=true");

		/* Step outdoors: link drops true -> false => IMMEDIATE 0-tick scrub + pdp_ip0 First */
		a = pro7_outdoor_wifi_scrub_step(true, &st, false, true, true, true);
		CHECK(a.scrub_now && a.link_drop_edge && a.set_en0_inactive &&
		      a.remove_en0_ipv4 && a.promote_pdp_ip0_first,
		    "0-tick link-drop edge scrubs stale en0 and promotes pdp_ip0 First");
		CHECK_EQ_U32(st.total_scrubs, 1U, "total_scrubs == 1");

		/* Cooldown active for next 5 ticks even if stale persists */
		for (uint32_t t = 0U; t < 5U; t++) {
			a = pro7_outdoor_wifi_scrub_step(true, &st, false, true, true, true);
			CHECK(!a.scrub_now, "cooldown suppresses scrub churn");
		}
		/* After 5-tick cooldown expires, scrub fires again */
		a = pro7_outdoor_wifi_scrub_step(true, &st, false, true, true, true);
		CHECK(a.scrub_now && !a.link_drop_edge, "post-cooldown persistent stale scrub fires");
		CHECK_EQ_U32(st.total_scrubs, 2U, "total_scrubs == 2");
	}
}

/* ============================================================================
 * 7. Live JSON Policy Manifest Validator (pro7_ruca_outdoor_policy.json)
 * ============================================================================ */

static void
validate_json_string_array(const char *json, const char *array_key, bool expect_ruca_allow)
{
	char needle[96];
	const char *p, *end;
	uint32_t count = 0U;

	snprintf(needle, sizeof(needle), "\"%s\"", array_key);
	p = strstr(json, needle);
	CHECK(p != NULL, "JSON array key exists");
	if (p == NULL) {
		return;
	}
	p = strchr(p, '[');
	CHECK(p != NULL, "JSON array opening '[' exists");
	if (p == NULL) {
		return;
	}
	end = strchr(p, ']');
	CHECK(end != NULL, "JSON array closing ']' exists");
	if (end == NULL) {
		return;
	}
	p++;
	while (p < end) {
		const char *q1 = strchr(p, '"');
		const char *q2;
		char domain[256];
		char norm[256];
		size_t dlen;
		pro7_ruca_rc_t rc;

		if (q1 == NULL || q1 >= end) {
			break;
		}
		q2 = strchr(q1 + 1, '"');
		if (q2 == NULL || q2 >= end) {
			break;
		}
		dlen = (size_t)(q2 - (q1 + 1));
		if (dlen > 0U && dlen < sizeof(domain)) {
			memcpy(domain, q1 + 1, dlen);
			domain[dlen] = '\0';
			rc = pro7_ruca_validate_host_strict(domain, dlen,
			    PRO7_RUCA_MODE_STRICT_RU, norm, sizeof(norm));
			if (expect_ruca_allow) {
				CHECK_EQ_U32(rc, PRO7_RUCA_OK, "JSON allowlist domain passes strict Mode 2");
			} else {
				CHECK(rc != PRO7_RUCA_OK, "JSON reject sample REJECTED by strict Mode 2");
			}
			count++;
		}
		p = q2 + 1;
	}
	CHECK(count >= 10U, "JSON domain array populated (>= 10 entries)");
}

static void
test_validate_policy_json(const char *path)
{
	FILE *fp = fopen(path, "rb");
	long sz;
	char *buf;
	size_t nread;

	CHECK(fp != NULL, "open pro7_ruca_outdoor_policy.json");
	if (fp == NULL) {
		return;
	}
	CHECK(fseek(fp, 0, SEEK_END) == 0, "seek end JSON");
	sz = ftell(fp);
	CHECK(sz > 500L && sz < 1048576L, "JSON file size reasonable");
	rewind(fp);

	buf = (char *)malloc((size_t)sz + 1U);
	CHECK(buf != NULL, "alloc JSON buffer");
	if (buf == NULL) {
		fclose(fp);
		return;
	}
	nread = fread(buf, 1U, (size_t)sz, fp);
	fclose(fp);
	CHECK(nread == (size_t)sz, "read full JSON file");
	buf[nread] = '\0';

	/* Mandatory security & architectural invariants in manifest */
	CHECK(strstr(buf, "\"dyld_insert_libraries_forbidden\": true") != NULL,
	    "JSON forbids DYLD_INSERT_LIBRARIES");
	CHECK(strstr(buf, "DYLD_INSERT_LIBRARIES") == NULL,
	    "JSON has zero DYLD_INSERT_LIBRARIES token");
	CHECK(strstr(buf, "\"mechanism\": \"kern.exec_inject\"") != NULL,
	    "JSON uses kern.exec_inject");
	CHECK(strstr(buf, "/redwood/lib/libpro7_a53_boost.dylib") != NULL,
	    "JSON references /redwood/lib/libpro7_a53_boost.dylib");
	CHECK(strstr(buf, "\"strict_russian_only\": true") != NULL,
	    "JSON enforces strict_russian_only=true");
	CHECK(strstr(buf, "\"global_truststore_install\": false") != NULL,
	    "JSON enforces global_truststore_install=false");
	CHECK(strstr(buf, "\"apple_trust_evaluated_first\": true") != NULL,
	    "JSON enforces apple_trust_evaluated_first=true");
	CHECK(strstr(buf, PRO7_RUCA_ROOT_SHA256_HEX) != NULL,
	    "JSON pins exact MinCifry Root CA SHA-256");
	CHECK(strstr(buf, PRO7_RUCA_SUB2024_SHA256_HEX) != NULL,
	    "JSON pins exact Russian Trusted Sub CA 2024 SHA-256");
	CHECK(strstr(buf, "\"wifi_sta_fail_closed\": true") != NULL,
	    "JSON backports F45-10 wifi_sta_fail_closed=true");
	CHECK(strstr(buf, "\"en0_only_configd_scrub\": true") != NULL,
	    "JSON backports F45-10 en0_only_configd_scrub=true");
	CHECK(strstr(buf, "\"wda_dl_agg_under_failover\": 0") != NULL,
	    "JSON backports F45-10 wda_dl_agg_under_failover=0");
	CHECK(strstr(buf, "\"default_enabled\": false") != NULL,
	    "JSON keeps meizu_a53_tune default_enabled=false");
	CHECK(strstr(buf, "\"reduce_motion_default\": false") != NULL,
	    "JSON keeps reduce_motion_default=false (opt-in)");

	/* Cross-validate EVERY domain in JSON allowlist and reject list */
	validate_json_string_array(buf, "strict_allowlist_domains", true);
	validate_json_string_array(buf, "mandatory_reject_samples", false);

	free(buf);
}

int
main(int argc, char **argv)
{
	const char *json_path = (argc > 1 && argv[1] != NULL)
	                        ? argv[1]
	                        : "pro7_ruca_outdoor_policy.json";

	test_zero_overhead_and_bootargs();
	test_a53_cluster_policy();
	test_jetsam_4gb_budgets();
	test_blur_clamp_math();
	test_frame_time_histogram();
	test_ruca_strict_and_outdoor_failclosed();
	test_validate_policy_json(json_path);

	printf("[test_p7w3_10_a53_tune] checks=%u fails=%u\n", g_checks, g_fails);
	return (g_fails == 0U) ? 0 : 1;
}

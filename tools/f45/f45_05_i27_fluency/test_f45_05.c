/*
 * test_f45_05.c -- Host C11 ASan + UBSan unit & fuzz test suite for Round F45-05
 * (iOS 27 UI Smoothness, Compositor FPS, Touch-to-Photon Latency, Idle CPU & Screen Recording).
 *
 * Build & run under BOTH GCC and Clang:
 *   /home/vlad/rebench-tools/env/bin/gcc -std=c11 -O2 -Wall -Wextra -Werror -Wshadow -Wconversion \
 *       -fsanitize=address,undefined test_f45_05.c -o test_f45_05_gcc && ./test_f45_05_gcc
 *   python3 -m ziglang cc -std=c11 -O2 -Wall -Wextra -Werror -Wshadow -Wconversion \
 *       -fsanitize=address,undefined test_f45_05.c -o test_f45_05_clang && ./test_f45_05_clang
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_i27_fluency_f45_logic.h"

static uint64_t g_pass = 0;
static uint64_t g_fail = 0;

#define CHECK(cond) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

static void
test_bootarg_parser_and_umbrella(void)
{
	struct vayu_i27_fluency_cfg cfg;

	/* 1. Default OFF on NULL / empty / baseline i27 cmdline */
	vayu_f45_fluency_resolve(NULL, &cfg);
	CHECK(!cfg.vayu27 && !cfg.fluency27 && !cfg.touch_poke && cfg.touch_latch_ms == 0u);
	CHECK(!cfg.ui_floor && !cfg.sdp_icl_lift && !cfg.fb_irq_wait && !cfg.mdp_sleep_flush);
	CHECK(cfg.vsync_lead_us == 0u && cfg.xpcproxy_cap_ms == 0u && !cfg.metal_fg_prio && !cfg.replay_hw_prefer);

	vayu_f45_fluency_resolve("vayu27=1 metal=4 cpufreq=1", &cfg);
	CHECK(cfg.vayu27 && !cfg.fluency27 && !cfg.touch_poke && cfg.touch_latch_ms == 0u);
	CHECK(!cfg.ui_floor && !cfg.sdp_icl_lift && !cfg.fb_irq_wait && !cfg.mdp_sleep_flush);
	CHECK(cfg.vsync_lead_us == 0u && cfg.xpcproxy_cap_ms == 0u && !cfg.metal_fg_prio && !cfg.replay_hw_prefer);

	/* 2. Domain guard: vayu_fluency27=1 without vayu27=1 MUST stay OFF */
	vayu_f45_fluency_resolve("vayu_fluency27=1", &cfg);
	CHECK(!cfg.vayu27 && !cfg.fluency27 && !cfg.touch_poke && cfg.vsync_lead_us == 0u);

	/* 3. Master umbrella: vayu27=1 vayu_fluency27=1 enables all 10 fluency knobs */
	vayu_f45_fluency_resolve("vayu27=1 vayu_fluency27=1", &cfg);
	CHECK(cfg.vayu27 && cfg.fluency27);
	CHECK(cfg.touch_poke);
	CHECK(cfg.touch_latch_ms == VAYU_F45_LATCH_DEFAULT_MS);
	CHECK(cfg.ui_floor && cfg.ui_floor_ms == VAYU_F45_UI_FLOOR_DEFAULT_MS);
	CHECK(cfg.sdp_icl_lift);
	CHECK(cfg.fb_irq_wait);
	CHECK(cfg.mdp_sleep_flush);
	CHECK(cfg.vsync_lead_us == VAYU_F45_VSYNC_LEAD_DEFAULT_US);
	CHECK(cfg.xpcproxy_cap_ms == VAYU_F45_XPCPROXY_CAP_DEFAULT_MS);
	CHECK(cfg.metal_fg_prio);
	CHECK(cfg.replay_hw_prefer);

	/* 4. Explicit =0 overrides EVERY individual knob even when vayu_fluency27=1 is present (any order) */
	vayu_f45_fluency_resolve(
	    "cpufreq_touch_poke=0 cpufreq_touch_boost_latch_ms=0 cpufreq_ui_floor=0 "
	    "vayu_sdp_icl_lift=0 vayu_fb_irq_wait=0 vayu_mdp_sleep_flush=0 "
	    "vayu_vsync_lead_us=0 vayu_calm27_xpcproxy_cap_ms=0 vayu_metal_fg_prio=0 "
	    "vayu_replay_hw_prefer=0 vayu27=1 vayu_fluency27=1",
	    &cfg);
	CHECK(cfg.fluency27);
	CHECK(!cfg.touch_poke && cfg.touch_latch_ms == 0u && !cfg.ui_floor);
	CHECK(!cfg.sdp_icl_lift && !cfg.fb_irq_wait && !cfg.mdp_sleep_flush);
	CHECK(cfg.vsync_lead_us == 0u && cfg.xpcproxy_cap_ms == 0u);
	CHECK(!cfg.metal_fg_prio && !cfg.replay_hw_prefer);

	/* 5. Standalone knobs + bounds clamping + substring isolation + last-wins */
	vayu_f45_fluency_resolve(
	    "foo_vayu_fluency27=1 cpufreq_touch_boost_latch_ms=99999 cpufreq_ui_floor_ms=10 "
	    "vayu_vsync_lead_us=5000 vayu_calm27_xpcproxy_cap_ms=99999 "
	    "vayu_fb_irq_wait=0 vayu_fb_irq_wait=1 cpufreq_touch_poke=99999999999999999",
	    &cfg);
	CHECK(!cfg.fluency27);
	CHECK(cfg.touch_latch_ms == VAYU_F45_LATCH_MAX_MS);
	CHECK(cfg.ui_floor_ms == VAYU_F45_UI_FLOOR_MIN_MS);
	CHECK(cfg.vsync_lead_us == VAYU_F45_VSYNC_LEAD_MAX_US);
	CHECK(cfg.xpcproxy_cap_ms == VAYU_F45_XPCPROXY_CAP_MAX_MS);
	CHECK(cfg.fb_irq_wait);
	CHECK(!cfg.touch_poke); /* u32 overflow rejected */
}

static void
test_cpufreq_touch_poke_latch_uifloor_sdp(void)
{
	/* SM8150 descending ladders (step 0 = top, last = slowest) */
	const uint32_t silver[6] = { 1785600u, 1516800u, 1209600u, 902400u, 614400u, 300000u };
	const uint32_t prime[5]  = { 2956800u, 2419200u, 1804800u, 1555200u, 825600u };
	uint64_t ui_until = 0ULL;

	/* Touch-poke safety invariants */
	CHECK(vayu_f45_touch_poke_allowed(true, true, false, false, 0u, false, false,
	    1000000000ULL, 0ULL, VAYU_F45_TOUCH_POKE_MIN_GAP_NS));
	/* Blocked by thermal throttle level 1 or 2 */
	CHECK(!vayu_f45_touch_poke_allowed(true, true, false, false, 1u, false, false,
	    1000000000ULL, 0ULL, VAYU_F45_TOUCH_POKE_MIN_GAP_NS));
	CHECK(!vayu_f45_touch_poke_allowed(true, true, false, false, 2u, false, false,
	    1000000000ULL, 0ULL, VAYU_F45_TOUCH_POKE_MIN_GAP_NS));
	/* Blocked by SDP hold, screen hold, Low Power Mode, stopped, disabled */
	CHECK(!vayu_f45_touch_poke_allowed(true, true, false, false, 0u, true, false, 1000ULL, 0ULL, 20u));
	CHECK(!vayu_f45_touch_poke_allowed(true, true, false, false, 0u, false, true, 1000ULL, 0ULL, 20u));
	CHECK(!vayu_f45_touch_poke_allowed(true, true, false, true, 0u, false, false, 1000ULL, 0ULL, 20u));
	CHECK(!vayu_f45_touch_poke_allowed(true, true, true, false, 0u, false, false, 1000ULL, 0ULL, 20u));
	CHECK(!vayu_f45_touch_poke_allowed(false, true, false, false, 0u, false, false, 1000ULL, 0ULL, 20u));
	CHECK(!vayu_f45_touch_poke_allowed(true, false, false, false, 0u, false, false, 1000ULL, 0ULL, 20u));
	/* Rate-limit gap: < 20 ms rejected, >= 20 ms allowed */
	CHECK(!vayu_f45_touch_poke_allowed(true, true, false, false, 0u, false, false,
	    1019999999ULL, 1000000000ULL, VAYU_F45_TOUCH_POKE_MIN_GAP_NS));
	CHECK(vayu_f45_touch_poke_allowed(true, true, false, false, 0u, false, false,
	    1020000000ULL, 1000000000ULL, VAYU_F45_TOUCH_POKE_MIN_GAP_NS));

	/* Touch boost target step */
	CHECK(vayu_f45_touch_boost_step(silver, 6u, 100u) == 0u);
	CHECK(vayu_f45_touch_boost_step(silver, 6u, 85u) == 1u); /* 1785600 * 0.85 = 1517760 >= 1516800 */
	CHECK(vayu_f45_touch_boost_step(prime, 5u, 70u) == 2u);  /* 2956800 * 0.70 = 2069760 >= 1804800 */
	CHECK(vayu_f45_touch_boost_step(prime, 5u, 20u) == 4u);  /* slowest fallback */
	CHECK(vayu_f45_touch_boost_step(NULL, 0u, 100u) == 0u);

	/* Inertial scroll latch */
	CHECK(!vayu_f45_latch_active(0u, 1000000000ULL, 1050000000ULL));
	CHECK(!vayu_f45_latch_active(350u, 0ULL, 1050000000ULL));
	CHECK(vayu_f45_latch_active(350u, 1000000000ULL, 1000000000ULL));
	CHECK(vayu_f45_latch_active(350u, 1000000000ULL, 1349999999ULL));
	CHECK(!vayu_f45_latch_active(350u, 1000000000ULL, 1350000000ULL));
	CHECK(!vayu_f45_latch_active(350u, 2000000000ULL, 1000000000ULL));

	/* Active-display UI floor */
	CHECK(!vayu_f45_ui_floor_active(false, false, true, 1000ULL, 200u, &ui_until));
	CHECK(vayu_f45_ui_floor_active(true, false, true, 1000000000ULL, 200u, &ui_until));
	CHECK(ui_until == 1200000000ULL);
	CHECK(vayu_f45_ui_floor_active(true, false, false, 1199999999ULL, 200u, &ui_until));
	CHECK(!vayu_f45_ui_floor_active(true, false, false, 1200000000ULL, 200u, &ui_until));
	CHECK(!vayu_f45_ui_floor_active(true, true, true, 1050000000ULL, 200u, &ui_until)); /* display_off -> false */
	ui_until = 0ULL;
	CHECK(vayu_f45_ui_floor_active(true, false, true, UINT64_MAX - 10ULL, 200u, &ui_until));
	CHECK(ui_until == UINT64_MAX);

	/* SDP ICL lift + emergency brownout guard */
	/* Legacy off: 4% on PC USB SDP holds */
	CHECK(vayu_f45_sdp_icl_decide(false, true, false, true, true, 4u, 50u, true, 900u, true, 3700u));
	/* ICL lift ON: 4% on 900 mA ICL with healthy 3700 mV LIFTS hold! */
	CHECK(!vayu_f45_sdp_icl_decide(true, true, true, true, true, 4u, 50u, true, 900u, true, 3700u));
	/* Brownout guard: 3499 mV ALWAYS forces hold even at 90% SOC & 1500 mA ICL! */
	CHECK(vayu_f45_sdp_icl_decide(false, true, true, true, true, 90u, 10u, true, 1500u, true, 3499u));
	/* Hysteresis band 3500..3599 mV preserves previous state */
	CHECK(vayu_f45_sdp_icl_decide(true, true, true, true, true, 4u, 50u, true, 900u, true, 3550u));
	CHECK(!vayu_f45_sdp_icl_decide(false, true, true, true, true, 4u, 50u, true, 900u, true, 3550u));
	/* True 500 mA SDP (< 900 mA) at low SOC still holds */
	CHECK(vayu_f45_sdp_icl_decide(false, true, true, true, true, 4u, 50u, true, 500u, true, 3750u));
	/* Unplugged clears hold (unless VBAT < 3500 mV brownout) */
	CHECK(!vayu_f45_sdp_icl_decide(true, true, true, false, true, 4u, 50u, true, 500u, true, 3750u));
}

static void
test_compositor_vsync_mdp_and_display_frames(void)
{
	/* NT36672C 120 Hz panel @ 19.2 MHz mach_absolute_time: 1 frame = 160,000 ticks, vtotal = 2465 */
	const uint64_t frame_abs = 160000ULL;
	const uint32_t vtotal = 2465u;
	const uint64_t now = 1000000000ULL;
	const uint64_t lead_800us = 15360ULL; /* 800 us * 19.2 MHz */

	/* Degenerate guards */
	CHECK(vayu_f45_vsync_next_with_lead(now, 0ULL, 100u, vtotal, lead_800us) == 0ULL);
	CHECK(vayu_f45_vsync_next_with_lead(now, frame_abs, 100u, 0u, lead_800us) == 0ULL);

	/* Exhaustive check across ALL 2465 scanlines (+ out-of-range lines) */
	for (uint32_t line = 0u; line <= vtotal + 16u; line++) {
		uint32_t cl = line >= vtotal ? vtotal - 1u : line;
		uint64_t stock = (now - (frame_abs * (uint64_t)cl) / (uint64_t)vtotal) + frame_abs;
		uint64_t n0 = vayu_f45_vsync_next_with_lead(now, frame_abs, line, vtotal, 0ULL);
		uint64_t n800 = vayu_f45_vsync_next_with_lead(now, frame_abs, line, vtotal, lead_800us);

		CHECK(n0 == stock);
		CHECK(n800 > now);
		CHECK(n800 <= now + frame_abs);
		if (stock > now + lead_800us) {
			CHECK(n800 == stock - lead_800us);
		} else {
			CHECK(n800 == stock + frame_abs - lead_800us);
		}
	}

	/* Excessive lead (> frame_abs / 4) clamped to frame_abs / 4 = 40,000 ticks */
	{
		uint64_t n_huge = vayu_f45_vsync_next_with_lead(now, frame_abs, 0u, vtotal, 120000ULL);
		CHECK(n_huge == now + frame_abs - (frame_abs / 4ULL));
	}

	/* Adaptive MDP CTL0_FLUSH poll step */
	{
		struct vayu_f45_mdp_poll_step s0 = vayu_f45_mdp_flush_poll_step(0u, true, true);
		struct vayu_f45_mdp_poll_step s150 = vayu_f45_mdp_flush_poll_step(150u, true, true);
		struct vayu_f45_mdp_poll_step s200 = vayu_f45_mdp_flush_poll_step(200u, true, true);
		struct vayu_f45_mdp_poll_step s_nosleep = vayu_f45_mdp_flush_poll_step(500u, true, false);
		struct vayu_f45_mdp_poll_step s_off = vayu_f45_mdp_flush_poll_step(500u, false, true);

		CHECK(!s0.use_sleep && s0.step_us == 50u);
		CHECK(!s150.use_sleep && s150.step_us == 50u);
		CHECK(s200.use_sleep && s200.step_us == 250u);
		CHECK(!s_nosleep.use_sleep && s_nosleep.step_us == 50u);
		CHECK(!s_off.use_sleep && s_off.step_us == 50u);
	}

	/* hakios_display_frames recency window */
	CHECK(vayu_f45_display_frames_active(0ULL, 1000000000ULL, VAYU_F45_DISPLAY_ACTIVE_NS) == 0u);
	CHECK(vayu_f45_display_frames_active(1000000000ULL, 1050000000ULL, VAYU_F45_DISPLAY_ACTIVE_NS) == 1u);
	CHECK(vayu_f45_display_frames_active(1000000000ULL, 1100000000ULL, VAYU_F45_DISPLAY_ACTIVE_NS) == 1u);
	CHECK(vayu_f45_display_frames_active(1000000000ULL, 1100000001ULL, VAYU_F45_DISPLAY_ACTIVE_NS) == 0u);
	CHECK(vayu_f45_display_frames_active(2000000000ULL, 1000000000ULL, VAYU_F45_DISPLAY_ACTIVE_NS) == 0u);
}

static void
test_calm27_xpcproxy_cap(void)
{
	/* xpcproxy capped at 500 ms when cap enabled */
	CHECK(vayu_f45_calm27_adjust_hold_ms("xpcproxy", 12000u, 500u) == 500u);
	CHECK(vayu_f45_calm27_adjust_hold_ms("xpcproxy", 3000u, 500u) == 500u);
	CHECK(vayu_f45_calm27_adjust_hold_ms("xpcproxy", 300u, 500u) == 300u);
	CHECK(vayu_f45_calm27_adjust_hold_ms("xpcproxy", 12000u, 0u) == 12000u); /* default off */
	/* Named non-protected loopers NEVER capped */
	CHECK(vayu_f45_calm27_adjust_hold_ms("fitcored", 15000u, 500u) == 15000u);
	CHECK(vayu_f45_calm27_adjust_hold_ms("homed", 10000u, 500u) == 10000u);
	CHECK(vayu_f45_calm27_adjust_hold_ms("terminusd", 5000u, 500u) == 5000u);
	CHECK(vayu_f45_calm27_adjust_hold_ms("xpcproxy_helper", 12000u, 500u) == 12000u);
	CHECK(vayu_f45_calm27_adjust_hold_ms(NULL, 12000u, 500u) == 12000u);
}

static void
test_replay_hw_venus_plan(void)
{
	struct vayu_f45_replay_plan plan;

	/* Default SW safety profile when venus_vt < 2 or hw_prefer=false or /dev/vayu-venus absent */
	vayu_f45_replay_select_plan(1u, true, true, false, 0u, false, 0u, false, 0u, &plan);
	CHECK(!plan.try_hw_first);
	CHECK(plan.sw_fallback_fps == 24u && plan.sw_fallback_inflight == 2u && plan.sw_fallback_threads == 2u);

	vayu_f45_replay_select_plan(2u, false, true, false, 0u, false, 0u, false, 0u, &plan);
	CHECK(!plan.try_hw_first);

	vayu_f45_replay_select_plan(2u, true, false, false, 0u, false, 0u, false, 0u, &plan);
	CHECK(!plan.try_hw_first);

	/* Active HW Venus profile: 30 fps / 3 inflight, with 24/2/2 SW fallback preserved! */
	vayu_f45_replay_select_plan(2u, true, true, false, 0u, false, 0u, false, 0u, &plan);
	CHECK(plan.try_hw_first);
	CHECK(plan.hw_max_fps == 30u && plan.hw_max_inflight == 3u);
	CHECK(plan.sw_fallback_fps == 24u && plan.sw_fallback_inflight == 2u && plan.sw_fallback_threads == 2u);

	/* Explicit user overrides honored & clamped */
	vayu_f45_replay_select_plan(2u, true, true, true, 60u, true, 4u, true, 3u, &plan);
	CHECK(plan.try_hw_first && plan.hw_max_fps == 60u && plan.hw_max_inflight == 4u);
	CHECK(plan.sw_fallback_fps == 60u && plan.sw_fallback_inflight == 4u && plan.sw_fallback_threads == 3u);

	vayu_f45_replay_select_plan(2u, true, true, true, 240u, true, 99u, true, 99u, &plan);
	CHECK(plan.hw_max_fps == 60u && plan.hw_max_inflight == 8u && plan.sw_fallback_threads == 7u);
}

static void
test_metal_nospec_and_cmdline_audit(void)
{
	struct vayu_f45_cmdline_audit audit;

	/* Fixes strstr("metal_nospec=0", "metal_nospec") false positive! */
	CHECK(!vayu_f45_metal_nospec_enabled("metal=4 metal_nospec=0"));
	CHECK(!vayu_f45_metal_nospec_enabled("metal=4 foo_metal_nospec=1"));
	CHECK(!vayu_f45_metal_nospec_enabled("metal=4 metal_nospec=1 metal_nospec=0"));
	CHECK(vayu_f45_metal_nospec_enabled("metal=4 metal_nospec"));
	CHECK(vayu_f45_metal_nospec_enabled("metal=4 metal_nospec=1"));
	CHECK(vayu_f45_metal_nospec_enabled("metal=4 metal_nospec=0 metal_nospec=1"));

	/* Clean recommended F45 daily cmdline -> 0 warnings, within 3950 B budget */
	{
		const char *good =
		    "vayu27=1 vayu_i27_f43=1 vayu_fluency27=1 vayu_calm27=2 nbdroot_launchd_merge=1 "
		    "metal=4 vayu_metal27_client=1 vayu_metal_turbo=1 vayu_metal_wb_fast=1 metal_spec_halve=1 "
		    "vayu_surface_ev27=1 vayu_spi=1 vayu_gpu_irq=1 vayu_speed=5 vayu_gpu_idle=1 vayu_gpu_idle_ms=400 "
		    "fb_zero=1 vayu_mdp=2 fb_120=1 vayu_vsync=2 vayu_fb_contig_default=1 vayu_fb_flip_safe=1 "
		    "cpufreq=1 cpufreq_vayu=1 cpufreq_gov=1 cpufreq_gov_prop=1 cpufreq_busy_floor=1500 "
		    "cpufreq_touch_boost=1 cpufreq_touch_boost_fix=1 cpufreq_touch_boost_ms=300";
		vayu_f45_audit_i27_cmdline(good, &audit);
		CHECK(!audit.over_budget);
		CHECK(audit.warning_count == 0u);
	}

	/* Detect all anti-patterns simultaneously */
	{
		const char *bad =
		    "vayu27=1 vayu_metal27_fix=1 metal_trace=1 vayu_surface_ev27=1 "
		    "cpufreq_touch_boost=1 vayu_metal_turbo=1 vayu_calm27=1 cpufreq_gov_prop=1";
		vayu_f45_audit_i27_cmdline(bad, &audit);
		CHECK(audit.has_metal27_fix_trace);
		CHECK(audit.has_metal_io_trace);
		CHECK(audit.ev27_missing_gpu_irq);
		CHECK(audit.touch_boost_missing_fix);
		CHECK(audit.turbo_without_wb_fast);
		CHECK(audit.calm27_enoexec_spin);
		CHECK(audit.missing_busy_floor);
		CHECK(audit.warning_count == 7u);
	}

	/* Over-budget detection (> 3950 - 355 = 3595 B) */
	{
		char big[3700];
		memset(big, 'a', sizeof(big) - 1);
		big[sizeof(big) - 1] = '\0';
		vayu_f45_audit_i27_cmdline(big, &audit);
		CHECK(audit.over_budget);
		CHECK(audit.total_bytes == sizeof(big) - 1 + VAYU_F45_BOOTLOADER_PREFIX_B);
	}
}

static void
test_deterministic_fuzz(void)
{
	uint64_t rng = 0x9e3779b97f4a7c15ULL;
	for (uint32_t i = 0u; i < 2000u; i++) {
		rng ^= rng << 13;
		rng ^= rng >> 7;
		rng ^= rng << 17;

		uint64_t now = 1000000000ULL + (rng & 0xfffffffULL);
		uint64_t frame_abs = 80000ULL + ((rng >> 28) % 240000ULL);
		uint32_t vtotal = 1000u + (uint32_t)((rng >> 40) % 3000u);
		uint32_t line = (uint32_t)((rng >> 12) % (vtotal + 64u));
		uint64_t lead = (rng >> 50) % (frame_abs);

		uint64_t next = vayu_f45_vsync_next_with_lead(now, frame_abs, line, vtotal, lead);
		CHECK(next > now);
		CHECK(next <= now + frame_abs);

		/* Brownout safety fuzz invariant: vbat_ok && vbat < 3500 ALWAYS holds when sdp_on && icl_lift_on */
		uint32_t vbat = 3000u + (uint32_t)(rng % 1200u);
		uint32_t icl = 500u + (uint32_t)(((rng >> 8) % 5u) * 500u);
		bool hold = vayu_f45_sdp_icl_decide((rng & 1u) != 0u, true, true, true, true,
		    (uint32_t)((rng >> 16) % 100u), 50u, true, icl, true, vbat);
		if (vbat < VAYU_F45_SDP_VBAT_EMERG_MV) {
			CHECK(hold);
		}
		if (vbat >= VAYU_F45_SDP_VBAT_LIFT_MV && icl >= VAYU_F45_SDP_ICL_LIFT_MA) {
			CHECK(!hold);
		}
	}
}

int
main(void)
{
	test_bootarg_parser_and_umbrella();
	test_cpufreq_touch_poke_latch_uifloor_sdp();
	test_compositor_vsync_mdp_and_display_frames();
	test_calm27_xpcproxy_cap();
	test_replay_hw_venus_plan();
	test_metal_nospec_and_cmdline_audit();
	test_deterministic_fuzz();

	printf("[F45-05 TEST] %llu PASS, %llu FAIL\n",
	    (unsigned long long)g_pass, (unsigned long long)g_fail);
	return g_fail == 0 ? 0 : 1;
}

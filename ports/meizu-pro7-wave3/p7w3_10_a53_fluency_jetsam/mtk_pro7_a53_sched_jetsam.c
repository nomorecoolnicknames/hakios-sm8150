/*
 * mtk_pro7_a53_sched_jetsam.c
 *
 * XNU-8796 bsd/dev/ kernel module for Meizu PRO 7 (MT6757CD / Helio P25):
 *   - Asymmetric Cortex-A53 Cluster Policy:
 *       * Cluster LL (cpu 0..3 @ 1.638 GHz): background/eco daemons (PRO7_TIER_CLUSTER_LL_ECO)
 *       * Cluster L  (cpu 4..7 @ 2.340 GHz): SpringBoard, backboardd, mediaserverd,
 *         meizu_rear_iosd, Camera, MobileSafari & active foreground apps
 *         (PRO7_TIER_CLUSTER_L_HIGH -> triggers meizu_pro7_cpufreq_boost() on burst)
 *   - 4 GB LPDDR4X Jetsam Band & 16 KB Page Budget Calculator:
 *       * SpringBoard 384 MB (pinned critical)
 *       * backboardd  256 MB (pinned critical)
 *       * Active foreground app 768 MB
 *       * Background cached apps 128 MB
 *       * Idle daemons 32-48 MB
 *       * Emergency free-page watermark 192 MB
 *
 * Strictly opt-in behind boot-arg `meizu_a53_tune=0|1` (default 0 -> ZERO overhead on vayu/QEMU!).
 * Uses SYSCTL_DECL(_kern_meizu) and exposes `sysctl kern.meizu.a53_tune`.
 * Uses `delay()` (never `clock_delay_usec`).
 * ARMv8.0-A clean (-mcpu=cortex-a53 -mno-outline-atomics: 0 PAN, 0 LSE).
 */

#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_pro7_a53_sched_jetsam_logic.h"

/* Weak hook to mtk_pro7_cpufreq_thermal.c (avoids hard link dependency on vayu/QEMU) */
extern void meizu_pro7_cpufreq_boost(uint32_t duration_ms) __attribute__((weak));

/* ============================================================================
 * Sysctl Tree: kern.meizu.a53_tune (attaches to existing _kern_meizu node)
 * ============================================================================ */

SYSCTL_DECL(_kern_meizu);

static int sysctl_a53_tune;
static int sysctl_a53_cluster_l_hits;
static int sysctl_a53_cluster_ll_hits;
static int sysctl_a53_burst_count;
static int sysctl_jetsam_sb_mb;
static int sysctl_jetsam_bb_mb;
static int sysctl_jetsam_fg_mb;
static int sysctl_jetsam_bg_mb;
static int sysctl_jetsam_emerg_mb;

static int
sysctl_meizu_a53_tune_handler SYSCTL_HANDLER_ARGS
{
	int val = sysctl_a53_tune;
	int err = sysctl_handle_int(oidp, &val, 0, req);
	if (err == 0 && req->newptr != USER_ADDR_NULL) {
		sysctl_a53_tune = (val != 0) ? 1 : 0;
	}
	return err;
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, a53_tune,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_meizu_a53_tune_handler, "I",
    "Meizu PRO 7 MT6757CD A53 Cluster-L & 4GB Jetsam tuner (0=off, 1=on)");

SYSCTL_INT(_kern_meizu, OID_AUTO, a53_cluster_l_hits, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_a53_cluster_l_hits, 0,
    "Count of Cluster-L (cpu 4..7 @ 2.340 GHz) classifications");

SYSCTL_INT(_kern_meizu, OID_AUTO, a53_cluster_ll_hits, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_a53_cluster_ll_hits, 0,
    "Count of Cluster-LL (cpu 0..3 @ 1.638 GHz) eco classifications");

SYSCTL_INT(_kern_meizu, OID_AUTO, a53_burst_count, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_a53_burst_count, 0,
    "Count of Cluster-L cpufreq burst triggers");

SYSCTL_INT(_kern_meizu, OID_AUTO, jetsam_sb_mb, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_jetsam_sb_mb, 0,
    "PRO 7 4GB Jetsam pinned critical budget for SpringBoard (MiB)");

SYSCTL_INT(_kern_meizu, OID_AUTO, jetsam_bb_mb, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_jetsam_bb_mb, 0,
    "PRO 7 4GB Jetsam pinned critical budget for backboardd (MiB)");

SYSCTL_INT(_kern_meizu, OID_AUTO, jetsam_fg_mb, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_jetsam_fg_mb, 0,
    "PRO 7 4GB Jetsam budget for active foreground app (MiB)");

SYSCTL_INT(_kern_meizu, OID_AUTO, jetsam_bg_mb, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_jetsam_bg_mb, 0,
    "PRO 7 4GB Jetsam budget per background cached app (MiB)");

SYSCTL_INT(_kern_meizu, OID_AUTO, jetsam_emerg_mb, CTLFLAG_RD | CTLFLAG_LOCKED,
    &sysctl_jetsam_emerg_mb, 0,
    "PRO 7 4GB Jetsam emergency free-page watermark (MiB)");

/* ============================================================================
 * Module State
 * ============================================================================ */

typedef struct {
	bool                 initialized;
	bool                 display_off;
	uint32_t             thermal_stage;
	uint32_t             ui_boost_ms;
	pro7_jetsam_budget_t budget;
	pro7_burst_limiter_t burst;
} pro7_a53_tune_ctx_t;

static pro7_a53_tune_ctx_t g_pro7_a53;

static uint64_t
pro7_a53_now_ms(void)
{
	uint64_t ns = 0ULL;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000000ULL;
}

/* ============================================================================
 * Public Kernel Hooks (Zero Overhead Fast-Path When meizu_a53_tune == 0)
 * ============================================================================ */

void
meizu_pro7_a53_sched_jetsam_set_thermal_stage(uint32_t stage)
{
	g_pro7_a53.thermal_stage = stage;
}

void
meizu_pro7_a53_sched_jetsam_set_display_off(bool off)
{
	g_pro7_a53.display_off = off;
}

/*
 * Classify a process for MT6757CD asymmetric A53 cluster placement and trigger
 * Cluster-L (2.340 GHz) cpufreq burst on critical UI/media bursts.
 * Fast-path: single branch return (PRO7_TIER_BYPASS) when meizu_a53_tune == 0.
 */
uint32_t
meizu_pro7_a53_classify_and_boost(const char *proc_name, bool is_foreground,
    bool trigger_burst, uint32_t *out_cpu_mask)
{
	pro7_sched_decision_t dec;

	if (sysctl_a53_tune == 0) {
		if (out_cpu_mask != NULL) {
			*out_cpu_mask = PRO7_ALL_CPU_MASK;
		}
		return (uint32_t)PRO7_TIER_BYPASS;
	}

	dec = pro7_classify_process(true, proc_name, is_foreground, g_pro7_a53.ui_boost_ms);
	if (out_cpu_mask != NULL) {
		*out_cpu_mask = dec.preferred_cpu_mask;
	}

	if (dec.tier == PRO7_TIER_CLUSTER_L_HIGH) {
		sysctl_a53_cluster_l_hits++;
		if (trigger_burst && meizu_pro7_cpufreq_boost != NULL) {
			uint32_t dur = pro7_burst_limiter_eval(true, &g_pro7_a53.burst,
			    &dec, pro7_a53_now_ms(), g_pro7_a53.thermal_stage,
			    g_pro7_a53.display_off);
			if (dur > 0U) {
				sysctl_a53_burst_count++;
				meizu_pro7_cpufreq_boost(dur);
			}
		}
	} else if (dec.tier == PRO7_TIER_CLUSTER_LL_ECO) {
		sysctl_a53_cluster_ll_hits++;
	}

	return (uint32_t)dec.tier;
}

/*
 * Query 4 GB LPDDR4X Jetsam limit (in MiB) and band for `proc_name`.
 * Returns -1 when meizu_a53_tune == 0 so callers preserve default XNU limits.
 */
int
meizu_pro7_a53_jetsam_limit_mb(const char *proc_name, bool is_foreground,
    int *out_priority_band, bool *out_pinned)
{
	pro7_jetsam_proc_limit_t lim;

	if (sysctl_a53_tune == 0 || !g_pro7_a53.budget.valid) {
		return -1;
	}
	if (!pro7_jetsam_lookup_process(&g_pro7_a53.budget, proc_name, is_foreground, &lim)) {
		return -1;
	}
	if (out_priority_band != NULL) {
		*out_priority_band = lim.priority_band;
	}
	if (out_pinned != NULL) {
		*out_pinned = lim.pinned_critical;
	}
	return (int)lim.limit_mb;
}

uint32_t
meizu_pro7_a53_jetsam_check_pressure(uint32_t free_pages)
{
	if (sysctl_a53_tune == 0 || !g_pro7_a53.budget.valid) {
		return (uint32_t)PRO7_MEM_PRESSURE_NORMAL;
	}
	return (uint32_t)pro7_jetsam_eval_pressure(&g_pro7_a53.budget, free_pages);
}

void
meizu_pro7_a53_sched_jetsam_quiesce(void)
{
	if (sysctl_a53_tune == 0) {
		return;
	}
	sysctl_a53_tune = 0;
	/* Short settling delay via XNU delay() (never clock_delay_usec) */
	delay(100);
}

void
meizu_pro7_a53_sched_jetsam_init(void)
{
	uint32_t tune_arg = 0U;
	uint32_t ram_mb = PRO7_RAM_4GB_MB;
	uint32_t emmc_root_arg = 1U;
	uint32_t cow_mb = 64U;
	uint32_t boost_ms = PRO7_CLUSTER_L_BURST_UI_MS;

	bzero(&g_pro7_a53, sizeof(g_pro7_a53));
	pro7_burst_limiter_init(&g_pro7_a53.burst);

	/* Strictly opt-in: default 0 => zero overhead on vayu/QEMU */
	(void)PE_parse_boot_argn("meizu_a53_tune", &tune_arg, sizeof(tune_arg));
	if (tune_arg == 0U) {
		sysctl_a53_tune = 0;
		return;
	}

	(void)PE_parse_boot_argn("jetsam_mem_mb", &ram_mb, sizeof(ram_mb));
	(void)PE_parse_boot_argn("emmc_root", &emmc_root_arg, sizeof(emmc_root_arg));
	(void)PE_parse_boot_argn("meizu_emmc_cow_mb", &cow_mb, sizeof(cow_mb));
	(void)PE_parse_boot_argn("meizu_a53_boost_ms", &boost_ms, sizeof(boost_ms));

	if (boost_ms < 50U || boost_ms > 1000U) {
		boost_ms = PRO7_CLUSTER_L_BURST_UI_MS;
	}
	g_pro7_a53.ui_boost_ms = boost_ms;

	if (!pro7_jetsam_compute_budget(ram_mb, (emmc_root_arg != 0U), cow_mb,
	    &g_pro7_a53.budget)) {
		printf("meizu_a53_tune: invalid RAM budget (%u MiB); staying disabled\n",
		    ram_mb);
		sysctl_a53_tune = 0;
		return;
	}

	sysctl_jetsam_sb_mb    = (int)g_pro7_a53.budget.springboard_mb;
	sysctl_jetsam_bb_mb    = (int)g_pro7_a53.budget.backboardd_mb;
	sysctl_jetsam_fg_mb    = (int)g_pro7_a53.budget.fg_app_mb;
	sysctl_jetsam_bg_mb    = (int)g_pro7_a53.budget.bg_cached_app_mb;
	sysctl_jetsam_emerg_mb = (int)g_pro7_a53.budget.emergency_free_mb;
	sysctl_a53_tune        = 1;
	g_pro7_a53.initialized = true;

	printf("meizu_a53_tune: active (LL=0x%x@%uMHz L=0x%x@%uMHz boost=%ums "
	       "jetsam=%uMB: SB=%u BB=%u FG=%u BG=%u idle=%u-%u emerg=%u pool=%uMB)\n",
	       PRO7_CLUSTER_LL_CPU_MASK, PRO7_CLUSTER_LL_MAX_MHZ,
	       PRO7_CLUSTER_L_CPU_MASK, PRO7_CLUSTER_L_MAX_MHZ,
	       g_pro7_a53.ui_boost_ms,
	       g_pro7_a53.budget.total_ram_mb,
	       g_pro7_a53.budget.springboard_mb,
	       g_pro7_a53.budget.backboardd_mb,
	       g_pro7_a53.budget.fg_app_mb,
	       g_pro7_a53.budget.bg_cached_app_mb,
	       g_pro7_a53.budget.idle_daemon_min_mb,
	       g_pro7_a53.budget.idle_daemon_max_mb,
	       g_pro7_a53.budget.emergency_free_mb,
	       g_pro7_a53.budget.bg_and_idle_pool_mb);
}

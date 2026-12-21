/*
 * mtk_pro7_display_vsync_pm.c
 *
 * XNU-8796 bsd/dev/ Kernel Module for Meizu PRO 7 (MT6757CD / Helio P25):
 *   1. 60 Hz TE/RDMA0 VSYNC phase-locked pacer (16.667 ms period, 1200 us
 *      deadline lead, GPIO44 TE guard, bounded fallback watchdog with zero
 *      busy-wait when screen is off) wired to MiniIOMobileFramebuffer.
 *   2. Double-buffer ping-pong swapper & tear-free present queue supporting
 *      native 1080x1920 (4352 B stride) and fast fbscale=2 fbfit=3 (540x960
 *      1:1, 2176 B stride) with mandatory OVL_CON_AEN=0 and DSI0_START pulse.
 *   3. Touch-to-2.34GHz instant CPUFreq boost wiring (weak symbol
 *      meizu_pro7_cpufreq_boost(350)) with swipe coalescing.
 *   4. Samsung d53g AMOLED DCS sleep/wake PM (0x28->20ms->0x10->120ms,
 *      0x11->120ms->0x29) + perceptual brightness LUT + HBM cap + optional
 *      Flip-to-Rear-AMOLED handoff (meizu_flip_wake=1).
 *
 * Boot-args (ALL default 0 — strict zero-write safety!):
 *   meizu_fb_vsync=0|1      Enable 60 Hz RDMA0/TE VSYNC pacing & hooks
 *   meizu_fb_pm=0|1         Enable Samsung d53g DCS sleep/wake & brightness
 *   meizu_touch_boost=0|1   Enable touch-to-2.34GHz CPUFreq boost wiring
 *   meizu_flip_wake=0|1     Enable Front-OFF <-> Rear-AMOLED flip handoff
 *   meizu_fb_hbm=0|1        Allow Samsung d53g HBM (DCS 0x53 0xE0) when cool
 *   meizu_fb_te=0|1         External TE gating in DSI0 CMDQ RAMWR (default 1)
 *
 * Sysctl:
 *   kern.meizu.fb_stats     Live read-only display pacing, swap & PM telemetry
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_pro7_display_vsync_pm_logic.h"

/* XNU kernel helpers */
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void        delay(int usec);

/* Weak cross-module hooks (zero hard link dependencies) */
extern void meizu_pro7_cpufreq_boost(uint32_t duration_ms) __attribute__((weak));
extern void meizu_pro7_cpufreq_set_display_off(bool off) __attribute__((weak));
extern int  mtk_meizu_fb_present(uint32_t next_phys_addr) __attribute__((weak));
extern int  mtk_pro7_rear_set_power(uint32_t power_state) __attribute__((weak));

/* MiniIOMobileFramebuffer.cpp weak function-pointer hooks */
extern uint64_t (*hakios_vsync_next)(uint64_t now) __attribute__((weak));
extern uint64_t (*hakios_vsync_frame)(void) __attribute__((weak));
extern uint32_t (*hakios_vsync_line)(void) __attribute__((weak));
extern bool     (*hakios_display_power)(bool on) __attribute__((weak));
extern bool     (*hakios_display_brightness)(uint32_t permille) __attribute__((weak));

/* ============================================================================
 * Module State
 * ============================================================================ */

typedef int (*meizu_rear_handoff_cb_t)(bool on, void *ctx);

typedef struct {
	uint32_t                 boot_fb_vsync;
	uint32_t                 boot_fb_pm;
	uint32_t                 boot_touch_boost;
	uint32_t                 boot_flip_wake;
	uint32_t                 boot_fb_hbm;
	uint32_t                 boot_fb_te;
	uint32_t                 boot_fbscale;
	uint32_t                 boot_fbfit;

	bool                     initialized;
	bool                     quiescing;
	bool                     mmio_ready;

	vm_offset_t              va_ovl0;
	vm_offset_t              va_rdma0;
	vm_offset_t              va_dsi0;
	vm_offset_t              va_mutex;
	vm_offset_t              va_gpio;

	lck_grp_t               *lck_grp;
	lck_mtx_t               *lock;

	mtk_pro7_disp_ops_t      ops;
	mtk_pro7_vsync_pacer_t   pacer;
	mtk_pro7_swapper_t       swapper;
	mtk_pro7_amoled_pm_t     pm;
	mtk_pro7_touch_boost_t   touch_boost;
	mtk_pro7_flip_fsm_t      flip_fsm;

	meizu_rear_handoff_cb_t  rear_cb;
	void                    *rear_cb_ctx;
	uint32_t                 cached_thermal_stage;
} meizu_pro7_fb_pm_ctx_t;

static meizu_pro7_fb_pm_ctx_t g_disp;

/* ============================================================================
 * Sysctl: kern.meizu.fb_stats
 * ============================================================================ */

SYSCTL_DECL(_kern_meizu);

static int
sysctl_meizu_fb_stats SYSCTL_HANDLER_ARGS
{
	char buf[384];
	int  len;
	mtk_pro7_vsync_pacer_t pacer_snap;
	mtk_pro7_swapper_t     swap_snap;
	mtk_pro7_amoled_pm_t   pm_snap;
	mtk_pro7_touch_boost_t tb_snap;
	mtk_pro7_flip_fsm_t    flip_snap;

	(void)oidp;
	(void)arg1;
	(void)arg2;

	if (g_disp.lock != NULL) {
		lck_mtx_lock(g_disp.lock);
	}
	pacer_snap = g_disp.pacer;
	swap_snap  = g_disp.swapper;
	pm_snap    = g_disp.pm;
	tb_snap    = g_disp.touch_boost;
	flip_snap  = g_disp.flip_fsm;
	if (g_disp.lock != NULL) {
		lck_mtx_unlock(g_disp.lock);
	}

	len = snprintf(buf, sizeof(buf),
	    "vsync=%u pm=%u tboost=%u flip=%u mode=%s %ux%u stride=%u db=%u "
	    "gen=%llu hw=%llu fb=%llu missed=%llu late=%llu period_us=%llu jit_max_us=%llu "
	    "pres=%llu done=%llu drop=%llu race_blk=%llu asleep_blk=%llu "
	    "pm_st=%u dcs=%llu bl=%u hbm=%u tb_fire=%llu tb_coal=%llu flip_st=%u",
	    g_disp.boot_fb_vsync,
	    g_disp.boot_fb_pm,
	    g_disp.boot_touch_boost,
	    g_disp.boot_flip_wake,
	    swap_snap.mode == MTK_PRO7_FB_MODE_FAST_540P ? "540p" : "1080p",
	    swap_snap.src_width,
	    swap_snap.src_height,
	    swap_snap.row_bytes,
	    swap_snap.double_buffered ? 1U : 0U,
	    (unsigned long long)pacer_snap.frame_gen,
	    (unsigned long long)pacer_snap.hw_vsync_count,
	    (unsigned long long)pacer_snap.fallback_vsync_count,
	    (unsigned long long)pacer_snap.missed_vsyncs,
	    (unsigned long long)pacer_snap.late_frames,
	    (unsigned long long)(pacer_snap.period_ns / 1000ULL),
	    (unsigned long long)(pacer_snap.jitter_max_ns / 1000ULL),
	    (unsigned long long)swap_snap.present_count,
	    (unsigned long long)swap_snap.completed_frames,
	    (unsigned long long)swap_snap.dropped_stale_frames,
	    (unsigned long long)swap_snap.double_flush_prevented,
	    (unsigned long long)swap_snap.presents_blocked_asleep,
	    (unsigned int)pm_snap.state,
	    (unsigned long long)pm_snap.dcs_writes,
	    (unsigned int)pm_snap.bl.dcs_level,
	    pm_snap.bl.hbm_active ? 1U : 0U,
	    (unsigned long long)tb_snap.boost_fired,
	    (unsigned long long)tb_snap.boost_coalesced,
	    (unsigned int)flip_snap.state);

	if (len < 0) {
		len = 0;
	}
	if ((size_t)len >= sizeof(buf)) {
		len = (int)(sizeof(buf) - 1U);
	}
	return SYSCTL_OUT(req, buf, (size_t)len + 1U);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, fb_stats,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    0, 0, sysctl_meizu_fb_stats, "A",
    "Meizu PRO 7 60 Hz VSYNC, swapper, AMOLED PM and touch-boost statistics");

/* ============================================================================
 * XNU Time, MMIO & Weak Callback Adapters (ARMv8.0 Cortex-A53 safe)
 * ============================================================================ */

static inline uint64_t
disp_now_ns(void)
{
	uint64_t ns = 0ULL;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

static inline uint64_t
disp_ns_to_abs(uint64_t ns)
{
	uint64_t abs_t = 0ULL;
	nanoseconds_to_absolutetime(ns, &abs_t);
	return abs_t;
}

static volatile uint32_t *
disp_phys_to_va(const meizu_pro7_fb_pm_ctx_t *c, uint64_t phys)
{
	uint64_t    page = phys & ~0xFFFULL;
	uint32_t    off  = (uint32_t)(phys & 0xFFFULL);
	vm_offset_t base = 0;

	if (page == MT6757_PRO7_OVL0_BASE)       base = c->va_ovl0;
	else if (page == MT6757_PRO7_RDMA0_BASE) base = c->va_rdma0;
	else if (page == MT6757_PRO7_DSI0_BASE)  base = c->va_dsi0;
	else if (page == MT6757_PRO7_MUTEX_BASE) base = c->va_mutex;
	else if (page == MT6757_PRO7_GPIO_BASE)  base = c->va_gpio;

	if (base == 0) {
		return NULL;
	}
	return (volatile uint32_t *)(base + off);
}

static uint32_t
disp_xnu_read32(void *ctx, uint64_t phys)
{
	volatile uint32_t *va = disp_phys_to_va((const meizu_pro7_fb_pm_ctx_t *)ctx, phys);
	uint32_t val;

	if (va == NULL) {
		return 0U;
	}
	val = *va;
	__asm__ volatile ("dsb ld" ::: "memory");
	return val;
}

static void
disp_xnu_write32(void *ctx, uint64_t phys, uint32_t val)
{
	volatile uint32_t *va = disp_phys_to_va((const meizu_pro7_fb_pm_ctx_t *)ctx, phys);

	if (va == NULL) {
		return;
	}
	__asm__ volatile ("dsb st" ::: "memory");
	*va = val;
	__asm__ volatile ("dsb sy" ::: "memory");
}

/* Always uses XNU delay() for short waits; long waits (>=5 ms) yield via
 * delay_for_interval() when interrupts are enabled so other cores/threads stay smooth.
 */
static void
disp_xnu_udelay(void *ctx __unused, uint32_t usec)
{
	if (usec == 0U) {
		return;
	}
	if (usec >= 5000U && ml_get_interrupts_enabled()) {
		uint32_t ms  = usec / 1000U;
		uint32_t rem = usec % 1000U;
		if (ms > 0U) {
			delay_for_interval(ms, NSEC_PER_MSEC);
		}
		if (rem > 0U) {
			delay((int)rem);
		}
		return;
	}
	while (usec > 1000U) {
		delay(1000);
		usec -= 1000U;
	}
	if (usec > 0U) {
		delay((int)usec);
	}
}

static void
disp_xnu_dsb(void *ctx __unused)
{
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
disp_xnu_cpufreq_boost(void *ctx __unused, uint32_t duration_ms)
{
	if (meizu_pro7_cpufreq_boost != NULL) {
		meizu_pro7_cpufreq_boost(duration_ms);
	}
}

static void
disp_xnu_cpufreq_display_off(void *ctx __unused, bool off)
{
	if (meizu_pro7_cpufreq_set_display_off != NULL) {
		meizu_pro7_cpufreq_set_display_off(off);
	}
}

static int
disp_xnu_rear_set_power(void *ctx, bool on)
{
	meizu_pro7_fb_pm_ctx_t *c = (meizu_pro7_fb_pm_ctx_t *)ctx;

	if (c->rear_cb != NULL) {
		return c->rear_cb(on, c->rear_cb_ctx);
	}
	if (mtk_pro7_rear_set_power != NULL) {
		return mtk_pro7_rear_set_power(on ? 1U : 0U);
	}
	return 0;
}

/* ============================================================================
 * MiniIOMobileFramebuffer Hook Implementations
 * ============================================================================ */

uint64_t
meizu_pro7_display_vsync_next_abs(uint64_t now_abs)
{
	uint64_t now_ns = 0ULL;
	uint64_t next_ns;

	if (!g_disp.initialized || g_disp.boot_fb_vsync == 0U) {
		return 0ULL;
	}
	absolutetime_to_nanoseconds(now_abs, &now_ns);

	lck_mtx_lock(g_disp.lock);
	next_ns = mtk_pro7_vsync_next_ns(&g_disp.pacer, now_ns);
	lck_mtx_unlock(g_disp.lock);

	if (next_ns == 0ULL) {
		return 0ULL;
	}
	return disp_ns_to_abs(next_ns);
}

uint64_t
meizu_pro7_display_vsync_frame_abs(void)
{
	uint64_t period_ns;

	if (!g_disp.initialized || g_disp.boot_fb_vsync == 0U) {
		return 0ULL;
	}
	lck_mtx_lock(g_disp.lock);
	period_ns = g_disp.pacer.display_asleep ? 0ULL : g_disp.pacer.period_ns;
	lck_mtx_unlock(g_disp.lock);

	if (period_ns == 0ULL) {
		return 0ULL;
	}
	return disp_ns_to_abs(period_ns);
}

uint32_t
meizu_pro7_display_vsync_line_now(void)
{
	uint64_t now_ns;
	uint32_t line;

	if (!g_disp.initialized || g_disp.boot_fb_vsync == 0U) {
		return 0U;
	}
	now_ns = disp_now_ns();
	lck_mtx_lock(g_disp.lock);
	line = mtk_pro7_vsync_estimate_line(&g_disp.pacer, now_ns, g_disp.swapper.panel_height);
	lck_mtx_unlock(g_disp.lock);
	return line;
}

bool
meizu_pro7_display_set_power(bool on)
{
	uint64_t now_ns;
	int      rc;

	if (!g_disp.initialized) {
		return false;
	}
	now_ns = disp_now_ns();

	lck_mtx_lock(g_disp.lock);
	if (on) {
		rc = mtk_pro7_amoled_pm_wake(&g_disp.pm, &g_disp.pacer, &g_disp.ops, now_ns);
	} else {
		rc = mtk_pro7_amoled_pm_sleep(&g_disp.pm, &g_disp.pacer, &g_disp.swapper,
		                              &g_disp.ops, now_ns);
	}
	lck_mtx_unlock(g_disp.lock);

	if (on) {
		/* Wake bounded VSYNC watchdog thread cleanly on display-on */
		wakeup(&g_disp.pacer);
	}
	return rc == 0;
}

bool
meizu_pro7_display_set_brightness_permille(uint32_t permille)
{
	int rc;

	if (!g_disp.initialized) {
		return false;
	}
	lck_mtx_lock(g_disp.lock);
	rc = mtk_pro7_amoled_pm_set_brightness(&g_disp.pm, &g_disp.ops,
	                                       permille, g_disp.cached_thermal_stage);
	lck_mtx_unlock(g_disp.lock);
	return rc == 0;
}

/* ============================================================================
 * RDMA0 FRAME_DONE W0C IRQ, Present Queue, Touch Boost & Flip-Wake APIs
 * ============================================================================ */

int
meizu_pro7_display_rdma0_irq(void)
{
	uint64_t now_ns;
	bool     vsync;

	if (!g_disp.initialized || !g_disp.mmio_ready || g_disp.boot_fb_vsync == 0U) {
		return 0;
	}
	now_ns = disp_now_ns();

	lck_mtx_lock(g_disp.lock);
	vsync = mtk_pro7_vsync_handle_rdma0_irq(&g_disp.ops, &g_disp.pacer,
	                                        now_ns, g_disp.va_gpio != 0);
	if (vsync) {
		mtk_pro7_swapper_on_frame_done(&g_disp.swapper);
		/* Immediately drain any queued tear-free back buffer at VSYNC edge */
		if (g_disp.swapper.pending_valid &&
		    mtk_pro7_amoled_pm_is_awake(&g_disp.pm)) {
			(void)mtk_pro7_swapper_commit_hw(&g_disp.swapper, &g_disp.ops,
			                                 true, true,
			                                 g_disp.boot_fb_te != 0U,
			                                 now_ns);
		}
	}
	lck_mtx_unlock(g_disp.lock);
	return vsync ? 1 : 0;
}

int
meizu_pro7_display_present(uint32_t phys_addr, uint64_t frame_seq)
{
	uint64_t now_ns;
	int      rc;

	if (!g_disp.initialized) {
		return 0;
	}
	now_ns = disp_now_ns();

	lck_mtx_lock(g_disp.lock);
	if (!mtk_pro7_amoled_pm_is_awake(&g_disp.pm)) {
		g_disp.swapper.presents_blocked_asleep++;
		lck_mtx_unlock(g_disp.lock);
		return -1;
	}

	rc = mtk_pro7_swapper_enqueue(&g_disp.swapper, phys_addr, frame_seq, now_ns);
	if (rc == 0) {
		bool hw_ok = (g_disp.boot_fb_vsync != 0U) && g_disp.mmio_ready;
		if (hw_ok) {
			rc = mtk_pro7_swapper_commit_hw(&g_disp.swapper, &g_disp.ops,
			                                true, true,
			                                g_disp.boot_fb_te != 0U,
			                                now_ns);
		} else if (mtk_meizu_fb_present != NULL) {
			uint32_t pa = g_disp.swapper.pending_pa;
			g_disp.swapper.pending_valid = false;
			lck_mtx_unlock(g_disp.lock);
			return mtk_meizu_fb_present(pa);
		}
	}
	lck_mtx_unlock(g_disp.lock);
	return rc >= 0 ? 0 : rc;
}

void
meizu_pro7_display_on_touch(bool is_down, bool is_wake)
{
	uint64_t now_ns;

	if (!g_disp.initialized || g_disp.boot_touch_boost == 0U) {
		return;
	}
	now_ns = disp_now_ns();

	lck_mtx_lock(g_disp.lock);
	(void)mtk_pro7_touch_boost_on_event(&g_disp.touch_boost, &g_disp.ops,
	                                    is_down, is_wake,
	                                    mtk_pro7_amoled_pm_is_awake(&g_disp.pm),
	                                    now_ns);
	lck_mtx_unlock(g_disp.lock);
}

int
meizu_pro7_display_on_flip_sensor(bool face_down, bool in_pocket)
{
	uint64_t now_ns;
	int      rc;

	if (!g_disp.initialized || g_disp.boot_flip_wake == 0U) {
		return 0;
	}
	now_ns = disp_now_ns();

	lck_mtx_lock(g_disp.lock);
	rc = mtk_pro7_flip_fsm_step(&g_disp.flip_fsm, &g_disp.pm, &g_disp.pacer,
	                            &g_disp.swapper, &g_disp.ops,
	                            face_down, in_pocket, now_ns);
	lck_mtx_unlock(g_disp.lock);

	if (rc == 2) {
		wakeup(&g_disp.pacer);
	}
	return rc;
}

void
meizu_pro7_display_register_rear_cb(meizu_rear_handoff_cb_t cb, void *ctx)
{
	if (g_disp.lock != NULL) {
		lck_mtx_lock(g_disp.lock);
	}
	g_disp.rear_cb     = cb;
	g_disp.rear_cb_ctx = ctx;
	if (g_disp.lock != NULL) {
		lck_mtx_unlock(g_disp.lock);
	}
}

void
meizu_pro7_display_set_thermal_stage(uint32_t stage)
{
	g_disp.cached_thermal_stage = stage;
}

/* ============================================================================
 * Bounded Fallback VSYNC Watchdog Thread (Zero Busy-Wait When Screen Off!)
 * ============================================================================ */

static void
meizu_pro7_vsync_watchdog_thread(void *arg __unused, wait_result_t wr __unused)
{
	while (!g_disp.quiescing) {
		bool asleep;
		uint64_t now_ns;

		lck_mtx_lock(g_disp.lock);
		asleep = g_disp.pacer.display_asleep;
		if (asleep) {
			/* Block completely with zero polling until display wakes or quiesces */
			(void)msleep(&g_disp.pacer, g_disp.lock, PZERO, "meizu_vsync_off", NULL);
			lck_mtx_unlock(g_disp.lock);
			continue;
		}
		now_ns = disp_now_ns();
		if (mtk_pro7_vsync_on_fallback_tick(&g_disp.pacer, now_ns)) {
			mtk_pro7_swapper_on_frame_done(&g_disp.swapper);
			if (g_disp.swapper.pending_valid &&
			    mtk_pro7_amoled_pm_is_awake(&g_disp.pm)) {
				(void)mtk_pro7_swapper_commit_hw(&g_disp.swapper, &g_disp.ops,
				                                 true, g_disp.mmio_ready,
				                                 g_disp.boot_fb_te != 0U,
				                                 now_ns);
			}
		}
		lck_mtx_unlock(g_disp.lock);

		/* Sleep ~17 ms (1 frame) — bounded, never spins */
		delay_for_interval(17U, NSEC_PER_MSEC);
	}
}

/* ============================================================================
 * Init & Quiesce
 * ============================================================================ */

int
meizu_pro7_display_vsync_pm_init(uint64_t fb_phys,
                                 uint32_t width,
                                 uint32_t height,
                                 uint32_t row_bytes,
                                 uint64_t vram_size)
{
	bool     fast_540p = false;
	uint64_t now_ns;
	int      rc;
	thread_t th = THREAD_NULL;

	bzero(&g_disp, sizeof(g_disp));
	g_disp.boot_fb_te = 1U;

	/* Safety-first defaults: ALL hardware write/boost gates default to 0 */
	(void)PE_parse_boot_argn("meizu_fb_vsync", &g_disp.boot_fb_vsync, sizeof(g_disp.boot_fb_vsync));
	(void)PE_parse_boot_argn("meizu_fb_pm", &g_disp.boot_fb_pm, sizeof(g_disp.boot_fb_pm));
	(void)PE_parse_boot_argn("meizu_touch_boost", &g_disp.boot_touch_boost, sizeof(g_disp.boot_touch_boost));
	(void)PE_parse_boot_argn("meizu_flip_wake", &g_disp.boot_flip_wake, sizeof(g_disp.boot_flip_wake));
	(void)PE_parse_boot_argn("meizu_fb_hbm", &g_disp.boot_fb_hbm, sizeof(g_disp.boot_fb_hbm));
	(void)PE_parse_boot_argn("meizu_fb_te", &g_disp.boot_fb_te, sizeof(g_disp.boot_fb_te));
	(void)PE_parse_boot_argn("fbscale", &g_disp.boot_fbscale, sizeof(g_disp.boot_fbscale));
	(void)PE_parse_boot_argn("fbfit", &g_disp.boot_fbfit, sizeof(g_disp.boot_fbfit));

	if (g_disp.boot_fbscale == 2U && g_disp.boot_fbfit == 3U &&
	    width == MTK_PRO7_FAST_WIDTH && height == MTK_PRO7_FAST_HEIGHT) {
		fast_540p = true;
	}

	g_disp.lck_grp = lck_grp_alloc_init("meizu_pro7_disp_pm", LCK_GRP_ATTR_NULL);
	g_disp.lock    = lck_mtx_alloc_init(g_disp.lck_grp, LCK_ATTR_NULL);

	g_disp.ops.ctx                     = &g_disp;
	g_disp.ops.read32                  = disp_xnu_read32;
	g_disp.ops.write32                 = disp_xnu_write32;
	g_disp.ops.udelay                  = disp_xnu_udelay;
	g_disp.ops.dsb                     = disp_xnu_dsb;
	g_disp.ops.cpufreq_boost           = disp_xnu_cpufreq_boost;
	g_disp.ops.cpufreq_set_display_off = disp_xnu_cpufreq_display_off;
	g_disp.ops.rear_set_power          = disp_xnu_rear_set_power;

	now_ns = disp_now_ns();
	mtk_pro7_vsync_pacer_init(&g_disp.pacer, now_ns);
	mtk_pro7_amoled_pm_init(&g_disp.pm, g_disp.boot_fb_pm != 0U, g_disp.boot_fb_hbm != 0U);
	mtk_pro7_touch_boost_init(&g_disp.touch_boost, g_disp.boot_touch_boost != 0U);
	mtk_pro7_flip_fsm_init(&g_disp.flip_fsm, g_disp.boot_flip_wake != 0U);

	if (fb_phys != 0ULL && width != 0U && height != 0U && row_bytes != 0U) {
		rc = mtk_pro7_swapper_init(&g_disp.swapper, fb_phys, width, height,
		                           row_bytes, vram_size, fast_540p);
		if (rc != 0) {
			printf("meizu_fb_pm: swapper geometry invalid (rc=%d w=%u h=%u stride=%u)\n",
			       rc, width, height, row_bytes);
			return rc;
		}
	}

	/* Map display MMIO pages only if VSYNC or PM hardware mode was opted in */
	if (g_disp.boot_fb_vsync != 0U || g_disp.boot_fb_pm != 0U) {
		g_disp.va_ovl0  = ml_io_map(MT6757_PRO7_OVL0_BASE, MTK_PRO7_PAGE_SIZE);
		g_disp.va_rdma0 = ml_io_map(MT6757_PRO7_RDMA0_BASE, MTK_PRO7_PAGE_SIZE);
		g_disp.va_dsi0  = ml_io_map(MT6757_PRO7_DSI0_BASE, MTK_PRO7_PAGE_SIZE);
		g_disp.va_mutex = ml_io_map(MT6757_PRO7_MUTEX_BASE, MTK_PRO7_PAGE_SIZE);
		g_disp.va_gpio  = ml_io_map(MT6757_PRO7_GPIO_BASE, MTK_PRO7_PAGE_SIZE);

		if (g_disp.va_ovl0 != 0 && g_disp.va_rdma0 != 0 &&
		    g_disp.va_dsi0 != 0 && g_disp.va_mutex != 0) {
			g_disp.mmio_ready = true;
		} else {
			printf("meizu_fb_pm: MMIO map failed; keeping HW writes disabled\n");
			g_disp.boot_fb_vsync    = 0U;
			g_disp.boot_fb_pm       = 0U;
			g_disp.pm.pm_hw_enabled = false;
		}
	}

	g_disp.initialized = true;

	/* Wire MiniIOMobileFramebuffer weak function pointers when opted in */
	if (g_disp.boot_fb_vsync != 0U && g_disp.mmio_ready) {
		mtk_pro7_rdma0_set_irq_enable(&g_disp.ops, true);
		if (&hakios_vsync_frame != NULL) {
			hakios_vsync_frame = meizu_pro7_display_vsync_frame_abs;
		}
		if (&hakios_vsync_next != NULL) {
			hakios_vsync_next = meizu_pro7_display_vsync_next_abs;
		}
		if (&hakios_vsync_line != NULL) {
			hakios_vsync_line = meizu_pro7_display_vsync_line_now;
		}
		if (kernel_thread_start(meizu_pro7_vsync_watchdog_thread, NULL, &th) == KERN_SUCCESS &&
		    th != THREAD_NULL) {
			thread_deallocate(th);
		}
	}

	if (g_disp.boot_fb_pm != 0U && g_disp.mmio_ready) {
		if (&hakios_display_power != NULL) {
			hakios_display_power = meizu_pro7_display_set_power;
		}
		if (&hakios_display_brightness != NULL) {
			hakios_display_brightness = meizu_pro7_display_set_brightness_permille;
		}
	}

	printf("meizu_fb_pm: init vsync=%u pm=%u tboost=%u flip=%u mode=%s %ux%u stride=%u db=%u\n",
	       g_disp.boot_fb_vsync, g_disp.boot_fb_pm,
	       g_disp.boot_touch_boost, g_disp.boot_flip_wake,
	       fast_540p ? "540p" : "1080p",
	       g_disp.swapper.src_width, g_disp.swapper.src_height,
	       g_disp.swapper.row_bytes,
	       g_disp.swapper.double_buffered ? 1U : 0U);
	return 0;
}

void
meizu_pro7_display_vsync_pm_quiesce(void)
{
	if (!g_disp.initialized) {
		return;
	}
	g_disp.quiescing = true;
	wakeup(&g_disp.pacer);
	if (g_disp.boot_fb_vsync != 0U && g_disp.mmio_ready) {
		mtk_pro7_rdma0_set_irq_enable(&g_disp.ops, false);
	}
}

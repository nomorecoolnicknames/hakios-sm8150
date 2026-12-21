/*
 * mtk_pro7_mback_goodix.c -- XNU-8796 bsd/dev/ Goodix mTouch + mBack Gesture Driver
 *   for Meizu PRO 7 (MT6757CD).
 *
 * Combines:
 *   1. Physical PMIC HOMEKEY dome switch (MT6355 / kpd KEY_HOME, fed via
 *      `mtk_pro7_mback_notify_homekey()` from the MZ07 PMIC/KPD driver; TEE-free).
 *   2. Goodix mTouch capacitive IRQ (GPIO10 / EINT10, rising edge) + optional SPI0
 *      probe (GF5216, SPI0 @ 0x1100A000, GPIO115 active-low reset).
 *
 * Strictly opt-in boot-args (all default 0 -> ZERO hardware writes):
 *   - `meizu_mback_cap=0|1`       : enable Goodix GPIO10/GPIO115/SPI0 capacitive path
 *   - `meizu_mback_phys=0|1`      : enable physical PMIC HOMEKEY gesture processing
 *   - `meizu_mback_tap_home=0|1`  : 0 = light tap -> iOS Back edge-swipe, 1 = Home click
 *   - `meizu_mback_long_lock=0|1` : 0 = long press (>=600ms) -> Siri, 1 = Lock button
 *   - `meizu_mback_reset=0|1`     : allow active-low GPIO115 hardware reset pulse (default 0)
 *
 * Sysctl interface:
 *   - `kern.meizu.mback` (read-only status/counters; writable keywords `tap=back`,
 *     `tap=home`, `long=siri`, `long=lock` for live UX tuning).
 *
 * Target: ARMv8.0 Cortex-A53 (`-DKERNEL -mcpu=cortex-a53`, 0 PAN, 0 LSE).
 *
 * SPDX-License-Identifier: MIT
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.input.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_pro7_spi_mback_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern bool mtk_pro7_spi0_is_enabled(void);
extern int  mtk_pro7_spi0_probe_goodix(gf_pro7_probe_info_t *info);

#define MBACK_POLL_MS                10u /* 100 Hz polling (2-sample debounce = 20 ms) */
#define MBACK_TOUCH_FINGER_SLOT      9u  /* Dedicated synthetic gesture finger slot */

static LCK_GRP_DECLARE(pro7_mback_lck_grp, "meizu-pro7-mback");
static LCK_MTX_DECLARE(pro7_mback_lock, &pro7_mback_lck_grp);

static volatile uint32_t *g_gpio_mmio = NULL;
static meizu_mback_fsm_t  g_mback_fsm;
static gf_pro7_probe_info_t g_gf_probe;
static bool               g_mback_initialized = false;
static bool               g_phys_homekey_level = false;
static bool               g_probe_ok = false;

static uint64_t
pro7_now_ms(void)
{
	uint64_t ns = 0u;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000000ULL;
}

static inline uint32_t
pro7_gpio_rd32(uint32_t offset)
{
	uint32_t v;

	if (g_gpio_mmio == NULL) {
		return 0u;
	}
	v = g_gpio_mmio[offset >> 2];
	__asm__ volatile("dsb ld" ::: "memory");
	return v;
}

static inline void
pro7_gpio_wr32(uint32_t offset, uint32_t val)
{
	if (g_gpio_mmio == NULL) {
		return;
	}
	__asm__ volatile("dsb st" ::: "memory");
	g_gpio_mmio[offset >> 2] = val;
	__asm__ volatile("dsb sy" ::: "memory");
}

/* Read MT6757 GPIO DIN level (0 or 1); read-only, safe whenever GPIO is mapped. */
static int
pro7_gpio_read_pin(uint32_t pin)
{
	uint32_t reg_ofs;
	uint32_t bit;

	if (g_gpio_mmio == NULL || pin >= 256u) {
		return 0;
	}
	reg_ofs = MTK_PRO7_GPIO_DIN_BASE + ((pin / 16u) * MTK_PRO7_GPIO_REG_STRIDE);
	bit = pin % 16u;
	return ((pro7_gpio_rd32(reg_ofs) >> bit) & 1u) != 0u ? 1 : 0;
}

/*
 * Active-low hardware reset on GPIO115 (pro7s-stock-boot-dtb.dts:1412-1434,
 * gf_spi_tee.c:356-368: 5 ms low pulse then high + 10 ms settle).
 * Strictly gated behind BOTH `meizu_mback_cap=1` AND `meizu_mback_reset=1`.
 */
static void
pro7_goodix_hw_reset(void)
{
	uint32_t pin = MTK_PRO7_FP_PIN_RESET;
	uint32_t dir_ofs = MTK_PRO7_GPIO_DIR_BASE + ((pin / 16u) * MTK_PRO7_GPIO_REG_STRIDE);
	uint32_t dout_ofs = MTK_PRO7_GPIO_DOUT_BASE + ((pin / 16u) * MTK_PRO7_GPIO_REG_STRIDE);
	uint32_t mask = (1u << (pin % 16u));

	if (g_gpio_mmio == NULL) {
		return;
	}
	pro7_gpio_wr32(dir_ofs + MTK_PRO7_GPIO_SET_OFS, mask);
	pro7_gpio_wr32(dout_ofs + MTK_PRO7_GPIO_CLR_OFS, mask);
	delay_for_interval(5u, NSEC_PER_MSEC);
	pro7_gpio_wr32(dout_ofs + MTK_PRO7_GPIO_SET_OFS, mask);
	delay_for_interval(10u, NSEC_PER_MSEC);
}

/* Emit native iOS gesture over /dev/hakios-touch (must NOT hold pro7_mback_lock). */
static void
pro7_mback_dispatch_ios_event(meizu_mback_event_t evt)
{
	switch (evt) {
	case MEIZU_MBACK_EVT_BACK_SWIPE: {
		/* Synthetic iOS left-edge swipe-right (UINavigationController interactive pop) */
		static const uint32_t xs[5] = { 256u, 7000u, 18000u, 30000u, 38000u };
		const uint32_t y = 32768u;

		hakios_touch_post(HAKIOS_TOUCH_DOWN, MBACK_TOUCH_FINGER_SLOT, xs[0], y);
		for (size_t i = 1u; i < 5u; i++) {
			delay_for_interval(12u, NSEC_PER_MSEC);
			hakios_touch_post(HAKIOS_TOUCH_MOVE, MBACK_TOUCH_FINGER_SLOT, xs[i], y);
		}
		delay_for_interval(8u, NSEC_PER_MSEC);
		hakios_touch_post(HAKIOS_TOUCH_UP, MBACK_TOUCH_FINGER_SLOT, xs[4], y);
		break;
	}

	case MEIZU_MBACK_EVT_HOME_CLICK:
		hakios_touch_post(HAKIOS_BUTTON_DOWN, HAKIOS_BUTTON_HOME, 0u, 0u);
		delay_for_interval(40u, NSEC_PER_MSEC);
		hakios_touch_post(HAKIOS_BUTTON_UP, HAKIOS_BUTTON_HOME, 0u, 0u);
		break;

	case MEIZU_MBACK_EVT_REACHABILITY: {
		/* Synthetic iOS Reachability bottom-edge pull-down gesture */
		static const uint32_t ys[4] = { 59000u, 61500u, 63500u, 65200u };
		const uint32_t x = 32768u;

		hakios_touch_post(HAKIOS_TOUCH_DOWN, MBACK_TOUCH_FINGER_SLOT, x, ys[0]);
		for (size_t i = 1u; i < 4u; i++) {
			delay_for_interval(12u, NSEC_PER_MSEC);
			hakios_touch_post(HAKIOS_TOUCH_MOVE, MBACK_TOUCH_FINGER_SLOT, x, ys[i]);
		}
		delay_for_interval(8u, NSEC_PER_MSEC);
		hakios_touch_post(HAKIOS_TOUCH_UP, MBACK_TOUCH_FINGER_SLOT, x, ys[3]);
		break;
	}

	case MEIZU_MBACK_EVT_APP_SWITCHER:
		/* Double physical Home click -> iOS App Switcher */
		hakios_touch_post(HAKIOS_BUTTON_DOWN, HAKIOS_BUTTON_HOME, 0u, 0u);
		delay_for_interval(35u, NSEC_PER_MSEC);
		hakios_touch_post(HAKIOS_BUTTON_UP, HAKIOS_BUTTON_HOME, 0u, 0u);
		delay_for_interval(55u, NSEC_PER_MSEC);
		hakios_touch_post(HAKIOS_BUTTON_DOWN, HAKIOS_BUTTON_HOME, 0u, 0u);
		delay_for_interval(35u, NSEC_PER_MSEC);
		hakios_touch_post(HAKIOS_BUTTON_UP, HAKIOS_BUTTON_HOME, 0u, 0u);
		break;

	case MEIZU_MBACK_EVT_LONG_PRESS_SIRI:
		/* Sustained Home hold (>= 600 ms) triggers Siri on iOS */
		hakios_touch_post(HAKIOS_BUTTON_DOWN, HAKIOS_BUTTON_HOME, 0u, 0u);
		delay_for_interval(700u, NSEC_PER_MSEC);
		hakios_touch_post(HAKIOS_BUTTON_UP, HAKIOS_BUTTON_HOME, 0u, 0u);
		break;

	case MEIZU_MBACK_EVT_LONG_PRESS_LOCK:
		/* Side-button lock press (HAKIOS_BUTTON_LOCK = 1) */
		hakios_touch_post(HAKIOS_BUTTON_DOWN, HAKIOS_BUTTON_LOCK, 0u, 0u);
		delay_for_interval(60u, NSEC_PER_MSEC);
		hakios_touch_post(HAKIOS_BUTTON_UP, HAKIOS_BUTTON_LOCK, 0u, 0u);
		break;

	case MEIZU_MBACK_EVT_NONE:
	default:
		break;
	}
}

static void
pro7_mback_poll_thread(void *arg __unused, wait_result_t wr __unused)
{
	for (;;) {
		int cap_lvl = 0;
		int phys_lvl = 0;
		meizu_mback_event_t evt;

		lck_mtx_lock(&pro7_mback_lock);
		if (g_mback_fsm.policy.cap_enabled && g_gpio_mmio != NULL) {
			cap_lvl = pro7_gpio_read_pin(MTK_PRO7_FP_PIN_IRQ);
		}
		if (g_mback_fsm.policy.phys_enabled) {
			phys_lvl = g_phys_homekey_level ? 1 : 0;
		}
		evt = meizu_mback_fsm_tick(&g_mback_fsm, pro7_now_ms(), phys_lvl, cap_lvl);
		lck_mtx_unlock(&pro7_mback_lock);

		if (evt != MEIZU_MBACK_EVT_NONE) {
			pro7_mback_dispatch_ios_event(evt);
		}
		delay_for_interval(MBACK_POLL_MS, NSEC_PER_MSEC);
	}
}

/* Hook called by MZ07 MT6355 PMIC / KPD driver when physical HOMEKEY state changes. */
void mtk_pro7_mback_notify_homekey(bool pressed);
void mtk_pro7_mback_goodix_init(void);

void
mtk_pro7_mback_notify_homekey(bool pressed)
{
	lck_mtx_lock(&pro7_mback_lock);
	g_phys_homekey_level = pressed;
	lck_mtx_unlock(&pro7_mback_lock);
}

/* ============================================================================
 * Sysctl: `kern.meizu.mback`
 * ============================================================================ */

SYSCTL_NODE(_kern, OID_AUTO, meizu, CTLFLAG_RW | CTLFLAG_LOCKED, 0,
    "Meizu PRO 7 (MT6757CD) hardware controls");

static int
sysctl_kern_meizu_mback(struct sysctl_oid *oidp __unused, void *arg1 __unused,
    int arg2 __unused, struct sysctl_req *req)
{
	char buf[256];
	int err;

	lck_mtx_lock(&pro7_mback_lock);
	snprintf(buf, sizeof(buf),
	    "cap=%u phys=%u tap=%s long=%s state=%u probe=%u vid=0x%02x "
	    "back=%llu home=%llu reach=%llu switcher=%llu siri=%llu lock=%llu "
	    "glitch=%llu stuck=%llu supp=%llu",
	    g_mback_fsm.policy.cap_enabled ? 1u : 0u,
	    g_mback_fsm.policy.phys_enabled ? 1u : 0u,
	    g_mback_fsm.policy.tap_as_home ? "home" : "back",
	    g_mback_fsm.policy.long_as_lock ? "lock" : "siri",
	    (unsigned)g_mback_fsm.cap_state,
	    g_probe_ok ? 1u : 0u,
	    (unsigned)g_gf_probe.vendor_id,
	    (unsigned long long)g_mback_fsm.stats.back_swipes,
	    (unsigned long long)g_mback_fsm.stats.home_clicks,
	    (unsigned long long)g_mback_fsm.stats.reachability,
	    (unsigned long long)g_mback_fsm.stats.app_switcher,
	    (unsigned long long)g_mback_fsm.stats.long_press_siri,
	    (unsigned long long)g_mback_fsm.stats.long_press_lock,
	    (unsigned long long)g_mback_fsm.stats.cap_glitch_rejects,
	    (unsigned long long)g_mback_fsm.stats.cap_stuck_faults,
	    (unsigned long long)g_mback_fsm.stats.cap_suppressed_by_phys);
	lck_mtx_unlock(&pro7_mback_lock);

	err = sysctl_io_string(req, buf, sizeof(buf), 0, NULL);
	if (err == 0 && req->newptr != USER_ADDR_NULL) {
		lck_mtx_lock(&pro7_mback_lock);
		if (strncmp(buf, "tap=home", 8) == 0) {
			g_mback_fsm.policy.tap_as_home = true;
		} else if (strncmp(buf, "tap=back", 8) == 0) {
			g_mback_fsm.policy.tap_as_home = false;
		} else if (strncmp(buf, "long=lock", 9) == 0) {
			g_mback_fsm.policy.long_as_lock = true;
		} else if (strncmp(buf, "long=siri", 9) == 0) {
			g_mback_fsm.policy.long_as_lock = false;
		}
		lck_mtx_unlock(&pro7_mback_lock);
	}
	return err;
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, mback,
    CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, sysctl_kern_meizu_mback, "A",
    "Meizu PRO 7 mBack Goodix capacitive + PMIC HOMEKEY gesture engine");

void
mtk_pro7_mback_goodix_init(void)
{
	meizu_mback_policy_t pol;
	uint32_t cap_arg = 0u;
	uint32_t phys_arg = 0u;
	uint32_t tap_home_arg = 0u;
	uint32_t long_lock_arg = 0u;
	uint32_t reset_arg = 0u;
	thread_t th = THREAD_NULL;

	lck_mtx_lock(&pro7_mback_lock);
	if (g_mback_initialized) {
		lck_mtx_unlock(&pro7_mback_lock);
		return;
	}

	(void)PE_parse_boot_argn("meizu_mback_cap", &cap_arg, sizeof(cap_arg));
	(void)PE_parse_boot_argn("meizu_mback_phys", &phys_arg, sizeof(phys_arg));
	(void)PE_parse_boot_argn("meizu_mback_tap_home", &tap_home_arg, sizeof(tap_home_arg));
	(void)PE_parse_boot_argn("meizu_mback_long_lock", &long_lock_arg, sizeof(long_lock_arg));
	(void)PE_parse_boot_argn("meizu_mback_reset", &reset_arg, sizeof(reset_arg));

	meizu_mback_policy_default(&pol);
	pol.cap_enabled = (cap_arg != 0u);
	pol.phys_enabled = (phys_arg != 0u);
	pol.tap_as_home = (tap_home_arg != 0u);
	pol.long_as_lock = (long_lock_arg != 0u);
	meizu_mback_fsm_init(&g_mback_fsm, &pol);

	if (!pol.cap_enabled && !pol.phys_enabled) {
		g_mback_initialized = true;
		lck_mtx_unlock(&pro7_mback_lock);
		printf("mtk_pro7_mback: disabled (meizu_mback_cap=0 meizu_mback_phys=0; zero HW writes)\n");
		return;
	}

	if (pol.cap_enabled) {
		g_gpio_mmio = (volatile uint32_t *)(uintptr_t)ml_io_map(
		    (vm_offset_t)MTK_PRO7_GPIO_BASE, 0x1000u);
		if (reset_arg != 0u) {
			pro7_goodix_hw_reset();
		}
		if (mtk_pro7_spi0_is_enabled()) {
			int rc = mtk_pro7_spi0_probe_goodix(&g_gf_probe);
			g_probe_ok = (rc == MTK_SPI_OK);
			printf("mtk_pro7_mback: Goodix SPI0 probe rc=%d vid=0x%02x ver=%02x:%02x:%02x:%02x\n",
			    rc, g_gf_probe.vendor_id,
			    g_gf_probe.chip_ver[0], g_gf_probe.chip_ver[1],
			    g_gf_probe.chip_ver[2], g_gf_probe.chip_ver[3]);
		}
	}

	g_mback_initialized = true;
	lck_mtx_unlock(&pro7_mback_lock);

	if (kernel_thread_start(pro7_mback_poll_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
		printf("mtk_pro7_mback: started (cap=%u phys=%u tap=%s long=%s)\n",
		    cap_arg, phys_arg,
		    tap_home_arg ? "home" : "back",
		    long_lock_arg ? "lock" : "siri");
	}
}

/*
 * bsd/dev/mtk_pro7_registry.c
 *
 * Unified Meizu PRO 7 (MT6757CD) / MX6 (MT6797) XNU-8796 Subsystem Bring-Up
 * Coordinator, Read-Only Status Telemetry (`sysctl kern.meizu.pro7_status`),
 * Safe Opt-In Dispatch Hooks, and Warm-Return Quiesce Orchestrator.
 *
 * STRICT SAFETY RULES:
 *   1. ZERO "meizu_pro7_all" boot-arg — every subsystem is gated exclusively
 *      behind its own independent boot-arg (default 0, one variable per run).
 *   2. Explicit `meizu_mtk=0` or omitted boot-args guarantee ZERO hardware
 *      MMIO mappings or writes on QEMU (`-cpu cortex-a53`) and Qualcomm `vayu`.
 *   3. Owns `SYSCTL_NODE(_kern, OID_AUTO, meizu, ...)` as the single root node
 *      for all Meizu sysctl entries (`kern.meizu.pro7_status`, `kern.meizu.emmc`,
 *      `kern.meizu.mali*`) so there are zero duplicate sysctl symbols.
 */

#include <kern/locks.h>
#include <kern/startup.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_pro7_glue_shims.h"

/* =========================================================================
 * Single Owner of `kern.meizu` Sysctl Tree
 * ========================================================================= */

SYSCTL_NODE(_kern, OID_AUTO, meizu, CTLFLAG_RW | CTLFLAG_LOCKED, 0,
    "Meizu MTK platform drivers");

/* =========================================================================
 * Weak Default Symbols for Optional IOKit Mali User-Client Linkage
 *
 * `mtk_mali_t880.c` references RedwoodMaliStart() and gMali* counters.
 * Providing weak defaults here lets `mach.development.pro7s` link cleanly
 * with zero undefined symbols; if an IOKit `RedwoodMali` C++ user-client
 * is linked alongside, its strong definitions seamlessly take precedence.
 * ========================================================================= */

__attribute__((weak)) uint32_t gMaliClients;
__attribute__((weak)) uint32_t gMaliBuffers;
__attribute__((weak)) uint32_t gMaliSubmits;
__attribute__((weak)) uint32_t gMaliFailed;
__attribute__((weak)) uint32_t gMaliShown;

__attribute__((weak)) void
RedwoodMaliStart(void)
{
	printf("meizu-pro7-reg: Mali-T880 kernel backend online (IOKit user-client deferred)\n");
}

__attribute__((weak)) int
mtk_pro7_rear_set_power(uint32_t power_state)
{
	(void)power_state;
	return 0;
}

/* =========================================================================
 * Registry State (One-Variable-Per-Run Boot-Arg Snapshot)
 * ========================================================================= */

typedef struct {
	uint32_t meizu_mtk;
	uint32_t meizu_fb;
	uint32_t meizu_rear_amoled;
	uint32_t meizu_usb;
	uint32_t meizu_emmc;
	uint32_t meizu_touch;
	uint32_t meizu_keys;
	uint32_t meizu_batt;
	uint32_t meizu_audio;
	uint32_t meizu_hifi_dac;
	uint32_t meizu_mali;
	uint32_t meizu_cam;
	uint32_t meizu_torch;
	uint32_t meizu_ccci;
	uint32_t meizu_connsys_bt;
	uint32_t meizu_connsys_wifi;
	uint32_t meizu_wifi;
	uint32_t meizu_cpufreq;
	uint32_t meizu_thermal;
	uint32_t meizu_sensors;
	uint32_t meizu_spi;
	uint32_t meizu_mback_cap;
	uint32_t meizu_clks_fix;
	uint32_t meizu_fb_vsync;
	uint32_t meizu_fb_pm;
	uint32_t meizu_a53_tune;
	uint32_t meizu_vdec;
	uint32_t meizu_venc;
	uint32_t active_mask;
	bool     early_done;
	bool     late_done;
	bool     quiesced;
} mtk_pro7_registry_state_t;

static mtk_pro7_registry_state_t g_pro7_reg;

static uint32_t
pro7_read_u32_arg(const char *name)
{
	uint32_t v = 0u;
	if (!PE_parse_boot_argn(name, &v, sizeof(v))) {
		return 0u;
	}
	return v;
}

uint32_t
mtk_pro7_registry_active_mask(void)
{
	return g_pro7_reg.active_mask;
}

uint32_t
mtk_pro7_registry_board(void)
{
	return g_pro7_reg.meizu_mtk;
}

void
mtk_pro7_registry_mark_active(uint32_t subsys_bit)
{
	g_pro7_reg.active_mask |= subsys_bit;
}

/* =========================================================================
 * STARTUP(EARLY_BOOT) Coordinator
 * ========================================================================= */

__startup_func
static void
mtk_pro7_registry_early_init(void)
{
	if (g_pro7_reg.early_done) {
		return;
	}
	g_pro7_reg.early_done = true;

	/* Parse each independent per-subsystem opt-in boot-arg (default 0). */
	g_pro7_reg.meizu_mtk          = pro7_read_u32_arg("meizu_mtk");
	g_pro7_reg.meizu_fb           = pro7_read_u32_arg("meizu_fb");
	g_pro7_reg.meizu_rear_amoled  = pro7_read_u32_arg("meizu_rear_amoled");
	g_pro7_reg.meizu_usb          = pro7_read_u32_arg("meizu_usb");
	g_pro7_reg.meizu_emmc         = pro7_read_u32_arg("meizu_emmc");
	g_pro7_reg.meizu_touch        = pro7_read_u32_arg("meizu_touch");
	g_pro7_reg.meizu_keys         = pro7_read_u32_arg("meizu_keys");
	g_pro7_reg.meizu_batt         = pro7_read_u32_arg("meizu_batt");
	g_pro7_reg.meizu_audio        = pro7_read_u32_arg("meizu_audio");
	g_pro7_reg.meizu_hifi_dac     = pro7_read_u32_arg("meizu_hifi_dac");
	g_pro7_reg.meizu_mali         = pro7_read_u32_arg("meizu_mali");
	g_pro7_reg.meizu_cam          = pro7_read_u32_arg("meizu_cam");
	g_pro7_reg.meizu_torch        = pro7_read_u32_arg("meizu_torch");
	g_pro7_reg.meizu_ccci         = pro7_read_u32_arg("meizu_ccci");
	g_pro7_reg.meizu_connsys_bt   = pro7_read_u32_arg("meizu_connsys_bt");
	g_pro7_reg.meizu_connsys_wifi = pro7_read_u32_arg("meizu_connsys_wifi");
	g_pro7_reg.meizu_wifi         = pro7_read_u32_arg("meizu_wifi");
	g_pro7_reg.meizu_cpufreq      = pro7_read_u32_arg("meizu_cpufreq");
	g_pro7_reg.meizu_thermal      = pro7_read_u32_arg("meizu_thermal");
	g_pro7_reg.meizu_sensors      = pro7_read_u32_arg("meizu_sensors");
	g_pro7_reg.meizu_spi          = pro7_read_u32_arg("meizu_spi");
	g_pro7_reg.meizu_mback_cap    = pro7_read_u32_arg("meizu_mback_cap");
	g_pro7_reg.meizu_clks_fix     = pro7_read_u32_arg("meizu_clks_fix");
	g_pro7_reg.meizu_fb_vsync     = pro7_read_u32_arg("meizu_fb_vsync");
	g_pro7_reg.meizu_fb_pm        = pro7_read_u32_arg("meizu_fb_pm");
	g_pro7_reg.meizu_a53_tune     = pro7_read_u32_arg("meizu_a53_tune");
	g_pro7_reg.meizu_vdec         = pro7_read_u32_arg("meizu_vdec");
	g_pro7_reg.meizu_venc         = pro7_read_u32_arg("meizu_venc");

	if (g_pro7_reg.meizu_mtk != 0u) {
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_CORE;
	}
}
STARTUP(EARLY_BOOT, STARTUP_RANK_FIRST, mtk_pro7_registry_early_init);

__startup_func
static void
mtk_pro7_registry_late_init(void)
{
	if (g_pro7_reg.late_done) {
		return;
	}
	g_pro7_reg.late_done = true;

	/* Completely silent on QEMU / Qualcomm vayu when all Meizu gates are 0. */
	if (g_pro7_reg.meizu_mtk == 0u &&
	    g_pro7_reg.meizu_fb == 0u &&
	    g_pro7_reg.meizu_rear_amoled == 0u &&
	    g_pro7_reg.meizu_usb == 0u &&
	    g_pro7_reg.meizu_emmc == 0u &&
	    g_pro7_reg.meizu_touch == 0u &&
	    g_pro7_reg.meizu_keys == 0u &&
	    g_pro7_reg.meizu_batt == 0u &&
	    g_pro7_reg.meizu_audio == 0u &&
	    g_pro7_reg.meizu_mali == 0u &&
	    g_pro7_reg.meizu_cam == 0u &&
	    g_pro7_reg.meizu_torch == 0u &&
	    g_pro7_reg.meizu_ccci == 0u &&
	    g_pro7_reg.meizu_connsys_bt == 0u &&
	    g_pro7_reg.meizu_connsys_wifi == 0u &&
	    g_pro7_reg.meizu_wifi == 0u &&
	    g_pro7_reg.meizu_cpufreq == 0u &&
	    g_pro7_reg.meizu_thermal == 0u &&
	    g_pro7_reg.meizu_sensors == 0u &&
	    g_pro7_reg.meizu_spi == 0u &&
	    g_pro7_reg.meizu_mback_cap == 0u &&
	    g_pro7_reg.meizu_clks_fix == 0u &&
	    g_pro7_reg.meizu_fb_vsync == 0u &&
	    g_pro7_reg.meizu_fb_pm == 0u &&
	    g_pro7_reg.meizu_a53_tune == 0u &&
	    g_pro7_reg.meizu_vdec == 0u &&
	    g_pro7_reg.meizu_venc == 0u) {
		return;
	}

	printf("meizu-pro7-reg: board=%u fb=%u rear=%u usb=%u emmc=%u touch=%u keys=%u "
	       "batt=%u audio=%u(hifi=%u) mali=%u cam=%u torch=%u ccci=%u bt=%u wifi=%u "
	       "wifi_g2=%u cpufreq=%u therm=%u sens=%u spi=%u mback=%u clks=%u a53=%u vdec=%u venc=%u\n",
	       g_pro7_reg.meizu_mtk, g_pro7_reg.meizu_fb, g_pro7_reg.meizu_rear_amoled,
	       g_pro7_reg.meizu_usb, g_pro7_reg.meizu_emmc, g_pro7_reg.meizu_touch,
	       g_pro7_reg.meizu_keys, g_pro7_reg.meizu_batt, g_pro7_reg.meizu_audio,
	       g_pro7_reg.meizu_hifi_dac, g_pro7_reg.meizu_mali, g_pro7_reg.meizu_cam,
	       g_pro7_reg.meizu_torch, g_pro7_reg.meizu_ccci,
	       g_pro7_reg.meizu_connsys_bt, g_pro7_reg.meizu_connsys_wifi,
	       g_pro7_reg.meizu_wifi, g_pro7_reg.meizu_cpufreq, g_pro7_reg.meizu_thermal,
	       g_pro7_reg.meizu_sensors, g_pro7_reg.meizu_spi, g_pro7_reg.meizu_mback_cap,
	       g_pro7_reg.meizu_clks_fix, g_pro7_reg.meizu_a53_tune,
	       g_pro7_reg.meizu_vdec, g_pro7_reg.meizu_venc);
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, mtk_pro7_registry_late_init);

/* =========================================================================
 * Opt-In BSD Subsystem Bring-Up Dispatchers (called from hakios.input.c / hakios.audio.c)
 * ========================================================================= */

void
mtk_pro7_registry_bsd_input_hook(void)
{
	/* Wave-3 Pre-Flight Clock/MTCMOS Controller (strictly opt-in via meizu_clks_fix=1 or meizu_mtk=1) */
	if ((g_pro7_reg.meizu_clks_fix != 0u || g_pro7_reg.meizu_mtk != 0u) &&
	    mtk_pro7_clk_init != NULL) {
		if (mtk_pro7_clk_init() == 0) {
			g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_POWER_CLK;
		}
	}

	/* I2C + Touch + Keys + Battery (each strictly gated on its own boot-arg) */
	if (g_pro7_reg.meizu_touch != 0u || g_pro7_reg.meizu_batt != 0u || g_pro7_reg.meizu_keys != 0u) {
		if (g_pro7_reg.meizu_clks_fix != 0u && mtk_pro7_clk_enable_i2c_bus != NULL) {
			for (uint32_t b = 0u; b < 6u; b++) {
				(void)mtk_pro7_clk_enable_i2c_bus(b);
			}
		}
		mtk_meizu_i2c_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_I2C;
	}
	if (g_pro7_reg.meizu_touch != 0u) {
		mtk_meizu_touch_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_TOUCH;
	}
	if (g_pro7_reg.meizu_keys != 0u) {
		mtk_meizu_keys_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_KEYS;
	}
	if (g_pro7_reg.meizu_batt != 0u) {
		mtk_meizu_pwrap_batt_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_BATT;
	}

	/* Rear 1.91" AMOLED (/dev/meizu-rear-fb) — strictly gated on meizu_rear_amoled=1 */
	if (g_pro7_reg.meizu_rear_amoled != 0u) {
		mtk_pro7_rear_amoled_attach();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_REAR_AMOLED;
	}

	/* Mali-T880 GPU — strictly gated on meizu_mali=1|2 */
	if (g_pro7_reg.meizu_mali != 0u) {
		meizu_mali_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_MALI;
	}

	/* Modem ECCCI/CLDMA + Wave-3 pdp_ip0 / /dev/mtk-at / /dev/meizu-voice bridge */
	if (g_pro7_reg.meizu_ccci != 0u) {
		mtk_meizu_ccci_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_CCCI;
		if (mtk_pro7_modem_ios_bridge_init != NULL) {
			mtk_pro7_modem_ios_bridge_init();
			g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_MODEM_PDP;
		}
	}

	/* CONNSYS BTIF/STP/WMT Bluetooth & Wi-Fi + Wave-3 bluetoothd/AirDrop bridge */
	if (g_pro7_reg.meizu_connsys_bt != 0u || g_pro7_reg.meizu_connsys_wifi != 0u) {
		if (g_pro7_reg.meizu_clks_fix != 0u && mtk_pro7_clk_enable_consys != NULL) {
			(void)mtk_pro7_clk_enable_consys();
		}
		mtk_meizu_btif_connsys_init();
		if (g_pro7_reg.meizu_connsys_bt != 0u) {
			g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_CONNSYS_BT;
			if (mtk_pro7_bt_ios_bridge_init != NULL) {
				mtk_pro7_bt_ios_bridge_init();
				g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_BT_BRIDGE;
			}
		}
		if (g_pro7_reg.meizu_connsys_wifi != 0u) {
			g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_CONNSYS_WF;
		}
	}

	/* Wave-2 PRO 7 drivers (P7-02/03/04/06) + Wave-3 Wi-Fi en0 / A53 tuner */
	if (g_pro7_reg.meizu_wifi != 0u && mtk_pro7_wifi_init != NULL) {
		if (g_pro7_reg.meizu_clks_fix != 0u && mtk_pro7_clk_enable_consys != NULL) {
			(void)mtk_pro7_clk_enable_consys();
		}
		mtk_pro7_wifi_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_WIFI_GEN2;
		if (mtk_pro7_wifi_en0_bridge_init != NULL) {
			mtk_pro7_wifi_en0_bridge_init();
			g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_WIFI_EN0;
		}
	}
	if ((g_pro7_reg.meizu_cpufreq != 0u || g_pro7_reg.meizu_thermal != 0u) &&
	    meizu_pro7_cpufreq_init != NULL) {
		meizu_pro7_cpufreq_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_CPUFREQ;
	}
	if (g_pro7_reg.meizu_sensors != 0u && mtk_pro7_sensors_init != NULL) {
		if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_I2C) == 0u) {
			mtk_meizu_i2c_init();
			g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_I2C;
		}
		(void)mtk_pro7_sensors_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_SENSORS;
	}
	if (g_pro7_reg.meizu_spi != 0u && mtk_pro7_spi0_init != NULL) {
		mtk_pro7_spi0_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_SPI0;
	}
	if (g_pro7_reg.meizu_mback_cap != 0u && mtk_pro7_mback_goodix_init != NULL) {
		mtk_pro7_mback_goodix_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_MBACK_CAP;
	}
	if (g_pro7_reg.meizu_a53_tune != 0u && meizu_pro7_a53_sched_jetsam_init != NULL) {
		meizu_pro7_a53_sched_jetsam_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_A53_TUNE;
	}
	/* Wave-4 Hardware Video Codecs (MT6757CD register-driven VDEC & VENC, 0 FW!) */
	if (g_pro7_reg.meizu_vdec != 0u && mtk_pro7_vdec_init != NULL) {
		mtk_pro7_vdec_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_VDEC;
	}
	if (g_pro7_reg.meizu_venc != 0u && mtk_pro7_venc_init != NULL) {
		mtk_pro7_venc_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_VENC;
	}

	/* Track eMMC/USB if already brought up earlier */
	if (meizu_emmc_is_active()) {
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_EMMC;
	}
	if (mtk_usbnet_is_active()) {
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_USB;
	}
}

void
mtk_pro7_registry_bsd_audio_hook(void)
{
	if (g_pro7_reg.meizu_audio != 0u) {
		if (g_pro7_reg.meizu_clks_fix != 0u && mtk_pro7_clk_enable_audio != NULL) {
			(void)mtk_pro7_clk_enable_audio();
		}
		mtk_meizu_afe_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_AUDIO;
		if (mtk_pro7_audio_hal_bridge_init != NULL) {
			mtk_pro7_audio_hal_bridge_init();
			g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_AUDIO_HAL;
		}
	}
	if (g_pro7_reg.meizu_torch != 0u) {
		mtk_meizu_torch_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_TORCH;
	}
	if (g_pro7_reg.meizu_cam != 0u) {
		if (g_pro7_reg.meizu_clks_fix != 0u && mtk_pro7_clk_enable_camera != NULL) {
			(void)mtk_pro7_clk_enable_camera();
		}
		mtk_meizu_camera_init();
		g_pro7_reg.active_mask |= MTK_PRO7_SUBSYS_CAMERA;
	}
}

/* =========================================================================
 * Warm-Return Quiesce Hook (called by osfmk/arm64/loader_return.c)
 * Completely inert (0 MMIO) when all PRO 7 subsystems are off.
 * ========================================================================= */

void
mtk_pro7_quiesce_all(void)
{
	if (g_pro7_reg.quiesced) {
		return;
	}
	if (g_pro7_reg.active_mask == 0u && g_pro7_reg.meizu_mtk == 0u) {
		return;
	}
	g_pro7_reg.quiesced = true;

	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_VENC) != 0u &&
	    mtk_pro7_venc_quiesce != NULL) {
		mtk_pro7_venc_quiesce();
	}
	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_VDEC) != 0u &&
	    mtk_pro7_vdec_quiesce != NULL) {
		mtk_pro7_vdec_quiesce();
	}
	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_A53_TUNE) != 0u &&
	    meizu_pro7_a53_sched_jetsam_quiesce != NULL) {
		meizu_pro7_a53_sched_jetsam_quiesce();
	}
	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_VSYNC_PM) != 0u &&
	    meizu_pro7_display_vsync_pm_quiesce != NULL) {
		meizu_pro7_display_vsync_pm_quiesce();
	}
	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_BT_BRIDGE) != 0u &&
	    mtk_pro7_bt_ios_bridge_quiesce != NULL) {
		mtk_pro7_bt_ios_bridge_quiesce();
	}
	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_AUDIO_HAL) != 0u &&
	    mtk_pro7_audio_hal_bridge_quiesce != NULL) {
		mtk_pro7_audio_hal_bridge_quiesce();
	}
	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_CPUFREQ) != 0u &&
	    meizu_pro7_cpufreq_quiesce != NULL) {
		meizu_pro7_cpufreq_quiesce();
	}
	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_SENSORS) != 0u &&
	    mtk_pro7_sensors_quiesce != NULL) {
		mtk_pro7_sensors_quiesce();
	}
	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_AUDIO) != 0u) {
		mtk_meizu_afe_quiesce();
	}
	if (mtk_usbnet_is_active()) {
		mtk_usbnet_quiesce();
	}
	if ((g_pro7_reg.active_mask & MTK_PRO7_SUBSYS_POWER_CLK) != 0u &&
	    mtk_pro7_clk_quiesce != NULL) {
		mtk_pro7_clk_quiesce();
	}
	if (g_pro7_reg.meizu_mtk != 0u) {
		mtk_meizu_loader_return_quiesce();
	}
}

/* =========================================================================
 * Read-Only Sysctl: `kern.meizu.pro7_status`
 * ========================================================================= */

static int
mtk_pro7_status_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[384];
	uint32_t mask = g_pro7_reg.active_mask;
	const char *board_str = (g_pro7_reg.meizu_mtk == 1u) ? "pro7"
	                      : (g_pro7_reg.meizu_mtk == 2u) ? "mx6" : "off";

	if (mtk_usbnet_is_active()) {
		mask |= MTK_PRO7_SUBSYS_USB;
	}
	if (meizu_emmc_is_active()) {
		mask |= MTK_PRO7_SUBSYS_EMMC;
	}

	snprintf(buf, sizeof(buf),
	    "board=%s mask=0x%08x core=%u fb=%u rear=%u usb=%u emmc=%u i2c=%u "
	    "touch=%u keys=%u batt=%u audio=%u mali=%u cam=%u torch=%u ccci=%u bt=%u wifi=%u "
	    "wifi_g2=%u cpufreq=%u sens=%u spi=%u mback=%u clks=%u en0=%u bt_ios=%u pdp=%u ahal=%u a53=%u vdec=%u venc=%u",
	    board_str, mask,
	    (mask & MTK_PRO7_SUBSYS_CORE) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_FB) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_REAR_AMOLED) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_USB) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_EMMC) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_I2C) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_TOUCH) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_KEYS) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_BATT) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_AUDIO) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_MALI) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_CAMERA) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_TORCH) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_CCCI) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_CONNSYS_BT) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_CONNSYS_WF) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_WIFI_GEN2) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_CPUFREQ) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_SENSORS) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_SPI0) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_MBACK_CAP) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_POWER_CLK) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_WIFI_EN0) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_BT_BRIDGE) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_MODEM_PDP) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_AUDIO_HAL) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_A53_TUNE) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_VDEC) ? 1u : 0u,
	    (mask & MTK_PRO7_SUBSYS_VENC) ? 1u : 0u);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1u);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, pro7_status,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, mtk_pro7_status_sysctl, "A",
    "Active Meizu PRO 7 / MX6 kernel subsystems and opt-in mask");

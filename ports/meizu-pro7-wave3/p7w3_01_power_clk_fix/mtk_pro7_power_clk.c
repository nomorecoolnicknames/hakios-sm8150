/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * bsd/dev/mtk_pro7_power_clk.c
 *
 * XNU-8796 Real-Silicon Clock-Gate, SCPSYS MTCMOS & INFRA_TOPAXI Bus-Protect
 * Pre-Flight Coordinator for Meizu PRO 7 Standard (pro7s / M1792L, MT6757CD).
 *
 * Boot-arguments (safety-first defaults):
 *   meizu_clks_fix=0|1   (default 0: STRICTLY READ-ONLY — ZERO MMIO writes!)
 *                        1: allow SCPSYS MTCMOS power-on, TOPAXI bus-protect
 *                           release, and INFRA/CAMSYS clock ungating on demand.
 *   meizu_mtk=0|1|2      (default 0: when both meizu_mtk==0 and meizu_clks_fix==0,
 *                         module stays completely inert with zero ml_io_map()
 *                         calls for QEMU and non-MTK platforms.)
 *
 * Sysctl telemetry (under existing `kern.meizu` node owned by mtk_pro7_registry.c):
 *   kern.meizu.clks_status   (read-only string snapshot of SPM, TOPAXI, INFRA CG,
 *                             CAMSYS CG, Display health, MSDC0 health, write stats)
 *
 * Target ISA: ARMv8.0-A Cortex-A53 (`-mcpu=cortex-a53 -mno-outline-atomics`,
 *             0 PAN, 0 LSE). Uses XNU `delay((int)us)`.
 */

#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_pro7_power_clk_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);

/* `kern.meizu` node is owned by bsd/dev/mtk_pro7_registry.c — declare only! */
SYSCTL_DECL(_kern_meizu);

static LCK_GRP_DECLARE(pro7_clk_lck_grp, "meizu-pro7-power-clk");
static LCK_MTX_DECLARE(pro7_clk_lock, &pro7_clk_lck_grp);

typedef struct {
	bool               inited;
	bool               mapped;
	uint32_t           boot_mtk;
	uint32_t           boot_clks_fix;
	vm_offset_t        va[MTK_PRO7_REG_COUNT];
	uint32_t           size[MTK_PRO7_REG_COUNT];
	mtk_pro7_clk_ctx_t logic;
} mtk_pro7_clk_dev_t;

static mtk_pro7_clk_dev_t g_pro7_clk;

/* =========================================================================
 * 1. ARMv8.0 Cortex-A53 MMIO & Delay HAL Callbacks
 * ========================================================================= */

static uint32_t
pro7_clk_hal_rd32(void *opaque, mtk_pro7_clk_region_t reg, uint32_t off)
{
	mtk_pro7_clk_dev_t *dev = (mtk_pro7_clk_dev_t *)opaque;
	uint32_t val;

	if (dev == NULL || !dev->mapped ||
	    (unsigned)reg >= (unsigned)MTK_PRO7_REG_COUNT ||
	    dev->va[reg] == 0u || (off + 4u) > dev->size[reg]) {
		return 0u;
	}
	val = *(volatile uint32_t *)(dev->va[reg] + off);
	__asm__ volatile ("dsb ld" ::: "memory");
	return val;
}

static void
pro7_clk_hal_wr32(void *opaque, mtk_pro7_clk_region_t reg, uint32_t off, uint32_t val)
{
	mtk_pro7_clk_dev_t *dev = (mtk_pro7_clk_dev_t *)opaque;

	/* Double-enforced hard interlock: NEVER write MMIO when meizu_clks_fix == 0 */
	if (dev == NULL || !dev->mapped || dev->boot_clks_fix == 0u ||
	    (unsigned)reg >= (unsigned)MTK_PRO7_REG_COUNT ||
	    dev->va[reg] == 0u || (off + 4u) > dev->size[reg]) {
		return;
	}
	__asm__ volatile ("dsb st" ::: "memory");
	*(volatile uint32_t *)(dev->va[reg] + off) = val;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
pro7_clk_hal_udelay(void *opaque, uint32_t us)
{
	(void)opaque;
	if (us > 1000000u) {
		us = 1000000u;
	}
	delay((int)us);
}

/* =========================================================================
 * 2. Initialization & Public C API
 * ========================================================================= */

static int
pro7_clk_ensure_init_locked(void)
{
	uint32_t clks_fix = 0u;
	uint32_t mtk_arg  = 0u;

	if (g_pro7_clk.inited) {
		return g_pro7_clk.mapped ? (int)MTK_PRO7_CLK_OK : (int)MTK_PRO7_CLK_ERR_NOT_INIT;
	}

	(void)PE_parse_boot_argn("meizu_clks_fix", &clks_fix, sizeof(clks_fix));
	(void)PE_parse_boot_argn("meizu_mtk", &mtk_arg, sizeof(mtk_arg));

	bzero(&g_pro7_clk, sizeof(g_pro7_clk));
	g_pro7_clk.boot_mtk      = mtk_arg;
	g_pro7_clk.boot_clks_fix = (clks_fix != 0u) ? 1u : 0u;
	g_pro7_clk.inited        = true;

	/* Inert on QEMU / non-MTK platforms when both meizu_mtk=0 and meizu_clks_fix=0 */
	if (g_pro7_clk.boot_mtk == 0u && g_pro7_clk.boot_clks_fix == 0u) {
		return (int)MTK_PRO7_CLK_ERR_NOT_INIT;
	}

	g_pro7_clk.size[MTK_PRO7_REG_TOPCKGEN] = MT6757_TOPCKGEN_MAP_SIZE;
	g_pro7_clk.size[MTK_PRO7_REG_INFRACFG] = MT6757_INFRACFG_MAP_SIZE;
	g_pro7_clk.size[MTK_PRO7_REG_SCPSYS]   = MT6757_SCPSYS_MAP_SIZE;
	g_pro7_clk.size[MTK_PRO7_REG_APMIXED]  = MT6757_APMIXED_MAP_SIZE;
	g_pro7_clk.size[MTK_PRO7_REG_MMSYS]    = MT6757_MMSYS_MAP_SIZE;
	g_pro7_clk.size[MTK_PRO7_REG_CAMSYS]   = MT6757_CAMSYS_MAP_SIZE;

	g_pro7_clk.va[MTK_PRO7_REG_TOPCKGEN] = ml_io_map((vm_offset_t)MT6757_TOPCKGEN_PA,
	                                                 MT6757_TOPCKGEN_MAP_SIZE);
	g_pro7_clk.va[MTK_PRO7_REG_INFRACFG] = ml_io_map((vm_offset_t)MT6757_INFRACFG_AO_PA,
	                                                 MT6757_INFRACFG_MAP_SIZE);
	g_pro7_clk.va[MTK_PRO7_REG_SCPSYS]   = ml_io_map((vm_offset_t)MT6757_SCPSYS_SPM_PA,
	                                                 MT6757_SCPSYS_MAP_SIZE);
	g_pro7_clk.va[MTK_PRO7_REG_APMIXED]  = ml_io_map((vm_offset_t)MT6757_APMIXEDSYS_PA,
	                                                 MT6757_APMIXED_MAP_SIZE);
	g_pro7_clk.va[MTK_PRO7_REG_MMSYS]    = ml_io_map((vm_offset_t)MT6757_MMSYS_CONFIG_PA,
	                                                 MT6757_MMSYS_MAP_SIZE);
	g_pro7_clk.va[MTK_PRO7_REG_CAMSYS]   = ml_io_map((vm_offset_t)MT6757_CAMSYS_CONFIG_PA,
	                                                 MT6757_CAMSYS_MAP_SIZE);

	for (unsigned i = 0u; i < (unsigned)MTK_PRO7_REG_COUNT; i++) {
		if (g_pro7_clk.va[i] == 0u) {
			printf("meizu-pro7-clk: ml_io_map failed for region %u\n", i);
			return (int)MTK_PRO7_CLK_ERR_NOT_INIT;
		}
	}

	g_pro7_clk.mapped = true;
	mtk_pro7_clk_hal_t hal = {
		.opaque = &g_pro7_clk,
		.rd32   = pro7_clk_hal_rd32,
		.wr32   = pro7_clk_hal_wr32,
		.udelay = pro7_clk_hal_udelay
	};
	mtk_pro7_clk_ctx_init(&g_pro7_clk.logic, &hal,
	                      g_pro7_clk.boot_clks_fix != 0u,
	                      MT6757_CLK_DEFAULT_MAX_POLLS);

	printf("meizu-pro7-clk: MT6757CD pre-flight online (meizu_clks_fix=%u, %s)\n",
	       g_pro7_clk.boot_clks_fix,
	       g_pro7_clk.boot_clks_fix != 0u ? "ACTIVE" : "READ-ONLY");
	return (int)MTK_PRO7_CLK_OK;
}

int
mtk_pro7_clk_init(void)
{
	int rc;

	lck_mtx_lock(&pro7_clk_lock);
	rc = pro7_clk_ensure_init_locked();
	lck_mtx_unlock(&pro7_clk_lock);
	return rc;
}

int
mtk_pro7_clk_enable_i2c_bus(uint32_t bus_id)
{
	int rc;

	lck_mtx_lock(&pro7_clk_lock);
	rc = pro7_clk_ensure_init_locked();
	if (rc == (int)MTK_PRO7_CLK_OK) {
		rc = (int)mtk_pro7_power_enable_i2c_bus(&g_pro7_clk.logic, bus_id);
	}
	lck_mtx_unlock(&pro7_clk_lock);
	if (rc != (int)MTK_PRO7_CLK_OK) {
		printf("meizu-pro7-clk: enable_i2c_bus(%u) rc=%d (fix=%u)\n",
		       bus_id, rc, g_pro7_clk.boot_clks_fix);
	}
	return rc;
}

int
mtk_pro7_clk_enable_ssusb(void)
{
	int rc;

	lck_mtx_lock(&pro7_clk_lock);
	rc = pro7_clk_ensure_init_locked();
	if (rc == (int)MTK_PRO7_CLK_OK) {
		rc = (int)mtk_pro7_power_enable_ssusb(&g_pro7_clk.logic);
	}
	lck_mtx_unlock(&pro7_clk_lock);
	if (rc != (int)MTK_PRO7_CLK_OK) {
		printf("meizu-pro7-clk: enable_ssusb rc=%d (fix=%u)\n",
		       rc, g_pro7_clk.boot_clks_fix);
	}
	return rc;
}

int
mtk_pro7_clk_enable_audio(void)
{
	int rc;

	lck_mtx_lock(&pro7_clk_lock);
	rc = pro7_clk_ensure_init_locked();
	if (rc == (int)MTK_PRO7_CLK_OK) {
		rc = (int)mtk_pro7_power_enable_audio(&g_pro7_clk.logic);
	}
	lck_mtx_unlock(&pro7_clk_lock);
	if (rc != (int)MTK_PRO7_CLK_OK) {
		printf("meizu-pro7-clk: enable_audio rc=%d (fix=%u)\n",
		       rc, g_pro7_clk.boot_clks_fix);
	}
	return rc;
}

int
mtk_pro7_clk_enable_camera(void)
{
	int rc;

	lck_mtx_lock(&pro7_clk_lock);
	rc = pro7_clk_ensure_init_locked();
	if (rc == (int)MTK_PRO7_CLK_OK) {
		rc = (int)mtk_pro7_power_enable_camera(&g_pro7_clk.logic);
	}
	lck_mtx_unlock(&pro7_clk_lock);
	if (rc != (int)MTK_PRO7_CLK_OK) {
		printf("meizu-pro7-clk: enable_camera rc=%d (fix=%u)\n",
		       rc, g_pro7_clk.boot_clks_fix);
	}
	return rc;
}

int
mtk_pro7_clk_enable_consys(void)
{
	int rc;

	lck_mtx_lock(&pro7_clk_lock);
	rc = pro7_clk_ensure_init_locked();
	if (rc == (int)MTK_PRO7_CLK_OK) {
		rc = (int)mtk_pro7_power_enable_consys(&g_pro7_clk.logic);
	}
	lck_mtx_unlock(&pro7_clk_lock);
	if (rc != (int)MTK_PRO7_CLK_OK) {
		printf("meizu-pro7-clk: enable_consys rc=%d (fix=%u)\n",
		       rc, g_pro7_clk.boot_clks_fix);
	}
	return rc;
}

int
mtk_pro7_clk_check_display(bool rear_panel)
{
	mtk_pro7_disp_health_t h;
	int rc;

	bzero(&h, sizeof(h));
	lck_mtx_lock(&pro7_clk_lock);
	rc = pro7_clk_ensure_init_locked();
	if (rc == (int)MTK_PRO7_CLK_OK) {
		rc = (int)mtk_pro7_power_probe_display(&g_pro7_clk.logic, rear_panel, &h);
	}
	lck_mtx_unlock(&pro7_clk_lock);
	if (rc != (int)MTK_PRO7_CLK_OK) {
		printf("meizu-pro7-clk: display(%s) check failed rc=%d "
		       "(dis=%u prot=%u smi=%u dsi=%u dummy=%u pll=%u)\n",
		       rear_panel ? "rear" : "main", rc,
		       h.sys_dis_on ? 1u : 0u,
		       h.dis_prot_clear ? 1u : 0u,
		       h.smi_ready ? 1u : 0u,
		       (rear_panel ? h.rear_dsi_cg_on : h.main_dsi_cg_on) ? 1u : 0u,
		       (rear_panel ? h.rear_dummy_on : h.main_dummy_on) ? 1u : 0u,
		       (rear_panel ? h.mipi26m_dsi1_on : h.mipi26m_dsi0_on) ? 1u : 0u);
	}
	return rc;
}

int
mtk_pro7_clk_check_msdc0(void)
{
	mtk_pro7_msdc0_health_t h;
	int rc;

	bzero(&h, sizeof(h));
	lck_mtx_lock(&pro7_clk_lock);
	rc = pro7_clk_ensure_init_locked();
	if (rc == (int)MTK_PRO7_CLK_OK) {
		rc = (int)mtk_pro7_power_probe_msdc0(&g_pro7_clk.logic, &h);
	}
	lck_mtx_unlock(&pro7_clk_lock);
	if (rc != (int)MTK_PRO7_CLK_OK) {
		printf("meizu-pro7-clk: msdc0 check failed rc=%d (cg1=0x%08x cfg3=0x%08x)\n",
		       rc, h.sw_cg1_sta, h.clk_cfg_3);
	}
	return rc;
}

void
mtk_pro7_clk_quiesce(void)
{
	lck_mtx_lock(&pro7_clk_lock);
	if (g_pro7_clk.mapped) {
		mtk_pro7_power_quiesce(&g_pro7_clk.logic);
	}
	lck_mtx_unlock(&pro7_clk_lock);
}

/* =========================================================================
 * 3. Read-Only Sysctl: `kern.meizu.clks_status`
 * ========================================================================= */

static int
mtk_pro7_clks_status_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[512];
	mtk_pro7_clk_snapshot_t snap;

	bzero(&snap, sizeof(snap));
	lck_mtx_lock(&pro7_clk_lock);
	if (!g_pro7_clk.inited) {
		(void)pro7_clk_ensure_init_locked();
	}
	if (!g_pro7_clk.mapped) {
		snprintf(buf, sizeof(buf),
		         "mode=inert mapped=0 fix=%u mtk=%u wr=0 blocked=0",
		         g_pro7_clk.boot_clks_fix, g_pro7_clk.boot_mtk);
		lck_mtx_unlock(&pro7_clk_lock);
		return SYSCTL_OUT(req, buf, strlen(buf) + 1u);
	}

	(void)mtk_pro7_power_read_snapshot(&g_pro7_clk.logic, &snap);
	snprintf(buf, sizeof(buf),
	         "mode=%s fix=%u pwr=0x%08x pwr2=0x%08x prot_en=0x%08x prot_sta=0x%08x "
	         "cg0=0x%08x cg1=0x%08x cg2=0x%08x cam_cg=%s0x%08x "
	         "disp_main=%u disp_rear=%u mm_dummy0=0x%08x ap_pll0=0x%08x "
	         "msdc0=%u sub=0x%03x pd_us=0x%02x wr=%u blocked=%u err=%d",
	         g_pro7_clk.boot_clks_fix != 0u ? "active" : "ro",
	         g_pro7_clk.boot_clks_fix,
	         snap.pwr_status, snap.pwr_status_2nd,
	         snap.topaxi_prot_en, snap.topaxi_prot_sta1,
	         snap.infra_cg0_sta, snap.infra_cg1_sta, snap.infra_cg2_sta,
	         snap.cam_cg_valid ? "" : "OFF:", snap.cam_cg_sta,
	         snap.disp.main_ready ? 1u : 0u,
	         snap.disp.rear_ready ? 1u : 0u,
	         snap.disp.mm_dummy_cg0, snap.disp.ap_pll_con0,
	         snap.msdc0.ready ? 1u : 0u,
	         g_pro7_clk.logic.enabled_subsys_mask,
	         g_pro7_clk.logic.powered_by_us_mask,
	         g_pro7_clk.logic.write_count,
	         g_pro7_clk.logic.blocked_writes,
	         (int)g_pro7_clk.logic.last_err);
	lck_mtx_unlock(&pro7_clk_lock);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1u);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, clks_status,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, mtk_pro7_clks_status_sysctl, "A",
            "Meizu PRO 7 MT6757CD SCPSYS/TOPAXI/INFRA/CAMSYS/MMSYS clock & power status");

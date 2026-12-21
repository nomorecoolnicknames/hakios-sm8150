/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * bsd/dev/mtk_pro7_vdec.c
 *
 * XNU-8796 Hardware Video Decoder (VDEC: H.264 / HEVC / VP9) Kernel Driver
 * for Meizu PRO 7 Standard (pro7s / M1792L, MediaTek MT6757CD / Helio P25).
 *
 * Verified MT6757CD MMIO windows & IRQs (pro7s-stock-boot-dtb.dts):
 *   - TOPCKGEN     : 0x10000000 (0x2000) — CLK_CFG_1 TOP_MUX_VDEC
 *   - INFRACFG_AO  : 0x10001000 (0x1000) — INFRA_TOPAXI_PROT_EN/STA1
 *   - SCPSYS / SPM : 0x10006000 (0x1000) — SYS_VDE (0x300) & SYS_DIS (0x30C)
 *   - MMSYS_CONFIG : 0x14000000 (0x1000) — CG0 bit 0 (SMI_COMMON)
 *   - VDEC_GCON    : 0x16000000 (0x10000) — INVERSE clock gates (0x0/0x4/0x8/0xC)
 *   - SMI_LARB1    : 0x16010000 (0x10000) — 7 VDEC DMA ports PA-bypass (0x380..0x398)
 *   - VDEC Core    : 0x16020000 (0x10000) — MISC[0xA4] IRQ (SPI 219 / GIC INTID 251)
 *
 * Boot-arguments (safety-first defaults):
 *   meizu_vdec=0|1        (default 0: ZERO MMIO reads/writes, ZERO ml_io_map,
 *                          ZERO /dev/meizu-vdec node, ZERO overhead on QEMU/vayu!)
 *   meizu_vdec_buf=<pa>   (optional 32-byte aligned contiguous DMA pool PA)
 *   meizu_vdec_buf_sz=<n> (optional DMA pool size in bytes, default 64 MiB if buf set)
 *
 * Character device (created ONLY when meizu_vdec=1):
 *   /dev/meizu-vdec (mode 0660, root:wheel)
 *
 * Sysctl telemetry (under existing `kern.meizu` owned by mtk_pro7_registry.c):
 *   kern.meizu.vdec (read-only string)
 *
 * Target ISA: ARMv8.0-A Cortex-A53 (`-mcpu=cortex-a53 -mno-outline-atomics`,
 *             0 PAN, 0 LSE). Uses XNU `delay((int)us)` only.
 */

#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/ioctl.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_pro7_vdec_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);

/* `kern.meizu` node is owned by bsd/dev/mtk_pro7_registry.c — declare only! */
SYSCTL_DECL(_kern_meizu);

static LCK_GRP_DECLARE(pro7_vdec_lck_grp, "meizu-pro7-vdec");
static LCK_MTX_DECLARE(pro7_vdec_lock, &pro7_vdec_lck_grp);

#define PRO7_VDEC_DEFAULT_POOL_SIZE (64u * 1024u * 1024u) /* 64 MiB for 16 FHD/4K slots */

typedef struct {
	bool            inited;
	bool            mapped;
	uint32_t        boot_enable;     /* meizu_vdec=0|1 (default 0!) */
	uint64_t        boot_pool_pa;
	uint64_t        boot_pool_size;
	vm_offset_t     va[MTK_VDEC_REG_COUNT];
	uint32_t        size[MTK_VDEC_REG_COUNT];
	int             cdev_major;
	void           *devfs_node;
	uint32_t        open_count;
	mtk_vdec_ctx_t  logic;
} mtk_pro7_vdec_dev_t;

static mtk_pro7_vdec_dev_t g_vdec;

/* =========================================================================
 * 1. ARMv8.0 Cortex-A53 MMIO & Delay HAL Callbacks
 * ========================================================================= */

static uint32_t
pro7_vdec_hal_rd32(void *opaque, mtk_vdec_region_t reg, uint32_t off)
{
	mtk_pro7_vdec_dev_t *dev = (mtk_pro7_vdec_dev_t *)opaque;
	uint32_t val;

	/* Hard double-enforced gate: ZERO MMIO reads when meizu_vdec == 0 */
	if (dev == NULL || !dev->mapped || dev->boot_enable == 0u ||
	    (unsigned)reg >= (unsigned)MTK_VDEC_REG_COUNT ||
	    dev->va[reg] == 0u || (off + 4u) > dev->size[reg]) {
		return 0u;
	}
	val = *(volatile uint32_t *)(dev->va[reg] + off);
	__asm__ volatile ("dsb ld" ::: "memory");
	return val;
}

static void
pro7_vdec_hal_wr32(void *opaque, mtk_vdec_region_t reg, uint32_t off, uint32_t val)
{
	mtk_pro7_vdec_dev_t *dev = (mtk_pro7_vdec_dev_t *)opaque;

	/* Hard double-enforced gate: ZERO MMIO writes when meizu_vdec == 0 */
	if (dev == NULL || !dev->mapped || dev->boot_enable == 0u ||
	    (unsigned)reg >= (unsigned)MTK_VDEC_REG_COUNT ||
	    dev->va[reg] == 0u || (off + 4u) > dev->size[reg]) {
		return;
	}
	__asm__ volatile ("dsb st" ::: "memory");
	*(volatile uint32_t *)(dev->va[reg] + off) = val;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
pro7_vdec_hal_udelay(void *opaque, uint32_t us)
{
	(void)opaque;
	if (us > 1000000u) {
		us = 1000000u;
	}
	delay((int)us);
}

static int
pro7_vdec_err_to_errno(mtk_vdec_err_t rc)
{
	switch (rc) {
	case MTK_VDEC_OK:              return 0;
	case MTK_VDEC_ERR_INVAL:       return EINVAL;
	case MTK_VDEC_ERR_DISABLED:    return EPERM;
	case MTK_VDEC_ERR_NOT_POWERED: return ENXIO;
	case MTK_VDEC_ERR_BUSY:        return EBUSY;
	case MTK_VDEC_ERR_TIMEOUT:
	case MTK_VDEC_ERR_TIMEOUT_PWR:
	case MTK_VDEC_ERR_TIMEOUT_SRAM:
	case MTK_VDEC_ERR_TIMEOUT_CG:
	case MTK_VDEC_ERR_TIMEOUT_LARB:return ETIMEDOUT;
	case MTK_VDEC_ERR_NO_SLOT:     return ENOSPC;
	case MTK_VDEC_ERR_BOUNDS:      return ERANGE;
	case MTK_VDEC_ERR_PARSE:       return EINVAL;
	case MTK_VDEC_ERR_NO_SESSION:  return ENOENT;
	case MTK_VDEC_ERR_HW_FAULT:    return EIO;
	default:                       return EIO;
	}
}

/* =========================================================================
 * 2. Character Device Operations (/dev/meizu-vdec — only when meizu_vdec=1)
 * ========================================================================= */

static int
pro7_vdec_open(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev;
	(void)flags;
	(void)devtype;
	(void)p;

	lck_mtx_lock(&pro7_vdec_lock);
	if (!g_vdec.inited || !g_vdec.mapped || g_vdec.boot_enable == 0u) {
		lck_mtx_unlock(&pro7_vdec_lock);
		return ENXIO;
	}
	g_vdec.open_count++;
	lck_mtx_unlock(&pro7_vdec_lock);
	return 0;
}

static int
pro7_vdec_close(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev;
	(void)flags;
	(void)devtype;
	(void)p;

	lck_mtx_lock(&pro7_vdec_lock);
	if (g_vdec.open_count > 0u) {
		g_vdec.open_count--;
	}
	if (g_vdec.open_count == 0u && g_vdec.mapped && g_vdec.boot_enable != 0u) {
		mtk_vdec_quiesce(&g_vdec.logic);
	}
	lck_mtx_unlock(&pro7_vdec_lock);
	return 0;
}

static int
pro7_vdec_ioctl(dev_t dev, u_long cmd, caddr_t data, int fflag, struct proc *p)
{
	mtk_vdec_err_t rc = MTK_VDEC_OK;

	(void)dev;
	(void)fflag;
	(void)p;

	if (data == NULL) {
		return EINVAL;
	}

	lck_mtx_lock(&pro7_vdec_lock);
	if (!g_vdec.inited || !g_vdec.mapped || g_vdec.boot_enable == 0u) {
		lck_mtx_unlock(&pro7_vdec_lock);
		return EPERM;
	}

	switch (cmd) {
	case MEIZU_VDEC_IOC_GET_CAPS:
		mtk_vdec_fill_caps(&g_vdec.logic, (meizu_vdec_caps_t *)(void *)data);
		rc = MTK_VDEC_OK;
		break;

	case MEIZU_VDEC_IOC_CREATE_SESSION:
		rc = mtk_vdec_create_session(&g_vdec.logic,
		                             (meizu_vdec_session_cfg_t *)(void *)data);
		break;

	case MEIZU_VDEC_IOC_DESTROY_SESSION: {
		uint32_t sid = *(const uint32_t *)(const void *)data;
		rc = mtk_vdec_destroy_session(&g_vdec.logic, sid);
		break;
	}

	case MEIZU_VDEC_IOC_DECODE_FRAME:
		rc = mtk_vdec_decode_frame(&g_vdec.logic,
		                           (meizu_vdec_decode_req_t *)(void *)data);
		break;

	case MEIZU_VDEC_IOC_FLUSH: {
		uint32_t sid = *(const uint32_t *)(const void *)data;
		rc = mtk_vdec_flush_session(&g_vdec.logic, sid);
		break;
	}

	case MEIZU_VDEC_IOC_WAIT_ISR: {
		meizu_vdec_wait_isr_t *w = (meizu_vdec_wait_isr_t *)(void *)data;
		if (mtk_vdec_find_session(&g_vdec.logic, w->session_id) == NULL) {
			rc = MTK_VDEC_ERR_NO_SESSION;
		} else {
			rc = mtk_vdec_wait_isr(&g_vdec.logic, w->timeout_ms, w);
		}
		break;
	}

	case MEIZU_VDEC_IOC_GET_STATS:
		mtk_vdec_fill_stats(&g_vdec.logic, (meizu_vdec_stats_t *)(void *)data);
		rc = MTK_VDEC_OK;
		break;

	default:
		lck_mtx_unlock(&pro7_vdec_lock);
		return ENOTTY;
	}

	lck_mtx_unlock(&pro7_vdec_lock);
	return pro7_vdec_err_to_errno(rc);
}

static const struct cdevsw pro7_vdec_cdevsw = {
	.d_open       = pro7_vdec_open,
	.d_close      = pro7_vdec_close,
	.d_read       = eno_rdwrt,
	.d_write      = eno_rdwrt,
	.d_ioctl      = pro7_vdec_ioctl,
	.d_stop       = eno_stop,
	.d_reset      = eno_reset,
	.d_ttys       = NULL,
	.d_select     = eno_select,
	.d_mmap       = eno_mmap,
	.d_strategy   = eno_strat,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type       = 0
};

/* =========================================================================
 * 3. Public Kernel Lifecycle & GIC SPI 219 (INTID 251) IRQ Entry Point
 * ========================================================================= */

void
mtk_pro7_vdec_irq_handler(void)
{
	if (!g_vdec.mapped || g_vdec.boot_enable == 0u) {
		return;
	}
	(void)mtk_vdec_handle_isr(&g_vdec.logic);
}

int
mtk_pro7_vdec_init(void)
{
	uint32_t enable = 0u;
	uint64_t pool_pa = 0ULL;
	uint64_t pool_sz = 0ULL;
	mtk_vdec_hal_t hal;
	mtk_vdec_err_t rc;

	lck_mtx_lock(&pro7_vdec_lock);
	if (g_vdec.inited) {
		int ret = g_vdec.mapped ? 0 : 0;
		lck_mtx_unlock(&pro7_vdec_lock);
		return ret;
	}

	(void)PE_parse_boot_argn("meizu_vdec", &enable, sizeof(enable));
	(void)PE_parse_boot_argn("meizu_vdec_buf", &pool_pa, sizeof(pool_pa));
	(void)PE_parse_boot_argn("meizu_vdec_buf_sz", &pool_sz, sizeof(pool_sz));

	bzero(&g_vdec, sizeof(g_vdec));
	g_vdec.boot_enable = (enable != 0u) ? 1u : 0u;
	g_vdec.cdev_major  = -1;
	g_vdec.inited      = true;

	/*
	 * STRICT SAFETY GATE: default meizu_vdec=0 ->
	 * ZERO ml_io_map(), ZERO MMIO reads/writes, ZERO /dev/meizu-vdec node,
	 * ZERO runtime overhead on QEMU or non-MTK platforms (vayu)!
	 */
	if (g_vdec.boot_enable == 0u) {
		(void)mtk_vdec_ctx_init(&g_vdec.logic, NULL, false, 0ULL, 0ULL,
		                        MTK_VDEC_DEFAULT_POLLS);
		lck_mtx_unlock(&pro7_vdec_lock);
		return 0;
	}

	if (pool_pa != 0ULL && pool_sz == 0ULL) {
		pool_sz = PRO7_VDEC_DEFAULT_POOL_SIZE;
	}
	g_vdec.boot_pool_pa   = pool_pa;
	g_vdec.boot_pool_size = pool_sz;

	g_vdec.size[MTK_VDEC_REG_TOPCKGEN]  = MT6757_VDEC_TOPCKGEN_SIZE;
	g_vdec.size[MTK_VDEC_REG_INFRACFG]  = MT6757_VDEC_INFRACFG_SIZE;
	g_vdec.size[MTK_VDEC_REG_SCPSYS]    = MT6757_VDEC_SCPSYS_SIZE;
	g_vdec.size[MTK_VDEC_REG_MMSYS]     = MT6757_VDEC_MMSYS_SIZE;
	g_vdec.size[MTK_VDEC_REG_GCON]      = MT6757_VDEC_GCON_SIZE;
	g_vdec.size[MTK_VDEC_REG_SMI_LARB1] = MT6757_VDEC_SMI_LARB1_SIZE;
	g_vdec.size[MTK_VDEC_REG_CORE]      = MT6757_VDEC_CORE_SIZE;

	g_vdec.va[MTK_VDEC_REG_TOPCKGEN]  = ml_io_map((vm_offset_t)MT6757_VDEC_TOPCKGEN_PA,
	                                              MT6757_VDEC_TOPCKGEN_SIZE);
	g_vdec.va[MTK_VDEC_REG_INFRACFG]  = ml_io_map((vm_offset_t)MT6757_VDEC_INFRACFG_PA,
	                                              MT6757_VDEC_INFRACFG_SIZE);
	g_vdec.va[MTK_VDEC_REG_SCPSYS]    = ml_io_map((vm_offset_t)MT6757_VDEC_SCPSYS_PA,
	                                              MT6757_VDEC_SCPSYS_SIZE);
	g_vdec.va[MTK_VDEC_REG_MMSYS]     = ml_io_map((vm_offset_t)MT6757_VDEC_MMSYS_PA,
	                                              MT6757_VDEC_MMSYS_SIZE);
	g_vdec.va[MTK_VDEC_REG_GCON]      = ml_io_map((vm_offset_t)MT6757_VDEC_GCON_PA,
	                                              MT6757_VDEC_GCON_SIZE);
	g_vdec.va[MTK_VDEC_REG_SMI_LARB1] = ml_io_map((vm_offset_t)MT6757_VDEC_SMI_LARB1_PA,
	                                              MT6757_VDEC_SMI_LARB1_SIZE);
	g_vdec.va[MTK_VDEC_REG_CORE]      = ml_io_map((vm_offset_t)MT6757_VDEC_BASE_PA,
	                                              MT6757_VDEC_CORE_SIZE);

	for (unsigned i = 0u; i < (unsigned)MTK_VDEC_REG_COUNT; i++) {
		if (g_vdec.va[i] == 0u) {
			printf("meizu-pro7-vdec: ml_io_map failed for region %u\n", i);
			lck_mtx_unlock(&pro7_vdec_lock);
			return ENOMEM;
		}
	}

	g_vdec.mapped = true;
	hal.opaque    = &g_vdec;
	hal.rd32      = pro7_vdec_hal_rd32;
	hal.wr32      = pro7_vdec_hal_wr32;
	hal.udelay    = pro7_vdec_hal_udelay;

	rc = mtk_vdec_ctx_init(&g_vdec.logic, &hal, true,
	                       g_vdec.boot_pool_pa, g_vdec.boot_pool_size,
	                       MTK_VDEC_DEFAULT_POLLS);
	if (rc != MTK_VDEC_OK) {
		printf("meizu-pro7-vdec: ctx init failed rc=%d\n", (int)rc);
		lck_mtx_unlock(&pro7_vdec_lock);
		return pro7_vdec_err_to_errno(rc);
	}

	g_vdec.cdev_major = cdevsw_add(-1, &pro7_vdec_cdevsw);
	if (g_vdec.cdev_major < 0) {
		printf("meizu-pro7-vdec: cdevsw_add failed\n");
		lck_mtx_unlock(&pro7_vdec_lock);
		return ENXIO;
	}
	g_vdec.devfs_node = devfs_make_node(makedev(g_vdec.cdev_major, 0),
	                                    DEVFS_CHAR, UID_ROOT, GID_WHEEL,
	                                    0660, "meizu-vdec");

	printf("meizu-pro7-vdec: MT6757CD VDEC online (/dev/meizu-vdec, IRQ GIC=%u, "
	       "LARB1=%u ports PA-bypass, pool=0x%llx+%llu)\n",
	       MT6757_VDEC_IRQ_GIC, MT6757_SMI_LARB1_PORT_COUNT,
	       (unsigned long long)g_vdec.boot_pool_pa,
	       (unsigned long long)g_vdec.boot_pool_size);

	lck_mtx_unlock(&pro7_vdec_lock);
	return 0;
}

void
mtk_pro7_vdec_quiesce(void)
{
	lck_mtx_lock(&pro7_vdec_lock);
	if (g_vdec.inited && g_vdec.mapped && g_vdec.boot_enable != 0u) {
		mtk_vdec_quiesce(&g_vdec.logic);
	}
	lck_mtx_unlock(&pro7_vdec_lock);
}

/* =========================================================================
 * 4. Read-Only Sysctl: `kern.meizu.vdec`
 * ========================================================================= */

static int
mtk_pro7_vdec_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[384];
	meizu_vdec_stats_t st;

	bzero(&st, sizeof(st));
	lck_mtx_lock(&pro7_vdec_lock);
	if (!g_vdec.inited || g_vdec.boot_enable == 0u || !g_vdec.mapped) {
		snprintf(buf, sizeof(buf),
		         "enabled=0 mapped=0 devfs=none state=inert irq_gic=%u",
		         MT6757_VDEC_IRQ_GIC);
		lck_mtx_unlock(&pro7_vdec_lock);
		return SYSCTL_OUT(req, buf, strlen(buf) + 1u);
	}

	mtk_vdec_fill_stats(&g_vdec.logic, &st);
	snprintf(buf, sizeof(buf),
	         "enabled=1 mapped=1 dev=/dev/meizu-vdec state=%u pwr_on=%u pwr_off=%u "
	         "sess=%u dpb=%u/%u dec=%u fail=%u irq=%u spur=%u to=%u rec=%u "
	         "rd=%u wr=%u blk=%u err=%d",
	         st.hw_state, st.power_on_count, st.power_off_count,
	         st.active_sessions, st.active_dpb_slots, MTK_VDEC_DPB_MAX_SLOTS,
	         st.frames_decoded, st.frames_failed, st.irq_count,
	         st.spurious_irq_count, st.timeout_count, st.reset_recoveries,
	         st.read_count, st.write_count, st.blocked_ops, st.last_err);
	lck_mtx_unlock(&pro7_vdec_lock);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1u);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, vdec,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, mtk_pro7_vdec_sysctl, "A",
            "Meizu PRO 7 MT6757CD VDEC hardware video decoder telemetry");

/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_venc.c — XNU-8796 bsd/dev/ Hardware H.264 Video Encoder (VENC)
 * Kernel Driver for Meizu PRO 7 (MT6757CD / Helio P25).
 *
 * Serves both iOS Screen Recording (replayd / pro7_screenrec at 540x960 and
 * 1080x1920 @ 30fps) and Camera 1080p30 video recording via `/dev/meizu-venc`.
 *
 * STRICT SAFETY & ZERO-OVERHEAD INVARIANT:
 *   - Gated on boot-arg `meizu_venc=1` (default `0`).
 *   - When `meizu_venc=0` (QEMU, Qualcomm vayu, or PRO 7 without opt-in):
 *       * ZERO `ml_io_map()` calls
 *       * ZERO MMIO reads or writes
 *       * ZERO `cdevsw_add()` / `devfs_make_node()` calls (no `/dev/meizu-venc`)
 *       * ZERO background threads or overhead
 *   - Uses `delay()` ONLY (NEVER `clock_delay_usec()`).
 *   - Target ISA: ARMv8.0-A Cortex-A53 (`-mcpu=cortex-a53 -mno-outline-atomics`,
 *     0 PAN, 0 LSE).
 */

#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/ioctl.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/vnode.h>

#include "mtk_pro7_venc_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);

SYSCTL_DECL(_kern_meizu);

static LCK_GRP_DECLARE(meizu_venc_lck_grp, "meizu-pro7-venc");
static LCK_MTX_DECLARE(meizu_venc_lock, &meizu_venc_lck_grp);

typedef struct {
	uint32_t             boot_enable; /* meizu_venc=0|1 (default 0) */
	bool                 initialized;
	bool                 quiesced;
	vm_offset_t          va[MTK_VENC_REG_COUNT];
	mtk_pro7_venc_mgr_t  mgr;
	int                  cdev_major;
	void                *devfs_node;
	int                  last_status;
} mtk_pro7_venc_dev_t;

static mtk_pro7_venc_dev_t g_venc;

/* =========================================================================
 * 1. Boot-Arg-Gated XNU-8796 MMIO & Delay HAL Callbacks
 * ========================================================================= */

static bool
pro7_venc_hal_rd32(void *opaque, mtk_pro7_venc_region_t region,
    uint32_t offset, uint32_t *val_out)
{
	mtk_pro7_venc_dev_t *dev = (mtk_pro7_venc_dev_t *)opaque;

	if (dev == NULL || val_out == NULL ||
	    dev->boot_enable == 0u || dev->quiesced ||
	    (unsigned)region >= (unsigned)MTK_VENC_REG_COUNT ||
	    dev->va[region] == 0u ||
	    (offset & 3u) != 0u || offset >= MTK_PRO7_VENC_MMIO_SIZE) {
		return false;
	}
	*val_out = *(volatile uint32_t *)(dev->va[region] + offset);
#if defined(__aarch64__)
	__asm__ volatile ("dmb ld" ::: "memory");
#endif
	return true;
}

static bool
pro7_venc_hal_wr32(void *opaque, mtk_pro7_venc_region_t region,
    uint32_t offset, uint32_t val)
{
	mtk_pro7_venc_dev_t *dev = (mtk_pro7_venc_dev_t *)opaque;

	if (dev == NULL ||
	    dev->boot_enable == 0u || dev->quiesced ||
	    (unsigned)region >= (unsigned)MTK_VENC_REG_COUNT ||
	    dev->va[region] == 0u ||
	    (offset & 3u) != 0u || offset >= MTK_PRO7_VENC_MMIO_SIZE) {
		return false;
	}
#if defined(__aarch64__)
	__asm__ volatile ("dsb st" ::: "memory");
#endif
	*(volatile uint32_t *)(dev->va[region] + offset) = val;
#if defined(__aarch64__)
	__asm__ volatile ("dsb sy" ::: "memory");
#endif
	return true;
}

static void
pro7_venc_hal_udelay(__unused void *opaque, uint32_t usec)
{
	/* Strictly delay() only — NEVER clock_delay_usec(). */
	while (usec > 100000u) {
		delay(100000);
		usec -= 100000u;
	}
	if (usec > 0u) {
		delay((int)usec);
	}
}

static int
pro7_venc_status_to_errno(mtk_venc_status_t st)
{
	switch (st) {
	case MTK_VENC_OK:           return 0;
	case MTK_VENC_ERR_DISABLED: return EPERM;
	case MTK_VENC_ERR_INVAL:    return EINVAL;
	case MTK_VENC_ERR_NOMEM:    return ENOMEM;
	case MTK_VENC_ERR_BUSY:     return EBUSY;
	case MTK_VENC_ERR_TIMEOUT:  return ETIMEDOUT;
	case MTK_VENC_ERR_IO:       return EIO;
	case MTK_VENC_ERR_STATE:    return ENXIO;
	case MTK_VENC_ERR_OVERFLOW: return ENOSPC;
	case MTK_VENC_ERR_NOSESS:   return ENOENT;
	default:                    return EIO;
	}
}

/* =========================================================================
 * 2. Character Device Operations (/dev/meizu-venc, ONLY when meizu_venc=1)
 * ========================================================================= */

static int
pro7_venc_open(__unused dev_t dev, __unused int flags, __unused int devtype,
    __unused struct proc *p)
{
	int err = 0;

	lck_mtx_lock(&meizu_venc_lock);
	if (g_venc.boot_enable == 0u || g_venc.quiesced) {
		err = ENXIO;
	}
	lck_mtx_unlock(&meizu_venc_lock);
	return err;
}

static int
pro7_venc_close(__unused dev_t dev, __unused int flags, __unused int devtype,
    __unused struct proc *p)
{
	return 0;
}

static int
pro7_venc_ioctl(__unused dev_t dev, u_long cmd, caddr_t data,
    __unused int fflag, __unused struct proc *p)
{
	mtk_venc_status_t st;
	int err = 0;

	if (data == NULL) {
		return EINVAL;
	}

	lck_mtx_lock(&meizu_venc_lock);
	if (g_venc.boot_enable == 0u || g_venc.quiesced) {
		lck_mtx_unlock(&meizu_venc_lock);
		return ENXIO;
	}

	switch (cmd) {
	case MEIZU_VENC_IOC_GET_CAPS:
		mtk_pro7_venc_mgr_get_caps(&g_venc.mgr,
		    (meizu_venc_caps_t *)(void *)data);
		st = MTK_VENC_OK;
		break;

	case MEIZU_VENC_IOC_CREATE_SESSION:
		st = mtk_pro7_venc_mgr_create_session(&g_venc.mgr,
		    (meizu_venc_session_cfg_t *)(void *)data);
		break;

	case MEIZU_VENC_IOC_DESTROY_SESSION: {
		uint32_t sid = *(const uint32_t *)(const void *)data;
		st = mtk_pro7_venc_mgr_destroy_session(&g_venc.mgr, sid);
		break;
	}

	case MEIZU_VENC_IOC_GET_HEADERS:
		st = mtk_pro7_venc_mgr_get_headers(&g_venc.mgr,
		    (meizu_venc_headers_t *)(void *)data);
		break;

	case MEIZU_VENC_IOC_ENCODE_FRAME:
		st = mtk_pro7_venc_mgr_encode_frame(&g_venc.mgr,
		    (meizu_venc_encode_req_t *)(void *)data);
		break;

	case MEIZU_VENC_IOC_REQUEST_IDR: {
		uint32_t sid = *(const uint32_t *)(const void *)data;
		st = mtk_pro7_venc_mgr_request_idr(&g_venc.mgr, sid);
		break;
	}

	case MEIZU_VENC_IOC_GET_STATS:
		st = mtk_pro7_venc_mgr_get_stats(&g_venc.mgr,
		    (meizu_venc_stats_t *)(void *)data);
		break;

	default:
		lck_mtx_unlock(&meizu_venc_lock);
		return ENOTTY;
	}

	g_venc.last_status = (int)st;
	err = pro7_venc_status_to_errno(st);
	lck_mtx_unlock(&meizu_venc_lock);
	return err;
}

static const struct cdevsw pro7_venc_cdevsw = {
	.d_open       = pro7_venc_open,
	.d_close      = pro7_venc_close,
	.d_read       = eno_rdwrt,
	.d_write      = eno_rdwrt,
	.d_ioctl      = pro7_venc_ioctl,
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
 * 3. Read-Only Sysctl Telemetry: `sysctl kern.meizu.venc`
 * ========================================================================= */

static int
sysctl_meizu_venc_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[256];

	lck_mtx_lock(&meizu_venc_lock);
	snprintf(buf, sizeof(buf),
	    "enabled=%u quiesced=%u pwr=%u sessions=%u frames=%u "
	    "timeouts=%u overflows=%u resets=%u pwr_on=%u pwr_off=%u "
	    "larb3_pa=%u blocked_mmio=%u last_irq=0x%02x status=%d",
	    g_venc.boot_enable,
	    g_venc.quiesced ? 1u : 0u,
	    (unsigned)g_venc.mgr.hw.power_state,
	    g_venc.mgr.active_sessions,
	    g_venc.mgr.hw.hw_frames_done,
	    g_venc.mgr.hw.timeout_count,
	    g_venc.mgr.hw.overflow_count,
	    g_venc.mgr.hw.soft_reset_count,
	    g_venc.mgr.hw.power_on_count,
	    g_venc.mgr.hw.power_off_count,
	    g_venc.mgr.hw.larb3_pa_bypass_ok ? 1u : 0u,
	    g_venc.mgr.hw.blocked_mmio_ops,
	    g_venc.mgr.hw.last_irq_status,
	    g_venc.last_status);
	lck_mtx_unlock(&meizu_venc_lock);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1u);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, venc,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_meizu_venc_status, "A",
    "Meizu PRO 7 MT6757CD hardware H.264 VENC encoder status");

/* =========================================================================
 * 4. Public Kernel Entry Points
 * ========================================================================= */

int  mtk_pro7_venc_init(void);
void mtk_pro7_venc_quiesce(void);

int
mtk_pro7_venc_init(void)
{
	uint32_t enable = 0u;

	(void)PE_parse_boot_argn("meizu_venc", &enable, sizeof(enable));

	lck_mtx_lock(&meizu_venc_lock);
	if (g_venc.initialized) {
		lck_mtx_unlock(&meizu_venc_lock);
		return 0;
	}

	memset(&g_venc, 0, sizeof(g_venc));
	g_venc.cdev_major = -1;
	g_venc.boot_enable = (enable != 0u) ? 1u : 0u;

	/*
	 * STRICT ZERO-OVERHEAD DEFAULT (meizu_venc=0):
	 *   - 0 ml_io_map() calls
	 *   - 0 MMIO reads/writes
	 *   - 0 cdevsw / devfs nodes
	 */
	if (g_venc.boot_enable == 0u) {
		mtk_pro7_venc_mgr_init(&g_venc.mgr, false, NULL);
		g_venc.initialized = true;
		g_venc.last_status = (int)MTK_VENC_OK;
		lck_mtx_unlock(&meizu_venc_lock);
		return 0;
	}

	/* Map verified MT6757CD MMIO windows [pro7s-stock-boot-dtb.dts] */
	g_venc.va[MTK_VENC_REG_TOPCKGEN]    = ml_io_map((vm_offset_t)MTK_PRO7_TOPCKGEN_PA,    MTK_PRO7_VENC_MMIO_SIZE);
	g_venc.va[MTK_VENC_REG_INFRACFG_AO] = ml_io_map((vm_offset_t)MTK_PRO7_INFRACFG_AO_PA, MTK_PRO7_VENC_MMIO_SIZE);
	g_venc.va[MTK_VENC_REG_SPM]         = ml_io_map((vm_offset_t)MTK_PRO7_SPM_PA,         MTK_PRO7_VENC_MMIO_SIZE);
	g_venc.va[MTK_VENC_REG_MMSYS]       = ml_io_map((vm_offset_t)MTK_PRO7_MMSYS_PA,       MTK_PRO7_VENC_MMIO_SIZE);
	g_venc.va[MTK_VENC_REG_VENC_GCON]   = ml_io_map((vm_offset_t)MTK_PRO7_VENC_GCON_PA,   MTK_PRO7_VENC_MMIO_SIZE);
	g_venc.va[MTK_VENC_REG_SMI_LARB3]   = ml_io_map((vm_offset_t)MTK_PRO7_SMI_LARB3_PA,   MTK_PRO7_VENC_MMIO_SIZE);
	g_venc.va[MTK_VENC_REG_VENC]        = ml_io_map((vm_offset_t)MTK_PRO7_VENC_PA,        MTK_PRO7_VENC_MMIO_SIZE);

	for (uint32_t i = 0u; i < (uint32_t)MTK_VENC_REG_COUNT; i++) {
		if (g_venc.va[i] == 0u) {
			g_venc.boot_enable = 0u;
			mtk_pro7_venc_mgr_init(&g_venc.mgr, false, NULL);
			g_venc.initialized = true;
			g_venc.last_status = (int)MTK_VENC_ERR_NOMEM;
			lck_mtx_unlock(&meizu_venc_lock);
			printf("meizu_pro7_venc: ml_io_map failed on region %u\n", i);
			return ENOMEM;
		}
	}

	mtk_pro7_venc_hal_t hal = {
		.opaque = &g_venc,
		.rd32   = pro7_venc_hal_rd32,
		.wr32   = pro7_venc_hal_wr32,
		.udelay = pro7_venc_hal_udelay
	};
	mtk_pro7_venc_mgr_init(&g_venc.mgr, true, &hal);

	/* Create /dev/meizu-venc STRICTLY when meizu_venc=1 */
	g_venc.cdev_major = cdevsw_add(-1, &pro7_venc_cdevsw);
	if (g_venc.cdev_major < 0) {
		g_venc.boot_enable = 0u;
		g_venc.mgr.hw.hw_enabled = false;
		g_venc.initialized = true;
		g_venc.last_status = (int)MTK_VENC_ERR_IO;
		lck_mtx_unlock(&meizu_venc_lock);
		printf("meizu_pro7_venc: cdevsw_add failed\n");
		return EIO;
	}

	g_venc.devfs_node = devfs_make_node(makedev(g_venc.cdev_major, 0),
	    DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "meizu-venc");
	if (g_venc.devfs_node == NULL) {
		g_venc.boot_enable = 0u;
		g_venc.mgr.hw.hw_enabled = false;
		g_venc.initialized = true;
		g_venc.last_status = (int)MTK_VENC_ERR_NOMEM;
		lck_mtx_unlock(&meizu_venc_lock);
		printf("meizu_pro7_venc: devfs_make_node failed\n");
		return ENOMEM;
	}

	g_venc.initialized = true;
	g_venc.last_status = (int)MTK_VENC_OK;
	lck_mtx_unlock(&meizu_venc_lock);

	printf("meizu_pro7_venc: online at /dev/meizu-venc (VENC=0x%08x IRQ=%u, lazy MTCMOS)\n",
	    (uint32_t)MTK_PRO7_VENC_PA, MTK_PRO7_VENC_GIC_INTID);
	return 0;
}

void
mtk_pro7_venc_quiesce(void)
{
	lck_mtx_lock(&meizu_venc_lock);
	if (!g_venc.initialized || g_venc.boot_enable == 0u || g_venc.quiesced) {
		lck_mtx_unlock(&meizu_venc_lock);
		return;
	}
	(void)mtk_pro7_venc_mgr_quiesce(&g_venc.mgr);
	g_venc.quiesced = true;
	lck_mtx_unlock(&meizu_venc_lock);
}

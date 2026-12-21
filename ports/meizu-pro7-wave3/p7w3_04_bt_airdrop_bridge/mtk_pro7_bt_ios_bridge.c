/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_bt_ios_bridge.c — XNU-8796 bsd/dev/ MediaTek CONSYS_6757
 * (Meizu PRO 7 / MT6757CD + MT6625L) Bluetooth BTIF/STP/WMT -> iOS 16.5
 * bluetoothd + AirDrop BLE Continuity Kernel Bridge.
 *
 * Boot-arguments (STRICT SAFETY DEFAULTS):
 *   meizu_connsys_bt=0|1|2     0 (default): inert — ZERO MMIO, ZERO /dev/ nodes,
 *                                ZERO /dev/vayu-bt conflicts.
 *                              1: read-only CONSYS/SCPSYS/INFRA/BTIF probe (0 writes).
 *                              2: opt-in active SYS_CONN + TOPAXI[13|14] + BTIF/AP_DMA CG
 *                                 + WMT FUNC_ON(BT=0) + /dev/meizu-bt + optional
 *                                 /dev/vayu-bt dispatch hook.
 *   meizu_bt_stp_ch=0|2        Selects STP BT wire channel (0 = MT6757 BT_TASK_INDX default,
 *                              2 = legacy STP BT type 0x02).
 *   meizu_bt_vayu_alias=0|1    Default 0; when 1 (and meizu_connsys_bt=2), also creates
 *                              a /dev/vayu-bt devfs alias pointing at this bridge.
 *   meizu_bt_kctl=0|1          Default 0; when 1 (and meizu_connsys_bt=2), registers
 *                              com.apple.uart.sk.bluetooth PF_SYSTEM stream control.
 *
 * Sysctl telemetry:
 *   kern.meizu.bt_status       Summary string (under SYSCTL_DECL(_kern_meizu))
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
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/select.h>
#include <sys/sys_domain.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/termios.h>
#include <sys/ttycom.h>
#include <sys/uio.h>
#include <sys/vnode.h>

#include "mtk_pro7_bt_ios_bridge_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);

SYSCTL_DECL(_kern_meizu);

static LCK_GRP_DECLARE(meizu_bt_lck_grp, "meizu-pro7-bt");
static LCK_MTX_DECLARE(meizu_bt_lock, &meizu_bt_lck_grp);

typedef struct meizu_pro7_bt_dev {
	uint32_t             boot_mode;       /* meizu_connsys_bt=0|1|2 */
	uint32_t             stp_channel;     /* meizu_bt_stp_ch=0|2 */
	uint32_t             vayu_alias_opt;  /* meizu_bt_vayu_alias=0|1 */
	uint32_t             kctl_opt;        /* meizu_bt_kctl=0|1 */
	bool                 initialized;
	bool                 dev_ready;
	bool                 vayu_alias_ready;
	bool                 kctl_connected;
	int                  cdev_major;
	void                *dev_node;
	void                *vayu_alias_node;
	kern_ctl_ref         kctl_ref;
	u_int32_t            kctl_unit;
	struct selinfo       sel_rd;
	struct selinfo       sel_wr;
	vm_offset_t          va[MTK_PRO7_BT_REG_COUNT];
	mtk_pro7_bt_bridge_t bridge;
	int                  last_err;
	uint8_t              io_scratch[MTK_PRO7_HCI_MAX_PKT];
} meizu_pro7_bt_dev_t;

static meizu_pro7_bt_dev_t g_bt_dev;

/* =========================================================================
 * 1. Boot-Arg-Gated XNU-8796 MMIO HAL (delay() only, NEVER clock_delay_usec)
 * ========================================================================= */

static bool
pro7_bt_hal_rd32(void *opaque, mtk_pro7_bt_region_t reg, uint32_t off, uint32_t *out)
{
	meizu_pro7_bt_dev_t *dev = (meizu_pro7_bt_dev_t *)opaque;
	if (!dev || !out || (unsigned)reg >= (unsigned)MTK_PRO7_BT_REG_COUNT ||
	    dev->va[reg] == 0u || dev->boot_mode < (uint32_t)MTK_PRO7_BT_MODE_PROBE) {
		return false;
	}
	*out = *(volatile uint32_t *)(dev->va[reg] + off);
	__asm__ volatile ("dmb ld" ::: "memory");
	return true;
}

static bool
pro7_bt_hal_wr32(void *opaque, mtk_pro7_bt_region_t reg, uint32_t off, uint32_t val)
{
	meizu_pro7_bt_dev_t *dev = (meizu_pro7_bt_dev_t *)opaque;
	if (!dev || (unsigned)reg >= (unsigned)MTK_PRO7_BT_REG_COUNT ||
	    dev->va[reg] == 0u || dev->boot_mode < (uint32_t)MTK_PRO7_BT_MODE_ACTIVE) {
		return false;
	}
	*(volatile uint32_t *)(dev->va[reg] + off) = val;
	__asm__ volatile ("dsb sy" ::: "memory");
	return true;
}

static bool
pro7_bt_hal_wr8(void *opaque, mtk_pro7_bt_region_t reg, uint32_t off, uint8_t val)
{
	meizu_pro7_bt_dev_t *dev = (meizu_pro7_bt_dev_t *)opaque;
	if (!dev || (unsigned)reg >= (unsigned)MTK_PRO7_BT_REG_COUNT ||
	    dev->va[reg] == 0u || dev->boot_mode < (uint32_t)MTK_PRO7_BT_MODE_ACTIVE) {
		return false;
	}
	*(volatile uint8_t *)(dev->va[reg] + off) = val;
	__asm__ volatile ("dsb sy" ::: "memory");
	return true;
}

static void
pro7_bt_hal_udelay(__unused void *opaque, uint32_t usec)
{
	if (usec > 0u) {
		delay((int)usec);
	}
}

/* =========================================================================
 * 2. Helper: Poll BTIF RX FIFO & Wake kqueue/select/kctl Waiters
 * ========================================================================= */

static void
pro7_bt_drain_btif_rx_locked(meizu_pro7_bt_dev_t *dev)
{
	if (dev->boot_mode < (uint32_t)MTK_PRO7_BT_MODE_ACTIVE ||
	    dev->va[MTK_PRO7_BT_REG_BTIF] == 0u) {
		return;
	}
	for (unsigned i = 0u; i < 256u; i++) {
		uint32_t lsr = 0u;
		if (!pro7_bt_hal_rd32(dev, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_LSR, &lsr) ||
		    (lsr & MTK_PRO7_BTIF_LSR_DR) == 0u) {
			break;
		}
		uint32_t rbr = 0u;
		if (!pro7_bt_hal_rd32(dev, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_RBR, &rbr)) {
			break;
		}
		uint8_t byte = (uint8_t)(rbr & 0xFFu);
		(void)mtk_pro7_bt_feed_stp_rx_bytes(&dev->bridge, &byte, 1u, true);
	}
}

static void
pro7_bt_notify_waiters_locked(meizu_pro7_bt_dev_t *dev)
{
	uint32_t pmask = mtk_pro7_bt_poll_mask(&dev->bridge);
	if ((pmask & MTK_PRO7_BT_POLL_READABLE) != 0u) {
		selwakeup(&dev->sel_rd);
	}
	if ((pmask & MTK_PRO7_BT_POLL_WRITABLE) != 0u) {
		selwakeup(&dev->sel_wr);
	}
}

static void
pro7_bt_deliver_kctl_locked(meizu_pro7_bt_dev_t *dev)
{
	if (!dev->kctl_connected || dev->kctl_ref == NULL) {
		return;
	}
	while (mtk_pro7_ring_used(&dev->bridge.rx_ring) > 0u) {
		size_t n = mtk_pro7_ring_pop(&dev->bridge.rx_ring, dev->io_scratch,
		                             sizeof(dev->io_scratch));
		if (n == 0u) {
			break;
		}
		(void)ctl_enqueuedata(dev->kctl_ref, dev->kctl_unit, dev->io_scratch, n, 0);
	}
}

/* =========================================================================
 * 3. /dev/meizu-bt Character Device (cdevsw + select/poll/kqueue)
 * ========================================================================= */

static int
meizu_bt_cdev_open(__unused dev_t dev, __unused int flags, __unused int type,
                   __unused struct proc *p)
{
	lck_mtx_lock(&meizu_bt_lock);
	bool ok = (g_bt_dev.boot_mode >= (uint32_t)MTK_PRO7_BT_MODE_ACTIVE && g_bt_dev.dev_ready);
	lck_mtx_unlock(&meizu_bt_lock);
	return ok ? 0 : ENXIO;
}

static int
meizu_bt_cdev_close(__unused dev_t dev, __unused int flags, __unused int type,
                    __unused struct proc *p)
{
	return 0;
}

static int
meizu_bt_cdev_read(__unused dev_t dev, struct uio *uio, int ioflag)
{
	user_ssize_t resid = uio_resid(uio);
	if (resid <= 0) {
		return 0;
	}
	size_t want = (size_t)resid;
	if (want > sizeof(g_bt_dev.io_scratch)) {
		want = sizeof(g_bt_dev.io_scratch);
	}

	lck_mtx_lock(&meizu_bt_lock);
	pro7_bt_drain_btif_rx_locked(&g_bt_dev);
	size_t got = mtk_pro7_ring_pop(&g_bt_dev.bridge.rx_ring, g_bt_dev.io_scratch, want);
	lck_mtx_unlock(&meizu_bt_lock);

	if (got == 0u) {
		return (ioflag & IO_NDELAY) ? EAGAIN : 0;
	}
	return uiomove((caddr_t)g_bt_dev.io_scratch, (int)got, uio);
}

static int
meizu_bt_cdev_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	user_ssize_t resid = uio_resid(uio);
	if (resid <= 0) {
		return 0;
	}
	size_t chunk = (size_t)resid;
	if (chunk > sizeof(g_bt_dev.io_scratch)) {
		chunk = sizeof(g_bt_dev.io_scratch);
	}

	uint8_t local_buf[MTK_PRO7_HCI_MAX_PKT];
	int err = uiomove((caddr_t)local_buf, (int)chunk, uio);
	if (err != 0) {
		return err;
	}

	lck_mtx_lock(&meizu_bt_lock);
	mtk_pro7_bt_err_t rc = mtk_pro7_bt_host_write_bytes(&g_bt_dev.bridge, local_buf, chunk, true);
	pro7_bt_drain_btif_rx_locked(&g_bt_dev);
	pro7_bt_notify_waiters_locked(&g_bt_dev);
	lck_mtx_unlock(&meizu_bt_lock);

	if (rc == MTK_PRO7_BT_ERR_MALFORMED) {
		return EINVAL;
	}
	if (rc == MTK_PRO7_BT_ERR_FULL) {
		return EAGAIN;
	}
	return 0;
}

static int
meizu_bt_cdev_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flag,
                    __unused struct proc *p)
{
	switch (cmd) {
	case TIOCGETA: {
		struct termios *t = (struct termios *)(void *)data;
		bzero(t, sizeof(*t));
		t->c_cflag = CS8 | CREAD | CLOCAL | HUPCL;
		t->c_ispeed = t->c_ospeed = 3000000;
		return 0;
	}
	case TIOCMGET:
		*(int *)(void *)data = TIOCM_CTS | TIOCM_DSR | TIOCM_CAR | TIOCM_RTS | TIOCM_DTR;
		return 0;
	case FIONREAD: {
		lck_mtx_lock(&meizu_bt_lock);
		pro7_bt_drain_btif_rx_locked(&g_bt_dev);
		*(int *)(void *)data = (int)mtk_pro7_ring_used(&g_bt_dev.bridge.rx_ring);
		lck_mtx_unlock(&meizu_bt_lock);
		return 0;
	}
	case TIOCSETA:
	case TIOCSETAW:
	case TIOCSETAF:
	case TIOCEXCL:
	case TIOCNXCL:
	case TIOCSDTR:
	case TIOCCDTR:
	case TIOCMBIS:
	case TIOCMBIC:
	case TIOCMSET:
	case TIOCFLUSH:
	case FIONBIO:
	case FIOASYNC:
		return 0;
	default:
		return ENOTTY;
	}
}

static int
meizu_bt_cdev_select(__unused dev_t dev, int which, void *wql, struct proc *p)
{
	int ready = 0;

	lck_mtx_lock(&meizu_bt_lock);
	pro7_bt_drain_btif_rx_locked(&g_bt_dev);
	uint32_t mask = mtk_pro7_bt_poll_mask(&g_bt_dev.bridge);
	if (which == FREAD) {
		if ((mask & (MTK_PRO7_BT_POLL_READABLE | MTK_PRO7_BT_POLL_HUP)) != 0u) {
			ready = 1;
		} else {
			selrecord(p, &g_bt_dev.sel_rd, wql);
		}
	} else if (which == FWRITE) {
		if ((mask & (MTK_PRO7_BT_POLL_WRITABLE | MTK_PRO7_BT_POLL_HUP)) != 0u) {
			ready = 1;
		} else {
			selrecord(p, &g_bt_dev.sel_wr, wql);
		}
	}
	lck_mtx_unlock(&meizu_bt_lock);
	return ready;
}

static const struct cdevsw meizu_bt_bridge_cdevsw = {
	.d_open     = meizu_bt_cdev_open,
	.d_close    = meizu_bt_cdev_close,
	.d_read     = meizu_bt_cdev_read,
	.d_write    = meizu_bt_cdev_write,
	.d_ioctl    = meizu_bt_cdev_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = meizu_bt_cdev_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0,
};

/* =========================================================================
 * 4. Optional Kernel Control ("com.apple.uart.sk.bluetooth", opt-in)
 * ========================================================================= */

static errno_t
meizu_bt_kctl_connect(__unused kern_ctl_ref ref, struct sockaddr_ctl *sac, void **unitinfo)
{
	lck_mtx_lock(&meizu_bt_lock);
	g_bt_dev.kctl_unit      = sac->sc_unit;
	g_bt_dev.kctl_connected = true;
	*unitinfo               = &g_bt_dev;
	lck_mtx_unlock(&meizu_bt_lock);
	return 0;
}

static errno_t
meizu_bt_kctl_disconnect(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo)
{
	lck_mtx_lock(&meizu_bt_lock);
	g_bt_dev.kctl_connected = false;
	g_bt_dev.kctl_unit      = 0u;
	lck_mtx_unlock(&meizu_bt_lock);
	return 0;
}

static errno_t
meizu_bt_kctl_send(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo,
                   mbuf_t m, __unused int flags)
{
	uint8_t raw[MTK_PRO7_HCI_MAX_PKT];
	size_t total = mbuf_pkthdr_len(m);

	if (total == 0u || total > sizeof(raw)) {
		mbuf_freem(m);
		return EMSGSIZE;
	}
	if (mbuf_copydata(m, 0, total, raw) != 0) {
		mbuf_freem(m);
		return EIO;
	}
	mbuf_freem(m);

	lck_mtx_lock(&meizu_bt_lock);
	(void)mtk_pro7_bt_host_write_bytes(&g_bt_dev.bridge, raw, total, true);
	pro7_bt_drain_btif_rx_locked(&g_bt_dev);
	pro7_bt_deliver_kctl_locked(&g_bt_dev);
	pro7_bt_notify_waiters_locked(&g_bt_dev);
	lck_mtx_unlock(&meizu_bt_lock);
	return 0;
}

static errno_t
meizu_bt_kctl_setopt(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo,
                     __unused int opt, __unused void *data, __unused size_t len)
{
	return 0;
}

static errno_t
meizu_bt_kctl_getopt(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo,
                     __unused int opt, __unused void *data, size_t *len)
{
	if (len != NULL) {
		*len = 0;
	}
	return 0;
}

/* =========================================================================
 * 5. Optional /dev/vayu-bt Dispatch Hooks (active ONLY when meizu_connsys_bt=2)
 * ========================================================================= */

bool
mtk_pro7_bt_vayu_hook_active(void)
{
	lck_mtx_lock(&meizu_bt_lock);
	bool active = (g_bt_dev.boot_mode >= (uint32_t)MTK_PRO7_BT_MODE_ACTIVE &&
	               g_bt_dev.bridge.vayu_hook_enabled &&
	               g_bt_dev.bridge.fsm_state == MTK_PRO7_BT_FSM_READY);
	lck_mtx_unlock(&meizu_bt_lock);
	return active;
}

int
mtk_pro7_bt_vayu_dispatch_tx(const uint8_t *bytes, size_t len)
{
	if (!bytes || len == 0u) {
		return EINVAL;
	}
	lck_mtx_lock(&meizu_bt_lock);
	if (g_bt_dev.boot_mode < (uint32_t)MTK_PRO7_BT_MODE_ACTIVE ||
	    !g_bt_dev.bridge.vayu_hook_enabled) {
		lck_mtx_unlock(&meizu_bt_lock);
		return ENXIO;
	}
	mtk_pro7_bt_err_t rc = mtk_pro7_bt_host_write_bytes(&g_bt_dev.bridge, bytes, len, true);
	pro7_bt_drain_btif_rx_locked(&g_bt_dev);
	pro7_bt_notify_waiters_locked(&g_bt_dev);
	lck_mtx_unlock(&meizu_bt_lock);
	return (rc == MTK_PRO7_BT_OK) ? 0 : (rc == MTK_PRO7_BT_ERR_FULL ? EAGAIN : EINVAL);
}

size_t
mtk_pro7_bt_vayu_dispatch_rx(uint8_t *dst, size_t max_len)
{
	if (!dst || max_len == 0u) {
		return 0u;
	}
	lck_mtx_lock(&meizu_bt_lock);
	if (g_bt_dev.boot_mode < (uint32_t)MTK_PRO7_BT_MODE_ACTIVE ||
	    !g_bt_dev.bridge.vayu_hook_enabled) {
		lck_mtx_unlock(&meizu_bt_lock);
		return 0u;
	}
	pro7_bt_drain_btif_rx_locked(&g_bt_dev);
	size_t n = mtk_pro7_ring_pop(&g_bt_dev.bridge.rx_ring, dst, max_len);
	lck_mtx_unlock(&meizu_bt_lock);
	return n;
}

uint32_t
mtk_pro7_bt_vayu_poll_flags(void)
{
	lck_mtx_lock(&meizu_bt_lock);
	if (g_bt_dev.boot_mode < (uint32_t)MTK_PRO7_BT_MODE_ACTIVE ||
	    !g_bt_dev.bridge.vayu_hook_enabled) {
		lck_mtx_unlock(&meizu_bt_lock);
		return MTK_PRO7_BT_POLL_HUP;
	}
	pro7_bt_drain_btif_rx_locked(&g_bt_dev);
	uint32_t mask = mtk_pro7_bt_poll_mask(&g_bt_dev.bridge);
	lck_mtx_unlock(&meizu_bt_lock);
	return mask;
}

/* =========================================================================
 * 6. Sysctl kern.meizu.bt_status (ZERO secret/MAC leakage)
 * ========================================================================= */

static int
sysctl_meizu_bt_status(__unused struct sysctl_oid *oidp, __unused void *arg1,
                       __unused int arg2, struct sysctl_req *req)
{
	char buf[384];

	lck_mtx_lock(&meizu_bt_lock);
	snprintf(buf, sizeof(buf),
	         "mode=%u fsm=%u consys_id=0x%04x stp_ch=%u dev=%u vayu_hook=%u "
	         "stp_tx=%u stp_rx=%u h4_tx=%u h4_rx=%u vsc_ack=%u hb_ack=%u "
	         "quirk_rw=%u adv_on=%u continuity=%s airdrop=%u malformed=%u "
	         "mmio_blocked=%u bd_src=%s err=%d",
	         g_bt_dev.boot_mode,
	         (unsigned)g_bt_dev.bridge.fsm_state,
	         g_bt_dev.bridge.consys_chip_id & 0xFFFFu,
	         (unsigned)g_bt_dev.bridge.stp_bt_channel,
	         g_bt_dev.dev_ready ? 1u : 0u,
	         g_bt_dev.bridge.vayu_hook_enabled ? 1u : 0u,
	         g_bt_dev.bridge.stp_tx.frames_sent,
	         g_bt_dev.bridge.stp_rx.frames_ok,
	         g_bt_dev.bridge.h4_tx_pkts,
	         g_bt_dev.bridge.h4_rx_pkts,
	         g_bt_dev.bridge.vsc_acked,
	         g_bt_dev.bridge.heartbeat_acks,
	         g_bt_dev.bridge.quirk_rewrites,
	         g_bt_dev.bridge.adv_bridge.hw_adv_on ? 1u : 0u,
	         mtk_pro7_continuity_name(g_bt_dev.bridge.adv_bridge.last_continuity_type),
	         g_bt_dev.bridge.adv_bridge.airdrop_pkts,
	         g_bt_dev.bridge.h4_malformed,
	         g_bt_dev.bridge.mmio_blocked,
	         g_bt_dev.bridge.bd_addr_from_nvram ? "nvram" : "fallback",
	         g_bt_dev.last_err);
	lck_mtx_unlock(&meizu_bt_lock);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1u);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, bt_status,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, sysctl_meizu_bt_status, "A",
            "Meizu PRO 7 CONSYS_6757 Bluetooth & AirDrop BLE Continuity bridge status");

/* =========================================================================
 * 7. Module Init & Clean Quiesce Entry Points
 * ========================================================================= */

void
mtk_pro7_bt_ios_bridge_quiesce(void)
{
	lck_mtx_lock(&meizu_bt_lock);
	if (g_bt_dev.boot_mode >= (uint32_t)MTK_PRO7_BT_MODE_ACTIVE) {
		g_bt_dev.last_err = (int)mtk_pro7_bt_quiesce(&g_bt_dev.bridge);
		g_bt_dev.bridge.vayu_hook_enabled = false;
		pro7_bt_notify_waiters_locked(&g_bt_dev);
	}
	lck_mtx_unlock(&meizu_bt_lock);
}

void
mtk_pro7_bt_ios_bridge_init(void)
{
	uint32_t bt_mode    = 0u;
	uint32_t stp_ch     = MTK_PRO7_STP_TASK_BT_SOC;
	uint32_t vayu_alias = 0u;
	uint32_t kctl_opt   = 0u;

	(void)PE_parse_boot_argn("meizu_connsys_bt", &bt_mode, sizeof(bt_mode));
	(void)PE_parse_boot_argn("meizu_bt_stp_ch", &stp_ch, sizeof(stp_ch));
	(void)PE_parse_boot_argn("meizu_bt_vayu_alias", &vayu_alias, sizeof(vayu_alias));
	(void)PE_parse_boot_argn("meizu_bt_kctl", &kctl_opt, sizeof(kctl_opt));

	lck_mtx_lock(&meizu_bt_lock);
	bzero(&g_bt_dev, sizeof(g_bt_dev));
	g_bt_dev.boot_mode      = bt_mode;
	g_bt_dev.stp_channel    = stp_ch;
	g_bt_dev.vayu_alias_opt = (vayu_alias != 0u) ? 1u : 0u;
	g_bt_dev.kctl_opt       = (kctl_opt != 0u) ? 1u : 0u;
	g_bt_dev.cdev_major     = -1;

	mtk_pro7_bt_hal_t hal = {
		.opaque = &g_bt_dev,
		.rd32   = pro7_bt_hal_rd32,
		.wr32   = pro7_bt_hal_wr32,
		.wr8    = pro7_bt_hal_wr8,
		.udelay = pro7_bt_hal_udelay,
	};
	mtk_pro7_bt_mode_t mode_enum = (bt_mode >= 2u) ? MTK_PRO7_BT_MODE_ACTIVE :
	                               (bt_mode == 1u) ? MTK_PRO7_BT_MODE_PROBE :
	                                                 MTK_PRO7_BT_MODE_OFF;
	mtk_pro7_bt_bridge_init(&g_bt_dev.bridge, mode_enum, &hal);
	mtk_pro7_bt_set_stp_bt_channel(&g_bt_dev.bridge, (uint8_t)stp_ch);

	if (mode_enum == MTK_PRO7_BT_MODE_OFF) {
		/* Default 0: ZERO MMIO maps, ZERO MMIO reads/writes, ZERO /dev/ nodes */
		g_bt_dev.initialized = true;
		g_bt_dev.last_err    = (int)MTK_PRO7_BT_OK;
		lck_mtx_unlock(&meizu_bt_lock);
		printf("meizu-bt-bridge: inert (meizu_connsys_bt=0; 0 MMIO, 0 /dev/ conflicts)\n");
		return;
	}

	g_bt_dev.va[MTK_PRO7_BT_REG_INFRA]       = ml_io_map(MTK_PRO7_INFRA_PA, 0x1000);
	g_bt_dev.va[MTK_PRO7_BT_REG_SPM]         = ml_io_map(MTK_PRO7_SPM_PA, 0x1000);
	g_bt_dev.va[MTK_PRO7_BT_REG_RGU]         = ml_io_map(MTK_PRO7_RGU_PA, 0x100);
	g_bt_dev.va[MTK_PRO7_BT_REG_CONSYS_MCU]  = ml_io_map(MTK_PRO7_CONSYS_MCU_PA, 0x1000);
	g_bt_dev.va[MTK_PRO7_BT_REG_BTIF]        = ml_io_map(MTK_PRO7_BTIF_PA, 0x1000);
	g_bt_dev.va[MTK_PRO7_BT_REG_BTIF_TX_DMA] = ml_io_map(MTK_PRO7_BTIF_TX_DMA_PA, 0x100);
	g_bt_dev.va[MTK_PRO7_BT_REG_BTIF_RX_DMA] = ml_io_map(MTK_PRO7_BTIF_RX_DMA_PA, 0x100);

	if (mode_enum == MTK_PRO7_BT_MODE_PROBE) {
		g_bt_dev.last_err    = (int)mtk_pro7_bt_probe_ro(&g_bt_dev.bridge);
		g_bt_dev.initialized = true;
		lck_mtx_unlock(&meizu_bt_lock);
		printf("meizu-bt-bridge: probe-ro consys_id=%#x spm=%#x cg0=%#x cg1=%#x lsr=%#x (0 writes)\n",
		       g_bt_dev.bridge.consys_chip_id, g_bt_dev.bridge.spm_pwr_status,
		       g_bt_dev.bridge.infra_cg0_sta, g_bt_dev.bridge.infra_cg1_sta,
		       g_bt_dev.bridge.btif_lsr);
		return;
	}

	/* Active mode (meizu_connsys_bt=2): bring up CONSYS_6757 + BTIF + WMT FUNC_ON(BT=0) */
	mtk_pro7_bt_err_t rc = mtk_pro7_bt_bringup(&g_bt_dev.bridge);
	g_bt_dev.last_err = (int)rc;

	/* Register /dev/meizu-bt char device (with kqueue/select support) */
	int major = cdevsw_add(-1, &meizu_bt_bridge_cdevsw);
	if (major >= 0) {
		g_bt_dev.cdev_major = major;
		(void)cdevsw_setkqueueok(major, &meizu_bt_bridge_cdevsw, 0);
		g_bt_dev.dev_node = devfs_make_node(makedev(major, 0), DEVFS_CHAR,
		                                    UID_ROOT, GID_WHEEL, 0660, "meizu-bt");
		if (g_bt_dev.dev_node != NULL) {
			g_bt_dev.dev_ready = true;
		}
		if (g_bt_dev.vayu_alias_opt != 0u) {
			g_bt_dev.vayu_alias_node = devfs_make_node(makedev(major, 1), DEVFS_CHAR,
			                                           UID_ROOT, GID_WHEEL, 0660, "vayu-bt");
			g_bt_dev.vayu_alias_ready = (g_bt_dev.vayu_alias_node != NULL);
		}
	}

	if (g_bt_dev.kctl_opt != 0u) {
		struct kern_ctl_reg reg;
		bzero(&reg, sizeof(reg));
		strlcpy(reg.ctl_name, "com.apple.uart.sk.bluetooth", sizeof(reg.ctl_name));
		reg.ctl_flags      = CTL_FLAG_REG_SOCK_STREAM;
		reg.ctl_sendsize   = 65536;
		reg.ctl_recvsize   = 65536;
		reg.ctl_connect    = meizu_bt_kctl_connect;
		reg.ctl_disconnect = meizu_bt_kctl_disconnect;
		reg.ctl_send       = meizu_bt_kctl_send;
		reg.ctl_setopt     = meizu_bt_kctl_setopt;
		reg.ctl_getopt     = meizu_bt_kctl_getopt;
		(void)ctl_register(&reg, &g_bt_dev.kctl_ref);
	}

	g_bt_dev.bridge.vayu_hook_enabled = (rc == MTK_PRO7_BT_OK);
	g_bt_dev.initialized = true;
	lck_mtx_unlock(&meizu_bt_lock);

	printf("meizu-bt-bridge: active rc=%d fsm=%u consys_id=%#x /dev/meizu-bt=%u vayu_hook=%u\n",
	       (int)rc, (unsigned)g_bt_dev.bridge.fsm_state,
	       g_bt_dev.bridge.consys_chip_id & 0xFFFFu,
	       g_bt_dev.dev_ready ? 1u : 0u,
	       g_bt_dev.bridge.vayu_hook_enabled ? 1u : 0u);
}

/*
 * mtk_meizu_btif_connsys.c — XNU-8796 bsd/dev/ MediaTek CONNSYS + BTIF + STP +
 * WMT Bluetooth HCI-H4 & Wi-Fi AHB HIF bring-up driver for Meizu PRO 7 (MT6757 /
 * MT6625L gen2) and Meizu MX6 (MT6797 / MT6631 gen3).
 *
 * Adapted directly from upstream HakiOS proven MediaTek stack:
 *   - redwood_connsys.c     (BTIF PIO/APDMA, STP framing, WMT init + 0x16 skip)
 *   - redwood_mtkbt_skel.c  (com.apple.uart.sk.bluetooth kern_control, /dev/btwake,
 *                            /dev/btreset, /dev/btpoweroff, 6-command HCI probe)
 *   - redwood_mtkwifi.c     (compared against PRO 7 gen2 & MX6 gen3 AHB HIF)
 *
 * Boot-args (safety-first, default 0):
 *   meizu_connsys_bt=0|1|2    0: inert (default), 1: read-only BTIF/CONSYS probe,
 *                             2: opt-in active BTIF/STP/WMT + BT FUNC_CTRL + bluetoothd ctl
 *   meizu_connsys_wifi=0|1|2  0: inert (default), 1: read-only AHB HIF (0x180F0000) probe,
 *                             2: opt-in WMT FUNC_CTRL(WIFI, ON) + AHB WHLPCR driver-own
 *   meizu_soc=6757|6797       Selects PRO 7 (MT6757/MT6625L, default) or MX6 (MT6797/MT6631)
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/sys_domain.h>
#include <sys/systm.h>
#include <sys/termios.h>
#include <sys/ttycom.h>
#include <sys/uio.h>
#include <uuid/uuid.h>

#include "mtk_meizu_connsys_btif_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);

static LCK_GRP_DECLARE(meizu_conn_lck_grp, "meizu-connsys");
static LCK_MTX_DECLARE(meizu_conn_lock, &meizu_conn_lck_grp);

static struct {
	uint32_t                  bt_mode;
	uint32_t                  wifi_mode;
	mtk_connsys_soc_profile_t soc;
	vm_offset_t               consys_mcu_va;
	vm_offset_t               btif_va;
	vm_offset_t               btif_tx_dma_va;
	vm_offset_t               btif_rx_dma_va;
	vm_offset_t               wlan_hif_va;
	mtk_stp_tx_state_t        stp_tx;
	mtk_stp_deframer_t        stp_rx;
	mtk_wmt_core_t            wmt;
	mtk_hci_h4_reasm_t        h4_tx_reasm;
	kern_ctl_ref              bt_ctl_ref;
	u_int32_t                 bt_ctl_unit;
	bool                      bt_ctl_connected;
	bool                      bt_nodes_ready;
} g_conn;

/* -------------------------------------------------------------------------
 * Boot-arg-gated MMIO helpers (ZERO writes unless opt-in mode == 2)
 * ------------------------------------------------------------------------- */

static inline uint32_t
conn_mmio_rd32(vm_offset_t base, uint32_t off, uint32_t active_mode)
{
	if (base == 0 || active_mode < MTK_CONNSYS_MODE_PROBE) {
		return 0u;
	}
	return *(volatile uint32_t *)(base + off);
}

static inline void
conn_mmio_wr32(vm_offset_t base, uint32_t off, uint32_t val, uint32_t active_mode)
{
	if (base == 0 || active_mode < MTK_CONNSYS_MODE_ACTIVE) {
		return;
	}
	*(volatile uint32_t *)(base + off) = val;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline void
conn_mmio_wr8(vm_offset_t base, uint32_t off, uint8_t val, uint32_t active_mode)
{
	if (base == 0 || active_mode < MTK_CONNSYS_MODE_ACTIVE) {
		return;
	}
	*(volatile uint8_t *)(base + off) = val;
}

/* -------------------------------------------------------------------------
 * BTIF PIO Write / Poll (redwood_connsys.c:660-715)
 * ------------------------------------------------------------------------- */

static bool
meizu_btif_hw_init_active(void)
{
	if (g_conn.bt_mode < MTK_CONNSYS_MODE_ACTIVE || g_conn.btif_va == 0) {
		return false;
	}
	conn_mmio_wr32(g_conn.btif_va, MTK_BTIF_REG_FAKELCR, 0u, g_conn.bt_mode);
	uint32_t hshk = conn_mmio_rd32(g_conn.btif_va, MTK_BTIF_REG_HANDSHAKE, g_conn.bt_mode);
	conn_mmio_wr32(g_conn.btif_va, MTK_BTIF_REG_HANDSHAKE, hshk | MTK_BTIF_HANDSHAKE_NEW, g_conn.bt_mode);
	conn_mmio_wr32(g_conn.btif_va, MTK_BTIF_REG_TRI_LVL, 0x18u, g_conn.bt_mode);
	conn_mmio_wr32(g_conn.btif_va, MTK_BTIF_REG_FIFOCTRL, MTK_BTIF_FIFO_CLR_RX, g_conn.bt_mode);
	conn_mmio_wr32(g_conn.btif_va, MTK_BTIF_REG_FIFOCTRL, 0u, g_conn.bt_mode);
	conn_mmio_wr32(g_conn.btif_va, MTK_BTIF_REG_FIFOCTRL, MTK_BTIF_FIFO_CLR_TX, g_conn.bt_mode);
	conn_mmio_wr32(g_conn.btif_va, MTK_BTIF_REG_FIFOCTRL, 0u, g_conn.bt_mode);
	conn_mmio_wr32(g_conn.btif_va, MTK_BTIF_REG_DMA_EN, MTK_BTIF_DMA_AUTO_RST, g_conn.bt_mode);
	conn_mmio_wr32(g_conn.btif_va, MTK_BTIF_REG_IER, 0u, g_conn.bt_mode);
	return true;
}

static bool
meizu_btif_pio_write(const uint8_t *bytes, size_t len)
{
	if (g_conn.bt_mode < MTK_CONNSYS_MODE_ACTIVE || g_conn.btif_va == 0) {
		return false;
	}
	size_t at = 0u;
	while (at < len) {
		unsigned t;
		for (t = 0; t < 20000u && !(conn_mmio_rd32(g_conn.btif_va, MTK_BTIF_REG_LSR, g_conn.bt_mode) & MTK_BTIF_LSR_TEMT); t++) {
			delay(10);
		}
		if (t >= 20000u) {
			return false;
		}
		for (unsigned burst = 0; burst < 16u && at < len; burst++, at++) {
			conn_mmio_wr8(g_conn.btif_va, MTK_BTIF_REG_THR, bytes[at], g_conn.bt_mode);
		}
	}
	return true;
}

static bool
meizu_stp_tx_packet(mtk_stp_task_t task, const uint8_t *payload, size_t len)
{
	uint8_t frame[MTK_STP_HDR_SIZE + MTK_STP_MAX_PAYLOAD + MTK_STP_CRC_SIZE];
	size_t flen = mtk_stp_encode_frame(&g_conn.stp_tx, task, payload, len, frame, sizeof(frame));
	if (flen == 0u) {
		return false;
	}
	return meizu_btif_pio_write(frame, flen);
}

/* -------------------------------------------------------------------------
 * Kernel Control "com.apple.uart.sk.bluetooth" & /dev/bt{wake,reset,poweroff}
 * Adapted directly from upstream HakiOS redwood_mtkbt_skel.c
 * ------------------------------------------------------------------------- */

static errno_t
meizu_bt_ctl_connect(__unused kern_ctl_ref ref, struct sockaddr_ctl *sac, void **unitinfo)
{
	lck_mtx_lock(&meizu_conn_lock);
	g_conn.bt_ctl_unit      = sac->sc_unit;
	g_conn.bt_ctl_connected = true;
	*unitinfo               = &g_conn;
	lck_mtx_unlock(&meizu_conn_lock);
	return 0;
}

static errno_t
meizu_bt_ctl_disconnect(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo)
{
	lck_mtx_lock(&meizu_conn_lock);
	g_conn.bt_ctl_connected = false;
	g_conn.bt_ctl_unit      = 0u;
	lck_mtx_unlock(&meizu_conn_lock);
	return 0;
}

static errno_t
meizu_bt_ctl_send(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo,
                  mbuf_t m, __unused int flags)
{
	uint8_t raw[MTK_HCI_MAX_PKT];
	uint8_t pkt[MTK_HCI_MAX_PKT];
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

	lck_mtx_lock(&meizu_conn_lock);
	for (size_t i = 0u; i < total; i++) {
		int got = mtk_hci_h4_reasm_feed(&g_conn.h4_tx_reasm, raw[i], pkt, sizeof(pkt));
		if (got > 0 && g_conn.bt_mode >= MTK_CONNSYS_MODE_ACTIVE) {
			(void)meizu_stp_tx_packet(MTK_STP_TASK_BT, pkt, (size_t)got);
		}
	}
	lck_mtx_unlock(&meizu_conn_lock);
	return 0;
}

static errno_t
meizu_bt_ctl_setopt(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo,
                    __unused int opt, __unused void *data, __unused size_t len)
{
	return 0;
}

static errno_t
meizu_bt_ctl_getopt(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo,
                    __unused int opt, __unused void *data, size_t *len)
{
	if (len != NULL) {
		*len = 0;
	}
	return 0;
}

static int
meizu_bt_node_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static int
meizu_bt_node_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static int
meizu_bt_node_read(__unused dev_t dev, __unused struct uio *uio, __unused int ioflag)
{
	return 0;
}

static int
meizu_bt_node_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	uio_setresid(uio, 0);
	return 0;
}

static int
meizu_bt_node_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flag, __unused struct proc *p)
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
	case FIONREAD:
		*(int *)(void *)data = 0;
		return 0;
	case TIOCSETA: case TIOCSETAW: case TIOCSETAF: case TIOCEXCL: case TIOCNXCL:
	case TIOCSDTR: case TIOCCDTR: case TIOCMBIS: case TIOCMBIC: case TIOCMSET:
	case TIOCFLUSH: case FIONBIO: case FIOASYNC:
		return 0;
	default:
		return ENOTTY;
	}
}

static const struct cdevsw meizu_bt_cdevsw = {
	.d_open     = meizu_bt_node_open,
	.d_close    = meizu_bt_node_close,
	.d_read     = meizu_bt_node_read,
	.d_write    = meizu_bt_node_write,
	.d_ioctl    = meizu_bt_node_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = eno_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0,
};

static void
meizu_bt_register_ios_transport(void)
{
	static const char *const names[] = { "btwake", "btreset", "btpoweroff" };
	struct kern_ctl_reg reg;

	bzero(&reg, sizeof(reg));
	strlcpy(reg.ctl_name, "com.apple.uart.sk.bluetooth", sizeof(reg.ctl_name));
	reg.ctl_flags      = CTL_FLAG_REG_SOCK_STREAM;
	reg.ctl_sendsize   = 65536;
	reg.ctl_recvsize   = 65536;
	reg.ctl_connect    = meizu_bt_ctl_connect;
	reg.ctl_disconnect = meizu_bt_ctl_disconnect;
	reg.ctl_send       = meizu_bt_ctl_send;
	reg.ctl_setopt     = meizu_bt_ctl_setopt;
	reg.ctl_getopt     = meizu_bt_ctl_getopt;
	(void)ctl_register(&reg, &g_conn.bt_ctl_ref);

	int major = cdevsw_add(-1, &meizu_bt_cdevsw);
	if (major >= 0) {
		for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
			(void)devfs_make_node(makedev(major, i), DEVFS_CHAR,
			                      UID_ROOT, GID_WHEEL, 0660, "%s", names[i]);
		}
		g_conn.bt_nodes_ready = true;
	}
}

/* -------------------------------------------------------------------------
 * Module initialization (strictly gated by meizu_connsys_bt & meizu_connsys_wifi)
 * ------------------------------------------------------------------------- */

void
mtk_meizu_btif_connsys_init(void)
{
	uint32_t bt_mode   = 0u;
	uint32_t wifi_mode = 0u;
	uint32_t soc_arg   = MTK_CONNSYS_SOC_MT6757_PRO7;

	(void)PE_parse_boot_argn("meizu_connsys_bt", &bt_mode, sizeof(bt_mode));
	(void)PE_parse_boot_argn("meizu_connsys_wifi", &wifi_mode, sizeof(wifi_mode));
	(void)PE_parse_boot_argn("meizu_soc", &soc_arg, sizeof(soc_arg));

	bzero(&g_conn, sizeof(g_conn));
	g_conn.bt_mode   = bt_mode;
	g_conn.wifi_mode = wifi_mode;
	g_conn.soc = mtk_connsys_profile_for_soc(
		soc_arg == MTK_CONNSYS_SOC_MT6797_MX6 ? MTK_CONNSYS_SOC_MT6797_MX6 : MTK_CONNSYS_SOC_MT6757_PRO7);

	if (bt_mode == MTK_CONNSYS_MODE_OFF && wifi_mode == MTK_CONNSYS_MODE_OFF) {
		return; /* Default: completely inert, ZERO MMIO touches */
	}

	mtk_stp_tx_init(&g_conn.stp_tx, false, MTK_STP_CRC_MTK_ARC);
	mtk_stp_deframer_init(&g_conn.stp_rx, false, MTK_STP_CRC_MTK_ARC);
	mtk_wmt_init(&g_conn.wmt);
	mtk_hci_h4_reasm_init(&g_conn.h4_tx_reasm);

	uint32_t max_mode = (bt_mode > wifi_mode) ? bt_mode : wifi_mode;
	g_conn.consys_mcu_va  = ml_io_map(g_conn.soc.consys_mcu_base, 0x1000);
	g_conn.btif_va        = ml_io_map(g_conn.soc.btif_base, 0x1000);
	g_conn.btif_tx_dma_va = ml_io_map(g_conn.soc.btif_tx_dma_base, 0x100);
	g_conn.btif_rx_dma_va = ml_io_map(g_conn.soc.btif_rx_dma_base, 0x100);

	uint32_t btif_lsr = conn_mmio_rd32(g_conn.btif_va, MTK_BTIF_REG_LSR, max_mode);
	printf("meizu-connsys: soc=%s adie=%s wlan=%s bt_mode=%u wifi_mode=%u BTIF@%#x LSR=%#x\n",
	       g_conn.soc.name, g_conn.soc.adie_chip, g_conn.soc.wlan_gen,
	       bt_mode, wifi_mode, g_conn.soc.btif_base, btif_lsr);

	if (bt_mode >= MTK_CONNSYS_MODE_ACTIVE) {
		if (meizu_btif_hw_init_active()) {
			uint8_t wmt_cmd[32];
			size_t n = mtk_wmt_build_hwver_cmd(wmt_cmd, sizeof(wmt_cmd));
			(void)meizu_stp_tx_packet(MTK_STP_TASK_WMT, wmt_cmd, n);
			n = mtk_wmt_build_func_ctrl_cmd(wmt_cmd, sizeof(wmt_cmd), MTK_WMT_FUNC_BT, true);
			(void)meizu_stp_tx_packet(MTK_STP_TASK_WMT, wmt_cmd, n);
		}
		meizu_bt_register_ios_transport();
	}

	if (wifi_mode >= MTK_CONNSYS_MODE_PROBE) {
		g_conn.wlan_hif_va = ml_io_map(g_conn.soc.wlan_hif_base, 0x1000);
		uint32_t wcir = conn_mmio_rd32(g_conn.wlan_hif_va, MTK_WLAN_MCR_WCIR, wifi_mode);
		printf("meizu-connsys-wifi: HIF@%#x (%s) MCR_WCIR=%#x\n",
		       g_conn.soc.wlan_hif_base, g_conn.soc.wlan_hif_type, wcir);

		if (wifi_mode >= MTK_CONNSYS_MODE_ACTIVE) {
			uint8_t wmt_cmd[16];
			size_t n = mtk_wmt_build_func_ctrl_cmd(wmt_cmd, sizeof(wmt_cmd), MTK_WMT_FUNC_WIFI, true);
			(void)meizu_stp_tx_packet(MTK_STP_TASK_WMT, wmt_cmd, n);
			/* Request Driver Own on AHB SDIO-like HIF (gen2 MT6625L & gen3 MT6631) */
			conn_mmio_wr32(g_conn.wlan_hif_va, MTK_WLAN_MCR_WHLPCR,
			               MTK_WHLPCR_FW_OWN_REQ_CLR, wifi_mode);
		}
	}
}

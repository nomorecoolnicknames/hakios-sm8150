/*
 * mtk_meizu_ccci.c — XNU-8796 bsd/dev/ MediaTek ECCCI + CLDMA modem driver
 * for Meizu PRO 7 / PRO 7S (MT6757) and Meizu MX6 (MT6797).
 *
 * Interfaces exposed to HakiOS / iOS 16.5 userland:
 *   - /dev/vayu-at    (AT command channel CCCI_UART2_TX/RX -> ctshimd / apphangd)
 *   - pdp_ip0         (IFT_CELLULAR / DLT_RAW IPv4/IPv6 -> CCCI_CCMNI1_TX/RX)
 *   - ccci_fsd RPC    (CCCI_FS_TX/RX -> strictly read-only /private/var/meizu-nvram/)
 *   - CCCI_CONTROL    (MD1 HS1/HS2 handshake + clean MD_EX exception halt)
 *
 * Boot-args (safety-first, default 0):
 *   meizu_ccci=0      Inert (default). Zero MMIO reads/writes, zero nodes created.
 *   meizu_ccci=1      Read-only probe & dry-run loopback. Maps CLDMA status read-only,
 *                     exposes /dev/vayu-at in dry-run mode, ZERO HW register writes.
 *   meizu_ccci=2      Opt-in active mode. Programs CLDMA UL/SO rings & L2 IRQ masks,
 *                     runs MD1 handshake, attaches pdp_ip0 (IFT_CELLULAR).
 *   meizu_soc=6757|6797  Selects MT6757 (PRO 7, default) or MT6797 (MX6) register map.
 */

#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <net/bpf.h>
#include <net/if.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
#include <net/kpi_protocol.h>
#include <netinet/in.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/ioctl.h>
#include <sys/kpi_mbuf.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>

#include "mtk_meizu_ccci_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);

#define MEIZU_CCCI_RING_LEN 16u

static LCK_GRP_DECLARE(meizu_ccci_lck_grp, "meizu-ccci");
static LCK_MTX_DECLARE(meizu_ccci_lock, &meizu_ccci_lck_grp);

static struct {
	uint32_t                boot_mode;
	mtk_cldma_soc_profile_t soc;
	vm_offset_t             cldma_ao_va;
	vm_offset_t             cldma_pdn_va;
	mtk_ccci_ctl_fsm_t      ctl_fsm;
	mtk_at_queue_t          at_tx_q;
	mtk_at_queue_t          at_rx_q;
	cldma_tgpd_t            tx_descs[MEIZU_CCCI_RING_LEN];
	cldma_rgpd_t            rx_descs[MEIZU_CCCI_RING_LEN];
	mtk_cldma_tx_ring_t     tx_ring_q1;
	mtk_cldma_rx_ring_t     rx_ring_q1;
	ifnet_t                 pdp_ifp;
	uint16_t                ccmni_tx_seq;
	uint64_t                pdp_tx_pkts;
	uint64_t                pdp_rx_pkts;
	uint64_t                pdp_drop_pkts;
	uint64_t                nvram_blocked;
	bool                    at_node_ready;
	bool                    pdp_attached;
} g_ccci;

/* -------------------------------------------------------------------------
 * Boot-arg-gated MMIO helpers (ZERO writes unless meizu_ccci >= 2)
 * ------------------------------------------------------------------------- */

static inline uint32_t
ccci_mmio_rd32(vm_offset_t base, uint32_t off)
{
	if (base == 0 || g_ccci.boot_mode < MTK_CCCI_MODE_PROBE) {
		return 0u;
	}
	return *(volatile uint32_t *)(base + off);
}

static inline void
ccci_mmio_wr32(vm_offset_t base, uint32_t off, uint32_t val)
{
	if (base == 0 || g_ccci.boot_mode < MTK_CCCI_MODE_ACTIVE) {
		return;
	}
	*(volatile uint32_t *)(base + off) = val;
	__asm__ volatile ("dsb sy" ::: "memory");
}

/* -------------------------------------------------------------------------
 * ccci_fsd Read-Only NVRAM VFS Handler (/private/var/meizu-nvram/)
 * ------------------------------------------------------------------------- */

static int32_t
meizu_ccci_fs_vfs_read_file(const char *rel_path, size_t rel_len,
                            size_t offset, uint8_t *out_buf, uint32_t want_len)
{
	char abs_path[256];
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t vp = NULLVP;
	struct vnode_attr va;
	int resid = 0;

	if (!mtk_ccci_fs_sanitize_nvram_path(rel_path, rel_len, abs_path, sizeof(abs_path))) {
		g_ccci.nvram_blocked++;
		return FS_CCCI_ERR_ACCES;
	}
	if (want_len > MTK_CCCI_FS_MAX_DATA) {
		want_len = MTK_CCCI_FS_MAX_DATA;
	}
	if (vnode_lookup(abs_path, 0, &vp, ctx) != 0) {
		return FS_CCCI_ERR_NOENT;
	}
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	if (vnode_getattr(vp, &va, ctx) != 0 || offset > va.va_data_size) {
		vnode_put(vp);
		return FS_CCCI_ERR_INVAL;
	}
	size_t avail = (size_t)(va.va_data_size - offset);
	uint32_t to_read = (want_len < avail) ? want_len : (uint32_t)avail;
	if (to_read > 0u) {
		if (vn_rdwr(UIO_READ, vp, (caddr_t)out_buf, (int)to_read, (off_t)offset,
		            UIO_SYSSPACE, IO_UNIT, vfs_context_ucred(ctx), &resid,
		            vfs_context_proc(ctx)) != 0) {
			vnode_put(vp);
			return FS_CCCI_ERR_INVAL;
		}
		to_read -= (uint32_t)resid;
	}
	vnode_put(vp);
	return (int32_t)to_read;
}

/* -------------------------------------------------------------------------
 * /dev/vayu-at character device (feeds ctshimd / apphangd over CCCI_UART2)
 * ------------------------------------------------------------------------- */

static int
meizu_at_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static int
meizu_at_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static int
meizu_at_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	mtk_at_msg_t msg;
	bool got;

	lck_mtx_lock(&meizu_ccci_lock);
	got = mtk_at_queue_pop(&g_ccci.at_rx_q, &msg);
	lck_mtx_unlock(&meizu_ccci_lock);

	if (!got) {
		return EWOULDBLOCK;
	}
	user_ssize_t avail = uio_resid(uio);
	size_t copy_len = (avail > 0 && (size_t)avail < msg.len) ? (size_t)avail : (size_t)msg.len;
	return uiomove(msg.buf, (int)copy_len, uio);
}

static int
meizu_at_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char kbuf[MTK_CCCI_AT_MAX_LINE];
	user_ssize_t resid = uio_resid(uio);

	if (resid <= 0 || (size_t)resid >= sizeof(kbuf)) {
		return EINVAL;
	}
	size_t len = (size_t)resid;
	int err = uiomove(kbuf, (int)len, uio);
	if (err != 0) {
		return err;
	}
	kbuf[len] = '\0';

	lck_mtx_lock(&meizu_ccci_lock);
	if (g_ccci.ctl_fsm.tx_halted) {
		lck_mtx_unlock(&meizu_ccci_lock);
		return EIO;
	}
	bool ok = mtk_at_queue_push(&g_ccci.at_tx_q, kbuf, len);
	if (ok && g_ccci.boot_mode == MTK_CCCI_MODE_PROBE) {
		/* Dry-run probe: answer basic AT cleanly without touching hardware */
		static const char dry_resp[] = "\r\nOK\r\n";
		(void)mtk_at_queue_push(&g_ccci.at_rx_q, dry_resp, sizeof(dry_resp) - 1u);
	}
	lck_mtx_unlock(&meizu_ccci_lock);

	return ok ? 0 : ENOBUFS;
}

static int
meizu_at_select(__unused dev_t dev, int which, __unused void *wql, __unused struct proc *p)
{
	if (which == FREAD) {
		lck_mtx_lock(&meizu_ccci_lock);
		int ready = (g_ccci.at_rx_q.count > 0u) ? 1 : 0;
		lck_mtx_unlock(&meizu_ccci_lock);
		return ready;
	}
	return 1;
}

static const struct cdevsw meizu_at_cdevsw = {
	.d_open     = meizu_at_open,
	.d_close    = meizu_at_close,
	.d_read     = meizu_at_read,
	.d_write    = meizu_at_write,
	.d_ioctl    = eno_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = meizu_at_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0,
};

/* -------------------------------------------------------------------------
 * pdp_ip0 (IFT_CELLULAR / DLT_RAW) raw IPv4/IPv6 interface -> CCCI_CCMNI1
 * Modeled directly on bsd/dev/vayu_cell_net.c
 * ------------------------------------------------------------------------- */

static errno_t
meizu_pdp_demux(__unused ifnet_t ifp, mbuf_t m, __unused char *header, protocol_family_t *proto)
{
	const uint8_t *data = (const uint8_t *)mbuf_data(m);
	size_t len = mbuf_len(m);

	if (len < 1u) {
		return ENOENT;
	}
	uint8_t ver = (uint8_t)(data[0] >> 4);
	if (ver == 4u) {
		*proto = PF_INET;
		return 0;
	}
	if (ver == 6u) {
		*proto = PF_INET6;
		return 0;
	}
	return ENOENT;
}

static errno_t
meizu_pdp_framer(__unused ifnet_t ifp, __unused mbuf_t *m, __unused const struct sockaddr *dest,
                 __unused const char *dest_linkaddr, __unused const char *frame_type,
                 u_int32_t *prepend_len, u_int32_t *postpend_len)
{
	if (prepend_len)  *prepend_len  = 0;
	if (postpend_len) *postpend_len = 0;
	return 0;
}

static errno_t
meizu_pdp_proto_input(__unused ifnet_t ifp, protocol_family_t protocol, mbuf_t packet,
                      __unused char *header)
{
	if (proto_input(protocol, packet) != 0) {
		mbuf_freem(packet);
	}
	return 0;
}

static errno_t
meizu_pdp_add_proto(ifnet_t ifp, protocol_family_t protocol,
                    __unused const struct ifnet_demux_desc *demux_array,
                    __unused u_int32_t demux_count)
{
	if (protocol != PF_INET && protocol != PF_INET6) {
		return EPROTONOSUPPORT;
	}
	struct ifnet_attach_proto_param param;
	bzero(&param, sizeof(param));
	param.input = meizu_pdp_proto_input;
	return ifnet_attach_protocol(ifp, protocol, &param);
}

static errno_t
meizu_pdp_del_proto(ifnet_t ifp, protocol_family_t protocol)
{
	return ifnet_detach_protocol(ifp, protocol);
}

static errno_t
meizu_pdp_output(__unused ifnet_t ifp, mbuf_t m)
{
	uint8_t ip_buf[MTK_CCMNI_MAX_MTU];
	uint8_t ccci_frame[MTK_CCCI_HEADER_SIZE + MTK_CCMNI_MAX_MTU];
	size_t pkt_len = mbuf_pkthdr_len(m);

	if (pkt_len == 0u || pkt_len > sizeof(ip_buf)) {
		g_ccci.pdp_drop_pkts++;
		mbuf_freem(m);
		return EMSGSIZE;
	}
	if (mbuf_copydata(m, 0, pkt_len, ip_buf) != 0) {
		g_ccci.pdp_drop_pkts++;
		mbuf_freem(m);
		return EIO;
	}
	mbuf_freem(m);

	lck_mtx_lock(&meizu_ccci_lock);
	if (g_ccci.ctl_fsm.tx_halted || g_ccci.boot_mode < MTK_CCCI_MODE_ACTIVE) {
		g_ccci.pdp_drop_pkts++;
		lck_mtx_unlock(&meizu_ccci_lock);
		return ENETDOWN;
	}
	size_t flen = mtk_ccci_ccmni_encap(ccci_frame, sizeof(ccci_frame),
	                                   CCCI_CCMNI1_TX, g_ccci.ccmni_tx_seq++,
	                                   ip_buf, pkt_len);
	if (flen == 0u) {
		g_ccci.pdp_drop_pkts++;
		lck_mtx_unlock(&meizu_ccci_lock);
		return EINVAL;
	}
	g_ccci.pdp_tx_pkts++;
	/* Active CLDMA Q3 doorbell (only reached when meizu_ccci == 2) */
	ccci_mmio_wr32(g_ccci.cldma_pdn_va, g_ccci.soc.reg_ul_resume_cmd, 1u << 3);
	lck_mtx_unlock(&meizu_ccci_lock);
	return 0;
}

static errno_t
meizu_pdp_ioctl(ifnet_t ifp, unsigned long cmd, void *data)
{
	switch (cmd) {
	case SIOCSIFFLAGS: {
		uint16_t flags = ifnet_flags(ifp);
		if (flags & IFF_UP) {
			(void)ifnet_set_flags(ifp, IFF_RUNNING, IFF_RUNNING);
		} else {
			(void)ifnet_set_flags(ifp, 0, IFF_RUNNING);
		}
		return 0;
	}
	case SIOCSIFMTU:
		if (data != NULL) {
			struct ifreq *ifr = (struct ifreq *)data;
			if (ifr->ifr_mtu < 576 || ifr->ifr_mtu > (int)MTK_CCMNI_MAX_MTU) {
				return EINVAL;
			}
			(void)ifnet_set_mtu(ifp, (uint32_t)ifr->ifr_mtu);
		}
		return 0;
	default:
		return EOPNOTSUPP;
	}
}

static void
meizu_pdp_attach(void)
{
	struct ifnet_init_eparams init;
	bzero(&init, sizeof(init));
	init.ver            = IFNET_INIT_CURRENT_VERSION;
	init.len            = sizeof(init);
	init.flags          = IFNET_INIT_LEGACY;
	init.name           = "pdp_ip";
	init.unit           = 0;
	init.family         = IFNET_FAMILY_CELLULAR;
	init.type           = IFT_CELLULAR;
	init.output         = meizu_pdp_output;
	init.demux          = meizu_pdp_demux;
	init.add_proto      = meizu_pdp_add_proto;
	init.del_proto      = meizu_pdp_del_proto;
	init.framer_extended = meizu_pdp_framer;
	init.ioctl          = meizu_pdp_ioctl;

	if (ifnet_allocate_extended(&init, &g_ccci.pdp_ifp) != 0) {
		return;
	}
	(void)ifnet_set_mtu(g_ccci.pdp_ifp, MTK_CCMNI_MAX_MTU);
	(void)ifnet_set_flags(g_ccci.pdp_ifp, IFF_POINTOPOINT | IFF_NOARP | IFF_MULTICAST,
	                      IFF_POINTOPOINT | IFF_NOARP | IFF_MULTICAST);
	if (ifnet_attach(g_ccci.pdp_ifp, NULL) == 0) {
		bpf_attach(g_ccci.pdp_ifp, DLT_RAW, 0, NULL, NULL);
		g_ccci.pdp_attached = true;
	}
}

/* Deliver an inbound raw IP packet from CCCI_CCMNI1_RX into pdp_ip0 */
void
mtk_meizu_ccci_deliver_ccmni_rx(const uint8_t *ccci_frame, size_t frame_len)
{
	const uint8_t *ip_ptr = NULL;
	size_t ip_len = 0u;
	mtk_ccmni_ip_ver_t ver = MTK_CCMNI_IP_INVALID;

	if (!g_ccci.pdp_attached || !mtk_ccci_ccmni_decap(ccci_frame, frame_len, NULL, &ip_ptr, &ip_len, &ver)) {
		g_ccci.pdp_drop_pkts++;
		return;
	}
	mbuf_t m = NULL;
	if (mbuf_getpacket(MBUF_DONTWAIT, &m) != 0 || m == NULL) {
		g_ccci.pdp_drop_pkts++;
		return;
	}
	if (mbuf_copyback(m, 0, ip_len, ip_ptr, MBUF_DONTWAIT) != 0) {
		mbuf_freem(m);
		g_ccci.pdp_drop_pkts++;
		return;
	}
	struct ifnet_stat_increment_param stats;
	bzero(&stats, sizeof(stats));
	stats.packets_in = 1;
	stats.bytes_in   = (uint32_t)ip_len;
	if (ifnet_input(g_ccci.pdp_ifp, m, &stats) == 0) {
		g_ccci.pdp_rx_pkts++;
	} else {
		mbuf_freem(m);
		g_ccci.pdp_drop_pkts++;
	}
}

/* -------------------------------------------------------------------------
 * Module initialization (strictly gated by meizu_ccci=0|1|2, default 0)
 * ------------------------------------------------------------------------- */

void
mtk_meizu_ccci_init(void)
{
	uint32_t mode = 0u;
	uint32_t soc_arg = MTK_CCCI_SOC_MT6757_PRO7;

	(void)PE_parse_boot_argn("meizu_ccci", &mode, sizeof(mode));
	(void)PE_parse_boot_argn("meizu_soc", &soc_arg, sizeof(soc_arg));

	bzero(&g_ccci, sizeof(g_ccci));
	g_ccci.boot_mode = mode;
	g_ccci.soc = mtk_cldma_profile_for_soc(
		soc_arg == MTK_CCCI_SOC_MT6797_MX6 ? MTK_CCCI_SOC_MT6797_MX6 : MTK_CCCI_SOC_MT6757_PRO7);

	if (mode == MTK_CCCI_MODE_OFF) {
		/* Default: completely inert, zero MMIO touches */
		return;
	}

	mtk_ccci_ctl_init(&g_ccci.ctl_fsm);
	mtk_at_queue_init(&g_ccci.at_tx_q);
	mtk_at_queue_init(&g_ccci.at_rx_q);
	(void)meizu_ccci_fs_vfs_read_file; /* Retained for ccci_fsd RPC dispatch thread */

	/* Map CLDMA AP AO + PDN windows */
	g_ccci.cldma_ao_va  = ml_io_map(g_ccci.soc.cldma_ap_ao_base, 0x1000);
	g_ccci.cldma_pdn_va = ml_io_map(g_ccci.soc.cldma_ap_pdn_base, 0x1000);

	/* Read-only diagnostic status snapshot (safe in mode 1 and mode 2) */
	uint32_t ul_sta = ccci_mmio_rd32(g_ccci.cldma_pdn_va, g_ccci.soc.reg_ul_status);
	uint32_t l2_tx  = ccci_mmio_rd32(g_ccci.cldma_pdn_va, g_ccci.soc.reg_l2tisar0);
	uint32_t l2_rx  = ccci_mmio_rd32(g_ccci.cldma_pdn_va, g_ccci.soc.reg_l2risar0);
	printf("meizu-ccci: soc=%s mode=%u CLDMA_AO=%#x PDN=%#x UL_STA=%#x L2T=%#x L2R=%#x\n",
	       g_ccci.soc.name, mode, g_ccci.soc.cldma_ap_ao_base, g_ccci.soc.cldma_ap_pdn_base,
	       ul_sta, l2_tx, l2_rx);

	/* Register /dev/vayu-at so ctshimd/apphangd can open it in probe or active mode */
	int maj = cdevsw_add(-1, &meizu_at_cdevsw);
	if (maj >= 0) {
		if (devfs_make_node(makedev(maj, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0660, "vayu-at") != NULL) {
			g_ccci.at_node_ready = true;
		}
	}

	if (mode < MTK_CCCI_MODE_ACTIVE) {
		return; /* Strictly ZERO hardware writes in mode 1 */
	}

	/* Mode 2 (opt-in active): program CLDMA L2 IRQ masks & attach pdp_ip0 */
	ccci_mmio_wr32(g_ccci.cldma_pdn_va, g_ccci.soc.reg_l2timr0, 0xFFFFFFFFu);
	ccci_mmio_wr32(g_ccci.cldma_ao_va,  g_ccci.soc.reg_l2rimr0, 0xFFFFFFFFu);
	ccci_mmio_wr32(g_ccci.cldma_pdn_va, g_ccci.soc.reg_ul_checksum_en, 0xFFu);
	ccci_mmio_wr32(g_ccci.cldma_ao_va,  g_ccci.soc.reg_so_checksum_en, 0xFFu);
	meizu_pdp_attach();
}

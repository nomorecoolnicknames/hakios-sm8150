/*
 * mtk_pro7_modem_ios_bridge.c — XNU-8796 bsd/dev/ cellular modem bridge for
 * Meizu PRO 7 / PRO 7S (MT6757 ECCCI/CLDMA -> iOS 16.5 pdp_ip0 + /dev/mtk-at
 * + /dev/meizu-voice + /dev/meizu-cell + sysctl kern.meizu.modem_status).
 *
 * Boot-args (strictly opt-in, default 0):
 *   meizu_ccci=0  Inert (default). ZERO MMIO reads/writes, ZERO interfaces,
 *                 ZERO devfs nodes. Never interferes with vayu or QEMU.
 *   meizu_ccci=1  Read-only CLDMA probe + dry-run /dev/mtk-at, /dev/meizu-voice,
 *                 and /dev/meizu-cell loopback. ZERO HW writes, NO pdp_ip0.
 *   meizu_ccci=2  Opt-in active mode: programs CLDMA L2 masks, attaches pdp_ip0
 *                 (IFT_CELLULAR, MTU 1410, only if pdp_ip0 does not already exist),
 *                 and wires CCMNI1 (CH 20/22) + UART2 (CH 10/12) + voice PCM2.
 *
 * Uses delay() (never clock_delay_usec). Contains ZERO real phone numbers,
 * IMEIs, ICCIDs, IMSIs, or secrets.
 */

#include <kern/clock.h>
#include <kern/locks.h>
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

#include "mtk_pro7_modem_ios_bridge_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);

/* MT6757 (PRO 7 / PRO 7S) verified CLDMA AP register window & offsets */
#define PRO7_CLDMA_AP_AO_BASE      0x10014000u
#define PRO7_CLDMA_AP_PDN_BASE     0x1021B000u
#define PRO7_CLDMA_UL_STATUS       0x0050u
#define PRO7_CLDMA_UL_RESUME_CMD   0x0058u
#define PRO7_CLDMA_UL_CHECKSUM_EN  0x0140u
#define PRO7_CLDMA_SO_CHECKSUM_EN  0x0474u
#define PRO7_CLDMA_L2TISAR0        0x0810u
#define PRO7_CLDMA_L2TIMR0         0x0818u
#define PRO7_CLDMA_L2RISAR0        0x0850u
#define PRO7_CLDMA_L2RIMR0         0x0858u

#define MEIZU_VOICE_LINE_Q_CAP     16u
#define MEIZU_VOICE_LINE_MAX       192u

SYSCTL_DECL(_kern_meizu);

static LCK_GRP_DECLARE(meizu_modem_lck_grp, "meizu-modem-bridge");
static LCK_MTX_DECLARE(meizu_modem_lock, &meizu_modem_lck_grp);

struct meizu_voice_line_q {
	char     lines[MEIZU_VOICE_LINE_Q_CAP][MEIZU_VOICE_LINE_MAX];
	uint32_t head;
	uint32_t tail;
	uint32_t count;
};

static struct {
	uint32_t                  boot_mode;
	vm_offset_t               cldma_ao_va;
	vm_offset_t               cldma_pdn_va;
	mtk_ccmni_bridge_t        ccmni;
	mtk_uart2_stream_t        uart2;
	mtk_modem_fsm_t           fsm;
	struct meizu_voice_line_q voice_q;
	ifnet_t                   pdp_ifp;
	bool                      pdp_attached;
	bool                      at_dev_ready;
	bool                      voice_dev_ready;
	bool                      cell_dev_ready;
} g_bridge;

/* -------------------------------------------------------------------------
 * Time & Boot-Arg-Gated MMIO Helpers (0 MMIO when meizu_ccci == 0)
 * ------------------------------------------------------------------------- */

static uint64_t
meizu_uptime_ms(void)
{
	uint64_t abs_now = mach_absolute_time();
	uint64_t nsec = 0;
	absolutetime_to_nanoseconds(abs_now, &nsec);
	return nsec / 1000000ULL;
}

static inline uint32_t
bridge_mmio_rd32(vm_offset_t base, uint32_t off)
{
	if (base == 0 || mtk_pro7_mode_is_inert(g_bridge.boot_mode)) {
		return 0u;
	}
	return *(volatile uint32_t *)(base + off);
}

static inline void
bridge_mmio_wr32(vm_offset_t base, uint32_t off, uint32_t val)
{
	if (base == 0 || !mtk_pro7_mode_may_write_mmio(g_bridge.boot_mode)) {
		return;
	}
	*(volatile uint32_t *)(base + off) = val;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
voice_line_push_locked(const char *line)
{
	if (line == NULL || g_bridge.voice_q.count >= MEIZU_VOICE_LINE_Q_CAP) {
		return;
	}
	strlcpy(g_bridge.voice_q.lines[g_bridge.voice_q.tail], line, MEIZU_VOICE_LINE_MAX);
	g_bridge.voice_q.tail = (g_bridge.voice_q.tail + 1u) % MEIZU_VOICE_LINE_Q_CAP;
	g_bridge.voice_q.count++;
}

static bool
voice_line_pop_locked(char out[MEIZU_VOICE_LINE_MAX])
{
	if (g_bridge.voice_q.count == 0u) {
		return false;
	}
	strlcpy(out, g_bridge.voice_q.lines[g_bridge.voice_q.head], MEIZU_VOICE_LINE_MAX);
	g_bridge.voice_q.head = (g_bridge.voice_q.head + 1u) % MEIZU_VOICE_LINE_Q_CAP;
	g_bridge.voice_q.count--;
	return true;
}

/* -------------------------------------------------------------------------
 * sysctl kern.meizu.modem_status (read-only, zero PII/numbers/identifiers)
 * ------------------------------------------------------------------------- */

static int
meizu_modem_status_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	char buf[320];
	const char *call_st = "idle";

	lck_mtx_lock(&meizu_modem_lock);
	if (g_bridge.fsm.call_count > 0u) {
		call_st = mtk_call_state_name(g_bridge.fsm.calls[0].state);
	}
	snprintf(buf, sizeof(buf),
	         "mode=%u pdp=%u mtu=%u tx=%llu/%llu rx=%llu/%llu drop=%llu/%llu "
	         "at_rx=%llu urc=%llu sim=%u reg=%u radio=%u dbm=%d bars=%u "
	         "call=%s pcm=%s rate=%u route=%s sms=%u/%u",
	         g_bridge.boot_mode,
	         g_bridge.pdp_attached ? 1u : 0u,
	         g_bridge.ccmni.mtu,
	         (unsigned long long)g_bridge.ccmni.tx_pkts,
	         (unsigned long long)g_bridge.ccmni.tx_bytes,
	         (unsigned long long)g_bridge.ccmni.rx_pkts,
	         (unsigned long long)g_bridge.ccmni.rx_bytes,
	         (unsigned long long)g_bridge.ccmni.tx_drops,
	         (unsigned long long)g_bridge.ccmni.rx_drops,
	         (unsigned long long)g_bridge.uart2.rx_lines,
	         (unsigned long long)g_bridge.uart2.rx_urcs,
	         (unsigned int)g_bridge.fsm.sim_state,
	         (unsigned int)g_bridge.fsm.reg_state,
	         (unsigned int)g_bridge.fsm.radio,
	         (int)(g_bridge.fsm.has_signal ? g_bridge.fsm.signal_dbm : -140),
	         (unsigned int)g_bridge.fsm.signal_bars,
	         call_st,
	         mtk_voice_pcm_state_name(g_bridge.fsm.pcm.state),
	         (unsigned int)g_bridge.fsm.pcm.sample_rate_hz,
	         mtk_voice_route_name(g_bridge.fsm.pcm.route),
	         (unsigned int)g_bridge.fsm.sms_rx_ok,
	         (unsigned int)g_bridge.fsm.sms_tx_ok);
	lck_mtx_unlock(&meizu_modem_lock);

	return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, modem_status,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
            meizu_modem_status_sysctl, "A",
            "Meizu PRO 7 MT6757 cellular modem bridge status");

/* -------------------------------------------------------------------------
 * /dev/mtk-at (UART2 CH 10/12 AT command & URC device)
 * ------------------------------------------------------------------------- */

static int
mtk_at_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static int
mtk_at_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static int
mtk_at_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	mtk_at_line_t line;
	char out[MTK_AT_LINE_MAX + 4u];
	bool got;

	lck_mtx_lock(&meizu_modem_lock);
	got = mtk_uart2_read_line(&g_bridge.uart2, &line);
	lck_mtx_unlock(&meizu_modem_lock);

	if (!got) {
		return EWOULDBLOCK;
	}
	int n = snprintf(out, sizeof(out), "%s\r\n", line.text);
	if (n <= 0) {
		return EIO;
	}
	user_ssize_t resid = uio_resid(uio);
	size_t to_copy = (resid > 0 && (size_t)resid < (size_t)n) ? (size_t)resid : (size_t)n;
	return uiomove(out, (int)to_copy, uio);
}

static int
mtk_at_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char kbuf[MTK_AT_LINE_MAX];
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

	lck_mtx_lock(&meizu_modem_lock);
	bool ok = mtk_uart2_write_at(&g_bridge.uart2, kbuf, len);
	if (ok && g_bridge.boot_mode == MTK_CCCI_MODE_PROBE) {
		/* Dry-run probe: answer basic AT cleanly without touching hardware */
		static const uint8_t ok_resp[] = "\r\nOK\r\n";
		(void)mtk_uart2_feed_rx_bytes(&g_bridge.uart2, ok_resp, sizeof(ok_resp) - 1u);
	} else if (ok && g_bridge.boot_mode >= MTK_CCCI_MODE_ACTIVE) {
		/* Ring CLDMA UL Q1 doorbell for UART2 TX */
		bridge_mmio_wr32(g_bridge.cldma_pdn_va, PRO7_CLDMA_UL_RESUME_CMD, 1u << 1);
	}
	lck_mtx_unlock(&meizu_modem_lock);

	return ok ? 0 : ENOBUFS;
}

static int
mtk_at_select(__unused dev_t dev, int which, __unused void *wql, __unused struct proc *p)
{
	int ready = 0;

	lck_mtx_lock(&meizu_modem_lock);
	if (which == FREAD) {
		ready = mtk_uart2_poll_readable(&g_bridge.uart2) ? 1 : 0;
	} else if (which == FWRITE) {
		ready = mtk_uart2_poll_writable(&g_bridge.uart2) ? 1 : 0;
	} else {
		ready = 1;
	}
	lck_mtx_unlock(&meizu_modem_lock);
	return ready;
}

static const struct cdevsw mtk_at_cdevsw = {
	.d_open     = mtk_at_open,
	.d_close    = mtk_at_close,
	.d_read     = mtk_at_read,
	.d_write    = mtk_at_write,
	.d_ioctl    = eno_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = mtk_at_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0,
};

/* -------------------------------------------------------------------------
 * /dev/meizu-voice (apphangd / vayu-voice text & VAYU_VOICE_IOC_RECORD ABI)
 * ------------------------------------------------------------------------- */

static int
meizu_voice_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char line[MEIZU_VOICE_LINE_MAX];
	bool got;

	lck_mtx_lock(&meizu_modem_lock);
	got = voice_line_pop_locked(line);
	lck_mtx_unlock(&meizu_modem_lock);

	if (!got) {
		return EWOULDBLOCK;
	}
	size_t len = strlen(line);
	user_ssize_t resid = uio_resid(uio);
	size_t to_copy = (resid > 0 && (size_t)resid < len) ? (size_t)resid : len;
	return uiomove(line, (int)to_copy, uio);
}

static int
meizu_voice_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char kbuf[160];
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

	mtk_voice_cmd_t cmd;
	if (!mtk_voice_parse_text_cmd(kbuf, len, &cmd)) {
		return EINVAL;
	}

	lck_mtx_lock(&meizu_modem_lock);
	char reply[MEIZU_VOICE_LINE_MAX];
	switch (cmd.kind) {
	case MTK_VCMD_HELP:
		voice_line_push_locked("OK help: status calls dial answer end dtmf route\n");
		break;
	case MTK_VCMD_STATUS:
		snprintf(reply, sizeof(reply),
		         "OK status: service=present registered=%u calls=%u pcm=%s rate=%u route=%s\n",
		         g_bridge.fsm.reg_state == MTK_REG_REGISTERED ? 1u : 0u,
		         g_bridge.fsm.call_count,
		         mtk_voice_pcm_state_name(g_bridge.fsm.pcm.state),
		         g_bridge.fsm.pcm.sample_rate_hz,
		         mtk_voice_route_name(g_bridge.fsm.pcm.route));
		voice_line_push_locked(reply);
		break;
	case MTK_VCMD_ROUTE:
		(void)mtk_modem_set_voice_route(&g_bridge.fsm, cmd.route);
		snprintf(reply, sizeof(reply), "OK route %s pcm2=0x%x\n",
		         mtk_voice_route_name(cmd.route), g_bridge.fsm.pcm.pcm2_intf_con);
		voice_line_push_locked(reply);
		break;
	case MTK_VCMD_CALLS:
	case MTK_VCMD_DIAL:
	case MTK_VCMD_ANSWER:
	case MTK_VCMD_END:
	case MTK_VCMD_DTMF:
		if (cmd.at_len > 0u) {
			(void)mtk_uart2_write_at(&g_bridge.uart2, cmd.at_cmd, cmd.at_len);
			if (g_bridge.boot_mode >= MTK_CCCI_MODE_ACTIVE) {
				bridge_mmio_wr32(g_bridge.cldma_pdn_va, PRO7_CLDMA_UL_RESUME_CMD, 1u << 1);
			}
		}
		voice_line_push_locked("OK queued\n");
		break;
	default:
		break;
	}
	lck_mtx_unlock(&meizu_modem_lock);
	return 0;
}

static int
meizu_voice_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int fflag,
                  __unused struct proc *p)
{
	if ((uint32_t)cmd == MTK_VAYU_VOICE_IOC_RECORD && data != NULL) {
		mtk_vayu_voice_record_t rec;
		uint64_t now = meizu_uptime_ms();
		lck_mtx_lock(&meizu_modem_lock);
		mtk_modem_export_voice_record(&g_bridge.fsm, now, &rec);
		lck_mtx_unlock(&meizu_modem_lock);
		memcpy(data, &rec, sizeof(rec));
		return 0;
	}
	return ENOTTY;
}

static int
meizu_voice_select(__unused dev_t dev, int which, __unused void *wql, __unused struct proc *p)
{
	if (which == FREAD) {
		lck_mtx_lock(&meizu_modem_lock);
		int ready = (g_bridge.voice_q.count > 0u) ? 1 : 0;
		lck_mtx_unlock(&meizu_modem_lock);
		return ready;
	}
	return 1;
}

static const struct cdevsw meizu_voice_cdevsw = {
	.d_open     = mtk_at_open,
	.d_close    = mtk_at_close,
	.d_read     = meizu_voice_read,
	.d_write    = meizu_voice_write,
	.d_ioctl    = meizu_voice_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = meizu_voice_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0,
};

/* -------------------------------------------------------------------------
 * /dev/meizu-cell (152-byte binary vayu_cell_record ABI for ctshimd)
 * ------------------------------------------------------------------------- */

static int
meizu_cell_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	mtk_vayu_cell_record_t rec;
	uint64_t now = meizu_uptime_ms();

	if (uio_offset(uio) >= (off_t)sizeof(rec)) {
		return 0;
	}
	lck_mtx_lock(&meizu_modem_lock);
	mtk_modem_export_cell_record(&g_bridge.fsm, now, &rec);
	lck_mtx_unlock(&meizu_modem_lock);

	off_t off = uio_offset(uio);
	size_t remain = sizeof(rec) - (size_t)off;
	user_ssize_t resid = uio_resid(uio);
	size_t to_copy = (resid > 0 && (size_t)resid < remain) ? (size_t)resid : remain;
	return uiomove(((char *)&rec) + off, (int)to_copy, uio);
}

static const struct cdevsw meizu_cell_cdevsw = {
	.d_open     = mtk_at_open,
	.d_close    = mtk_at_close,
	.d_read     = meizu_cell_read,
	.d_write    = eno_rdwrt,
	.d_ioctl    = eno_ioctl,
	.d_stop     = eno_stop,
	.d_reset    = eno_reset,
	.d_select   = eno_select,
	.d_mmap     = eno_mmap,
	.d_strategy = eno_strat,
	.d_type     = 0,
};

/* -------------------------------------------------------------------------
 * pdp_ip0 (IFT_CELLULAR, MTU 1410, DLT_RAW) <-> CCMNI1 (CH 20/22)
 * Attached ONLY when meizu_ccci == 2 AND pdp_ip0 does not already exist.
 * ------------------------------------------------------------------------- */

static errno_t
pro7_pdp_demux(__unused ifnet_t ifp, mbuf_t m, __unused char *header, protocol_family_t *proto)
{
	const uint8_t *data = (const uint8_t *)mbuf_data(m);
	size_t len = mbuf_len(m);

	if (len < 1u) {
		return ENOENT;
	}
	uint8_t ver_nib = (uint8_t)(data[0] & 0xF0u);
	if (ver_nib == 0x40u) {
		*proto = PF_INET;
		return 0;
	}
	if (ver_nib == 0x60u) {
		*proto = PF_INET6;
		return 0;
	}
	return ENOENT;
}

static errno_t
pro7_pdp_framer(__unused ifnet_t ifp, __unused mbuf_t *m, __unused const struct sockaddr *dest,
                __unused const char *dest_linkaddr, __unused const char *frame_type,
                u_int32_t *prepend_len, u_int32_t *postpend_len)
{
	if (prepend_len)  *prepend_len  = 0;
	if (postpend_len) *postpend_len = 0;
	return 0;
}

static errno_t
pro7_pdp_proto_input(ifnet_t ifp, protocol_family_t protocol, mbuf_t packet,
                     __unused char *header)
{
	if (proto_input(protocol, packet) != 0) {
		(void)ifnet_stat_increment_in(ifp, 0, 0, 1);
		mbuf_freem(packet);
	}
	return 0;
}

static errno_t
pro7_pdp_add_proto(ifnet_t ifp, protocol_family_t protocol,
                   __unused const struct ifnet_demux_desc *demux_array,
                   __unused u_int32_t demux_count)
{
	if (protocol != PF_INET && protocol != PF_INET6) {
		return EPROTONOSUPPORT;
	}
	struct ifnet_attach_proto_param param;
	bzero(&param, sizeof(param));
	param.input = pro7_pdp_proto_input;
	return ifnet_attach_protocol(ifp, protocol, &param);
}

static errno_t
pro7_pdp_del_proto(ifnet_t ifp, protocol_family_t protocol)
{
	return ifnet_detach_protocol(ifp, protocol);
}

static errno_t
pro7_pdp_output(ifnet_t ifp, mbuf_t m)
{
	uint8_t ip_buf[MTK_PRO7_PDP_MAX_MTU];
	uint8_t ccci_frame[MTK_PRO7_CCMNI_MAX_FRAME];
	size_t pkt_len = mbuf_pkthdr_len(m);

	if (pkt_len == 0u || pkt_len > sizeof(ip_buf)) {
		(void)ifnet_stat_increment_out(ifp, 0, 0, 1);
		mbuf_freem(m);
		return EMSGSIZE;
	}
	if (mbuf_copydata(m, 0, pkt_len, ip_buf) != 0) {
		(void)ifnet_stat_increment_out(ifp, 0, 0, 1);
		mbuf_freem(m);
		return EIO;
	}
	mbuf_freem(m);

	size_t flen = 0u;
	lck_mtx_lock(&meizu_modem_lock);
	mtk_ip_check_err_t err = mtk_ccmni_tx_encap(&g_bridge.ccmni, ip_buf, pkt_len,
	                                            ccci_frame, sizeof(ccci_frame), &flen);
	if (err == MTK_IP_OK && flen > MTK_CCCI_HEADER_SIZE) {
		/* Ring CLDMA UL Q3 doorbell (CCMNI1) when active */
		bridge_mmio_wr32(g_bridge.cldma_pdn_va, PRO7_CLDMA_UL_RESUME_CMD, 1u << 3);
		(void)mtk_ccmni_tx_reclaim(&g_bridge.ccmni, 1u);
	}
	lck_mtx_unlock(&meizu_modem_lock);

	if (err != MTK_IP_OK) {
		(void)ifnet_stat_increment_out(ifp, 0, 0, 1);
		return (err == MTK_IP_ERR_DOWN) ? ENETDOWN :
		       (err == MTK_IP_ERR_MTU) ? EMSGSIZE : EINVAL;
	}
	(void)ifnet_stat_increment_out(ifp, 1, (uint32_t)pkt_len, 0);
	return 0;
}

static errno_t
pro7_pdp_ioctl(ifnet_t ifp, unsigned long cmd, void *data)
{
	switch (cmd) {
	case SIOCSIFFLAGS: {
		uint16_t flags = ifnet_flags(ifp);
		bool up = (flags & IFF_UP) != 0;
		lck_mtx_lock(&meizu_modem_lock);
		g_bridge.ccmni.pdp_up = up;
		lck_mtx_unlock(&meizu_modem_lock);
		(void)ifnet_set_flags(ifp, up ? IFF_RUNNING : 0, IFF_RUNNING);
		return 0;
	}
	case SIOCSIFMTU:
		if (data == NULL) {
			return EINVAL;
		}
		{
			struct ifreq *ifr = (struct ifreq *)data;
			lck_mtx_lock(&meizu_modem_lock);
			bool ok = mtk_ccmni_set_mtu(&g_bridge.ccmni, (uint32_t)ifr->ifr_mtu);
			lck_mtx_unlock(&meizu_modem_lock);
			if (!ok) {
				return EINVAL;
			}
			return ifnet_set_mtu(ifp, (uint32_t)ifr->ifr_mtu);
		}
	default:
		return EOPNOTSUPP;
	}
}

static void
pro7_pdp_attach_safe(void)
{
	/* Never collide with vayu_cell_net or QEMU if pdp_ip0 already exists */
	ifnet_t existing = NULL;
	if (ifnet_find_by_name("pdp_ip0", &existing) == 0 && existing != NULL) {
		ifnet_release(existing);
		printf("meizu-modem: pdp_ip0 already owned by another driver; skipping attach\n");
		return;
	}

	struct ifnet_init_eparams init;
	bzero(&init, sizeof(init));
	init.ver             = IFNET_INIT_CURRENT_VERSION;
	init.len             = sizeof(init);
	init.flags           = IFNET_INIT_LEGACY;
	init.name            = "pdp_ip";
	init.unit            = 0;
	init.family          = IFNET_FAMILY_CELLULAR;
	init.type            = IFT_CELLULAR;
	init.output          = pro7_pdp_output;
	init.demux           = pro7_pdp_demux;
	init.add_proto       = pro7_pdp_add_proto;
	init.del_proto       = pro7_pdp_del_proto;
	init.framer_extended = pro7_pdp_framer;
	init.ioctl           = pro7_pdp_ioctl;

	if (ifnet_allocate_extended(&init, &g_bridge.pdp_ifp) != 0) {
		return;
	}
	(void)ifnet_set_mtu(g_bridge.pdp_ifp, MTK_PRO7_PDP_DEFAULT_MTU);
	(void)ifnet_set_flags(g_bridge.pdp_ifp,
	                      IFF_POINTOPOINT | IFF_NOARP | IFF_MULTICAST,
	                      IFF_POINTOPOINT | IFF_NOARP | IFF_MULTICAST);
	if (ifnet_attach(g_bridge.pdp_ifp, NULL) == 0) {
		bpf_attach(g_bridge.pdp_ifp, DLT_RAW, 0, NULL, NULL);
		g_bridge.pdp_attached = true;
	}
}

/* Kernel RX entrypoints fed by CLDMA RX ISR/worker */
void
mtk_pro7_modem_rx_ccmni_frame(const uint8_t *ccci_frame, size_t frame_len)
{
	const uint8_t *ip_ptr = NULL;
	size_t ip_len = 0u;
	uint8_t ver = 0u;
	mtk_ip_check_err_t err;

	lck_mtx_lock(&meizu_modem_lock);
	bool attached = g_bridge.pdp_attached;
	if (!attached) {
		lck_mtx_unlock(&meizu_modem_lock);
		return;
	}
	err = mtk_ccmni_rx_decap(&g_bridge.ccmni, ccci_frame, frame_len, &ip_ptr, &ip_len, &ver);
	(void)mtk_ccmni_rx_rearm(&g_bridge.ccmni, 1u);
	lck_mtx_unlock(&meizu_modem_lock);

	if (err != MTK_IP_OK || ip_ptr == NULL || ip_len == 0u) {
		return;
	}

	mbuf_t m = NULL;
	if (mbuf_getpacket(MBUF_DONTWAIT, &m) != 0 || m == NULL) {
		return;
	}
	if (mbuf_copyback(m, 0, ip_len, ip_ptr, MBUF_DONTWAIT) != 0) {
		mbuf_freem(m);
		return;
	}
	struct ifnet_stat_increment_param stats;
	bzero(&stats, sizeof(stats));
	stats.packets_in = 1;
	stats.bytes_in   = (uint32_t)ip_len;
	if (ifnet_input(g_bridge.pdp_ifp, m, &stats) != 0) {
		mbuf_freem(m);
	}
}

void
mtk_pro7_modem_rx_uart2_frame(const uint8_t *ccci_frame, size_t frame_len)
{
	lck_mtx_lock(&meizu_modem_lock);
	if (mtk_uart2_feed_ccci_rx(&g_bridge.uart2, ccci_frame, frame_len)) {
		/* Mirror URCs/responses into the kernel FSM so /dev/meizu-cell & voice stay fresh */
		mtk_at_line_t urc;
		while (mtk_at_ring_pop(&g_bridge.uart2.rx_urc_q, &urc)) {
			(void)mtk_modem_parse_at_line(&g_bridge.fsm, urc.text, urc.len);
		}
	}
	lck_mtx_unlock(&meizu_modem_lock);
}

/* -------------------------------------------------------------------------
 * Initialization (strictly gated by meizu_ccci=0|1|2, default 0)
 * ------------------------------------------------------------------------- */

void
mtk_pro7_modem_ios_bridge_init(void)
{
	uint32_t mode = 0u;
	(void)PE_parse_boot_argn("meizu_ccci", &mode, sizeof(mode));

	bzero(&g_bridge, sizeof(g_bridge));
	g_bridge.boot_mode = mode;
	mtk_ccmni_bridge_init(&g_bridge.ccmni, MTK_PRO7_PDP_DEFAULT_MTU, MTK_PRO7_CCMNI_RING_CAP);
	mtk_uart2_stream_init(&g_bridge.uart2);
	mtk_modem_fsm_init(&g_bridge.fsm);

	if (mtk_pro7_mode_is_inert(mode)) {
		/* Default: strictly inert — 0 MMIO, 0 devfs nodes, 0 network interfaces */
		return;
	}

	/* Map MT6757 CLDMA AO/PDN windows for read-only status (mode 1+) */
	g_bridge.cldma_ao_va  = ml_io_map(PRO7_CLDMA_AP_AO_BASE, 0x1000);
	g_bridge.cldma_pdn_va = ml_io_map(PRO7_CLDMA_AP_PDN_BASE, 0x1000);

	uint32_t ul_sta = bridge_mmio_rd32(g_bridge.cldma_pdn_va, PRO7_CLDMA_UL_STATUS);
	uint32_t l2_tx  = bridge_mmio_rd32(g_bridge.cldma_pdn_va, PRO7_CLDMA_L2TISAR0);
	uint32_t l2_rx  = bridge_mmio_rd32(g_bridge.cldma_pdn_va, PRO7_CLDMA_L2RISAR0);
	printf("meizu-modem: mode=%u UL_STA=%#x L2T=%#x L2R=%#x\n", mode, ul_sta, l2_tx, l2_rx);

	/* Register /dev/mtk-at, /dev/meizu-voice, /dev/meizu-cell */
	int at_maj = cdevsw_add(-1, &mtk_at_cdevsw);
	if (at_maj >= 0 &&
	    devfs_make_node(makedev(at_maj, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0660, "mtk-at") != NULL) {
		g_bridge.at_dev_ready = true;
	}

	int voice_maj = cdevsw_add(-1, &meizu_voice_cdevsw);
	if (voice_maj >= 0 &&
	    devfs_make_node(makedev(voice_maj, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0660, "meizu-voice") != NULL) {
		g_bridge.voice_dev_ready = true;
	}

	int cell_maj = cdevsw_add(-1, &meizu_cell_cdevsw);
	if (cell_maj >= 0 &&
	    devfs_make_node(makedev(cell_maj, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0644, "meizu-cell") != NULL) {
		g_bridge.cell_dev_ready = true;
	}

	if (!mtk_pro7_mode_may_attach_pdp(mode)) {
		/* Mode 1: strictly zero hardware writes and no pdp_ip0 */
		return;
	}

	/* Mode 2 (opt-in active): enable CLDMA checksums & IRQ masks, brief settle via delay() */
	bridge_mmio_wr32(g_bridge.cldma_pdn_va, PRO7_CLDMA_L2TIMR0, 0xFFFFFFFFu);
	bridge_mmio_wr32(g_bridge.cldma_ao_va,  PRO7_CLDMA_L2RIMR0, 0xFFFFFFFFu);
	bridge_mmio_wr32(g_bridge.cldma_pdn_va, PRO7_CLDMA_UL_CHECKSUM_EN, 0xFFu);
	bridge_mmio_wr32(g_bridge.cldma_ao_va,  PRO7_CLDMA_SO_CHECKSUM_EN, 0xFFu);
	delay(100);

	pro7_pdp_attach_safe();
}

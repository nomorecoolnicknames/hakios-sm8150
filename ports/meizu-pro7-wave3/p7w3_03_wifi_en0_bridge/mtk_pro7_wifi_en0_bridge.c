/*
 * mtk_pro7_wifi_en0_bridge.c — XNU-8796 bsd/dev/ Module Wiring Meizu PRO 7
 * MT6625L (wlan/gen2) Wi-Fi into iOS 16.5 en0, Apple80211 IOCTLs,
 * WPA2-PSK 4-Way EAPOL (vayu_wifi_rsn parity), and Outdoor Fail-CLOSED
 * Link-Loss Hygiene (F45-10 parity).
 *
 * STRICT SAFETY GATE:
 *   meizu_wifi=0|1 (default 0):
 *     When 0 (default): returns immediately without calling
 *     ifnet_allocate_extended / ifnet_attach -> ZERO overhead and NEVER
 *     steals en0 on Qualcomm vayu or QEMU!
 *
 * Sysctl Telemetry (under SYSCTL_DECL(_kern_meizu)):
 *   kern.meizu.wifi_sta   — Fail-CLOSED station state (matches kern.vayu_wifi_sta)
 *   kern.meizu.wifi_en0   — en0 interface, Apple80211, RSN & TX/RX counters
 *
 * Timing:
 *   Uses delay() only (NEVER clock_delay_usec).
 */

#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <net/bpf.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_ether.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
#include <sys/random.h>
#include <sys/sockio.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#include "mtk_pro7_wifi_en0_bridge_logic.h"

/* Wave-2 P7-02 MT6625L driver bridge entry points (mtk_pro7_wifi.c) */
extern int  mtk_pro7_wifi_bridge_scan(const uint8_t *ssid, uint8_t ssid_len, bool passive);
extern int  mtk_pro7_wifi_bridge_install_key(const uint8_t bssid[6], bool pairwise,
                                             uint8_t key_id, uint8_t cipher_id,
                                             const uint8_t *key, uint8_t key_len);
extern int  mtk_pro7_wifi_bridge_tx_eth(mbuf_t m, size_t len, bool is_1x_eapol);
extern void delay(int usec);

/* Shared kern.meizu sysctl parent node (defined in mtk_pro7_wifi.c) */
SYSCTL_DECL(_kern_meizu);

/* Exact iOS 16.5 Apple80211 ioctl envelope (bsd/dev/redwood_apple80211.c) */
struct mtk_pro7_apple80211req {
	char        req_if_name[16];
	int32_t     req_type;
	int32_t     req_val;
	uint32_t    req_len;
	user_addr_t req_data __attribute__((aligned(8)));
};

static LCK_GRP_DECLARE(pro7_en0_lck_grp, "meizu-pro7-en0");
static LCK_MTX_DECLARE(pro7_en0_lock, &pro7_en0_lck_grp);

typedef struct pro7_en0_dev {
	uint32_t              boot_enable;
	ifnet_t               ifp;
	mtk_pro7_en0_bridge_t bridge;
} pro7_en0_dev_t;

static pro7_en0_dev_t g_pro7_en0;

/* =========================================================================
 * 1. Monotonic Time, Randomness & Kernel Event Helpers
 * ========================================================================= */

static uint64_t
pro7_en0_now_ms(__unused void *opaque)
{
	uint64_t abstime = mach_absolute_time();
	uint64_t nsec = 0u;
	absolutetime_to_nanoseconds(abstime, &nsec);
	return nsec / 1000000ULL;
}

static void
pro7_en0_random_bytes(__unused void *opaque, uint8_t *buf, size_t len)
{
	if (buf && len > 0u) {
		read_random(buf, (u_int)len);
	}
}

static void
pro7_en0_post_dl_event(ifnet_t ifp, uint32_t code)
{
	if (ifp == NULL) {
		return;
	}
	_Alignas(struct kern_event_msg) char msg_buf[sizeof(struct kern_event_msg) + sizeof(struct net_event_data)];
	memset(msg_buf, 0, sizeof(msg_buf));
	struct kern_event_msg *hdr = (struct kern_event_msg *)msg_buf;
	struct net_event_data *ned = (struct net_event_data *)(hdr + 1);

	hdr->total_size   = sizeof(msg_buf);
	hdr->vendor_code  = KEV_VENDOR_APPLE;
	hdr->kev_class    = KEV_NETWORK_CLASS;
	hdr->kev_subclass = KEV_DL_SUBCLASS;
	hdr->event_code   = code;
	ned->if_family    = ifnet_family(ifp);
	ned->if_unit      = ifnet_unit(ifp);
	strlcpy(ned->if_name, ifnet_name(ifp), IFNAMSIZ);
	ifnet_event(ifp, hdr);
}

static void
pro7_en0_a80211_event(__unused void *opaque, uint32_t evt_code, const void *data, size_t len)
{
	char ifname[16];
	memset(ifname, 0, sizeof(ifname));
	strlcpy(ifname, "en0", sizeof(ifname));

	struct kev_msg msg;
	memset(&msg, 0, sizeof(msg));
	msg.vendor_code  = KEV_VENDOR_APPLE;
	msg.kev_class    = KEV_IEEE80211_CLASS;
	msg.kev_subclass = 1u;
	msg.event_code   = evt_code;
	msg.dv[0].data_ptr    = ifname;
	msg.dv[0].data_length = sizeof(ifname);
	if (data != NULL && len > 0u) {
		msg.dv[1].data_ptr    = __DECONST(void *, data);
		msg.dv[1].data_length = (u_int32_t)len;
	}
	(void)kev_post_msg(&msg);
}

/* =========================================================================
 * 2. MT6625L Hardware & BSD en0 Callbacks
 * ========================================================================= */

static int
pro7_en0_hw_scan(__unused void *opaque, const uint8_t *ssid, uint8_t ssid_len, bool passive)
{
	return mtk_pro7_wifi_bridge_scan(ssid, ssid_len, passive);
}

static int
pro7_en0_hw_install_key(__unused void *opaque, const uint8_t bssid[6], bool pairwise,
                        uint8_t key_id, uint8_t cipher_id,
                        const uint8_t *key, uint8_t key_len)
{
	return mtk_pro7_wifi_bridge_install_key(bssid, pairwise, key_id, cipher_id, key, key_len);
}

static int
pro7_en0_hw_remove_key(__unused void *opaque, const uint8_t bssid[6], bool pairwise, uint8_t key_id)
{
	uint8_t zero_key[16];
	memset(zero_key, 0, sizeof(zero_key));
	/* Overwrite key slot with zeroes to guarantee fail-CLOSED hardware key wipe */
	return mtk_pro7_wifi_bridge_install_key(bssid, pairwise, key_id,
	                                        MTK_PRO7_BRIDGE_CIPHER_NONE,
	                                        zero_key, sizeof(zero_key));
}

static int
pro7_en0_hw_tx_eth(__unused void *opaque, const uint8_t *eth_frame, size_t len, bool is_1x_eapol)
{
	unsigned int chunks = 1u;
	mbuf_t m = NULL;
	if (!eth_frame || len < ETHER_HDR_LEN || len > MTK_PRO7_EN0_FRAME_MAX) {
		return EINVAL;
	}
	if (mbuf_allocpacket(MBUF_DONTWAIT, len, &chunks, &m) != 0 || m == NULL) {
		return ENOBUFS;
	}
	if (mbuf_copyback(m, 0, len, eth_frame, MBUF_DONTWAIT) != 0) {
		mbuf_freem(m);
		return EIO;
	}
	int rc = mtk_pro7_wifi_bridge_tx_eth(m, len, is_1x_eapol);
	mbuf_freem(m);
	return rc;
}

static void
pro7_en0_rx_to_stack(void *opaque, const uint8_t *eth_frame, size_t len)
{
	pro7_en0_dev_t *dev = (pro7_en0_dev_t *)opaque;
	if (!dev || dev->ifp == NULL || !eth_frame || len < ETHER_HDR_LEN || len > MTK_PRO7_EN0_FRAME_MAX) {
		return;
	}
	unsigned int chunks = 1u;
	mbuf_t m = NULL;
	if (mbuf_allocpacket(MBUF_DONTWAIT, len, &chunks, &m) != 0 || m == NULL) {
		return;
	}
	if (mbuf_copyback(m, 0, len, eth_frame, MBUF_DONTWAIT) != 0) {
		mbuf_freem(m);
		return;
	}
	char *hdr = mbuf_data(m);
	mbuf_pkthdr_setrcvif(m, dev->ifp);
	mbuf_pkthdr_setheader(m, hdr);
	mbuf_pkthdr_adjustlen(m, -ETHER_HDR_LEN);
	mbuf_setdata(m, hdr + ETHER_HDR_LEN, len - ETHER_HDR_LEN);
	bpf_tap_in(dev->ifp, DLT_EN10MB, m, hdr, ETHER_HDR_LEN);
	struct ifnet_stat_increment_param stats;
	memset(&stats, 0, sizeof(stats));
	stats.packets_in = 1u;
	stats.bytes_in   = (uint32_t)len;
	(void)ifnet_input(dev->ifp, m, &stats);
}

/* F45-10 parity: sync BSD en0 IFF_RUNNING & post KEV_DL_LINK_ON/OFF immediately */
static void
pro7_en0_sync_link_state(void *opaque, bool up, __unused bool involuntary, __unused uint32_t reason)
{
	pro7_en0_dev_t *dev = (pro7_en0_dev_t *)opaque;
	if (!dev || dev->ifp == NULL) {
		return;
	}
	bool iff_up = (ifnet_flags(dev->ifp) & IFF_UP) != 0;
	bool run    = mtk_pro7_b_ifnet_should_run(iff_up, up);
	if (!up) {
		/* Fail-CLOSED: immediately clear IFF_RUNNING so configd/wifid drop ghost Wi-Fi icon */
		(void)ifnet_set_flags(dev->ifp, 0, IFF_RUNNING);
	} else {
		(void)ifnet_set_flags(dev->ifp, run ? IFF_RUNNING : 0, IFF_RUNNING);
	}
	pro7_en0_post_dl_event(dev->ifp, up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF);
}

/* =========================================================================
 * 3. Apple80211 Kernel IOCTL Wrapper (copyin/copyout <-> freestanding logic)
 * ========================================================================= */

static errno_t
pro7_en0_apple80211_ioctl(pro7_en0_dev_t *dev, u_long cmd, void *data)
{
	if (!dev || dev->boot_enable == 0u || data == NULL) {
		return ENXIO;
	}
	if (cmd != (u_long)MTK_PRO7_SIOCGA80211 && cmd != (u_long)MTK_PRO7_SIOCSA80211) {
		return EOPNOTSUPP;
	}
	struct mtk_pro7_apple80211req *req = (struct mtk_pro7_apple80211req *)data;
	bool is_set = (cmd == (u_long)MTK_PRO7_SIOCSA80211);

	/* Bounded scratch allocation for caller payload (max 5456B SCAN_REQ) */
	uint32_t buf_len = req->req_len;
	if (buf_len > 16384u) {
		return EINVAL;
	}
	void *kbuf = NULL;
	if (buf_len > 0u && req->req_data != USER_ADDR_NULL) {
		kbuf = kalloc_data(buf_len, Z_WAITOK | Z_ZERO);
		if (kbuf == NULL) {
			return ENOMEM;
		}
		if (is_set || req->req_type == MTK_PRO7_A80211_IOC_SCAN_RESULT ||
		    req->req_type == MTK_PRO7_A80211_IOC_CURRENT_NETWORK) {
			int cerr = copyin(req->req_data, kbuf, buf_len);
			if (cerr != 0) {
				kfree_data(kbuf, buf_len);
				return cerr;
			}
		}
	}

	int rc = 0;
	uint32_t io_len = buf_len;
	lck_mtx_lock(&pro7_en0_lock);
	if (is_set) {
		rc = mtk_pro7_a80211_set(&dev->bridge, req->req_type, kbuf, io_len);
	} else {
		rc = mtk_pro7_a80211_get(&dev->bridge, req->req_type, &req->req_val, kbuf, &io_len);
	}
	lck_mtx_unlock(&pro7_en0_lock);

	if (!is_set && rc == 0 && kbuf != NULL && req->req_data != USER_ADDR_NULL) {
		uint32_t out_n = (io_len < buf_len) ? io_len : buf_len;
		int cerr = copyout(kbuf, req->req_data, out_n);
		if (cerr != 0) {
			rc = cerr;
		} else if (req->req_type == MTK_PRO7_A80211_IOC_SSID) {
			req->req_len = io_len;
		}
	}
	if (kbuf != NULL) {
		mtk_pro7_b_zero_secret(kbuf, buf_len);
		kfree_data(kbuf, buf_len);
	}
	return (errno_t)rc;
}

/* =========================================================================
 * 4. XNU-8796 BSD en0 Interface Callbacks (ifnet_output & ifnet_ioctl)
 * ========================================================================= */

static errno_t
pro7_en0_output(ifnet_t ifp, mbuf_t packet)
{
	pro7_en0_dev_t *dev = (pro7_en0_dev_t *)ifnet_softc(ifp);
	size_t len = mbuf_pkthdr_len(packet);
	uint8_t frame[MTK_PRO7_EN0_FRAME_MAX];
	int rc = ENXIO;

	if (dev && dev->boot_enable != 0u && len >= ETHER_HDR_LEN && len <= sizeof(frame)) {
		if (mbuf_copydata(packet, 0, len, frame) == 0) {
			bpf_tap_out(ifp, DLT_EN10MB, packet, NULL, 0);
			lck_mtx_lock(&pro7_en0_lock);
			rc = mtk_pro7_en0_bridge_tx_eth(&dev->bridge, frame, len);
			lck_mtx_unlock(&pro7_en0_lock);
		} else {
			rc = EIO;
		}
	}
	if (rc == 0) {
		ifnet_stat_increment_out(ifp, 1u, (uint32_t)len, 0u);
	} else {
		ifnet_stat_increment_out(ifp, 0u, 0u, 1u);
	}
	mbuf_freem(packet);
	return 0;
}

static errno_t
pro7_en0_ioctl(ifnet_t ifp, u_long cmd, void *data)
{
	pro7_en0_dev_t *dev = (pro7_en0_dev_t *)ifnet_softc(ifp);
	const int media[1] = { IFM_IEEE80211 | IFM_AUTO };
	struct ifreq *ifr = (struct ifreq *)data;
	struct ifmediareq *mr = (struct ifmediareq *)data;
	errno_t error = 0;

	if (!dev || dev->boot_enable == 0u) {
		return ENXIO;
	}

	switch (cmd) {
	case SIOCSIFADDR:
		(void)ifnet_set_flags(ifp, IFF_UP, IFF_UP);
		lck_mtx_lock(&pro7_en0_lock);
		dev->bridge.iff_up = true;
		dev->bridge.iff_running = mtk_pro7_b_ifnet_should_run(true, dev->bridge.link_up);
		(void)ifnet_set_flags(ifp, dev->bridge.iff_running ? IFF_RUNNING : 0, IFF_RUNNING);
		lck_mtx_unlock(&pro7_en0_lock);
		break;

	case SIOCSIFFLAGS: {
		bool iff_up = (ifnet_flags(ifp) & IFF_UP) != 0;
		lck_mtx_lock(&pro7_en0_lock);
		dev->bridge.iff_up = iff_up;
		bool run = mtk_pro7_b_ifnet_should_run(iff_up, dev->bridge.link_up);
		dev->bridge.iff_running = run;
		(void)ifnet_set_flags(ifp, run ? IFF_RUNNING : 0, IFF_RUNNING);
		lck_mtx_unlock(&pro7_en0_lock);
		break;
	}
	case SIOCGIFMEDIA32:
	case SIOCGIFMEDIA64: {
		user_addr_t ulist = (cmd == SIOCGIFMEDIA64)
		                  ? ((struct ifmediareq64 *)mr)->ifmu_ulist
		                  : CAST_USER_ADDR_T(((struct ifmediareq32 *)mr)->ifmu_ulist);
		lck_mtx_lock(&pro7_en0_lock);
		bool up = dev->bridge.link_up;
		lck_mtx_unlock(&pro7_en0_lock);
		mr->ifm_active  = media[0];
		mr->ifm_current = media[0];
		mr->ifm_mask    = 0;
		mr->ifm_status  = IFM_AVALID | (up ? IFM_ACTIVE : 0);
		if (ulist != USER_ADDR_NULL && mr->ifm_count > 0) {
			error = copyout(media, ulist, sizeof(media));
		}
		mr->ifm_count = 1;
		break;
	}
	case SIOCGIFDEVMTU:
		ifr->ifr_devmtu.ifdm_current = (int)ifnet_mtu(ifp);
		ifr->ifr_devmtu.ifdm_max     = ETHERMTU;
		ifr->ifr_devmtu.ifdm_min     = IF_MINMTU;
		break;

	case SIOCSIFMTU:
		error = (ifr->ifr_mtu > ETHERMTU || ifr->ifr_mtu < IF_MINMTU)
		      ? EINVAL
		      : ifnet_set_mtu(ifp, (uint32_t)ifr->ifr_mtu);
		break;

	case SIOCADDMULTI:
	case SIOCDELMULTI:
		break;

	default:
		error = pro7_en0_apple80211_ioctl(dev, cmd, data);
		break;
	}
	return error;
}

/* =========================================================================
 * 5. External Driver Hooks (RX Ethernet, Beacon/Loss Watchdog, Init)
 * ========================================================================= */

void mtk_pro7_wifi_en0_rx_eth(const uint8_t *eth_frame, size_t len);
void mtk_pro7_wifi_en0_on_link_loss(bool involuntary, uint32_t reason);
void mtk_pro7_wifi_en0_tick(void);
void mtk_pro7_wifi_en0_bridge_init(void);

void
mtk_pro7_wifi_en0_rx_eth(const uint8_t *eth_frame, size_t len)
{
	if (g_pro7_en0.boot_enable == 0u || !eth_frame || len < ETHER_HDR_LEN) {
		return;
	}
	lck_mtx_lock(&pro7_en0_lock);
	(void)mtk_pro7_en0_bridge_rx_eth(&g_pro7_en0.bridge, eth_frame, len);
	lck_mtx_unlock(&pro7_en0_lock);
}

void
mtk_pro7_wifi_en0_on_link_loss(bool involuntary, uint32_t reason)
{
	if (g_pro7_en0.boot_enable == 0u) {
		return;
	}
	lck_mtx_lock(&pro7_en0_lock);
	mtk_pro7_en0_bridge_link_loss(&g_pro7_en0.bridge, involuntary, reason);
	lck_mtx_unlock(&pro7_en0_lock);
}

void
mtk_pro7_wifi_en0_tick(void)
{
	if (g_pro7_en0.boot_enable == 0u) {
		return;
	}
	lck_mtx_lock(&pro7_en0_lock);
	(void)mtk_pro7_en0_bridge_tick(&g_pro7_en0.bridge, pro7_en0_now_ms(NULL),
	                               MTK_PRO7_BSS_STALE_DEFAULT_MS);
	lck_mtx_unlock(&pro7_en0_lock);
}

/* =========================================================================
 * 6. Sysctl Telemetry (kern.meizu.wifi_sta & kern.meizu.wifi_en0)
 * ========================================================================= */

static int
sysctl_meizu_wifi_sta(__unused struct sysctl_oid *oidp, __unused void *arg1,
                      __unused int arg2, struct sysctl_req *req)
{
	char text[256];
	lck_mtx_lock(&pro7_en0_lock);
	uint32_t sta_state = mtk_pro7_en0_bridge_wifi_sta_state(&g_pro7_en0.bridge);
	bool active = (sta_state != 0u);
	snprintf(text, sizeof(text),
	         "state=%u active=%u enabled=%u linked=%u keyed=%u chan=%u band=%s "
	         "rssi=%d noise=%d ssid_len=%u bss=%u pruned=%u losses=%u\n",
	         sta_state,
	         active ? 1u : 0u,
	         g_pro7_en0.boot_enable,
	         g_pro7_en0.bridge.link_up ? 1u : 0u,
	         (g_pro7_en0.bridge.rsn.state == MTK_PRO7_RSN_KEYED) ? 1u : 0u,
	         (unsigned)g_pro7_en0.bridge.cur_channel,
	         (g_pro7_en0.bridge.cur_channel > 0u && g_pro7_en0.bridge.cur_channel <= 14u) ? "2.4" : "5",
	         (int)g_pro7_en0.bridge.cur_rssi_dbm,
	         MTK_PRO7_BRIDGE_NOISE_FLOOR_DBM,
	         (unsigned)g_pro7_en0.bridge.cur_ssid_len,
	         g_pro7_en0.bridge.bss_count,
	         g_pro7_en0.bridge.bss_pruned_count,
	         g_pro7_en0.bridge.link_loss_count);
	lck_mtx_unlock(&pro7_en0_lock);
	return SYSCTL_OUT(req, text, strlen(text) + 1u);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, wifi_sta,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, sysctl_meizu_wifi_sta, "A",
            "Meizu PRO 7 fail-CLOSED Wi-Fi STA state (kern.vayu_wifi_sta parity)");

static int
sysctl_meizu_wifi_en0(__unused struct sysctl_oid *oidp, __unused void *arg1,
                      __unused int arg2, struct sysctl_req *req)
{
	char text[256];
	lck_mtx_lock(&pro7_en0_lock);
	snprintf(text, sizeof(text),
	         "enabled=%u attached=%u iff_up=%u iff_run=%u rsn=%u "
	         "tx_ok=%llu tx_drop=%llu rx_ok=%llu rx_drop=%llu "
	         "eapol_tx=%llu eapol_rx=%llu ioctl_g=%u ioctl_s=%u\n",
	         g_pro7_en0.boot_enable,
	         g_pro7_en0.bridge.en0_attached ? 1u : 0u,
	         g_pro7_en0.bridge.iff_up ? 1u : 0u,
	         g_pro7_en0.bridge.iff_running ? 1u : 0u,
	         (unsigned)g_pro7_en0.bridge.rsn.state,
	         g_pro7_en0.bridge.tx_eth_ok,
	         g_pro7_en0.bridge.tx_eth_drop,
	         g_pro7_en0.bridge.rx_eth_ok,
	         g_pro7_en0.bridge.rx_eth_drop,
	         g_pro7_en0.bridge.tx_eapol_ok,
	         g_pro7_en0.bridge.rx_eapol_ok,
	         g_pro7_en0.bridge.ioctl_get_count,
	         g_pro7_en0.bridge.ioctl_set_count);
	lck_mtx_unlock(&pro7_en0_lock);
	return SYSCTL_OUT(req, text, strlen(text) + 1u);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, wifi_en0,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, sysctl_meizu_wifi_en0, "A",
            "Meizu PRO 7 MT6625L en0 / Apple80211 / RSN bridge telemetry");

/* =========================================================================
 * 7. Module Init (Strictly Gated on meizu_wifi=1; Never Steals en0 Otherwise)
 * ========================================================================= */

void
mtk_pro7_wifi_en0_bridge_init(void)
{
	uint32_t enable = 0u;
	(void)PE_parse_boot_argn("meizu_wifi", &enable, sizeof(enable));

	lck_mtx_lock(&pro7_en0_lock);
	memset(&g_pro7_en0, 0, sizeof(g_pro7_en0));
	g_pro7_en0.boot_enable = (enable != 0u) ? 1u : 0u;

	mtk_pro7_en0_ops_t ops = {
		.opaque         = &g_pro7_en0,
		.hw_scan        = pro7_en0_hw_scan,
		.hw_join        = NULL,
		.hw_disassoc    = NULL,
		.hw_install_key = pro7_en0_hw_install_key,
		.hw_remove_key  = pro7_en0_hw_remove_key,
		.hw_tx_eth      = pro7_en0_hw_tx_eth,
		.en0_rx_eth     = pro7_en0_rx_to_stack,
		.en0_link_state = pro7_en0_sync_link_state,
		.a80211_event   = pro7_en0_a80211_event,
		.random_bytes   = pro7_en0_random_bytes,
		.now_ms         = pro7_en0_now_ms,
	};
	mtk_pro7_en0_bridge_init(&g_pro7_en0.bridge, g_pro7_en0.boot_enable != 0u, NULL, &ops);

	if (g_pro7_en0.boot_enable == 0u) {
		/* STRICT ZERO-INTERFERENCE DEFAULT: never allocate or attach en0 */
		lck_mtx_unlock(&pro7_en0_lock);
		printf("meizu_pro7_en0: inert (meizu_wifi=0; en0 untouched)\n");
		return;
	}

	/* Bounded settle delay before attaching BSD en0 (uses delay(), never clock_delay_usec) */
	delay(100);

	static const char uniqueid[] = "meizu-pro7-en0";
	struct ifnet_init_eparams init;
	memset(&init, 0, sizeof(init));
	init.ver             = IFNET_INIT_CURRENT_VERSION;
	init.len             = sizeof(init);
	init.flags           = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
	init.uniqueid        = uniqueid;
	init.uniqueid_len    = (uint32_t)(sizeof(uniqueid) - 1u);
	init.name            = "en";
	init.unit            = 0u;
	init.softc           = &g_pro7_en0;
	init.family          = IFNET_FAMILY_ETHERNET;
	init.subfamily       = IFNET_SUBFAMILY_WIFI;
	init.type            = IFT_ETHER;
	init.output          = pro7_en0_output;
	init.demux           = ether_demux;
	init.add_proto       = ether_add_proto;
	init.del_proto       = ether_del_proto;
	init.check_multi     = ether_check_multi;
	init.framer_extended = ether_frameout_extended;
	init.ioctl           = pro7_en0_ioctl;
	init.broadcast_addr  = etherbroadcastaddr;
	init.broadcast_len   = ETHER_ADDR_LEN;

	ifnet_t ifp = NULL;
	errno_t err = ifnet_allocate_extended(&init, &ifp);
	if (err != 0 || ifp == NULL) {
		lck_mtx_unlock(&pro7_en0_lock);
		printf("meizu_pro7_en0: ifnet_allocate_extended failed (%d)\n", err);
		return;
	}

	(void)ifnet_set_capabilities_enabled(ifp, 0, (uint32_t)-1);
	(void)ifnet_set_addrlen(ifp, ETHER_ADDR_LEN);
	(void)ifnet_set_baudrate(ifp, 150u * 1000u * 1000u);
	(void)ifnet_set_mtu(ifp, ETHERMTU);
	(void)ifnet_set_flags(ifp, IFF_BROADCAST | IFF_MULTICAST | IFF_SIMPLEX, 0xFFFFu);
	(void)ifnet_set_hdrlen(ifp, ETHER_HDR_LEN);
	(void)ifnet_set_offload(ifp, 0);

	err = ifnet_attach(ifp, NULL);
	if (err != 0) {
		ifnet_release(ifp);
		lck_mtx_unlock(&pro7_en0_lock);
		printf("meizu_pro7_en0: ifnet_attach failed (%d)\n", err);
		return;
	}

	(void)ifnet_set_lladdr(ifp, g_pro7_en0.bridge.sta_mac, ETHER_ADDR_LEN);
	bpfattach(ifp, DLT_EN10MB, ETHER_HDR_LEN);
	g_pro7_en0.ifp                 = ifp;
	g_pro7_en0.bridge.en0_attached = true;
	lck_mtx_unlock(&pro7_en0_lock);

	printf("meizu_pro7_en0: en0 attached (MT6625L wlan/gen2, RSN selftest=%u, link=down)\n",
	       g_pro7_en0.bridge.rsn.selftest_ok ? 1u : 0u);
}

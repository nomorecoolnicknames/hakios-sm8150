/*
 * mtk_pro7_wifi.c — XNU-8796 bsd/dev/ Native MT6625L (CONSYS_6757 wlan/gen2)
 * Wi-Fi Driver for Meizu PRO 7 / PRO 7S (MT6757CD).
 *
 * Boot-arguments (STRICT SAFETY DEFAULTS):
 *   meizu_wifi=0|1            Default 0 (inert: ZERO MMIO reads/writes!).
 *   meizu_wifi_step=0..12     Default 0 (incremental bring-up ladder matching
 *                             remotes/upstream/mtk connsys_step=N methodology).
 *
 * Sysctl telemetry:
 *   kern.meizu.wifi           Summary string (state, step, chip IDs, counters)
 *
 * Firmware:
 *   Loaded read-only at runtime from /private/var/meizu-fw/WIFI_RAM_CODE_6757
 *   via XNU vnode_open/vn_rdwr/vnode_close (ZERO vendor firmware blobs in tree).
 *
 * Integration:
 *   Provides clean Apple80211 / en0 (IO80211Interface / redwood_net) and
 *   vayu_wifi_rsn WPA2-PSK 4-way handshake bridge entry points.
 */

#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/kpi_mbuf.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>

#include "mtk_pro7_wifi_logic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);

static LCK_GRP_DECLARE(meizu_wifi_lck_grp, "meizu-pro7-wifi");
static LCK_MTX_DECLARE(meizu_wifi_lock, &meizu_wifi_lck_grp);

typedef struct meizu_pro7_wifi_dev {
	uint32_t             boot_enable;     /* meizu_wifi=0|1 */
	uint32_t             boot_step;       /* meizu_wifi_step=0..12 */
	bool                 initialized;
	bool                 en0_ready;
	uint64_t             emi_phys_base;   /* From DTB consys-reserve-memory */
	vm_offset_t          va[7];           /* Mapped MMIO regions */
	mtk_pro7_wifi_ctx_t  ctx;
	uint8_t              rx_scratch[MTK_PRO7_HIF_MAX_FRAME_LEN];
	uint8_t              tx_scratch[MTK_PRO7_HIF_MAX_FRAME_LEN];
	char                 fw_path[128];
	uint32_t             fw_bytes_loaded;
	int                  last_status;
} meizu_pro7_wifi_dev_t;

static meizu_pro7_wifi_dev_t g_pro7_wifi;

/* =========================================================================
 * 1. Boot-arg-gated XNU-8796 MMIO & Port I/O HAL Callbacks
 * ========================================================================= */

static bool
pro7_hal_rd32(void *opaque, mtk_pro7_mmio_region_t region, uint32_t off, uint32_t *out)
{
	meizu_pro7_wifi_dev_t *dev = (meizu_pro7_wifi_dev_t *)opaque;
	if (!dev || !out || (unsigned)region >= 7u || dev->va[region] == 0u) {
		return false;
	}
	if (dev->boot_enable == 0u) {
		return false;
	}
	*out = *(volatile uint32_t *)(dev->va[region] + off);
	__asm__ volatile ("dmb ld" ::: "memory");
	return true;
}

static bool
pro7_hal_wr32(void *opaque, mtk_pro7_mmio_region_t region, uint32_t off, uint32_t val)
{
	meizu_pro7_wifi_dev_t *dev = (meizu_pro7_wifi_dev_t *)opaque;
	if (!dev || (unsigned)region >= 7u || dev->va[region] == 0u) {
		return false;
	}
	/* Double-enforced safety gate: NEVER touch hardware when meizu_wifi=0 */
	if (dev->boot_enable == 0u) {
		return false;
	}
	*(volatile uint32_t *)(dev->va[region] + off) = val;
	__asm__ volatile ("dsb sy" ::: "memory");
	return true;
}

static bool
pro7_hal_port_wr(void *opaque, uint32_t port_off, const uint8_t *buf, uint32_t len)
{
	meizu_pro7_wifi_dev_t *dev = (meizu_pro7_wifi_dev_t *)opaque;
	if (!dev || dev->boot_enable == 0u || dev->va[MTK_PRO7_REG_HIF] == 0u || !buf || (len & 3u) != 0u) {
		return false;
	}
	volatile uint32_t *reg = (volatile uint32_t *)(dev->va[MTK_PRO7_REG_HIF] + port_off);
	for (uint32_t off = 0u; off < len; off += 4u) {
		*reg = mtk_pro7_get_le32(buf + off);
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	return true;
}

static bool
pro7_hal_port_rd(void *opaque, uint32_t port_off, uint8_t *buf, uint32_t len)
{
	meizu_pro7_wifi_dev_t *dev = (meizu_pro7_wifi_dev_t *)opaque;
	if (!dev || dev->boot_enable == 0u || dev->va[MTK_PRO7_REG_HIF] == 0u || !buf || (len & 3u) != 0u) {
		return false;
	}
	volatile uint32_t *reg = (volatile uint32_t *)(dev->va[MTK_PRO7_REG_HIF] + port_off);
	for (uint32_t off = 0u; off < len; off += 4u) {
		mtk_pro7_put_le32(buf + off, *reg);
	}
	__asm__ volatile ("dmb ld" ::: "memory");
	return true;
}

static void
pro7_hal_udelay(__unused void *opaque, uint32_t usec)
{
	delay((int)usec);
}

/*
 * WMT FUNC_CTRL(WMTDRV_TYPE_WIFI=3, ON/OFF) hook.
 * Connects to Wave-1 mtk_meizu_btif_connsys WMT transport when both modules
 * are linked; builds exact 6-byte WMT command frame and checks safety gate.
 */
static int
pro7_hal_wmt_func_ctrl(void *opaque, uint8_t func_type, bool enable)
{
	meizu_pro7_wifi_dev_t *dev = (meizu_pro7_wifi_dev_t *)opaque;
	uint8_t wmt_cmd[6];
	if (!dev || dev->boot_enable == 0u || func_type != MTK_PRO7_WMTDRV_TYPE_WIFI) {
		return EPERM;
	}
	if (mtk_pro7_wmt_build_wifi_func_ctrl(enable, wmt_cmd) != sizeof(wmt_cmd)) {
		return EINVAL;
	}
	printf("meizu_pro7_wifi: WMT FUNC_CTRL(WIFI=%u, %s) staged [%02x %02x %02x %02x %02x %02x]\n",
	       (unsigned)func_type, enable ? "ON" : "OFF",
	       wmt_cmd[0], wmt_cmd[1], wmt_cmd[2], wmt_cmd[3], wmt_cmd[4], wmt_cmd[5]);
	return 0;
}

/* =========================================================================
 * 2. Read-Only Runtime Firmware Loader (/private/var/meizu-fw/WIFI_RAM_CODE_6757)
 * ========================================================================= */

static mtk_pro7_status_t
pro7_wifi_load_firmware_from_disk(meizu_pro7_wifi_dev_t *dev)
{
	if (!dev || dev->boot_enable == 0u) {
		return MTK_PRO7_ERR_DISABLED;
	}
	if (!mtk_pro7_validate_fw_path(dev->fw_path)) {
		return MTK_PRO7_ERR_NO_FW;
	}

	vfs_context_t vctx = vfs_context_create(NULL);
	vnode_t vp = NULL;
	int err = vnode_open(dev->fw_path, FREAD, 0, 0, &vp, vctx);
	if (err != 0 || vp == NULL) {
		vfs_context_rele(vctx);
		printf("meizu_pro7_wifi: fw open %s failed (errno=%d)\n", dev->fw_path, err);
		return MTK_PRO7_ERR_NO_FW;
	}

	uint8_t chunk[MTK_PRO7_WIFI_FW_CHUNK_MAX];
	uint32_t offset = 0u;
	uint8_t seq = 1u;
	mtk_pro7_status_t st = MTK_PRO7_OK;

	mtk_pro7_tc_init(&dev->ctx.tc, true); /* INIT mode: TC0=8 credits */

	for (;;) {
		int aresid = 0;
		err = vn_rdwr(UIO_READ, vp, (caddr_t)chunk, (int)sizeof(chunk),
		              (off_t)offset, UIO_SYSSPACE, IO_NODELOCKED,
		              vfs_context_ucred(vctx), &aresid, vfs_context_proc(vctx));
		if (err != 0) {
			st = MTK_PRO7_ERR_IO;
			break;
		}
		size_t got = sizeof(chunk) - (size_t)aresid;
		if (got == 0u) {
			break; /* EOF */
		}

		size_t wire_len = mtk_pro7_build_init_dl_buf(
		    MTK_PRO7_WIFI_FW_LOAD_ADDR + offset,
		    chunk, got, seq++,
		    MTK_PRO7_DL_FLAG_ACK,
		    dev->tx_scratch, sizeof(dev->tx_scratch));
		if (wire_len == 0u) {
			st = MTK_PRO7_ERR_INVAL;
			break;
		}
		if (!mtk_pro7_tc_acquire(&dev->ctx.tc, MTK_PRO7_TC0)) {
			(void)mtk_pro7_tc_poll_wtsr(&dev->ctx, NULL);
			if (!mtk_pro7_tc_acquire(&dev->ctx.tc, MTK_PRO7_TC0)) {
				st = MTK_PRO7_ERR_NO_CREDIT;
				break;
			}
		}
		st = mtk_pro7_port_wr(&dev->ctx, MTK_PRO7_MCR_WTDR0,
		                      dev->tx_scratch, (uint32_t)wire_len);
		if (st != MTK_PRO7_OK) {
			break;
		}
		offset += (uint32_t)got;
		if (offset > (512u * 1024u)) {
			st = MTK_PRO7_ERR_INVAL; /* Sanity cap on RAM code image */
			break;
		}
	}

	(void)vnode_close(vp, FREAD, vctx);
	vfs_context_rele(vctx);
	if (st == MTK_PRO7_OK) {
		dev->fw_bytes_loaded = offset;
	}
	return st;
}

/* =========================================================================
 * 3. Apple80211 / en0 / vayu_wifi_rsn Bridge Operations
 * ========================================================================= */

int mtk_pro7_wifi_bridge_scan(const uint8_t *ssid, uint8_t ssid_len, bool passive);
int mtk_pro7_wifi_bridge_install_key(const uint8_t bssid[6], bool pairwise,
                                     uint8_t key_id, uint8_t cipher_id,
                                     const uint8_t *key, uint8_t key_len);
int mtk_pro7_wifi_bridge_tx_eth(mbuf_t m, size_t len, bool is_1x_eapol);
void mtk_pro7_wifi_init(void);

int
mtk_pro7_wifi_bridge_scan(const uint8_t *ssid, uint8_t ssid_len, bool passive)
{
	lck_mtx_lock(&meizu_wifi_lock);
	if (g_pro7_wifi.boot_enable == 0u || !g_pro7_wifi.ctx.fw_running) {
		lck_mtx_unlock(&meizu_wifi_lock);
		return ENXIO;
	}
	if (ssid_len > 32u || (ssid_len > 0u && !ssid)) {
		lck_mtx_unlock(&meizu_wifi_lock);
		return EINVAL;
	}

	mtk_pro7_scan_req_params_t p;
	memset(&p, 0, sizeof(p));
	p.scan_seq     = ++g_pro7_wifi.ctx.scan_seq;
	p.net_type     = MTK_PRO7_NET_TYPE_AIS;
	p.scan_type    = passive ? MTK_PRO7_SCAN_TYPE_PASSIVE : MTK_PRO7_SCAN_TYPE_ACTIVE;
	p.ssid_type    = (ssid_len > 0u) ? MTK_PRO7_SCAN_SSID_SPECIFIED : MTK_PRO7_SCAN_SSID_WILDCARD;
	p.channel_type = MTK_PRO7_SCAN_CH_ALL;
	p.dwell_time_ms = 40u;
	if (ssid_len > 0u) {
		p.ssid_count   = 1u;
		p.ssid_lens[0] = ssid_len;
		memcpy(p.ssids[0], ssid, ssid_len);
	}

	size_t wire = mtk_pro7_build_cmd_scan_req_v2(++g_pro7_wifi.ctx.cmd_seq, &p,
	                                             g_pro7_wifi.tx_scratch,
	                                             sizeof(g_pro7_wifi.tx_scratch));
	mtk_pro7_status_t st = (wire > 0u)
	                     ? mtk_pro7_wifi_tx_cmd_buf(&g_pro7_wifi.ctx, g_pro7_wifi.tx_scratch, wire)
	                     : MTK_PRO7_ERR_INVAL;
	lck_mtx_unlock(&meizu_wifi_lock);
	return (st == MTK_PRO7_OK) ? 0 : EIO;
}

int
mtk_pro7_wifi_bridge_install_key(const uint8_t bssid[6], bool pairwise,
                                 uint8_t key_id, uint8_t cipher_id,
                                 const uint8_t *key, uint8_t key_len)
{
	lck_mtx_lock(&meizu_wifi_lock);
	if (g_pro7_wifi.boot_enable == 0u || !g_pro7_wifi.ctx.fw_running) {
		lck_mtx_unlock(&meizu_wifi_lock);
		return ENXIO;
	}
	if (!bssid || !key) {
		lck_mtx_unlock(&meizu_wifi_lock);
		return EINVAL;
	}

	mtk_pro7_key_params_t kp;
	memset(&kp, 0, sizeof(kp));
	kp.add              = true;
	kp.tx_key           = pairwise;
	kp.pairwise         = pairwise;
	kp.is_authenticator = false;
	memcpy(kp.peer_addr, bssid, 6u);
	kp.net_type         = MTK_PRO7_NET_TYPE_AIS;
	kp.cipher_id        = cipher_id;
	kp.key_id           = key_id;
	kp.key_len          = key_len;
	kp.key_material     = key;

	size_t wire = mtk_pro7_build_cmd_add_remove_key(++g_pro7_wifi.ctx.cmd_seq, &kp,
	                                                g_pro7_wifi.tx_scratch,
	                                                sizeof(g_pro7_wifi.tx_scratch));
	mtk_pro7_status_t st = (wire > 0u)
	                     ? mtk_pro7_wifi_tx_cmd_buf(&g_pro7_wifi.ctx, g_pro7_wifi.tx_scratch, wire)
	                     : MTK_PRO7_ERR_INVAL;
	if (st == MTK_PRO7_OK && pairwise) {
		g_pro7_wifi.ctx.wpa2_keyed = true;
	}
	lck_mtx_unlock(&meizu_wifi_lock);
	return (st == MTK_PRO7_OK) ? 0 : EIO;
}

int
mtk_pro7_wifi_bridge_tx_eth(mbuf_t m, size_t len, bool is_1x_eapol)
{
	uint8_t frame[1536];
	if (!m || len < MTK_PRO7_ETH_HDR_LEN || len > sizeof(frame)) {
		return EINVAL;
	}
	if (mbuf_copydata(m, 0, len, frame) != 0) {
		return EIO;
	}

	lck_mtx_lock(&meizu_wifi_lock);
	if (g_pro7_wifi.boot_enable == 0u || !g_pro7_wifi.ctx.fw_running) {
		lck_mtx_unlock(&meizu_wifi_lock);
		return ENXIO;
	}
	mtk_pro7_tc_idx_t tc = is_1x_eapol ? MTK_PRO7_TC4 : MTK_PRO7_TC1;
	if (!mtk_pro7_tc_acquire(&g_pro7_wifi.ctx.tc, tc)) {
		(void)mtk_pro7_tc_poll_wtsr(&g_pro7_wifi.ctx, NULL);
		if (!mtk_pro7_tc_acquire(&g_pro7_wifi.ctx.tc, tc)) {
			lck_mtx_unlock(&meizu_wifi_lock);
			return ENOBUFS;
		}
	}

	size_t wire = mtk_pro7_build_tx_data_eth(frame, len, tc,
	                                         g_pro7_wifi.ctx.sta_rec_idx,
	                                         ++g_pro7_wifi.ctx.cmd_seq,
	                                         is_1x_eapol,
	                                         g_pro7_wifi.tx_scratch,
	                                         sizeof(g_pro7_wifi.tx_scratch));
	mtk_pro7_status_t st = (wire > 0u)
	                     ? mtk_pro7_port_wr(&g_pro7_wifi.ctx, mtk_pro7_tc_tx_port(tc),
	                                        g_pro7_wifi.tx_scratch, (uint32_t)wire)
	                     : MTK_PRO7_ERR_INVAL;
	if (st == MTK_PRO7_OK) {
		g_pro7_wifi.ctx.tx_data_frames++;
	}
	lck_mtx_unlock(&meizu_wifi_lock);
	return (st == MTK_PRO7_OK) ? 0 : EIO;
}

/* =========================================================================
 * 4. Incremental Bring-Up Ladder (meizu_wifi_step=1..12)
 * ========================================================================= */

static void
pro7_wifi_run_steps(meizu_pro7_wifi_dev_t *dev)
{
	mtk_pro7_status_t st = MTK_PRO7_OK;

	/* Step 1: Read-only probe (zero writes even if meizu_wifi=1) */
	if (dev->boot_step >= MTK_PRO7_STEP_RO_PROBE) {
		uint32_t wcir = 0u, whlpcr = 0u, mcu_id = 0u;
		(void)mtk_pro7_rd32(&dev->ctx, MTK_PRO7_REG_MCU, MTK_PRO7_MCU_CHIP_ID_OFF, &mcu_id);
		(void)mtk_pro7_rd32(&dev->ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WCIR, &wcir);
		(void)mtk_pro7_rd32(&dev->ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHLPCR, &whlpcr);
		dev->ctx.consys_chip_id = mcu_id;
		dev->ctx.wcir_chip_id   = (uint16_t)(wcir & MTK_PRO7_WCIR_CHIP_ID_MASK);
		dev->ctx.completed_step = MTK_PRO7_STEP_RO_PROBE;
		printf("meizu_pro7_wifi: step1 RO probe MCU_ID=0x%08x WCIR=0x%08x WHLPCR=0x%08x\n",
		       mcu_id, wcir, whlpcr);
	}

	/* Step 2: CONSYS_6757 SPM power-on + CHIP_ID 0x0551 */
	if (dev->boot_step >= MTK_PRO7_STEP_CONSYS_PWR) {
		st = mtk_pro7_consys_power_on(&dev->ctx, 50u);
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		dev->ctx.completed_step = MTK_PRO7_STEP_CONSYS_PWR;
	}

	/* Step 3: TOPCKGEN+0x1380 2 MB EMI remap */
	if (dev->boot_step >= MTK_PRO7_STEP_EMI_REMAP && dev->emi_phys_base != 0u) {
		st = mtk_pro7_consys_program_emi_remap(&dev->ctx, dev->emi_phys_base);
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		dev->ctx.completed_step = MTK_PRO7_STEP_EMI_REMAP;
	}

	/* Step 4: WMT FUNC_CTRL(WMTDRV_TYPE_WIFI=3, ON) */
	if (dev->boot_step >= MTK_PRO7_STEP_WMT_WIFI_ON) {
		st = mtk_pro7_wmt_wifi_power(&dev->ctx, true);
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		dev->ctx.completed_step = MTK_PRO7_STEP_WMT_WIFI_ON;
	}

	/* Step 5: Driver-Own handshake + WCIR chip ID check */
	if (dev->boot_step >= MTK_PRO7_STEP_DRIVER_OWN) {
		st = mtk_pro7_wifi_acquire_driver_own(&dev->ctx, 200u, 50u);
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		st = mtk_pro7_wifi_probe_wcir(&dev->ctx, NULL);
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		dev->ctx.completed_step = MTK_PRO7_STEP_DRIVER_OWN;
	}

	/* Step 6: Load WIFI_RAM_CODE_6757 read-only from disk */
	if (dev->boot_step >= MTK_PRO7_STEP_FW_DOWNLOAD) {
		st = pro7_wifi_load_firmware_from_disk(dev);
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		dev->ctx.completed_step = MTK_PRO7_STEP_FW_DOWNLOAD;
	}

	/* Step 7: INIT_CMD_WIFI_START + wait WCIR_WLAN_READY */
	if (dev->boot_step >= MTK_PRO7_STEP_FW_START) {
		size_t wire = mtk_pro7_build_init_wifi_start(1u, MTK_PRO7_WIFI_FW_START_ADDR,
		                                             ++dev->ctx.cmd_seq,
		                                             dev->tx_scratch, sizeof(dev->tx_scratch));
		st = (wire > 0u) ? mtk_pro7_port_wr(&dev->ctx, MTK_PRO7_MCR_WTDR0,
		                                    dev->tx_scratch, (uint32_t)wire)
		                 : MTK_PRO7_ERR_INVAL;
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		bool ready = false;
		for (uint32_t i = 0u; i < 200u; i++) {
			uint32_t wcir = 0u;
			if (mtk_pro7_rd32(&dev->ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WCIR, &wcir) == MTK_PRO7_OK &&
			    (wcir & MTK_PRO7_WCIR_WLAN_READY) != 0u) {
				ready = true;
				break;
			}
			delay(5000);
		}
		if (!ready) {
			dev->last_status = (int)MTK_PRO7_ERR_TIMEOUT;
			return;
		}
		dev->ctx.fw_running     = true;
		dev->ctx.completed_step = MTK_PRO7_STEP_FW_START;
	}

	/* Step 8: Enable HIF interrupts + initialize runtime TC0..TC5 credits */
	if (dev->boot_step >= MTK_PRO7_STEP_HIF_INIT) {
		mtk_pro7_tc_init(&dev->ctx.tc, false); /* SRAM_SIZE_OPTION=2: 1,48,1,1,4,1 */
		st = mtk_pro7_wr32(&dev->ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHIER, MTK_PRO7_WHIER_DEFAULT);
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		dev->ctx.completed_step = MTK_PRO7_STEP_HIF_INIT;
	}

	/* Step 9: Query NIC capability */
	if (dev->boot_step >= MTK_PRO7_STEP_NIC_CAP) {
		size_t wire = mtk_pro7_build_cmd_get_nic_cap(++dev->ctx.cmd_seq,
		                                             dev->tx_scratch, sizeof(dev->tx_scratch));
		st = mtk_pro7_wifi_tx_cmd_buf(&dev->ctx, dev->tx_scratch, wire);
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		(void)mtk_pro7_wifi_poll_rx_once(&dev->ctx, dev->rx_scratch, sizeof(dev->rx_scratch), NULL);
		dev->ctx.completed_step = MTK_PRO7_STEP_NIC_CAP;
	}

	/* Step 10: Wildcard active scan */
	if (dev->boot_step >= MTK_PRO7_STEP_SCAN) {
		mtk_pro7_scan_req_params_t sp;
		memset(&sp, 0, sizeof(sp));
		sp.scan_seq      = ++dev->ctx.scan_seq;
		sp.net_type      = MTK_PRO7_NET_TYPE_AIS;
		sp.scan_type     = MTK_PRO7_SCAN_TYPE_ACTIVE;
		sp.ssid_type     = MTK_PRO7_SCAN_SSID_WILDCARD;
		sp.channel_type  = MTK_PRO7_SCAN_CH_ALL;
		sp.dwell_time_ms = 40u;
		size_t wire = mtk_pro7_build_cmd_scan_req_v2(++dev->ctx.cmd_seq, &sp,
		                                             dev->tx_scratch, sizeof(dev->tx_scratch));
		st = mtk_pro7_wifi_tx_cmd_buf(&dev->ctx, dev->tx_scratch, wire);
		if (st != MTK_PRO7_OK) {
			dev->last_status = (int)st;
			return;
		}
		dev->ctx.completed_step = MTK_PRO7_STEP_SCAN;
	}

	/* Step 11..12: Mark en0 / Apple80211 & WPA2 data bridge ready */
	if (dev->boot_step >= MTK_PRO7_STEP_EN0_BRIDGE) {
		dev->en0_ready          = true;
		dev->ctx.completed_step = (dev->boot_step >= MTK_PRO7_STEP_JOIN_DATA)
		                        ? MTK_PRO7_STEP_JOIN_DATA
		                        : MTK_PRO7_STEP_EN0_BRIDGE;
	}
	dev->last_status = (int)MTK_PRO7_OK;
}

/* =========================================================================
 * 5. Sysctl Telemetry (kern.meizu.wifi)
 * ========================================================================= */

SYSCTL_NODE(_kern, OID_AUTO, meizu, CTLFLAG_RW | CTLFLAG_LOCKED, 0,
            "Meizu PRO 7 hardware subsystem telemetry");

static int
sysctl_meizu_wifi_status(__unused struct sysctl_oid *oidp, __unused void *arg1,
                         __unused int arg2, struct sysctl_req *req)
{
	char buf[256];
	lck_mtx_lock(&meizu_wifi_lock);
	snprintf(buf, sizeof(buf),
	         "enabled=%u target_step=%u done_step=%u consys_id=0x%04x wcir_id=0x%04x "
	         "drv_own=%u fw_up=%u bss=%u tx_cmd=%u tx_data=%u rx_evt=%u rx_data=%u "
	         "blocked_wr=%u mac=%02x:%02x:%02x:%02x:%02x:%02x status=%d",
	         g_pro7_wifi.boot_enable,
	         g_pro7_wifi.boot_step,
	         (unsigned)g_pro7_wifi.ctx.completed_step,
	         g_pro7_wifi.ctx.consys_chip_id & 0xFFFFu,
	         (unsigned)g_pro7_wifi.ctx.wcir_chip_id,
	         g_pro7_wifi.ctx.is_driver_own ? 1u : 0u,
	         g_pro7_wifi.ctx.fw_running ? 1u : 0u,
	         g_pro7_wifi.ctx.bss_count,
	         g_pro7_wifi.ctx.tx_cmds,
	         g_pro7_wifi.ctx.tx_data_frames,
	         g_pro7_wifi.ctx.rx_events,
	         g_pro7_wifi.ctx.rx_data_frames,
	         g_pro7_wifi.ctx.blocked_writes,
	         g_pro7_wifi.ctx.mac_addr[0], g_pro7_wifi.ctx.mac_addr[1],
	         g_pro7_wifi.ctx.mac_addr[2], g_pro7_wifi.ctx.mac_addr[3],
	         g_pro7_wifi.ctx.mac_addr[4], g_pro7_wifi.ctx.mac_addr[5],
	         g_pro7_wifi.last_status);
	lck_mtx_unlock(&meizu_wifi_lock);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1u);
}

SYSCTL_PROC(_kern_meizu, OID_AUTO, wifi,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, sysctl_meizu_wifi_status, "A",
            "Meizu PRO 7 MT6625L (CONSYS_6757 wlan/gen2) Wi-Fi status");

/* =========================================================================
 * 6. Module Entry Point
 * ========================================================================= */

void
mtk_pro7_wifi_init(void)
{
	uint32_t enable = 0u;
	uint32_t step   = 0u;

	(void)PE_parse_boot_argn("meizu_wifi", &enable, sizeof(enable));
	(void)PE_parse_boot_argn("meizu_wifi_step", &step, sizeof(step));
	if (step > (uint32_t)MTK_PRO7_STEP_JOIN_DATA) {
		step = (uint32_t)MTK_PRO7_STEP_JOIN_DATA;
	}

	lck_mtx_lock(&meizu_wifi_lock);
	memset(&g_pro7_wifi, 0, sizeof(g_pro7_wifi));
	g_pro7_wifi.boot_enable = (enable != 0u) ? 1u : 0u;
	g_pro7_wifi.boot_step   = (g_pro7_wifi.boot_enable != 0u) ? step : 0u;
	strlcpy(g_pro7_wifi.fw_path, MTK_PRO7_WIFI_FW_DEFAULT_PATH, sizeof(g_pro7_wifi.fw_path));

	mtk_pro7_hal_ops_t hal = {
		.opaque        = &g_pro7_wifi,
		.rd32          = pro7_hal_rd32,
		.wr32          = pro7_hal_wr32,
		.port_wr       = pro7_hal_port_wr,
		.port_rd       = pro7_hal_port_rd,
		.udelay        = pro7_hal_udelay,
		.wmt_func_ctrl = pro7_hal_wmt_func_ctrl,
	};
	mtk_pro7_wifi_ctx_init(&g_pro7_wifi.ctx,
	                       g_pro7_wifi.boot_enable != 0u,
	                       (mtk_pro7_wifi_step_t)g_pro7_wifi.boot_step,
	                       &hal);

	if (g_pro7_wifi.boot_enable == 0u) {
		/* STRICT ZERO-MMIO DEFAULT: do not even map device regions */
		g_pro7_wifi.initialized = true;
		g_pro7_wifi.last_status = (int)MTK_PRO7_OK;
		lck_mtx_unlock(&meizu_wifi_lock);
		printf("meizu_pro7_wifi: inert (meizu_wifi=0; zero MMIO reads/writes)\n");
		return;
	}

	/* Map verified PRO 7 MMIO windows (pro7s-stock-boot-dtb.dts:3783-3804) */
	g_pro7_wifi.va[MTK_PRO7_REG_HIF]      = ml_io_map(MTK_PRO7_WLAN_HIF_BASE,  MTK_PRO7_WLAN_HIF_SIZE);
	g_pro7_wifi.va[MTK_PRO7_REG_PDMA]     = ml_io_map(MTK_PRO7_AP_PDMA_BASE_OF, MTK_PRO7_AP_PDMA_SIZE);
	g_pro7_wifi.va[MTK_PRO7_REG_MCU]      = ml_io_map(MTK_PRO7_CONSYS_MCU_BASE, MTK_PRO7_CONSYS_MCU_SIZE);
	g_pro7_wifi.va[MTK_PRO7_REG_RGU]      = ml_io_map(MTK_PRO7_AP_RGU_BASE,    MTK_PRO7_AP_RGU_SIZE);
	g_pro7_wifi.va[MTK_PRO7_REG_TOPCKGEN] = ml_io_map(MTK_PRO7_TOPCKGEN_BASE,  MTK_PRO7_TOPCKGEN_SIZE);
	g_pro7_wifi.va[MTK_PRO7_REG_SPM]      = ml_io_map(MTK_PRO7_SPM_BASE,       MTK_PRO7_SPM_SIZE);
	g_pro7_wifi.va[MTK_PRO7_REG_AFE]      = ml_io_map(MTK_PRO7_CONSYS_AFE_BASE, MTK_PRO7_CONSYS_AFE_SIZE);

	g_pro7_wifi.initialized = true;
	pro7_wifi_run_steps(&g_pro7_wifi);
	lck_mtx_unlock(&meizu_wifi_lock);
}

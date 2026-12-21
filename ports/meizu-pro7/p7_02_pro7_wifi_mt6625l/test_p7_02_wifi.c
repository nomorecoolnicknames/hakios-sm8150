/*
 * test_p7_02_wifi.c — Host C11 ASan+UBSan verification suite for
 * mtk_pro7_wifi_logic.h (Meizu PRO 7 MT6757CD / MT6625L wlan/gen2).
 *
 * Includes a full simulated MT6625L AHB HIF register bank + TX0/TX1/RX0/RX1
 * FIFOs + CONSYS_6757 SPM/TOPCKGEN/RGU/MCU register model.
 * ZERO real hardware access, ZERO secrets, ZERO firmware blobs.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_wifi_logic.h"

static unsigned g_checks_passed = 0u;
static unsigned g_checks_failed = 0u;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_checks_passed++; \
	} else { \
		g_checks_failed++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

/* =========================================================================
 * Simulated MT6625L AHB HIF + CONSYS_6757 Hardware Model
 * ========================================================================= */

typedef struct sim_fifo {
	uint8_t  data[4096];
	uint32_t len;
	uint32_t rd_pos;
} sim_fifo_t;

typedef struct sim_mt6625l {
	/* Register banks */
	uint32_t hif_regs[MTK_PRO7_WLAN_HIF_SIZE / 4u];
	uint32_t mcu_regs[MTK_PRO7_CONSYS_MCU_SIZE / 4u];
	uint32_t rgu_regs[MTK_PRO7_AP_RGU_SIZE / 4u];
	uint32_t top_regs[MTK_PRO7_TOPCKGEN_SIZE / 4u];
	uint32_t spm_regs[MTK_PRO7_SPM_SIZE / 4u];

	/* Simulated behavior knobs */
	uint32_t clr_own_delay_polls; /* polls before WHLPCR bit 8 asserts after CLR */
	uint32_t clr_own_seen;
	uint32_t clr_own_poll_cnt;
	bool     reject_fw_own;
	bool     stall_spm_ack;
	bool     stall_axi_prot;
	bool     bad_consys_id;

	/* FIFOs */
	sim_fifo_t tx0;
	sim_fifo_t tx1;
	sim_fifo_t rx0;
	sim_fifo_t rx1;

	/* Audit counters */
	uint32_t rd_count;
	uint32_t wr_count;
	uint32_t port_wr_count;
	uint32_t port_rd_count;
	uint32_t wmt_calls;
	bool     wmt_last_enable;
} sim_mt6625l_t;

static void
sim_init(sim_mt6625l_t *s)
{
	memset(s, 0, sizeof(*s));
	s->hif_regs[MTK_PRO7_MCR_WCIR / 4u] = MTK_PRO7_CHIP_ID_MT6757 | (0x2u << 16) | MTK_PRO7_WCIR_WLAN_READY;
	s->hif_regs[MTK_PRO7_MCR_D2HRM2R / 4u] = 0x00000044u;
	s->top_regs[MTK_PRO7_TOPCKGEN_AXI_PROT_EN / 4u] = MTK_PRO7_CONSYS_AXI_PROT_MASK;
	s->top_regs[MTK_PRO7_TOPCKGEN_AXI_PROT_STA1 / 4u] = MTK_PRO7_CONSYS_AXI_PROT_MASK;
	s->spm_regs[MTK_PRO7_SPM_TOP1_PWR_CTRL / 4u] = MTK_PRO7_SPM_PWR_ISO_S_BIT | MTK_PRO7_SPM_CLK_CTRL_BIT;
}

static bool
sim_rd32(void *opaque, mtk_pro7_mmio_region_t region, uint32_t off, uint32_t *out)
{
	sim_mt6625l_t *s = (sim_mt6625l_t *)opaque;
	s->rd_count++;

	switch (region) {
	case MTK_PRO7_REG_HIF:
		if (off >= MTK_PRO7_WLAN_HIF_SIZE || (off & 3u) != 0u) {
			return false;
		}
		if (off == MTK_PRO7_MCR_WHLPCR && s->clr_own_seen > 0u) {
			s->clr_own_poll_cnt++;
			if (s->clr_own_poll_cnt >= s->clr_own_delay_polls) {
				s->hif_regs[off / 4u] |= MTK_PRO7_WHLPCR_IS_DRIVER_OWN;
			}
		}
		*out = s->hif_regs[off / 4u];
		/* Reading WTSR0/1 clears hardware released counters (read-to-clear) */
		if (off == MTK_PRO7_MCR_WTSR0 || off == MTK_PRO7_MCR_WTSR1) {
			s->hif_regs[off / 4u] = 0u;
		}
		return true;

	case MTK_PRO7_REG_MCU:
		if (off >= MTK_PRO7_CONSYS_MCU_SIZE || (off & 3u) != 0u) {
			return false;
		}
		*out = s->mcu_regs[off / 4u];
		return true;

	case MTK_PRO7_REG_RGU:
		if (off >= MTK_PRO7_AP_RGU_SIZE || (off & 3u) != 0u) {
			return false;
		}
		*out = s->rgu_regs[off / 4u];
		return true;

	case MTK_PRO7_REG_TOPCKGEN:
		if (off >= MTK_PRO7_TOPCKGEN_SIZE || (off & 3u) != 0u) {
			return false;
		}
		*out = s->top_regs[off / 4u];
		return true;

	case MTK_PRO7_REG_SPM:
		if (off >= MTK_PRO7_SPM_SIZE || (off & 3u) != 0u) {
			return false;
		}
		*out = s->spm_regs[off / 4u];
		return true;

	default:
		return false;
	}
}

static bool
sim_wr32(void *opaque, mtk_pro7_mmio_region_t region, uint32_t off, uint32_t val)
{
	sim_mt6625l_t *s = (sim_mt6625l_t *)opaque;
	s->wr_count++;

	switch (region) {
	case MTK_PRO7_REG_HIF:
		if (off >= MTK_PRO7_WLAN_HIF_SIZE || (off & 3u) != 0u) {
			return false;
		}
		if (off == MTK_PRO7_MCR_WHLPCR) {
			if ((val & MTK_PRO7_WHLPCR_FW_OWN_REQ_CLR) != 0u) {
				s->clr_own_seen++;
				if (s->clr_own_delay_polls == 0u) {
					s->hif_regs[off / 4u] |= MTK_PRO7_WHLPCR_IS_DRIVER_OWN;
				}
			} else if ((val & MTK_PRO7_WHLPCR_FW_OWN_REQ_SET) != 0u) {
				if (!s->reject_fw_own) {
					s->hif_regs[off / 4u] &= ~MTK_PRO7_WHLPCR_IS_DRIVER_OWN;
					s->clr_own_seen = 0u;
					s->clr_own_poll_cnt = 0u;
				}
			}
			return true;
		}
		s->hif_regs[off / 4u] = val;
		return true;

	case MTK_PRO7_REG_MCU:
		if (off >= MTK_PRO7_CONSYS_MCU_SIZE || (off & 3u) != 0u) {
			return false;
		}
		s->mcu_regs[off / 4u] = val;
		return true;

	case MTK_PRO7_REG_RGU:
		if (off >= MTK_PRO7_AP_RGU_SIZE || (off & 3u) != 0u) {
			return false;
		}
		s->rgu_regs[off / 4u] = val;
		return true;

	case MTK_PRO7_REG_TOPCKGEN:
		if (off >= MTK_PRO7_TOPCKGEN_SIZE || (off & 3u) != 0u) {
			return false;
		}
		s->top_regs[off / 4u] = val;
		if (off == MTK_PRO7_TOPCKGEN_AXI_PROT_EN &&
		    (val & MTK_PRO7_CONSYS_AXI_PROT_MASK) == 0u && !s->stall_axi_prot) {
			s->top_regs[MTK_PRO7_TOPCKGEN_AXI_PROT_STA1 / 4u] = 0u;
			s->mcu_regs[MTK_PRO7_MCU_CHIP_ID_OFF / 4u] =
			    s->bad_consys_id ? 0x0000DEADu : MTK_PRO7_CONSYS_CHIP_ID_MT6757;
		}
		return true;

	case MTK_PRO7_REG_SPM:
		if (off >= MTK_PRO7_SPM_SIZE || (off & 3u) != 0u) {
			return false;
		}
		s->spm_regs[off / 4u] = val;
		if (off == MTK_PRO7_SPM_TOP1_PWR_CTRL && !s->stall_spm_ack) {
			if ((val & MTK_PRO7_SPM_PWR_ON_BIT) != 0u) {
				s->spm_regs[MTK_PRO7_SPM_PWR_CONN_ACK / 4u] |= MTK_PRO7_SPM_PWR_ACK_BIT;
			}
			if ((val & MTK_PRO7_SPM_PWR_ON_S_BIT) != 0u) {
				s->spm_regs[MTK_PRO7_SPM_PWR_CONN_ACK_S / 4u] |= MTK_PRO7_SPM_PWR_ACK_BIT;
			}
		}
		return true;

	default:
		return false;
	}
}

static bool
sim_port_wr(void *opaque, uint32_t port_off, const uint8_t *buf, uint32_t len)
{
	sim_mt6625l_t *s = (sim_mt6625l_t *)opaque;
	s->port_wr_count++;
	sim_fifo_t *f = (port_off == MTK_PRO7_MCR_WTDR1) ? &s->tx1 : &s->tx0;
	if (f->len + len > sizeof(f->data)) {
		return false;
	}
	memcpy(f->data + f->len, buf, len);
	f->len += len;
	return true;
}

static bool
sim_port_rd(void *opaque, uint32_t port_off, uint8_t *buf, uint32_t len)
{
	sim_mt6625l_t *s = (sim_mt6625l_t *)opaque;
	s->port_rd_count++;
	sim_fifo_t *f = (port_off == MTK_PRO7_MCR_WRDR1) ? &s->rx1 : &s->rx0;
	if (f->rd_pos + len > f->len) {
		return false;
	}
	memcpy(buf, f->data + f->rd_pos, len);
	f->rd_pos += len;
	if (f->rd_pos == f->len) {
		f->rd_pos = 0u;
		f->len = 0u;
		if (port_off == MTK_PRO7_MCR_WRDR0) {
			s->hif_regs[MTK_PRO7_MCR_WRPLR / 4u] &= 0xFFFF0000u;
		} else {
			s->hif_regs[MTK_PRO7_MCR_WRPLR / 4u] &= 0x0000FFFFu;
		}
	}
	return true;
}

static void
sim_udelay(void *opaque, uint32_t usec)
{
	(void)opaque;
	(void)usec;
}

static int
sim_wmt_func_ctrl(void *opaque, uint8_t func_type, bool enable)
{
	sim_mt6625l_t *s = (sim_mt6625l_t *)opaque;
	if (func_type != MTK_PRO7_WMTDRV_TYPE_WIFI) {
		return -1;
	}
	s->wmt_calls++;
	s->wmt_last_enable = enable;
	return 0;
}

static mtk_pro7_hal_ops_t
sim_hal_ops(sim_mt6625l_t *s)
{
	mtk_pro7_hal_ops_t ops = {
		.opaque        = s,
		.rd32          = sim_rd32,
		.wr32          = sim_wr32,
		.port_wr       = sim_port_wr,
		.port_rd       = sim_port_rd,
		.udelay        = sim_udelay,
		.wmt_func_ctrl = sim_wmt_func_ctrl,
	};
	return ops;
}

/* =========================================================================
 * Bridge callback capture struct for RX demux tests
 * ========================================================================= */

typedef struct bridge_capture {
	uint32_t eth_rx_cnt;
	size_t   last_eth_len;
	uint8_t  last_eth[128];
	uint32_t eapol_rx_cnt;
	size_t   last_eapol_len;
	uint8_t  last_eapol_src[6];
	uint32_t link_events;
	bool     last_link_up;
	uint32_t scan_done_cnt;
	uint8_t  last_scan_seq;
	size_t   last_scan_bss_cnt;
} bridge_capture_t;

static void
cap_eth_rx(void *opaque, const uint8_t *frame, size_t len)
{
	bridge_capture_t *c = (bridge_capture_t *)opaque;
	c->eth_rx_cnt++;
	c->last_eth_len = len;
	size_t n = (len < sizeof(c->last_eth)) ? len : sizeof(c->last_eth);
	memcpy(c->last_eth, frame, n);
}

static void
cap_eapol_rx(void *opaque, const uint8_t *src_mac, const uint8_t *eapol, size_t len)
{
	bridge_capture_t *c = (bridge_capture_t *)opaque;
	(void)eapol;
	c->eapol_rx_cnt++;
	c->last_eapol_len = len;
	memcpy(c->last_eapol_src, src_mac, 6u);
}

static void
cap_link_state(void *opaque, bool up)
{
	bridge_capture_t *c = (bridge_capture_t *)opaque;
	c->link_events++;
	c->last_link_up = up;
}

static void
cap_scan_done(void *opaque, uint8_t seq, size_t bss_cnt)
{
	bridge_capture_t *c = (bridge_capture_t *)opaque;
	c->scan_done_cnt++;
	c->last_scan_seq = seq;
	c->last_scan_bss_cnt = bss_cnt;
}

/* =========================================================================
 * Test 1: Boot-arg meizu_wifi=0 Zero-Write Safety Gate & MAC Check
 * ========================================================================= */
static void
test_boot_arg_zero_write_gate(void)
{
	sim_mt6625l_t sim;
	sim_init(&sim);
	mtk_pro7_hal_ops_t ops = sim_hal_ops(&sim);
	mtk_pro7_wifi_ctx_t ctx;
	mtk_pro7_wifi_ctx_init(&ctx, false, MTK_PRO7_STEP_INERT, &ops);

	/* Verify default locally-administered MAC 02:48:4b:50:37:01 */
	const uint8_t expect_mac[6] = { 0x02u, 0x48u, 0x4Bu, 0x50u, 0x37u, 0x01u };
	CHECK(memcmp(ctx.mac_addr, expect_mac, 6u) == 0, "default MAC is 02:48:4b:50:37:01");
	CHECK((ctx.mac_addr[0] & 0x03u) == 0x02u, "default MAC is locally-administered unicast");

	/* Every write path MUST be blocked when hw_writes_enabled == false */
	uint8_t dummy[16] = { 0 };
	CHECK(mtk_pro7_wr32(&ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHLPCR, MTK_PRO7_WHLPCR_FW_OWN_REQ_CLR) == MTK_PRO7_ERR_DISABLED,
	      "wr32 blocked when meizu_wifi=0");
	CHECK(mtk_pro7_port_wr(&ctx, MTK_PRO7_MCR_WTDR1, dummy, sizeof(dummy)) == MTK_PRO7_ERR_DISABLED,
	      "port_wr blocked when meizu_wifi=0");
	CHECK(mtk_pro7_consys_power_on(&ctx, 10u) == MTK_PRO7_ERR_DISABLED,
	      "consys_power_on blocked when meizu_wifi=0");
	CHECK(mtk_pro7_consys_program_emi_remap(&ctx, 0x60000000u) == MTK_PRO7_ERR_DISABLED,
	      "emi_remap blocked when meizu_wifi=0");
	CHECK(mtk_pro7_wmt_wifi_power(&ctx, true) == MTK_PRO7_ERR_DISABLED,
	      "wmt_wifi_power blocked when meizu_wifi=0");
	CHECK(mtk_pro7_wifi_acquire_driver_own(&ctx, 10u, 5u) == MTK_PRO7_ERR_DISABLED,
	      "acquire_driver_own blocked when meizu_wifi=0");
	CHECK(mtk_pro7_wifi_release_fw_own(&ctx) == MTK_PRO7_ERR_DISABLED,
	      "release_fw_own blocked when meizu_wifi=0");
	CHECK(mtk_pro7_wifi_tx_cmd_buf(&ctx, dummy, sizeof(dummy)) == MTK_PRO7_ERR_DISABLED,
	      "tx_cmd_buf blocked when meizu_wifi=0");

	CHECK(sim.wr_count == 0u, "ZERO MMIO writes reached hardware simulator");
	CHECK(sim.port_wr_count == 0u, "ZERO port writes reached hardware simulator");
	CHECK(sim.wmt_calls == 0u, "ZERO WMT calls reached hardware simulator");
	CHECK(ctx.blocked_writes == 8u, "all 8 blocked write attempts audited");
	CHECK(ctx.mmio_writes == 0u, "ctx.mmio_writes == 0");
}

/* =========================================================================
 * Test 2: Verified MT6757 wlan/gen2 Register Map & CONSYS Power-On / EMI
 * ========================================================================= */
static void
test_register_map_and_consys(void)
{
	/* Verify exact pro7s-kernel-lts44 wlan/gen2 MCR offsets fit inside 0x5C DTB window */
	CHECK(MTK_PRO7_WLAN_HIF_BASE == 0x180F0000u, "HIF base 0x180F0000");
	CHECK(MTK_PRO7_WLAN_HIF_SIZE == 0x5Cu, "HIF DTB window 0x5C");
	CHECK(MTK_PRO7_MCR_WCIR == 0x0000u, "MCR_WCIR 0x0000");
	CHECK(MTK_PRO7_MCR_WHLPCR == 0x0004u, "MCR_WHLPCR 0x0004");
	CHECK(MTK_PRO7_MCR_WHCR == 0x000Cu, "MCR_WHCR 0x000C");
	CHECK(MTK_PRO7_MCR_WHISR == 0x0010u, "MCR_WHISR 0x0010");
	CHECK(MTK_PRO7_MCR_WHIER == 0x0014u, "MCR_WHIER 0x0014");
	CHECK(MTK_PRO7_MCR_WASR == 0x0018u, "MCR_WASR 0x0018 (gen2)");
	CHECK(MTK_PRO7_MCR_WSICR == 0x001Cu, "MCR_WSICR 0x001C (gen2)");
	CHECK(MTK_PRO7_MCR_WTSR0 == 0x0020u, "MCR_WTSR0 0x0020 (gen2)");
	CHECK(MTK_PRO7_MCR_WTSR1 == 0x0024u, "MCR_WTSR1 0x0024 (gen2)");
	CHECK(MTK_PRO7_MCR_WTDR0 == 0x0028u, "MCR_WTDR0 0x0028 (gen2)");
	CHECK(MTK_PRO7_MCR_WTDR1 == 0x002Cu, "MCR_WTDR1 0x002C (gen2)");
	CHECK(MTK_PRO7_MCR_WRDR0 == 0x0030u, "MCR_WRDR0 0x0030 (gen2)");
	CHECK(MTK_PRO7_MCR_WRDR1 == 0x0034u, "MCR_WRDR1 0x0034 (gen2)");
	CHECK(MTK_PRO7_MCR_H2DSM0R == 0x0038u, "MCR_H2DSM0R 0x0038 (gen2)");
	CHECK(MTK_PRO7_MCR_D2HRM0R == 0x0040u, "MCR_D2HRM0R 0x0040 (gen2)");
	CHECK(MTK_PRO7_MCR_WRPLR == 0x0050u, "MCR_WRPLR 0x0050 (gen2)");
	CHECK(MTK_PRO7_MCR_HSTCR == 0x0058u, "MCR_HSTCR 0x0058 (gen2)");
	CHECK(MTK_PRO7_AP_PDMA_BASE_OF == 0x11000080u, "AP_DMA_HIF_BASE 0x11000080 (CONFIG_OF)");

	/* EMI remap math & alignment validation */
	uint32_t remap_bits = 0u;
	CHECK(mtk_pro7_consys_emi_remap_value(0x60000000u, &remap_bits) && remap_bits == 0x1300u,
	      "EMI 0x60000000 -> 0x1300");
	CHECK(mtk_pro7_consys_emi_remap_value(0x51200000u, &remap_bits) && remap_bits == 0x1289u,
	      "EMI 0x51200000 -> 0x1289");
	CHECK(!mtk_pro7_consys_emi_remap_value(0x51100000u, &remap_bits),
	      "unaligned 1MB EMI rejected");
	CHECK(!mtk_pro7_consys_emi_remap_value(0u, &remap_bits),
	      "zero EMI address rejected");

	/* CONSYS power-on happy path */
	sim_mt6625l_t sim;
	sim_init(&sim);
	mtk_pro7_hal_ops_t ops = sim_hal_ops(&sim);
	mtk_pro7_wifi_ctx_t ctx;
	mtk_pro7_wifi_ctx_init(&ctx, true, MTK_PRO7_STEP_EMI_REMAP, &ops);

	CHECK(mtk_pro7_consys_power_on(&ctx, 16u) == MTK_PRO7_OK, "CONSYS_6757 power-on succeeded");
	CHECK(ctx.consys_chip_id == 0x0551u, "CONSYS CHIP_ID == 0x0551");
	CHECK((sim.mcu_regs[MTK_PRO7_MCU_CFG_ACR_OFF / 4u] & MTK_PRO7_MCU_ACR_MBIST_BIT) != 0u,
	      "MCU ACR MBIST bit set");
	CHECK(mtk_pro7_consys_program_emi_remap(&ctx, 0x60000000u) == MTK_PRO7_OK, "EMI remap programmed");
	CHECK((sim.top_regs[MTK_PRO7_TOPCKGEN_EMI_MAPPING / 4u] & 0x1FFFu) == 0x1300u,
	      "TOPCKGEN+0x1380 == 0x1300");

	/* Out-of-bounds HIF offset rejected */
	uint32_t dummy = 0u;
	CHECK(mtk_pro7_rd32(&ctx, MTK_PRO7_REG_HIF, 0x0090u, &dummy) == MTK_PRO7_ERR_INVAL,
	      "gen3 offset 0x90 rejected on 0x5C gen2 HIF window");

	/* Timeout & bad chip ID error paths */
	sim_init(&sim);
	sim.stall_spm_ack = true;
	CHECK(mtk_pro7_consys_power_on(&ctx, 5u) == MTK_PRO7_ERR_TIMEOUT, "SPM ACK stall times out cleanly");

	sim_init(&sim);
	sim.stall_axi_prot = true;
	CHECK(mtk_pro7_consys_power_on(&ctx, 5u) == MTK_PRO7_ERR_TIMEOUT, "AXI PROT stall times out cleanly");

	sim_init(&sim);
	sim.bad_consys_id = true;
	CHECK(mtk_pro7_consys_power_on(&ctx, 5u) == MTK_PRO7_ERR_CHIP_ID, "bad CONSYS CHIP_ID returns ERR_CHIP_ID");
}

/* =========================================================================
 * Test 3: WMT FUNC_CTRL(WIFI=3), WCIR Chip ID, and Driver-Own Handshake
 * ========================================================================= */
static void
test_wmt_wcir_and_driver_own(void)
{
	/* WMT FUNC_CTRL(WMTDRV_TYPE_WIFI=3, ON/OFF) wire bytes & event parsing */
	uint8_t cmd[6];
	CHECK(mtk_pro7_wmt_build_wifi_func_ctrl(true, cmd) == 6u, "WMT WIFI ON len == 6");
	CHECK(cmd[0] == 0x01u && cmd[1] == 0x06u && cmd[2] == 0x02u && cmd[3] == 0x00u &&
	      cmd[4] == 0x03u && cmd[5] == 0x01u, "WMT FUNC_CTRL(WIFI=3, ON) bytes exact");
	CHECK(mtk_pro7_wmt_build_wifi_func_ctrl(false, cmd) == 6u && cmd[5] == 0x00u,
	      "WMT FUNC_CTRL(WIFI=3, OFF) bytes exact");

	const uint8_t evt_unsol[6] = { 0x02u, 0x16u, 0x02u, 0x00u, 0xAAu, 0xBBu };
	const uint8_t evt_ok[5]    = { 0x02u, 0x06u, 0x01u, 0x00u, 0x00u };
	const uint8_t evt_fail[5]  = { 0x02u, 0x06u, 0x01u, 0x00u, 0x01u };
	const uint8_t evt_short[4] = { 0x02u, 0x06u, 0x01u, 0x00u };
	CHECK(mtk_pro7_wmt_parse_func_ctrl_evt(evt_unsol, sizeof(evt_unsol)) == 0, "unsolicited 0x16 skipped");
	CHECK(mtk_pro7_wmt_parse_func_ctrl_evt(evt_ok, sizeof(evt_ok)) == 1, "FUNC_CTRL OK parsed");
	CHECK(mtk_pro7_wmt_parse_func_ctrl_evt(evt_fail, sizeof(evt_fail)) == -1, "FUNC_CTRL fail rejected");
	CHECK(mtk_pro7_wmt_parse_func_ctrl_evt(evt_short, sizeof(evt_short)) == -1, "truncated WMT evt rejected");

	sim_mt6625l_t sim;
	sim_init(&sim);
	mtk_pro7_hal_ops_t ops = sim_hal_ops(&sim);
	mtk_pro7_wifi_ctx_t ctx;
	mtk_pro7_wifi_ctx_init(&ctx, true, MTK_PRO7_STEP_DRIVER_OWN, &ops);

	CHECK(mtk_pro7_wmt_wifi_power(&ctx, true) == MTK_PRO7_OK && ctx.wmt_wifi_on, "WMT WIFI ON succeeded");
	CHECK(sim.wmt_calls == 1u && sim.wmt_last_enable, "WMT callback invoked");

	/* WCIR chip ID checks: 0x6757, 0x6625, 0x6628 valid; 0xFFFF invalid */
	uint32_t raw = 0u;
	CHECK(mtk_pro7_wifi_probe_wcir(&ctx, &raw) == MTK_PRO7_OK &&
	      ctx.wcir_chip_id == 0x6757u && ctx.wcir_rev_id == 2u, "WCIR 0x6757 rev 2 valid");
	sim.hif_regs[MTK_PRO7_MCR_WCIR / 4u] = MTK_PRO7_CHIP_ID_MT6625 | (1u << 16);
	CHECK(mtk_pro7_wifi_probe_wcir(&ctx, &raw) == MTK_PRO7_OK &&
	      ctx.wcir_chip_id == 0x6625u, "WCIR 0x6625 valid");
	sim.hif_regs[MTK_PRO7_MCR_WCIR / 4u] = 0x0000FFFFu;
	CHECK(mtk_pro7_wifi_probe_wcir(&ctx, &raw) == MTK_PRO7_ERR_CHIP_ID, "WCIR 0xFFFF rejected");

	/* Delayed Driver-Own handshake (asserts after 5 polls, re-CLR every 3 polls) */
	sim_init(&sim);
	sim.clr_own_delay_polls = 5u;
	CHECK(mtk_pro7_wifi_acquire_driver_own(&ctx, 12u, 3u) == MTK_PRO7_OK, "delayed Driver-Own succeeded");
	CHECK(ctx.is_driver_own, "ctx.is_driver_own == true");
	CHECK(sim.clr_own_seen == 2u, "re-issued WHLPCR_FW_OWN_REQ_CLR on retry interval");

	/* Driver-Own -> FW-Own release (accepted) */
	CHECK(mtk_pro7_wifi_release_fw_own(&ctx) == MTK_PRO7_OK, "FW-Own release succeeded");
	CHECK(!ctx.is_driver_own, "ctx.is_driver_own == false after FW-Own");

	/* Timeout recovery when FW never returns ownership */
	sim.clr_own_delay_polls = 1000u;
	sim.hif_regs[MTK_PRO7_MCR_D2HRM2R / 4u] = 0x00000045u;
	CHECK(mtk_pro7_wifi_acquire_driver_own(&ctx, 6u, 3u) == MTK_PRO7_ERR_TIMEOUT,
	      "stuck FW-Own returns ERR_TIMEOUT");
	CHECK(!ctx.is_driver_own && ctx.last_d2hrm2r == 0x00000045u,
	      "captured MCR_D2HRM2R=0x45 diagnostic on Driver-Own timeout");

	/* FW-Own rejected due to pending interrupt restores Driver-Own */
	sim.clr_own_delay_polls = 0u;
	CHECK(mtk_pro7_wifi_acquire_driver_own(&ctx, 5u, 2u) == MTK_PRO7_OK, "re-acquired Driver-Own");
	sim.reject_fw_own = true;
	CHECK(mtk_pro7_wifi_release_fw_own(&ctx) == MTK_PRO7_ERR_TIMEOUT, "pending IRQ rejects FW-Own");
	CHECK(ctx.is_driver_own, "stayed Driver-Own when FW-Own rejected");
}

/* =========================================================================
 * Test 4: Firmware Path Validation, CRC32, INIT Download & TC Credits
 * ========================================================================= */
static void
test_fw_download_and_tc_credits(void)
{
	/* FW path security checks */
	CHECK(mtk_pro7_validate_fw_path(MTK_PRO7_WIFI_FW_DEFAULT_PATH), "default WIFI_RAM_CODE_6757 path valid");
	CHECK(!mtk_pro7_validate_fw_path("/private/var/meizu-fw/../etc/passwd"), "traversal rejected");
	CHECK(!mtk_pro7_validate_fw_path("/tmp/WIFI_RAM_CODE_6757"), "wrong prefix rejected");
	CHECK(!mtk_pro7_validate_fw_path("/private/var/meizu-fw/sub/fw"), "nested slash rejected");
	CHECK(!mtk_pro7_validate_fw_path(""), "empty FW path rejected");

	/* IEEE 802.3 CRC32 standard test vector ("123456789" -> 0xCBF43926) */
	const uint8_t vec[9] = { '1','2','3','4','5','6','7','8','9' };
	CHECK(mtk_pro7_crc32(vec, sizeof(vec)) == 0xCBF43926u, "wlanCRC32 IEEE 802.3 vector exact");

	/* INIT_CMD_DOWNLOAD_BUF + INIT_CMD_WIFI_START + INIT_EVENT_CMD_RESULT */
	uint8_t wire[256];
	size_t wlen = mtk_pro7_build_init_dl_buf(MTK_PRO7_WIFI_FW_LOAD_ADDR, vec, sizeof(vec),
	                                         1u, MTK_PRO7_DL_FLAG_ACK, wire, sizeof(wire));
	/* 8B init hdr + 16B dl hdr + 9B payload = 33B -> align4 = 36B + 4B term = 40B */
	CHECK(wlen == 40u, "INIT_CMD_DOWNLOAD_BUF wire len == 40");
	CHECK(mtk_pro7_get_le16(wire) == 36u, "INIT u2TxByteCount == 36");
	CHECK(wire[4] == MTK_PRO7_INIT_CMD_DOWNLOAD_BUF && wire[5] == 1u, "INIT CID=1 seq=1");
	CHECK(mtk_pro7_get_le32(wire + 8u) == 0x00060000u, "dest addr 0x00060000");
	CHECK(mtk_pro7_get_le32(wire + 12u) == 9u, "chunk len 9");
	CHECK(mtk_pro7_get_le32(wire + 16u) == 0xCBF43926u, "embedded CRC32 matches");
	CHECK(mtk_pro7_get_le32(wire + 20u) == MTK_PRO7_DL_FLAG_ACK, "ACK flag set");
	CHECK(mtk_pro7_get_le32(wire + 36u) == 0u, "4B zero TX agg terminator");

	wlen = mtk_pro7_build_init_wifi_start(1u, MTK_PRO7_WIFI_FW_START_ADDR, 2u, wire, sizeof(wire));
	CHECK(wlen == 20u && wire[4] == MTK_PRO7_INIT_CMD_WIFI_START &&
	      mtk_pro7_get_le32(wire + 12u) == 0x00060000u, "INIT_CMD_WIFI_START valid");

	const uint8_t init_evt_raw[8] = { 0x08u, 0x00u, 0x01u, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u };
	mtk_pro7_init_evt_t ievt;
	CHECK(mtk_pro7_parse_init_evt(init_evt_raw, sizeof(init_evt_raw), &ievt) &&
	      ievt.eid == MTK_PRO7_INIT_EVT_CMD_RESULT && ievt.seq_num == 2u && ievt.status == 0u,
	      "INIT_EVENT_CMD_RESULT parsed");

	/* TC0..TC5 credit accounting (SRAM_SIZE_OPTION=2: 1, 48, 1, 1, 4, 1) */
	mtk_pro7_tc_state_t tc;
	mtk_pro7_tc_init(&tc, false);
	CHECK(tc.free_count[MTK_PRO7_TC0] == 1u && tc.free_count[MTK_PRO7_TC1] == 48u &&
	      tc.free_count[MTK_PRO7_TC4] == 4u && tc.free_count[MTK_PRO7_TC5] == 1u,
	      "MT6757 SRAM_SIZE_OPTION=2 TC limits exact");
	CHECK(mtk_pro7_tc_tx_port(MTK_PRO7_TC4) == MTK_PRO7_MCR_WTDR1, "TC4 routes to MCR_WTDR1");
	CHECK(mtk_pro7_tc_tx_port(MTK_PRO7_TC1) == MTK_PRO7_MCR_WTDR0, "TC1 routes to MCR_WTDR0");

	/* Exhaust all 4 TC4 credits */
	for (int i = 0; i < 4; i++) {
		CHECK(mtk_pro7_tc_acquire(&tc, MTK_PRO7_TC4), "TC4 credit acquire");
	}
	CHECK(!mtk_pro7_tc_acquire(&tc, MTK_PRO7_TC4), "TC4 exhausted returns false");
	/* Also exhaust TC0 (1) and 2 of TC1 */
	CHECK(mtk_pro7_tc_acquire(&tc, MTK_PRO7_TC0), "TC0 acquire");
	CHECK(mtk_pro7_tc_acquire(&tc, MTK_PRO7_TC1) && mtk_pro7_tc_acquire(&tc, MTK_PRO7_TC1), "TC1 acquire x2");

	/* Release via WTSR0 (TC0=1, TC1=2) and WTSR1 (TC4=6 -> clamped to max 4!) */
	uint32_t wtsr0 = 0x00000201u;
	uint32_t wtsr1 = 0x00000006u;
	uint32_t rel = mtk_pro7_tc_release_from_wtsr(&tc, wtsr0, wtsr1);
	CHECK(rel == 9u, "WTSR0/1 reported 9 released credits");
	CHECK(tc.free_count[MTK_PRO7_TC0] == 1u && tc.free_count[MTK_PRO7_TC1] == 48u &&
	      tc.free_count[MTK_PRO7_TC4] == 4u, "TC0/TC1/TC4 restored & TC4 clamped to max 4");
	CHECK(tc.overflow_clamps == 1u, "overflow clamp counter incremented");
}

/* =========================================================================
 * Test 5: All 7 WIFI_CMD_T Builders + HIF_TX_HEADER_T + Simulated TX FIFO
 * ========================================================================= */
static void
test_wifi_cmds_and_tx_data(void)
{
	sim_mt6625l_t sim;
	sim_init(&sim);
	mtk_pro7_hal_ops_t ops = sim_hal_ops(&sim);
	mtk_pro7_wifi_ctx_t ctx;
	mtk_pro7_wifi_ctx_init(&ctx, true, MTK_PRO7_STEP_JOIN_DATA, &ops);
	mtk_pro7_tc_init(&ctx.tc, false);

	uint8_t buf[1024];
	size_t n;

	/* 1. CMD_ID_GET_NIC_CAPABILITY (0x80, Query) */
	n = mtk_pro7_build_cmd_get_nic_cap(1u, buf, sizeof(buf));
	CHECK(n == 12u, "GET_NIC_CAP wire len == 12 (8B hdr + 4B term)");
	CHECK(mtk_pro7_get_le16(buf) == 8u && buf[3] == 0x50u &&
	      buf[4] == MTK_PRO7_CMD_ID_GET_NIC_CAPABILITY && buf[5] == 0u && buf[6] == 1u,
	      "GET_NIC_CAP header exact (0x50, CID 0x80, Query=0, seq=1)");
	CHECK(mtk_pro7_wifi_tx_cmd_buf(&ctx, buf, n) == MTK_PRO7_OK, "TX GET_NIC_CAP succeeded");

	/* 2. CMD_ID_NIC_POWER_CTRL (0x05, Set) */
	n = mtk_pro7_build_cmd_nic_power_ctrl(2u, 0u, buf, sizeof(buf));
	CHECK(n == 16u && buf[4] == MTK_PRO7_CMD_ID_NIC_POWER_CTRL && buf[5] == 1u && buf[8] == 0u,
	      "NIC_POWER_CTRL header & payload exact");
	CHECK(mtk_pro7_wifi_tx_cmd_buf(&ctx, buf, n) == MTK_PRO7_OK, "TX NIC_POWER_CTRL succeeded");

	/* 3. CMD_ID_POWER_SAVE_MODE (0x06, Set) */
	n = mtk_pro7_build_cmd_power_save(3u, MTK_PRO7_NET_TYPE_AIS, MTK_PRO7_PS_FAST_SWITCH, buf, sizeof(buf));
	CHECK(n == 16u && buf[4] == MTK_PRO7_CMD_ID_POWER_SAVE_MODE && buf[9] == MTK_PRO7_PS_FAST_SWITCH,
	      "POWER_SAVE_MODE exact");
	CHECK(mtk_pro7_wifi_tx_cmd_buf(&ctx, buf, n) == MTK_PRO7_OK, "TX POWER_SAVE_MODE succeeded");

	/* 4. CMD_ID_SCAN_REQ_V2 (0x04, Set) */
	mtk_pro7_scan_req_params_t sp;
	memset(&sp, 0, sizeof(sp));
	sp.scan_seq       = 7u;
	sp.net_type       = MTK_PRO7_NET_TYPE_AIS;
	sp.scan_type      = MTK_PRO7_SCAN_TYPE_ACTIVE;
	sp.ssid_type      = MTK_PRO7_SCAN_SSID_WILDCARD | MTK_PRO7_SCAN_SSID_SPECIFIED;
	sp.ssid_count     = 1u;
	memcpy(sp.ssids[0], "TestLabAP", 9u);
	sp.ssid_lens[0]   = 9u;
	sp.dwell_time_ms  = 40u;
	sp.channel_type   = MTK_PRO7_SCAN_CH_SPECIFIED;
	sp.channel_count  = 3u;
	sp.channel_bands[0] = 1u; sp.channel_nums[0] = 1u;
	sp.channel_bands[1] = 1u; sp.channel_nums[1] = 6u;
	sp.channel_bands[2] = 2u; sp.channel_nums[2] = 36u;
	const uint8_t probe_ie[4] = { 0xDDu, 0x02u, 0x00u, 0x50u };
	sp.ie_len = 4u;
	sp.ies    = probe_ie;

	n = mtk_pro7_build_cmd_scan_req_v2(4u, &sp, buf, sizeof(buf));
	/* 8B hdr + 220B fixed + 4B IE = 232B + 4B term = 236B */
	CHECK(n == 236u, "SCAN_REQ_V2 wire len == 236");
	CHECK(mtk_pro7_get_le16(buf) == 232u && buf[3] == 0x50u && buf[4] == MTK_PRO7_CMD_ID_SCAN_REQ_V2,
	      "SCAN_REQ_V2 WIFI_CMD_T header exact");
	CHECK(buf[8] == 7u && buf[10] == MTK_PRO7_SCAN_TYPE_ACTIVE &&
	      mtk_pro7_get_le32(buf + 12u) == 9u && memcmp(buf + 16u, "TestLabAP", 9u) == 0 &&
	      buf[8u + 153u] == 3u && buf[8u + 154u + 5u] == 36u &&
	      mtk_pro7_get_le16(buf + 8u + 218u) == 4u,
	      "SCAN_REQ_V2 SSID, channel list, and IE offsets exact");
	CHECK(mtk_pro7_wifi_tx_cmd_buf(&ctx, buf, n) == MTK_PRO7_OK, "TX SCAN_REQ_V2 succeeded (4th TC4 credit)");

	/* TC4 is now 0 -> next TX fails until WTSR1 replenishes */
	n = mtk_pro7_build_cmd_scan_cancel(5u, 7u, false, buf, sizeof(buf));
	CHECK(n == 16u && buf[4] == MTK_PRO7_CMD_ID_SCAN_CANCEL && buf[8] == 7u, "SCAN_CANCEL exact");
	CHECK(mtk_pro7_wifi_tx_cmd_buf(&ctx, buf, n) == MTK_PRO7_ERR_NO_CREDIT,
	      "5th TC4 cmd blocked by credit exhaustion");
	/* Simulate firmware releasing 4 TC4 credits via MCR_WTSR1 */
	sim.hif_regs[MTK_PRO7_MCR_WTSR1 / 4u] = 4u;
	CHECK(mtk_pro7_wifi_tx_cmd_buf(&ctx, buf, n) == MTK_PRO7_OK,
	      "TX auto-polled WTSR1 and succeeded after TC4 credit replenishment");

	/* 6. CMD_ID_SET_BSS_INFO (0x16, Set) */
	mtk_pro7_bss_info_params_t bp;
	memset(&bp, 0, sizeof(bp));
	bp.net_type_idx    = MTK_PRO7_NET_TYPE_AIS;
	bp.conn_state      = 1u;
	bp.ssid_len        = 9u;
	memcpy(bp.ssid, "TestLabAP", 9u);
	const uint8_t ap_bssid[6] = { 0x02u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u };
	memcpy(bp.bssid, ap_bssid, 6u);
	memcpy(bp.own_mac, ctx.mac_addr, 6u);
	bp.rf_band         = 2u;
	bp.primary_channel = 36u;
	n = mtk_pro7_build_cmd_set_bss_info(6u, &bp, buf, sizeof(buf));
	CHECK(n == 92u && buf[4] == MTK_PRO7_CMD_ID_SET_BSS_INFO && buf[8u + 79u] == MTK_PRO7_RLM_CHECK_ID,
	      "SET_BSS_INFO len=92 & RLM checkId=0x72 exact");
	CHECK(mtk_pro7_wifi_tx_cmd_buf(&ctx, buf, n) == MTK_PRO7_OK, "TX SET_BSS_INFO succeeded");

	/* 7. CMD_ID_ADD_REMOVE_KEY (0x08, Set): WPA2 CCMP PTK + GTK (synthetic test bytes) */
	const uint8_t test_ptk[16] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16 };
	const uint8_t test_gtk[16] = { 16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1 };
	const uint8_t test_rsc[16] = { 1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 };
	mtk_pro7_key_params_t kp;
	memset(&kp, 0, sizeof(kp));
	kp.add          = true;
	kp.tx_key       = true;
	kp.pairwise     = true;
	memcpy(kp.peer_addr, ap_bssid, 6u);
	kp.net_type     = MTK_PRO7_NET_TYPE_AIS;
	kp.cipher_id    = MTK_PRO7_CIPHER_CCMP;
	kp.key_id       = 0u;
	kp.key_len      = 16u;
	kp.key_material = test_ptk;
	n = mtk_pro7_build_cmd_add_remove_key(7u, &kp, buf, sizeof(buf));
	/* 8B hdr + 64B CMD_802_11_KEY + 4B term = 76B */
	CHECK(n == 76u && buf[4] == MTK_PRO7_CMD_ID_ADD_REMOVE_KEY &&
	      buf[8] == 1u && buf[9] == 1u && buf[10] == 1u &&
	      buf[19] == MTK_PRO7_CIPHER_CCMP && buf[21] == 16u &&
	      memcmp(buf + 24u, test_ptk, 16u) == 0,
	      "ADD_REMOVE_KEY WPA2 CCMP PTK framing exact");
	CHECK(mtk_pro7_wifi_tx_cmd_buf(&ctx, buf, n) == MTK_PRO7_OK, "TX PTK succeeded");

	/* GTK with key_id=1 and RSC */
	kp.tx_key       = false;
	kp.pairwise     = false;
	kp.key_id       = 1u;
	kp.key_material = test_gtk;
	kp.key_rsc      = test_rsc;
	n = mtk_pro7_build_cmd_add_remove_key(8u, &kp, buf, sizeof(buf));
	CHECK(n == 76u && buf[10] == 0u && buf[20] == 1u &&
	      memcmp(buf + 24u, test_gtk, 16u) == 0 && buf[56] == 1u,
	      "ADD_REMOVE_KEY WPA2 CCMP GTK + RSC framing exact");

	/* Invalid CCMP key len (e.g. 8 bytes) rejected */
	kp.key_len = 8u;
	CHECK(mtk_pro7_build_cmd_add_remove_key(9u, &kp, buf, sizeof(buf)) == 0u,
	      "invalid CCMP key_len=8 rejected");

	/* HIF_TX_HEADER_T 802.3 data & 802.1X EAPOL framing */
	uint8_t eth[60];
	memset(eth, 0xAB, sizeof(eth));
	memcpy(eth + 0u, ap_bssid, 6u);
	memcpy(eth + 6u, ctx.mac_addr, 6u);
	eth[12] = 0x08u; eth[13] = 0x00u; /* IPv4 */
	n = mtk_pro7_build_tx_data_eth(eth, sizeof(eth), MTK_PRO7_TC1, 1u, 10u, false, buf, sizeof(buf));
	/* 16B HIF_TX_HEADER_T + 60B eth = 76B + 4B term = 80B */
	CHECK(n == 80u && mtk_pro7_get_le16(buf) == 76u &&
	      buf[2] == 7u && buf[3] == (MTK_PRO7_TC1 << 2) &&
	      buf[4] == 14u && (buf[5] & MTK_PRO7_TX_FMT_1X_FRAME) == 0u &&
	      buf[10] == 1u && mtk_pro7_get_le32(buf + 76u) == 0u,
	      "HIF_TX_HEADER_T 802.3 IPv4 data framing exact");

	/* 802.1X EAPOL frame on TC4 */
	eth[12] = 0x88u; eth[13] = 0x8Eu;
	n = mtk_pro7_build_tx_data_eth(eth, 42u, MTK_PRO7_TC4, 1u, 11u, true, buf, sizeof(buf));
	/* 16 + 42 = 58 -> align4 = 60 + 4 term = 64 */
	CHECK(n == 64u && mtk_pro7_get_le16(buf) == 60u &&
	      buf[3] == (MTK_PRO7_TC4 << 2) &&
	      (buf[5] & MTK_PRO7_TX_FMT_1X_FRAME) != 0u,
	      "HIF_TX_HEADER_T 802.1X EAPOL TC4 framing exact");
	CHECK(ctx.tx_cmds == 7u && sim.tx1.len > 0u, "7 commands written into simulated WTDR1 FIFO");
}

/* =========================================================================
 * Test 6: WRPLR Unpacking, RX Demux (Events, Beacon/WPA2, Data, EAPOL) & Fuzz
 * ========================================================================= */
static void
sim_push_rx(sim_mt6625l_t *s, unsigned rx_port, const uint8_t *pkt, uint16_t pkt_len)
{
	uint32_t aligned = mtk_pro7_align4((uint32_t)pkt_len) + MTK_PRO7_HIF_RX_HW_APPEND_LEN;
	sim_fifo_t *f = (rx_port == 0u) ? &s->rx0 : &s->rx1;
	memset(f->data, 0, aligned);
	memcpy(f->data, pkt, pkt_len);
	f->len = aligned;
	f->rd_pos = 0u;
	if (rx_port == 0u) {
		s->hif_regs[MTK_PRO7_MCR_WRPLR / 4u] = (uint32_t)pkt_len;
	} else {
		s->hif_regs[MTK_PRO7_MCR_WRPLR / 4u] = ((uint32_t)pkt_len << 16);
	}
}

static void
test_rx_wrplr_demux_and_bounds(void)
{
	sim_mt6625l_t sim;
	sim_init(&sim);
	mtk_pro7_hal_ops_t ops = sim_hal_ops(&sim);
	mtk_pro7_wifi_ctx_t ctx;
	mtk_pro7_wifi_ctx_init(&ctx, true, MTK_PRO7_STEP_JOIN_DATA, &ops);

	bridge_capture_t cap;
	memset(&cap, 0, sizeof(cap));
	ctx.bridge.opaque     = &cap;
	ctx.bridge.eth_rx     = cap_eth_rx;
	ctx.bridge.eapol_rx   = cap_eapol_rx;
	ctx.bridge.link_state = cap_link_state;
	ctx.bridge.scan_done  = cap_scan_done;

	/* WRPLR unpack check */
	uint16_t r0 = 0u, r1 = 0u;
	mtk_pro7_wrplr_unpack(0x01230045u, &r0, &r1);
	CHECK(r0 == 0x0045u && r1 == 0x0123u, "WRPLR RX0/RX1 unpack exact");

	uint8_t scratch[512];
	mtk_pro7_rx_parsed_t parsed;

	/* 1. EVENT_ID_NIC_CAPABILITY on RX1 */
	uint8_t ev_cap[24];
	memset(ev_cap, 0, sizeof(ev_cap));
	mtk_pro7_put_le16(ev_cap + 0u, 24u);
	mtk_pro7_put_le16(ev_cap + 2u, MTK_PRO7_HIF_RX_EVENT);
	ev_cap[4] = MTK_PRO7_EVT_ID_NIC_CAPABILITY;
	ev_cap[5] = 1u;
	mtk_pro7_put_le16(ev_cap + 8u, 0x6757u);  /* product_id */
	mtk_pro7_put_le16(ev_cap + 10u, 0x0201u); /* fw_version */
	mtk_pro7_put_le16(ev_cap + 12u, 0x0100u); /* driver_version */
	ev_cap[16] = 1u; /* efuse_valid */
	ev_cap[17] = 1u; /* mac_addr_valid */
	ev_cap[22] = 0x03u; /* feature_set */
	sim_push_rx(&sim, 1u, ev_cap, sizeof(ev_cap));
	CHECK(mtk_pro7_wifi_poll_rx_once(&ctx, scratch, sizeof(scratch), &parsed) == MTK_PRO7_OK,
	      "RX1 EVENT_ID_NIC_CAPABILITY drained");
	CHECK(ctx.cap.valid && ctx.cap.product_id == 0x6757u && ctx.cap.fw_version == 0x0201u,
	      "NIC capability decoded");

	/* 2. 802.11 Management Beacon with SSID "HakiLab5G", DS Ch 6, RSN WPA2 IE on RX0 */
	uint8_t mgmt_pkt[12u + 36u + 11u + 3u + 6u];
	memset(mgmt_pkt, 0, sizeof(mgmt_pkt));
	mtk_pro7_put_le16(mgmt_pkt + 0u, (uint16_t)sizeof(mgmt_pkt));
	mtk_pro7_put_le16(mgmt_pkt + 2u, MTK_PRO7_HIF_RX_MGMT);
	mgmt_pkt[5]  = 0x01u; /* 802.11 format */
	mgmt_pkt[9]  = 110u;  /* RCPI 110 -> 110/2 - 110 = -55 dBm, SNR = 40 dB */
	mgmt_pkt[10] = 6u;    /* HW channel 6 */
	uint8_t *bcn = mgmt_pkt + 12u;
	bcn[0] = 0x80u; /* Beacon */
	const uint8_t bssid1[6] = { 0x02u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0x01u };
	memcpy(bcn + 16u, bssid1, 6u);
	mtk_pro7_put_le16(bcn + 32u, 100u);   /* beacon interval */
	mtk_pro7_put_le16(bcn + 34u, 0x0411u);/* cap info */
	/* SSID IE */
	bcn[36] = 0x00u; bcn[37] = 9u; memcpy(bcn + 38u, "HakiLab5G", 9u);
	/* DS Channel IE */
	bcn[47] = 0x03u; bcn[48] = 1u; bcn[49] = 6u;
	/* RSN IE (WPA2) */
	bcn[50] = 0x30u; bcn[51] = 4u; bcn[52] = 0x01u; bcn[53] = 0x00u;
	sim_push_rx(&sim, 0u, mgmt_pkt, (uint16_t)sizeof(mgmt_pkt));
	CHECK(mtk_pro7_wifi_poll_rx_once(&ctx, scratch, sizeof(scratch), &parsed) == MTK_PRO7_OK,
	      "RX0 802.11 Beacon drained");
	CHECK(ctx.bss_count == 1u && ctx.bss_cache[0].ssid_len == 9u &&
	      memcmp(ctx.bss_cache[0].ssid, "HakiLab5G", 9u) == 0 &&
	      ctx.bss_cache[0].channel == 6u && ctx.bss_cache[0].freq_mhz == 2437u &&
	      ctx.bss_cache[0].rssi_dbm == -55 && ctx.bss_cache[0].snr_db == 40 &&
	      ctx.bss_cache[0].has_rsn_wpa2,
	      "Beacon parsed into BSS cache with RSSI=-55dBm, SNR=40dB, WPA2=true");

	/* Duplicate BSSID beacon updates entry in-place without growing count */
	mgmt_pkt[9] = 120u; /* -50 dBm */
	sim_push_rx(&sim, 0u, mgmt_pkt, (uint16_t)sizeof(mgmt_pkt));
	CHECK(mtk_pro7_wifi_poll_rx_once(&ctx, scratch, sizeof(scratch), &parsed) == MTK_PRO7_OK &&
	      ctx.bss_count == 1u && ctx.bss_cache[0].rssi_dbm == -50,
	      "duplicate BSSID deduplicated and RSSI updated to -50 dBm");

	/* 3. EVENT_ID_SCAN_DONE triggers bridge.scan_done */
	uint8_t ev_scan[12];
	memset(ev_scan, 0, sizeof(ev_scan));
	mtk_pro7_put_le16(ev_scan + 0u, 12u);
	mtk_pro7_put_le16(ev_scan + 2u, MTK_PRO7_HIF_RX_EVENT);
	ev_scan[4] = MTK_PRO7_EVT_ID_SCAN_DONE;
	ev_scan[8] = 7u; /* scan seq */
	sim_push_rx(&sim, 1u, ev_scan, sizeof(ev_scan));
	CHECK(mtk_pro7_wifi_poll_rx_once(&ctx, scratch, sizeof(scratch), &parsed) == MTK_PRO7_OK &&
	      cap.scan_done_cnt == 1u && cap.last_scan_seq == 7u && cap.last_scan_bss_cnt == 1u,
	      "EVENT_ID_SCAN_DONE triggered Apple80211 callback");

	/* 4. EVENT_ID_CONNECTION_STATUS (connected=1) triggers link_state(true) */
	uint8_t ev_conn[12];
	memset(ev_conn, 0, sizeof(ev_conn));
	mtk_pro7_put_le16(ev_conn + 0u, 12u);
	mtk_pro7_put_le16(ev_conn + 2u, MTK_PRO7_HIF_RX_EVENT);
	ev_conn[4] = MTK_PRO7_EVT_ID_CONNECTION_STATUS;
	ev_conn[8] = 1u;
	sim_push_rx(&sim, 1u, ev_conn, sizeof(ev_conn));
	CHECK(mtk_pro7_wifi_poll_rx_once(&ctx, scratch, sizeof(scratch), &parsed) == MTK_PRO7_OK &&
	      ctx.associated && cap.link_events == 1u && cap.last_link_up,
	      "EVENT_ID_CONNECTION_STATUS updated link state to UP");

	/* 5. 802.3 IPv4 data frame -> bridge.eth_rx */
	uint8_t rx_data[12u + 32u];
	memset(rx_data, 0, sizeof(rx_data));
	mtk_pro7_put_le16(rx_data + 0u, (uint16_t)sizeof(rx_data));
	mtk_pro7_put_le16(rx_data + 2u, MTK_PRO7_HIF_RX_DATA);
	memcpy(rx_data + 12u + 0u, ctx.mac_addr, 6u);
	memcpy(rx_data + 12u + 6u, bssid1, 6u);
	rx_data[12u + 12u] = 0x08u; rx_data[12u + 13u] = 0x00u; /* IPv4 */
	sim_push_rx(&sim, 0u, rx_data, (uint16_t)sizeof(rx_data));
	CHECK(mtk_pro7_wifi_poll_rx_once(&ctx, scratch, sizeof(scratch), &parsed) == MTK_PRO7_OK &&
	      cap.eth_rx_cnt == 1u && cap.last_eth_len == 32u && cap.eapol_rx_cnt == 0u,
	      "802.3 IPv4 data frame routed to en0 eth_rx");

	/* 6. 802.3 EAPOL (0x888E) data frame -> bridge.eapol_rx (vayu_wifi_rsn) */
	rx_data[12u + 12u] = 0x88u; rx_data[12u + 13u] = 0x8Eu;
	rx_data[12u + 14u] = 0x02u; /* EAPOL v2 */
	sim_push_rx(&sim, 0u, rx_data, (uint16_t)sizeof(rx_data));
	CHECK(mtk_pro7_wifi_poll_rx_once(&ctx, scratch, sizeof(scratch), &parsed) == MTK_PRO7_OK &&
	      cap.eapol_rx_cnt == 1u && cap.last_eapol_len == 18u &&
	      memcmp(cap.last_eapol_src, bssid1, 6u) == 0 && cap.eth_rx_cnt == 1u,
	      "802.3 EAPOL 0x888E routed to vayu_wifi_rsn eapol_rx");

	/* 7. Malformed & bounds checks */
	CHECK(mtk_pro7_rx_parse(rx_data, 4u, 4u, &parsed) == MTK_PRO7_ERR_MALFORMED,
	      "truncated RX buffer (<8B) rejected");
	CHECK(mtk_pro7_rx_parse(rx_data, sizeof(rx_data), 99u, &parsed) == MTK_PRO7_ERR_MALFORMED,
	      "WRPLR length mismatch rejected");
	mtk_pro7_put_le16(rx_data + 0u, 10u); /* < 12B HIF_RX_HEADER_T for DATA */
	CHECK(mtk_pro7_rx_parse(rx_data, sizeof(rx_data), 10u, &parsed) == MTK_PRO7_ERR_MALFORMED,
	      "DATA packet shorter than 12B HIF_RX_HEADER_T rejected");
	uint8_t tiny_bcn[20] = { 0x80u };
	mtk_pro7_bss_entry_t bad_bss;
	CHECK(!mtk_pro7_parse_mgmt_beacon(tiny_bcn, sizeof(tiny_bcn), -60, 1u, &bad_bss),
	      "truncated 802.11 beacon rejected");
	/* Truncated IE inside valid 36B+ beacon does not OOB read */
	uint8_t trunc_ie_bcn[40];
	memset(trunc_ie_bcn, 0, sizeof(trunc_ie_bcn));
	trunc_ie_bcn[0] = 0x50u; /* Probe Resp */
	trunc_ie_bcn[36] = 0x00u; trunc_ie_bcn[37] = 200u; /* claims 200B IE in 4B left */
	CHECK(mtk_pro7_parse_mgmt_beacon(trunc_ie_bcn, sizeof(trunc_ie_bcn), -70, 11u, &bad_bss) &&
	      bad_bss.ssid_len == 0u && bad_bss.channel == 11u,
	      "oversized IE length handled safely without OOB read");
}

int
main(void)
{
	test_boot_arg_zero_write_gate();
	test_register_map_and_consys();
	test_wmt_wcir_and_driver_own();
	test_fw_download_and_tc_credits();
	test_wifi_cmds_and_tx_data();
	test_rx_wrplr_demux_and_bounds();

	printf("p7_02_pro7_wifi_mt6625l: %u passed, %u failed\n",
	       g_checks_passed, g_checks_failed);
	return (g_checks_failed == 0u) ? EXIT_SUCCESS : EXIT_FAILURE;
}

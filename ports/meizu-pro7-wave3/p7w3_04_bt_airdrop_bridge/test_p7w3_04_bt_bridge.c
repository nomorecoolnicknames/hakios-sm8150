/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * test_p7w3_04_bt_bridge.c — Host C11 ASan/UBSan Verification Suite for
 * Meizu PRO 7 (MT6757CD / CONSYS_6757) Bluetooth BTIF/STP/WMT -> iOS 16.5
 * bluetoothd + AirDrop BLE Continuity Bridge (P7W3-04).
 *
 * Build & run (GCC and Clang):
 *   gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined \
 *       test_p7w3_04_bt_bridge.c -o test_p7w3_04_bt_bridge && ./test_p7w3_04_bt_bridge
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_bt_ios_bridge_logic.h"

static unsigned g_pass = 0u;
static unsigned g_fail = 0u;

#define CHECK(cond, msg)                                                           \
	do {                                                                           \
		if (cond) {                                                                \
			g_pass++;                                                              \
		} else {                                                                   \
			g_fail++;                                                              \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));      \
		}                                                                          \
	} while (0)

/* =========================================================================
 * Simulated MT6757 CONSYS / SCPSYS / INFRACFG_AO / BTIF / STP / WMT Hardware
 * ========================================================================= */

typedef struct sim_pro7_hw {
	/* Register models */
	uint32_t infra_cg0_sta;
	uint32_t infra_cg1_sta;
	uint32_t topaxi_prot_en;
	uint32_t topaxi_prot_sta1;
	uint32_t spm_poweron_cfg;
	uint32_t spm_conn_pwr_con;
	uint32_t spm_pwr_status;
	uint32_t spm_pwr_status_2nd;
	uint32_t rgu_sw_rst;
	uint32_t consys_chip_id;
	uint32_t btif_handshake;
	uint32_t btif_dma_en;
	uint32_t btif_wak;

	/* Fault injection knobs */
	bool     stall_spm_ack;
	bool     stall_wmt_rx;
	bool     inject_unsolicited_16;
	bool     zero_bd_addr_mode;

	/* MMIO telemetry */
	uint32_t mmio_reads;
	uint32_t mmio_writes;
	uint32_t total_udelay_us;

	/* Simulated BTIF wire FIFOs & controller STP/WMT/HCI loopback */
	mtk_pro7_stp_rx_t ctrl_stp_rx;
	mtk_pro7_stp_tx_t ctrl_stp_tx;
	uint8_t           rx_fifo[8192];
	size_t            rx_head;
	size_t            rx_tail;
	uint8_t           last_bt_cmd_op_lo;
	uint8_t           last_bt_cmd_op_hi;
	uint32_t          ctrl_bt_pkts_seen;
	uint32_t          ctrl_wmt_on_seen;
	uint32_t          ctrl_wmt_off_seen;
	uint8_t           ctrl_stp_bt_ch;
} sim_pro7_hw_t;

static void
sim_hw_init(sim_pro7_hw_t *hw)
{
	memset(hw, 0, sizeof(*hw));
	/* Boot default: BTIF & AP_DMA gated (1), TOPAXI conn protected (bits 13|14) */
	hw->infra_cg0_sta     = MTK_PRO7_INFRA_CG0_BTIF_BIT;
	hw->infra_cg1_sta     = MTK_PRO7_INFRA_CG1_APDMA_BIT;
	hw->topaxi_prot_en    = MTK_PRO7_TOPAXI_CONN_MASK;
	hw->topaxi_prot_sta1  = MTK_PRO7_TOPAXI_CONN_MASK;
	hw->spm_conn_pwr_con  = MTK_PRO7_PWR_ISO | MTK_PRO7_PWR_CLK_DIS;
	hw->consys_chip_id    = MTK_PRO7_CONSYS_CHIP_ID_VAL;
	hw->ctrl_stp_bt_ch    = MTK_PRO7_STP_TASK_BT_SOC;
	mtk_pro7_stp_rx_init(&hw->ctrl_stp_rx, true);
	mtk_pro7_stp_tx_init(&hw->ctrl_stp_tx, true);
}

static void
sim_hw_push_rx(sim_pro7_hw_t *hw, const uint8_t *bytes, size_t len)
{
	for (size_t i = 0u; i < len; i++) {
		size_t next = (hw->rx_tail + 1u) % sizeof(hw->rx_fifo);
		if (next != hw->rx_head) {
			hw->rx_fifo[hw->rx_tail] = bytes[i];
			hw->rx_tail = next;
		}
	}
}

static void
sim_hw_send_stp(sim_pro7_hw_t *hw, uint8_t task, const uint8_t *payload, size_t len)
{
	uint8_t frame[MTK_PRO7_STP_MAX_FRAME];
	size_t flen = mtk_pro7_stp_encode(&hw->ctrl_stp_tx, task, payload, len, frame, sizeof(frame));
	sim_hw_push_rx(hw, frame, flen);
}

static void
sim_hw_handle_wmt(sim_pro7_hw_t *hw, const uint8_t *p, size_t len)
{
	if (hw->stall_wmt_rx || len < 4u || p[0] != MTK_PRO7_WMT_DIR_CMD) {
		return;
	}
	uint8_t op = p[1];
	if (op == MTK_PRO7_WMT_OP_REG_RW) {
		uint8_t evt[16] = {
			0x02u, 0x08u, 0x0Cu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
			0x00u, 0x00u, 0x00u, 0x00u, 0x51u, 0x05u, 0x00u, 0x00u
		};
		sim_hw_send_stp(hw, MTK_PRO7_STP_TASK_WMT, evt, sizeof(evt));
	} else if (op == MTK_PRO7_WMT_OP_FUNC_CTRL && len >= 6u) {
		if (hw->inject_unsolicited_16) {
			uint8_t unsol[6] = { 0x02u, 0x16u, 0x02u, 0x00u, 0x00u, 0xAAu };
			sim_hw_send_stp(hw, MTK_PRO7_STP_TASK_WMT, unsol, sizeof(unsol));
		}
		if (p[4] == MTK_PRO7_WMT_FUNC_BT) {
			if (p[5] == 0x01u) hw->ctrl_wmt_on_seen++;
			else hw->ctrl_wmt_off_seen++;
		}
		uint8_t evt[5] = { 0x02u, 0x06u, 0x01u, 0x00u, 0x00u };
		sim_hw_send_stp(hw, MTK_PRO7_STP_TASK_WMT, evt, sizeof(evt));
	}
}

static void
sim_hw_handle_bt_hci(sim_pro7_hw_t *hw, const uint8_t *p, size_t len)
{
	hw->ctrl_bt_pkts_seen++;
	if (len < 4u || p[0] != MTK_PRO7_HCI_H4_CMD) {
		/* Echo ACL/SCO back on loopback for verification */
		sim_hw_send_stp(hw, hw->ctrl_stp_bt_ch, p, len);
		return;
	}
	uint16_t op = mtk_pro7_le16(p + 1);
	hw->last_bt_cmd_op_lo = p[1];
	hw->last_bt_cmd_op_hi = p[2];

	uint8_t evt[128];
	size_t elen = 0u;
	if (op == MTK_HCI_OP_READ_LOCAL_VERSION) {
		uint8_t ver[8] = { 0x08u, 0x00u, 0x00u, 0x08u, 0x46u, 0x00u, 0x57u, 0x67u };
		elen = mtk_pro7_hci_build_cc(evt, sizeof(evt), op, 0x00u, ver, sizeof(ver));
	} else if (op == MTK_HCI_OP_READ_BD_ADDR) {
		uint8_t mac[6] = { 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
		if (!hw->zero_bd_addr_mode) {
			mac[0] = 0x11u; mac[1] = 0x22u; mac[2] = 0x33u;
			mac[3] = 0x44u; mac[4] = 0x55u; mac[5] = 0x02u;
		}
		elen = mtk_pro7_hci_build_cc(evt, sizeof(evt), op, 0x00u, mac, 6u);
	} else if (op == MTK_HCI_OP_READ_LOCAL_COMMANDS) {
		uint8_t cmds[64];
		memset(cmds, 0, sizeof(cmds));
		cmds[5] = 0xC0u; /* Intentionally omits octet 18 bit 3 and octets 24..28 */
		elen = mtk_pro7_hci_build_cc(evt, sizeof(evt), op, 0x00u, cmds, sizeof(cmds));
	} else if (op == MTK_HCI_OP_READ_LOCAL_FEATURES) {
		uint8_t feat[8] = { 0xFFu, 0xFEu, 0x8Fu, 0xFEu, 0xDBu, 0xFFu, 0x7Bu, 0x87u };
		elen = mtk_pro7_hci_build_cc(evt, sizeof(evt), op, 0x00u, feat, sizeof(feat));
	} else if (op == MTK_HCI_OP_LE_READ_BUFFER_SIZE) {
		uint8_t le_bsz[3] = { 0xFBu, 0x00u, 0x08u };
		elen = mtk_pro7_hci_build_cc(evt, sizeof(evt), op, 0x00u, le_bsz, sizeof(le_bsz));
	} else if (op == MTK_HCI_OP_LE_READ_LOCAL_FEATURES) {
		uint8_t le_feat[8] = { 0xFFu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
		elen = mtk_pro7_hci_build_cc(evt, sizeof(evt), op, 0x00u, le_feat, sizeof(le_feat));
	} else {
		elen = mtk_pro7_hci_build_cc(evt, sizeof(evt), op, 0x00u, NULL, 0u);
	}
	if (elen > 0u) {
		sim_hw_send_stp(hw, hw->ctrl_stp_bt_ch, evt, elen);
	}
}

static bool
sim_hal_rd32(void *opaque, mtk_pro7_bt_region_t reg, uint32_t off, uint32_t *out)
{
	sim_pro7_hw_t *hw = (sim_pro7_hw_t *)opaque;
	hw->mmio_reads++;
	switch (reg) {
	case MTK_PRO7_BT_REG_INFRA:
		if (off == MTK_PRO7_INFRA_SW_CG_0_STA) *out = hw->infra_cg0_sta;
		else if (off == MTK_PRO7_INFRA_SW_CG_1_STA) *out = hw->infra_cg1_sta;
		else if (off == MTK_PRO7_TOPAXI_PROT_EN) *out = hw->topaxi_prot_en;
		else if (off == MTK_PRO7_TOPAXI_PROT_STA1) *out = hw->topaxi_prot_sta1;
		else *out = 0u;
		return true;
	case MTK_PRO7_BT_REG_SPM:
		if (off == MTK_PRO7_SPM_CONN_PWR_CON) *out = hw->spm_conn_pwr_con;
		else if (off == MTK_PRO7_SPM_PWR_STATUS) *out = hw->spm_pwr_status;
		else if (off == MTK_PRO7_SPM_PWR_STATUS_2ND) *out = hw->spm_pwr_status_2nd;
		else *out = 0u;
		return true;
	case MTK_PRO7_BT_REG_RGU:
		*out = hw->rgu_sw_rst;
		return true;
	case MTK_PRO7_BT_REG_CONSYS_MCU:
		*out = (off == MTK_PRO7_CONSYS_CHIP_ID_OFF) ? hw->consys_chip_id : 0u;
		return true;
	case MTK_PRO7_BT_REG_BTIF:
		if (off == MTK_PRO7_BTIF_LSR) {
			uint32_t lsr = MTK_PRO7_BTIF_LSR_TEMT | MTK_PRO7_BTIF_LSR_THRE;
			if (hw->rx_head != hw->rx_tail) {
				lsr |= MTK_PRO7_BTIF_LSR_DR;
			}
			*out = lsr;
		} else if (off == MTK_PRO7_BTIF_RBR) {
			if (hw->rx_head != hw->rx_tail) {
				*out = hw->rx_fifo[hw->rx_head];
				hw->rx_head = (hw->rx_head + 1u) % sizeof(hw->rx_fifo);
			} else {
				*out = 0u;
			}
		} else if (off == MTK_PRO7_BTIF_HANDSHAKE) {
			*out = hw->btif_handshake;
		} else {
			*out = 0u;
		}
		return true;
	default:
		*out = 0u;
		return true;
	}
}

static bool
sim_hal_wr32(void *opaque, mtk_pro7_bt_region_t reg, uint32_t off, uint32_t val)
{
	sim_pro7_hw_t *hw = (sim_pro7_hw_t *)opaque;
	hw->mmio_writes++;
	switch (reg) {
	case MTK_PRO7_BT_REG_INFRA:
		if (off == MTK_PRO7_INFRA_SW_CG_0_CLR) hw->infra_cg0_sta &= ~val;
		else if (off == MTK_PRO7_INFRA_SW_CG_0_SET) hw->infra_cg0_sta |= val;
		else if (off == MTK_PRO7_INFRA_SW_CG_1_CLR) hw->infra_cg1_sta &= ~val;
		else if (off == MTK_PRO7_INFRA_SW_CG_1_SET) hw->infra_cg1_sta |= val;
		else if (off == MTK_PRO7_TOPAXI_PROT_EN) {
			hw->topaxi_prot_en   = val;
			hw->topaxi_prot_sta1 = val & MTK_PRO7_TOPAXI_CONN_MASK;
		}
		return true;
	case MTK_PRO7_BT_REG_SPM:
		if (off == MTK_PRO7_SPM_POWERON_CFG_EN) {
			hw->spm_poweron_cfg = val;
		} else if (off == MTK_PRO7_SPM_CONN_PWR_CON) {
			hw->spm_conn_pwr_con = val;
			if (!hw->stall_spm_ack) {
				if ((val & MTK_PRO7_PWR_ON) != 0u) hw->spm_pwr_status |= MTK_PRO7_SPM_STA_CONN;
				else hw->spm_pwr_status &= ~MTK_PRO7_SPM_STA_CONN;
				if ((val & MTK_PRO7_PWR_ON_2ND) != 0u) hw->spm_pwr_status_2nd |= MTK_PRO7_SPM_STA_CONN;
				else hw->spm_pwr_status_2nd &= ~MTK_PRO7_SPM_STA_CONN;
			}
		}
		return true;
	case MTK_PRO7_BT_REG_RGU:
		hw->rgu_sw_rst = val & ~0xFF000000u;
		return true;
	case MTK_PRO7_BT_REG_BTIF:
		if (off == MTK_PRO7_BTIF_HANDSHAKE) hw->btif_handshake = val;
		else if (off == MTK_PRO7_BTIF_DMA_EN) hw->btif_dma_en = val;
		else if (off == MTK_PRO7_BTIF_WAK) hw->btif_wak = val;
		return true;
	default:
		return true;
	}
}

static bool
sim_hal_wr8(void *opaque, mtk_pro7_bt_region_t reg, uint32_t off, uint8_t val)
{
	sim_pro7_hw_t *hw = (sim_pro7_hw_t *)opaque;
	hw->mmio_writes++;
	if (reg == MTK_PRO7_BT_REG_BTIF && off == MTK_PRO7_BTIF_THR) {
		mtk_pro7_stp_evt_t ev = mtk_pro7_stp_rx_feed(&hw->ctrl_stp_rx, val);
		if (ev == MTK_STP_EVT_FRAME) {
			hw->ctrl_stp_tx.last_rx_ack = hw->ctrl_stp_rx.last_good_seq;
			if (hw->ctrl_stp_rx.last_task == MTK_PRO7_STP_TASK_WMT) {
				sim_hw_handle_wmt(hw, hw->ctrl_stp_rx.payload, hw->ctrl_stp_rx.last_len);
			} else if (hw->ctrl_stp_rx.last_task == hw->ctrl_stp_bt_ch) {
				sim_hw_handle_bt_hci(hw, hw->ctrl_stp_rx.payload, hw->ctrl_stp_rx.last_len);
			}
		}
	}
	return true;
}

static void
sim_hal_udelay(void *opaque, uint32_t usec)
{
	sim_pro7_hw_t *hw = (sim_pro7_hw_t *)opaque;
	hw->total_udelay_us += usec;
}

static mtk_pro7_bt_hal_t
sim_make_hal(sim_pro7_hw_t *hw)
{
	mtk_pro7_bt_hal_t h = {
		.opaque = hw,
		.rd32   = sim_hal_rd32,
		.wr32   = sim_hal_wr32,
		.wr8    = sim_hal_wr8,
		.udelay = sim_hal_udelay,
	};
	return h;
}

static void
sim_pump_btif_to_bridge(sim_pro7_hw_t *hw, mtk_pro7_bt_bridge_t *ctx)
{
	while (hw->rx_head != hw->rx_tail) {
		uint8_t b = hw->rx_fifo[hw->rx_head];
		hw->rx_head = (hw->rx_head + 1u) % sizeof(hw->rx_fifo);
		(void)mtk_pro7_bt_feed_stp_rx_bytes(ctx, &b, 1u, true);
	}
}

/* =========================================================================
 * Test 1: Zero-MMIO Safety (mode=0) & Read-Only Probe (mode=1)
 * ========================================================================= */
static void
test_zero_mmio_and_ro_probe(void)
{
	sim_pro7_hw_t hw;
	mtk_pro7_bt_bridge_t ctx;

	sim_hw_init(&hw);
	mtk_pro7_bt_hal_t hal = sim_make_hal(&hw);
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_OFF, &hal);

	CHECK(ctx.fsm_state == MTK_PRO7_BT_FSM_OFF, "mode=0 initial FSM OFF");
	CHECK(mtk_pro7_bt_probe_ro(&ctx) == MTK_PRO7_BT_ERR_DISABLED, "mode=0 probe refused");
	CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_ERR_DISABLED, "mode=0 bringup refused");
	CHECK(mtk_pro7_bt_quiesce(&ctx) == MTK_PRO7_BT_ERR_DISABLED, "mode=0 quiesce refused");
	CHECK(hw.mmio_reads == 0u, "mode=0 ZERO MMIO reads");
	CHECK(hw.mmio_writes == 0u, "mode=0 ZERO MMIO writes");
	CHECK(ctx.mmio_blocked >= 3u, "mode=0 mmio_blocked counted");
	CHECK((mtk_pro7_bt_poll_mask(&ctx) & MTK_PRO7_BT_POLL_HUP) != 0u, "mode=0 poll reports HUP");
	CHECK((mtk_pro7_bt_poll_mask(&ctx) & MTK_PRO7_BT_POLL_WRITABLE) == 0u, "mode=0 poll not writable");

	/* Mode 1: Read-only probe -> reads OK, ZERO writes */
	sim_hw_init(&hw);
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_PROBE, &hal);
	CHECK(mtk_pro7_bt_probe_ro(&ctx) == MTK_PRO7_BT_OK, "mode=1 probe succeeds");
	CHECK(ctx.fsm_state == MTK_PRO7_BT_FSM_PROBED, "mode=1 FSM PROBED");
	CHECK(ctx.consys_chip_id == MTK_PRO7_CONSYS_CHIP_ID_VAL, "mode=1 read CONSYS_CHIP_ID 0x0551");
	CHECK(hw.mmio_reads >= 5u, "mode=1 performed status reads");
	CHECK(hw.mmio_writes == 0u, "mode=1 performed ZERO MMIO writes");
	CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_ERR_DISABLED, "mode=1 bringup still refused");
	CHECK(hw.mmio_writes == 0u, "mode=1 still ZERO MMIO writes after bringup refusal");
}

/* =========================================================================
 * Test 2: SYS_CONN + TOPAXI[13|14] + BTIF/AP_DMA CG + WMT FUNC_ON / FUNC_OFF
 * ========================================================================= */
static void
test_bringup_and_quiesce_fsm(void)
{
	sim_pro7_hw_t hw;
	mtk_pro7_bt_bridge_t ctx;

	sim_hw_init(&hw);
	hw.inject_unsolicited_16 = true;
	mtk_pro7_bt_hal_t hal = sim_make_hal(&hw);
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_ACTIVE, &hal);

	CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_OK, "active bringup succeeds");
	CHECK(ctx.fsm_state == MTK_PRO7_BT_FSM_READY, "FSM reached READY");
	CHECK((hw.infra_cg0_sta & MTK_PRO7_INFRA_CG0_BTIF_BIT) == 0u, "BTIF CG0[31] ungated");
	CHECK((hw.infra_cg1_sta & MTK_PRO7_INFRA_CG1_APDMA_BIT) == 0u, "AP_DMA CG1[18] ungated");
	CHECK(hw.spm_poweron_cfg == MTK_PRO7_SPM_PROJECT_KEY, "SPM project key 0x0B160001 written");
	CHECK((hw.spm_pwr_status & MTK_PRO7_SPM_STA_CONN) != 0u, "SYS_CONN PWR_STATUS[1] set");
	CHECK((hw.spm_pwr_status_2nd & MTK_PRO7_SPM_STA_CONN) != 0u, "SYS_CONN PWR_STATUS_2ND[1] set");
	CHECK((hw.topaxi_prot_en & MTK_PRO7_TOPAXI_CONN_MASK) == 0u, "TOPAXI[13|14] released");
	CHECK((hw.btif_handshake & MTK_PRO7_BTIF_HANDSHAKE_NEW) != 0u, "BTIF new handshake enabled");
	CHECK(hw.ctrl_wmt_on_seen == 1u, "WMT FUNC_ON(BT=0) received by chip");
	CHECK(ctx.wmt_unsolicited_skipped == 1u, "unsolicited WMT 0x16 event safely skipped");
	CHECK((mtk_pro7_bt_poll_mask(&ctx) & MTK_PRO7_BT_POLL_WRITABLE) != 0u, "READY bridge writable");

	/* Clean WMT FUNC_OFF quiesce */
	ctx.adv_bridge.hw_adv_on = true;
	CHECK(mtk_pro7_bt_quiesce(&ctx) == MTK_PRO7_BT_OK, "quiesce succeeds cleanly");
	CHECK(ctx.fsm_state == MTK_PRO7_BT_FSM_OFF, "FSM returned to OFF after quiesce");
	CHECK(hw.ctrl_wmt_off_seen == 1u, "WMT FUNC_OFF(BT=0) received by chip");
	CHECK((hw.topaxi_prot_en & MTK_PRO7_TOPAXI_CONN_MASK) == MTK_PRO7_TOPAXI_CONN_MASK, "TOPAXI[13|14] re-protected");
	CHECK((hw.spm_conn_pwr_con & MTK_PRO7_PWR_ISO) != 0u, "SYS_CONN ISO re-asserted");
	CHECK((hw.spm_conn_pwr_con & (MTK_PRO7_PWR_ON | MTK_PRO7_PWR_ON_2ND)) == 0u, "SYS_CONN powered off");
	CHECK(!ctx.adv_bridge.hw_adv_on, "advertising disabled during quiesce");
	CHECK((mtk_pro7_bt_poll_mask(&ctx) & MTK_PRO7_BT_POLL_HUP) != 0u, "quiesced bridge reports HUP");

	/* Bounded timeout checks: SPM ACK stall & WMT stall must return TIMEOUT, never hang */
	sim_hw_init(&hw);
	hw.stall_spm_ack = true;
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_ACTIVE, &hal);
	CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_ERR_TIMEOUT, "SPM ACK stall hits bounded timeout");
	CHECK(ctx.fsm_state == MTK_PRO7_BT_FSM_FAULT, "FSM enters FAULT on SPM timeout");
	CHECK((mtk_pro7_bt_poll_mask(&ctx) & MTK_PRO7_BT_POLL_ERR) != 0u, "FAULT reports POLL_ERR");

	sim_hw_init(&hw);
	hw.stall_wmt_rx = true;
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_ACTIVE, &hal);
	CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_ERR_TIMEOUT, "WMT RX stall hits bounded timeout");

	/* Wrong CONSYS chip ID check */
	sim_hw_init(&hw);
	hw.consys_chip_id = 0xDEADu;
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_ACTIVE, &hal);
	CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_ERR_HW_ID, "wrong CONSYS chip ID rejected");
}

/* =========================================================================
 * Test 3: HCI-H4 Mux (CMD/ACL/SCO/EVT) over STP (Ch 0x00 & Ch 0x02) + Rings
 * ========================================================================= */
static void
test_h4_mux_stp_and_rings(void)
{
	/* Verify STP ARC-16 CRC reference vector ("123456789" -> 0xBB3D) */
	const uint8_t vec[9] = { '1','2','3','4','5','6','7','8','9' };
	CHECK(mtk_pro7_stp_crc16_arc(vec, 9u) == 0xBB3Du, "STP CRC-16/ARC poly 0xA001 == 0xBB3D");

	/* Test both STP channel 0x00 (MT6757 BT_TASK_INDX) and STP type 0x02 (legacy BT) */
	const uint8_t channels[2] = { MTK_PRO7_STP_TASK_BT_SOC, MTK_PRO7_STP_TYPE_BT_ALT };
	for (size_t c = 0u; c < 2u; c++) {
		sim_pro7_hw_t hw;
		mtk_pro7_bt_bridge_t ctx;
		sim_hw_init(&hw);
		hw.ctrl_stp_bt_ch = channels[c];
		mtk_pro7_bt_hal_t hal = sim_make_hal(&hw);
		mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_ACTIVE, &hal);
		mtk_pro7_bt_set_stp_bt_channel(&ctx, channels[c]);
		CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_OK, "bringup ok for STP channel");

		/* ACL (0x02) loopback */
		uint8_t acl[11] = { 0x02u, 0x01u, 0x20u, 0x06u, 0x00u, 0xDEu, 0xADu, 0xBEu, 0xEFu, 0xCAu, 0xFEu };
		CHECK(mtk_pro7_bt_host_write_bytes(&ctx, acl, sizeof(acl), true) == MTK_PRO7_BT_OK, "ACL TX ok");
		sim_pump_btif_to_bridge(&hw, &ctx);
		CHECK((mtk_pro7_bt_poll_mask(&ctx) & MTK_PRO7_BT_POLL_READABLE) != 0u, "ACL RX sets READABLE");
		uint8_t rx[64];
		size_t got = mtk_pro7_ring_pop(&ctx.rx_ring, rx, sizeof(rx));
		CHECK(got == sizeof(acl) && memcmp(rx, acl, sizeof(acl)) == 0, "ACL round-trip exact match");

		/* SCO (0x03) audio packet loopback */
		uint8_t sco[10] = { 0x03u, 0x02u, 0x00u, 0x06u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u };
		/* Feed byte-by-byte to stress H4 stream reassembly */
		for (size_t i = 0u; i < sizeof(sco); i++) {
			CHECK(mtk_pro7_bt_host_write_bytes(&ctx, &sco[i], 1u, true) == MTK_PRO7_BT_OK, "SCO byte TX");
		}
		sim_pump_btif_to_bridge(&hw, &ctx);
		got = mtk_pro7_ring_pop(&ctx.rx_ring, rx, sizeof(rx));
		CHECK(got == sizeof(sco) && memcmp(rx, sco, sizeof(sco)) == 0, "SCO byte-by-byte round-trip match");
	}

	/* STP duplicate seq, ACK-only, and 0x7F x 4 resync */
	mtk_pro7_stp_rx_t stp_rx;
	mtk_pro7_stp_tx_t stp_tx;
	mtk_pro7_stp_rx_init(&stp_rx, true);
	mtk_pro7_stp_tx_init(&stp_tx, true);

	uint8_t resync[4] = { 0x7Fu, 0x7Fu, 0x7Fu, 0x7Fu };
	mtk_pro7_stp_evt_t ev = MTK_STP_EVT_NONE;
	for (size_t i = 0u; i < 4u; i++) ev = mtk_pro7_stp_rx_feed(&stp_rx, resync[i]);
	CHECK(ev == MTK_STP_EVT_RESYNC && stp_rx.resync_events == 1u, "STP 4x 0x7F resync detected");

	uint8_t ack[4];
	(void)mtk_pro7_stp_encode_ack(3u, ack);
	for (size_t i = 0u; i < 4u; i++) ev = mtk_pro7_stp_rx_feed(&stp_rx, ack[i]);
	CHECK(ev == MTK_STP_EVT_ACK_ONLY && stp_rx.acks_ok == 1u, "STP ACK-only frame decoded");

	uint8_t p[4] = { 0x04u, 0x0Eu, 0x01u, 0x00u };
	uint8_t f0[32];
	size_t f0len = mtk_pro7_stp_encode(&stp_tx, MTK_PRO7_STP_TYPE_BT_ALT, p, sizeof(p), f0, sizeof(f0));
	for (size_t i = 0u; i < f0len; i++) ev = mtk_pro7_stp_rx_feed(&stp_rx, f0[i]);
	CHECK(ev == MTK_STP_EVT_FRAME && stp_rx.last_task == MTK_PRO7_STP_TYPE_BT_ALT, "STP frame seq 0 ok");
	/* Replay same frame -> duplicate seq drop */
	for (size_t i = 0u; i < f0len; i++) ev = mtk_pro7_stp_rx_feed(&stp_rx, f0[i]);
	CHECK(ev == MTK_STP_EVT_DUP_SEQ && stp_rx.dup_seq_drops == 1u, "STP duplicate seq dropped");

	/* Ring wrap-around stress */
	mtk_pro7_bt_ring_t ring;
	memset(&ring, 0, sizeof(ring));
	uint8_t blk[1000], out[1000];
	memset(blk, 0x5Au, sizeof(blk));
	for (int iter = 0; iter < 40; iter++) {
		CHECK(mtk_pro7_ring_push_all(&ring, blk, sizeof(blk)), "ring push wrap ok");
		CHECK(mtk_pro7_ring_pop(&ring, out, sizeof(out)) == sizeof(blk), "ring pop wrap ok");
	}
	CHECK(mtk_pro7_ring_used(&ring) == 0u && ring.drops == 0u, "ring wrap clean & 0 drops");
}

/* =========================================================================
 * Test 4: Apple bluetoothd Init Commands + BD_ADDR Fallback + Quirk Rewrites
 * ========================================================================= */
static void
test_bluetoothd_init_and_quirks(void)
{
	sim_pro7_hw_t hw;
	mtk_pro7_bt_bridge_t ctx;
	sim_hw_init(&hw);
	hw.zero_bd_addr_mode = true; /* Simulate unset NVRAM MAC returning all 00s */
	mtk_pro7_bt_hal_t hal = sim_make_hal(&hw);
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_ACTIVE, &hal);
	CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_OK, "bringup for bluetoothd init");

	const uint16_t init_ops[] = {
		MTK_HCI_OP_RESET,
		MTK_HCI_OP_READ_LOCAL_VERSION,
		MTK_HCI_OP_READ_BD_ADDR,
		MTK_HCI_OP_READ_LOCAL_FEATURES,
		MTK_HCI_OP_READ_LOCAL_COMMANDS,
		MTK_HCI_OP_WRITE_DEF_ERR_DATA_RPT,
		MTK_HCI_OP_LE_READ_BUFFER_SIZE,
		MTK_HCI_OP_LE_READ_LOCAL_FEATURES,
	};

	for (size_t i = 0u; i < sizeof(init_ops) / sizeof(init_ops[0]); i++) {
		uint8_t cmd[4] = {
			MTK_PRO7_HCI_H4_CMD,
			(uint8_t)(init_ops[i] & 0xFFu),
			(uint8_t)(init_ops[i] >> 8),
			0x00u
		};
		CHECK(mtk_pro7_bt_host_write_bytes(&ctx, cmd, sizeof(cmd), true) == MTK_PRO7_BT_OK, "init cmd tx");
		sim_pump_btif_to_bridge(&hw, &ctx);

		uint8_t evt[128];
		size_t elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
		CHECK(elen >= 7u && evt[0] == 0x04u && evt[1] == 0x0Eu, "init CC event received");
		CHECK(mtk_pro7_le16(evt + 4) == init_ops[i] && evt[6] == 0x00u, "init CC opcode & status 0x00");

		if (init_ops[i] == MTK_HCI_OP_READ_LOCAL_VERSION) {
			CHECK(elen == 15u && mtk_pro7_le16(evt + 11) == 0x0046u, "MediaTek manufacturer 0x0046");
		} else if (init_ops[i] == MTK_HCI_OP_READ_BD_ADDR) {
			CHECK(elen == 13u && !mtk_pro7_bt_bd_addr_is_zero(evt + 7), "fallback BD_ADDR non-zero");
			CHECK((evt[12] & 0x03u) == 0x02u, "fallback BD_ADDR locally administered unicast");
		} else if (init_ops[i] == MTK_HCI_OP_READ_LOCAL_COMMANDS) {
			CHECK(elen == 71u, "Read_Local_Supported_Commands 64B mask");
			CHECK((evt[7 + 18] & 0x08u) != 0u, "0x0C5B bit OR-ed into octet 18");
			CHECK((evt[7 + 24] & 0x60u) == 0x60u, "LE Host Support bits OR-ed into octet 24");
			CHECK(evt[7 + 25] == 0xF7u && evt[7 + 26] == 0xFFu &&
			      evt[7 + 27] == 0xFFu && evt[7 + 28] == 0x7Fu, "Legacy LE bits OR-ed into octets 25..28");
		} else if (init_ops[i] == MTK_HCI_OP_LE_READ_BUFFER_SIZE) {
			CHECK(elen == 10u && mtk_pro7_le16(evt + 7) == 251u && evt[9] == 8u, "LE buffer size valid");
		}
	}

	/* Verify NVRAM BD_ADDR setter rejects all-zero and accepts valid MAC */
	uint8_t zero_mac[6] = { 0 };
	uint8_t nv_mac[6]   = { 0x09u, 0x08u, 0x07u, 0x57u, 0x67u, 0x02u };
	CHECK(!mtk_pro7_bt_set_nvram_bd_addr(&ctx, zero_mac), "all-zero NVRAM MAC rejected");
	CHECK(mtk_pro7_bt_set_nvram_bd_addr(&ctx, nv_mac) && ctx.bd_addr_from_nvram, "valid NVRAM MAC stored");
}

/* =========================================================================
 * Test 5: F45-02 Heartbeat Shield & Apple Vendor Opcodes (0xFCxx / 0xFDxx)
 * ========================================================================= */
static void
test_f45_heartbeat_and_apple_vsc(void)
{
	sim_pro7_hw_t hw;
	mtk_pro7_bt_bridge_t ctx;
	sim_hw_init(&hw);
	mtk_pro7_bt_hal_t hal = sim_make_hal(&hw);
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_ACTIVE, &hal);
	CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_OK, "bringup for VSC shield");

	uint8_t evt[128];
	size_t elen;

	/* 1. 0xFCE2/0x0D periodic profiling stats heartbeat -> 8 zero bytes */
	uint8_t prof_cmd[9] = { 0x01u, 0xE2u, 0xFCu, 0x05u, 0x0Du, 0x00u, 0x00u, 0x00u, 0x01u };
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, prof_cmd, sizeof(prof_cmd), true) == MTK_PRO7_BT_OK, "0xFCE2/0x0D tx");
	elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
	CHECK(elen == 15u && evt[1] == 0x0Eu && mtk_pro7_le16(evt + 4) == 0xFCE2u && evt[6] == 0x00u,
	      "0xFCE2/0x0D answered with 8 zero bytes (prevents heartbeat SIGABRT)");

	/* 2. 0xFCE2/0x15 antenna pref & 0xFCE2/0x36 scan dup -> 16 zero bytes */
	uint8_t dup_cmd[9] = { 0x01u, 0xE2u, 0xFCu, 0x05u, 0x36u, 0x00u, 0x00u, 0x00u, 0x01u };
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, dup_cmd, sizeof(dup_cmd), true) == MTK_PRO7_BT_OK, "0xFCE2/0x36 tx");
	elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
	CHECK(elen == 23u && mtk_pro7_le16(evt + 4) == 0xFCE2u && evt[6] == 0x00u,
	      "0xFCE2/0x36 answered with 16 zero bytes");

	/* 3. 0xFD1B factory cal read -> 64 bytes starting with 0x51 */
	uint8_t cal_cmd[5] = { 0x01u, 0x1Bu, 0xFDu, 0x01u, 0x51u };
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, cal_cmd, sizeof(cal_cmd), true) == MTK_PRO7_BT_OK, "0xFD1B tx");
	elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
	CHECK(elen == 71u && mtk_pro7_le16(evt + 4) == 0xFD1Bu && evt[6] == 0x00u && evt[7] == 0x51u,
	      "0xFD1B answered with 64B (0x51 + zeros)");

	/* 4. Unlisted Apple 0xFCxx heartbeat/vendor opcodes -> safe empty CC status 0x00 */
	const uint16_t misc_vsc[] = { 0xFC1Cu, 0xFC4Eu, 0xFC79u, 0xFD47u };
	uint32_t bt_pkts_before = hw.ctrl_bt_pkts_seen;
	for (size_t i = 0u; i < sizeof(misc_vsc) / sizeof(misc_vsc[0]); i++) {
		uint8_t vcmd[6] = {
			0x01u, (uint8_t)(misc_vsc[i] & 0xFFu), (uint8_t)(misc_vsc[i] >> 8),
			0x02u, 0x01u, 0x00u
		};
		CHECK(mtk_pro7_bt_host_write_bytes(&ctx, vcmd, sizeof(vcmd), true) == MTK_PRO7_BT_OK, "misc VSC tx");
		elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
		CHECK(elen == 7u && evt[1] == 0x0Eu && mtk_pro7_le16(evt + 4) == misc_vsc[i] && evt[6] == 0x00u,
		      "misc 0xFCxx/0xFDxx safe empty CC status 0x00");
	}
	CHECK(hw.ctrl_bt_pkts_seen == bt_pkts_before, "VSCs intercepted cleanly without stalling chip");
	CHECK(ctx.heartbeat_acks >= 7u && ctx.vsc_acked >= 7u, "F45-02 heartbeat & VSC counters incremented");

	/* 5. RX fallback rewrite: controller Command Status 0x01 on OGF 0x3F -> CC status 0x00 */
	uint8_t cs_unk[7] = { 0x04u, 0x0Fu, 0x04u, 0x01u, 0x01u, 0x55u, 0xFCu };
	CHECK(mtk_pro7_bt_handle_ctrl_h4_pkt(&ctx, cs_unk, sizeof(cs_unk), true) == MTK_PRO7_BT_OK, "RX CS rewrite");
	elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
	CHECK(elen == 7u && evt[1] == 0x0Eu && mtk_pro7_le16(evt + 4) == 0xFC55u && evt[6] == 0x00u,
	      "RX Command Status 0x01 rewritten to Command Complete 0x00");
}

/* =========================================================================
 * Test 6: AirDrop BLE Continuity Advertising Bridge (0xFCE9 / 0x004C / 0xFD48)
 * ========================================================================= */
static void
test_airdrop_continuity_bridge(void)
{
	sim_pro7_hw_t hw;
	mtk_pro7_bt_bridge_t ctx;
	sim_hw_init(&hw);
	mtk_pro7_bt_hal_t hal = sim_make_hal(&hw);
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_ACTIVE, &hal);
	CHECK(mtk_pro7_bt_bringup(&ctx) == MTK_PRO7_BT_OK, "bringup for AirDrop bridge");

	/* 1. Direct AD validator tests: AirDrop (0x05), AirPods (0x07), compound (0x10 + 0x05) */
	uint8_t ad_airdrop[] = {
		0x02u, 0x01u, 0x1Au,
		0x0Au, 0xFFu, 0x4Cu, 0x00u, 0x05u, 0x05u, 0x00u, 0x00u, 0x11u, 0x22u, 0x33u
	};
	int ctype = -1;
	bool conn = false;
	CHECK(mtk_pro7_adv_validate_ad(ad_airdrop, sizeof(ad_airdrop), &ctype, &conn), "valid AirDrop AD");
	CHECK(ctype == MTK_CONTINUITY_AIRDROP && conn, "detected AirDrop (0x05) + connectable flags");

	uint8_t ad_compound[] = {
		0x0Fu, 0xFFu, 0x4Cu, 0x00u,
		0x10u, 0x03u, 0x01u, 0x02u, 0x03u, /* Nearby Info */
		0x05u, 0x05u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu /* AirDrop */
	};
	CHECK(mtk_pro7_adv_validate_ad(ad_compound, sizeof(ad_compound), &ctype, &conn), "compound 0x004C valid");
	CHECK(ctype == MTK_CONTINUITY_AIRDROP, "compound 0x10+0x05 detects AirDrop");

	/* 2. 0xFCE9 sub-op 0x32 with AirDrop Continuity payload -> emits 0x2006 + 0x2008 + 0x200A(1) */
	uint8_t fce9_airdrop[4 + 2 + sizeof(ad_airdrop) + 8];
	memset(fce9_airdrop, 0, sizeof(fce9_airdrop));
	fce9_airdrop[0] = MTK_PRO7_HCI_H4_CMD;
	mtk_pro7_put_le16(fce9_airdrop + 1, MTK_APPLE_VSC_LE_META);
	fce9_airdrop[3] = (uint8_t)(sizeof(fce9_airdrop) - 4u);
	fce9_airdrop[4] = MTK_APPLE_FCE9_SUB_SET_ADV_EX;
	fce9_airdrop[5] = 0x01u; /* slot 1 */
	memcpy(fce9_airdrop + 8, ad_airdrop, sizeof(ad_airdrop));

	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, fce9_airdrop, sizeof(fce9_airdrop), true) == MTK_PRO7_BT_OK,
	      "0xFCE9/0x32 AirDrop tx");
	CHECK(ctx.adv_bridge.tx_2006 == 1u && ctx.adv_bridge.tx_2008 == 1u && ctx.adv_bridge.tx_200a == 1u,
	      "0xFCE9/0x32 emitted 0x2006 + 0x2008 + 0x200A");
	CHECK(ctx.adv_bridge.hw_adv_on, "controller advertising mirrored ON");
	CHECK(ctx.adv_bridge.airdrop_pkts == 1u, "AirDrop Continuity packet counted");

	/* Verify bluetoothd sees ONLY the empty CC status 0x00 for 0xFCE9 (bridge CCs suppressed!) */
	sim_pump_btif_to_bridge(&hw, &ctx);
	CHECK(ctx.adv_bridge.rx_cc_hidden == 3u, "3 bridge CCs (2006/2008/200A) hidden from bluetoothd");
	uint8_t evt[64];
	size_t elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
	CHECK(elen == 7u && evt[1] == 0x0Eu && mtk_pro7_le16(evt + 4) == 0xFCE9u && evt[6] == 0x00u,
	      "0xFCE9 answered with empty CC status 0x00");
	CHECK(mtk_pro7_ring_used(&ctx.rx_ring) == 0u, "no leaked bridge CCs in rx_ring");

	/* 3. 0xFD48 random address while advertising ON -> pauses 0x200A(0), sends 0x2005, resumes on 0x2005 CC */
	uint8_t fd48[11] = { 0x01u, 0x48u, 0xFDu, 0x07u, 0x01u, 0x1Au, 0x2Bu, 0x3Cu, 0x4Du, 0x5Eu, 0xC1u };
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, fd48, sizeof(fd48), true) == MTK_PRO7_BT_OK, "0xFD48 tx");
	CHECK(ctx.adv_bridge.rand_addr_set && ctx.adv_bridge.own_addr_type == 0x01u, "0xFD48 set random addr");
	CHECK(ctx.adv_bridge.resume_adv_after_rand, "adv paused for 0x2005 per Core 5.x");
	/* Pump chip CCs: 0x200A(0) hidden, 0x2005 CC triggers resume (0x2006 + 0x200A(1)) */
	sim_pump_btif_to_bridge(&hw, &ctx);
	sim_pump_btif_to_bridge(&hw, &ctx);
	CHECK(ctx.adv_bridge.hw_adv_on, "advertising resumed after 0x2005 CC");
	elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
	CHECK(elen == 8u && mtk_pro7_le16(evt + 4) == 0xFD48u && evt[6] == 0x00u && evt[7] == 0x00u,
	      "0xFD48 answered with status 0 + instance 0");

	/* 4. LE Advertising Report (0x3E) passes through untouched even while bridge is active */
	uint8_t le_rep[16] = {
		0x04u, 0x3Eu, 0x0Du, 0x02u, 0x01u, 0x03u, 0x01u,
		0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu, 0xFFu, 0x01u, 0x00u, 0xC0u
	};
	sim_hw_send_stp(&hw, hw.ctrl_stp_bt_ch, le_rep, sizeof(le_rep));
	sim_pump_btif_to_bridge(&hw, &ctx);
	elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
	CHECK(elen == sizeof(le_rep) && memcmp(evt, le_rep, sizeof(le_rep)) == 0,
	      "LE Advertising Report (0x3E) passed through untouched");

	/* 5. 0xFCE9/0x32 all-zero slot clear -> ACKs cleanly with 0 emitted HCI commands */
	uint8_t fce9_zero[20];
	memset(fce9_zero, 0, sizeof(fce9_zero));
	fce9_zero[0] = 0x01u;
	mtk_pro7_put_le16(fce9_zero + 1, MTK_APPLE_VSC_LE_META);
	fce9_zero[3] = 16u;
	fce9_zero[4] = MTK_APPLE_FCE9_SUB_SET_ADV_EX;
	uint32_t tx2008_before = ctx.adv_bridge.tx_2008;
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, fce9_zero, sizeof(fce9_zero), true) == MTK_PRO7_BT_OK,
	      "0xFCE9/0x32 all-zero clear tx");
	CHECK(ctx.adv_bridge.tx_2008 == tx2008_before, "all-zero 0x32 emitted zero garbage HCI cmds");
	elen = mtk_pro7_ring_pop(&ctx.rx_ring, evt, sizeof(evt));
	CHECK(elen == 7u && mtk_pro7_le16(evt + 4) == 0xFCE9u && evt[6] == 0x00u, "all-zero 0x32 ACKed");

	/* 6. 0xFCE9/0x35 disable slot -> emits 0x200A(0) */
	uint8_t fce9_dis[6] = { 0x01u, 0xE9u, 0xFCu, 0x02u, 0x35u, 0x01u };
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, fce9_dis, sizeof(fce9_dis), true) == MTK_PRO7_BT_OK,
	      "0xFCE9/0x35 disable tx");
	CHECK(!ctx.adv_bridge.hw_adv_on, "0xFCE9/0x35 disabled advertising");

	/* 7. Direct standard 0x2006 / 0x2008 / 0x200A commands validated & tracked */
	uint8_t cmd_2006[19];
	memset(cmd_2006, 0, sizeof(cmd_2006));
	cmd_2006[0] = 0x01u; cmd_2006[1] = 0x06u; cmd_2006[2] = 0x20u; cmd_2006[3] = 0x0Fu;
	mtk_pro7_put_le16(cmd_2006 + 4, 0x00A0u);
	mtk_pro7_put_le16(cmd_2006 + 6, 0x00F0u);
	cmd_2006[17] = 0x07u;
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, cmd_2006, sizeof(cmd_2006), true) == MTK_PRO7_BT_OK,
	      "direct 0x2006 valid params ok");

	uint8_t cmd_2008[36];
	memset(cmd_2008, 0, sizeof(cmd_2008));
	cmd_2008[0] = 0x01u; cmd_2008[1] = 0x08u; cmd_2008[2] = 0x20u; cmd_2008[3] = 0x20u;
	cmd_2008[4] = (uint8_t)sizeof(ad_airdrop);
	memcpy(cmd_2008 + 5, ad_airdrop, sizeof(ad_airdrop));
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, cmd_2008, sizeof(cmd_2008), true) == MTK_PRO7_BT_OK,
	      "direct 0x2008 Apple AirDrop AD ok");
	CHECK(ctx.adv_bridge.airdrop_pkts == 2u, "direct 0x2008 AirDrop counted");
}

/* =========================================================================
 * Test 7: Malformed Packet, Bad CRC, Oversize & Invalid AD Rejection
 * ========================================================================= */
static void
test_malformed_rejection(void)
{
	mtk_pro7_bt_bridge_t ctx;
	mtk_pro7_bt_bridge_init(&ctx, MTK_PRO7_BT_MODE_ACTIVE, NULL);

	/* 1. Invalid H4 indicator bytes */
	uint8_t bad_ind[2] = { 0x00u, 0xFFu };
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, &bad_ind[0], 1u, false) == MTK_PRO7_BT_ERR_MALFORMED, "H4 type 0x00 rejected");
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, &bad_ind[1], 1u, false) == MTK_PRO7_BT_ERR_MALFORMED, "H4 type 0xFF rejected");

	/* 2. Oversize ACL packet (> MTK_PRO7_HCI_MAX_PKT = 1032) */
	uint8_t big_acl[5] = { 0x02u, 0x01u, 0x20u, 0xFFu, 0x0Fu }; /* dlen = 4095 */
	CHECK(mtk_pro7_hci_h4_expected_len(big_acl, sizeof(big_acl)) == -1, "oversize ACL rejected");
	CHECK(mtk_pro7_bt_host_write_bytes(&ctx, big_acl, sizeof(big_acl), false) == MTK_PRO7_BT_ERR_MALFORMED,
	      "oversize ACL rejected in stream");

	/* 3. Truncated H4 packet in packet API */
	uint8_t trunc_cmd[3] = { 0x01u, 0x03u, 0x0Cu };
	CHECK(!mtk_pro7_hci_h4_validate_pkt(trunc_cmd, sizeof(trunc_cmd)), "truncated H4 CMD rejected");
	CHECK(mtk_pro7_bt_handle_host_pkt(&ctx, trunc_cmd, sizeof(trunc_cmd), false) == MTK_PRO7_BT_ERR_MALFORMED,
	      "handle_host_pkt rejects truncated CMD");

	/* 4. Host sending Event (0x04) downward rejected */
	uint8_t bad_dir[4] = { 0x04u, 0x0Eu, 0x01u, 0x00u };
	CHECK(mtk_pro7_bt_handle_host_pkt(&ctx, bad_dir, sizeof(bad_dir), false) == MTK_PRO7_BT_ERR_MALFORMED,
	      "host->ctrl H4 Event 0x04 rejected");

	/* 5. STP bad header checksum, bad ARC-16 CRC, and oversize length (> 2048) */
	uint8_t bad_hdr[4] = { 0x80u, 0x20u, 0x04u, 0xFFu };
	CHECK(mtk_pro7_bt_feed_stp_rx_bytes(&ctx, bad_hdr, sizeof(bad_hdr), false) == MTK_PRO7_BT_ERR_MALFORMED,
	      "STP bad header checksum rejected");
	CHECK(ctx.stp_rx.hdr_errors == 1u, "STP hdr_errors incremented");

	uint8_t bad_len[4] = { 0x80u, 0x2Fu, 0xFFu, (uint8_t)(0x80u + 0x2Fu + 0xFFu) }; /* len = 4095 */
	CHECK(mtk_pro7_bt_feed_stp_rx_bytes(&ctx, bad_len, sizeof(bad_len), false) == MTK_PRO7_BT_ERR_MALFORMED,
	      "STP oversize length rejected");
	CHECK(ctx.stp_rx.len_errors == 1u, "STP len_errors incremented");

	mtk_pro7_stp_tx_t bad_tx;
	mtk_pro7_stp_tx_init(&bad_tx, true);
	uint8_t valid_evt[7] = { 0x04u, 0x0Eu, 0x04u, 0x01u, 0x03u, 0x0Cu, 0x00u };
	uint8_t bad_crc_frame[32];
	size_t flen = mtk_pro7_stp_encode(&bad_tx, MTK_PRO7_STP_TASK_BT_SOC, valid_evt, sizeof(valid_evt),
	                                  bad_crc_frame, sizeof(bad_crc_frame));
	bad_crc_frame[flen - 1u] ^= 0xFFu; /* Corrupt CRC */
	CHECK(mtk_pro7_bt_feed_stp_rx_bytes(&ctx, bad_crc_frame, flen, false) == MTK_PRO7_BT_ERR_MALFORMED,
	      "STP bad ARC-16 CRC rejected");
	CHECK(ctx.stp_rx.crc_errors == 1u, "STP crc_errors incremented");

	/* 6. Malformed BLE AD & Apple 0x004C payloads rejected */
	uint8_t ad_trunc[4] = { 0x05u, 0xFFu, 0x4Cu, 0x00u };
	CHECK(!mtk_pro7_adv_validate_ad(ad_trunc, sizeof(ad_trunc), NULL, NULL), "truncated AD TLV rejected");

	uint8_t ad_bad_type[3] = { 0x02u, 0x00u, 0x01u };
	CHECK(!mtk_pro7_adv_validate_ad(ad_bad_type, sizeof(ad_bad_type), NULL, NULL), "AD type 0x00 rejected");

	uint8_t ad_bad_airdrop[6] = { 0x05u, 0xFFu, 0x4Cu, 0x00u, 0x05u, 0x00u }; /* AirDrop sublen=0 */
	CHECK(!mtk_pro7_adv_validate_ad(ad_bad_airdrop, sizeof(ad_bad_airdrop), NULL, NULL),
	      "zero-length AirDrop sub-TLV rejected");

	uint8_t ad_trailing_junk[6] = { 0x02u, 0x01u, 0x06u, 0x00u, 0x00u, 0xFFu };
	CHECK(!mtk_pro7_adv_validate_ad(ad_trailing_junk, sizeof(ad_trailing_junk), NULL, NULL),
	      "non-zero byte after AD terminator rejected");

	uint8_t cmd_bad_2008[36];
	memset(cmd_bad_2008, 0, sizeof(cmd_bad_2008));
	cmd_bad_2008[0] = 0x01u; cmd_bad_2008[1] = 0x08u; cmd_bad_2008[2] = 0x20u; cmd_bad_2008[3] = 0x20u;
	cmd_bad_2008[4] = 32u; /* > 31 illegal */
	CHECK(mtk_pro7_bt_handle_host_pkt(&ctx, cmd_bad_2008, sizeof(cmd_bad_2008), false) == MTK_PRO7_BT_ERR_MALFORMED,
	      "0x2008 with Advertising_Data_Length=32 rejected");

	/* Invalid 0x2006 interval (below 0x0020 bound) */
	uint8_t cmd_bad_2006[19];
	memset(cmd_bad_2006, 0, sizeof(cmd_bad_2006));
	cmd_bad_2006[0] = 0x01u; cmd_bad_2006[1] = 0x06u; cmd_bad_2006[2] = 0x20u; cmd_bad_2006[3] = 0x0Fu;
	mtk_pro7_put_le16(cmd_bad_2006 + 4, 0x0010u);
	mtk_pro7_put_le16(cmd_bad_2006 + 6, 0x00A0u);
	CHECK(mtk_pro7_bt_handle_host_pkt(&ctx, cmd_bad_2006, sizeof(cmd_bad_2006), false) == MTK_PRO7_BT_ERR_MALFORMED,
	      "0x2006 interval < 0x0020 rejected");
}

int
main(void)
{
	test_zero_mmio_and_ro_probe();
	test_bringup_and_quiesce_fsm();
	test_h4_mux_stp_and_rings();
	test_bluetoothd_init_and_quirks();
	test_f45_heartbeat_and_apple_vsc();
	test_airdrop_continuity_bridge();
	test_malformed_rejection();

	printf("P7W3-04 BT+AirDrop Bridge Tests: %u passed, %u failed\n", g_pass, g_fail);
	return (g_fail == 0u) ? 0 : 1;
}

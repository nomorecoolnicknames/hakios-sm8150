/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_bt_ios_bridge_logic.h — Pure Freestanding C11 MediaTek CONSYS_6757
 * (Meizu PRO 7 / MT6757CD + MT6625L) Bluetooth BTIF/STP/WMT -> iOS 16.5
 * bluetoothd + AirDrop BLE Continuity Bridge.
 *
 * Verified hardware & upstream references:
 *   - Wave-1 MZ11: mtk_meizu_connsys_btif_logic.h (BTIF, APDMA VFF, STP ARC-16, WMT)
 *   - P7-10 Audit: mtk_pro7_clk_pin_defs.h (SCPSYS SYS_CONN 0x1000632C,
 *                  INFRA_TOPAXI_PROT[13|14], INFRA_SW_CG_0[31] BTIF, INFRA_SW_CG_1[18] AP_DMA)
 *   - Upstream HakiOS MTK stack: RedwoodBluetooth.cpp, redwood_mtkbt_skel.c,
 *                  redwood_btsk.c, redwood_connsys.c
 *   - Proven iOS 16.5 bluetoothd / AirDrop Continuity bridge semantics
 *
 * Compiles cleanly under both XNU -DKERNEL and host GCC/Clang with:
 *   -std=c11 -Wall -Wextra -Wpedantic -Werror
 *
 * ZERO secrets, ZERO real device MACs, ZERO MMIO when meizu_connsys_bt=0.
 */

#ifndef MTK_PRO7_BT_IOS_BRIDGE_LOGIC_H
#define MTK_PRO7_BT_IOS_BRIDGE_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Boot Modes & Verified MT6757CD (PRO 7) CONSYS / SCPSYS / BTIF Map
 * ========================================================================= */

typedef enum mtk_pro7_bt_mode {
	MTK_PRO7_BT_MODE_OFF    = 0, /* Default: 0 MMIO, 0 /dev/ nodes */
	MTK_PRO7_BT_MODE_PROBE  = 1, /* Read-only HW probe: 0 MMIO writes */
	MTK_PRO7_BT_MODE_ACTIVE = 2, /* Opt-in active CONSYS/BTIF/WMT + iOS bridge */
} mtk_pro7_bt_mode_t;

typedef enum mtk_pro7_bt_region {
	MTK_PRO7_BT_REG_INFRA       = 0, /* 0x10001000 INFRACFG_AO */
	MTK_PRO7_BT_REG_SPM         = 1, /* 0x10006000 SCPSYS / SPM */
	MTK_PRO7_BT_REG_RGU         = 2, /* 0x10007000 TOPRGU */
	MTK_PRO7_BT_REG_CONSYS_MCU  = 3, /* 0x18070000 CONSYS MCU */
	MTK_PRO7_BT_REG_BTIF        = 4, /* 0x1100C000 BTIF */
	MTK_PRO7_BT_REG_BTIF_TX_DMA = 5, /* 0x11000980 BTIF TX APDMA */
	MTK_PRO7_BT_REG_BTIF_RX_DMA = 6, /* 0x11000A00 BTIF RX APDMA */
	MTK_PRO7_BT_REG_COUNT       = 7,
} mtk_pro7_bt_region_t;

/* Verified MT6757CD physical bases (pro7s-stock-boot-dtb.dts & P7-10) */
#define MTK_PRO7_INFRA_PA            0x10001000u
#define MTK_PRO7_SPM_PA              0x10006000u
#define MTK_PRO7_RGU_PA              0x10007000u
#define MTK_PRO7_CONSYS_MCU_PA       0x18070000u
#define MTK_PRO7_BTIF_PA             0x1100C000u
#define MTK_PRO7_BTIF_TX_DMA_PA      0x11000980u
#define MTK_PRO7_BTIF_RX_DMA_PA      0x11000A00u

/* INFRACFG_AO (0x10001000): CG registers (active-LOW: 0=ON, 1=GATED) & TOPAXI */
#define MTK_PRO7_INFRA_SW_CG_0_SET   0x0080u
#define MTK_PRO7_INFRA_SW_CG_0_CLR   0x0084u
#define MTK_PRO7_INFRA_SW_CG_0_STA   0x0090u
#define MTK_PRO7_INFRA_SW_CG_1_SET   0x0088u
#define MTK_PRO7_INFRA_SW_CG_1_CLR   0x008Cu
#define MTK_PRO7_INFRA_SW_CG_1_STA   0x0094u
#define MTK_PRO7_INFRA_CG0_BTIF_BIT  (1u << 31) /* BTIF clock gate */
#define MTK_PRO7_INFRA_CG1_APDMA_BIT (1u << 18) /* AP_DMA clock gate */

#define MTK_PRO7_TOPAXI_PROT_EN      0x0220u
#define MTK_PRO7_TOPAXI_PROT_STA1    0x0228u
#define MTK_PRO7_TOPAXI_CONN_MASK    ((1u << 13) | (1u << 14))

/* SCPSYS / SPM (0x10006000): SYS_CONN MTCMOS domain */
#define MTK_PRO7_SPM_POWERON_CFG_EN  0x0000u
#define MTK_PRO7_SPM_PROJECT_KEY     ((0x0B16u << 16) | 1u)
#define MTK_PRO7_SPM_PWR_STATUS      0x0180u
#define MTK_PRO7_SPM_PWR_STATUS_2ND  0x0184u
#define MTK_PRO7_SPM_CONN_PWR_CON    0x032Cu
#define MTK_PRO7_SPM_STA_CONN        (1u << 1)
#define MTK_PRO7_PWR_RST_B           (1u << 0)
#define MTK_PRO7_PWR_ISO             (1u << 1)
#define MTK_PRO7_PWR_ON              (1u << 2)
#define MTK_PRO7_PWR_ON_2ND          (1u << 3)
#define MTK_PRO7_PWR_CLK_DIS         (1u << 4)

/* TOPRGU (0x10007000) & CONSYS MCU (0x18070000) */
#define MTK_PRO7_RGU_CONSYS_SW_RST   0x0018u
#define MTK_PRO7_RGU_CONSYS_RST_BIT  (1u << 12)
#define MTK_PRO7_RGU_CONSYS_KEY      (0x88u << 24)
#define MTK_PRO7_CONSYS_CHIP_ID_OFF  0x0008u
#define MTK_PRO7_CONSYS_CHIP_ID_VAL  0x0551u

/* BTIF registers (0x1100C000, verified MZ11) */
#define MTK_PRO7_BTIF_RBR            0x00u
#define MTK_PRO7_BTIF_THR            0x00u
#define MTK_PRO7_BTIF_IER            0x04u
#define MTK_PRO7_BTIF_FIFOCTRL       0x08u
#define MTK_PRO7_BTIF_FAKELCR        0x0Cu
#define MTK_PRO7_BTIF_LSR            0x14u
#define MTK_PRO7_BTIF_DMA_EN         0x4Cu
#define MTK_PRO7_BTIF_TRI_LVL        0x60u
#define MTK_PRO7_BTIF_WAK            0x64u
#define MTK_PRO7_BTIF_HANDSHAKE      0x6Cu

#define MTK_PRO7_BTIF_LSR_DR         (1u << 0)
#define MTK_PRO7_BTIF_LSR_THRE       (1u << 5)
#define MTK_PRO7_BTIF_LSR_TEMT       (1u << 6)
#define MTK_PRO7_BTIF_FIFO_CLR_RX    (1u << 1)
#define MTK_PRO7_BTIF_FIFO_CLR_TX    (1u << 2)
#define MTK_PRO7_BTIF_DMA_AUTO_RST   (1u << 2)
#define MTK_PRO7_BTIF_HANDSHAKE_NEW  (1u << 0)

/* Bounded poll limits (never spin indefinitely) */
#define MTK_PRO7_BT_POLL_MAX         5000u
#define MTK_PRO7_BT_WMT_MAX_EVENTS   16u
#define MTK_PRO7_BT_PIO_POLL_MAX     4000u

/* =========================================================================
 * 2. Error Codes, Poll Readiness Flags & FSM States
 * ========================================================================= */

typedef enum mtk_pro7_bt_err {
	MTK_PRO7_BT_OK            =  0,
	MTK_PRO7_BT_ERR_DISABLED  = -1,
	MTK_PRO7_BT_ERR_ARG       = -2,
	MTK_PRO7_BT_ERR_TIMEOUT   = -3,
	MTK_PRO7_BT_ERR_HW_ID     = -4,
	MTK_PRO7_BT_ERR_WMT       = -5,
	MTK_PRO7_BT_ERR_MALFORMED = -6,
	MTK_PRO7_BT_ERR_FULL      = -7,
	MTK_PRO7_BT_ERR_STATE     = -8,
} mtk_pro7_bt_err_t;

/* kqueue / select / poll readiness bitmask */
#define MTK_PRO7_BT_POLL_READABLE    (1u << 0)
#define MTK_PRO7_BT_POLL_WRITABLE    (1u << 1)
#define MTK_PRO7_BT_POLL_HUP         (1u << 2)
#define MTK_PRO7_BT_POLL_ERR         (1u << 3)

typedef enum mtk_pro7_bt_fsm_state {
	MTK_PRO7_BT_FSM_OFF          = 0,
	MTK_PRO7_BT_FSM_PROBED       = 1,
	MTK_PRO7_BT_FSM_CLK_UNGATED  = 2,
	MTK_PRO7_BT_FSM_SYS_CONN_ON  = 3,
	MTK_PRO7_BT_FSM_BTIF_READY   = 4,
	MTK_PRO7_BT_FSM_WMT_HWVER    = 5,
	MTK_PRO7_BT_FSM_WMT_BT_ON    = 6,
	MTK_PRO7_BT_FSM_READY        = 7,
	MTK_PRO7_BT_FSM_QUIESCING    = 8,
	MTK_PRO7_BT_FSM_FAULT        = 9,
} mtk_pro7_bt_fsm_state_t;

/* =========================================================================
 * 3. STP Framing (MZ11 Compatible: CRC-16/ARC 0xA001) & WMT Protocol
 * ========================================================================= */

/*
 * MediaTek STP wire channels:
 *   - MT6757 stp_exp.h & redwood_connsys.c use BT_TASK_INDX=0, WMT_TASK_INDX=4.
 *   - Legacy STP docs/mux layers also define BT type 0x02 (supported & selectable).
 */
#define MTK_PRO7_STP_TASK_BT_SOC     0x00u /* Real MT6757/CONSYS BT_TASK_INDX */
#define MTK_PRO7_STP_TYPE_BT_ALT     0x02u /* Alternate STP BT type 0x02 */
#define MTK_PRO7_STP_TASK_WMT        0x04u /* WMT control task */

#define MTK_PRO7_STP_HDR_SIZE        4u
#define MTK_PRO7_STP_CRC_SIZE        2u
#define MTK_PRO7_STP_MAX_PAYLOAD     2048u
#define MTK_PRO7_STP_MAX_FRAME       (MTK_PRO7_STP_HDR_SIZE + MTK_PRO7_STP_MAX_PAYLOAD + MTK_PRO7_STP_CRC_SIZE)
#define MTK_PRO7_STP_RESYNC_BYTE     0x7Fu

#define MTK_PRO7_WMT_DIR_CMD         0x01u
#define MTK_PRO7_WMT_DIR_EVT         0x02u
#define MTK_PRO7_WMT_OP_FUNC_CTRL    0x06u
#define MTK_PRO7_WMT_OP_REG_RW       0x08u
#define MTK_PRO7_WMT_OP_UNSOLICITED  0x16u
#define MTK_PRO7_WMT_FUNC_BT         0x00u

static inline uint16_t
mtk_pro7_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void
mtk_pro7_put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

/* Real MediaTek CONNSYS STP CRC-16/ARC (poly 0xA001, init 0x0000) */
static inline uint16_t
mtk_pro7_stp_crc16_arc(const uint8_t *bytes, size_t len)
{
	uint16_t crc = 0x0000u;
	for (size_t i = 0u; i < len; i++) {
		crc ^= (uint16_t)bytes[i];
		for (int bit = 0; bit < 8; bit++) {
			crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0xA001u)
			                 : (uint16_t)(crc >> 1);
		}
	}
	return crc;
}

typedef struct mtk_pro7_stp_tx {
	bool    full_mode;
	uint8_t tx_seq;      /* 0..7 */
	uint8_t last_rx_ack; /* 7 before first RX frame */
	uint32_t frames_sent;
} mtk_pro7_stp_tx_t;

typedef enum mtk_pro7_stp_rx_state {
	MTK_STP_S_SYNC = 0,
	MTK_STP_S_HDR1,
	MTK_STP_S_HDR2,
	MTK_STP_S_HDR3,
	MTK_STP_S_PAYLOAD,
	MTK_STP_S_CRC0,
	MTK_STP_S_CRC1,
} mtk_pro7_stp_rx_state_t;

typedef enum mtk_pro7_stp_evt {
	MTK_STP_EVT_NONE     = 0,
	MTK_STP_EVT_FRAME    = 1,
	MTK_STP_EVT_ACK_ONLY = 2,
	MTK_STP_EVT_DUP_SEQ  = 3,
	MTK_STP_EVT_RESYNC   = 4,
	MTK_STP_EVT_ERR_HDR  = 5,
	MTK_STP_EVT_ERR_CRC  = 6,
	MTK_STP_EVT_ERR_LEN  = 7,
} mtk_pro7_stp_evt_t;

typedef struct mtk_pro7_stp_rx {
	bool                    full_mode;
	mtk_pro7_stp_rx_state_t state;
	uint8_t                 hdr[MTK_PRO7_STP_HDR_SIZE];
	uint8_t                 payload[MTK_PRO7_STP_MAX_PAYLOAD];
	uint16_t                expected_len;
	uint16_t                got_len;
	uint8_t                 crc_lo;
	uint8_t                 expect_seq;
	uint8_t                 last_good_seq;
	uint8_t                 resync_run;

	uint8_t                 last_task;
	uint8_t                 last_seq;
	uint8_t                 last_ack;
	uint16_t                last_len;

	uint32_t                frames_ok;
	uint32_t                acks_ok;
	uint32_t                dup_seq_drops;
	uint32_t                hdr_errors;
	uint32_t                crc_errors;
	uint32_t                len_errors;
	uint32_t                resync_events;
} mtk_pro7_stp_rx_t;

static inline void
mtk_pro7_stp_tx_init(mtk_pro7_stp_tx_t *tx, bool full_mode)
{
	if (!tx) {
		return;
	}
	memset(tx, 0, sizeof(*tx));
	tx->full_mode   = full_mode;
	tx->last_rx_ack = 7u;
}

static inline void
mtk_pro7_stp_rx_init(mtk_pro7_stp_rx_t *rx, bool full_mode)
{
	if (!rx) {
		return;
	}
	memset(rx, 0, sizeof(*rx));
	rx->full_mode     = full_mode;
	rx->state         = MTK_STP_S_SYNC;
	rx->expect_seq    = 0u;
	rx->last_good_seq = 7u;
}

static inline size_t
mtk_pro7_stp_encode(mtk_pro7_stp_tx_t *tx, uint8_t task,
                    const uint8_t *payload, size_t len,
                    uint8_t *out, size_t out_cap)
{
	if (!tx || !out || len > MTK_PRO7_STP_MAX_PAYLOAD || (len > 0u && !payload)) {
		return 0u;
	}
	size_t total = MTK_PRO7_STP_HDR_SIZE + len + MTK_PRO7_STP_CRC_SIZE;
	if (total > out_cap) {
		return 0u;
	}
	uint8_t b0 = (uint8_t)(0x80u | (tx->full_mode
	             ? (uint8_t)(((tx->tx_seq & 7u) << 3) | (tx->last_rx_ack & 7u))
	             : 0u));
	uint8_t b1 = (uint8_t)(((task & 0x0Fu) << 4) | (uint8_t)((len >> 8) & 0x0Fu));
	uint8_t b2 = (uint8_t)(len & 0xFFu);
	uint8_t b3 = tx->full_mode ? (uint8_t)((b0 + b1 + b2) & 0xFFu) : 0x00u;

	out[0] = b0;
	out[1] = b1;
	out[2] = b2;
	out[3] = b3;
	if (len > 0u) {
		memcpy(out + 4, payload, len);
	}
	uint16_t crc = tx->full_mode ? mtk_pro7_stp_crc16_arc(payload, len) : 0u;
	out[4u + len] = (uint8_t)(crc & 0xFFu);
	out[5u + len] = (uint8_t)((crc >> 8) & 0xFFu);
	if (tx->full_mode) {
		tx->tx_seq = (uint8_t)((tx->tx_seq + 1u) & 7u);
	}
	tx->frames_sent++;
	return total;
}

static inline size_t
mtk_pro7_stp_encode_ack(uint8_t last_rx_seq, uint8_t out[MTK_PRO7_STP_HDR_SIZE])
{
	out[0] = (uint8_t)(0x80u | (last_rx_seq & 7u));
	out[1] = 0x00u;
	out[2] = 0x00u;
	out[3] = out[0];
	return MTK_PRO7_STP_HDR_SIZE;
}

static inline mtk_pro7_stp_evt_t
mtk_pro7_stp_rx_feed(mtk_pro7_stp_rx_t *rx, uint8_t b)
{
	if (!rx) {
		return MTK_STP_EVT_NONE;
	}
	if (rx->state == MTK_STP_S_SYNC) {
		if (b == MTK_PRO7_STP_RESYNC_BYTE) {
			rx->resync_run++;
			if (rx->resync_run >= 4u) {
				rx->resync_run = 0u;
				rx->resync_events++;
				return MTK_STP_EVT_RESYNC;
			}
			return MTK_STP_EVT_NONE;
		}
		rx->resync_run = 0u;
		if ((b & 0xC0u) != 0x80u) {
			return MTK_STP_EVT_NONE;
		}
		rx->hdr[0] = b;
		rx->state  = MTK_STP_S_HDR1;
		return MTK_STP_EVT_NONE;
	}

	switch (rx->state) {
	case MTK_STP_S_HDR1:
		rx->hdr[1] = b;
		rx->state  = MTK_STP_S_HDR2;
		return MTK_STP_EVT_NONE;
	case MTK_STP_S_HDR2:
		rx->hdr[2] = b;
		rx->state  = MTK_STP_S_HDR3;
		return MTK_STP_EVT_NONE;
	case MTK_STP_S_HDR3: {
		rx->hdr[3] = b;
		if (rx->full_mode) {
			uint8_t sum = (uint8_t)((rx->hdr[0] + rx->hdr[1] + rx->hdr[2]) & 0xFFu);
			if (sum != rx->hdr[3]) {
				rx->hdr_errors++;
				rx->state = MTK_STP_S_SYNC;
				return MTK_STP_EVT_ERR_HDR;
			}
		}
		rx->last_seq     = (uint8_t)((rx->hdr[0] >> 3) & 7u);
		rx->last_ack     = (uint8_t)(rx->hdr[0] & 7u);
		rx->last_task    = (uint8_t)((rx->hdr[1] >> 4) & 0x0Fu);
		rx->expected_len = (uint16_t)(((uint16_t)(rx->hdr[1] & 0x0Fu) << 8) | rx->hdr[2]);
		if (rx->expected_len == 0u) {
			rx->acks_ok++;
			rx->last_len = 0u;
			rx->state    = MTK_STP_S_SYNC;
			return MTK_STP_EVT_ACK_ONLY;
		}
		if (rx->expected_len > MTK_PRO7_STP_MAX_PAYLOAD) {
			rx->len_errors++;
			rx->state = MTK_STP_S_SYNC;
			return MTK_STP_EVT_ERR_LEN;
		}
		rx->got_len = 0u;
		rx->state   = MTK_STP_S_PAYLOAD;
		return MTK_STP_EVT_NONE;
	}
	case MTK_STP_S_PAYLOAD:
		rx->payload[rx->got_len++] = b;
		if (rx->got_len >= rx->expected_len) {
			rx->state = MTK_STP_S_CRC0;
		}
		return MTK_STP_EVT_NONE;
	case MTK_STP_S_CRC0:
		rx->crc_lo = b;
		rx->state  = MTK_STP_S_CRC1;
		return MTK_STP_EVT_NONE;
	case MTK_STP_S_CRC1: {
		uint16_t rx_crc = (uint16_t)((uint16_t)rx->crc_lo | ((uint16_t)b << 8));
		rx->state = MTK_STP_S_SYNC;
		if (rx->full_mode) {
			uint16_t calc = mtk_pro7_stp_crc16_arc(rx->payload, rx->expected_len);
			if (rx_crc != calc) {
				rx->crc_errors++;
				return MTK_STP_EVT_ERR_CRC;
			}
			if (rx->last_seq != rx->expect_seq) {
				rx->dup_seq_drops++;
				return MTK_STP_EVT_DUP_SEQ;
			}
			rx->last_good_seq = rx->last_seq;
			rx->expect_seq    = (uint8_t)((rx->last_seq + 1u) & 7u);
		}
		rx->last_len = rx->expected_len;
		rx->frames_ok++;
		return MTK_STP_EVT_FRAME;
	}
	default:
		rx->state = MTK_STP_S_SYNC;
		return MTK_STP_EVT_NONE;
	}
}

/* WMT command builders */
static inline size_t
mtk_pro7_wmt_build_hwver(uint8_t *out, size_t cap)
{
	static const uint8_t cmd[20] = {
		0x01u, 0x08u, 0x10u, 0x00u,
		0x02u, 0x01u, 0x00u, 0x01u,
		0x08u, 0x00u, 0x00u, 0x80u,
		0x00u, 0x00u, 0x00u, 0x00u,
		0xFFu, 0xFFu, 0xFFu, 0xFFu,
	};
	if (!out || cap < sizeof(cmd)) {
		return 0u;
	}
	memcpy(out, cmd, sizeof(cmd));
	return sizeof(cmd);
}

static inline size_t
mtk_pro7_wmt_build_func_ctrl(uint8_t *out, size_t cap, uint8_t func, bool enable)
{
	if (!out || cap < 6u) {
		return 0u;
	}
	out[0] = MTK_PRO7_WMT_DIR_CMD;
	out[1] = MTK_PRO7_WMT_OP_FUNC_CTRL;
	out[2] = 0x02u;
	out[3] = 0x00u;
	out[4] = func;
	out[5] = enable ? 0x01u : 0x00u;
	return 6u;
}

/* =========================================================================
 * 4. Byte Ring Buffer (TX/RX Queues for /dev/meizu-bt, kqueue/select/poll)
 * ========================================================================= */

#define MTK_PRO7_BT_RING_CAP         16384u

typedef struct mtk_pro7_bt_ring {
	uint8_t  buf[MTK_PRO7_BT_RING_CAP];
	uint32_t head;
	uint32_t tail;
	uint32_t count;
	uint32_t drops;
} mtk_pro7_bt_ring_t;

static inline void
mtk_pro7_ring_reset(mtk_pro7_bt_ring_t *r)
{
	if (!r) {
		return;
	}
	r->head  = 0u;
	r->tail  = 0u;
	r->count = 0u;
}

static inline uint32_t
mtk_pro7_ring_used(const mtk_pro7_bt_ring_t *r)
{
	return r ? r->count : 0u;
}

static inline uint32_t
mtk_pro7_ring_free(const mtk_pro7_bt_ring_t *r)
{
	return r ? (MTK_PRO7_BT_RING_CAP - r->count) : 0u;
}

/* Atomic whole-chunk write: returns true if all len bytes fit, else false (no partial corruption) */
static inline bool
mtk_pro7_ring_push_all(mtk_pro7_bt_ring_t *r, const uint8_t *src, size_t len)
{
	if (!r || (!src && len > 0u)) {
		return false;
	}
	if (len == 0u) {
		return true;
	}
	if (len > (size_t)(MTK_PRO7_BT_RING_CAP - r->count)) {
		r->drops += (uint32_t)len;
		return false;
	}
	uint32_t first = MTK_PRO7_BT_RING_CAP - r->tail;
	if ((size_t)first >= len) {
		memcpy(r->buf + r->tail, src, len);
		r->tail = (r->tail + (uint32_t)len) % MTK_PRO7_BT_RING_CAP;
	} else {
		memcpy(r->buf + r->tail, src, first);
		memcpy(r->buf, src + first, len - (size_t)first);
		r->tail = (uint32_t)(len - (size_t)first);
	}
	r->count += (uint32_t)len;
	return true;
}

static inline size_t
mtk_pro7_ring_pop(mtk_pro7_bt_ring_t *r, uint8_t *dst, size_t max_len)
{
	if (!r || !dst || max_len == 0u || r->count == 0u) {
		return 0u;
	}
	size_t n = (max_len < (size_t)r->count) ? max_len : (size_t)r->count;
	uint32_t first = MTK_PRO7_BT_RING_CAP - r->head;
	if ((size_t)first >= n) {
		memcpy(dst, r->buf + r->head, n);
		r->head = (r->head + (uint32_t)n) % MTK_PRO7_BT_RING_CAP;
	} else {
		memcpy(dst, r->buf + r->head, first);
		memcpy(dst + first, r->buf, n - (size_t)first);
		r->head = (uint32_t)(n - (size_t)first);
	}
	r->count -= (uint32_t)n;
	return n;
}

/* =========================================================================
 * 5. HCI-H4 Framing, Opcodes & Strict Packet Bounds
 * ========================================================================= */

#define MTK_PRO7_HCI_H4_CMD          0x01u
#define MTK_PRO7_HCI_H4_ACL          0x02u
#define MTK_PRO7_HCI_H4_SCO          0x03u
#define MTK_PRO7_HCI_H4_EVT          0x04u

#define MTK_PRO7_HCI_MAX_PKT         1032u /* 5B ACL header + 1027B payload */
#define MTK_PRO7_HCI_EVT_CC          0x0Eu /* Command Complete */
#define MTK_PRO7_HCI_EVT_CS          0x0Fu /* Command Status */
#define MTK_PRO7_HCI_EVT_LE_META     0x3Eu /* LE Meta Event */

#define MTK_PRO7_HCI_ST_OK           0x00u
#define MTK_PRO7_HCI_ST_UNKNOWN_CMD  0x01u
#define MTK_PRO7_HCI_OGF_VENDOR      0x3Fu

/* Standard HCI Opcodes required by iOS 16.5 bluetoothd */
#define MTK_HCI_OP_RESET                        0x0C03u
#define MTK_HCI_OP_WRITE_DEF_ERR_DATA_RPT       0x0C5Bu
#define MTK_HCI_OP_READ_LOCAL_VERSION           0x1001u
#define MTK_HCI_OP_READ_LOCAL_COMMANDS          0x1002u
#define MTK_HCI_OP_READ_LOCAL_FEATURES          0x1003u
#define MTK_HCI_OP_READ_BUFFER_SIZE             0x1005u
#define MTK_HCI_OP_READ_BD_ADDR                 0x1009u
#define MTK_HCI_OP_LE_READ_BUFFER_SIZE          0x2002u
#define MTK_HCI_OP_LE_READ_LOCAL_FEATURES       0x2003u
#define MTK_HCI_OP_LE_SET_RANDOM_ADDR           0x2005u
#define MTK_HCI_OP_LE_SET_ADV_PARAMS            0x2006u
#define MTK_HCI_OP_LE_SET_ADV_DATA              0x2008u
#define MTK_HCI_OP_LE_SET_SCAN_RSP_DATA         0x2009u
#define MTK_HCI_OP_LE_SET_ADV_ENABLE            0x200Au
#define MTK_HCI_OP_LE_SET_SCAN_PARAMS           0x200Bu
#define MTK_HCI_OP_LE_SET_SCAN_ENABLE           0x200Cu

/* Apple HCI Vendor-Specific Opcodes (OGF 0x3F) issued by iOS 16.5 bluetoothd */
#define MTK_APPLE_VSC_OLYMPIC                   0xFCE2u
#define MTK_APPLE_VSC_LE_META                   0xFCE9u
#define MTK_APPLE_VSC_FACTORY_CAL_READ          0xFD1Bu
#define MTK_APPLE_VSC_CREATE_MADV_INST          0xFD48u
#define MTK_APPLE_VSC_MULTI_ADV                 0xFD54u

/* 0xFCE2 sub-opcodes */
#define MTK_APPLE_FCE2_SUB_PROF_STATS           0x0Du /* Periodic heartbeat stats: 8 zero bytes */
#define MTK_APPLE_FCE2_SUB_ANTENNA_PREF         0x15u /* Antenna pref: 16 zero bytes */
#define MTK_APPLE_FCE2_SUB_RETAIN_SCAN_DUP      0x36u /* Retain LE scan dup: 16 zero bytes */

/* 0xFCE9 (LE_META) sub-opcodes */
#define MTK_APPLE_FCE9_SUB_ENA_FEATURES         0x01u
#define MTK_APPLE_FCE9_SUB_SET_ADV_DATA         0x02u
#define MTK_APPLE_FCE9_SUB_SET_SCAN_RSP         0x03u
#define MTK_APPLE_FCE9_SUB_SET_RAND_ADDR        0x04u
#define MTK_APPLE_FCE9_SUB_PCF_OR_ENABLE        0x05u
#define MTK_APPLE_FCE9_SUB_PCF_CLEAR            0x1Eu
#define MTK_APPLE_FCE9_SUB_SET_ADV_EX           0x32u /* AirDrop Continuity slot payload */
#define MTK_APPLE_FCE9_SUB_DISABLE_SLOT         0x35u /* Disable slot */

/* Apple Manufacturer ID & Continuity Types */
#define MTK_APPLE_COMPANY_ID                    0x004Cu
#define MTK_CONTINUITY_AIRDROP                  0x05u
#define MTK_CONTINUITY_AIRPODS                  0x07u
#define MTK_CONTINUITY_AIRPLAY_TARGET           0x09u
#define MTK_CONTINUITY_AIRPLAY_SOURCE           0x0Au
#define MTK_CONTINUITY_HANDOFF                  0x0Cu
#define MTK_CONTINUITY_NEARBY                   0x0Fu
#define MTK_CONTINUITY_NEARBY_INFO              0x10u
#define MTK_CONTINUITY_FIND_MY                  0x12u

/* BLE Legacy Advertising Constants (Core 5.x Vol 4 Part E 7.8.5-7.8.9) */
#define MTK_BLE_ADV_DATA_MAX                    31u
#define MTK_BLE_ADV_INT_MIN_BOUND               0x0020u /* 20 ms */
#define MTK_BLE_ADV_INT_MAX_BOUND               0x4000u /* 10.24 s */
#define MTK_BLE_ADV_INT_MIN_DEFAULT             0x00A0u /* 100 ms */
#define MTK_BLE_ADV_INT_MAX_DEFAULT             0x00F0u /* 150 ms */
#define MTK_BLE_ADV_TYPE_IND                    0x00u
#define MTK_BLE_ADV_TYPE_NONCONN_IND            0x03u
#define MTK_BLE_ADV_CHMAP_ALL                   0x07u
#define MTK_BLE_ADV_OUT_MAX                     256u
#define MTK_BLE_ADV_RX_TIMEOUT_CALLS            256u

static inline const char *
mtk_pro7_continuity_name(int ctype)
{
	switch (ctype) {
	case MTK_CONTINUITY_AIRDROP:        return "AirDrop";
	case MTK_CONTINUITY_AIRPODS:        return "AirPods";
	case MTK_CONTINUITY_AIRPLAY_TARGET: return "AirPlay-Target";
	case MTK_CONTINUITY_AIRPLAY_SOURCE: return "AirPlay-Source";
	case MTK_CONTINUITY_HANDOFF:        return "Handoff";
	case MTK_CONTINUITY_NEARBY:         return "Nearby";
	case MTK_CONTINUITY_NEARBY_INFO:    return "Nearby-Info";
	case MTK_CONTINUITY_FIND_MY:        return "Find-My";
	default:                            return "none";
	}
}

/*
 * Return exact expected H4 packet length once header bytes are available:
 *   >0 = complete length (strictly <= MTK_PRO7_HCI_MAX_PKT),
 *    0 = need more header bytes,
 *   -1 = invalid H4 indicator or length out of bounds.
 */
static inline int
mtk_pro7_hci_h4_expected_len(const uint8_t *buf, size_t avail)
{
	if (!buf || avail == 0u) {
		return 0;
	}
	switch (buf[0]) {
	case MTK_PRO7_HCI_H4_CMD:
		if (avail < 4u) return 0;
		return 4 + (int)buf[3];
	case MTK_PRO7_HCI_H4_ACL:
		if (avail < 5u) return 0;
		{
			uint16_t dlen = mtk_pro7_le16(buf + 3);
			if (5u + (size_t)dlen > MTK_PRO7_HCI_MAX_PKT) {
				return -1;
			}
			return 5 + (int)dlen;
		}
	case MTK_PRO7_HCI_H4_SCO:
		if (avail < 4u) return 0;
		return 4 + (int)buf[3];
	case MTK_PRO7_HCI_H4_EVT:
		if (avail < 3u) return 0;
		return 3 + (int)buf[2];
	default:
		return -1;
	}
}

static inline bool
mtk_pro7_hci_h4_validate_pkt(const uint8_t *pkt, size_t len)
{
	if (!pkt || len == 0u || len > MTK_PRO7_HCI_MAX_PKT) {
		return false;
	}
	int need = mtk_pro7_hci_h4_expected_len(pkt, len);
	return (need > 0 && (size_t)need == len);
}

typedef struct mtk_pro7_hci_reasm {
	uint8_t  buf[MTK_PRO7_HCI_MAX_PKT];
	size_t   len;
	uint32_t pkts_ok;
	uint32_t errors;
} mtk_pro7_hci_reasm_t;

static inline void
mtk_pro7_hci_reasm_init(mtk_pro7_hci_reasm_t *r)
{
	if (r) {
		memset(r, 0, sizeof(*r));
	}
}

/*
 * Feed one byte into the H4 reassembler.
 * Returns >0 (full packet length copied to out_pkt if provided), 0 (incomplete), -1 (malformed).
 */
static inline int
mtk_pro7_hci_reasm_feed(mtk_pro7_hci_reasm_t *r, uint8_t b, uint8_t *out_pkt, size_t out_cap)
{
	if (!r) {
		return -1;
	}
	if (r->len >= MTK_PRO7_HCI_MAX_PKT) {
		r->len = 0u;
		r->errors++;
		return -1;
	}
	r->buf[r->len++] = b;
	int need = mtk_pro7_hci_h4_expected_len(r->buf, r->len);
	if (need < 0) {
		r->len = 0u;
		r->errors++;
		return -1;
	}
	if (need == 0 || (int)r->len < need) {
		return 0;
	}
	if (out_pkt) {
		if ((size_t)need > out_cap) {
			r->len = 0u;
			r->errors++;
			return -1;
		}
		memcpy(out_pkt, r->buf, (size_t)need);
	}
	r->len = 0u;
	r->pkts_ok++;
	return need;
}

/* Build a standard HCI Command Complete event: [04 0E (4+nparams) 01 op_lo op_hi status params...] */
static inline size_t
mtk_pro7_hci_build_cc(uint8_t *out, size_t cap, uint16_t opcode, uint8_t status,
                      const uint8_t *params, size_t nparams)
{
	if (!out || nparams > 250u || (nparams > 0u && !params)) {
		return 0u;
	}
	size_t total = 7u + nparams;
	if (total > cap) {
		return 0u;
	}
	out[0] = MTK_PRO7_HCI_H4_EVT;
	out[1] = MTK_PRO7_HCI_EVT_CC;
	out[2] = (uint8_t)(4u + nparams);
	out[3] = 0x01u; /* Num_HCI_Command_Packets */
	mtk_pro7_put_le16(out + 4, opcode);
	out[6] = status;
	if (nparams > 0u) {
		memcpy(out + 7, params, nparams);
	}
	return total;
}

/* =========================================================================
 * 6. AirDrop BLE Continuity Validator & 0xFCE9/0xFD54 Advertising Bridge
 * ========================================================================= */

/* Return flags from mtk_pro7_adv_bridge_handle_cmd() */
#define MTK_PRO7_ADV_RES_PASS        0x00u
#define MTK_PRO7_ADV_RES_ACK_OK      0x01u /* Send empty CC status 0x00 */
#define MTK_PRO7_ADV_RES_EMITTED     0x02u /* Standard LE HCI commands emitted */
#define MTK_PRO7_ADV_RES_CONTINUITY  0x04u /* Valid 0x004C Continuity AD found */

typedef struct mtk_pro7_adv_bridge {
	bool     enabled;
	bool     hw_adv_on;
	bool     hw_scan_on;
	bool     rand_addr_set;
	bool     resume_adv_after_rand;
	uint8_t  rand_addr[6];

	bool     params_programmed;
	bool     params_dirty;
	uint16_t interval_min;
	uint16_t interval_max;
	uint8_t  adv_type;
	uint8_t  own_addr_type;
	uint8_t  ch_map;
	uint8_t  filter_policy;

	uint8_t  adv_data[MTK_BLE_ADV_DATA_MAX];
	uint8_t  adv_data_len;
	bool     adv_data_dirty;

	uint8_t  scan_rsp[MTK_BLE_ADV_DATA_MAX];
	uint8_t  scan_rsp_len;
	bool     scan_rsp_dirty;

	uint16_t ena_mask;
	int      last_continuity_type;

	/* Pending bridge-originated CCs to hide from bluetoothd */
	uint8_t  pending_2006;
	uint8_t  pending_2008;
	uint8_t  pending_2009;
	uint8_t  pending_200a;
	uint8_t  pending_200a_val[8];
	uint8_t  pending_200a_head;
	uint8_t  pending_200a_tail;
	uint16_t rx_calls_left;

	/* True H4 packet-boundary RX framer for CC suppression */
	uint8_t  rx_pkt_type;
	uint8_t  rx_hdr_need;
	uint8_t  rx_hdr_got;
	uint8_t  rx_hdr_buf[4];
	uint16_t rx_pay_rem;
	uint8_t  rx_hold[8];
	uint8_t  rx_held;

	/* Counters */
	uint32_t fce9_handled;
	uint32_t fd54_handled;
	uint32_t tx_2006;
	uint32_t tx_2008;
	uint32_t tx_2009;
	uint32_t tx_200a;
	uint32_t rx_cc_hidden;
	uint32_t airdrop_pkts;
	uint32_t continuity_pkts;
	uint32_t invalid_ad_rejected;
} mtk_pro7_adv_bridge_t;

static inline void
mtk_pro7_adv_bridge_reset(mtk_pro7_adv_bridge_t *b, bool enabled)
{
	if (!b) {
		return;
	}
	memset(b, 0, sizeof(*b));
	b->enabled              = enabled;
	b->interval_min         = MTK_BLE_ADV_INT_MIN_DEFAULT;
	b->interval_max         = MTK_BLE_ADV_INT_MAX_DEFAULT;
	b->adv_type             = MTK_BLE_ADV_TYPE_NONCONN_IND;
	b->own_addr_type        = 0x00u; /* Switches to 0x01 after 0x2005 */
	b->ch_map               = MTK_BLE_ADV_CHMAP_ALL;
	b->filter_policy        = 0x00u;
	b->params_dirty         = true;
	b->last_continuity_type = -1;
}

/*
 * Validate BLE AD TLV chain (<= 31B) and inspect Apple Manufacturer Specific
 * AD (0xFF, Company ID 0x004C) including compound Continuity sub-TLVs
 * (e.g. 0x10 Nearby Info + 0x05 AirDrop). Never logs raw payload bytes.
 */
static inline bool
mtk_pro7_adv_validate_ad(const uint8_t *ad, size_t len,
                         int *continuity_type_out, bool *connectable_out)
{
	size_t off = 0u;
	int ctype = -1;
	bool conn = false;
	bool any = false;

	if (!ad || len == 0u || len > MTK_BLE_ADV_DATA_MAX) {
		return false;
	}
	while (off < len) {
		uint8_t flen = ad[off];
		if (flen == 0u) {
			if (!any) {
				return false;
			}
			for (size_t k = off; k < len; k++) {
				if (ad[k] != 0u) {
					return false;
				}
			}
			break;
		}
		if (off + 1u + (size_t)flen > len) {
			return false;
		}
		uint8_t ad_type = ad[off + 1u];
		if (ad_type == 0x00u) {
			return false;
		}
		if (ad_type == 0x01u && flen == 2u) {
			uint8_t flags = ad[off + 2u];
			if ((flags & 0x03u) != 0u) {
				conn = true;
			}
		} else if (ad_type == 0xFFu && flen >= 4u &&
		           ad[off + 2u] == 0x4Cu && ad[off + 3u] == 0x00u) {
			/* Apple 0x004C Manufacturer Specific payload */
			size_t mpos = off + 4u;
			size_t mend = off + 1u + (size_t)flen;
			uint8_t first_sub = ad[mpos];
			bool saw_airdrop = false;

			if (flen >= 5u && mpos + 2u <= mend) {
				size_t walk = mpos;
				bool clean_chain = true;
				while (walk < mend) {
					if (walk + 2u > mend) {
						clean_chain = false;
						break;
					}
					uint8_t st = ad[walk];
					uint8_t sl = ad[walk + 1u];
					if (st == 0x00u || walk + 2u + (size_t)sl > mend) {
						clean_chain = false;
						break;
					}
					if (st == MTK_CONTINUITY_AIRDROP) {
						if (sl < 1u) {
							return false;
						}
						saw_airdrop = true;
					}
					walk += 2u + (size_t)sl;
				}
				if (!clean_chain && first_sub == MTK_CONTINUITY_AIRDROP) {
					return false;
				}
			} else if (first_sub == MTK_CONTINUITY_AIRDROP) {
				return false;
			}
			ctype = saw_airdrop ? (int)MTK_CONTINUITY_AIRDROP : (int)first_sub;
		}
		any = true;
		off += 1u + (size_t)flen;
	}
	if (!any) {
		return false;
	}
	if (continuity_type_out) {
		*continuity_type_out = ctype;
	}
	if (connectable_out) {
		*connectable_out = conn;
	}
	return true;
}

static inline uint8_t
mtk_pro7_adv_trimmed_len(const uint8_t *ad, size_t len)
{
	size_t off = 0u;
	while (off < len && ad[off] != 0u) {
		size_t step = 1u + (size_t)ad[off];
		if (off + step > len) {
			break;
		}
		off += step;
	}
	return (uint8_t)(off <= MTK_BLE_ADV_DATA_MAX ? off : MTK_BLE_ADV_DATA_MAX);
}

/* Extract a valid BLE AD block (1..31B) from an Apple 0xFCE9 sub-op 0x32 body */
static inline uint8_t
mtk_pro7_adv_extract_sub32(const uint8_t *body, size_t body_len,
                           uint8_t out_ad[MTK_BLE_ADV_DATA_MAX],
                           int *continuity_type_out, bool *connectable_out)
{
	static const size_t len_offsets[] = { 0u, 2u, 10u, 16u, 20u };
	bool all_zero = true;

	if (continuity_type_out) *continuity_type_out = -1;
	if (connectable_out) *connectable_out = false;
	if (!body || body_len < 4u) {
		return 0u;
	}
	for (size_t i = 0u; i < body_len; i++) {
		if (body[i] != 0u) {
			all_zero = false;
			break;
		}
	}
	if (all_zero) {
		return 0u;
	}

	/* 1. Try structured length-prefixed AD blocks at known header offsets (prefer 0x004C) */
	for (size_t k = 0u; k < sizeof(len_offsets) / sizeof(len_offsets[0]); k++) {
		size_t o = len_offsets[k];
		if (o + 1u >= body_len) {
			continue;
		}
		uint8_t clen = body[o];
		if (clen < 4u || clen > MTK_BLE_ADV_DATA_MAX || o + 1u + (size_t)clen > body_len) {
			continue;
		}
		int ctype = -1;
		bool conn = false;
		if (mtk_pro7_adv_validate_ad(body + o + 1u, clen, &ctype, &conn) && ctype >= 0) {
			uint8_t trimmed = mtk_pro7_adv_trimmed_len(body + o + 1u, clen);
			memcpy(out_ad, body + o + 1u, trimmed);
			if (continuity_type_out) *continuity_type_out = ctype;
			if (connectable_out) *connectable_out = conn;
			return trimmed;
		}
	}

	/* 2. Scan for embedded Apple Manufacturer AD (<len> FF 4C 00 <type>), optional preceding Flags */
	for (size_t i = 0u; i + 5u <= body_len; i++) {
		uint8_t ad_len = body[i];
		if (ad_len >= 4u && ad_len <= MTK_BLE_ADV_DATA_MAX - 1u &&
		    i + 1u + (size_t)ad_len <= body_len &&
		    body[i + 1u] == 0xFFu && body[i + 2u] == 0x4Cu && body[i + 3u] == 0x00u) {
			size_t start = i;
			if (i >= 3u && body[i - 3u] == 0x02u && body[i - 2u] == 0x01u &&
			    (size_t)ad_len + 4u <= MTK_BLE_ADV_DATA_MAX) {
				start = i - 3u;
			}
			size_t total = (i + 1u + (size_t)ad_len) - start;
			int ctype = -1;
			bool conn = false;
			if (total <= MTK_BLE_ADV_DATA_MAX &&
			    mtk_pro7_adv_validate_ad(body + start, total, &ctype, &conn)) {
				memcpy(out_ad, body + start, total);
				if (continuity_type_out) *continuity_type_out = ctype;
				if (connectable_out) *connectable_out = conn;
				return (uint8_t)total;
			}
		}
	}

	/* 3. Fallback: valid non-Apple AD chain at offset 0 */
	if (body[0] >= 2u && body[0] <= MTK_BLE_ADV_DATA_MAX && 1u + (size_t)body[0] <= body_len) {
		int ctype = -1;
		bool conn = false;
		if (mtk_pro7_adv_validate_ad(body + 1u, body[0], &ctype, &conn)) {
			uint8_t trimmed = mtk_pro7_adv_trimmed_len(body + 1u, body[0]);
			memcpy(out_ad, body + 1u, trimmed);
			if (continuity_type_out) *continuity_type_out = ctype;
			if (connectable_out) *connectable_out = conn;
			return trimmed;
		}
	}
	return 0u;
}

static inline bool
mtk_pro7_adv_append(uint8_t *out, uint32_t *out_len, uint32_t cap, const uint8_t *src, uint32_t n)
{
	if (!out || !out_len || *out_len + n > cap) {
		return false;
	}
	memcpy(out + *out_len, src, n);
	*out_len += n;
	return true;
}

static inline bool
mtk_pro7_adv_emit_200a(mtk_pro7_adv_bridge_t *b, uint8_t enable,
                       uint8_t *out, uint32_t *out_len, uint32_t cap)
{
	uint8_t cmd[5] = {
		MTK_PRO7_HCI_H4_CMD, 0x0Au, 0x20u, 0x01u, enable ? 0x01u : 0x00u
	};
	if (!mtk_pro7_adv_append(out, out_len, cap, cmd, (uint32_t)sizeof(cmd))) {
		return false;
	}
	if (b->pending_200a < 8u) {
		b->pending_200a_val[b->pending_200a_tail & 7u] = enable ? 1u : 0u;
		b->pending_200a_tail = (uint8_t)((b->pending_200a_tail + 1u) & 7u);
		b->pending_200a++;
	}
	b->rx_calls_left = MTK_BLE_ADV_RX_TIMEOUT_CALLS;
	b->hw_adv_on = (enable != 0u);
	b->tx_200a++;
	return true;
}

static inline bool
mtk_pro7_adv_emit_2006(mtk_pro7_adv_bridge_t *b,
                       uint8_t *out, uint32_t *out_len, uint32_t cap)
{
	uint8_t cmd[19];
	uint16_t imin = b->interval_min;
	uint16_t imax = b->interval_max;

	if (imin < MTK_BLE_ADV_INT_MIN_BOUND) imin = MTK_BLE_ADV_INT_MIN_BOUND;
	if (imin > MTK_BLE_ADV_INT_MAX_BOUND) imin = MTK_BLE_ADV_INT_MAX_BOUND;
	if (imax < imin) imax = imin;
	if (imax > MTK_BLE_ADV_INT_MAX_BOUND) imax = MTK_BLE_ADV_INT_MAX_BOUND;

	memset(cmd, 0, sizeof(cmd));
	cmd[0]  = MTK_PRO7_HCI_H4_CMD;
	cmd[1]  = 0x06u;
	cmd[2]  = 0x20u;
	cmd[3]  = 0x0Fu; /* 15 params */
	mtk_pro7_put_le16(cmd + 4, imin);
	mtk_pro7_put_le16(cmd + 6, imax);
	cmd[8]  = b->adv_type;
	cmd[9]  = b->rand_addr_set ? 0x01u : b->own_addr_type;
	cmd[10] = 0x00u; /* Peer_Address_Type */
	cmd[17] = (b->ch_map != 0u) ? b->ch_map : MTK_BLE_ADV_CHMAP_ALL;
	cmd[18] = b->filter_policy;

	if (!mtk_pro7_adv_append(out, out_len, cap, cmd, (uint32_t)sizeof(cmd))) {
		return false;
	}
	b->pending_2006++;
	b->rx_calls_left = MTK_BLE_ADV_RX_TIMEOUT_CALLS;
	b->params_programmed = true;
	b->params_dirty = false;
	b->tx_2006++;
	return true;
}

static inline bool
mtk_pro7_adv_emit_data(mtk_pro7_adv_bridge_t *b, uint16_t opcode,
                       const uint8_t *data, uint8_t data_len,
                       uint8_t *out, uint32_t *out_len, uint32_t cap)
{
	uint8_t cmd[36];
	if (data_len > MTK_BLE_ADV_DATA_MAX) {
		data_len = MTK_BLE_ADV_DATA_MAX;
	}
	memset(cmd, 0, sizeof(cmd));
	cmd[0] = MTK_PRO7_HCI_H4_CMD;
	mtk_pro7_put_le16(cmd + 1, opcode);
	cmd[3] = 0x20u; /* Core 5.x: always 32 parameter bytes (1B len + 31B padded) */
	cmd[4] = data_len;
	if (data_len > 0u && data) {
		memcpy(cmd + 5, data, data_len);
	}
	if (!mtk_pro7_adv_append(out, out_len, cap, cmd, (uint32_t)sizeof(cmd))) {
		return false;
	}
	if (opcode == MTK_HCI_OP_LE_SET_ADV_DATA) {
		b->pending_2008++;
		b->adv_data_dirty = false;
		b->tx_2008++;
	} else {
		b->pending_2009++;
		b->scan_rsp_dirty = false;
		b->tx_2009++;
	}
	b->rx_calls_left = MTK_BLE_ADV_RX_TIMEOUT_CALLS;
	return true;
}

static inline bool
mtk_pro7_adv_commit_enable(mtk_pro7_adv_bridge_t *b,
                           uint8_t *out, uint32_t *out_len, uint32_t cap)
{
	bool emitted = false;
	if (b->adv_data_len == 0u) {
		return false;
	}
	if (b->hw_adv_on && (!b->params_programmed || b->params_dirty)) {
		emitted |= mtk_pro7_adv_emit_200a(b, 0u, out, out_len, cap);
	}
	if (!b->params_programmed || b->params_dirty) {
		emitted |= mtk_pro7_adv_emit_2006(b, out, out_len, cap);
	}
	if (b->adv_data_dirty) {
		emitted |= mtk_pro7_adv_emit_data(b, MTK_HCI_OP_LE_SET_ADV_DATA,
		                                  b->adv_data, b->adv_data_len, out, out_len, cap);
	}
	if (b->scan_rsp_dirty && b->scan_rsp_len > 0u) {
		emitted |= mtk_pro7_adv_emit_data(b, MTK_HCI_OP_LE_SET_SCAN_RSP_DATA,
		                                  b->scan_rsp, b->scan_rsp_len, out, out_len, cap);
	}
	if (!b->hw_adv_on) {
		emitted |= mtk_pro7_adv_emit_200a(b, 1u, out, out_len, cap);
	}
	return emitted;
}

static inline bool
mtk_pro7_adv_before_randaddr(mtk_pro7_adv_bridge_t *b, const uint8_t addr[6],
                             uint8_t *out, uint32_t *out_len, uint32_t cap)
{
	if (!b || !b->enabled) {
		return false;
	}
	if (addr) {
		memcpy(b->rand_addr, addr, 6);
		b->rand_addr_set = true;
		if (b->own_addr_type != 0x01u) {
			b->own_addr_type = 0x01u;
			b->params_dirty  = true;
		}
	}
	if (b->hw_adv_on) {
		b->resume_adv_after_rand = true;
		return mtk_pro7_adv_emit_200a(b, 0u, out, out_len, cap);
	}
	return false;
}

static inline bool
mtk_pro7_adv_after_randaddr(mtk_pro7_adv_bridge_t *b, uint8_t status_2005,
                            uint8_t *out, uint32_t *out_len, uint32_t cap)
{
	bool emitted = false;
	if (!b || !b->enabled || !b->resume_adv_after_rand) {
		return false;
	}
	b->resume_adv_after_rand = false;
	if (status_2005 != 0u || b->adv_data_len == 0u || b->hw_adv_on || !out || !out_len) {
		return false;
	}
	if ((!b->params_programmed || b->params_dirty) && (*out_len + 24u <= cap)) {
		emitted |= mtk_pro7_adv_emit_2006(b, out, out_len, cap);
	}
	emitted |= mtk_pro7_adv_emit_200a(b, 1u, out, out_len, cap);
	return emitted;
}

static inline void
mtk_pro7_adv_record_continuity(mtk_pro7_adv_bridge_t *b, int ctype)
{
	b->last_continuity_type = ctype;
	if (ctype >= 0) {
		b->continuity_pkts++;
		if (ctype == (int)MTK_CONTINUITY_AIRDROP) {
			b->airdrop_pkts++;
		}
	}
}

static inline uint8_t
mtk_pro7_adv_bridge_handle_cmd(mtk_pro7_adv_bridge_t *b, const uint8_t *pkt, size_t len,
                               uint8_t *out_cmds, uint32_t *out_len, uint32_t cap)
{
	if (out_len) {
		*out_len = 0u;
	}
	if (!b || !b->enabled || !pkt || len < 4u || pkt[0] != MTK_PRO7_HCI_H4_CMD) {
		return MTK_PRO7_ADV_RES_PASS;
	}
	uint16_t opcode = mtk_pro7_le16(pkt + 1);
	if (opcode != MTK_APPLE_VSC_LE_META && opcode != MTK_APPLE_VSC_MULTI_ADV) {
		return MTK_PRO7_ADV_RES_PASS;
	}
	uint32_t plen = pkt[3];
	if (4u + (size_t)plen > len) {
		plen = (uint32_t)(len - 4u);
	}
	const uint8_t *pl = pkt + 4;
	if (opcode == MTK_APPLE_VSC_LE_META) {
		b->fce9_handled++;
	} else {
		b->fd54_handled++;
	}

	uint8_t res = MTK_PRO7_ADV_RES_ACK_OK;
	if (plen < 1u) {
		return res;
	}
	uint8_t subop = pl[0];

	switch (subop) {
	case MTK_APPLE_FCE9_SUB_ENA_FEATURES:
		if (plen >= 24u) {
			uint16_t imin = mtk_pro7_le16(pl + 1);
			uint16_t imax = mtk_pro7_le16(pl + 3);
			uint8_t atype = (pl[5] <= 3u) ? pl[5] : MTK_BLE_ADV_TYPE_NONCONN_IND;
			uint8_t chmap = (uint8_t)(pl[20] & 0x07u);
			uint8_t fpol  = (pl[21] <= 3u) ? pl[21] : 0u;
			if (imin != b->interval_min || imax != b->interval_max ||
			    atype != b->adv_type || chmap != b->ch_map || fpol != b->filter_policy) {
				b->interval_min  = imin;
				b->interval_max  = imax;
				b->adv_type      = atype;
				b->ch_map        = (chmap != 0u) ? chmap : MTK_BLE_ADV_CHMAP_ALL;
				b->filter_policy = fpol;
				b->params_dirty  = true;
			}
			if (b->adv_data_len > 0u && b->hw_adv_on) {
				if (mtk_pro7_adv_commit_enable(b, out_cmds, out_len, cap)) {
					res |= MTK_PRO7_ADV_RES_EMITTED;
				}
			}
		} else if (plen == 5u) {
			uint16_t mask = mtk_pro7_le16(pl + 3);
			b->ena_mask = mask;
			if (mask == 0u && b->hw_adv_on) {
				if (mtk_pro7_adv_emit_200a(b, 0u, out_cmds, out_len, cap)) {
					res |= MTK_PRO7_ADV_RES_EMITTED;
				}
			} else if ((mask & 0x05u) != 0u && b->adv_data_len > 0u) {
				if (mtk_pro7_adv_commit_enable(b, out_cmds, out_len, cap)) {
					res |= MTK_PRO7_ADV_RES_EMITTED;
				}
			}
		}
		break;

	case MTK_APPLE_FCE9_SUB_SET_ADV_DATA:
		if (plen >= 2u) {
			uint8_t dlen = pl[1];
			if (dlen == 0u) {
				b->adv_data_len = 0u;
				b->adv_data_dirty = false;
				b->last_continuity_type = -1;
				if (b->hw_adv_on && mtk_pro7_adv_emit_200a(b, 0u, out_cmds, out_len, cap)) {
					res |= MTK_PRO7_ADV_RES_EMITTED;
				}
			} else if (dlen <= MTK_BLE_ADV_DATA_MAX && 2u + (uint32_t)dlen <= plen) {
				int ctype = -1;
				bool conn = false;
				if (mtk_pro7_adv_validate_ad(pl + 2, dlen, &ctype, &conn)) {
					uint8_t trimmed = mtk_pro7_adv_trimmed_len(pl + 2, dlen);
					memcpy(b->adv_data, pl + 2, trimmed);
					b->adv_data_len   = trimmed;
					b->adv_data_dirty = true;
					mtk_pro7_adv_record_continuity(b, ctype);
					if (ctype >= 0) {
						res |= MTK_PRO7_ADV_RES_CONTINUITY;
					}
					uint8_t want_type = conn ? MTK_BLE_ADV_TYPE_IND : MTK_BLE_ADV_TYPE_NONCONN_IND;
					if (b->adv_type != want_type) {
						b->adv_type = want_type;
						b->params_dirty = true;
					}
					if (mtk_pro7_adv_commit_enable(b, out_cmds, out_len, cap)) {
						res |= MTK_PRO7_ADV_RES_EMITTED;
					}
				} else {
					b->invalid_ad_rejected++;
				}
			} else {
				b->invalid_ad_rejected++;
			}
		}
		break;

	case MTK_APPLE_FCE9_SUB_SET_SCAN_RSP:
		if (plen >= 2u) {
			uint8_t dlen = pl[1];
			if (dlen == 0u) {
				b->scan_rsp_len = 0u;
				b->scan_rsp_dirty = false;
			} else if (dlen <= MTK_BLE_ADV_DATA_MAX && 2u + (uint32_t)dlen <= plen) {
				int ctype = -1;
				bool conn = false;
				if (mtk_pro7_adv_validate_ad(pl + 2, dlen, &ctype, &conn)) {
					uint8_t trimmed = mtk_pro7_adv_trimmed_len(pl + 2, dlen);
					memcpy(b->scan_rsp, pl + 2, trimmed);
					b->scan_rsp_len   = trimmed;
					b->scan_rsp_dirty = true;
					if (b->hw_adv_on &&
					    mtk_pro7_adv_emit_data(b, MTK_HCI_OP_LE_SET_SCAN_RSP_DATA,
					                           b->scan_rsp, b->scan_rsp_len,
					                           out_cmds, out_len, cap)) {
						res |= MTK_PRO7_ADV_RES_EMITTED;
					}
				} else {
					b->invalid_ad_rejected++;
				}
			}
		}
		break;

	case MTK_APPLE_FCE9_SUB_SET_RAND_ADDR:
		if (plen >= 7u) {
			uint8_t cmd_2005[10];
			if (mtk_pro7_adv_before_randaddr(b, pl + 1, out_cmds, out_len, cap)) {
				res |= MTK_PRO7_ADV_RES_EMITTED;
			}
			cmd_2005[0] = MTK_PRO7_HCI_H4_CMD;
			mtk_pro7_put_le16(cmd_2005 + 1, MTK_HCI_OP_LE_SET_RANDOM_ADDR);
			cmd_2005[3] = 0x06u;
			memcpy(cmd_2005 + 4, pl + 1, 6u);
			if (mtk_pro7_adv_append(out_cmds, out_len, cap, cmd_2005, (uint32_t)sizeof(cmd_2005))) {
				res |= MTK_PRO7_ADV_RES_EMITTED;
			}
		}
		break;

	case MTK_APPLE_FCE9_SUB_PCF_OR_ENABLE:
		if (plen >= 2u && plen <= 3u) {
			uint8_t en = pl[1];
			if (en == 0u) {
				if (b->hw_adv_on && mtk_pro7_adv_emit_200a(b, 0u, out_cmds, out_len, cap)) {
					res |= MTK_PRO7_ADV_RES_EMITTED;
				}
			} else if (b->adv_data_len > 0u) {
				if (mtk_pro7_adv_commit_enable(b, out_cmds, out_len, cap)) {
					res |= MTK_PRO7_ADV_RES_EMITTED;
				}
			}
		}
		break;

	case MTK_APPLE_FCE9_SUB_SET_ADV_EX:
		/* Apple LE_META slot payload: pl[0]=0x32, pl[1]=slot, pl[2..]=body */
		if (plen >= 6u) {
			uint8_t ad[MTK_BLE_ADV_DATA_MAX];
			int ctype = -1;
			bool conn = false;
			uint8_t ad_len = mtk_pro7_adv_extract_sub32(pl + 2, (size_t)(plen - 2u),
			                                            ad, &ctype, &conn);
			if (ad_len > 0u) {
				memcpy(b->adv_data, ad, ad_len);
				b->adv_data_len   = ad_len;
				b->adv_data_dirty = true;
				mtk_pro7_adv_record_continuity(b, ctype);
				if (ctype >= 0) {
					res |= MTK_PRO7_ADV_RES_CONTINUITY;
				}
				uint8_t want_type = conn ? MTK_BLE_ADV_TYPE_IND : MTK_BLE_ADV_TYPE_NONCONN_IND;
				if (b->adv_type != want_type) {
					b->adv_type = want_type;
					b->params_dirty = true;
				}
				if (mtk_pro7_adv_commit_enable(b, out_cmds, out_len, cap)) {
					res |= MTK_PRO7_ADV_RES_EMITTED;
				}
			}
		}
		break;

	case MTK_APPLE_FCE9_SUB_DISABLE_SLOT:
	case MTK_APPLE_FCE9_SUB_PCF_CLEAR:
		if (b->hw_adv_on && mtk_pro7_adv_emit_200a(b, 0u, out_cmds, out_len, cap)) {
			res |= MTK_PRO7_ADV_RES_EMITTED;
		}
		break;

	default:
		break;
	}
	return res;
}

static inline bool
mtk_pro7_adv_has_pending(const mtk_pro7_adv_bridge_t *b)
{
	return b && (b->pending_2006 != 0u || b->pending_2008 != 0u ||
	             b->pending_2009 != 0u || b->pending_200a != 0u);
}

static inline void
mtk_pro7_adv_rx_flush_hold(mtk_pro7_adv_bridge_t *b, uint8_t *out, size_t out_cap, size_t *kept)
{
	for (uint8_t k = 0u; k < b->rx_held && *kept < out_cap; k++) {
		out[(*kept)++] = b->rx_hold[k];
	}
	b->rx_held = 0u;
}

/*
 * Filter RX bytes from controller: suppresses Command Complete events (7 bytes)
 * belonging to bridge-originated 0x2006/0x2008/0x2009/0x200A while passing all
 * LE Advertising Reports (0x3E), ACL, SCO, and host CCs through byte-for-byte.
 */
static inline size_t
mtk_pro7_adv_rx_filter(mtk_pro7_adv_bridge_t *b, const uint8_t *in, size_t in_len,
                       uint8_t *out, size_t out_cap)
{
	size_t kept = 0u;
	if (!b || !b->enabled) {
		size_t n = (in_len < out_cap) ? in_len : out_cap;
		if (n > 0u) memcpy(out, in, n);
		return n;
	}
	if (mtk_pro7_adv_has_pending(b)) {
		if (b->rx_calls_left == 0u && b->rx_held == 0u) {
			b->pending_2006 = b->pending_2008 = b->pending_2009 = b->pending_200a = 0u;
			b->pending_200a_head = b->pending_200a_tail = 0u;
		} else if (b->rx_calls_left > 0u) {
			b->rx_calls_left--;
		}
	}

	for (size_t i = 0u; i < in_len && kept < out_cap; i++) {
		uint8_t byte = in[i];
		bool at_boundary = (b->rx_pkt_type == 0u);

		if (at_boundary) {
			b->rx_hdr_got = 0u;
			b->rx_pay_rem = 0u;
			if (byte == MTK_PRO7_HCI_H4_EVT) {
				b->rx_pkt_type = MTK_PRO7_HCI_H4_EVT;
				b->rx_hdr_need = 2u;
			} else if (byte == MTK_PRO7_HCI_H4_ACL) {
				b->rx_pkt_type = MTK_PRO7_HCI_H4_ACL;
				b->rx_hdr_need = 4u;
			} else if (byte == MTK_PRO7_HCI_H4_SCO || byte == MTK_PRO7_HCI_H4_CMD) {
				b->rx_pkt_type = byte;
				b->rx_hdr_need = 3u;
			} else {
				b->rx_pkt_type = 0u;
				b->rx_hdr_need = 0u;
			}
		} else if (b->rx_hdr_need > 0u) {
			if (b->rx_hdr_got < 4u) {
				b->rx_hdr_buf[b->rx_hdr_got++] = byte;
			}
			b->rx_hdr_need--;
			if (b->rx_hdr_need == 0u) {
				if (b->rx_pkt_type == MTK_PRO7_HCI_H4_EVT) {
					b->rx_pay_rem = (uint16_t)b->rx_hdr_buf[1];
				} else if (b->rx_pkt_type == MTK_PRO7_HCI_H4_ACL) {
					b->rx_pay_rem = mtk_pro7_le16(b->rx_hdr_buf + 2);
				} else {
					b->rx_pay_rem = (uint16_t)b->rx_hdr_buf[2];
				}
				if (b->rx_pay_rem == 0u) {
					b->rx_pkt_type = 0u;
				}
			}
		} else if (b->rx_pay_rem > 0u) {
			b->rx_pay_rem--;
			if (b->rx_pay_rem == 0u) {
				b->rx_pkt_type = 0u;
			}
		} else {
			b->rx_pkt_type = 0u;
		}

		if (b->rx_held == 0u) {
			if (!at_boundary || byte != MTK_PRO7_HCI_H4_EVT || !mtk_pro7_adv_has_pending(b)) {
				out[kept++] = byte;
				continue;
			}
			b->rx_hold[b->rx_held++] = byte;
			continue;
		}
		b->rx_hold[b->rx_held++] = byte;
		if (b->rx_held == 2u && b->rx_hold[1] != MTK_PRO7_HCI_EVT_CC) {
			mtk_pro7_adv_rx_flush_hold(b, out, out_cap, &kept);
			continue;
		}
		if (b->rx_held == 3u && b->rx_hold[2] != 0x04u) {
			mtk_pro7_adv_rx_flush_hold(b, out, out_cap, &kept);
			continue;
		}
		if (b->rx_held == 5u) {
			uint8_t lo = b->rx_hold[4];
			bool want = (lo == 0x06u && b->pending_2006 > 0u) ||
			            (lo == 0x08u && b->pending_2008 > 0u) ||
			            (lo == 0x09u && b->pending_2009 > 0u) ||
			            (lo == 0x0Au && b->pending_200a > 0u);
			if (!want) {
				mtk_pro7_adv_rx_flush_hold(b, out, out_cap, &kept);
				continue;
			}
		}
		if (b->rx_held == 6u && b->rx_hold[5] != 0x20u) {
			mtk_pro7_adv_rx_flush_hold(b, out, out_cap, &kept);
			continue;
		}
		if (b->rx_held < 7u) {
			continue;
		}

		/* Full 7-byte bridge Command Complete matched -> hide & mirror status */
		uint8_t lo = b->rx_hold[4];
		uint8_t st = b->rx_hold[6];
		b->rx_held = 0u;
		b->rx_cc_hidden++;
		if (lo == 0x06u && b->pending_2006 > 0u) {
			b->pending_2006--;
			if (st != 0u) b->params_programmed = false;
		} else if (lo == 0x08u && b->pending_2008 > 0u) {
			b->pending_2008--;
		} else if (lo == 0x09u && b->pending_2009 > 0u) {
			b->pending_2009--;
		} else if (lo == 0x0Au && b->pending_200a > 0u) {
			uint8_t target = b->pending_200a_val[b->pending_200a_head & 7u];
			b->pending_200a_head = (uint8_t)((b->pending_200a_head + 1u) & 7u);
			b->pending_200a--;
			b->hw_adv_on = (st == 0u) ? (target != 0u) : false;
		}
	}
	return kept;
}

/* =========================================================================
 * 7. Full PRO 7 Bluetooth iOS Bridge Context & HAL
 * ========================================================================= */

typedef struct mtk_pro7_bt_hal {
	void *opaque;
	bool (*rd32)(void *opaque, mtk_pro7_bt_region_t reg, uint32_t off, uint32_t *out);
	bool (*wr32)(void *opaque, mtk_pro7_bt_region_t reg, uint32_t off, uint32_t val);
	bool (*wr8)(void *opaque, mtk_pro7_bt_region_t reg, uint32_t off, uint8_t val);
	void (*udelay)(void *opaque, uint32_t usec);
} mtk_pro7_bt_hal_t;

typedef struct mtk_pro7_bt_bridge {
	mtk_pro7_bt_mode_t      mode;
	mtk_pro7_bt_fsm_state_t fsm_state;
	mtk_pro7_bt_hal_t       hal;

	/* STP channel for BT HCI-H4 (default MTK_PRO7_STP_TASK_BT_SOC=0; 0x02 supported) */
	uint8_t                 stp_bt_channel;
	bool                    stp_full_mode;
	bool                    vayu_hook_enabled;
	bool                    local_synth_fallback; /* Answer init cmds locally if no controller */

	/* BD_ADDR (HCI little-endian order) */
	uint8_t                 bd_addr[6];
	bool                    bd_addr_from_nvram;

	/* Probe snapshot */
	uint32_t                consys_chip_id;
	uint32_t                spm_pwr_status;
	uint32_t                infra_cg0_sta;
	uint32_t                infra_cg1_sta;
	uint32_t                btif_lsr;

	/* Transport & protocol engines */
	mtk_pro7_stp_tx_t       stp_tx;
	mtk_pro7_stp_rx_t       stp_rx;
	mtk_pro7_hci_reasm_t    h4_tx_reasm;
	mtk_pro7_hci_reasm_t    h4_rx_reasm;
	mtk_pro7_bt_ring_t      rx_ring; /* Controller/bridge -> bluetoothd */
	mtk_pro7_bt_ring_t      tx_ring; /* bluetoothd -> controller STP */
	mtk_pro7_adv_bridge_t   adv_bridge;

	/* 0xFD48 -> 0x2005 random address translation state */
	bool                    randaddr_pending;
	uint8_t                 last_fce2_subop;

	/* Counters & telemetry */
	uint32_t                mmio_blocked;
	uint32_t                wmt_unsolicited_skipped;
	uint32_t                h4_tx_pkts;
	uint32_t                h4_rx_pkts;
	uint32_t                h4_malformed;
	uint32_t                vsc_acked;
	uint32_t                heartbeat_acks;
	uint32_t                quirk_rewrites;
	uint32_t                init_cmds_seen;
} mtk_pro7_bt_bridge_t;

/* Deterministic non-secret locally-administered fallback BD_ADDR (HCI LE order) */
static inline void
mtk_pro7_bt_set_fallback_bd_addr(uint8_t out[6], uint32_t seed)
{
	/* Display: 02:67:57:66:25:(seed|1) -> HCI LE byte order (LSB first) */
	out[0] = (uint8_t)((seed & 0xFEu) | 0x01u);
	out[1] = 0x25u;
	out[2] = 0x66u;
	out[3] = 0x57u;
	out[4] = 0x67u;
	out[5] = 0x02u; /* Bit 1 (local) = 1, Bit 0 (multicast) = 0 */
}

static inline bool
mtk_pro7_bt_bd_addr_is_zero(const uint8_t addr[6])
{
	return (addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5]) == 0u;
}

static inline void
mtk_pro7_bt_bridge_init(mtk_pro7_bt_bridge_t *ctx, mtk_pro7_bt_mode_t mode,
                        const mtk_pro7_bt_hal_t *hal)
{
	if (!ctx) {
		return;
	}
	memset(ctx, 0, sizeof(*ctx));
	ctx->mode           = mode;
	ctx->fsm_state      = MTK_PRO7_BT_FSM_OFF;
	ctx->stp_bt_channel = MTK_PRO7_STP_TASK_BT_SOC;
	ctx->stp_full_mode  = true;
	if (hal) {
		ctx->hal = *hal;
	}
	mtk_pro7_bt_set_fallback_bd_addr(ctx->bd_addr, 0x01u);
	ctx->bd_addr_from_nvram = false;
	mtk_pro7_stp_tx_init(&ctx->stp_tx, ctx->stp_full_mode);
	mtk_pro7_stp_rx_init(&ctx->stp_rx, ctx->stp_full_mode);
	mtk_pro7_hci_reasm_init(&ctx->h4_tx_reasm);
	mtk_pro7_hci_reasm_init(&ctx->h4_rx_reasm);
	mtk_pro7_adv_bridge_reset(&ctx->adv_bridge, true);
}

static inline void
mtk_pro7_bt_set_stp_bt_channel(mtk_pro7_bt_bridge_t *ctx, uint8_t channel)
{
	if (!ctx) {
		return;
	}
	if (channel == MTK_PRO7_STP_TASK_BT_SOC || channel == MTK_PRO7_STP_TYPE_BT_ALT) {
		ctx->stp_bt_channel = channel;
	}
}

static inline bool
mtk_pro7_bt_set_nvram_bd_addr(mtk_pro7_bt_bridge_t *ctx, const uint8_t addr[6])
{
	if (!ctx || !addr || mtk_pro7_bt_bd_addr_is_zero(addr)) {
		return false;
	}
	memcpy(ctx->bd_addr, addr, 6u);
	ctx->bd_addr_from_nvram = true;
	return true;
}

/* kqueue / select / poll readiness mask */
static inline uint32_t
mtk_pro7_bt_poll_mask(const mtk_pro7_bt_bridge_t *ctx)
{
	uint32_t mask = 0u;
	if (!ctx) {
		return MTK_PRO7_BT_POLL_ERR | MTK_PRO7_BT_POLL_HUP;
	}
	if (ctx->fsm_state == MTK_PRO7_BT_FSM_FAULT) {
		mask |= MTK_PRO7_BT_POLL_ERR;
	}
	if (ctx->mode == MTK_PRO7_BT_MODE_OFF ||
	    ctx->fsm_state == MTK_PRO7_BT_FSM_OFF ||
	    ctx->fsm_state == MTK_PRO7_BT_FSM_QUIESCING) {
		mask |= MTK_PRO7_BT_POLL_HUP;
	}
	if (mtk_pro7_ring_used(&ctx->rx_ring) > 0u) {
		mask |= MTK_PRO7_BT_POLL_READABLE;
	}
	if ((mask & MTK_PRO7_BT_POLL_HUP) == 0u &&
	    mtk_pro7_ring_free(&ctx->tx_ring) >= MTK_PRO7_HCI_MAX_PKT) {
		mask |= MTK_PRO7_BT_POLL_WRITABLE;
	}
	return mask;
}

/* =========================================================================
 * 8. Double-Gated MMIO + BTIF PIO + SYS_CONN / TOPAXI / WMT FSM
 * ========================================================================= */

static inline bool
mtk_pro7_bt_rd32(mtk_pro7_bt_bridge_t *ctx, mtk_pro7_bt_region_t reg, uint32_t off, uint32_t *out)
{
	if (!ctx || !out || ctx->mode < MTK_PRO7_BT_MODE_PROBE || !ctx->hal.rd32) {
		if (ctx) ctx->mmio_blocked++;
		return false;
	}
	return ctx->hal.rd32(ctx->hal.opaque, reg, off, out);
}

static inline bool
mtk_pro7_bt_wr32(mtk_pro7_bt_bridge_t *ctx, mtk_pro7_bt_region_t reg, uint32_t off, uint32_t val)
{
	if (!ctx || ctx->mode < MTK_PRO7_BT_MODE_ACTIVE || !ctx->hal.wr32) {
		if (ctx) ctx->mmio_blocked++;
		return false;
	}
	return ctx->hal.wr32(ctx->hal.opaque, reg, off, val);
}

static inline bool
mtk_pro7_bt_wr8(mtk_pro7_bt_bridge_t *ctx, mtk_pro7_bt_region_t reg, uint32_t off, uint8_t val)
{
	if (!ctx || ctx->mode < MTK_PRO7_BT_MODE_ACTIVE || !ctx->hal.wr8) {
		if (ctx) ctx->mmio_blocked++;
		return false;
	}
	return ctx->hal.wr8(ctx->hal.opaque, reg, off, val);
}

static inline void
mtk_pro7_bt_udelay(mtk_pro7_bt_bridge_t *ctx, uint32_t usec)
{
	if (ctx && ctx->hal.udelay) {
		ctx->hal.udelay(ctx->hal.opaque, usec);
	}
}

static inline bool
mtk_pro7_bt_poll_eq(mtk_pro7_bt_bridge_t *ctx, mtk_pro7_bt_region_t reg,
                    uint32_t off, uint32_t mask, uint32_t expect, uint32_t max_iters)
{
	for (uint32_t i = 0u; i < max_iters; i++) {
		uint32_t v = 0u;
		if (!mtk_pro7_bt_rd32(ctx, reg, off, &v)) {
			return false;
		}
		if ((v & mask) == expect) {
			return true;
		}
		mtk_pro7_bt_udelay(ctx, 10u);
	}
	return false;
}

/* Mode 1 read-only probe: ZERO MMIO writes */
static inline mtk_pro7_bt_err_t
mtk_pro7_bt_probe_ro(mtk_pro7_bt_bridge_t *ctx)
{
	if (!ctx) {
		return MTK_PRO7_BT_ERR_ARG;
	}
	if (ctx->mode < MTK_PRO7_BT_MODE_PROBE) {
		ctx->mmio_blocked++;
		return MTK_PRO7_BT_ERR_DISABLED;
	}
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_INFRA_SW_CG_0_STA, &ctx->infra_cg0_sta);
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_INFRA_SW_CG_1_STA, &ctx->infra_cg1_sta);
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_PWR_STATUS, &ctx->spm_pwr_status);
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_CONSYS_MCU, MTK_PRO7_CONSYS_CHIP_ID_OFF, &ctx->consys_chip_id);
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_LSR, &ctx->btif_lsr);
	ctx->fsm_state = MTK_PRO7_BT_FSM_PROBED;
	return MTK_PRO7_BT_OK;
}

static inline bool
mtk_pro7_btif_pio_write(mtk_pro7_bt_bridge_t *ctx, const uint8_t *bytes, size_t len)
{
	if (!ctx || ctx->mode < MTK_PRO7_BT_MODE_ACTIVE || (!bytes && len > 0u)) {
		if (ctx) ctx->mmio_blocked++;
		return false;
	}
	/* Wake CONNSYS before PIO burst (BTIF_WAK +0x64) */
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_WAK, 0u);
	mtk_pro7_bt_udelay(ctx, 150u);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_WAK, 1u);

	size_t at = 0u;
	while (at < len) {
		if (!mtk_pro7_bt_poll_eq(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_LSR,
		                         MTK_PRO7_BTIF_LSR_TEMT, MTK_PRO7_BTIF_LSR_TEMT,
		                         MTK_PRO7_BT_PIO_POLL_MAX)) {
			return false;
		}
		for (unsigned burst = 0u; burst < 16u && at < len; burst++, at++) {
			if (!mtk_pro7_bt_wr8(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_THR, bytes[at])) {
				return false;
			}
		}
	}
	return true;
}

static inline bool
mtk_pro7_btif_pio_read_byte(mtk_pro7_bt_bridge_t *ctx, uint8_t *out_byte, uint32_t max_polls)
{
	for (uint32_t t = 0u; t < max_polls; t++) {
		uint32_t lsr = 0u;
		if (!mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_LSR, &lsr)) {
			return false;
		}
		if ((lsr & MTK_PRO7_BTIF_LSR_DR) != 0u) {
			uint32_t rbr = 0u;
			if (!mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_RBR, &rbr)) {
				return false;
			}
			*out_byte = (uint8_t)(rbr & 0xFFu);
			return true;
		}
		mtk_pro7_bt_udelay(ctx, 10u);
	}
	return false;
}

static inline bool
mtk_pro7_stp_send_btif(mtk_pro7_bt_bridge_t *ctx, uint8_t task, const uint8_t *payload, size_t len)
{
	uint8_t frame[MTK_PRO7_STP_MAX_FRAME];
	size_t flen = mtk_pro7_stp_encode(&ctx->stp_tx, task, payload, len, frame, sizeof(frame));
	if (flen == 0u) {
		return false;
	}
	return mtk_pro7_btif_pio_write(ctx, frame, flen);
}

/* Exchange a WMT command and wait for its matching WMT event (skipping unsolicited 0x16) */
static inline mtk_pro7_bt_err_t
mtk_pro7_wmt_transact(mtk_pro7_bt_bridge_t *ctx, uint8_t expected_op,
                      const uint8_t *cmd, size_t cmd_len)
{
	if (!mtk_pro7_stp_send_btif(ctx, MTK_PRO7_STP_TASK_WMT, cmd, cmd_len)) {
		return MTK_PRO7_BT_ERR_TIMEOUT;
	}
	for (uint32_t ev_attempt = 0u; ev_attempt < MTK_PRO7_BT_WMT_MAX_EVENTS; ev_attempt++) {
		bool got_frame = false;
		for (uint32_t b_iter = 0u; b_iter < MTK_PRO7_STP_MAX_FRAME; b_iter++) {
			uint8_t byte = 0u;
			if (!mtk_pro7_btif_pio_read_byte(ctx, &byte, 200u)) {
				return MTK_PRO7_BT_ERR_TIMEOUT;
			}
			mtk_pro7_stp_evt_t ev = mtk_pro7_stp_rx_feed(&ctx->stp_rx, byte);
			if (ev == MTK_STP_EVT_FRAME) {
				if (ctx->stp_full_mode) {
					ctx->stp_tx.last_rx_ack = ctx->stp_rx.last_good_seq;
					uint8_t ack[MTK_PRO7_STP_HDR_SIZE];
					(void)mtk_pro7_stp_encode_ack(ctx->stp_rx.last_good_seq, ack);
					(void)mtk_pro7_btif_pio_write(ctx, ack, sizeof(ack));
				}
				got_frame = true;
				break;
			}
			if (ev == MTK_STP_EVT_DUP_SEQ) {
				uint8_t ack[MTK_PRO7_STP_HDR_SIZE];
				(void)mtk_pro7_stp_encode_ack(ctx->stp_rx.last_good_seq, ack);
				(void)mtk_pro7_btif_pio_write(ctx, ack, sizeof(ack));
			}
		}
		if (!got_frame || ctx->stp_rx.last_task != MTK_PRO7_STP_TASK_WMT) {
			continue;
		}
		if (ctx->stp_rx.last_len < 5u || ctx->stp_rx.payload[0] != MTK_PRO7_WMT_DIR_EVT) {
			return MTK_PRO7_BT_ERR_WMT;
		}
		uint8_t op = ctx->stp_rx.payload[1];
		if (op == MTK_PRO7_WMT_OP_UNSOLICITED && expected_op != MTK_PRO7_WMT_OP_UNSOLICITED) {
			ctx->wmt_unsolicited_skipped++;
			continue;
		}
		if (op != expected_op) {
			return MTK_PRO7_BT_ERR_WMT;
		}
		if (ctx->stp_rx.payload[4] != 0x00u) {
			return MTK_PRO7_BT_ERR_WMT;
		}
		return MTK_PRO7_BT_OK;
	}
	return MTK_PRO7_BT_ERR_TIMEOUT;
}

/*
 * Safe SYS_CONN (0x1000632C) + TOPAXI[13|14] + BTIF/AP_DMA CG + BTIF init +
 * WMT HWVER + WMT FUNC_ON(BT=0) bring-up FSM with bounded timeouts.
 */
static inline mtk_pro7_bt_err_t
mtk_pro7_bt_bringup(mtk_pro7_bt_bridge_t *ctx)
{
	if (!ctx) {
		return MTK_PRO7_BT_ERR_ARG;
	}
	if (ctx->mode < MTK_PRO7_BT_MODE_ACTIVE) {
		ctx->mmio_blocked++;
		return MTK_PRO7_BT_ERR_DISABLED;
	}

	/* Step 1: Ungate BTIF (INFRA_SW_CG_0[31]) & AP_DMA (INFRA_SW_CG_1[18]) */
	if (!mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_INFRA_SW_CG_0_CLR, MTK_PRO7_INFRA_CG0_BTIF_BIT) ||
	    !mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_INFRA_SW_CG_1_CLR, MTK_PRO7_INFRA_CG1_APDMA_BIT)) {
		ctx->fsm_state = MTK_PRO7_BT_FSM_FAULT;
		return MTK_PRO7_BT_ERR_STATE;
	}
	if (!mtk_pro7_bt_poll_eq(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_INFRA_SW_CG_0_STA,
	                         MTK_PRO7_INFRA_CG0_BTIF_BIT, 0u, MTK_PRO7_BT_POLL_MAX) ||
	    !mtk_pro7_bt_poll_eq(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_INFRA_SW_CG_1_STA,
	                         MTK_PRO7_INFRA_CG1_APDMA_BIT, 0u, MTK_PRO7_BT_POLL_MAX)) {
		ctx->fsm_state = MTK_PRO7_BT_FSM_FAULT;
		return MTK_PRO7_BT_ERR_TIMEOUT;
	}
	ctx->fsm_state = MTK_PRO7_BT_FSM_CLK_UNGATED;

	/* Step 2: SCPSYS SYS_CONN (0x1000632C) MTCMOS power-on + TOPAXI[13|14] release */
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_POWERON_CFG_EN, MTK_PRO7_SPM_PROJECT_KEY);

	uint32_t rgu = 0u;
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_RGU, MTK_PRO7_RGU_CONSYS_SW_RST, &rgu);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_RGU, MTK_PRO7_RGU_CONSYS_SW_RST,
	                       (rgu | MTK_PRO7_RGU_CONSYS_RST_BIT) | MTK_PRO7_RGU_CONSYS_KEY);

	uint32_t pwr = 0u;
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, &pwr);
	pwr |= MTK_PRO7_PWR_ON;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, pwr);
	if (!mtk_pro7_bt_poll_eq(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_PWR_STATUS,
	                         MTK_PRO7_SPM_STA_CONN, MTK_PRO7_SPM_STA_CONN, MTK_PRO7_BT_POLL_MAX)) {
		ctx->fsm_state = MTK_PRO7_BT_FSM_FAULT;
		return MTK_PRO7_BT_ERR_TIMEOUT;
	}
	pwr |= MTK_PRO7_PWR_ON_2ND;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, pwr);
	if (!mtk_pro7_bt_poll_eq(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_PWR_STATUS_2ND,
	                         MTK_PRO7_SPM_STA_CONN, MTK_PRO7_SPM_STA_CONN, MTK_PRO7_BT_POLL_MAX)) {
		ctx->fsm_state = MTK_PRO7_BT_FSM_FAULT;
		return MTK_PRO7_BT_ERR_TIMEOUT;
	}
	pwr &= ~MTK_PRO7_PWR_CLK_DIS;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, pwr);
	pwr &= ~MTK_PRO7_PWR_ISO;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, pwr);
	pwr |= MTK_PRO7_PWR_RST_B;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, pwr);

	/* Release CONSYS RGU software reset */
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_RGU, MTK_PRO7_RGU_CONSYS_SW_RST,
	                       (rgu & ~MTK_PRO7_RGU_CONSYS_RST_BIT) | MTK_PRO7_RGU_CONSYS_KEY);

	/* Release INFRA_TOPAXI_PROT_EN bits 13 & 14 */
	uint32_t prot = 0u;
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_TOPAXI_PROT_EN, &prot);
	prot &= ~MTK_PRO7_TOPAXI_CONN_MASK;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_TOPAXI_PROT_EN, prot);
	if (!mtk_pro7_bt_poll_eq(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_TOPAXI_PROT_STA1,
	                         MTK_PRO7_TOPAXI_CONN_MASK, 0u, MTK_PRO7_BT_POLL_MAX)) {
		ctx->fsm_state = MTK_PRO7_BT_FSM_FAULT;
		return MTK_PRO7_BT_ERR_TIMEOUT;
	}

	uint32_t chip_id = 0u;
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_CONSYS_MCU, MTK_PRO7_CONSYS_CHIP_ID_OFF, &chip_id);
	ctx->consys_chip_id = chip_id;
	if ((chip_id & 0xFFFFu) != MTK_PRO7_CONSYS_CHIP_ID_VAL) {
		ctx->fsm_state = MTK_PRO7_BT_FSM_FAULT;
		return MTK_PRO7_BT_ERR_HW_ID;
	}
	ctx->fsm_state = MTK_PRO7_BT_FSM_SYS_CONN_ON;

	/* Step 3: BTIF PIO init */
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_FAKELCR, 0u);
	uint32_t hshk = 0u;
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_HANDSHAKE, &hshk);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_HANDSHAKE,
	                       hshk | MTK_PRO7_BTIF_HANDSHAKE_NEW);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_TRI_LVL, 0x18u);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_FIFOCTRL, MTK_PRO7_BTIF_FIFO_CLR_RX);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_FIFOCTRL, 0u);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_FIFOCTRL, MTK_PRO7_BTIF_FIFO_CLR_TX);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_FIFOCTRL, 0u);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_DMA_EN, MTK_PRO7_BTIF_DMA_AUTO_RST);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_BTIF, MTK_PRO7_BTIF_IER, 0u);
	ctx->fsm_state = MTK_PRO7_BT_FSM_BTIF_READY;

	/* Step 4: WMT HWVER + WMT FUNC_ON(BT=0) */
	uint8_t wmt_cmd[24];
	size_t wlen = mtk_pro7_wmt_build_hwver(wmt_cmd, sizeof(wmt_cmd));
	mtk_pro7_bt_err_t rc = mtk_pro7_wmt_transact(ctx, MTK_PRO7_WMT_OP_REG_RW, wmt_cmd, wlen);
	if (rc != MTK_PRO7_BT_OK) {
		ctx->fsm_state = MTK_PRO7_BT_FSM_FAULT;
		return rc;
	}
	ctx->fsm_state = MTK_PRO7_BT_FSM_WMT_HWVER;

	wlen = mtk_pro7_wmt_build_func_ctrl(wmt_cmd, sizeof(wmt_cmd), MTK_PRO7_WMT_FUNC_BT, true);
	rc = mtk_pro7_wmt_transact(ctx, MTK_PRO7_WMT_OP_FUNC_CTRL, wmt_cmd, wlen);
	if (rc != MTK_PRO7_BT_OK) {
		ctx->fsm_state = MTK_PRO7_BT_FSM_FAULT;
		return rc;
	}
	ctx->fsm_state = MTK_PRO7_BT_FSM_READY;
	return MTK_PRO7_BT_OK;
}

/* Clean WMT FUNC_OFF(BT=0) + TOPAXI[13|14] protect + SYS_CONN power-down quiesce */
static inline mtk_pro7_bt_err_t
mtk_pro7_bt_quiesce(mtk_pro7_bt_bridge_t *ctx)
{
	if (!ctx) {
		return MTK_PRO7_BT_ERR_ARG;
	}
	if (ctx->mode < MTK_PRO7_BT_MODE_ACTIVE) {
		ctx->mmio_blocked++;
		return MTK_PRO7_BT_ERR_DISABLED;
	}
	if (ctx->fsm_state == MTK_PRO7_BT_FSM_OFF) {
		return MTK_PRO7_BT_OK;
	}

	ctx->fsm_state = MTK_PRO7_BT_FSM_QUIESCING;
	if (ctx->adv_bridge.hw_adv_on) {
		uint8_t dis_cmd[5] = { MTK_PRO7_HCI_H4_CMD, 0x0Au, 0x20u, 0x01u, 0x00u };
		(void)mtk_pro7_stp_send_btif(ctx, ctx->stp_bt_channel, dis_cmd, sizeof(dis_cmd));
		ctx->adv_bridge.hw_adv_on = false;
	}

	uint8_t wmt_off[8];
	size_t wlen = mtk_pro7_wmt_build_func_ctrl(wmt_off, sizeof(wmt_off), MTK_PRO7_WMT_FUNC_BT, false);
	mtk_pro7_bt_err_t wrc = mtk_pro7_wmt_transact(ctx, MTK_PRO7_WMT_OP_FUNC_CTRL, wmt_off, wlen);

	/* Re-assert TOPAXI[13|14] bus protection before power-down */
	uint32_t prot = 0u;
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_TOPAXI_PROT_EN, &prot);
	prot |= MTK_PRO7_TOPAXI_CONN_MASK;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_TOPAXI_PROT_EN, prot);
	bool prot_ok = mtk_pro7_bt_poll_eq(ctx, MTK_PRO7_BT_REG_INFRA, MTK_PRO7_TOPAXI_PROT_STA1,
	                                   MTK_PRO7_TOPAXI_CONN_MASK, MTK_PRO7_TOPAXI_CONN_MASK,
	                                   MTK_PRO7_BT_POLL_MAX);

	/* Clean MTCMOS power-down sequence */
	uint32_t pwr = 0u;
	(void)mtk_pro7_bt_rd32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, &pwr);
	pwr |= MTK_PRO7_PWR_ISO;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, pwr);
	pwr |= MTK_PRO7_PWR_CLK_DIS;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, pwr);
	pwr &= ~MTK_PRO7_PWR_RST_B;
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, pwr);
	pwr &= ~(MTK_PRO7_PWR_ON | MTK_PRO7_PWR_ON_2ND);
	(void)mtk_pro7_bt_wr32(ctx, MTK_PRO7_BT_REG_SPM, MTK_PRO7_SPM_CONN_PWR_CON, pwr);

	ctx->fsm_state = MTK_PRO7_BT_FSM_OFF;
	if (wrc != MTK_PRO7_BT_OK) {
		return wrc;
	}
	return prot_ok ? MTK_PRO7_BT_OK : MTK_PRO7_BT_ERR_TIMEOUT;
}

/* =========================================================================
 * 9. iOS 16.5 bluetoothd TX/RX HCI-H4 Bridge & F45-02 Heartbeat Shield
 * ========================================================================= */

static inline bool
mtk_pro7_bt_enqueue_rx_evt(mtk_pro7_bt_bridge_t *ctx, const uint8_t *evt, size_t len)
{
	if (!mtk_pro7_ring_push_all(&ctx->rx_ring, evt, len)) {
		return false;
	}
	ctx->h4_rx_pkts++;
	return true;
}

static inline bool
mtk_pro7_bt_enqueue_cc(mtk_pro7_bt_bridge_t *ctx, uint16_t opcode, uint8_t status,
                       const uint8_t *params, size_t nparams)
{
	uint8_t cc[260];
	size_t n = mtk_pro7_hci_build_cc(cc, sizeof(cc), opcode, status, params, nparams);
	if (n == 0u) {
		return false;
	}
	return mtk_pro7_bt_enqueue_rx_evt(ctx, cc, n);
}

/*
 * Synthesize deterministic standard HCI init replies when local_synth_fallback
 * is enabled (used for offline/diagnostic loopback and unit testing).
 */
static inline bool
mtk_pro7_bt_synth_standard_cmd(mtk_pro7_bt_bridge_t *ctx, uint16_t opcode)
{
	switch (opcode) {
	case MTK_HCI_OP_RESET:
	case MTK_HCI_OP_WRITE_DEF_ERR_DATA_RPT:
		return mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, NULL, 0u);

	case MTK_HCI_OP_READ_LOCAL_VERSION: {
		/* HCI 4.2 (0x08), MediaTek manufacturer 0x0046, LMP 4.2 (0x08) */
		static const uint8_t ver[8] = {
			0x08u, 0x00u, 0x00u, 0x08u, 0x46u, 0x00u, 0x57u, 0x67u
		};
		return mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, ver, sizeof(ver));
	}
	case MTK_HCI_OP_READ_BD_ADDR:
		return mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, ctx->bd_addr, 6u);

	case MTK_HCI_OP_READ_LOCAL_FEATURES: {
		/* BR/EDR + LE Supported (byte 4 bit 6 = 0x40) + Simultaneous LE/BR-EDR (byte 6 bit 1 = 0x02) */
		static const uint8_t feat[8] = {
			0xFFu, 0xFEu, 0x8Fu, 0xFEu, 0xDBu, 0xFFu, 0x7Bu, 0x87u
		};
		return mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, feat, sizeof(feat));
	}
	case MTK_HCI_OP_READ_LOCAL_COMMANDS: {
		uint8_t cmds[64];
		memset(cmds, 0, sizeof(cmds));
		cmds[5]  = 0xC0u; /* Reset + basic */
		cmds[14] = 0xF8u; /* Read Local Version/Commands/Features/Buffer */
		cmds[15] = 0x02u; /* Read BD_ADDR */
		cmds[18] = 0x08u; /* Write_Default_Erroneous_Data_Reporting (0x0C5B) */
		cmds[24] = 0x60u; /* LE Host Support */
		cmds[25] = 0xF7u; /* Legacy LE commands */
		cmds[26] = 0xFFu;
		cmds[27] = 0xFFu;
		cmds[28] = 0x7Fu;
		return mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, cmds, sizeof(cmds));
	}
	case MTK_HCI_OP_READ_BUFFER_SIZE: {
		/* ACL len=1021 (0x03FD), SCO len=64 (0x40), ACL pkts=8, SCO pkts=8 */
		static const uint8_t bsz[7] = { 0xFDu, 0x03u, 0x40u, 0x08u, 0x00u, 0x08u, 0x00u };
		return mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, bsz, sizeof(bsz));
	}
	case MTK_HCI_OP_LE_READ_BUFFER_SIZE: {
		/* LE ACL len=251 (0x00FB), total LE pkts=8 */
		static const uint8_t le_bsz[3] = { 0xFBu, 0x00u, 0x08u };
		return mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, le_bsz, sizeof(le_bsz));
	}
	case MTK_HCI_OP_LE_READ_LOCAL_FEATURES: {
		/* LE Encryption + Conn Params + Data Length Ext + LL Privacy */
		static const uint8_t le_feat[8] = {
			0xFFu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
		};
		return mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, le_feat, sizeof(le_feat));
	}
	default:
		return false;
	}
}

/*
 * Emit one validated H4 packet to the controller STP TX path (or queue in tx_ring
 * if STP/BTIF transport is polled asynchronously).
 */
static inline bool
mtk_pro7_bt_emit_to_controller(mtk_pro7_bt_bridge_t *ctx, const uint8_t *pkt, size_t len,
                               bool use_btif_directly)
{
	if (!mtk_pro7_hci_h4_validate_pkt(pkt, len)) {
		ctx->h4_malformed++;
		return false;
	}
	ctx->h4_tx_pkts++;
	if (use_btif_directly && ctx->mode >= MTK_PRO7_BT_MODE_ACTIVE && ctx->hal.wr8) {
		return mtk_pro7_stp_send_btif(ctx, ctx->stp_bt_channel, pkt, len);
	}
	uint8_t stp_frame[MTK_PRO7_STP_MAX_FRAME];
	size_t flen = mtk_pro7_stp_encode(&ctx->stp_tx, ctx->stp_bt_channel,
	                                  pkt, len, stp_frame, sizeof(stp_frame));
	if (flen == 0u) {
		return false;
	}
	return mtk_pro7_ring_push_all(&ctx->tx_ring, stp_frame, flen);
}

/*
 * Emit a concatenated sequence of H4 packets (e.g. produced by adv_bridge).
 */
static inline bool
mtk_pro7_bt_emit_h4_seq(mtk_pro7_bt_bridge_t *ctx, const uint8_t *seq, size_t seq_len,
                        bool use_btif_directly)
{
	size_t off = 0u;
	bool ok = true;
	while (off < seq_len) {
		int plen = mtk_pro7_hci_h4_expected_len(seq + off, seq_len - off);
		if (plen <= 0 || off + (size_t)plen > seq_len) {
			ctx->h4_malformed++;
			return false;
		}
		ok &= mtk_pro7_bt_emit_to_controller(ctx, seq + off, (size_t)plen, use_btif_directly);
		off += (size_t)plen;
	}
	return ok;
}

/*
 * Process ONE complete host -> controller H4 packet from bluetoothd (/dev/meizu-bt
 * or /dev/vayu-bt dispatch hook or kctl).
 */
static inline mtk_pro7_bt_err_t
mtk_pro7_bt_handle_host_pkt(mtk_pro7_bt_bridge_t *ctx, const uint8_t *pkt, size_t len,
                            bool use_btif_directly)
{
	if (!ctx || !pkt || !mtk_pro7_hci_h4_validate_pkt(pkt, len)) {
		if (ctx) ctx->h4_malformed++;
		return MTK_PRO7_BT_ERR_MALFORMED;
	}

	/* ACL (0x02) and SCO (0x03) data packets pass straight through to STP BT channel */
	if (pkt[0] == MTK_PRO7_HCI_H4_ACL || pkt[0] == MTK_PRO7_HCI_H4_SCO) {
		return mtk_pro7_bt_emit_to_controller(ctx, pkt, len, use_btif_directly)
		       ? MTK_PRO7_BT_OK : MTK_PRO7_BT_ERR_FULL;
	}

	/* Host should not send Event (0x04) downward */
	if (pkt[0] != MTK_PRO7_HCI_H4_CMD) {
		ctx->h4_malformed++;
		return MTK_PRO7_BT_ERR_MALFORMED;
	}

	uint16_t opcode = mtk_pro7_le16(pkt + 1);
	uint8_t  ogf    = (uint8_t)(opcode >> 10);
	uint8_t  plen   = pkt[3];
	const uint8_t *pl = pkt + 4;

	/* 1. Track standard bluetoothd init & BLE state commands */
	switch (opcode) {
	case MTK_HCI_OP_RESET:
		ctx->init_cmds_seen++;
		ctx->randaddr_pending = false;
		mtk_pro7_adv_bridge_reset(&ctx->adv_bridge, ctx->adv_bridge.enabled);
		break;
	case MTK_HCI_OP_READ_LOCAL_VERSION:
	case MTK_HCI_OP_READ_LOCAL_COMMANDS:
	case MTK_HCI_OP_READ_LOCAL_FEATURES:
	case MTK_HCI_OP_READ_BUFFER_SIZE:
	case MTK_HCI_OP_READ_BD_ADDR:
	case MTK_HCI_OP_LE_READ_BUFFER_SIZE:
	case MTK_HCI_OP_LE_READ_LOCAL_FEATURES:
		ctx->init_cmds_seen++;
		break;
	case MTK_HCI_OP_WRITE_DEF_ERR_DATA_RPT:
		/* MediaTek controllers often return Unknown Command -> safe local CC status 0 */
		ctx->quirk_rewrites++;
		(void)mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, NULL, 0u);
		return MTK_PRO7_BT_OK;
	case MTK_HCI_OP_LE_SET_RANDOM_ADDR:
		if (plen >= 6u) {
			uint8_t pre[16];
			uint32_t pre_len = 0u;
			if (mtk_pro7_adv_before_randaddr(&ctx->adv_bridge, pl, pre, &pre_len, sizeof(pre))) {
				(void)mtk_pro7_bt_emit_h4_seq(ctx, pre, pre_len, use_btif_directly);
			}
		}
		break;
	case MTK_HCI_OP_LE_SET_ADV_PARAMS:
		if (plen >= 15u) {
			uint16_t imin = mtk_pro7_le16(pl + 0);
			uint16_t imax = mtk_pro7_le16(pl + 2);
			if (imin < MTK_BLE_ADV_INT_MIN_BOUND || imax > MTK_BLE_ADV_INT_MAX_BOUND || imin > imax) {
				ctx->adv_bridge.invalid_ad_rejected++;
				return MTK_PRO7_BT_ERR_MALFORMED;
			}
			ctx->adv_bridge.interval_min      = imin;
			ctx->adv_bridge.interval_max      = imax;
			ctx->adv_bridge.adv_type          = pl[4];
			ctx->adv_bridge.own_addr_type     = pl[5];
			ctx->adv_bridge.ch_map            = pl[13];
			ctx->adv_bridge.filter_policy     = pl[14];
			ctx->adv_bridge.params_programmed = true;
			ctx->adv_bridge.params_dirty      = false;
		}
		break;
	case MTK_HCI_OP_LE_SET_ADV_DATA:
		if (plen == 32u) {
			uint8_t dlen = pl[0];
			if (dlen > MTK_BLE_ADV_DATA_MAX) {
				ctx->adv_bridge.invalid_ad_rejected++;
				return MTK_PRO7_BT_ERR_MALFORMED;
			}
			if (dlen > 0u) {
				int ctype = -1;
				bool conn = false;
				if (!mtk_pro7_adv_validate_ad(pl + 1, dlen, &ctype, &conn)) {
					ctx->adv_bridge.invalid_ad_rejected++;
					return MTK_PRO7_BT_ERR_MALFORMED;
				}
				memcpy(ctx->adv_bridge.adv_data, pl + 1, dlen);
				ctx->adv_bridge.adv_data_len = dlen;
				mtk_pro7_adv_record_continuity(&ctx->adv_bridge, ctype);
			} else {
				ctx->adv_bridge.adv_data_len = 0u;
				ctx->adv_bridge.last_continuity_type = -1;
			}
		}
		break;
	case MTK_HCI_OP_LE_SET_ADV_ENABLE:
		if (plen >= 1u) {
			ctx->adv_bridge.hw_adv_on = (pl[0] != 0u);
		}
		break;
	case MTK_HCI_OP_LE_SET_SCAN_ENABLE:
		if (plen >= 1u) {
			ctx->adv_bridge.hw_scan_on = ((pl[0] & 0x01u) != 0u);
		}
		break;
	default:
		break;
	}

	/* 2. Apple Vendor-Specific Opcodes (OGF 0x3F: 0xFCxx / 0xFDxx) -> F45-02 Heartbeat Shield */
	if (ogf == MTK_PRO7_HCI_OGF_VENDOR) {
		/* 2a. AirDrop BLE Continuity Advertising Bridge (0xFCE9 / 0xFD54) */
		if (opcode == MTK_APPLE_VSC_LE_META || opcode == MTK_APPLE_VSC_MULTI_ADV) {
			uint8_t ab_cmds[MTK_BLE_ADV_OUT_MAX];
			uint32_t ab_len = 0u;
			uint8_t ab_res = mtk_pro7_adv_bridge_handle_cmd(&ctx->adv_bridge, pkt, len,
			                                                ab_cmds, &ab_len, sizeof(ab_cmds));
			if ((ab_res & MTK_PRO7_ADV_RES_EMITTED) != 0u && ab_len > 0u) {
				(void)mtk_pro7_bt_emit_h4_seq(ctx, ab_cmds, ab_len, use_btif_directly);
			}
			ctx->vsc_acked++;
			ctx->heartbeat_acks++;
			/* Empty CC status 0x00 satisfies bluetoothd sub-opcode checker */
			(void)mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, NULL, 0u);
			return MTK_PRO7_BT_OK;
		}

		/* 2b. 0xFD48 Create Multi-Adv Instance -> translate type 1 random addr to real 0x2005 */
		if (opcode == MTK_APPLE_VSC_CREATE_MADV_INST) {
			if (plen >= 7u && pl[0] == 0x01u) {
				uint8_t out_seq[32];
				uint32_t out_len = 0u;
				(void)mtk_pro7_adv_before_randaddr(&ctx->adv_bridge, pl + 1,
				                                   out_seq, &out_len, sizeof(out_seq));
				uint8_t cmd_2005[10];
				cmd_2005[0] = MTK_PRO7_HCI_H4_CMD;
				mtk_pro7_put_le16(cmd_2005 + 1, MTK_HCI_OP_LE_SET_RANDOM_ADDR);
				cmd_2005[3] = 0x06u;
				memcpy(cmd_2005 + 4, pl + 1, 6u);
				(void)mtk_pro7_adv_append(out_seq, &out_len, sizeof(out_seq),
				                          cmd_2005, (uint32_t)sizeof(cmd_2005));
				(void)mtk_pro7_bt_emit_h4_seq(ctx, out_seq, out_len, use_btif_directly);
				ctx->randaddr_pending = true;
				ctx->vsc_acked++;
				uint8_t inst_zero = 0x00u;
				(void)mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, &inst_zero, 1u);
				return MTK_PRO7_BT_OK;
			}
			ctx->vsc_acked++;
			(void)mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_UNKNOWN_CMD, NULL, 0u);
			return MTK_PRO7_BT_OK;
		}

		/* 2c. 0xFD1B Factory Cal Read Table: 64B (0x51 + 63 zeros) */
		if (opcode == MTK_APPLE_VSC_FACTORY_CAL_READ) {
			uint8_t cal[64];
			memset(cal, 0, sizeof(cal));
			cal[0] = 0x51u;
			ctx->vsc_acked++;
			ctx->heartbeat_acks++;
			(void)mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, cal, sizeof(cal));
			return MTK_PRO7_BT_OK;
		}

		/* 2d. 0xFCE2 Olympic/Profiling Stats (heartbeat!) & Scan Dup / Antenna Pref */
		if (opcode == MTK_APPLE_VSC_OLYMPIC && plen >= 1u) {
			uint8_t sub = pl[0];
			ctx->last_fce2_subop = sub;
			ctx->vsc_acked++;
			ctx->heartbeat_acks++;
			if (sub == MTK_APPLE_FCE2_SUB_PROF_STATS) {
				uint8_t stats[8];
				memset(stats, 0, sizeof(stats));
				(void)mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, stats, sizeof(stats));
				return MTK_PRO7_BT_OK;
			}
			if (sub == MTK_APPLE_FCE2_SUB_ANTENNA_PREF ||
			    sub == MTK_APPLE_FCE2_SUB_RETAIN_SCAN_DUP) {
				uint8_t zeros[16];
				memset(zeros, 0, sizeof(zeros));
				(void)mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, zeros, sizeof(zeros));
				return MTK_PRO7_BT_OK;
			}
			(void)mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, NULL, 0u);
			return MTK_PRO7_BT_OK;
		}

		/* 2e. All other 0xFCxx / 0xFDxx Apple VSCs -> safe CC status 0x00 (prevents Missed heart beat) */
		ctx->vsc_acked++;
		ctx->heartbeat_acks++;
		(void)mtk_pro7_bt_enqueue_cc(ctx, opcode, MTK_PRO7_HCI_ST_OK, NULL, 0u);
		return MTK_PRO7_BT_OK;
	}

	/* 3. Standard HCI command: emit to controller, or answer locally if synth fallback active */
	if (ctx->local_synth_fallback && mtk_pro7_bt_synth_standard_cmd(ctx, opcode)) {
		return MTK_PRO7_BT_OK;
	}
	return mtk_pro7_bt_emit_to_controller(ctx, pkt, len, use_btif_directly)
	       ? MTK_PRO7_BT_OK : MTK_PRO7_BT_ERR_FULL;
}

/*
 * Feed an arbitrary byte chunk from userspace (/dev/meizu-bt write / kctl send)
 * through the H4 stream reassembler into mtk_pro7_bt_handle_host_pkt().
 */
static inline mtk_pro7_bt_err_t
mtk_pro7_bt_host_write_bytes(mtk_pro7_bt_bridge_t *ctx, const uint8_t *bytes, size_t len,
                             bool use_btif_directly)
{
	if (!ctx || (!bytes && len > 0u)) {
		return MTK_PRO7_BT_ERR_ARG;
	}
	uint8_t pkt[MTK_PRO7_HCI_MAX_PKT];
	mtk_pro7_bt_err_t last_err = MTK_PRO7_BT_OK;

	for (size_t i = 0u; i < len; i++) {
		int got = mtk_pro7_hci_reasm_feed(&ctx->h4_tx_reasm, bytes[i], pkt, sizeof(pkt));
		if (got < 0) {
			ctx->h4_malformed++;
			last_err = MTK_PRO7_BT_ERR_MALFORMED;
		} else if (got > 0) {
			mtk_pro7_bt_err_t rc = mtk_pro7_bt_handle_host_pkt(ctx, pkt, (size_t)got,
			                                                   use_btif_directly);
			if (rc != MTK_PRO7_BT_OK) {
				last_err = rc;
			}
		}
	}
	return last_err;
}

/*
 * Apply iOS 16.5 bluetoothd RX quirk rewrites on a complete controller -> host H4 packet
 * (proven upstream redwood_mtkbt_skel.c + BD_ADDR fallback + 0x2005 resume).
 * Returns possibly-updated packet length, or 0 if suppressed (e.g. hidden 0x2005 CC).
 */
static inline size_t
mtk_pro7_bt_apply_rx_quirks(mtk_pro7_bt_bridge_t *ctx, uint8_t *pkt, size_t len, size_t cap,
                            bool use_btif_directly)
{
	static const uint8_t le_cmds[4] = { 0xF7u, 0xFFu, 0xFFu, 0x7Fu };

	if (!ctx || !pkt || len < 3u || pkt[0] != MTK_PRO7_HCI_H4_EVT) {
		return len;
	}

	/* 1. Hidden 0x2005 CC when translated from 0xFD48 -> resume paused advertising */
	if (ctx->randaddr_pending && len == 7u && pkt[1] == MTK_PRO7_HCI_EVT_CC &&
	    pkt[2] == 0x04u && mtk_pro7_le16(pkt + 4) == MTK_HCI_OP_LE_SET_RANDOM_ADDR) {
		ctx->randaddr_pending = false;
		uint8_t resume_cmds[32];
		uint32_t resume_len = 0u;
		if (mtk_pro7_adv_after_randaddr(&ctx->adv_bridge, pkt[6],
		                                resume_cmds, &resume_len, sizeof(resume_cmds)) &&
		    resume_len > 0u) {
			(void)mtk_pro7_bt_emit_h4_seq(ctx, resume_cmds, resume_len, use_btif_directly);
		}
		return 0u; /* Already answered 0xFD48 */
	}

	/* 2. Direct host 0x2005 CC -> resume paused advertising and pass CC to host */
	if (len == 7u && pkt[1] == MTK_PRO7_HCI_EVT_CC &&
	    pkt[2] == 0x04u && mtk_pro7_le16(pkt + 4) == MTK_HCI_OP_LE_SET_RANDOM_ADDR) {
		uint8_t resume_cmds[32];
		uint32_t resume_len = 0u;
		if (mtk_pro7_adv_after_randaddr(&ctx->adv_bridge, pkt[6],
		                                resume_cmds, &resume_len, sizeof(resume_cmds)) &&
		    resume_len > 0u) {
			(void)mtk_pro7_bt_emit_h4_seq(ctx, resume_cmds, resume_len, use_btif_directly);
		}
		return len;
	}

	/* 3. RX Fallback: Command Status (0x0F) Unknown HCI Command (0x01) on OGF 0x3F or 0x0C5B */
	if (len == 7u && pkt[1] == MTK_PRO7_HCI_EVT_CS && pkt[2] == 0x04u &&
	    pkt[3] == MTK_PRO7_HCI_ST_UNKNOWN_CMD) {
		uint16_t op = mtk_pro7_le16(pkt + 5);
		if ((op >> 10) == MTK_PRO7_HCI_OGF_VENDOR || op == MTK_HCI_OP_WRITE_DEF_ERR_DATA_RPT) {
			size_t extra = 0u;
			if (op == MTK_APPLE_VSC_FACTORY_CAL_READ) {
				extra = 64u;
			} else if (op == MTK_APPLE_VSC_OLYMPIC && ctx->last_fce2_subop == MTK_APPLE_FCE2_SUB_PROF_STATS) {
				extra = 8u;
			} else if (op == MTK_APPLE_VSC_OLYMPIC &&
			           (ctx->last_fce2_subop == MTK_APPLE_FCE2_SUB_ANTENNA_PREF ||
			            ctx->last_fce2_subop == MTK_APPLE_FCE2_SUB_RETAIN_SCAN_DUP)) {
				extra = 16u;
			} else if (op == MTK_APPLE_VSC_CREATE_MADV_INST) {
				extra = 1u;
			}
			if (7u + extra <= cap) {
				pkt[1] = MTK_PRO7_HCI_EVT_CC;
				pkt[2] = (uint8_t)(4u + extra);
				pkt[3] = 0x01u;
				mtk_pro7_put_le16(pkt + 4, op);
				pkt[6] = MTK_PRO7_HCI_ST_OK;
				if (extra > 0u) {
					memset(pkt + 7, 0, extra);
					if (op == MTK_APPLE_VSC_FACTORY_CAL_READ) {
						pkt[7] = 0x51u;
					}
				}
				ctx->quirk_rewrites++;
				return 7u + extra;
			}
		}
	}

	/* 4. Read_Local_Supported_Commands (0x1002): OR in 0x0C5B + LE Host + Legacy LE command bits */
	if (len >= 7u + 64u && pkt[1] == MTK_PRO7_HCI_EVT_CC && pkt[2] == 0x44u &&
	    mtk_pro7_le16(pkt + 4) == MTK_HCI_OP_READ_LOCAL_COMMANDS && pkt[6] == MTK_PRO7_HCI_ST_OK) {
		pkt[7 + 18] |= 0x08u; /* 0x0C5B Write_Default_Erroneous_Data_Reporting */
		pkt[7 + 24] |= 0x60u; /* LE Host Support */
		for (size_t i = 0u; i < 4u; i++) {
			pkt[7 + 25 + i] |= le_cmds[i];
		}
		ctx->quirk_rewrites++;
		return len;
	}

	/* 5. Read_BD_ADDR (0x1009): substitute deterministic fallback MAC if controller returns all 00s */
	if (len >= 13u && pkt[1] == MTK_PRO7_HCI_EVT_CC && pkt[2] == 0x0Au &&
	    mtk_pro7_le16(pkt + 4) == MTK_HCI_OP_READ_BD_ADDR && pkt[6] == MTK_PRO7_HCI_ST_OK) {
		if (mtk_pro7_bt_bd_addr_is_zero(pkt + 7)) {
			memcpy(pkt + 7, ctx->bd_addr, 6u);
			ctx->quirk_rewrites++;
		} else {
			memcpy(ctx->bd_addr, pkt + 7, 6u);
		}
		return len;
	}

	return len;
}

/*
 * Process ONE complete H4 packet received from the controller (already extracted
 * from STP BT frame): runs adv_bridge CC suppression + RX quirks -> rx_ring.
 */
static inline mtk_pro7_bt_err_t
mtk_pro7_bt_handle_ctrl_h4_pkt(mtk_pro7_bt_bridge_t *ctx, const uint8_t *pkt, size_t len,
                               bool use_btif_directly)
{
	if (!ctx || !pkt || !mtk_pro7_hci_h4_validate_pkt(pkt, len)) {
		if (ctx) ctx->h4_malformed++;
		return MTK_PRO7_BT_ERR_MALFORMED;
	}

	uint8_t filtered[MTK_PRO7_HCI_MAX_PKT];
	size_t flen = mtk_pro7_adv_rx_filter(&ctx->adv_bridge, pkt, len, filtered, sizeof(filtered));
	if (flen == 0u) {
		return MTK_PRO7_BT_OK; /* Bridge-originated CC cleanly suppressed */
	}

	size_t final_len = mtk_pro7_bt_apply_rx_quirks(ctx, filtered, flen, sizeof(filtered),
	                                               use_btif_directly);
	if (final_len == 0u) {
		return MTK_PRO7_BT_OK;
	}
	if (!mtk_pro7_bt_enqueue_rx_evt(ctx, filtered, final_len)) {
		return MTK_PRO7_BT_ERR_FULL;
	}
	return MTK_PRO7_BT_OK;
}

/*
 * Feed raw STP wire bytes received from BTIF into the STP deframer; any valid
 * BT task frame (stp_bt_channel) is reassembled as HCI-H4 and delivered to rx_ring.
 */
static inline mtk_pro7_bt_err_t
mtk_pro7_bt_feed_stp_rx_bytes(mtk_pro7_bt_bridge_t *ctx, const uint8_t *bytes, size_t len,
                              bool use_btif_directly)
{
	if (!ctx || (!bytes && len > 0u)) {
		return MTK_PRO7_BT_ERR_ARG;
	}
	uint8_t h4_pkt[MTK_PRO7_HCI_MAX_PKT];
	mtk_pro7_bt_err_t last_err = MTK_PRO7_BT_OK;

	for (size_t i = 0u; i < len; i++) {
		mtk_pro7_stp_evt_t ev = mtk_pro7_stp_rx_feed(&ctx->stp_rx, bytes[i]);
		if (ev == MTK_STP_EVT_ERR_HDR || ev == MTK_STP_EVT_ERR_CRC || ev == MTK_STP_EVT_ERR_LEN) {
			last_err = MTK_PRO7_BT_ERR_MALFORMED;
			continue;
		}
		if (ev == MTK_STP_EVT_DUP_SEQ) {
			uint8_t ack[MTK_PRO7_STP_HDR_SIZE];
			(void)mtk_pro7_stp_encode_ack(ctx->stp_rx.last_good_seq, ack);
			if (use_btif_directly && ctx->mode >= MTK_PRO7_BT_MODE_ACTIVE && ctx->hal.wr8) {
				(void)mtk_pro7_btif_pio_write(ctx, ack, sizeof(ack));
			} else {
				(void)mtk_pro7_ring_push_all(&ctx->tx_ring, ack, sizeof(ack));
			}
			continue;
		}
		if (ev != MTK_STP_EVT_FRAME) {
			continue;
		}
		if (ctx->stp_full_mode) {
			ctx->stp_tx.last_rx_ack = ctx->stp_rx.last_good_seq;
		}
		if (ctx->stp_rx.last_task != ctx->stp_bt_channel) {
			continue;
		}
		for (uint16_t k = 0u; k < ctx->stp_rx.last_len; k++) {
			int got = mtk_pro7_hci_reasm_feed(&ctx->h4_rx_reasm, ctx->stp_rx.payload[k],
			                                  h4_pkt, sizeof(h4_pkt));
			if (got < 0) {
				ctx->h4_malformed++;
				last_err = MTK_PRO7_BT_ERR_MALFORMED;
			} else if (got > 0) {
				mtk_pro7_bt_err_t rc = mtk_pro7_bt_handle_ctrl_h4_pkt(ctx, h4_pkt, (size_t)got,
				                                                      use_btif_directly);
				if (rc != MTK_PRO7_BT_OK) {
					last_err = rc;
				}
			}
		}
	}
	return last_err;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_BT_IOS_BRIDGE_LOGIC_H */

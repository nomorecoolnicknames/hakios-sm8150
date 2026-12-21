/*
 * mtk_meizu_connsys_btif_logic.h — Freestanding C11 MediaTek CONNSYS / BTIF /
 * STP / WMT / Bluetooth HCI-H4 & Wi-Fi HIF/EMI Delta Architecture
 * for Meizu PRO 7 / PRO 7S (MT6757 + MT6625L) and Meizu MX6 (MT6797 + MT6631).
 *
 * Adapted directly from upstream HakiOS proven MediaTek stack:
 *   - remotes/upstream/mtk:xnu/files/bsd/dev/redwood_connsys.c
 *   - remotes/upstream/mtk:xnu/files/bsd/dev/redwood_mtkwifi.c
 *   - remotes/upstream/mtk:xnu/files/bsd/dev/redwood_mtkbt_skel.c
 * And verified against stock vendor kernels & DTBs:
 *   - pro7s-stock-boot-dtb.dts (consys@18070000, btif@1100c000, btif_tx@11000980, btif_rx@11000a00)
 *   - mx6-stock-boot-dtb.dts   (consys@18070000, btif@1100c000, btif_tx@11000a00, btif_rx@11000a80)
 *   - pro7s & mx6 drivers/misc/mediatek/btif/common/plat_inc/{btif_priv.h,btif_dma_priv.h}
 *   - pro7s & mx6 drivers/misc/mediatek/connectivity/common/.../{stp_core.c,stp_exp.h,wmt_core.c,mtk_wcn_consys_hw.h}
 *   - pro7s wlan/gen2 (MT6625L AHB) & mx6 wlan/gen3 (MT6631 AHB SDIO-like)
 *
 * Pure freestanding C11: compiles cleanly under both XNU -DKERNEL and host
 * GCC/Clang with -std=c11 -Wall -Wextra -Werror -Wpedantic.
 * Contains ZERO secrets, ZERO vendor firmware blobs, and performs ZERO MMIO writes.
 */

#ifndef MTK_MEIZU_CONNSYS_BTIF_LOGIC_H
#define MTK_MEIZU_CONNSYS_BTIF_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * 1. Boot-arg safety modes & SoC CONNSYS / BTIF / APDMA register maps
 * ------------------------------------------------------------------------- */

typedef enum mtk_connsys_boot_mode {
	MTK_CONNSYS_MODE_OFF    = 0, /* Default: inert, zero MMIO reads/writes */
	MTK_CONNSYS_MODE_PROBE  = 1, /* Read-only / dry-run status probe */
	MTK_CONNSYS_MODE_ACTIVE = 2, /* Opt-in active HW writes + BT/Wi-Fi bring-up */
} mtk_connsys_boot_mode_t;

/* Exact BTIF register offsets (0x1100C000, btif_priv.h:32-45, redwood_connsys.c:551-570) */
#define MTK_BTIF_BASE_PHYS       0x1100C000u
#define MTK_BTIF_REG_RBR         0x00u /* Read-only RX Buffer Register */
#define MTK_BTIF_REG_THR         0x00u /* Write-only TX Holding Register */
#define MTK_BTIF_REG_IER         0x04u /* Interrupt Enable Register */
#define MTK_BTIF_REG_IIR         0x08u /* Read-only Interrupt ID Register */
#define MTK_BTIF_REG_FIFOCTRL    0x08u /* Write-only FIFO Control Register */
#define MTK_BTIF_REG_FAKELCR     0x0Cu /* Fake LCR (0 = normal mode) */
#define MTK_BTIF_REG_LSR         0x14u /* Line Status Register */
#define MTK_BTIF_REG_SLEEP_EN    0x48u /* Sleep Enable Register */
#define MTK_BTIF_REG_DMA_EN      0x4Cu /* DMA Enable Register */
#define MTK_BTIF_REG_RTOCNT      0x54u /* RX Timeout Count Register */
#define MTK_BTIF_REG_TRI_LVL     0x60u /* TX/RX Trigger Level Control */
#define MTK_BTIF_REG_WAK         0x64u /* CONNSYS Wakeup Register */
#define MTK_BTIF_REG_WAT_TIME    0x68u /* Async Wait Time Control */
#define MTK_BTIF_REG_HANDSHAKE   0x6Cu /* New Handshake Control */

#define MTK_BTIF_LSR_DR          (1u << 0) /* RX Data Ready */
#define MTK_BTIF_LSR_OE          (1u << 1) /* Overrun Error */
#define MTK_BTIF_LSR_THRE        (1u << 5) /* TX Holding Reg Empty */
#define MTK_BTIF_LSR_TEMT        (1u << 6) /* TX Empty */

#define MTK_BTIF_FIFO_CLR_RX     (1u << 1)
#define MTK_BTIF_FIFO_CLR_TX     (1u << 2)
#define MTK_BTIF_DMA_RX_EN       (1u << 0)
#define MTK_BTIF_DMA_TX_EN       (1u << 1)
#define MTK_BTIF_DMA_AUTO_RST    (1u << 2)
#define MTK_BTIF_HANDSHAKE_NEW   (1u << 0)

/* Exact APDMA Virtual FIFO (VFF) offsets (btif_dma_priv.h:64-135, redwood_connsys.c:450-520) */
#define MTK_APDMA_INT_FLAG       0x00u
#define MTK_APDMA_INT_EN         0x04u
#define MTK_APDMA_EN             0x08u
#define MTK_APDMA_RST            0x0Cu /* bit 0 warm reset, bit 1 hard reset */
#define MTK_APDMA_STOP           0x10u
#define MTK_APDMA_FLUSH          0x14u
#define MTK_APDMA_VFF_ADDR       0x1Cu
#define MTK_APDMA_VFF_LEN        0x24u
#define MTK_APDMA_VFF_THRE       0x28u
#define MTK_APDMA_VFF_WPT        0x2Cu
#define MTK_APDMA_VFF_RPT        0x30u
#define MTK_APDMA_FLOW_CTRL_THRE 0x34u /* RX: flow ctrl; TX: W_INT_BUF_SIZE */
#define MTK_APDMA_INT_BUF_SIZE   0x38u
#define MTK_APDMA_VFF_VALID_SIZE 0x3Cu
#define MTK_APDMA_VFF_LEFT_SIZE  0x40u
#define MTK_APDMA_DEBUG_STATUS   0x50u
#define MTK_APDMA_VFF_ADDR_H     0x54u

#define MTK_APDMA_WARM_RST       (1u << 0)
#define MTK_APDMA_HARD_RST       (1u << 1)
#define MTK_APDMA_PTR_MASK       0x0000FFFFu
#define MTK_APDMA_PTR_WRAP       0x00010000u

/* CONNSYS common offsets (mt6757 & mt6797 mtk_wcn_consys_hw.h) */
#define MTK_CONSYS_MCU_BASE_LEGACY 0x18070000u
#define MTK_CONSYS_AP_RGU_BASE     0x10007000u
#define MTK_CONSYS_TOPCKGEN_BASE   0x10000000u
#define MTK_CONSYS_SPM_BASE        0x10006000u
#define MTK_CONSYS_SPM_PWR_CTRL    0x032Cu
#define MTK_CONSYS_SPM_PWR_ACK     0x0180u
#define MTK_CONSYS_SPM_PWR_ACK_S   0x0184u
#define MTK_CONSYS_CHIP_ID_OFF     0x0008u
#define MTK_CONSYS_CPUPCR_OFF      0x0160u
#define MTK_CONSYS_RGU_SW_RST_OFF  0x0018u
#define MTK_CONSYS_RGU_KEY         0x88000000u

/* AHB SDIO-like WLAN HIF registers (gen2 MT6625L & gen3 MT6631, HIF_DRV_BASE = 0x180F0000) */
#define MTK_WLAN_AHB_HIF_BASE      0x180F0000u
#define MTK_WLAN_MCR_WCIR          0x0000u /* Chip ID & revision */
#define MTK_WLAN_MCR_WHLPCR        0x0004u /* HIF Low Power Control (FW/Driver Own) */
#define MTK_WLAN_MCR_WHCR          0x000Cu /* HIF Control Register */
#define MTK_WLAN_MCR_WHISR         0x0010u /* HIF Interrupt Status */
#define MTK_WLAN_MCR_WTDR1         0x0034u /* TX Data Register 1 */
#define MTK_WLAN_MCR_WRDR0         0x0050u /* RX Data Register 0 */
#define MTK_WLAN_MCR_WRDR1         0x0054u /* RX Data Register 1 */

#define MTK_WHLPCR_FW_OWN_REQ_SET  (1u << 8)
#define MTK_WHLPCR_FW_OWN_REQ_CLR  (1u << 9) /* Driver own request */

typedef enum mtk_connsys_soc {
	MTK_CONNSYS_SOC_MT6757_PRO7 = 6757,
	MTK_CONNSYS_SOC_MT6797_MX6  = 6797,
	MTK_CONNSYS_SOC_MT6768_REF  = 6768,
} mtk_connsys_soc_t;

typedef struct mtk_connsys_soc_profile {
	mtk_connsys_soc_t soc;
	const char       *name;
	const char       *adie_chip;
	const char       *wlan_gen;
	const char       *wlan_hif_type;

	uint32_t consys_mcu_base;
	uint32_t consys_emi_size;       /* consys-reserve-memory size */
	uint32_t topckgen_emi_map_off;  /* EMI remap reg offset in TOPCKGEN */
	uint32_t btif_base;
	uint32_t btif_tx_dma_base;
	uint32_t btif_rx_dma_base;
	uint32_t irq_btif;
	uint32_t irq_btif_tx;
	uint32_t irq_btif_rx;
	uint32_t irq_consys_0;
	uint32_t irq_consys_1;
	uint32_t wlan_hif_base;
	uint32_t wlan_apdma_base;
	bool     uses_connac_wpdma;     /* true ONLY on MT6768 gen4m */
	bool     uses_ahb_sdio_like;    /* true on PRO 7 gen2 & MX6 gen3 */
} mtk_connsys_soc_profile_t;

/*
 * Architectural Delta Table:
 *   - MT6768 (Infinix Hot 20, redwood_connsys.c / redwood_mtkwifi.c): CONNAC gen4m AXI/WPDMA
 *   - PRO 7  (MT6757 + MT6625L, pro7s): legacy CONNSYS @ 0x18070000 + wlan/gen2 AHB/PDMA @ 0x180F0000
 *   - MX6    (MT6797 + MT6631,  m685):  legacy CONNSYS @ 0x18070000 + wlan/gen3 AHB SDIO-like @ 0x180F0000
 */
static inline mtk_connsys_soc_profile_t
mtk_connsys_profile_for_soc(mtk_connsys_soc_t soc)
{
	if (soc == MTK_CONNSYS_SOC_MT6797_MX6) {
		mtk_connsys_soc_profile_t p = {
			.soc                  = MTK_CONNSYS_SOC_MT6797_MX6,
			.name                 = "meizu-mx6-mt6797",
			.adie_chip            = "MT6631",
			.wlan_gen             = "wlan/gen3",
			.wlan_hif_type        = "AHB SDIO-like (MCR_WCIR/WHLPCR/WTDR1/WRDR0-1 + APDMA)",
			.consys_mcu_base      = 0x18070000u,
			.consys_emi_size      = 0x00200000u, /* 2 MB */
			.topckgen_emi_map_off = 0x00001340u, /* mt6797/mtk_wcn_consys_hw.h:60 */
			.btif_base            = 0x1100C000u,
			.btif_tx_dma_base     = 0x11000A00u, /* mx6-stock-boot-dtb.dts:2906 */
			.btif_rx_dma_base     = 0x11000A80u, /* mx6-stock-boot-dtb.dts:2912 */
			.irq_btif             = 0x82u,
			.irq_btif_tx          = 0x74u,
			.irq_btif_rx          = 0x75u,
			.irq_consys_0         = 0x11Cu,
			.irq_consys_1         = 0x11Du,
			.wlan_hif_base        = 0x180F0000u,
			.wlan_apdma_base      = 0x11000180u,
			.uses_connac_wpdma    = false,
			.uses_ahb_sdio_like   = true,
		};
		return p;
	}
	if (soc == MTK_CONNSYS_SOC_MT6768_REF) {
		mtk_connsys_soc_profile_t p = {
			.soc                  = MTK_CONNSYS_SOC_MT6768_REF,
			.name                 = "upstream-redwood-mt6768",
			.adie_chip            = "MT6631",
			.wlan_gen             = "wlan/gen4m (CONNAC)",
			.wlan_hif_type        = "AXI WPDMA ring DMA (0x18004300/0x18004400 + CONN_HIF_ON_LPCTL 0x7000)",
			.consys_mcu_base      = 0x18002000u,
			.consys_emi_size      = 0x00400000u, /* 4 MB */
			.topckgen_emi_map_off = 0x00001380u,
			.btif_base            = 0x1100C000u,
			.btif_tx_dma_base     = 0x11000B80u,
			.btif_rx_dma_base     = 0x11000C00u,
			.irq_btif             = 0u,
			.irq_btif_tx          = 0u,
			.irq_btif_rx          = 0u,
			.irq_consys_0         = 0u,
			.irq_consys_1         = 0u,
			.wlan_hif_base        = 0x18000000u,
			.wlan_apdma_base      = 0x00000000u,
			.uses_connac_wpdma    = true,
			.uses_ahb_sdio_like   = false,
		};
		return p;
	}

	/* Default: PRO 7 / PRO 7S (MT6757 + MT6625L) */
	mtk_connsys_soc_profile_t p = {
		.soc                  = MTK_CONNSYS_SOC_MT6757_PRO7,
		.name                 = "meizu-pro7-mt6757",
		.adie_chip            = "MT6625L",
		.wlan_gen             = "wlan/gen2",
		.wlan_hif_type        = "AHB HIF (MCR_WCIR/WHLPCR/WTDR1/WRDR0-1 + AP_DMA_HIF_0)",
		.consys_mcu_base      = 0x18070000u,
		.consys_emi_size      = 0x00200000u, /* 2 MB */
		.topckgen_emi_map_off = 0x00001380u, /* mt6757/mtk_wcn_consys_hw.h:47 */
		.btif_base            = 0x1100C000u,
		.btif_tx_dma_base     = 0x11000980u, /* pro7s-stock-boot-dtb.dts:2646 */
		.btif_rx_dma_base     = 0x11000A00u, /* pro7s-stock-boot-dtb.dts:2654 */
		.irq_btif             = 0x70u,
		.irq_btif_tx          = 0x60u,
		.irq_btif_rx          = 0x7Cu,
		.irq_consys_0         = 0x10Au,
		.irq_consys_1         = 0x10Cu,
		.wlan_hif_base        = 0x180F0000u,
		.wlan_apdma_base      = 0x11000180u,
		.uses_connac_wpdma    = false,
		.uses_ahb_sdio_like   = true,
	};
	return p;
}

/* -------------------------------------------------------------------------
 * 2. APDMA Virtual FIFO (VFF) ring logic (exact wrap-bit 0x10000 semantics)
 *    Verified: btif_dma_plat.c:811-862 & redwood_connsys.c:480-520
 * ------------------------------------------------------------------------- */

typedef struct mtk_btif_vff_ring {
	uint8_t *buf;
	uint32_t size;       /* Must be 8-byte aligned, <= 0x8000 */
	uint32_t wpt_reg;    /* [15:0] offset, [16] wrap toggle */
	uint32_t rpt_reg;    /* [15:0] offset, [16] wrap toggle */
} mtk_btif_vff_ring_t;

static inline bool
mtk_btif_vff_init(mtk_btif_vff_ring_t *vff, uint8_t *buf, uint32_t size)
{
	if (!vff || !buf || size < 16u || (size & 7u) != 0u || size > 0x8000u) {
		return false;
	}
	vff->buf     = buf;
	vff->size    = size;
	vff->wpt_reg = 0u;
	vff->rpt_reg = 0u;
	return true;
}

static inline uint32_t
mtk_btif_vff_valid_size(const mtk_btif_vff_ring_t *vff)
{
	uint32_t woff  = vff->wpt_reg & MTK_APDMA_PTR_MASK;
	uint32_t roff  = vff->rpt_reg & MTK_APDMA_PTR_MASK;
	uint32_t wwrap = vff->wpt_reg & MTK_APDMA_PTR_WRAP;
	uint32_t rwrap = vff->rpt_reg & MTK_APDMA_PTR_WRAP;
	if (wwrap == rwrap) {
		return (woff >= roff) ? (woff - roff) : 0u;
	}
	return vff->size - roff + woff;
}

static inline uint32_t
mtk_btif_vff_left_size(const mtk_btif_vff_ring_t *vff)
{
	uint32_t valid = mtk_btif_vff_valid_size(vff);
	return (valid <= vff->size) ? (vff->size - valid) : 0u;
}

static inline uint32_t
mtk_btif_vff_write(mtk_btif_vff_ring_t *vff, const uint8_t *src, uint32_t len, bool *need_flush)
{
	if (need_flush) {
		*need_flush = false;
	}
	if (!vff || !src || len == 0u) {
		return 0u;
	}
	uint32_t left = mtk_btif_vff_left_size(vff);
	uint32_t chunk = (len < left) ? len : left;
	if (chunk == 0u) {
		return 0u;
	}

	uint32_t woff  = vff->wpt_reg & MTK_APDMA_PTR_MASK;
	uint32_t wwrap = vff->wpt_reg & MTK_APDMA_PTR_WRAP;

	if (woff + chunk >= vff->size) {
		uint32_t tail = vff->size - woff;
		memcpy(vff->buf + woff, src, tail);
		if (chunk > tail) {
			memcpy(vff->buf, src + tail, chunk - tail);
		}
		woff = (woff + chunk) - vff->size;
		wwrap ^= MTK_APDMA_PTR_WRAP;
	} else {
		memcpy(vff->buf + woff, src, chunk);
		woff += chunk;
	}
	vff->wpt_reg = woff | wwrap;

	/* Hardware quirk (btif_dma_plat.c:860, redwood_connsys.c:525): flush if 0 < valid < 8 */
	uint32_t valid = mtk_btif_vff_valid_size(vff);
	if (need_flush && valid > 0u && valid < 8u) {
		*need_flush = true;
	}
	return chunk;
}

static inline uint32_t
mtk_btif_vff_read(mtk_btif_vff_ring_t *vff, uint8_t *dst, uint32_t len)
{
	if (!vff || !dst || len == 0u) {
		return 0u;
	}
	uint32_t valid = mtk_btif_vff_valid_size(vff);
	uint32_t chunk = (len < valid) ? len : valid;
	if (chunk == 0u) {
		return 0u;
	}

	uint32_t roff  = vff->rpt_reg & MTK_APDMA_PTR_MASK;
	uint32_t rwrap = vff->rpt_reg & MTK_APDMA_PTR_WRAP;

	if (roff + chunk >= vff->size) {
		uint32_t tail = vff->size - roff;
		memcpy(dst, vff->buf + roff, tail);
		if (chunk > tail) {
			memcpy(dst + tail, vff->buf, chunk - tail);
		}
		roff = (roff + chunk) - vff->size;
		rwrap ^= MTK_APDMA_PTR_WRAP;
	} else {
		memcpy(dst, vff->buf + roff, chunk);
		roff += chunk;
	}
	vff->rpt_reg = roff | rwrap;
	return chunk;
}

/* -------------------------------------------------------------------------
 * 3. MediaTek STP (Serial Transport Protocol) Framer & Streaming Deframer
 *    Verified: pro7s stp_exp.h:45-52, stp_core.c, osal.c:303, redwood_connsys.c:776-865
 * ------------------------------------------------------------------------- */

typedef enum mtk_stp_task {
	MTK_STP_TASK_BT   = 0,
	MTK_STP_TASK_FM   = 1,
	MTK_STP_TASK_GPS  = 2,
	MTK_STP_TASK_WIFI = 3,
	MTK_STP_TASK_WMT  = 4,
	MTK_STP_TASK_STP  = 5,
	MTK_STP_TASK_INFO = 6,
	MTK_STP_TASK_ANT  = 7,
} mtk_stp_task_t;

typedef enum mtk_stp_crc_mode {
	/* Real MediaTek CONNSYS hardware (pro7s/osal.c:303 & redwood_connsys.c:776): CRC-16/ARC poly 0xA001, init 0 */
	MTK_STP_CRC_MTK_ARC = 0,
	/* Standard CRC-16/CCITT-FALSE poly 0x1021, init 0xFFFF (selectable for verification/interop) */
	MTK_STP_CRC_CCITT   = 1,
} mtk_stp_crc_mode_t;

#define MTK_STP_HDR_SIZE          4u
#define MTK_STP_CRC_SIZE          2u
#define MTK_STP_MAX_PAYLOAD       2048u
#define MTK_STP_RESYNC_BYTE       0x7Fu

/* Real MediaTek CONNSYS CRC16 (reflected 0xA001, init 0x0000; Linux crc16()) */
static inline uint16_t
mtk_stp_crc16_arc(const uint8_t *bytes, size_t len)
{
	uint16_t crc = 0x0000u;
	for (size_t i = 0u; i < len; i++) {
		crc ^= (uint16_t)bytes[i];
		for (int bit = 0; bit < 8; bit++) {
			crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0xA001u) : (uint16_t)(crc >> 1);
		}
	}
	return crc;
}

/* Standard CRC16-CCITT (poly 0x1021, init 0xFFFF) */
static inline uint16_t
mtk_stp_crc16_ccitt(const uint8_t *bytes, size_t len)
{
	uint16_t crc = 0xFFFFu;
	for (size_t i = 0u; i < len; i++) {
		crc ^= (uint16_t)((uint16_t)bytes[i] << 8);
		for (int bit = 0; bit < 8; bit++) {
			crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
		}
	}
	return crc;
}

static inline uint16_t
mtk_stp_compute_crc(const uint8_t *bytes, size_t len, mtk_stp_crc_mode_t mode)
{
	return (mode == MTK_STP_CRC_CCITT) ? mtk_stp_crc16_ccitt(bytes, len)
	                                   : mtk_stp_crc16_arc(bytes, len);
}

typedef struct mtk_stp_tx_state {
	bool               full_mode;
	mtk_stp_crc_mode_t crc_mode;
	uint8_t            tx_seq;     /* 0..7 */
	uint8_t            last_rx_ack;/* 7 before first RX frame (redwood_connsys.c:704) */
} mtk_stp_tx_state_t;

static inline void
mtk_stp_tx_init(mtk_stp_tx_state_t *st, bool full_mode, mtk_stp_crc_mode_t crc_mode)
{
	if (!st) {
		return;
	}
	st->full_mode   = full_mode;
	st->crc_mode    = crc_mode;
	st->tx_seq      = 0u;
	st->last_rx_ack = 7u;
}

/*
 * Encode an STP data frame:
 *   hdr[0] = 0x80 | (full ? ((seq << 3) | ack) : 0)
 *   hdr[1] = ((type & 0x0F) << 4) | ((len >> 8) & 0x0F)
 *   hdr[2] = len & 0xFF
 *   hdr[3] = full ? (hdr[0] + hdr[1] + hdr[2]) & 0xFF : 0x00
 *   payload[len]
 *   crc_lo, crc_hi (0x00, 0x00 in mandatory mode)
 */
static inline size_t
mtk_stp_encode_frame(mtk_stp_tx_state_t *st, mtk_stp_task_t task,
                     const uint8_t *payload, size_t len,
                     uint8_t *out, size_t out_cap)
{
	if (!st || !out || len > MTK_STP_MAX_PAYLOAD || (len > 0u && !payload)) {
		return 0u;
	}
	size_t total = MTK_STP_HDR_SIZE + len + MTK_STP_CRC_SIZE;
	if (total > out_cap) {
		return 0u;
	}

	uint8_t b0 = (uint8_t)(0x80u | (st->full_mode ? (((st->tx_seq & 7u) << 3) | (st->last_rx_ack & 7u)) : 0u));
	uint8_t b1 = (uint8_t)((((uint8_t)task & 0x0Fu) << 4) | (uint8_t)((len >> 8) & 0x0Fu));
	uint8_t b2 = (uint8_t)(len & 0xFFu);
	uint8_t b3 = st->full_mode ? (uint8_t)((b0 + b1 + b2) & 0xFFu) : 0x00u;

	out[0] = b0;
	out[1] = b1;
	out[2] = b2;
	out[3] = b3;
	if (len > 0u) {
		memcpy(out + 4, payload, len);
	}

	uint16_t crc = st->full_mode ? mtk_stp_compute_crc(payload, len, st->crc_mode) : 0u;
	out[4u + len] = (uint8_t)(crc & 0xFFu);
	out[5u + len] = (uint8_t)((crc >> 8) & 0xFFu);

	if (st->full_mode) {
		st->tx_seq = (uint8_t)((st->tx_seq + 1u) & 7u);
	}
	return total;
}

static inline size_t
mtk_stp_encode_ack(uint8_t last_rx_seq, uint8_t out[MTK_STP_HDR_SIZE])
{
	out[0] = (uint8_t)(0x80u | (last_rx_seq & 7u));
	out[1] = 0x00u;
	out[2] = 0x00u;
	out[3] = out[0];
	return MTK_STP_HDR_SIZE;
}

typedef enum mtk_stp_rx_state {
	STP_RX_SYNC = 0,
	STP_RX_HDR1,
	STP_RX_HDR2,
	STP_RX_HDR3,
	STP_RX_PAYLOAD,
	STP_RX_CRC0,
	STP_RX_CRC1,
} mtk_stp_rx_state_t;

typedef enum mtk_stp_rx_event {
	STP_EVT_NONE       = 0,
	STP_EVT_FRAME      = 1, /* Valid payload frame decoded */
	STP_EVT_ACK_ONLY   = 2, /* Header-only ACK frame decoded */
	STP_EVT_DUP_SEQ    = 3, /* Duplicate/out-of-order seq; re-ACK required */
	STP_EVT_RESYNC     = 4, /* 0x7F*4 in-band resync detected */
	STP_EVT_ERR_HDR    = 5, /* Header checksum mismatch */
	STP_EVT_ERR_CRC    = 6, /* Payload CRC16 mismatch */
	STP_EVT_ERR_LEN    = 7, /* Payload len > MTK_STP_MAX_PAYLOAD */
} mtk_stp_rx_event_t;

typedef struct mtk_stp_deframer {
	bool               full_mode;
	mtk_stp_crc_mode_t crc_mode;
	mtk_stp_rx_state_t state;
	uint8_t            hdr[MTK_STP_HDR_SIZE];
	uint8_t            payload[MTK_STP_MAX_PAYLOAD];
	uint16_t           expected_len;
	uint16_t           got_len;
	uint8_t            crc_lo;
	uint8_t            expect_seq;
	uint8_t            last_good_seq;
	uint8_t            resync_run;

	/* Last decoded frame metadata */
	mtk_stp_task_t     last_task;
	uint8_t            last_seq;
	uint8_t            last_ack;
	uint16_t           last_len;

	/* Counters */
	uint32_t           frames_ok;
	uint32_t           acks_ok;
	uint32_t           dup_seq_drops;
	uint32_t           hdr_errors;
	uint32_t           crc_errors;
	uint32_t           junk_bytes;
	uint32_t           resync_events;
} mtk_stp_deframer_t;

static inline void
mtk_stp_deframer_init(mtk_stp_deframer_t *d, bool full_mode, mtk_stp_crc_mode_t crc_mode)
{
	if (!d) {
		return;
	}
	memset(d, 0, sizeof(*d));
	d->full_mode     = full_mode;
	d->crc_mode      = crc_mode;
	d->state         = STP_RX_SYNC;
	d->expect_seq    = 0u;
	d->last_good_seq = 7u;
}

static inline mtk_stp_rx_event_t
mtk_stp_deframer_feed_byte(mtk_stp_deframer_t *d, uint8_t b)
{
	if (!d) {
		return STP_EVT_NONE;
	}

	/* Detect 4x 0x7F in-band resync sequence in SYNC state */
	if (d->state == STP_RX_SYNC) {
		if (b == MTK_STP_RESYNC_BYTE) {
			d->resync_run++;
			if (d->resync_run >= 4u) {
				d->resync_run = 0u;
				d->resync_events++;
				return STP_EVT_RESYNC;
			}
			return STP_EVT_NONE;
		}
		d->resync_run = 0u;
		/* Valid STP header byte 0 has bit 7 = 1, bit 6 = 0 */
		if ((b & 0xC0u) != 0x80u) {
			d->junk_bytes++;
			return STP_EVT_NONE;
		}
		d->hdr[0] = b;
		d->state  = STP_RX_HDR1;
		return STP_EVT_NONE;
	}

	switch (d->state) {
	case STP_RX_HDR1:
		d->hdr[1] = b;
		d->state  = STP_RX_HDR2;
		return STP_EVT_NONE;
	case STP_RX_HDR2:
		d->hdr[2] = b;
		d->state  = STP_RX_HDR3;
		return STP_EVT_NONE;
	case STP_RX_HDR3: {
		d->hdr[3] = b;
		if (d->full_mode) {
			uint8_t sum = (uint8_t)((d->hdr[0] + d->hdr[1] + d->hdr[2]) & 0xFFu);
			if (sum != d->hdr[3]) {
				d->hdr_errors++;
				d->state = STP_RX_SYNC;
				return STP_EVT_ERR_HDR;
			}
		}
		d->last_seq     = (uint8_t)((d->hdr[0] >> 3) & 7u);
		d->last_ack     = (uint8_t)(d->hdr[0] & 7u);
		d->last_task    = (mtk_stp_task_t)((d->hdr[1] >> 4) & 0x0Fu);
		d->expected_len = (uint16_t)(((uint16_t)(d->hdr[1] & 0x0Fu) << 8) | d->hdr[2]);
		if (d->expected_len == 0u) {
			d->acks_ok++;
			d->last_len = 0u;
			d->state    = STP_RX_SYNC;
			return STP_EVT_ACK_ONLY;
		}
		if (d->expected_len > MTK_STP_MAX_PAYLOAD) {
			d->hdr_errors++;
			d->state = STP_RX_SYNC;
			return STP_EVT_ERR_LEN;
		}
		d->got_len = 0u;
		d->state   = STP_RX_PAYLOAD;
		return STP_EVT_NONE;
	}
	case STP_RX_PAYLOAD:
		d->payload[d->got_len++] = b;
		if (d->got_len >= d->expected_len) {
			d->state = STP_RX_CRC0;
		}
		return STP_EVT_NONE;
	case STP_RX_CRC0:
		d->crc_lo = b;
		d->state  = STP_RX_CRC1;
		return STP_EVT_NONE;
	case STP_RX_CRC1: {
		uint16_t rx_crc = (uint16_t)((uint16_t)d->crc_lo | ((uint16_t)b << 8));
		d->state = STP_RX_SYNC;
		if (d->full_mode) {
			uint16_t calc = mtk_stp_compute_crc(d->payload, d->expected_len, d->crc_mode);
			if (rx_crc != calc) {
				d->crc_errors++;
				return STP_EVT_ERR_CRC;
			}
			if (d->last_seq != d->expect_seq) {
				d->dup_seq_drops++;
				return STP_EVT_DUP_SEQ;
			}
			d->last_good_seq = d->last_seq;
			d->expect_seq    = (uint8_t)((d->last_seq + 1u) & 7u);
		}
		d->last_len = d->expected_len;
		d->frames_ok++;
		return STP_EVT_FRAME;
	}
	default:
		d->state = STP_RX_SYNC;
		return STP_EVT_NONE;
	}
}

/* -------------------------------------------------------------------------
 * 4. WMT Core State Machine
 *    Verified: pro7s wmt_core.c:161-250 & redwood_connsys.c:697-1120, 1980-2025
 * ------------------------------------------------------------------------- */

#define MTK_WMT_DIR_CMD          0x01u
#define MTK_WMT_DIR_EVT          0x02u

#define MTK_WMT_OP_PATCH_DL      0x01u /* ROM/RAM patch download */
#define MTK_WMT_OP_STP_CONF      0x04u /* Query/Set STP full mode */
#define MTK_WMT_OP_FUNC_CTRL     0x06u /* Function ON/OFF (BT=0, FM=1, GPS=2, WIFI=3) */
#define MTK_WMT_OP_RESET         0x07u /* WMT soft reset */
#define MTK_WMT_OP_REG_RW        0x08u /* Register read/write (HWVER 0x80000008) */
#define MTK_WMT_OP_THERM         0x11u /* Thermal sensor ctrl/read */
#define MTK_WMT_OP_UNSOLICITED   0x16u /* Async chip event skipped during FUNC_CTRL */

#define MTK_WMT_FUNC_BT          0x00u
#define MTK_WMT_FUNC_FM          0x01u
#define MTK_WMT_FUNC_GPS         0x02u
#define MTK_WMT_FUNC_WIFI        0x03u

#define MTK_WMT_HWVER_REG_ADDR   0x80000008u /* GEN_HCR */
#define MTK_WMT_PATCH_CHUNK_MAX  1000u

typedef enum mtk_wmt_state {
	WMT_STATE_OFF      = 0,
	WMT_STATE_POWERED  = 1,
	WMT_STATE_HWVER_OK = 2,
	WMT_STATE_PATCHED  = 3,
	WMT_STATE_STP_FULL = 4,
	WMT_STATE_READY    = 5,
} mtk_wmt_state_t;

typedef struct mtk_wmt_core {
	mtk_wmt_state_t state;
	uint32_t        chip_hwver;
	uint8_t         func_mask;       /* bit0=BT, bit1=FM, bit2=GPS, bit3=WIFI */
	int8_t          last_temp_c;
	uint32_t        patch_chunks_sent;
	uint32_t        unsolicited_skipped;
} mtk_wmt_core_t;

static inline void
mtk_wmt_init(mtk_wmt_core_t *w)
{
	if (w) {
		memset(w, 0, sizeof(*w));
		w->state = WMT_STATE_POWERED;
	}
}

/* Build WMT_CMD_HWVER (register read of 0x80000008 GEN_HCR, redwood_connsys.c:2002) */
static inline size_t
mtk_wmt_build_hwver_cmd(uint8_t *out, size_t cap)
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

/* Build WMT_CMD_PATCH_DL chunk (seq_flag: 1=start, 2=cont, 3=end, 4=single) */
static inline size_t
mtk_wmt_build_patch_dl_cmd(uint8_t *out, size_t cap, uint8_t seq_flag,
                           const uint8_t *chunk, size_t chunk_len)
{
	if (!out || chunk_len > MTK_WMT_PATCH_CHUNK_MAX || (chunk_len > 0u && !chunk)) {
		return 0u;
	}
	size_t param_len = 1u + chunk_len;
	if (4u + param_len > cap) {
		return 0u;
	}
	out[0] = MTK_WMT_DIR_CMD;
	out[1] = MTK_WMT_OP_PATCH_DL;
	out[2] = (uint8_t)(param_len & 0xFFu);
	out[3] = (uint8_t)((param_len >> 8) & 0xFFu);
	out[4] = seq_flag;
	if (chunk_len > 0u) {
		memcpy(out + 5, chunk, chunk_len);
	}
	return 4u + param_len;
}

/* Build WMT_CMD_FUNC_CTRL (func=0 BT .. 3 WIFI, on=1/0; redwood_connsys.c:1950) */
static inline size_t
mtk_wmt_build_func_ctrl_cmd(uint8_t *out, size_t cap, uint8_t func_type, bool enable)
{
	if (!out || cap < 6u || func_type > MTK_WMT_FUNC_WIFI) {
		return 0u;
	}
	out[0] = MTK_WMT_DIR_CMD;
	out[1] = MTK_WMT_OP_FUNC_CTRL;
	out[2] = 0x02u;
	out[3] = 0x00u;
	out[4] = func_type;
	out[5] = enable ? 0x01u : 0x00u;
	return 6u;
}

/* Build WMT_CMD_THERM (op: 0=enable, 1=read, 2=disable; wmt_core.c:170) */
static inline size_t
mtk_wmt_build_therm_cmd(uint8_t *out, size_t cap, uint8_t therm_op)
{
	if (!out || cap < 5u) {
		return 0u;
	}
	out[0] = MTK_WMT_DIR_CMD;
	out[1] = MTK_WMT_OP_THERM;
	out[2] = 0x01u;
	out[3] = 0x00u;
	out[4] = therm_op;
	return 5u;
}

/*
 * Consume a WMT event payload.
 * Returns:
 *   +1 if event matched expected_op and succeeded (status == 0),
 *    0 if unsolicited async event (opcode 0x16) was safely skipped,
 *   -1 if malformed / unexpected opcode / non-zero status.
 */
static inline int
mtk_wmt_handle_evt(mtk_wmt_core_t *w, uint8_t expected_op, uint8_t func_ctx, bool func_enable,
                   const uint8_t *evt, size_t len)
{
	if (!w || !evt || len < 5u || evt[0] != MTK_WMT_DIR_EVT) {
		return -1;
	}
	uint8_t op = evt[1];
	uint16_t plen = (uint16_t)((uint16_t)evt[2] | ((uint16_t)evt[3] << 8));
	if ((size_t)plen + 4u > len) {
		return -1;
	}

	/* Upstream HakiOS run 601/602 fix: skip unsolicited 0x16 events before FUNC_CTRL reply */
	if (op == MTK_WMT_OP_UNSOLICITED && expected_op != MTK_WMT_OP_UNSOLICITED) {
		w->unsolicited_skipped++;
		return 0;
	}
	if (op != expected_op) {
		return -1;
	}

	uint8_t status = evt[4];
	if (status != 0x00u) {
		return -1;
	}

	switch (op) {
	case MTK_WMT_OP_REG_RW:
		if (plen >= 12u) {
			w->chip_hwver = (uint32_t)evt[12]
			              | ((uint32_t)evt[13] << 8)
			              | ((uint32_t)evt[14] << 16)
			              | ((uint32_t)evt[15] << 24);
		}
		if (w->state < WMT_STATE_HWVER_OK) {
			w->state = WMT_STATE_HWVER_OK;
		}
		return 1;
	case MTK_WMT_OP_PATCH_DL:
		w->patch_chunks_sent++;
		if (w->state < WMT_STATE_PATCHED) {
			w->state = WMT_STATE_PATCHED;
		}
		return 1;
	case MTK_WMT_OP_STP_CONF:
		if (w->state < WMT_STATE_STP_FULL) {
			w->state = WMT_STATE_STP_FULL;
		}
		return 1;
	case MTK_WMT_OP_FUNC_CTRL:
		if (func_ctx <= MTK_WMT_FUNC_WIFI) {
			if (func_enable) {
				w->func_mask |= (uint8_t)(1u << func_ctx);
			} else {
				w->func_mask &= (uint8_t)~(1u << func_ctx);
			}
		}
		w->state = WMT_STATE_READY;
		return 1;
	case MTK_WMT_OP_THERM:
		if (plen >= 2u) {
			w->last_temp_c = (int8_t)evt[5];
		}
		return 1;
	default:
		return 1;
	}
}

/* -------------------------------------------------------------------------
 * 5. Bluetooth HCI-H4 Framing & bluetoothd 6-Command Bring-Up Mux
 *    Adapted directly from redwood_mtkbt_skel.c & redwood_connsys.c
 * ------------------------------------------------------------------------- */

#define MTK_HCI_H4_CMD  0x01u
#define MTK_HCI_H4_ACL  0x02u
#define MTK_HCI_H4_SCO  0x03u
#define MTK_HCI_H4_EVT  0x04u

#define MTK_HCI_MAX_PKT 1032u

/* Standard 6 commands required by redwood_mtkbt_skel.c before exposing bluetoothd */
#define MTK_HCI_OP_RESET                  0x0C03u
#define MTK_HCI_OP_READ_LOCAL_VERSION     0x1001u
#define MTK_HCI_OP_READ_LOCAL_FEATURES    0x1003u
#define MTK_HCI_OP_READ_BUFFER_SIZE       0x1005u
#define MTK_HCI_OP_READ_BD_ADDR           0x1009u
#define MTK_HCI_OP_LE_READ_BUFFER_SIZE    0x2002u

/*
 * Return the full expected H4 packet length once enough header bytes are present,
 * 0 if more header bytes are needed, or -1 if the H4 type or length is invalid.
 */
static inline int
mtk_hci_h4_expected_len(const uint8_t *buf, size_t avail)
{
	if (!buf || avail == 0u) {
		return 0;
	}
	switch (buf[0]) {
	case MTK_HCI_H4_CMD:
		if (avail < 4u) return 0;
		return 4 + (int)buf[3];
	case MTK_HCI_H4_ACL:
		if (avail < 5u) return 0;
		{
			int dlen = (int)((uint16_t)buf[3] | ((uint16_t)buf[4] << 8));
			if (5 + dlen > (int)MTK_HCI_MAX_PKT) return -1;
			return 5 + dlen;
		}
	case MTK_HCI_H4_SCO:
		if (avail < 4u) return 0;
		return 4 + (int)buf[3];
	case MTK_HCI_H4_EVT:
		if (avail < 3u) return 0;
		return 3 + (int)buf[2];
	default:
		return -1;
	}
}

typedef struct mtk_hci_h4_reasm {
	uint8_t  buf[MTK_HCI_MAX_PKT];
	size_t   len;
	uint32_t packets_out;
	uint32_t errors;
} mtk_hci_h4_reasm_t;

static inline void
mtk_hci_h4_reasm_init(mtk_hci_h4_reasm_t *r)
{
	if (r) {
		memset(r, 0, sizeof(*r));
	}
}

/*
 * Feed one byte into the H4 stream reassembler.
 * Returns:
 *   >0 = complete H4 packet length in r->buf[0..ret-1] (r->len is reset to 0 on return;
 *        copy from out_pkt if provided),
 *    0 = incomplete, need more bytes,
 *   -1 = invalid H4 indicator / overflow (state reset).
 */
static inline int
mtk_hci_h4_reasm_feed(mtk_hci_h4_reasm_t *r, uint8_t b, uint8_t *out_pkt, size_t out_cap)
{
	if (!r) {
		return -1;
	}
	if (r->len >= MTK_HCI_MAX_PKT) {
		r->len = 0u;
		r->errors++;
		return -1;
	}
	r->buf[r->len++] = b;
	int need = mtk_hci_h4_expected_len(r->buf, r->len);
	if (need < 0) {
		r->len = 0u;
		r->errors++;
		return -1;
	}
	if (need == 0 || (int)r->len < need) {
		return 0;
	}
	if (out_pkt && (size_t)need <= out_cap) {
		memcpy(out_pkt, r->buf, (size_t)need);
	}
	r->len = 0u;
	r->packets_out++;
	return need;
}

static inline size_t
mtk_hci_build_cmd_no_params(uint8_t out[4], uint16_t opcode)
{
	out[0] = MTK_HCI_H4_CMD;
	out[1] = (uint8_t)(opcode & 0xFFu);
	out[2] = (uint8_t)((opcode >> 8) & 0xFFu);
	out[3] = 0x00u;
	return 4u;
}

static inline bool
mtk_hci_is_cmd_complete_ok(const uint8_t *evt, size_t len, uint16_t expected_opcode)
{
	if (!evt || len < 7u || evt[0] != MTK_HCI_H4_EVT || evt[1] != 0x0Eu) {
		return false;
	}
	uint16_t op = (uint16_t)((uint16_t)evt[4] | ((uint16_t)evt[5] << 8));
	return op == expected_opcode && evt[6] == 0x00u;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_MEIZU_CONNSYS_BTIF_LOGIC_H */

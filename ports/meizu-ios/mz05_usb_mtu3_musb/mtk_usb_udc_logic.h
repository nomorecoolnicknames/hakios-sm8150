/*
 * Copyright (c) 2026 HakiOS (Meizu MediaTek port — Task MZ05).
 *
 * mtk_usb_udc_logic.h — Freestanding C11 (-DKERNEL + host -Wpedantic -Werror)
 * MediaTek Polled-PIO USB Device Controller (UDC) core definitions:
 *   1. Controller-agnostic UDC vtable (struct mtk_udc_ops) matching
 *      vayu_usbnet_ecm.c (CDC-ECM en2 10.11.0.2, TCP 5140/5141/5143) and
 *      vayu_usbnet_mux.c (05ac:12a8 Apple USBMux/Lockdown/AFC Interface 2).
 *   2. MediaTek SSUSB / MTU3 (MU3D) register map — verified verbatim against:
 *      - pro7s-stock-boot-dtb.dts (MT6757CD: usb3@11270000, sif@11280000,
 *        sif2@11290000, GIC SPI 72)
 *      - mx6-stock-boot-dtb.dts (MT6797: usb3@11270000, sif@11280000,
 *        sif2@11290000, GIC SPI 127)
 *      - pro7s-kernel-lts44 & meizu_mx6_m95 drivers/misc/mediatek/mu3d/hal/
 *        (mu3d_hal_hw.h, ssusb_dev_c_header.h, ssusb_epctl_csr_c_header.h,
 *         ssusb_usb2_csr_c_header.h, ssusb_sifslv_ippc_c_header.h)
 *      100% Polled PIO FIFO — ZERO QMU/GPD DMA, ZERO IOMMU/cache hazards.
 *   3. MediaTek MUSB (Mentor HDRC) register map — verified verbatim against:
 *      - pro7s-stock-boot-dtb.dts (usb0@11200000, sif@11210000, SPI 73)
 *      - mx6-stock-boot-dtb.dts (icusb@11200000, sif@11210000, SPI 73)
 *      - meizu_mx6_m95 drivers/misc/mediatek/usb20/mtk_musb_reg.h
 *      100% Polled PIO FIFO with exact SET_ADDRESS post-status-stage quirk.
 *   4. USB 2.0 High-Speed enumeration state machine + CDC-ECM / 05ac:12a8
 *      composite descriptors + software TRB-to-PIO bridge definitions.
 *
 * SAFETY: Every hardware MMIO write is strictly gated behind explicit opt-in
 * boot-arg meizu_usb=0|1|2 (0 = OFF / zero writes, 1 = PRO 7 MTU3,
 * 2 = MX6 MTU3 [or MUSB with meizu_usb_musb=1]).
 */
#ifndef _MTK_USB_UDC_LOGIC_H_
#define _MTK_USB_UDC_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Opt-in Boot-Arg Gate & Verified Hardware Platform Profiles
 * ============================================================================ */

enum mtk_usb_mode {
	MTK_USB_MODE_OFF       = 0, /* default: ZERO MMIO register writes */
	MTK_USB_MODE_PRO7_MTU3 = 1, /* Meizu PRO 7 (MT6757CD): SSUSB/MTU3 @ 0x11270000 */
	MTK_USB_MODE_MX6       = 2  /* Meizu MX6 (MT6797): SSUSB/MTU3 @ 0x11270000 (or MUSB @ 0x11200000) */
};

enum mtk_usb_ctrl_kind {
	MTK_USB_CTRL_NONE = 0,
	MTK_USB_CTRL_MTU3 = 1, /* MediaTek SSUSB / MTU3 (MU3D) */
	MTK_USB_CTRL_MUSB = 2  /* MediaTek MUSB (Mentor HDRC) */
};

/* Verified physical MMIO bases & GIC SPIs from stock DTBs */
#define MTK_MTU3_SSUSB_PHYS         0x11270000UL /* ssusb_base (size 0x10000): xHCI +0x0000, DEV +0x1000 */
#define MTK_MTU3_SSUSB_SIZE         0x00010000UL
#define MTK_MTU3_SIF_PHYS           0x11280000UL /* ssusb_sif  (size 0x10000): IPPC at +0x700 (0x11280700) */
#define MTK_MTU3_SIF_SIZE           0x00010000UL
#define MTK_MTU3_SIF2_PHYS          0x11290000UL /* ssusb_sif2 (size 0x10000): T-PHY SPLLC/U2PHY_COM/U3PHYD */
#define MTK_MTU3_SIF2_SIZE          0x00010000UL
#define MTK_MTU3_PRO7_IRQ_SPI       72U          /* pro7s-stock-boot-dtb.dts: 0x48 (GICv3 ID 104) */
#define MTK_MTU3_MX6_IRQ_SPI        127U         /* mx6-stock-boot-dtb.dts:   0x7f (GICv3 ID 159) */

#define MTK_MUSB_MAC_PHYS           0x11200000UL /* usb0@11200000 / icusb@11200000 (size 0x10000) */
#define MTK_MUSB_MAC_SIZE           0x00010000UL
#define MTK_MUSB_SIF_PHYS           0x11210000UL /* usb1@11210000 / usb1p_sif@11210000 (size 0x10000) */
#define MTK_MUSB_SIF_SIZE           0x00010000UL
#define MTK_MUSB_IRQ_SPI            73U          /* pro7s/mx6 stock DTB: 0x49 */

/* ============================================================================
 * 2. MediaTek SSUSB / MTU3 (MU3D) Complete Register Map (Polled PIO Mode)
 *
 * Sub-block offsets inside ssusb_base (0x11270000) from mu3d_hal_hw.h:126-130:
 *   SSUSB_DEV_BASE       = ssusb_base + 0x1000
 *   SSUSB_EPCTL_CSR_BASE = ssusb_base + 0x1800
 *   SSUSB_USB3_MAC_BASE  = ssusb_base + 0x2400
 *   SSUSB_USB2_CSR_BASE  = ssusb_base + 0x3400
 * Sub-block inside ssusb_sif (0x11280000) from mu3d_hal_hw.h:135:
 *   SSUSB_SIFSLV_IPPC    = ssusb_sif  + 0x0700
 * Sub-blocks inside ssusb_sif2 (0x11290000) from mu3d_hal_hw.h:142-148:
 *   SSUSB_SPLLC          = ssusb_sif2 + 0x0000
 *   SSUSB_U2PHY_COM      = ssusb_sif2 + 0x0800
 *   SSUSB_U3PHYD         = ssusb_sif2 + 0x0900
 * ============================================================================ */

#define MTU3_DEV_BASE               0x1000U
#define MTU3_EPCTL_BASE             0x1800U
#define MTU3_USB3_MAC_BASE          0x2400U
#define MTU3_USB2_CSR_BASE          0x3400U
#define MTU3_IPPC_BASE              0x0700U /* relative to ssusb_sif (0x11280000) */
#define MTU3_TPHY_U2COM_BASE        0x0800U /* relative to ssusb_sif2 (0x11290000) */

/* --- IPPC registers (relative to ssusb_sif + 0x0700) --- */
#define MTU3_IP_PW_CTRL0            (MTU3_IPPC_BASE + 0x0000U)
#define MTU3_IP_PW_CTRL1            (MTU3_IPPC_BASE + 0x0004U)
#define MTU3_IP_PW_CTRL2            (MTU3_IPPC_BASE + 0x0008U)
#define MTU3_IP_PW_CTRL3            (MTU3_IPPC_BASE + 0x000CU)
#define MTU3_IP_PW_STS1             (MTU3_IPPC_BASE + 0x0010U)
#define MTU3_IP_PW_STS2             (MTU3_IPPC_BASE + 0x0014U)
#define MTU3_IP_MAC_CAP             (MTU3_IPPC_BASE + 0x0020U)
#define MTU3_IP_XHCI_CAP            (MTU3_IPPC_BASE + 0x0024U)
#define MTU3_IP_DEV_CAP             (MTU3_IPPC_BASE + 0x0028U)
#define MTU3_U3_CTRL_0P             (MTU3_IPPC_BASE + 0x0030U)
#define MTU3_U2_CTRL_0P             (MTU3_IPPC_BASE + 0x0050U)
#define MTU3_U2_PHY_PLL             (MTU3_IPPC_BASE + 0x007CU)
#define MTU3_REF_CK_CTRL            (MTU3_IPPC_BASE + 0x008CU)
#define MTU3_DEV_RST_CTRL           (MTU3_IPPC_BASE + 0x0098U)
#define MTU3_HW_ID                  (MTU3_IPPC_BASE + 0x00A0U)
#define MTU3_HW_SUB_ID              (MTU3_IPPC_BASE + 0x00A4U)

/* IP_PW_CTRL0 / CTRL2 bits */
#define MTU3_IP_SW_RST              (1U << 0)
#define MTU3_IP_DEV_PDN             (1U << 0)

/* IP_PW_STS1 / STS2 clock-stable status bits */
#define MTU3_STS1_SYS125_RST_B      (1U << 10)
#define MTU3_STS1_U3_MAC_RST_B      (1U << 16)
#define MTU3_STS1_DEV_RST_B         (1U << 24)
#define MTU3_STS1_DEV_BMU_RST_B     (1U << 25)
#define MTU3_STS1_DEV_QMU_RST_B     (1U << 26)
#define MTU3_STS2_U2_MAC_SYS_RST_B  (1U << 0)

/* U3_CTRL_0P / U2_CTRL_0P port control bits */
#define MTU3_PORT_DIS               (1U << 0)
#define MTU3_PORT_PDN               (1U << 1)
#define MTU3_PORT_HOST_SEL          (1U << 2)
#define MTU3_PORT_U2_CG_EN          (1U << 3)
#define MTU3_PORT_MAC_RST           (1U << 4)
#define MTU3_PORT_PHYD_RST          (1U << 5)
#define MTU3_U2_PORT_OTG_SEL        (1U << 7)
#define MTU3_U2_PORT_OTG_MAC_AUTO   (1U << 8)

/* DEV_RST_CTRL bits */
#define MTU3_DEV_SW_RST             (1U << 0)
#define MTU3_DEV_SW_BMU_RST         (1U << 1)
#define MTU3_DEV_SW_QMU_RST         (1U << 2)
#define MTU3_DEV_SW_DRAM_RST        (1U << 3)

/* --- SSUSB_DEV registers (relative to ssusb_base) --- */
#define MTU3_LV1ISR                 (MTU3_DEV_BASE + 0x0000U)
#define MTU3_LV1IER                 (MTU3_DEV_BASE + 0x0004U)
#define MTU3_LV1IESR                (MTU3_DEV_BASE + 0x0008U)
#define MTU3_LV1IECR                (MTU3_DEV_BASE + 0x000CU)
#define MTU3_RISC_SIZE              (MTU3_DEV_BASE + 0x0050U)
#define MTU3_EPISR                  (MTU3_DEV_BASE + 0x0080U)
#define MTU3_EPIER                  (MTU3_DEV_BASE + 0x0084U)
#define MTU3_EPIESR                 (MTU3_DEV_BASE + 0x0088U)
#define MTU3_EPIECR                 (MTU3_DEV_BASE + 0x008CU)
#define MTU3_EP0CSR                 (MTU3_DEV_BASE + 0x0100U)
#define MTU3_RXCOUNT0               (MTU3_DEV_BASE + 0x0108U)

/* Per-endpoint CSRs: ep in [1..15] (VERIFIED: RX1CSR0 is +0x0210, NOT +0x0150!) */
#define MTU3_TXCSR0(ep)             (MTU3_DEV_BASE + 0x0110U + 0x10U * ((uint32_t)(ep) - 1U))
#define MTU3_TXCSR1(ep)             (MTU3_DEV_BASE + 0x0114U + 0x10U * ((uint32_t)(ep) - 1U))
#define MTU3_TXCSR2(ep)             (MTU3_DEV_BASE + 0x0118U + 0x10U * ((uint32_t)(ep) - 1U))
#define MTU3_RXCSR0(ep)             (MTU3_DEV_BASE + 0x0210U + 0x10U * ((uint32_t)(ep) - 1U))
#define MTU3_RXCSR1(ep)             (MTU3_DEV_BASE + 0x0214U + 0x10U * ((uint32_t)(ep) - 1U))
#define MTU3_RXCSR2(ep)             (MTU3_DEV_BASE + 0x0218U + 0x10U * ((uint32_t)(ep) - 1U))
#define MTU3_RXCSR3(ep)             (MTU3_DEV_BASE + 0x021CU + 0x10U * ((uint32_t)(ep) - 1U))

/* Direct CPU PIO FIFO port: ep in [0..15] */
#define MTU3_FIFO(ep)               (MTU3_DEV_BASE + 0x0300U + 0x10U * (uint32_t)(ep))

/* Capability & misc registers */
#define MTU3_CAP_EP0FFSZ            (MTU3_DEV_BASE + 0x0C04U)
#define MTU3_CAP_EPNTXFFSZ          (MTU3_DEV_BASE + 0x0C08U)
#define MTU3_CAP_EPNRXFFSZ          (MTU3_DEV_BASE + 0x0C0CU)
#define MTU3_CAP_EPINFO             (MTU3_DEV_BASE + 0x0C10U)
#define MTU3_MISC_CTRL              (MTU3_DEV_BASE + 0x0C84U)

/* LV1ISR / LV1IER bits */
#define MTU3_LV1_BMU_INTR           (1U << 0)
#define MTU3_LV1_QMU_INTR           (1U << 1)
#define MTU3_LV1_MAC3_INTR          (1U << 2)
#define MTU3_LV1_DMA_INTR           (1U << 3)
#define MTU3_LV1_MAC2_INTR          (1U << 4)
#define MTU3_LV1_EP_CTRL_INTR       (1U << 5)

/* U3D_RISC_SIZE values */
#define MTU3_RISC_SIZE_1B           0x0U
#define MTU3_RISC_SIZE_2B           0x1U
#define MTU3_RISC_SIZE_4B           0x2U

/* U3D_EPISR / EPIER / EPIESR / EPIECR bits */
#define MTU3_EPISR_EP0              (1U << 0)
#define MTU3_EPISR_TX(ep)           (1U << (uint32_t)(ep))          /* ep 1..15 -> bits 1..15 */
#define MTU3_EPISR_SETUPEND         (1U << 16)
#define MTU3_EPISR_RX(ep)           (1U << (16U + (uint32_t)(ep)))  /* ep 1..15 -> bits 17..31 */

/* U3D_EP0CSR bits (ssusb_dev_c_header.h) */
#define MTU3_EP0_MAXPKTSZ_MASK      0x03FFU
#define MTU3_EP0_RXPKTRDY           (1U << 16) /* W1C */
#define MTU3_EP0_SETUPPKTRDY        (1U << 17) /* W1C */
#define MTU3_EP0_TXPKTRDY           (1U << 18)
#define MTU3_EP0_DATAEND            (1U << 19)
#define MTU3_EP0_DPHTX              (1U << 20)
#define MTU3_EP0_SENTSTALL          (1U << 22) /* W1C */
#define MTU3_EP0_FIFOFULL           (1U << 23)
#define MTU3_EP0_SENDSTALL          (1U << 25)
#define MTU3_EP0_DMAREQEN           (1U << 28) /* ALWAYS 0 in PIO mode */
#define MTU3_EP0_AUTOSET            (1U << 29)
#define MTU3_EP0_AUTOCLEAR          (1U << 30)
#define MTU3_EP0_EP_RESET           (1U << 31)
#define MTU3_EP0_W1C_MASK           (~(MTU3_EP0_RXPKTRDY | MTU3_EP0_SETUPPKTRDY | MTU3_EP0_SENTSTALL))

/* U3D_TXnCSR0 bits */
#define MTU3_TX_MAXPKTSZ_MASK       0x07FFU
#define MTU3_TX_TXPKTRDY            (1U << 16)
#define MTU3_TX_SENDSTALL           (1U << 21)
#define MTU3_TX_SENTSTALL           (1U << 22) /* W1C */
#define MTU3_TX_FIFOEMPTY           (1U << 24)
#define MTU3_TX_FIFOFULL            (1U << 25)
#define MTU3_TX_DMAREQEN            (1U << 29) /* ALWAYS 0 in PIO mode */
#define MTU3_TX_AUTOSET             (1U << 30)
#define MTU3_TX_EP_RESET            (1U << 31)
#define MTU3_TX_W1C_MASK            (~(MTU3_TX_SENTSTALL))

/* U3D_TXnCSR1 / RXnCSR1 type & slot fields */
#define MTU3_EP_TYPE_BULK           (0U << 4)
#define MTU3_EP_TYPE_INT            (1U << 4)
#define MTU3_EP_TYPE_ISO            (2U << 4)
#define MTU3_EP_SLOT_SHIFT          8U
#define MTU3_EP_MAX_PKT_SHIFT       16U

/* U3D_TXnCSR2 / RXnCSR2 FIFO fields */
#define MTU3_FIFOADDR_MASK          0x1FFFU    /* 16-byte units */
#define MTU3_FIFOSEGSIZE_SHIFT      16U
#define MTU3_BINTERVAL_SHIFT        24U

/* MTU3 FIFO segment size encodings (mu3d_hal_hw.h:168-180) */
#define MTU3_FIFOSZ_16              0x04U
#define MTU3_FIFOSZ_32              0x05U
#define MTU3_FIFOSZ_64              0x06U
#define MTU3_FIFOSZ_128             0x07U
#define MTU3_FIFOSZ_256             0x08U
#define MTU3_FIFOSZ_512             0x09U
#define MTU3_FIFOSZ_1024            0x0AU

/* U3D_RXnCSR0 bits */
#define MTU3_RX_MAXPKTSZ_MASK       0x07FFU
#define MTU3_RX_RXPKTRDY            (1U << 16) /* W1C */
#define MTU3_RX_FIFOEMPTY           (1U << 17)
#define MTU3_RX_FIFOFULL            (1U << 18)
#define MTU3_RX_SENDSTALL           (1U << 21)
#define MTU3_RX_SENTSTALL           (1U << 22) /* W1C */
#define MTU3_RX_DMAREQEN            (1U << 29) /* ALWAYS 0 in PIO mode */
#define MTU3_RX_AUTOCLEAR           (1U << 30)
#define MTU3_RX_EP_RESET            (1U << 31)
#define MTU3_RX_W1C_MASK            (~(MTU3_RX_SENTSTALL | MTU3_RX_RXPKTRDY))

/* U3D_RXnCSR3 bits */
#define MTU3_RX_COUNT_SHIFT         16U
#define MTU3_RX_COUNT_MASK          0x07FFU

/* --- SSUSB_EPCTL_CSR registers (relative to ssusb_base) --- */
#define MTU3_DEVICE_CONF            (MTU3_EPCTL_BASE + 0x0000U)
#define MTU3_EP_RST                 (MTU3_EPCTL_BASE + 0x0004U)
#define MTU3_DEV_LINK_INTR_ENABLE   (MTU3_EPCTL_BASE + 0x0050U)
#define MTU3_DEV_LINK_INTR          (MTU3_EPCTL_BASE + 0x0054U)

#define MTU3_DEV_SPEED_MASK         0x07U
#define MTU3_DEV_SPEED_FS           1U
#define MTU3_DEV_SPEED_HS           3U
#define MTU3_DEV_SPEED_SS           4U
#define MTU3_DEV_ADDR_SHIFT         24U
#define MTU3_DEV_ADDR_MASK          (0x7FU << 24)

#define MTU3_EP_RST_EP0             (1U << 0)
#define MTU3_EP_RST_OUT(ep)         (1U << (uint32_t)(ep))         /* bits 1..15 */
#define MTU3_EP_RST_IN(ep)          (1U << (16U + (uint32_t)(ep))) /* bits 17..31 */

#define MTU3_LINK_SPEED_CHG_INTR    (1U << 0)

/* --- SSUSB_USB2_CSR registers (relative to ssusb_base) --- */
#define MTU3_POWER_MANAGEMENT       (MTU3_USB2_CSR_BASE + 0x0004U)
#define MTU3_DEVICE_CONTROL         (MTU3_USB2_CSR_BASE + 0x000CU)
#define MTU3_COMMON_USB_INTR_EN     (MTU3_USB2_CSR_BASE + 0x0018U)
#define MTU3_COMMON_USB_INTR        (MTU3_USB2_CSR_BASE + 0x001CU)
#define MTU3_USB20_TIMING_PARAM     (MTU3_USB2_CSR_BASE + 0x0040U)

/* U3D_POWER_MANAGEMENT bits */
#define MTU3_PM_SUSPENDM_EN         (1U << 0)
#define MTU3_PM_SUSPEND             (1U << 1)
#define MTU3_PM_RESUME              (1U << 2)
#define MTU3_PM_BUS_RESET           (1U << 3)
#define MTU3_PM_HS_MODE             (1U << 4)
#define MTU3_PM_HS_ENABLE           (1U << 5)
#define MTU3_PM_SOFT_CONN           (1U << 6)
#define MTU3_PM_ISO_UPDATE          (1U << 7)

/* U3D_COMMON_USB_INTR / ENABLE bits (W1C) */
#define MTU3_USB2_INTR_SUSPEND      (1U << 0)
#define MTU3_USB2_INTR_RESUME       (1U << 1)
#define MTU3_USB2_INTR_RESET        (1U << 2)
#define MTU3_USB2_INTR_SOF          (1U << 3)
#define MTU3_USB2_INTR_CONN         (1U << 4)
#define MTU3_USB2_INTR_DISCONN      (1U << 5)

/* ============================================================================
 * 3. MediaTek MUSB (Mentor HDRC) Complete Register Map (Polled PIO Mode)
 *
 * Verified verbatim against meizu_mx6_m95 drivers/misc/mediatek/usb20/mtk_musb_reg.h.
 * ============================================================================ */

#define MUSB_REG_FADDR              0x00U /* 8-bit: USB function address (0..127) */
#define MUSB_REG_POWER              0x01U /* 8-bit: SOFTCONN, HSENAB, HSMODE, RESET, SUSPENDM */
#define MUSB_REG_INTRTX             0x02U /* 16-bit: TX/EP0 IRQ status (MTK W1C) */
#define MUSB_REG_INTRRX             0x04U /* 16-bit: RX IRQ status (MTK W1C) */
#define MUSB_REG_INTRTXE            0x06U /* 16-bit: TX/EP0 IRQ enable */
#define MUSB_REG_INTRRXE            0x08U /* 16-bit: RX IRQ enable */
#define MUSB_REG_INTRUSB            0x0AU /* 8-bit: common bus IRQ status (MTK W1C) */
#define MUSB_REG_INTRUSBE           0x0BU /* 8-bit: common bus IRQ enable */
#define MUSB_REG_FRAME              0x0CU /* 16-bit: frame number */
#define MUSB_REG_INDEX              0x0EU /* 8-bit: selects endpoint bank [0..15] */
#define MUSB_REG_TESTMODE           0x0FU /* 8-bit */

/* Indexed endpoint CSR window (0x10..0x1F) */
#define MUSB_REG_TXMAXP             0x10U /* 16-bit */
#define MUSB_REG_CSR0               0x12U /* 16-bit (INDEX == 0) */
#define MUSB_REG_TXCSR              0x12U /* 16-bit (INDEX >= 1) */
#define MUSB_REG_RXMAXP             0x14U /* 16-bit */
#define MUSB_REG_RXCSR              0x16U /* 16-bit */
#define MUSB_REG_COUNT0             0x18U /* 16-bit (INDEX == 0, low 7 bits) */
#define MUSB_REG_RXCOUNT            0x18U /* 16-bit (INDEX >= 1) */
#define MUSB_REG_CONFIGDATA         0x1FU /* 8-bit  (INDEX == 0) */

/* Direct CPU PIO FIFO port: ep in [0..15] */
#define MUSB_REG_FIFO(ep)           (0x20U + 4U * (uint32_t)(ep))

/* Additional control & dynamic FIFO allocation (indexed via MUSB_REG_INDEX) */
#define MUSB_REG_DEVCTL             0x60U /* 8-bit */
#define MUSB_REG_TXFIFOSZ           0x62U /* 8-bit: bits[3:0]=log2(sz/8), bit4=DPB */
#define MUSB_REG_RXFIFOSZ           0x63U /* 8-bit */
#define MUSB_REG_TXFIFOADD          0x64U /* 16-bit: FIFO RAM offset in 8-byte units */
#define MUSB_REG_RXFIFOADD          0x66U /* 16-bit: FIFO RAM offset in 8-byte units */
#define MUSB_REG_HWVERS             0x6CU /* 16-bit */
#define MUSB_REG_SWRST              0x74U /* 8-bit: MediaTek SW reset */

/* MediaTek MUSB extensions */
#define MUSB_REG_RXTOG              0x80U /* 16-bit */
#define MUSB_REG_RXTOGEN            0x82U /* 16-bit */
#define MUSB_REG_TXTOG              0x84U /* 16-bit */
#define MUSB_REG_TXTOGEN            0x86U /* 16-bit */
#define MTK_MUSB_L1INTS             0xA0U /* 32-bit: Level-1 IRQ status */
#define MTK_MUSB_L1INTM             0xA4U /* 32-bit: Level-1 IRQ mask */
#define MTK_MUSB_L1INTP             0xA8U /* 32-bit: Level-1 IRQ polarity */

/* MUSB_POWER bits */
#define MUSB_PWR_ENSUSPEND          0x01U
#define MUSB_PWR_SUSPENDM           0x02U
#define MUSB_PWR_RESUME             0x04U
#define MUSB_PWR_RESET              0x08U
#define MUSB_PWR_HSMODE             0x10U
#define MUSB_PWR_HSENAB             0x20U
#define MUSB_PWR_SOFTCONN           0x40U
#define MUSB_PWR_ISOUPDATE          0x80U

/* MUSB_INTRUSB bits */
#define MUSB_IUSB_SUSPEND           0x01U
#define MUSB_IUSB_RESUME            0x02U
#define MUSB_IUSB_RESET             0x04U
#define MUSB_IUSB_SOF               0x08U
#define MUSB_IUSB_CONNECT           0x10U
#define MUSB_IUSB_DISCONNECT        0x20U

/* MUSB_CSR0 bits (Peripheral mode) */
#define MUSB_CSR0_RXPKTRDY          0x0001U
#define MUSB_CSR0_TXPKTRDY          0x0002U
#define MUSB_CSR0_P_SENTSTALL       0x0004U
#define MUSB_CSR0_P_DATAEND         0x0008U
#define MUSB_CSR0_P_SETUPEND        0x0010U
#define MUSB_CSR0_P_SENDSTALL       0x0020U
#define MUSB_CSR0_P_SVDRXPKTRDY     0x0040U
#define MUSB_CSR0_P_SVDSETUPEND     0x0080U
#define MUSB_CSR0_FLUSHFIFO         0x0100U
#define MUSB_CSR0_P_WZC_BITS        (MUSB_CSR0_P_SENTSTALL)

/* MUSB_TXCSR bits (Peripheral mode) */
#define MUSB_TXCSR_TXPKTRDY         0x0001U
#define MUSB_TXCSR_FIFONOTEMPTY     0x0002U
#define MUSB_TXCSR_P_UNDERRUN       0x0004U
#define MUSB_TXCSR_FLUSHFIFO        0x0008U
#define MUSB_TXCSR_P_SENDSTALL      0x0010U
#define MUSB_TXCSR_P_SENTSTALL      0x0020U
#define MUSB_TXCSR_CLRDATATOG       0x0040U
#define MUSB_TXCSR_P_INCOMPTX       0x0080U
#define MUSB_TXCSR_DMAENAB          0x1000U /* ALWAYS 0 in PIO mode */
#define MUSB_TXCSR_MODE             0x2000U
#define MUSB_TXCSR_P_ISO            0x4000U
#define MUSB_TXCSR_AUTOSET          0x8000U
#define MUSB_TXCSR_P_WZC_BITS       (MUSB_TXCSR_P_INCOMPTX | MUSB_TXCSR_P_SENTSTALL | \
                                     MUSB_TXCSR_P_UNDERRUN | MUSB_TXCSR_FIFONOTEMPTY)

/* MUSB_RXCSR bits (Peripheral mode) */
#define MUSB_RXCSR_RXPKTRDY         0x0001U
#define MUSB_RXCSR_FIFOFULL         0x0002U
#define MUSB_RXCSR_P_OVERRUN        0x0004U
#define MUSB_RXCSR_FLUSHFIFO        0x0010U
#define MUSB_RXCSR_P_SENDSTALL      0x0020U
#define MUSB_RXCSR_P_SENTSTALL      0x0040U
#define MUSB_RXCSR_CLRDATATOG       0x0080U
#define MUSB_RXCSR_DMAENAB          0x2000U /* ALWAYS 0 in PIO mode */
#define MUSB_RXCSR_P_ISO            0x4000U
#define MUSB_RXCSR_AUTOCLEAR        0x8000U
#define MUSB_RXCSR_P_WZC_BITS       (MUSB_RXCSR_P_SENTSTALL | MUSB_RXCSR_P_OVERRUN | \
                                     MUSB_RXCSR_RXPKTRDY)

/* MUSB_SWRST bits */
#define MUSB_SWRST_DISUSBRESET      (1U << 0)
#define MUSB_SWRST_SWRST            (1U << 1)
#define MUSB_SWRST_FRC_VBUSVALID    (1U << 2)

/* MTK_MUSB_L1INTS bits */
#define MTK_MUSB_L1_TX_INT          (1U << 0)
#define MTK_MUSB_L1_RX_INT          (1U << 1)
#define MTK_MUSB_L1_USBCOM_INT      (1U << 2)
#define MTK_MUSB_L1_DMA_INT         (1U << 3)

/* ============================================================================
 * 4. Standard USB 2.0 Types & HakiOS Composite Endpoints
 * ============================================================================ */

#define MTK_USB_EP_MAX              8U   /* EP0..EP7 supported (we need EP0..EP3) */
#define MTK_USB_EP0_MAXPKT          64U
#define MTK_USB_HS_BULK_MAXPKT      512U
#define MTK_USB_ECM_NOTIFY_MAXPKT   16U
#define MTK_USB_ETH_FRAME_MAX       2048U

/* USB Endpoint Transfer Types (USB 2.0 Table 9-13) */
#define MTK_USB_XFER_CONTROL        0U
#define MTK_USB_XFER_ISOC           1U
#define MTK_USB_XFER_BULK           2U
#define MTK_USB_XFER_INT            3U

/* USB Speed values */
#define MTK_USB_SPEED_UNKNOWN       0U
#define MTK_USB_SPEED_FULL          1U
#define MTK_USB_SPEED_HIGH          2U

/* Standard USB 2.0 Requests */
#define MTK_USB_REQ_GET_STATUS          0x00U
#define MTK_USB_REQ_CLEAR_FEATURE       0x01U
#define MTK_USB_REQ_SET_FEATURE         0x03U
#define MTK_USB_REQ_SET_ADDRESS         0x05U
#define MTK_USB_REQ_GET_DESCRIPTOR      0x06U
#define MTK_USB_REQ_GET_CONFIGURATION   0x08U
#define MTK_USB_REQ_SET_CONFIGURATION   0x09U
#define MTK_USB_REQ_GET_INTERFACE       0x0AU
#define MTK_USB_REQ_SET_INTERFACE       0x0BU
#define MTK_USB_REQ_APPLE_MUX_MODE      0x52U /* Apple 05ac:12a8 vendor request */

/* Descriptor Types */
#define MTK_USB_DT_DEVICE               0x01U
#define MTK_USB_DT_CONFIG               0x02U
#define MTK_USB_DT_STRING               0x03U
#define MTK_USB_DT_INTERFACE            0x04U
#define MTK_USB_DT_ENDPOINT             0x05U
#define MTK_USB_DT_DEVICE_QUALIFIER     0x06U
#define MTK_USB_DT_CS_INTERFACE         0x24U

/* Apple 05ac:12a8 VID/PID + CDC-ECM + USBMux endpoints matching vayu_usbnet_{ecm,mux}.c */
#define MTK_USB_APPLE_VID               0x05ACU
#define MTK_USB_APPLE_PID               0x12A8U
#define MTK_USB_EP_NOTIFY_NUM           1U /* EP1 IN:  CDC-ECM notify (16B intr) */
#define MTK_USB_EP_ECM_NUM              2U /* EP2 OUT/IN: CDC-ECM bulk (512B) */
#define MTK_USB_EP_MUX_NUM              3U /* EP3 OUT/IN: Apple USBMux bulk (512B) */

struct mtk_usb_setup {
	uint8_t  bmRequestType;
	uint8_t  bRequest;
	uint16_t wValue;
	uint16_t wIndex;
	uint16_t wLength;
};

static inline void
mtk_usb_parse_setup(const uint8_t raw[8], struct mtk_usb_setup *out)
{
	out->bmRequestType = raw[0];
	out->bRequest      = raw[1];
	out->wValue        = (uint16_t)((uint16_t)raw[2] | ((uint16_t)raw[3] << 8));
	out->wIndex        = (uint16_t)((uint16_t)raw[4] | ((uint16_t)raw[5] << 8));
	out->wLength       = (uint16_t)((uint16_t)raw[6] | ((uint16_t)raw[7] << 8));
}

/* ============================================================================
 * 5. Controller-Agnostic MMIO Bus & UDC Vtable (struct mtk_udc_ops)
 * ============================================================================ */

struct mtk_udc;

/* MMIO transport abstraction (XNU volatile MMIO on device; register-bank sim on host) */
struct mtk_mmio_ops {
	uint32_t (*rd32)(void *ctx, uint32_t region, uint32_t offset);
	void     (*wr32)(void *ctx, uint32_t region, uint32_t offset, uint32_t val);
	uint16_t (*rd16)(void *ctx, uint32_t region, uint32_t offset);
	void     (*wr16)(void *ctx, uint32_t region, uint32_t offset, uint16_t val);
	uint8_t  (*rd8)(void *ctx, uint32_t region, uint32_t offset);
	void     (*wr8)(void *ctx, uint32_t region, uint32_t offset, uint8_t val);
	void     (*udelay)(void *ctx, uint32_t us);
};

/* MMIO regions */
#define MTK_MMIO_MAC                0U /* MTU3 ssusb_base (0x11270000) or MUSB base (0x11200000) */
#define MTK_MMIO_SIF                1U /* MTU3 ssusb_sif  (0x11280000) or MUSB sif  (0x11210000) */
#define MTK_MMIO_SIF2               2U /* MTU3 ssusb_sif2 (0x11290000, T-PHY) */

/* Upper-layer event callbacks (delivered by poll_events) */
struct mtk_udc_callbacks {
	void (*on_reset)(void *cb_ctx);
	void (*on_connect)(void *cb_ctx, uint8_t speed);
	void (*on_disconnect)(void *cb_ctx);
	void (*on_suspend)(void *cb_ctx);
	void (*on_resume)(void *cb_ctx);
	void (*on_setup)(void *cb_ctx, const uint8_t setup_bytes[8]);
	void (*on_ep0_in_done)(void *cb_ctx);
	void (*on_ep0_out_ready)(void *cb_ctx, uint16_t rx_count);
	void (*on_ep_tx_done)(void *cb_ctx, uint8_t ep_num);
	void (*on_ep_rx_ready)(void *cb_ctx, uint8_t ep_num, uint16_t rx_count);
};

/* Controller-agnostic UDC operations vtable */
struct mtk_udc_ops {
	const char *name;
	int  (*init)(struct mtk_udc *udc);
	int  (*pullup)(struct mtk_udc *udc, bool enable);
	int  (*set_addr)(struct mtk_udc *udc, uint8_t addr, bool after_status);
	int  (*ep_cfg)(struct mtk_udc *udc, uint8_t ep_num, bool is_in,
	               uint8_t xfer_type, uint16_t maxpkt, uint8_t binterval);
	int  (*ep_tx_pio)(struct mtk_udc *udc, uint8_t ep_num,
	                  const uint8_t *buf, uint32_t len, bool is_last);
	int  (*ep_rx_pio)(struct mtk_udc *udc, uint8_t ep_num,
	                  uint8_t *buf, uint32_t cap, uint32_t *out_len);
	int  (*ep_stall)(struct mtk_udc *udc, uint8_t ep_num, bool is_in, bool stall);
	int  (*poll_events)(struct mtk_udc *udc);
	int  (*soft_reset)(struct mtk_udc *udc);
};

struct mtk_udc_ep_state {
	bool     configured;
	bool     stalled;
	uint8_t  xfer_type;
	uint16_t maxpkt;
	uint16_t fifo_addr; /* MTU3: 16B units; MUSB: 8B units */
	uint8_t  fifo_sz_code;
};

/* EP0 hardware phase tracking (needed for MUSB deferred SET_ADDRESS & MTU3 DPHTX) */
enum mtk_ep0_hw_phase {
	MTK_EP0_HW_IDLE = 0,
	MTK_EP0_HW_SETUP_NO_DATA,
	MTK_EP0_HW_DATA_IN,
	MTK_EP0_HW_DATA_OUT,
	MTK_EP0_HW_STATUS_IN,
	MTK_EP0_HW_STATUS_OUT
};

struct mtk_udc {
	enum mtk_usb_mode        mode;
	enum mtk_usb_ctrl_kind   ctrl_kind;
	bool                     hw_write_armed; /* ONLY true when mode != OFF && !readonly */
	bool                     readonly_probe;
	bool                     initialized;
	bool                     pullup_on;
	uint8_t                  speed;
	uint8_t                  dev_addr;
	uint8_t                  pending_addr;
	bool                     addr_pending;   /* MUSB post-status-stage SET_ADDRESS latch */
	enum mtk_ep0_hw_phase    ep0_phase;

	/* Dynamic FIFO allocators (reset on init / soft_reset / bus reset) */
	uint32_t                 tx_fifo_next;   /* bytes */
	uint32_t                 rx_fifo_next;   /* bytes */

	struct mtk_udc_ep_state  tx_ep[MTK_USB_EP_MAX];
	struct mtk_udc_ep_state  rx_ep[MTK_USB_EP_MAX];

	/* Hardware capabilities / telemetry */
	uint32_t                 hw_id;
	uint32_t                 cap_epinfo;
	uint32_t                 mmio_write_count;
	uint32_t                 mmio_blocked_writes;
	uint64_t                 events_polled;

	const struct mtk_udc_ops *ops;
	const struct mtk_mmio_ops *mmio;
	void                     *mmio_ctx;
	const struct mtk_udc_callbacks *cb;
	void                     *cb_ctx;
};

/* --- Safe Boot-Arg-Gated MMIO Accessors --- */
static inline uint32_t
mtk_udc_rd32(struct mtk_udc *udc, uint32_t region, uint32_t off)
{
	if (udc == NULL || udc->mmio == NULL || udc->mmio->rd32 == NULL) {
		return 0U;
	}
	return udc->mmio->rd32(udc->mmio_ctx, region, off);
}

static inline void
mtk_udc_wr32(struct mtk_udc *udc, uint32_t region, uint32_t off, uint32_t val)
{
	if (udc == NULL || udc->mmio == NULL || udc->mmio->wr32 == NULL) {
		return;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return;
	}
	udc->mmio_write_count++;
	udc->mmio->wr32(udc->mmio_ctx, region, off, val);
}

static inline uint16_t
mtk_udc_rd16(struct mtk_udc *udc, uint32_t region, uint32_t off)
{
	if (udc == NULL || udc->mmio == NULL || udc->mmio->rd16 == NULL) {
		return 0U;
	}
	return udc->mmio->rd16(udc->mmio_ctx, region, off);
}

static inline void
mtk_udc_wr16(struct mtk_udc *udc, uint32_t region, uint32_t off, uint16_t val)
{
	if (udc == NULL || udc->mmio == NULL || udc->mmio->wr16 == NULL) {
		return;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return;
	}
	udc->mmio_write_count++;
	udc->mmio->wr16(udc->mmio_ctx, region, off, val);
}

static inline uint8_t
mtk_udc_rd8(struct mtk_udc *udc, uint32_t region, uint32_t off)
{
	if (udc == NULL || udc->mmio == NULL || udc->mmio->rd8 == NULL) {
		return 0U;
	}
	return udc->mmio->rd8(udc->mmio_ctx, region, off);
}

static inline void
mtk_udc_wr8(struct mtk_udc *udc, uint32_t region, uint32_t off, uint8_t val)
{
	if (udc == NULL || udc->mmio == NULL || udc->mmio->wr8 == NULL) {
		return;
	}
	if (!udc->hw_write_armed || udc->mode == MTK_USB_MODE_OFF || udc->readonly_probe) {
		udc->mmio_blocked_writes++;
		return;
	}
	udc->mmio_write_count++;
	udc->mmio->wr8(udc->mmio_ctx, region, off, val);
}

static inline void
mtk_udc_udelay(struct mtk_udc *udc, uint32_t us)
{
	if (udc != NULL && udc->mmio != NULL && udc->mmio->udelay != NULL) {
		udc->mmio->udelay(udc->mmio_ctx, us);
	}
}

/* Arm UDC strictly according to meizu_usb=0|1|2 boot-arg */
static inline void
mtk_udc_bind(struct mtk_udc *udc, enum mtk_usb_mode mode, bool force_musb, bool readonly_probe,
             const struct mtk_mmio_ops *mmio, void *mmio_ctx,
             const struct mtk_udc_callbacks *cb, void *cb_ctx,
             const struct mtk_udc_ops *mtu3_ops, const struct mtk_udc_ops *musb_ops)
{
	uint8_t *raw = (uint8_t *)udc;
	for (size_t i = 0; i < sizeof(*udc); i++) {
		raw[i] = 0U;
	}
	udc->mode = mode;
	udc->readonly_probe = readonly_probe;
	udc->mmio = mmio;
	udc->mmio_ctx = mmio_ctx;
	udc->cb = cb;
	udc->cb_ctx = cb_ctx;

	if (mode == MTK_USB_MODE_OFF) {
		udc->ctrl_kind = MTK_USB_CTRL_NONE;
		udc->ops = NULL;
		udc->hw_write_armed = false;
		return;
	}
	if (mode == MTK_USB_MODE_PRO7_MTU3) {
		udc->ctrl_kind = MTK_USB_CTRL_MTU3;
		udc->ops = mtu3_ops;
	} else {
		/* MTK_USB_MODE_MX6: stock DTB uses usb3@11270000 (MTU3); force_musb selects MUSB @ 0x11200000 */
		udc->ctrl_kind = force_musb ? MTK_USB_CTRL_MUSB : MTK_USB_CTRL_MTU3;
		udc->ops = force_musb ? musb_ops : mtu3_ops;
	}
	udc->hw_write_armed = !readonly_probe;
}

/* Exported controller vtables (defined in mtk_mtu3.c and mtk_musb.c) */
extern const struct mtk_udc_ops mtk_mtu3_udc_ops;
extern const struct mtk_udc_ops mtk_musb_udc_ops;

/* Helper: acknowledge EP0 zero-data status stage (MUSB/MTU3-specific CSR0/EP0CSR) */
int mtk_mtu3_ep0_status_ack(struct mtk_udc *udc);
int mtk_musb_ep0_status_ack(struct mtk_udc *udc);

/* ============================================================================
 * 6. USB 2.0 HS Composite Enumeration Engine (CDC-ECM + 05ac:12a8 USBMux)
 *
 * Pure freestanding C11 state machine usable both standalone (for verification
 * and bring-up) and alongside the TRB-to-PIO bridge for vayu_usbnet_{ecm,mux}.
 * ============================================================================ */

#define MTK_ENUM_EP0_BUF_MAX        256U

struct mtk_usb_enum_state {
	struct mtk_udc *udc;
	bool            apple_vid;       /* 05ac:12a8 Apple VID/PID + 40-char UDID */
	bool            mux_enabled;     /* Interface 2 (ff/fe/02, EP3 OUT/IN) */
	uint8_t         configuration;   /* 0 or 1 */
	uint8_t         ecm_alt;         /* Interface 1 alt setting: 0 or 1 */
	uint8_t         mux_alt;         /* Interface 2 alt setting: 0 */
	uint8_t         dev_addr;
	bool            configured;
	bool            ep0_tx_active;
	uint8_t         ep0_buf[MTK_ENUM_EP0_BUF_MAX];
	uint32_t        ep0_tx_len;
	uint32_t        ep0_tx_pos;
	bool            ep0_tx_zlp;      /* send trailing ZLP if total_len < wLength && % 64 == 0 */
	uint32_t        reset_count;
	uint32_t        setup_count;
	uint32_t        stall_count;
	uint32_t        apple_req52_count;
	uint8_t         mac_addr[6];
	char            udid[41];
};

static inline void
mtk_usb_enum_init(struct mtk_usb_enum_state *st, struct mtk_udc *udc,
                  bool apple_vid, bool mux_enabled)
{
	static const uint8_t default_mac[6] = { 0x02U, 0xA0U, 0xB0U, 0xC0U, 0xD0U, 0x01U };
	static const char default_udid[41]  = "00008020001a2b3c4d5e6f708192a3b4c5d6e7f8";
	uint8_t *raw = (uint8_t *)st;

	for (size_t i = 0; i < sizeof(*st); i++) {
		raw[i] = 0U;
	}
	st->udc = udc;
	st->apple_vid = apple_vid;
	st->mux_enabled = mux_enabled;
	for (size_t i = 0; i < 6U; i++) {
		st->mac_addr[i] = default_mac[i];
	}
	for (size_t i = 0; i < 41U; i++) {
		st->udid[i] = default_udid[i];
	}
}

/* Build 18-byte USB 2.0 Device Descriptor */
static inline uint32_t
mtk_usb_build_device_desc(const struct mtk_usb_enum_state *st, uint8_t *out, uint32_t cap)
{
	if (cap < 18U) {
		return 0U;
	}
	uint16_t vid = st->apple_vid ? MTK_USB_APPLE_VID : 0x0525U; /* Apple or Netchip CDC */
	uint16_t pid = st->apple_vid ? MTK_USB_APPLE_PID : 0xA4A1U;

	out[0]  = 18U;
	out[1]  = MTK_USB_DT_DEVICE;
	out[2]  = 0x00U; out[3]  = 0x02U; /* bcdUSB = 2.00 */
	out[4]  = st->apple_vid ? 0x00U : 0x02U; /* per-interface class for composite 05ac:12a8 */
	out[5]  = 0x00U;
	out[6]  = 0x00U;
	out[7]  = MTK_USB_EP0_MAXPKT;
	out[8]  = (uint8_t)(vid & 0xFFU);
	out[9]  = (uint8_t)(vid >> 8);
	out[10] = (uint8_t)(pid & 0xFFU);
	out[11] = (uint8_t)(pid >> 8);
	out[12] = 0x01U; out[13] = 0x01U; /* bcdDevice 1.01 */
	out[14] = 1U; /* iManufacturer */
	out[15] = 2U; /* iProduct */
	out[16] = 3U; /* iSerialNumber */
	out[17] = 1U; /* bNumConfigurations */
	return 18U;
}

/* Build Composite Configuration Descriptor:
 *   IF0: CDC-ECM Control + Header/Union/Ethernet functional descs + EP1 IN (16B intr)
 *   IF1 alt 0: CDC-ECM Data (0 endpoints)
 *   IF1 alt 1: CDC-ECM Data (EP2 OUT 512B bulk, EP2 IN 512B bulk)
 *   IF2 alt 0 (if mux_enabled): Apple USBMux ff/fe/02 (EP3 OUT 512B bulk, EP3 IN 512B bulk)
 * Total length = 80 bytes (ECM only) or 103 bytes (ECM + 05ac:12a8 USBMux) -> exercises 64B EP0 split! */
static inline uint32_t
mtk_usb_build_config_desc(const struct mtk_usb_enum_state *st, uint8_t *out, uint32_t cap)
{
	static const uint8_t ecm_cfg[80] = {
		/* Configuration Descriptor (9) */
		9U, MTK_USB_DT_CONFIG, 80U, 0U, 2U, 1U, 0U, 0xC0U, 250U,
		/* Interface 0: CDC-ECM Control (9) */
		9U, MTK_USB_DT_INTERFACE, 0U, 0U, 1U, 0x02U, 0x06U, 0x00U, 0U,
		/* CDC Header Functional Descriptor (5) */
		5U, MTK_USB_DT_CS_INTERFACE, 0x00U, 0x10U, 0x01U,
		/* CDC Union Functional Descriptor (5) */
		5U, MTK_USB_DT_CS_INTERFACE, 0x06U, 0U, 1U,
		/* CDC Ethernet Networking Functional Descriptor (13) */
		13U, MTK_USB_DT_CS_INTERFACE, 0x0FU, 4U, 0U, 0U, 0U, 0U,
		0xEAU, 0x05U, /* wMaxSegmentSize = 1514 */
		0U, 0U, 0U,
		/* EP1 IN Interrupt (7) */
		7U, MTK_USB_DT_ENDPOINT, 0x81U, MTK_USB_XFER_INT, 16U, 0U, 9U,
		/* Interface 1 Alt 0: CDC-ECM Data idle (9) */
		9U, MTK_USB_DT_INTERFACE, 1U, 0U, 0U, 0x0AU, 0x00U, 0x00U, 0U,
		/* Interface 1 Alt 1: CDC-ECM Data active (9) */
		9U, MTK_USB_DT_INTERFACE, 1U, 1U, 2U, 0x0AU, 0x00U, 0x00U, 0U,
		/* EP2 OUT Bulk 512 (7) */
		7U, MTK_USB_DT_ENDPOINT, 0x02U, MTK_USB_XFER_BULK, 0x00U, 0x02U, 0U,
		/* EP2 IN Bulk 512 (7) */
		7U, MTK_USB_DT_ENDPOINT, 0x82U, MTK_USB_XFER_BULK, 0x00U, 0x02U, 0U
	};
	static const uint8_t mux_iface[23] = {
		/* Interface 2 Alt 0: Apple USBMux ff/fe/02 (9) */
		9U, MTK_USB_DT_INTERFACE, 2U, 0U, 2U, 0xFFU, 0xFEU, 0x02U, 0U,
		/* EP3 OUT Bulk 512 (7) */
		7U, MTK_USB_DT_ENDPOINT, 0x03U, MTK_USB_XFER_BULK, 0x00U, 0x02U, 0U,
		/* EP3 IN Bulk 512 (7) */
		7U, MTK_USB_DT_ENDPOINT, 0x83U, MTK_USB_XFER_BULK, 0x00U, 0x02U, 0U
	};
	uint32_t total = st->mux_enabled ? 103U : 80U;
	if (cap < total) {
		return 0U;
	}
	for (uint32_t i = 0; i < 80U; i++) {
		out[i] = ecm_cfg[i];
	}
	if (st->mux_enabled) {
		for (uint32_t i = 0; i < 23U; i++) {
			out[80U + i] = mux_iface[i];
		}
		out[2] = (uint8_t)(total & 0xFFU);
		out[3] = (uint8_t)(total >> 8);
		out[4] = 3U; /* bNumInterfaces = 3 */
	}
	return total;
}

static inline uint32_t
mtk_usb_build_string_desc(const struct mtk_usb_enum_state *st, uint8_t index,
                          uint8_t *out, uint32_t cap)
{
	if (index == 0U) {
		if (cap < 4U) {
			return 0U;
		}
		out[0] = 4U; out[1] = MTK_USB_DT_STRING; out[2] = 0x09U; out[3] = 0x04U;
		return 4U;
	}
	const char *str = NULL;
	char mac_hex[13];
	if (index == 1U) {
		str = st->apple_vid ? "Apple Inc." : "HakiOS";
	} else if (index == 2U) {
		str = st->apple_vid ? "iPhone" : "HakiOS Meizu USBNet";
	} else if (index == 3U) {
		str = st->udid;
	} else if (index == 4U) {
		static const char hex[] = "0123456789ABCDEF";
		for (uint32_t i = 0; i < 6U; i++) {
			mac_hex[i * 2U]      = hex[(st->mac_addr[i] >> 4) & 0xFU];
			mac_hex[i * 2U + 1U] = hex[st->mac_addr[i] & 0xFU];
		}
		mac_hex[12] = '\0';
		str = mac_hex;
	} else {
		return 0U;
	}

	uint32_t slen = 0U;
	while (str[slen] != '\0') {
		slen++;
	}
	uint32_t total = 2U + slen * 2U;
	if (total > cap || total > 254U) {
		return 0U;
	}
	out[0] = (uint8_t)total;
	out[1] = MTK_USB_DT_STRING;
	for (uint32_t i = 0; i < slen; i++) {
		out[2U + i * 2U]      = (uint8_t)str[i];
		out[2U + i * 2U + 1U] = 0U;
	}
	return total;
}

static inline void
mtk_usb_enum_ep0_kick_next(struct mtk_usb_enum_state *st)
{
	if (!st->ep0_tx_active || st->udc == NULL || st->udc->ops == NULL) {
		return;
	}
	uint32_t rem = st->ep0_tx_len - st->ep0_tx_pos;
	if (rem == 0U && st->ep0_tx_zlp) {
		st->ep0_tx_zlp = false;
		st->ep0_tx_active = false;
		(void)st->udc->ops->ep_tx_pio(st->udc, 0U, st->ep0_buf, 0U, true);
		return;
	}
	uint32_t chunk = rem > MTK_USB_EP0_MAXPKT ? MTK_USB_EP0_MAXPKT : rem;
	bool is_last = (st->ep0_tx_pos + chunk >= st->ep0_tx_len) && !st->ep0_tx_zlp;
	(void)st->udc->ops->ep_tx_pio(st->udc, 0U, st->ep0_buf + st->ep0_tx_pos, chunk, is_last);
	st->ep0_tx_pos += chunk;
	if (is_last) {
		st->ep0_tx_active = false;
	}
}

static inline void
mtk_usb_enum_ep0_send(struct mtk_usb_enum_state *st, uint32_t data_len, uint16_t wLength)
{
	uint32_t send_len = data_len < (uint32_t)wLength ? data_len : (uint32_t)wLength;
	st->ep0_tx_len = send_len;
	st->ep0_tx_pos = 0U;
	st->ep0_tx_zlp = (send_len < (uint32_t)wLength) && (send_len > 0U) &&
	                 ((send_len % MTK_USB_EP0_MAXPKT) == 0U);
	st->ep0_tx_active = true;
	mtk_usb_enum_ep0_kick_next(st);
}

static inline void
mtk_usb_enum_ep0_status_ok(struct mtk_usb_enum_state *st)
{
	if (st->udc == NULL) {
		return;
	}
	if (st->udc->ctrl_kind == MTK_USB_CTRL_MTU3) {
		(void)mtk_mtu3_ep0_status_ack(st->udc);
	} else if (st->udc->ctrl_kind == MTK_USB_CTRL_MUSB) {
		(void)mtk_musb_ep0_status_ack(st->udc);
	}
}

static inline void
mtk_usb_enum_on_reset(struct mtk_usb_enum_state *st)
{
	st->configuration = 0U;
	st->ecm_alt = 0U;
	st->mux_alt = 0U;
	st->dev_addr = 0U;
	st->configured = false;
	st->ep0_tx_active = false;
	st->ep0_tx_len = 0U;
	st->ep0_tx_pos = 0U;
	st->ep0_tx_zlp = false;
	st->reset_count++;
	if (st->udc != NULL && st->udc->ops != NULL) {
		(void)st->udc->ops->set_addr(st->udc, 0U, false);
	}
}

static inline void
mtk_usb_enum_on_setup(struct mtk_usb_enum_state *st, const uint8_t raw_setup[8])
{
	struct mtk_usb_setup req;
	mtk_usb_parse_setup(raw_setup, &req);
	st->setup_count++;
	st->ep0_tx_active = false;

	if (st->udc == NULL || st->udc->ops == NULL) {
		return;
	}

	/* Apple vendor request bRequest=0x52 (05ac:12a8 mode query/ack) */
	if ((req.bmRequestType & 0x60U) == 0x40U && req.bRequest == MTK_USB_REQ_APPLE_MUX_MODE) {
		st->apple_req52_count++;
		if ((req.bmRequestType & 0x80U) != 0U && req.wLength > 0U) {
			st->ep0_buf[0] = 0x01U;
			mtk_usb_enum_ep0_send(st, 1U, req.wLength);
		} else {
			mtk_usb_enum_ep0_status_ok(st);
		}
		return;
	}

	/* Standard Device / Interface / Endpoint requests */
	if (req.bmRequestType == 0x80U && req.bRequest == MTK_USB_REQ_GET_DESCRIPTOR) {
		uint8_t dtype = (uint8_t)(req.wValue >> 8);
		uint8_t dindex = (uint8_t)(req.wValue & 0xFFU);
		uint32_t len = 0U;

		if (dtype == MTK_USB_DT_DEVICE) {
			len = mtk_usb_build_device_desc(st, st->ep0_buf, sizeof(st->ep0_buf));
		} else if (dtype == MTK_USB_DT_CONFIG) {
			len = mtk_usb_build_config_desc(st, st->ep0_buf, sizeof(st->ep0_buf));
		} else if (dtype == MTK_USB_DT_STRING) {
			len = mtk_usb_build_string_desc(st, dindex, st->ep0_buf, sizeof(st->ep0_buf));
		} else if (dtype == MTK_USB_DT_DEVICE_QUALIFIER) {
			st->ep0_buf[0] = 10U; st->ep0_buf[1] = MTK_USB_DT_DEVICE_QUALIFIER;
			st->ep0_buf[2] = 0x00U; st->ep0_buf[3] = 0x02U;
			st->ep0_buf[4] = 0x00U; st->ep0_buf[5] = 0x00U; st->ep0_buf[6] = 0x00U;
			st->ep0_buf[7] = MTK_USB_EP0_MAXPKT; st->ep0_buf[8] = 1U; st->ep0_buf[9] = 0U;
			len = 10U;
		}
		if (len > 0U) {
			mtk_usb_enum_ep0_send(st, len, req.wLength);
		} else {
			st->stall_count++;
			(void)st->udc->ops->ep_stall(st->udc, 0U, false, true);
		}
		return;
	}

	if (req.bmRequestType == 0x00U && req.bRequest == MTK_USB_REQ_SET_ADDRESS) {
		uint8_t addr = (uint8_t)(req.wValue & 0x7FU);
		st->dev_addr = addr;
		/* CRITICAL: pass after_status=true so MUSB latches pending_addr and writes
		 * MUSB_FADDR ONLY after the EP0 ZLP status stage completes! */
		(void)st->udc->ops->set_addr(st->udc, addr, true);
		mtk_usb_enum_ep0_status_ok(st);
		return;
	}

	if (req.bmRequestType == 0x00U && req.bRequest == MTK_USB_REQ_SET_CONFIGURATION) {
		uint8_t cfg = (uint8_t)(req.wValue & 0xFFU);
		if (cfg > 1U) {
			st->stall_count++;
			(void)st->udc->ops->ep_stall(st->udc, 0U, false, true);
			return;
		}
		st->configuration = cfg;
		st->ecm_alt = 0U;
		st->mux_alt = 0U;
		st->configured = (cfg == 1U);
		if (cfg == 1U) {
			(void)st->udc->ops->ep_cfg(st->udc, MTK_USB_EP_NOTIFY_NUM, true,
			                           MTK_USB_XFER_INT, MTK_USB_ECM_NOTIFY_MAXPKT, 9U);
			(void)st->udc->ops->ep_cfg(st->udc, MTK_USB_EP_ECM_NUM, false,
			                           MTK_USB_XFER_BULK, MTK_USB_HS_BULK_MAXPKT, 0U);
			(void)st->udc->ops->ep_cfg(st->udc, MTK_USB_EP_ECM_NUM, true,
			                           MTK_USB_XFER_BULK, MTK_USB_HS_BULK_MAXPKT, 0U);
			if (st->mux_enabled) {
				(void)st->udc->ops->ep_cfg(st->udc, MTK_USB_EP_MUX_NUM, false,
				                           MTK_USB_XFER_BULK, MTK_USB_HS_BULK_MAXPKT, 0U);
				(void)st->udc->ops->ep_cfg(st->udc, MTK_USB_EP_MUX_NUM, true,
				                           MTK_USB_XFER_BULK, MTK_USB_HS_BULK_MAXPKT, 0U);
			}
		}
		mtk_usb_enum_ep0_status_ok(st);
		return;
	}

	if (req.bmRequestType == 0x80U && req.bRequest == MTK_USB_REQ_GET_CONFIGURATION) {
		st->ep0_buf[0] = st->configuration;
		mtk_usb_enum_ep0_send(st, 1U, req.wLength);
		return;
	}

	if (req.bmRequestType == 0x01U && req.bRequest == MTK_USB_REQ_SET_INTERFACE) {
		if (req.wIndex == 1U && req.wValue <= 1U) {
			st->ecm_alt = (uint8_t)req.wValue;
			mtk_usb_enum_ep0_status_ok(st);
		} else if (req.wIndex == 0U && req.wValue == 0U) {
			mtk_usb_enum_ep0_status_ok(st);
		} else if (req.wIndex == 2U && req.wValue == 0U && st->mux_enabled) {
			st->mux_alt = 0U;
			mtk_usb_enum_ep0_status_ok(st);
		} else {
			st->stall_count++;
			(void)st->udc->ops->ep_stall(st->udc, 0U, false, true);
		}
		return;
	}

	if (req.bmRequestType == 0x81U && req.bRequest == MTK_USB_REQ_GET_INTERFACE) {
		if (req.wIndex == 1U) {
			st->ep0_buf[0] = st->ecm_alt;
		} else if (req.wIndex == 0U || (req.wIndex == 2U && st->mux_enabled)) {
			st->ep0_buf[0] = 0U;
		} else {
			st->stall_count++;
			(void)st->udc->ops->ep_stall(st->udc, 0U, false, true);
			return;
		}
		mtk_usb_enum_ep0_send(st, 1U, req.wLength);
		return;
	}

	if (req.bRequest == MTK_USB_REQ_GET_STATUS && (req.bmRequestType & 0x80U) != 0U) {
		uint16_t status = 0U;
		if (req.bmRequestType == 0x80U) {
			status = 0x0001U; /* Self-powered */
		} else if (req.bmRequestType == 0x82U) {
			uint8_t ep = (uint8_t)(req.wIndex & 0x0FU);
			bool is_in = (req.wIndex & 0x80U) != 0U;
			if (ep < MTK_USB_EP_MAX) {
				status = (is_in ? st->udc->tx_ep[ep].stalled : st->udc->rx_ep[ep].stalled) ? 1U : 0U;
			}
		}
		st->ep0_buf[0] = (uint8_t)(status & 0xFFU);
		st->ep0_buf[1] = (uint8_t)(status >> 8);
		mtk_usb_enum_ep0_send(st, 2U, req.wLength);
		return;
	}

	if (req.bmRequestType == 0x02U &&
	    (req.bRequest == MTK_USB_REQ_SET_FEATURE || req.bRequest == MTK_USB_REQ_CLEAR_FEATURE) &&
	    req.wValue == 0U /* ENDPOINT_HALT */) {
		uint8_t ep = (uint8_t)(req.wIndex & 0x0FU);
		bool is_in = (req.wIndex & 0x80U) != 0U;
		if (ep > 0U && ep < MTK_USB_EP_MAX) {
			bool halt = (req.bRequest == MTK_USB_REQ_SET_FEATURE);
			(void)st->udc->ops->ep_stall(st->udc, ep, is_in, halt);
			mtk_usb_enum_ep0_status_ok(st);
			return;
		}
	}

	/* CDC-ECM SET_ETHERNET_PACKET_FILTER (0x21, 0x43) */
	if (req.bmRequestType == 0x21U && req.bRequest == 0x43U) {
		mtk_usb_enum_ep0_status_ok(st);
		return;
	}

	/* Unhandled request -> STALL EP0 */
	st->stall_count++;
	(void)st->udc->ops->ep_stall(st->udc, 0U, false, true);
}

/* ============================================================================
 * 7. Multi-Packet Bulk TX/RX Framing Helper (512B HS Chunking + ZLP)
 * ============================================================================ */

struct mtk_bulk_tx_xfer {
	const uint8_t *buf;
	uint32_t       len;
	uint32_t       pos;
	uint16_t       maxpkt;
	bool           need_zlp;
	bool           active;
};

static inline void
mtk_bulk_tx_start(struct mtk_bulk_tx_xfer *x, const uint8_t *buf, uint32_t len,
                  uint16_t maxpkt, bool send_zlp_on_multiple)
{
	x->buf = buf;
	x->len = len;
	x->pos = 0U;
	x->maxpkt = maxpkt == 0U ? MTK_USB_HS_BULK_MAXPKT : maxpkt;
	x->need_zlp = send_zlp_on_multiple && (len > 0U) && ((len % x->maxpkt) == 0U);
	x->active = true;
}

/* Push next <= maxpkt chunk to PIO FIFO. Returns 1 if transfer completed, 0 if more chunks remain, <0 on error. */
static inline int
mtk_bulk_tx_step(struct mtk_udc *udc, uint8_t ep_num, struct mtk_bulk_tx_xfer *x)
{
	if (!x->active || udc == NULL || udc->ops == NULL) {
		return 1;
	}
	uint32_t rem = x->len - x->pos;
	if (rem == 0U) {
		if (x->need_zlp) {
			x->need_zlp = false;
			int rc = udc->ops->ep_tx_pio(udc, ep_num, x->buf, 0U, true);
			if (rc < 0) {
				return rc;
			}
			x->active = false;
			return 1;
		}
		x->active = false;
		return 1;
	}
	uint32_t chunk = rem > x->maxpkt ? x->maxpkt : rem;
	bool is_last = (x->pos + chunk >= x->len) && !x->need_zlp;
	int rc = udc->ops->ep_tx_pio(udc, ep_num, x->buf + x->pos, chunk, is_last);
	if (rc < 0) {
		return rc;
	}
	x->pos += chunk;
	if (is_last) {
		x->active = false;
		return 1;
	}
	return 0;
}

struct mtk_bulk_rx_accum {
	uint8_t  *buf;
	uint32_t  cap;
	uint32_t  pos;
	uint16_t  maxpkt;
};

static inline void
mtk_bulk_rx_reset(struct mtk_bulk_rx_accum *a, uint8_t *buf, uint32_t cap, uint16_t maxpkt)
{
	a->buf = buf;
	a->cap = cap;
	a->pos = 0U;
	a->maxpkt = maxpkt == 0U ? MTK_USB_HS_BULK_MAXPKT : maxpkt;
}

/* Pull one USB packet from PIO FIFO into accumulator.
 * Returns 1 when a complete frame/message arrived (short packet, ZLP, or buffer full),
 * 0 if more 512B chunks are expected, <0 on error. */
static inline int
mtk_bulk_rx_step(struct mtk_udc *udc, uint8_t ep_num, struct mtk_bulk_rx_accum *a,
                 uint32_t *out_frame_len)
{
	uint32_t got = 0U;
	if (udc == NULL || udc->ops == NULL || a->buf == NULL) {
		return -1;
	}
	uint32_t space = a->cap > a->pos ? (a->cap - a->pos) : 0U;
	int rc = udc->ops->ep_rx_pio(udc, ep_num, a->buf + a->pos, space, &got);
	if (rc < 0) {
		return rc;
	}
	a->pos += got;
	if (got < (uint32_t)a->maxpkt || a->pos >= a->cap) {
		if (out_frame_len != NULL) {
			*out_frame_len = a->pos;
		}
		return 1;
	}
	return 0;
}

/* ============================================================================
 * 8. Software TRB-to-PIO Bridge Interface (Plugs into vayu_usbnet_{ecm,mux}.c)
 *
 * Exact constants matching bsd/sys/vayu_usbnet.h so zero lines of the 5,175-LOC
 * upper stack (CDC-ECM en2 5140/5141/5143 + 05ac:12a8 USBMux/AFC) are duplicated.
 * ============================================================================ */

#define MTK_VAYU_DCFG               0xC700U
#define MTK_VAYU_DALEPENA           0xC720U
#define MTK_VAYU_DCFG_DEVADDR       (0x7FU << 3)
#define MTK_VAYU_DCFG_SPEED_HS      0U
#define MTK_VAYU_DCFG_SPEED_FS      1U

#define MTK_VAYU_TRB_HWO            (1U << 0)
#define MTK_VAYU_TRB_LST            (1U << 1)
#define MTK_VAYU_TRB_TYPE_MASK      (0x3FU << 4)
#define MTK_VAYU_TRB_TYPE_GET(c)    (((c) >> 4) & 0x3FU)
#define MTK_VAYU_TRBCTL_NORMAL      1U
#define MTK_VAYU_TRBCTL_CTRL_SETUP  2U
#define MTK_VAYU_TRBCTL_CTRL_STAT2  3U
#define MTK_VAYU_TRBCTL_CTRL_STAT3  4U
#define MTK_VAYU_TRBCTL_CTRL_DATA   5U
#define MTK_VAYU_TRBCTL_LINK        8U

#define MTK_VAYU_DEPCMD_CMD_MASK    0xFFU
#define MTK_VAYU_DEPCMD_SETEPCONFIG 0x01U
#define MTK_VAYU_DEPCMD_SETXFRRSC   0x02U
#define MTK_VAYU_DEPCMD_SETSTALL    0x04U
#define MTK_VAYU_DEPCMD_CLEARSTALL  0x05U
#define MTK_VAYU_DEPCMD_STARTXFER   0x06U
#define MTK_VAYU_DEPCMD_UPDATEXFER  0x07U
#define MTK_VAYU_DEPCMD_ENDXFER     0x08U
#define MTK_VAYU_DEPCMD_DEPSTARTCFG 0x09U

#define MTK_VAYU_DEPEVT_XFERCOMPLETE    1U
#define MTK_VAYU_DEPEVT_XFERINPROGRESS  2U
#define MTK_VAYU_DEPEVT_XFERNOTREADY    3U

#define MTK_VAYU_EP_EP0OUT          0U
#define MTK_VAYU_EP_EP0IN           1U
#define MTK_VAYU_EP_NOTIFY          3U /* EP1 IN */
#define MTK_VAYU_EP_OUT             4U /* EP2 OUT */
#define MTK_VAYU_EP_IN              5U /* EP2 IN */
#define MTK_VAYU_EP_MUX_OUT         6U /* EP3 OUT */
#define MTK_VAYU_EP_MUX_IN          7U /* EP3 IN */
#define MTK_VAYU_PHYS_MAX           10U

#define MTK_VAYU_DMA_EP0_SETUP      0x1040U
#define MTK_VAYU_DMA_SIZE           0x2C000U

struct mtk_vayu_trb {
	uint32_t bpl;
	uint32_t bph;
	uint32_t size;
	uint32_t ctrl;
};

/* Upper-stack upcall table (bound to vayu_usbnet_ecm_* in XNU, or mock in host tests) */
struct mtk_bridge_upper_ops {
	void (*ecm_connect)(void *ctx);
	void (*ecm_reset)(void *ctx);
	void (*ecm_disconnect)(void *ctx);
	void (*ecm_link)(void *ctx, uint32_t state);
	void (*ecm_ep_event)(void *ctx, unsigned int phys, uint32_t event,
	                     uint32_t status, uint32_t param);
	void (*ecm_tick)(void *ctx);
};

struct mtk_bridge_ep_ring {
	bool                     running;
	uint32_t                 cur_trb_off;
	uint32_t                 rsc;
	uint16_t                 maxpkt;
	struct mtk_bulk_tx_xfer  tx_state;
	struct mtk_bulk_rx_accum rx_state;
};

struct mtk_usbnet_bridge {
	struct mtk_udc                    udc;
	const struct mtk_bridge_upper_ops *upper;
	void                              *upper_ctx;
	uint8_t                           *dma_arena;      /* MTK_VAYU_DMA_SIZE bytes of normal RAM */
	uint32_t                           dma_size;
	uint32_t                           virt_dcfg;
	uint32_t                           virt_dalepena;
	bool                               setup_armed;
	bool                               ep0_setup_pending;
	uint8_t                            ep0_setup_latch[8];
	uint32_t                           ep0_tx_trb_off;
	uint32_t                           ep0_tx_pos;
	uint32_t                           ep0_tx_len;
	bool                               ep0_tx_active;
	bool                               ep0_rx_active;
	uint32_t                           ep0_rx_trb_off;
	uint32_t                           ep0_rx_pos;
	uint32_t                           ep0_rx_cap;
	bool                               ep0_status_pending;
	uint8_t                            ep0_status_phys;
	struct mtk_bridge_ep_ring          rings[MTK_VAYU_PHYS_MAX];
	uint64_t                           events_delivered;
};

/* Bridge API (implemented in mtk_usbnet_bridge.c) */
int      mtk_bridge_init(struct mtk_usbnet_bridge *br, enum mtk_usb_mode mode,
                         bool force_musb, bool readonly_probe,
                         const struct mtk_mmio_ops *mmio, void *mmio_ctx,
                         const struct mtk_bridge_upper_ops *upper, void *upper_ctx,
                         uint8_t *dma_arena, uint32_t dma_size);
int      mtk_bridge_start(struct mtk_usbnet_bridge *br);
void     mtk_bridge_quiesce(struct mtk_usbnet_bridge *br);
int      mtk_bridge_poll(struct mtk_usbnet_bridge *br);

uint32_t mtk_bridge_rd(struct mtk_usbnet_bridge *br, uint32_t offset);
void     mtk_bridge_wr(struct mtk_usbnet_bridge *br, uint32_t offset, uint32_t value);
int      mtk_bridge_ep_config(struct mtk_usbnet_bridge *br, unsigned int phys,
                              uint32_t type, uint32_t maxpacket, uint32_t fifo,
                              uint32_t binterval, bool xfer_in_progress, uint32_t action);
int      mtk_bridge_ep_cmd_rsc(struct mtk_usbnet_bridge *br, unsigned int phys,
                               uint32_t cmd, uint32_t param0, uint32_t param1,
                               uint32_t param2, uint32_t *rsc);
void     mtk_bridge_trb(struct mtk_usbnet_bridge *br, uint32_t trb_off,
                        uint64_t buffer_pa, uint32_t size, uint32_t ctrl);
void     mtk_bridge_setup_arm(struct mtk_usbnet_bridge *br);
void     mtk_bridge_setup_done(struct mtk_usbnet_bridge *br);

#ifdef __cplusplus
}
#endif

#endif /* _MTK_USB_UDC_LOGIC_H_ */

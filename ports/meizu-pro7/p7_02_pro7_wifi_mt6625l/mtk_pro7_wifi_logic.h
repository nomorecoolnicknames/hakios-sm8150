/*
 * mtk_pro7_wifi_logic.h — Freestanding C11 Native MT6625L (CONSYS_6757 wlan/gen2)
 * Wi-Fi Driver Logic for Meizu PRO 7 / PRO 7S (MT6757CD) on XNU-8796.
 *
 * Verified directly against real PRO 7 stock DTB & vendor kernel sources:
 *   - pro7s-stock-boot-dtb.dts:
 *       consys-reserve-memory (2 MB, align 0x200000, lines 364-372)
 *       consys@18070000 (MCU 0x18070000/0x200, RGU 0x10007000/0x100,
 *                        TOPCKGEN 0x10000000/0x2000, SPM 0x10006000/0x1000,
 *                        IRQs 0x10A, 0x10C, lines 3783-3797)
 *       wifi@180f0000   (AHB HIF 0x180F0000/0x5C, IRQ 0x10B, lines 3799-3804)
 *   - pro7s-kernel-lts44/drivers/misc/mediatek/connectivity/wlan/gen2/:
 *       include/nic/mtreg.h             (exact gen2 AHB MCR map 0x0000..0x0058)
 *       os/linux/hif/ahb/include/hif.h  (HIF_DRV_BASE 0x180F0000, LEN 0x5C)
 *       os/linux/hif/ahb/include/hif_pdma.h (AP_DMA_HIF_BASE 0x11000080 OF)
 *       os/linux/hif/ahb/mt6757/ahb_pdma.c  (PDMA burst/64-bit addr/MPU reg 12)
 *       nic/nic_pwr_mgt.c               (nicpmSetDriverOwn / nicpmSetFWOwn)
 *       include/nic/hif_tx.h, hif_rx.h  (16B HIF_TX_HEADER_T, 12B HIF_RX_HEADER_T)
 *       include/nic/nic_tx.h, nic_tx.c  (SRAM_SIZE_OPTION=2 TC0..TC5, WTSR0/1)
 *       include/nic_cmd_event.h         (8B WIFI_CMD_T, 8B WIFI_EVENT_T, CMD/EVT IDs)
 *       include/nic_init_cmd_event.h    (INIT_HIF_TX_HEADER_T, DOWNLOAD_BUF, START)
 *       nic/nic_rx.c                    (MCR_WRPLR RX0/RX1 length & pkt demux)
 *       common/wlan_lib.c               (wlanCRC32, FW download, CMD seq/SetQuery)
 *       include/mgmt/privacy.h          (CIPHER_SUITE_CCMP = 4, TKIP = 2)
 *   - pro7s-kernel-lts44/drivers/misc/mediatek/connectivity/common/common_main/mt6757/:
 *       include/mtk_wcn_consys_hw.h     (SPM CONN_PWR_CON, EMI_MAPPING +0x1380)
 *       mtk_wcn_consys_hw.c             (power-on seq, CHIP_ID 0x0551, EMI remap)
 *
 * SAFETY:
 *   - Pure freestanding C11: compiles cleanly under XNU -DKERNEL and host
 *     GCC/Clang (-std=c11 -Wall -Wextra -Wpedantic -Werror).
 *   - ZERO hardware register writes unless caller explicitly enables
 *     meizu_wifi=1 (enforced by mtk_pro7_wifi_ctx_t.hw_writes_enabled).
 *   - ZERO secrets, ZERO vendor firmware blobs, locally-administered MAC only.
 */

#ifndef MTK_PRO7_WIFI_LOGIC_H
#define MTK_PRO7_WIFI_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Verified MT6757CD / MT6625L (wlan/gen2) Physical Bases & Register Maps
 * ========================================================================= */

/* CONSYS_6757 physical bases (pro7s-stock-boot-dtb.dts:3783-3797) */
#define MTK_PRO7_CONSYS_MCU_BASE        0x18070000u
#define MTK_PRO7_CONSYS_MCU_SIZE        0x00000200u
#define MTK_PRO7_AP_RGU_BASE            0x10007000u
#define MTK_PRO7_AP_RGU_SIZE            0x00000100u
#define MTK_PRO7_TOPCKGEN_BASE          0x10000000u
#define MTK_PRO7_TOPCKGEN_SIZE          0x00002000u
#define MTK_PRO7_SPM_BASE               0x10006000u
#define MTK_PRO7_SPM_SIZE               0x00001000u
#define MTK_PRO7_CONSYS_AFE_BASE        0x180B2000u
#define MTK_PRO7_CONSYS_AFE_SIZE        0x00000100u
#define MTK_PRO7_CONSYS_EMI_SIZE        0x00200000u /* 2 MB, align 0x200000 */
#define MTK_PRO7_CONSYS_EMI_WIFI_SIZE   0x00080000u /* Top 512 KB for Wi-Fi (ahb_pdma.c:193) */
#define MTK_PRO7_CONSYS_CHIP_ID_MT6757  0x00000551u /* mtk_wcn_consys_hw.c:520 */

/* CONSYS_6757 register offsets (mt6757/include/mtk_wcn_consys_hw.h:42-174) */
#define MTK_PRO7_TOPCKGEN_CLKCG_SET     0x0054u
#define MTK_PRO7_TOPCKGEN_CLKCG_CLR     0x0084u
#define MTK_PRO7_TOPCKGEN_AXI_PROT_EN   0x1220u
#define MTK_PRO7_TOPCKGEN_AXI_PROT_STA1 0x1228u
#define MTK_PRO7_TOPCKGEN_EMI_MAPPING   0x1380u
#define MTK_PRO7_TOPCKGEN_AP2CONN_OSC   0x1F00u
#define MTK_PRO7_CONSYS_AXI_PROT_MASK   ((1u << 13) | (1u << 14))

#define MTK_PRO7_RGU_CPU_SW_RST         0x0018u
#define MTK_PRO7_RGU_CPU_SW_RST_BIT     (1u << 12)
#define MTK_PRO7_RGU_CPU_SW_RST_KEY     (0x88u << 24)

#define MTK_PRO7_SPM_PWRON_CONFG_EN     0x0000u
#define MTK_PRO7_SPM_PWRON_CONFG_VAL    0x0B160001u
#define MTK_PRO7_SPM_PWR_CONN_ACK       0x0180u
#define MTK_PRO7_SPM_PWR_CONN_ACK_S     0x0184u
#define MTK_PRO7_SPM_TOP1_PWR_CTRL      0x032Cu
#define MTK_PRO7_SPM_PWR_RST_BIT        (1u << 0)
#define MTK_PRO7_SPM_PWR_ISO_S_BIT      (1u << 1)
#define MTK_PRO7_SPM_PWR_ON_BIT         (1u << 2)
#define MTK_PRO7_SPM_PWR_ON_S_BIT       (1u << 3)
#define MTK_PRO7_SPM_CLK_CTRL_BIT       (1u << 4)
#define MTK_PRO7_SPM_SRAM_PD_BIT        (1u << 8)
#define MTK_PRO7_SPM_PWR_ACK_BIT        (1u << 1)

#define MTK_PRO7_MCU_CHIP_ID_OFF        0x0008u
#define MTK_PRO7_MCU_CFG_ACR_OFF        0x0110u
#define MTK_PRO7_MCU_ROM_RAM_DELSEL_OFF 0x0114u
#define MTK_PRO7_MCU_CPUPCR_OFF         0x0160u
#define MTK_PRO7_MCU_ACR_MBIST_BIT      (1u << 18)

/* MT6757 AFE init values (mt6757/include/mtk_wcn_consys_hw.h:136-144) */
#define MTK_PRO7_AFE_WBG_AFE_01_OFF     0x0010u
#define MTK_PRO7_AFE_WBG_AFE_01_VAL     0x00000001u
#define MTK_PRO7_AFE_WBG_PLL_03_OFF     0x0038u
#define MTK_PRO7_AFE_WBG_PLL_03_VAL     0x000C15F0u
#define MTK_PRO7_AFE_WBG_PLL_05_OFF     0x0040u
#define MTK_PRO7_AFE_WBG_PLL_05_VAL     0x07900020u
#define MTK_PRO7_AFE_WBG_WB_TX_01_OFF   0x0088u
#define MTK_PRO7_AFE_WBG_WB_TX_01_VAL   0x08440000u

/*
 * Exact MT6625L (wlan/gen2) AHB SDIO-like HIF Register Map:
 * Verified in pro7s-stock-boot-dtb.dts:3799-3804 (wifi@180f0000, size 0x5c, IRQ 0x10b)
 * and pro7s-kernel-lts44/.../wlan/gen2/include/nic/mtreg.h:65-126 & hif.h:173-174.
 *
 * NOTE: wlan/gen2 (MT6625L/MT6628) uses this compact 0x00..0x58 map (0x5C window),
 * NOT the wider wlan/gen3 (MT6630/MT6631) offsets (WASR=0x20, WRPLR=0x90).
 */
#define MTK_PRO7_WLAN_HIF_BASE          0x180F0000u
#define MTK_PRO7_WLAN_HIF_SIZE          0x0000005Cu
#define MTK_PRO7_WLAN_HIF_IRQ_SPI       0x10Bu /* GIC SPI 267 */

#define MTK_PRO7_MCR_WCIR               0x0000u /* Chip ID & revision (mtreg.h:65) */
#define MTK_PRO7_MCR_WHLPCR             0x0004u /* HIF Low Power Ctrl (mtreg.h:68) */
#define MTK_PRO7_MCR_WSDIOCSR           0x0008u /* SDIO/SPI Ctrl Status (mtreg.h:71) */
#define MTK_PRO7_MCR_WHCR               0x000Cu /* HIF Control Reg (mtreg.h:75) */
#define MTK_PRO7_MCR_WHISR              0x0010u /* HIF Interrupt Status (mtreg.h:78) */
#define MTK_PRO7_MCR_WHIER              0x0014u /* HIF Interrupt Enable (mtreg.h:81) */
#define MTK_PRO7_MCR_WASR               0x0018u /* Abnormal Status (mtreg.h:84) */
#define MTK_PRO7_MCR_WSICR              0x001Cu /* SW Interrupt Ctrl (mtreg.h:87) */
#define MTK_PRO7_MCR_WTSR0              0x0020u /* TX Status Reg 0 (TC0..TC3) (mtreg.h:90) */
#define MTK_PRO7_MCR_WTSR1              0x0024u /* TX Status Reg 1 (TC4..TC5) (mtreg.h:93) */
#define MTK_PRO7_MCR_WTDR0              0x0028u /* TX Data Port 0 (TC0..3,5) (mtreg.h:96) */
#define MTK_PRO7_MCR_WTDR1              0x002Cu /* TX Data Port 1 (TC4/CMD) (mtreg.h:99) */
#define MTK_PRO7_MCR_WRDR0              0x0030u /* RX Data Port 0 (mtreg.h:102) */
#define MTK_PRO7_MCR_WRDR1              0x0034u /* RX Data Port 1 (mtreg.h:105) */
#define MTK_PRO7_MCR_H2DSM0R            0x0038u /* Host->Dev Mailbox 0 (mtreg.h:108) */
#define MTK_PRO7_MCR_H2DSM1R            0x003Cu /* Host->Dev Mailbox 1 (mtreg.h:111) */
#define MTK_PRO7_MCR_D2HRM0R            0x0040u /* Dev->Host Mailbox 0 (mtreg.h:114) */
#define MTK_PRO7_MCR_D2HRM1R            0x0044u /* Dev->Host Mailbox 1 (mtreg.h:117) */
#define MTK_PRO7_MCR_D2HRM2R            0x0048u /* Dev->Host Mailbox 2 (mtreg.h:120) */
#define MTK_PRO7_MCR_WRPLR              0x0050u /* RX Packet Length Reg (mtreg.h:123) */
#define MTK_PRO7_MCR_HSTCR              0x0058u /* HSIF Transaction Count (mtreg.h:126) */

/* AP_DMA_HIF_0 registers (hif_pdma.h:45-110) */
#define MTK_PRO7_AP_PDMA_BASE_OF        0x11000080u /* MT6757 CONFIG_OF (hif_pdma.h:47) */
#define MTK_PRO7_AP_PDMA_BASE_LEGACY    0x11000180u /* Legacy non-OF MT6572/82/92 (hif_pdma.h:50) */
#define MTK_PRO7_AP_PDMA_SIZE           0x00000080u
#define MTK_PRO7_PDMA_INT_FLAG          0x0000u
#define MTK_PRO7_PDMA_INT_EN            0x0004u
#define MTK_PRO7_PDMA_EN                0x0008u
#define MTK_PRO7_PDMA_RST               0x000Cu
#define MTK_PRO7_PDMA_STOP              0x0010u
#define MTK_PRO7_PDMA_FLUSH             0x0014u
#define MTK_PRO7_PDMA_CON               0x0018u
#define MTK_PRO7_PDMA_SRC_ADDR          0x001Cu
#define MTK_PRO7_PDMA_DST_ADDR          0x0020u
#define MTK_PRO7_PDMA_LEN               0x0024u
#define MTK_PRO7_PDMA_INT_BUF_SIZE      0x0038u
#define MTK_PRO7_PDMA_DEBUG_STATUS      0x0050u
#define MTK_PRO7_PDMA_SRC_ADDR2         0x0054u
#define MTK_PRO7_PDMA_DST_ADDR2         0x0058u

#define MTK_PRO7_PDMA_CON_DIR_TX        0u          /* AP DRAM -> HIF */
#define MTK_PRO7_PDMA_CON_DIR_RX        (1u << 0)   /* HIF -> AP DRAM */
#define MTK_PRO7_PDMA_CON_FIX_EN        (1u << 1)
#define MTK_PRO7_PDMA_CON_BURST_4_4     (3u << 16)

/* WCIR bitfields (mtreg.h:158-162) */
#define MTK_PRO7_WCIR_CHIP_ID_MASK      0x0000FFFFu
#define MTK_PRO7_WCIR_REV_ID_SHIFT      16u
#define MTK_PRO7_WCIR_REV_ID_MASK       0x000F0000u
#define MTK_PRO7_WCIR_POR_IND           (1u << 20)
#define MTK_PRO7_WCIR_WLAN_READY        (1u << 21)

#define MTK_PRO7_CHIP_ID_MT6757         0x6757u
#define MTK_PRO7_CHIP_ID_MT6625         0x6625u
#define MTK_PRO7_CHIP_ID_MT6628         0x6628u

/* WHLPCR bitfields (mtreg.h:169-174; polarity verified in nic_pwr_mgt.c:84-202) */
#define MTK_PRO7_WHLPCR_INT_EN_SET      (1u << 0)
#define MTK_PRO7_WHLPCR_INT_EN_CLR      (1u << 1)
#define MTK_PRO7_WHLPCR_FW_OWN_REQ_SET  (1u << 8) /* Write: request FW own */
#define MTK_PRO7_WHLPCR_IS_DRIVER_OWN   (1u << 8) /* Read: 1 = Driver owns HIF */
#define MTK_PRO7_WHLPCR_FW_OWN_REQ_CLR  (1u << 9) /* Write: request Driver own */

/* WHCR bitfields (mtreg.h:185-191) */
#define MTK_PRO7_WHCR_MCU_DBG_EN        (1u << 0)
#define MTK_PRO7_WHCR_W_INT_CLR_CTRL    (1u << 1)
#define MTK_PRO7_WHCR_MAILBOX_RD_CLR    (1u << 2)
#define MTK_PRO7_WHCR_RX_ENHANCE_EN     (1u << 16)

/* WHISR / WHIER bitfields (mtreg.h:193-214) */
#define MTK_PRO7_WHISR_TX_DONE_INT      (1u << 0)
#define MTK_PRO7_WHISR_RX0_DONE_INT     (1u << 1)
#define MTK_PRO7_WHISR_RX1_DONE_INT     (1u << 2)
#define MTK_PRO7_WHISR_ABNORMAL_INT     (1u << 3)
#define MTK_PRO7_WHISR_FW_OWN_BACK_INT  (1u << 4)
#define MTK_PRO7_WHISR_D2H_SW_INT_MASK  0xFFFFFF00u
#define MTK_PRO7_WHISR_D2H_ASSERT_INT   (1u << 31)
#define MTK_PRO7_WHIER_DEFAULT          (MTK_PRO7_WHISR_TX_DONE_INT | \
                                         MTK_PRO7_WHISR_RX0_DONE_INT | \
                                         MTK_PRO7_WHISR_RX1_DONE_INT | \
                                         MTK_PRO7_WHISR_ABNORMAL_INT | \
                                         MTK_PRO7_WHISR_D2H_SW_INT_MASK)

/* WASR bitfields (mtreg.h:216-221) */
#define MTK_PRO7_WASR_TX0_OVERFLOW      (1u << 0)
#define MTK_PRO7_WASR_TX1_OVERFLOW      (1u << 1)
#define MTK_PRO7_WASR_RX0_UNDERFLOW     (1u << 2)
#define MTK_PRO7_WASR_RX1_UNDERFLOW     (1u << 3)
#define MTK_PRO7_WASR_FW_OWN_INVALID    (1u << 4)

/* Runtime firmware path (read-only from rootfs; ZERO blobs in repo) */
#define MTK_PRO7_WIFI_FW_DIR            "/private/var/meizu-fw/"
#define MTK_PRO7_WIFI_FW_DEFAULT_PATH   "/private/var/meizu-fw/WIFI_RAM_CODE_6757"
#define MTK_PRO7_WIFI_FW_LOAD_ADDR      0x00060000u /* config.h:549 (MT6628/gen2) */
#define MTK_PRO7_WIFI_FW_START_ADDR     0x00060000u /* config.h:551 */
#define MTK_PRO7_WIFI_FW_CHUNK_MAX      2048u       /* hif_tx.h:43 CMD_PKT_SIZE_FOR_IMAGE */

/* Locally-administered default MAC (02:48:4b:50:37:01 = "HKP7\x01") */
#define MTK_PRO7_DEFAULT_MAC_INIT       { 0x02u, 0x48u, 0x4Bu, 0x50u, 0x37u, 0x01u }

/* WMT constants (gl_typedef.h:117, wmt_core.c) */
#define MTK_PRO7_WMT_DIR_CMD            0x01u
#define MTK_PRO7_WMT_DIR_EVT            0x02u
#define MTK_PRO7_WMT_OP_FUNC_CTRL       0x06u
#define MTK_PRO7_WMT_OP_UNSOLICITED     0x16u
#define MTK_PRO7_WMTDRV_TYPE_WIFI       0x03u

/* =========================================================================
 * 2. Wire Protocol Constants: TX/RX Headers, TC Credits, CMD & EVENT IDs
 * ========================================================================= */

/* Traffic classes (nic_tx.h:118-126, CFG_SRAM_SIZE_OPTION=2 for MT6757 lines 67-73) */
typedef enum mtk_pro7_tc_idx {
	MTK_PRO7_TC0 = 0, /* HIF TX0: AC0 / INIT FW download */
	MTK_PRO7_TC1 = 1, /* HIF TX0: AC1 & non-QoS data */
	MTK_PRO7_TC2 = 2, /* HIF TX0: AC2 */
	MTK_PRO7_TC3 = 3, /* HIF TX0: AC3 */
	MTK_PRO7_TC4 = 4, /* HIF TX1: Commands & 802.1X EAPOL / Mgmt */
	MTK_PRO7_TC5 = 5, /* HIF TX0: Broadcast/Multicast */
	MTK_PRO7_TC_NUM = 6
} mtk_pro7_tc_idx_t;

#define MTK_PRO7_TC0_MAX_RUN            1u
#define MTK_PRO7_TC1_MAX_RUN            48u
#define MTK_PRO7_TC2_MAX_RUN            1u
#define MTK_PRO7_TC3_MAX_RUN            1u
#define MTK_PRO7_TC4_MAX_RUN            4u
#define MTK_PRO7_TC5_MAX_RUN            1u
#define MTK_PRO7_TC0_MAX_INIT           8u

/* HIF TX packet types (hif_tx.h:122-128) */
#define MTK_PRO7_HIF_TX_PKT_DATA        0u
#define MTK_PRO7_HIF_TX_PKT_CMD         1u
#define MTK_PRO7_HIF_TX_PKT_LOOPBACK    2u
#define MTK_PRO7_HIF_TX_PKT_MGMT        3u

#define MTK_PRO7_HIF_TX_HDR_SIZE        16u /* sizeof(HIF_TX_HEADER_T) hif_tx.h:162 */
#define MTK_PRO7_WIFI_CMD_HDR_SIZE      8u  /* sizeof(WIFI_CMD_T) nic_cmd_event.h:326-336 */
#define MTK_PRO7_INIT_CMD_HDR_SIZE      8u  /* sizeof(INIT_HIF_TX_HEADER_T) nic_init_cmd_event.h:66-71 */
#define MTK_PRO7_INIT_DL_HDR_SIZE       16u /* sizeof(INIT_CMD_DOWNLOAD_BUF) nic_init_cmd_event.h:76-82 */
#define MTK_PRO7_HIF_RX_HDR_SIZE        12u /* sizeof(HIF_RX_HEADER_T) hif_rx.h:169 */
#define MTK_PRO7_WIFI_EVENT_HDR_SIZE    8u  /* sizeof(WIFI_EVENT_T) nic_cmd_event.h:340-348 */
#define MTK_PRO7_HIF_RX_HW_APPEND_LEN   4u  /* hif_rx.h:60 */
#define MTK_PRO7_HIF_TX_AGG_TERM_LEN    4u  /* hal.h:243 */
#define MTK_PRO7_HIF_TX_BYTE_CNT_MASK   0x0FFFu
#define MTK_PRO7_HIF_MAX_FRAME_LEN      2048u

/*
 * wlan/gen2 WIFI_CMD_T byte[3] ucResource_PktType_CSflags (nic_tx.c:1372-1373):
 *   (TC4_INDEX << 2) | (HIF_TX_PKT_TYPE_CMD << 6) = (4 << 2) | (1 << 6) = 0x50.
 * Reference constant for wlan/gen3+ (ucPktTypeID = 0xA0) retained for comparison.
 */
#define MTK_PRO7_GEN2_CMD_RES_PKT_BYTE  ((uint8_t)((MTK_PRO7_TC4 << 2) | (MTK_PRO7_HIF_TX_PKT_CMD << 6))) /* 0x50 */
#define MTK_PRO7_GEN3_CMD_PKT_TYPE_ID   0xA0u

/* HIF_TX_HEADER_T flags (hif_tx.h:54-71) */
#define MTK_PRO7_TX_FLAG_IP_CSUM        (1u << 0)
#define MTK_PRO7_TX_FLAG_TCP_CSUM       (1u << 1)
#define MTK_PRO7_TX_FMT_NET_AIS         0u
#define MTK_PRO7_TX_FMT_1X_FRAME        (1u << 6)
#define MTK_PRO7_TX_FMT_802_11          (1u << 7)

/* HIF RX packet types (hif_rx.h:95-101) */
typedef enum mtk_pro7_hif_rx_type {
	MTK_PRO7_HIF_RX_DATA        = 0,
	MTK_PRO7_HIF_RX_EVENT       = 1,
	MTK_PRO7_HIF_RX_TX_LOOPBACK = 2,
	MTK_PRO7_HIF_RX_MGMT        = 3,
} mtk_pro7_hif_rx_type_t;

/* INIT command & event IDs (nic_init_cmd_event.h:39-50) */
#define MTK_PRO7_INIT_CMD_DOWNLOAD_BUF  0x01u
#define MTK_PRO7_INIT_CMD_WIFI_START    0x02u
#define MTK_PRO7_INIT_CMD_ACCESS_REG    0x03u
#define MTK_PRO7_INIT_EVT_CMD_RESULT    0x01u
#define MTK_PRO7_INIT_EVT_ACCESS_REG    0x02u
#define MTK_PRO7_DL_FLAG_ENCRYPT        (1u << 0)
#define MTK_PRO7_DL_FLAG_NO_CRC         (1u << 30)
#define MTK_PRO7_DL_FLAG_ACK            (1u << 31)

/* Runtime WIFI_CMD_T Command IDs (nic_cmd_event.h:50-165) */
#define MTK_PRO7_CMD_ID_SCAN_REQ_V2         0x04u /* Set */
#define MTK_PRO7_CMD_ID_NIC_POWER_CTRL      0x05u /* Set */
#define MTK_PRO7_CMD_ID_POWER_SAVE_MODE     0x06u /* Set */
#define MTK_PRO7_CMD_ID_ADD_REMOVE_KEY      0x08u /* Set */
#define MTK_PRO7_CMD_ID_SET_RX_FILTER       0x0Bu /* Set */
#define MTK_PRO7_CMD_ID_SET_DOMAIN_INFO     0x13u /* Set */
#define MTK_PRO7_CMD_ID_BSS_ACTIVATE_CTRL   0x15u /* Set */
#define MTK_PRO7_CMD_ID_SET_BSS_INFO        0x16u /* Set */
#define MTK_PRO7_CMD_ID_UPDATE_STA_RECORD   0x17u /* Set */
#define MTK_PRO7_CMD_ID_SCAN_REQ            0x1Eu /* Set */
#define MTK_PRO7_CMD_ID_SCAN_CANCEL         0x1Fu /* Set */
#define MTK_PRO7_CMD_ID_GET_NIC_CAPABILITY  0x80u /* Query */
#define MTK_PRO7_CMD_ID_GET_LINK_QUALITY    0x81u /* Query */
#define MTK_PRO7_CMD_ID_BASIC_CONFIG        0xC1u /* Set/Query */

/* Runtime WIFI_EVENT_T Event IDs (nic_cmd_event.h:200-250) */
#define MTK_PRO7_EVT_ID_CMD_RESULT          0x01u
#define MTK_PRO7_EVT_ID_NIC_CAPABILITY      0x02u
#define MTK_PRO7_EVT_ID_CONNECTION_STATUS   0x03u
#define MTK_PRO7_EVT_ID_SCAN_RESULT         0x04u
#define MTK_PRO7_EVT_ID_LINK_QUALITY        0x05u
#define MTK_PRO7_EVT_ID_ASSOC_INFO          0x08u
#define MTK_PRO7_EVT_ID_BASIC_CONFIG        0x09u
#define MTK_PRO7_EVT_ID_SCAN_DONE           0x15u
#define MTK_PRO7_EVT_ID_TX_DONE             0x17u
#define MTK_PRO7_EVT_ID_BSS_BEACON_TIMEOUT  0x1Bu

/* Cipher suites (include/mgmt/privacy.h:47-55) */
#define MTK_PRO7_CIPHER_NONE                0u
#define MTK_PRO7_CIPHER_WEP40               1u
#define MTK_PRO7_CIPHER_TKIP                2u
#define MTK_PRO7_CIPHER_CCMP                4u
#define MTK_PRO7_CIPHER_WEP104              5u
#define MTK_PRO7_CIPHER_BIP                 6u

/* Network / Scan / RLM constants (wlan_def.h:340, nic_cmd_event.h:830, 953, 999) */
#define MTK_PRO7_NET_TYPE_AIS               0u
#define MTK_PRO7_SCAN_TYPE_PASSIVE          0u
#define MTK_PRO7_SCAN_TYPE_ACTIVE           1u
#define MTK_PRO7_SCAN_SSID_WILDCARD         (1u << 0)
#define MTK_PRO7_SCAN_SSID_P2P_WILDCARD     (1u << 1)
#define MTK_PRO7_SCAN_SSID_SPECIFIED        (1u << 2)
#define MTK_PRO7_SCAN_CH_ALL                0u
#define MTK_PRO7_SCAN_CH_2G4                1u
#define MTK_PRO7_SCAN_CH_5G                 2u
#define MTK_PRO7_SCAN_CH_SPECIFIED          3u
#define MTK_PRO7_SCAN_V2_MAX_SSIDS          4u
#define MTK_PRO7_SCAN_V2_MAX_CHANNELS       32u
#define MTK_PRO7_SCAN_V2_MAX_IE             600u
#define MTK_PRO7_RLM_CHECK_ID               0x72u

/* Power save profiles (CMD_ID_POWER_SAVE_MODE) */
#define MTK_PRO7_PS_CONTINUOUS_ACTIVE       0u
#define MTK_PRO7_PS_MAX_POWER_SAVING        1u
#define MTK_PRO7_PS_FAST_SWITCH             2u

/* Apple80211 / HakiOS constants (hakios.apple80211.h) */
#define MTK_PRO7_A80211_NOISE_FLOOR_DBM     (-95)
#define MTK_PRO7_MAX_BSS_CACHE              32u
#define MTK_PRO7_MAX_IE_CACHE               512u
#define MTK_PRO7_ETH_HDR_LEN                14u
#define MTK_PRO7_ETH_TYPE_EAPOL             0x888Eu

/* Bring-up steps (meizu_wifi_step=0..12, mirroring upstream connsys_step=N) */
typedef enum mtk_pro7_wifi_step {
	MTK_PRO7_STEP_INERT         = 0,  /* Default: zero MMIO reads/writes */
	MTK_PRO7_STEP_RO_PROBE      = 1,  /* Read-only CONSYS/WCIR/WHLPCR probe */
	MTK_PRO7_STEP_CONSYS_PWR    = 2,  /* CONSYS_6757 SPM power-on + CHIP_ID 0x0551 */
	MTK_PRO7_STEP_EMI_REMAP     = 3,  /* TOPCKGEN+0x1380 2 MB EMI remap */
	MTK_PRO7_STEP_WMT_WIFI_ON   = 4,  /* WMT FUNC_CTRL(WMTDRV_TYPE_WIFI=3, ON) */
	MTK_PRO7_STEP_DRIVER_OWN    = 5,  /* MCR_WHLPCR Driver-Own + WCIR check */
	MTK_PRO7_STEP_FW_DOWNLOAD   = 6,  /* Load /private/var/meizu-fw/WIFI_RAM_CODE_6757 */
	MTK_PRO7_STEP_FW_START      = 7,  /* INIT_CMD_WIFI_START + WCIR_WLAN_READY */
	MTK_PRO7_STEP_HIF_INIT      = 8,  /* MCR_WHCR/WHIER + TC0..TC5 credits */
	MTK_PRO7_STEP_NIC_CAP       = 9,  /* CMD_ID_GET_NIC_CAPABILITY + BASIC_CONFIG */
	MTK_PRO7_STEP_SCAN          = 10, /* CMD_ID_SCAN_REQ_V2 + Beacon/ProbeResp cache */
	MTK_PRO7_STEP_EN0_BRIDGE    = 11, /* en0 + hakios.apple80211.c scan/UI bridge */
	MTK_PRO7_STEP_JOIN_DATA     = 12, /* SET_BSS_INFO + vayu_wifi_rsn WPA2 + data path */
} mtk_pro7_wifi_step_t;

/* Status codes */
typedef enum mtk_pro7_status {
	MTK_PRO7_OK                 = 0,
	MTK_PRO7_ERR_DISABLED       = -1,  /* Blocked by meizu_wifi=0 safety gate */
	MTK_PRO7_ERR_INVAL          = -2,  /* Invalid parameter / bounds / alignment */
	MTK_PRO7_ERR_TIMEOUT        = -3,  /* Bounded hardware poll timed out */
	MTK_PRO7_ERR_CHIP_ID        = -4,  /* Unexpected CONSYS or WCIR chip ID */
	MTK_PRO7_ERR_NO_CREDIT      = -5,  /* TC0..TC5 TX credit exhausted */
	MTK_PRO7_ERR_IO             = -6,  /* HAL read/write failure */
	MTK_PRO7_ERR_MALFORMED      = -7,  /* Malformed RX/event/802.11 packet */
	MTK_PRO7_ERR_NO_FW          = -8,  /* Firmware missing or path rejected */
	MTK_PRO7_ERR_FW_REJECT      = -9,  /* Firmware returned non-zero status */
} mtk_pro7_status_t;

/* =========================================================================
 * 3. Little-Endian Unaligned-Safe Packing Helpers & IEEE CRC32 (wlanCRC32)
 * ========================================================================= */

static inline uint16_t
mtk_pro7_get_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
mtk_pro7_get_le32(const uint8_t *p)
{
	return (uint32_t)p[0]
	     | ((uint32_t)p[1] << 8)
	     | ((uint32_t)p[2] << 16)
	     | ((uint32_t)p[3] << 24);
}

static inline void
mtk_pro7_put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void
mtk_pro7_put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
	p[2] = (uint8_t)((v >> 16) & 0xFFu);
	p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t
mtk_pro7_align4(uint32_t n)
{
	return (n + 3u) & ~3u;
}

/* Exact IEEE 802.3 CRC-32 matching wlanCRC32 (wlan/gen2/common/wlan_lib.c:2405) */
static inline uint32_t
mtk_pro7_crc32(const uint8_t *buf, size_t len)
{
	uint32_t crc = 0xFFFFFFFFu;
	if (!buf && len > 0u) {
		return 0u;
	}
	for (size_t i = 0u; i < len; i++) {
		crc ^= (uint32_t)buf[i];
		for (unsigned b = 0u; b < 8u; b++) {
			crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
		}
	}
	return ~crc;
}

/* =========================================================================
 * 4. HAL Ops & Context (Enforces meizu_wifi=0 Zero-Write Safety Gate)
 * ========================================================================= */

typedef enum mtk_pro7_mmio_region {
	MTK_PRO7_REG_HIF      = 0, /* 0x180F0000 (0x5C) */
	MTK_PRO7_REG_PDMA     = 1, /* 0x11000080 (0x80) */
	MTK_PRO7_REG_MCU      = 2, /* 0x18070000 (0x200) */
	MTK_PRO7_REG_RGU      = 3, /* 0x10007000 (0x100) */
	MTK_PRO7_REG_TOPCKGEN = 4, /* 0x10000000 (0x2000) */
	MTK_PRO7_REG_SPM      = 5, /* 0x10006000 (0x1000) */
	MTK_PRO7_REG_AFE      = 6, /* 0x180B2000 (0x100) */
} mtk_pro7_mmio_region_t;

typedef struct mtk_pro7_hal_ops {
	void *opaque;
	bool (*rd32)(void *opaque, mtk_pro7_mmio_region_t region, uint32_t off, uint32_t *out);
	bool (*wr32)(void *opaque, mtk_pro7_mmio_region_t region, uint32_t off, uint32_t val);
	bool (*port_wr)(void *opaque, uint32_t hif_port_off, const uint8_t *buf, uint32_t len);
	bool (*port_rd)(void *opaque, uint32_t hif_port_off, uint8_t *buf, uint32_t len);
	void (*udelay)(void *opaque, uint32_t usec);
	int  (*wmt_func_ctrl)(void *opaque, uint8_t func_type, bool enable);
} mtk_pro7_hal_ops_t;

typedef struct mtk_pro7_tc_state {
	uint8_t  max_count[MTK_PRO7_TC_NUM];
	uint8_t  free_count[MTK_PRO7_TC_NUM];
	uint32_t acquired_total[MTK_PRO7_TC_NUM];
	uint32_t released_total[MTK_PRO7_TC_NUM];
	uint32_t overflow_clamps;
} mtk_pro7_tc_state_t;

typedef struct mtk_pro7_bss_entry {
	bool     valid;
	uint8_t  bssid[6];
	uint8_t  ssid[32];
	uint8_t  ssid_len;
	uint8_t  channel;
	uint16_t freq_mhz;
	int16_t  rssi_dbm;
	int16_t  snr_db;
	uint16_t beacon_interval;
	uint16_t capability;
	bool     has_rsn_wpa2;
	uint16_t ie_len;
	uint8_t  ies[MTK_PRO7_MAX_IE_CACHE];
} mtk_pro7_bss_entry_t;

typedef struct mtk_pro7_nic_cap {
	bool     valid;
	uint16_t product_id;
	uint16_t fw_version;
	uint16_t driver_version;
	uint8_t  hw_5g_disabled;
	uint8_t  efuse_valid;
	uint8_t  mac_addr_valid;
	uint8_t  feature_set;
} mtk_pro7_nic_cap_t;

typedef struct mtk_pro7_bridge_cbs {
	void *opaque;
	void (*eth_rx)(void *opaque, const uint8_t *eth_frame, size_t len);
	void (*eapol_rx)(void *opaque, const uint8_t *src_mac, const uint8_t *eapol, size_t len);
	void (*link_state)(void *opaque, bool up);
	void (*scan_done)(void *opaque, uint8_t seq_num, size_t bss_count);
} mtk_pro7_bridge_cbs_t;

typedef struct mtk_pro7_wifi_ctx {
	/* Boot-arg gate: MUST be explicitly set to true (meizu_wifi=1) for ANY HW write */
	bool                   hw_writes_enabled;
	mtk_pro7_wifi_step_t   target_step;
	mtk_pro7_wifi_step_t   completed_step;
	mtk_pro7_hal_ops_t     hal;
	mtk_pro7_bridge_cbs_t  bridge;

	/* Identity & state */
	uint8_t                mac_addr[6];
	uint32_t               consys_chip_id;
	uint16_t               wcir_chip_id;
	uint8_t                wcir_rev_id;
	bool                   is_driver_own;
	bool                   fw_running;
	bool                   wmt_wifi_on;
	bool                   associated;
	bool                   wpa2_keyed;
	uint8_t                cmd_seq;
	uint8_t                scan_seq;
	uint8_t                sta_rec_idx;
	uint8_t                assoc_bssid[6];
	uint8_t                assoc_ssid[32];
	uint8_t                assoc_ssid_len;
	uint8_t                assoc_channel;
	uint32_t               last_d2hrm2r;

	/* Telemetry & safety audit counters */
	uint32_t               blocked_writes;
	uint32_t               mmio_reads;
	uint32_t               mmio_writes;
	uint32_t               tx_cmds;
	uint32_t               tx_data_frames;
	uint32_t               rx_events;
	uint32_t               rx_mgmt_frames;
	uint32_t               rx_data_frames;
	uint32_t               rx_eapol_frames;
	uint32_t               rx_errors;

	mtk_pro7_tc_state_t    tc;
	mtk_pro7_nic_cap_t     cap;
	mtk_pro7_bss_entry_t   bss_cache[MTK_PRO7_MAX_BSS_CACHE];
	uint32_t               bss_count;
} mtk_pro7_wifi_ctx_t;

static inline void
mtk_pro7_tc_init(mtk_pro7_tc_state_t *tc, bool init_mode)
{
	if (!tc) {
		return;
	}
	memset(tc, 0, sizeof(*tc));
	if (init_mode) {
		tc->max_count[MTK_PRO7_TC0] = MTK_PRO7_TC0_MAX_INIT;
	} else {
		tc->max_count[MTK_PRO7_TC0] = MTK_PRO7_TC0_MAX_RUN;
		tc->max_count[MTK_PRO7_TC1] = MTK_PRO7_TC1_MAX_RUN;
		tc->max_count[MTK_PRO7_TC2] = MTK_PRO7_TC2_MAX_RUN;
		tc->max_count[MTK_PRO7_TC3] = MTK_PRO7_TC3_MAX_RUN;
		tc->max_count[MTK_PRO7_TC4] = MTK_PRO7_TC4_MAX_RUN;
		tc->max_count[MTK_PRO7_TC5] = MTK_PRO7_TC5_MAX_RUN;
	}
	for (unsigned i = 0u; i < MTK_PRO7_TC_NUM; i++) {
		tc->free_count[i] = tc->max_count[i];
	}
}

static inline void
mtk_pro7_wifi_ctx_init(mtk_pro7_wifi_ctx_t *ctx, bool hw_writes_enabled,
                       mtk_pro7_wifi_step_t target_step,
                       const mtk_pro7_hal_ops_t *hal)
{
	static const uint8_t default_mac[6] = MTK_PRO7_DEFAULT_MAC_INIT;
	if (!ctx) {
		return;
	}
	memset(ctx, 0, sizeof(*ctx));
	ctx->hw_writes_enabled = hw_writes_enabled;
	ctx->target_step       = target_step;
	if (hal) {
		ctx->hal = *hal;
	}
	memcpy(ctx->mac_addr, default_mac, sizeof(ctx->mac_addr));
	mtk_pro7_tc_init(&ctx->tc, true);
}

/* Gated MMIO helpers: ZERO writes possible when hw_writes_enabled == false */
static inline mtk_pro7_status_t
mtk_pro7_rd32(mtk_pro7_wifi_ctx_t *ctx, mtk_pro7_mmio_region_t region,
              uint32_t off, uint32_t *out)
{
	if (!ctx || !out || !ctx->hal.rd32) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (region == MTK_PRO7_REG_HIF && (off >= MTK_PRO7_WLAN_HIF_SIZE || (off & 3u) != 0u)) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hal.rd32(ctx->hal.opaque, region, off, out)) {
		return MTK_PRO7_ERR_IO;
	}
	ctx->mmio_reads++;
	return MTK_PRO7_OK;
}

static inline mtk_pro7_status_t
mtk_pro7_wr32(mtk_pro7_wifi_ctx_t *ctx, mtk_pro7_mmio_region_t region,
              uint32_t off, uint32_t val)
{
	if (!ctx) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hw_writes_enabled) {
		ctx->blocked_writes++;
		return MTK_PRO7_ERR_DISABLED;
	}
	if (!ctx->hal.wr32) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (region == MTK_PRO7_REG_HIF && (off >= MTK_PRO7_WLAN_HIF_SIZE || (off & 3u) != 0u)) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hal.wr32(ctx->hal.opaque, region, off, val)) {
		return MTK_PRO7_ERR_IO;
	}
	ctx->mmio_writes++;
	return MTK_PRO7_OK;
}

static inline mtk_pro7_status_t
mtk_pro7_port_wr(mtk_pro7_wifi_ctx_t *ctx, uint32_t port_off,
                 const uint8_t *buf, uint32_t len)
{
	if (!ctx) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hw_writes_enabled) {
		ctx->blocked_writes++;
		return MTK_PRO7_ERR_DISABLED;
	}
	if (!ctx->hal.port_wr || !buf || len == 0u || (len & 3u) != 0u) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (port_off != MTK_PRO7_MCR_WTDR0 && port_off != MTK_PRO7_MCR_WTDR1) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hal.port_wr(ctx->hal.opaque, port_off, buf, len)) {
		return MTK_PRO7_ERR_IO;
	}
	ctx->mmio_writes++;
	return MTK_PRO7_OK;
}

static inline mtk_pro7_status_t
mtk_pro7_port_rd(mtk_pro7_wifi_ctx_t *ctx, uint32_t port_off,
                 uint8_t *buf, uint32_t len)
{
	if (!ctx || !ctx->hal.port_rd || !buf || len == 0u || (len & 3u) != 0u) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (port_off != MTK_PRO7_MCR_WRDR0 && port_off != MTK_PRO7_MCR_WRDR1) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hal.port_rd(ctx->hal.opaque, port_off, buf, len)) {
		return MTK_PRO7_ERR_IO;
	}
	ctx->mmio_reads++;
	return MTK_PRO7_OK;
}

/* =========================================================================
 * 5. CONSYS_6757 Power-On, EMI Remap, WMT FUNC_CTRL(WIFI), Driver-Own
 * ========================================================================= */

/* Validate 2 MB-aligned EMI physical address and compute TOPCKGEN+0x1380 value */
static inline bool
mtk_pro7_consys_emi_remap_value(uint64_t emi_phys, uint32_t *out_reg_bits)
{
	if (!out_reg_bits || emi_phys == 0u) {
		return false;
	}
	/* Must be 2 MB aligned (pro7s-stock-boot-dtb.dts:370) and within 33-bit/4GB+ range */
	if ((emi_phys & (MTK_PRO7_CONSYS_EMI_SIZE - 1u)) != 0u) {
		return false;
	}
	uint64_t shifted = emi_phys >> 21;
	if (shifted > 0x0FFFu) {
		return false;
	}
	/* mtk_wcn_consys_hw.c:1227-1230: ((gConEmiPhyBase >> 21) & 0x0FFF) | 0x1000 */
	*out_reg_bits = (uint32_t)(shifted & 0x0FFFu) | 0x1000u;
	return true;
}

static inline mtk_pro7_status_t
mtk_pro7_consys_program_emi_remap(mtk_pro7_wifi_ctx_t *ctx, uint64_t emi_phys)
{
	uint32_t bits = 0u;
	uint32_t cur  = 0u;
	if (!ctx || !mtk_pro7_consys_emi_remap_value(emi_phys, &bits)) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hw_writes_enabled) {
		ctx->blocked_writes++;
		return MTK_PRO7_ERR_DISABLED;
	}
	mtk_pro7_status_t st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_TOPCKGEN,
	                                     MTK_PRO7_TOPCKGEN_EMI_MAPPING, &cur);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	cur = (cur & ~0x1FFFu) | bits;
	return mtk_pro7_wr32(ctx, MTK_PRO7_REG_TOPCKGEN,
	                     MTK_PRO7_TOPCKGEN_EMI_MAPPING, cur);
}

/*
 * Bounded CONSYS_6757 power-on sequence (mt6757/mtk_wcn_consys_hw.c:457-562).
 * Never spins infinitely: every ACK / AXI prot / CHIP_ID check is bounded.
 */
static inline mtk_pro7_status_t
mtk_pro7_consys_power_on(mtk_pro7_wifi_ctx_t *ctx, uint32_t max_polls)
{
	if (!ctx || max_polls == 0u) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hw_writes_enabled) {
		ctx->blocked_writes++;
		return MTK_PRO7_ERR_DISABLED;
	}

	uint32_t val = 0u;
	mtk_pro7_status_t st;

	/* 1. Assert CONSYS CPU SW reset (AP_RGU+0x18, bit 12 + key 0x88) */
	st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_RGU, MTK_PRO7_RGU_CPU_SW_RST, &val);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	st = mtk_pro7_wr32(ctx, MTK_PRO7_REG_RGU, MTK_PRO7_RGU_CPU_SW_RST,
	                   val | MTK_PRO7_RGU_CPU_SW_RST_BIT | MTK_PRO7_RGU_CPU_SW_RST_KEY);
	if (st != MTK_PRO7_OK) {
		return st;
	}

	/* 2. SPM CONN_PWR_CON: PWR_ON -> wait ACK -> PWR_ON_S -> CLR CLK_DIS -> wait ACK_S */
	st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_SPM, MTK_PRO7_SPM_TOP1_PWR_CTRL, &val);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	val |= MTK_PRO7_SPM_PWR_ON_BIT;
	st = mtk_pro7_wr32(ctx, MTK_PRO7_REG_SPM, MTK_PRO7_SPM_TOP1_PWR_CTRL, val);
	if (st != MTK_PRO7_OK) {
		return st;
	}

	bool ack_ok = false;
	for (uint32_t i = 0u; i < max_polls; i++) {
		uint32_t ack = 0u;
		st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_SPM, MTK_PRO7_SPM_PWR_CONN_ACK, &ack);
		if (st != MTK_PRO7_OK) {
			return st;
		}
		if ((ack & MTK_PRO7_SPM_PWR_ACK_BIT) != 0u) {
			ack_ok = true;
			break;
		}
		if (ctx->hal.udelay) {
			ctx->hal.udelay(ctx->hal.opaque, 10u);
		}
	}
	if (!ack_ok) {
		return MTK_PRO7_ERR_TIMEOUT;
	}

	val |= MTK_PRO7_SPM_PWR_ON_S_BIT;
	st = mtk_pro7_wr32(ctx, MTK_PRO7_REG_SPM, MTK_PRO7_SPM_TOP1_PWR_CTRL, val);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	val &= ~MTK_PRO7_SPM_CLK_CTRL_BIT;
	st = mtk_pro7_wr32(ctx, MTK_PRO7_REG_SPM, MTK_PRO7_SPM_TOP1_PWR_CTRL, val);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	if (ctx->hal.udelay) {
		ctx->hal.udelay(ctx->hal.opaque, 1u);
	}

	ack_ok = false;
	for (uint32_t i = 0u; i < max_polls; i++) {
		uint32_t ack_s = 0u;
		st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_SPM, MTK_PRO7_SPM_PWR_CONN_ACK_S, &ack_s);
		if (st != MTK_PRO7_OK) {
			return st;
		}
		if ((ack_s & MTK_PRO7_SPM_PWR_ACK_BIT) != 0u) {
			ack_ok = true;
			break;
		}
		if (ctx->hal.udelay) {
			ctx->hal.udelay(ctx->hal.opaque, 10u);
		}
	}
	if (!ack_ok) {
		return MTK_PRO7_ERR_TIMEOUT;
	}

	/* 3. Release ISO and SW reset */
	val &= ~MTK_PRO7_SPM_PWR_ISO_S_BIT;
	st = mtk_pro7_wr32(ctx, MTK_PRO7_REG_SPM, MTK_PRO7_SPM_TOP1_PWR_CTRL, val);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	val |= MTK_PRO7_SPM_PWR_RST_BIT;
	st = mtk_pro7_wr32(ctx, MTK_PRO7_REG_SPM, MTK_PRO7_SPM_TOP1_PWR_CTRL, val);
	if (st != MTK_PRO7_OK) {
		return st;
	}

	/* 4. Disable TOPAXI bus protection (TOPCKGEN+0x1220 bits 13, 14) */
	st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_TOPCKGEN, MTK_PRO7_TOPCKGEN_AXI_PROT_EN, &val);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	st = mtk_pro7_wr32(ctx, MTK_PRO7_REG_TOPCKGEN, MTK_PRO7_TOPCKGEN_AXI_PROT_EN,
	                   val & ~MTK_PRO7_CONSYS_AXI_PROT_MASK);
	if (st != MTK_PRO7_OK) {
		return st;
	}

	bool prot_cleared = false;
	for (uint32_t i = 0u; i < max_polls; i++) {
		uint32_t sta = 0u;
		st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_TOPCKGEN, MTK_PRO7_TOPCKGEN_AXI_PROT_STA1, &sta);
		if (st != MTK_PRO7_OK) {
			return st;
		}
		if ((sta & MTK_PRO7_CONSYS_AXI_PROT_MASK) == 0u) {
			prot_cleared = true;
			break;
		}
		if (ctx->hal.udelay) {
			ctx->hal.udelay(ctx->hal.opaque, 10u);
		}
	}
	if (!prot_cleared) {
		return MTK_PRO7_ERR_TIMEOUT;
	}
	if (ctx->hal.udelay) {
		ctx->hal.udelay(ctx->hal.opaque, 10u);
	}

	/* 5. Poll CONSYS CHIP_ID (0x18070008 == 0x0551) */
	uint32_t chip_id = 0u;
	for (uint32_t i = 0u; i < max_polls; i++) {
		st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_MCU, MTK_PRO7_MCU_CHIP_ID_OFF, &chip_id);
		if (st != MTK_PRO7_OK) {
			return st;
		}
		if (chip_id == MTK_PRO7_CONSYS_CHIP_ID_MT6757) {
			break;
		}
		if (ctx->hal.udelay) {
			ctx->hal.udelay(ctx->hal.opaque, 1000u);
		}
	}
	ctx->consys_chip_id = chip_id;
	if (chip_id != MTK_PRO7_CONSYS_CHIP_ID_MT6757) {
		return MTK_PRO7_ERR_CHIP_ID;
	}

	/* 6. Set real-speed MBIST ACR bit (0x18070110[18]) */
	st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_MCU, MTK_PRO7_MCU_CFG_ACR_OFF, &val);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	return mtk_pro7_wr32(ctx, MTK_PRO7_REG_MCU, MTK_PRO7_MCU_CFG_ACR_OFF,
	                     val | MTK_PRO7_MCU_ACR_MBIST_BIT);
}

/* WMT FUNC_CTRL(WMTDRV_TYPE_WIFI=3, ON/OFF) frame builder & event validator */
static inline size_t
mtk_pro7_wmt_build_wifi_func_ctrl(bool enable, uint8_t out[6])
{
	if (!out) {
		return 0u;
	}
	out[0] = MTK_PRO7_WMT_DIR_CMD;
	out[1] = MTK_PRO7_WMT_OP_FUNC_CTRL;
	out[2] = 0x02u;
	out[3] = 0x00u;
	out[4] = MTK_PRO7_WMTDRV_TYPE_WIFI;
	out[5] = enable ? 0x01u : 0x00u;
	return 6u;
}

/* Returns +1 on FUNC_CTRL success, 0 on unsolicited 0x16 skip, -1 on error */
static inline int
mtk_pro7_wmt_parse_func_ctrl_evt(const uint8_t *evt, size_t len)
{
	if (!evt || len < 5u || evt[0] != MTK_PRO7_WMT_DIR_EVT) {
		return -1;
	}
	uint16_t plen = mtk_pro7_get_le16(evt + 2);
	if ((size_t)plen + 4u > len) {
		return -1;
	}
	if (evt[1] == MTK_PRO7_WMT_OP_UNSOLICITED) {
		return 0; /* Async event; skip and keep waiting */
	}
	if (evt[1] != MTK_PRO7_WMT_OP_FUNC_CTRL || plen < 1u) {
		return -1;
	}
	return (evt[4] == 0x00u) ? 1 : -1;
}

static inline mtk_pro7_status_t
mtk_pro7_wmt_wifi_power(mtk_pro7_wifi_ctx_t *ctx, bool enable)
{
	if (!ctx) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hw_writes_enabled) {
		ctx->blocked_writes++;
		return MTK_PRO7_ERR_DISABLED;
	}
	if (!ctx->hal.wmt_func_ctrl) {
		return MTK_PRO7_ERR_INVAL;
	}
	int rc = ctx->hal.wmt_func_ctrl(ctx->hal.opaque, MTK_PRO7_WMTDRV_TYPE_WIFI, enable);
	if (rc != 0) {
		return MTK_PRO7_ERR_IO;
	}
	ctx->wmt_wifi_on = enable;
	return MTK_PRO7_OK;
}

/* Validate MCR_WCIR chip ID (0x6757 / 0x6625 / 0x6628) */
static inline bool
mtk_pro7_wcir_is_valid_chip(uint16_t chip_id)
{
	return chip_id == MTK_PRO7_CHIP_ID_MT6757
	    || chip_id == MTK_PRO7_CHIP_ID_MT6625
	    || chip_id == MTK_PRO7_CHIP_ID_MT6628;
}

static inline mtk_pro7_status_t
mtk_pro7_wifi_probe_wcir(mtk_pro7_wifi_ctx_t *ctx, uint32_t *out_raw)
{
	uint32_t wcir = 0u;
	mtk_pro7_status_t st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WCIR, &wcir);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	if (out_raw) {
		*out_raw = wcir;
	}
	ctx->wcir_chip_id = (uint16_t)(wcir & MTK_PRO7_WCIR_CHIP_ID_MASK);
	ctx->wcir_rev_id  = (uint8_t)((wcir & MTK_PRO7_WCIR_REV_ID_MASK) >> MTK_PRO7_WCIR_REV_ID_SHIFT);
	return mtk_pro7_wcir_is_valid_chip(ctx->wcir_chip_id) ? MTK_PRO7_OK : MTK_PRO7_ERR_CHIP_ID;
}

/*
 * Exact MT6625L Driver-Own handshake (wlan/gen2/nic/nic_pwr_mgt.c:111-215):
 *   Write WHLPCR_FW_OWN_REQ_CLR (BIT 9), poll MCR_WHLPCR until BIT 8
 *   (WHLPCR_IS_DRIVER_OWN) reads 1. Re-writes CLR every retry_clr_every polls.
 *   On timeout, captures MCR_D2HRM2R diagnostic counters and returns ERR_TIMEOUT.
 */
static inline mtk_pro7_status_t
mtk_pro7_wifi_acquire_driver_own(mtk_pro7_wifi_ctx_t *ctx,
                                 uint32_t max_polls, uint32_t retry_clr_every)
{
	if (!ctx || max_polls == 0u) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hw_writes_enabled) {
		ctx->blocked_writes++;
		return MTK_PRO7_ERR_DISABLED;
	}
	if (retry_clr_every == 0u) {
		retry_clr_every = 200u;
	}

	uint32_t val = 0u;
	for (uint32_t i = 0u; i < max_polls; i++) {
		mtk_pro7_status_t st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHLPCR, &val);
		if (st != MTK_PRO7_OK) {
			return st;
		}
		if ((val & MTK_PRO7_WHLPCR_IS_DRIVER_OWN) != 0u) {
			(void)mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_D2HRM2R, &ctx->last_d2hrm2r);
			ctx->is_driver_own = true;
			return MTK_PRO7_OK;
		}
		if (i == 0u || (i % retry_clr_every) == 0u) {
			st = mtk_pro7_wr32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHLPCR,
			                   MTK_PRO7_WHLPCR_FW_OWN_REQ_CLR);
			if (st != MTK_PRO7_OK) {
				return st;
			}
		}
		if (ctx->hal.udelay) {
			ctx->hal.udelay(ctx->hal.opaque, 1000u);
		}
	}

	/* Final retry + diagnostic D2HRM2R capture (nic_pwr_mgt.c:162-175) */
	(void)mtk_pro7_wr32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHLPCR, MTK_PRO7_WHLPCR_FW_OWN_REQ_CLR);
	if (mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHLPCR, &val) == MTK_PRO7_OK &&
	    (val & MTK_PRO7_WHLPCR_IS_DRIVER_OWN) != 0u) {
		(void)mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_D2HRM2R, &ctx->last_d2hrm2r);
		ctx->is_driver_own = true;
		return MTK_PRO7_OK;
	}
	(void)mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_D2HRM2R, &ctx->last_d2hrm2r);
	ctx->is_driver_own = false;
	return MTK_PRO7_ERR_TIMEOUT;
}

/*
 * Exact MT6625L FW-Own release (wlan/gen2/nic/nic_pwr_mgt.c:67-97):
 *   Write WHLPCR_FW_OWN_REQ_SET (BIT 8), read back; if BIT 8 remains 1
 *   (pending interrupt rejected sleep), write WHLPCR_FW_OWN_REQ_CLR and stay driver-own.
 */
static inline mtk_pro7_status_t
mtk_pro7_wifi_release_fw_own(mtk_pro7_wifi_ctx_t *ctx)
{
	if (!ctx) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hw_writes_enabled) {
		ctx->blocked_writes++;
		return MTK_PRO7_ERR_DISABLED;
	}
	mtk_pro7_status_t st = mtk_pro7_wr32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHLPCR,
	                                     MTK_PRO7_WHLPCR_FW_OWN_REQ_SET);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	uint32_t val = 0u;
	st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHLPCR, &val);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	if ((val & MTK_PRO7_WHLPCR_IS_DRIVER_OWN) != 0u) {
		/* Pending interrupt prevented FW own; restore driver own cleanly */
		(void)mtk_pro7_wr32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WHLPCR,
		                    MTK_PRO7_WHLPCR_FW_OWN_REQ_CLR);
		ctx->is_driver_own = true;
		return MTK_PRO7_ERR_TIMEOUT;
	}
	ctx->is_driver_own = false;
	return MTK_PRO7_OK;
}

/* =========================================================================
 * 6. TC0..TC5 Credit Accounting (MCR_WTSR0/1)
 * ========================================================================= */

static inline uint32_t
mtk_pro7_tc_tx_port(mtk_pro7_tc_idx_t tc)
{
	return (tc == MTK_PRO7_TC4) ? MTK_PRO7_MCR_WTDR1 : MTK_PRO7_MCR_WTDR0;
}

static inline bool
mtk_pro7_tc_acquire(mtk_pro7_tc_state_t *tc, mtk_pro7_tc_idx_t idx)
{
	if (!tc || idx >= MTK_PRO7_TC_NUM) {
		return false;
	}
	if (tc->free_count[idx] == 0u) {
		return false;
	}
	tc->free_count[idx]--;
	tc->acquired_total[idx]++;
	return true;
}

/* Unpack WTSR0 (bytes 0..3 = TC0..TC3) and WTSR1 (bytes 0..1 = TC4..TC5) (mtreg.h:133-141, nic_tx.c:319-349) */
static inline uint32_t
mtk_pro7_tc_release_from_wtsr(mtk_pro7_tc_state_t *tc, uint32_t wtsr0, uint32_t wtsr1)
{
	if (!tc) {
		return 0u;
	}
	uint8_t rel[MTK_PRO7_TC_NUM];
	rel[0] = (uint8_t)(wtsr0 & 0xFFu);
	rel[1] = (uint8_t)((wtsr0 >> 8) & 0xFFu);
	rel[2] = (uint8_t)((wtsr0 >> 16) & 0xFFu);
	rel[3] = (uint8_t)((wtsr0 >> 24) & 0xFFu);
	rel[4] = (uint8_t)(wtsr1 & 0xFFu);
	rel[5] = (uint8_t)((wtsr1 >> 8) & 0xFFu);

	uint32_t total = 0u;
	for (unsigned i = 0u; i < MTK_PRO7_TC_NUM; i++) {
		if (rel[i] == 0u) {
			continue;
		}
		uint32_t sum = (uint32_t)tc->free_count[i] + (uint32_t)rel[i];
		if (sum > tc->max_count[i]) {
			sum = tc->max_count[i];
			tc->overflow_clamps++;
		}
		tc->free_count[i] = (uint8_t)sum;
		tc->released_total[i] += rel[i];
		total += rel[i];
	}
	return total;
}

static inline mtk_pro7_status_t
mtk_pro7_tc_poll_wtsr(mtk_pro7_wifi_ctx_t *ctx, uint32_t *out_released)
{
	uint32_t wtsr0 = 0u, wtsr1 = 0u;
	mtk_pro7_status_t st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WTSR0, &wtsr0);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WTSR1, &wtsr1);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	uint32_t n = mtk_pro7_tc_release_from_wtsr(&ctx->tc, wtsr0, wtsr1);
	if (out_released) {
		*out_released = n;
	}
	return MTK_PRO7_OK;
}

/* =========================================================================
 * 7. Firmware Path Validation & INIT Download/Start Framing
 * ========================================================================= */

static inline bool
mtk_pro7_validate_fw_path(const char *path)
{
	static const char prefix[] = MTK_PRO7_WIFI_FW_DIR;
	const size_t plen = sizeof(prefix) - 1u;
	if (!path) {
		return false;
	}
	size_t len = strlen(path);
	if (len <= plen || len >= 256u) {
		return false;
	}
	if (memcmp(path, prefix, plen) != 0) {
		return false;
	}
	/* Reject directory traversal or control chars */
	for (size_t i = plen; i < len; i++) {
		unsigned char c = (unsigned char)path[i];
		if (c < 0x20u || c == '/' || c == '\\') {
			return false;
		}
		if (c == '.' && i + 1u < len && path[i + 1u] == '.') {
			return false;
		}
	}
	return true;
}

/* Build INIT_CMD_ID_DOWNLOAD_BUF packet (nic_init_cmd_event.h:66-82, wlan_lib.c:2008-2045) */
static inline size_t
mtk_pro7_build_init_dl_buf(uint32_t dest_addr, const uint8_t *chunk, size_t chunk_len,
                           uint8_t seq_num, uint32_t data_mode,
                           uint8_t *out, size_t out_cap)
{
	if (!out || !chunk || chunk_len == 0u || chunk_len > MTK_PRO7_WIFI_FW_CHUNK_MAX) {
		return 0u;
	}
	uint32_t raw_len = MTK_PRO7_INIT_CMD_HDR_SIZE + MTK_PRO7_INIT_DL_HDR_SIZE + (uint32_t)chunk_len;
	uint32_t aligned = mtk_pro7_align4(raw_len);
	uint32_t wire    = aligned + MTK_PRO7_HIF_TX_AGG_TERM_LEN;
	if (wire > out_cap || aligned > MTK_PRO7_HIF_TX_BYTE_CNT_MASK) {
		return 0u;
	}
	memset(out, 0, wire);
	mtk_pro7_put_le16(out + 0u, (uint16_t)aligned);
	out[2] = 0u; /* ucEtherTypeOffset */
	out[3] = 0u; /* ucCSflags */
	out[4] = MTK_PRO7_INIT_CMD_DOWNLOAD_BUF;
	out[5] = seq_num;
	out[6] = 0u;
	out[7] = 0u;
	mtk_pro7_put_le32(out + 8u, dest_addr);
	mtk_pro7_put_le32(out + 12u, (uint32_t)chunk_len);
	mtk_pro7_put_le32(out + 16u, mtk_pro7_crc32(chunk, chunk_len));
	mtk_pro7_put_le32(out + 20u, data_mode);
	memcpy(out + 24u, chunk, chunk_len);
	return wire;
}

/* Build INIT_CMD_ID_WIFI_START packet (nic_init_cmd_event.h:84-87) */
static inline size_t
mtk_pro7_build_init_wifi_start(uint32_t override_addr, uint32_t start_addr,
                               uint8_t seq_num, uint8_t *out, size_t out_cap)
{
	const uint32_t aligned = MTK_PRO7_INIT_CMD_HDR_SIZE + 8u; /* 16B */
	const uint32_t wire    = aligned + MTK_PRO7_HIF_TX_AGG_TERM_LEN;
	if (!out || wire > out_cap) {
		return 0u;
	}
	memset(out, 0, wire);
	mtk_pro7_put_le16(out + 0u, (uint16_t)aligned);
	out[4] = MTK_PRO7_INIT_CMD_WIFI_START;
	out[5] = seq_num;
	mtk_pro7_put_le32(out + 8u, override_addr);
	mtk_pro7_put_le32(out + 12u, start_addr);
	return wire;
}

typedef struct mtk_pro7_init_evt {
	uint16_t rx_byte_count;
	uint8_t  eid;
	uint8_t  seq_num;
	uint8_t  status; /* INIT_EVENT_CMD_RESULT.ucStatus */
} mtk_pro7_init_evt_t;

static inline bool
mtk_pro7_parse_init_evt(const uint8_t *buf, size_t len, mtk_pro7_init_evt_t *out)
{
	if (!buf || !out || len < 8u) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	out->rx_byte_count = mtk_pro7_get_le16(buf + 0u);
	out->eid           = buf[2];
	out->seq_num       = buf[3];
	if (out->rx_byte_count < 8u || (size_t)out->rx_byte_count > len) {
		return false;
	}
	out->status = buf[4];
	return true;
}

/* =========================================================================
 * 8. Runtime wlan/gen2 WIFI_CMD_T Builders (All 7 Core Commands)
 * ========================================================================= */

/*
 * Pack exact 8-byte wlan/gen2 WIFI_CMD_T header (nic_cmd_event.h:326-336, nic_tx.c:1367-1374)
 * plus payload and 4-byte trailing zero TX aggregation terminator.
 * Returns total bytes written (aligned_len + 4) or 0 on bounds error.
 */
static inline size_t
mtk_pro7_build_wifi_cmd(uint8_t cid, bool is_set, uint8_t seq_num,
                        const uint8_t *payload, size_t payload_len,
                        uint8_t *out, size_t out_cap)
{
	if (!out || (payload_len > 0u && !payload)) {
		return 0u;
	}
	if (payload_len > (MTK_PRO7_HIF_TX_BYTE_CNT_MASK - MTK_PRO7_WIFI_CMD_HDR_SIZE - 4u)) {
		return 0u;
	}
	uint32_t raw_len = MTK_PRO7_WIFI_CMD_HDR_SIZE + (uint32_t)payload_len;
	uint32_t aligned = mtk_pro7_align4(raw_len);
	uint32_t wire    = aligned + MTK_PRO7_HIF_TX_AGG_TERM_LEN;
	if (wire > out_cap || aligned > MTK_PRO7_HIF_TX_BYTE_CNT_MASK) {
		return 0u;
	}

	memset(out, 0, wire);
	mtk_pro7_put_le16(out + 0u, (uint16_t)(aligned & MTK_PRO7_HIF_TX_BYTE_CNT_MASK));
	out[2] = 0u;                             /* ucEtherTypeOffset */
	out[3] = MTK_PRO7_GEN2_CMD_RES_PKT_BYTE; /* (TC4<<2) | (HIF_TX_PKT_TYPE_CMD<<6) = 0x50 */
	out[4] = cid;
	out[5] = is_set ? 1u : 0u;               /* ucSetQuery: 1=Set, 0=Query */
	out[6] = seq_num;
	out[7] = 0u;                             /* aucReserved2 */
	if (payload_len > 0u) {
		memcpy(out + MTK_PRO7_WIFI_CMD_HDR_SIZE, payload, payload_len);
	}
	return wire;
}

/* 8.1 CMD_ID_GET_NIC_CAPABILITY (0x80, Query) */
static inline size_t
mtk_pro7_build_cmd_get_nic_cap(uint8_t seq_num, uint8_t *out, size_t out_cap)
{
	return mtk_pro7_build_wifi_cmd(MTK_PRO7_CMD_ID_GET_NIC_CAPABILITY, false,
	                               seq_num, NULL, 0u, out, out_cap);
}

/* 8.2 CMD_ID_NIC_POWER_CTRL (0x05, Set; nic_cmd_event.h:627-630) */
static inline size_t
mtk_pro7_build_cmd_nic_power_ctrl(uint8_t seq_num, uint8_t power_mode,
                                  uint8_t *out, size_t out_cap)
{
	uint8_t payload[4] = { power_mode, 0u, 0u, 0u };
	return mtk_pro7_build_wifi_cmd(MTK_PRO7_CMD_ID_NIC_POWER_CTRL, true,
	                               seq_num, payload, sizeof(payload), out, out_cap);
}

/* 8.3 CMD_ID_POWER_SAVE_MODE (0x06, Set; nic_cmd_event.h:633-637) */
static inline size_t
mtk_pro7_build_cmd_power_save(uint8_t seq_num, uint8_t net_type_idx, uint8_t ps_profile,
                              uint8_t *out, size_t out_cap)
{
	uint8_t payload[4] = { net_type_idx, ps_profile, 0u, 0u };
	return mtk_pro7_build_wifi_cmd(MTK_PRO7_CMD_ID_POWER_SAVE_MODE, true,
	                               seq_num, payload, sizeof(payload), out, out_cap);
}

/* 8.4 CMD_ID_SCAN_CANCEL (0x1F, Set; nic_cmd_event.h:1045-1049) */
static inline size_t
mtk_pro7_build_cmd_scan_cancel(uint8_t cmd_seq, uint8_t scan_seq, bool ext_ch,
                               uint8_t *out, size_t out_cap)
{
	uint8_t payload[4] = { scan_seq, ext_ch ? 1u : 0u, 0u, 0u };
	return mtk_pro7_build_wifi_cmd(MTK_PRO7_CMD_ID_SCAN_CANCEL, true,
	                               cmd_seq, payload, sizeof(payload), out, out_cap);
}

/* 8.5 CMD_ID_SCAN_REQ_V2 (0x04, Set; nic_cmd_event.h:999-1012, CFG_MULTI_SSID_SCAN=1) */
typedef struct mtk_pro7_scan_req_params {
	uint8_t  scan_seq;
	uint8_t  net_type;         /* MTK_PRO7_NET_TYPE_AIS = 0 */
	uint8_t  scan_type;        /* PASSIVE=0, ACTIVE=1 */
	uint8_t  ssid_type;        /* WILDCARD=1, SPECIFIED=4 */
	uint8_t  ssid_count;       /* 0..4 */
	uint8_t  ssids[MTK_PRO7_SCAN_V2_MAX_SSIDS][32];
	uint8_t  ssid_lens[MTK_PRO7_SCAN_V2_MAX_SSIDS];
	uint16_t probe_delay_us;
	uint16_t dwell_time_ms;
	uint8_t  channel_type;     /* ALL=0, 2G4=1, 5G=2, SPECIFIED=3 */
	uint8_t  channel_count;    /* 0..32 */
	uint8_t  channel_bands[MTK_PRO7_SCAN_V2_MAX_CHANNELS]; /* 1=2.4G, 2=5G */
	uint8_t  channel_nums[MTK_PRO7_SCAN_V2_MAX_CHANNELS];
	uint16_t ie_len;           /* <= 600 */
	const uint8_t *ies;
} mtk_pro7_scan_req_params_t;

/* Exact fixed payload size before variable IE: 4 + 4*36 + 2 + 2 + 2 + 32*2 + 2 = 220 bytes */
#define MTK_PRO7_SCAN_REQ_V2_FIXED_LEN  220u

static inline size_t
mtk_pro7_build_cmd_scan_req_v2(uint8_t cmd_seq, const mtk_pro7_scan_req_params_t *p,
                               uint8_t *out, size_t out_cap)
{
	if (!p || !out) {
		return 0u;
	}
	if (p->ssid_count > MTK_PRO7_SCAN_V2_MAX_SSIDS ||
	    p->channel_count > MTK_PRO7_SCAN_V2_MAX_CHANNELS ||
	    p->ie_len > MTK_PRO7_SCAN_V2_MAX_IE ||
	    (p->ie_len > 0u && !p->ies)) {
		return 0u;
	}

	uint8_t payload[MTK_PRO7_SCAN_REQ_V2_FIXED_LEN + MTK_PRO7_SCAN_V2_MAX_IE];
	size_t plen = MTK_PRO7_SCAN_REQ_V2_FIXED_LEN + (size_t)p->ie_len;
	memset(payload, 0, plen);

	payload[0] = p->scan_seq;
	payload[1] = p->net_type;
	payload[2] = p->scan_type;
	payload[3] = p->ssid_type;

	/* arSSID[4]: each PARAM_SSID_T is { u4SsidLen (4B), aucSsid[32] } = 36B */
	for (uint8_t i = 0u; i < p->ssid_count; i++) {
		if (p->ssid_lens[i] > 32u) {
			return 0u;
		}
		size_t off = 4u + (size_t)i * 36u;
		mtk_pro7_put_le32(payload + off, p->ssid_lens[i]);
		if (p->ssid_lens[i] > 0u) {
			memcpy(payload + off + 4u, p->ssids[i], p->ssid_lens[i]);
		}
	}

	/* offset 148: u2ProbeDelayTime, u2ChannelDwellTime, ucChannelType, ucChannelListNum */
	mtk_pro7_put_le16(payload + 148u, p->probe_delay_us);
	mtk_pro7_put_le16(payload + 150u, p->dwell_time_ms);
	payload[152] = p->channel_type;
	payload[153] = p->channel_count;

	/* offset 154: arChannelList[32] (2B each: ucBand, ucChannelNum) */
	for (uint8_t i = 0u; i < p->channel_count; i++) {
		size_t off = 154u + (size_t)i * 2u;
		payload[off]      = p->channel_bands[i];
		payload[off + 1u] = p->channel_nums[i];
	}

	/* offset 218: u2IELen, offset 220: aucIE[] */
	mtk_pro7_put_le16(payload + 218u, p->ie_len);
	if (p->ie_len > 0u) {
		memcpy(payload + 220u, p->ies, p->ie_len);
	}

	return mtk_pro7_build_wifi_cmd(MTK_PRO7_CMD_ID_SCAN_REQ_V2, true,
	                               cmd_seq, payload, plen, out, out_cap);
}

/* 8.6 CMD_ID_SET_BSS_INFO (0x16, Set; nic_cmd_event.h:816-856) */
typedef struct mtk_pro7_bss_info_params {
	uint8_t  net_type_idx;
	uint8_t  conn_state;       /* 0=disconnected, 1=connected */
	uint8_t  op_mode;          /* 0=infra */
	uint8_t  ssid[32];
	uint8_t  ssid_len;
	uint8_t  bssid[6];
	uint8_t  own_mac[6];
	uint8_t  is_qbss;
	uint16_t op_rate_set;
	uint16_t basic_rate_set;
	uint8_t  ap_sta_rec_idx;
	uint8_t  auth_mode;
	uint8_t  enc_status;
	uint8_t  phy_type_set;
	uint8_t  rf_band;          /* 1=2.4G, 2=5G */
	uint8_t  primary_channel;
} mtk_pro7_bss_info_params_t;

/* Exact CMD_SET_BSS_INFO wire size: 64 bytes base + 16 bytes CMD_SET_BSS_RLM_PARAM_T = 80B */
#define MTK_PRO7_SET_BSS_INFO_LEN       80u

static inline size_t
mtk_pro7_build_cmd_set_bss_info(uint8_t cmd_seq, const mtk_pro7_bss_info_params_t *p,
                                uint8_t *out, size_t out_cap)
{
	if (!p || !out || p->ssid_len > 32u) {
		return 0u;
	}
	uint8_t payload[MTK_PRO7_SET_BSS_INFO_LEN];
	memset(payload, 0, sizeof(payload));

	payload[0] = p->net_type_idx;
	payload[1] = p->conn_state;
	payload[2] = p->op_mode;
	payload[3] = p->ssid_len;
	if (p->ssid_len > 0u) {
		memcpy(payload + 4u, p->ssid, p->ssid_len);
	}
	memcpy(payload + 36u, p->bssid, 6u);
	payload[42] = p->is_qbss;
	payload[43] = 0u;
	mtk_pro7_put_le16(payload + 44u, p->op_rate_set);
	mtk_pro7_put_le16(payload + 46u, p->basic_rate_set);
	payload[48] = p->ap_sta_rec_idx;
	payload[49] = 0u;
	payload[50] = 0u;
	payload[51] = 0u; /* ucNonHTBasicPhyType */
	payload[52] = p->auth_mode;
	payload[53] = p->enc_status;
	payload[54] = p->phy_type_set;
	memcpy(payload + 55u, p->own_mac, 6u);
	payload[61] = 0u; /* fgWapiMode */
	payload[62] = 0u; /* fgIsApMode */
	payload[63] = 0u; /* fgHiddenSsidMode */

	/* CMD_SET_BSS_RLM_PARAM_T at offset 64..79 (nic_cmd_event.h:816-831) */
	payload[64] = p->net_type_idx;
	payload[65] = p->rf_band;
	payload[66] = p->primary_channel;
	payload[79] = MTK_PRO7_RLM_CHECK_ID; /* 0x72 */

	return mtk_pro7_build_wifi_cmd(MTK_PRO7_CMD_ID_SET_BSS_INFO, true,
	                               cmd_seq, payload, sizeof(payload), out, out_cap);
}

/* 8.7 CMD_ID_ADD_REMOVE_KEY (0x08, Set; nic_cmd_event.h:408-421, 64 bytes exact) */
#define MTK_PRO7_CMD_802_11_KEY_LEN     64u

typedef struct mtk_pro7_key_params {
	bool    add;               /* true=add (1), false=remove (0) */
	bool    tx_key;            /* true for PTK TX key */
	bool    pairwise;          /* true=PTK (1), false=GTK (0) */
	bool    is_authenticator;  /* false for STA */
	uint8_t peer_addr[6];      /* AP BSSID for PTK; AP BSSID or FF..FF for GTK */
	uint8_t net_type;          /* MTK_PRO7_NET_TYPE_AIS = 0 */
	uint8_t cipher_id;         /* MTK_PRO7_CIPHER_CCMP = 4 */
	uint8_t key_id;            /* 0 for PTK, 1..3 for GTK */
	uint8_t key_len;           /* 16 for CCMP, 32 for TKIP */
	const uint8_t *key_material;
	const uint8_t *key_rsc;    /* optional 16-byte RSC (NULL -> zero) */
} mtk_pro7_key_params_t;

static inline size_t
mtk_pro7_build_cmd_add_remove_key(uint8_t cmd_seq, const mtk_pro7_key_params_t *k,
                                  uint8_t *out, size_t out_cap)
{
	if (!k || !out) {
		return 0u;
	}
	if (k->add) {
		if (!k->key_material || k->key_len == 0u || k->key_len > 32u) {
			return 0u;
		}
		if (k->cipher_id == MTK_PRO7_CIPHER_CCMP && k->key_len != 16u) {
			return 0u;
		}
		if (k->cipher_id == MTK_PRO7_CIPHER_TKIP && k->key_len != 32u) {
			return 0u;
		}
	}
	if (k->key_id > 3u) {
		return 0u;
	}

	uint8_t payload[MTK_PRO7_CMD_802_11_KEY_LEN];
	memset(payload, 0, sizeof(payload));
	payload[0] = k->add ? 1u : 0u;
	payload[1] = k->tx_key ? 1u : 0u;
	payload[2] = k->pairwise ? 1u : 0u;
	payload[3] = k->is_authenticator ? 1u : 0u;
	memcpy(payload + 4u, k->peer_addr, 6u);
	payload[10] = k->net_type;
	payload[11] = k->cipher_id;
	payload[12] = k->key_id;
	payload[13] = k->add ? k->key_len : 0u;
	payload[14] = 0u;
	payload[15] = 0u;
	if (k->add && k->key_len > 0u) {
		memcpy(payload + 16u, k->key_material, k->key_len);
	}
	if (k->key_rsc) {
		memcpy(payload + 48u, k->key_rsc, 16u);
	}
	return mtk_pro7_build_wifi_cmd(MTK_PRO7_CMD_ID_ADD_REMOVE_KEY, true,
	                               cmd_seq, payload, sizeof(payload), out, out_cap);
}

/* =========================================================================
 * 9. HIF_TX_HEADER_T Data Packet Builder & Credit-Accounted HIF TX Helper
 * ========================================================================= */

/*
 * Build 16-byte HIF_TX_HEADER_T + Ethernet (802.3) frame + 4B zero terminator.
 * Verified: hif_tx.h:98-111, nic_tx.c:1044-1065.
 */
static inline size_t
mtk_pro7_build_tx_data_eth(const uint8_t *eth_frame, size_t eth_len,
                           mtk_pro7_tc_idx_t tc, uint8_t sta_rec_idx,
                           uint8_t pkt_seq, bool is_1x_eapol,
                           uint8_t *out, size_t out_cap)
{
	if (!eth_frame || !out || eth_len < MTK_PRO7_ETH_HDR_LEN || eth_len > 1536u) {
		return 0u;
	}
	if (tc >= MTK_PRO7_TC_NUM) {
		return 0u;
	}
	uint32_t raw_len = MTK_PRO7_HIF_TX_HDR_SIZE + (uint32_t)eth_len;
	uint32_t aligned = mtk_pro7_align4(raw_len);
	uint32_t wire    = aligned + MTK_PRO7_HIF_TX_AGG_TERM_LEN;
	if (wire > out_cap || aligned > MTK_PRO7_HIF_TX_BYTE_CNT_MASK) {
		return 0u;
	}

	memset(out, 0, wire);
	/* DW0: u2TxByteCount_UserPriority, ucEtherTypeOffset (14/2 = 7), ucResource_PktType_CSflags */
	mtk_pro7_put_le16(out + 0u, (uint16_t)(aligned & MTK_PRO7_HIF_TX_BYTE_CNT_MASK));
	out[2] = 7u; /* Ethernet header = 14B = 7 words */
	out[3] = (uint8_t)(((uint32_t)tc << 2) | (MTK_PRO7_HIF_TX_PKT_DATA << 6));
	/* DW1: ucWlanHeaderLength (14B for 802.3), ucPktFormtId_Flags */
	out[4] = MTK_PRO7_ETH_HDR_LEN;
	out[5] = (uint8_t)((MTK_PRO7_TX_FMT_NET_AIS << 4) | (is_1x_eapol ? MTK_PRO7_TX_FMT_1X_FRAME : 0u));
	/* DW2: u2SeqNo (0), ucStaRecIdx, ucForwardingType */
	out[10] = sta_rec_idx;
	/* DW3: ucPacketSeqNo, ucAck_BIP_BasicRate */
	out[12] = pkt_seq;
	memcpy(out + MTK_PRO7_HIF_TX_HDR_SIZE, eth_frame, eth_len);
	return wire;
}

static inline mtk_pro7_status_t
mtk_pro7_wifi_tx_cmd_buf(mtk_pro7_wifi_ctx_t *ctx, const uint8_t *wire_buf, size_t wire_len)
{
	if (!ctx || !wire_buf || wire_len < (MTK_PRO7_WIFI_CMD_HDR_SIZE + 4u) || (wire_len & 3u) != 0u) {
		return MTK_PRO7_ERR_INVAL;
	}
	if (!ctx->hw_writes_enabled) {
		ctx->blocked_writes++;
		return MTK_PRO7_ERR_DISABLED;
	}
	if (!mtk_pro7_tc_acquire(&ctx->tc, MTK_PRO7_TC4)) {
		(void)mtk_pro7_tc_poll_wtsr(ctx, NULL);
		if (!mtk_pro7_tc_acquire(&ctx->tc, MTK_PRO7_TC4)) {
			return MTK_PRO7_ERR_NO_CREDIT;
		}
	}
	mtk_pro7_status_t st = mtk_pro7_port_wr(ctx, MTK_PRO7_MCR_WTDR1, wire_buf, (uint32_t)wire_len);
	if (st == MTK_PRO7_OK) {
		ctx->tx_cmds++;
	}
	return st;
}

/* =========================================================================
 * 10. MCR_WRPLR Unpacker & HIF_RX_HEADER_T / WIFI_EVENT_T / 802.11 Demux
 * ========================================================================= */

static inline void
mtk_pro7_wrplr_unpack(uint32_t wrplr, uint16_t *rx0_len, uint16_t *rx1_len)
{
	if (rx0_len) {
		*rx0_len = (uint16_t)(wrplr & 0xFFFFu);
	}
	if (rx1_len) {
		*rx1_len = (uint16_t)((wrplr >> 16) & 0xFFFFu);
	}
}

/* RCPI (0..220) to dBm (IEEE 802.11k / MediaTek: rcpi/2 - 110) */
static inline int16_t
mtk_pro7_rcpi_to_dbm(uint8_t rcpi)
{
	if (rcpi == 0u) {
		return -100;
	}
	int32_t dbm = ((int32_t)rcpi / 2) - 110;
	if (dbm > 0) {
		dbm = 0;
	}
	if (dbm < -110) {
		dbm = -110;
	}
	return (int16_t)dbm;
}

static inline int16_t
mtk_pro7_rssi_to_snr(int16_t rssi_dbm)
{
	return (rssi_dbm > MTK_PRO7_A80211_NOISE_FLOOR_DBM && rssi_dbm <= 0)
	     ? (int16_t)(rssi_dbm - MTK_PRO7_A80211_NOISE_FLOOR_DBM)
	     : 0;
}

static inline uint16_t
mtk_pro7_channel_to_freq(uint8_t ch)
{
	if (ch >= 1u && ch <= 13u) {
		return (uint16_t)(2407u + (uint16_t)ch * 5u);
	}
	if (ch == 14u) {
		return 2484u;
	}
	if (ch >= 36u && ch <= 177u) {
		return (uint16_t)(5000u + (uint16_t)ch * 5u);
	}
	return 0u;
}

typedef struct mtk_pro7_rx_parsed {
	mtk_pro7_hif_rx_type_t pkt_type;
	uint16_t               pkt_len;
	uint8_t                sec_mode;
	uint8_t                hdr_len;
	uint8_t                hdr_offset;
	bool                   is_80211;
	uint8_t                sta_rec_idx;
	uint8_t                rcpi;
	int16_t                rssi_dbm;
	uint8_t                channel;

	/* Valid when pkt_type == MTK_PRO7_HIF_RX_EVENT */
	uint8_t                event_id;
	uint8_t                event_seq;

	/* Payload slice inside caller's buffer */
	const uint8_t         *payload;
	size_t                 payload_len;
	bool                   is_eapol;
} mtk_pro7_rx_parsed_t;

/*
 * Parse a raw RX frame read from MCR_WRDR0 or MCR_WRDR1.
 * Expected buf_len >= ALIGN_4(expected_pkt_len) + 4 (or >= expected_pkt_len).
 * Verified: nic_rx.c:2068-2088, hif_rx.h:71-145, nic_cmd_event.h:340-348.
 */
static inline mtk_pro7_status_t
mtk_pro7_rx_parse(const uint8_t *buf, size_t buf_len, uint16_t wrplr_len,
                  mtk_pro7_rx_parsed_t *out)
{
	if (!buf || !out || buf_len < MTK_PRO7_WIFI_EVENT_HDR_SIZE) {
		return MTK_PRO7_ERR_MALFORMED;
	}
	memset(out, 0, sizeof(*out));

	uint16_t pkt_len  = mtk_pro7_get_le16(buf + 0u);
	uint16_t pkt_type = mtk_pro7_get_le16(buf + 2u);
	if (pkt_len < MTK_PRO7_WIFI_EVENT_HDR_SIZE || pkt_len > buf_len) {
		return MTK_PRO7_ERR_MALFORMED;
	}
	if (wrplr_len != 0u && pkt_len != wrplr_len) {
		return MTK_PRO7_ERR_MALFORMED;
	}

	out->pkt_len  = pkt_len;
	out->pkt_type = (mtk_pro7_hif_rx_type_t)(pkt_type & 0x0003u);
	out->sec_mode = (uint8_t)((pkt_type >> 2) & 0x0Fu);

	if (out->pkt_type == MTK_PRO7_HIF_RX_EVENT) {
		/* WIFI_EVENT_T: 8-byte header (nic_cmd_event.h:340-348) */
		out->event_id    = buf[4];
		out->event_seq   = buf[5];
		out->payload     = buf + MTK_PRO7_WIFI_EVENT_HDR_SIZE;
		out->payload_len = (size_t)pkt_len - MTK_PRO7_WIFI_EVENT_HDR_SIZE;
		return MTK_PRO7_OK;
	}

	if (pkt_len < MTK_PRO7_HIF_RX_HDR_SIZE) {
		return MTK_PRO7_ERR_MALFORMED;
	}
	/* HIF_RX_HEADER_T: 12-byte header (hif_rx.h:71-81) */
	out->hdr_offset  = (uint8_t)(buf[4] & 0x03u);
	out->hdr_len     = (uint8_t)((buf[4] >> 2) & 0x3Fu);
	out->is_80211    = (buf[5] & 0x01u) != 0u;
	out->sta_rec_idx = buf[8];
	out->rcpi        = buf[9];
	out->rssi_dbm    = mtk_pro7_rcpi_to_dbm(out->rcpi);
	out->channel     = (buf[10] > 241u) ? (uint8_t)(buf[10] - 241u) : buf[10];

	size_t data_off = MTK_PRO7_HIF_RX_HDR_SIZE + (size_t)out->hdr_offset * 2u;
	if (data_off > pkt_len) {
		return MTK_PRO7_ERR_MALFORMED;
	}
	out->payload     = buf + data_off;
	out->payload_len = (size_t)pkt_len - data_off;

	if (out->pkt_type == MTK_PRO7_HIF_RX_DATA && !out->is_80211 &&
	    out->payload_len >= MTK_PRO7_ETH_HDR_LEN) {
		uint16_t ethertype = (uint16_t)(((uint16_t)out->payload[12] << 8) | out->payload[13]);
		out->is_eapol = (ethertype == MTK_PRO7_ETH_TYPE_EAPOL);
	}
	return MTK_PRO7_OK;
}

/* Parse 802.11 Beacon (0x80) or Probe Response (0x50) into BSS cache entry */
static inline bool
mtk_pro7_parse_mgmt_beacon(const uint8_t *mgmt, size_t len,
                           int16_t rssi_dbm, uint8_t rx_channel,
                           mtk_pro7_bss_entry_t *out)
{
	/* 24B 802.11 MAC header + 12B fixed fields (TSF 8 + BI 2 + Cap 2) = 36B min */
	if (!mgmt || !out || len < 36u) {
		return false;
	}
	uint8_t fc0 = mgmt[0];
	uint8_t type_sub = (uint8_t)(fc0 & 0xFCu);
	if (type_sub != 0x80u && type_sub != 0x50u) {
		return false; /* Not Beacon or Probe Response */
	}

	memset(out, 0, sizeof(*out));
	out->valid           = true;
	memcpy(out->bssid, mgmt + 16u, 6u);
	out->beacon_interval = mtk_pro7_get_le16(mgmt + 32u);
	out->capability      = mtk_pro7_get_le16(mgmt + 34u);
	out->rssi_dbm        = rssi_dbm;
	out->snr_db          = mtk_pro7_rssi_to_snr(rssi_dbm);
	out->channel         = rx_channel;

	const uint8_t *ie_base = mgmt + 36u;
	size_t ie_total = len - 36u;
	size_t copy_ie  = (ie_total <= MTK_PRO7_MAX_IE_CACHE) ? ie_total : MTK_PRO7_MAX_IE_CACHE;
	if (copy_ie > 0u) {
		memcpy(out->ies, ie_base, copy_ie);
		out->ie_len = (uint16_t)copy_ie;
	}

	/* Walk TLV Information Elements safely */
	size_t pos = 0u;
	while (pos + 2u <= ie_total) {
		uint8_t id   = ie_base[pos];
		uint8_t ilen = ie_base[pos + 1u];
		if (pos + 2u + ilen > ie_total) {
			break; /* Truncated IE: stop safely */
		}
		const uint8_t *val = ie_base + pos + 2u;
		if (id == 0x00u && ilen <= 32u) { /* SSID */
			out->ssid_len = ilen;
			if (ilen > 0u) {
				memcpy(out->ssid, val, ilen);
			}
		} else if (id == 0x03u && ilen == 1u) { /* DS Parameter Set (Channel) */
			out->channel = val[0];
		} else if (id == 0x30u && ilen >= 2u) { /* RSN (WPA2) IE */
			out->has_rsn_wpa2 = true;
		}
		pos += 2u + ilen;
	}
	out->freq_mhz = mtk_pro7_channel_to_freq(out->channel);
	return true;
}

static inline void
mtk_pro7_bss_cache_upsert(mtk_pro7_wifi_ctx_t *ctx, const mtk_pro7_bss_entry_t *bss)
{
	if (!ctx || !bss || !bss->valid) {
		return;
	}
	for (uint32_t i = 0u; i < ctx->bss_count && i < MTK_PRO7_MAX_BSS_CACHE; i++) {
		if (memcmp(ctx->bss_cache[i].bssid, bss->bssid, 6u) == 0) {
			ctx->bss_cache[i] = *bss;
			return;
		}
	}
	if (ctx->bss_count < MTK_PRO7_MAX_BSS_CACHE) {
		ctx->bss_cache[ctx->bss_count++] = *bss;
	}
}

/* Dispatch one parsed RX packet into context state + en0/RSN/Apple80211 callbacks */
static inline mtk_pro7_status_t
mtk_pro7_rx_dispatch(mtk_pro7_wifi_ctx_t *ctx, const uint8_t *raw, size_t raw_len,
                     uint16_t wrplr_len, mtk_pro7_rx_parsed_t *out_parsed)
{
	mtk_pro7_rx_parsed_t local;
	mtk_pro7_rx_parsed_t *p = out_parsed ? out_parsed : &local;
	mtk_pro7_status_t st = mtk_pro7_rx_parse(raw, raw_len, wrplr_len, p);
	if (st != MTK_PRO7_OK) {
		if (ctx) {
			ctx->rx_errors++;
		}
		return st;
	}
	if (!ctx) {
		return MTK_PRO7_OK;
	}

	switch (p->pkt_type) {
	case MTK_PRO7_HIF_RX_EVENT:
		ctx->rx_events++;
		if (p->event_id == MTK_PRO7_EVT_ID_NIC_CAPABILITY && p->payload_len >= 12u) {
			ctx->cap.valid          = true;
			ctx->cap.product_id     = mtk_pro7_get_le16(p->payload + 0u);
			ctx->cap.fw_version     = mtk_pro7_get_le16(p->payload + 2u);
			ctx->cap.driver_version = mtk_pro7_get_le16(p->payload + 4u);
			ctx->cap.hw_5g_disabled = p->payload[6];
			ctx->cap.efuse_valid    = p->payload[8];
			ctx->cap.mac_addr_valid = p->payload[9];
			if (p->payload_len >= 15u) {
				ctx->cap.feature_set = p->payload[14];
			}
		} else if (p->event_id == MTK_PRO7_EVT_ID_SCAN_DONE && p->payload_len >= 1u) {
			if (ctx->bridge.scan_done) {
				ctx->bridge.scan_done(ctx->bridge.opaque, p->payload[0], ctx->bss_count);
			}
		} else if (p->event_id == MTK_PRO7_EVT_ID_CONNECTION_STATUS && p->payload_len >= 1u) {
			ctx->associated = (p->payload[0] != 0u);
			if (ctx->bridge.link_state) {
				ctx->bridge.link_state(ctx->bridge.opaque, ctx->associated);
			}
		}
		break;

	case MTK_PRO7_HIF_RX_MGMT: {
		ctx->rx_mgmt_frames++;
		mtk_pro7_bss_entry_t bss;
		if (mtk_pro7_parse_mgmt_beacon(p->payload, p->payload_len,
		                               p->rssi_dbm, p->channel, &bss)) {
			mtk_pro7_bss_cache_upsert(ctx, &bss);
		}
		break;
	}

	case MTK_PRO7_HIF_RX_DATA:
		ctx->rx_data_frames++;
		if (p->is_eapol && p->payload_len > MTK_PRO7_ETH_HDR_LEN) {
			ctx->rx_eapol_frames++;
			if (ctx->bridge.eapol_rx) {
				ctx->bridge.eapol_rx(ctx->bridge.opaque,
				                     p->payload + 6u,
				                     p->payload + MTK_PRO7_ETH_HDR_LEN,
				                     p->payload_len - MTK_PRO7_ETH_HDR_LEN);
			}
		} else if (ctx->bridge.eth_rx && p->payload_len >= MTK_PRO7_ETH_HDR_LEN) {
			ctx->bridge.eth_rx(ctx->bridge.opaque, p->payload, p->payload_len);
		}
		break;

	default:
		break;
	}
	return MTK_PRO7_OK;
}

/* Read one pending RX packet via MCR_WRPLR + MCR_WRDR0/1 and dispatch it */
static inline mtk_pro7_status_t
mtk_pro7_wifi_poll_rx_once(mtk_pro7_wifi_ctx_t *ctx, uint8_t *scratch, size_t scratch_cap,
                           mtk_pro7_rx_parsed_t *out_parsed)
{
	if (!ctx || !scratch || scratch_cap < 64u) {
		return MTK_PRO7_ERR_INVAL;
	}
	uint32_t wrplr = 0u;
	mtk_pro7_status_t st = mtk_pro7_rd32(ctx, MTK_PRO7_REG_HIF, MTK_PRO7_MCR_WRPLR, &wrplr);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	uint16_t rx0 = 0u, rx1 = 0u;
	mtk_pro7_wrplr_unpack(wrplr, &rx0, &rx1);
	if (rx0 == 0u && rx1 == 0u) {
		return MTK_PRO7_ERR_TIMEOUT; /* No RX packet pending */
	}

	uint32_t port    = (rx0 != 0u) ? MTK_PRO7_MCR_WRDR0 : MTK_PRO7_MCR_WRDR1;
	uint16_t pkt_len = (rx0 != 0u) ? rx0 : rx1;
	uint32_t rd_len  = mtk_pro7_align4((uint32_t)pkt_len) + MTK_PRO7_HIF_RX_HW_APPEND_LEN;
	if (rd_len > scratch_cap || rd_len > MTK_PRO7_HIF_MAX_FRAME_LEN) {
		ctx->rx_errors++;
		return MTK_PRO7_ERR_MALFORMED;
	}
	st = mtk_pro7_port_rd(ctx, port, scratch, rd_len);
	if (st != MTK_PRO7_OK) {
		return st;
	}
	return mtk_pro7_rx_dispatch(ctx, scratch, rd_len, pkt_len, out_parsed);
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_WIFI_LOGIC_H */

/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_clk_pin_defs.h — Verified Meizu PRO 7 Standard (pro7s / M1792L, MT6757CD)
 * clocks, SCPSYS/MTCMOS power domains, INFRA_TOPAXI bus protections, MT6355 display rails,
 * and GPIO pinmux definitions & freestanding C11 helpers.
 *
 * Primary verified sources (read-only audit, zero guessing):
 *   [K1] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757.c
 *   [K2] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757-pg.c
 *   [K3] lab-host:/srv/forge/android/pro7s-kernel-lts44/include/dt-bindings/clock/mt6757-clk.h
 *   [K4] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/gpio/mt6757/mtk_gpio_base.h
 *   [K5] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/gpio/mt6757/mtk_gpio_base.c
 *   [K6] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/include/mt-plat/mt6757/include/mach/gpio_const.h
 *   [K7] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/pinctrl/mediatek/pinctrl-mtk-mt6757.h
 *   [K8] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/include/mt-plat/mt6757/include/mach/mt6355_hw.h
 *   [K9] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/pmic/mt6355/v1/regulator_codegen.c
 *  [K10] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/lcm/rm67162_hvga_vdo_m1791/rm67162_hvga_vdo_m1791.c
 *  [K11] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/lcm/d53g_fhd_dsi_cmd_sec/d53g_fhd_dsi_cmd_sec.c
 *  [K12] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/mu3d/hal/ssusb_sifslv_ippc_c_header.h
 *  [K13] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/connectivity/common/common_main/mt6757/include/mtk_wcn_consys_hw.h
 *   [D1] /work/port/meizu-ios-research/pro7s-stock-boot-dtb.dts
 *   [D2] /work/port/meizu-ios-research/pro7s-a15-mt6757.dtsi
 *   [D3] /work/port/meizu-ios-research/pro7s-a15-board.dts
 *
 * NOTE: Standard MediaTek CG polarity (unless marked INVERSE):
 *   bit = 1 -> clock GATED (OFF / power-down)
 *   bit = 0 -> clock UNGATED (ON / running)
 *   Write (1u << bit) to *_SET to gate, (1u << bit) to *_CLR to ungate.
 */

#ifndef MTK_PRO7_CLK_PIN_DEFS_H
#define MTK_PRO7_CLK_PIN_DEFS_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MTK_BIT
#define MTK_BIT(n) (1u << (n))
#endif

/* ==========================================================================
 * 1. Physical MMIO Bases (MT6757CD / pro7s)
 * ========================================================================== */
#define MT6757_TOPCKGEN_PA          0x10000000ULL
#define MT6757_INFRACFG_AO_PA       0x10001000ULL
#define MT6757_PERICFG_PA           0x10003000ULL
#define MT6757_GPIO_PA              0x10005000ULL
#define MT6757_SCPSYS_SPM_PA        0x10006000ULL
#define MT6757_TOPRGU_PA            0x10007000ULL
#define MT6757_APXGPT_PA            0x10008000ULL
#define MT6757_EINTC_PA             0x1000B000ULL
#define MT6757_APMIXEDSYS_PA        0x1000C000ULL
#define MT6757_PWRAP_PA             0x1000D000ULL
#define MT6757_KEYPAD_PA            0x10010000ULL
#define MT6757_CLDMA_AP_AO_PA       0x10014000ULL
#define MT6757_APDMA_PA             0x11000000ULL
#define MT6757_APUART0_PA           0x11002000ULL
#define MT6757_I2C0_PA              0x11007000ULL /* logical bus 0: cam, bias, DRV2604 */
#define MT6757_SPI0_PA              0x1100A000ULL /* Goodix mTouch */
#define MT6757_BTIF_PA              0x1100C000ULL
#define MT6757_I2C5_PA              0x1100F000ULL /* logical bus 5 (APPM): RT5081/TCPC [DTB reg/name swapped!] */
#define MT6757_I2C3_PA              0x11011000ULL /* logical bus 3: BQ27532, TWL80125 [DTB reg/name swapped!] */
#define MT6757_I2C1_PA              0x11014000ULL /* logical bus 1 (IMM): ALS/PS, mag */
#define MT6757_I2C2_PA              0x11015000ULL /* logical bus 2 (IMM): CS43130, TFA98xx, IMU */
#define MT6757_I2C4_PA              0x11017000ULL /* logical bus 4 (IMM): ST FTS, FT6336GU, IMX386 RGB */
#define MT6757_AFE_PA               0x11220000ULL
#define MT6757_MSDC0_PA             0x11230000ULL
#define MT6757_SSUSB_MAC_PA         0x11270000ULL
#define MT6757_SSUSB_DEV_PA         0x11271000ULL
#define MT6757_SSUSB_SIF_PA         0x11280000ULL
#define MT6757_SSUSB_IPPC_PA        0x11280700ULL
#define MT6757_SSUSB_TPHY_PA        0x11290000ULL
#define MT6757_MFGCFG_PA            0x13000000ULL
#define MT6757_MALI_T880_PA         0x13040000ULL
#define MT6757_MMSYS_CONFIG_PA      0x14000000ULL
#define MT6757_DISP_OVL0_PA         0x1400B000ULL
#define MT6757_DISP_OVL1_PA         0x1400C000ULL
#define MT6757_DISP_OVL0_2L_PA      0x1400D000ULL
#define MT6757_DISP_OVL1_2L_PA      0x1400E000ULL
#define MT6757_DISP_RDMA0_PA        0x1400F000ULL
#define MT6757_DISP_RDMA1_PA        0x14010000ULL
#define MT6757_DSI0_PA              0x14022000ULL
#define MT6757_DSI1_PA              0x14023000ULL
#define MT6757_DISP_MUTEX_PA        0x14025000ULL
#define MT6757_CONSYS_MCU_PA        0x18070000ULL
#define MT6757_CONSYS_AHB_HIF_PA    0x180F0000ULL
#define MT6757_CAMSYS_CONFIG_PA     0x1A000000ULL
#define MT6757_SMI_LARB2_PA         0x1A001000ULL
#define MT6757_SENINF_A_PA          0x1A040000ULL
#define MT6757_CAMSV_A_PA           0x1A050000ULL

/* ==========================================================================
 * 2. TOPCKGEN (0x10000000) — Muxes, Updates, CONSYS Remap [K1, K13]
 * ========================================================================== */
#define MT6757_CLK_MODE             0x0000u
#define MT6757_CLK_CFG_UPDATE       0x0004u
#define MT6757_CLK_CFG_UPDATE1      0x0008u

#define MT6757_CLK_CFG_0            0x0040u
#define MT6757_CLK_CFG_0_SET        0x0044u
#define MT6757_CLK_CFG_0_CLR        0x0048u
#define MT6757_CLK_CFG_1            0x0050u
#define MT6757_CLK_CFG_1_SET        0x0054u
#define MT6757_CLK_CFG_1_CLR        0x0058u
#define MT6757_CLK_CFG_2            0x0060u
#define MT6757_CLK_CFG_2_SET        0x0064u
#define MT6757_CLK_CFG_2_CLR        0x0068u
#define MT6757_CLK_CFG_3            0x0070u
#define MT6757_CLK_CFG_3_SET        0x0074u
#define MT6757_CLK_CFG_3_CLR        0x0078u
#define MT6757_CLK_CFG_4            0x0080u
#define MT6757_CLK_CFG_4_SET        0x0084u
#define MT6757_CLK_CFG_4_CLR        0x0088u
#define MT6757_CLK_CFG_5            0x0090u
#define MT6757_CLK_CFG_5_SET        0x0094u
#define MT6757_CLK_CFG_5_CLR        0x0098u
#define MT6757_CLK_CFG_6            0x00A0u
#define MT6757_CLK_CFG_6_SET        0x00A4u
#define MT6757_CLK_CFG_6_CLR        0x00A8u
#define MT6757_CLK_CFG_7            0x00B0u
#define MT6757_CLK_CFG_7_SET        0x00B4u
#define MT6757_CLK_CFG_7_CLR        0x00B8u
#define MT6757_CLK_CFG_8            0x00C0u
#define MT6757_CLK_CFG_8_SET        0x00C4u
#define MT6757_CLK_CFG_8_CLR        0x00C8u
#define MT6757_CLK_CFG_9            0x00D0u
#define MT6757_CLK_CFG_9_SET        0x00D4u
#define MT6757_CLK_CFG_9_CLR        0x00D8u

/* CLK_CFG_0: AXI [1:0], MM [26:24] gate 31 upd 3 */
#define MT6757_TOP_MM_SHIFT         24u
#define MT6757_TOP_MM_MASK          (0x7u << 24)
#define MT6757_TOP_MM_PDN           MTK_BIT(31)
#define MT6757_TOP_MM_UPD           MTK_BIT(3)

/* CLK_CFG_1: MFG [25:24] gate 31 upd 7; syspll_d3 = 3 [K1] */
#define MT6757_TOP_MFG_SHIFT        24u
#define MT6757_TOP_MFG_MASK         (0x3u << 24)
#define MT6757_TOP_MFG_PDN          MTK_BIT(31)
#define MT6757_TOP_MFG_UPD          MTK_BIT(7)
#define MT6757_TOP_MFG_SEL_26M      0u
#define MT6757_TOP_MFG_SEL_MMPLL    1u
#define MT6757_TOP_MFG_SEL_UNIVPLL_D3 2u
#define MT6757_TOP_MFG_SEL_SYSPLL_D3  3u

/* CLK_CFG_2: CAMTG [1:0] gate 7 upd 8; UART [8] gate 15 upd 9; SPI [17:16] gate 23 upd 10 */
#define MT6757_TOP_CAMTG_PDN        MTK_BIT(7)
#define MT6757_TOP_UART_PDN         MTK_BIT(15)
#define MT6757_TOP_SPI_PDN          MTK_BIT(23)

/* CLK_CFG_3: IMG [0] gate 7; MSDC50_0_HCLK [9:8] upd 12; MSDC50_0 [19:16] gate 23 upd 13 */
#define MT6757_TOP_MSDC50_0_PDN     MTK_BIT(23)
#define MT6757_TOP_MSDC50_0_UPD     MTK_BIT(13)

/* CLK_CFG_4: AUDIO [17:16] gate 23 upd 17; AUD_INTBUS [25:24] gate 31 upd 18 */
#define MT6757_TOP_AUDIO_PDN        MTK_BIT(23)
#define MT6757_TOP_AUD_INTBUS_PDN   MTK_BIT(31)

/* CLK_CFG_7: SSUSB_TOP_SYS [8] gate 15 upd 28; SSUSB_TOP_XHCI [16] gate 23 upd 29; USB_TOP [24] gate 31 upd 30 */
#define MT6757_TOP_SSUSB_SYS_PDN    MTK_BIT(15)
#define MT6757_TOP_SSUSB_XHCI_PDN   MTK_BIT(23)
#define MT6757_TOP_USB_TOP_PDN      MTK_BIT(31)

/* CLK_CFG_8: I2C [17:16] gate 23 CLK_CFG_UPDATE1 bit 1 */
#define MT6757_TOP_I2C_PDN          MTK_BIT(23)
#define MT6757_TOP_I2C_UPD1         MTK_BIT(1)

/* CONSYS offsets relative to TOPCKGEN (0x10000000) [K13] */
#define MT6757_CONSYS_TOP_CLKCG_SET 0x0054u
#define MT6757_CONSYS_TOP_CLKCG_CLR 0x0084u
#define MT6757_CONSYS_EMI_MAPPING   0x1380u
#define MT6757_CONSYS_AP2CONN_OSC_EN 0x1F00u
#define MT6757_CONSYS_AP2CONN_WAKEUP MTK_BIT(0)

/* APMIXEDSYS (0x1000C000) MIPI 26M clock bits for DSI0/DSI1 [ddp_clkmgr.c] */
#define MT6757_AP_PLL_CON0          0x0000u
#define MT6757_AP_PLL_MIPI26M_DSI0  MTK_BIT(16)
#define MT6757_AP_PLL_MIPI26M_DSI1  MTK_BIT(17)

/* ==========================================================================
 * 3. INFRACFG_AO (0x10001000) — MODULE_SW_CG_0/1/2 & Bus Protection [K1, K2]
 * ========================================================================== */
#define MT6757_INFRA_SW_CG_0_SET    0x0080u
#define MT6757_INFRA_SW_CG_0_CLR    0x0084u
#define MT6757_INFRA_SW_CG_0_STA    0x0090u
#define MT6757_INFRA_SW_CG_1_SET    0x0088u
#define MT6757_INFRA_SW_CG_1_CLR    0x008Cu
#define MT6757_INFRA_SW_CG_1_STA    0x0094u
#define MT6757_INFRA_SW_CG_2_SET    0x00A4u
#define MT6757_INFRA_SW_CG_2_CLR    0x00A8u
#define MT6757_INFRA_SW_CG_2_STA    0x00ACu

/* Stock Linux CG_BOOTUP_PDN masks written to *_SET (1 = GATED/OFF, 0 = KEPT ON) [K1] */
#define MT6757_INFRA0_BOOT_PDN_MASK 0xC7BFBF90u
#define MT6757_INFRA1_BOOT_PDN_MASK 0x7A6FC876u
#define MT6757_INFRA2_BOOT_PDN_MASK 0xFFFFFEE3u

/* MODULE_SW_CG_0 bits (0x080/0x084/0x090) */
#define MT6757_CG0_PMIC_TMR         0u  /* bootup: ON  */
#define MT6757_CG0_PMIC_AP          1u  /* bootup: ON  (PWRAP 0x1000D000) */
#define MT6757_CG0_PMIC_MD          2u  /* bootup: ON  */
#define MT6757_CG0_PMIC_CONN        3u  /* bootup: ON  */
#define MT6757_CG0_SEJ              5u  /* bootup: ON  */
#define MT6757_CG0_APXGPT           6u  /* bootup: ON  (0x10008000) */
#define MT6757_CG0_ICUSB            8u  /* bootup: OFF */
#define MT6757_CG0_GCE              9u  /* bootup: OFF */
#define MT6757_CG0_THERM            10u /* bootup: OFF */
#define MT6757_CG0_I2C0             11u /* bootup: OFF (HW I2C0 -> logical bus 0 @ 0x11007000) */
#define MT6757_CG0_I2C1             12u /* bootup: OFF (HW I2C1) */
#define MT6757_CG0_I2C2             13u /* bootup: OFF (HW I2C2) */
#define MT6757_CG0_I2C3             14u /* bootup: ON  (HW I2C3 -> logical bus 5 APPM @ 0x1100F000!) */
#define MT6757_CG0_PWM_HCLK         15u /* bootup: OFF */
#define MT6757_CG0_PWM              21u /* bootup: OFF */
#define MT6757_CG0_UART0            22u /* bootup: ON  (APUART0 0x11002000) */
#define MT6757_CG0_UART1            23u /* bootup: OFF */
#define MT6757_CG0_UART2            24u /* bootup: OFF */
#define MT6757_CG0_UART3            25u /* bootup: OFF */
#define MT6757_CG0_BTIF             31u /* bootup: OFF (0x1100C000) */

/* MODULE_SW_CG_1 bits (0x088/0x08C/0x094) */
#define MT6757_CG1_SPI0             1u  /* bootup: OFF (0x1100A000 Goodix) */
#define MT6757_CG1_MSDC0            2u  /* bootup: OFF in Linux PDN (LK leaves ON for boot!) */
#define MT6757_CG1_MSDC1            4u  /* bootup: OFF */
#define MT6757_CG1_MSDC2            5u  /* bootup: OFF */
#define MT6757_CG1_MSDC3            6u  /* bootup: OFF */
#define MT6757_CG1_GCPU             8u  /* bootup: ON  */
#define MT6757_CG1_TRNG             9u  /* bootup: ON  */
#define MT6757_CG1_AUXADC           10u /* bootup: ON  */
#define MT6757_CG1_CPUM             11u /* bootup: OFF */
#define MT6757_CG1_AP_DMA           18u /* bootup: OFF (I2C DMA + BTIF APDMA!) */
#define MT6757_CG1_XIU              19u /* bootup: OFF */
#define MT6757_CG1_DEVICE_APC       20u /* bootup: ON  */
#define MT6757_CG1_XIU2AHB          21u /* bootup: OFF */
#define MT6757_CG1_CCIF_AP          23u /* bootup: ON  */
#define MT6757_CG1_DEBUGSYS         24u /* bootup: ON  */
#define MT6757_CG1_AUDIO            25u /* bootup: OFF (MTK_AFE 0x11220000!) */
#define MT6757_CG1_CCIF_MD          26u /* bootup: ON  */
#define MT6757_CG1_DRAMC_F26M       31u /* bootup: ON  */

/* MODULE_SW_CG_2 bits (0x0A4/0x0A8/0x0AC) */
#define MT6757_CG2_IRTX             0u  /* bootup: OFF */
#define MT6757_CG2_SSUSB_TOP        1u  /* bootup: OFF (SSUSB 0x11270000..0x11290000!) */
#define MT6757_CG2_DISP_PWM         2u  /* bootup: ON  */
#define MT6757_CG2_CLDMA_BCLK       3u  /* bootup: ON  (CLDMA 0x10014000) */
#define MT6757_CG2_AUDIO_26M_BCLK   4u  /* bootup: ON  */
#define MT6757_CG2_SPI1             6u  /* bootup: OFF */
#define MT6757_CG2_I2C4             7u  /* bootup: OFF (HW I2C4 -> logical bus 3 @ 0x11011000!) */
#define MT6757_CG2_MODEM_TEMP_SHARE 8u  /* bootup: ON  */
#define MT6757_CG2_SPI2             9u  /* bootup: OFF */
#define MT6757_CG2_SPI3             10u /* bootup: OFF */
#define MT6757_CG2_I2C5             18u /* bootup: OFF (HW I2C5 -> logical bus 8 @ 0x11016000) */
#define MT6757_CG2_I2C5_ARB         19u /* bootup: OFF (arbiter for logical I2C4 & I2C8!) */
#define MT6757_CG2_I2C5_IMM         20u /* bootup: OFF (HW I2C5_IMM -> logical bus 4 @ 0x11017000!) */
#define MT6757_CG2_I2C1_ARB         21u /* bootup: OFF (arbiter for logical I2C1 & I2C6!) */
#define MT6757_CG2_I2C1_IMM         22u /* bootup: OFF (HW I2C1_IMM -> logical bus 1 @ 0x11014000!) */
#define MT6757_CG2_I2C2_ARB         23u /* bootup: OFF (arbiter for logical I2C2 & I2C7!) */
#define MT6757_CG2_I2C2_IMM         24u /* bootup: OFF (HW I2C2_IMM -> logical bus 2 @ 0x11015000!) */
#define MT6757_CG2_SPI4             25u /* bootup: OFF */
#define MT6757_CG2_SPI5             26u /* bootup: OFF */

/* Logical-bus -> exact INFRACFG_AO CG CLR masks (VERIFIED against pro7s-a15-mt6757.dtsi!) */
#define MT6757_LOG_I2C0_CG0_MASK    MTK_BIT(MT6757_CG0_I2C0)
#define MT6757_LOG_I2C1_CG2_MASK    (MTK_BIT(MT6757_CG2_I2C1_IMM) | MTK_BIT(MT6757_CG2_I2C1_ARB))
#define MT6757_LOG_I2C2_CG2_MASK    (MTK_BIT(MT6757_CG2_I2C2_IMM) | MTK_BIT(MT6757_CG2_I2C2_ARB))
#define MT6757_LOG_I2C3_CG2_MASK    MTK_BIT(MT6757_CG2_I2C4)     /* logical I2C3 @ 0x11011000 uses HW I2C4! */
#define MT6757_LOG_I2C4_CG2_MASK    (MTK_BIT(MT6757_CG2_I2C5_IMM) | MTK_BIT(MT6757_CG2_I2C5_ARB)) /* logical I2C4 @ 0x11017000 uses HW I2C5_IMM! */
#define MT6757_LOG_I2C5_CG0_MASK    MTK_BIT(MT6757_CG0_I2C3)     /* logical I2C5 APPM @ 0x1100F000 uses HW I2C3! */

/* INFRA_TOPAXI Bus Protection Registers [K2] */
#define MT6757_INFRA_TOPAXI_PROT_EN      0x0220u
#define MT6757_INFRA_TOPAXI_PROT_STA0    0x0224u
#define MT6757_INFRA_TOPAXI_PROT_STA1    0x0228u
#define MT6757_INFRA_TOPAXI_PROT_EN_1    0x0250u
#define MT6757_INFRA_TOPAXI_PROT_STA0_1  0x0254u
#define MT6757_INFRA_TOPAXI_PROT_STA1_1  0x0258u

/* In INFRA_TOPAXI_PROT_EN (0x220) / STA1 (0x228) */
#define MT6757_PROT_DIS_MASK             (MTK_BIT(1)  | MTK_BIT(2))
#define MT6757_PROT_CONN_MASK            (MTK_BIT(13) | MTK_BIT(14))
#define MT6757_PROT_MFG_MASK             (MTK_BIT(21) | MTK_BIT(22))
/* In INFRA_TOPAXI_PROT_EN_1 (0x250) / STA1_1 (0x258) */
#define MT6757_PROT1_MDSYS_INTF_MASK     (MTK_BIT(3)  | MTK_BIT(4))
#define MT6757_PROT1_MD1_MASK            (0x3Fu << 16) /* bits 16..21 */
#define MT6757_PROT1_C2K_MASK            (0x7u  << 22) /* bits 22..24 */

/* ==========================================================================
 * 4. SCPSYS / SPM MTCMOS Power Domains (0x10006000) [K2]
 * ========================================================================== */
#define MT6757_SPM_POWERON_CONFIG_EN     0x0000u
#define MT6757_SPM_PROJECT_CODE          0x0B16u
#define MT6757_SPM_PWR_ENABLE_VAL        ((MT6757_SPM_PROJECT_CODE << 16) | 1u)
#define MT6757_SPM_PWR_STATUS            0x0180u
#define MT6757_SPM_PWR_STATUS_2ND        0x0184u

#define MT6757_SPM_VDE_PWR_CON           0x0300u
#define MT6757_SPM_VEN_PWR_CON           0x0304u
#define MT6757_SPM_ISP_PWR_CON           0x0308u
#define MT6757_SPM_DIS_PWR_CON           0x030Cu
#define MT6757_SPM_AUDIO_PWR_CON         0x0314u
#define MT6757_SPM_MD1_PWR_CON           0x0320u
#define MT6757_SPM_C2K_PWR_CON           0x0328u
#define MT6757_SPM_CONN_PWR_CON          0x032Cu
#define MT6757_SPM_MFG_ASYNC_PWR_CON     0x0334u
#define MT6757_SPM_MFG_PWR_CON           0x0338u
#define MT6757_SPM_MFG_CORE0_PWR_CON     0x033Cu
#define MT6757_SPM_MFG_CORE1_PWR_CON     0x0340u
#define MT6757_SPM_CAM_PWR_CON           0x0344u
#define MT6757_SPM_MDSYS_INTF_PWR_CON    0x0360u
#define MT6757_SPM_MD_EXT_BUCK_ISO       0x0390u
#define MT6757_SPM_MD1_OUTPUT_PISO_IZ    0x03B4u
#define MT6757_SPM_SW_RSV_7              0x0650u

/* Common *_PWR_CON control bits */
#define MT6757_PWR_RST_B                 MTK_BIT(0)
#define MT6757_PWR_ISO                   MTK_BIT(1)
#define MT6757_PWR_ON                    MTK_BIT(2)
#define MT6757_PWR_ON_2ND                MTK_BIT(3)
#define MT6757_PWR_CLK_DIS               MTK_BIT(4)

/* PWR_STATUS / PWR_STATUS_2ND masks */
#define MT6757_STA_MD1                   MTK_BIT(0)
#define MT6757_STA_CONN                  MTK_BIT(1)
#define MT6757_STA_DPY                   MTK_BIT(2)
#define MT6757_STA_DIS                   MTK_BIT(3)
#define MT6757_STA_MFG                   MTK_BIT(4)
#define MT6757_STA_ISP                   MTK_BIT(5)
#define MT6757_STA_IFR                   MTK_BIT(6)
#define MT6757_STA_VDE                   MTK_BIT(7)
#define MT6757_STA_VEN                   MTK_BIT(21)
#define MT6757_STA_MFG_ASYNC             MTK_BIT(23)
#define MT6757_STA_AUDIO                 MTK_BIT(24)
#define MT6757_STA_CAM                   MTK_BIT(27)
#define MT6757_STA_C2K                   MTK_BIT(28)
#define MT6757_STA_MDSYS_INTF            MTK_BIT(29)
#define MT6757_STA_MFG_CORE1             MTK_BIT(30)
#define MT6757_STA_MFG_CORE0             MTK_BIT(31)

/* Non-CPU SRAM PDN & ACK masks inside each *_PWR_CON */
#define MT6757_DIS_SRAM_PDN              MTK_BIT(8)
#define MT6757_DIS_SRAM_PDN_ACK          MTK_BIT(12)
#define MT6757_MFG_SRAM_PDN              MTK_BIT(8)
#define MT6757_MFG_SRAM_PDN_ACK          MTK_BIT(16)
#define MT6757_MFG_CORE_SRAM_PDN         MTK_BIT(5)
#define MT6757_MFG_CORE_SRAM_PDN_ACK     MTK_BIT(6)
#define MT6757_ISP_SRAM_PDN              (0x3u << 8)
#define MT6757_ISP_SRAM_PDN_ACK          (0x3u << 12)
#define MT6757_CAM_SRAM_PDN              (0x3u << 8)
#define MT6757_CAM_SRAM_PDN_ACK          (0x3u << 12)
#define MT6757_AUDIO_SRAM_PDN            (0xFu << 8)
#define MT6757_AUDIO_SRAM_PDN_ACK        (0xFu << 12)
#define MT6757_MD1_SRAM_PDN              MTK_BIT(8)

/* ==========================================================================
 * 5. Subsystem Clock Gate Registers (MFGCFG, MMSYS, CAMSYS, AUDIO) [K1]
 * ========================================================================== */
/* MFGCFG (0x13000000) */
#define MT6757_MFG_CG_STA                0x0000u
#define MT6757_MFG_CG_SET                0x0004u
#define MT6757_MFG_CG_CLR                0x0008u
#define MT6757_MFG_CG_BG3D               MTK_BIT(0)

/* MMSYS_CONFIG (0x14000000) */
#define MT6757_MMSYS_CG_CON0             0x0100u
#define MT6757_MMSYS_CG_SET0             0x0104u
#define MT6757_MMSYS_CG_CLR0             0x0108u
#define MT6757_MMSYS_CG_CON1             0x0110u
#define MT6757_MMSYS_CG_SET1             0x0114u
#define MT6757_MMSYS_CG_CLR1             0x0118u
/* NOTE: DUMMY_CG registers are NO_SETCLR and INVERSE (1 = ON, 0 = OFF)! [K1] */
#define MT6757_MMSYS_DUMMY_CG0           0x08A8u
#define MT6757_MMSYS_DUMMY_CG1           0x08ACu

#define MT6757_MM0_BOOT_PDN_MASK         0xFFFFFFF8u /* keeps SMI_COMMON/LARB0/LARB4 ON */
#define MT6757_MM1_BOOT_PDN_MASK         0x0003FC3Fu /* keeps DSI0/DSI1 ON */
#define MT6757_MM_DUMMY0_BOOT_ON_MASK    0xFFFFBFF8u
#define MT6757_MM_DUMMY1_BOOT_ON_MASK    0x0000403Fu

/* MMSYS CG0 bits (0x100/104/108, 0 = ON) */
#define MT6757_MM0_SMI_COMMON            0u
#define MT6757_MM0_SMI_LARB0             1u
#define MT6757_MM0_SMI_LARB4             2u

/* MMSYS DUMMY_CG0 bits (0x8A8, INVERSE: 1 = ON, 0 = OFF!) */
#define MT6757_MMD0_DISP_OVL0            15u
#define MT6757_MMD0_DISP_OVL1            16u
#define MT6757_MMD0_DISP_OVL0_2L         17u
#define MT6757_MMD0_DISP_OVL1_2L         18u
#define MT6757_MMD0_DISP_RDMA0           19u
#define MT6757_MMD0_DISP_RDMA1           20u
#define MT6757_MMD0_DISP_RDMA2           21u

/* MMSYS CG1 bits (0x110/114/118, 0 = ON) */
#define MT6757_MM1_DSI0_MM               6u
#define MT6757_MM1_DSI0_INTF             7u
#define MT6757_MM1_DSI1_MM               8u
#define MT6757_MM1_DSI1_INTF             9u
#define MT6757_MM1_DPI_MM                10u
#define MT6757_MM1_DPI_INTF              11u

/* CAMSYS (0x1A000000) */
#define MT6757_CAMSYS_CG_STA             0x0000u
#define MT6757_CAMSYS_CG_SET             0x0004u
#define MT6757_CAMSYS_CG_CLR             0x0008u
#define MT6757_CAM_BOOT_PDN_MASK         0x00001FC1u
#define MT6757_CAM_CG_LARB2              0u
#define MT6757_CAM_CG_CAMSYS             6u
#define MT6757_CAM_CG_CAMTG              7u
#define MT6757_CAM_CG_SENINF             8u
#define MT6757_CAM_CG_CAMSV0             9u
#define MT6757_CAM_CG_CAMSV1             10u
#define MT6757_CAM_CG_CAMSV2             11u
#define MT6757_CAM_CG_TSF                12u

/* AUDIO (0x11220000, NO_SETCLR: RMW, 1 = GATED, 0 = ON) [K1] */
#define MT6757_AUDIO_TOP_CON0            0x0000u
#define MT6757_AUD0_BOOT_PDN_MASK        0x0F0C0304u
#define MT6757_AUD0_AFE                  2u
#define MT6757_AUD0_I2S                  6u  /* bootup: ON */
#define MT6757_AUD0_22M                  8u
#define MT6757_AUD0_24M                  9u
#define MT6757_AUD0_APLL2_TUNER          18u
#define MT6757_AUD0_APLL_TUNER           19u
#define MT6757_AUD0_ADC                  24u
#define MT6757_AUD0_DAC                  25u
#define MT6757_AUD0_DAC_PREDIS           26u
#define MT6757_AUD0_TML                  27u

/* SSUSB IPPC (0x11280700) [K12] */
#define MT6757_SSUSB_IP_PW_CTRL0         0x0000u
#define MT6757_SSUSB_IP_PW_CTRL1         0x0004u
#define MT6757_SSUSB_IP_PW_CTRL2         0x0008u
#define MT6757_SSUSB_IP_PW_CTRL3         0x000Cu
#define MT6757_SSUSB_IP_PW_STS1          0x0010u
#define MT6757_SSUSB_IP_SW_RST           MTK_BIT(0)
#define MT6757_SSUSB_IP_HOST_PDN         MTK_BIT(0)
#define MT6757_SSUSB_IP_DEV_PDN          MTK_BIT(0)
#define MT6757_SSUSB_IP_PCIE_PDN         MTK_BIT(0)

/* CONSYS reset inside TOPRGU (0x10007000) [K13] */
#define MT6757_TOPRGU_CONSYS_SW_RST      0x0018u
#define MT6757_CONSYS_SW_RST_BIT         MTK_BIT(12)
#define MT6757_CONSYS_SW_RST_KEY         (0x88u << 24)

/* ==========================================================================
 * 6. MT6355 PMIC Display Rail Registers (via PWRAP WACS2 ONLY!) [K8..K11]
 *    WARNING: Read-only by default in XNU! Do NOT write without explicit opt-in.
 * ========================================================================== */
/* Main AMOLED d53g_fhd_dsi_cmd_sec (hw > 6 = M1792L) */
#define MT6355_REG_LDO_VMCH_CON0         0x1814u /* [0]=1 enable */
#define MT6355_REG_DLDO_ANA_CON12        0x1A40u /* [11:8]=0x0D (VMCH 3.3V) */
#define MT6355_REG_LDO_VCAMD2_CON0       0x1708u /* hw<=6 only; M1792L uses ENP bias */
#define MT6355_REG_SLDO14_ANA_CON4       0x1A74u /* hw<=6 only; [11:8]=0x0C */
/* Rear AMOLED rm67162_hvga_vdo_m1791 (M1792L, hw_version == 20) */
#define MT6355_REG_LDO_VMIPI_CON0        0x1730u /* [0]=1 RG_LDO_VMIPI_EN */
#define MT6355_REG_LDO_VMIPI_OP_EN       0x1732u /* [0]=1 RG_LDO_VMIPI_SW_OP_EN */
#define MT6355_REG_SLDO20_ANA_CON8       0x1A5Cu /* [11:8]=0x0C (vmipi_idx[1]=12 -> 1.8V!) */
/* Common always-on PMIC rails */
#define MT6355_REG_LDO_VIO18_CON0        0x1614u
#define MT6355_REG_LDO_VUSB33_CON0_0     0x167Au

/* ==========================================================================
 * 7. GPIO Controller (0x10005000) Layout & Exact PRO 7 Pin Table [K4..K7, D3]
 * ========================================================================== */
#define MT6757_GPIO_MAX                  194u /* GPIO0..GPIO193 */
#define MT6757_GPIO_REG_BITS             32u
#define MT6757_GPIO_MODE_BITS            4u
#define MT6757_GPIO_MODES_PER_REG        8u

#define MT6757_GPIO_DIR_BASE             0x0000u /* VAL_REGS dir[7],  stride 0x10 */
#define MT6757_GPIO_DOUT_BASE            0x0100u /* VAL_REGS dout[7], stride 0x10 */
#define MT6757_GPIO_DIN_BASE             0x0200u /* VAL_REGS din[7],  stride 0x10 */
#define MT6757_GPIO_MODE_BASE            0x0300u /* VAL_REGS mode[25], stride 0x10 */
#define MT6757_GPIO_REG_STRIDE           0x0010u
#define MT6757_GPIO_OFF_VAL              0x0000u
#define MT6757_GPIO_OFF_SET              0x0004u
#define MT6757_GPIO_OFF_RST              0x0008u
#define MT6757_GPIO_OFF_MWR              0x000Cu /* optional MWR update-enable reg */

/* Verified Meizu PRO 7 Standard (M1792L) pin assignments [K7, D3] */
#define PRO7_PIN_IMU_IRQ                 1u   /* mode 0, EINT1  (ICM20608D / LSM6DS3) */
#define PRO7_PIN_ALS_IRQ                 3u   /* mode 0, EINT3  (APDS9922 / STK3311SR) */
#define PRO7_PIN_RT5081_IRQ              4u   /* mode 0, EINT4  (sub-PMIC falling) */
#define PRO7_PIN_BQ27532_INT             5u   /* mode 0, EINT5  (fuel gauge falling) */
#define PRO7_PIN_MAIN_TP_IRQ             6u   /* mode 0, EINT6  (ST FTS level-low) */
#define PRO7_PIN_MAIN_LCD_DVDD18         7u   /* mode 0, output (DVDD1V8 / main TP V18) */
#define PRO7_PIN_SUB_TP_IRQ              9u   /* mode 0, EINT9  (FT6336GU falling) */
#define PRO7_PIN_GOODIX_IRQ              10u  /* mode 0, EINT10 (mTouch rising) */
#define PRO7_PIN_CS43130_IRQ             11u  /* mode 0, EINT11 (falling) */
#define PRO7_PIN_TFA98XX_IRQ             12u  /* mode 0, EINT12 (falling) */
#define PRO7_PIN_CS43130_RST             14u  /* mode 0, output (active-high) */
#define PRO7_PIN_CS43130_VA_VCP_18_EN    16u  /* mode 0, output (va_1v8 & vcp_1v8) */
#define PRO7_PIN_I2S1_BCK                18u  /* mode 6: I2S1_BCK (CS43130) */
#define PRO7_PIN_I2S1_LRCK               19u  /* mode 6: I2S1_LRCK (CS43130) */
#define PRO7_PIN_I2S1_DO                 20u  /* mode 6: I2S1_DO (CS43130) */
#define PRO7_PIN_I2S2_DI                 24u  /* mode 6: I2S2_DI */
#define PRO7_PIN_I2S3_BCK                26u  /* mode 6: I2S3_BCK */
#define PRO7_PIN_TCPC_VCONN              42u  /* mode 0 (RT5081 TCPC) */
#define PRO7_PIN_DSI0_TE                 44u  /* mode 1: DSI_TE (main Samsung AMOLED) */
#define PRO7_PIN_I2C5_SCL                47u  /* mode 1: SCL_APPM */
#define PRO7_PIN_I2C5_SDA                48u  /* mode 1: SDA_APPM */
#define PRO7_PIN_I2C3_SCL                49u  /* mode 1: SCL3 */
#define PRO7_PIN_I2C3_SDA                50u  /* mode 1: SDA3 */
#define PRO7_PIN_TFA98XX_RST             51u  /* mode 0, output (active-high) */
#define PRO7_PIN_MAIN_TP_RST             84u  /* mode 0, output (ST FTS) */
#define PRO7_PIN_CAM_MIPI_SWITCH         85u  /* mode 0: 0=S5K3P8SP front, 1=IMX386 mono */
#define PRO7_PIN_CAM_TWL80125_EN         87u  /* mode 0, output (camera LDO enable) */
#define PRO7_PIN_TCPC_IRQ                88u  /* mode 0 (RT5081 TCPC level-low) */
#define PRO7_PIN_I2C1_SDA                91u  /* mode 1: SDA1 */
#define PRO7_PIN_I2C0_SDA                92u  /* mode 1: SDA0 */
#define PRO7_PIN_I2C0_SCL                93u  /* mode 1: SCL0 */
#define PRO7_PIN_I2C1_SCL                94u  /* mode 1: SCL1 */
#define PRO7_PIN_SPI0_MI                 95u  /* mode 1: SPI0_MI (Goodix) */
#define PRO7_PIN_SPI0_CSB                96u  /* mode 1: SPI0_CSB */
#define PRO7_PIN_SPI0_MO                 97u  /* mode 1: SPI0_MO */
#define PRO7_PIN_SPI0_CLK                98u  /* mode 1: SPI0_CLK */
#define PRO7_PIN_SUB_TP_PWR              101u /* mode 0, output (FT6336GU power) */
#define PRO7_PIN_UART0_RX                105u /* mode 1: URXD0 */
#define PRO7_PIN_UART0_TX                106u /* mode 1: UTXD0 */
#define PRO7_PIN_SUB_TP_RST              107u /* mode 0, output (FT6336GU reset) */
#define PRO7_PIN_MAIN_LCD_VCI28_EN       108u /* mode 0, output (VCI 2.8V) */
#define PRO7_PIN_CAM0_RGB_RST            110u /* mode 0, output (IMX386 RGB) */
#define PRO7_PIN_CAM2_MONO_RST           111u /* mode 0, output (IMX386 Mono) */
#define PRO7_PIN_I2C2_SCL                112u /* mode 1: SCL2 */
#define PRO7_PIN_I2C2_SDA                113u /* mode 1: SDA2 */
#define PRO7_PIN_GOODIX_RST              115u /* mode 0, output (active-low) */
#define PRO7_PIN_DRV2604_EN              117u /* mode 0, output (active-high) */
#define PRO7_PIN_CAM1_FRONT_RST          118u /* mode 0, output (S5K3P8SP) */
#define PRO7_PIN_PWRAP_SPI0_MI           152u /* mode 1: PWRAP_SPI0_MI (EINT150) */
#define PRO7_PIN_MAIN_LCD_VIO18_EN       157u /* mode 0, output (VIO 1.8V) */
#define PRO7_PIN_MAIN_LCD_RST            158u /* mode 1: LCM_RST (or mode 0 GPIO) */
#define PRO7_PIN_MSDC0_DAT0              178u /* mode 1..189: MSDC0 8-bit HS400 */
#define PRO7_PIN_MSDC0_CLK               179u /* mode 1 */
#define PRO7_PIN_MSDC0_CMD               180u /* mode 1 */
#define PRO7_PIN_MSDC0_RSTB              185u /* mode 1 */
#define PRO7_PIN_MSDC0_DSL               189u /* mode 1 */
#define PRO7_PIN_DSI1_TE                 190u /* mode 1: DSI1_TE (rear RM67162) */
#define PRO7_PIN_SUB_LCD_RST             191u /* mode 0: rear RM67162 reset */
#define PRO7_PIN_I2C4_SCL                192u /* mode 1: SCL4 */
#define PRO7_PIN_I2C4_SDA                193u /* mode 1: SDA4 */

/* CS43130 I2S1_MCK alternate pin: GPIO11 mode 3 (NOTE: conflicts with EINT11 on PRO 7!) */
#define PRO7_ALT_I2S1_MCK_PIN            11u
#define PRO7_ALT_I2S1_MCK_MODE           3u

/* ==========================================================================
 * 8. Compile-Time Layout Checks & Pure Freestanding Inline Helpers
 * ========================================================================== */
_Static_assert((MT6757_GPIO_MAX <= 7u * MT6757_GPIO_REG_BITS), "dir/dout/din banks overflow");
_Static_assert((MT6757_GPIO_MAX <= 25u * MT6757_GPIO_MODES_PER_REG), "mode banks overflow");
_Static_assert((MT6757_GPIO_MODE_BASE + 24u * MT6757_GPIO_REG_STRIDE + 0x0Cu) < 0x1000u,
               "GPIO_REGS must fit within 4 KiB page");

typedef struct {
    uint32_t (*rd32)(void *ctx, uint32_t offset);
    void     (*wr32)(void *ctx, uint32_t offset, uint32_t val);
    void     *ctx;
} mtk_pro7_mmio_ops_t;

#if defined(__GNUC__) || defined(__clang__)
#define MTK_PRO7_INLINE static inline __attribute__((unused))
#else
#define MTK_PRO7_INLINE static inline
#endif

MTK_PRO7_INLINE uint32_t mt6757_gpio_bank_off(uint32_t base, uint32_t pin) {
    return base + (pin / MT6757_GPIO_REG_BITS) * MT6757_GPIO_REG_STRIDE;
}

MTK_PRO7_INLINE uint32_t mt6757_gpio_mode_off(uint32_t pin) {
    return MT6757_GPIO_MODE_BASE + (pin / MT6757_GPIO_MODES_PER_REG) * MT6757_GPIO_REG_STRIDE;
}

MTK_PRO7_INLINE bool mt6757_gpio_set_dir(const mtk_pro7_mmio_ops_t *gpio, uint32_t pin, bool out) {
    if (!gpio || !gpio->wr32 || pin >= MT6757_GPIO_MAX) {
        return false;
    }
    uint32_t off = mt6757_gpio_bank_off(MT6757_GPIO_DIR_BASE, pin) +
                   (out ? MT6757_GPIO_OFF_SET : MT6757_GPIO_OFF_RST);
    gpio->wr32(gpio->ctx, off, MTK_BIT(pin % MT6757_GPIO_REG_BITS));
    return true;
}

MTK_PRO7_INLINE bool mt6757_gpio_set_out(const mtk_pro7_mmio_ops_t *gpio, uint32_t pin, bool high) {
    if (!gpio || !gpio->wr32 || pin >= MT6757_GPIO_MAX) {
        return false;
    }
    uint32_t off = mt6757_gpio_bank_off(MT6757_GPIO_DOUT_BASE, pin) +
                   (high ? MT6757_GPIO_OFF_SET : MT6757_GPIO_OFF_RST);
    gpio->wr32(gpio->ctx, off, MTK_BIT(pin % MT6757_GPIO_REG_BITS));
    return true;
}

MTK_PRO7_INLINE bool mt6757_gpio_get_in(const mtk_pro7_mmio_ops_t *gpio, uint32_t pin, bool *high_out) {
    if (!gpio || !gpio->rd32 || !high_out || pin >= MT6757_GPIO_MAX) {
        return false;
    }
    uint32_t v = gpio->rd32(gpio->ctx, mt6757_gpio_bank_off(MT6757_GPIO_DIN_BASE, pin));
    *high_out = ((v >> (pin % MT6757_GPIO_REG_BITS)) & 1u) != 0u;
    return true;
}

MTK_PRO7_INLINE bool mt6757_gpio_set_mode_rmw(const mtk_pro7_mmio_ops_t *gpio, uint32_t pin, uint32_t mode) {
    if (!gpio || !gpio->rd32 || !gpio->wr32 || pin >= MT6757_GPIO_MAX || mode > 7u) {
        return false;
    }
    uint32_t off = mt6757_gpio_mode_off(pin) + MT6757_GPIO_OFF_VAL;
    uint32_t shift = (pin % MT6757_GPIO_MODES_PER_REG) * MT6757_GPIO_MODE_BITS;
    uint32_t v = gpio->rd32(gpio->ctx, off);
    v = (v & ~(0xFu << shift)) | (mode << shift);
    gpio->wr32(gpio->ctx, off, v);
    return true;
}

/* Ungate helper for INFRACFG_AO SW_CG_{0,1,2}: writes mask to CLR register and verifies STA clears. */
MTK_PRO7_INLINE bool mt6757_infra_cg_ungate(const mtk_pro7_mmio_ops_t *infra,
                                          uint32_t bank, uint32_t mask, uint32_t max_spins) {
    if (!infra || !infra->rd32 || !infra->wr32 || bank > 2u) {
        return false;
    }
    uint32_t clr = (bank == 0u) ? MT6757_INFRA_SW_CG_0_CLR :
                   (bank == 1u) ? MT6757_INFRA_SW_CG_1_CLR : MT6757_INFRA_SW_CG_2_CLR;
    uint32_t sta = (bank == 0u) ? MT6757_INFRA_SW_CG_0_STA :
                   (bank == 1u) ? MT6757_INFRA_SW_CG_1_STA : MT6757_INFRA_SW_CG_2_STA;
    infra->wr32(infra->ctx, clr, mask);
    for (uint32_t i = 0u; i < max_spins; i++) {
        if ((infra->rd32(infra->ctx, sta) & mask) == 0u) {
            return true;
        }
    }
    return (infra->rd32(infra->ctx, sta) & mask) == 0u;
}

MTK_PRO7_INLINE bool mt6757_infra_cg_is_gated(const mtk_pro7_mmio_ops_t *infra,
                                            uint32_t bank, uint32_t bit, bool *gated_out) {
    if (!infra || !infra->rd32 || !gated_out || bank > 2u || bit >= 32u) {
        return false;
    }
    uint32_t sta = (bank == 0u) ? MT6757_INFRA_SW_CG_0_STA :
                   (bank == 1u) ? MT6757_INFRA_SW_CG_1_STA : MT6757_INFRA_SW_CG_2_STA;
    *gated_out = ((infra->rd32(infra->ctx, sta) >> bit) & 1u) != 0u;
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_CLK_PIN_DEFS_H */

/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_vcodec_hw_defs.h — 100% Silicon-Verified Meizu PRO 7 Standard
 * (pro7s / M1792L, MT6757CD "Olympus" / SMI_OLY) Hardware Video Codec
 * (VDEC / VENC / JPGENC / JPGDEC / SYS_VDE / SYS_VEN / SMI_COMMON /
 *  SMI_LARB1 / SMI_LARB3 / M4U) hardware definitions & freestanding C11 helpers.
 *
 * ZERO guessed addresses. ZERO UNVERIFIED constants.
 * Every physical base, IRQ, register offset, bitmask, and power sequence below
 * is cited to exact file:line in the stock PRO 7S DTB, vendor Linux 4.4 tree,
 * and live PRO 7S silicon captures:
 *
 *   [D1] /work/port/meizu-ios-research/pro7s-stock-boot-dtb.dts
 *   [D2] lab-host:/srv/forge/android/pro7s-kernel-lts44/arch/arm64/boot/dts/mediatek/mt6757.dtsi
 *   [K1] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/videocodec/mt6757/videocodec_kernel_driver.c
 *   [K2] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/videocodec/mt6757/videocodec_kernel_driver.h
 *   [K3] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757.c
 *   [K4] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757-pg.c
 *   [K5] lab-host:/srv/forge/android/pro7s-kernel-lts44/include/dt-bindings/clock/mt6757-clk.h
 *   [K6] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_reg.h
 *   [K7] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_port.h
 *   [K8] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_platform.h
 *   [K9] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_hw.c
 *  [K10] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_reg.h
 *  [K11] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_configuration.c
 *  [K12] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_common.c
 *  [K13] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/jpeg/v2/jpeg_drv_reg.h
 *  [K14] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/jpeg/v2/jpeg_drv_enc.c
 *  [K15] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/jpeg/v2/jpeg_drv_dec.c
 *  [K16] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/freqhopping/mt6757/mtk_freqhopping.c
 *  [K17] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/mmdvfs_mgr_v2.c
 *  [L1]  lab-host:/srv/forge/android/meizu-fleet/captures/pro7s-stock-20261130/interrupts.txt
 *  [L2]  lab-host:/srv/forge/android/meizu-fleet/captures/pro7s-stock-20261130/k2-console-ramoops.txt
 */

#ifndef MTK_PRO7_VCODEC_HW_DEFS_H
#define MTK_PRO7_VCODEC_HW_DEFS_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MTK_VCODEC_BIT
#define MTK_VCODEC_BIT(n) (1u << (n))
#endif

#if defined(__GNUC__) || defined(__clang__)
#define MTK_VCODEC_INLINE static inline __attribute__((unused))
#else
#define MTK_VCODEC_INLINE static inline
#endif

/* ==========================================================================
 * 1. Physical MMIO Bases & Sizes (MT6757CD / pro7s)
 *    Sources: [D1:2203-2306, 3625-3781], [D2:3146-3238], [K1:177-188, 213-214, 2500-2526]
 * ========================================================================== */

/* Supporting clock/power/bus controllers */
#define MT6757_VC_TOPCKGEN_PA           0x10000000ULL /* [D1:2288] TOPCKGEN (size 0x1000) */
#define MT6757_VC_TOPCKGEN_SIZE         0x00001000U
#define MT6757_VC_INFRACFG_AO_PA        0x10001000ULL /* [D1:775]  INFRACFG_AO / TOPAXI_PROT */
#define MT6757_VC_INFRACFG_AO_SIZE      0x00001000U
#define MT6757_VC_SCPSYS_SPM_PA         0x10006000ULL /* [D1:775]  SPM / MTCMOS */
#define MT6757_VC_SCPSYS_SPM_SIZE       0x00001000U
#define MT6757_VC_APMIXEDSYS_PA         0x1000C000ULL /* [K3:1212-1237] PLLs (MAIN/UNIV/VENC) */
#define MT6757_VC_APMIXEDSYS_SIZE       0x00001000U
#define MT6757_VC_M4U_PA                0x10205000ULL /* [D1:2203-2206] M4U IOMMU */
#define MT6757_VC_M4U_SIZE              0x00001000U
#define MT6757_VC_GCE_PA                0x10212000ULL /* [D1:2276-2278] GCE / CMDQ */
#define MT6757_VC_GCE_SIZE              0x00001000U
#define MT6757_VC_MMSYS_CONFIG_PA       0x14000000ULL /* [D1:2281] MMSYS_CONFIG (SMI_COMMON CG) */
#define MT6757_VC_MMSYS_CONFIG_SIZE     0x00001000U
#define MT6757_VC_SMI_COMMON_PA         0x14028000ULL /* [D1:3625-3627] SMI_COMMON */
#define MT6757_VC_SMI_COMMON_SIZE       0x00001000U

/* VDEC subsystem (0x16000000..0x1602FFFF) [D1:3725-3745], [D2:3146-3186], [K1:181-182] */
#define MT6757_VDEC_GCON_PA             0x16000000ULL /* [D1:3725-3727] vdec_gcon@16000000 */
#define MT6757_VDEC_GCON_SIZE           0x00010000U   /* [D1:3727] 64 KiB DTB window */
#define MT6757_SMI_LARB1_PA             0x16010000ULL /* [D1:3735-3737] smi_larb1@16010000 (VDEC) */
#define MT6757_SMI_LARB1_SIZE           0x00010000U   /* [D1:3737] 64 KiB DTB window (SMI maps 4 KiB) */
#define MT6757_SMI_LARB1_REG_SIZE       0x00001000U   /* [D1:3627] smi_common reg[2] size */
#define MT6757_VDEC_SYS_PA              0x16020000ULL /* [D1:3741-3743] vdec@16020000 (vdec_full_top) */
#define MT6757_VDEC_SYS_DTB_SIZE        0x00010000U   /* [D1:3743] 64 KiB DTB window */
#define MT6757_VDEC_SYS_ACTIVE_SIZE     0x00009000U   /* [K1:181-182] 0x16000000+0x29000 -> 0x16029000 */

/* Combined VDEC mmap region allowed by /dev/Vcodec vcodec_mmap() [K1:181-182, 2261] */
#define MT6757_VDEC_MMAP_BASE_PA        0x16000000ULL /* [K1:181] VDEC_BASE_PHY */
#define MT6757_VDEC_MMAP_SIZE           0x00029000U   /* [K1:182] VDEC_REGION (GCON+LARB1+0x9000 VDEC) */

/* Kernel-verified sub-block bases inside VDEC_SYS (0x16020000) [K1:213-214, 2513-2514]
 * NOTE: Additional VDEC sub-blocks (VDEC_VLD_TOP, VDEC_MC, VDEC_AVC_VLD, VDEC_AVC_MV,
 *       VDEC_HEVC_VLD, VDEC_HEVC_MV, VDEC_PP, VDEC_VP8_VLD, VDEC_VP6_VLD — enumerated in
 *       hal_api.h:73-91) reside inside the 0x16020000..0x16028FFF userspace mmap window
 *       and are driven directly by userspace HAL; only MISC (+0x0000) and VLD (+0x1000)
 *       offsets are explicitly defined in the PRO 7S kernel source. */
#define MT6757_VDEC_MISC_PA             (MT6757_VDEC_SYS_PA + 0x0000ULL) /* 0x16020000 [K1:2513] */
#define MT6757_VDEC_MISC_SIZE           0x00001000U
#define MT6757_VDEC_VLD_PA              (MT6757_VDEC_SYS_PA + 0x1000ULL) /* 0x16021000 [K1:2514] */
#define MT6757_VDEC_VLD_SIZE            0x00001000U

/* VENC / JPEG subsystem (0x17000000..0x17004FFF) [D1:3747-3781], [D2:3188-3238], [K1:177-178] */
#define MT6757_VENC_GCON_PA             0x17000000ULL /* [D1:3747-3749] venc_gcon@17000000 */
#define MT6757_VENC_GCON_SIZE           0x00001000U
#define MT6757_SMI_LARB3_PA             0x17001000ULL /* [D1:3755-3757] smi_larb3@17001000 (VENC/JPG) */
#define MT6757_SMI_LARB3_SIZE           0x00001000U
#define MT6757_VENC_SYS_PA              0x17002000ULL /* [D1:3761-3763], [K1:177] venc@17002000 */
#define MT6757_VENC_SYS_SIZE            0x00001000U   /* [D1:3763], [K1:178] VENC_REGION */
#define MT6757_JPGENC_PA                0x17003000ULL /* [D1:3767-3769] jpgenc@17003000 */
#define MT6757_JPGENC_SIZE              0x00001000U
#define MT6757_JPGDEC_PA                0x17004000ULL /* [D1:3775-3777] jpgdec@17004000 */
#define MT6757_JPGDEC_SIZE              0x00001000U

/* ==========================================================================
 * 2. GICv3 SPI Interrupt Numbers & INTIDs (INTID = SPI + 32)
 *    All IRQs below are IRQ_TYPE_LEVEL_LOW (DTB flag 0x08).
 *    Sources: [D1:2207, 3738, 3744, 3758, 3764, 3770, 3778], [D2:3179-3226], [L1]
 * ========================================================================== */
#define MT6757_GIC_SPI_BASE             32U
#define MT6757_GIC_SPI_TO_INTID(spi)    ((uint32_t)(spi) + MT6757_GIC_SPI_BASE)
#define MT6757_IRQ_TYPE_LEVEL_LOW       0x08U         /* [D1] / [K1:2359, 2366] IRQF_TRIGGER_LOW */

#define MT6757_IRQ_M4U_SPI              147U          /* 0x93 [D1:2207] */
#define MT6757_IRQ_M4U_INTID            179U          /* 147+32 [L1] "GICv3 179 Level m4u" */

#define MT6757_IRQ_VENC_SPI             215U          /* 0xD7 [D1:3764], [D2:3203] */
#define MT6757_IRQ_VENC_INTID           247U          /* 215+32 [L1] "GICv3 247 Level Vcodec" */

#define MT6757_IRQ_SMI_LARB3_SPI        216U          /* 0xD8 [D1:3758], [D2:3197] */
#define MT6757_IRQ_SMI_LARB3_INTID      248U          /* 216+32 */

#define MT6757_IRQ_JPGENC_SPI           217U          /* 0xD9 [D1:3770], [D2:3209] */
#define MT6757_IRQ_JPGENC_INTID         249U          /* 217+32 */

#define MT6757_IRQ_JPGDEC_SPI           218U          /* 0xDA [D1:3778], [D2:3226] */
#define MT6757_IRQ_JPGDEC_INTID         250U          /* 218+32 */

#define MT6757_IRQ_VDEC_SPI             219U          /* 0xDB [D1:3744], [D2:3185] */
#define MT6757_IRQ_VDEC_INTID           251U          /* 219+32 [L1] "GICv3 251 Level Vcodec" */

#define MT6757_IRQ_SMI_LARB1_SPI        220U          /* 0xDC [D1:3738], [D2:3179] */
#define MT6757_IRQ_SMI_LARB1_INTID      252U          /* 220+32 */

/* GCE / CMDQ hardware event IDs for VENC & JPGENC [D1:2467-2471] */
#define MT6757_GCE_EVT_VENC_DONE        0x121U
#define MT6757_GCE_EVT_JPGENC_DONE      0x123U
#define MT6757_GCE_EVT_VENC_MB_DONE     0x124U
#define MT6757_GCE_EVT_VENC_128B_DONE   0x125U

/* ==========================================================================
 * 3. SCPSYS / SPM MTCMOS Power Domains (0x10006000) & INFRA_TOPAXI_PROT (0x10001000)
 *    Sources: [K4:128-154, 213-263, 728-811, 970-1119]
 * ========================================================================== */
#define MT6757_SPM_POWERON_CONFIG_EN    0x0000U       /* [K4:128] */
#define MT6757_SPM_PROJECT_CODE         0x0B16U       /* [K4:1040] */
#define MT6757_SPM_PWR_ENABLE_KEY       ((MT6757_SPM_PROJECT_CODE << 16) | 0x1U)
#define MT6757_SPM_PWR_STATUS           0x0180U       /* [K4:129] */
#define MT6757_SPM_PWR_STATUS_2ND       0x0184U       /* [K4:130] */

#define MT6757_SPM_VDE_PWR_CON          0x0300U       /* [K4:134] */
#define MT6757_SPM_VEN_PWR_CON          0x0304U       /* [K4:135] */
#define MT6757_SPM_DIS_PWR_CON          0x030CU       /* [K4:137] parent domain for SMI_COMMON */

/* Common *_PWR_CON control bits [K4:748-808, 979-1116] */
#define MT6757_SPM_PWR_RST_B            MTK_VCODEC_BIT(0)
#define MT6757_SPM_PWR_ISO              MTK_VCODEC_BIT(1)
#define MT6757_SPM_PWR_ON               MTK_VCODEC_BIT(2)
#define MT6757_SPM_PWR_ON_2ND           MTK_VCODEC_BIT(3)
#define MT6757_SPM_PWR_CLK_DIS          MTK_VCODEC_BIT(4)

/* PWR_STATUS / PWR_STATUS_2ND masks [K4:213, 217-218] */
#define MT6757_SPM_STA_DIS              MTK_VCODEC_BIT(3)  /* SYS_DIS */
#define MT6757_SPM_STA_VDE              MTK_VCODEC_BIT(7)  /* SYS_VDE */
#define MT6757_SPM_STA_VEN              MTK_VCODEC_BIT(21) /* SYS_VEN */

/* SRAM PDN & ACK masks inside *_PWR_CON [K4:239-241, 255-263]
 * CRITICAL: Both VDE and VEN SRAM PDN delay IPs require hf_fmm_ck (mm_sel) active!
 * CRITICAL: SYS_VEN has 4 SRAM banks (bits 8..11 / ack bits 12..15) cleared ONE-BY-ONE
 *           on power-on, each waiting for its own ACK bit to clear [K4:1087-1115]! */
#define MT6757_DIS_SRAM_PDN             MTK_VCODEC_BIT(8)
#define MT6757_DIS_SRAM_PDN_ACK         MTK_VCODEC_BIT(12)

#define MT6757_VDE_SRAM_PDN             MTK_VCODEC_BIT(8)
#define MT6757_VDE_SRAM_PDN_ACK         MTK_VCODEC_BIT(12)

#define MT6757_VEN_SRAM_PDN_BANK(b)     MTK_VCODEC_BIT(8U + (b))   /* b = 0..3 */
#define MT6757_VEN_SRAM_PDN_ACK_BANK(b) MTK_VCODEC_BIT(12U + (b))  /* b = 0..3 */
#define MT6757_VEN_SRAM_BANK_COUNT      4U
#define MT6757_VEN_SRAM_PDN_ALL         (0xFU << 8)                /* bits 11:8  [K4:258] */
#define MT6757_VEN_SRAM_PDN_ACK_ALL     (0xFU << 12)               /* bits 15:12 [K4:259] */

/* INFRACFG_AO (0x10001000) TOPAXI bus protection [K4:149-151, 738-746, 799-807]
 * Note: SYS_VDE and SYS_VEN have ZERO direct TOPAXI_PROT bits; they sit behind
 *       SYS_DIS / SMI_COMMON, whose bus protection is DIS_PROT_BIT_MASK. */
#define MT6757_INFRA_TOPAXI_PROT_EN     0x0220U       /* [K4:149] */
#define MT6757_INFRA_TOPAXI_PROT_STA0   0x0224U       /* [K4:150] */
#define MT6757_INFRA_TOPAXI_PROT_STA1   0x0228U       /* [K4:151] */
#define MT6757_TOPAXI_PROT_DIS_MASK     (MTK_VCODEC_BIT(1) | MTK_VCODEC_BIT(2)) /* 0x6U */
#define MT6757_TOPAXI_PROT_VDE_MASK     0x00000000U   /* none [K4:335, 970-1033] */
#define MT6757_TOPAXI_PROT_VEN_MASK     0x00000000U   /* none [K4:344, 1035-1119] */

/* ==========================================================================
 * 4. TOPCKGEN (0x10000000) Clock Muxes, APMIXEDSYS PLLs, & GCON Clock Gates
 *    Sources: [K3:255-340, 519-568, 1133-1166, 1212-1237, 1277-1318, 1779-1848],
 *             [K5:21-22, 217, 263-273], [K16:99-102], [K17:1547-1578]
 * ========================================================================== */
#define MT6757_TOP_CLK_CFG_UPDATE       0x0004U       /* [K3:206] */
#define MT6757_TOP_CLK_CFG_0            0x0040U       /* [K3:556] mm_sel */
#define MT6757_TOP_CLK_CFG_0_SET        0x0044U
#define MT6757_TOP_CLK_CFG_0_CLR        0x0048U
#define MT6757_TOP_CLK_CFG_1            0x0050U       /* [K3:563-566] vdec_sel, venc_sel */
#define MT6757_TOP_CLK_CFG_1_SET        0x0054U
#define MT6757_TOP_CLK_CFG_1_CLR        0x0058U

/* mm_sel in CLK_CFG_0: bits [26:24], gate bit 31 (1=PDN), update bit 3 [K3:321-329, 556-557] */
#define MT6757_MUX_MM_SHIFT             24U
#define MT6757_MUX_MM_WIDTH             3U
#define MT6757_MUX_MM_MASK              (0x7U << MT6757_MUX_MM_SHIFT)
#define MT6757_MUX_MM_PDN               MTK_VCODEC_BIT(31)
#define MT6757_MUX_MM_UPD               MTK_VCODEC_BIT(3)
#define MT6757_MUX_MM_CLK26M            0U            /* 26.0 MHz */
#define MT6757_MUX_MM_SYSPLL2_D2        1U            /* 182.0 MHz (1092/3/2) */
#define MT6757_MUX_MM_VENCPLL_CK        2U            /* VENCPLL (315 / 380 / 400 MHz via DFS) */
#define MT6757_MUX_MM_SYSPLL1_D2        3U            /* 273.0 MHz (1092/2/2) */
#define MT6757_MUX_MM_UNIVPLL1_D2       4U            /* 312.0 MHz (2496/2/2/2) */
#define MT6757_MUX_MM_SYSPLL_D3         5U            /* 364.0 MHz (1092/3) */
#define MT6757_MUX_MM_SYSPLL_D2         6U            /* 546.0 MHz (1092/2) */

/* vdec_sel in CLK_CFG_1: bits [10:8], gate bit 15 (1=PDN), update bit 5 [K3:331-339, 563-564] */
#define MT6757_MUX_VDEC_SHIFT           8U
#define MT6757_MUX_VDEC_WIDTH           3U
#define MT6757_MUX_VDEC_MASK            (0x7U << MT6757_MUX_VDEC_SHIFT)
#define MT6757_MUX_VDEC_PDN             MTK_VCODEC_BIT(15)
#define MT6757_MUX_VDEC_UPD             MTK_VCODEC_BIT(5)
#define MT6757_MUX_VDEC_CLK26M          0U            /* 26.0 MHz */
#define MT6757_MUX_VDEC_VENCPLL_CK      1U            /* VENCPLL (315 / 380 / 400 MHz via DFS) */
#define MT6757_MUX_VDEC_SYSPLL2_D2      2U            /* 182.0 MHz (1092/3/2) */
#define MT6757_MUX_VDEC_SYSPLL1_D2      3U            /* 273.0 MHz (1092/2/2) */
#define MT6757_MUX_VDEC_SYSPLL1_D4      4U            /* 136.5 MHz (1092/2/4) */
#define MT6757_MUX_VDEC_UNIVPLL_D3      5U            /* 416.0 MHz (2496/2/3) */
#define MT6757_MUX_VDEC_SYSPLL_D5       6U            /* 218.4 MHz (1092/5) */

/* venc_sel in CLK_CFG_1: bits [19:16], gate bit 23 (1=PDN), update bit 6 [K3:519-521, 565-566] */
#define MT6757_MUX_VENC_SHIFT           16U
#define MT6757_MUX_VENC_WIDTH           4U
#define MT6757_MUX_VENC_MASK            (0xFU << MT6757_MUX_VENC_SHIFT)
#define MT6757_MUX_VENC_PDN             MTK_VCODEC_BIT(23)
#define MT6757_MUX_VENC_UPD             MTK_VCODEC_BIT(6)
#define MT6757_MUX_VENC_MM_SEL          0U            /* Sole CCF parent in clk-mt6757.c:520 */

/* APMIXEDSYS (0x1000C000) PLL register offsets & nominal rates [K3:1219-1228], [K16:99-102] */
#define MT6757_APMIXED_MAINPLL_CON0     0x0220U       /* 1092.0 MHz nominal [K16:99] */
#define MT6757_APMIXED_MAINPLL_PWR_CON0 0x022CU
#define MT6757_APMIXED_UNIVPLL_CON0     0x0230U       /* 2496.0 MHz VCO (univpll_ck=1248M) [K3:276,290] */
#define MT6757_APMIXED_UNIVPLL_PWR_CON0 0x023CU
#define MT6757_APMIXED_VENCPLL_CON0     0x0260U       /* VENCPLL_DEF_FREQ=1518002 kHz VCO [K16:102] */
#define MT6757_APMIXED_VENCPLL_CON1     0x0264U       /* SDM PCW[21:0], 14 frac bits [K3/pll:232,245] */
#define MT6757_APMIXED_VENCPLL_PWR_CON0 0x026CU
#define MT6757_VENCPLL_DDS_MMDVFS_HIGH  0x001EC4ECU   /* [K17:1550] O1 HIGH  (3200 MHz VCO / 8 = 400 MHz) */
#define MT6757_VENCPLL_DDS_MMDVFS_MED   0x00183B13U   /* [K17:1577] O1 MED   (2520 MHz VCO / 8 = 315 MHz) */

/* MMSYS_CONFIG (0x14000000) CG0 — NORMAL polarity: 0 = ON, 1 = GATED; CLR ungates [K3:1066,1273] */
#define MT6757_MMSYS_CG_CON0            0x0100U
#define MT6757_MMSYS_CG_SET0            0x0104U
#define MT6757_MMSYS_CG_CLR0            0x0108U
#define MT6757_MMSYS_CG0_SMI_COMMON     MTK_VCODEC_BIT(0) /* [K5:217] mandatory parent for VDE/VEN */

/* VDEC_GCON (0x16000000) CG — INVERSE polarity (CLK_GATE_INVERSE):
 *   bit = 1 -> UNGATED (clock RUNNING), bit = 0 -> GATED (clock OFF)!
 *   Write 1 to *_SET to ENABLE clock; write 1 to *_CLR to DISABLE clock! [K3:1133-1148, 1277-1316] */
#define MT6757_VDEC_GCON_CKEN_SET       0x0000U       /* [K3:1134, 1289] SET & STA register */
#define MT6757_VDEC_GCON_CKEN_STA       0x0000U       /* [K3:1136] */
#define MT6757_VDEC_GCON_CKEN_CLR       0x0004U       /* [K3:1135, 1277] CLR to gate */
#define MT6757_VDEC_GCON_LARB_CKEN_SET  0x0008U       /* [K3:1140, 1290] SET & STA register */
#define MT6757_VDEC_GCON_LARB_CKEN_STA  0x0008U       /* [K3:1142] */
#define MT6757_VDEC_GCON_LARB_CKEN_CLR  0x000CU       /* [K3:1141, 1278] CLR to gate */

#define MT6757_VDEC_GCON_VDEC_EN        MTK_VCODEC_BIT(0) /* [K3:1146] VDEC_VDEC CG (1=ON) */
#define MT6757_VDEC_GCON_VDEC_ACTIVE    MTK_VCODEC_BIT(4) /* [K1:608-610] 0x10: active flag checked in dec_isr */
#define MT6757_VDEC_GCON_LARB1_EN       MTK_VCODEC_BIT(0) /* [K3:1147] VDEC_LARB1 CG (1=ON) */

/* VENC_GCON (0x17000000) CG — INVERSE polarity (CLK_GATE_INVERSE):
 *   bit = 1 -> UNGATED (clock RUNNING), bit = 0 -> GATED (clock OFF)!
 *   Write mask to *_SET (0x04) to ENABLE; write mask to *_CLR (0x08) to DISABLE! [K3:1150-1166, 1279-1317] */
#define MT6757_VENC_GCON_CG_STA         0x0000U       /* [K3:1153] */
#define MT6757_VENC_GCON_CG_SET         0x0004U       /* [K3:1151, 1291] SET to ungate */
#define MT6757_VENC_GCON_CG_CLR         0x0008U       /* [K3:1152, 1279] CLR to gate */

#define MT6757_VENC_GCON_CG_LARB3       MTK_VCODEC_BIT(0)  /* [K3:1158] VENC_GCON_SET0_LARB  (parent mm_sel) */
#define MT6757_VENC_GCON_CG_VENC        MTK_VCODEC_BIT(4)  /* [K3:1160] VENC_GCON_SET1_VENC  (parent venc_sel) */
#define MT6757_VENC_GCON_CG_JPGENC      MTK_VCODEC_BIT(8)  /* [K3:1162] VENC_GCON_SET2_JPGENC (parent venc_sel) */
#define MT6757_VENC_GCON_CG_JPGDEC      MTK_VCODEC_BIT(12) /* [K3:1164] VENC_GCON_SET3_JPGDEC (parent venc_sel) */
#define MT6757_VENC_GCON_CG_ALL_MASK    0x00001111U        /* [K3:1300, 1317] */

/* ==========================================================================
 * 5. SMI_COMMON (0x14028000), SMI_LARB1 (0x16010000), SMI_LARB3 (0x17001000),
 *    and M4U (0x10205000) Non-Secure PA-Bypass vs Virtual MVA Configuration
 *    Sources: [K6:32-341], [K7:31-70], [K8:37-76], [K9:1409-1425, 2337-2428],
 *             [K10:330-429], [K11:1927-2326], [K12:2526-2561]
 * ========================================================================== */

/* SMI_COMMON (0x14028000) registers [K10:421-428], [K11:1945-1953, 2128-2131, 2265-2268] */
#define MT6757_SMI_COMMON_L1LEN         0x0100U       /* OLY basic: 0x0000000B */
#define MT6757_SMI_COMMON_L1ARB0        0x0104U       /* LARB0 (DISP) */
#define MT6757_SMI_COMMON_L1ARB1        0x0108U       /* LARB1 (VDEC): VP=0x111B, VSS/VR=0x1000 */
#define MT6757_SMI_COMMON_L1ARB2        0x010CU       /* LARB2 (CAM) */
#define MT6757_SMI_COMMON_L1ARB3        0x0110U       /* LARB3 (VENC/JPG): VP=0x117A, VSS/VR=0x1180 */
#define MT6757_SMI_COMMON_L1ARB4        0x0114U       /* LARB4 (DISP1) */
#define MT6757_SMI_COMMON_L1ARB5        0x0118U       /* LARB5 (ISP) */
#define MT6757_SMI_COMMON_BUS_SEL       0x0220U       /* OLY basic: 0x00001454 [K11:1946] */
#define MT6757_SMI_COMMON_DCM           0x0300U       /* OLY basic: 0x000004F1 [K11:1952] */

#define MT6757_SMI_OLY_L1LEN_VAL        0x0000000BU   /* [K11:1946] */
#define MT6757_SMI_OLY_BUS_SEL_VAL      0x00001454U   /* [K11:1946] */
#define MT6757_SMI_OLY_L1ARB1_VP        0x0000111BU   /* [K11:2266] */
#define MT6757_SMI_OLY_L1ARB3_VP        0x0000117AU   /* [K11:2267] */
#define MT6757_SMI_OLY_L1ARB3_VENC      0x00001180U   /* [K11:2130] */

/* SMI_LARB common register offsets (applicable to LARB1 @ 0x16010000 & LARB3 @ 0x17001000)
 * [K6:335-341], [K10:344-400], [K11:1932-1943] */
#define MT6757_SMI_LARB_STAT            0x0000U
#define MT6757_SMI_LARB_CON             0x0010U
#define MT6757_SMI_LARB_CON_SET         0x0014U
#define MT6757_SMI_LARB_CON_CLR         0x0018U
#define MT6757_SMI_LARB_OSTDL_EN        0x0060U
#define MT6757_SMI_LARB_OSTDL_PORT(p)   (0x0200U + ((uint32_t)(p) << 2))

/* CRITICAL: Per-port M4U vs PA-Direct Bypass register [K6:335-341], [K9:1416], [K12:2547-2557]
 *   WARNING: On MT6757 (SMI_OLY), the HW reset default of SMI_LARB_NON_SEC_CON(p) has
 *            MMU_EN (bit 0) = 1 (virtual MVA mode)! After EVERY SYS_VDE or SYS_VEN
 *            power-on, XNU MUST write MMU_EN = 0 to every used port before issuing
 *            physical-address DMA (otherwise M4U traps with a translation fault!). */
#define MT6757_SMI_LARB_NON_SEC_CON(p)  (0x0380U + ((uint32_t)(p) << 2))
#define MT6757_SMI_NON_SEC_MMU_EN       MTK_VCODEC_BIT(0) /* 0=PA direct bypass, 1=M4U MVA [K6:336] */
#define MT6757_SMI_NON_SEC_CMD_GRP_EN   MTK_VCODEC_BIT(1) /* 1=cmd grouping capability [K12:2549-2554] */

#define MT6757_SMI_LARB_SEC_CON(p)      (0x0F80U + ((uint32_t)(p) << 2)) /* Secure-world (TZ) [K6:338] */
#define MT6757_SMI_SEC_MMU_EN           MTK_VCODEC_BIT(0)
#define MT6757_SMI_SEC_EN               MTK_VCODEC_BIT(1)
#define MT6757_SMI_SEC_DOMAIN_SHIFT     4U
#define MT6757_SMI_SEC_DOMAIN_MASK      (0x7U << MT6757_SMI_SEC_DOMAIN_SHIFT)
#define MT6757_SMI_SEC_DOMAIN_MM_DEF    4U                /* [K9:2349-2352] */

/* SMI_LARB1 (VDEC @ 0x16010000) — 7 ports (0..6) [K7:31-37], [K8:37-43], [K10:334] */
#define MT6757_LARB1_ID                 1U
#define MT6757_LARB1_PORT_COUNT         7U
#define MT6757_LARB1_PORT_VDEC_MC       0U /* Motion Compensation (OSTDL VP=5) */
#define MT6757_LARB1_PORT_VDEC_PP       1U /* Post-Processor / Deblocking (OSTDL VP=2) */
#define MT6757_LARB1_PORT_VDEC_VLD      2U /* Variable-Length Decoder / Bitstream (OSTDL VP=1) */
#define MT6757_LARB1_PORT_VDEC_AVC_MV   3U /* AVC/HEVC Motion Vector (OSTDL VP=1) */
#define MT6757_LARB1_PORT_VDEC_PRED_RD  4U /* Intra/Inter Prediction Read (OSTDL VP=1) */
#define MT6757_LARB1_PORT_VDEC_PRED_WR  5U /* Intra/Inter Prediction Write (OSTDL VP=1) */
#define MT6757_LARB1_PORT_VDEC_PPWRAP   6U /* PP Wrapper / UFO (OSTDL VP=1) */

/* SMI_LARB3 (VENC/JPG @ 0x17001000) — 13 ports (0..12) [K7:58-70], [K8:64-76], [K10:336] */
#define MT6757_LARB3_ID                 3U
#define MT6757_LARB3_PORT_COUNT         13U
#define MT6757_LARB3_PORT_VENC_RCPU     0U  /* Rate Control CPU / Header (OSTDL VSS=2) */
#define MT6757_LARB3_PORT_VENC_REC      1U  /* Reconstructed Frame Write (OSTDL VSS=2) */
#define MT6757_LARB3_PORT_VENC_BSDMA    2U  /* Bitstream DMA Write (OSTDL VSS=1) */
#define MT6757_LARB3_PORT_VENC_SV_COMV  3U  /* Colocated MV Save (OSTDL VSS=1) */
#define MT6757_LARB3_PORT_VENC_RD_COMV  4U  /* Colocated MV Read (OSTDL VSS=1) */
#define MT6757_LARB3_PORT_JPGENC_RDMA   5U  /* JPEG Encoder Source RDMA (OSTDL VSS=4) */
#define MT6757_LARB3_PORT_JPGENC_BSDMA  6U  /* JPEG Encoder Bitstream DMA (OSTDL VSS=1) */
#define MT6757_LARB3_PORT_JPGDEC_WDMA   7U  /* JPEG Decoder Output WDMA (OSTDL VSS=1) */
#define MT6757_LARB3_PORT_JPGDEC_BSDMA  8U  /* JPEG Decoder Bitstream DMA (OSTDL VSS=1) */
#define MT6757_LARB3_PORT_VENC_CUR_LUMA   9U  /* Current Frame Luma Read (OSTDL VSS=4) */
#define MT6757_LARB3_PORT_VENC_CUR_CHROMA 10U /* Current Frame Chroma Read (OSTDL VSS=2) */
#define MT6757_LARB3_PORT_VENC_REF_LUMA   11U /* Reference Frame Luma Read (OSTDL VSS=1) */
#define MT6757_LARB3_PORT_VENC_REF_CHROMA 12U /* Reference Frame Chroma Read (OSTDL VSS=8) */

/* M4U (0x10205000) key registers for diagnostics / optional IOMMU [K6:32-238], [K9:2379-2428] */
#define MT6757_M4U_PT_BASE              0x0000U
#define MT6757_M4U_INVLD                0x0020U
#define MT6757_M4U_DUMMY                0x0044U
#define MT6757_M4U_STANDARD_AXI_MODE    0x0048U
#define MT6757_M4U_CTRL_REG             0x0110U
#define MT6757_M4U_IVRP_PADDR           0x0114U
#define MT6757_M4U_INT_L2_CONTROL       0x0120U
#define MT6757_M4U_INT_MAIN_CONTROL     0x0124U
#define MT6757_M4U_L2_FAULT_ST          0x0130U
#define MT6757_M4U_MAIN_FAULT_ST        0x0134U
#define MT6757_M4U_FAULT_VA0            0x013CU
#define MT6757_M4U_INT_ID0              0x0150U
#define MT6757_M4U_PORT_TF_ID(larb, port) ((((uint32_t)(larb)) << 7) | (((uint32_t)(port)) << 2))

/* ==========================================================================
 * 6. Hardware Codec IRQ / Control / Reset Registers
 *    Sources: [K1:190-210, 608-731, 2503-2514], [K13:38-342], [K14:20-211], [K15:42-95]
 * ========================================================================== */

/* VDEC_MISC (0x16020000) interrupt status & clear [K1:614-639] */
#define MT6757_VDEC_MISC_INT_CFG        0x00A4U /* 41 * 4: dec_isr status & ack register */
#define MT6757_VDEC_INT_ACK_BIT         MTK_VCODEC_BIT(0)  /* 0x00000001 */
#define MT6757_VDEC_INT_CLR_PULSE_BIT   MTK_VCODEC_BIT(4)  /* 0x00000010 */
#define MT6757_VDEC_INT_CLR_ASSERT_MASK 0x00000011U        /* [K1:638] RMW |= 0x11 */
#define MT6757_VDEC_INT_CLR_DEASSERT    0x00000010U        /* [K1:639] RMW &= ~0x10 */
#define MT6757_VDEC_INT_DEC_DONE_STA    MTK_VCODEC_BIT(16) /* [K1:615] 0x00010000 */

/* VENC_SYS (0x17002000) H.264 hardwire IRQ status & W1C ack [K1:191-210, 683-719, 2503-2504] */
#define MT6757_VENC_IRQ_STATUS          0x005CU /* [K1:191, 2503] RO status */
#define MT6757_VENC_IRQ_ACK             0x0060U /* [K1:192, 2504] W1C ack */
#define MT6757_VENC_IRQ_SPS             MTK_VCODEC_BIT(0)  /* 0x01 [K1:204] */
#define MT6757_VENC_IRQ_PPS             MTK_VCODEC_BIT(1)  /* 0x02 [K1:205] */
#define MT6757_VENC_IRQ_FRM             MTK_VCODEC_BIT(2)  /* 0x04 [K1:206] */
#define MT6757_VENC_IRQ_DRAM            MTK_VCODEC_BIT(3)  /* 0x08 [K1:207] */
#define MT6757_VENC_IRQ_PAUSE           MTK_VCODEC_BIT(4)  /* 0x10 [K1:208] */
#define MT6757_VENC_IRQ_SWITCH          MTK_VCODEC_BIT(5)  /* 0x20 [K1:209] */
#define MT6757_VENC_IRQ_ALL_MASK        0x0000003FU

/* JPGENC (0x17003000) control, reset, and IRQ registers [K13:38-91], [K14:20-65, 140-211] */
#define MT6757_JPGENC_RSTB              0x0100U
#define MT6757_JPGENC_CTRL              0x0104U
#define MT6757_JPGENC_QUALITY           0x0108U
#define MT6757_JPGENC_BLK_NUM           0x010CU
#define MT6757_JPGENC_BLK_CNT           0x0110U
#define MT6757_JPGENC_INT_STATUS        0x011CU /* Write 0 to clear [K14:56] */
#define MT6757_JPGENC_DST_ADDR0         0x0120U
#define MT6757_JPGENC_DMA_ADDR0         0x0124U
#define MT6757_JPGENC_STALL_ADDR0       0x0128U
#define MT6757_JPGENC_IMG_SIZE          0x0154U
#define MT6757_JPGENC_DEBUG_INFO0       0x0160U
#define MT6757_JPGENC_SRC_LUMA_ADDR     0x0170U
#define MT6757_JPGENC_SRC_CHROMA_ADDR   0x0174U
#define MT6757_JPGENC_STRIDE            0x0178U
#define MT6757_JPGENC_IMG_STRIDE        0x017CU
#define MT6757_JPGENC_CODEC_SEL         0x0314U /* Write 0 on reset [K14:183] */

#define MT6757_JPGENC_RST_BIT           MTK_VCODEC_BIT(0)  /* 0=assert, 1=release [K14:20,180-181] */
#define MT6757_JPGENC_CTRL_ENABLE       MTK_VCODEC_BIT(0)  /* [K14:22] */
#define MT6757_JPGENC_CTRL_INT_EN       MTK_VCODEC_BIT(2)  /* [K14:24] */
#define MT6757_JPGENC_CTRL_YUV_MASK     (0x3U << 3)        /* 0=YUYV,1=YVYU,2=NV12,3=NV21 [K14:25] */
#define MT6757_JPGENC_INT_DONE          MTK_VCODEC_BIT(0)  /* 0x01 [K13:87] */
#define MT6757_JPGENC_INT_STALL         MTK_VCODEC_BIT(1)  /* 0x02 [K13:88] */
#define MT6757_JPGENC_INT_VCODEC_IRQ    MTK_VCODEC_BIT(4)  /* 0x10 [K13:89] */
#define MT6757_JPGENC_INT_ALL_MASK      0x00000013U        /* [K13:90] */

/* JPGDEC (0x17004000) control, reset, and IRQ registers [K13:180-292], [K15:42-60] */
#define MT6757_JPGDEC_RESET             0x0090U /* bit 0=soft rst, bit 4=hard rst [K13:233-234] */
#define MT6757_JPGDEC_FILE_ADDR         0x0200U
#define MT6757_JPGDEC_TRIG              0x0240U
#define MT6757_JPGDEC_INT_STATUS        0x0274U
#define MT6757_JPGDEC_STATUS            0x0278U
#define MT6757_JPGDEC_IRQ_EN            0x031CU
#define MT6757_JPGDEC_INT_EOF           MTK_VCODEC_BIT(0)  /* 0x01 [K13:276] */
#define MT6757_JPGDEC_INT_UNDERFLOW     MTK_VCODEC_BIT(1)  /* 0x02 [K13:275] */
#define MT6757_JPGDEC_INT_OVERFLOW      MTK_VCODEC_BIT(2)  /* 0x04 [K13:274] */
#define MT6757_JPGDEC_INT_PAUSE         MTK_VCODEC_BIT(4)  /* 0x10 [K13:273] */
#define MT6757_JPGDEC_INT_ERROR_BS      MTK_VCODEC_BIT(5)  /* 0x20 [K13:272] */
#define MT6757_JPGDEC_INT_ALL_MASK      0x00000037U        /* [K13:278] */

/* ==========================================================================
 * 7. Compile-Time Silicon Invariant Assertions
 * ========================================================================== */
_Static_assert(MT6757_VDEC_MMAP_BASE_PA + MT6757_VDEC_MMAP_SIZE ==
               MT6757_VDEC_SYS_PA + MT6757_VDEC_SYS_ACTIVE_SIZE,
               "VDEC mmap region must end at VDEC_SYS + 0x9000");
_Static_assert(MT6757_GIC_SPI_TO_INTID(MT6757_IRQ_M4U_SPI) == MT6757_IRQ_M4U_INTID,
               "M4U GICv3 INTID mismatch");
_Static_assert(MT6757_GIC_SPI_TO_INTID(MT6757_IRQ_VENC_SPI) == MT6757_IRQ_VENC_INTID,
               "VENC GICv3 INTID mismatch");
_Static_assert(MT6757_GIC_SPI_TO_INTID(MT6757_IRQ_VDEC_SPI) == MT6757_IRQ_VDEC_INTID,
               "VDEC GICv3 INTID mismatch");
_Static_assert(MT6757_GIC_SPI_TO_INTID(MT6757_IRQ_JPGENC_SPI) == MT6757_IRQ_JPGENC_INTID,
               "JPGENC GICv3 INTID mismatch");
_Static_assert(MT6757_GIC_SPI_TO_INTID(MT6757_IRQ_JPGDEC_SPI) == MT6757_IRQ_JPGDEC_INTID,
               "JPGDEC GICv3 INTID mismatch");
_Static_assert((MT6757_MUX_VDEC_MASK & MT6757_MUX_VENC_MASK) == 0U,
               "vdec_sel and venc_sel masks must not overlap in CLK_CFG_1");
_Static_assert(MT6757_SMI_LARB_NON_SEC_CON(MT6757_LARB1_PORT_COUNT - 1U) == 0x0398U,
               "SMI_LARB1 last port NON_SEC_CON must be 0x398");
_Static_assert(MT6757_SMI_LARB_NON_SEC_CON(MT6757_LARB3_PORT_COUNT - 1U) == 0x03B0U,
               "SMI_LARB3 last port NON_SEC_CON must be 0x3B0");

/* ==========================================================================
 * 8. Freestanding C11 MMIO Helpers (Zero libc/OS dependencies)
 * ========================================================================== */
typedef struct {
    uint32_t (*rd32)(void *ctx, uint32_t offset);
    void     (*wr32)(void *ctx, uint32_t offset, uint32_t val);
    void     *ctx;
} mtk_vcodec_mmio_ops_t;

MTK_VCODEC_INLINE bool mt6757_vc_poll_eq(const mtk_vcodec_mmio_ops_t *ops,
                                         uint32_t off, uint32_t mask,
                                         uint32_t expected, uint32_t max_spins) {
    for (uint32_t i = 0U; i < max_spins; i++) {
        if ((ops->rd32(ops->ctx, off) & mask) == expected) {
            return true;
        }
    }
    return (ops->rd32(ops->ctx, off) & mask) == expected;
}

/*
 * mt6757_vde_mtcmos_power_on — Exact SCPSYS power-on sequence for SYS_VDE [K4:1004-1031].
 * Prerequisite: SYS_DIS powered on, MMSYS_SMI_COMMON ungated, and mm_sel (hf_fmm_ck) active.
 */
MTK_VCODEC_INLINE bool mt6757_vde_mtcmos_power_on(const mtk_vcodec_mmio_ops_t *spm,
                                                  uint32_t max_spins) {
    if (!spm || !spm->rd32 || !spm->wr32) {
        return false;
    }
    spm->wr32(spm->ctx, MT6757_SPM_POWERON_CONFIG_EN, MT6757_SPM_PWR_ENABLE_KEY);

    uint32_t v = spm->rd32(spm->ctx, MT6757_SPM_VDE_PWR_CON);
    v |= MT6757_SPM_PWR_ON;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);
    v |= MT6757_SPM_PWR_ON_2ND;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);

    if (!mt6757_vc_poll_eq(spm, MT6757_SPM_PWR_STATUS, MT6757_SPM_STA_VDE,
                           MT6757_SPM_STA_VDE, max_spins) ||
        !mt6757_vc_poll_eq(spm, MT6757_SPM_PWR_STATUS_2ND, MT6757_SPM_STA_VDE,
                           MT6757_SPM_STA_VDE, max_spins)) {
        return false;
    }

    v = spm->rd32(spm->ctx, MT6757_SPM_VDE_PWR_CON) & ~MT6757_SPM_PWR_CLK_DIS;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);
    v &= ~MT6757_SPM_PWR_ISO;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);
    v |= MT6757_SPM_PWR_RST_B;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);
    v &= ~MT6757_VDE_SRAM_PDN;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);

    return mt6757_vc_poll_eq(spm, MT6757_SPM_VDE_PWR_CON,
                             MT6757_VDE_SRAM_PDN_ACK, 0U, max_spins);
}

/*
 * mt6757_vde_mtcmos_power_off — Exact SCPSYS power-off sequence for SYS_VDE [K4:977-1003].
 * Prerequisite: VDEC idle, VDEC_GCON CGs gated (CLR written), no in-flight LARB1 DMA.
 */
MTK_VCODEC_INLINE bool mt6757_vde_mtcmos_power_off(const mtk_vcodec_mmio_ops_t *spm,
                                                   uint32_t max_spins) {
    if (!spm || !spm->rd32 || !spm->wr32) {
        return false;
    }
    spm->wr32(spm->ctx, MT6757_SPM_POWERON_CONFIG_EN, MT6757_SPM_PWR_ENABLE_KEY);

    uint32_t v = spm->rd32(spm->ctx, MT6757_SPM_VDE_PWR_CON) | MT6757_VDE_SRAM_PDN;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);
    if (!mt6757_vc_poll_eq(spm, MT6757_SPM_VDE_PWR_CON,
                           MT6757_VDE_SRAM_PDN_ACK, MT6757_VDE_SRAM_PDN_ACK, max_spins)) {
        return false;
    }

    v = spm->rd32(spm->ctx, MT6757_SPM_VDE_PWR_CON) | MT6757_SPM_PWR_ISO;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);
    v |= MT6757_SPM_PWR_CLK_DIS;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);
    v &= ~MT6757_SPM_PWR_RST_B;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);
    v &= ~MT6757_SPM_PWR_ON;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);
    v &= ~MT6757_SPM_PWR_ON_2ND;
    spm->wr32(spm->ctx, MT6757_SPM_VDE_PWR_CON, v);

    return mt6757_vc_poll_eq(spm, MT6757_SPM_PWR_STATUS, MT6757_SPM_STA_VDE, 0U, max_spins) &&
           mt6757_vc_poll_eq(spm, MT6757_SPM_PWR_STATUS_2ND, MT6757_SPM_STA_VDE, 0U, max_spins);
}

/*
 * mt6757_ven_mtcmos_power_on — Exact SCPSYS power-on sequence for SYS_VEN [K4:1069-1117].
 * Releases all 4 VEN SRAM banks (bits 8..11) sequentially, waiting on ACK bits 12..15.
 */
MTK_VCODEC_INLINE bool mt6757_ven_mtcmos_power_on(const mtk_vcodec_mmio_ops_t *spm,
                                                  uint32_t max_spins) {
    if (!spm || !spm->rd32 || !spm->wr32) {
        return false;
    }
    spm->wr32(spm->ctx, MT6757_SPM_POWERON_CONFIG_EN, MT6757_SPM_PWR_ENABLE_KEY);

    uint32_t v = spm->rd32(spm->ctx, MT6757_SPM_VEN_PWR_CON);
    v |= MT6757_SPM_PWR_ON;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);
    v |= MT6757_SPM_PWR_ON_2ND;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);

    if (!mt6757_vc_poll_eq(spm, MT6757_SPM_PWR_STATUS, MT6757_SPM_STA_VEN,
                           MT6757_SPM_STA_VEN, max_spins) ||
        !mt6757_vc_poll_eq(spm, MT6757_SPM_PWR_STATUS_2ND, MT6757_SPM_STA_VEN,
                           MT6757_SPM_STA_VEN, max_spins)) {
        return false;
    }

    v = spm->rd32(spm->ctx, MT6757_SPM_VEN_PWR_CON) & ~MT6757_SPM_PWR_CLK_DIS;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);
    v &= ~MT6757_SPM_PWR_ISO;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);
    v |= MT6757_SPM_PWR_RST_B;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);

    for (uint32_t b = 0U; b < MT6757_VEN_SRAM_BANK_COUNT; b++) {
        v = spm->rd32(spm->ctx, MT6757_SPM_VEN_PWR_CON) & ~MT6757_VEN_SRAM_PDN_BANK(b);
        spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);
        if (!mt6757_vc_poll_eq(spm, MT6757_SPM_VEN_PWR_CON,
                               MT6757_VEN_SRAM_PDN_ACK_BANK(b), 0U, max_spins)) {
            return false;
        }
    }
    return true;
}

/*
 * mt6757_ven_mtcmos_power_off — Exact SCPSYS power-off sequence for SYS_VEN [K4:1042-1068].
 */
MTK_VCODEC_INLINE bool mt6757_ven_mtcmos_power_off(const mtk_vcodec_mmio_ops_t *spm,
                                                   uint32_t max_spins) {
    if (!spm || !spm->rd32 || !spm->wr32) {
        return false;
    }
    spm->wr32(spm->ctx, MT6757_SPM_POWERON_CONFIG_EN, MT6757_SPM_PWR_ENABLE_KEY);

    uint32_t v = spm->rd32(spm->ctx, MT6757_SPM_VEN_PWR_CON) | MT6757_VEN_SRAM_PDN_ALL;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);
    if (!mt6757_vc_poll_eq(spm, MT6757_SPM_VEN_PWR_CON,
                           MT6757_VEN_SRAM_PDN_ACK_ALL, MT6757_VEN_SRAM_PDN_ACK_ALL, max_spins)) {
        return false;
    }

    v = spm->rd32(spm->ctx, MT6757_SPM_VEN_PWR_CON) | MT6757_SPM_PWR_ISO;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);
    v |= MT6757_SPM_PWR_CLK_DIS;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);
    v &= ~MT6757_SPM_PWR_RST_B;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);
    v &= ~MT6757_SPM_PWR_ON;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);
    v &= ~MT6757_SPM_PWR_ON_2ND;
    spm->wr32(spm->ctx, MT6757_SPM_VEN_PWR_CON, v);

    return mt6757_vc_poll_eq(spm, MT6757_SPM_PWR_STATUS, MT6757_SPM_STA_VEN, 0U, max_spins) &&
           mt6757_vc_poll_eq(spm, MT6757_SPM_PWR_STATUS_2ND, MT6757_SPM_STA_VEN, 0U, max_spins);
}

/*
 * mt6757_smi_larb_set_pa_bypass — Configure SMI_LARB1 (7 ports) or SMI_LARB3 (13 ports)
 * into non-secure PA-direct physical DMA bypass (MMU_EN = 0) with optional cmd grouping (bit 1).
 * Must be called after EVERY SYS_VDE / SYS_VEN power-on (HW default is MMU_EN = 1!).
 * Sources: [K6:335-336], [K9:1416-1424], [K12:2547-2557]
 */
MTK_VCODEC_INLINE bool mt6757_smi_larb_set_pa_bypass(const mtk_vcodec_mmio_ops_t *larb,
                                                     uint32_t port_count,
                                                     bool enable_cmd_grouping) {
    if (!larb || !larb->rd32 || !larb->wr32 || port_count == 0U || port_count > 32U) {
        return false;
    }
    uint32_t val = enable_cmd_grouping ? MT6757_SMI_NON_SEC_CMD_GRP_EN : 0U;
    for (uint32_t p = 0U; p < port_count; p++) {
        uint32_t off = MT6757_SMI_LARB_NON_SEC_CON(p);
        larb->wr32(larb->ctx, off, val);
        if ((larb->rd32(larb->ctx, off) & MT6757_SMI_NON_SEC_MMU_EN) != 0U) {
            return false;
        }
    }
    return true;
}

/*
 * mt6757_vdec_isr_ack — Exact VDEC ISR check & clear from videocodec_kernel_driver.c:608-639.
 * Returns true if a valid VDEC decode-done IRQ was observed and cleared.
 */
MTK_VCODEC_INLINE bool mt6757_vdec_isr_ack(const mtk_vcodec_mmio_ops_t *vdec_gcon,
                                           const mtk_vcodec_mmio_ops_t *vdec_misc) {
    if (!vdec_gcon || !vdec_gcon->rd32 || !vdec_misc || !vdec_misc->rd32 || !vdec_misc->wr32) {
        return false;
    }
    if ((vdec_gcon->rd32(vdec_gcon->ctx, MT6757_VDEC_GCON_CKEN_STA) &
         MT6757_VDEC_GCON_VDEC_ACTIVE) != 0U) {
        return false;
    }
    uint32_t st = vdec_misc->rd32(vdec_misc->ctx, MT6757_VDEC_MISC_INT_CFG);
    if ((st & MT6757_VDEC_INT_DEC_DONE_STA) == 0U) {
        return false;
    }
    uint32_t cfg = vdec_misc->rd32(vdec_misc->ctx, MT6757_VDEC_MISC_INT_CFG);
    vdec_misc->wr32(vdec_misc->ctx, MT6757_VDEC_MISC_INT_CFG, cfg | MT6757_VDEC_INT_CLR_ASSERT_MASK);
    cfg = vdec_misc->rd32(vdec_misc->ctx, MT6757_VDEC_MISC_INT_CFG);
    vdec_misc->wr32(vdec_misc->ctx, MT6757_VDEC_MISC_INT_CFG, cfg & ~MT6757_VDEC_INT_CLR_DEASSERT);
    return true;
}

/*
 * mt6757_venc_isr_ack — Exact H.264 VENC ISR read & W1C ack from videocodec_kernel_driver.c:694-718.
 * Returns the masked IRQ status bits that were acknowledged (0 if none).
 */
MTK_VCODEC_INLINE uint32_t mt6757_venc_isr_ack(const mtk_vcodec_mmio_ops_t *venc) {
    if (!venc || !venc->rd32 || !venc->wr32) {
        return 0U;
    }
    uint32_t st = venc->rd32(venc->ctx, MT6757_VENC_IRQ_STATUS) & MT6757_VENC_IRQ_ALL_MASK;
    if (st != 0U) {
        venc->wr32(venc->ctx, MT6757_VENC_IRQ_ACK, st);
    }
    return st;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_VCODEC_HW_DEFS_H */

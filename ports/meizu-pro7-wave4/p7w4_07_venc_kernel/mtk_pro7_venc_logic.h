/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_venc_logic.h
 *
 * Pure freestanding C11 hardware logic, H.264 SPS/PPS & avcC bitstream
 * synthesizer, CBR/VBR QP rate controller, bounded IRQ/timeout recovery,
 * and /dev/meizu-venc ioctl ABI for the MediaTek MT6757CD (Helio P25)
 * hardware H.264 video encoder (VENC) on Meizu PRO 7 (pro7s / M1792L).
 *
 * Designed to compile cleanly both under XNU-8796 (`-DKERNEL`, ARMv8.0-A
 * Cortex-A53, 0 PAN / 0 LSE) and host C11 (`-std=c11 -Wall -Wextra
 * -Wpedantic -Werror -fsanitize=address,undefined`).
 *
 * Primary verified hardware sources (read-only audit):
 *   [D1] /work/port/meizu-ios-research/pro7s-stock-boot-dtb.dts
 *        - scpsys@10001000 (L773-779): INFRACFG_AO 0x10001000, SPM 0x10006000,
 *          TOPCKGEN 0x10000000
 *        - gce@10212000 (L2286, L2467-2471): venc_gcon_base=0x17000000,
 *          venc_done=0x121, venc_mb_done=0x124, venc_128byte_cnt_done=0x125
 *        - smi_common@14028000 (L3625-3630): smi_larb3=0x17001000, mtcmos-ven
 *        - venc_gcon@17000000 (L3747-3753): reg=<0 0x17000000 0 0x1000>
 *        - smi_larb3@17001000 (L3755-3759): reg=<0 0x17001000 0 0x1000>,
 *          interrupts=<0 0xd8 8> (GIC SPI 216 / INTID 248, level-low)
 *        - venc@17002000 (L3761-3765): reg=<0 0x17002000 0 0x1000>,
 *          interrupts=<0 0xd7 8> (GIC SPI 215 / INTID 247, level-low)
 *   [K1] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757-pg.c
 *        - SPM regs (L128-137), TOPAXI_PROTECT (L149-151), DIS_PROT (L189-192)
 *        - VEN_PWR_STA_MASK BIT(21) (L218), VEN_SRAM_PDN/ACK 4 banks (L258-263)
 *        - spm_mtcmos_ctrl_dis() (L747-810), spm_mtcmos_ctrl_ven() (L1035-1119)
 *   [K2] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757.c
 *        - TOP_MUX_VENC CLK_CFG_1 [19:16] gate 23 upd 6 (L206-213, L519-521, L565-566)
 *        - venc_gcon_clks INVERSE polarity: SET=+0x4 (ungate), CLR=+0x8 (gate),
 *          CON=+0x0 (1=running, 0=gated), bits 0/4/8/12 (L1150-1166, L1279-1317)
 *   [K3] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/videocodec/mt6757/videocodec_kernel_driver.c
 *        - VENC_BASE 0x17002000 / 0x1000 (L177-178)
 *        - VENC_IRQ_STATUS (+0x05C), VENC_IRQ_ACK (+0x060) (L191-192, L2503-2504)
 *        - VENC_IRQ_STATUS_{SPS,PPS,FRM,DRAM,PAUSE,SWITCH} 0x01..0x20 (L204-209)
 *        - VENC_MP4_* & VENC_BYTE_COUNT (+0x680), ZERO_COEF (+0x688) (L193-200)
 *        - venc_power_on()/venc_power_off() clock/MTCMOS ordering (L517-596)
 *        - enc_isr() status read & per-bit ACK (L652-731)
 *   [K4] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/{m4u_reg.h,m4u_platform.h,m4u_hw.c}
 *        - SMI_LARB_NON_SEC_CONx(port) = 0x380 + (port << 2), bit 0 = MMU_EN (m4u_reg.h:335-336)
 *        - SMI_LARB_SEC_CONx(port) = 0xF80 + (port << 2) TZ-only (m4u_reg.h:338-341)
 *        - LARB3 ports 0..12 (m4u_platform.h:64-76), PA bypass write 0 + readback (m4u_hw.c:1416-1424)
 *   [K5] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_configuration.c
 *        - SMI_LARB3 OSTD control +0x20 = 1 (L145-149)
 */

#ifndef MTK_PRO7_VENC_LOGIC_H
#define MTK_PRO7_VENC_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MTK_VENC_BIT
#define MTK_VENC_BIT(n) (1u << (n))
#endif

#if defined(__GNUC__) || defined(__clang__)
#define MTK_VENC_INLINE static inline __attribute__((unused))
#else
#define MTK_VENC_INLINE static inline
#endif

/* ==========================================================================
 * 1. Verified MT6757CD Physical MMIO Bases, Sizes & GIC IRQs [D1, K1..K4]
 * ========================================================================== */

#define MTK_PRO7_TOPCKGEN_PA              0x10000000ULL /* [D1:775] */
#define MTK_PRO7_INFRACFG_AO_PA           0x10001000ULL /* [D1:775] */
#define MTK_PRO7_SPM_PA                   0x10006000ULL /* [D1:775] */
#define MTK_PRO7_MMSYS_PA                 0x14000000ULL /* [D1:2281] */
#define MTK_PRO7_VENC_GCON_PA             0x17000000ULL /* [D1:3747-3753] */
#define MTK_PRO7_SMI_LARB3_PA             0x17001000ULL /* [D1:3755-3759] */
#define MTK_PRO7_VENC_PA                  0x17002000ULL /* [D1:3761-3765, K3:177] */
#define MTK_PRO7_VENC_MMIO_SIZE           0x1000u       /* [D1:3749,3757,3763, K3:178] */

/* GICv3 Interrupts (SPI + 32 = GIC INTID) [D1:3758,3764, K3:2366,2451-2452] */
#define MTK_PRO7_VENC_GIC_SPI             0xD7u         /* 215 -> INTID 247, level-low (0x08) */
#define MTK_PRO7_VENC_GIC_INTID           (32u + MTK_PRO7_VENC_GIC_SPI)
#define MTK_PRO7_SMI_LARB3_GIC_SPI        0xD8u         /* 216 -> INTID 248, level-low (0x08) */
#define MTK_PRO7_SMI_LARB3_GIC_INTID      (32u + MTK_PRO7_SMI_LARB3_GIC_SPI)

/* GCE Hardware Event IDs [D1:2467,2470-2471] */
#define MTK_PRO7_GCE_EVT_VENC_DONE        0x121u
#define MTK_PRO7_GCE_EVT_VENC_MB_DONE     0x124u
#define MTK_PRO7_GCE_EVT_VENC_128B_DONE   0x125u

/* ==========================================================================
 * 2. Verified Register Offsets & Bitfields [K1..K5]
 * ========================================================================== */

/* --- 2.1 TOPCKGEN (0x10000000) [K2:206-213, 519-521, 556-566] --- */
#define MTK_TOPCK_CLK_CFG_UPDATE          0x0004u
#define MTK_TOPCK_CLK_CFG_0               0x0040u
#define MTK_TOPCK_CLK_CFG_0_SET           0x0044u
#define MTK_TOPCK_CLK_CFG_0_CLR           0x0048u
#define MTK_TOPCK_CLK_CFG_1               0x0050u
#define MTK_TOPCK_CLK_CFG_1_SET           0x0054u
#define MTK_TOPCK_CLK_CFG_1_CLR           0x0058u

#define MTK_TOP_MUX_MM_PDN_BIT            MTK_VENC_BIT(31) /* CLK_CFG_0 [K2:557] */
#define MTK_TOP_MUX_MM_UPD_BIT            MTK_VENC_BIT(3)  /* CLK_CFG_UPDATE [K2:557] */
#define MTK_TOP_MUX_VENC_SHIFT            16u              /* CLK_CFG_1 [19:16] [K2:566] */
#define MTK_TOP_MUX_VENC_MASK             (0xFu << 16)
#define MTK_TOP_MUX_VENC_PDN_BIT          MTK_VENC_BIT(23) /* 1=gated, 0=running [K2:566] */
#define MTK_TOP_MUX_VENC_UPD_BIT          MTK_VENC_BIT(6)  /* CLK_CFG_UPDATE [K2:566] */

/* --- 2.2 INFRACFG_AO (0x10001000) Bus Protection [K1:149-151, 189-192] --- */
#define MTK_INFRA_TOPAXI_PROTECTEN        0x0220u
#define MTK_INFRA_TOPAXI_PROTECTSTA0      0x0224u
#define MTK_INFRA_TOPAXI_PROTECTSTA1      0x0228u
#define MTK_DIS_PROT_BIT_MASK             (MTK_VENC_BIT(1) | MTK_VENC_BIT(2)) /* 0x06 [K1:189-192] */

/* --- 2.3 SCPSYS / SPM (0x10006000) MTCMOS [K1:128-137, 161-167, 213-263] --- */
#define MTK_SPM_POWERON_CONFIG_EN         0x0000u
#define MTK_SPM_PROJECT_CODE              0x0B16u
#define MTK_SPM_PWR_ENABLE_VAL            ((MTK_SPM_PROJECT_CODE << 16) | 1u)
#define MTK_SPM_PWR_STATUS                0x0180u
#define MTK_SPM_PWR_STATUS_2ND            0x0184u
#define MTK_SPM_VEN_PWR_CON               0x0304u /* [K1:135] */
#define MTK_SPM_DIS_PWR_CON               0x030Cu /* [K1:137] */

#define MTK_SPM_PWR_RST_B                 MTK_VENC_BIT(0) /* [K1:163] */
#define MTK_SPM_PWR_ISO                   MTK_VENC_BIT(1) /* [K1:164] */
#define MTK_SPM_PWR_ON                    MTK_VENC_BIT(2) /* [K1:165] */
#define MTK_SPM_PWR_ON_2ND                MTK_VENC_BIT(3) /* [K1:166] */
#define MTK_SPM_PWR_CLK_DIS               MTK_VENC_BIT(4) /* [K1:167] */

#define MTK_SPM_STA_DIS_MASK              MTK_VENC_BIT(3)  /* [K1:213] */
#define MTK_SPM_STA_VEN_MASK              MTK_VENC_BIT(21) /* [K1:218] */

#define MTK_SPM_DIS_SRAM_PDN              MTK_VENC_BIT(8)  /* [K1:239] */
#define MTK_SPM_DIS_SRAM_PDN_ACK          MTK_VENC_BIT(12) /* [K1:240] */
#define MTK_SPM_VEN_SRAM_PDN_ALL          (0xFu << 8)      /* bits 8..11 [K1:258] */
#define MTK_SPM_VEN_SRAM_PDN_ACK_ALL      (0xFu << 12)     /* bits 12..15 [K1:259] */
#define MTK_SPM_VEN_SRAM_BANKS            4u               /* sequential clear [K1:1088-1115] */

/* --- 2.4 MMSYS_CONFIG (0x14000000) SMI_COMMON Gate [K2:1273, 1287, 1310] --- */
#define MTK_MMSYS_CG_CON0                 0x0100u
#define MTK_MMSYS_CG_SET0                 0x0104u /* standard polarity: SET=gate */
#define MTK_MMSYS_CG_CLR0                 0x0108u /* standard polarity: CLR=ungate */
#define MTK_MMSYS_CG0_SMI_COMMON_BIT      MTK_VENC_BIT(0)

/* --- 2.5 VENC_GCON (0x17000000) INVERSE Clock Gates [K2:1150-1166, 1317] --- */
/*
 * CRITICAL HARDWARE POLARITY TRAP [K2:1158-1165, 1317]:
 *   VENC_GCON uses CLK_GATE_INVERSE:
 *     - Write to VENC_CG_SET (+0x04) to UNGATE (enable clock -> CON bit becomes 1).
 *     - Write to VENC_CG_CLR (+0x08) to GATE   (disable clock -> CON bit becomes 0).
 */
#define MTK_VENC_GCON_CG_CON              0x0000u /* status: 1=RUNNING, 0=GATED */
#define MTK_VENC_GCON_CG_SET              0x0004u /* write 1 -> UNGATE (enable) */
#define MTK_VENC_GCON_CG_CLR              0x0008u /* write 1 -> GATE (disable)  */

#define MTK_VENC_CG_LARB_BIT              MTK_VENC_BIT(0)  /* VENC_GCON_SET0_LARB   [K2:1158] */
#define MTK_VENC_CG_VENC_BIT              MTK_VENC_BIT(4)  /* VENC_GCON_SET1_VENC   [K2:1160] */
#define MTK_VENC_CG_JPGENC_BIT            MTK_VENC_BIT(8)  /* VENC_GCON_SET2_JPGENC [K2:1162] */
#define MTK_VENC_CG_JPGDEC_BIT            MTK_VENC_BIT(12) /* VENC_GCON_SET3_JPGDEC [K2:1164] */
#define MTK_VENC_CG_H264_MASK             (MTK_VENC_CG_LARB_BIT | MTK_VENC_CG_VENC_BIT) /* 0x0011 */
#define MTK_VENC_CG_ALL_MASK              0x00001111u      /* [K2:1317] */

/* --- 2.6 SMI_LARB3 (0x17001000) Non-Sec PA-Bypass [K4:m4u_reg.h:335-341, m4u_platform.h:64-76] --- */
#define MTK_SMI_LARB_STAT                 0x0000u /* [K5:79] */
#define MTK_SMI_LARB_OSTD_CTRL_EN         0x0020u /* [K5:146] */
#define MTK_SMI_LARB_NON_SEC_CON(port)    (0x0380u + ((uint32_t)(port) << 2)) /* [K4:m4u_reg.h:335] */
#define MTK_SMI_LARB_NON_SEC_MMU_EN       MTK_VENC_BIT(0) /* 0=PA bypass, 1=M4U VA [K4:m4u_reg.h:336] */
#define MTK_SMI_LARB_SEC_CON(port)        (0x0F80u + ((uint32_t)(port) << 2)) /* TZ-only! NEVER write */

/* Exact 13 ports on MT6757 SMI_LARB3 [K4:m4u_platform.h:64-76] */
#define MTK_LARB3_PORT_VENC_RCPU          0u
#define MTK_LARB3_PORT_VENC_REC           1u
#define MTK_LARB3_PORT_VENC_BSDMA         2u
#define MTK_LARB3_PORT_VENC_SV_COMV       3u
#define MTK_LARB3_PORT_VENC_RD_COMV       4u
#define MTK_LARB3_PORT_JPGENC_RDMA        5u
#define MTK_LARB3_PORT_JPGENC_BSDMA       6u
#define MTK_LARB3_PORT_JPGDEC_WDMA        7u
#define MTK_LARB3_PORT_JPGDEC_BSDMA       8u
#define MTK_LARB3_PORT_VENC_CUR_LUMA      9u
#define MTK_LARB3_PORT_VENC_CUR_CHROMA    10u
#define MTK_LARB3_PORT_VENC_REF_LUMA      11u
#define MTK_LARB3_PORT_VENC_REF_CHROMA    12u
#define MTK_LARB3_PORT_COUNT              13u
/* 9 ports used by H.264 VENC: {0,1,2,3,4, 9,10,11,12} */
#define MTK_LARB3_H264_PORT_MASK          0x1E1Fu

/* --- 2.7 VENC Hardware Block (0x17002000) [K3:177-209, 683-718, 2503-2504] --- */
/* Core H.264 encode control & DMA descriptor registers (MTK VENC H.264 IP) */
#define MTK_VENC_REG_CTRL                 0x0000u /* bit 0: START trigger */
#define MTK_VENC_REG_PIC_SIZE             0x0004u /* [31:16] aligned_h, [15:0] aligned_w */
#define MTK_VENC_REG_PIC_STRIDE           0x0008u /* [31:16] c_stride, [15:0] y_stride */
#define MTK_VENC_REG_ENC_MODE             0x000Cu /* fmt/profile/cabac/idr/deblock */
#define MTK_VENC_REG_QP_CFG               0x0010u /* [5:0] qp, [13:8] min_qp, [21:16] max_qp */
#define MTK_VENC_REG_SLICE_HDR            0x0014u /* [15:0] frame_num, [23:16] idr_pic_id, [24] idr */
#define MTK_VENC_REG_ME_CFG               0x0018u /* search window & subpel config */
#define MTK_VENC_REG_SRC_Y_ADDR           0x0020u /* input luma PA (32-bit low) */
#define MTK_VENC_REG_SRC_C_ADDR           0x0024u /* input chroma PA */
#define MTK_VENC_REG_BS_ADDR              0x0028u /* output H.264 bitstream PA */
#define MTK_VENC_REG_BS_SIZE              0x002Cu /* output bitstream buffer capacity (bytes) */
#define MTK_VENC_REG_REC_Y_ADDR           0x0030u /* reconstructed luma PA */
#define MTK_VENC_REG_REC_C_ADDR           0x0034u /* reconstructed chroma PA */
#define MTK_VENC_REG_REF_Y_ADDR           0x0038u /* reference luma PA */
#define MTK_VENC_REG_REF_C_ADDR           0x003Cu /* reference chroma PA */
#define MTK_VENC_REG_RCPU_ADDR            0x0040u /* RCPU scratch PA */
#define MTK_VENC_REG_SV_COMV_ADDR         0x0044u /* save co-located MV PA */
#define MTK_VENC_REG_RD_COMV_ADDR         0x0048u /* read co-located MV PA */
#define MTK_VENC_REG_IRQ_EN               0x0058u /* IRQ enable mask */
/* Directly verified in pro7s-kernel-lts44 videocodec_kernel_driver.c:191-209, 2503-2504 */
#define MTK_VENC_REG_IRQ_STATUS           0x005Cu /* [K3:191,694,2503] */
#define MTK_VENC_REG_IRQ_ACK              0x0060u /* [K3:192,683-717,2504] */
#define MTK_VENC_REG_BS_DMA_COUNT         0x0064u /* encoded H.264 byte count */
#define MTK_VENC_REG_HW_STATUS            0x0068u /* bit 0: BUSY, bit 1: IDLE */
#define MTK_VENC_REG_SW_RESET             0x006Cu /* bit 0: soft reset assert/deassert */

/* Legacy MP4 / common status counters verified in [K3:193-200] */
#define MTK_VENC_REG_MP4_STATUS           0x0664u /* [K3:199] */
#define MTK_VENC_REG_MP4_IRQ_ENABLE       0x0668u /* [K3:197] */
#define MTK_VENC_REG_MP4_IRQ_ACK          0x0678u /* [K3:193] */
#define MTK_VENC_REG_MP4_IRQ_STATUS       0x067Cu /* [K3:194] */
#define MTK_VENC_REG_BYTE_COUNT           0x0680u /* [K3:196] */
#define MTK_VENC_REG_ZERO_COEF_COUNT      0x0688u /* [K3:195] */
#define MTK_VENC_REG_MP4_MVQP_STATUS      0x06E4u /* [K3:200] */

/* VENC IRQ Status / ACK Bits [K3:204-209] */
#define MTK_VENC_IRQ_SPS                  0x01u
#define MTK_VENC_IRQ_PPS                  0x02u
#define MTK_VENC_IRQ_FRM                  0x04u
#define MTK_VENC_IRQ_DRAM                 0x08u
#define MTK_VENC_IRQ_PAUSE                0x10u
#define MTK_VENC_IRQ_SWITCH               0x20u
#define MTK_VENC_IRQ_ALL                  0x3Fu

#define MTK_VENC_CTRL_START               MTK_VENC_BIT(0)
#define MTK_VENC_HW_STATUS_BUSY           MTK_VENC_BIT(0)
#define MTK_VENC_SW_RESET_ASSERT          MTK_VENC_BIT(0)

#define MTK_VENC_MODE_IDR_BIT             MTK_VENC_BIT(0)
#define MTK_VENC_MODE_CABAC_BIT           MTK_VENC_BIT(1)
#define MTK_VENC_MODE_DEBLOCK_BIT         MTK_VENC_BIT(2)
#define MTK_VENC_MODE_8X8_DCT_BIT         MTK_VENC_BIT(3)
#define MTK_VENC_MODE_FMT_SHIFT           8u
#define MTK_VENC_MODE_PROFILE_SHIFT       16u

/* ==========================================================================
 * 3. Error Codes, Limits & Freestanding Memory Helpers
 * ========================================================================== */

typedef enum {
    MTK_VENC_OK            = 0,
    MTK_VENC_ERR_DISABLED  = -1,
    MTK_VENC_ERR_INVAL     = -2,
    MTK_VENC_ERR_NOMEM     = -3,
    MTK_VENC_ERR_BUSY      = -4,
    MTK_VENC_ERR_TIMEOUT   = -5,
    MTK_VENC_ERR_IO        = -6,
    MTK_VENC_ERR_STATE     = -7,
    MTK_VENC_ERR_OVERFLOW  = -8,
    MTK_VENC_ERR_NOSESS    = -9
} mtk_venc_status_t;

#define MTK_VENC_MIN_WIDTH                64u
#define MTK_VENC_MIN_HEIGHT               64u
#define MTK_VENC_MAX_WIDTH                1920u
#define MTK_VENC_MAX_HEIGHT               1920u
#define MTK_VENC_MAX_MBS                  8160u  /* 120*68 (1920x1088 or 1088x1920) */
#define MTK_VENC_QP_MIN                   18u
#define MTK_VENC_QP_MAX                   46u
#define MTK_VENC_QP_DEFAULT               26u
#define MTK_VENC_MIN_BITRATE_BPS          100000u
#define MTK_VENC_MAX_BITRATE_BPS          50000000u
#define MTK_VENC_MAX_SESSIONS             4u
#define MTK_VENC_DEFAULT_POLL_LIMIT       2000u
#define MTK_VENC_DEFAULT_TIMEOUT_POLLS    4000u  /* ~200 ms @ 50 us/poll */

/* Supported H.264 profiles & levels */
#define MTK_H264_PROFILE_BASELINE         66u
#define MTK_H264_PROFILE_MAIN             77u
#define MTK_H264_PROFILE_HIGH             100u

#define MTK_H264_LEVEL_31                 31u
#define MTK_H264_LEVEL_40                 40u
#define MTK_H264_LEVEL_41                 41u

/* Input pixel formats */
typedef enum {
    MTK_VENC_PIXFMT_NV12 = 0,
    MTK_VENC_PIXFMT_NV21 = 1,
    MTK_VENC_PIXFMT_I420 = 2
} mtk_venc_pixfmt_t;

/* Rate control modes */
typedef enum {
    MTK_VENC_RC_CBR = 0,
    MTK_VENC_RC_VBR = 1
} mtk_venc_rc_mode_t;

MTK_VENC_INLINE void
mtk_venc_memzero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0u; i < n; i++) {
        p[i] = 0u;
    }
}

MTK_VENC_INLINE void
mtk_venc_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++) {
        d[i] = s[i];
    }
}

MTK_VENC_INLINE uint32_t
mtk_venc_align16(uint32_t v)
{
    if (v > (0xFFFFFFFFu - 15u)) {
        return 0u;
    }
    return (v + 15u) & ~15u;
}

MTK_VENC_INLINE uint32_t
mtk_venc_clamp_u32(uint32_t v, uint32_t lo, uint32_t hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

MTK_VENC_INLINE int32_t
mtk_venc_clamp_s32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

/* ==========================================================================
 * 4. MMIO Region HAL & Boot-Arg-Gated Register Access
 * ========================================================================== */

typedef enum {
    MTK_VENC_REG_TOPCKGEN    = 0,
    MTK_VENC_REG_INFRACFG_AO = 1,
    MTK_VENC_REG_SPM         = 2,
    MTK_VENC_REG_MMSYS       = 3,
    MTK_VENC_REG_VENC_GCON   = 4,
    MTK_VENC_REG_SMI_LARB3   = 5,
    MTK_VENC_REG_VENC        = 6,
    MTK_VENC_REG_COUNT       = 7
} mtk_pro7_venc_region_t;

typedef struct {
    void *opaque;
    bool (*rd32)(void *opaque, mtk_pro7_venc_region_t region, uint32_t offset, uint32_t *val_out);
    bool (*wr32)(void *opaque, mtk_pro7_venc_region_t region, uint32_t offset, uint32_t val);
    void (*udelay)(void *opaque, uint32_t usec);
} mtk_pro7_venc_hal_t;

typedef enum {
    MTK_VENC_PWR_OFF = 0,
    MTK_VENC_PWR_ON  = 1,
    MTK_VENC_PWR_ERR = 2
} mtk_pro7_venc_pwr_state_t;

typedef struct {
    bool                      hw_enabled;         /* Strictly from boot-arg meizu_venc=1 */
    mtk_pro7_venc_hal_t       hal;
    mtk_pro7_venc_pwr_state_t power_state;
    uint32_t                  power_refcount;
    uint32_t                  poll_limit;         /* Bounded register poll iterations */
    uint32_t                  blocked_mmio_ops;   /* Count of ops blocked by hw_enabled==false */
    uint32_t                  power_on_count;
    uint32_t                  power_off_count;
    uint32_t                  soft_reset_count;
    uint32_t                  timeout_count;
    uint32_t                  overflow_count;
    uint32_t                  hw_frames_done;
    uint32_t                  last_irq_status;
    bool                      larb3_pa_bypass_ok;
} mtk_pro7_venc_hw_t;

MTK_VENC_INLINE void
mtk_pro7_venc_hw_init(mtk_pro7_venc_hw_t *hw, bool hw_enabled, const mtk_pro7_venc_hal_t *hal)
{
    if (!hw) {
        return;
    }
    mtk_venc_memzero(hw, sizeof(*hw));
    hw->hw_enabled = hw_enabled;
    hw->power_state = MTK_VENC_PWR_OFF;
    hw->poll_limit = MTK_VENC_DEFAULT_POLL_LIMIT;
    if (hal) {
        hw->hal = *hal;
    }
}

MTK_VENC_INLINE bool
mtk_venc_rd32(mtk_pro7_venc_hw_t *hw, mtk_pro7_venc_region_t reg, uint32_t off, uint32_t *out)
{
    if (!hw || !out || (unsigned)reg >= (unsigned)MTK_VENC_REG_COUNT ||
        (off & 3u) != 0u || off >= MTK_PRO7_VENC_MMIO_SIZE) {
        return false;
    }
    if (!hw->hw_enabled) {
        hw->blocked_mmio_ops++;
        return false;
    }
    if (!hw->hal.rd32) {
        return false;
    }
    return hw->hal.rd32(hw->hal.opaque, reg, off, out);
}

MTK_VENC_INLINE bool
mtk_venc_wr32(mtk_pro7_venc_hw_t *hw, mtk_pro7_venc_region_t reg, uint32_t off, uint32_t val)
{
    if (!hw || (unsigned)reg >= (unsigned)MTK_VENC_REG_COUNT ||
        (off & 3u) != 0u || off >= MTK_PRO7_VENC_MMIO_SIZE) {
        return false;
    }
    if (!hw->hw_enabled) {
        hw->blocked_mmio_ops++;
        return false;
    }
    if (!hw->hal.wr32) {
        return false;
    }
    return hw->hal.wr32(hw->hal.opaque, reg, off, val);
}

MTK_VENC_INLINE void
mtk_venc_udelay(mtk_pro7_venc_hw_t *hw, uint32_t us)
{
    if (hw && hw->hal.udelay && us > 0u) {
        hw->hal.udelay(hw->hal.opaque, us);
    }
}

/* ==========================================================================
 * 5. Safe Power-On / Power-Off FSM & Soft Reset
 *    Order: SYS_DIS/TOPAXI_PROT -> SYS_VEN MTCMOS (4 SRAM banks) ->
 *           TOPCKGEN VENC mux -> VENC_GCON (inverse SET) ->
 *           SMI_LARB3 non-sec PA-bypass -> VENC soft reset
 * ========================================================================== */

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_soft_reset(mtk_pro7_venc_hw_t *hw)
{
    uint32_t st = 0u;
    uint32_t limit;

    if (!hw) {
        return MTK_VENC_ERR_INVAL;
    }
    if (!hw->hw_enabled) {
        hw->blocked_mmio_ops++;
        return MTK_VENC_ERR_DISABLED;
    }
    limit = (hw->poll_limit > 0u) ? hw->poll_limit : MTK_VENC_DEFAULT_POLL_LIMIT;

    if (!mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_IRQ_EN, 0u)) {
        return MTK_VENC_ERR_IO;
    }
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_SW_RESET, MTK_VENC_SW_RESET_ASSERT)) {
        return MTK_VENC_ERR_IO;
    }
    mtk_venc_udelay(hw, 10u);
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_SW_RESET, 0u)) {
        return MTK_VENC_ERR_IO;
    }

    for (uint32_t i = 0u; i < limit; i++) {
        if (!mtk_venc_rd32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_HW_STATUS, &st)) {
            return MTK_VENC_ERR_IO;
        }
        if ((st & MTK_VENC_HW_STATUS_BUSY) == 0u) {
            break;
        }
        if (i + 1u == limit) {
            return MTK_VENC_ERR_TIMEOUT;
        }
        mtk_venc_udelay(hw, 5u);
    }

    /* Acknowledge any latched IRQ bits [K3:683-689] */
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_IRQ_ACK, MTK_VENC_IRQ_ALL)) {
        return MTK_VENC_ERR_IO;
    }
    hw->soft_reset_count++;
    return MTK_VENC_OK;
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_ensure_dis_and_topaxi(mtk_pro7_venc_hw_t *hw)
{
    uint32_t pwr1 = 0u, pwr2 = 0u, v = 0u;
    uint32_t limit = (hw->poll_limit > 0u) ? hw->poll_limit : MTK_VENC_DEFAULT_POLL_LIMIT;

    /* Enable SPM register control [K1:1040] */
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_POWERON_CONFIG_EN, MTK_SPM_PWR_ENABLE_VAL)) {
        return MTK_VENC_ERR_IO;
    }

    /* Check if SYS_DIS is already ON (normal on live display boot) [K1:772-808, K3:536] */
    if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_PWR_STATUS, &pwr1) ||
        !mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_PWR_STATUS_2ND, &pwr2)) {
        return MTK_VENC_ERR_IO;
    }
    if ((pwr1 & MTK_SPM_STA_DIS_MASK) == 0u || (pwr2 & MTK_SPM_STA_DIS_MASK) == 0u) {
        if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_DIS_PWR_CON, &v)) {
            return MTK_VENC_ERR_IO;
        }
        v |= MTK_SPM_PWR_ON;
        if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_DIS_PWR_CON, v)) {
            return MTK_VENC_ERR_IO;
        }
        v |= MTK_SPM_PWR_ON_2ND;
        if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_DIS_PWR_CON, v)) {
            return MTK_VENC_ERR_IO;
        }
        for (uint32_t i = 0u; i < limit; i++) {
            if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_PWR_STATUS, &pwr1) ||
                !mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_PWR_STATUS_2ND, &pwr2)) {
                return MTK_VENC_ERR_IO;
            }
            if ((pwr1 & MTK_SPM_STA_DIS_MASK) != 0u && (pwr2 & MTK_SPM_STA_DIS_MASK) != 0u) {
                break;
            }
            if (i + 1u == limit) {
                return MTK_VENC_ERR_TIMEOUT;
            }
            mtk_venc_udelay(hw, 5u);
        }
        v &= ~MTK_SPM_PWR_CLK_DIS;
        if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_DIS_PWR_CON, v)) {
            return MTK_VENC_ERR_IO;
        }
        v &= ~MTK_SPM_PWR_ISO;
        if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_DIS_PWR_CON, v)) {
            return MTK_VENC_ERR_IO;
        }
        v |= MTK_SPM_PWR_RST_B;
        if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_DIS_PWR_CON, v)) {
            return MTK_VENC_ERR_IO;
        }
        v &= ~MTK_SPM_DIS_SRAM_PDN;
        if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_DIS_PWR_CON, v)) {
            return MTK_VENC_ERR_IO;
        }
        for (uint32_t i = 0u; i < limit; i++) {
            if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_DIS_PWR_CON, &v)) {
                return MTK_VENC_ERR_IO;
            }
            if ((v & MTK_SPM_DIS_SRAM_PDN_ACK) == 0u) {
                break;
            }
            if (i + 1u == limit) {
                return MTK_VENC_ERR_TIMEOUT;
            }
            mtk_venc_udelay(hw, 5u);
        }
    }

    /* Release INFRA_TOPAXI_PROTECTEN DIS bits [2:1] if asserted [K1:799-807] */
    if (!mtk_venc_rd32(hw, MTK_VENC_REG_INFRACFG_AO, MTK_INFRA_TOPAXI_PROTECTEN, &v)) {
        return MTK_VENC_ERR_IO;
    }
    if ((v & MTK_DIS_PROT_BIT_MASK) != 0u) {
        if (!mtk_venc_wr32(hw, MTK_VENC_REG_INFRACFG_AO, MTK_INFRA_TOPAXI_PROTECTEN,
                           v & ~MTK_DIS_PROT_BIT_MASK)) {
            return MTK_VENC_ERR_IO;
        }
    }
    for (uint32_t i = 0u; i < limit; i++) {
        if (!mtk_venc_rd32(hw, MTK_VENC_REG_INFRACFG_AO, MTK_INFRA_TOPAXI_PROTECTSTA1, &v)) {
            return MTK_VENC_ERR_IO;
        }
        if ((v & MTK_DIS_PROT_BIT_MASK) == 0u) {
            break;
        }
        if (i + 1u == limit) {
            return MTK_VENC_ERR_TIMEOUT;
        }
        mtk_venc_udelay(hw, 5u);
    }

    /* Ungate MMSYS SMI_COMMON clock (standard polarity: CLR = ungate) [K3:542] */
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_MMSYS, MTK_MMSYS_CG_CLR0, MTK_MMSYS_CG0_SMI_COMMON_BIT)) {
        return MTK_VENC_ERR_IO;
    }
    return MTK_VENC_OK;
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_power_on(mtk_pro7_venc_hw_t *hw)
{
    uint32_t v = 0u, pwr1 = 0u, pwr2 = 0u;
    uint32_t limit;
    mtk_venc_status_t st;

    if (!hw) {
        return MTK_VENC_ERR_INVAL;
    }
    /* STRICT SAFETY GATE: 0 MMIO reads/writes when meizu_venc=0! */
    if (!hw->hw_enabled) {
        hw->blocked_mmio_ops++;
        return MTK_VENC_ERR_DISABLED;
    }
    if (hw->power_state == MTK_VENC_PWR_ON) {
        hw->power_refcount++;
        return MTK_VENC_OK;
    }

    limit = (hw->poll_limit > 0u) ? hw->poll_limit : MTK_VENC_DEFAULT_POLL_LIMIT;

    /* Stage 1: Ensure parent SYS_DIS, TOPAXI_PROT release, and SMI_COMMON clock [K3:536-547] */
    st = mtk_pro7_venc_ensure_dis_and_topaxi(hw);
    if (st != MTK_VENC_OK) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return st;
    }

    /* Stage 2: SYS_VEN MTCMOS power-on [K1:1069-1117] */
    if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, &v)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    v |= MTK_SPM_PWR_ON;
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    v |= MTK_SPM_PWR_ON_2ND;
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    for (uint32_t i = 0u; i < limit; i++) {
        if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_PWR_STATUS, &pwr1) ||
            !mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_PWR_STATUS_2ND, &pwr2)) {
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_IO;
        }
        if ((pwr1 & MTK_SPM_STA_VEN_MASK) != 0u && (pwr2 & MTK_SPM_STA_VEN_MASK) != 0u) {
            break;
        }
        if (i + 1u == limit) {
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_TIMEOUT;
        }
        mtk_venc_udelay(hw, 5u);
    }

    v &= ~MTK_SPM_PWR_CLK_DIS;
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    v &= ~MTK_SPM_PWR_ISO;
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    v |= MTK_SPM_PWR_RST_B;
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }

    /* Clear VEN_SRAM_PDN bits 8..11 ONE BY ONE with per-bank ACK wait [K1:1087-1115] */
    for (uint32_t bank = 0u; bank < MTK_SPM_VEN_SRAM_BANKS; bank++) {
        uint32_t pdn_bit = MTK_VENC_BIT(8u + bank);
        uint32_t ack_bit = MTK_VENC_BIT(12u + bank);
        if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, &v)) {
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_IO;
        }
        v &= ~pdn_bit;
        if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v)) {
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_IO;
        }
        for (uint32_t i = 0u; i < limit; i++) {
            if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, &v)) {
                hw->power_state = MTK_VENC_PWR_ERR;
                return MTK_VENC_ERR_IO;
            }
            if ((v & ack_bit) == 0u) {
                break;
            }
            if (i + 1u == limit) {
                hw->power_state = MTK_VENC_PWR_ERR;
                return MTK_VENC_ERR_TIMEOUT;
            }
            mtk_venc_udelay(hw, 5u);
        }
    }

    /* Stage 3: TOPCKGEN ungate TOP_MUX_VENC (CLK_CFG_1 bit 23 = 0, UPD bit 6) [K2:565-566] */
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_TOPCKGEN, MTK_TOPCK_CLK_CFG_1_CLR, MTK_TOP_MUX_VENC_PDN_BIT) ||
        !mtk_venc_wr32(hw, MTK_VENC_REG_TOPCKGEN, MTK_TOPCK_CLK_CFG_UPDATE, MTK_TOP_MUX_VENC_UPD_BIT)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }

    /* Stage 4: VENC_GCON INVERSE ungate (SET=+0x04 enables clocks; CON bit=1) [K2:1150-1166] */
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_VENC_GCON, MTK_VENC_GCON_CG_SET, MTK_VENC_CG_H264_MASK)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    if (!mtk_venc_rd32(hw, MTK_VENC_REG_VENC_GCON, MTK_VENC_GCON_CG_CON, &v) ||
        (v & MTK_VENC_CG_H264_MASK) != MTK_VENC_CG_H264_MASK) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }

    /* Stage 5: SMI_LARB3 OSTD + non-sec PA-bypass (MMU_EN=0 on all H.264 VENC ports) [K4, K5] */
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_SMI_LARB3, MTK_SMI_LARB_OSTD_CTRL_EN, 1u)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    hw->larb3_pa_bypass_ok = true;
    for (uint32_t port = 0u; port < MTK_LARB3_PORT_COUNT; port++) {
        if ((MTK_LARB3_H264_PORT_MASK & MTK_VENC_BIT(port)) == 0u) {
            continue;
        }
        uint32_t reg_off = MTK_SMI_LARB_NON_SEC_CON(port);
        if (!mtk_venc_wr32(hw, MTK_VENC_REG_SMI_LARB3, reg_off, 0u) ||
            !mtk_venc_rd32(hw, MTK_VENC_REG_SMI_LARB3, reg_off, &v)) {
            hw->larb3_pa_bypass_ok = false;
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_IO;
        }
        if ((v & MTK_SMI_LARB_NON_SEC_MMU_EN) != 0u) {
            hw->larb3_pa_bypass_ok = false;
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_IO;
        }
    }

    /* Stage 6: VENC soft reset & clear stale IRQ flags */
    st = mtk_pro7_venc_soft_reset(hw);
    if (st != MTK_VENC_OK) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return st;
    }

    hw->power_state = MTK_VENC_PWR_ON;
    hw->power_refcount = 1u;
    hw->power_on_count++;
    return MTK_VENC_OK;
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_power_off(mtk_pro7_venc_hw_t *hw, bool force)
{
    uint32_t v = 0u, pwr1 = 0u, pwr2 = 0u;
    uint32_t limit;

    if (!hw) {
        return MTK_VENC_ERR_INVAL;
    }
    /* STRICT SAFETY GATE: 0 MMIO reads/writes when meizu_venc=0! */
    if (!hw->hw_enabled) {
        hw->blocked_mmio_ops++;
        return MTK_VENC_ERR_DISABLED;
    }
    if (hw->power_state == MTK_VENC_PWR_OFF) {
        hw->power_refcount = 0u;
        return MTK_VENC_OK;
    }
    if (!force && hw->power_refcount > 1u) {
        hw->power_refcount--;
        return MTK_VENC_OK;
    }

    limit = (hw->poll_limit > 0u) ? hw->poll_limit : MTK_VENC_DEFAULT_POLL_LIMIT;

    /* Reverse Stage 6: Quiesce/reset VENC core if it was ON */
    if (hw->power_state == MTK_VENC_PWR_ON) {
        (void)mtk_pro7_venc_soft_reset(hw);
    }

    /* Reverse Stage 4: VENC_GCON INVERSE gate (CLR=+0x08 disables clocks) [K2:1317,1844] */
    (void)mtk_venc_wr32(hw, MTK_VENC_REG_VENC_GCON, MTK_VENC_GCON_CG_CLR, MTK_VENC_CG_H264_MASK);

    /* Reverse Stage 3: TOPCKGEN gate TOP_MUX_VENC [K2:566] */
    (void)mtk_venc_wr32(hw, MTK_VENC_REG_TOPCKGEN, MTK_TOPCK_CLK_CFG_1_SET, MTK_TOP_MUX_VENC_PDN_BIT);
    (void)mtk_venc_wr32(hw, MTK_VENC_REG_TOPCKGEN, MTK_TOPCK_CLK_CFG_UPDATE, MTK_TOP_MUX_VENC_UPD_BIT);

    /* Reverse Stage 2: SYS_VEN MTCMOS power-down [K1:1042-1068] */
    /* NOTE: NEVER power off SYS_DIS or SMI_COMMON — live AMOLED display depends on them! */
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_POWERON_CONFIG_EN, MTK_SPM_PWR_ENABLE_VAL)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, &v)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    v |= MTK_SPM_VEN_SRAM_PDN_ALL;
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v)) {
        hw->power_state = MTK_VENC_PWR_ERR;
        return MTK_VENC_ERR_IO;
    }
    for (uint32_t i = 0u; i < limit; i++) {
        if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, &v)) {
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_IO;
        }
        if ((v & MTK_SPM_VEN_SRAM_PDN_ACK_ALL) == MTK_SPM_VEN_SRAM_PDN_ACK_ALL) {
            break;
        }
        if (i + 1u == limit) {
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_TIMEOUT;
        }
        mtk_venc_udelay(hw, 5u);
    }

    v |= MTK_SPM_PWR_ISO;
    (void)mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v);
    v |= MTK_SPM_PWR_CLK_DIS;
    (void)mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v);
    v &= ~MTK_SPM_PWR_RST_B;
    (void)mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v);
    v &= ~MTK_SPM_PWR_ON;
    (void)mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v);
    v &= ~MTK_SPM_PWR_ON_2ND;
    (void)mtk_venc_wr32(hw, MTK_VENC_REG_SPM, MTK_SPM_VEN_PWR_CON, v);

    for (uint32_t i = 0u; i < limit; i++) {
        if (!mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_PWR_STATUS, &pwr1) ||
            !mtk_venc_rd32(hw, MTK_VENC_REG_SPM, MTK_SPM_PWR_STATUS_2ND, &pwr2)) {
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_IO;
        }
        if ((pwr1 & MTK_SPM_STA_VEN_MASK) == 0u && (pwr2 & MTK_SPM_STA_VEN_MASK) == 0u) {
            break;
        }
        if (i + 1u == limit) {
            hw->power_state = MTK_VENC_PWR_ERR;
            return MTK_VENC_ERR_TIMEOUT;
        }
        mtk_venc_udelay(hw, 5u);
    }

    hw->power_state = MTK_VENC_PWR_OFF;
    hw->power_refcount = 0u;
    hw->larb3_pa_bypass_ok = false;
    hw->power_off_count++;
    return MTK_VENC_OK;
}

/* ==========================================================================
 * 6. ITU-T H.264 RBSP Bitstream Writer, Exp-Golomb UE/SE, SPS/PPS & avcC
 * ========================================================================== */

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   byte_pos;
    uint8_t  bit_pos;  /* 0..7 bits already written into current byte */
    bool     overflow;
} mtk_h264_bw_t;

MTK_VENC_INLINE void
mtk_h264_bw_init(mtk_h264_bw_t *bw, uint8_t *buf, size_t cap)
{
    bw->buf = buf;
    bw->cap = cap;
    bw->byte_pos = 0u;
    bw->bit_pos = 0u;
    bw->overflow = (buf == NULL || cap == 0u);
    if (!bw->overflow) {
        bw->buf[0] = 0u;
    }
}

MTK_VENC_INLINE void
mtk_h264_bw_put_bit(mtk_h264_bw_t *bw, uint32_t bit)
{
    if (bw->overflow) {
        return;
    }
    if (bw->byte_pos >= bw->cap) {
        bw->overflow = true;
        return;
    }
    if ((bit & 1u) != 0u) {
        bw->buf[bw->byte_pos] |= (uint8_t)(1u << (7u - bw->bit_pos));
    }
    bw->bit_pos++;
    if (bw->bit_pos == 8u) {
        bw->bit_pos = 0u;
        bw->byte_pos++;
        if (bw->byte_pos < bw->cap) {
            bw->buf[bw->byte_pos] = 0u;
        }
    }
}

MTK_VENC_INLINE void
mtk_h264_bw_put_bits(mtk_h264_bw_t *bw, uint32_t val, uint32_t nbits)
{
    if (nbits == 0u || nbits > 32u) {
        bw->overflow = true;
        return;
    }
    for (uint32_t i = nbits; i > 0u; i--) {
        mtk_h264_bw_put_bit(bw, (val >> (i - 1u)) & 1u);
    }
}

/* Unsigned Exp-Golomb ue(v): ITU-T H.264 §9.1 */
MTK_VENC_INLINE void
mtk_h264_bw_put_ue(mtk_h264_bw_t *bw, uint32_t v)
{
    if (v == 0xFFFFFFFFu) {
        bw->overflow = true;
        return;
    }
    uint32_t code = v + 1u;
    uint32_t bits = 0u;
    uint32_t tmp = code;
    while (tmp > 1u) {
        tmp >>= 1;
        bits++;
    }
    for (uint32_t i = 0u; i < bits; i++) {
        mtk_h264_bw_put_bit(bw, 0u);
    }
    mtk_h264_bw_put_bits(bw, code, bits + 1u);
}

/* Signed Exp-Golomb se(v): ITU-T H.264 §9.1.1 (0->0, +k->2k-1, -k->2k) */
MTK_VENC_INLINE void
mtk_h264_bw_put_se(mtk_h264_bw_t *bw, int32_t v)
{
    uint32_t mapped;
    if (v <= 0) {
        mapped = (uint32_t)(-(int64_t)v * 2LL);
    } else {
        mapped = (uint32_t)((int64_t)v * 2LL - 1LL);
    }
    mtk_h264_bw_put_ue(bw, mapped);
}

/* rbsp_trailing_bits(): '1' followed by zero padding to byte boundary */
MTK_VENC_INLINE size_t
mtk_h264_bw_finish_rbsp(mtk_h264_bw_t *bw)
{
    mtk_h264_bw_put_bit(bw, 1u);
    while (bw->bit_pos != 0u && !bw->overflow) {
        mtk_h264_bw_put_bit(bw, 0u);
    }
    return bw->overflow ? 0u : bw->byte_pos;
}

/* Convert RBSP bytes into EBSP bytes (NAL header + emulation_prevention_three_byte 0x03) */
MTK_VENC_INLINE size_t
mtk_h264_pack_nalu(uint8_t nal_header, const uint8_t *rbsp, size_t rbsp_len,
                   uint8_t *out, size_t out_cap)
{
    size_t pos = 0u;
    uint32_t zeros = 0u;

    if (!rbsp || !out || rbsp_len == 0u || out_cap < 2u) {
        return 0u;
    }
    out[pos++] = nal_header;
    for (size_t i = 0u; i < rbsp_len; i++) {
        uint8_t b = rbsp[i];
        if (zeros >= 2u && b <= 0x03u) {
            if (pos >= out_cap) {
                return 0u;
            }
            out[pos++] = 0x03u;
            zeros = 0u;
        }
        if (pos >= out_cap) {
            return 0u;
        }
        out[pos++] = b;
        zeros = (b == 0u) ? (zeros + 1u) : 0u;
    }
    return pos;
}

typedef struct {
    uint32_t width;        /* Visible width (e.g. 540, 1080, 1280, 1920) */
    uint32_t height;       /* Visible height (e.g. 960, 1920, 720, 1080) */
    uint32_t fps;          /* Frames per second (1..60) */
    uint8_t  profile_idc;  /* 66 (Baseline), 77 (Main), 100 (High) */
    uint8_t  level_idc;    /* 31 (3.1), 40 (4.0), 41 (4.1), or 0=auto */
    uint8_t  init_qp;      /* 18..46 */
    uint8_t  full_range;   /* 0=limited video range, 1=full range */
} mtk_h264_param_cfg_t;

MTK_VENC_INLINE bool
mtk_venc_validate_dims(uint32_t width, uint32_t height)
{
    if (width < MTK_VENC_MIN_WIDTH || height < MTK_VENC_MIN_HEIGHT ||
        width > MTK_VENC_MAX_WIDTH || height > MTK_VENC_MAX_HEIGHT) {
        return false;
    }
    /* 4:2:0 cropping requires even visible dimensions */
    if ((width & 1u) != 0u || (height & 1u) != 0u) {
        return false;
    }
    uint32_t mb_w = mtk_venc_align16(width) / 16u;
    uint32_t mb_h = mtk_venc_align16(height) / 16u;
    if (mb_w == 0u || mb_h == 0u || (mb_w * mb_h) > MTK_VENC_MAX_MBS) {
        return false;
    }
    return true;
}

MTK_VENC_INLINE uint8_t
mtk_venc_resolve_profile(uint8_t profile_idc)
{
    if (profile_idc == MTK_H264_PROFILE_BASELINE ||
        profile_idc == MTK_H264_PROFILE_MAIN ||
        profile_idc == MTK_H264_PROFILE_HIGH) {
        return profile_idc;
    }
    return MTK_H264_PROFILE_HIGH;
}

MTK_VENC_INLINE uint8_t
mtk_venc_resolve_level(uint32_t width, uint32_t height, uint32_t fps, uint8_t requested)
{
    uint32_t mbs = (mtk_venc_align16(width) / 16u) * (mtk_venc_align16(height) / 16u);
    uint32_t safe_fps = (fps == 0u) ? 30u : fps;
    uint32_t mbps = mbs * safe_fps;
    uint8_t min_level;

    /* ITU-T H.264 Table A-1: Level 3.1 max FS=3600 MBs, MBPS=108000; Level 4.0/4.1 max FS=8192 */
    if (mbs <= 3600u && mbps <= 108000u) {
        min_level = MTK_H264_LEVEL_31;
    } else {
        min_level = MTK_H264_LEVEL_40;
    }
    if (requested == MTK_H264_LEVEL_31 || requested == MTK_H264_LEVEL_40 ||
        requested == MTK_H264_LEVEL_41) {
        return (requested >= min_level) ? requested : min_level;
    }
    return min_level;
}

/*
 * Synthesize H.264 SPS NAL unit (without Annex-B start code; starts with 0x67).
 * Handles exact 4:2:0 frame cropping:
 *   540x960   -> coded 544x960  (34x60 MBs),  crop_right=2, crop_bottom=0
 *   1080x1920 -> coded 1088x1920 (68x120 MBs), crop_right=4, crop_bottom=0
 *   1280x720  -> coded 1280x720 (80x45 MBs),  frame_cropping_flag=0
 *   1920x1080 -> coded 1920x1088 (120x68 MBs), crop_right=0, crop_bottom=4
 */
MTK_VENC_INLINE size_t
mtk_pro7_venc_build_sps(const mtk_h264_param_cfg_t *cfg, uint8_t *nal_out, size_t nal_cap)
{
    uint8_t rbsp[96];
    mtk_h264_bw_t bw;

    if (!cfg || !nal_out || !mtk_venc_validate_dims(cfg->width, cfg->height)) {
        return 0u;
    }
    uint8_t profile = mtk_venc_resolve_profile(cfg->profile_idc);
    uint32_t fps = (cfg->fps >= 1u && cfg->fps <= 60u) ? cfg->fps : 30u;
    uint8_t level = mtk_venc_resolve_level(cfg->width, cfg->height, fps, cfg->level_idc);
    uint8_t constraint_flags = (profile == MTK_H264_PROFILE_BASELINE) ? 0xC0u :
                               (profile == MTK_H264_PROFILE_MAIN)     ? 0x40u : 0x00u;

    uint32_t aligned_w = mtk_venc_align16(cfg->width);
    uint32_t aligned_h = mtk_venc_align16(cfg->height);
    uint32_t mb_w = aligned_w / 16u;
    uint32_t mb_h = aligned_h / 16u;
    uint32_t crop_right  = (aligned_w - cfg->width) / 2u;   /* CropUnitX = 2 for 4:2:0 */
    uint32_t crop_bottom = (aligned_h - cfg->height) / 2u;  /* CropUnitY = 2 for progressive 4:2:0 */
    uint32_t has_crop = (crop_right != 0u || crop_bottom != 0u) ? 1u : 0u;
    uint32_t is_hd = (cfg->width >= 1280u || cfg->height >= 1280u) ? 1u : 0u;

    mtk_h264_bw_init(&bw, rbsp, sizeof(rbsp));
    mtk_h264_bw_put_bits(&bw, profile, 8u);                 /* profile_idc */
    mtk_h264_bw_put_bits(&bw, constraint_flags, 8u);        /* constraint_set0..5 + reserved */
    mtk_h264_bw_put_bits(&bw, level, 8u);                   /* level_idc */
    mtk_h264_bw_put_ue(&bw, 0u);                            /* seq_parameter_set_id */

    if (profile == MTK_H264_PROFILE_HIGH) {
        mtk_h264_bw_put_ue(&bw, 1u);                        /* chroma_format_idc = 1 (4:2:0) */
        mtk_h264_bw_put_ue(&bw, 0u);                        /* bit_depth_luma_minus8 */
        mtk_h264_bw_put_ue(&bw, 0u);                        /* bit_depth_chroma_minus8 */
        mtk_h264_bw_put_bit(&bw, 0u);                       /* qpprime_y_zero_transform_bypass_flag */
        mtk_h264_bw_put_bit(&bw, 0u);                       /* seq_scaling_matrix_present_flag */
    }

    mtk_h264_bw_put_ue(&bw, 4u);                            /* log2_max_frame_num_minus4 (MaxFrameNum=256) */
    mtk_h264_bw_put_ue(&bw, 2u);                            /* pic_order_cnt_type = 2 (IPPP zero-reorder) */
    mtk_h264_bw_put_ue(&bw, 1u);                            /* max_num_ref_frames = 1 */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* gaps_in_frame_num_value_allowed_flag */
    mtk_h264_bw_put_ue(&bw, mb_w - 1u);                     /* pic_width_in_mbs_minus1 */
    mtk_h264_bw_put_ue(&bw, mb_h - 1u);                     /* pic_height_in_map_units_minus1 */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* frame_mbs_only_flag = 1 (progressive) */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* direct_8x8_inference_flag = 1 */

    mtk_h264_bw_put_bit(&bw, has_crop);                     /* frame_cropping_flag */
    if (has_crop != 0u) {
        mtk_h264_bw_put_ue(&bw, 0u);                        /* frame_crop_left_offset */
        mtk_h264_bw_put_ue(&bw, crop_right);                /* frame_crop_right_offset */
        mtk_h264_bw_put_ue(&bw, 0u);                        /* frame_crop_top_offset */
        mtk_h264_bw_put_ue(&bw, crop_bottom);               /* frame_crop_bottom_offset */
    }

    /* VUI parameters for iOS VideoToolbox / AVPlayer / QuickTime compatibility */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* vui_parameters_present_flag */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* aspect_ratio_info_present_flag */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* overscan_info_present_flag */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* video_signal_type_present_flag */
    mtk_h264_bw_put_bits(&bw, 5u, 3u);                      /* video_format = 5 (unspecified) */
    mtk_h264_bw_put_bit(&bw, cfg->full_range ? 1u : 0u);    /* video_full_range_flag */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* colour_description_present_flag */
    mtk_h264_bw_put_bits(&bw, is_hd ? 1u : 6u, 8u);         /* colour_primaries (BT.709 / BT.601) */
    mtk_h264_bw_put_bits(&bw, is_hd ? 1u : 6u, 8u);         /* transfer_characteristics */
    mtk_h264_bw_put_bits(&bw, is_hd ? 1u : 6u, 8u);         /* matrix_coefficients */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* chroma_loc_info_present_flag */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* timing_info_present_flag */
    mtk_h264_bw_put_bits(&bw, 1u, 32u);                     /* num_units_in_tick = 1 */
    mtk_h264_bw_put_bits(&bw, fps * 2u, 32u);               /* time_scale = 2 * fps */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* fixed_frame_rate_flag */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* nal_hrd_parameters_present_flag */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* vcl_hrd_parameters_present_flag */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* pic_struct_present_flag */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* bitstream_restriction_flag */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* motion_vectors_over_pic_boundaries_flag */
    mtk_h264_bw_put_ue(&bw, 0u);                            /* max_bytes_per_pic_denom */
    mtk_h264_bw_put_ue(&bw, 0u);                            /* max_bits_per_mb_denom */
    mtk_h264_bw_put_ue(&bw, 11u);                           /* log2_max_mv_length_horizontal */
    mtk_h264_bw_put_ue(&bw, 11u);                           /* log2_max_mv_length_vertical */
    mtk_h264_bw_put_ue(&bw, 0u);                            /* max_num_reorder_frames = 0 */
    mtk_h264_bw_put_ue(&bw, 1u);                            /* max_dec_frame_buffering = 1 */

    size_t rbsp_len = mtk_h264_bw_finish_rbsp(&bw);
    if (rbsp_len == 0u) {
        return 0u;
    }
    /* NAL header: forbidden=0, nal_ref_idc=3, nal_unit_type=7 (SPS) => 0x67 */
    return mtk_h264_pack_nalu(0x67u, rbsp, rbsp_len, nal_out, nal_cap);
}

/*
 * Synthesize H.264 PPS NAL unit (without Annex-B start code; starts with 0x68).
 */
MTK_VENC_INLINE size_t
mtk_pro7_venc_build_pps(const mtk_h264_param_cfg_t *cfg, uint8_t *nal_out, size_t nal_cap)
{
    uint8_t rbsp[32];
    mtk_h264_bw_t bw;

    if (!cfg || !nal_out) {
        return 0u;
    }
    uint8_t profile = mtk_venc_resolve_profile(cfg->profile_idc);
    uint32_t cabac = (profile == MTK_H264_PROFILE_BASELINE) ? 0u : 1u;
    int32_t init_qp = (int32_t)mtk_venc_clamp_u32(
        cfg->init_qp == 0u ? MTK_VENC_QP_DEFAULT : cfg->init_qp,
        MTK_VENC_QP_MIN, MTK_VENC_QP_MAX);

    mtk_h264_bw_init(&bw, rbsp, sizeof(rbsp));
    mtk_h264_bw_put_ue(&bw, 0u);                            /* pic_parameter_set_id */
    mtk_h264_bw_put_ue(&bw, 0u);                            /* seq_parameter_set_id */
    mtk_h264_bw_put_bit(&bw, cabac);                        /* entropy_coding_mode_flag */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* bottom_field_pic_order_in_frame_present_flag */
    mtk_h264_bw_put_ue(&bw, 0u);                            /* num_slice_groups_minus1 */
    mtk_h264_bw_put_ue(&bw, 0u);                            /* num_ref_idx_l0_default_active_minus1 */
    mtk_h264_bw_put_ue(&bw, 0u);                            /* num_ref_idx_l1_default_active_minus1 */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* weighted_pred_flag */
    mtk_h264_bw_put_bits(&bw, 0u, 2u);                      /* weighted_bipred_idc */
    mtk_h264_bw_put_se(&bw, init_qp - 26);                  /* pic_init_qp_minus26 */
    mtk_h264_bw_put_se(&bw, 0);                             /* pic_init_qs_minus26 */
    mtk_h264_bw_put_se(&bw, 0);                             /* chroma_qp_index_offset */
    mtk_h264_bw_put_bit(&bw, 1u);                           /* deblocking_filter_control_present_flag */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* constrained_intra_pred_flag */
    mtk_h264_bw_put_bit(&bw, 0u);                           /* redundant_pic_cnt_present_flag */

    if (profile == MTK_H264_PROFILE_HIGH) {
        mtk_h264_bw_put_bit(&bw, 1u);                       /* transform_8x8_mode_flag */
        mtk_h264_bw_put_bit(&bw, 0u);                       /* pic_scaling_matrix_present_flag */
        mtk_h264_bw_put_se(&bw, 0);                         /* second_chroma_qp_index_offset */
    }

    size_t rbsp_len = mtk_h264_bw_finish_rbsp(&bw);
    if (rbsp_len == 0u) {
        return 0u;
    }
    /* NAL header: forbidden=0, nal_ref_idc=3, nal_unit_type=8 (PPS) => 0x68 */
    return mtk_h264_pack_nalu(0x68u, rbsp, rbsp_len, nal_out, nal_cap);
}

/*
 * Build Annex-B (00 00 00 01 SPS 00 00 00 01 PPS) AND ISO/IEC 14496-15 avcC box.
 */
MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_build_headers(const mtk_h264_param_cfg_t *cfg,
                            uint8_t *annexb_out, size_t annexb_cap, uint32_t *annexb_len_out,
                            uint8_t *avcc_out, size_t avcc_cap, uint32_t *avcc_len_out,
                            uint32_t *sps_len_out, uint32_t *pps_len_out)
{
    uint8_t sps[96];
    uint8_t pps[32];
    size_t sps_len, pps_len;
    size_t ab_need, avcc_need;

    if (!cfg || !annexb_out || !annexb_len_out || !avcc_out || !avcc_len_out) {
        return MTK_VENC_ERR_INVAL;
    }
    sps_len = mtk_pro7_venc_build_sps(cfg, sps, sizeof(sps));
    pps_len = mtk_pro7_venc_build_pps(cfg, pps, sizeof(pps));
    if (sps_len < 4u || pps_len < 2u) {
        return MTK_VENC_ERR_INVAL;
    }

    ab_need = 4u + sps_len + 4u + pps_len;
    if (ab_need > annexb_cap) {
        return MTK_VENC_ERR_NOMEM;
    }
    annexb_out[0] = 0x00u;
    annexb_out[1] = 0x00u;
    annexb_out[2] = 0x00u;
    annexb_out[3] = 0x01u;
    mtk_venc_memcpy(annexb_out + 4u, sps, sps_len);
    annexb_out[4u + sps_len + 0u] = 0x00u;
    annexb_out[4u + sps_len + 1u] = 0x00u;
    annexb_out[4u + sps_len + 2u] = 0x00u;
    annexb_out[4u + sps_len + 3u] = 0x01u;
    mtk_venc_memcpy(annexb_out + 8u + sps_len, pps, pps_len);
    *annexb_len_out = (uint32_t)ab_need;

    /* AVCDecoderConfigurationRecord (ISO/IEC 14496-15 §5.2.4.1.1) */
    bool is_high = (sps[1] == MTK_H264_PROFILE_HIGH);
    avcc_need = 6u + 2u + sps_len + 1u + 2u + pps_len + (is_high ? 4u : 0u);
    if (avcc_need > avcc_cap) {
        return MTK_VENC_ERR_NOMEM;
    }
    size_t p = 0u;
    avcc_out[p++] = 0x01u;                           /* configurationVersion */
    avcc_out[p++] = sps[1];                          /* AVCProfileIndication */
    avcc_out[p++] = sps[2];                          /* profile_compatibility */
    avcc_out[p++] = sps[3];                          /* AVCLevelIndication */
    avcc_out[p++] = 0xFFu;                           /* 6x'1' | lengthSizeMinusOne=3 (4-byte lengths) */
    avcc_out[p++] = 0xE1u;                           /* 3x'1' | numOfSequenceParameterSets=1 */
    avcc_out[p++] = (uint8_t)((sps_len >> 8) & 0xFFu);
    avcc_out[p++] = (uint8_t)(sps_len & 0xFFu);
    mtk_venc_memcpy(avcc_out + p, sps, sps_len);
    p += sps_len;
    avcc_out[p++] = 0x01u;                           /* numOfPictureParameterSets=1 */
    avcc_out[p++] = (uint8_t)((pps_len >> 8) & 0xFFu);
    avcc_out[p++] = (uint8_t)(pps_len & 0xFFu);
    mtk_venc_memcpy(avcc_out + p, pps, pps_len);
    p += pps_len;
    if (is_high) {
        avcc_out[p++] = 0xFDu;                       /* 6x'1' | chroma_format=1 (4:2:0) */
        avcc_out[p++] = 0xF8u;                       /* 5x'1' | bit_depth_luma_minus8=0 */
        avcc_out[p++] = 0xF8u;                       /* 5x'1' | bit_depth_chroma_minus8=0 */
        avcc_out[p++] = 0x00u;                       /* numOfSequenceParameterSetExt=0 */
    }
    *avcc_len_out = (uint32_t)p;
    if (sps_len_out) {
        *sps_len_out = (uint32_t)sps_len;
    }
    if (pps_len_out) {
        *pps_len_out = (uint32_t)pps_len;
    }
    return MTK_VENC_OK;
}

/* ==========================================================================
 * 7. CBR / VBR QP Rate Controller (qp 18..46, IDR cadence, zero div-by-zero)
 * ========================================================================== */

typedef struct {
    mtk_venc_rc_mode_t mode;
    uint32_t           target_bitrate_bps;
    uint32_t           fps;
    uint32_t           gop_size;
    uint32_t           min_qp;
    uint32_t           max_qp;
    uint32_t           current_qp;
    uint64_t           target_bits_per_frame;
    uint64_t           window_cap_bits;
    uint64_t           buffer_fullness_bits;
    uint64_t           total_bits;
    uint64_t           frame_index;
    uint32_t           frames_since_idr;
    uint32_t           idr_pic_id;
    uint32_t           frame_num;
    uint32_t           idr_count;
    uint32_t           p_frame_count;
    uint32_t           scene_change_count;
    bool               idr_requested;
} mtk_pro7_venc_rc_t;

MTK_VENC_INLINE void
mtk_pro7_venc_rc_init(mtk_pro7_venc_rc_t *rc, mtk_venc_rc_mode_t mode,
                      uint32_t target_bitrate_bps, uint32_t fps, uint32_t gop_size,
                      uint32_t min_qp, uint32_t max_qp, uint32_t init_qp)
{
    if (!rc) {
        return;
    }
    mtk_venc_memzero(rc, sizeof(*rc));
    rc->mode = (mode == MTK_VENC_RC_VBR) ? MTK_VENC_RC_VBR : MTK_VENC_RC_CBR;
    rc->fps = (fps == 0u) ? 30u : mtk_venc_clamp_u32(fps, 1u, 60u);
    rc->target_bitrate_bps = mtk_venc_clamp_u32(
        target_bitrate_bps == 0u ? 4000000u : target_bitrate_bps,
        MTK_VENC_MIN_BITRATE_BPS, MTK_VENC_MAX_BITRATE_BPS);
    rc->gop_size = (gop_size == 0u) ? rc->fps : mtk_venc_clamp_u32(gop_size, 1u, 300u);

    uint32_t lo = mtk_venc_clamp_u32(min_qp == 0u ? MTK_VENC_QP_MIN : min_qp,
                                     MTK_VENC_QP_MIN, MTK_VENC_QP_MAX);
    uint32_t hi = mtk_venc_clamp_u32(max_qp == 0u ? MTK_VENC_QP_MAX : max_qp,
                                     MTK_VENC_QP_MIN, MTK_VENC_QP_MAX);
    if (lo > hi) {
        uint32_t t = lo;
        lo = hi;
        hi = t;
    }
    rc->min_qp = lo;
    rc->max_qp = hi;
    rc->current_qp = mtk_venc_clamp_u32(init_qp == 0u ? MTK_VENC_QP_DEFAULT : init_qp, lo, hi);

    /* Guaranteed fps >= 1 -> zero division-by-zero */
    rc->target_bits_per_frame = (uint64_t)rc->target_bitrate_bps / (uint64_t)rc->fps;
    if (rc->target_bits_per_frame < 1024ULL) {
        rc->target_bits_per_frame = 1024ULL;
    }
    /* 1-second leaky bucket window (VBR gets 2-second headroom) */
    rc->window_cap_bits = (uint64_t)rc->target_bitrate_bps *
                          ((rc->mode == MTK_VENC_RC_VBR) ? 2ULL : 1ULL);
    if (rc->window_cap_bits < rc->target_bits_per_frame * 4ULL) {
        rc->window_cap_bits = rc->target_bits_per_frame * 4ULL;
    }
    rc->buffer_fullness_bits = rc->window_cap_bits / 2ULL;
}

MTK_VENC_INLINE void
mtk_pro7_venc_rc_request_idr(mtk_pro7_venc_rc_t *rc)
{
    if (rc) {
        rc->idr_requested = true;
    }
}

MTK_VENC_INLINE void
mtk_pro7_venc_rc_prepare_frame(mtk_pro7_venc_rc_t *rc, bool force_idr,
                               bool *is_idr_out, uint32_t *qp_out,
                               uint32_t *frame_num_out, uint32_t *idr_pic_id_out)
{
    bool is_idr;
    uint32_t qp;

    if (!rc) {
        if (is_idr_out) {
            *is_idr_out = true;
        }
        if (qp_out) {
            *qp_out = MTK_VENC_QP_DEFAULT;
        }
        return;
    }

    is_idr = (rc->frame_index == 0ULL) || force_idr || rc->idr_requested ||
             (rc->frames_since_idr >= rc->gop_size);

    if (is_idr) {
        int32_t idr_qp = (int32_t)rc->current_qp - 2;
        qp = (uint32_t)mtk_venc_clamp_s32(idr_qp, (int32_t)rc->min_qp, (int32_t)rc->max_qp);
        if (frame_num_out) {
            *frame_num_out = 0u;
        }
        if (idr_pic_id_out) {
            *idr_pic_id_out = rc->idr_pic_id & 0xFFFFu;
        }
    } else {
        qp = mtk_venc_clamp_u32(rc->current_qp, rc->min_qp, rc->max_qp);
        if (frame_num_out) {
            *frame_num_out = rc->frame_num & 0xFFu;
        }
        if (idr_pic_id_out) {
            *idr_pic_id_out = rc->idr_pic_id & 0xFFFFu;
        }
    }

    if (is_idr_out) {
        *is_idr_out = is_idr;
    }
    if (qp_out) {
        *qp_out = qp;
    }
}

MTK_VENC_INLINE void
mtk_pro7_venc_rc_update(mtk_pro7_venc_rc_t *rc, uint32_t encoded_bytes, bool was_idr)
{
    if (!rc) {
        return;
    }
    uint64_t frame_bits = (uint64_t)encoded_bytes * 8ULL;
    uint64_t drain = rc->target_bits_per_frame;
    uint64_t cap = (rc->window_cap_bits > 0ULL) ? rc->window_cap_bits : 100000ULL;
    uint64_t max_fullness = cap;

    rc->total_bits += frame_bits;
    rc->frame_index++;

    if (was_idr) {
        rc->idr_count++;
        rc->frames_since_idr = 1u;
        rc->frame_num = 1u;
        rc->idr_pic_id = (rc->idr_pic_id + 1u) & 0xFFFFu;
        rc->idr_requested = false;
    } else {
        rc->p_frame_count++;
        rc->frames_since_idr++;
        rc->frame_num = (rc->frame_num + 1u) & 0xFFu;
    }

    /* Leaky bucket update: add encoded bits, drain target bits, clamp [0, 2*cap] */
    uint64_t added = rc->buffer_fullness_bits + frame_bits;
    if (added < rc->buffer_fullness_bits) {
        added = max_fullness;
    }
    rc->buffer_fullness_bits = (added > drain) ? (added - drain) : 0ULL;
    if (rc->buffer_fullness_bits > max_fullness) {
        rc->buffer_fullness_bits = max_fullness;
    }

    /* Scene-change detection on P-frame bit spikes (>3x target frame budget) */
    bool scene_spike = (!was_idr && frame_bits > (drain * 3ULL));
    if (scene_spike) {
        rc->scene_change_count++;
    }

    /* Fullness percentage in [0, 200] (safe: cap >= 4096) */
    uint64_t fill_pct = (rc->buffer_fullness_bits * 100ULL) / cap;
    int32_t qp_delta = 0;

    if (rc->mode == MTK_VENC_RC_CBR) {
        if (fill_pct >= 90ULL) {
            qp_delta = 4;
        } else if (fill_pct >= 75ULL) {
            qp_delta = 3;
        } else if (fill_pct >= 62ULL) {
            qp_delta = 2;
        } else if (fill_pct >= 54ULL) {
            qp_delta = 1;
        } else if (fill_pct <= 15ULL) {
            qp_delta = -3;
        } else if (fill_pct <= 30ULL) {
            qp_delta = -2;
        } else if (fill_pct <= 44ULL) {
            qp_delta = -1;
        }
    } else {
        /* VBR: deadband 30%..75% prevents unnecessary QP pumping */
        if (fill_pct >= 95ULL) {
            qp_delta = 3;
        } else if (fill_pct >= 85ULL) {
            qp_delta = 2;
        } else if (fill_pct > 75ULL) {
            qp_delta = 1;
        } else if (fill_pct <= 15ULL) {
            qp_delta = -2;
        } else if (fill_pct < 30ULL) {
            qp_delta = -1;
        }
    }

    if (scene_spike && qp_delta < 2) {
        qp_delta += 1;
    }

    int32_t next_qp = mtk_venc_clamp_s32((int32_t)rc->current_qp + qp_delta,
                                         (int32_t)rc->min_qp, (int32_t)rc->max_qp);
    rc->current_qp = (uint32_t)next_qp;
}

MTK_VENC_INLINE uint32_t
mtk_pro7_venc_rc_avg_bitrate(const mtk_pro7_venc_rc_t *rc)
{
    if (!rc || rc->frame_index == 0ULL || rc->fps == 0u) {
        return 0u;
    }
    uint64_t bps = (rc->total_bits * (uint64_t)rc->fps) / rc->frame_index;
    if (bps > 0xFFFFFFFFULL) {
        return 0xFFFFFFFFu;
    }
    return (uint32_t)bps;
}

/* ==========================================================================
 * 8. Hardware Encode Job Execution & Bounded IRQ/Timeout Recovery
 * ========================================================================== */

typedef struct {
    uint32_t          aligned_width;
    uint32_t          aligned_height;
    uint32_t          y_stride;
    uint32_t          c_stride;
    uint32_t          src_y_pa;
    uint32_t          src_c_pa;
    uint32_t          bs_pa;
    uint32_t          bs_capacity;
    uint32_t          rec_y_pa;
    uint32_t          rec_c_pa;
    uint32_t          ref_y_pa;
    uint32_t          ref_c_pa;
    uint32_t          rcpu_pa;
    uint32_t          sv_comv_pa;
    uint32_t          rd_comv_pa;
    uint32_t          qp;
    uint32_t          min_qp;
    uint32_t          max_qp;
    uint32_t          frame_num;
    uint32_t          idr_pic_id;
    uint32_t          timeout_polls;
    mtk_venc_pixfmt_t pixfmt;
    uint8_t           profile_idc;
    bool              is_idr;
} mtk_pro7_venc_job_t;

typedef struct {
    uint32_t bytes_used;
    uint32_t irq_status;
    uint32_t polls_taken;
    bool     reset_recovered;
} mtk_pro7_venc_job_res_t;

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_run_job(mtk_pro7_venc_hw_t *hw, const mtk_pro7_venc_job_t *job,
                      mtk_pro7_venc_job_res_t *res)
{
    uint32_t irq_sta = 0u;
    uint32_t bs_bytes = 0u;
    uint32_t polls;

    if (res) {
        mtk_venc_memzero(res, sizeof(*res));
    }
    if (!hw || !job) {
        return MTK_VENC_ERR_INVAL;
    }
    if (!hw->hw_enabled) {
        hw->blocked_mmio_ops++;
        return MTK_VENC_ERR_DISABLED;
    }
    if (hw->power_state != MTK_VENC_PWR_ON) {
        return MTK_VENC_ERR_STATE;
    }
    if (job->src_y_pa == 0u || job->src_c_pa == 0u || job->bs_pa == 0u ||
        job->bs_capacity < 1024u || job->aligned_width < MTK_VENC_MIN_WIDTH ||
        job->aligned_height < MTK_VENC_MIN_HEIGHT || (job->aligned_width & 15u) != 0u ||
        (job->aligned_height & 15u) != 0u || job->y_stride < job->aligned_width ||
        job->c_stride == 0u) {
        return MTK_VENC_ERR_INVAL;
    }

    uint32_t qp = mtk_venc_clamp_u32(job->qp, MTK_VENC_QP_MIN, MTK_VENC_QP_MAX);
    uint32_t min_qp = mtk_venc_clamp_u32(job->min_qp ? job->min_qp : MTK_VENC_QP_MIN,
                                         MTK_VENC_QP_MIN, MTK_VENC_QP_MAX);
    uint32_t max_qp = mtk_venc_clamp_u32(job->max_qp ? job->max_qp : MTK_VENC_QP_MAX,
                                         min_qp, MTK_VENC_QP_MAX);
    uint32_t mode = MTK_VENC_MODE_DEBLOCK_BIT |
                    (((uint32_t)job->pixfmt & 0x3u) << MTK_VENC_MODE_FMT_SHIFT) |
                    (((uint32_t)job->profile_idc & 0xFFu) << MTK_VENC_MODE_PROFILE_SHIFT);
    if (job->is_idr) {
        mode |= MTK_VENC_MODE_IDR_BIT;
    }
    if (job->profile_idc != MTK_H264_PROFILE_BASELINE) {
        mode |= MTK_VENC_MODE_CABAC_BIT;
    }
    if (job->profile_idc == MTK_H264_PROFILE_HIGH) {
        mode |= MTK_VENC_MODE_8X8_DCT_BIT;
    }

    uint32_t pic_size = ((job->aligned_height & 0xFFFFu) << 16) | (job->aligned_width & 0xFFFFu);
    uint32_t pic_stride = ((job->c_stride & 0xFFFFu) << 16) | (job->y_stride & 0xFFFFu);
    uint32_t qp_cfg = ((max_qp & 0x3Fu) << 16) | ((min_qp & 0x3Fu) << 8) | (qp & 0x3Fu);
    uint32_t slice_hdr = (job->is_idr ? MTK_VENC_BIT(24) : 0u) |
                         ((job->idr_pic_id & 0xFFu) << 16) |
                         (job->frame_num & 0xFFFFu);

    /* Clear stale IRQs before programming new frame [K3:683-689] */
    if (!mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_IRQ_ACK, MTK_VENC_IRQ_ALL)) {
        return MTK_VENC_ERR_IO;
    }

    /* Program descriptor registers */
    bool ok = true;
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_PIC_SIZE, pic_size);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_PIC_STRIDE, pic_stride);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_ENC_MODE, mode);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_QP_CFG, qp_cfg);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_SLICE_HDR, slice_hdr);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_ME_CFG, 0x00100010u);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_SRC_Y_ADDR, job->src_y_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_SRC_C_ADDR, job->src_c_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_BS_ADDR, job->bs_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_BS_SIZE, job->bs_capacity);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_REC_Y_ADDR, job->rec_y_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_REC_C_ADDR, job->rec_c_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_REF_Y_ADDR, job->ref_y_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_REF_C_ADDR, job->ref_c_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_RCPU_ADDR, job->rcpu_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_SV_COMV_ADDR, job->sv_comv_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_RD_COMV_ADDR, job->rd_comv_pa);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_IRQ_EN,
                        MTK_VENC_IRQ_FRM | MTK_VENC_IRQ_DRAM | MTK_VENC_IRQ_PAUSE);
    ok &= mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_CTRL, MTK_VENC_CTRL_START);
    if (!ok) {
        return MTK_VENC_ERR_IO;
    }

    polls = (job->timeout_polls > 0u) ? job->timeout_polls : MTK_VENC_DEFAULT_TIMEOUT_POLLS;
    for (uint32_t i = 0u; i < polls; i++) {
        if (!mtk_venc_rd32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_IRQ_STATUS, &irq_sta)) {
            return MTK_VENC_ERR_IO;
        }
        if (irq_sta != 0u) {
            hw->last_irq_status = irq_sta;
            /* Per-bit IRQ acknowledge matching pro7s enc_isr() [K3:695-718] */
            uint32_t ack_bits = irq_sta & MTK_VENC_IRQ_ALL;
            if (ack_bits != 0u) {
                (void)mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_IRQ_ACK, ack_bits);
            }
            if ((irq_sta & MTK_VENC_IRQ_DRAM) != 0u) {
                hw->overflow_count++;
                (void)mtk_pro7_venc_soft_reset(hw);
                if (res) {
                    res->irq_status = irq_sta;
                    res->polls_taken = i + 1u;
                    res->reset_recovered = true;
                }
                return MTK_VENC_ERR_OVERFLOW;
            }
            if ((irq_sta & MTK_VENC_IRQ_FRM) != 0u) {
                if (!mtk_venc_rd32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_BS_DMA_COUNT, &bs_bytes)) {
                    return MTK_VENC_ERR_IO;
                }
                if (bs_bytes > job->bs_capacity) {
                    bs_bytes = job->bs_capacity;
                }
                (void)mtk_venc_wr32(hw, MTK_VENC_REG_VENC, MTK_VENC_REG_IRQ_EN, 0u);
                hw->hw_frames_done++;
                if (res) {
                    res->bytes_used = bs_bytes;
                    res->irq_status = irq_sta;
                    res->polls_taken = i + 1u;
                }
                return MTK_VENC_OK;
            }
        }
        mtk_venc_udelay(hw, 50u);
    }

    /* Hardware encode timed out -> bounded soft-reset recovery */
    hw->timeout_count++;
    mtk_venc_status_t rst = mtk_pro7_venc_soft_reset(hw);
    if (res) {
        res->irq_status = irq_sta;
        res->polls_taken = polls;
        res->reset_recovered = (rst == MTK_VENC_OK);
    }
    return MTK_VENC_ERR_TIMEOUT;
}

/* ==========================================================================
 * 9. /dev/meizu-venc ioctl ABI & Multi-Session Manager
 * ========================================================================== */

#define MEIZU_VENC_ABI_VERSION            1u
#define MEIZU_VENC_CAP_H264_BASELINE      MTK_VENC_BIT(0)
#define MEIZU_VENC_CAP_H264_MAIN          MTK_VENC_BIT(1)
#define MEIZU_VENC_CAP_H264_HIGH          MTK_VENC_BIT(2)
#define MEIZU_VENC_CAP_NV12               MTK_VENC_BIT(3)
#define MEIZU_VENC_CAP_NV21               MTK_VENC_BIT(4)
#define MEIZU_VENC_CAP_I420               MTK_VENC_BIT(5)
#define MEIZU_VENC_CAP_CBR                MTK_VENC_BIT(6)
#define MEIZU_VENC_CAP_VBR                MTK_VENC_BIT(7)
#define MEIZU_VENC_CAP_AVCC_HEADERS       MTK_VENC_BIT(8)

#define MEIZU_VENC_ENC_FLAG_FORCE_IDR     MTK_VENC_BIT(0)

#define MEIZU_VENC_MAX_ANNEXB_BYTES       128u
#define MEIZU_VENC_MAX_AVCC_BYTES         128u

typedef struct {
    uint32_t abi_version;
    uint32_t hw_base_pa;
    uint32_t irq_intid;
    uint32_t caps_mask;
    uint32_t min_width;
    uint32_t min_height;
    uint32_t max_width;
    uint32_t max_height;
    uint32_t max_fps;
    uint32_t max_sessions;
    uint32_t min_qp;
    uint32_t max_qp;
} meizu_venc_caps_t;

typedef struct {
    /* Inputs */
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t bitrate_bps;
    uint32_t gop_size;
    uint32_t pixfmt;          /* mtk_venc_pixfmt_t */
    uint32_t rc_mode;         /* mtk_venc_rc_mode_t */
    uint32_t profile_idc;     /* 66 / 77 / 100 */
    uint32_t level_idc;       /* 31 / 40 / 41 / 0=auto */
    uint32_t min_qp;
    uint32_t max_qp;
    uint32_t init_qp;
    /* Outputs populated by CREATE_SESSION */
    uint32_t session_id;
    uint32_t aligned_width;
    uint32_t aligned_height;
    uint32_t negotiated_level;
} meizu_venc_session_cfg_t;

typedef struct {
    uint32_t session_id;
    uint32_t annexb_len;
    uint32_t avcc_len;
    uint32_t sps_len;
    uint32_t pps_len;
    uint32_t reserved;
    uint8_t  annexb[MEIZU_VENC_MAX_ANNEXB_BYTES];
    uint8_t  avcc[MEIZU_VENC_MAX_AVCC_BYTES];
} meizu_venc_headers_t;

typedef struct {
    /* Inputs */
    uint32_t session_id;
    uint32_t flags;           /* MEIZU_VENC_ENC_FLAG_* */
    uint32_t src_y_pa;
    uint32_t src_c_pa;
    uint32_t y_stride;
    uint32_t c_stride;
    uint32_t bs_pa;
    uint32_t bs_capacity;
    uint32_t rec_y_pa;
    uint32_t rec_c_pa;
    uint32_t ref_y_pa;
    uint32_t ref_c_pa;
    uint32_t rcpu_pa;
    uint32_t sv_comv_pa;
    uint32_t rd_comv_pa;
    uint32_t timeout_polls;
    uint64_t pts_us;
    /* Outputs */
    uint32_t bytes_used;
    uint32_t qp_used;
    uint32_t is_idr;
    uint32_t irq_status;
    int32_t  status;
    uint32_t reserved;
} meizu_venc_encode_req_t;

typedef struct {
    uint32_t session_id;      /* 0 = global stats only, >0 = include session RC stats */
    uint32_t power_state;
    uint32_t active_sessions;
    uint32_t hw_frames_done;
    uint32_t timeout_count;
    uint32_t overflow_count;
    uint32_t soft_reset_count;
    uint32_t power_on_count;
    uint32_t power_off_count;
    uint32_t current_qp;
    uint32_t avg_bitrate_bps;
    uint32_t idr_count;
    uint32_t p_frame_count;
    uint32_t scene_change_count;
    uint64_t total_bits;
} meizu_venc_stats_t;

/* Compactness check for XNU sys_ioctl copyin/copyout (IOCPARM_MAX <= 8191) */
_Static_assert(sizeof(meizu_venc_caps_t) <= 512u, "caps ioctl struct too large");
_Static_assert(sizeof(meizu_venc_session_cfg_t) <= 512u, "session_cfg ioctl struct too large");
_Static_assert(sizeof(meizu_venc_headers_t) <= 512u, "headers ioctl struct too large");
_Static_assert(sizeof(meizu_venc_encode_req_t) <= 512u, "encode_req ioctl struct too large");
_Static_assert(sizeof(meizu_venc_stats_t) <= 512u, "stats ioctl struct too large");

/* Portable BSD/Darwin-compatible ioctl macros for freestanding builds */
#ifndef _IOWR
#define MTK_VENC_IOC_VOID   0x20000000UL
#define MTK_VENC_IOC_OUT    0x40000000UL
#define MTK_VENC_IOC_IN     0x80000000UL
#define MTK_VENC_IOC_INOUT  (MTK_VENC_IOC_IN | MTK_VENC_IOC_OUT)
#define MTK_VENC_IOC(d, g, n, s) \
    ((unsigned long)((d) | ((((unsigned long)(s)) & 0x1FFFUL) << 16) | \
                     (((unsigned long)(g)) << 8) | ((unsigned long)(n))))
#define _IOR(g, n, t)  MTK_VENC_IOC(MTK_VENC_IOC_OUT,   (g), (n), sizeof(t))
#define _IOW(g, n, t)  MTK_VENC_IOC(MTK_VENC_IOC_IN,    (g), (n), sizeof(t))
#define _IOWR(g, n, t) MTK_VENC_IOC(MTK_VENC_IOC_INOUT, (g), (n), sizeof(t))
#endif

#define MEIZU_VENC_IOC_MAGIC              'V'
#define MEIZU_VENC_IOC_GET_CAPS           _IOR(MEIZU_VENC_IOC_MAGIC,  1, meizu_venc_caps_t)
#define MEIZU_VENC_IOC_CREATE_SESSION     _IOWR(MEIZU_VENC_IOC_MAGIC, 2, meizu_venc_session_cfg_t)
#define MEIZU_VENC_IOC_DESTROY_SESSION    _IOW(MEIZU_VENC_IOC_MAGIC,  3, uint32_t)
#define MEIZU_VENC_IOC_GET_HEADERS        _IOWR(MEIZU_VENC_IOC_MAGIC, 4, meizu_venc_headers_t)
#define MEIZU_VENC_IOC_ENCODE_FRAME       _IOWR(MEIZU_VENC_IOC_MAGIC, 5, meizu_venc_encode_req_t)
#define MEIZU_VENC_IOC_REQUEST_IDR        _IOW(MEIZU_VENC_IOC_MAGIC,  6, uint32_t)
#define MEIZU_VENC_IOC_GET_STATS          _IOWR(MEIZU_VENC_IOC_MAGIC, 7, meizu_venc_stats_t)

typedef struct {
    bool                  in_use;
    uint32_t              id;
    uint32_t              width;
    uint32_t              height;
    uint32_t              aligned_width;
    uint32_t              aligned_height;
    mtk_venc_pixfmt_t     pixfmt;
    uint8_t               profile_idc;
    uint8_t               level_idc;
    mtk_pro7_venc_rc_t    rc;
    meizu_venc_headers_t  headers;
} mtk_pro7_venc_session_t;

typedef struct {
    mtk_pro7_venc_hw_t      hw;
    mtk_pro7_venc_session_t sessions[MTK_VENC_MAX_SESSIONS];
    uint32_t                active_sessions;
    uint32_t                next_session_id;
} mtk_pro7_venc_mgr_t;

MTK_VENC_INLINE void
mtk_pro7_venc_mgr_init(mtk_pro7_venc_mgr_t *mgr, bool hw_enabled, const mtk_pro7_venc_hal_t *hal)
{
    if (!mgr) {
        return;
    }
    mtk_venc_memzero(mgr, sizeof(*mgr));
    mtk_pro7_venc_hw_init(&mgr->hw, hw_enabled, hal);
    mgr->next_session_id = 1u;
}

MTK_VENC_INLINE mtk_pro7_venc_session_t *
mtk_pro7_venc_find_session(mtk_pro7_venc_mgr_t *mgr, uint32_t session_id)
{
    if (!mgr || session_id == 0u) {
        return NULL;
    }
    for (uint32_t i = 0u; i < MTK_VENC_MAX_SESSIONS; i++) {
        if (mgr->sessions[i].in_use && mgr->sessions[i].id == session_id) {
            return &mgr->sessions[i];
        }
    }
    return NULL;
}

MTK_VENC_INLINE void
mtk_pro7_venc_mgr_get_caps(const mtk_pro7_venc_mgr_t *mgr, meizu_venc_caps_t *caps)
{
    (void)mgr;
    if (!caps) {
        return;
    }
    mtk_venc_memzero(caps, sizeof(*caps));
    caps->abi_version  = MEIZU_VENC_ABI_VERSION;
    caps->hw_base_pa   = (uint32_t)MTK_PRO7_VENC_PA;
    caps->irq_intid    = MTK_PRO7_VENC_GIC_INTID;
    caps->caps_mask    = MEIZU_VENC_CAP_H264_BASELINE |
                         MEIZU_VENC_CAP_H264_MAIN |
                         MEIZU_VENC_CAP_H264_HIGH |
                         MEIZU_VENC_CAP_NV12 |
                         MEIZU_VENC_CAP_NV21 |
                         MEIZU_VENC_CAP_I420 |
                         MEIZU_VENC_CAP_CBR |
                         MEIZU_VENC_CAP_VBR |
                         MEIZU_VENC_CAP_AVCC_HEADERS;
    caps->min_width    = MTK_VENC_MIN_WIDTH;
    caps->min_height   = MTK_VENC_MIN_HEIGHT;
    caps->max_width    = MTK_VENC_MAX_WIDTH;
    caps->max_height   = MTK_VENC_MAX_HEIGHT;
    caps->max_fps      = 60u;
    caps->max_sessions = MTK_VENC_MAX_SESSIONS;
    caps->min_qp       = MTK_VENC_QP_MIN;
    caps->max_qp       = MTK_VENC_QP_MAX;
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_mgr_create_session(mtk_pro7_venc_mgr_t *mgr, meizu_venc_session_cfg_t *cfg)
{
    mtk_pro7_venc_session_t *slot = NULL;

    if (!mgr || !cfg) {
        return MTK_VENC_ERR_INVAL;
    }
    if (!mgr->hw.hw_enabled) {
        mgr->hw.blocked_mmio_ops++;
        return MTK_VENC_ERR_DISABLED;
    }
    if (!mtk_venc_validate_dims(cfg->width, cfg->height) ||
        cfg->pixfmt > (uint32_t)MTK_VENC_PIXFMT_I420 ||
        cfg->rc_mode > (uint32_t)MTK_VENC_RC_VBR) {
        return MTK_VENC_ERR_INVAL;
    }

    for (uint32_t i = 0u; i < MTK_VENC_MAX_SESSIONS; i++) {
        if (!mgr->sessions[i].in_use) {
            slot = &mgr->sessions[i];
            break;
        }
    }
    if (!slot) {
        return MTK_VENC_ERR_BUSY;
    }

    mtk_venc_status_t st = mtk_pro7_venc_power_on(&mgr->hw);
    if (st != MTK_VENC_OK) {
        return st;
    }

    mtk_venc_memzero(slot, sizeof(*slot));
    slot->id = mgr->next_session_id++;
    if (mgr->next_session_id == 0u) {
        mgr->next_session_id = 1u;
    }
    slot->width = cfg->width;
    slot->height = cfg->height;
    slot->aligned_width = mtk_venc_align16(cfg->width);
    slot->aligned_height = mtk_venc_align16(cfg->height);
    slot->pixfmt = (mtk_venc_pixfmt_t)cfg->pixfmt;
    slot->profile_idc = mtk_venc_resolve_profile((uint8_t)cfg->profile_idc);
    uint32_t safe_fps = (cfg->fps == 0u) ? 30u : mtk_venc_clamp_u32(cfg->fps, 1u, 60u);
    slot->level_idc = mtk_venc_resolve_level(cfg->width, cfg->height, safe_fps,
                                             (uint8_t)cfg->level_idc);

    mtk_pro7_venc_rc_init(&slot->rc, (mtk_venc_rc_mode_t)cfg->rc_mode,
                          cfg->bitrate_bps, safe_fps, cfg->gop_size,
                          cfg->min_qp, cfg->max_qp, cfg->init_qp);

    mtk_h264_param_cfg_t hcfg;
    mtk_venc_memzero(&hcfg, sizeof(hcfg));
    hcfg.width       = slot->width;
    hcfg.height      = slot->height;
    hcfg.fps         = slot->rc.fps;
    hcfg.profile_idc = slot->profile_idc;
    hcfg.level_idc   = slot->level_idc;
    hcfg.init_qp     = (uint8_t)slot->rc.current_qp;
    hcfg.full_range  = 0u;

    slot->headers.session_id = slot->id;
    st = mtk_pro7_venc_build_headers(&hcfg,
                                     slot->headers.annexb, sizeof(slot->headers.annexb),
                                     &slot->headers.annexb_len,
                                     slot->headers.avcc, sizeof(slot->headers.avcc),
                                     &slot->headers.avcc_len,
                                     &slot->headers.sps_len,
                                     &slot->headers.pps_len);
    if (st != MTK_VENC_OK) {
        (void)mtk_pro7_venc_power_off(&mgr->hw, false);
        return st;
    }

    slot->in_use = true;
    mgr->active_sessions++;

    cfg->session_id       = slot->id;
    cfg->aligned_width    = slot->aligned_width;
    cfg->aligned_height   = slot->aligned_height;
    cfg->negotiated_level = slot->level_idc;
    cfg->profile_idc      = slot->profile_idc;
    cfg->init_qp          = slot->rc.current_qp;
    return MTK_VENC_OK;
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_mgr_destroy_session(mtk_pro7_venc_mgr_t *mgr, uint32_t session_id)
{
    mtk_pro7_venc_session_t *s = mtk_pro7_venc_find_session(mgr, session_id);
    if (!s) {
        return MTK_VENC_ERR_NOSESS;
    }
    s->in_use = false;
    s->id = 0u;
    if (mgr->active_sessions > 0u) {
        mgr->active_sessions--;
    }
    return mtk_pro7_venc_power_off(&mgr->hw, false);
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_mgr_get_headers(mtk_pro7_venc_mgr_t *mgr, meizu_venc_headers_t *hdr)
{
    if (!mgr || !hdr) {
        return MTK_VENC_ERR_INVAL;
    }
    mtk_pro7_venc_session_t *s = mtk_pro7_venc_find_session(mgr, hdr->session_id);
    if (!s) {
        return MTK_VENC_ERR_NOSESS;
    }
    *hdr = s->headers;
    return MTK_VENC_OK;
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_mgr_request_idr(mtk_pro7_venc_mgr_t *mgr, uint32_t session_id)
{
    mtk_pro7_venc_session_t *s = mtk_pro7_venc_find_session(mgr, session_id);
    if (!s) {
        return MTK_VENC_ERR_NOSESS;
    }
    mtk_pro7_venc_rc_request_idr(&s->rc);
    return MTK_VENC_OK;
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_mgr_encode_frame(mtk_pro7_venc_mgr_t *mgr, meizu_venc_encode_req_t *req)
{
    if (!mgr || !req) {
        return MTK_VENC_ERR_INVAL;
    }
    if (!mgr->hw.hw_enabled) {
        mgr->hw.blocked_mmio_ops++;
        req->status = (int32_t)MTK_VENC_ERR_DISABLED;
        return MTK_VENC_ERR_DISABLED;
    }
    mtk_pro7_venc_session_t *s = mtk_pro7_venc_find_session(mgr, req->session_id);
    if (!s) {
        req->status = (int32_t)MTK_VENC_ERR_NOSESS;
        return MTK_VENC_ERR_NOSESS;
    }

    bool is_idr = false;
    uint32_t qp = MTK_VENC_QP_DEFAULT;
    uint32_t frame_num = 0u;
    uint32_t idr_pic_id = 0u;
    bool force_idr = (req->flags & MEIZU_VENC_ENC_FLAG_FORCE_IDR) != 0u;

    mtk_pro7_venc_rc_prepare_frame(&s->rc, force_idr, &is_idr, &qp, &frame_num, &idr_pic_id);

    mtk_pro7_venc_job_t job;
    mtk_venc_memzero(&job, sizeof(job));
    job.aligned_width  = s->aligned_width;
    job.aligned_height = s->aligned_height;
    job.y_stride       = (req->y_stride >= s->aligned_width) ? req->y_stride : s->aligned_width;
    job.c_stride       = (req->c_stride > 0u) ? req->c_stride : job.y_stride;
    job.src_y_pa       = req->src_y_pa;
    job.src_c_pa       = req->src_c_pa;
    job.bs_pa          = req->bs_pa;
    job.bs_capacity    = req->bs_capacity;
    job.rec_y_pa       = req->rec_y_pa;
    job.rec_c_pa       = req->rec_c_pa;
    job.ref_y_pa       = req->ref_y_pa;
    job.ref_c_pa       = req->ref_c_pa;
    job.rcpu_pa        = req->rcpu_pa;
    job.sv_comv_pa     = req->sv_comv_pa;
    job.rd_comv_pa     = req->rd_comv_pa;
    job.qp             = qp;
    job.min_qp         = s->rc.min_qp;
    job.max_qp         = s->rc.max_qp;
    job.frame_num      = frame_num;
    job.idr_pic_id     = idr_pic_id;
    job.timeout_polls  = req->timeout_polls;
    job.pixfmt         = s->pixfmt;
    job.profile_idc    = s->profile_idc;
    job.is_idr         = is_idr;

    mtk_pro7_venc_job_res_t jres;
    mtk_venc_status_t st = mtk_pro7_venc_run_job(&mgr->hw, &job, &jres);

    req->bytes_used = jres.bytes_used;
    req->qp_used    = qp;
    req->is_idr     = is_idr ? 1u : 0u;
    req->irq_status = jres.irq_status;
    req->status     = (int32_t)st;

    if (st == MTK_VENC_OK) {
        mtk_pro7_venc_rc_update(&s->rc, jres.bytes_used, is_idr);
    } else if (st == MTK_VENC_ERR_TIMEOUT || st == MTK_VENC_ERR_OVERFLOW) {
        /* Force next frame to recover cleanly with an IDR keyframe */
        mtk_pro7_venc_rc_request_idr(&s->rc);
    }
    return st;
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_mgr_get_stats(mtk_pro7_venc_mgr_t *mgr, meizu_venc_stats_t *st_out)
{
    if (!mgr || !st_out) {
        return MTK_VENC_ERR_INVAL;
    }
    uint32_t sid = st_out->session_id;
    mtk_venc_memzero(st_out, sizeof(*st_out));
    st_out->session_id       = sid;
    st_out->power_state      = (uint32_t)mgr->hw.power_state;
    st_out->active_sessions  = mgr->active_sessions;
    st_out->hw_frames_done   = mgr->hw.hw_frames_done;
    st_out->timeout_count    = mgr->hw.timeout_count;
    st_out->overflow_count   = mgr->hw.overflow_count;
    st_out->soft_reset_count = mgr->hw.soft_reset_count;
    st_out->power_on_count   = mgr->hw.power_on_count;
    st_out->power_off_count  = mgr->hw.power_off_count;

    if (sid != 0u) {
        mtk_pro7_venc_session_t *s = mtk_pro7_venc_find_session(mgr, sid);
        if (!s) {
            return MTK_VENC_ERR_NOSESS;
        }
        st_out->current_qp         = s->rc.current_qp;
        st_out->avg_bitrate_bps    = mtk_pro7_venc_rc_avg_bitrate(&s->rc);
        st_out->idr_count          = s->rc.idr_count;
        st_out->p_frame_count      = s->rc.p_frame_count;
        st_out->scene_change_count = s->rc.scene_change_count;
        st_out->total_bits         = s->rc.total_bits;
    }
    return MTK_VENC_OK;
}

MTK_VENC_INLINE mtk_venc_status_t
mtk_pro7_venc_mgr_quiesce(mtk_pro7_venc_mgr_t *mgr)
{
    if (!mgr) {
        return MTK_VENC_ERR_INVAL;
    }
    for (uint32_t i = 0u; i < MTK_VENC_MAX_SESSIONS; i++) {
        mgr->sessions[i].in_use = false;
        mgr->sessions[i].id = 0u;
    }
    mgr->active_sessions = 0u;
    if (!mgr->hw.hw_enabled) {
        /* 0 MMIO when disabled */
        return MTK_VENC_OK;
    }
    return mtk_pro7_venc_power_off(&mgr->hw, true);
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_VENC_LOGIC_H */

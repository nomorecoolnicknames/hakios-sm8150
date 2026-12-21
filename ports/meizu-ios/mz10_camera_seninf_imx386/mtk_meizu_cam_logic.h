/*
 * mtk_meizu_cam_logic.h — Pure freestanding C11 MediaTek Camera & Flash Core
 *
 * Targets:
 *   - Meizu PRO 7 Standard (pro7s / M1792L, MT6757CD / Helio P25):
 *       Sensor 0 (Wide, HAKIOS sensor 1):  Sony IMX386 12 MP RGB  (I2C4 0x1A / wr 0x34, RGGB, 4-lane)
 *       Sensor 1 (Front, HAKIOS sensor 2): Samsung S5K3P8SP 16 MP (I2C0 0x2D / wr 0x5A, GBRG, 4-lane)
 *       Sensor 2 (Mono, HAKIOS sensor 3):  Sony IMX386 12 MP Mono (I2C0 0x10 / wr 0x20, MONO, 4-lane)
 *       Flash: Richtek RT5081 / MT6370 PMU FLED (I2C5 0x34, dual channel)
 *   - Meizu MX6 (m95 / m685, MT6797 / Helio X20):
 *       Sensor 0 (Wide, HAKIOS sensor 1):  Sony IMX386 12 MP RGB  (I2C 0x10 / wr 0x20, RGGB, 4-lane)
 *       Sensor 1 (Front, HAKIOS sensor 2): OmniVision OV5695 5 MP (I2C 0x36 / wr 0x6C, BGGR, 2-lane)
 *       Flash: TI LM3644 (I2C0 0x63, HWEN GPIO194, dual channel)
 *
 * Adapted from upstream HakiOS redwood_mtkcam.c & redwood_mtkcam_skel.c board isolation
 * (struct mtk_cam_ops). Feeds existing HakiOS NEON camera_isp.c + HDR+ (/dev/hakios-camera
 * RWFRAME1 MIPI RAW10 ABI and /dev/hakios-torch ABI).
 *
 * SAFETY:
 *   - Strictly opt-in via boot-args:
 *       meizu_cam=0|1|2   (0 = OFF [default], 1 = PRO 7 MT6757CD, 2 = MX6 MT6797)
 *       meizu_torch=0|1   (0 = OFF [default], 1 = ENABLED with hard <=3000 ms auto-OFF)
 *   - Every sensor power/pin/flash write is gated behind these boot-args.
 *   - Hard LED watchdog ceiling: MTK_TORCH_HARD_TIMEOUT_MS = 3000 ms (never bypassable).
 *
 * Freestanding C11: compiles cleanly under -DKERNEL and host -std=c11 -Wall -Wextra -Wpedantic -Werror.
 */
#ifndef MTK_MEIZU_CAM_LOGIC_H
#define MTK_MEIZU_CAM_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ============================================================================
 * 1. Boot-arg gating & hard safety ceilings
 * ============================================================================ */

#define MTK_MEIZU_CAM_OFF               0u
#define MTK_MEIZU_CAM_PRO7_MT6757       1u
#define MTK_MEIZU_CAM_MX6_MT6797        2u

#define MTK_MEIZU_TORCH_OFF             0u
#define MTK_MEIZU_TORCH_ON              1u

/* Hard LED safety timeout: LED MUST auto-OFF at or before 3000 ms to prevent thermal runaway. */
#define MTK_TORCH_HARD_TIMEOUT_MS       3000u
/* HAKIOS_TORCH_SYNC maximum lease without renewal (matches bsd/sys/hakios.torch.h). */
#define MTK_TORCH_SYNC_MAX_HOLD_MS      2000u

/* HakiOS /dev/hakios-camera ABI constants (matching bsd/sys/hakios.camera.h). */
#define MTK_HAKIOS_FRAME_FMT_RAW10      1u
#define MTK_HAKIOS_BAYER_RGGB           0u
#define MTK_HAKIOS_BAYER_GRBG           1u
#define MTK_HAKIOS_BAYER_GBRG           2u
#define MTK_HAKIOS_BAYER_BGGR           3u

#define MTK_HAKIOS_SENSOR_WIDE          1u
#define MTK_HAKIOS_SENSOR_FRONT         2u
#define MTK_HAKIOS_SENSOR_MONO          3u  /* Slot 3: PRO 7 rear 12 MP monochrome luma */

#define MTK_HAKIOS_MODE_PREVIEW         0u  /* 2x2 binned low-latency mode */
#define MTK_HAKIOS_MODE_FULL            1u  /* Full-resolution stills mode */

#define MTK_CAM_MAX_RING_SLOTS          4u
#define MTK_CAM_MAX_SENSORS             3u
#define MTK_CAM_MAX_MODES               2u

/* ============================================================================
 * 2. Verified SoC Physical Bases (pro7s-stock-boot-dtb.dts & mx6-stock-boot-dtb.dts)
 * ============================================================================ */

/* Common CAMSYS / SMI_LARB2 / SENINF / CAMSV window (identical PA on MT6757CD & MT6797) */
#define MTK_CAMSYS_CONFIG_BASE          0x1A000000ULL
#define MTK_SMI_LARB2_BASE              0x1A001000ULL
#define MTK_CAM_TOP_BASE                0x1A003000ULL
#define MTK_CAM_A_BASE                  0x1A004000ULL
#define MTK_CAM_B_BASE                  0x1A005000ULL
#define MTK_SENINF_BASE                 0x1A040000ULL
#define MTK_SENINF_STRIDE               0x00001000ULL
#define MTK_CAMSV_BASE                  0x1A050000ULL
#define MTK_CAMSV_STRIDE                0x00001000ULL
#define MTK_CAMSV_COUNT                 6u

/* CAMSV instance physical bases:
 *   PRO 7 (MT6757CD): camsva..camsvf @ 0x1A050000..0x1A055000 (IRQs 0xe4,0xe3,0xe6,0xe5,0xe8,0xe7)
 *   MX6   (MT6797):   camsv00..21    @ 0x1A050000..0x1A055000 (IRQs 0xfc..0x101)
 */
#define MTK_CAMSV_INST_PA(idx)          (MTK_CAMSV_BASE + ((uint64_t)(idx) * MTK_CAMSV_STRIDE))

/* MMSYS & SMI_COMMON bases (SoC-specific SMI_COMMON!) */
#define MTK_MMSYS_CONFIG_BASE           0x14000000ULL
#define MTK_PRO7_SMI_COMMON_BASE        0x14028000ULL   /* pro7s-stock-boot-dtb.dts:3625 */
#define MTK_MX6_SMI_COMMON_BASE         0x14022000ULL   /* mx6-stock-boot-dtb.dts:3958 */

/* I2C controller bases for flash & camera LDOs */
#define MTK_PRO7_I2C5_RT5081_BASE       0x1100F000ULL   /* pro7s-stock-boot-dtb.dts:2876 (id=5) */
#define MTK_PRO7_I2C3_TWL80125_BASE     0x11011000ULL   /* pro7s-stock-boot-dtb.dts:2849 (id=3) */
#define MTK_MX6_I2C0_LM3644_BASE        0x11007000ULL   /* mx6-stock-boot-dtb.dts:2996 (id=0) */

/* ============================================================================
 * 3. Verified SMI_LARB2 PA-mode (Bypass M4U!) Register Map
 * ============================================================================ */

/*
 * MT6757CD (PRO 7): per-port register SMI_LARB_NON_SEC_CONx(port) = 0x380 + (port << 2),
 *   bit 0 = F_SMI_NON_SEC_MMU_EN (0 = physical address pass-through, bypass M4U).
 *   Source: pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_reg.h:335-336
 */
#define MTK_MT6757_SMI_LARB_NON_SEC_CON(port)   (0x0380u + ((uint32_t)(port) << 2))
#define MTK_MT6757_SMI_LARB_MMU_EN_BIT          (1u << 0)

/*
 * MT6797 (MX6): single 32-bit bitmask register SMI_LARB_MMU_EN = 0xfc0,
 *   bit (port) = F_SMI_MMU_EN(port, en) (0 = physical address pass-through, bypass M4U).
 *   Source: meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/m4u/mt6797/m4u_reg.h:340-341
 */
#define MTK_MT6797_SMI_LARB_MMU_EN              0x0FC0u
#define MTK_MT6797_SMI_LARB_PORT_BIT(port)      (1u << ((uint32_t)(port) & 31u))

/* Number of camera ports on SMI_LARB2 (IMGO/RRZO/AAO/AFO/CAMSV0..5/etc.) */
#define MTK_SMI_LARB2_CAM_PORT_COUNT            25u

enum mtk_soc_id {
	MTK_SOC_UNKNOWN   = 0,
	MTK_SOC_MT6757CD  = 1,  /* Meizu PRO 7 Standard (pro7s / M1792L) */
	MTK_SOC_MT6797    = 2   /* Meizu MX6 (m95 / m685) */
};

/* ============================================================================
 * 4. Verified SENINF Register Offsets (mt6757 & mt6797 camera_isp.c)
 *    Relative to MTK_SENINF_BASE (0x1A040000)
 * ============================================================================ */

#define MTK_SENINF_TOP_CTRL             0x0000u
#define MTK_SENINF_TOP_CMODEL_PAR       0x0004u
#define MTK_SENINF_TOP_MUX_CTRL         0x0008u
#define MTK_SENINF_N3D_CTL              0x00C0u

#define MTK_SENINF1_CTRL                0x0100u
#define MTK_SENINF1_MUX_CTRL            0x0120u
#define MTK_SENINF1_MUX_INTEN           0x0124u
#define MTK_SENINF1_MUX_INTSTA          0x0128u
#define MTK_SENINF1_MUX_SIZE            0x012Cu
#define MTK_SENINF1_MUX_DEBUG_1         0x0130u
#define MTK_SENINF1_MUX_DEBUG_2         0x0134u
#define MTK_SENINF1_MUX_DATA            0x0150u
#define MTK_SENINF1_MUX_DATA_CNT        0x0154u
#define MTK_SENINF1_MUX_CROP            0x0158u

#define MTK_SENINF_TG1_PH_CNT           0x0200u
#define MTK_SENINF_TG1_SEN_CK           0x0204u
#define MTK_SENINF_TG1_TM_CTL           0x0208u
#define MTK_SENINF_TG1_TM_SIZE          0x020Cu
#define MTK_SENINF_TG1_TM_CLK           0x0210u

#define MTK_SENINF_MIPI_RX_CON00        0x0300u
#define MTK_SENINF_MIPI_RX_CON24        0x0324u
#define MTK_SENINF_MIPI_RX_CON38        0x0338u
#define MTK_SENINF_MIPI_RX_CON50        0x0350u

#define MTK_SENINF1_CSI2_CTRL           0x0360u
#define MTK_SENINF1_CSI2_DELAY          0x0364u
#define MTK_SENINF1_CSI2_INTEN          0x0368u
#define MTK_SENINF1_CSI2_INTSTA         0x036Cu
#define MTK_SENINF1_CSI2_ECCDBG         0x0370u
#define MTK_SENINF1_CSI2_CRCDBG         0x0374u
#define MTK_SENINF1_CSI2_DBG            0x0378u
#define MTK_SENINF1_CSI2_LNFSM          0x0384u
#define MTK_SENINF1_CSI2_LNMUX          0x0388u

/* SENINF1_CSI2_CTRL bit helpers */
#define MTK_CSI2_CTRL_EN                (1u << 0)
#define MTK_CSI2_CTRL_DLANE_MASK(n)     (((1u << (n)) - 1u) << 1)   /* 4-lane -> bits[4:1]=0xF */
#define MTK_CSI2_CTRL_ECC_EN            (1u << 8)
#define MTK_CSI2_CTRL_CRC_EN            (1u << 9)

/* ============================================================================
 * 5. Verified CAMSV Register Offsets & Bitfields (mt6757 & mt6797 camera_isp.c)
 *    Relative to MTK_CAMSV_INST_PA(idx)
 * ============================================================================ */

#define MTK_CAMSV_TOP_DEBUG             0x0000u
#define MTK_CAMSV_MODULE_EN             0x0010u
#define MTK_CAMSV_FMT_SEL               0x0014u
#define MTK_CAMSV_INT_EN                0x0018u
#define MTK_CAMSV_INT_STATUS            0x001Cu
#define MTK_CAMSV_SW_CTL                0x0020u
#define MTK_CAMSV_SPARE0                0x0024u
#define MTK_CAMSV_SPARE1                0x0028u
#define MTK_CAMSV_IMGO_FBC              0x002Cu
#define MTK_CAMSV_CLK_EN                0x0030u
#define MTK_CAMSV_PAK                   0x004Cu

#define MTK_CAMSV_FBC_IMGO_CTL1         0x0110u
#define MTK_CAMSV_FBC_IMGO_CTL2         0x0114u
#define MTK_CAMSV_FBC_IMGO_ENQ_ADDR     0x0118u
#define MTK_CAMSV_FBC_IMGO_CUR_ADDR     0x011Cu

#define MTK_CAMSV_DMA_SOFT_RSTSTAT      0x0200u
#define MTK_CAMSV_VERTICAL_FLIP_EN      0x020Cu
#define MTK_CAMSV_DMA_SOFT_RESET        0x0210u
#define MTK_CAMSV_LAST_ULTRA_EN         0x0214u
#define MTK_CAMSV_SPECIAL_FUN_EN        0x0218u
#define MTK_CAMSV_IMGO_BASE_ADDR        0x0220u
#define MTK_CAMSV_IMGO_OFST_ADDR        0x0228u
#define MTK_CAMSV_IMGO_XSIZE            0x0230u
#define MTK_CAMSV_IMGO_YSIZE            0x0234u
#define MTK_CAMSV_IMGO_STRIDE           0x0238u
#define MTK_CAMSV_IMGO_CON              0x023Cu
#define MTK_CAMSV_IMGO_CON2             0x0240u
#define MTK_CAMSV_IMGO_CON3             0x0244u
#define MTK_CAMSV_IMGO_CROP             0x0248u

#define MTK_CAMSV_DMA_ERR_CTRL          0x0440u
#define MTK_CAMSV_IMGO_ERR_STAT         0x0444u

#define MTK_CAMSV_TG_SEN_MODE           0x0500u
#define MTK_CAMSV_TG_VF_CON             0x0504u
#define MTK_CAMSV_TG_SEN_GRAB_PXL       0x0508u
#define MTK_CAMSV_TG_SEN_GRAB_LIN       0x050Cu
#define MTK_CAMSV_TG_PATH_CFG           0x0510u
#define MTK_CAMSV_TG_SOF_CNT            0x0520u
#define MTK_CAMSV_TG_FRM_CNT_ST         0x0534u
#define MTK_CAMSV_TG_FRMSIZE_ST         0x0538u
#define MTK_CAMSV_TG_TIME_STAMP         0x0570u
#define MTK_CAMSV_TG_FRMSIZE_ST_R       0x057Cu

/* Frame Header (FH) base differs between MT6757 (+0x0E04) and MT6797 (+0x0C04) */
#define MTK_MT6757_CAMSV_IMGO_FH_BASE   0x0E04u
#define MTK_MT6757_CAMSV_IMGO_FH_SPARE2 0x0E30u
#define MTK_MT6797_CAMSV_FH_EN          0x0C00u
#define MTK_MT6797_CAMSV_IMGO_FH_BASE   0x0C04u
#define MTK_MT6797_CAMSV_IMGO_FH_SPARE2 0x0C30u

/* CAMSV_MODULE_EN bits */
#define MTK_CAMSV_MOD_TG_EN             (1u << 0)
#define MTK_CAMSV_MOD_PAK_EN            (1u << 2)
#define MTK_CAMSV_MOD_IMGO_EN           (1u << 4)
#define MTK_CAMSV_MOD_DB_EN             (1u << 30)

/* CAMSV_FMT_SEL IMGO_FMT values (bits[2:0]) */
#define MTK_CAMSV_FMT_RAW8              0u
#define MTK_CAMSV_FMT_RAW10             1u
#define MTK_CAMSV_FMT_RAW12             2u

/* CAMSV_PAK bits (redwood_mtkcam.c:920-924) */
#define MTK_CAMSV_PAK_MODE_RAW10        (1u << 0)   /* 10-bit packed MIPI RAW10 */
#define MTK_CAMSV_PAK_SHIFT_TOP8        (2u << 4)   /* top 8 of 10 bits when bit 0 == 0 */

/* CAMSV_SW_CTL reset handshake (mt6757/camera_isp.c:4860-4864, mt6797:4328-4332) */
#define MTK_CAMSV_SW_CTL_RST_TRIG       (1u << 0)
#define MTK_CAMSV_SW_CTL_RST_ST         (1u << 1)
#define MTK_CAMSV_SW_CTL_RST_DONE       (MTK_CAMSV_SW_CTL_RST_TRIG | MTK_CAMSV_SW_CTL_RST_ST)

/* CAMSV_IMGO_FBC enqueue pulse */
#define MTK_CAMSV_IMGO_FBC_RCNT_INC     (1u << 0)

/* CAMSV_TG_VF_CON viewfinder data enable */
#define MTK_CAMSV_TG_VFDATA_EN          (1u << 0)

/* CAMSV_INT_STATUS bits (verified identically in mt6757:252-265 & mt6797:226-239) */
#define MTK_CAMSV_INT_VS1               (1u << 0)
#define MTK_CAMSV_INT_TG1               (1u << 1)
#define MTK_CAMSV_INT_TG2               (1u << 2)
#define MTK_CAMSV_INT_EXPDON            (1u << 3)
#define MTK_CAMSV_INT_TG_ERR            (1u << 4)
#define MTK_CAMSV_INT_TG_GBERR          (1u << 5)
#define MTK_CAMSV_INT_SOF               (1u << 7)
#define MTK_CAMSV_INT_HW_PASS1_DONE     (1u << 10)
#define MTK_CAMSV_INT_IMGO_ERR          (1u << 16)
#define MTK_CAMSV_INT_IMGO_OVERRUN      (1u << 17)
#define MTK_CAMSV_INT_SW_PASS1_DONE     (1u << 20)

#define MTK_CAMSV_INT_PASS1_MASK        (MTK_CAMSV_INT_HW_PASS1_DONE | MTK_CAMSV_INT_SW_PASS1_DONE)
#define MTK_CAMSV_INT_ERR_MASK          (MTK_CAMSV_INT_TG_ERR | MTK_CAMSV_INT_TG_GBERR | \
                                         MTK_CAMSV_INT_IMGO_ERR | MTK_CAMSV_INT_IMGO_OVERRUN)

/* Default IMGO burst thresholds (redwood_mtkcam.c:914) */
#define MTK_CAMSV_IMGO_CON_DEFAULT      0x80000080u
#define MTK_CAMSV_IMGO_CON2_DEFAULT     0x00800080u
#define MTK_CAMSV_IMGO_CON3_DEFAULT     0x00800080u

/* ============================================================================
 * 6. Verified Sensor Register Maps & Board Topology Constants
 * ============================================================================ */

/* Sony IMX386 (PRO 7 RGB + Mono, MX6 RGB) */
#define MTK_IMX386_CHIP_ID              0x0386u
#define MTK_IMX386_REG_CHIP_ID_H        0x0016u
#define MTK_IMX386_REG_CHIP_ID_L        0x0017u
#define MTK_IMX386_REG_MODE_SELECT      0x0100u
#define MTK_IMX386_REG_ORIENTATION      0x0101u
#define MTK_IMX386_REG_GROUP_HOLD       0x0104u
#define MTK_IMX386_REG_COARSE_INT_H     0x0202u
#define MTK_IMX386_REG_COARSE_INT_L     0x0203u
#define MTK_IMX386_REG_ANA_GAIN_H       0x0204u
#define MTK_IMX386_REG_ANA_GAIN_L       0x0205u
#define MTK_IMX386_REG_FRAME_LEN_H      0x0340u
#define MTK_IMX386_REG_FRAME_LEN_L      0x0341u
#define MTK_IMX386_REG_LINE_LEN_H       0x0342u
#define MTK_IMX386_REG_LINE_LEN_L       0x0343u
#define MTK_IMX386_REG_AUTO_EXTEND      0x0350u

#define MTK_IMX386_MARGIN               10u
#define MTK_IMX386_MIN_SHUTTER          2u
#define MTK_IMX386_MAX_FRAME_LEN        0xFFFEu
#define MTK_IMX386_BASEGAIN_Q6          64u     /* 1x gain in Q6 */
#define MTK_IMX386_MAX_GAIN_Q6          1024u   /* 16x gain in Q6 */
#define MTK_IMX386_REG_GAIN_MAX         480u    /* 512 - 512*64/1024 */
#define MTK_IMX386_BLACK_LEVEL_10B      64u

/* Samsung S5K3P8SP (PRO 7 Front 16 MP) */
#define MTK_S5K3P8SP_CHIP_ID            0x3108u
#define MTK_S5K3P8SP_REG_CHIP_ID_H      0x0000u
#define MTK_S5K3P8SP_REG_CHIP_ID_L      0x0001u
#define MTK_S5K3P8SP_REG_MODE_SELECT    0x0100u
#define MTK_S5K3P8SP_REG_ORIENTATION    0x0101u
#define MTK_S5K3P8SP_REG_COARSE_INT     0x0202u
#define MTK_S5K3P8SP_REG_ANA_GAIN       0x0204u
#define MTK_S5K3P8SP_REG_FRAME_LEN      0x0340u
#define MTK_S5K3P8SP_MARGIN             4u
#define MTK_S5K3P8SP_MIN_SHUTTER        4u
#define MTK_S5K3P8SP_MAX_FRAME_LEN      0xFFFFu
#define MTK_S5K3P8SP_GAIN_UNITY         32u     /* reg = gain_q6 / 2 */
#define MTK_S5K3P8SP_GAIN_MAX           512u    /* 16x */
#define MTK_S5K3P8SP_BLACK_LEVEL_10B    64u

/* OmniVision OV5695 (MX6 Front 5 MP) */
#define MTK_OV5695_CHIP_ID              0x5695u
#define MTK_OV5695_REG_CHIP_ID_H        0x300Bu
#define MTK_OV5695_REG_CHIP_ID_L        0x300Cu
#define MTK_OV5695_REG_MODE_SELECT      0x0100u
#define MTK_OV5695_REG_EXP_2            0x3500u /* bits[19:16] of (shutter << 4) */
#define MTK_OV5695_REG_EXP_1            0x3501u /* bits[15:8] */
#define MTK_OV5695_REG_EXP_0            0x3502u /* bits[7:0] */
#define MTK_OV5695_REG_GAIN_H           0x3508u
#define MTK_OV5695_REG_GAIN_L           0x3509u
#define MTK_OV5695_REG_FRAME_LEN_H      0x380Eu
#define MTK_OV5695_REG_FRAME_LEN_L      0x380Fu
#define MTK_OV5695_MARGIN               4u
#define MTK_OV5695_MIN_SHUTTER          4u
#define MTK_OV5695_MAX_FRAME_LEN        0x7FFFu
#define MTK_OV5695_GAIN_UNITY           0x10u   /* 1x = 16 */
#define MTK_OV5695_GAIN_MAX             0xF8u   /* 15.5x = 248 */
#define MTK_OV5695_BLACK_LEVEL_10B      64u

/* PRO 7 TWL80125 camera LDO + GPIO pins (pro7s-stock-boot-dtb.dts & twl80125.h) */
#define MTK_PRO7_TWL80125_I2C_BUS       3u
#define MTK_PRO7_TWL80125_I2C_ADDR      0x50u
#define MTK_PRO7_TWL80125_REG_CFG       0x0Au
#define MTK_PRO7_TWL80125_REG_EN        0x0Bu
#define MTK_PRO7_TWL_BIT_MAIN_AVDD      0x40u
#define MTK_PRO7_TWL_BIT_MAIN_AF        0x20u
#define MTK_PRO7_TWL_BIT_DOVDD          0x10u
#define MTK_PRO7_TWL_BIT_MAIN2_AVDD     0x08u
#define MTK_PRO7_TWL_BIT_MAIN2_AF       0x04u
#define MTK_PRO7_TWL_BIT_MAIN_DVDD      0x02u
#define MTK_PRO7_TWL_BIT_MAIN2_DVDD     0x01u

#define MTK_PRO7_GPIO_MIPI_SWITCH       85u     /* 0x55: LOW=front S5K3P8SP, HIGH=rear mono IMX386 */
#define MTK_PRO7_GPIO_TWL80125_EN       87u     /* 0x57 */
#define MTK_PRO7_GPIO_CAM0_RST          110u    /* 0x6e: IMX386 RGB */
#define MTK_PRO7_GPIO_CAM2_RST          111u    /* 0x6f: IMX386 Mono */
#define MTK_PRO7_GPIO_CAM1_RST          118u    /* 0x76: S5K3P8SP Front */

/* ============================================================================
 * 7. Verified Flash Controllers (PRO 7 RT5081/MT6370 & MX6 TI LM3644)
 * ============================================================================ */

/* PRO 7 Richtek RT5081 / MT6370 PMU FLED (rt5081_pmu.h:133-144, rt5081_pmu_fled.h:19-41) */
#define MTK_RT5081_I2C_BUS              5u
#define MTK_RT5081_I2C_ADDR             0x34u
#define MTK_RT5081_REG_FLEDCFG          0x70u
#define MTK_RT5081_REG_FLED1CTRL        0x72u
#define MTK_RT5081_REG_FLEDSTRBCTRL     0x73u
#define MTK_RT5081_REG_FLED1STRBCTRL    0x74u
#define MTK_RT5081_REG_FLED1TORCTRL     0x75u
#define MTK_RT5081_REG_FLED2CTRL        0x76u
#define MTK_RT5081_REG_FLED2STRBCTRL2   0x78u
#define MTK_RT5081_REG_FLED2TORCTRL     0x79u
#define MTK_RT5081_REG_FLEDEN           0x7Eu

#define MTK_RT5081_FLEDEN_TORCH_EN      (1u << 3)
#define MTK_RT5081_FLEDEN_STROBE_EN     (1u << 2)
#define MTK_RT5081_FLEDEN_CS1           (1u << 1)
#define MTK_RT5081_FLEDEN_CS2           (1u << 0)

#define MTK_RT5081_TORCH_MIN_UA         25000u
#define MTK_RT5081_TORCH_STEP_UA        12500u
#define MTK_RT5081_TORCH_MAX_CODE       30u     /* 400 mA silicon max */
#define MTK_RT5081_PRO7_CH1_TORCH_MAX_UA 300000u /* pro7s DTB torch_cur = 0x493e0 */
#define MTK_RT5081_PRO7_CH2_TORCH_MAX_UA 200000u /* pro7s DTB torch_cur = 0x30d40 */
#define MTK_RT5081_STROBE_MIN_UA        100000u
#define MTK_RT5081_STROBE_STEP_UA       12500u
#define MTK_RT5081_STROBE_MAX_CODE      112u    /* 1500 mA silicon max */
#define MTK_RT5081_PRO7_CH1_STRB_MAX_UA 1200000u /* pro7s DTB strobe_cur = 0x124f80 */
#define MTK_RT5081_PRO7_CH2_STRB_MAX_UA 1000000u /* pro7s DTB strobe_cur = 0xf4240 */
#define MTK_RT5081_STRB_TO_MIN_MS       64u
#define MTK_RT5081_STRB_TO_STEP_MS      32u
#define MTK_RT5081_STRB_TO_MAX_MS       2432u
#define MTK_RT5081_STRB_TO_MAX_CODE     74u

/* MX6 TI LM3644 (leds_strobe.c:76-86, mx6-stock-boot-dtb.dts:1782-1801,3015-3019) */
#define MTK_LM3644_I2C_BUS              0u      /* DTB i2c@11007000 id=0 */
#define MTK_LM3644_I2C_ADDR             0x63u
#define MTK_LM3644_GPIO_HWEN            194u    /* 0xc2 from hwen_high pins=<0xc200> */
#define MTK_LM3644_REG_ENABLE           0x01u
#define MTK_LM3644_REG_FLASH_LED1_BR    0x03u
#define MTK_LM3644_REG_FLASH_LED2_BR    0x04u
#define MTK_LM3644_REG_TORCH_LED1_BR    0x05u
#define MTK_LM3644_REG_TORCH_LED2_BR    0x06u
#define MTK_LM3644_REG_FLASH_TOUT       0x08u
#define MTK_LM3644_REG_FLAG0            0x0Au
#define MTK_LM3644_REG_FLAG1            0x0Bu

#define MTK_LM3644_EN_OFF               0x00u
#define MTK_LM3644_EN_TORCH_LED1        0x09u
#define MTK_LM3644_EN_TORCH_LED2        0x0Au
#define MTK_LM3644_EN_TORCH_BOTH        0x0Bu
#define MTK_LM3644_EN_FLASH_LED1        0x0Du
#define MTK_LM3644_EN_FLASH_LED2        0x0Eu
#define MTK_LM3644_EN_FLASH_BOTH        0x0Fu
#define MTK_LM3644_BR_OVERRIDE_BIT      0x80u   /* clear on LED1 BR for independent LED2 */
#define MTK_LM3644_FLASH_TOUT_INIT      0x0Fu   /* leds_strobe.c:716 */
#define MTK_LM3644_TORCH_MAX_MA         140u
#define MTK_LM3644_FLASH_MAX_MA         996u
#define MTK_LM3644_TORCH_STEPS          6u
#define MTK_LM3644_FLASH_STEPS          39u

/* ============================================================================
 * 8. Data Structures: MMIO, DMA, Sensor Modes, Board Isolation (mtk_cam_ops)
 * ============================================================================ */

struct mtk_i2c_reg8 {
	uint16_t reg;
	uint8_t  val;
};

struct mtk_i2c_reg16 {
	uint16_t reg;
	uint16_t val;
};

struct mtk_mmio_ops {
	void    *ctx;
	uint32_t (*rd32)(void *ctx, uint64_t phys_addr);
	void     (*wr32)(void *ctx, uint64_t phys_addr, uint32_t val);
};

struct mtk_camsv_dma_cfg {
	uint32_t width;
	uint32_t height;
	uint32_t start_x;
	uint32_t start_y;
	uint32_t line_bytes;        /* exact MIPI RAW10 payload bytes per line */
	uint32_t stride;            /* aligned byte stride (>= line_bytes) */
	uint32_t frame_bytes;       /* stride * height */
	uint32_t imgo_xsize;        /* line_bytes - 1 (hardware convention) */
	uint32_t imgo_ysize;        /* height - 1 (hardware convention) */
	uint32_t imgo_stride;       /* register value for CAMSV_IMGO_STRIDE */
	uint32_t tg_grab_pxl;       /* ((start_x + width) << 16) | start_x */
	uint32_t tg_grab_lin;       /* ((start_y + height) << 16) | start_y */
	uint32_t fmt_sel;           /* MTK_CAMSV_FMT_RAW10 */
	uint32_t pak_reg;           /* MTK_CAMSV_PAK_MODE_RAW10 */
};

enum mtk_ring_slot_state {
	MTK_SLOT_FREE    = 0,
	MTK_SLOT_QUEUED  = 1,
	MTK_SLOT_READY   = 2,
	MTK_SLOT_READING = 3
};

struct mtk_camsv_ring_slot {
	uint64_t                img_pa;
	uint64_t                hdr_pa;
	uint64_t                sequence;
	uint64_t                timestamp_ns;
	uint32_t                exposure_lines;
	uint32_t                gain_reg;
	uint32_t                frame_lines;
	enum mtk_ring_slot_state state;
};

struct mtk_camsv_ring {
	uint32_t                   nbuf;
	uint32_t                   enq_idx;
	uint32_t                   hw_idx;
	uint64_t                   next_seq;
	uint32_t                   dropped_frames;
	uint32_t                   dma_errors;
	struct mtk_camsv_ring_slot slots[MTK_CAM_MAX_RING_SLOTS];
};

struct mtk_sensor_mode {
	uint32_t width;
	uint32_t height;
	uint32_t start_x;
	uint32_t start_y;
	uint32_t pclk_hz;
	uint32_t line_length;
	uint32_t frame_length_min;
	uint32_t line_ns;
	uint32_t max_fps_x10;
	uint8_t  mipi_lanes;
};

enum mtk_sensor_kind {
	MTK_SENSOR_NONE     = 0,
	MTK_SENSOR_IMX386   = 1,
	MTK_SENSOR_S5K3P8SP = 2,
	MTK_SENSOR_OV5695   = 3
};

struct mtk_sensor_desc {
	const char            *name;
	enum mtk_sensor_kind   kind;
	uint32_t               hakios_sensor_id;    /* 1=wide, 2=front, 3=mono */
	uint16_t               chip_id_expected;
	uint16_t               chip_id_reg;
	uint8_t                i2c_bus;
	uint8_t                i2c_addr_7bit;
	uint8_t                i2c_write_id_8bit;
	uint8_t                bayer_order;         /* 0=RGGB,1=GRBG,2=GBRG,3=BGGR */
	bool                   is_mono;
	uint8_t                orientation;         /* SMIA 0x0101 */
	uint8_t                camsv_idx;           /* 0..5 */
	uint8_t                seninf_idx;          /* 0..7 */
	uint16_t               black_level;         /* 10-bit steps (64) */
	uint32_t               margin;
	uint32_t               min_shutter;
	uint32_t               frame_lines_max;
	uint32_t               gain_unity;
	uint32_t               gain_max;
	struct mtk_sensor_mode modes[MTK_CAM_MAX_MODES];
};

struct mtk_cam_frame_meta {
	uint32_t exposure_lines;
	uint32_t gain;
	uint32_t frame_lines;
};

/*
 * Board isolation table adapted from upstream redwood_mtkcam_skel.c (struct mtkcam_platform).
 * Every callback is mandatory; mtk_cam_ops_validate() rejects incomplete tables.
 */
struct mtk_cam_ops {
	const char             *board_name;
	enum mtk_soc_id         soc;
	uint64_t                smi_common_pa;
	uint64_t                smi_larb2_pa;
	uint64_t                seninf_pa;
	uint64_t                camsv_base_pa;
	uint32_t                sensor_count;
	struct mtk_sensor_desc  sensors[MTK_CAM_MAX_SENSORS];

	int  (*power_on)(void *ctx, uint32_t sensor_idx);
	void (*power_off)(void *ctx, uint32_t sensor_idx);
	int  (*sensor_start)(void *ctx, uint32_t sensor_idx, uint32_t mode_idx);
	void (*sensor_stop)(void *ctx, uint32_t sensor_idx);
	int  (*rx_start)(void *ctx, uint32_t sensor_idx, uint32_t mode_idx,
	                 const struct mtk_camsv_dma_cfg *dma, struct mtk_camsv_ring *ring);
	void (*rx_stop)(void *ctx, uint32_t sensor_idx);
	int  (*frame_done)(void *ctx, uint32_t sensor_idx, struct mtk_camsv_ring *ring,
	                   struct mtk_cam_frame_meta *meta_out);
	void (*frame_release)(void *ctx, uint32_t sensor_idx, struct mtk_camsv_ring *ring,
	                      uint32_t slot_idx);
	void (*read_lines)(void *ctx, uint32_t slot_idx, uint32_t y, uint32_t nlines, uint8_t *dst);
	int  (*set_exposure)(void *ctx, uint32_t sensor_idx, uint32_t mode_idx,
	                     uint32_t lines, uint32_t gain, uint32_t frame_lines);
};

/* ============================================================================
 * 9. Boot-arg Gating Helpers
 * ============================================================================ */

static inline bool
mtk_meizu_cam_is_enabled(uint32_t boot_arg_meizu_cam)
{
	return boot_arg_meizu_cam == MTK_MEIZU_CAM_PRO7_MT6757 ||
	       boot_arg_meizu_cam == MTK_MEIZU_CAM_MX6_MT6797;
}

static inline enum mtk_soc_id
mtk_meizu_cam_soc_from_arg(uint32_t boot_arg_meizu_cam)
{
	if (boot_arg_meizu_cam == MTK_MEIZU_CAM_PRO7_MT6757) {
		return MTK_SOC_MT6757CD;
	}
	if (boot_arg_meizu_cam == MTK_MEIZU_CAM_MX6_MT6797) {
		return MTK_SOC_MT6797;
	}
	return MTK_SOC_UNKNOWN;
}

static inline bool
mtk_meizu_torch_is_enabled(uint32_t boot_arg_meizu_torch)
{
	return boot_arg_meizu_torch == MTK_MEIZU_TORCH_ON;
}

/* ============================================================================
 * 10. SMI_LARB2 PA-Mode (Bypass M4U!), SENINF & CAMSV Register Programming
 * ============================================================================ */

static inline uint32_t
mtk_camsv_fh_base_off(enum mtk_soc_id soc)
{
	return (soc == MTK_SOC_MT6797) ? MTK_MT6797_CAMSV_IMGO_FH_BASE
	                               : MTK_MT6757_CAMSV_IMGO_FH_BASE;
}

/*
 * Disable M4U translation on SMI_LARB2 camera ports so CAMSV IMGO DMA writes physical addresses.
 * Returns number of MMIO writes performed (0 if invalid args).
 */
static inline uint32_t
mtk_smi_larb2_set_pa_mode(const struct mtk_mmio_ops *mmio, enum mtk_soc_id soc,
                          uint64_t larb2_pa, uint32_t port_mask)
{
	if (mmio == NULL || mmio->rd32 == NULL || mmio->wr32 == NULL || port_mask == 0u) {
		return 0u;
	}
	if (soc == MTK_SOC_MT6757CD) {
		uint32_t writes = 0u;
		for (uint32_t p = 0u; p < MTK_SMI_LARB2_CAM_PORT_COUNT; p++) {
			if ((port_mask & (1u << p)) != 0u) {
				uint64_t reg = larb2_pa + (uint64_t)MTK_MT6757_SMI_LARB_NON_SEC_CON(p);
				uint32_t val = mmio->rd32(mmio->ctx, reg);
				mmio->wr32(mmio->ctx, reg, val & ~MTK_MT6757_SMI_LARB_MMU_EN_BIT);
				writes++;
			}
		}
		return writes;
	}
	if (soc == MTK_SOC_MT6797) {
		uint64_t reg = larb2_pa + (uint64_t)MTK_MT6797_SMI_LARB_MMU_EN;
		uint32_t val = mmio->rd32(mmio->ctx, reg);
		mmio->wr32(mmio->ctx, reg, val & ~port_mask);
		return 1u;
	}
	return 0u;
}

/*
 * MIPI RAW10 line payload size: 4 pixels pack into 5 bytes.
 * For arbitrary width, rounds up to whole bytes: (width * 10 + 7) / 8.
 */
static inline uint32_t
mtk_raw10_line_bytes(uint32_t width)
{
	return (width * 10u + 7u) / 8u;
}

static inline uint32_t
mtk_raw10_aligned_stride(uint32_t width, uint32_t align)
{
	uint32_t raw = mtk_raw10_line_bytes(width);
	if (align <= 1u) {
		return raw;
	}
	return ((raw + align - 1u) / align) * align;
}

/*
 * Compute verified CAMSV RAW10 DMA + TG grab register values.
 * Returns true on valid even Bayer geometry (width >= 4, height >= 2, height even).
 */
static inline bool
mtk_camsv_compute_dma(uint32_t width, uint32_t height, uint32_t start_x, uint32_t start_y,
                      uint32_t stride_align, struct mtk_camsv_dma_cfg *out)
{
	uint32_t line_bytes;
	uint32_t stride;

	if (out == NULL || width < 4u || height < 2u || (width & 3u) != 0u || (height & 1u) != 0u) {
		return false;
	}
	if (width > 16384u || height > 16384u || start_x > 16384u || start_y > 16384u) {
		return false;
	}
	line_bytes = mtk_raw10_line_bytes(width);
	stride = mtk_raw10_aligned_stride(width, stride_align == 0u ? 16u : stride_align);
	if (stride < line_bytes || (uint64_t)stride * (uint64_t)height > 0x10000000ULL) {
		return false;
	}

	out->width       = width;
	out->height      = height;
	out->start_x     = start_x;
	out->start_y     = start_y;
	out->line_bytes  = line_bytes;
	out->stride      = stride;
	out->frame_bytes = stride * height;
	out->imgo_xsize  = line_bytes - 1u;
	out->imgo_ysize  = height - 1u;
	/* MTK IMGO_STRIDE: lower 16 bits = byte stride, bit 24 = bus_size_en, bits[19:16]=bus_size(3=64b) */
	out->imgo_stride = (stride & 0xFFFFu) | (1u << 24) | (3u << 16);
	out->tg_grab_pxl = (((start_x + width) & 0xFFFFu) << 16) | (start_x & 0xFFFFu);
	out->tg_grab_lin = (((start_y + height) & 0xFFFFu) << 16) | (start_y & 0xFFFFu);
	out->fmt_sel     = MTK_CAMSV_FMT_RAW10;
	out->pak_reg     = MTK_CAMSV_PAK_MODE_RAW10;
	return true;
}

/* Program SENINF CSI-2 receiver + mux routing into CAMSV. */
static inline bool
mtk_seninf_program(const struct mtk_mmio_ops *mmio, uint64_t seninf_pa,
                   uint8_t seninf_idx, uint8_t camsv_idx, uint8_t mipi_lanes,
                   uint32_t width, uint32_t height)
{
	uint64_t base;
	uint32_t csi2_ctrl;
	uint32_t mux_sel;

	if (mmio == NULL || mmio->rd32 == NULL || mmio->wr32 == NULL) {
		return false;
	}
	if (seninf_idx >= 8u || camsv_idx >= MTK_CAMSV_COUNT || (mipi_lanes != 2u && mipi_lanes != 4u)) {
		return false;
	}
	base = seninf_pa + (uint64_t)seninf_idx * MTK_SENINF_STRIDE;

	/* Enable SENINF top clock/logic & route SENINF -> CAMSV mux */
	mmio->wr32(mmio->ctx, seninf_pa + MTK_SENINF_TOP_CTRL, 0x00000C00u);
	mux_sel = mmio->rd32(mmio->ctx, seninf_pa + MTK_SENINF_TOP_MUX_CTRL);
	mux_sel &= ~(0xFu << ((camsv_idx & 7u) * 4u));
	mux_sel |= ((uint32_t)(seninf_idx & 0xFu) << ((camsv_idx & 7u) * 4u));
	mmio->wr32(mmio->ctx, seninf_pa + MTK_SENINF_TOP_MUX_CTRL, mux_sel);

	/* Enable SENINF block, CSI-2 lane mask, ECC + CRC */
	mmio->wr32(mmio->ctx, base + MTK_SENINF1_CTRL, 0x00000001u);
	csi2_ctrl = MTK_CSI2_CTRL_EN | MTK_CSI2_CTRL_DLANE_MASK(mipi_lanes) |
	            MTK_CSI2_CTRL_ECC_EN | MTK_CSI2_CTRL_CRC_EN;
	mmio->wr32(mmio->ctx, base + MTK_SENINF1_CSI2_CTRL, csi2_ctrl);
	mmio->wr32(mmio->ctx, base + MTK_SENINF1_CSI2_LNMUX, (mipi_lanes == 4u) ? 0x00032100u : 0x00000100u);

	/* Configure MUX FIFO & active crop window */
	mmio->wr32(mmio->ctx, base + MTK_SENINF1_MUX_SIZE, ((height & 0xFFFFu) << 16) | (width & 0xFFFFu));
	mmio->wr32(mmio->ctx, base + MTK_SENINF1_MUX_CTRL, 0x90DF1081u);
	return true;
}

/* Program CAMSV RAW10 DMA + TG grab + FBC ring & enable PASS1_DONE interrupts. */
static inline bool
mtk_camsv_program_start(const struct mtk_mmio_ops *mmio, enum mtk_soc_id soc,
                        uint64_t camsv_pa, const struct mtk_camsv_dma_cfg *dma,
                        const struct mtk_camsv_ring *ring)
{
	uint32_t fh_base_off;

	if (mmio == NULL || mmio->rd32 == NULL || mmio->wr32 == NULL || dma == NULL || ring == NULL) {
		return false;
	}
	if (ring->nbuf < 2u || ring->nbuf > MTK_CAM_MAX_RING_SLOTS) {
		return false;
	}
	fh_base_off = mtk_camsv_fh_base_off(soc);

	/* 1. Soft reset IMGO path */
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_TG_VF_CON, 0u);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_SW_CTL, MTK_CAMSV_SW_CTL_RST_TRIG);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_SW_CTL, 0u);

	/* 2. Format = MIPI RAW10, PAK = 10-bit packed */
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_FMT_SEL, dma->fmt_sel);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_PAK, dma->pak_reg);

	/* 3. TG grab window & path */
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_TG_SEN_MODE, 0x00000001u);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_TG_SEN_GRAB_PXL, dma->tg_grab_pxl);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_TG_SEN_GRAB_LIN, dma->tg_grab_lin);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_TG_PATH_CFG, 0x00000000u);

	/* 4. IMGO DMA geometry & SMI burst thresholds */
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_OFST_ADDR, 0u);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_XSIZE, dma->imgo_xsize);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_YSIZE, dma->imgo_ysize);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_STRIDE, dma->imgo_stride);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_CON, MTK_CAMSV_IMGO_CON_DEFAULT);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_CON2, MTK_CAMSV_IMGO_CON2_DEFAULT);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_CON3, MTK_CAMSV_IMGO_CON3_DEFAULT);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_CROP, 0u);

	/* 5. Enable FBC & enqueue initial buffers (data PA, header PA, then RCNT_INC pulse) */
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_FBC_IMGO_CTL1, 0x00008000u);
	for (uint32_t i = 0u; i < ring->nbuf; i++) {
		if (ring->slots[i].state == MTK_SLOT_QUEUED) {
			mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_BASE_ADDR,
			           (uint32_t)(ring->slots[i].img_pa & 0xFFFFFFFFULL));
			mmio->wr32(mmio->ctx, camsv_pa + fh_base_off,
			           (uint32_t)(ring->slots[i].hdr_pa & 0xFFFFFFFFULL));
			mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_FBC, MTK_CAMSV_IMGO_FBC_RCNT_INC);
		}
	}

	/* 6. Enable PASS1_DONE + SOF + error interrupts, enable modules, start VF */
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_INT_EN,
	           MTK_CAMSV_INT_SOF | MTK_CAMSV_INT_HW_PASS1_DONE | MTK_CAMSV_INT_SW_PASS1_DONE |
	           MTK_CAMSV_INT_ERR_MASK);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_MODULE_EN,
	           MTK_CAMSV_MOD_DB_EN | MTK_CAMSV_MOD_IMGO_EN | MTK_CAMSV_MOD_PAK_EN | MTK_CAMSV_MOD_TG_EN);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_TG_VF_CON, MTK_CAMSV_TG_VFDATA_EN);
	return true;
}

static inline void
mtk_camsv_stop(const struct mtk_mmio_ops *mmio, uint64_t camsv_pa)
{
	if (mmio == NULL || mmio->wr32 == NULL) {
		return;
	}
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_TG_VF_CON, 0u);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_INT_EN, 0u);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_MODULE_EN, 0u);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_SW_CTL, MTK_CAMSV_SW_CTL_RST_TRIG);
	mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_SW_CTL, 0u);
}

/* ============================================================================
 * 11. CAMSV Ring Management & PASS1_DONE Completion
 * ============================================================================ */

static inline bool
mtk_camsv_ring_init(struct mtk_camsv_ring *ring, uint32_t nbuf,
                    const uint64_t *img_pas, const uint64_t *hdr_pas)
{
	if (ring == NULL || img_pas == NULL || hdr_pas == NULL ||
	    nbuf < 2u || nbuf > MTK_CAM_MAX_RING_SLOTS) {
		return false;
	}
	ring->nbuf = nbuf;
	ring->enq_idx = 0u;
	ring->hw_idx = 0u;
	ring->next_seq = 1ULL;
	ring->dropped_frames = 0u;
	ring->dma_errors = 0u;
	for (uint32_t i = 0u; i < MTK_CAM_MAX_RING_SLOTS; i++) {
		ring->slots[i].img_pa = (i < nbuf) ? img_pas[i] : 0ULL;
		ring->slots[i].hdr_pa = (i < nbuf) ? hdr_pas[i] : 0ULL;
		ring->slots[i].sequence = 0ULL;
		ring->slots[i].timestamp_ns = 0ULL;
		ring->slots[i].exposure_lines = 0u;
		ring->slots[i].gain_reg = 0u;
		ring->slots[i].frame_lines = 0u;
		ring->slots[i].state = (i < nbuf) ? MTK_SLOT_QUEUED : MTK_SLOT_FREE;
	}
	return true;
}

/*
 * Handle CAMSV_INT_STATUS read (clear-on-read in MTK CAMSV hardware).
 * Returns completed slot index (0..nbuf-1) if PASS1_DONE fired, or -1 if no frame finished.
 */
static inline int
mtk_camsv_ring_on_irq(struct mtk_camsv_ring *ring, uint32_t int_status,
                      uint64_t now_ns, const struct mtk_cam_frame_meta *meta)
{
	uint32_t slot_idx;

	if (ring == NULL || ring->nbuf < 2u || ring->nbuf > MTK_CAM_MAX_RING_SLOTS) {
		return -1;
	}
	if ((int_status & MTK_CAMSV_INT_ERR_MASK) != 0u) {
		ring->dma_errors++;
	}
	if ((int_status & MTK_CAMSV_INT_PASS1_MASK) == 0u) {
		return -1;
	}

	slot_idx = ring->hw_idx % ring->nbuf;
	if (ring->slots[slot_idx].state != MTK_SLOT_QUEUED) {
		ring->dropped_frames++;
		return -1;
	}
	ring->slots[slot_idx].state = MTK_SLOT_READY;
	ring->slots[slot_idx].sequence = ring->next_seq++;
	ring->slots[slot_idx].timestamp_ns = now_ns;
	if (meta != NULL) {
		ring->slots[slot_idx].exposure_lines = meta->exposure_lines;
		ring->slots[slot_idx].gain_reg = meta->gain;
		ring->slots[slot_idx].frame_lines = meta->frame_lines;
	}
	ring->hw_idx = (slot_idx + 1u) % ring->nbuf;
	return (int)slot_idx;
}

/* Re-enqueue a released slot back to CAMSV hardware FBC. */
static inline bool
mtk_camsv_ring_requeue(const struct mtk_mmio_ops *mmio, enum mtk_soc_id soc,
                       uint64_t camsv_pa, struct mtk_camsv_ring *ring, uint32_t slot_idx)
{
	uint32_t fh_base_off;

	if (ring == NULL || slot_idx >= ring->nbuf) {
		return false;
	}
	ring->slots[slot_idx].state = MTK_SLOT_QUEUED;
	if (mmio != NULL && mmio->wr32 != NULL) {
		fh_base_off = mtk_camsv_fh_base_off(soc);
		mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_BASE_ADDR,
		           (uint32_t)(ring->slots[slot_idx].img_pa & 0xFFFFFFFFULL));
		mmio->wr32(mmio->ctx, camsv_pa + fh_base_off,
		           (uint32_t)(ring->slots[slot_idx].hdr_pa & 0xFFFFFFFFULL));
		mmio->wr32(mmio->ctx, camsv_pa + MTK_CAMSV_IMGO_FBC, MTK_CAMSV_IMGO_FBC_RCNT_INC);
	}
	ring->enq_idx = (slot_idx + 1u) % ring->nbuf;
	return true;
}

/* ============================================================================
 * 12. IMX386 / S5K3P8SP / OV5695 Exposure, Gain & Streaming Helpers
 * ============================================================================ */

static inline bool
mtk_imx386_id_matches(uint8_t reg_0016, uint8_t reg_0017)
{
	uint16_t id = (uint16_t)(((uint16_t)reg_0016 << 8) | (uint16_t)reg_0017);
	return id == MTK_IMX386_CHIP_ID;
}

/*
 * Sony IMX386 SMIA analog gain conversion (imx386mipi_sensor.c:1190,1228):
 *   gain_q6 in [64..1024] (1x..16x) -> reg_gain = 512 - (512 * 64 / gain_q6) in [0..480].
 */
static inline uint16_t
mtk_imx386_gain_q6_to_reg(uint32_t gain_q6)
{
	uint32_t clamped = gain_q6;
	uint32_t reg;

	if (clamped < MTK_IMX386_BASEGAIN_Q6) {
		clamped = MTK_IMX386_BASEGAIN_Q6;
	} else if (clamped > MTK_IMX386_MAX_GAIN_Q6) {
		clamped = MTK_IMX386_MAX_GAIN_Q6;
	}
	reg = 512u - ((512u * MTK_IMX386_BASEGAIN_Q6) / clamped);
	if (reg > MTK_IMX386_REG_GAIN_MAX) {
		reg = MTK_IMX386_REG_GAIN_MAX;
	}
	return (uint16_t)reg;
}

static inline uint32_t
mtk_imx386_reg_to_gain_q6(uint16_t reg_gain)
{
	uint32_t r = (reg_gain > MTK_IMX386_REG_GAIN_MAX) ? MTK_IMX386_REG_GAIN_MAX : (uint32_t)reg_gain;
	return (512u * MTK_IMX386_BASEGAIN_Q6) / (512u - r);
}

/*
 * Clamp exposure lines & frame_length for IMX386 (margin=10, min_shutter=2, max_frame_len=0xFFFE).
 * Automatically extends frame_length to (lines + margin) when needed (imx386mipi_sensor.c:756-790).
 */
static inline void
mtk_imx386_clamp_exposure(uint32_t req_lines, uint32_t req_frame_lines,
                          uint32_t mode_min_frame_lines,
                          uint16_t *out_lines, uint16_t *out_frame_lines)
{
	uint32_t lines = req_lines;
	uint32_t fl = (req_frame_lines < mode_min_frame_lines) ? mode_min_frame_lines : req_frame_lines;
	uint32_t max_shutter = MTK_IMX386_MAX_FRAME_LEN - MTK_IMX386_MARGIN;

	if (lines < MTK_IMX386_MIN_SHUTTER) {
		lines = MTK_IMX386_MIN_SHUTTER;
	}
	if (lines > max_shutter) {
		lines = max_shutter;
	}
	if (fl < lines + MTK_IMX386_MARGIN) {
		fl = lines + MTK_IMX386_MARGIN;
	}
	if (fl > MTK_IMX386_MAX_FRAME_LEN) {
		fl = MTK_IMX386_MAX_FRAME_LEN;
		if (lines > fl - MTK_IMX386_MARGIN) {
			lines = fl - MTK_IMX386_MARGIN;
		}
	}
	if (out_lines != NULL) {
		*out_lines = (uint16_t)lines;
	}
	if (out_frame_lines != NULL) {
		*out_frame_lines = (uint16_t)fl;
	}
}

/*
 * Build atomic group-held I2C register write batch for IMX386 exposure + gain update.
 * Writes 9 byte-registers: 0x0104=1, 0x0340..0x0341, 0x0350=1, 0x0202..0x0203, 0x0204..0x0205, 0x0104=0.
 * Returns number of entries written (9), or 0 if buffer too small.
 */
static inline size_t
mtk_imx386_build_ae_batch(uint32_t req_lines, uint32_t req_gain_q6, uint32_t req_frame_lines,
                          uint32_t mode_min_frame_lines,
                          struct mtk_i2c_reg8 *out, size_t cap,
                          uint16_t *applied_lines, uint16_t *applied_gain_reg,
                          uint16_t *applied_frame_lines)
{
	uint16_t lines = 0u;
	uint16_t fl = 0u;
	uint16_t reg_gain;

	if (out == NULL || cap < 9u) {
		return 0u;
	}
	mtk_imx386_clamp_exposure(req_lines, req_frame_lines, mode_min_frame_lines, &lines, &fl);
	reg_gain = mtk_imx386_gain_q6_to_reg(req_gain_q6);

	out[0].reg = MTK_IMX386_REG_GROUP_HOLD;   out[0].val = 0x01u;
	out[1].reg = MTK_IMX386_REG_FRAME_LEN_H;  out[1].val = (uint8_t)((fl >> 8) & 0xFFu);
	out[2].reg = MTK_IMX386_REG_FRAME_LEN_L;  out[2].val = (uint8_t)(fl & 0xFFu);
	out[3].reg = MTK_IMX386_REG_AUTO_EXTEND;  out[3].val = 0x01u;
	out[4].reg = MTK_IMX386_REG_COARSE_INT_H; out[4].val = (uint8_t)((lines >> 8) & 0xFFu);
	out[5].reg = MTK_IMX386_REG_COARSE_INT_L; out[5].val = (uint8_t)(lines & 0xFFu);
	out[6].reg = MTK_IMX386_REG_ANA_GAIN_H;   out[6].val = (uint8_t)((reg_gain >> 8) & 0xFFu);
	out[7].reg = MTK_IMX386_REG_ANA_GAIN_L;   out[7].val = (uint8_t)(reg_gain & 0xFFu);
	out[8].reg = MTK_IMX386_REG_GROUP_HOLD;   out[8].val = 0x00u;

	if (applied_lines != NULL) {
		*applied_lines = lines;
	}
	if (applied_gain_reg != NULL) {
		*applied_gain_reg = reg_gain;
	}
	if (applied_frame_lines != NULL) {
		*applied_frame_lines = fl;
	}
	return 9u;
}

static inline struct mtk_i2c_reg8
mtk_imx386_stream_cmd(bool enable)
{
	struct mtk_i2c_reg8 r;
	r.reg = MTK_IMX386_REG_MODE_SELECT;
	r.val = enable ? 0x01u : 0x00u;
	return r;
}

/* Samsung S5K3P8SP gain & exposure helpers (s5k3p8spmipiraw_Sensor.c:415-465) */
static inline uint16_t
mtk_s5k3p8sp_gain_q6_to_reg(uint32_t gain_q6)
{
	uint32_t reg = gain_q6 / 2u;
	if (reg < MTK_S5K3P8SP_GAIN_UNITY) {
		reg = MTK_S5K3P8SP_GAIN_UNITY;
	} else if (reg > MTK_S5K3P8SP_GAIN_MAX) {
		reg = MTK_S5K3P8SP_GAIN_MAX;
	}
	return (uint16_t)reg;
}

static inline void
mtk_s5k3p8sp_clamp_exposure(uint32_t req_lines, uint32_t req_frame_lines,
                            uint32_t mode_min_frame_lines,
                            uint16_t *out_lines, uint16_t *out_frame_lines)
{
	uint32_t lines = req_lines;
	uint32_t fl = (req_frame_lines < mode_min_frame_lines) ? mode_min_frame_lines : req_frame_lines;
	uint32_t max_shutter = MTK_S5K3P8SP_MAX_FRAME_LEN - MTK_S5K3P8SP_MARGIN;

	if (lines < MTK_S5K3P8SP_MIN_SHUTTER) {
		lines = MTK_S5K3P8SP_MIN_SHUTTER;
	}
	if (lines > max_shutter) {
		lines = max_shutter;
	}
	if (fl < lines + MTK_S5K3P8SP_MARGIN) {
		fl = lines + MTK_S5K3P8SP_MARGIN;
	}
	if (fl > MTK_S5K3P8SP_MAX_FRAME_LEN) {
		fl = MTK_S5K3P8SP_MAX_FRAME_LEN;
	}
	if (out_lines != NULL) {
		*out_lines = (uint16_t)lines;
	}
	if (out_frame_lines != NULL) {
		*out_frame_lines = (uint16_t)fl;
	}
}

/* OmniVision OV5695 gain & 20-bit Q4 exposure helpers (ov5695mipi_Sensor.c:359-409) */
static inline uint16_t
mtk_ov5695_gain_q6_to_reg(uint32_t gain_q6)
{
	uint32_t reg = (gain_q6 * 16u) / 64u;
	if (reg < MTK_OV5695_GAIN_UNITY) {
		reg = MTK_OV5695_GAIN_UNITY;
	} else if (reg > MTK_OV5695_GAIN_MAX) {
		reg = MTK_OV5695_GAIN_MAX;
	}
	return (uint16_t)reg;
}

static inline size_t
mtk_ov5695_build_ae_batch(uint32_t req_lines, uint32_t req_gain_q6, uint32_t req_frame_lines,
                          uint32_t mode_min_frame_lines,
                          struct mtk_i2c_reg8 *out, size_t cap)
{
	uint32_t lines = req_lines;
	uint32_t fl = (req_frame_lines < mode_min_frame_lines) ? mode_min_frame_lines : req_frame_lines;
	uint32_t max_shutter = MTK_OV5695_MAX_FRAME_LEN - MTK_OV5695_MARGIN;
	uint16_t reg_gain;

	if (out == NULL || cap < 7u) {
		return 0u;
	}
	if (lines < MTK_OV5695_MIN_SHUTTER) {
		lines = MTK_OV5695_MIN_SHUTTER;
	}
	if (lines > max_shutter) {
		lines = max_shutter;
	}
	if (fl < lines + MTK_OV5695_MARGIN) {
		fl = lines + MTK_OV5695_MARGIN;
	}
	if (fl > MTK_OV5695_MAX_FRAME_LEN) {
		fl = MTK_OV5695_MAX_FRAME_LEN;
	}
	reg_gain = mtk_ov5695_gain_q6_to_reg(req_gain_q6);

	out[0].reg = MTK_OV5695_REG_FRAME_LEN_H; out[0].val = (uint8_t)((fl >> 8) & 0xFFu);
	out[1].reg = MTK_OV5695_REG_FRAME_LEN_L; out[1].val = (uint8_t)(fl & 0xFFu);
	out[2].reg = MTK_OV5695_REG_EXP_0;       out[2].val = (uint8_t)((lines << 4) & 0xF0u);
	out[3].reg = MTK_OV5695_REG_EXP_1;       out[3].val = (uint8_t)((lines >> 4) & 0xFFu);
	out[4].reg = MTK_OV5695_REG_EXP_2;       out[4].val = (uint8_t)((lines >> 12) & 0x0Fu);
	out[5].reg = MTK_OV5695_REG_GAIN_H;      out[5].val = (uint8_t)((reg_gain >> 8) & 0xFFu);
	out[6].reg = MTK_OV5695_REG_GAIN_L;      out[6].val = (uint8_t)(reg_gain & 0xFFu);
	return 7u;
}

/* ============================================================================
 * 13. Bit-Exact MIPI RAW10 <-> 16-bit Bayer Unpacker (matches camera_isp.c:386,1802)
 * ============================================================================ */

/*
 * Unpack one line of MIPI CSI-2 RAW10 (4 pixels in 5 bytes: [P0[9:2], P1[9:2], P2[9:2], P3[9:2],
 * {P3[1:0], P2[1:0], P1[1:0], P0[1:0]}]) into 16-bit unsigned Bayer samples [0..1023].
 * Exact match to camera_isp.c:1802: (g[i] << 2) | ((g[4] >> (i * 2)) & 3).
 */
static inline bool
mtk_raw10_unpack_line_u16(const uint8_t *src_raw10, uint32_t width, uint16_t *dst_u16)
{
	uint32_t groups;

	if (src_raw10 == NULL || dst_u16 == NULL || (width & 3u) != 0u) {
		return false;
	}
	groups = width / 4u;
	for (uint32_t g = 0u; g < groups; g++) {
		const uint8_t *p = src_raw10 + (size_t)g * 5u;
		uint8_t lsb = p[4];
		uint16_t *o = dst_u16 + (size_t)g * 4u;
		o[0] = (uint16_t)(((uint16_t)p[0] << 2) | ((uint16_t)(lsb >> 0) & 3u));
		o[1] = (uint16_t)(((uint16_t)p[1] << 2) | ((uint16_t)(lsb >> 2) & 3u));
		o[2] = (uint16_t)(((uint16_t)p[2] << 2) | ((uint16_t)(lsb >> 4) & 3u));
		o[3] = (uint16_t)(((uint16_t)p[3] << 2) | ((uint16_t)(lsb >> 6) & 3u));
	}
	return true;
}

/* Pack 16-bit 10-bit-range Bayer samples back into MIPI CSI-2 RAW10 (inverse of unpack). */
static inline bool
mtk_raw10_pack_line_u16(const uint16_t *src_u16, uint32_t width, uint8_t *dst_raw10)
{
	uint32_t groups;

	if (src_u16 == NULL || dst_raw10 == NULL || (width & 3u) != 0u) {
		return false;
	}
	groups = width / 4u;
	for (uint32_t g = 0u; g < groups; g++) {
		const uint16_t *s = src_u16 + (size_t)g * 4u;
		uint8_t *o = dst_raw10 + (size_t)g * 5u;
		uint16_t p0 = s[0] & 0x03FFu;
		uint16_t p1 = s[1] & 0x03FFu;
		uint16_t p2 = s[2] & 0x03FFu;
		uint16_t p3 = s[3] & 0x03FFu;
		o[0] = (uint8_t)(p0 >> 2);
		o[1] = (uint8_t)(p1 >> 2);
		o[2] = (uint8_t)(p2 >> 2);
		o[3] = (uint8_t)(p3 >> 2);
		o[4] = (uint8_t)(((p0 & 3u) << 0) | ((p1 & 3u) << 2) |
		                 ((p2 & 3u) << 4) | ((p3 & 3u) << 6));
	}
	return true;
}

/* Convert top-8-of-10 byte-per-pixel DMA fallback lines to MIPI RAW10 (as in redwood_mtkcam.c). */
static inline bool
mtk_raw8_to_raw10_line(const uint8_t *src_raw8, uint32_t width, uint8_t *dst_raw10)
{
	uint32_t groups;

	if (src_raw8 == NULL || dst_raw10 == NULL || (width & 3u) != 0u) {
		return false;
	}
	groups = width / 4u;
	for (uint32_t g = 0u; g < groups; g++) {
		const uint8_t *s = src_raw8 + (size_t)g * 4u;
		uint8_t *o = dst_raw10 + (size_t)g * 5u;
		o[0] = s[0];
		o[1] = s[1];
		o[2] = s[2];
		o[3] = s[3];
		o[4] = 0u;
	}
	return true;
}

/*
 * Unpack an entire MIPI RAW10 frame into a 16-bit Bayer plane with optional black-level subtraction
 * (clamped at 0, matching camera_isp.c's 16-bit merge plane layout).
 */
static inline bool
mtk_raw10_unpack_frame_bayer16(const uint8_t *src_raw10, uint32_t width, uint32_t height,
                               uint32_t src_stride, uint16_t black_level, uint16_t *dst_u16)
{
	if (src_raw10 == NULL || dst_u16 == NULL || (width & 3u) != 0u ||
	    src_stride < mtk_raw10_line_bytes(width)) {
		return false;
	}
	for (uint32_t y = 0u; y < height; y++) {
		uint16_t *row = dst_u16 + (size_t)y * (size_t)width;
		if (!mtk_raw10_unpack_line_u16(src_raw10 + (size_t)y * (size_t)src_stride, width, row)) {
			return false;
		}
		if (black_level > 0u) {
			for (uint32_t x = 0u; x < width; x++) {
				row[x] = (row[x] > black_level) ? (uint16_t)(row[x] - black_level) : 0u;
			}
		}
	}
	return true;
}

/*
 * Return colour channel index (0=R, 1=G, 2=B) at pixel (x, y) for Bayer order (0..3).
 * Exact match to camera_isp.c:370-375 (cell_places).
 */
static inline uint8_t
mtk_bayer_channel_at(uint32_t bayer_order, uint32_t x, uint32_t y)
{
	static const uint8_t red_pos[4]  = { 0u, 1u, 2u, 3u };
	static const uint8_t blue_pos[4] = { 3u, 2u, 1u, 0u };
	uint8_t pos = (uint8_t)(((y & 1u) << 1) | (x & 1u));
	uint32_t ord = bayer_order & 3u;

	if (pos == red_pos[ord]) {
		return 0u; /* R */
	}
	if (pos == blue_pos[ord]) {
		return 2u; /* B */
	}
	return 1u; /* G */
}

/* ============================================================================
 * 14. Board Presets & Completeness Validator (redwood_mtkcam_skel.c style)
 * ============================================================================ */

static inline void
mtk_meizu_fill_pro7_board(struct mtk_cam_ops *ops)
{
	if (ops == NULL) {
		return;
	}
	ops->board_name    = "mt6757cd / pro7s / imx386-rgb+s5k3p8sp+imx386-mono";
	ops->soc           = MTK_SOC_MT6757CD;
	ops->smi_common_pa = MTK_PRO7_SMI_COMMON_BASE;
	ops->smi_larb2_pa  = MTK_SMI_LARB2_BASE;
	ops->seninf_pa     = MTK_SENINF_BASE;
	ops->camsv_base_pa = MTK_CAMSV_BASE;
	ops->sensor_count  = 3u;

	/* Sensor 0: Rear Wide Sony IMX386 12 MP RGB (I2C4 0x1A / wr 0x34, RGGB) */
	ops->sensors[0].name              = "imx386_mipi_raw";
	ops->sensors[0].kind              = MTK_SENSOR_IMX386;
	ops->sensors[0].hakios_sensor_id  = MTK_HAKIOS_SENSOR_WIDE;
	ops->sensors[0].chip_id_expected  = MTK_IMX386_CHIP_ID;
	ops->sensors[0].chip_id_reg       = MTK_IMX386_REG_CHIP_ID_H;
	ops->sensors[0].i2c_bus           = 4u;
	ops->sensors[0].i2c_addr_7bit     = 0x1Au;
	ops->sensors[0].i2c_write_id_8bit = 0x34u;
	ops->sensors[0].bayer_order       = MTK_HAKIOS_BAYER_RGGB;
	ops->sensors[0].is_mono           = false;
	ops->sensors[0].orientation       = 0u;
	ops->sensors[0].camsv_idx         = 0u; /* camsva@1a050000 */
	ops->sensors[0].seninf_idx        = 0u; /* seiinfa@1a040000 */
	ops->sensors[0].black_level       = MTK_IMX386_BLACK_LEVEL_10B;
	ops->sensors[0].margin            = MTK_IMX386_MARGIN;
	ops->sensors[0].min_shutter       = MTK_IMX386_MIN_SHUTTER;
	ops->sensors[0].frame_lines_max   = MTK_IMX386_MAX_FRAME_LEN;
	ops->sensors[0].gain_unity        = MTK_IMX386_BASEGAIN_Q6;
	ops->sensors[0].gain_max          = MTK_IMX386_MAX_GAIN_Q6;
	/* Mode 0: 2x2 binned preview 2016x1508 @ 30fps (imx386mipi_sensor.c:85-91) */
	ops->sensors[0].modes[0].width            = 2016u;
	ops->sensors[0].modes[0].height           = 1508u;
	ops->sensors[0].modes[0].start_x          = 0u;
	ops->sensors[0].modes[0].start_y          = 0u;
	ops->sensors[0].modes[0].pclk_hz          = 253320000u;
	ops->sensors[0].modes[0].line_length      = 4296u;
	ops->sensors[0].modes[0].frame_length_min = 1964u;
	ops->sensors[0].modes[0].line_ns          = 16959u; /* 4296 * 1e9 / 253320000 */
	ops->sensors[0].modes[0].max_fps_x10      = 300u;
	ops->sensors[0].modes[0].mipi_lanes       = 4u;
	/* Mode 1: full 12MP stills 4032x3016 @ 30fps (imx386mipi_sensor.c:98-104) */
	ops->sensors[0].modes[1].width            = 4032u;
	ops->sensors[0].modes[1].height           = 3016u;
	ops->sensors[0].modes[1].start_x          = 0u;
	ops->sensors[0].modes[1].start_y          = 0u;
	ops->sensors[0].modes[1].pclk_hz          = 400000000u;
	ops->sensors[0].modes[1].line_length      = 4296u;
	ops->sensors[0].modes[1].frame_length_min = 3102u;
	ops->sensors[0].modes[1].line_ns          = 10740u; /* 4296 * 1e9 / 400000000 */
	ops->sensors[0].modes[1].max_fps_x10      = 300u;
	ops->sensors[0].modes[1].mipi_lanes       = 4u;

	/* Sensor 1: Front Samsung S5K3P8SP 16 MP (I2C0 0x2D / wr 0x5A, GBRG) */
	ops->sensors[1].name              = "s5k3p8sp_mipi_raw";
	ops->sensors[1].kind              = MTK_SENSOR_S5K3P8SP;
	ops->sensors[1].hakios_sensor_id  = MTK_HAKIOS_SENSOR_FRONT;
	ops->sensors[1].chip_id_expected  = MTK_S5K3P8SP_CHIP_ID;
	ops->sensors[1].chip_id_reg       = MTK_S5K3P8SP_REG_CHIP_ID_H;
	ops->sensors[1].i2c_bus           = 0u;
	ops->sensors[1].i2c_addr_7bit     = 0x2Du;
	ops->sensors[1].i2c_write_id_8bit = 0x5Au;
	ops->sensors[1].bayer_order       = MTK_HAKIOS_BAYER_GBRG;
	ops->sensors[1].is_mono           = false;
	ops->sensors[1].orientation       = 3u; /* IMAGE_HV_MIRROR */
	ops->sensors[1].camsv_idx         = 1u; /* camsvb@1a051000 */
	ops->sensors[1].seninf_idx        = 1u; /* seiinfb@1a041000 (GPIO85=LOW) */
	ops->sensors[1].black_level       = MTK_S5K3P8SP_BLACK_LEVEL_10B;
	ops->sensors[1].margin            = MTK_S5K3P8SP_MARGIN;
	ops->sensors[1].min_shutter       = MTK_S5K3P8SP_MIN_SHUTTER;
	ops->sensors[1].frame_lines_max   = MTK_S5K3P8SP_MAX_FRAME_LEN;
	ops->sensors[1].gain_unity        = MTK_S5K3P8SP_GAIN_UNITY;
	ops->sensors[1].gain_max          = MTK_S5K3P8SP_GAIN_MAX;
	/* Mode 0: 2x2 binned preview 2304x1728 (s5k3p8spmipiraw_Sensor.c:63-69) */
	ops->sensors[1].modes[0].width            = 2304u;
	ops->sensors[1].modes[0].height           = 1728u;
	ops->sensors[1].modes[0].start_x          = 0u;
	ops->sensors[1].modes[0].start_y          = 0u;
	ops->sensors[1].modes[0].pclk_hz          = 560000000u;
	ops->sensors[1].modes[0].line_length      = 5120u;
	ops->sensors[1].modes[0].frame_length_min = 3643u;
	ops->sensors[1].modes[0].line_ns          = 9143u; /* 5120 * 1e9 / 560000000 */
	ops->sensors[1].modes[0].max_fps_x10      = 300u;
	ops->sensors[1].modes[0].mipi_lanes       = 4u;
	/* Mode 1: full 16MP stills 4608x3456 (s5k3p8spmipiraw_Sensor.c:76-82) */
	ops->sensors[1].modes[1].width            = 4608u;
	ops->sensors[1].modes[1].height           = 3456u;
	ops->sensors[1].modes[1].start_x          = 0u;
	ops->sensors[1].modes[1].start_y          = 0u;
	ops->sensors[1].modes[1].pclk_hz          = 560000000u;
	ops->sensors[1].modes[1].line_length      = 5120u;
	ops->sensors[1].modes[1].frame_length_min = 3643u;
	ops->sensors[1].modes[1].line_ns          = 9143u;
	ops->sensors[1].modes[1].max_fps_x10      = 300u;
	ops->sensors[1].modes[1].mipi_lanes       = 4u;

	/* Sensor 2: Rear Mono Sony IMX386 12 MP Monochrome (I2C0 0x10 / wr 0x20, dual-cam luma) */
	ops->sensors[2]                   = ops->sensors[0];
	ops->sensors[2].name              = "imx386_mipi_mono";
	ops->sensors[2].hakios_sensor_id  = MTK_HAKIOS_SENSOR_MONO;
	ops->sensors[2].i2c_bus           = 0u;
	ops->sensors[2].i2c_addr_7bit     = 0x10u;
	ops->sensors[2].i2c_write_id_8bit = 0x20u;
	ops->sensors[2].is_mono           = true;
	ops->sensors[2].camsv_idx         = 2u; /* camsvc@1a052000 */
	ops->sensors[2].seninf_idx        = 1u; /* seiinfb@1a041000 (GPIO85=HIGH) */
}

static inline void
mtk_meizu_fill_mx6_board(struct mtk_cam_ops *ops)
{
	if (ops == NULL) {
		return;
	}
	ops->board_name    = "mt6797 / mx6 / imx386-rgb+ov5695";
	ops->soc           = MTK_SOC_MT6797;
	ops->smi_common_pa = MTK_MX6_SMI_COMMON_BASE;
	ops->smi_larb2_pa  = MTK_SMI_LARB2_BASE;
	ops->seninf_pa     = MTK_SENINF_BASE;
	ops->camsv_base_pa = MTK_CAMSV_BASE;
	ops->sensor_count  = 2u;

	/* Sensor 0: Rear Wide Sony IMX386 12 MP RGB (I2C 0x10 / wr 0x20, RGGB) */
	ops->sensors[0].name              = "imx386_mipi_raw";
	ops->sensors[0].kind              = MTK_SENSOR_IMX386;
	ops->sensors[0].hakios_sensor_id  = MTK_HAKIOS_SENSOR_WIDE;
	ops->sensors[0].chip_id_expected  = MTK_IMX386_CHIP_ID;
	ops->sensors[0].chip_id_reg       = MTK_IMX386_REG_CHIP_ID_H;
	ops->sensors[0].i2c_bus           = 0u;
	ops->sensors[0].i2c_addr_7bit     = 0x10u;
	ops->sensors[0].i2c_write_id_8bit = 0x20u;
	ops->sensors[0].bayer_order       = MTK_HAKIOS_BAYER_RGGB;
	ops->sensors[0].is_mono           = false;
	ops->sensors[0].orientation       = 0u;
	ops->sensors[0].camsv_idx         = 0u; /* camsv00@1a050000 */
	ops->sensors[0].seninf_idx        = 0u; /* seninf0@1a040000 */
	ops->sensors[0].black_level       = MTK_IMX386_BLACK_LEVEL_10B;
	ops->sensors[0].margin            = MTK_IMX386_MARGIN;
	ops->sensors[0].min_shutter       = MTK_IMX386_MIN_SHUTTER;
	ops->sensors[0].frame_lines_max   = MTK_IMX386_MAX_FRAME_LEN;
	ops->sensors[0].gain_unity        = MTK_IMX386_BASEGAIN_Q6;
	ops->sensors[0].gain_max          = MTK_IMX386_MAX_GAIN_Q6;
	/* Mode 0: 2x2 binned preview 2016x1508 (mx6 imx386mipi_sensor.c:81-87) */
	ops->sensors[0].modes[0].width            = 2016u;
	ops->sensors[0].modes[0].height           = 1508u;
	ops->sensors[0].modes[0].start_x          = 0u;
	ops->sensors[0].modes[0].start_y          = 0u;
	ops->sensors[0].modes[0].pclk_hz          = 233300000u;
	ops->sensors[0].modes[0].line_length      = 4296u;
	ops->sensors[0].modes[0].frame_length_min = 1780u;
	ops->sensors[0].modes[0].line_ns          = 18414u;
	ops->sensors[0].modes[0].max_fps_x10      = 300u;
	ops->sensors[0].modes[0].mipi_lanes       = 4u;
	/* Mode 1: full 12MP stills 4032x3016 */
	ops->sensors[0].modes[1].width            = 4032u;
	ops->sensors[0].modes[1].height           = 3016u;
	ops->sensors[0].modes[1].start_x          = 0u;
	ops->sensors[0].modes[1].start_y          = 0u;
	ops->sensors[0].modes[1].pclk_hz          = 400000000u;
	ops->sensors[0].modes[1].line_length      = 4296u;
	ops->sensors[0].modes[1].frame_length_min = 3102u;
	ops->sensors[0].modes[1].line_ns          = 10740u;
	ops->sensors[0].modes[1].max_fps_x10      = 300u;
	ops->sensors[0].modes[1].mipi_lanes       = 4u;

	/* Sensor 1: Front OmniVision OV5695 5 MP (I2C 0x36 / wr 0x6C, BGGR, 2-lane) */
	ops->sensors[1].name              = "ov5695_mipi_raw";
	ops->sensors[1].kind              = MTK_SENSOR_OV5695;
	ops->sensors[1].hakios_sensor_id  = MTK_HAKIOS_SENSOR_FRONT;
	ops->sensors[1].chip_id_expected  = MTK_OV5695_CHIP_ID;
	ops->sensors[1].chip_id_reg       = MTK_OV5695_REG_CHIP_ID_H;
	ops->sensors[1].i2c_bus           = 2u;
	ops->sensors[1].i2c_addr_7bit     = 0x36u;
	ops->sensors[1].i2c_write_id_8bit = 0x6Cu;
	ops->sensors[1].bayer_order       = MTK_HAKIOS_BAYER_BGGR;
	ops->sensors[1].is_mono           = false;
	ops->sensors[1].orientation       = 0u;
	ops->sensors[1].camsv_idx         = 1u; /* camsv01@1a051000 */
	ops->sensors[1].seninf_idx        = 1u; /* seninf1@1a041000 */
	ops->sensors[1].black_level       = MTK_OV5695_BLACK_LEVEL_10B;
	ops->sensors[1].margin            = MTK_OV5695_MARGIN;
	ops->sensors[1].min_shutter       = MTK_OV5695_MIN_SHUTTER;
	ops->sensors[1].frame_lines_max   = MTK_OV5695_MAX_FRAME_LEN;
	ops->sensors[1].gain_unity        = MTK_OV5695_GAIN_UNITY;
	ops->sensors[1].gain_max          = MTK_OV5695_GAIN_MAX;
	/* Mode 0: binned preview 1296x972 (ov5695mipi_Sensor.c:114-120) */
	ops->sensors[1].modes[0].width            = 1296u;
	ops->sensors[1].modes[0].height           = 972u;
	ops->sensors[1].modes[0].start_x          = 0u;
	ops->sensors[1].modes[0].start_y          = 0u;
	ops->sensors[1].modes[0].pclk_hz          = 45000000u;
	ops->sensors[1].modes[0].line_length      = 672u;
	ops->sensors[1].modes[0].frame_length_min = 2232u;
	ops->sensors[1].modes[0].line_ns          = 14933u;
	ops->sensors[1].modes[0].max_fps_x10      = 300u;
	ops->sensors[1].modes[0].mipi_lanes       = 2u;
	/* Mode 1: full 5MP stills 2592x1944 (ov5695mipi_Sensor.c:59-65) */
	ops->sensors[1].modes[1].width            = 2592u;
	ops->sensors[1].modes[1].height           = 1944u;
	ops->sensors[1].modes[1].start_x          = 0u;
	ops->sensors[1].modes[1].start_y          = 0u;
	ops->sensors[1].modes[1].pclk_hz          = 45000000u;
	ops->sensors[1].modes[1].line_length      = 740u;
	ops->sensors[1].modes[1].frame_length_min = 2024u;
	ops->sensors[1].modes[1].line_ns          = 16444u;
	ops->sensors[1].modes[1].max_fps_x10      = 300u;
	ops->sensors[1].modes[1].mipi_lanes       = 2u;
}

/*
 * Completeness validator modeled on redwood_mtkcam_skel.c:skel_platform_complete().
 * Refuses to start if any callback, SoC base, or sensor geometry field is missing.
 */
static inline bool
mtk_cam_ops_validate(const struct mtk_cam_ops *ops)
{
	if (ops == NULL || ops->board_name == NULL || ops->soc == MTK_SOC_UNKNOWN) {
		return false;
	}
	if (ops->smi_larb2_pa == 0ULL || ops->seninf_pa == 0ULL || ops->camsv_base_pa == 0ULL) {
		return false;
	}
	if (ops->sensor_count == 0u || ops->sensor_count > MTK_CAM_MAX_SENSORS) {
		return false;
	}
	if (ops->power_on == NULL || ops->power_off == NULL ||
	    ops->sensor_start == NULL || ops->sensor_stop == NULL ||
	    ops->rx_start == NULL || ops->rx_stop == NULL ||
	    ops->frame_done == NULL || ops->frame_release == NULL ||
	    ops->read_lines == NULL || ops->set_exposure == NULL) {
		return false;
	}
	for (uint32_t s = 0u; s < ops->sensor_count; s++) {
		const struct mtk_sensor_desc *sd = &ops->sensors[s];
		if (sd->name == NULL || sd->kind == MTK_SENSOR_NONE ||
		    sd->chip_id_expected == 0u || sd->bayer_order > 3u ||
		    sd->black_level == 0u || sd->gain_unity == 0u ||
		    sd->gain_max < sd->gain_unity || sd->camsv_idx >= MTK_CAMSV_COUNT) {
			return false;
		}
		for (uint32_t m = 0u; m < MTK_CAM_MAX_MODES; m++) {
			const struct mtk_sensor_mode *md = &sd->modes[m];
			if (md->width < 4u || md->height < 2u || (md->width & 3u) != 0u ||
			    (md->height & 1u) != 0u || md->line_ns == 0u ||
			    md->frame_length_min <= sd->margin ||
			    sd->frame_lines_max < md->frame_length_min) {
				return false;
			}
		}
	}
	return true;
}

static inline int
mtk_cam_find_sensor_by_hakios_id(const struct mtk_cam_ops *ops, uint32_t hakios_sensor_id)
{
	if (ops == NULL) {
		return -1;
	}
	for (uint32_t i = 0u; i < ops->sensor_count && i < MTK_CAM_MAX_SENSORS; i++) {
		if (ops->sensors[i].hakios_sensor_id == hakios_sensor_id) {
			return (int)i;
		}
	}
	return -1;
}

/* ============================================================================
 * 15. Flash Drivers (RT5081 & LM3644) + Mandatory <= 3000 ms Safety Watchdog
 * ============================================================================ */

enum mtk_flash_chip {
	MTK_FLASH_NONE   = 0,
	MTK_FLASH_RT5081 = 1,   /* PRO 7 (MT6757CD) */
	MTK_FLASH_LM3644 = 2    /* MX6   (MT6797) */
};

struct mtk_flash_reg_write {
	uint8_t reg;
	uint8_t val;
};

/* RT5081: uA -> torch register code [0..30], strictly clamped to channel DTB max. */
static inline uint8_t
mtk_rt5081_torch_ua_to_code(uint32_t ua, uint8_t channel)
{
	uint32_t cap = (channel == 0u) ? MTK_RT5081_PRO7_CH1_TORCH_MAX_UA
	                               : MTK_RT5081_PRO7_CH2_TORCH_MAX_UA;
	uint32_t clamped = (ua > cap) ? cap : ua;
	uint32_t code;

	if (clamped <= MTK_RT5081_TORCH_MIN_UA) {
		return 0u;
	}
	code = (clamped - MTK_RT5081_TORCH_MIN_UA) / MTK_RT5081_TORCH_STEP_UA;
	if (code > MTK_RT5081_TORCH_MAX_CODE) {
		code = MTK_RT5081_TORCH_MAX_CODE;
	}
	return (uint8_t)code;
}

/* RT5081: uA -> strobe register code [0..112], strictly clamped to channel DTB max. */
static inline uint8_t
mtk_rt5081_strobe_ua_to_code(uint32_t ua, uint8_t channel)
{
	uint32_t cap = (channel == 0u) ? MTK_RT5081_PRO7_CH1_STRB_MAX_UA
	                               : MTK_RT5081_PRO7_CH2_STRB_MAX_UA;
	uint32_t clamped = (ua > cap) ? cap : ua;
	uint32_t code;

	if (clamped <= MTK_RT5081_STROBE_MIN_UA) {
		return 0u;
	}
	code = (clamped - MTK_RT5081_STROBE_MIN_UA) / MTK_RT5081_STROBE_STEP_UA;
	if (code > MTK_RT5081_STROBE_MAX_CODE) {
		code = MTK_RT5081_STROBE_MAX_CODE;
	}
	return (uint8_t)code;
}

/* RT5081: strobe timeout ms -> code [0..74] (64 + code*32 ms, max 2432 ms <= 3000 ms). */
static inline uint8_t
mtk_rt5081_strobe_timeout_code(uint32_t timeout_ms)
{
	uint32_t ms = timeout_ms;
	uint32_t code;

	if (ms > MTK_RT5081_STRB_TO_MAX_MS) {
		ms = MTK_RT5081_STRB_TO_MAX_MS;
	}
	if (ms <= MTK_RT5081_STRB_TO_MIN_MS) {
		return 0u;
	}
	code = (ms - MTK_RT5081_STRB_TO_MIN_MS) / MTK_RT5081_STRB_TO_STEP_MS;
	if (code > MTK_RT5081_STRB_TO_MAX_CODE) {
		code = MTK_RT5081_STRB_TO_MAX_CODE;
	}
	return (uint8_t)code;
}

/* Build RT5081 I2C write sequence for torch level (0..1000 thousandths of safe torch current). */
static inline size_t
mtk_rt5081_build_torch_seq(uint32_t level_per_mille, bool dual_ch,
                           struct mtk_flash_reg_write *out, size_t cap)
{
	uint32_t lvl = (level_per_mille > 1000u) ? 1000u : level_per_mille;

	if (out == NULL || cap < 4u) {
		return 0u;
	}
	if (lvl == 0u) {
		/* Turn OFF: clear FLEDEN CS1/CS2/TORCH/STROBE */
		out[0].reg = MTK_RT5081_REG_FLEDEN;
		out[0].val = 0x00u;
		return 1u;
	}
	uint32_t ua1 = (MTK_RT5081_PRO7_CH1_TORCH_MAX_UA * lvl) / 1000u;
	uint32_t ua2 = (MTK_RT5081_PRO7_CH2_TORCH_MAX_UA * lvl) / 1000u;
	uint8_t code1 = mtk_rt5081_torch_ua_to_code(ua1, 0u);
	uint8_t code2 = mtk_rt5081_torch_ua_to_code(ua2, 1u);
	uint8_t en = (uint8_t)(MTK_RT5081_FLEDEN_TORCH_EN | MTK_RT5081_FLEDEN_CS1 |
	                       (dual_ch ? MTK_RT5081_FLEDEN_CS2 : 0u));

	/* Ensure hardware strobe timeout stays capped <= 2432 ms too */
	out[0].reg = MTK_RT5081_REG_FLEDSTRBCTRL;
	out[0].val = mtk_rt5081_strobe_timeout_code(1200u);
	out[1].reg = MTK_RT5081_REG_FLED1TORCTRL;
	out[1].val = code1;
	out[2].reg = MTK_RT5081_REG_FLED2TORCTRL;
	out[2].val = dual_ch ? code2 : 0u;
	out[3].reg = MTK_RT5081_REG_FLEDEN;
	out[3].val = en;
	return 4u;
}

/* LM3644: verified 6-step torch table (leds_strobe.c:111 -> 23..140 mA). */
static inline uint8_t
mtk_lm3644_torch_code_for_level(uint32_t level_per_mille)
{
	static const uint8_t torch_duty[MTK_LM3644_TORCH_STEPS] = {
		0x10u, 0x20u, 0x31u, 0x42u, 0x52u, 0x63u
	};
	uint32_t lvl = (level_per_mille > 1000u) ? 1000u : level_per_mille;
	uint32_t idx;

	if (lvl == 0u) {
		return 0u;
	}
	idx = ((lvl - 1u) * MTK_LM3644_TORCH_STEPS) / 1000u;
	if (idx >= MTK_LM3644_TORCH_STEPS) {
		idx = MTK_LM3644_TORCH_STEPS - 1u;
	}
	return torch_duty[idx];
}

/* LM3644: verified 39-step flash table (leds_strobe.c:115 -> 23..996 mA). */
static inline uint8_t
mtk_lm3644_flash_code_for_index(uint32_t idx)
{
	static const uint8_t flash_duty[MTK_LM3644_FLASH_STEPS] = {
		0x01u, 0x03u, 0x05u, 0x07u, 0x09u, 0x0Bu, 0x0Du, 0x0Fu, 0x11u, 0x13u,
		0x15u, 0x17u, 0x19u, 0x1Bu, 0x1Du, 0x1Fu, 0x21u, 0x23u, 0x25u, 0x27u,
		0x29u, 0x2Bu, 0x2Du, 0x2Fu, 0x31u, 0x33u, 0x35u, 0x37u, 0x39u, 0x3Bu,
		0x3Du, 0x40u, 0x43u, 0x46u, 0x49u, 0x4Cu, 0x4Fu, 0x52u, 0x54u
	};
	if (idx >= MTK_LM3644_FLASH_STEPS) {
		idx = MTK_LM3644_FLASH_STEPS - 1u;
	}
	return flash_duty[idx];
}

/*
 * LM3644 3-register init/torch sequence (plus LED2 BR when dual-channel):
 *   1. REG_FLASH_TOUT (0x08) = 0x0F (hardware safety timeout)
 *   2. REG_TORCH_LED1_BR (0x05) = code (bit 7 cleared so LED2 is independent!)
 *      [and REG_TORCH_LED2_BR (0x06) = code when dual_ch]
 *   3. REG_ENABLE (0x01) = 0x09 (LED1 torch) or 0x0B (both torch); 0x00 when OFF.
 */
static inline size_t
mtk_lm3644_build_torch_seq(uint32_t level_per_mille, bool dual_ch,
                           struct mtk_flash_reg_write *out, size_t cap)
{
	uint32_t lvl = (level_per_mille > 1000u) ? 1000u : level_per_mille;

	if (out == NULL || cap < 4u) {
		return 0u;
	}
	if (lvl == 0u) {
		out[0].reg = MTK_LM3644_REG_ENABLE;
		out[0].val = MTK_LM3644_EN_OFF;
		return 1u;
	}
	uint8_t code = (uint8_t)(mtk_lm3644_torch_code_for_level(lvl) & ~MTK_LM3644_BR_OVERRIDE_BIT);

	out[0].reg = MTK_LM3644_REG_FLASH_TOUT;
	out[0].val = MTK_LM3644_FLASH_TOUT_INIT;
	out[1].reg = MTK_LM3644_REG_TORCH_LED1_BR;
	out[1].val = code;
	if (dual_ch) {
		out[2].reg = MTK_LM3644_REG_TORCH_LED2_BR;
		out[2].val = code;
		out[3].reg = MTK_LM3644_REG_ENABLE;
		out[3].val = MTK_LM3644_EN_TORCH_BOTH;
		return 4u;
	}
	out[2].reg = MTK_LM3644_REG_ENABLE;
	out[2].val = MTK_LM3644_EN_TORCH_LED1;
	return 3u;
}

/*
 * Mandatory torch safety watchdog state machine (shared by RT5081 and LM3644).
 * Enforces:
 *   - meizu_torch=0 blocks ALL turn-on attempts.
 *   - Any turn-on request is strictly capped to <= MTK_TORCH_HARD_TIMEOUT_MS (3000 ms).
 *   - HAKIOS_TORCH_SYNC requests are capped to <= MTK_TORCH_SYNC_MAX_HOLD_MS (2000 ms).
 *   - Fault latch blocks further turn-on until reset, while OFF always succeeds.
 */
struct mtk_torch_watchdog {
	enum mtk_flash_chip chip;
	bool                boot_enabled;       /* true iff meizu_torch=1 */
	bool                lit;
	bool                fault_latched;
	uint32_t            level_per_mille;    /* 0..1000 */
	uint64_t            lit_since_ms;
	uint32_t            hold_ms;            /* always <= MTK_TORCH_HARD_TIMEOUT_MS */
	uint32_t            auto_off_count;
};

static inline void
mtk_torch_wd_init(struct mtk_torch_watchdog *wd, enum mtk_flash_chip chip,
                  uint32_t boot_arg_meizu_torch)
{
	if (wd == NULL) {
		return;
	}
	wd->chip            = chip;
	wd->boot_enabled    = mtk_meizu_torch_is_enabled(boot_arg_meizu_torch);
	wd->lit             = false;
	wd->fault_latched   = false;
	wd->level_per_mille = 0u;
	wd->lit_since_ms    = 0ULL;
	wd->hold_ms         = 0u;
	wd->auto_off_count  = 0u;
}

/*
 * Request torch level (0..1000) with hold_ms (0 -> default hard cap).
 * Returns true if request accepted and hardware state should be updated; false if rejected
 * (boot_enabled==false, chip==NONE, or fault_latched on non-zero request).
 */
static inline bool
mtk_torch_wd_request(struct mtk_torch_watchdog *wd, uint32_t level_per_mille,
                     uint32_t requested_hold_ms, bool is_movie_sync, uint64_t now_ms)
{
	uint32_t max_hold;
	uint32_t eff_hold;

	if (wd == NULL || wd->chip == MTK_FLASH_NONE) {
		return false;
	}
	if (level_per_mille == 0u) {
		wd->lit             = false;
		wd->level_per_mille = 0u;
		wd->hold_ms         = 0u;
		return true;
	}
	if (!wd->boot_enabled || wd->fault_latched) {
		return false;
	}
	max_hold = is_movie_sync ? MTK_TORCH_SYNC_MAX_HOLD_MS : MTK_TORCH_HARD_TIMEOUT_MS;
	if (max_hold > MTK_TORCH_HARD_TIMEOUT_MS) {
		max_hold = MTK_TORCH_HARD_TIMEOUT_MS;
	}
	eff_hold = (requested_hold_ms == 0u || requested_hold_ms > max_hold) ? max_hold : requested_hold_ms;

	wd->lit             = true;
	wd->level_per_mille = (level_per_mille > 1000u) ? 1000u : level_per_mille;
	wd->lit_since_ms    = now_ms;
	wd->hold_ms         = eff_hold;
	return true;
}

/*
 * Periodic watchdog tick. Returns true if hard timeout expired and caller MUST turn LED OFF now!
 */
static inline bool
mtk_torch_wd_tick(struct mtk_torch_watchdog *wd, uint64_t now_ms)
{
	uint64_t elapsed;

	if (wd == NULL || !wd->lit) {
		return false;
	}
	elapsed = now_ms - wd->lit_since_ms;
	if (elapsed >= (uint64_t)wd->hold_ms || elapsed >= (uint64_t)MTK_TORCH_HARD_TIMEOUT_MS) {
		wd->lit             = false;
		wd->level_per_mille = 0u;
		wd->hold_ms         = 0u;
		wd->auto_off_count++;
		return true;
	}
	return false;
}

static inline void
mtk_torch_wd_latch_fault(struct mtk_torch_watchdog *wd)
{
	if (wd == NULL) {
		return;
	}
	wd->lit             = false;
	wd->level_per_mille = 0u;
	wd->hold_ms         = 0u;
	wd->fault_latched   = true;
}

#endif /* MTK_MEIZU_CAM_LOGIC_H */

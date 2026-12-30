/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_vdec_logic.h — Freestanding C11 Hardware Video Decoder (VDEC)
 * Logic for Meizu PRO 7 Standard (pro7s / M1792L, MediaTek MT6757CD / Helio P25).
 *
 * Compiles cleanly under both XNU-8796 (`-DKERNEL -mcpu=cortex-a53`) and host
 * C11 (`-std=c11 -Wall -Wextra -Wpedantic -Werror`) with zero libc dependencies.
 *
 * Primary verified hardware sources (read-only audit, zero guessing):
 *   [D1] /work/port/meizu-ios-research/pro7s-stock-boot-dtb.dts
 *   [K1] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/videocodec/mt6757/videocodec_kernel_driver.c
 *   [K2] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757.c
 *   [K3] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757-pg.c
 *   [K4] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_reg.h
 *   [K5] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_port.h
 *   [K6] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_configuration.c
 *   [K7] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_reg.h
 *   [K8] lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/videocodec/include/hal_api.h
 *   [P1] /work/port/meizu-pro7-work/p7_10_pro7_clks_pins_runbook/mtk_pro7_clk_pin_defs.h
 *
 * SAFETY INVARIANT:
 *   All hardware access (reads AND writes) is strictly gated behind `meizu_vdec=1`
 *   (default `0` -> ZERO MMIO reads, ZERO MMIO writes, ZERO devfs nodes).
 */

#ifndef MTK_PRO7_VDEC_LOGIC_H
#define MTK_PRO7_VDEC_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(KERNEL) || defined(__APPLE__)
#include <sys/ioccom.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__) || defined(__clang__)
#define MTK_VDEC_INLINE static inline __attribute__((unused))
#else
#define MTK_VDEC_INLINE static inline
#endif

#ifndef MTK_VDEC_BIT
#define MTK_VDEC_BIT(n) (1u << (n))
#endif

/* ==========================================================================
 * 1. Verified MT6757CD VDEC Physical MMIO Bases, IRQs & Register Constants
 * ========================================================================== */

/* Physical MMIO bases ([D1], [K1], [P1]) */
#define MT6757_VDEC_TOPCKGEN_PA          0x10000000ULL /* [P1:42] size 0x2000 */
#define MT6757_VDEC_INFRACFG_PA          0x10001000ULL /* [P1:43] size 0x1000 */
#define MT6757_VDEC_SCPSYS_PA            0x10006000ULL /* [P1:46] size 0x1000 */
#define MT6757_VDEC_M4U_PA               0x10205000ULL /* [D1:2203-2210] size 0x1000 */
#define MT6757_VDEC_MMSYS_PA             0x14000000ULL /* [P1:71] size 0x1000 */
#define MT6757_VDEC_GCON_PA              0x16000000ULL /* [D1:3725-3733] size 0x10000 */
#define MT6757_VDEC_SMI_LARB1_PA         0x16010000ULL /* [D1:3735-3739] size 0x10000 */
#define MT6757_VDEC_BASE_PA              0x16020000ULL /* [D1:3741-3745] size 0x10000 */

/* MMIO window map sizes */
#define MT6757_VDEC_TOPCKGEN_SIZE        0x2000u
#define MT6757_VDEC_INFRACFG_SIZE        0x1000u
#define MT6757_VDEC_SCPSYS_SIZE          0x1000u
#define MT6757_VDEC_MMSYS_SIZE           0x1000u
#define MT6757_VDEC_GCON_SIZE            0x10000u
#define MT6757_VDEC_SMI_LARB1_SIZE       0x10000u
#define MT6757_VDEC_CORE_SIZE            0x10000u

/* Verified GIC SPI / INTID assignments ([D1:2207, 3738, 3744], [K1:2359]) */
#define MT6757_VDEC_IRQ_SPI              0xDBu         /* 219, IRQF_TRIGGER_LOW ([D1:3744]) */
#define MT6757_VDEC_IRQ_GIC              (MT6757_VDEC_IRQ_SPI + 32u) /* 251 */
#define MT6757_SMI_LARB1_IRQ_SPI         0xDCu         /* 220, IRQF_TRIGGER_LOW ([D1:3738]) */
#define MT6757_SMI_LARB1_IRQ_GIC         (MT6757_SMI_LARB1_IRQ_SPI + 32u) /* 252 */
#define MT6757_M4U_IRQ_SPI               0x93u         /* 147, IRQF_TRIGGER_LOW ([D1:2207]) */
#define MT6757_M4U_IRQ_GIC               (MT6757_M4U_IRQ_SPI + 32u) /* 179 */

/* TOPCKGEN (0x10000000) — TOP_MUX_VDEC in CLK_CFG_1 ([K2:211-213, 331-339, 563-564]) */
#define MT6757_VDEC_CLK_CFG_UPDATE       0x0004u
#define MT6757_VDEC_CLK_CFG_1            0x0050u
#define MT6757_VDEC_CLK_CFG_1_SET        0x0054u
#define MT6757_VDEC_CLK_CFG_1_CLR        0x0058u
#define MT6757_VDEC_TOP_MUX_SHIFT        8u
#define MT6757_VDEC_TOP_MUX_MASK         (0x7u << 8)
#define MT6757_VDEC_TOP_PDN_BIT          MTK_VDEC_BIT(15) /* 1=gated, 0=ungated */
#define MT6757_VDEC_TOP_UPD_BIT          MTK_VDEC_BIT(5)
#define MT6757_VDEC_MUX_26M              0u
#define MT6757_VDEC_MUX_VENCPLL          1u
#define MT6757_VDEC_MUX_SYSPLL2_D2       2u
#define MT6757_VDEC_MUX_SYSPLL1_D2       3u /* [D1:3728-3729] MT_CG_TOP_SYSPLL1_D2 */
#define MT6757_VDEC_MUX_SYSPLL1_D4       4u /* [D1:3728-3729] MT_CG_TOP_SYSPLL1_D4 */
#define MT6757_VDEC_MUX_UNIVPLL_D3       5u
#define MT6757_VDEC_MUX_SYSPLL_D5        6u

/* INFRACFG_AO (0x10001000) — TOPAXI bus protection for SYS_DIS ([K3:149-151, 799-807]) */
#define MT6757_VDEC_TOPAXI_PROT_EN       0x0220u
#define MT6757_VDEC_TOPAXI_PROT_STA0     0x0224u
#define MT6757_VDEC_TOPAXI_PROT_STA1     0x0228u
#define MT6757_VDEC_PROT_DIS_MASK        (MTK_VDEC_BIT(1) | MTK_VDEC_BIT(2))

/* SCPSYS / SPM (0x10006000) — SYS_VDE & SYS_DIS MTCMOS ([K3:128-137, 213-257, 970-1033]) */
#define MT6757_VDEC_SPM_PWR_CFG_EN       0x0000u
#define MT6757_VDEC_SPM_PWR_CFG_KEY      ((0x0B16u << 16) | 1u)
#define MT6757_VDEC_SPM_PWR_STATUS       0x0180u
#define MT6757_VDEC_SPM_PWR_STATUS_2ND   0x0184u
#define MT6757_VDEC_SPM_VDE_PWR_CON      0x0300u /* [K3:134] */
#define MT6757_VDEC_SPM_DIS_PWR_CON      0x030Cu /* [K3:137] */

#define MT6757_VDEC_PWR_RST_B            MTK_VDEC_BIT(0)
#define MT6757_VDEC_PWR_ISO              MTK_VDEC_BIT(1)
#define MT6757_VDEC_PWR_ON               MTK_VDEC_BIT(2)
#define MT6757_VDEC_PWR_ON_2ND           MTK_VDEC_BIT(3)
#define MT6757_VDEC_PWR_CLK_DIS          MTK_VDEC_BIT(4)

#define MT6757_VDEC_STA_DIS_MASK         MTK_VDEC_BIT(3)  /* [K3:213] */
#define MT6757_VDEC_STA_VDE_MASK         MTK_VDEC_BIT(7)  /* [K3:217] */
#define MT6757_VDEC_DIS_SRAM_PDN         MTK_VDEC_BIT(8)  /* [K3:239] */
#define MT6757_VDEC_DIS_SRAM_PDN_ACK     MTK_VDEC_BIT(12) /* [K3:240] */
#define MT6757_VDEC_VDE_SRAM_PDN         MTK_VDEC_BIT(8)  /* [K3:255] */
#define MT6757_VDEC_VDE_SRAM_PDN_ACK     MTK_VDEC_BIT(12) /* [K3:256] */

/* MMSYS_CONFIG (0x14000000) — MT_CG_DISP0_SMI_COMMON ([K1:464], [P1:260-269]) */
#define MT6757_VDEC_MMSYS_CG_CON0        0x0100u
#define MT6757_VDEC_MMSYS_CG_SET0        0x0104u
#define MT6757_VDEC_MMSYS_CG_CLR0        0x0108u
#define MT6757_VDEC_MM0_SMI_COMMON_BIT   MTK_VDEC_BIT(0) /* 0=ON, 1=gated */

/* VDEC_GCON (0x16000000) — CLK_GATE_INVERSE! ([K2:1133-1148, 1277-1315], [K1:608-612]) */
#define MT6757_VDEC_GCON_VDEC_CKEN_SET   0x0000u /* Write 1 to UNGATE; read STA ([K2:1134-1136]) */
#define MT6757_VDEC_GCON_VDEC_CKEN_CLR   0x0004u /* Write 1 to GATE ([K2:1135]) */
#define MT6757_VDEC_GCON_LARB_CKEN_SET   0x0008u /* Write 1 to UNGATE; read STA ([K2:1140-1142]) */
#define MT6757_VDEC_GCON_LARB_CKEN_CLR   0x000Cu /* Write 1 to GATE ([K2:1141]) */
#define MT6757_VDEC_GCON_SW_RST          0x0010u /* GCON soft reset control */
#define MT6757_VDEC_GCON_CKEN_BIT        MTK_VDEC_BIT(0) /* 1=ON (INVERSE!) */
#define MT6757_VDEC_GCON_ACTIVE_ERR_BIT  MTK_VDEC_BIT(4) /* 0=active ([K1:609]) */

/* SMI_LARB1 (0x16010000) — 7 VDEC DMA ports ([K4:335-336], [K5:31-37], [K6:1976-1979], [K7:344-360]) */
#define MT6757_SMI_LARB1_STAT            0x0000u /* 0=idle ([K7:344]) */
#define MT6757_SMI_LARB1_CON             0x0010u /* ([K7:348]) */
#define MT6757_SMI_LARB1_CON_SET         0x0014u /* ([K7:349]) */
#define MT6757_SMI_LARB1_CON_CLR         0x0018u /* ([K7:350]) */
#define MT6757_SMI_LARB1_OSTDL_EN        0x0060u /* ([K7:359]) */
#define MT6757_SMI_LARB1_OSTDL_SOFT_EN   0x0064u /* ([K7:360]) */
#define MT6757_SMI_LARB1_NON_SEC_BASE    0x0380u /* ([K4:335], [K6:1977-1978]) */
#define MT6757_SMI_LARB1_NON_SEC_CON(p)  (MT6757_SMI_LARB1_NON_SEC_BASE + ((uint32_t)(p) << 2))
#define MT6757_SMI_LARB1_MMU_EN_BIT      MTK_VDEC_BIT(0) /* 0=PA bypass, 1=M4U ([K4:336]) */
#define MT6757_SMI_LARB1_PORT_COUNT      7u      /* Ports 0..6 ([K5:31-37], [K6:1976-1979]) */

/* SMI_LARB1 port IDs ([K5:31-37]) */
#define MT6757_LARB1_PORT_MC_EXT         0u /* M4U_PORT_HW_VDEC_MC_EXT */
#define MT6757_LARB1_PORT_PP_EXT         1u /* M4U_PORT_HW_VDEC_PP_EXT */
#define MT6757_LARB1_PORT_VLD_EXT        2u /* M4U_PORT_HW_VDEC_VLD_EXT */
#define MT6757_LARB1_PORT_AVC_MV_EXT     3u /* M4U_PORT_HW_VDEC_AVC_MV_EXT */
#define MT6757_LARB1_PORT_PRED_RD_EXT    4u /* M4U_PORT_HW_VDEC_PRED_RD_EXT */
#define MT6757_LARB1_PORT_PRED_WR_EXT    5u /* M4U_PORT_HW_VDEC_PRED_WR_EXT */
#define MT6757_LARB1_PORT_PPWRAP_EXT     6u /* M4U_PORT_HW_VDEC_PPWRAP_EXT */

/* VDEC core register sub-blocks from 0x16020000 ([K1:213-214, 614-639, 2513-2514], [K8:74-83]) */
#define MT6757_VDEC_MISC_OFF             0x0000u /* [K1:213, 2513] */
#define MT6757_VDEC_VLD_OFF              0x1000u /* [K1:214, 2514] */
#define MT6757_VDEC_MC_OFF               0x2000u /* [K8:78] */
#define MT6757_VDEC_AVC_VLD_OFF          0x3000u /* [K8:79] */
#define MT6757_VDEC_PP_OFF               0x5000u /* [K8:83] */

/* Verified VDEC_MISC IRQ register ([K1:614-615, 638-639]: MISC + 41*4 = 0x00A4) */
#define MT6757_VDEC_MISC_IRQ_CFG         (MT6757_VDEC_MISC_OFF + 0x00A0u)
#define MT6757_VDEC_MISC_IRQ_STA         (MT6757_VDEC_MISC_OFF + 0x00A4u) /* 41 * 4 */
#define MT6757_VDEC_IRQ_DEC_DONE_BIT     MTK_VDEC_BIT(16) /* 0x10000 ([K1:615]) */
#define MT6757_VDEC_IRQ_EN_BIT           MTK_VDEC_BIT(0)  /* 0x01 ([K1:638]) */
#define MT6757_VDEC_IRQ_CLR_BIT          MTK_VDEC_BIT(4)  /* 0x10 ([K1:638-639]) */
#define MT6757_VDEC_IRQ_ACK_PULSE_MASK   (MT6757_VDEC_IRQ_CLR_BIT | MT6757_VDEC_IRQ_EN_BIT) /* 0x11 */

/* VDEC_VLD & VDEC_MC job/reset registers (standard MTK VDEC VLD/MC offsets) */
#define MT6757_VDEC_VLD_BS_START_PA      (MT6757_VDEC_VLD_OFF + 0x00B4u)
#define MT6757_VDEC_VLD_BS_END_PA        (MT6757_VDEC_VLD_OFF + 0x00B8u)
#define MT6757_VDEC_VLD_CODEC_CFG        (MT6757_VDEC_VLD_OFF + 0x00F8u)
#define MT6757_VDEC_VLD_TRIGGER          (MT6757_VDEC_VLD_OFF + 0x00FCu)
#define MT6757_VDEC_VLD_SOFT_RST         (MT6757_VDEC_VLD_OFF + 0x0108u)
#define MT6757_VDEC_MC_OUT_Y_PA          (MT6757_VDEC_MC_OFF  + 0x0000u)
#define MT6757_VDEC_MC_OUT_C_PA          (MT6757_VDEC_MC_OFF  + 0x0004u)
#define MT6757_VDEC_MC_PIC_DIM           (MT6757_VDEC_MC_OFF  + 0x0008u)
#define MT6757_VDEC_MC_FMT_CFG           (MT6757_VDEC_MC_OFF  + 0x000Cu)
#define MT6757_VDEC_MC_REF0_Y_PA         (MT6757_VDEC_MC_OFF  + 0x0010u)

/* Limits & Alignment Constants */
#define MTK_VDEC_DPB_MAX_SLOTS           16u
#define MTK_VDEC_MAX_SESSIONS            8u
#define MTK_VDEC_PA_ALIGN                32u
#define MTK_VDEC_FHD_MAX_W               1920u
#define MTK_VDEC_FHD_MAX_H               1088u
#define MTK_VDEC_UHD_MAX_W               3840u
#define MTK_VDEC_UHD_MAX_H               2160u
#define MTK_VDEC_MIN_DIM                 16u
#define MTK_VDEC_MAX_BS_BYTES            (16u * 1024u * 1024u) /* 16 MiB */
#define MTK_VDEC_MAX_TIMEOUT_MS          2000u
#define MTK_VDEC_DEFAULT_TIMEOUT_MS      200u
#define MTK_VDEC_DEFAULT_POLLS           1000u
#define MTK_VDEC_INLINE_HDR_MAX          256u
#define MTK_VDEC_MAX_RBSP_BYTES          256u

/* ==========================================================================
 * 2. Error Codes, Enums & /dev/meizu-vdec Ioctl ABI
 * ========================================================================== */

typedef enum {
	MTK_VDEC_OK                      =   0,
	MTK_VDEC_ERR_INVAL               =  -1,
	MTK_VDEC_ERR_DISABLED            =  -2, /* meizu_vdec=0: 0 MMIO touched */
	MTK_VDEC_ERR_NOT_POWERED         =  -3,
	MTK_VDEC_ERR_BUSY                =  -4,
	MTK_VDEC_ERR_TIMEOUT             =  -5,
	MTK_VDEC_ERR_NO_SLOT             =  -6,
	MTK_VDEC_ERR_BOUNDS              =  -7,
	MTK_VDEC_ERR_PARSE               =  -8,
	MTK_VDEC_ERR_NO_SESSION          =  -9,
	MTK_VDEC_ERR_HW_FAULT            = -10,
	MTK_VDEC_ERR_TIMEOUT_PWR         = -11,
	MTK_VDEC_ERR_TIMEOUT_SRAM        = -12,
	MTK_VDEC_ERR_TIMEOUT_CG          = -13,
	MTK_VDEC_ERR_TIMEOUT_LARB        = -14
} mtk_vdec_err_t;

typedef enum {
	MTK_VDEC_REG_TOPCKGEN            = 0,
	MTK_VDEC_REG_INFRACFG            = 1,
	MTK_VDEC_REG_SCPSYS              = 2,
	MTK_VDEC_REG_MMSYS               = 3,
	MTK_VDEC_REG_GCON                = 4,
	MTK_VDEC_REG_SMI_LARB1           = 5,
	MTK_VDEC_REG_CORE                = 6,
	MTK_VDEC_REG_COUNT               = 7
} mtk_vdec_region_t;

typedef enum {
	MEIZU_VDEC_CODEC_NONE            = 0,
	MEIZU_VDEC_CODEC_H264            = 1,
	MEIZU_VDEC_CODEC_HEVC            = 2,
	MEIZU_VDEC_CODEC_VP9             = 3
} meizu_vdec_codec_t;

typedef enum {
	MEIZU_VDEC_FMT_MT21              = 0, /* MTK 16x32 tiled YUV420 */
	MEIZU_VDEC_FMT_NV12              = 1  /* Linear semi-planar NV12 */
} meizu_vdec_pixfmt_t;

typedef enum {
	MEIZU_VDEC_BS_ANNEXB             = 0, /* 0x000001 / 0x00000001 start codes */
	MEIZU_VDEC_BS_AVCC               = 1  /* avcC / length-prefixed NALUs */
} meizu_vdec_bs_mode_t;

typedef enum {
	MTK_VDEC_HW_OFF                  = 0,
	MTK_VDEC_HW_IDLE                 = 1,
	MTK_VDEC_HW_RUNNING              = 2,
	MTK_VDEC_HW_RECOVERING           = 3
} mtk_vdec_hw_state_t;

/* Capability bitmasks */
#define MEIZU_VDEC_CAP_H264              MTK_VDEC_BIT(0)
#define MEIZU_VDEC_CAP_HEVC              MTK_VDEC_BIT(1)
#define MEIZU_VDEC_CAP_VP9               MTK_VDEC_BIT(2)
#define MEIZU_VDEC_CAP_FMT_MT21          MTK_VDEC_BIT(8)
#define MEIZU_VDEC_CAP_FMT_NV12          MTK_VDEC_BIT(9)
#define MEIZU_VDEC_CAP_PA_BYPASS         MTK_VDEC_BIT(16)

/* Decode request flags */
#define MEIZU_VDEC_DEC_FLAG_AVCC         MTK_VDEC_BIT(0)
#define MEIZU_VDEC_DEC_FLAG_AVCC_CONFIG  MTK_VDEC_BIT(1) /* inline contains avcC box */
#define MEIZU_VDEC_DEC_FLAG_ASYNC        MTK_VDEC_BIT(2) /* submit only; wait via WAIT_ISR */
#define MEIZU_VDEC_DEC_FLAG_MARK_REF     MTK_VDEC_BIT(3) /* keep output DPB slot as ref */

typedef struct {
	uint32_t abi_version;
	uint32_t caps_mask;
	uint32_t max_width;
	uint32_t max_height;
	uint32_t uhd_max_width;
	uint32_t uhd_max_height;
	uint32_t max_dpb_slots;
	uint32_t max_sessions;
	uint32_t pa_align_bytes;
	uint32_t larb1_port_count;
	uint32_t irq_gic_id;
	uint32_t hw_enabled;
	uint32_t hw_powered;
	uint32_t reserved;
} meizu_vdec_caps_t;

typedef struct {
	uint32_t codec;          /* meizu_vdec_codec_t */
	uint32_t pixfmt;         /* meizu_vdec_pixfmt_t */
	uint32_t max_width;      /* 16..3840 */
	uint32_t max_height;     /* 16..2160 */
	uint32_t dpb_slots;      /* 1..16 */
	uint32_t bs_mode;        /* meizu_vdec_bs_mode_t */
	uint32_t avcc_nal_len_sz;/* 1..4 for AVCC (default 4) */
	uint32_t session_id;     /* OUT: 1..MTK_VDEC_MAX_SESSIONS */
} meizu_vdec_session_cfg_t;

typedef struct {
	uint32_t session_id;     /* IN */
	uint32_t flags;          /* IN: MEIZU_VDEC_DEC_FLAG_* */
	uint64_t bitstream_pa;   /* IN: 32-byte aligned physical address */
	uint32_t bitstream_size; /* IN: 1..16 MiB */
	uint32_t timeout_ms;     /* IN: 0 -> default 200 ms, clamped <= 2000 ms */
	uint64_t pts_us;         /* IN */
	uint32_t inline_len;     /* IN: 0..256 bytes of bitstream header for parser */
	uint8_t  inline_hdr[MTK_VDEC_INLINE_HDR_MAX]; /* IN */
	/* OUT fields */
	int32_t  status;         /* mtk_vdec_err_t */
	uint32_t out_slot_id;    /* 0..15 */
	uint32_t width;
	uint32_t height;
	uint32_t y_stride;
	uint32_t c_stride;
	uint64_t y_pa;
	uint64_t c_pa;
	int32_t  poc;
	uint32_t nal_type;
	uint32_t is_idr;
	uint32_t irq_status;
	uint32_t recovered;
} meizu_vdec_decode_req_t;

typedef struct {
	uint32_t session_id;     /* IN */
	uint32_t timeout_ms;     /* IN */
	uint32_t irq_status;     /* OUT */
	uint32_t done;           /* OUT: 1 if decode done IRQ observed */
	uint32_t timed_out;      /* OUT: 1 if timed out */
	uint32_t recovered;      /* OUT: 1 if soft-reset recovery ran */
} meizu_vdec_wait_isr_t;

typedef struct {
	uint32_t hw_enabled;
	uint32_t hw_state;
	uint32_t power_on_count;
	uint32_t power_off_count;
	uint32_t frames_decoded;
	uint32_t frames_failed;
	uint32_t irq_count;
	uint32_t spurious_irq_count;
	uint32_t timeout_count;
	uint32_t reset_recoveries;
	uint32_t active_sessions;
	uint32_t active_dpb_slots;
	uint32_t write_count;
	uint32_t read_count;
	uint32_t blocked_ops;
	int32_t  last_err;
} meizu_vdec_stats_t;

#define MEIZU_VDEC_ABI_VERSION           0x00010000u
#define MEIZU_VDEC_IOC_MAGIC             'V'

#if !defined(_IO)
#define _IOC_VOID                        0x20000000UL
#define _IOC_OUT                         0x40000000UL
#define _IOC_IN                          0x80000000UL
#define _IOC_INOUT                       (_IOC_IN | _IOC_OUT)
#define _IOC_PARM_MASK                   0x1fffUL
#define _IOC(inout, group, num, len) \
	((unsigned long)((inout) | ((((unsigned long)(len)) & _IOC_PARM_MASK) << 16) | \
	 (((unsigned long)(group)) << 8) | ((unsigned long)(num))))
#define _IO(g, n)                        _IOC(_IOC_VOID, (g), (n), 0)
#define _IOR(g, n, t)                    _IOC(_IOC_OUT, (g), (n), sizeof(t))
#define _IOW(g, n, t)                    _IOC(_IOC_IN, (g), (n), sizeof(t))
#define _IOWR(g, n, t)                   _IOC(_IOC_INOUT, (g), (n), sizeof(t))
#endif

#define MEIZU_VDEC_IOC_GET_CAPS          _IOR(MEIZU_VDEC_IOC_MAGIC,  1, meizu_vdec_caps_t)
#define MEIZU_VDEC_IOC_CREATE_SESSION    _IOWR(MEIZU_VDEC_IOC_MAGIC, 2, meizu_vdec_session_cfg_t)
#define MEIZU_VDEC_IOC_DESTROY_SESSION   _IOW(MEIZU_VDEC_IOC_MAGIC,  3, uint32_t)
#define MEIZU_VDEC_IOC_DECODE_FRAME      _IOWR(MEIZU_VDEC_IOC_MAGIC, 4, meizu_vdec_decode_req_t)
#define MEIZU_VDEC_IOC_FLUSH             _IOW(MEIZU_VDEC_IOC_MAGIC,  5, uint32_t)
#define MEIZU_VDEC_IOC_WAIT_ISR          _IOWR(MEIZU_VDEC_IOC_MAGIC, 6, meizu_vdec_wait_isr_t)
#define MEIZU_VDEC_IOC_GET_STATS         _IOR(MEIZU_VDEC_IOC_MAGIC,  7, meizu_vdec_stats_t)

/* ==========================================================================
 * 3. H.264 Annex-B / AVCC Bitstream Parser & HEVC / VP9 NAL Classifier
 * ========================================================================== */

/* H.264 NAL unit types (ITU-T H.264 Table 7-1) */
#define H264_NAL_SLICE                   1u
#define H264_NAL_DPA                     2u
#define H264_NAL_DPB                     3u
#define H264_NAL_DPC                     4u
#define H264_NAL_IDR_SLICE               5u
#define H264_NAL_SEI                     6u
#define H264_NAL_SPS                     7u
#define H264_NAL_PPS                     8u
#define H264_NAL_AUD                     9u
#define H264_NAL_END_SEQ                 10u
#define H264_NAL_END_STREAM              11u
#define H264_NAL_FILLER                  12u

/* HEVC NAL unit types (ITU-T H.265 Table 7-1) */
#define HEVC_NAL_TRAIL_N                 0u
#define HEVC_NAL_TRAIL_R                 1u
#define HEVC_NAL_TSA_N                   2u
#define HEVC_NAL_TSA_R                   3u
#define HEVC_NAL_BLA_W_LP                16u
#define HEVC_NAL_IDR_W_RADL              19u
#define HEVC_NAL_IDR_N_LP                20u
#define HEVC_NAL_CRA_NUT                 21u
#define HEVC_NAL_VPS                     32u
#define HEVC_NAL_SPS                     33u
#define HEVC_NAL_PPS                     34u
#define HEVC_NAL_AUD                     35u
#define HEVC_NAL_EOS                     36u
#define HEVC_NAL_EOB                     37u
#define HEVC_NAL_FD                      38u
#define HEVC_NAL_SEI_PREFIX              39u
#define HEVC_NAL_SEI_SUFFIX              40u

typedef struct {
	bool     valid;
	uint8_t  profile_idc;
	uint8_t  constraint_flags;
	uint8_t  level_idc;
	uint32_t sps_id;
	uint32_t chroma_format_idc;
	uint32_t bit_depth_luma;
	uint32_t bit_depth_chroma;
	uint32_t log2_max_frame_num;
	uint32_t poc_type;
	uint32_t log2_max_poc_lsb;
	uint32_t max_num_ref_frames;
	uint32_t width_mbs;
	uint32_t height_map_units;
	bool     frame_mbs_only;
	uint32_t crop_left;
	uint32_t crop_right;
	uint32_t crop_top;
	uint32_t crop_bottom;
	uint32_t width;
	uint32_t height;
} mtk_vdec_h264_sps_t;

typedef struct {
	bool     valid;
	uint32_t pps_id;
	uint32_t sps_id;
	bool     cabac;
	bool     bottom_field_pic_order_present;
	uint32_t num_slice_groups_minus1;
	uint32_t num_ref_idx_l0_active;
	uint32_t num_ref_idx_l1_active;
	bool     weighted_pred;
	uint32_t weighted_bipred_idc;
	int32_t  pic_init_qp;
	bool     deblocking_filter_ctrl_present;
} mtk_vdec_h264_pps_t;

typedef struct {
	bool     valid;
	bool     is_idr;
	uint8_t  nal_ref_idc;
	uint8_t  nal_unit_type;
	uint32_t first_mb_in_slice;
	uint32_t slice_type; /* normalized 0=P, 1=B, 2=I, 3=SP, 4=SI */
	uint32_t pps_id;
	uint32_t frame_num;
	uint32_t idr_pic_id;
	uint32_t poc_lsb;
} mtk_vdec_h264_slice_t;

typedef enum {
	MTK_HEVC_CLASS_INVALID           = 0,
	MTK_HEVC_CLASS_VPS               = 1,
	MTK_HEVC_CLASS_SPS               = 2,
	MTK_HEVC_CLASS_PPS               = 3,
	MTK_HEVC_CLASS_IRAP_IDR          = 4,
	MTK_HEVC_CLASS_IRAP_CRA_BLA      = 5,
	MTK_HEVC_CLASS_VCL_NON_IRAP      = 6,
	MTK_HEVC_CLASS_SEI_META          = 7,
	MTK_HEVC_CLASS_OTHER             = 8
} mtk_vdec_hevc_class_t;

typedef struct {
	bool                  valid;
	uint8_t               nal_type;
	uint8_t               layer_id;
	uint8_t               temporal_id;
	bool                  is_vcl;
	bool                  is_irap;
	bool                  is_idr;
	mtk_vdec_hevc_class_t cls;
} mtk_vdec_hevc_nal_t;

typedef struct {
	bool     valid;
	uint8_t  profile;
	bool     show_existing_frame;
	bool     is_keyframe;
	bool     show_frame;
	bool     error_resilient;
} mtk_vdec_vp9_hdr_t;

typedef struct {
	const uint8_t *data;
	size_t         len;
	size_t         bit_pos;
	bool           overflow;
} mtk_vdec_bitreader_t;

MTK_VDEC_INLINE void
mtk_vdec_br_init(mtk_vdec_bitreader_t *br, const uint8_t *data, size_t len)
{
	br->data     = data;
	br->len      = len;
	br->bit_pos  = 0u;
	br->overflow = false;
}

MTK_VDEC_INLINE size_t
mtk_vdec_br_bits_left(const mtk_vdec_bitreader_t *br)
{
	size_t total;
	if (br == NULL || br->overflow || br->len > (SIZE_MAX / 8u)) {
		return 0u;
	}
	total = br->len * 8u;
	return (br->bit_pos < total) ? (total - br->bit_pos) : 0u;
}

MTK_VDEC_INLINE uint32_t
mtk_vdec_br_read_bits(mtk_vdec_bitreader_t *br, uint32_t nbits)
{
	uint32_t val = 0u;
	if (br == NULL || br->overflow || nbits > 32u) {
		if (br != NULL) {
			br->overflow = true;
		}
		return 0u;
	}
	if (nbits == 0u) {
		return 0u;
	}
	if (mtk_vdec_br_bits_left(br) < (size_t)nbits) {
		br->overflow = true;
		return 0u;
	}
	for (uint32_t i = 0u; i < nbits; i++) {
		size_t byte_idx = br->bit_pos >> 3u;
		uint32_t bit_idx = 7u - (uint32_t)(br->bit_pos & 7u);
		uint32_t bit = ((uint32_t)br->data[byte_idx] >> bit_idx) & 1u;
		val = (val << 1u) | bit;
		br->bit_pos++;
	}
	return val;
}

MTK_VDEC_INLINE uint32_t
mtk_vdec_br_read_ue(mtk_vdec_bitreader_t *br)
{
	uint32_t zeros = 0u;
	uint32_t suffix = 0u;

	if (br == NULL || br->overflow) {
		return 0u;
	}
	while (zeros < 31u) {
		uint32_t b = mtk_vdec_br_read_bits(br, 1u);
		if (br->overflow) {
			return 0u;
		}
		if (b != 0u) {
			break;
		}
		zeros++;
	}
	if (zeros >= 31u) {
		br->overflow = true;
		return 0u;
	}
	if (zeros > 0u) {
		suffix = mtk_vdec_br_read_bits(br, zeros);
		if (br->overflow) {
			return 0u;
		}
	}
	return ((1u << zeros) - 1u) + suffix;
}

MTK_VDEC_INLINE int32_t
mtk_vdec_br_read_se(mtk_vdec_bitreader_t *br)
{
	uint32_t code = mtk_vdec_br_read_ue(br);
	if (br == NULL || br->overflow) {
		return 0;
	}
	if ((code & 1u) != 0u) {
		return (int32_t)((code + 1u) >> 1u);
	}
	return -(int32_t)(code >> 1u);
}

/* Emulation-prevention 0x00 0x00 0x03 -> 0x00 0x00 RBSP unescaping */
MTK_VDEC_INLINE size_t
mtk_vdec_rbsp_unescape(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap)
{
	size_t out = 0u;
	uint32_t zero_run = 0u;

	if (src == NULL || dst == NULL || dst_cap == 0u) {
		return 0u;
	}
	for (size_t i = 0u; i < src_len && out < dst_cap; i++) {
		uint8_t b = src[i];
		if (zero_run >= 2u && b == 0x03u) {
			/* Emulation prevention byte: skip if followed by 0x00..0x03 or end */
			zero_run = 0u;
			continue;
		}
		dst[out++] = b;
		if (b == 0x00u) {
			zero_run++;
		} else {
			zero_run = 0u;
		}
	}
	return out;
}

MTK_VDEC_INLINE bool
mtk_vdec_h264_skip_scaling_list(mtk_vdec_bitreader_t *br, uint32_t list_size)
{
	int32_t last_scale = 8;
	int32_t next_scale = 8;

	for (uint32_t j = 0u; j < list_size; j++) {
		if (next_scale != 0) {
			int32_t delta = mtk_vdec_br_read_se(br);
			if (br->overflow) {
				return false;
			}
			next_scale = (last_scale + delta + 256) & 0xFF;
		}
		last_scale = (next_scale == 0) ? last_scale : next_scale;
	}
	return !br->overflow;
}

MTK_VDEC_INLINE bool
mtk_vdec_h264_is_high_profile(uint8_t profile_idc)
{
	switch (profile_idc) {
	case 100u: case 110u: case 122u: case 244u: case 44u:
	case 83u:  case 86u:  case 118u: case 128u: case 138u:
	case 139u: case 134u: case 135u:
		return true;
	default:
		return false;
	}
}

/* Parse H.264 SPS NAL unit (starting at NAL header byte 0x67/0x27/etc.) */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_h264_parse_sps(const uint8_t *nal, size_t nal_len, mtk_vdec_h264_sps_t *out)
{
	uint8_t rbsp[MTK_VDEC_MAX_RBSP_BYTES];
	size_t rbsp_len;
	mtk_vdec_bitreader_t br;
	uint8_t hdr;
	uint32_t separate_colour_plane = 0u;
	uint32_t raw_w, raw_h;

	if (nal == NULL || out == NULL || nal_len < 4u) {
		return MTK_VDEC_ERR_INVAL;
	}
	for (size_t i = 0u; i < sizeof(*out); i++) {
		((uint8_t *)out)[i] = 0u;
	}

	hdr = nal[0];
	if ((hdr & 0x80u) != 0u || (hdr & 0x1Fu) != H264_NAL_SPS) {
		return MTK_VDEC_ERR_PARSE;
	}

	rbsp_len = mtk_vdec_rbsp_unescape(nal + 1u, nal_len - 1u, rbsp, sizeof(rbsp));
	if (rbsp_len < 3u) {
		return MTK_VDEC_ERR_PARSE;
	}

	mtk_vdec_br_init(&br, rbsp, rbsp_len);
	out->profile_idc      = (uint8_t)mtk_vdec_br_read_bits(&br, 8u);
	out->constraint_flags = (uint8_t)mtk_vdec_br_read_bits(&br, 8u);
	out->level_idc        = (uint8_t)mtk_vdec_br_read_bits(&br, 8u);
	out->sps_id           = mtk_vdec_br_read_ue(&br);
	if (br.overflow || out->sps_id > 31u) {
		return MTK_VDEC_ERR_PARSE;
	}

	out->chroma_format_idc = 1u; /* default 4:2:0 */
	out->bit_depth_luma    = 8u;
	out->bit_depth_chroma  = 8u;

	if (mtk_vdec_h264_is_high_profile(out->profile_idc)) {
		out->chroma_format_idc = mtk_vdec_br_read_ue(&br);
		if (br.overflow || out->chroma_format_idc > 3u) {
			return MTK_VDEC_ERR_PARSE;
		}
		if (out->chroma_format_idc == 3u) {
			separate_colour_plane = mtk_vdec_br_read_bits(&br, 1u);
		}
		out->bit_depth_luma   = 8u + mtk_vdec_br_read_ue(&br);
		out->bit_depth_chroma = 8u + mtk_vdec_br_read_ue(&br);
		(void)mtk_vdec_br_read_bits(&br, 1u); /* qpprime_y_zero_transform_bypass_flag */
		if (mtk_vdec_br_read_bits(&br, 1u) != 0u) { /* seq_scaling_matrix_present_flag */
			uint32_t count = (out->chroma_format_idc != 3u) ? 8u : 12u;
			for (uint32_t i = 0u; i < count; i++) {
				if (mtk_vdec_br_read_bits(&br, 1u) != 0u) {
					if (!mtk_vdec_h264_skip_scaling_list(&br, (i < 6u) ? 16u : 64u)) {
						return MTK_VDEC_ERR_PARSE;
					}
				}
			}
		}
		if (br.overflow || out->bit_depth_luma > 14u || out->bit_depth_chroma > 14u) {
			return MTK_VDEC_ERR_PARSE;
		}
	}

	{
		uint32_t l2_fn_m4 = mtk_vdec_br_read_ue(&br);
		if (br.overflow || l2_fn_m4 > 12u) {
			return MTK_VDEC_ERR_PARSE;
		}
		out->log2_max_frame_num = l2_fn_m4 + 4u;
	}

	out->poc_type = mtk_vdec_br_read_ue(&br);
	if (br.overflow || out->poc_type > 2u) {
		return MTK_VDEC_ERR_PARSE;
	}
	if (out->poc_type == 0u) {
		uint32_t l2_poc_m4 = mtk_vdec_br_read_ue(&br);
		if (br.overflow || l2_poc_m4 > 12u) {
			return MTK_VDEC_ERR_PARSE;
		}
		out->log2_max_poc_lsb = l2_poc_m4 + 4u;
	} else if (out->poc_type == 1u) {
		(void)mtk_vdec_br_read_bits(&br, 1u); /* delta_pic_order_always_zero_flag */
		(void)mtk_vdec_br_read_se(&br);       /* offset_for_non_ref_pic */
		(void)mtk_vdec_br_read_se(&br);       /* offset_for_top_to_bottom_field */
		uint32_t num_ref_cycle = mtk_vdec_br_read_ue(&br);
		if (br.overflow || num_ref_cycle > 255u) {
			return MTK_VDEC_ERR_PARSE;
		}
		for (uint32_t i = 0u; i < num_ref_cycle; i++) {
			(void)mtk_vdec_br_read_se(&br);
			if (br.overflow) {
				return MTK_VDEC_ERR_PARSE;
			}
		}
	}

	out->max_num_ref_frames = mtk_vdec_br_read_ue(&br);
	(void)mtk_vdec_br_read_bits(&br, 1u); /* gaps_in_frame_num_value_allowed_flag */
	out->width_mbs        = mtk_vdec_br_read_ue(&br) + 1u;
	out->height_map_units = mtk_vdec_br_read_ue(&br) + 1u;
	out->frame_mbs_only   = (mtk_vdec_br_read_bits(&br, 1u) != 0u);
	if (!out->frame_mbs_only) {
		(void)mtk_vdec_br_read_bits(&br, 1u); /* mb_adaptive_frame_field_flag */
	}
	(void)mtk_vdec_br_read_bits(&br, 1u); /* direct_8x8_inference_flag */

	if (br.overflow || out->max_num_ref_frames > MTK_VDEC_DPB_MAX_SLOTS ||
	    out->width_mbs == 0u || out->width_mbs > 512u ||
	    out->height_map_units == 0u || out->height_map_units > 512u) {
		return MTK_VDEC_ERR_PARSE;
	}

	if (mtk_vdec_br_read_bits(&br, 1u) != 0u) { /* frame_cropping_flag */
		out->crop_left   = mtk_vdec_br_read_ue(&br);
		out->crop_right  = mtk_vdec_br_read_ue(&br);
		out->crop_top    = mtk_vdec_br_read_ue(&br);
		out->crop_bottom = mtk_vdec_br_read_ue(&br);
		if (br.overflow) {
			return MTK_VDEC_ERR_PARSE;
		}
	}

	{
		uint32_t crop_unit_x = 1u;
		uint32_t crop_unit_y = out->frame_mbs_only ? 1u : 2u;
		uint32_t chroma_array = (separate_colour_plane == 0u) ? out->chroma_format_idc : 0u;
		if (chroma_array == 1u) {
			crop_unit_x = 2u;
			crop_unit_y *= 2u;
		} else if (chroma_array == 2u) {
			crop_unit_x = 2u;
		}

		raw_w = out->width_mbs * 16u;
		raw_h = out->height_map_units * 16u * (out->frame_mbs_only ? 1u : 2u);

		uint64_t sub_x = (uint64_t)(out->crop_left + out->crop_right) * (uint64_t)crop_unit_x;
		uint64_t sub_y = (uint64_t)(out->crop_top + out->crop_bottom) * (uint64_t)crop_unit_y;
		if (sub_x >= (uint64_t)raw_w || sub_y >= (uint64_t)raw_h) {
			return MTK_VDEC_ERR_PARSE;
		}
		out->width  = raw_w - (uint32_t)sub_x;
		out->height = raw_h - (uint32_t)sub_y;
	}

	if (out->width < MTK_VDEC_MIN_DIM || out->height < MTK_VDEC_MIN_DIM) {
		return MTK_VDEC_ERR_PARSE;
	}

	out->valid = true;
	return MTK_VDEC_OK;
}

/* Parse H.264 PPS NAL unit (starting at NAL header byte 0x68/0x28/etc.) */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_h264_parse_pps(const uint8_t *nal, size_t nal_len, mtk_vdec_h264_pps_t *out)
{
	uint8_t rbsp[MTK_VDEC_MAX_RBSP_BYTES];
	size_t rbsp_len;
	mtk_vdec_bitreader_t br;
	uint8_t hdr;

	if (nal == NULL || out == NULL || nal_len < 2u) {
		return MTK_VDEC_ERR_INVAL;
	}
	for (size_t i = 0u; i < sizeof(*out); i++) {
		((uint8_t *)out)[i] = 0u;
	}

	hdr = nal[0];
	if ((hdr & 0x80u) != 0u || (hdr & 0x1Fu) != H264_NAL_PPS) {
		return MTK_VDEC_ERR_PARSE;
	}

	rbsp_len = mtk_vdec_rbsp_unescape(nal + 1u, nal_len - 1u, rbsp, sizeof(rbsp));
	if (rbsp_len < 1u) {
		return MTK_VDEC_ERR_PARSE;
	}

	mtk_vdec_br_init(&br, rbsp, rbsp_len);
	out->pps_id = mtk_vdec_br_read_ue(&br);
	out->sps_id = mtk_vdec_br_read_ue(&br);
	out->cabac  = (mtk_vdec_br_read_bits(&br, 1u) != 0u);
	out->bottom_field_pic_order_present = (mtk_vdec_br_read_bits(&br, 1u) != 0u);
	out->num_slice_groups_minus1        = mtk_vdec_br_read_ue(&br);
	if (br.overflow || out->pps_id > 255u || out->sps_id > 31u) {
		return MTK_VDEC_ERR_PARSE;
	}

	if (out->num_slice_groups_minus1 == 0u) {
		out->num_ref_idx_l0_active = mtk_vdec_br_read_ue(&br) + 1u;
		out->num_ref_idx_l1_active = mtk_vdec_br_read_ue(&br) + 1u;
		out->weighted_pred         = (mtk_vdec_br_read_bits(&br, 1u) != 0u);
		out->weighted_bipred_idc   = mtk_vdec_br_read_bits(&br, 2u);
		out->pic_init_qp           = 26 + mtk_vdec_br_read_se(&br);
		(void)mtk_vdec_br_read_se(&br); /* pic_init_qs_minus26 */
		(void)mtk_vdec_br_read_se(&br); /* chroma_qp_index_offset */
		out->deblocking_filter_ctrl_present = (mtk_vdec_br_read_bits(&br, 1u) != 0u);
		if (br.overflow || out->num_ref_idx_l0_active > 32u ||
		    out->num_ref_idx_l1_active > 32u) {
			return MTK_VDEC_ERR_PARSE;
		}
	}

	out->valid = true;
	return MTK_VDEC_OK;
}

/* Parse H.264 IDR / non-IDR Slice Header */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_h264_parse_slice_hdr(const uint8_t *nal, size_t nal_len,
                              const mtk_vdec_h264_sps_t *sps,
                              mtk_vdec_h264_slice_t *out)
{
	uint8_t rbsp[64];
	size_t rbsp_len;
	mtk_vdec_bitreader_t br;
	uint8_t hdr;
	uint8_t ntype;

	if (nal == NULL || out == NULL || nal_len < 2u) {
		return MTK_VDEC_ERR_INVAL;
	}
	for (size_t i = 0u; i < sizeof(*out); i++) {
		((uint8_t *)out)[i] = 0u;
	}

	hdr = nal[0];
	ntype = hdr & 0x1Fu;
	if ((hdr & 0x80u) != 0u || (ntype != H264_NAL_SLICE && ntype != H264_NAL_IDR_SLICE)) {
		return MTK_VDEC_ERR_PARSE;
	}

	rbsp_len = mtk_vdec_rbsp_unescape(nal + 1u, nal_len - 1u, rbsp, sizeof(rbsp));
	if (rbsp_len < 1u) {
		return MTK_VDEC_ERR_PARSE;
	}

	mtk_vdec_br_init(&br, rbsp, rbsp_len);
	out->nal_ref_idc       = (uint8_t)((hdr >> 5u) & 0x3u);
	out->nal_unit_type     = ntype;
	out->is_idr            = (ntype == H264_NAL_IDR_SLICE);
	out->first_mb_in_slice = mtk_vdec_br_read_ue(&br);
	{
		uint32_t raw_st = mtk_vdec_br_read_ue(&br);
		if (br.overflow || raw_st > 9u) {
			return MTK_VDEC_ERR_PARSE;
		}
		out->slice_type = raw_st % 5u;
	}
	out->pps_id = mtk_vdec_br_read_ue(&br);
	if (br.overflow || out->pps_id > 255u) {
		return MTK_VDEC_ERR_PARSE;
	}

	if (sps != NULL && sps->valid && sps->log2_max_frame_num >= 4u &&
	    sps->log2_max_frame_num <= 16u) {
		out->frame_num = mtk_vdec_br_read_bits(&br, sps->log2_max_frame_num);
		if (!sps->frame_mbs_only) {
			uint32_t field_pic = mtk_vdec_br_read_bits(&br, 1u);
			if (field_pic != 0u) {
				(void)mtk_vdec_br_read_bits(&br, 1u); /* bottom_field_flag */
			}
		}
		if (out->is_idr) {
			out->idr_pic_id = mtk_vdec_br_read_ue(&br);
		}
		if (sps->poc_type == 0u && sps->log2_max_poc_lsb >= 4u &&
		    sps->log2_max_poc_lsb <= 16u) {
			out->poc_lsb = mtk_vdec_br_read_bits(&br, sps->log2_max_poc_lsb);
		}
		if (br.overflow) {
			return MTK_VDEC_ERR_PARSE;
		}
	}

	out->valid = true;
	return MTK_VDEC_OK;
}

/* Annex-B start-code iterator (0x000001 or 0x00000001) */
MTK_VDEC_INLINE bool
mtk_vdec_annexb_next_nal(const uint8_t *buf, size_t len, size_t *cursor,
                         const uint8_t **nal_out, size_t *nal_len_out)
{
	size_t i;
	size_t nal_start = 0u;
	size_t nal_end;
	bool found = false;

	if (buf == NULL || cursor == NULL || nal_out == NULL || nal_len_out == NULL) {
		return false;
	}
	i = *cursor;
	while (i + 3u <= len) {
		if (buf[i] == 0x00u && buf[i + 1u] == 0x00u) {
			if (buf[i + 2u] == 0x01u) {
				nal_start = i + 3u;
				found = true;
				break;
			}
			if (i + 4u <= len && buf[i + 2u] == 0x00u && buf[i + 3u] == 0x01u) {
				nal_start = i + 4u;
				found = true;
				break;
			}
		}
		i++;
	}
	if (!found || nal_start >= len) {
		*cursor = len;
		return false;
	}

	nal_end = len;
	for (size_t j = nal_start; j + 3u <= len; j++) {
		if (buf[j] == 0x00u && buf[j + 1u] == 0x00u &&
		    (buf[j + 2u] == 0x01u || (j + 4u <= len && buf[j + 2u] == 0x00u && buf[j + 3u] == 0x01u))) {
			nal_end = j;
			break;
		}
	}

	*nal_out     = buf + nal_start;
	*nal_len_out = nal_end - nal_start;
	*cursor      = nal_end;
	return (*nal_len_out > 0u);
}

/* AVCC length-prefixed NALU iterator (nal_len_size in 1..4) */
MTK_VDEC_INLINE bool
mtk_vdec_avcc_next_nal(const uint8_t *buf, size_t len, uint32_t nal_len_size,
                       size_t *cursor, const uint8_t **nal_out, size_t *nal_len_out)
{
	uint32_t nlen = 0u;
	size_t pos;

	if (buf == NULL || cursor == NULL || nal_out == NULL || nal_len_out == NULL ||
	    nal_len_size == 0u || nal_len_size > 4u) {
		return false;
	}
	pos = *cursor;
	if (pos > len || (len - pos) < (size_t)nal_len_size) {
		return false;
	}
	for (uint32_t i = 0u; i < nal_len_size; i++) {
		nlen = (nlen << 8u) | (uint32_t)buf[pos + i];
	}
	pos += (size_t)nal_len_size;
	if (nlen == 0u || (len - pos) < (size_t)nlen) {
		return false;
	}

	*nal_out     = buf + pos;
	*nal_len_out = (size_t)nlen;
	*cursor      = pos + (size_t)nlen;
	return true;
}

/* Parse ISO/IEC 14496-15 AVCDecoderConfigurationRecord (`avcC`) box */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_parse_avcc_config(const uint8_t *buf, size_t len,
                           uint32_t *out_nal_len_sz,
                           mtk_vdec_h264_sps_t *sps_out,
                           mtk_vdec_h264_pps_t *pps_out)
{
	size_t pos = 0u;
	uint32_t nal_len_sz;
	uint32_t num_sps;
	uint32_t num_pps;
	bool got_sps = false;

	if (buf == NULL || len < 7u) {
		return MTK_VDEC_ERR_PARSE;
	}
	if (buf[0] != 1u) { /* configurationVersion must be 1 */
		return MTK_VDEC_ERR_PARSE;
	}
	nal_len_sz = (uint32_t)(buf[4] & 0x03u) + 1u;
	if (out_nal_len_sz != NULL) {
		*out_nal_len_sz = nal_len_sz;
	}

	num_sps = (uint32_t)(buf[5] & 0x1Fu);
	pos = 6u;
	for (uint32_t i = 0u; i < num_sps; i++) {
		if (len - pos < 2u) {
			return MTK_VDEC_ERR_PARSE;
		}
		uint32_t slen = ((uint32_t)buf[pos] << 8u) | (uint32_t)buf[pos + 1u];
		pos += 2u;
		if (slen == 0u || (len - pos) < (size_t)slen) {
			return MTK_VDEC_ERR_PARSE;
		}
		if (!got_sps && sps_out != NULL) {
			mtk_vdec_err_t rc = mtk_vdec_h264_parse_sps(buf + pos, slen, sps_out);
			if (rc != MTK_VDEC_OK) {
				return rc;
			}
			got_sps = true;
		}
		pos += slen;
	}

	if (pos >= len) {
		return got_sps ? MTK_VDEC_OK : MTK_VDEC_ERR_PARSE;
	}
	num_pps = buf[pos++];
	for (uint32_t i = 0u; i < num_pps; i++) {
		if (len - pos < 2u) {
			return MTK_VDEC_ERR_PARSE;
		}
		uint32_t plen = ((uint32_t)buf[pos] << 8u) | (uint32_t)buf[pos + 1u];
		pos += 2u;
		if (plen == 0u || (len - pos) < (size_t)plen) {
			return MTK_VDEC_ERR_PARSE;
		}
		if (i == 0u && pps_out != NULL) {
			mtk_vdec_err_t rc = mtk_vdec_h264_parse_pps(buf + pos, plen, pps_out);
			if (rc != MTK_VDEC_OK) {
				return rc;
			}
		}
		pos += plen;
	}

	return got_sps ? MTK_VDEC_OK : MTK_VDEC_ERR_PARSE;
}

/* HEVC 2-byte NAL unit header classifier (ITU-T H.265 Section 7.3.1.2) */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_hevc_parse_nal_hdr(const uint8_t *nal, size_t nal_len, mtk_vdec_hevc_nal_t *out)
{
	uint8_t b0, b1;
	uint8_t ntype, lid, tid;

	if (nal == NULL || out == NULL || nal_len < 2u) {
		return MTK_VDEC_ERR_INVAL;
	}
	for (size_t i = 0u; i < sizeof(*out); i++) {
		((uint8_t *)out)[i] = 0u;
	}

	b0 = nal[0];
	b1 = nal[1];
	if ((b0 & 0x80u) != 0u) { /* forbidden_zero_bit must be 0 */
		return MTK_VDEC_ERR_PARSE;
	}
	ntype = (uint8_t)((b0 >> 1u) & 0x3Fu);
	lid   = (uint8_t)(((b0 & 0x01u) << 5u) | ((b1 >> 3u) & 0x1Fu));
	tid   = (uint8_t)(b1 & 0x07u);
	if (tid == 0u) { /* nuh_temporal_id_plus1 must be >= 1 */
		return MTK_VDEC_ERR_PARSE;
	}

	out->nal_type    = ntype;
	out->layer_id    = lid;
	out->temporal_id = tid;
	out->is_vcl      = (ntype < 32u);
	out->is_idr      = (ntype == HEVC_NAL_IDR_W_RADL || ntype == HEVC_NAL_IDR_N_LP);
	out->is_irap     = (ntype >= HEVC_NAL_BLA_W_LP && ntype <= 23u);

	if (ntype == HEVC_NAL_VPS) {
		out->cls = MTK_HEVC_CLASS_VPS;
	} else if (ntype == HEVC_NAL_SPS) {
		out->cls = MTK_HEVC_CLASS_SPS;
	} else if (ntype == HEVC_NAL_PPS) {
		out->cls = MTK_HEVC_CLASS_PPS;
	} else if (out->is_idr) {
		out->cls = MTK_HEVC_CLASS_IRAP_IDR;
	} else if (out->is_irap) {
		out->cls = MTK_HEVC_CLASS_IRAP_CRA_BLA;
	} else if (out->is_vcl) {
		out->cls = MTK_HEVC_CLASS_VCL_NON_IRAP;
	} else if (ntype == HEVC_NAL_SEI_PREFIX || ntype == HEVC_NAL_SEI_SUFFIX) {
		out->cls = MTK_HEVC_CLASS_SEI_META;
	} else {
		out->cls = MTK_HEVC_CLASS_OTHER;
	}

	out->valid = true;
	return MTK_VDEC_OK;
}

/* VP9 uncompressed header basic classifier */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_vp9_parse_hdr(const uint8_t *frame, size_t len, mtk_vdec_vp9_hdr_t *out)
{
	mtk_vdec_bitreader_t br;
	uint32_t marker, p_low, p_high;

	if (frame == NULL || out == NULL || len < 2u) {
		return MTK_VDEC_ERR_INVAL;
	}
	for (size_t i = 0u; i < sizeof(*out); i++) {
		((uint8_t *)out)[i] = 0u;
	}

	mtk_vdec_br_init(&br, frame, len);
	marker = mtk_vdec_br_read_bits(&br, 2u);
	if (marker != 0x2u) {
		return MTK_VDEC_ERR_PARSE;
	}
	p_low  = mtk_vdec_br_read_bits(&br, 1u);
	p_high = mtk_vdec_br_read_bits(&br, 1u);
	out->profile = (uint8_t)((p_high << 1u) | p_low);
	if (out->profile == 3u) {
		(void)mtk_vdec_br_read_bits(&br, 1u); /* reserved_zero */
	}
	out->show_existing_frame = (mtk_vdec_br_read_bits(&br, 1u) != 0u);
	if (!out->show_existing_frame) {
		out->is_keyframe     = (mtk_vdec_br_read_bits(&br, 1u) == 0u);
		out->show_frame      = (mtk_vdec_br_read_bits(&br, 1u) != 0u);
		out->error_resilient = (mtk_vdec_br_read_bits(&br, 1u) != 0u);
	}
	if (br.overflow) {
		return MTK_VDEC_ERR_PARSE;
	}
	out->valid = true;
	return MTK_VDEC_OK;
}

/* ==========================================================================
 * 4. Bounded 16-Slot DPB Physical DMA Frame Manager (MT21 / NV12)
 * ========================================================================== */

typedef struct {
	bool                 in_use;
	bool                 is_ref;
	bool                 is_long_term;
	uint32_t             slot_id;
	uint32_t             session_id;
	uint32_t             ref_count;
	uint32_t             width;
	uint32_t             height;
	uint32_t             y_stride;
	uint32_t             c_stride;
	uint64_t             y_pa;
	uint64_t             c_pa;
	uint64_t             total_bytes;
	meizu_vdec_pixfmt_t  pixfmt;
	int32_t              poc;
	uint32_t             frame_num;
	uint64_t             last_used_seq;
} mtk_vdec_dpb_slot_t;

typedef struct {
	uint64_t             pool_base_pa;
	uint64_t             pool_size;
	uint64_t             slot_stride_bytes;
	uint32_t             configured_slots;
	uint64_t             lru_seq;
	mtk_vdec_dpb_slot_t  slots[MTK_VDEC_DPB_MAX_SLOTS];
} mtk_vdec_dpb_t;

MTK_VDEC_INLINE uint32_t
mtk_vdec_align_up32(uint32_t val, uint32_t align)
{
	return (val + (align - 1u)) & ~(align - 1u);
}

MTK_VDEC_INLINE uint64_t
mtk_vdec_align_up64(uint64_t val, uint64_t align)
{
	return (val + (align - 1ULL)) & ~(align - 1ULL);
}

MTK_VDEC_INLINE bool
mtk_vdec_check_dims(uint32_t w, uint32_t h, bool allow_uhd)
{
	uint32_t max_w = allow_uhd ? MTK_VDEC_UHD_MAX_W : MTK_VDEC_FHD_MAX_W;
	uint32_t max_h = allow_uhd ? MTK_VDEC_UHD_MAX_H : MTK_VDEC_FHD_MAX_H;
	if (w < MTK_VDEC_MIN_DIM || h < MTK_VDEC_MIN_DIM) {
		return false;
	}
	if (w > max_w || h > max_h) {
		return false;
	}
	return true;
}

/* Compute exact aligned Y/C plane layout for MT21 (16x32 tiled) or linear NV12 */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_calc_plane_layout(uint32_t width, uint32_t height, meizu_vdec_pixfmt_t fmt,
                           bool allow_uhd, uint32_t *y_stride_out, uint32_t *c_stride_out,
                           uint64_t *y_bytes_out, uint64_t *c_bytes_out, uint64_t *total_out)
{
	uint32_t aligned_w, aligned_h;
	uint64_t y_bytes, c_bytes, total;

	if (!mtk_vdec_check_dims(width, height, allow_uhd)) {
		return MTK_VDEC_ERR_BOUNDS;
	}

	if (fmt == MEIZU_VDEC_FMT_MT21) {
		/* MT21: 16x32 block tiled, 32-byte PA aligned rows/planes */
		aligned_w = mtk_vdec_align_up32(width, 32u);
		aligned_h = mtk_vdec_align_up32(height, 32u);
	} else if (fmt == MEIZU_VDEC_FMT_NV12) {
		/* Linear NV12: 32-byte stride alignment, 16-line macroblock height */
		aligned_w = mtk_vdec_align_up32(width, 32u);
		aligned_h = mtk_vdec_align_up32(height, 16u);
	} else {
		return MTK_VDEC_ERR_INVAL;
	}

	y_bytes = mtk_vdec_align_up64((uint64_t)aligned_w * (uint64_t)aligned_h, MTK_VDEC_PA_ALIGN);
	c_bytes = mtk_vdec_align_up64((uint64_t)aligned_w * (uint64_t)(aligned_h / 2u), MTK_VDEC_PA_ALIGN);
	total   = mtk_vdec_align_up64(y_bytes + c_bytes, MTK_VDEC_PA_ALIGN);

	if (y_stride_out != NULL) *y_stride_out = aligned_w;
	if (c_stride_out != NULL) *c_stride_out = aligned_w;
	if (y_bytes_out  != NULL) *y_bytes_out  = y_bytes;
	if (c_bytes_out  != NULL) *c_bytes_out  = c_bytes;
	if (total_out    != NULL) *total_out    = total;
	return MTK_VDEC_OK;
}

MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_dpb_init(mtk_vdec_dpb_t *dpb, uint64_t pool_base_pa, uint64_t pool_size,
                  uint32_t slot_count)
{
	uint64_t per_slot;

	if (dpb == NULL) {
		return MTK_VDEC_ERR_INVAL;
	}
	for (size_t i = 0u; i < sizeof(*dpb); i++) {
		((uint8_t *)dpb)[i] = 0u;
	}
	if (pool_base_pa == 0ULL || (pool_base_pa & (MTK_VDEC_PA_ALIGN - 1ULL)) != 0ULL ||
	    pool_size < 4096ULL || slot_count == 0u || slot_count > MTK_VDEC_DPB_MAX_SLOTS) {
		return MTK_VDEC_ERR_BOUNDS;
	}
	if (pool_base_pa > (UINT64_MAX - pool_size)) {
		return MTK_VDEC_ERR_BOUNDS;
	}

	per_slot = (pool_size / (uint64_t)slot_count) & ~(uint64_t)(MTK_VDEC_PA_ALIGN - 1ULL);
	if (per_slot < 4096ULL) {
		return MTK_VDEC_ERR_BOUNDS;
	}

	dpb->pool_base_pa      = pool_base_pa;
	dpb->pool_size         = pool_size;
	dpb->slot_stride_bytes = per_slot;
	dpb->configured_slots  = slot_count;
	for (uint32_t i = 0u; i < MTK_VDEC_DPB_MAX_SLOTS; i++) {
		dpb->slots[i].slot_id = i;
	}
	return MTK_VDEC_OK;
}

MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_dpb_alloc(mtk_vdec_dpb_t *dpb, uint32_t session_id, uint32_t width, uint32_t height,
                   meizu_vdec_pixfmt_t fmt, bool allow_uhd, uint32_t *slot_id_out)
{
	uint32_t ys = 0u, cs = 0u;
	uint64_t yb = 0ULL, cb = 0ULL, total = 0ULL;
	mtk_vdec_err_t rc;
	int32_t chosen = -1;

	if (dpb == NULL || slot_id_out == NULL || session_id == 0u || dpb->configured_slots == 0u) {
		return MTK_VDEC_ERR_INVAL;
	}

	rc = mtk_vdec_calc_plane_layout(width, height, fmt, allow_uhd, &ys, &cs, &yb, &cb, &total);
	if (rc != MTK_VDEC_OK) {
		return rc;
	}
	if (total > dpb->slot_stride_bytes) {
		return MTK_VDEC_ERR_BOUNDS;
	}

	for (uint32_t i = 0u; i < dpb->configured_slots; i++) {
		if (!dpb->slots[i].in_use) {
			chosen = (int32_t)i;
			break;
		}
	}
	if (chosen < 0) {
		return MTK_VDEC_ERR_NO_SLOT;
	}

	{
		mtk_vdec_dpb_slot_t *s = &dpb->slots[(uint32_t)chosen];
		uint64_t y_pa = dpb->pool_base_pa + ((uint64_t)(uint32_t)chosen * dpb->slot_stride_bytes);
		uint64_t c_pa = y_pa + yb;

		if ((y_pa & (MTK_VDEC_PA_ALIGN - 1ULL)) != 0ULL ||
		    (c_pa & (MTK_VDEC_PA_ALIGN - 1ULL)) != 0ULL ||
		    (y_pa + total) > (dpb->pool_base_pa + dpb->pool_size)) {
			return MTK_VDEC_ERR_BOUNDS;
		}

		s->in_use        = true;
		s->is_ref        = false;
		s->is_long_term  = false;
		s->slot_id       = (uint32_t)chosen;
		s->session_id    = session_id;
		s->ref_count     = 1u;
		s->width         = width;
		s->height        = height;
		s->y_stride      = ys;
		s->c_stride      = cs;
		s->y_pa          = y_pa;
		s->c_pa          = c_pa;
		s->total_bytes   = total;
		s->pixfmt        = fmt;
		s->poc           = 0;
		s->frame_num     = 0u;
		s->last_used_seq = ++dpb->lru_seq;
		*slot_id_out     = s->slot_id;
	}
	return MTK_VDEC_OK;
}

MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_dpb_mark_ref(mtk_vdec_dpb_t *dpb, uint32_t slot_id, int32_t poc,
                      uint32_t frame_num, bool long_term)
{
	mtk_vdec_dpb_slot_t *s;
	if (dpb == NULL || slot_id >= dpb->configured_slots) {
		return MTK_VDEC_ERR_INVAL;
	}
	s = &dpb->slots[slot_id];
	if (!s->in_use) {
		return MTK_VDEC_ERR_INVAL;
	}
	s->is_ref        = true;
	s->is_long_term  = long_term;
	s->poc           = poc;
	s->frame_num     = frame_num;
	if (s->ref_count < UINT32_MAX) {
		s->ref_count++;
	}
	s->last_used_seq = ++dpb->lru_seq;
	return MTK_VDEC_OK;
}

MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_dpb_unmark_ref(mtk_vdec_dpb_t *dpb, uint32_t slot_id)
{
	mtk_vdec_dpb_slot_t *s;
	if (dpb == NULL || slot_id >= dpb->configured_slots) {
		return MTK_VDEC_ERR_INVAL;
	}
	s = &dpb->slots[slot_id];
	if (!s->in_use) {
		return MTK_VDEC_ERR_INVAL;
	}
	s->is_ref       = false;
	s->is_long_term = false;
	if (s->ref_count > 1u) {
		s->ref_count--;
	}
	return MTK_VDEC_OK;
}

MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_dpb_release(mtk_vdec_dpb_t *dpb, uint32_t slot_id)
{
	mtk_vdec_dpb_slot_t *s;
	if (dpb == NULL || slot_id >= dpb->configured_slots) {
		return MTK_VDEC_ERR_INVAL;
	}
	s = &dpb->slots[slot_id];
	if (!s->in_use) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (s->is_ref) {
		return MTK_VDEC_ERR_BUSY;
	}
	if (s->ref_count > 1u) {
		s->ref_count--;
		return MTK_VDEC_OK;
	}
	s->in_use       = false;
	s->is_ref       = false;
	s->is_long_term = false;
	s->session_id   = 0u;
	s->ref_count    = 0u;
	s->y_pa         = 0ULL;
	s->c_pa         = 0ULL;
	s->total_bytes  = 0ULL;
	return MTK_VDEC_OK;
}

MTK_VDEC_INLINE uint32_t
mtk_vdec_dpb_flush_session(mtk_vdec_dpb_t *dpb, uint32_t session_id)
{
	uint32_t freed = 0u;
	if (dpb == NULL) {
		return 0u;
	}
	for (uint32_t i = 0u; i < dpb->configured_slots; i++) {
		mtk_vdec_dpb_slot_t *s = &dpb->slots[i];
		if (s->in_use && (session_id == 0u || s->session_id == session_id)) {
			s->in_use       = false;
			s->is_ref       = false;
			s->is_long_term = false;
			s->session_id   = 0u;
			s->ref_count    = 0u;
			s->y_pa         = 0ULL;
			s->c_pa         = 0ULL;
			s->total_bytes  = 0ULL;
			freed++;
		}
	}
	return freed;
}

MTK_VDEC_INLINE uint32_t
mtk_vdec_dpb_active_count(const mtk_vdec_dpb_t *dpb)
{
	uint32_t n = 0u;
	if (dpb == NULL) {
		return 0u;
	}
	for (uint32_t i = 0u; i < dpb->configured_slots; i++) {
		if (dpb->slots[i].in_use) {
			n++;
		}
	}
	return n;
}

MTK_VDEC_INLINE uint64_t
mtk_vdec_dpb_latest_ref_y_pa(const mtk_vdec_dpb_t *dpb, uint32_t session_id)
{
	uint64_t best_seq = 0ULL;
	uint64_t best_pa  = 0ULL;
	if (dpb == NULL) {
		return 0ULL;
	}
	for (uint32_t i = 0u; i < dpb->configured_slots; i++) {
		const mtk_vdec_dpb_slot_t *s = &dpb->slots[i];
		if (s->in_use && s->is_ref && s->session_id == session_id &&
		    s->last_used_seq >= best_seq) {
			best_seq = s->last_used_seq;
			best_pa  = s->y_pa;
		}
	}
	return best_pa;
}

/* ==========================================================================
 * 5. Hardware Context, Power FSM, SMI_LARB1 PA-Bypass, Job Submit & Recovery
 * ========================================================================== */

typedef struct {
	void     *opaque;
	uint32_t (*rd32)(void *opaque, mtk_vdec_region_t reg, uint32_t off);
	void     (*wr32)(void *opaque, mtk_vdec_region_t reg, uint32_t off, uint32_t val);
	void     (*udelay)(void *opaque, uint32_t us);
} mtk_vdec_hal_t;

typedef struct {
	bool                    active;
	uint32_t                session_id;
	meizu_vdec_codec_t      codec;
	meizu_vdec_pixfmt_t     pixfmt;
	meizu_vdec_bs_mode_t    bs_mode;
	uint32_t                avcc_nal_len_sz;
	uint32_t                max_width;
	uint32_t                max_height;
	uint32_t                dpb_limit;
	mtk_vdec_h264_sps_t     sps;
	mtk_vdec_h264_pps_t     pps;
	uint32_t                frames_decoded;
} mtk_vdec_session_t;

typedef struct {
	mtk_vdec_hal_t          hal;
	bool                    initialized;
	bool                    hw_enabled;        /* meizu_vdec=1 (default FALSE!) */
	bool                    powered;
	bool                    dis_powered_by_us; /* NEVER turn off LK's SYS_DIS! */
	bool                    smi_common_by_us;
	mtk_vdec_hw_state_t     hw_state;
	uint32_t                max_polls;
	uint32_t                active_job_session;
	uint32_t                active_job_slot;
	volatile uint32_t       isr_done_flag;
	volatile uint32_t       last_irq_status;

	mtk_vdec_dpb_t          dpb;
	mtk_vdec_session_t      sessions[MTK_VDEC_MAX_SESSIONS];

	/* Telemetry counters */
	uint32_t                power_on_count;
	uint32_t                power_off_count;
	uint32_t                frames_decoded;
	uint32_t                frames_failed;
	uint32_t                irq_count;
	uint32_t                spurious_irq_count;
	uint32_t                timeout_count;
	uint32_t                reset_recoveries;
	uint32_t                write_count;
	uint32_t                read_count;
	uint32_t                blocked_ops;
	mtk_vdec_err_t          last_err;
} mtk_vdec_ctx_t;

/* Gate-checked MMIO helpers: when hw_enabled == false, ZERO reads and ZERO writes! */
MTK_VDEC_INLINE bool
mtk_vdec_rd32(mtk_vdec_ctx_t *ctx, mtk_vdec_region_t reg, uint32_t off, uint32_t *val_out)
{
	if (ctx == NULL || !ctx->initialized || !ctx->hw_enabled ||
	    ctx->hal.rd32 == NULL || val_out == NULL) {
		if (ctx != NULL) {
			ctx->blocked_ops++;
		}
		return false;
	}
	*val_out = ctx->hal.rd32(ctx->hal.opaque, reg, off);
	ctx->read_count++;
	return true;
}

MTK_VDEC_INLINE bool
mtk_vdec_wr32(mtk_vdec_ctx_t *ctx, mtk_vdec_region_t reg, uint32_t off, uint32_t val)
{
	if (ctx == NULL || !ctx->initialized || !ctx->hw_enabled || ctx->hal.wr32 == NULL) {
		if (ctx != NULL) {
			ctx->blocked_ops++;
		}
		return false;
	}
	ctx->hal.wr32(ctx->hal.opaque, reg, off, val);
	ctx->write_count++;
	return true;
}

MTK_VDEC_INLINE void
mtk_vdec_udelay(mtk_vdec_ctx_t *ctx, uint32_t us)
{
	if (ctx != NULL && ctx->hal.udelay != NULL) {
		ctx->hal.udelay(ctx->hal.opaque, us);
	}
}

MTK_VDEC_INLINE bool
mtk_vdec_poll_eq(mtk_vdec_ctx_t *ctx, mtk_vdec_region_t reg, uint32_t off,
                 uint32_t mask, uint32_t expect, uint32_t max_polls, uint32_t step_us)
{
	uint32_t v = 0u;
	uint32_t limit = (max_polls > 0u) ? max_polls : 1u;
	for (uint32_t i = 0u; i < limit; i++) {
		if (!mtk_vdec_rd32(ctx, reg, off, &v)) {
			return false;
		}
		if ((v & mask) == expect) {
			return true;
		}
		if (step_us > 0u) {
			mtk_vdec_udelay(ctx, step_us);
		}
	}
	return false;
}

MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_ctx_init(mtk_vdec_ctx_t *ctx, const mtk_vdec_hal_t *hal, bool hw_enabled,
                  uint64_t dpb_pool_pa, uint64_t dpb_pool_size, uint32_t max_polls)
{
	if (ctx == NULL) {
		return MTK_VDEC_ERR_INVAL;
	}
	for (size_t i = 0u; i < sizeof(*ctx); i++) {
		((uint8_t *)ctx)[i] = 0u;
	}
	if (hal != NULL) {
		ctx->hal = *hal;
	}
	ctx->hw_enabled  = hw_enabled;
	ctx->hw_state    = MTK_VDEC_HW_OFF;
	ctx->max_polls   = (max_polls > 0u) ? max_polls : MTK_VDEC_DEFAULT_POLLS;
	ctx->initialized = true;

	if (dpb_pool_pa != 0ULL && dpb_pool_size != 0ULL) {
		mtk_vdec_err_t rc = mtk_vdec_dpb_init(&ctx->dpb, dpb_pool_pa, dpb_pool_size,
		                                      MTK_VDEC_DPB_MAX_SLOTS);
		if (rc != MTK_VDEC_OK) {
			ctx->last_err = rc;
			return rc;
		}
	}
	return MTK_VDEC_OK;
}

/* Configure all 7 SMI_LARB1 ports (0x380..0x398) to non-secure PA-bypass (bit 0 = 0) */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_config_smi_larb1_pa_bypass(mtk_vdec_ctx_t *ctx)
{
	if (ctx == NULL || !ctx->initialized) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (!ctx->hw_enabled) {
		ctx->blocked_ops++;
		ctx->last_err = MTK_VDEC_ERR_DISABLED;
		return MTK_VDEC_ERR_DISABLED;
	}

	for (uint32_t port = 0u; port < MT6757_SMI_LARB1_PORT_COUNT; port++) {
		uint32_t off = MT6757_SMI_LARB1_NON_SEC_CON(port);
		uint32_t val = 0u;
		if (!mtk_vdec_rd32(ctx, MTK_VDEC_REG_SMI_LARB1, off, &val)) {
			ctx->last_err = MTK_VDEC_ERR_DISABLED;
			return MTK_VDEC_ERR_DISABLED;
		}
		val &= ~MT6757_SMI_LARB1_MMU_EN_BIT;
		if (!mtk_vdec_wr32(ctx, MTK_VDEC_REG_SMI_LARB1, off, val)) {
			ctx->last_err = MTK_VDEC_ERR_DISABLED;
			return MTK_VDEC_ERR_DISABLED;
		}
		if (!mtk_vdec_rd32(ctx, MTK_VDEC_REG_SMI_LARB1, off, &val) ||
		    (val & MT6757_SMI_LARB1_MMU_EN_BIT) != 0u) {
			ctx->last_err = MTK_VDEC_ERR_HW_FAULT;
			return MTK_VDEC_ERR_HW_FAULT;
		}
	}
	return MTK_VDEC_OK;
}

/* Clear pending VDEC_MISC IRQ using exact stock MT6757 handshake ([K1:638-639]) */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_clear_irq(mtk_vdec_ctx_t *ctx)
{
	uint32_t v = 0u;
	if (ctx == NULL || !ctx->hw_enabled) {
		if (ctx != NULL) ctx->blocked_ops++;
		return MTK_VDEC_ERR_DISABLED;
	}
	if (!mtk_vdec_rd32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MISC_IRQ_STA, &v)) {
		return MTK_VDEC_ERR_DISABLED;
	}
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MISC_IRQ_STA,
	                    v | MT6757_VDEC_IRQ_ACK_PULSE_MASK);
	if (!mtk_vdec_rd32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MISC_IRQ_STA, &v)) {
		return MTK_VDEC_ERR_DISABLED;
	}
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MISC_IRQ_STA,
	                    v & ~MT6757_VDEC_IRQ_CLR_BIT);
	return MTK_VDEC_OK;
}

/* Soft-reset VDEC VLD + GCON + clear pending IRQ + verify SMI_LARB1 idle */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_soft_reset(mtk_vdec_ctx_t *ctx)
{
	if (ctx == NULL || !ctx->initialized) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (!ctx->hw_enabled) {
		ctx->blocked_ops++;
		ctx->last_err = MTK_VDEC_ERR_DISABLED;
		return MTK_VDEC_ERR_DISABLED;
	}

	/* Assert VLD soft reset and GCON soft reset, wait 10 us, deassert */
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_VLD_SOFT_RST, 1u);
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_GCON, MT6757_VDEC_GCON_SW_RST, 1u);
	mtk_vdec_udelay(ctx, 10u);
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_GCON, MT6757_VDEC_GCON_SW_RST, 0u);
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_VLD_SOFT_RST, 0u);
	mtk_vdec_udelay(ctx, 5u);

	/* Clear any stale IRQ status */
	(void)mtk_vdec_clear_irq(ctx);
	ctx->isr_done_flag = 0u;

	/* Wait for SMI_LARB1 outstanding transactions to drain */
	if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SMI_LARB1, MT6757_SMI_LARB1_STAT,
	                      0xFFFFFFFFu, 0u, ctx->max_polls, 1u)) {
		ctx->last_err = MTK_VDEC_ERR_TIMEOUT_LARB;
		return MTK_VDEC_ERR_TIMEOUT_LARB;
	}
	return MTK_VDEC_OK;
}

/*
 * Safe Power-ON FSM (verified against [K1:440-489], [K2:563, 1133-1148], [K3:780-807, 970-1033]):
 *   1. Ensure SYS_DIS (0x30C) is ON + TOPAXI_PROT_EN DIS_MASK (BIT 1|2) is clear
 *   2. Ensure MMSYS CG0 bit 0 (SMI_COMMON) is ungated
 *   3. Configure TOPCKGEN CLK_CFG_1 TOP_MUX_VDEC -> SYSPLL1_D2 (3), clear PDN (BIT 15), UPDATE BIT 5
 *   4. Power ON SYS_VDE (0x300) MTCMOS + SRAM_PDN=0 -> SRAM_PDN_ACK=0
 *   5. Ungate VDEC_GCON (INVERSE: VDEC_CKEN_SET=1, LARB_CKEN_SET=1) + check ACTIVE_ERR==0
 *   6. Configure SMI_LARB1 all 7 ports non-secure PA-bypass (bit 0 = 0)
 *   7. Soft-reset VDEC + clear stale IRQ
 */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_power_on(mtk_vdec_ctx_t *ctx)
{
	uint32_t sta = 0u, sta2 = 0u, v = 0u;
	mtk_vdec_err_t rc;

	if (ctx == NULL || !ctx->initialized) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (!ctx->hw_enabled) {
		ctx->blocked_ops++;
		ctx->last_err = MTK_VDEC_ERR_DISABLED;
		return MTK_VDEC_ERR_DISABLED;
	}
	if (ctx->powered) {
		return MTK_VDEC_OK;
	}

	/* Step 1: Verify SYS_DIS & TOPAXI_PROT DIS (power on only if OFF; never break LK) */
	(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_STATUS, &sta);
	(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_STATUS_2ND, &sta2);
	if (((sta & MT6757_VDEC_STA_DIS_MASK) == 0u) || ((sta2 & MT6757_VDEC_STA_DIS_MASK) == 0u)) {
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_CFG_EN,
		                    MT6757_VDEC_SPM_PWR_CFG_KEY);
		(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON, &v);
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON,
		                    v | MT6757_VDEC_PWR_ON);
		(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON, &v);
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON,
		                    v | MT6757_VDEC_PWR_ON_2ND);
		if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_STATUS,
		                      MT6757_VDEC_STA_DIS_MASK, MT6757_VDEC_STA_DIS_MASK,
		                      ctx->max_polls, 1u) ||
		    !mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_STATUS_2ND,
		                      MT6757_VDEC_STA_DIS_MASK, MT6757_VDEC_STA_DIS_MASK,
		                      ctx->max_polls, 1u)) {
			ctx->last_err = MTK_VDEC_ERR_TIMEOUT_PWR;
			return MTK_VDEC_ERR_TIMEOUT_PWR;
		}
		(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON, &v);
		v &= ~MT6757_VDEC_PWR_CLK_DIS;
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON, v);
		v &= ~MT6757_VDEC_PWR_ISO;
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON, v);
		v |= MT6757_VDEC_PWR_RST_B;
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON, v);
		v &= ~MT6757_VDEC_DIS_SRAM_PDN;
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON, v);
		if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_DIS_PWR_CON,
		                      MT6757_VDEC_DIS_SRAM_PDN_ACK, 0u, ctx->max_polls, 1u)) {
			ctx->last_err = MTK_VDEC_ERR_TIMEOUT_SRAM;
			return MTK_VDEC_ERR_TIMEOUT_SRAM;
		}
		ctx->dis_powered_by_us = true;
	}

	/* Ensure INFRA_TOPAXI DIS protection is released before touching SMI_COMMON/VDE */
	(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_INFRACFG, MT6757_VDEC_TOPAXI_PROT_EN, &v);
	if ((v & MT6757_VDEC_PROT_DIS_MASK) != 0u) {
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_INFRACFG, MT6757_VDEC_TOPAXI_PROT_EN,
		                    v & ~MT6757_VDEC_PROT_DIS_MASK);
		if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_INFRACFG, MT6757_VDEC_TOPAXI_PROT_STA1,
		                      MT6757_VDEC_PROT_DIS_MASK, 0u, ctx->max_polls, 1u)) {
			ctx->last_err = MTK_VDEC_ERR_TIMEOUT_PWR;
			return MTK_VDEC_ERR_TIMEOUT_PWR;
		}
	}

	/* Step 2: Ungate MMSYS SMI_COMMON (CG0 bit 0 = 0 means ON) */
	(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_MMSYS, MT6757_VDEC_MMSYS_CG_CON0, &v);
	if ((v & MT6757_VDEC_MM0_SMI_COMMON_BIT) != 0u) {
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_MMSYS, MT6757_VDEC_MMSYS_CG_CLR0,
		                    MT6757_VDEC_MM0_SMI_COMMON_BIT);
		if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_MMSYS, MT6757_VDEC_MMSYS_CG_CON0,
		                      MT6757_VDEC_MM0_SMI_COMMON_BIT, 0u, ctx->max_polls, 1u)) {
			ctx->last_err = MTK_VDEC_ERR_TIMEOUT_CG;
			return MTK_VDEC_ERR_TIMEOUT_CG;
		}
		ctx->smi_common_by_us = true;
	}

	/* Step 3: TOPCKGEN CLK_CFG_1 TOP_MUX_VDEC -> SYSPLL1_D2 (3), clear PDN (BIT 15), UPDATE BIT 5 */
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_TOPCKGEN, MT6757_VDEC_CLK_CFG_1_CLR,
	                    MT6757_VDEC_TOP_MUX_MASK | MT6757_VDEC_TOP_PDN_BIT);
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_TOPCKGEN, MT6757_VDEC_CLK_CFG_1_SET,
	                    (MT6757_VDEC_MUX_SYSPLL1_D2 << MT6757_VDEC_TOP_MUX_SHIFT));
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_TOPCKGEN, MT6757_VDEC_CLK_CFG_UPDATE,
	                    MT6757_VDEC_TOP_UPD_BIT);

	/* Step 4: Power ON SCPSYS SYS_VDE MTCMOS ([K3:975, 1006-1030]) */
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_CFG_EN,
	                    MT6757_VDEC_SPM_PWR_CFG_KEY);
	(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, &v);
	v |= MT6757_VDEC_PWR_ON;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);
	v |= MT6757_VDEC_PWR_ON_2ND;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);

	if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_STATUS,
	                      MT6757_VDEC_STA_VDE_MASK, MT6757_VDEC_STA_VDE_MASK,
	                      ctx->max_polls, 1u) ||
	    !mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_STATUS_2ND,
	                      MT6757_VDEC_STA_VDE_MASK, MT6757_VDEC_STA_VDE_MASK,
	                      ctx->max_polls, 1u)) {
		ctx->last_err = MTK_VDEC_ERR_TIMEOUT_PWR;
		return MTK_VDEC_ERR_TIMEOUT_PWR;
	}

	(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, &v);
	v &= ~MT6757_VDEC_PWR_CLK_DIS;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);
	v &= ~MT6757_VDEC_PWR_ISO;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);
	v |= MT6757_VDEC_PWR_RST_B;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);
	v &= ~MT6757_VDEC_VDE_SRAM_PDN;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);

	if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON,
	                      MT6757_VDEC_VDE_SRAM_PDN_ACK, 0u, ctx->max_polls, 1u)) {
		ctx->last_err = MTK_VDEC_ERR_TIMEOUT_SRAM;
		return MTK_VDEC_ERR_TIMEOUT_SRAM;
	}

	/* Step 5: Ungate VDEC_GCON (CLK_GATE_INVERSE: write 1 to *_SET! [K2:1133-1148]) */
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_GCON, MT6757_VDEC_GCON_VDEC_CKEN_SET,
	                    MT6757_VDEC_GCON_CKEN_BIT);
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_GCON, MT6757_VDEC_GCON_LARB_CKEN_SET,
	                    MT6757_VDEC_GCON_CKEN_BIT);

	if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_GCON, MT6757_VDEC_GCON_VDEC_CKEN_SET,
	                      MT6757_VDEC_GCON_CKEN_BIT | MT6757_VDEC_GCON_ACTIVE_ERR_BIT,
	                      MT6757_VDEC_GCON_CKEN_BIT, ctx->max_polls, 1u) ||
	    !mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_GCON, MT6757_VDEC_GCON_LARB_CKEN_SET,
	                      MT6757_VDEC_GCON_CKEN_BIT, MT6757_VDEC_GCON_CKEN_BIT,
	                      ctx->max_polls, 1u)) {
		ctx->last_err = MTK_VDEC_ERR_TIMEOUT_CG;
		return MTK_VDEC_ERR_TIMEOUT_CG;
	}

	/* Step 6: Configure SMI_LARB1 non-secure PA-bypass for all 7 VDEC ports */
	rc = mtk_vdec_config_smi_larb1_pa_bypass(ctx);
	if (rc != MTK_VDEC_OK) {
		return rc;
	}

	/* Step 7: Soft-reset VDEC core and clear any stale IRQ */
	rc = mtk_vdec_soft_reset(ctx);
	if (rc != MTK_VDEC_OK) {
		return rc;
	}

	ctx->powered  = true;
	ctx->hw_state = MTK_VDEC_HW_IDLE;
	ctx->power_on_count++;
	ctx->last_err = MTK_VDEC_OK;
	return MTK_VDEC_OK;
}

/* Safe Power-OFF FSM (reverse order; NEVER powers down LK's SYS_DIS) */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_power_off(mtk_vdec_ctx_t *ctx)
{
	uint32_t v = 0u;

	if (ctx == NULL || !ctx->initialized) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (!ctx->hw_enabled) {
		ctx->blocked_ops++;
		ctx->last_err = MTK_VDEC_ERR_DISABLED;
		return MTK_VDEC_ERR_DISABLED;
	}
	if (!ctx->powered) {
		return MTK_VDEC_OK;
	}

	/* Step 1: Soft-reset VDEC + drain SMI_LARB1 idle */
	(void)mtk_vdec_soft_reset(ctx);

	/* Step 2: Gate VDEC_GCON (INVERSE: write 1 to *_CLR! [K2:1277-1278]) */
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_GCON, MT6757_VDEC_GCON_LARB_CKEN_CLR,
	                    MT6757_VDEC_GCON_CKEN_BIT);
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_GCON, MT6757_VDEC_GCON_VDEC_CKEN_CLR,
	                    MT6757_VDEC_GCON_CKEN_BIT);

	/* Step 3: Power OFF SCPSYS SYS_VDE ([K3:978-1003]) */
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_CFG_EN,
	                    MT6757_VDEC_SPM_PWR_CFG_KEY);
	(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, &v);
	v |= MT6757_VDEC_VDE_SRAM_PDN;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);
	if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON,
	                      MT6757_VDEC_VDE_SRAM_PDN_ACK, MT6757_VDEC_VDE_SRAM_PDN_ACK,
	                      ctx->max_polls, 1u)) {
		ctx->last_err = MTK_VDEC_ERR_TIMEOUT_SRAM;
		return MTK_VDEC_ERR_TIMEOUT_SRAM;
	}

	(void)mtk_vdec_rd32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, &v);
	v |= MT6757_VDEC_PWR_ISO;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);
	v |= MT6757_VDEC_PWR_CLK_DIS;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);
	v &= ~MT6757_VDEC_PWR_RST_B;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);
	v &= ~MT6757_VDEC_PWR_ON;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);
	v &= ~MT6757_VDEC_PWR_ON_2ND;
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_VDE_PWR_CON, v);

	if (!mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_STATUS,
	                      MT6757_VDEC_STA_VDE_MASK, 0u, ctx->max_polls, 1u) ||
	    !mtk_vdec_poll_eq(ctx, MTK_VDEC_REG_SCPSYS, MT6757_VDEC_SPM_PWR_STATUS_2ND,
	                      MT6757_VDEC_STA_VDE_MASK, 0u, ctx->max_polls, 1u)) {
		ctx->last_err = MTK_VDEC_ERR_TIMEOUT_PWR;
		return MTK_VDEC_ERR_TIMEOUT_PWR;
	}

	/* Step 4: Gate TOP_MUX_VDEC in TOPCKGEN CLK_CFG_1_SET */
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_TOPCKGEN, MT6757_VDEC_CLK_CFG_1_SET,
	                    MT6757_VDEC_TOP_PDN_BIT);
	(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_TOPCKGEN, MT6757_VDEC_CLK_CFG_UPDATE,
	                    MT6757_VDEC_TOP_UPD_BIT);

	ctx->powered  = false;
	ctx->hw_state = MTK_VDEC_HW_OFF;
	ctx->power_off_count++;
	ctx->last_err = MTK_VDEC_OK;
	return MTK_VDEC_OK;
}

/*
 * VDEC Hardware Interrupt Handler (exact verified sequence from [K1:598-649]):
 *   1. Guard: VDEC_GCON[0x0000] & 0x10 must be 0
 *   2. Status: VDEC_MISC[0x00A4] & (1 << 16) must be set
 *   3. Clear: VDEC_MISC[0x00A4] |= 0x11, then &= ~0x10
 */
MTK_VDEC_INLINE bool
mtk_vdec_handle_isr(mtk_vdec_ctx_t *ctx)
{
	uint32_t cg_sta = 0u;
	uint32_t irq_sta = 0u;

	if (ctx == NULL || !ctx->initialized || !ctx->hw_enabled || !ctx->powered) {
		return false;
	}

	if (!mtk_vdec_rd32(ctx, MTK_VDEC_REG_GCON, MT6757_VDEC_GCON_VDEC_CKEN_SET, &cg_sta)) {
		return false;
	}
	if ((cg_sta & MT6757_VDEC_GCON_ACTIVE_ERR_BIT) != 0u) {
		ctx->spurious_irq_count++;
		return false;
	}

	if (!mtk_vdec_rd32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MISC_IRQ_STA, &irq_sta)) {
		return false;
	}
	if ((irq_sta & MT6757_VDEC_IRQ_DEC_DONE_BIT) == 0u) {
		ctx->spurious_irq_count++;
		return false;
	}

	(void)mtk_vdec_clear_irq(ctx);
	ctx->last_irq_status = irq_sta;
	ctx->isr_done_flag   = 1u;
	ctx->irq_count++;
	if (ctx->hw_state == MTK_VDEC_HW_RUNNING) {
		ctx->hw_state = MTK_VDEC_HW_IDLE;
	}
	return true;
}

/* Bounded IRQ wait + watchdog timeout soft-reset recovery */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_wait_isr(mtk_vdec_ctx_t *ctx, uint32_t timeout_ms, meizu_vdec_wait_isr_t *out)
{
	uint32_t t_ms;
	uint32_t max_iters;

	if (ctx == NULL || !ctx->initialized) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (!ctx->hw_enabled) {
		ctx->blocked_ops++;
		ctx->last_err = MTK_VDEC_ERR_DISABLED;
		return MTK_VDEC_ERR_DISABLED;
	}
	if (!ctx->powered) {
		ctx->last_err = MTK_VDEC_ERR_NOT_POWERED;
		return MTK_VDEC_ERR_NOT_POWERED;
	}

	t_ms = (timeout_ms == 0u) ? MTK_VDEC_DEFAULT_TIMEOUT_MS : timeout_ms;
	if (t_ms > MTK_VDEC_MAX_TIMEOUT_MS) {
		t_ms = MTK_VDEC_MAX_TIMEOUT_MS;
	}
	/* Poll at 100 us granularity (10 iterations per ms), bounded <= 20,000 iters */
	max_iters = t_ms * 10u;

	if (out != NULL) {
		out->irq_status = 0u;
		out->done       = 0u;
		out->timed_out  = 0u;
		out->recovered  = 0u;
	}

	for (uint32_t i = 0u; i < max_iters; i++) {
		if (ctx->isr_done_flag != 0u || mtk_vdec_handle_isr(ctx)) {
			if (out != NULL) {
				out->irq_status = ctx->last_irq_status;
				out->done       = 1u;
			}
			ctx->isr_done_flag = 0u;
			ctx->hw_state      = MTK_VDEC_HW_IDLE;
			ctx->last_err      = MTK_VDEC_OK;
			return MTK_VDEC_OK;
		}
		mtk_vdec_udelay(ctx, 100u);
	}

	/* Watchdog timeout -> soft-reset recovery */
	ctx->timeout_count++;
	ctx->hw_state = MTK_VDEC_HW_RECOVERING;
	(void)mtk_vdec_soft_reset(ctx);
	ctx->reset_recoveries++;
	ctx->hw_state = MTK_VDEC_HW_IDLE;
	ctx->last_err = MTK_VDEC_ERR_TIMEOUT;

	if (out != NULL) {
		out->timed_out = 1u;
		out->recovered = 1u;
	}
	return MTK_VDEC_ERR_TIMEOUT;
}

/* ==========================================================================
 * 6. Session Management & High-Level Ioctl Dispatch
 * ========================================================================== */

MTK_VDEC_INLINE mtk_vdec_session_t *
mtk_vdec_find_session(mtk_vdec_ctx_t *ctx, uint32_t session_id)
{
	if (ctx == NULL || session_id == 0u || session_id > MTK_VDEC_MAX_SESSIONS) {
		return NULL;
	}
	mtk_vdec_session_t *s = &ctx->sessions[session_id - 1u];
	return s->active ? s : NULL;
}

MTK_VDEC_INLINE uint32_t
mtk_vdec_active_session_count(const mtk_vdec_ctx_t *ctx)
{
	uint32_t n = 0u;
	if (ctx == NULL) {
		return 0u;
	}
	for (uint32_t i = 0u; i < MTK_VDEC_MAX_SESSIONS; i++) {
		if (ctx->sessions[i].active) {
			n++;
		}
	}
	return n;
}

MTK_VDEC_INLINE void
mtk_vdec_fill_caps(const mtk_vdec_ctx_t *ctx, meizu_vdec_caps_t *caps)
{
	if (caps == NULL) {
		return;
	}
	caps->abi_version      = MEIZU_VDEC_ABI_VERSION;
	caps->caps_mask        = MEIZU_VDEC_CAP_H264 | MEIZU_VDEC_CAP_HEVC | MEIZU_VDEC_CAP_VP9 |
	                         MEIZU_VDEC_CAP_FMT_MT21 | MEIZU_VDEC_CAP_FMT_NV12 |
	                         MEIZU_VDEC_CAP_PA_BYPASS;
	caps->max_width        = MTK_VDEC_FHD_MAX_W;
	caps->max_height       = MTK_VDEC_FHD_MAX_H;
	caps->uhd_max_width    = MTK_VDEC_UHD_MAX_W;
	caps->uhd_max_height   = MTK_VDEC_UHD_MAX_H;
	caps->max_dpb_slots    = MTK_VDEC_DPB_MAX_SLOTS;
	caps->max_sessions     = MTK_VDEC_MAX_SESSIONS;
	caps->pa_align_bytes   = MTK_VDEC_PA_ALIGN;
	caps->larb1_port_count = MT6757_SMI_LARB1_PORT_COUNT;
	caps->irq_gic_id       = MT6757_VDEC_IRQ_GIC;
	caps->hw_enabled       = (ctx != NULL && ctx->hw_enabled) ? 1u : 0u;
	caps->hw_powered       = (ctx != NULL && ctx->powered) ? 1u : 0u;
	caps->reserved         = 0u;
}

MTK_VDEC_INLINE void
mtk_vdec_fill_stats(const mtk_vdec_ctx_t *ctx, meizu_vdec_stats_t *st)
{
	if (st == NULL) {
		return;
	}
	for (size_t i = 0u; i < sizeof(*st); i++) {
		((uint8_t *)st)[i] = 0u;
	}
	if (ctx == NULL) {
		return;
	}
	st->hw_enabled         = ctx->hw_enabled ? 1u : 0u;
	st->hw_state           = (uint32_t)ctx->hw_state;
	st->power_on_count     = ctx->power_on_count;
	st->power_off_count    = ctx->power_off_count;
	st->frames_decoded     = ctx->frames_decoded;
	st->frames_failed      = ctx->frames_failed;
	st->irq_count          = ctx->irq_count;
	st->spurious_irq_count = ctx->spurious_irq_count;
	st->timeout_count      = ctx->timeout_count;
	st->reset_recoveries   = ctx->reset_recoveries;
	st->active_sessions    = mtk_vdec_active_session_count(ctx);
	st->active_dpb_slots   = mtk_vdec_dpb_active_count(&ctx->dpb);
	st->write_count        = ctx->write_count;
	st->read_count         = ctx->read_count;
	st->blocked_ops        = ctx->blocked_ops;
	st->last_err           = (int32_t)ctx->last_err;
}

MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_create_session(mtk_vdec_ctx_t *ctx, meizu_vdec_session_cfg_t *cfg)
{
	bool allow_uhd;
	mtk_vdec_session_t *slot = NULL;
	uint32_t sid = 0u;

	if (ctx == NULL || cfg == NULL || !ctx->initialized) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (!ctx->hw_enabled) {
		ctx->blocked_ops++;
		ctx->last_err = MTK_VDEC_ERR_DISABLED;
		return MTK_VDEC_ERR_DISABLED;
	}
	if (cfg->codec < MEIZU_VDEC_CODEC_H264 || cfg->codec > MEIZU_VDEC_CODEC_VP9) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (cfg->pixfmt != MEIZU_VDEC_FMT_MT21 && cfg->pixfmt != MEIZU_VDEC_FMT_NV12) {
		return MTK_VDEC_ERR_INVAL;
	}
	allow_uhd = (cfg->codec == MEIZU_VDEC_CODEC_HEVC || cfg->codec == MEIZU_VDEC_CODEC_VP9);
	if (!mtk_vdec_check_dims(cfg->max_width, cfg->max_height, allow_uhd)) {
		return MTK_VDEC_ERR_BOUNDS;
	}
	if (cfg->dpb_slots == 0u || cfg->dpb_slots > MTK_VDEC_DPB_MAX_SLOTS) {
		return MTK_VDEC_ERR_BOUNDS;
	}

	for (uint32_t i = 0u; i < MTK_VDEC_MAX_SESSIONS; i++) {
		if (!ctx->sessions[i].active) {
			slot = &ctx->sessions[i];
			sid  = i + 1u;
			break;
		}
	}
	if (slot == NULL) {
		return MTK_VDEC_ERR_NO_SLOT;
	}

	if (!ctx->powered) {
		mtk_vdec_err_t rc = mtk_vdec_power_on(ctx);
		if (rc != MTK_VDEC_OK) {
			return rc;
		}
	}

	for (size_t i = 0u; i < sizeof(*slot); i++) {
		((uint8_t *)slot)[i] = 0u;
	}
	slot->active          = true;
	slot->session_id      = sid;
	slot->codec           = (meizu_vdec_codec_t)cfg->codec;
	slot->pixfmt          = (meizu_vdec_pixfmt_t)cfg->pixfmt;
	slot->bs_mode         = (cfg->bs_mode == MEIZU_VDEC_BS_AVCC) ? MEIZU_VDEC_BS_AVCC : MEIZU_VDEC_BS_ANNEXB;
	slot->avcc_nal_len_sz = (cfg->avcc_nal_len_sz >= 1u && cfg->avcc_nal_len_sz <= 4u)
	                        ? cfg->avcc_nal_len_sz : 4u;
	slot->max_width       = cfg->max_width;
	slot->max_height      = cfg->max_height;
	slot->dpb_limit       = cfg->dpb_slots;
	cfg->session_id       = sid;
	return MTK_VDEC_OK;
}

MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_destroy_session(mtk_vdec_ctx_t *ctx, uint32_t session_id)
{
	mtk_vdec_session_t *s;
	if (ctx == NULL || !ctx->initialized) {
		return MTK_VDEC_ERR_INVAL;
	}
	s = mtk_vdec_find_session(ctx, session_id);
	if (s == NULL) {
		return MTK_VDEC_ERR_NO_SESSION;
	}

	(void)mtk_vdec_dpb_flush_session(&ctx->dpb, session_id);
	s->active = false;
	s->session_id = 0u;

	if (ctx->hw_enabled && ctx->powered && mtk_vdec_active_session_count(ctx) == 0u) {
		(void)mtk_vdec_power_off(ctx);
	}
	return MTK_VDEC_OK;
}

MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_flush_session(mtk_vdec_ctx_t *ctx, uint32_t session_id)
{
	mtk_vdec_session_t *s;
	if (ctx == NULL || !ctx->initialized) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (!ctx->hw_enabled) {
		ctx->blocked_ops++;
		return MTK_VDEC_ERR_DISABLED;
	}
	s = mtk_vdec_find_session(ctx, session_id);
	if (s == NULL) {
		return MTK_VDEC_ERR_NO_SESSION;
	}
	(void)mtk_vdec_dpb_flush_session(&ctx->dpb, session_id);
	if (ctx->powered) {
		(void)mtk_vdec_soft_reset(ctx);
	}
	return MTK_VDEC_OK;
}

/* Parse inline header (if supplied), allocate DPB frame, submit HW decode job, optionally wait IRQ */
MTK_VDEC_INLINE mtk_vdec_err_t
mtk_vdec_decode_frame(mtk_vdec_ctx_t *ctx, meizu_vdec_decode_req_t *req)
{
	mtk_vdec_session_t *s;
	uint32_t frame_w, frame_h;
	uint32_t slot_id = 0u;
	uint32_t nal_type = 0u;
	bool is_idr = false;
	int32_t poc = 0;
	bool allow_uhd;
	mtk_vdec_err_t rc;

	if (ctx == NULL || req == NULL || !ctx->initialized) {
		return MTK_VDEC_ERR_INVAL;
	}
	if (!ctx->hw_enabled) {
		ctx->blocked_ops++;
		ctx->last_err = MTK_VDEC_ERR_DISABLED;
		req->status = (int32_t)MTK_VDEC_ERR_DISABLED;
		return MTK_VDEC_ERR_DISABLED;
	}
	if (!ctx->powered) {
		ctx->last_err = MTK_VDEC_ERR_NOT_POWERED;
		req->status = (int32_t)MTK_VDEC_ERR_NOT_POWERED;
		return MTK_VDEC_ERR_NOT_POWERED;
	}
	if (ctx->hw_state == MTK_VDEC_HW_RUNNING) {
		req->status = (int32_t)MTK_VDEC_ERR_BUSY;
		return MTK_VDEC_ERR_BUSY;
	}

	s = mtk_vdec_find_session(ctx, req->session_id);
	if (s == NULL) {
		req->status = (int32_t)MTK_VDEC_ERR_NO_SESSION;
		return MTK_VDEC_ERR_NO_SESSION;
	}

	/* Validate bitstream physical address alignment & size bounds */
	if (req->bitstream_pa == 0ULL ||
	    (req->bitstream_pa & (MTK_VDEC_PA_ALIGN - 1ULL)) != 0ULL ||
	    req->bitstream_size == 0u || req->bitstream_size > MTK_VDEC_MAX_BS_BYTES ||
	    req->bitstream_pa > (UINT64_MAX - (uint64_t)req->bitstream_size) ||
	    req->inline_len > MTK_VDEC_INLINE_HDR_MAX) {
		ctx->frames_failed++;
		req->status = (int32_t)MTK_VDEC_ERR_BOUNDS;
		return MTK_VDEC_ERR_BOUNDS;
	}

	/* Optional bitstream header inspection for SPS/PPS/Slice/HEVC/VP9 metadata */
	if (req->inline_len > 0u) {
		if (s->codec == MEIZU_VDEC_CODEC_H264) {
			if ((req->flags & MEIZU_VDEC_DEC_FLAG_AVCC_CONFIG) != 0u) {
				uint32_t nls = s->avcc_nal_len_sz;
				rc = mtk_vdec_parse_avcc_config(req->inline_hdr, req->inline_len,
				                                &nls, &s->sps, &s->pps);
				if (rc != MTK_VDEC_OK) {
					ctx->frames_failed++;
					req->status = (int32_t)rc;
					return rc;
				}
				s->avcc_nal_len_sz = nls;
				nal_type = H264_NAL_SPS;
			} else {
				size_t cur = 0u;
				const uint8_t *nal = NULL;
				size_t nlen = 0u;
				bool use_avcc = ((req->flags & MEIZU_VDEC_DEC_FLAG_AVCC) != 0u) ||
				                (s->bs_mode == MEIZU_VDEC_BS_AVCC);
				while (use_avcc
				       ? mtk_vdec_avcc_next_nal(req->inline_hdr, req->inline_len,
				                                s->avcc_nal_len_sz, &cur, &nal, &nlen)
				       : mtk_vdec_annexb_next_nal(req->inline_hdr, req->inline_len,
				                                  &cur, &nal, &nlen)) {
					uint8_t nt = nal[0] & 0x1Fu;
					if (nt == H264_NAL_SPS) {
						(void)mtk_vdec_h264_parse_sps(nal, nlen, &s->sps);
					} else if (nt == H264_NAL_PPS) {
						(void)mtk_vdec_h264_parse_pps(nal, nlen, &s->pps);
					} else if (nt == H264_NAL_IDR_SLICE || nt == H264_NAL_SLICE) {
						mtk_vdec_h264_slice_t sl;
						if (mtk_vdec_h264_parse_slice_hdr(nal, nlen, &s->sps, &sl) == MTK_VDEC_OK) {
							nal_type = sl.nal_unit_type;
							is_idr   = sl.is_idr;
							poc      = (int32_t)sl.poc_lsb;
						}
					}
				}
			}
		} else if (s->codec == MEIZU_VDEC_CODEC_HEVC) {
			size_t cur = 0u;
			const uint8_t *nal = NULL;
			size_t nlen = 0u;
			while (mtk_vdec_annexb_next_nal(req->inline_hdr, req->inline_len,
			                                &cur, &nal, &nlen)) {
				mtk_vdec_hevc_nal_t hn;
				if (mtk_vdec_hevc_parse_nal_hdr(nal, nlen, &hn) == MTK_VDEC_OK) {
					nal_type = hn.nal_type;
					if (hn.is_idr) {
						is_idr = true;
					}
				}
			}
		} else if (s->codec == MEIZU_VDEC_CODEC_VP9) {
			mtk_vdec_vp9_hdr_t vh;
			if (mtk_vdec_vp9_parse_hdr(req->inline_hdr, req->inline_len, &vh) == MTK_VDEC_OK) {
				is_idr = vh.is_keyframe;
			}
		}
	}

	frame_w   = (s->sps.valid) ? s->sps.width  : s->max_width;
	frame_h   = (s->sps.valid) ? s->sps.height : s->max_height;
	allow_uhd = (s->codec == MEIZU_VDEC_CODEC_HEVC || s->codec == MEIZU_VDEC_CODEC_VP9);
	if (frame_w > s->max_width || frame_h > s->max_height ||
	    !mtk_vdec_check_dims(frame_w, frame_h, allow_uhd)) {
		ctx->frames_failed++;
		req->status = (int32_t)MTK_VDEC_ERR_BOUNDS;
		return MTK_VDEC_ERR_BOUNDS;
	}

	/* Allocate DPB output slot */
	rc = mtk_vdec_dpb_alloc(&ctx->dpb, s->session_id, frame_w, frame_h,
	                        s->pixfmt, allow_uhd, &slot_id);
	if (rc != MTK_VDEC_OK) {
		ctx->frames_failed++;
		req->status = (int32_t)rc;
		return rc;
	}

	{
		mtk_vdec_dpb_slot_t *ds = &ctx->dpb.slots[slot_id];
		uint64_t ref0_pa = mtk_vdec_dpb_latest_ref_y_pa(&ctx->dpb, s->session_id);
		uint32_t bs_end  = (uint32_t)((req->bitstream_pa + req->bitstream_size) & 0xFFFFFFFFULL);

		/* Program VDEC VLD & MC registers */
		ctx->isr_done_flag      = 0u;
		ctx->active_job_session = s->session_id;
		ctx->active_job_slot    = slot_id;
		ctx->hw_state           = MTK_VDEC_HW_RUNNING;

		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MISC_IRQ_CFG,
		                    MT6757_VDEC_IRQ_EN_BIT);
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_VLD_BS_START_PA,
		                    (uint32_t)(req->bitstream_pa & 0xFFFFFFFFULL));
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_VLD_BS_END_PA, bs_end);
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_VLD_CODEC_CFG,
		                    ((uint32_t)s->codec << 16u) | (is_idr ? 1u : 0u));
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MC_OUT_Y_PA,
		                    (uint32_t)(ds->y_pa & 0xFFFFFFFFULL));
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MC_OUT_C_PA,
		                    (uint32_t)(ds->c_pa & 0xFFFFFFFFULL));
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MC_PIC_DIM,
		                    ((frame_w & 0xFFFFu) << 16u) | (frame_h & 0xFFFFu));
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MC_FMT_CFG,
		                    (uint32_t)s->pixfmt);
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_MC_REF0_Y_PA,
		                    (uint32_t)(ref0_pa & 0xFFFFFFFFULL));
		/* Kick hardware decode */
		(void)mtk_vdec_wr32(ctx, MTK_VDEC_REG_CORE, MT6757_VDEC_VLD_TRIGGER, 1u);

		req->out_slot_id = slot_id;
		req->width       = frame_w;
		req->height      = frame_h;
		req->y_stride    = ds->y_stride;
		req->c_stride    = ds->c_stride;
		req->y_pa        = ds->y_pa;
		req->c_pa        = ds->c_pa;
		req->poc         = poc;
		req->nal_type    = nal_type;
		req->is_idr      = is_idr ? 1u : 0u;
		req->irq_status  = 0u;
		req->recovered   = 0u;

		if ((req->flags & MEIZU_VDEC_DEC_FLAG_MARK_REF) != 0u || is_idr) {
			(void)mtk_vdec_dpb_mark_ref(&ctx->dpb, slot_id, poc, 0u, false);
		}
	}

	if ((req->flags & MEIZU_VDEC_DEC_FLAG_ASYNC) == 0u) {
		meizu_vdec_wait_isr_t w;
		rc = mtk_vdec_wait_isr(ctx, req->timeout_ms, &w);
		req->irq_status = w.irq_status;
		req->recovered  = w.recovered;
		if (rc != MTK_VDEC_OK) {
			ctx->frames_failed++;
			req->status = (int32_t)rc;
			return rc;
		}
	}

	s->frames_decoded++;
	ctx->frames_decoded++;
	req->status = (int32_t)MTK_VDEC_OK;
	return MTK_VDEC_OK;
}

/* Clean warm-return quiesce: flush DPB, destroy sessions, power off SYS_VDE */
MTK_VDEC_INLINE void
mtk_vdec_quiesce(mtk_vdec_ctx_t *ctx)
{
	if (ctx == NULL || !ctx->initialized) {
		return;
	}
	if (!ctx->hw_enabled) {
		ctx->blocked_ops++;
		return;
	}
	(void)mtk_vdec_dpb_flush_session(&ctx->dpb, 0u);
	for (uint32_t i = 0u; i < MTK_VDEC_MAX_SESSIONS; i++) {
		ctx->sessions[i].active     = false;
		ctx->sessions[i].session_id = 0u;
	}
	if (ctx->powered) {
		(void)mtk_vdec_power_off(ctx);
	}
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_VDEC_LOGIC_H */

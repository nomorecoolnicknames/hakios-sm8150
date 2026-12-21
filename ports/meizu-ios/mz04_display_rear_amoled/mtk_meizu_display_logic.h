/*
 * mtk_meizu_display_logic.h
 *
 * Pure freestanding C11 display hardware logic for:
 *   - Meizu PRO 7 Standard (pro7s / M1792L, MT6757CD Helio P25):
 *       Primary 5.2" 1080x1920 Samsung AMOLED (d53g_fhd_dsi_cmd_sec) on DSI0 (Command Mode)
 *       Rear 1.91"/2.0" 240x536 AMOLED (rm67162_hvga_vdo_m1791) on DSI1 (Command Mode)
 *   - Meizu MX6 (m95 / m685, MT6797 Helio X20):
 *       Primary 5.5" 1080x1920 Sharp IPS (ft8716_fhd_vdo_sharp) on DSI0 (Burst Video Mode)
 *       DISP_PWM backlight controller @ 0x1100f000
 *
 * Verified against real stock DTBs (pro7s-stock-boot-dtb.dts, mx6-stock-boot-dtb.dts)
 * and vendor kernels (pro7s-kernel-lts44 / mt6757, meizu_mx6_m95 / mt6797).
 *
 * Compiles cleanly under both XNU-8796 (-DKERNEL -ffreestanding) and host C11
 * (-std=c11 -Wall -Wextra -Werror -Wpedantic).
 *
 * SAFETY: All MMIO writes go through an explicit opt-in gate in caller drivers
 * (meizu_fb=1|2, meizu_rear_amoled=1; default 0). Zero secrets, zero gamepad code.
 */

#ifndef MTK_MEIZU_DISPLAY_LOGIC_H
#define MTK_MEIZU_DISPLAY_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Verified SoC Physical Register Bases & GIC SPI IRQs (from stock DTBs)
 * ============================================================================ */

typedef enum {
	MTK_SOC_NONE = 0,
	MTK_SOC_MT6757_PRO7 = 1, /* Meizu PRO 7 (MT6757CD / Helio P25) */
	MTK_SOC_MT6797_MX6  = 2, /* Meizu MX6   (MT6797   / Helio X20) */
} mtk_soc_id_t;

typedef enum {
	MTK_DSI_MODE_CMD        = 0, /* Command Mode (PRO 7 main & rear AMOLED) */
	MTK_DSI_MODE_SYNC_PULSE = 1,
	MTK_DSI_MODE_SYNC_EVENT = 2,
	MTK_DSI_MODE_BURST_VDO  = 3, /* Burst Video Mode (MX6 Sharp IPS) */
} mtk_dsi_mode_t;

typedef enum {
	MTK_BL_TYPE_NONE     = 0,
	MTK_BL_TYPE_DCS_0X51 = 1, /* MIPI DCS 0x51 (PRO 7 main & rear AMOLED) */
	MTK_BL_TYPE_DISP_PWM = 2, /* DISP_PWM hardware block (MX6 MT6797) */
} mtk_backlight_type_t;

/* MT6757 (Meizu PRO 7) verified bases — pro7s-stock-boot-dtb.dts:2841,3352-3600 */
#define MT6757_MMSYS_BASE       0x14000000ULL
#define MT6757_DISP_OVL0_BASE   0x1400B000ULL
#define MT6757_DISP_OVL1_BASE   0x1400C000ULL
#define MT6757_DISP_OVL0_2L_BASE 0x1400D000ULL
#define MT6757_DISP_OVL1_2L_BASE 0x1400E000ULL
#define MT6757_DISP_RDMA0_BASE  0x1400F000ULL
#define MT6757_DISP_RDMA1_BASE  0x14010000ULL
#define MT6757_DISP_RDMA2_BASE  0x14011000ULL
#define MT6757_DSI0_BASE        0x14022000ULL
#define MT6757_DSI1_BASE        0x14023000ULL
#define MT6757_DPI0_BASE        0x14024000ULL
#define MT6757_MM_MUTEX_BASE    0x14025000ULL
#define MT6757_DISP_PWM_BASE    0x1100E000ULL
#define MT6757_MIPI_TX0_BASE    0x10215000ULL
#define MT6757_MIPI_TX1_BASE    0x10216000ULL

/* MT6757 GIC SPI interrupt numbers (add +32 for GIC INTID) */
#define MT6757_IRQ_OVL0         0xBCU /* 188 */
#define MT6757_IRQ_OVL1         0xBDU /* 189 */
#define MT6757_IRQ_OVL0_2L      0xBEU /* 190 */
#define MT6757_IRQ_OVL1_2L      0xBFU /* 191 */
#define MT6757_IRQ_RDMA0        0xC0U /* 192 */
#define MT6757_IRQ_RDMA1        0xC1U /* 193 */
#define MT6757_IRQ_DSI0         0xD2U /* 210 */
#define MT6757_IRQ_DSI1         0xD3U /* 211 */
#define MT6757_IRQ_MUTEX        0xB1U /* 177 */
#define MT6757_EINT_DSI_TE      0x2CU /* 44 (pro7s-stock-boot-dtb.dts:4236) */

/* MT6797 (Meizu MX6) verified bases — mx6-stock-boot-dtb.dts:3181,3718-3960 */
#define MT6797_MMSYS_BASE       0x14000000ULL
#define MT6797_DISP_OVL0_BASE   0x1400B000ULL
#define MT6797_DISP_OVL1_BASE   0x1400C000ULL
#define MT6797_DISP_OVL0_2L_BASE 0x1400D000ULL
#define MT6797_DISP_OVL1_2L_BASE 0x1400E000ULL
#define MT6797_DISP_RDMA0_BASE  0x1400F000ULL
#define MT6797_DISP_RDMA1_BASE  0x14010000ULL
#define MT6797_DSI0_BASE        0x1401C000ULL
#define MT6797_DSI1_BASE        0x1401D000ULL
#define MT6797_MM_MUTEX_BASE    0x1401F000ULL
#define MT6797_DISP_PWM_BASE    0x1100F000ULL

/* MT6797 GIC SPI interrupt numbers */
#define MT6797_IRQ_OVL0         0xD5U /* 213 */
#define MT6797_IRQ_OVL1         0xD6U /* 214 */
#define MT6797_IRQ_OVL0_2L      0xD7U /* 215 */
#define MT6797_IRQ_OVL1_2L      0xD8U /* 216 */
#define MT6797_IRQ_RDMA0        0xD9U /* 217 */
#define MT6797_IRQ_RDMA1        0xDAU /* 218 */
#define MT6797_IRQ_DSI0         0xE5U /* 229 */
#define MT6797_IRQ_DSI1         0xE6U /* 230 */
#define MT6797_IRQ_MUTEX        0xCAU /* 202 */

/* Stock bootloader VRAM carveout (both pro7s & mx6 DTBs: 0x17bb000 = 24,883,200 B) */
#define MEIZU_STOCK_VRAM_SIZE   0x017BB000ULL
#define MEIZU_PRIMARY_WIDTH     1080U
#define MEIZU_PRIMARY_HEIGHT    1920U
#define MEIZU_PRIMARY_STRIDE_32 4352U /* ALIGN_UP(1080, 32) * 4 = 1088 * 4 */

/* PRO 7 Rear AMOLED RM67162 geometry (rm67162_hvga_vdo_m1791.c:69-81) */
#define MEIZU_REAR_WIDTH        240U
#define MEIZU_REAR_HEIGHT       536U
#define MEIZU_REAR_PHYS_W_MM    20U
#define MEIZU_REAR_PHYS_H_MM    42U
#define MEIZU_REAR_DPI          320U
#define MEIZU_REAR_BL_MIN       10U
#define MEIZU_REAR_BL_MAX       255U
#define MEIZU_REAR_PIXELS       (MEIZU_REAR_WIDTH * MEIZU_REAR_HEIGHT)
#define MEIZU_REAR_RGB565_BYTES (MEIZU_REAR_PIXELS * 2U) /* 257,280 B */
#define MEIZU_REAR_BGRA_BYTES   (MEIZU_REAR_PIXELS * 4U) /* 514,560 B */

typedef struct {
	mtk_soc_id_t         soc_id;
	const char          *name;
	uint64_t             mmsys_base;
	uint64_t             ovl0_base;
	uint64_t             ovl1_base;
	uint64_t             ovl0_2l_base;
	uint64_t             ovl1_2l_base;
	uint64_t             rdma0_base;
	uint64_t             rdma1_base;
	uint64_t             dsi0_base;
	uint64_t             dsi1_base;
	uint64_t             mutex_base;
	uint64_t             disp_pwm_base;
	uint32_t             irq_rdma0;
	uint32_t             irq_rdma1;
	uint32_t             irq_dsi0;
	uint32_t             irq_dsi1;
	uint32_t             irq_mutex;
	mtk_dsi_mode_t       primary_dsi_mode;
	mtk_backlight_type_t primary_bl_type;
	bool                 has_rear_amoled;
	bool                 mutex_v2_split_mod; /* true on MT6757, false on MT6797 */
} mtk_soc_disp_profile_t;

static inline mtk_soc_disp_profile_t
mtk_disp_get_soc_profile(mtk_soc_id_t soc)
{
	mtk_soc_disp_profile_t p;

	if (soc == MTK_SOC_MT6797_MX6) {
		p.soc_id             = MTK_SOC_MT6797_MX6;
		p.name               = "Meizu MX6 (MT6797)";
		p.mmsys_base         = MT6797_MMSYS_BASE;
		p.ovl0_base          = MT6797_DISP_OVL0_BASE;
		p.ovl1_base          = MT6797_DISP_OVL1_BASE;
		p.ovl0_2l_base       = MT6797_DISP_OVL0_2L_BASE;
		p.ovl1_2l_base       = MT6797_DISP_OVL1_2L_BASE;
		p.rdma0_base         = MT6797_DISP_RDMA0_BASE;
		p.rdma1_base         = MT6797_DISP_RDMA1_BASE;
		p.dsi0_base          = MT6797_DSI0_BASE;
		p.dsi1_base          = MT6797_DSI1_BASE;
		p.mutex_base         = MT6797_MM_MUTEX_BASE;
		p.disp_pwm_base      = MT6797_DISP_PWM_BASE;
		p.irq_rdma0          = MT6797_IRQ_RDMA0;
		p.irq_rdma1          = MT6797_IRQ_RDMA1;
		p.irq_dsi0           = MT6797_IRQ_DSI0;
		p.irq_dsi1           = MT6797_IRQ_DSI1;
		p.irq_mutex          = MT6797_IRQ_MUTEX;
		p.primary_dsi_mode   = MTK_DSI_MODE_BURST_VDO;
		p.primary_bl_type    = MTK_BL_TYPE_DISP_PWM;
		p.has_rear_amoled    = false;
		p.mutex_v2_split_mod = false;
	} else {
		p.soc_id             = MTK_SOC_MT6757_PRO7;
		p.name               = "Meizu PRO 7 (MT6757CD)";
		p.mmsys_base         = MT6757_MMSYS_BASE;
		p.ovl0_base          = MT6757_DISP_OVL0_BASE;
		p.ovl1_base          = MT6757_DISP_OVL1_BASE;
		p.ovl0_2l_base       = MT6757_DISP_OVL0_2L_BASE;
		p.ovl1_2l_base       = MT6757_DISP_OVL1_2L_BASE;
		p.rdma0_base         = MT6757_DISP_RDMA0_BASE;
		p.rdma1_base         = MT6757_DISP_RDMA1_BASE;
		p.dsi0_base          = MT6757_DSI0_BASE;
		p.dsi1_base          = MT6757_DSI1_BASE;
		p.mutex_base         = MT6757_MM_MUTEX_BASE;
		p.disp_pwm_base      = MT6757_DISP_PWM_BASE;
		p.irq_rdma0          = MT6757_IRQ_RDMA0;
		p.irq_rdma1          = MT6757_IRQ_RDMA1;
		p.irq_dsi0           = MT6757_IRQ_DSI0;
		p.irq_dsi1           = MT6757_IRQ_DSI1;
		p.irq_mutex          = MT6757_IRQ_MUTEX;
		p.primary_dsi_mode   = MTK_DSI_MODE_CMD;
		p.primary_bl_type    = MTK_BL_TYPE_DCS_0X51;
		p.has_rear_amoled    = true;
		p.mutex_v2_split_mod = true;
	}
	return p;
}

/* ============================================================================
 * 2. Exact Register Offsets & Bitfields (MT6757 & MT6797)
 * ============================================================================ */

/* --- DISP_OVL (identical core offsets on MT6757 ddp_reg_ovl.h & MT6797 ddp_reg.h) --- */
#define MTK_OVL_STA                 0x000U
#define MTK_OVL_INTEN               0x004U
#define MTK_OVL_INTSTA              0x008U
#define MTK_OVL_EN                  0x00CU
#define MTK_OVL_TRIG                0x010U
#define MTK_OVL_RST                 0x014U
#define MTK_OVL_ROI_SIZE            0x020U
#define MTK_OVL_DATAPATH_CON        0x024U
#define MTK_OVL_ROI_BGCLR           0x028U
#define MTK_OVL_SRC_CON             0x02CU

#define MTK_OVL_LN_CON(n)           (0x030U + 0x20U * (uint32_t)(n))
#define MTK_OVL_LN_SRCKEY(n)        (0x034U + 0x20U * (uint32_t)(n))
#define MTK_OVL_LN_SRC_SIZE(n)      (0x038U + 0x20U * (uint32_t)(n))
#define MTK_OVL_LN_OFFSET(n)        (0x03CU + 0x20U * (uint32_t)(n))
#define MTK_OVL_LN_PITCH(n)         (0x044U + 0x20U * (uint32_t)(n))
#define MTK_OVL_LN_TILE(n)          (0x048U + 0x20U * (uint32_t)(n))
#define MTK_OVL_LN_CLIP(n)          (0x04CU + 0x20U * (uint32_t)(n))
#define MTK_OVL_LN_ADDR(n)          (0xF40U + 0x20U * (uint32_t)(n))

#define MTK_OVL_L0_CON              0x030U
#define MTK_OVL_L0_SRC_SIZE         0x038U
#define MTK_OVL_L0_OFFSET           0x03CU
#define MTK_OVL_L0_PITCH            0x044U
#define MTK_OVL_L0_ADDR             0xF40U

/* OVL_EN bitfields */
#define MTK_OVL_EN_ENABLE           (1U << 0)
#define MTK_OVL_EN_FORCE_COMMIT     (1U << 21)
#define MTK_OVL_EN_BYPASS_SHADOW    (1U << 22)

/* OVL_SRC_CON bitfields */
#define MTK_OVL_SRC_CON_L0_EN       (1U << 0)
#define MTK_OVL_SRC_CON_L1_EN       (1U << 1)
#define MTK_OVL_SRC_CON_L2_EN       (1U << 2)
#define MTK_OVL_SRC_CON_L3_EN       (1U << 3)

/* OVL_Ln_CON bitfields (ddp_reg_ovl.h:109-121) */
#define MTK_OVL_LCON_ALPHA_MASK     0x000000FFU
#define MTK_OVL_LCON_AEN            (1U << 8)   /* Per-pixel alpha enable — MUST be 0 for BGRX! */
#define MTK_OVL_LCON_VFLIP          (1U << 9)
#define MTK_OVL_LCON_HFLIP          (1U << 10)
#define MTK_OVL_LCON_CFMT_SHIFT     12U
#define MTK_OVL_LCON_CFMT_MASK      (0xFU << 12)
#define MTK_OVL_LCON_CLRFMT_MAN     (1U << 23)
#define MTK_OVL_LCON_BTSW           (1U << 24)  /* Byte swap */
#define MTK_OVL_LCON_RGB_SWAP       (1U << 25)
#define MTK_OVL_LCON_SKEN           (1U << 30)

/* OVL CFMT encodings (from MT6757 ddp_info.h:82-88 & ddp_ovl.c:443-455) */
#define MTK_OVL_CFMT_RGB565         0U /* btsw=0 */
#define MTK_OVL_CFMT_RGB888         1U /* btsw=1 for RGB888, 0 for BGR888 */
#define MTK_OVL_CFMT_BGRA8888       2U /* btsw=0 for BGRA8888, 1 for RGBA8888 */
#define MTK_OVL_CFMT_ARGB8888       3U /* btsw=1 for ARGB8888 */

#define MTK_OVL_LPITCH_MASK         0x0000FFFFU

/* --- DISP_RDMA (MT6757 ddp_reg.h:1897-2025 & MT6797 ddp_reg.h) --- */
#define MTK_RDMA_INT_ENABLE         0x000U
#define MTK_RDMA_INT_STATUS         0x004U
#define MTK_RDMA_GLOBAL_CON         0x010U
#define MTK_RDMA_SIZE_CON_0         0x014U
#define MTK_RDMA_SIZE_CON_1         0x018U
#define MTK_RDMA_TARGET_LINE        0x01CU
#define MTK_RDMA_MEM_CON            0x024U
#define MTK_RDMA_MEM_SRC_PITCH      0x02CU
#define MTK_RDMA_SHADOW_UPDATE      0x0B8U
#define MTK_RDMA_MEM_START_ADDR     0xF00U

/* RDMA INT bits (INT_STATUS is write-0-to-clear: write ~status!) */
#define MTK_RDMA_INT_REG_UPDATE     (1U << 0)
#define MTK_RDMA_INT_FRAME_START    (1U << 1)
#define MTK_RDMA_INT_FRAME_END      (1U << 2) /* 60 Hz VSYNC frame-done IRQ! */
#define MTK_RDMA_INT_EOF_ABNORMAL   (1U << 3)
#define MTK_RDMA_INT_FIFO_UNDERFLOW (1U << 4)
#define MTK_RDMA_INT_TARGET_LINE    (1U << 5)
#define MTK_RDMA_INT_FIFO_EMPTY     (1U << 6)

#define MTK_RDMA_GLOBAL_ENGINE_EN   (1U << 0)
#define MTK_RDMA_GLOBAL_MODE_MEM    (1U << 1) /* 0=direct-link OVL, 1=memory */
#define MTK_RDMA_GLOBAL_SOFT_RESET  (1U << 4)

/* --- DISP_MUTEX ---
 * CRITICAL DIFFERENCE between MT6757 (PRO 7) and MT6797 (MX6):
 *   MT6757 (0x14025000): EN=+0x20, GET=+0x24, RST=+0x28, SOF=+0x2C, MOD0=+0x30, MOD1=+0x34
 *   MT6797 (0x1401f000): EN=+0x20,            RST=+0x28, MOD=+0x2C, SOF=+0x30
 */
#define MTK_MUTEX_INTEN             0x000U
#define MTK_MUTEX_INTSTA            0x004U
#define MTK_MUTEX_EN(n)             (0x020U + 0x20U * (uint32_t)(n))
#define MTK_MUTEX_GET(n)            (0x024U + 0x20U * (uint32_t)(n)) /* MT6757 */
#define MTK_MUTEX_RST(n)            (0x028U + 0x20U * (uint32_t)(n))

/* MT6757 (PRO 7) split MOD0/MOD1 & SOF offsets (ddp_reg.h:1789-1862) */
#define MT6757_MUTEX_SOF(n)         (0x02CU + 0x20U * (uint32_t)(n))
#define MT6757_MUTEX_MOD0(n)        (0x030U + 0x20U * (uint32_t)(n))
#define MT6757_MUTEX_MOD1(n)        (0x034U + 0x20U * (uint32_t)(n))

/* MT6757 module_mutex_map bits (ddp_path.c:279-319) */
#define MT6757_MUTEX_MOD0_RDMA0     (1U << 0)
#define MT6757_MUTEX_MOD0_RDMA1     (1U << 1)
#define MT6757_MUTEX_MOD0_OVL0      (1U << 13)
#define MT6757_MUTEX_MOD0_OVL1      (1U << 14)
#define MT6757_MUTEX_MOD0_OVL0_2L   (1U << 15)
#define MT6757_MUTEX_MOD0_OVL1_2L   (1U << 16)
#define MT6757_MUTEX_MOD0_COLOR0    (1U << 19)
#define MT6757_MUTEX_MOD0_CCORR0    (1U << 21)
#define MT6757_MUTEX_MOD0_AAL0      (1U << 23)
#define MT6757_MUTEX_MOD0_GAMMA0    (1U << 25)
#define MT6757_MUTEX_MOD0_DITHER0   (1U << 28)
#define MT6757_MUTEX_MOD1_PWM0      (1U << 0)
#define MT6757_MUTEX_MOD1_DSI0      (1U << 1)
#define MT6757_MUTEX_MOD1_DSI1      (1U << 2)

/* MT6797 (MX6) MOD & SOF offsets (ddp_reg.h:1977-2006) */
#define MT6797_MUTEX_MOD(n)         (0x02CU + 0x20U * (uint32_t)(n))
#define MT6797_MUTEX_SOF(n)         (0x030U + 0x20U * (uint32_t)(n))

/* MT6797 module_mutex_map bits (ddp_path.c:250-298) */
#define MT6797_MUTEX_MOD_OVL0       (1U << 10)
#define MT6797_MUTEX_MOD_OVL1       (1U << 11)
#define MT6797_MUTEX_MOD_OVL0_2L    (1U << 12)
#define MT6797_MUTEX_MOD_RDMA0      (1U << 13)
#define MT6797_MUTEX_MOD_RDMA1      (1U << 14)
#define MT6797_MUTEX_MOD_OVL1_2L    (1U << 15)
#define MT6797_MUTEX_MOD_PWM0       (1U << 26)

/* MUTEX SOF/EOF field encoding (identical bit positions on MT6757 & MT6797) */
#define MTK_MUTEX_SOF_SINGLE        0U
#define MTK_MUTEX_SOF_DSI0          1U
#define MTK_MUTEX_SOF_DSI1          2U
#define MTK_MUTEX_SOF_DPI           3U
#define MTK_MUTEX_EOF_SHIFT         6U

/* --- MIPI DSI0 / DSI1 (MT6757 & MT6797 struct DSI_REGS, ddp_reg.h:930-1020) --- */
#define MTK_DSI_START               0x000U
#define MTK_DSI_STA                 0x004U
#define MTK_DSI_INTEN               0x008U
#define MTK_DSI_INTSTA              0x00CU
#define MTK_DSI_COM_CTRL            0x010U
#define MTK_DSI_MODE_CTRL           0x014U
#define MTK_DSI_TXRX_CTRL           0x018U
#define MTK_DSI_PSCTRL              0x01CU
#define MTK_DSI_VSA_NL              0x020U
#define MTK_DSI_VBP_NL              0x024U
#define MTK_DSI_VFP_NL              0x028U
#define MTK_DSI_VACT_NL             0x02CU
#define MTK_DSI_SIZE_CON            0x038U
#define MTK_DSI_HSA_WC              0x050U
#define MTK_DSI_HBP_WC              0x054U
#define MTK_DSI_HFP_WC              0x058U
#define MTK_DSI_BLLP_WC             0x05CU
#define MTK_DSI_CMDQ_SIZE           0x060U
#define MTK_DSI_RX_DATA0            0x074U
#define MTK_DSI_RACK                0x084U
#define MTK_DSI_TRIG_STA            0x088U
#define MTK_DSI_MEM_CONTI           0x090U
#define MTK_DSI_FRM_BC              0x094U
#define MTK_DSI_VM_CMD_CON          0x130U
#define MTK_DSI_VM_CMD_DATA0        0x134U
#define MTK_DSI_CMDQ_BASE           0x200U /* 128 x 32-bit CMDQ entries */
#define MTK_DSI_CMDQ_ENTRY(idx)     (MTK_DSI_CMDQ_BASE + 4U * (uint32_t)(idx))

/* DSI_START bitfields (ddp_reg.h:405-414) */
#define MTK_DSI_START_BIT           (1U << 0)
#define MTK_DSI_SLEEPOUT_START      (1U << 2)
#define MTK_DSI_VM_CMD_START        (1U << 16)

/* DSI_INTEN / DSI_INTSTA bitfields (ddp_reg.h:429-463) */
#define MTK_DSI_INT_RD_RDY          (1U << 0)
#define MTK_DSI_INT_CMD_DONE        (1U << 1)
#define MTK_DSI_INT_TE_RDY          (1U << 2)
#define MTK_DSI_INT_VM_DONE         (1U << 3)
#define MTK_DSI_INT_FRAME_DONE      (1U << 4)
#define MTK_DSI_INT_VM_CMD_DONE     (1U << 5)
#define MTK_DSI_INT_TE_TIMEOUT      (1U << 7)
#define MTK_DSI_INTSTA_BUSY         (1U << 31) /* 0x80000000: busy flag */

/* DSI_MODE_CTRL bitfields (ddp_reg.h:484-493) */
#define MTK_DSI_MODE_MASK           0x3U

/* DSI_TXRX_CTRL bitfields (ddp_reg.h:504-522) */
#define MTK_DSI_TXRX_LANE_SHIFT     2U
#define MTK_DSI_TXRX_LANE_MASK      (0xFU << 2)
#define MTK_DSI_TXRX_TE_FREERUN     (1U << 8)
#define MTK_DSI_TXRX_EXT_TE_EN      (1U << 9)
#define MTK_DSI_TXRX_EXT_TE_EDGE    (1U << 10)
#define MTK_DSI_TXRX_TE_AUTO_SYNC   (1U << 11)

/* DSI_VM_CMD_CON bitfields (ddp_reg.h:764-775) */
#define MTK_DSI_VM_CMD_EN           (1U << 0)
#define MTK_DSI_VM_CMD_LONG_PKT     (1U << 1)
#define MTK_DSI_VM_CMD_TS_VFP_EN    (1U << 5)

/* DSI_TRIG_STA bitfields (ddp_reg.h:649-660) */
#define MTK_DSI_TRIG_TE             (1U << 1)

/* MIPI DSI Packet Data IDs (ddp_dsi.h:42-50) */
#define MTK_DSI_DCS_SHORT_0         0x05U
#define MTK_DSI_DCS_SHORT_1         0x15U
#define MTK_DSI_DCS_LONG            0x39U
#define MTK_DSI_DCS_READ            0x06U
#define MTK_DSI_GEN_SHORT_1         0x13U
#define MTK_DSI_GEN_SHORT_2         0x23U
#define MTK_DSI_GEN_LONG            0x29U

/* DSI CMDQ CONFG byte bits (ddp_dsi.h:74-115) */
#define MTK_DSI_CMDQ_TYPE_SHORT     0U
#define MTK_DSI_CMDQ_TYPE_FB_WRITE  1U
#define MTK_DSI_CMDQ_TYPE_LONG      2U
#define MTK_DSI_CMDQ_TYPE_FB_READ   3U
#define MTK_DSI_CMDQ_HS_BIT         (1U << 3)
#define MTK_DSI_CMDQ_TE_BIT         (1U << 5)

/* Exact MediaTek Command-Mode RAMWR trigger word (ddp_dsi.c:4119, lcm_update)
 *   byte0 = 0x09 (type=1 FB_WRITE | HS=1)
 *   byte1 = 0x39 (DCS_LONG)
 *   byte2 = 0x2C (MIPI DCS WRITE_MEMORY_START)
 *   byte3 = 0x00
 */
#define MTK_DSI_CMDQ_RAMWR_WORD     0x002C3909U
/* Variant with TE bit (bit 5) set in CONFG when hardware TE gating is requested */
#define MTK_DSI_CMDQ_RAMWR_TE_WORD  0x002C3929U

/* --- DISP_PWM (MX6 MT6797 @ 0x1100f000, PRO 7 MT6757 @ 0x1100e000) ---
 * Verified from meizu_mx6_m95/kernel/m685/.../ddp_reg.h:1309-1312 & ddp_pwm.c:130-404
 */
#define MTK_DISP_PWM_EN             0x00U
#define MTK_DISP_PWM_COMMIT         0x08U
#define MTK_DISP_PWM_CON_0          0x10U
#define MTK_DISP_PWM_CON_1          0x14U
#define MTK_DISP_PWM_MAX_LEVEL      1023U
#define MTK_DISP_PWM_PERIOD_MASK    0x000003FFU
#define MTK_DISP_PWM_DUTY_SHIFT     16U
#define MTK_DISP_PWM_DUTY_MASK      (0x1FFFU << 16)
#define MTK_DISP_PWM_DIV_SHIFT      16U
#define MTK_DISP_PWM_DIV_MASK       (0x03FFU << 16)

/* ============================================================================
 * 3. Panel DCS Constants & Stock Tables (d53g_fhd_dsi_cmd_sec & rm67162)
 * ============================================================================ */

/* Standard MIPI DCS commands */
#define MIPI_DCS_ENTER_SLEEP_MODE   0x10U
#define MIPI_DCS_EXIT_SLEEP_MODE    0x11U
#define MIPI_DCS_SET_DISPLAY_OFF    0x28U
#define MIPI_DCS_SET_DISPLAY_ON     0x29U
#define MIPI_DCS_SET_COLUMN_ADDRESS 0x2AU
#define MIPI_DCS_SET_PAGE_ADDRESS   0x2BU
#define MIPI_DCS_WRITE_MEMORY_START 0x2CU
#define MIPI_DCS_SET_TEAR_ON        0x35U
#define MIPI_DCS_SET_BRIGHTNESS     0x51U
#define MIPI_DCS_WRITE_CTRL_DISPLAY 0x53U
#define MIPI_DCS_SET_COLOR_LUT      0x57U /* Samsung d53g LUT select */

/* Samsung d53g_fhd_dsi_cmd_sec HBM & LUT codes (d53g_fhd_dsi_cmd_sec.c:106-109,195-200) */
#define D53G_HBM_ON                 0xE0U
#define D53G_HBM_OFF                0x20U
#define D53G_LUT_OFF                0x40U
#define D53G_LUT_SRGB               0x4CU
#define D53G_LUT_ADOBE_RGB          0x44U
#define D53G_LUT_ADAPTIVE           0xA4U

/* RM67162 command table flags */
#define RM67162_REGFLAG_DELAY       0xFFFCU
#define RM67162_REGFLAG_END         0xFFFDU

typedef struct {
	uint16_t cmd;
	uint8_t  count;
	uint8_t  para[4];
} mtk_lcm_cmd_t;

/* Exact 19-entry RM67162 init table reversed from stock Flyme VA 0xffffffc00127cac0
 * Source: pro7s-kernel-lts44/drivers/misc/mediatek/lcm/rm67162_hvga_vdo_m1791/rm67162_hvga_vdo_m1791.c:137-160
 */
static const mtk_lcm_cmd_t k_rm67162_init_table[19] = {
	{ 0xFEU, 1U, { 0x04U, 0, 0, 0 } },
	{ 0x6AU, 1U, { 0x00U, 0, 0, 0 } },
	{ 0xFEU, 1U, { 0x05U, 0, 0, 0 } },
	{ 0x05U, 1U, { 0x00U, 0, 0, 0 } },
	{ 0xFEU, 1U, { 0x07U, 0, 0, 0 } },
	{ 0x07U, 1U, { 0x4FU, 0, 0, 0 } },
	{ 0xFEU, 1U, { 0x01U, 0, 0, 0 } },
	{ 0x2AU, 1U, { 0x02U, 0, 0, 0 } },
	{ 0x2BU, 1U, { 0x73U, 0, 0, 0 } },
	{ 0xFEU, 1U, { 0x0AU, 0, 0, 0 } },
	{ 0x29U, 1U, { 0x10U, 0, 0, 0 } },
	{ 0xFEU, 1U, { 0x00U, 0, 0, 0 } },
	{ 0x35U, 1U, { 0x00U, 0, 0, 0 } }, /* TE on */
	{ 0x51U, 1U, { 0x00U, 0, 0, 0 } }, /* Brightness 0 */
	{ 0x53U, 1U, { 0x20U, 0, 0, 0 } }, /* BCTRL on */
	{ 0x11U, 0U, { 0x00U, 0, 0, 0 } }, /* Sleep Out */
	{ RM67162_REGFLAG_DELAY, 121U, { 0, 0, 0, 0 } },
	{ 0x29U, 0U, { 0x00U, 0, 0, 0 } }, /* Display On */
	{ RM67162_REGFLAG_END, 0U, { 0, 0, 0, 0 } },
};

/* Exact 5-entry RM67162 suspend table reversed from stock Flyme VA 0xffffffc00127d018
 * Source: rm67162_hvga_vdo_m1791.c:163-171
 */
static const mtk_lcm_cmd_t k_rm67162_suspend_table[5] = {
	{ 0xFEU, 1U, { 0x00U, 0, 0, 0 } },
	{ 0x28U, 0U, { 0x00U, 0, 0, 0 } }, /* Display Off */
	{ 0x10U, 0U, { 0x00U, 0, 0, 0 } }, /* Sleep In */
	{ RM67162_REGFLAG_DELAY, 121U, { 0, 0, 0, 0 } },
	{ RM67162_REGFLAG_END, 0U, { 0, 0, 0, 0 } },
};

/* ============================================================================
 * 4. MMIO Abstraction Vtable (freestanding kernel + host mock compatible)
 * ============================================================================ */

typedef struct {
	void    *ctx;
	uint32_t (*read32)(void *ctx, uint64_t phys_addr);
	void     (*write32)(void *ctx, uint64_t phys_addr, uint32_t val);
	void     (*udelay)(void *ctx, uint32_t usec);
	void     (*dsb)(void *ctx);
} mtk_disp_mmio_ops_t;

static inline uint32_t
mtk_mmio_r32(const mtk_disp_mmio_ops_t *ops, uint64_t base, uint32_t off)
{
	return ops->read32(ops->ctx, base + (uint64_t)off);
}

static inline void
mtk_mmio_w32(const mtk_disp_mmio_ops_t *ops, uint64_t base, uint32_t off, uint32_t val)
{
	ops->write32(ops->ctx, base + (uint64_t)off, val);
}

static inline void
mtk_mmio_dsb(const mtk_disp_mmio_ops_t *ops)
{
	if (ops->dsb != NULL) {
		ops->dsb(ops->ctx);
	}
}

static inline void
mtk_mmio_udelay(const mtk_disp_mmio_ops_t *ops, uint32_t usec)
{
	if (ops->udelay != NULL) {
		ops->udelay(ops->ctx, usec);
	}
}

/* ============================================================================
 * 5. Core Display Hardware Sequences (OVL0/1, MUTEX, DSI0/1, RDMA0/1, PWM)
 * ============================================================================ */

/* Align pixel width up to 32 pixels and multiply by bytes-per-pixel.
 * For 1080x32bpp: ALIGN_UP(1080, 32) = 1088 -> 1088 * 4 = 4352 bytes.
 */
static inline uint32_t
mtk_disp_stride_align32(uint32_t width_px, uint32_t bpp)
{
	uint32_t aligned_px = (width_px + 31U) & ~31U;
	return aligned_px * bpp;
}

/* Clear per-pixel alpha enable (L_CON_AEN, bit 8) and force opaque constant alpha
 * (0xFF) on OVL layer `layer` (0..3). Fixes black-screen when XNU/iOS writes BGRX8888
 * with alpha=0x00 into LK's framebuffer.
 */
static inline uint32_t
mtk_ovl_clear_layer_alpha(const mtk_disp_mmio_ops_t *ops, uint64_t ovl_base, uint32_t layer)
{
	uint32_t off = MTK_OVL_LN_CON(layer & 3U);
	uint32_t con = mtk_mmio_r32(ops, ovl_base, off);

	con &= ~(MTK_OVL_LCON_AEN | MTK_OVL_LCON_ALPHA_MASK);
	con |= 0xFFU; /* constant alpha = 255, AEN = 0 */
	mtk_mmio_w32(ops, ovl_base, off, con);
	mtk_mmio_dsb(ops);
	return con;
}

/* Configure OVL layer 0 scanout geometry & format (for primary or rear OVL1). */
static inline void
mtk_ovl_config_layer0(const mtk_disp_mmio_ops_t *ops,
                      uint64_t ovl_base,
                      uint32_t phys_addr,
                      uint32_t width,
                      uint32_t height,
                      uint32_t pitch_bytes,
                      uint32_t cfmt,
                      bool byte_swap)
{
	uint32_t lcon = 0xFFU; /* opaque constant alpha, AEN=0 */

	lcon |= ((cfmt & 0xFU) << MTK_OVL_LCON_CFMT_SHIFT);
	lcon |= MTK_OVL_LCON_CLRFMT_MAN;
	if (byte_swap) {
		lcon |= MTK_OVL_LCON_BTSW;
	}

	mtk_mmio_w32(ops, ovl_base, MTK_OVL_ROI_SIZE, ((height & 0x1FFFU) << 16) | (width & 0x1FFFU));
	mtk_mmio_w32(ops, ovl_base, MTK_OVL_ROI_BGCLR, 0xFF000000U);
	mtk_mmio_w32(ops, ovl_base, MTK_OVL_L0_CON, lcon);
	mtk_mmio_w32(ops, ovl_base, MTK_OVL_L0_SRC_SIZE, ((height & 0x1FFFU) << 16) | (width & 0x1FFFU));
	mtk_mmio_w32(ops, ovl_base, MTK_OVL_L0_OFFSET, 0U);
	mtk_mmio_w32(ops, ovl_base, MTK_OVL_L0_PITCH, pitch_bytes & MTK_OVL_LPITCH_MASK);
	mtk_mmio_w32(ops, ovl_base, MTK_OVL_L0_ADDR, phys_addr);
	mtk_mmio_w32(ops, ovl_base, MTK_OVL_SRC_CON, MTK_OVL_SRC_CON_L0_EN);
	mtk_mmio_w32(ops, ovl_base, MTK_OVL_EN, MTK_OVL_EN_ENABLE);
	mtk_mmio_dsb(ops);
}

/* Fast double-buffered scanout address flip on OVL layer 0 (0xF40). */
static inline void
mtk_ovl_flip_layer0_addr(const mtk_disp_mmio_ops_t *ops, uint64_t ovl_base, uint32_t phys_addr)
{
	mtk_mmio_w32(ops, ovl_base, MTK_OVL_L0_ADDR, phys_addr);
	mtk_mmio_dsb(ops);
}

/* Configure MUTEX module membership and SOF/EOF source for MT6757 or MT6797. */
static inline void
mtk_mutex_configure(const mtk_disp_mmio_ops_t *ops,
                    const mtk_soc_disp_profile_t *soc,
                    uint32_t mutex_id,
                    uint32_t mod0,
                    uint32_t mod1,
                    uint32_t sof_src,
                    uint32_t eof_src)
{
	uint32_t sof_val = (sof_src & 0x7U) | ((eof_src & 0x7U) << MTK_MUTEX_EOF_SHIFT);

	if (soc->mutex_v2_split_mod) {
		mtk_mmio_w32(ops, soc->mutex_base, MT6757_MUTEX_MOD0(mutex_id), mod0);
		mtk_mmio_w32(ops, soc->mutex_base, MT6757_MUTEX_MOD1(mutex_id), mod1);
		mtk_mmio_w32(ops, soc->mutex_base, MT6757_MUTEX_SOF(mutex_id), sof_val);
	} else {
		mtk_mmio_w32(ops, soc->mutex_base, MT6797_MUTEX_MOD(mutex_id), mod0);
		mtk_mmio_w32(ops, soc->mutex_base, MT6797_MUTEX_SOF(mutex_id), sof_val);
	}
	mtk_mmio_dsb(ops);
}

/* Commit shadow registers and enable MUTEX for one Command-Mode frame (or Video-Mode refresh).
 * Mirrors dpmgr_path_trigger() in MT6757 ddp_manager.c:1246-1255.
 */
static inline void
mtk_mutex_commit_and_enable(const mtk_disp_mmio_ops_t *ops,
                            const mtk_soc_disp_profile_t *soc,
                            uint32_t mutex_id)
{
	if (soc->mutex_v2_split_mod) {
		/* Release shadow lock (GET=0) then arm MUTEX_EN=1 */
		mtk_mmio_w32(ops, soc->mutex_base, MTK_MUTEX_GET(mutex_id), 0U);
		mtk_mmio_w32(ops, soc->mutex_base, MTK_MUTEX_EN(mutex_id), 1U);
	} else {
		mtk_mmio_w32(ops, soc->mutex_base, MTK_MUTEX_EN(mutex_id), 1U);
	}
	mtk_mmio_dsb(ops);
}

/* Wait until DSI controller BUSY bit (DSI_INTSTA[31]) clears.
 * Mirrors DSI_WaitForNotBusy() in MT6757 ddp_dsi.c:824-862.
 */
static inline bool
mtk_dsi_wait_not_busy(const mtk_disp_mmio_ops_t *ops,
                      uint64_t dsi_base,
                      uint32_t max_polls,
                      uint32_t poll_delay_us)
{
	uint32_t i;

	if ((mtk_mmio_r32(ops, dsi_base, MTK_DSI_MODE_CTRL) & MTK_DSI_MODE_MASK) != MTK_DSI_MODE_CMD) {
		/* Video mode is continuously busy by design */
		return true;
	}
	for (i = 0U; i < max_polls; i++) {
		if ((mtk_mmio_r32(ops, dsi_base, MTK_DSI_INTSTA) & MTK_DSI_INTSTA_BUSY) == 0U) {
			return true;
		}
		if (poll_delay_us > 0U) {
			mtk_mmio_udelay(ops, poll_delay_us);
		}
	}
	return false;
}

/* Pulse DSI_START 0 -> 1 (MT6757 ddp_dsi.c:2136-2137). */
static inline void
mtk_dsi_start_pulse(const mtk_disp_mmio_ops_t *ops, uint64_t dsi_base)
{
	uint32_t reg = mtk_mmio_r32(ops, dsi_base, MTK_DSI_START);

	mtk_mmio_w32(ops, dsi_base, MTK_DSI_START, reg & ~MTK_DSI_START_BIT);
	mtk_mmio_dsb(ops);
	mtk_mmio_w32(ops, dsi_base, MTK_DSI_START, reg | MTK_DSI_START_BIT);
	mtk_mmio_dsb(ops);
}

/* Encode a MIPI DCS/Generic packet into MediaTek DSI CMDQ 32-bit words.
 * Matches DSI_set_cmdq_V2() in MT6757 ddp_dsi.c:2569-2659 bit-for-bit.
 * Returns number of 32-bit CMDQ words written, or 0 on invalid arguments.
 */
static inline uint32_t
mtk_dsi_encode_cmdq_packet(uint8_t cmd,
                           const uint8_t *params,
                           uint8_t count,
                           uint32_t *out_words,
                           uint32_t max_words)
{
	uint32_t i;
	uint32_t needed;
	uint8_t  data_id;

	if (out_words == NULL || max_words == 0U) {
		return 0U;
	}
	if (count > 0U && params == NULL) {
		return 0U;
	}

	if (count <= 1U) {
		/* Short packet (DSI_T0_INS): CONFG=0, Data_ID, Data0=cmd, Data1=param0 */
		if (cmd < 0xB0U) {
			data_id = (count == 1U) ? MTK_DSI_DCS_SHORT_1 : MTK_DSI_DCS_SHORT_0;
		} else {
			data_id = (count == 1U) ? MTK_DSI_GEN_SHORT_2 : MTK_DSI_GEN_SHORT_1;
		}
		out_words[0] = ((uint32_t)MTK_DSI_CMDQ_TYPE_SHORT)
		             | ((uint32_t)data_id << 8)
		             | ((uint32_t)cmd << 16)
		             | ((count == 1U ? (uint32_t)params[0] : 0U) << 24);
		return 1U;
	}

	/* Long packet (DSI_T2_INS): CONFG=2, Data_ID=0x39/0x29, WC16=count+1, payload follows */
	needed = 2U + ((uint32_t)count / 4U);
	if (needed > max_words || needed > 128U) {
		return 0U;
	}
	data_id = (cmd < 0xB0U) ? MTK_DSI_DCS_LONG : MTK_DSI_GEN_LONG;

	for (i = 0U; i < needed; i++) {
		out_words[i] = 0U;
	}
	out_words[0] = ((uint32_t)MTK_DSI_CMDQ_TYPE_LONG)
	             | ((uint32_t)data_id << 8)
	             | (((uint32_t)count + 1U) << 16);

	/* Payload byte 0 is `cmd`, followed by `params[0..count-1]` */
	out_words[1] |= (uint32_t)cmd;
	for (i = 0U; i < (uint32_t)count; i++) {
		uint32_t byte_pos = i + 1U;
		uint32_t word_idx = 1U + (byte_pos / 4U);
		uint32_t shift    = (byte_pos & 3U) * 8U;
		out_words[word_idx] |= ((uint32_t)params[i] << shift);
	}
	return needed;
}

/* Transmit a MIPI DCS/Generic command via DSI CMDQ (Command Mode) or VM_CMD (Video Mode). */
static inline bool
mtk_dsi_send_dcs(const mtk_disp_mmio_ops_t *ops,
                 uint64_t dsi_base,
                 uint8_t cmd,
                 const uint8_t *params,
                 uint8_t count,
                 bool force_update)
{
	uint32_t words[20];
	uint32_t nwords;
	uint32_t i;
	uint32_t mode = mtk_mmio_r32(ops, dsi_base, MTK_DSI_MODE_CTRL) & MTK_DSI_MODE_MASK;

	if (mode != MTK_DSI_MODE_CMD) {
		/* Video mode: program DSI_VM_CMD_CON for short packets (0 or 1 param) */
		uint8_t data_id;
		uint32_t vm_con;
		if (count > 1U) {
			return false;
		}
		if (cmd < 0xB0U) {
			data_id = (count == 1U) ? MTK_DSI_DCS_SHORT_1 : MTK_DSI_DCS_SHORT_0;
		} else {
			data_id = (count == 1U) ? MTK_DSI_GEN_SHORT_2 : MTK_DSI_GEN_SHORT_1;
		}
		vm_con = MTK_DSI_VM_CMD_EN | MTK_DSI_VM_CMD_TS_VFP_EN
		       | ((uint32_t)data_id << 8)
		       | ((uint32_t)cmd << 16)
		       | ((count == 1U ? (uint32_t)params[0] : 0U) << 24);
		mtk_mmio_w32(ops, dsi_base, MTK_DSI_VM_CMD_CON, vm_con);
		if (force_update) {
			uint32_t st = mtk_mmio_r32(ops, dsi_base, MTK_DSI_START);
			mtk_mmio_w32(ops, dsi_base, MTK_DSI_START, st & ~MTK_DSI_VM_CMD_START);
			mtk_mmio_w32(ops, dsi_base, MTK_DSI_START, st | MTK_DSI_VM_CMD_START);
		}
		mtk_mmio_dsb(ops);
		return true;
	}

	nwords = mtk_dsi_encode_cmdq_packet(cmd, params, count, words, 20U);
	if (nwords == 0U) {
		return false;
	}
	if (!mtk_dsi_wait_not_busy(ops, dsi_base, 2000U, 5U)) {
		return false;
	}
	for (i = 0U; i < nwords; i++) {
		mtk_mmio_w32(ops, dsi_base, MTK_DSI_CMDQ_ENTRY(i), words[i]);
	}
	mtk_mmio_w32(ops, dsi_base, MTK_DSI_CMDQ_SIZE, nwords);
	mtk_mmio_dsb(ops);

	if (force_update) {
		mtk_dsi_start_pulse(ops, dsi_base);
		return mtk_dsi_wait_not_busy(ops, dsi_base, 2000U, 5U);
	}
	return true;
}

/* Send MIPI DCS CASET (0x2A) + RASET (0x2B) partial/full window coordinates.
 * Mirrors lcm_update() in d53g_fhd_dsi_cmd_sec.c:432-463 and rm67162_hvga_vdo_m1791.c:390-421.
 */
static inline bool
mtk_dsi_set_window(const mtk_disp_mmio_ops_t *ops,
                   uint64_t dsi_base,
                   uint16_t x0,
                   uint16_t y0,
                   uint16_t width,
                   uint16_t height)
{
	uint16_t x1;
	uint16_t y1;
	uint8_t  caset[4];
	uint8_t  raset[4];

	if (width == 0U || height == 0U) {
		return false;
	}
	x1 = (uint16_t)(x0 + width - 1U);
	y1 = (uint16_t)(y0 + height - 1U);

	caset[0] = (uint8_t)(x0 >> 8);
	caset[1] = (uint8_t)(x0 & 0xFFU);
	caset[2] = (uint8_t)(x1 >> 8);
	caset[3] = (uint8_t)(x1 & 0xFFU);

	raset[0] = (uint8_t)(y0 >> 8);
	raset[1] = (uint8_t)(y0 & 0xFFU);
	raset[2] = (uint8_t)(y1 >> 8);
	raset[3] = (uint8_t)(y1 & 0xFFU);

	if (!mtk_dsi_send_dcs(ops, dsi_base, MIPI_DCS_SET_COLUMN_ADDRESS, caset, 4U, true)) {
		return false;
	}
	return mtk_dsi_send_dcs(ops, dsi_base, MIPI_DCS_SET_PAGE_ADDRESS, raset, 4U, true);
}

/* Enable or disable external TE synchronization on DSI_TXRX_CTRL.
 * Matches ddp_dsi.c:3823-3902 (EXT_TE_EN bit 9, EXT_TE_EDGE bit 10, TE_AUTO_SYNC bit 11).
 */
static inline void
mtk_dsi_set_te_sync(const mtk_disp_mmio_ops_t *ops,
                    uint64_t dsi_base,
                    bool enable_ext_te,
                    bool rising_edge)
{
	uint32_t txrx = mtk_mmio_r32(ops, dsi_base, MTK_DSI_TXRX_CTRL);

	if (enable_ext_te) {
		txrx |= MTK_DSI_TXRX_EXT_TE_EN;
		if (rising_edge) {
			txrx &= ~MTK_DSI_TXRX_EXT_TE_EDGE; /* 0 = rising edge */
		} else {
			txrx |= MTK_DSI_TXRX_EXT_TE_EDGE;
		}
	} else {
		txrx &= ~MTK_DSI_TXRX_EXT_TE_EN;
	}
	mtk_mmio_w32(ops, dsi_base, MTK_DSI_TXRX_CTRL, txrx);
	mtk_mmio_dsb(ops);
}

/* Complete Command-Mode frame flush:
 *   1. Wait for DSI idle (DSI_INTSTA.BUSY == 0).
 *   2. Optionally ensure EXT_TE_EN is configured on DSI_TXRX_CTRL.
 *   3. Load RAMWR command word (0x002c3909 / 0x002c3929 with TE) into CMDQ[0] & CMDQ_SIZE=1.
 *   4. Commit shadow registers & enable DISP_MUTEX (OVL -> RDMA -> DSI).
 *   5. Pulse DSI_START 0 -> 1 to launch the frame transfer on next TE edge.
 *
 * Critical for Meizu PRO 7 primary Samsung AMOLED (DSI0) and rear RM67162 AMOLED (DSI1):
 * without this flush, Command-Mode panels retain the boot splash forever after OVL_L0_ADDR flips!
 */
static inline bool
mtk_dsi_cmd_mode_flush(const mtk_disp_mmio_ops_t *ops,
                       const mtk_soc_disp_profile_t *soc,
                       uint32_t mutex_id,
                       uint64_t dsi_base,
                       bool use_te_sync)
{
	uint32_t ramwr_word = use_te_sync ? MTK_DSI_CMDQ_RAMWR_TE_WORD : MTK_DSI_CMDQ_RAMWR_WORD;

	if (!mtk_dsi_wait_not_busy(ops, dsi_base, 2000U, 5U)) {
		return false;
	}
	mtk_dsi_set_te_sync(ops, dsi_base, use_te_sync, true);
	mtk_mmio_w32(ops, dsi_base, MTK_DSI_CMDQ_ENTRY(0U), ramwr_word);
	mtk_mmio_w32(ops, dsi_base, MTK_DSI_CMDQ_SIZE, 1U);
	mtk_mmio_dsb(ops);

	mtk_mutex_commit_and_enable(ops, soc, mutex_id);
	mtk_dsi_start_pulse(ops, dsi_base);
	return true;
}

/* --- RDMA0/RDMA1 60 Hz VSYNC Frame-Done IRQ Handler --- */
typedef struct {
	uint64_t vsync_count;
	uint64_t frame_start_count;
	uint64_t underflow_count;
	uint64_t abnormal_eof_count;
	uint64_t last_vsync_ns;
	uint32_t last_status;
} mtk_rdma_vsync_state_t;

static inline void
mtk_rdma_enable_vsync_irq(const mtk_disp_mmio_ops_t *ops, uint64_t rdma_base, bool enable)
{
	uint32_t mask = MTK_RDMA_INT_FRAME_END | MTK_RDMA_INT_FRAME_START
	              | MTK_RDMA_INT_EOF_ABNORMAL | MTK_RDMA_INT_FIFO_UNDERFLOW;
	mtk_mmio_w32(ops, rdma_base, MTK_RDMA_INT_ENABLE, enable ? mask : 0U);
	mtk_mmio_dsb(ops);
}

/* Handle RDMA interrupt status. MediaTek RDMA_INT_STATUS is write-0-to-clear:
 * ddp_irq.c:378 writes `~reg_val` to acknowledge all observed bits!
 * Returns true if a VSYNC (FRAME_END) occurred.
 */
static inline bool
mtk_rdma_handle_irq(const mtk_disp_mmio_ops_t *ops,
                    uint64_t rdma_base,
                    uint64_t now_ns,
                    mtk_rdma_vsync_state_t *st)
{
	uint32_t sta = mtk_mmio_r32(ops, rdma_base, MTK_RDMA_INT_STATUS);
	bool     vsync = false;

	if (sta == 0U) {
		return false;
	}
	if (st != NULL) {
		st->last_status = sta;
		if ((sta & MTK_RDMA_INT_FRAME_START) != 0U) {
			st->frame_start_count++;
		}
		if ((sta & MTK_RDMA_INT_FRAME_END) != 0U) {
			st->vsync_count++;
			st->last_vsync_ns = now_ns;
			vsync = true;
		}
		if ((sta & MTK_RDMA_INT_FIFO_UNDERFLOW) != 0U) {
			st->underflow_count++;
		}
		if ((sta & MTK_RDMA_INT_EOF_ABNORMAL) != 0U) {
			st->abnormal_eof_count++;
		}
	} else if ((sta & MTK_RDMA_INT_FRAME_END) != 0U) {
		vsync = true;
	}

	/* W0C acknowledge (ddp_irq.c:378) */
	mtk_mmio_w32(ops, rdma_base, MTK_RDMA_INT_STATUS, ~sta);
	mtk_mmio_dsb(ops);
	return vsync;
}

/* --- Backlight Control (PRO 7 DCS 0x51 & MX6 DISP_PWM) --- */

/* Set MX6/MT6797 DISP_PWM backlight (0..1023).
 * Mirrors disp_pwm_set_backlight_cmdq() in meizu_mx6_m95/.../ddp_pwm.c:387-404.
 */
static inline void
mtk_disp_pwm_set_backlight(const mtk_disp_mmio_ops_t *ops,
                           uint64_t pwm_base,
                           uint32_t level_1023)
{
	uint32_t con1;

	if (level_1023 > MTK_DISP_PWM_MAX_LEVEL) {
		level_1023 = MTK_DISP_PWM_MAX_LEVEL;
	}
	con1 = mtk_mmio_r32(ops, pwm_base, MTK_DISP_PWM_CON_1);
	con1 &= ~(MTK_DISP_PWM_DUTY_MASK | MTK_DISP_PWM_PERIOD_MASK);
	con1 |= (level_1023 << MTK_DISP_PWM_DUTY_SHIFT) | MTK_DISP_PWM_MAX_LEVEL;
	mtk_mmio_w32(ops, pwm_base, MTK_DISP_PWM_CON_1, con1);
	mtk_mmio_w32(ops, pwm_base, MTK_DISP_PWM_EN, level_1023 > 0U ? 1U : 0U);
	/* Commit pulse 1 -> 0 */
	mtk_mmio_w32(ops, pwm_base, MTK_DISP_PWM_COMMIT, 1U);
	mtk_mmio_dsb(ops);
	mtk_mmio_w32(ops, pwm_base, MTK_DISP_PWM_COMMIT, 0U);
	mtk_mmio_dsb(ops);
}

/* Set primary display backlight (0..255) for either PRO 7 (DCS 0x51) or MX6 (DISP_PWM). */
static inline bool
mtk_primary_set_backlight(const mtk_disp_mmio_ops_t *ops,
                          const mtk_soc_disp_profile_t *soc,
                          uint8_t level_255)
{
	if (soc->primary_bl_type == MTK_BL_TYPE_DCS_0X51) {
		return mtk_dsi_send_dcs(ops, soc->dsi0_base, MIPI_DCS_SET_BRIGHTNESS, &level_255, 1U, true);
	}
	if (soc->primary_bl_type == MTK_BL_TYPE_DISP_PWM) {
		/* Scale 0..255 -> 0..1023 linearly */
		uint32_t level_1023 = ((uint32_t)level_255 * MTK_DISP_PWM_MAX_LEVEL + 127U) / 255U;
		mtk_disp_pwm_set_backlight(ops, soc->disp_pwm_base, level_1023);
		return true;
	}
	return false;
}

/* Samsung d53g HBM (DCS 0x53) & Color LUT (DCS 0x57) helpers */
static inline bool
mtk_pro7_d53g_set_hbm(const mtk_disp_mmio_ops_t *ops, uint64_t dsi0_base, bool enable)
{
	uint8_t val = enable ? D53G_HBM_ON : D53G_HBM_OFF;
	return mtk_dsi_send_dcs(ops, dsi0_base, MIPI_DCS_WRITE_CTRL_DISPLAY, &val, 1U, true);
}

static inline bool
mtk_pro7_d53g_set_lut(const mtk_disp_mmio_ops_t *ops, uint64_t dsi0_base, uint8_t lut_index)
{
	static const uint8_t lut_codes[4] = {
		D53G_LUT_OFF, D53G_LUT_SRGB, D53G_LUT_ADOBE_RGB, D53G_LUT_ADAPTIVE
	};
	uint8_t code = lut_codes[lut_index < 4U ? lut_index : 3U];
	return mtk_dsi_send_dcs(ops, dsi0_base, MIPI_DCS_SET_COLOR_LUT, &code, 1U, true);
}

/* --- PRO 7 Rear AMOLED RM67162 Commands on DSI1 (0x14023000) --- */

static inline bool
mtk_rm67162_push_table(const mtk_disp_mmio_ops_t *ops,
                       uint64_t dsi1_base,
                       const mtk_lcm_cmd_t *tbl,
                       size_t count)
{
	size_t i;

	for (i = 0U; i < count; i++) {
		if (tbl[i].cmd == RM67162_REGFLAG_END) {
			break;
		}
		if (tbl[i].cmd == RM67162_REGFLAG_DELAY) {
			mtk_mmio_udelay(ops, (uint32_t)tbl[i].count * 1000U);
			continue;
		}
		if (!mtk_dsi_send_dcs(ops, dsi1_base, (uint8_t)tbl[i].cmd, tbl[i].para, tbl[i].count, true)) {
			return false;
		}
	}
	return true;
}

static inline bool
mtk_rm67162_init(const mtk_disp_mmio_ops_t *ops, uint64_t dsi1_base)
{
	return mtk_rm67162_push_table(ops, dsi1_base, k_rm67162_init_table,
	                              sizeof(k_rm67162_init_table) / sizeof(k_rm67162_init_table[0]));
}

static inline bool
mtk_rm67162_suspend(const mtk_disp_mmio_ops_t *ops, uint64_t dsi1_base)
{
	return mtk_rm67162_push_table(ops, dsi1_base, k_rm67162_suspend_table,
	                              sizeof(k_rm67162_suspend_table) / sizeof(k_rm67162_suspend_table[0]));
}

/* Clamp RM67162 brightness to stock [10, 255] unless 0 (explicit off/blank). */
static inline uint8_t
mtk_rm67162_clamp_brightness(uint32_t level)
{
	if (level == 0U) {
		return 0U;
	}
	if (level < MEIZU_REAR_BL_MIN) {
		return (uint8_t)MEIZU_REAR_BL_MIN;
	}
	if (level > MEIZU_REAR_BL_MAX) {
		return (uint8_t)MEIZU_REAR_BL_MAX;
	}
	return (uint8_t)level;
}

static inline bool
mtk_rm67162_set_brightness(const mtk_disp_mmio_ops_t *ops,
                           uint64_t dsi1_base,
                           uint32_t level,
                           uint8_t *applied_out)
{
	uint8_t clamped = mtk_rm67162_clamp_brightness(level);
	if (applied_out != NULL) {
		*applied_out = clamped;
	}
	return mtk_dsi_send_dcs(ops, dsi1_base, MIPI_DCS_SET_BRIGHTNESS, &clamped, 1U, true);
}

/* Present one 240x536 frame on PRO 7 Rear AMOLED:
 *   OVL1 (0x1400c000) -> RDMA1 (0x14010000) -> DSI1 (0x14023000) via MUTEX1.
 */
static inline bool
mtk_rm67162_present_frame(const mtk_disp_mmio_ops_t *ops,
                          const mtk_soc_disp_profile_t *soc,
                          uint32_t fb_phys_addr,
                          bool is_rgb565,
                          bool use_te_sync)
{
	uint32_t pitch = is_rgb565 ? (MEIZU_REAR_WIDTH * 2U) : (MEIZU_REAR_WIDTH * 4U);
	uint32_t cfmt  = is_rgb565 ? MTK_OVL_CFMT_RGB565 : MTK_OVL_CFMT_BGRA8888;

	if (!soc->has_rear_amoled) {
		return false;
	}
	mtk_ovl_config_layer0(ops, soc->ovl1_base, fb_phys_addr,
	                      MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT, pitch, cfmt, false);
	mtk_mutex_configure(ops, soc, 1U,
	                    MT6757_MUTEX_MOD0_OVL1 | MT6757_MUTEX_MOD0_RDMA1,
	                    MT6757_MUTEX_MOD1_DSI1,
	                    MTK_MUTEX_SOF_SINGLE,
	                    MTK_MUTEX_SOF_DSI1);
	if (!mtk_dsi_set_window(ops, soc->dsi1_base, 0U, 0U, MEIZU_REAR_WIDTH, MEIZU_REAR_HEIGHT)) {
		return false;
	}
	return mtk_dsi_cmd_mode_flush(ops, soc, 1U, soc->dsi1_base, use_te_sync);
}

/* ============================================================================
 * 6. Rear AMOLED UAPI Contract (/dev/meizu-rear-fb)
 * ============================================================================ */

typedef enum {
	MEIZU_REAR_FMT_RGB565   = 0,
	MEIZU_REAR_FMT_BGRA8888 = 1,
} meizu_rear_fmt_t;

typedef enum {
	MEIZU_REAR_POWER_OFF      = 0, /* Display Off (0x28) + Sleep In (0x10) */
	MEIZU_REAR_POWER_ON       = 1, /* Active */
	MEIZU_REAR_POWER_IDLE_DIM = 2, /* Low-brightness burn-in safe idle */
} meizu_rear_power_t;

typedef enum {
	MEIZU_REAR_ROT_0   = 0,
	MEIZU_REAR_ROT_90  = 1,
	MEIZU_REAR_ROT_180 = 2,
	MEIZU_REAR_ROT_270 = 3,
} meizu_rear_rot_t;

typedef enum {
	MEIZU_STANDBY_CLOCK  = 0,
	MEIZU_STANDBY_NOTIFY = 1,
	MEIZU_STANDBY_SELFIE = 2,
} meizu_standby_mode_t;

typedef struct {
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	uint32_t fmt;
	uint32_t brightness;
	uint32_t power_state;
	uint32_t frame_count;
	int32_t  shift_x;
	int32_t  shift_y;
	uint32_t avg_luma_255;
	uint64_t ovl1_base;
	uint64_t rdma1_base;
	uint64_t dsi1_base;
	uint32_t hw_enabled; /* 1 only if meizu_rear_amoled=1 */
	uint32_t reserved;
} meizu_rear_info_t;

typedef struct {
	uint16_t dst_x;
	uint16_t dst_y;
	uint16_t width;
	uint16_t height;
	uint32_t stride_bytes;
	uint32_t rotation; /* meizu_rear_rot_t */
	uint64_t user_ptr; /* pointer to pixel buffer in userland */
} meizu_rear_blit_req_t;

typedef struct {
	uint32_t mode;          /* meizu_standby_mode_t */
	uint8_t  hour;          /* 0..23 */
	uint8_t  minute;        /* 0..59 */
	uint8_t  second;        /* 0..59 */
	uint8_t  battery_pct;   /* 0..100 */
	uint8_t  charging;      /* 0/1 */
	uint8_t  unread_count;  /* 0..99 */
	uint8_t  countdown_sec; /* selfie timer 0..10 */
	uint8_t  reserved;
	uint32_t tick;          /* monotonic tick for pixel-shift & blink */
	char     date_str[20];  /* e.g. "MON DEC 21" */
	char     title[24];     /* Dynamic Island / notification title */
	char     body[32];      /* Notification subtitle */
} meizu_rear_standby_req_t;

/* Portable BSD/XNU-compatible ioctl encodings ('R' = 0x52) */
#define MEIZU_REAR_IOC_MAGIC          0x52U
#define MEIZU_REAR_IOC_ENCODE(dir, nr, sz) \
	(((uint32_t)(dir) << 29) | (((uint32_t)(sz) & 0x1FFFU) << 16) | (MEIZU_REAR_IOC_MAGIC << 8) | (uint32_t)(nr))
#define MEIZU_REAR_IOC_DIR_NONE       1U
#define MEIZU_REAR_IOC_DIR_OUT        2U
#define MEIZU_REAR_IOC_DIR_IN         4U

#define MEIZU_REAR_IOC_INFO           MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_OUT, 1U, sizeof(meizu_rear_info_t))
#define MEIZU_REAR_IOC_BLIT_RGB565    MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  2U, sizeof(meizu_rear_blit_req_t))
#define MEIZU_REAR_IOC_BLIT_BGRA8888  MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  3U, sizeof(meizu_rear_blit_req_t))
#define MEIZU_REAR_IOC_SET_BRIGHTNESS MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  4U, sizeof(uint32_t))
#define MEIZU_REAR_IOC_SET_POWER      MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  5U, sizeof(uint32_t))
#define MEIZU_REAR_IOC_DRAW_STANDBY   MEIZU_REAR_IOC_ENCODE(MEIZU_REAR_IOC_DIR_IN,  6U, sizeof(meizu_rear_standby_req_t))

/* ============================================================================
 * 7. Rear 1.91" AMOLED (240x536) Graphics, Camera Selfie & iOS StandBy Engine
 * ============================================================================ */

static inline uint16_t
mtk_rgb888_to_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint16_t)((((uint16_t)(r & 0xF8U)) << 8)
	                | (((uint16_t)(g & 0xFCU)) << 3)
	                | (((uint16_t)b) >> 3));
}

static inline uint16_t
mtk_bgra8888_to_rgb565(uint32_t bgra)
{
	uint8_t b = (uint8_t)(bgra & 0xFFU);
	uint8_t g = (uint8_t)((bgra >> 8) & 0xFFU);
	uint8_t r = (uint8_t)((bgra >> 16) & 0xFFU);
	return mtk_rgb888_to_rgb565(r, g, b);
}

static inline uint32_t
mtk_rgb565_to_bgra8888(uint16_t c)
{
	uint8_t r5 = (uint8_t)((c >> 11) & 0x1FU);
	uint8_t g6 = (uint8_t)((c >> 5) & 0x3FU);
	uint8_t b5 = (uint8_t)(c & 0x1FU);
	uint8_t r  = (uint8_t)((r5 << 3) | (r5 >> 2));
	uint8_t g  = (uint8_t)((g6 << 2) | (g6 >> 4));
	uint8_t b  = (uint8_t)((b5 << 3) | (b5 >> 2));
	return 0xFF000000U | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

typedef struct {
	uint16_t *fb_rgb565; /* MEIZU_REAR_WIDTH * MEIZU_REAR_HEIGHT pixels */
	uint16_t  width;
	uint16_t  height;
} mtk_rear_canvas_t;

static inline void
mtk_rear_clear(mtk_rear_canvas_t *c, uint16_t color)
{
	uint32_t i;
	uint32_t n = (uint32_t)c->width * (uint32_t)c->height;
	for (i = 0U; i < n; i++) {
		c->fb_rgb565[i] = color;
	}
}

static inline void
mtk_rear_put_pixel(mtk_rear_canvas_t *c, int32_t x, int32_t y, uint16_t color)
{
	if (x < 0 || y < 0 || x >= (int32_t)c->width || y >= (int32_t)c->height) {
		return;
	}
	c->fb_rgb565[(uint32_t)y * (uint32_t)c->width + (uint32_t)x] = color;
}

static inline void
mtk_rear_fill_rect(mtk_rear_canvas_t *c,
                   int32_t x,
                   int32_t y,
                   int32_t w,
                   int32_t h,
                   uint16_t color)
{
	int32_t x0 = x < 0 ? 0 : x;
	int32_t y0 = y < 0 ? 0 : y;
	int32_t x1 = x + w;
	int32_t y1 = y + h;
	int32_t px;
	int32_t py;

	if (x1 > (int32_t)c->width) {
		x1 = (int32_t)c->width;
	}
	if (y1 > (int32_t)c->height) {
		y1 = (int32_t)c->height;
	}
	for (py = y0; py < y1; py++) {
		uint16_t *row = &c->fb_rgb565[(uint32_t)py * (uint32_t)c->width];
		for (px = x0; px < x1; px++) {
			row[px] = color;
		}
	}
}

static inline void
mtk_rear_draw_rounded_pill(mtk_rear_canvas_t *c,
                           int32_t x,
                           int32_t y,
                           int32_t w,
                           int32_t h,
                           int32_t radius,
                           uint16_t fill_color,
                           uint16_t border_color)
{
	int32_t py;
	int32_t px;
	int32_t r = radius;
	if (r * 2 > h) {
		r = h / 2;
	}
	if (r * 2 > w) {
		r = w / 2;
	}
	if (r < 0) {
		r = 0;
	}

	for (py = 0; py < h; py++) {
		for (px = 0; px < w; px++) {
			int32_t cx = (px < r) ? r : ((px >= w - r) ? (w - 1 - r) : px);
			int32_t cy = (py < r) ? r : ((py >= h - r) ? (h - 1 - r) : py);
			int32_t dx = px - cx;
			int32_t dy = py - cy;
			int32_t d2 = dx * dx + dy * dy;
			if (d2 <= r * r) {
				bool is_border = (px == 0 || py == 0 || px == w - 1 || py == h - 1
				                  || (r > 1 && d2 >= (r - 1) * (r - 1)));
				mtk_rear_put_pixel(c, x + px, y + py, is_border ? border_color : fill_color);
			}
		}
	}
}

/* Blit RGB565 or BGRA8888 source buffer onto Rear AMOLED canvas with clipping & rotation. */
static inline void
mtk_rear_blit_rgb565(mtk_rear_canvas_t *c,
                     const uint16_t *src,
                     uint16_t src_w,
                     uint16_t src_h,
                     uint32_t src_stride_px,
                     int32_t dst_x,
                     int32_t dst_y,
                     meizu_rear_rot_t rot)
{
	uint16_t sy;
	uint16_t sx;

	if (src == NULL || src_w == 0U || src_h == 0U || src_stride_px < src_w) {
		return;
	}
	for (sy = 0U; sy < src_h; sy++) {
		const uint16_t *srow = &src[(uint32_t)sy * src_stride_px];
		for (sx = 0U; sx < src_w; sx++) {
			int32_t tx;
			int32_t ty;
			switch (rot) {
			case MEIZU_REAR_ROT_90:
				tx = dst_x + (int32_t)(src_h - 1U - sy);
				ty = dst_y + (int32_t)sx;
				break;
			case MEIZU_REAR_ROT_180:
				tx = dst_x + (int32_t)(src_w - 1U - sx);
				ty = dst_y + (int32_t)(src_h - 1U - sy);
				break;
			case MEIZU_REAR_ROT_270:
				tx = dst_x + (int32_t)sy;
				ty = dst_y + (int32_t)(src_w - 1U - sx);
				break;
			case MEIZU_REAR_ROT_0:
			default:
				tx = dst_x + (int32_t)sx;
				ty = dst_y + (int32_t)sy;
				break;
			}
			mtk_rear_put_pixel(c, tx, ty, srow[sx]);
		}
	}
}

static inline void
mtk_rear_blit_bgra8888(mtk_rear_canvas_t *c,
                       const uint32_t *src,
                       uint16_t src_w,
                       uint16_t src_h,
                       uint32_t src_stride_px,
                       int32_t dst_x,
                       int32_t dst_y,
                       meizu_rear_rot_t rot)
{
	uint16_t sy;
	uint16_t sx;

	if (src == NULL || src_w == 0U || src_h == 0U || src_stride_px < src_w) {
		return;
	}
	for (sy = 0U; sy < src_h; sy++) {
		const uint32_t *srow = &src[(uint32_t)sy * src_stride_px];
		for (sx = 0U; sx < src_w; sx++) {
			int32_t tx;
			int32_t ty;
			uint16_t px565 = mtk_bgra8888_to_rgb565(srow[sx]);
			switch (rot) {
			case MEIZU_REAR_ROT_90:
				tx = dst_x + (int32_t)(src_h - 1U - sy);
				ty = dst_y + (int32_t)sx;
				break;
			case MEIZU_REAR_ROT_180:
				tx = dst_x + (int32_t)(src_w - 1U - sx);
				ty = dst_y + (int32_t)(src_h - 1U - sy);
				break;
			case MEIZU_REAR_ROT_270:
				tx = dst_x + (int32_t)sy;
				ty = dst_y + (int32_t)(src_w - 1U - sx);
				break;
			case MEIZU_REAR_ROT_0:
			default:
				tx = dst_x + (int32_t)sx;
				ty = dst_y + (int32_t)sy;
				break;
			}
			mtk_rear_put_pixel(c, tx, ty, px565);
		}
	}
}

/* Convert & scale camera_isp NV12 (Y plane + interleaved UV plane) into rear AMOLED
 * selfie viewfinder rectangle with optional horizontal mirror! Integer BT.601 math.
 */
static inline void
mtk_rear_blit_nv12_selfie(mtk_rear_canvas_t *c,
                          const uint8_t *y_plane,
                          const uint8_t *uv_plane,
                          uint16_t src_w,
                          uint16_t src_h,
                          uint32_t y_stride,
                          uint32_t uv_stride,
                          int32_t dst_x,
                          int32_t dst_y,
                          uint16_t dst_w,
                          uint16_t dst_h,
                          bool mirror_x)
{
	uint16_t dy;
	uint16_t dx;

	if (y_plane == NULL || uv_plane == NULL || src_w < 2U || src_h < 2U || dst_w == 0U || dst_h == 0U) {
		return;
	}
	for (dy = 0U; dy < dst_h; dy++) {
		uint32_t sy = ((uint32_t)dy * (uint32_t)src_h) / (uint32_t)dst_h;
		if (sy >= src_h) {
			sy = src_h - 1U;
		}
		for (dx = 0U; dx < dst_w; dx++) {
			uint32_t sx_raw = ((uint32_t)dx * (uint32_t)src_w) / (uint32_t)dst_w;
			uint32_t sx     = mirror_x ? ((uint32_t)src_w - 1U - sx_raw) : sx_raw;
			int32_t  yv;
			int32_t  uv_u;
			int32_t  uv_v;
			int32_t  r;
			int32_t  g;
			int32_t  b;
			uint32_t uv_idx;

			if (sx >= src_w) {
				sx = src_w - 1U;
			}
			yv     = (int32_t)y_plane[sy * y_stride + sx];
			uv_idx = (sy >> 1) * uv_stride + (sx & ~1U);
			uv_u   = (int32_t)uv_plane[uv_idx] - 128;
			uv_v   = (int32_t)uv_plane[uv_idx + 1U] - 128;

			/* Fixed-point BT.601 YUV->RGB */
			r = yv + ((359 * uv_v) >> 8);
			g = yv - ((88 * uv_u + 183 * uv_v) >> 8);
			b = yv + ((454 * uv_u) >> 8);

			if (r < 0) r = 0; else if (r > 255) r = 255;
			if (g < 0) g = 0; else if (g > 255) g = 255;
			if (b < 0) b = 0; else if (b > 255) b = 255;

			mtk_rear_put_pixel(c, dst_x + (int32_t)dx, dst_y + (int32_t)dy,
			                   mtk_rgb888_to_rgb565((uint8_t)r, (uint8_t)g, (uint8_t)b));
		}
	}
}

/* Crisp compact 5x7 bitmap font (digits 0-9, uppercase A-Z, space, ':', '%', '-', '.', '!') */
static inline void
mtk_rear_get_glyph_5x7(char ch, uint8_t rows[7])
{
	uint8_t c = (uint8_t)ch;
	uint32_t i;

	if (c >= (uint8_t)'a' && c <= (uint8_t)'z') {
		c = (uint8_t)(c - (uint8_t)'a' + (uint8_t)'A');
	}
	for (i = 0U; i < 7U; i++) {
		rows[i] = 0U;
	}

	switch (c) {
	case '0': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x13; rows[3]=0x15; rows[4]=0x19; rows[5]=0x11; rows[6]=0x0E; break;
	case '1': rows[0]=0x04; rows[1]=0x0C; rows[2]=0x04; rows[3]=0x04; rows[4]=0x04; rows[5]=0x04; rows[6]=0x0E; break;
	case '2': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x01; rows[3]=0x06; rows[4]=0x08; rows[5]=0x10; rows[6]=0x1F; break;
	case '3': rows[0]=0x1E; rows[1]=0x01; rows[2]=0x01; rows[3]=0x0E; rows[4]=0x01; rows[5]=0x01; rows[6]=0x1E; break;
	case '4': rows[0]=0x02; rows[1]=0x06; rows[2]=0x0A; rows[3]=0x12; rows[4]=0x1F; rows[5]=0x02; rows[6]=0x02; break;
	case '5': rows[0]=0x1F; rows[1]=0x10; rows[2]=0x1E; rows[3]=0x01; rows[4]=0x01; rows[5]=0x11; rows[6]=0x0E; break;
	case '6': rows[0]=0x06; rows[1]=0x08; rows[2]=0x10; rows[3]=0x1E; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0E; break;
	case '7': rows[0]=0x1F; rows[1]=0x01; rows[2]=0x02; rows[3]=0x04; rows[4]=0x08; rows[5]=0x08; rows[6]=0x08; break;
	case '8': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x0E; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0E; break;
	case '9': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x0F; rows[4]=0x01; rows[5]=0x02; rows[6]=0x0C; break;
	case 'A': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1F; rows[4]=0x11; rows[5]=0x11; rows[6]=0x11; break;
	case 'B': rows[0]=0x1E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1E; rows[4]=0x11; rows[5]=0x11; rows[6]=0x1E; break;
	case 'C': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x10; rows[3]=0x10; rows[4]=0x10; rows[5]=0x11; rows[6]=0x0E; break;
	case 'D': rows[0]=0x1C; rows[1]=0x12; rows[2]=0x11; rows[3]=0x11; rows[4]=0x11; rows[5]=0x12; rows[6]=0x1C; break;
	case 'E': rows[0]=0x1F; rows[1]=0x10; rows[2]=0x10; rows[3]=0x1E; rows[4]=0x10; rows[5]=0x10; rows[6]=0x1F; break;
	case 'F': rows[0]=0x1F; rows[1]=0x10; rows[2]=0x10; rows[3]=0x1E; rows[4]=0x10; rows[5]=0x10; rows[6]=0x10; break;
	case 'G': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x10; rows[3]=0x17; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0F; break;
	case 'H': rows[0]=0x11; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1F; rows[4]=0x11; rows[5]=0x11; rows[6]=0x11; break;
	case 'I': rows[0]=0x0E; rows[1]=0x04; rows[2]=0x04; rows[3]=0x04; rows[4]=0x04; rows[5]=0x04; rows[6]=0x0E; break;
	case 'J': rows[0]=0x07; rows[1]=0x02; rows[2]=0x02; rows[3]=0x02; rows[4]=0x12; rows[5]=0x12; rows[6]=0x0C; break;
	case 'K': rows[0]=0x11; rows[1]=0x12; rows[2]=0x14; rows[3]=0x18; rows[4]=0x14; rows[5]=0x12; rows[6]=0x11; break;
	case 'L': rows[0]=0x10; rows[1]=0x10; rows[2]=0x10; rows[3]=0x10; rows[4]=0x10; rows[5]=0x10; rows[6]=0x1F; break;
	case 'M': rows[0]=0x11; rows[1]=0x1B; rows[2]=0x15; rows[3]=0x15; rows[4]=0x11; rows[5]=0x11; rows[6]=0x11; break;
	case 'N': rows[0]=0x11; rows[1]=0x19; rows[2]=0x15; rows[3]=0x13; rows[4]=0x11; rows[5]=0x11; rows[6]=0x11; break;
	case 'O': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x11; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0E; break;
	case 'P': rows[0]=0x1E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1E; rows[4]=0x10; rows[5]=0x10; rows[6]=0x10; break;
	case 'Q': rows[0]=0x0E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x11; rows[4]=0x15; rows[5]=0x12; rows[6]=0x0D; break;
	case 'R': rows[0]=0x1E; rows[1]=0x11; rows[2]=0x11; rows[3]=0x1E; rows[4]=0x14; rows[5]=0x12; rows[6]=0x11; break;
	case 'S': rows[0]=0x0F; rows[1]=0x10; rows[2]=0x10; rows[3]=0x0E; rows[4]=0x01; rows[5]=0x01; rows[6]=0x1E; break;
	case 'T': rows[0]=0x1F; rows[1]=0x04; rows[2]=0x04; rows[3]=0x04; rows[4]=0x04; rows[5]=0x04; rows[6]=0x04; break;
	case 'U': rows[0]=0x11; rows[1]=0x11; rows[2]=0x11; rows[3]=0x11; rows[4]=0x11; rows[5]=0x11; rows[6]=0x0E; break;
	case 'V': rows[0]=0x11; rows[1]=0x11; rows[2]=0x11; rows[3]=0x11; rows[4]=0x11; rows[5]=0x0A; rows[6]=0x04; break;
	case 'W': rows[0]=0x11; rows[1]=0x11; rows[2]=0x11; rows[3]=0x15; rows[4]=0x15; rows[5]=0x1B; rows[6]=0x11; break;
	case 'X': rows[0]=0x11; rows[1]=0x11; rows[2]=0x0A; rows[3]=0x04; rows[4]=0x0A; rows[5]=0x11; rows[6]=0x11; break;
	case 'Y': rows[0]=0x11; rows[1]=0x11; rows[2]=0x0A; rows[3]=0x04; rows[4]=0x04; rows[5]=0x04; rows[6]=0x04; break;
	case 'Z': rows[0]=0x1F; rows[1]=0x01; rows[2]=0x02; rows[3]=0x04; rows[4]=0x08; rows[5]=0x10; rows[6]=0x1F; break;
	case ':': rows[0]=0x00; rows[1]=0x04; rows[2]=0x04; rows[3]=0x00; rows[4]=0x04; rows[5]=0x04; rows[6]=0x00; break;
	case '%': rows[0]=0x18; rows[1]=0x19; rows[2]=0x02; rows[3]=0x04; rows[4]=0x08; rows[5]=0x13; rows[6]=0x03; break;
	case '-': rows[0]=0x00; rows[1]=0x00; rows[2]=0x00; rows[3]=0x1F; rows[4]=0x00; rows[5]=0x00; rows[6]=0x00; break;
	case '.': rows[0]=0x00; rows[1]=0x00; rows[2]=0x00; rows[3]=0x00; rows[4]=0x00; rows[5]=0x0C; rows[6]=0x0C; break;
	case '!': rows[0]=0x04; rows[1]=0x04; rows[2]=0x04; rows[3]=0x04; rows[4]=0x04; rows[5]=0x00; rows[6]=0x04; break;
	case '+': rows[0]=0x00; rows[1]=0x04; rows[2]=0x04; rows[3]=0x1F; rows[4]=0x04; rows[5]=0x04; rows[6]=0x00; break;
	default:  break;
	}
}

static inline void
mtk_rear_draw_char(mtk_rear_canvas_t *c,
                   int32_t x,
                   int32_t y,
                   char ch,
                   uint8_t scale,
                   uint16_t color)
{
	uint8_t rows[7];
	uint32_t r;
	uint32_t col;

	if (scale == 0U) {
		scale = 1U;
	}
	mtk_rear_get_glyph_5x7(ch, rows);
	for (r = 0U; r < 7U; r++) {
		for (col = 0U; col < 5U; col++) {
			if ((rows[r] & (1U << (4U - col))) != 0U) {
				mtk_rear_fill_rect(c,
				                   x + (int32_t)(col * scale),
				                   y + (int32_t)(r * scale),
				                   (int32_t)scale,
				                   (int32_t)scale,
				                   color);
			}
		}
	}
}

static inline void
mtk_rear_draw_text(mtk_rear_canvas_t *c,
                   int32_t x,
                   int32_t y,
                   const char *str,
                   uint8_t scale,
                   uint16_t color)
{
	int32_t cx = x;
	int32_t step = (int32_t)(6U * (scale == 0U ? 1U : scale));

	if (str == NULL) {
		return;
	}
	while (*str != '\0') {
		mtk_rear_draw_char(c, cx, y, *str, scale, color);
		cx += step;
		str++;
	}
}

/* ============================================================================
 * 8. AMOLED Burn-In Protection: Pixel-Shift, APL Limiter & Idle Dim/Sleep
 * ============================================================================ */

/* Deterministic bounded pixel-shift orbit: dx in [-4, +4], dy in [-6, +6].
 * Advances cleanly every step to prevent static clock/pill burn-in on RM67162.
 */
static inline void
mtk_rear_compute_pixel_shift(uint32_t step_idx, int32_t *dx_out, int32_t *dy_out)
{
	static const int8_t k_orbit_x[16] = {
		0, 2, 4, 4, 3, 1, -1, -3, -4, -4, -2, 0, 2, 3, 1, -2
	};
	static const int8_t k_orbit_y[16] = {
		-6, -5, -3, 0, 3, 5, 6, 5, 3, 0, -3, -5, -2, 2, 4, -2
	};
	uint32_t idx = step_idx & 15U;
	if (dx_out != NULL) {
		*dx_out = (int32_t)k_orbit_x[idx];
	}
	if (dy_out != NULL) {
		*dy_out = (int32_t)k_orbit_y[idx];
	}
}

/* Compute Average Pixel Luminance (0..255) across the 240x536 RGB565 frame. */
static inline uint32_t
mtk_rear_compute_apl(const mtk_rear_canvas_t *c)
{
	uint64_t sum = 0ULL;
	uint32_t n   = (uint32_t)c->width * (uint32_t)c->height;
	uint32_t i;

	if (n == 0U || c->fb_rgb565 == NULL) {
		return 0U;
	}
	for (i = 0U; i < n; i++) {
		uint16_t p = c->fb_rgb565[i];
		uint32_t r = ((uint32_t)(p >> 11) & 0x1FU) << 3;
		uint32_t g = ((uint32_t)(p >> 5) & 0x3FU) << 2;
		uint32_t b = ((uint32_t)p & 0x1FU) << 3;
		/* Fast Rec.601 luma approximation */
		sum += (77U * r + 150U * g + 29U * b) >> 8;
	}
	return (uint32_t)(sum / n);
}

/* Burn-in / thermal idle power manager */
typedef struct {
	uint32_t           idle_dim_sec;   /* default 15s */
	uint32_t           idle_sleep_sec; /* default 45s */
	uint8_t            active_bl;      /* user brightness 10..255 */
	uint8_t            dim_bl;         /* idle dim brightness (20) */
	uint8_t            effective_bl;
	meizu_rear_power_t power_state;
} mtk_rear_burnin_pm_t;

static inline void
mtk_rear_burnin_pm_init(mtk_rear_burnin_pm_t *pm, uint8_t active_bl)
{
	pm->idle_dim_sec   = 15U;
	pm->idle_sleep_sec = 45U;
	pm->active_bl      = mtk_rm67162_clamp_brightness(active_bl);
	pm->dim_bl         = 20U;
	pm->effective_bl   = pm->active_bl;
	pm->power_state    = MEIZU_REAR_POWER_ON;
}

static inline meizu_rear_power_t
mtk_rear_burnin_pm_step(mtk_rear_burnin_pm_t *pm, uint32_t idle_sec, uint32_t apl_255)
{
	if (idle_sec >= pm->idle_sleep_sec) {
		pm->power_state  = MEIZU_REAR_POWER_OFF;
		pm->effective_bl = 0U;
	} else if (idle_sec >= pm->idle_dim_sec) {
		pm->power_state  = MEIZU_REAR_POWER_IDLE_DIM;
		pm->effective_bl = pm->dim_bl;
	} else {
		uint32_t bl = pm->active_bl;
		/* If screen APL > 140 (~55% bright white), gently cap brightness to protect AMOLED */
		if (apl_255 > 140U && bl > 180U) {
			bl = 180U;
		}
		pm->power_state  = MEIZU_REAR_POWER_ON;
		pm->effective_bl = mtk_rm67162_clamp_brightness(bl);
	}
	return pm->power_state;
}

/* Render complete iOS StandBy / Dynamic Island / Selfie widget scene onto 240x536 AMOLED. */
static inline void
mtk_rear_render_standby(mtk_rear_canvas_t *c,
                        const meizu_rear_standby_req_t *req,
                        const uint8_t *selfie_y,
                        const uint8_t *selfie_uv,
                        uint16_t cam_w,
                        uint16_t cam_h)
{
	int32_t  sx = 0;
	int32_t  sy = 0;
	char     hh[3];
	char     mm[3];
	char     batt_txt[6];
	uint16_t col_black  = mtk_rgb888_to_rgb565(0U, 0U, 0U);
	uint16_t col_white  = mtk_rgb888_to_rgb565(245U, 245U, 248U);
	uint16_t col_amber  = mtk_rgb888_to_rgb565(255U, 159U, 10U);  /* iOS StandBy warm accent */
	uint16_t col_green  = mtk_rgb888_to_rgb565(48U, 209U, 88U);   /* iOS battery green */
	uint16_t col_red    = mtk_rgb888_to_rgb565(255U, 69U, 58U);   /* Low battery / recording */
	uint16_t col_pill   = mtk_rgb888_to_rgb565(24U, 24U, 28U);    /* Dynamic Island surface */
	uint16_t col_border = mtk_rgb888_to_rgb565(72U, 72U, 82U);
	uint16_t col_muted  = mtk_rgb888_to_rgb565(152U, 152U, 162U);
	uint16_t batt_col;
	uint8_t  pct;
	int32_t  fill_w;

	if (c == NULL || c->fb_rgb565 == NULL || req == NULL) {
		return;
	}

	/* True AMOLED pure-black background (0 mW per black pixel) */
	mtk_rear_clear(c, col_black);
	mtk_rear_compute_pixel_shift(req->tick / 10U, &sx, &sy);

	pct = req->battery_pct > 100U ? 100U : req->battery_pct;
	batt_col = (pct <= 20U && !req->charging) ? col_red : col_green;

	/* Top Dynamic Island pill */
	mtk_rear_draw_rounded_pill(c, 16 + sx, 20 + sy, 208, 44, 22, col_pill, col_border);
	if (req->mode == MEIZU_STANDBY_NOTIFY && req->title[0] != '\0') {
		mtk_rear_fill_rect(c, 30 + sx, 36 + sy, 10, 10, col_amber);
		mtk_rear_draw_text(c, 48 + sx, 35 + sy, req->title, 2U, col_white);
	} else if (req->mode == MEIZU_STANDBY_SELFIE) {
		mtk_rear_fill_rect(c, 30 + sx, 36 + sy, 10, 10, col_red);
		mtk_rear_draw_text(c, 48 + sx, 35 + sy, "SELFIE CAM", 2U, col_white);
	} else {
		mtk_rear_fill_rect(c, 32 + sx, 36 + sy, 8, 8, col_amber);
		mtk_rear_draw_text(c, 50 + sx, 35 + sy, "IOS STANDBY", 2U, col_muted);
	}

	if (req->mode == MEIZU_STANDBY_SELFIE) {
		/* Rear-camera selfie viewfinder (216x288 framed preview) */
		mtk_rear_draw_rounded_pill(c, 10 + sx, 84 + sy, 220, 296, 12, col_pill, col_border);
		if (selfie_y != NULL && selfie_uv != NULL && cam_w >= 2U && cam_h >= 2U) {
			mtk_rear_blit_nv12_selfie(c, selfie_y, selfie_uv,
			                          cam_w, cam_h, cam_w, cam_w,
			                          14 + sx, 88 + sy, 212U, 288U, true);
		} else {
			/* Fallback framing reticle when no live ISP frame attached */
			mtk_rear_fill_rect(c, 14 + sx, 88 + sy, 212, 288, mtk_rgb888_to_rgb565(16U, 20U, 28U));
			mtk_rear_draw_text(c, 42 + sx, 220 + sy, "ISP READY", 3U, col_amber);
		}
		if (req->countdown_sec > 0U && req->countdown_sec <= 9U) {
			char cd[2];
			cd[0] = (char)('0' + req->countdown_sec);
			cd[1] = '\0';
			mtk_rear_draw_text(c, 104 + sx, 200 + sy, cd, 6U, col_white);
		}
		/* Shutter ring indicator at bottom */
		mtk_rear_draw_rounded_pill(c, 92 + sx, 404 + sy, 56, 56, 28, col_white, col_amber);
		mtk_rear_draw_rounded_pill(c, 100 + sx, 412 + sy, 40, 40, 20, col_black, col_white);
	} else {
		/* Large stacked iOS StandBy clock (HH over MM) */
		hh[0] = (char)('0' + ((req->hour / 10U) % 10U));
		hh[1] = (char)('0' + (req->hour % 10U));
		hh[2] = '\0';
		mm[0] = (char)('0' + ((req->minute / 10U) % 10U));
		mm[1] = (char)('0' + (req->minute % 10U));
		mm[2] = '\0';

		mtk_rear_draw_text(c, 36 + sx, 104 + sy, hh, 13U, col_white);
		/* Blinking separator dots */
		if ((req->second & 1U) == 0U) {
			mtk_rear_fill_rect(c, 98 + sx, 206 + sy, 12, 12, col_amber);
			mtk_rear_fill_rect(c, 130 + sx, 206 + sy, 12, 12, col_amber);
		}
		mtk_rear_draw_text(c, 36 + sx, 232 + sy, mm, 13U, col_amber);

		/* Date line */
		if (req->date_str[0] != '\0') {
			mtk_rear_draw_text(c, 30 + sx, 344 + sy, req->date_str, 2U, col_muted);
		}

		/* Notification card when in NOTIFY mode */
		if (req->mode == MEIZU_STANDBY_NOTIFY && req->body[0] != '\0') {
			mtk_rear_draw_rounded_pill(c, 14 + sx, 374 + sy, 212, 54, 14, col_pill, col_amber);
			mtk_rear_draw_text(c, 26 + sx, 394 + sy, req->body, 2U, col_white);
		}
	}

	/* Bottom Battery Pill Widget */
	mtk_rear_draw_rounded_pill(c, 24 + sx, 472 + sy, 192, 42, 20, col_pill, col_border);
	/* Battery bar outline + fill */
	mtk_rear_fill_rect(c, 42 + sx, 484 + sy, 76, 18, col_border);
	mtk_rear_fill_rect(c, 44 + sx, 486 + sy, 72, 14, col_black);
	mtk_rear_fill_rect(c, 118 + sx, 489 + sy, 4, 8, col_border);
	fill_w = ((int32_t)pct * 70) / 100;
	if (fill_w > 0) {
		mtk_rear_fill_rect(c, 45 + sx, 487 + sy, fill_w, 12, batt_col);
	}
	if (pct == 100U) {
		batt_txt[0] = '1'; batt_txt[1] = '0'; batt_txt[2] = '0'; batt_txt[3] = '%'; batt_txt[4] = '\0';
	} else {
		batt_txt[0] = (pct >= 10U) ? (char)('0' + (pct / 10U)) : ' ';
		batt_txt[1] = (char)('0' + (pct % 10U));
		batt_txt[2] = '%';
		batt_txt[3] = req->charging ? '+' : '\0';
		batt_txt[4] = '\0';
	}
	mtk_rear_draw_text(c, 134 + sx, 486 + sy, batt_txt, 2U, col_white);
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_MEIZU_DISPLAY_LOGIC_H */

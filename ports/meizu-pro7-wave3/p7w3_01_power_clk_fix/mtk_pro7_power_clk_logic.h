/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mtk_pro7_power_clk_logic.h — Freestanding C11 Real-Silicon Clock-Gate,
 * SCPSYS MTCMOS Power-Domain & INFRA_TOPAXI Bus-Protect Pre-Flight Logic
 * for Meizu PRO 7 Standard (pro7s / M1792L, MT6757CD).
 *
 * Compiles cleanly under both XNU-8796 (-DKERNEL -mcpu=cortex-a53) and host
 * C11 (-std=c11 -Wall -Wextra -Wpedantic -Werror) with zero libc dependencies.
 *
 * Addresses all 6 critical real-silicon bus-hang traps audited in
 * PRO7_CLKS_PINS_AUDIT.md:
 *   1. I2C0..5 logical-to-HW CG mismatch + AP_DMA (SW_CG_1[18])
 *   2. SSUSB/MTU3 INFRA_SW_CG_2[1] (SSUSB_TOP_CG) + TOPCKGEN CLK_CFG_7
 *   3. Audio SCPSYS SYS_AUDIO (0x10006314) + INFRA_SW_CG_1[25] (AUDIO_CG)
 *   4. Camera SCPSYS SYS_ISP (0x10006308) + SYS_CAM (0x10006344) + CAMSYS_CG (0x1FC1)
 *   5. CONSYS/BTIF SCPSYS SYS_CONN (0x1000632C) + TOPAXI[13|14] + BTIF + AP_DMA
 *   6. Display (SYS_DIS/MM_CG0/MM_CG1/inverted MM_DUMMY_CG0/AP_PLL_CON0) &
 *      MSDC0 (SW_CG_1[2]/CLK_CFG_3[23]) defensive strictly read-only health probes
 *
 * SAFETY INVARIANT:
 *   All hardware writes are gated behind `meizu_clks_fix=1` (default 0).
 *   When `write_enabled == false`, ZERO MMIO writes are ever issued.
 */

#ifndef MTK_PRO7_POWER_CLK_LOGIC_H
#define MTK_PRO7_POWER_CLK_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__has_include)
#  if __has_include("mtk_pro7_clk_pin_defs.h")
#    include "mtk_pro7_clk_pin_defs.h"
#  else
#    include "../../meizu-pro7-work/p7_10_pro7_clks_pins_runbook/mtk_pro7_clk_pin_defs.h"
#  endif
#else
#  include "mtk_pro7_clk_pin_defs.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ==========================================================================
 * 1. Error Codes, MMIO Regions & Additional Verified Bit Masks
 * ========================================================================== */

typedef enum {
	MTK_PRO7_CLK_OK                   =  0,
	MTK_PRO7_CLK_ERR_INVAL            = -1,
	MTK_PRO7_CLK_ERR_NOT_INIT         = -2,
	MTK_PRO7_CLK_ERR_READONLY         = -3, /* meizu_clks_fix=0 prevented write */
	MTK_PRO7_CLK_ERR_GATED            = -4, /* clock gate or mux PDN still set */
	MTK_PRO7_CLK_ERR_PWR_OFF          = -5, /* MTCMOS power domain OFF or protected */
	MTK_PRO7_CLK_ERR_TIMEOUT_PWR_ON   = -6, /* SPM PWR_STATUS ACK timeout */
	MTK_PRO7_CLK_ERR_TIMEOUT_PWR_2ND  = -7, /* SPM PWR_STATUS_2ND ACK timeout */
	MTK_PRO7_CLK_ERR_TIMEOUT_SRAM     = -8, /* SRAM PDN ACK timeout */
	MTK_PRO7_CLK_ERR_TIMEOUT_BUS_PROT = -9, /* INFRA_TOPAXI_PROT_STA1 timeout */
	MTK_PRO7_CLK_ERR_TIMEOUT_CG       = -10,/* CG STA clear/set timeout */
	MTK_PRO7_CLK_ERR_TIMEOUT_PWR_OFF  = -11 /* SPM PWR_STATUS off timeout */
} mtk_pro7_clk_err_t;

typedef enum {
	MTK_PRO7_REG_TOPCKGEN = 0, /* 0x10000000 (0x2000) */
	MTK_PRO7_REG_INFRACFG = 1, /* 0x10001000 (0x1000) */
	MTK_PRO7_REG_SCPSYS   = 2, /* 0x10006000 (0x1000) */
	MTK_PRO7_REG_APMIXED  = 3, /* 0x1000C000 (0x1000) */
	MTK_PRO7_REG_MMSYS    = 4, /* 0x14000000 (0x1000) */
	MTK_PRO7_REG_CAMSYS   = 5, /* 0x1A000000 (0x1000) */
	MTK_PRO7_REG_COUNT    = 6
} mtk_pro7_clk_region_t;

/* MMIO window map sizes */
#define MT6757_TOPCKGEN_MAP_SIZE         0x2000u
#define MT6757_INFRACFG_MAP_SIZE         0x1000u
#define MT6757_SCPSYS_MAP_SIZE           0x1000u
#define MT6757_APMIXED_MAP_SIZE          0x1000u
#define MT6757_MMSYS_MAP_SIZE            0x1000u
#define MT6757_CAMSYS_MAP_SIZE           0x1000u

/* TOPCKGEN CLK_CFG_UPDATE bits matching PRO7_CLKS_PINS_AUDIT.md / clk-mt6757.c */
#define MT6757_TOP_AUDIO_UPD             MTK_BIT(17)
#define MT6757_TOP_AUD_INTBUS_UPD        MTK_BIT(18)
#define MT6757_TOP_SSUSB_SYS_UPD         MTK_BIT(28)
#define MT6757_TOP_SSUSB_XHCI_UPD        MTK_BIT(29)
#define MT6757_TOP_USB_TOP_UPD           MTK_BIT(30)

#define MT6757_TOP_SSUSB_ALL_PDN \
	(MT6757_TOP_SSUSB_SYS_PDN | MT6757_TOP_SSUSB_XHCI_PDN | MT6757_TOP_USB_TOP_PDN)
#define MT6757_TOP_SSUSB_ALL_UPD \
	(MT6757_TOP_SSUSB_SYS_UPD | MT6757_TOP_SSUSB_XHCI_UPD | MT6757_TOP_USB_TOP_UPD)
#define MT6757_TOP_AUDIO_ALL_PDN \
	(MT6757_TOP_AUDIO_PDN | MT6757_TOP_AUD_INTBUS_PDN)
#define MT6757_TOP_AUDIO_ALL_UPD \
	(MT6757_TOP_AUDIO_UPD | MT6757_TOP_AUD_INTBUS_UPD)

/* Display MMSYS required masks */
#define MT6757_MM0_SMI_REQ_MASK \
	(MTK_BIT(MT6757_MM0_SMI_COMMON) | MTK_BIT(MT6757_MM0_SMI_LARB0) | MTK_BIT(MT6757_MM0_SMI_LARB4))
#define MT6757_MM1_DSI0_REQ_MASK \
	(MTK_BIT(MT6757_MM1_DSI0_MM) | MTK_BIT(MT6757_MM1_DSI0_INTF))
#define MT6757_MM1_DSI1_REQ_MASK \
	(MTK_BIT(MT6757_MM1_DSI1_MM) | MTK_BIT(MT6757_MM1_DSI1_INTF))
/* INVERTED polarity in MMSYS_DUMMY_CG0 (0x140008A8): 1 = ON, 0 = OFF! */
#define MT6757_MMD0_MAIN_REQ_MASK \
	(MTK_BIT(MT6757_MMD0_DISP_OVL0) | MTK_BIT(MT6757_MMD0_DISP_RDMA0))
#define MT6757_MMD0_REAR_REQ_MASK \
	(MTK_BIT(MT6757_MMD0_DISP_OVL1) | MTK_BIT(MT6757_MMD0_DISP_RDMA1))

/* Logical I2C bus count on MT6757CD PRO 7 (I2C0..I2C5) */
#define MT6757_LOG_I2C_BUS_COUNT         6u

/* Default bounded poll count (with 1 us delay per iteration -> ~1 ms max) */
#define MT6757_CLK_DEFAULT_MAX_POLLS     1000u

/* ==========================================================================
 * 2. SCPSYS MTCMOS Power Domain Descriptors (MT6757CD)
 * ========================================================================== */

typedef enum {
	MTK_PRO7_PD_DIS   = 0, /* Read-only health check only (LK owns display) */
	MTK_PRO7_PD_AUDIO = 1, /* 0x10006314, STA=BIT(24), SRAM=0xF<<8/12 */
	MTK_PRO7_PD_ISP   = 2, /* 0x10006308, STA=BIT(5),  SRAM=0x3<<8/12 */
	MTK_PRO7_PD_CAM   = 3, /* 0x10006344, STA=BIT(27), SRAM=0x3<<8/12 */
	MTK_PRO7_PD_CONN  = 4, /* 0x1000632C, STA=BIT(1),  TOPAXI=BIT(13|14) */
	MTK_PRO7_PD_COUNT = 5
} mtk_pro7_pd_id_t;

typedef struct {
	mtk_pro7_pd_id_t id;
	const char      *name;
	uint32_t         pwr_con_off;
	uint32_t         sta_mask;
	uint32_t         sram_pdn_mask;
	uint32_t         sram_ack_mask;
	uint32_t         prot_en_off;
	uint32_t         prot_sta_off;
	uint32_t         prot_mask;
} mtk_pro7_pd_desc_t;

MTK_PRO7_INLINE const mtk_pro7_pd_desc_t *
mtk_pro7_pd_get_desc(mtk_pro7_pd_id_t id)
{
	static const mtk_pro7_pd_desc_t table[MTK_PRO7_PD_COUNT] = {
		[MTK_PRO7_PD_DIS] = {
			.id            = MTK_PRO7_PD_DIS,
			.name          = "SYS_DIS",
			.pwr_con_off   = MT6757_SPM_DIS_PWR_CON,
			.sta_mask      = MT6757_STA_DIS,
			.sram_pdn_mask = MT6757_DIS_SRAM_PDN,
			.sram_ack_mask = MT6757_DIS_SRAM_PDN_ACK,
			.prot_en_off   = MT6757_INFRA_TOPAXI_PROT_EN,
			.prot_sta_off  = MT6757_INFRA_TOPAXI_PROT_STA1,
			.prot_mask     = MT6757_PROT_DIS_MASK
		},
		[MTK_PRO7_PD_AUDIO] = {
			.id            = MTK_PRO7_PD_AUDIO,
			.name          = "SYS_AUDIO",
			.pwr_con_off   = MT6757_SPM_AUDIO_PWR_CON,
			.sta_mask      = MT6757_STA_AUDIO,
			.sram_pdn_mask = MT6757_AUDIO_SRAM_PDN,
			.sram_ack_mask = MT6757_AUDIO_SRAM_PDN_ACK,
			.prot_en_off   = 0u,
			.prot_sta_off  = 0u,
			.prot_mask     = 0u
		},
		[MTK_PRO7_PD_ISP] = {
			.id            = MTK_PRO7_PD_ISP,
			.name          = "SYS_ISP",
			.pwr_con_off   = MT6757_SPM_ISP_PWR_CON,
			.sta_mask      = MT6757_STA_ISP,
			.sram_pdn_mask = MT6757_ISP_SRAM_PDN,
			.sram_ack_mask = MT6757_ISP_SRAM_PDN_ACK,
			.prot_en_off   = 0u,
			.prot_sta_off  = 0u,
			.prot_mask     = 0u
		},
		[MTK_PRO7_PD_CAM] = {
			.id            = MTK_PRO7_PD_CAM,
			.name          = "SYS_CAM",
			.pwr_con_off   = MT6757_SPM_CAM_PWR_CON,
			.sta_mask      = MT6757_STA_CAM,
			.sram_pdn_mask = MT6757_CAM_SRAM_PDN,
			.sram_ack_mask = MT6757_CAM_SRAM_PDN_ACK,
			.prot_en_off   = 0u,
			.prot_sta_off  = 0u,
			.prot_mask     = 0u
		},
		[MTK_PRO7_PD_CONN] = {
			.id            = MTK_PRO7_PD_CONN,
			.name          = "SYS_CONN",
			.pwr_con_off   = MT6757_SPM_CONN_PWR_CON,
			.sta_mask      = MT6757_STA_CONN,
			.sram_pdn_mask = 0u,
			.sram_ack_mask = 0u,
			.prot_en_off   = MT6757_INFRA_TOPAXI_PROT_EN,
			.prot_sta_off  = MT6757_INFRA_TOPAXI_PROT_STA1,
			.prot_mask     = MT6757_PROT_CONN_MASK
		}
	};

	if ((unsigned)id >= (unsigned)MTK_PRO7_PD_COUNT) {
		return NULL;
	}
	return &table[id];
}

/* ==========================================================================
 * 3. Logical I2C0..5 -> Hardware INFRACFG_AO Clock-Gate Mapping Table
 * ========================================================================== */

typedef struct {
	uint32_t    logical_bus;
	uint32_t    cg_bank;      /* 0, 1, or 2 */
	uint32_t    cg_mask;      /* exact INFRA_SW_CG_<bank> bitmask */
	uint64_t    phys_base;    /* verified pro7s-a15-mt6757.dtsi reg base */
	const char *hw_clk_name;
} mtk_pro7_i2c_cg_map_t;

MTK_PRO7_INLINE const mtk_pro7_i2c_cg_map_t *
mtk_pro7_i2c_get_cg_map(uint32_t logical_bus)
{
	static const mtk_pro7_i2c_cg_map_t table[MT6757_LOG_I2C_BUS_COUNT] = {
		[0] = {
			.logical_bus = 0u,
			.cg_bank     = 0u,
			.cg_mask     = MT6757_LOG_I2C0_CG0_MASK, /* SW_CG_0[11] */
			.phys_base   = MT6757_I2C0_PA,
			.hw_clk_name = "I2C0"
		},
		[1] = {
			.logical_bus = 1u,
			.cg_bank     = 2u,
			.cg_mask     = MT6757_LOG_I2C1_CG2_MASK, /* SW_CG_2[22|21] */
			.phys_base   = MT6757_I2C1_PA,
			.hw_clk_name = "I2C1_IMM+ARB"
		},
		[2] = {
			.logical_bus = 2u,
			.cg_bank     = 2u,
			.cg_mask     = MT6757_LOG_I2C2_CG2_MASK, /* SW_CG_2[24|23] */
			.phys_base   = MT6757_I2C2_PA,
			.hw_clk_name = "I2C2_IMM+ARB"
		},
		[3] = {
			.logical_bus = 3u,
			.cg_bank     = 2u,
			.cg_mask     = MT6757_LOG_I2C3_CG2_MASK, /* SW_CG_2[7] = HW I2C4 */
			.phys_base   = MT6757_I2C3_PA,
			.hw_clk_name = "I2C4"
		},
		[4] = {
			.logical_bus = 4u,
			.cg_bank     = 2u,
			.cg_mask     = MT6757_LOG_I2C4_CG2_MASK, /* SW_CG_2[20|19] = HW I2C5_IMM+ARB */
			.phys_base   = MT6757_I2C4_PA,
			.hw_clk_name = "I2C5_IMM+ARB"
		},
		[5] = {
			.logical_bus = 5u,
			.cg_bank     = 0u,
			.cg_mask     = MT6757_LOG_I2C5_CG0_MASK, /* SW_CG_0[14] = HW I2C3 (APPM) */
			.phys_base   = MT6757_I2C5_PA,
			.hw_clk_name = "I2C3_APPM"
		}
	};

	if (logical_bus >= MT6757_LOG_I2C_BUS_COUNT) {
		return NULL;
	}
	return &table[logical_bus];
}

/* ==========================================================================
 * 4. Platform HAL Callbacks, Context & Telemetry Structures
 * ========================================================================== */

typedef struct {
	void     *opaque;
	uint32_t (*rd32)(void *opaque, mtk_pro7_clk_region_t reg, uint32_t off);
	void     (*wr32)(void *opaque, mtk_pro7_clk_region_t reg, uint32_t off, uint32_t val);
	void     (*udelay)(void *opaque, uint32_t us);
} mtk_pro7_clk_hal_t;

/* Subsystem enable tracking bits */
#define MTK_PRO7_CLK_SUB_I2C_BASE        0u /* bits 0..5 = I2C0..5 */
#define MTK_PRO7_CLK_SUB_SSUSB           MTK_BIT(6)
#define MTK_PRO7_CLK_SUB_AUDIO           MTK_BIT(7)
#define MTK_PRO7_CLK_SUB_CAMERA          MTK_BIT(8)
#define MTK_PRO7_CLK_SUB_CONSYS          MTK_BIT(9)

typedef struct {
	bool     sys_dis_on;
	bool     dis_prot_clear;
	bool     smi_ready;
	bool     main_dsi_cg_on;
	bool     rear_dsi_cg_on;
	bool     main_dummy_on;      /* INVERTED: 1 = ON */
	bool     rear_dummy_on;      /* INVERTED: 1 = ON */
	bool     mipi26m_dsi0_on;
	bool     mipi26m_dsi1_on;
	bool     main_ready;
	bool     rear_ready;
	uint32_t pwr_status;
	uint32_t pwr_status_2nd;
	uint32_t prot_sta1;
	uint32_t mm_cg0;
	uint32_t mm_cg1;
	uint32_t mm_dummy_cg0;
	uint32_t ap_pll_con0;
} mtk_pro7_disp_health_t;

typedef struct {
	bool     cg1_msdc0_on;       /* SW_CG_1[2] == 0 */
	bool     top_msdc0_on;       /* CLK_CFG_3[23] == 0 */
	bool     ready;
	uint32_t sw_cg1_sta;
	uint32_t clk_cfg_3;
} mtk_pro7_msdc0_health_t;

typedef struct {
	uint32_t pwr_status;
	uint32_t pwr_status_2nd;
	uint32_t topaxi_prot_en;
	uint32_t topaxi_prot_sta1;
	uint32_t infra_cg0_sta;
	uint32_t infra_cg1_sta;
	uint32_t infra_cg2_sta;
	bool     cam_cg_valid;
	uint32_t cam_cg_sta;
	mtk_pro7_disp_health_t  disp;
	mtk_pro7_msdc0_health_t msdc0;
} mtk_pro7_clk_snapshot_t;

typedef struct {
	mtk_pro7_clk_hal_t hal;
	bool               initialized;
	bool               write_enabled;      /* meizu_clks_fix=1 (default false!) */
	uint32_t           max_polls;
	uint32_t           powered_by_us_mask; /* MTK_BIT(mtk_pro7_pd_id_t) turned on by us */
	uint32_t           enabled_subsys_mask;
	uint32_t           write_count;
	uint32_t           blocked_writes;
	mtk_pro7_clk_err_t last_err;
} mtk_pro7_clk_ctx_t;

/* ==========================================================================
 * 5. Internal Gate-Checked MMIO Primitives
 * ========================================================================== */

MTK_PRO7_INLINE void
mtk_pro7_clk_ctx_init(mtk_pro7_clk_ctx_t *ctx,
                      const mtk_pro7_clk_hal_t *hal,
                      bool write_enabled,
                      uint32_t max_polls)
{
	if (ctx == NULL) {
		return;
	}
	ctx->hal.opaque        = (hal != NULL) ? hal->opaque : NULL;
	ctx->hal.rd32          = (hal != NULL) ? hal->rd32   : NULL;
	ctx->hal.wr32          = (hal != NULL) ? hal->wr32   : NULL;
	ctx->hal.udelay        = (hal != NULL) ? hal->udelay : NULL;
	ctx->write_enabled     = write_enabled;
	ctx->max_polls         = (max_polls != 0u) ? max_polls : MT6757_CLK_DEFAULT_MAX_POLLS;
	ctx->powered_by_us_mask  = 0u;
	ctx->enabled_subsys_mask = 0u;
	ctx->write_count       = 0u;
	ctx->blocked_writes    = 0u;
	ctx->last_err          = MTK_PRO7_CLK_OK;
	ctx->initialized       = (hal != NULL && hal->rd32 != NULL);
}

MTK_PRO7_INLINE uint32_t
mtk_pro7_clk_rd32(const mtk_pro7_clk_ctx_t *ctx, mtk_pro7_clk_region_t reg, uint32_t off)
{
	return ctx->hal.rd32(ctx->hal.opaque, reg, off);
}

MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_clk_wr32(mtk_pro7_clk_ctx_t *ctx, mtk_pro7_clk_region_t reg, uint32_t off, uint32_t val)
{
	if (!ctx->write_enabled) {
		ctx->blocked_writes++;
		ctx->last_err = MTK_PRO7_CLK_ERR_READONLY;
		return MTK_PRO7_CLK_ERR_READONLY;
	}
	if (ctx->hal.wr32 == NULL) {
		ctx->last_err = MTK_PRO7_CLK_ERR_NOT_INIT;
		return MTK_PRO7_CLK_ERR_NOT_INIT;
	}
	ctx->hal.wr32(ctx->hal.opaque, reg, off, val);
	ctx->write_count++;
	return MTK_PRO7_CLK_OK;
}

MTK_PRO7_INLINE void
mtk_pro7_clk_delay_us(const mtk_pro7_clk_ctx_t *ctx, uint32_t us)
{
	if (ctx->hal.udelay != NULL && us != 0u) {
		ctx->hal.udelay(ctx->hal.opaque, us);
	}
}

MTK_PRO7_INLINE bool
mtk_pro7_clk_poll_eq(const mtk_pro7_clk_ctx_t *ctx,
                     mtk_pro7_clk_region_t reg,
                     uint32_t off,
                     uint32_t mask,
                     uint32_t want)
{
	for (uint32_t i = 0u; i < ctx->max_polls; i++) {
		if ((mtk_pro7_clk_rd32(ctx, reg, off) & mask) == want) {
			return true;
		}
		mtk_pro7_clk_delay_us(ctx, 1u);
	}
	return (mtk_pro7_clk_rd32(ctx, reg, off) & mask) == want;
}

/* ==========================================================================
 * 6. INFRA_SW_CG_{0,1,2} SET / CLR / STA Helpers
 * ========================================================================== */

MTK_PRO7_INLINE bool
mtk_pro7_infra_cg_offsets(uint32_t bank, uint32_t *set_off, uint32_t *clr_off, uint32_t *sta_off)
{
	if (bank == 0u) {
		if (set_off != NULL) *set_off = MT6757_INFRA_SW_CG_0_SET;
		if (clr_off != NULL) *clr_off = MT6757_INFRA_SW_CG_0_CLR;
		if (sta_off != NULL) *sta_off = MT6757_INFRA_SW_CG_0_STA;
		return true;
	}
	if (bank == 1u) {
		if (set_off != NULL) *set_off = MT6757_INFRA_SW_CG_1_SET;
		if (clr_off != NULL) *clr_off = MT6757_INFRA_SW_CG_1_CLR;
		if (sta_off != NULL) *sta_off = MT6757_INFRA_SW_CG_1_STA;
		return true;
	}
	if (bank == 2u) {
		if (set_off != NULL) *set_off = MT6757_INFRA_SW_CG_2_SET;
		if (clr_off != NULL) *clr_off = MT6757_INFRA_SW_CG_2_CLR;
		if (sta_off != NULL) *sta_off = MT6757_INFRA_SW_CG_2_STA;
		return true;
	}
	return false;
}

MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_infra_cg_read_sta(const mtk_pro7_clk_ctx_t *ctx, uint32_t bank, uint32_t *sta_out)
{
	uint32_t sta_off = 0u;

	if (ctx == NULL || !ctx->initialized || sta_out == NULL) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}
	if (!mtk_pro7_infra_cg_offsets(bank, NULL, NULL, &sta_off)) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}
	*sta_out = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, sta_off);
	return MTK_PRO7_CLK_OK;
}

/* Ungate (clear bit -> clock ON) in INFRA_SW_CG_<bank>. No-op if already ON. */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_infra_cg_clr(mtk_pro7_clk_ctx_t *ctx, uint32_t bank, uint32_t mask)
{
	uint32_t clr_off = 0u;
	uint32_t sta_off = 0u;
	mtk_pro7_clk_err_t err;

	if (ctx == NULL || !ctx->initialized || mask == 0u) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}
	if (!mtk_pro7_infra_cg_offsets(bank, NULL, &clr_off, &sta_off)) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}
	if ((mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, sta_off) & mask) == 0u) {
		return MTK_PRO7_CLK_OK; /* Already ungated (0 = ON) */
	}
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_INFRACFG, clr_off, mask);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_INFRACFG, sta_off, mask, 0u)) {
		ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_CG;
		return MTK_PRO7_CLK_ERR_TIMEOUT_CG;
	}
	return MTK_PRO7_CLK_OK;
}

/* Gate (set bit -> clock OFF) in INFRA_SW_CG_<bank>. */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_infra_cg_set(mtk_pro7_clk_ctx_t *ctx, uint32_t bank, uint32_t mask)
{
	uint32_t set_off = 0u;
	uint32_t sta_off = 0u;
	mtk_pro7_clk_err_t err;

	if (ctx == NULL || !ctx->initialized || mask == 0u) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}
	if (!mtk_pro7_infra_cg_offsets(bank, &set_off, NULL, &sta_off)) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}
	if ((mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, sta_off) & mask) == mask) {
		return MTK_PRO7_CLK_OK; /* Already gated (1 = OFF) */
	}
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_INFRACFG, set_off, mask);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_INFRACFG, sta_off, mask, mask)) {
		ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_CG;
		return MTK_PRO7_CLK_ERR_TIMEOUT_CG;
	}
	return MTK_PRO7_CLK_OK;
}

/* ==========================================================================
 * 7. SCPSYS MTCMOS Power-On / Power-Off State Machine (MT6757CD clk-mt6757-pg.c)
 * ========================================================================== */

MTK_PRO7_INLINE bool
mtk_pro7_pd_is_on(const mtk_pro7_clk_ctx_t *ctx, mtk_pro7_pd_id_t id)
{
	const mtk_pro7_pd_desc_t *d = mtk_pro7_pd_get_desc(id);
	uint32_t st1, st2, con;

	if (ctx == NULL || !ctx->initialized || d == NULL) {
		return false;
	}
	st1 = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, MT6757_SPM_PWR_STATUS);
	st2 = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, MT6757_SPM_PWR_STATUS_2ND);
	if ((st1 & d->sta_mask) != d->sta_mask || (st2 & d->sta_mask) != d->sta_mask) {
		return false;
	}
	con = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	if ((con & MT6757_PWR_RST_B) == 0u ||
	    (con & MT6757_PWR_ISO) != 0u ||
	    (con & MT6757_PWR_CLK_DIS) != 0u) {
		return false;
	}
	if (d->sram_pdn_mask != 0u &&
	    ((con & d->sram_pdn_mask) != 0u || (con & d->sram_ack_mask) != 0u)) {
		return false;
	}
	if (d->prot_mask != 0u) {
		uint32_t prot_en  = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, d->prot_en_off);
		uint32_t prot_sta = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, d->prot_sta_off);
		if ((prot_en & d->prot_mask) != 0u || (prot_sta & d->prot_mask) != 0u) {
			return false;
		}
	}
	return true;
}

/*
 * Exact MT6757CD SCPSYS MTCMOS Power-ON FSM:
 *   0. Unlock SPM_POWERON_CONFIG_EN (0x0B160001)
 *   1. PWR_ON = 1     -> poll PWR_STATUS[sta] == 1
 *   2. PWR_ON_2ND = 1 -> poll PWR_STATUS_2ND[sta] == 1
 *   3. PWR_CLK_DIS = 0
 *   4. PWR_ISO = 0
 *   5. PWR_RST_B = 1
 *   6. SRAM_PDN = 0   -> poll SRAM_PDN_ACK == 0 (if domain has SRAM)
 *   7. TOPAXI_PROT_EN &= ~prot_mask -> poll TOPAXI_PROT_STA1 & prot_mask == 0 (if bus-protected)
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_pd_power_on(mtk_pro7_clk_ctx_t *ctx, mtk_pro7_pd_id_t id)
{
	const mtk_pro7_pd_desc_t *d = mtk_pro7_pd_get_desc(id);
	mtk_pro7_clk_err_t err;
	uint32_t v;

	if (ctx == NULL || !ctx->initialized || d == NULL) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}
	if (mtk_pro7_pd_is_on(ctx, id)) {
		return MTK_PRO7_CLK_OK; /* Already powered & bus-unprotected */
	}

	/* Step 0: Unlock SPM power-on config */
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS,
	                        MT6757_SPM_POWERON_CONFIG_EN, MT6757_SPM_PWR_ENABLE_VAL);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}

	/* Step 1: PWR_ON = 1 -> wait PWR_STATUS ACK */
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v | MT6757_PWR_ON);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_SCPSYS,
	                          MT6757_SPM_PWR_STATUS, d->sta_mask, d->sta_mask)) {
		ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_PWR_ON;
		return MTK_PRO7_CLK_ERR_TIMEOUT_PWR_ON;
	}

	/* Step 2: PWR_ON_2ND = 1 -> wait PWR_STATUS_2ND ACK */
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v | MT6757_PWR_ON_2ND);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_SCPSYS,
	                          MT6757_SPM_PWR_STATUS_2ND, d->sta_mask, d->sta_mask)) {
		ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_PWR_2ND;
		return MTK_PRO7_CLK_ERR_TIMEOUT_PWR_2ND;
	}

	/* Step 3: CLK_DIS = 0 */
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v & ~MT6757_PWR_CLK_DIS);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}

	/* Step 4: ISO = 0 */
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v & ~MT6757_PWR_ISO);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}

	/* Step 5: PWR_RST_B = 1 */
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v | MT6757_PWR_RST_B);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}

	/* Step 6: SRAM_PDN = 0 -> wait SRAM_PDN_ACK == 0 */
	if (d->sram_pdn_mask != 0u) {
		v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
		err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS,
		                        d->pwr_con_off, v & ~d->sram_pdn_mask);
		if (err != MTK_PRO7_CLK_OK) {
			return err;
		}
		if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_SCPSYS,
		                          d->pwr_con_off, d->sram_ack_mask, 0u)) {
			ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_SRAM;
			return MTK_PRO7_CLK_ERR_TIMEOUT_SRAM;
		}
	}

	/* Step 7: Release INFRA_TOPAXI bus protection */
	if (d->prot_mask != 0u) {
		v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, d->prot_en_off);
		err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_INFRACFG,
		                        d->prot_en_off, v & ~d->prot_mask);
		if (err != MTK_PRO7_CLK_OK) {
			return err;
		}
		if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_INFRACFG,
		                          d->prot_sta_off, d->prot_mask, 0u)) {
			ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_BUS_PROT;
			return MTK_PRO7_CLK_ERR_TIMEOUT_BUS_PROT;
		}
	}

	ctx->powered_by_us_mask |= MTK_BIT((uint32_t)id);
	return MTK_PRO7_CLK_OK;
}

/*
 * Exact MT6757CD SCPSYS MTCMOS Power-OFF FSM (reverse of power-on):
 *   1. Assert TOPAXI bus protection -> wait STA1 == prot_mask
 *   2. Set SRAM_PDN -> wait SRAM_PDN_ACK == sram_ack_mask
 *   3. ISO = 1
 *   4. CLK_DIS = 1
 *   5. PWR_RST_B = 0
 *   6. PWR_ON = 0, PWR_ON_2ND = 0
 *   7. Wait PWR_STATUS & PWR_STATUS_2ND == 0
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_pd_power_off(mtk_pro7_clk_ctx_t *ctx, mtk_pro7_pd_id_t id)
{
	const mtk_pro7_pd_desc_t *d = mtk_pro7_pd_get_desc(id);
	mtk_pro7_clk_err_t err;
	uint32_t v;

	if (ctx == NULL || !ctx->initialized || d == NULL) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}

	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS,
	                        MT6757_SPM_POWERON_CONFIG_EN, MT6757_SPM_PWR_ENABLE_VAL);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}

	/* Step 1: Assert INFRA_TOPAXI bus protection */
	if (d->prot_mask != 0u) {
		v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, d->prot_en_off);
		err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_INFRACFG,
		                        d->prot_en_off, v | d->prot_mask);
		if (err != MTK_PRO7_CLK_OK) {
			return err;
		}
		if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_INFRACFG,
		                          d->prot_sta_off, d->prot_mask, d->prot_mask)) {
			ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_BUS_PROT;
			return MTK_PRO7_CLK_ERR_TIMEOUT_BUS_PROT;
		}
	}

	/* Step 2: SRAM_PDN = 1 -> wait SRAM_PDN_ACK == sram_ack_mask */
	if (d->sram_pdn_mask != 0u) {
		v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
		err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS,
		                        d->pwr_con_off, v | d->sram_pdn_mask);
		if (err != MTK_PRO7_CLK_OK) {
			return err;
		}
		if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_SCPSYS,
		                          d->pwr_con_off, d->sram_ack_mask, d->sram_ack_mask)) {
			ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_SRAM;
			return MTK_PRO7_CLK_ERR_TIMEOUT_SRAM;
		}
	}

	/* Step 3: ISO = 1 */
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v | MT6757_PWR_ISO);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}

	/* Step 4: CLK_DIS = 1 */
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v | MT6757_PWR_CLK_DIS);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}

	/* Step 5: PWR_RST_B = 0 */
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v & ~MT6757_PWR_RST_B);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}

	/* Step 6: PWR_ON = 0, PWR_ON_2ND = 0 */
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v & ~MT6757_PWR_ON);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	v = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off);
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_SCPSYS, d->pwr_con_off, v & ~MT6757_PWR_ON_2ND);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}

	/* Step 7: Wait PWR_STATUS & PWR_STATUS_2ND clear */
	if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_SCPSYS,
	                          MT6757_SPM_PWR_STATUS, d->sta_mask, 0u) ||
	    !mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_SCPSYS,
	                          MT6757_SPM_PWR_STATUS_2ND, d->sta_mask, 0u)) {
		ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_PWR_OFF;
		return MTK_PRO7_CLK_ERR_TIMEOUT_PWR_OFF;
	}

	ctx->powered_by_us_mask &= ~MTK_BIT((uint32_t)id);
	return MTK_PRO7_CLK_OK;
}

/* ==========================================================================
 * 8. TOPCKGEN Mux PDN Ungate Helper (Conditional — 0 writes if already ON)
 * ========================================================================== */

MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_top_mux_unpdn(mtk_pro7_clk_ctx_t *ctx,
                       uint32_t cfg_off,
                       uint32_t cfg_clr_off,
                       uint32_t pdn_mask,
                       uint32_t upd_reg_off,
                       uint32_t upd_mask)
{
	uint32_t cur;
	mtk_pro7_clk_err_t err;

	cur = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_TOPCKGEN, cfg_off);
	if ((cur & pdn_mask) == 0u) {
		return MTK_PRO7_CLK_OK;
	}
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_TOPCKGEN, cfg_clr_off, pdn_mask);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_TOPCKGEN, upd_reg_off, upd_mask);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_TOPCKGEN, cfg_off, pdn_mask, 0u)) {
		ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_CG;
		return MTK_PRO7_CLK_ERR_TIMEOUT_CG;
	}
	return MTK_PRO7_CLK_OK;
}

/* ==========================================================================
 * 9. Six Subsystem Pre-Flight Enable & Read-Only Health Check Sequences
 * ========================================================================== */

/*
 * Trap #1: I2C0..5 (`mtk_meizu_i2c.c`)
 * Maps logical bus 0..5 to its exact HW INFRACFG_AO SW_CG_{0,2} bit(s) +
 * ungates AP_DMA (SW_CG_1[18]) + verifies TOPCKGEN CLK_CFG_8 I2C_PDN(23).
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_power_enable_i2c_bus(mtk_pro7_clk_ctx_t *ctx, uint32_t bus_id)
{
	const mtk_pro7_i2c_cg_map_t *m = mtk_pro7_i2c_get_cg_map(bus_id);
	mtk_pro7_clk_err_t err;

	if (ctx == NULL || !ctx->initialized || m == NULL) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}
	err = mtk_pro7_top_mux_unpdn(ctx,
	                             MT6757_CLK_CFG_8, MT6757_CLK_CFG_8_CLR,
	                             MT6757_TOP_I2C_PDN,
	                             MT6757_CLK_CFG_UPDATE1, MT6757_TOP_I2C_UPD1);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_infra_cg_clr(ctx, m->cg_bank, m->cg_mask);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_infra_cg_clr(ctx, 1u, MTK_BIT(MT6757_CG1_AP_DMA));
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	ctx->enabled_subsys_mask |= MTK_BIT(MTK_PRO7_CLK_SUB_I2C_BASE + bus_id);
	return MTK_PRO7_CLK_OK;
}

/*
 * Trap #2: SSUSB / MTU3 (`mtk_mtu3.c`)
 * Ungates INFRA_SW_CG_2[1] (SSUSB_TOP_CG) and verifies TOPCKGEN CLK_CFG_7
 * SSUSB/USB_TOP muxes before touching 0x11280700 IPPC.
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_power_enable_ssusb(mtk_pro7_clk_ctx_t *ctx)
{
	mtk_pro7_clk_err_t err;

	if (ctx == NULL || !ctx->initialized) {
		return MTK_PRO7_CLK_ERR_NOT_INIT;
	}
	err = mtk_pro7_top_mux_unpdn(ctx,
	                             MT6757_CLK_CFG_7, MT6757_CLK_CFG_7_CLR,
	                             MT6757_TOP_SSUSB_ALL_PDN,
	                             MT6757_CLK_CFG_UPDATE, MT6757_TOP_SSUSB_ALL_UPD);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_infra_cg_clr(ctx, 2u, MTK_BIT(MT6757_CG2_SSUSB_TOP));
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	ctx->enabled_subsys_mask |= MTK_PRO7_CLK_SUB_SSUSB;
	return MTK_PRO7_CLK_OK;
}

/*
 * Trap #3: Audio AFE (`mtk_meizu_afe.c`)
 * Enables SCPSYS SYS_AUDIO (0x10006314, STA=24, SRAM=0xF<<8/12) +
 * INFRA_SW_CG_1[25] (AUDIO_CG) + INFRA_SW_CG_2[4] (AUDIO_26M_BCLK) +
 * TOPCKGEN CLK_CFG_4 AUDIO/AUD_INTBUS before touching 0x11220000.
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_power_enable_audio(mtk_pro7_clk_ctx_t *ctx)
{
	mtk_pro7_clk_err_t err;

	if (ctx == NULL || !ctx->initialized) {
		return MTK_PRO7_CLK_ERR_NOT_INIT;
	}
	err = mtk_pro7_pd_power_on(ctx, MTK_PRO7_PD_AUDIO);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_top_mux_unpdn(ctx,
	                             MT6757_CLK_CFG_4, MT6757_CLK_CFG_4_CLR,
	                             MT6757_TOP_AUDIO_ALL_PDN,
	                             MT6757_CLK_CFG_UPDATE, MT6757_TOP_AUDIO_ALL_UPD);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_infra_cg_clr(ctx, 1u, MTK_BIT(MT6757_CG1_AUDIO));
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_infra_cg_clr(ctx, 2u, MTK_BIT(MT6757_CG2_AUDIO_26M_BCLK));
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	ctx->enabled_subsys_mask |= MTK_PRO7_CLK_SUB_AUDIO;
	return MTK_PRO7_CLK_OK;
}

/*
 * Trap #4: Camera SENINF/CAMSV (`mtk_meizu_camera.c`)
 * Enables SCPSYS SYS_ISP (0x10006308, STA=5, SRAM=0x3<<8/12) ->
 * SCPSYS SYS_CAM (0x10006344, STA=27, SRAM=0x3<<8/12) ->
 * CAMSYS_CG_CLR (0x1A000008, 0x1FC1) before touching 0x1A040000/0x1A050000.
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_power_enable_camera(mtk_pro7_clk_ctx_t *ctx)
{
	mtk_pro7_clk_err_t err;

	if (ctx == NULL || !ctx->initialized) {
		return MTK_PRO7_CLK_ERR_NOT_INIT;
	}
	err = mtk_pro7_pd_power_on(ctx, MTK_PRO7_PD_ISP);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_pd_power_on(ctx, MTK_PRO7_PD_CAM);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	/* Only safe to touch CAMSYS (0x1A000000) after SYS_ISP & SYS_CAM are ON! */
	if ((mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_CAMSYS, MT6757_CAMSYS_CG_STA) &
	     MT6757_CAM_BOOT_PDN_MASK) != 0u) {
		err = mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_CAMSYS,
		                        MT6757_CAMSYS_CG_CLR, MT6757_CAM_BOOT_PDN_MASK);
		if (err != MTK_PRO7_CLK_OK) {
			return err;
		}
		if (!mtk_pro7_clk_poll_eq(ctx, MTK_PRO7_REG_CAMSYS,
		                          MT6757_CAMSYS_CG_STA,
		                          MT6757_CAM_BOOT_PDN_MASK, 0u)) {
			ctx->last_err = MTK_PRO7_CLK_ERR_TIMEOUT_CG;
			return MTK_PRO7_CLK_ERR_TIMEOUT_CG;
		}
	}
	ctx->enabled_subsys_mask |= MTK_PRO7_CLK_SUB_CAMERA;
	return MTK_PRO7_CLK_OK;
}

/*
 * Trap #5: CONSYS / BTIF (`mtk_meizu_btif_connsys.c`)
 * Enables SCPSYS SYS_CONN (0x1000632C, STA=1) + clears TOPAXI[13|14] +
 * ungates INFRA_SW_CG_0[31] (BTIF), INFRA_SW_CG_0[3] (PMIC_CONN), and
 * INFRA_SW_CG_1[18] (AP_DMA) before touching 0x1100C000/0x18070000.
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_power_enable_consys(mtk_pro7_clk_ctx_t *ctx)
{
	mtk_pro7_clk_err_t err;

	if (ctx == NULL || !ctx->initialized) {
		return MTK_PRO7_CLK_ERR_NOT_INIT;
	}
	err = mtk_pro7_pd_power_on(ctx, MTK_PRO7_PD_CONN);
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_infra_cg_clr(ctx, 0u, MTK_BIT(MT6757_CG0_BTIF));
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_infra_cg_clr(ctx, 0u, MTK_BIT(MT6757_CG0_PMIC_CONN));
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	err = mtk_pro7_infra_cg_clr(ctx, 1u, MTK_BIT(MT6757_CG1_AP_DMA));
	if (err != MTK_PRO7_CLK_OK) {
		return err;
	}
	ctx->enabled_subsys_mask |= MTK_PRO7_CLK_SUB_CONSYS;
	return MTK_PRO7_CLK_OK;
}

/*
 * Trap #6a: Display (`mtk_meizu_fb.c`, `mtk_pro7_rear_amoled.c`)
 * STRICTLY READ-ONLY defensive health probe! Never issues any MMIO write.
 * Safely checks SPM_PWR_STATUS[3] & TOPAXI_PROT_STA1[1|2] BEFORE reading
 * MMSYS (0x14000000) to avoid hanging the bus if SYS_DIS is powered down.
 * Correctly handles INVERTED polarity on MMSYS_DUMMY_CG0 (1 = ON, 0 = OFF!).
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_power_probe_display(const mtk_pro7_clk_ctx_t *ctx,
                             bool rear_panel,
                             mtk_pro7_disp_health_t *out)
{
	mtk_pro7_disp_health_t h;

	if (ctx == NULL || !ctx->initialized) {
		return MTK_PRO7_CLK_ERR_NOT_INIT;
	}
	h.sys_dis_on      = false;
	h.dis_prot_clear  = false;
	h.smi_ready       = false;
	h.main_dsi_cg_on  = false;
	h.rear_dsi_cg_on  = false;
	h.main_dummy_on   = false;
	h.rear_dummy_on   = false;
	h.mipi26m_dsi0_on = false;
	h.mipi26m_dsi1_on = false;
	h.main_ready      = false;
	h.rear_ready      = false;
	h.mm_cg0          = 0xFFFFFFFFu;
	h.mm_cg1          = 0xFFFFFFFFu;
	h.mm_dummy_cg0    = 0u;

	h.pwr_status      = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, MT6757_SPM_PWR_STATUS);
	h.pwr_status_2nd  = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, MT6757_SPM_PWR_STATUS_2ND);
	h.prot_sta1       = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, MT6757_INFRA_TOPAXI_PROT_STA1);
	h.ap_pll_con0     = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_APMIXED, MT6757_AP_PLL_CON0);

	h.sys_dis_on      = ((h.pwr_status & MT6757_STA_DIS) != 0u) &&
	                    ((h.pwr_status_2nd & MT6757_STA_DIS) != 0u);
	h.dis_prot_clear  = ((h.prot_sta1 & MT6757_PROT_DIS_MASK) == 0u);
	h.mipi26m_dsi0_on = ((h.ap_pll_con0 & MT6757_AP_PLL_MIPI26M_DSI0) != 0u);
	h.mipi26m_dsi1_on = ((h.ap_pll_con0 & MT6757_AP_PLL_MIPI26M_DSI1) != 0u);

	/* Only read MMSYS (0x14000000) if SYS_DIS is ON and bus-unprotected! */
	if (h.sys_dis_on && h.dis_prot_clear) {
		h.mm_cg0       = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_MMSYS, MT6757_MMSYS_CG_CON0);
		h.mm_cg1       = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_MMSYS, MT6757_MMSYS_CG_CON1);
		h.mm_dummy_cg0 = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_MMSYS, MT6757_MMSYS_DUMMY_CG0);

		h.smi_ready      = ((h.mm_cg0 & MT6757_MM0_SMI_REQ_MASK) == 0u);
		h.main_dsi_cg_on = ((h.mm_cg1 & MT6757_MM1_DSI0_REQ_MASK) == 0u);
		h.rear_dsi_cg_on = ((h.mm_cg1 & MT6757_MM1_DSI1_REQ_MASK) == 0u);
		/* INVERTED: 1 = ON in MMSYS_DUMMY_CG0! */
		h.main_dummy_on  = ((h.mm_dummy_cg0 & MT6757_MMD0_MAIN_REQ_MASK) == MT6757_MMD0_MAIN_REQ_MASK);
		h.rear_dummy_on  = ((h.mm_dummy_cg0 & MT6757_MMD0_REAR_REQ_MASK) == MT6757_MMD0_REAR_REQ_MASK);
	}

	h.main_ready = h.sys_dis_on && h.dis_prot_clear && h.smi_ready &&
	               h.main_dsi_cg_on && h.main_dummy_on && h.mipi26m_dsi0_on;
	h.rear_ready = h.sys_dis_on && h.dis_prot_clear && h.smi_ready &&
	               h.rear_dsi_cg_on && h.rear_dummy_on && h.mipi26m_dsi1_on;

	if (out != NULL) {
		*out = h;
	}
	if (!h.sys_dis_on || !h.dis_prot_clear) {
		return MTK_PRO7_CLK_ERR_PWR_OFF;
	}
	if (rear_panel ? !h.rear_ready : !h.main_ready) {
		return MTK_PRO7_CLK_ERR_GATED;
	}
	return MTK_PRO7_CLK_OK;
}

/*
 * Trap #6b: MSDC0 / eMMC (`mtk_meizu_emmc.c`)
 * STRICTLY READ-ONLY defensive check of INFRA_SW_CG_1[2] (MSDC0_CG == 0) and
 * TOPCKGEN CLK_CFG_3[23] (MSDC50_0_PDN == 0). Never writes or resets MSDC0.
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_power_probe_msdc0(const mtk_pro7_clk_ctx_t *ctx,
                           mtk_pro7_msdc0_health_t *out)
{
	mtk_pro7_msdc0_health_t h;

	if (ctx == NULL || !ctx->initialized) {
		return MTK_PRO7_CLK_ERR_NOT_INIT;
	}
	h.sw_cg1_sta   = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, MT6757_INFRA_SW_CG_1_STA);
	h.clk_cfg_3    = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_TOPCKGEN, MT6757_CLK_CFG_3);
	h.cg1_msdc0_on = ((h.sw_cg1_sta & MTK_BIT(MT6757_CG1_MSDC0)) == 0u);
	h.top_msdc0_on = ((h.clk_cfg_3 & MT6757_TOP_MSDC50_0_PDN) == 0u);
	h.ready        = h.cg1_msdc0_on && h.top_msdc0_on;

	if (out != NULL) {
		*out = h;
	}
	return h.ready ? MTK_PRO7_CLK_OK : MTK_PRO7_CLK_ERR_GATED;
}

/*
 * Read-only snapshot of all power/clock status registers for sysctl telemetry.
 * Strictly zero writes; guards MMSYS & CAMSYS reads behind their SCPSYS bits.
 */
MTK_PRO7_INLINE mtk_pro7_clk_err_t
mtk_pro7_power_read_snapshot(const mtk_pro7_clk_ctx_t *ctx,
                             mtk_pro7_clk_snapshot_t *snap)
{
	if (ctx == NULL || !ctx->initialized || snap == NULL) {
		return MTK_PRO7_CLK_ERR_INVAL;
	}
	snap->pwr_status       = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, MT6757_SPM_PWR_STATUS);
	snap->pwr_status_2nd   = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_SCPSYS, MT6757_SPM_PWR_STATUS_2ND);
	snap->topaxi_prot_en   = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, MT6757_INFRA_TOPAXI_PROT_EN);
	snap->topaxi_prot_sta1 = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, MT6757_INFRA_TOPAXI_PROT_STA1);
	snap->infra_cg0_sta    = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, MT6757_INFRA_SW_CG_0_STA);
	snap->infra_cg1_sta    = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, MT6757_INFRA_SW_CG_1_STA);
	snap->infra_cg2_sta    = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_INFRACFG, MT6757_INFRA_SW_CG_2_STA);

	/* Guard CAMSYS read behind SYS_ISP & SYS_CAM power status */
	if (((snap->pwr_status & (MT6757_STA_ISP | MT6757_STA_CAM)) ==
	     (MT6757_STA_ISP | MT6757_STA_CAM)) &&
	    ((snap->pwr_status_2nd & (MT6757_STA_ISP | MT6757_STA_CAM)) ==
	     (MT6757_STA_ISP | MT6757_STA_CAM))) {
		snap->cam_cg_valid = true;
		snap->cam_cg_sta   = mtk_pro7_clk_rd32(ctx, MTK_PRO7_REG_CAMSYS, MT6757_CAMSYS_CG_STA);
	} else {
		snap->cam_cg_valid = false;
		snap->cam_cg_sta   = 0xFFFFFFFFu;
	}

	(void)mtk_pro7_power_probe_display(ctx, false, &snap->disp);
	(void)mtk_pro7_power_probe_msdc0(ctx, &snap->msdc0);
	return MTK_PRO7_CLK_OK;
}

/*
 * Quiesce helper for warm-return: cleanly powers down ONLY SCPSYS domains
 * that this module itself powered on (never touches SYS_DIS or LK-owned rails).
 * Issues ZERO writes when write_enabled == false.
 */
MTK_PRO7_INLINE void
mtk_pro7_power_quiesce(mtk_pro7_clk_ctx_t *ctx)
{
	if (ctx == NULL || !ctx->initialized || !ctx->write_enabled) {
		return;
	}
	/* Gate CAMSYS clocks before powering off SYS_CAM -> SYS_ISP */
	if ((ctx->powered_by_us_mask & MTK_BIT((uint32_t)MTK_PRO7_PD_CAM)) != 0u) {
		(void)mtk_pro7_clk_wr32(ctx, MTK_PRO7_REG_CAMSYS,
		                        MT6757_CAMSYS_CG_SET, MT6757_CAM_BOOT_PDN_MASK);
		(void)mtk_pro7_pd_power_off(ctx, MTK_PRO7_PD_CAM);
	}
	if ((ctx->powered_by_us_mask & MTK_BIT((uint32_t)MTK_PRO7_PD_ISP)) != 0u) {
		(void)mtk_pro7_pd_power_off(ctx, MTK_PRO7_PD_ISP);
	}
	if ((ctx->powered_by_us_mask & MTK_BIT((uint32_t)MTK_PRO7_PD_AUDIO)) != 0u) {
		(void)mtk_pro7_infra_cg_set(ctx, 1u, MTK_BIT(MT6757_CG1_AUDIO));
		(void)mtk_pro7_pd_power_off(ctx, MTK_PRO7_PD_AUDIO);
	}
	if ((ctx->powered_by_us_mask & MTK_BIT((uint32_t)MTK_PRO7_PD_CONN)) != 0u) {
		(void)mtk_pro7_infra_cg_set(ctx, 0u, MTK_BIT(MT6757_CG0_BTIF));
		(void)mtk_pro7_pd_power_off(ctx, MTK_PRO7_PD_CONN);
	}
}

/* ==========================================================================
 * 10. XNU Kernel Module Public C API Prototypes (bsd/dev/mtk_pro7_power_clk.c)
 * ========================================================================== */

#ifdef KERNEL
int  mtk_pro7_clk_init(void);
int  mtk_pro7_clk_enable_i2c_bus(uint32_t bus_id);
int  mtk_pro7_clk_enable_ssusb(void);
int  mtk_pro7_clk_enable_audio(void);
int  mtk_pro7_clk_enable_camera(void);
int  mtk_pro7_clk_enable_consys(void);
int  mtk_pro7_clk_check_display(bool rear_panel);
int  mtk_pro7_clk_check_msdc0(void);
void mtk_pro7_clk_quiesce(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* MTK_PRO7_POWER_CLK_LOGIC_H */

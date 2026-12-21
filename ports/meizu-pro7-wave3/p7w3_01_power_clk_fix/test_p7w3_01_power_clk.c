/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * test_p7w3_01_power_clk.c — Host C11 ASan/UBSan Verification Suite for
 * mtk_pro7_power_clk_logic.h (Meizu PRO 7 MT6757CD Clock-Gate, SCPSYS MTCMOS
 * & INFRA_TOPAXI Bus-Protect Pre-Flight Module).
 *
 * Simulates the real MT6757CD SCPSYS/INFRACFG_AO/TOPCKGEN/APMIXEDSYS/MMSYS/CAMSYS
 * MMIO register banks, enforces strict bus-hang assertions (e.g., aborting if
 * CAMSYS or MMSYS is accessed while its SCPSYS MTCMOS domain is OFF or bus-
 * protected!), verifies exact SCPSYS FSM write ordering, all 6 subsystem
 * sequences, exact I2C0..5 logical->HW CG bits, inverted MM_DUMMY_CG0 polarity,
 * every timeout error path, warm-return quiesce, and strict 0-write guarantee
 * when meizu_clks_fix=0.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_pro7_power_clk_logic.h"

/* =========================================================================
 * Test Harness Accounting
 * ========================================================================= */

static int g_pass = 0;
static int g_fail = 0;

#define EXPECT_TRUE(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

#define EXPECT_EQ_U32(got, want, msg) do { \
	uint32_t _g = (uint32_t)(got); \
	uint32_t _w = (uint32_t)(want); \
	if (_g == _w) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s (got=0x%08" PRIx32 ", want=0x%08" PRIx32 ")\n", \
		        __FILE__, __LINE__, (msg), _g, _w); \
	} \
} while (0)

#define EXPECT_EQ_INT(got, want, msg) do { \
	int _g = (int)(got); \
	int _w = (int)(want); \
	if (_g == _w) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s (got=%d, want=%d)\n", \
		        __FILE__, __LINE__, (msg), _g, _w); \
	} \
} while (0)

/* =========================================================================
 * Simulated MT6757CD Multi-Block MMIO Register Bank
 * ========================================================================= */

#define SIM_REG_WORDS     (0x2000u / 4u)
#define SIM_TRACE_MAX     512u

typedef struct {
	mtk_pro7_clk_region_t reg;
	uint32_t              off;
	uint32_t              val;
} sim_wr_event_t;

typedef struct {
	uint32_t regs[MTK_PRO7_REG_COUNT][SIM_REG_WORDS];
	uint32_t total_reads;
	uint32_t total_writes;
	uint32_t total_delay_us;
	uint32_t bus_hang_faults; /* incremented if MMSYS/CAMSYS touched while powered OFF */

	/* Fault-injection knobs for timeout tests */
	bool fail_pwr_ack_1st;
	bool fail_pwr_ack_2nd;
	bool fail_sram_ack;
	bool fail_bus_prot_ack;
	bool fail_infra_cg_ack;
	bool fail_camsys_cg_ack;
	bool fail_pwr_off_ack;
	bool require_spm_unlock;

	/* Write trace log for strict FSM order verification */
	sim_wr_event_t trace[SIM_TRACE_MAX];
	uint32_t       trace_len;
} sim_mt6757_t;

static void
sim_init_boot_state(sim_mt6757_t *s)
{
	memset(s, 0, sizeof(*s));
	s->require_spm_unlock = true;

	/* Bootup clock gates matching clk-mt6757.c CG_BOOTUP_PDN=1 */
	s->regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_SW_CG_0_STA >> 2] = MT6757_INFRA0_BOOT_PDN_MASK;
	s->regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_SW_CG_1_STA >> 2] = MT6757_INFRA1_BOOT_PDN_MASK;
	s->regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_SW_CG_2_STA >> 2] = MT6757_INFRA2_BOOT_PDN_MASK;
	/* LK leaves MSDC0 ungated at boot (SW_CG_1[2] = 0) */
	s->regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_SW_CG_1_STA >> 2] &= ~MTK_BIT(MT6757_CG1_MSDC0);

	/* TOPAXI: CONN protected at boot; DIS unprotected (LK display ON) */
	s->regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_TOPAXI_PROT_EN >> 2]   = MT6757_PROT_CONN_MASK;
	s->regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_TOPAXI_PROT_STA1 >> 2] = MT6757_PROT_CONN_MASK;

	/* SCPSYS: SYS_DIS ON (LK display), SYS_AUDIO/ISP/CAM/CONN OFF */
	s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_PWR_STATUS >> 2]     = MT6757_STA_DIS | MT6757_STA_IFR;
	s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_PWR_STATUS_2ND >> 2] = MT6757_STA_DIS | MT6757_STA_IFR;
	s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_DIS_PWR_CON >> 2]    =
		MT6757_PWR_ON | MT6757_PWR_ON_2ND | MT6757_PWR_RST_B;

	/* Off domains start isolated, clock-disabled, reset asserted, SRAM powered down */
	s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_AUDIO_PWR_CON >> 2] =
		MT6757_PWR_ISO | MT6757_PWR_CLK_DIS | MT6757_AUDIO_SRAM_PDN | MT6757_AUDIO_SRAM_PDN_ACK;
	s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_ISP_PWR_CON >> 2] =
		MT6757_PWR_ISO | MT6757_PWR_CLK_DIS | MT6757_ISP_SRAM_PDN | MT6757_ISP_SRAM_PDN_ACK;
	s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_CAM_PWR_CON >> 2] =
		MT6757_PWR_ISO | MT6757_PWR_CLK_DIS | MT6757_CAM_SRAM_PDN | MT6757_CAM_SRAM_PDN_ACK;
	s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_CONN_PWR_CON >> 2] =
		MT6757_PWR_ISO | MT6757_PWR_CLK_DIS;

	/* MMSYS: LK leaves SMI, DSI0, DSI1, OVL0/RDMA0, OVL1/RDMA1 ON */
	s->regs[MTK_PRO7_REG_MMSYS][MT6757_MMSYS_CG_CON0 >> 2]    = MT6757_MM0_BOOT_PDN_MASK;
	s->regs[MTK_PRO7_REG_MMSYS][MT6757_MMSYS_CG_CON1 >> 2]    = MT6757_MM1_BOOT_PDN_MASK;
	/* INVERTED: 1 = ON */
	s->regs[MTK_PRO7_REG_MMSYS][MT6757_MMSYS_DUMMY_CG0 >> 2]  =
		MT6757_MMD0_MAIN_REQ_MASK | MT6757_MMD0_REAR_REQ_MASK;

	/* APMIXEDSYS: LK leaves MIPI 26M clocks for DSI0 & DSI1 ON */
	s->regs[MTK_PRO7_REG_APMIXED][MT6757_AP_PLL_CON0 >> 2] =
		MT6757_AP_PLL_MIPI26M_DSI0 | MT6757_AP_PLL_MIPI26M_DSI1;

	/* CAMSYS: all clocks gated (1 = OFF) */
	s->regs[MTK_PRO7_REG_CAMSYS][MT6757_CAMSYS_CG_STA >> 2] = MT6757_CAM_BOOT_PDN_MASK;
}

static bool
sim_is_domain_powered(const sim_mt6757_t *s, uint32_t sta_mask)
{
	return ((s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_PWR_STATUS >> 2] & sta_mask) == sta_mask) &&
	       ((s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_PWR_STATUS_2ND >> 2] & sta_mask) == sta_mask);
}

static uint32_t
sim_rd32(void *opaque, mtk_pro7_clk_region_t reg, uint32_t off)
{
	sim_mt6757_t *s = (sim_mt6757_t *)opaque;
	s->total_reads++;

	/* Enforce real-silicon bus-hang guard on MMSYS & CAMSYS reads! */
	if (reg == MTK_PRO7_REG_MMSYS) {
		uint32_t prot = s->regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_TOPAXI_PROT_STA1 >> 2];
		if (!sim_is_domain_powered(s, MT6757_STA_DIS) || (prot & MT6757_PROT_DIS_MASK) != 0u) {
			s->bus_hang_faults++;
			return 0xDEADDEADu;
		}
	}
	if (reg == MTK_PRO7_REG_CAMSYS) {
		if (!sim_is_domain_powered(s, MT6757_STA_ISP | MT6757_STA_CAM)) {
			s->bus_hang_faults++;
			return 0xDEADDEADu;
		}
	}

	return s->regs[reg][off >> 2];
}

static void
sim_handle_spm_pwr_con_write(sim_mt6757_t *s, const mtk_pro7_pd_desc_t *d, uint32_t val)
{
	uint32_t *pwr_st1 = &s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_PWR_STATUS >> 2];
	uint32_t *pwr_st2 = &s->regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_PWR_STATUS_2ND >> 2];
	uint32_t cur = s->regs[MTK_PRO7_REG_SCPSYS][d->pwr_con_off >> 2];
	uint32_t next = (val & ~d->sram_ack_mask) | (cur & d->sram_ack_mask);

	/* Update PWR_STATUS / PWR_STATUS_2ND ACKs */
	if ((val & MT6757_PWR_ON) != 0u) {
		if (!s->fail_pwr_ack_1st) {
			*pwr_st1 |= d->sta_mask;
		}
	} else {
		if (!s->fail_pwr_off_ack) {
			*pwr_st1 &= ~d->sta_mask;
		}
	}
	if ((val & MT6757_PWR_ON_2ND) != 0u) {
		if (!s->fail_pwr_ack_2nd) {
			*pwr_st2 |= d->sta_mask;
		}
	} else {
		if (!s->fail_pwr_off_ack) {
			*pwr_st2 &= ~d->sta_mask;
		}
	}

	/* Update SRAM_PDN_ACK bits from SRAM_PDN */
	if (d->sram_pdn_mask != 0u && !s->fail_sram_ack) {
		if ((val & d->sram_pdn_mask) == 0u) {
			next &= ~d->sram_ack_mask;
		} else if ((val & d->sram_pdn_mask) == d->sram_pdn_mask) {
			next |= d->sram_ack_mask;
		}
	}

	s->regs[MTK_PRO7_REG_SCPSYS][d->pwr_con_off >> 2] = next;
}

static void
sim_wr32(void *opaque, mtk_pro7_clk_region_t reg, uint32_t off, uint32_t val)
{
	sim_mt6757_t *s = (sim_mt6757_t *)opaque;
	s->total_writes++;
	if (s->trace_len < SIM_TRACE_MAX) {
		s->trace[s->trace_len].reg = reg;
		s->trace[s->trace_len].off = off;
		s->trace[s->trace_len].val = val;
		s->trace_len++;
	}

	if (reg == MTK_PRO7_REG_SCPSYS) {
		if (off == MT6757_SPM_POWERON_CONFIG_EN) {
			s->regs[reg][off >> 2] = val;
			return;
		}
		if (s->require_spm_unlock &&
		    s->regs[reg][MT6757_SPM_POWERON_CONFIG_EN >> 2] != MT6757_SPM_PWR_ENABLE_VAL) {
			return; /* Hardware ignores writes when SPM is locked */
		}
		for (unsigned i = 0u; i < (unsigned)MTK_PRO7_PD_COUNT; i++) {
			const mtk_pro7_pd_desc_t *d = mtk_pro7_pd_get_desc((mtk_pro7_pd_id_t)i);
			if (d != NULL && d->pwr_con_off == off) {
				sim_handle_spm_pwr_con_write(s, d, val);
				return;
			}
		}
		s->regs[reg][off >> 2] = val;
		return;
	}

	if (reg == MTK_PRO7_REG_INFRACFG) {
		if (off == MT6757_INFRA_SW_CG_0_SET && !s->fail_infra_cg_ack) {
			s->regs[reg][MT6757_INFRA_SW_CG_0_STA >> 2] |= val;
		} else if (off == MT6757_INFRA_SW_CG_0_CLR && !s->fail_infra_cg_ack) {
			s->regs[reg][MT6757_INFRA_SW_CG_0_STA >> 2] &= ~val;
		} else if (off == MT6757_INFRA_SW_CG_1_SET && !s->fail_infra_cg_ack) {
			s->regs[reg][MT6757_INFRA_SW_CG_1_STA >> 2] |= val;
		} else if (off == MT6757_INFRA_SW_CG_1_CLR && !s->fail_infra_cg_ack) {
			s->regs[reg][MT6757_INFRA_SW_CG_1_STA >> 2] &= ~val;
		} else if (off == MT6757_INFRA_SW_CG_2_SET && !s->fail_infra_cg_ack) {
			s->regs[reg][MT6757_INFRA_SW_CG_2_STA >> 2] |= val;
		} else if (off == MT6757_INFRA_SW_CG_2_CLR && !s->fail_infra_cg_ack) {
			s->regs[reg][MT6757_INFRA_SW_CG_2_STA >> 2] &= ~val;
		} else if (off == MT6757_INFRA_TOPAXI_PROT_EN) {
			s->regs[reg][off >> 2] = val;
			if (!s->fail_bus_prot_ack) {
				s->regs[reg][MT6757_INFRA_TOPAXI_PROT_STA1 >> 2] = val;
			}
		} else {
			s->regs[reg][off >> 2] = val;
		}
		return;
	}

	if (reg == MTK_PRO7_REG_TOPCKGEN) {
		if (off == MT6757_CLK_CFG_4_CLR) {
			s->regs[reg][MT6757_CLK_CFG_4 >> 2] &= ~val;
		} else if (off == MT6757_CLK_CFG_7_CLR) {
			s->regs[reg][MT6757_CLK_CFG_7 >> 2] &= ~val;
		} else if (off == MT6757_CLK_CFG_8_CLR) {
			s->regs[reg][MT6757_CLK_CFG_8 >> 2] &= ~val;
		} else {
			s->regs[reg][off >> 2] = val;
		}
		return;
	}

	if (reg == MTK_PRO7_REG_CAMSYS) {
		if (!sim_is_domain_powered(s, MT6757_STA_ISP | MT6757_STA_CAM)) {
			s->bus_hang_faults++;
			return;
		}
		if (off == MT6757_CAMSYS_CG_CLR && !s->fail_camsys_cg_ack) {
			s->regs[reg][MT6757_CAMSYS_CG_STA >> 2] &= ~val;
		} else if (off == MT6757_CAMSYS_CG_SET && !s->fail_camsys_cg_ack) {
			s->regs[reg][MT6757_CAMSYS_CG_STA >> 2] |= val;
		} else {
			s->regs[reg][off >> 2] = val;
		}
		return;
	}

	s->regs[reg][off >> 2] = val;
}

static void
sim_udelay(void *opaque, uint32_t us)
{
	sim_mt6757_t *s = (sim_mt6757_t *)opaque;
	s->total_delay_us += us;
}

static void
make_ctx(sim_mt6757_t *s, mtk_pro7_clk_ctx_t *ctx, bool write_enabled, uint32_t max_polls)
{
	mtk_pro7_clk_hal_t hal = {
		.opaque = s,
		.rd32   = sim_rd32,
		.wr32   = sim_wr32,
		.udelay = sim_udelay
	};
	mtk_pro7_clk_ctx_init(ctx, &hal, write_enabled, max_polls);
}

/* =========================================================================
 * Test 1: Strict 0-Write Guarantee when meizu_clks_fix=0
 * ========================================================================= */
static void
test_readonly_zero_writes(void)
{
	sim_mt6757_t sim;
	mtk_pro7_clk_ctx_t ctx;
	mtk_pro7_disp_health_t dh;
	mtk_pro7_msdc0_health_t mh;
	mtk_pro7_clk_snapshot_t snap;

	sim_init_boot_state(&sim);
	make_ctx(&sim, &ctx, false, 16u);

	/* Every active enable must fail with READONLY and issue ZERO MMIO writes */
	for (uint32_t bus = 0u; bus < 6u; bus++) {
		EXPECT_EQ_INT(mtk_pro7_power_enable_i2c_bus(&ctx, bus),
		              MTK_PRO7_CLK_ERR_READONLY, "i2c enable blocked in RO mode");
	}
	EXPECT_EQ_INT(mtk_pro7_power_enable_ssusb(&ctx),
	              MTK_PRO7_CLK_ERR_READONLY, "ssusb enable blocked in RO mode");
	EXPECT_EQ_INT(mtk_pro7_power_enable_audio(&ctx),
	              MTK_PRO7_CLK_ERR_READONLY, "audio enable blocked in RO mode");
	EXPECT_EQ_INT(mtk_pro7_power_enable_camera(&ctx),
	              MTK_PRO7_CLK_ERR_READONLY, "camera enable blocked in RO mode");
	EXPECT_EQ_INT(mtk_pro7_power_enable_consys(&ctx),
	              MTK_PRO7_CLK_ERR_READONLY, "consys enable blocked in RO mode");

	/* Read-only health checks & snapshot succeed in RO mode with 0 writes */
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, false, &dh),
	              MTK_PRO7_CLK_OK, "main display healthy in RO mode");
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, true, &dh),
	              MTK_PRO7_CLK_OK, "rear display healthy in RO mode");
	EXPECT_EQ_INT(mtk_pro7_power_probe_msdc0(&ctx, &mh),
	              MTK_PRO7_CLK_OK, "msdc0 healthy in RO mode");
	EXPECT_EQ_INT(mtk_pro7_power_read_snapshot(&ctx, &snap),
	              MTK_PRO7_CLK_OK, "snapshot succeeds in RO mode");
	EXPECT_TRUE(!snap.cam_cg_valid, "snapshot did not touch CAMSYS while SYS_CAM OFF");

	/* Quiesce in RO mode must also perform 0 writes */
	mtk_pro7_power_quiesce(&ctx);

	EXPECT_EQ_U32(sim.total_writes, 0u, "STRICT 0 MMIO writes when meizu_clks_fix=0");
	EXPECT_EQ_U32(ctx.write_count, 0u, "ctx.write_count == 0 when meizu_clks_fix=0");
	EXPECT_TRUE(ctx.blocked_writes >= 10u, "blocked_writes counter recorded RO denials");
	EXPECT_EQ_U32(sim.bus_hang_faults, 0u, "0 bus-hang faults in RO mode");
}

/* =========================================================================
 * Test 2: Exact I2C0..5 Logical-to-HW CG Mapping + AP_DMA (Trap #1)
 * ========================================================================= */
static void
test_i2c_logical_to_hw_mapping(void)
{
	static const struct {
		uint32_t bus;
		uint32_t bank;
		uint32_t mask;
		uint64_t phys;
	} expected[6] = {
		{ 0u, 0u, MTK_BIT(11),                  MT6757_I2C0_PA },
		{ 1u, 2u, MTK_BIT(22) | MTK_BIT(21),    MT6757_I2C1_PA },
		{ 2u, 2u, MTK_BIT(24) | MTK_BIT(23),    MT6757_I2C2_PA },
		{ 3u, 2u, MTK_BIT(7),                   MT6757_I2C3_PA }, /* HW I2C4 */
		{ 4u, 2u, MTK_BIT(20) | MTK_BIT(19),    MT6757_I2C4_PA }, /* HW I2C5_IMM+ARB */
		{ 5u, 0u, MTK_BIT(14),                  MT6757_I2C5_PA }  /* HW I2C3 APPM */
	};

	for (uint32_t i = 0u; i < 6u; i++) {
		sim_mt6757_t sim;
		mtk_pro7_clk_ctx_t ctx;
		const mtk_pro7_i2c_cg_map_t *m = mtk_pro7_i2c_get_cg_map(expected[i].bus);

		EXPECT_TRUE(m != NULL, "i2c map entry exists");
		EXPECT_EQ_U32(m->cg_bank, expected[i].bank, "i2c bank matches audit");
		EXPECT_EQ_U32(m->cg_mask, expected[i].mask, "i2c bitmask matches audit");
		EXPECT_TRUE(m->phys_base == expected[i].phys, "i2c phys base matches DTB");

		sim_init_boot_state(&sim);
		/* Also test gating bus 5 explicitly so we verify SW_CG_0[14] gets cleared */
		if (expected[i].bus == 5u) {
			sim.regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_SW_CG_0_STA >> 2] |= MTK_BIT(14);
		}
		make_ctx(&sim, &ctx, true, 16u);

		EXPECT_EQ_INT(mtk_pro7_power_enable_i2c_bus(&ctx, expected[i].bus),
		              MTK_PRO7_CLK_OK, "enable_i2c_bus succeeds");

		uint32_t sta = 0u;
		EXPECT_EQ_INT(mtk_pro7_infra_cg_read_sta(&ctx, expected[i].bank, &sta),
		              MTK_PRO7_CLK_OK, "read i2c CG bank sta");
		EXPECT_EQ_U32(sta & expected[i].mask, 0u, "exact HW I2C CG bit(s) ungated");

		uint32_t sta1 = 0u;
		EXPECT_EQ_INT(mtk_pro7_infra_cg_read_sta(&ctx, 1u, &sta1),
		              MTK_PRO7_CLK_OK, "read CG1 sta");
		EXPECT_EQ_U32(sta1 & MTK_BIT(MT6757_CG1_AP_DMA), 0u, "AP_DMA SW_CG_1[18] ungated");

		/* Verify calling a second time is idempotent (0 additional writes) */
		uint32_t wr_before = sim.total_writes;
		EXPECT_EQ_INT(mtk_pro7_power_enable_i2c_bus(&ctx, expected[i].bus),
		              MTK_PRO7_CLK_OK, "idempotent second i2c enable");
		EXPECT_EQ_U32(sim.total_writes, wr_before, "idempotent i2c enable issues 0 writes");
	}

	/* Invalid bus IDs rejected */
	sim_mt6757_t sim;
	mtk_pro7_clk_ctx_t ctx;
	sim_init_boot_state(&sim);
	make_ctx(&sim, &ctx, true, 16u);
	EXPECT_EQ_INT(mtk_pro7_power_enable_i2c_bus(&ctx, 6u),
	              MTK_PRO7_CLK_ERR_INVAL, "bus 6 rejected as INVAL");
	EXPECT_EQ_INT(mtk_pro7_power_enable_i2c_bus(&ctx, 99u),
	              MTK_PRO7_CLK_ERR_INVAL, "bus 99 rejected as INVAL");
	EXPECT_EQ_U32(sim.total_writes, 0u, "invalid bus ID issues 0 writes");
}

/* =========================================================================
 * Test 3: SSUSB / MTU3 (Trap #2)
 * ========================================================================= */
static void
test_ssusb_enable(void)
{
	sim_mt6757_t sim;
	mtk_pro7_clk_ctx_t ctx;
	uint32_t sta2 = 0u;

	sim_init_boot_state(&sim);
	/* Simulate cold non-USB boot where both TOPCKGEN CLK_CFG_7 & SW_CG_2[1] are gated */
	sim.regs[MTK_PRO7_REG_TOPCKGEN][MT6757_CLK_CFG_7 >> 2] = MT6757_TOP_SSUSB_ALL_PDN;
	make_ctx(&sim, &ctx, true, 16u);

	EXPECT_EQ_INT(mtk_pro7_power_enable_ssusb(&ctx), MTK_PRO7_CLK_OK, "enable_ssusb succeeds");
	EXPECT_EQ_INT(mtk_pro7_infra_cg_read_sta(&ctx, 2u, &sta2), MTK_PRO7_CLK_OK, "read CG2 sta");
	EXPECT_EQ_U32(sta2 & MTK_BIT(MT6757_CG2_SSUSB_TOP), 0u, "INFRA_SW_CG_2[1] ungated");
	EXPECT_EQ_U32(sim.regs[MTK_PRO7_REG_TOPCKGEN][MT6757_CLK_CFG_7 >> 2] & MT6757_TOP_SSUSB_ALL_PDN,
	              0u, "CLK_CFG_7 SSUSB PDN bits cleared");
	EXPECT_EQ_U32(sim.regs[MTK_PRO7_REG_TOPCKGEN][MT6757_CLK_CFG_UPDATE >> 2] & MT6757_TOP_SSUSB_ALL_UPD,
	              MT6757_TOP_SSUSB_ALL_UPD, "CLK_CFG_UPDATE pulsed for SSUSB");
	EXPECT_TRUE((ctx.enabled_subsys_mask & MTK_PRO7_CLK_SUB_SSUSB) != 0u, "SSUSB tracked active");
}

/* =========================================================================
 * Test 4: Audio SYS_AUDIO MTCMOS FSM Ordering + INFRA_SW_CG_1[25] (Trap #3)
 * ========================================================================= */
static void
test_audio_mtcmos_and_cg(void)
{
	sim_mt6757_t sim;
	mtk_pro7_clk_ctx_t ctx;
	uint32_t sta1 = 0u;

	sim_init_boot_state(&sim);
	make_ctx(&sim, &ctx, true, 16u);

	EXPECT_EQ_INT(mtk_pro7_power_enable_audio(&ctx), MTK_PRO7_CLK_OK, "enable_audio succeeds");
	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_AUDIO), "SYS_AUDIO is ON");
	EXPECT_EQ_INT(mtk_pro7_infra_cg_read_sta(&ctx, 1u, &sta1), MTK_PRO7_CLK_OK, "read CG1 sta");
	EXPECT_EQ_U32(sta1 & MTK_BIT(MT6757_CG1_AUDIO), 0u, "INFRA_SW_CG_1[25] AUDIO_CG ungated");

	/* Verify exact SCPSYS MTCMOS FSM write sequence on trace[0..7] */
	EXPECT_TRUE(sim.trace_len >= 8u, "audio power-on produced full FSM trace");
	EXPECT_EQ_U32(sim.trace[0].off, MT6757_SPM_POWERON_CONFIG_EN, "step 0: unlock SPM");
	EXPECT_EQ_U32(sim.trace[0].val, MT6757_SPM_PWR_ENABLE_VAL,    "step 0: 0x0B160001");
	EXPECT_EQ_U32(sim.trace[1].off, MT6757_SPM_AUDIO_PWR_CON,     "step 1: PWR_ON");
	EXPECT_TRUE((sim.trace[1].val & MT6757_PWR_ON) != 0u &&
	            (sim.trace[1].val & MT6757_PWR_ON_2ND) == 0u,     "step 1: PWR_ON before PWR_ON_2ND");
	EXPECT_TRUE((sim.trace[2].val & MT6757_PWR_ON_2ND) != 0u,     "step 2: PWR_ON_2ND set");
	EXPECT_TRUE((sim.trace[3].val & MT6757_PWR_CLK_DIS) == 0u &&
	            (sim.trace[3].val & MT6757_PWR_ISO) != 0u,        "step 3: CLK_DIS=0 before ISO=0");
	EXPECT_TRUE((sim.trace[4].val & MT6757_PWR_ISO) == 0u &&
	            (sim.trace[4].val & MT6757_PWR_RST_B) == 0u,      "step 4: ISO=0 before PWR_RST_B=1");
	EXPECT_TRUE((sim.trace[5].val & MT6757_PWR_RST_B) != 0u &&
	            (sim.trace[5].val & MT6757_AUDIO_SRAM_PDN) == MT6757_AUDIO_SRAM_PDN,
	            "step 5: PWR_RST_B=1 before SRAM_PDN=0");
	EXPECT_TRUE((sim.trace[6].val & MT6757_AUDIO_SRAM_PDN) == 0u, "step 6: AUDIO SRAM_PDN cleared");
	EXPECT_EQ_U32(sim.trace[7].off, MT6757_INFRA_SW_CG_1_CLR,     "step 7: INFRA_SW_CG_1_CLR after MTCMOS");
	EXPECT_EQ_U32(sim.trace[7].val, MTK_BIT(MT6757_CG1_AUDIO),    "step 7: AUDIO_CG bit 25");
}

/* =========================================================================
 * Test 5: Camera SYS_ISP -> SYS_CAM -> CAMSYS_CG_CLR(0x1FC1) (Trap #4)
 * ========================================================================= */
static void
test_camera_isp_cam_cg(void)
{
	sim_mt6757_t sim;
	mtk_pro7_clk_ctx_t ctx;

	sim_init_boot_state(&sim);
	make_ctx(&sim, &ctx, true, 16u);

	EXPECT_EQ_INT(mtk_pro7_power_enable_camera(&ctx), MTK_PRO7_CLK_OK, "enable_camera succeeds");
	EXPECT_EQ_U32(sim.bus_hang_faults, 0u, "CAMSYS touched ONLY after SYS_ISP & SYS_CAM ON");
	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_ISP), "SYS_ISP ON");
	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_CAM), "SYS_CAM ON");
	EXPECT_EQ_U32(sim.regs[MTK_PRO7_REG_CAMSYS][MT6757_CAMSYS_CG_STA >> 2] & MT6757_CAM_BOOT_PDN_MASK,
	              0u, "CAMSYS_CG 0x1FC1 completely ungated");

	/* Snapshot now safely reads CAMSYS_CG_STA */
	mtk_pro7_clk_snapshot_t snap;
	EXPECT_EQ_INT(mtk_pro7_power_read_snapshot(&ctx, &snap), MTK_PRO7_CLK_OK, "snapshot after cam on");
	EXPECT_TRUE(snap.cam_cg_valid, "snapshot reports cam_cg_valid=true");
	EXPECT_EQ_U32(snap.cam_cg_sta, 0u, "snapshot sees CAMSYS_CG_STA=0");
}

/* =========================================================================
 * Test 6: CONSYS/BTIF SYS_CONN + TOPAXI[13|14] + BTIF + AP_DMA (Trap #5)
 * ========================================================================= */
static void
test_consys_mtcmos_topaxi_cg(void)
{
	sim_mt6757_t sim;
	mtk_pro7_clk_ctx_t ctx;
	uint32_t sta0 = 0u, sta1 = 0u;

	sim_init_boot_state(&sim);
	make_ctx(&sim, &ctx, true, 16u);

	EXPECT_EQ_INT(mtk_pro7_power_enable_consys(&ctx), MTK_PRO7_CLK_OK, "enable_consys succeeds");
	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_CONN), "SYS_CONN ON & bus-unprotected");
	EXPECT_EQ_U32(sim.regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_TOPAXI_PROT_STA1 >> 2] & MT6757_PROT_CONN_MASK,
	              0u, "TOPAXI[13|14] cleared");
	EXPECT_EQ_INT(mtk_pro7_infra_cg_read_sta(&ctx, 0u, &sta0), MTK_PRO7_CLK_OK, "read CG0 sta");
	EXPECT_EQ_INT(mtk_pro7_infra_cg_read_sta(&ctx, 1u, &sta1), MTK_PRO7_CLK_OK, "read CG1 sta");
	EXPECT_EQ_U32(sta0 & MTK_BIT(MT6757_CG0_BTIF), 0u, "INFRA_SW_CG_0[31] BTIF ungated");
	EXPECT_EQ_U32(sta1 & MTK_BIT(MT6757_CG1_AP_DMA), 0u, "INFRA_SW_CG_1[18] AP_DMA ungated");
}

/* =========================================================================
 * Test 7: Display Defensive Check + Inverted MM_DUMMY_CG0 & MSDC0 (Trap #6)
 * ========================================================================= */
static void
test_display_inverted_dummy_and_msdc0(void)
{
	sim_mt6757_t sim;
	mtk_pro7_clk_ctx_t ctx;
	mtk_pro7_disp_health_t dh;
	mtk_pro7_msdc0_health_t mh;

	/* 7a: Healthy boot state -> both main & rear pass, 0 writes even when write_enabled=true! */
	sim_init_boot_state(&sim);
	make_ctx(&sim, &ctx, true, 16u);
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, false, &dh), MTK_PRO7_CLK_OK, "main disp OK");
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, true, &dh),  MTK_PRO7_CLK_OK, "rear disp OK");
	EXPECT_EQ_INT(mtk_pro7_power_probe_msdc0(&ctx, &mh),          MTK_PRO7_CLK_OK, "msdc0 OK");
	EXPECT_EQ_U32(sim.total_writes, 0u, "display & msdc0 checks NEVER write even with fix=1");

	/* 7b: INVERTED MM_DUMMY_CG0: clearing OVL0(15) (0 = OFF!) fails main, leaves rear OK */
	sim.regs[MTK_PRO7_REG_MMSYS][MT6757_MMSYS_DUMMY_CG0 >> 2] &= ~MTK_BIT(MT6757_MMD0_DISP_OVL0);
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, false, &dh), MTK_PRO7_CLK_ERR_GATED,
	              "inverted MM_DUMMY_CG0[15]=0 fails main display");
	EXPECT_TRUE(!dh.main_dummy_on && dh.rear_dummy_on, "main dummy OFF, rear dummy ON");
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, true, &dh), MTK_PRO7_CLK_OK,
	              "rear display still OK when only OVL0 dummy cleared");

	/* 7c: INVERTED MM_DUMMY_CG0: clearing RDMA1(20) fails rear display */
	sim.regs[MTK_PRO7_REG_MMSYS][MT6757_MMSYS_DUMMY_CG0 >> 2] |= MTK_BIT(MT6757_MMD0_DISP_OVL0);
	sim.regs[MTK_PRO7_REG_MMSYS][MT6757_MMSYS_DUMMY_CG0 >> 2] &= ~MTK_BIT(MT6757_MMD0_DISP_RDMA1);
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, true, &dh), MTK_PRO7_CLK_ERR_GATED,
	              "inverted MM_DUMMY_CG0[20]=0 fails rear display");
	EXPECT_TRUE(dh.main_dummy_on && !dh.rear_dummy_on, "main dummy ON, rear dummy OFF");

	/* 7d: AP_PLL_CON0 MIPI26M_DSI1(17)=0 fails rear display */
	sim_init_boot_state(&sim);
	sim.regs[MTK_PRO7_REG_APMIXED][MT6757_AP_PLL_CON0 >> 2] &= ~MT6757_AP_PLL_MIPI26M_DSI1;
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, true, &dh), MTK_PRO7_CLK_ERR_GATED,
	              "MIPI26M_DSI1=0 fails rear display");
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, false, &dh), MTK_PRO7_CLK_OK,
	              "MIPI26M_DSI0=1 keeps main display OK");

	/* 7e: SYS_DIS powered OFF -> graceful PWR_OFF bailout WITHOUT touching MMSYS (0 bus hangs!) */
	sim_init_boot_state(&sim);
	sim.regs[MTK_PRO7_REG_SCPSYS][MT6757_SPM_PWR_STATUS >> 2] &= ~MT6757_STA_DIS;
	EXPECT_EQ_INT(mtk_pro7_power_probe_display(&ctx, false, &dh), MTK_PRO7_CLK_ERR_PWR_OFF,
	              "SYS_DIS OFF returns PWR_OFF");
	EXPECT_EQ_U32(sim.bus_hang_faults, 0u, "MMSYS NOT read when SYS_DIS OFF (0 bus hangs)");

	/* 7f: MSDC0 gated in INFRA_SW_CG_1[2] or TOPCKGEN CLK_CFG_3[23] -> graceful ERR_GATED */
	sim_init_boot_state(&sim);
	sim.regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_SW_CG_1_STA >> 2] |= MTK_BIT(MT6757_CG1_MSDC0);
	EXPECT_EQ_INT(mtk_pro7_power_probe_msdc0(&ctx, &mh), MTK_PRO7_CLK_ERR_GATED,
	              "MSDC0 SW_CG_1[2]=1 returns GATED");
	EXPECT_TRUE(!mh.cg1_msdc0_on && mh.top_msdc0_on && !mh.ready, "MSDC0 health flags accurate");

	sim_init_boot_state(&sim);
	sim.regs[MTK_PRO7_REG_TOPCKGEN][MT6757_CLK_CFG_3 >> 2] |= MT6757_TOP_MSDC50_0_PDN;
	EXPECT_EQ_INT(mtk_pro7_power_probe_msdc0(&ctx, &mh), MTK_PRO7_CLK_ERR_GATED,
	              "MSDC0 CLK_CFG_3[23]=1 returns GATED");
	EXPECT_EQ_U32(sim.total_writes, 0u, "still 0 writes across all defensive display/msdc0 probes");
}

/* =========================================================================
 * Test 8: Timeout Error Handling (PWR_ON, PWR_2ND, SRAM, BUS_PROT, CG, PWR_OFF)
 * ========================================================================= */
static void
test_timeout_error_paths(void)
{
	sim_mt6757_t sim;
	mtk_pro7_clk_ctx_t ctx;

	/* 8a: PWR_STATUS 1st ACK timeout */
	sim_init_boot_state(&sim);
	sim.fail_pwr_ack_1st = true;
	make_ctx(&sim, &ctx, true, 4u);
	EXPECT_EQ_INT(mtk_pro7_power_enable_audio(&ctx),
	              MTK_PRO7_CLK_ERR_TIMEOUT_PWR_ON, "PWR_ON ACK timeout detected");

	/* 8b: PWR_STATUS_2ND ACK timeout */
	sim_init_boot_state(&sim);
	sim.fail_pwr_ack_2nd = true;
	make_ctx(&sim, &ctx, true, 4u);
	EXPECT_EQ_INT(mtk_pro7_power_enable_audio(&ctx),
	              MTK_PRO7_CLK_ERR_TIMEOUT_PWR_2ND, "PWR_ON_2ND ACK timeout detected");

	/* 8c: SRAM PDN ACK timeout */
	sim_init_boot_state(&sim);
	sim.fail_sram_ack = true;
	make_ctx(&sim, &ctx, true, 4u);
	EXPECT_EQ_INT(mtk_pro7_power_enable_audio(&ctx),
	              MTK_PRO7_CLK_ERR_TIMEOUT_SRAM, "SRAM ACK timeout detected");

	/* 8d: TOPAXI bus-protect release timeout (SYS_CONN) */
	sim_init_boot_state(&sim);
	sim.fail_bus_prot_ack = true;
	make_ctx(&sim, &ctx, true, 4u);
	EXPECT_EQ_INT(mtk_pro7_power_enable_consys(&ctx),
	              MTK_PRO7_CLK_ERR_TIMEOUT_BUS_PROT, "TOPAXI bus-protect timeout detected");

	/* 8e: INFRA_SW_CG clear timeout */
	sim_init_boot_state(&sim);
	sim.fail_infra_cg_ack = true;
	make_ctx(&sim, &ctx, true, 4u);
	EXPECT_EQ_INT(mtk_pro7_power_enable_ssusb(&ctx),
	              MTK_PRO7_CLK_ERR_TIMEOUT_CG, "INFRA CG clear timeout detected");

	/* 8f: CAMSYS_CG clear timeout */
	sim_init_boot_state(&sim);
	sim.fail_camsys_cg_ack = true;
	make_ctx(&sim, &ctx, true, 4u);
	EXPECT_EQ_INT(mtk_pro7_power_enable_camera(&ctx),
	              MTK_PRO7_CLK_ERR_TIMEOUT_CG, "CAMSYS CG clear timeout detected");

	/* 8g: Power-off ACK timeout */
	sim_init_boot_state(&sim);
	make_ctx(&sim, &ctx, true, 4u);
	EXPECT_EQ_INT(mtk_pro7_power_enable_audio(&ctx), MTK_PRO7_CLK_OK, "audio on before off test");
	sim.fail_pwr_off_ack = true;
	EXPECT_EQ_INT(mtk_pro7_pd_power_off(&ctx, MTK_PRO7_PD_AUDIO),
	              MTK_PRO7_CLK_ERR_TIMEOUT_PWR_OFF, "PWR_OFF timeout detected");
}

/* =========================================================================
 * Test 9: Warm-Return Quiesce (Turns Off Only Our Domains, Leaves SYS_DIS ON)
 * ========================================================================= */
static void
test_quiesce_lifecycle(void)
{
	sim_mt6757_t sim;
	mtk_pro7_clk_ctx_t ctx;

	sim_init_boot_state(&sim);
	make_ctx(&sim, &ctx, true, 16u);

	EXPECT_EQ_INT(mtk_pro7_power_enable_audio(&ctx),  MTK_PRO7_CLK_OK, "audio on");
	EXPECT_EQ_INT(mtk_pro7_power_enable_camera(&ctx), MTK_PRO7_CLK_OK, "camera on");
	EXPECT_EQ_INT(mtk_pro7_power_enable_consys(&ctx), MTK_PRO7_CLK_OK, "consys on");
	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_DIS),   "SYS_DIS remains ON");
	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_AUDIO), "SYS_AUDIO ON");
	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_ISP),   "SYS_ISP ON");
	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_CAM),   "SYS_CAM ON");
	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_CONN),  "SYS_CONN ON");

	mtk_pro7_power_quiesce(&ctx);

	EXPECT_TRUE(mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_DIS),    "quiesce NEVER touches SYS_DIS");
	EXPECT_TRUE(!mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_AUDIO), "quiesce powered off SYS_AUDIO");
	EXPECT_TRUE(!mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_ISP),   "quiesce powered off SYS_ISP");
	EXPECT_TRUE(!mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_CAM),   "quiesce powered off SYS_CAM");
	EXPECT_TRUE(!mtk_pro7_pd_is_on(&ctx, MTK_PRO7_PD_CONN),  "quiesce powered off SYS_CONN");
	EXPECT_EQ_U32(ctx.powered_by_us_mask, 0u, "powered_by_us_mask cleared after quiesce");
	EXPECT_EQ_U32(sim.regs[MTK_PRO7_REG_INFRACFG][MT6757_INFRA_TOPAXI_PROT_STA1 >> 2] & MT6757_PROT_CONN_MASK,
	              MT6757_PROT_CONN_MASK, "CONN bus-protect re-asserted on power-off");
	EXPECT_EQ_U32(sim.bus_hang_faults, 0u, "0 bus-hang faults during quiesce");
}

int
main(void)
{
	test_readonly_zero_writes();
	test_i2c_logical_to_hw_mapping();
	test_ssusb_enable();
	test_audio_mtcmos_and_cg();
	test_camera_isp_cam_cg();
	test_consys_mtcmos_topaxi_cg();
	test_display_inverted_dummy_and_msdc0();
	test_timeout_error_paths();
	test_quiesce_lifecycle();

	printf("test_p7w3_01_power_clk: PASS=%d FAIL=%d\n", g_pass, g_fail);
	return (g_fail == 0) ? 0 : 1;
}

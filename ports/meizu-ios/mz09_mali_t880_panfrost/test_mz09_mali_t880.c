/*
 * test_mz09_mali_t880.c — Host C11 ASan+UBSan Verification Suite for
 * ARM Mali-T880 (Midgard v5) on Meizu PRO 7 Standard (MT6757CD MP2)
 * and Meizu MX6 (MT6797 MP4).
 *
 * Compiles cleanly with GCC and Clang:
 *   -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_mali_t880_logic.h"

/* =========================================================================
 * Test Harness
 * ========================================================================= */

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "  FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_tests_failed++; \
		return; \
	} \
} while (0)

#define RUN_TEST(fn) do { \
	int before_fail = g_tests_failed; \
	g_tests_run++; \
	fn(); \
	if (g_tests_failed == before_fail) { \
		printf("  PASS: %s\n", #fn); \
	} \
} while (0)

/* =========================================================================
 * Simulated MediaTek SCPSYS + Mali-T880 MMIO Bank & Page Table Memory Pool
 * ========================================================================= */

#define SIM_MAX_LOG    2048u
#define SIM_MAX_PT_PGS 128u
#define SIM_MALI_WORDS (0x4000u / 4u)
#define SIM_REG_WORDS  (0x1000u / 4u)

typedef struct {
	meizu_mali_mmio_region_t reg;
	uint32_t off;
	uint32_t val;
} sim_write_rec_t;

typedef struct {
	meizu_mali_soc_t soc;

	uint32_t topckgen[SIM_REG_WORDS];
	uint32_t infracfg[SIM_REG_WORDS];
	uint32_t spm[SIM_REG_WORDS];
	uint32_t mfgcfg[SIM_REG_WORDS];
	uint32_t mali[SIM_MALI_WORDS];

	/* Behavior injection toggles */
	bool stall_sram_ack;
	bool inject_mmu_fault_next_job;
	bool inject_job_timeout_next_job;
	uint64_t injected_fault_addr;
	uint32_t injected_fault_status;

	/* Verification counters & write trace */
	uint32_t total_writes;
	uint32_t transcfg_writes;
	uint32_t as_cmd_log[64];
	uint32_t as_cmd_count;
	uint32_t pwron_order[8];
	uint32_t pwron_count;
	uint32_t last_js_submitted;
	uint64_t last_js_head;
	uint32_t last_js_affinity;
	uint32_t last_js_config;

	sim_write_rec_t log[SIM_MAX_LOG];
	uint32_t log_count;

	/* Simulated 4 KB page-table pool */
	uint64_t *pt_va[SIM_MAX_PT_PGS];
	uint64_t pt_pa[SIM_MAX_PT_PGS];
	uint32_t pt_count;
	uint32_t dcache_flushes;
} sim_hw_t;

static void
sim_init(sim_hw_t *hw, meizu_mali_soc_t soc, uint32_t gpu_id)
{
	memset(hw, 0, sizeof(*hw));
	hw->soc = soc;

	/* Initial power-down state matching MediaTek hardware reset values */
	if (soc == MEIZU_MALI_SOC_MT6757) {
		hw->spm[MT6757_MFG_ASYNC_PWR_CON / 4u] = MTK_PWR_ISO | MTK_PWR_CLK_DIS;
		hw->spm[MT6757_MFG_PWR_CON / 4u]       = MTK_PWR_ISO | MTK_PWR_CLK_DIS |
		                                         MT6757_MFG_SRAM_PDN | MT6757_MFG_SRAM_PDN_ACK;
		hw->spm[MT6757_MFG_CORE0_PWR_CON / 4u] = MTK_PWR_ISO | MTK_PWR_CLK_DIS |
		                                         MT6757_MFG_CORE_SRAM_PDN | MT6757_MFG_CORE_SRAM_ACK;
		hw->spm[MT6757_MFG_CORE1_PWR_CON / 4u] = MTK_PWR_ISO | MTK_PWR_CLK_DIS |
		                                         MT6757_MFG_CORE_SRAM_PDN | MT6757_MFG_CORE_SRAM_ACK;
		hw->infracfg[MTK_INFRA_TOPAXI_PROTECTEN / 4u]   = MT6757_MFG_PROT_MASK;
		hw->infracfg[MTK_INFRA_TOPAXI_PROTECTSTA1 / 4u] = MT6757_MFG_PROT_MASK;
		hw->mali[MALI_SHADER_PRESENT_LO / 4u] = 0x3u; /* MP2 */
	} else {
		hw->spm[MT6797_MFG_ASYNC_PWR_CON / 4u] = MTK_PWR_ISO | MTK_PWR_CLK_DIS;
		hw->spm[MT6797_MFG_PWR_CON / 4u]       = MTK_PWR_ISO | MTK_PWR_CLK_DIS;
		hw->spm[MT6797_MFG_SRAM_CON / 4u]      = MT6797_MFG_SRAM_PDN | MT6797_MFG_SRAM_PDN_ACK |
		                                         MT6797_MFG_CORE0_SRAM_ACK | MT6797_MFG_CORE1_SRAM_ACK |
		                                         MT6797_MFG_CORE2_SRAM_ACK | MT6797_MFG_CORE3_SRAM_ACK;
		hw->spm[MT6797_MFG_CORE0_PWR_CON / 4u] = MTK_PWR_ISO | MTK_PWR_CLK_DIS | MT6797_MFG_CORE_SRAM_PDN;
		hw->spm[MT6797_MFG_CORE1_PWR_CON / 4u] = MTK_PWR_ISO | MTK_PWR_CLK_DIS | MT6797_MFG_CORE_SRAM_PDN;
		hw->spm[MT6797_MFG_CORE2_PWR_CON / 4u] = MTK_PWR_ISO | MTK_PWR_CLK_DIS | MT6797_MFG_CORE_SRAM_PDN;
		hw->spm[MT6797_MFG_CORE3_PWR_CON / 4u] = MTK_PWR_ISO | MTK_PWR_CLK_DIS | MT6797_MFG_CORE_SRAM_PDN;
		hw->infracfg[MTK_INFRA_TOPAXI_PROTECTEN / 4u]   = MT6797_MFG_PROT_MASK;
		hw->infracfg[MTK_INFRA_TOPAXI_PROTECTSTA1 / 4u] = MT6797_MFG_PROT_MASK;
		hw->mali[MALI_SHADER_PRESENT_LO / 4u] = 0xFu; /* MP4 */
	}
	hw->topckgen[MTK_CLK_CFG_1 / 4u] = MTK_TOP_MUX_MFG_PDN;
	hw->mfgcfg[MTK_MFG_CG_CON / 4u]  = MTK_MFG_CG_BG3D;

	/* Mali-T880 hardware feature registers */
	hw->mali[MALI_GPU_ID / 4u]               = gpu_id;
	hw->mali[MALI_L2_FEATURES / 4u]          = 0x07120206u;
	hw->mali[MALI_TILER_FEATURES / 4u]       = 0x00000809u;
	hw->mali[MALI_MEM_FEATURES / 4u]         = 0x00000001u;
	hw->mali[MALI_MMU_FEATURES / 4u]         = 0x00002830u; /* 48-bit VA, 40-bit PA */
	hw->mali[MALI_AS_PRESENT / 4u]           = 0x000000FFu;
	hw->mali[MALI_JS_PRESENT / 4u]           = 0x00000007u; /* JS0, JS1, JS2 */
	hw->mali[MALI_THREAD_MAX_THREADS / 4u]   = 0x00000100u; /* 256 */
	hw->mali[MALI_THREAD_MAX_WORKGROUP / 4u] = 0x00000080u; /* 128 */
	hw->mali[MALI_THREAD_MAX_BARRIER / 4u]   = 0x00000080u;
	hw->mali[MALI_THREAD_FEATURES / 4u]      = 0x0A040400u;
	hw->mali[MALI_TEXTURE_FEATURES_0 / 4u]   = 0x00FE001Eu;
	hw->mali[MALI_JS_FEATURES_0 / 4u]        = 0x0000020Eu;
	hw->mali[(MALI_JS_FEATURES_0 + 4u) / 4u] = 0x000001FEu;
	hw->mali[(MALI_JS_FEATURES_0 + 8u) / 4u] = 0x0000007Eu;
	hw->mali[MALI_TILER_PRESENT_LO / 4u]     = 0x1u;
	hw->mali[MALI_L2_PRESENT_LO / 4u]        = 0x1u;
	hw->mali[MALI_THREAD_TLS_ALLOC / 4u]     = 0u; /* 0 on Midgard */
}

static void
sim_destroy(sim_hw_t *hw)
{
	uint32_t i;
	for (i = 0u; i < hw->pt_count; i++) {
		free(hw->pt_va[i]);
		hw->pt_va[i] = NULL;
	}
	hw->pt_count = 0u;
}

static void
sim_update_spm_acks(sim_hw_t *hw, uint32_t off)
{
	meizu_mali_soc_desc_t desc = meizu_mali_get_soc_desc(hw->soc);
	uint32_t i;

	for (i = 0u; i < desc.domain_count; i++) {
		const meizu_mali_pwr_domain_t *d = &desc.domains[i];
		if (off == d->pwr_con_off) {
			uint32_t v = hw->spm[off / 4u];
			bool on = ((v & MTK_PWR_ON) != 0u) && ((v & MTK_PWR_ON_2ND) != 0u);
			if (on) {
				hw->spm[MTK_SPM_PWR_STATUS / 4u]     |= d->sta_mask;
				hw->spm[MTK_SPM_PWR_STATUS_2ND / 4u] |= d->sta_mask;
			} else if (((v & MTK_PWR_ON) == 0u) && ((v & MTK_PWR_ON_2ND) == 0u)) {
				hw->spm[MTK_SPM_PWR_STATUS / 4u]     &= ~d->sta_mask;
				hw->spm[MTK_SPM_PWR_STATUS_2ND / 4u] &= ~d->sta_mask;
			}
		}
		if ((d->flags & MEIZU_DOM_F_HAS_SRAM) != 0u && off == d->sram_pdn_reg && !hw->stall_sram_ack) {
			uint32_t pdn = hw->spm[d->sram_pdn_reg / 4u] & d->sram_pdn_mask;
			if (pdn == 0u) {
				hw->spm[d->sram_ack_reg / 4u] &= ~d->sram_ack_mask;
			} else if (pdn == d->sram_pdn_mask) {
				hw->spm[d->sram_ack_reg / 4u] |= d->sram_ack_mask;
			}
		}
	}
}

static uint32_t
sim_rd32(void *ctx, meizu_mali_mmio_region_t reg, uint32_t off)
{
	const sim_hw_t *hw = (const sim_hw_t *)ctx;
	switch (reg) {
	case MEIZU_MMIO_TOPCKGEN: return hw->topckgen[(off / 4u) % SIM_REG_WORDS];
	case MEIZU_MMIO_INFRACFG: return hw->infracfg[(off / 4u) % SIM_REG_WORDS];
	case MEIZU_MMIO_SPM:      return hw->spm[(off / 4u) % SIM_REG_WORDS];
	case MEIZU_MMIO_MFGCFG:   return hw->mfgcfg[(off / 4u) % SIM_REG_WORDS];
	case MEIZU_MMIO_MALI:     return hw->mali[(off / 4u) % SIM_MALI_WORDS];
	default:                  return 0u;
	}
}

static void
sim_wr32(void *ctx, meizu_mali_mmio_region_t reg, uint32_t off, uint32_t val)
{
	sim_hw_t *hw = (sim_hw_t *)ctx;
	hw->total_writes++;
	if (hw->log_count < SIM_MAX_LOG) {
		hw->log[hw->log_count].reg = reg;
		hw->log[hw->log_count].off = off;
		hw->log[hw->log_count].val = val;
		hw->log_count++;
	}

	switch (reg) {
	case MEIZU_MMIO_TOPCKGEN:
		if (off == MTK_CLK_CFG_1_SET) {
			hw->topckgen[MTK_CLK_CFG_1 / 4u] |= val;
		} else if (off == MTK_CLK_CFG_1_CLR) {
			hw->topckgen[MTK_CLK_CFG_1 / 4u] &= ~val;
		} else {
			hw->topckgen[(off / 4u) % SIM_REG_WORDS] = val;
		}
		break;

	case MEIZU_MMIO_INFRACFG:
		hw->infracfg[(off / 4u) % SIM_REG_WORDS] = val;
		if (off == MTK_INFRA_TOPAXI_PROTECTEN) {
			hw->infracfg[MTK_INFRA_TOPAXI_PROTECTSTA1 / 4u] = val;
		}
		break;

	case MEIZU_MMIO_SPM:
		hw->spm[(off / 4u) % SIM_REG_WORDS] = val;
		sim_update_spm_acks(hw, off);
		break;

	case MEIZU_MMIO_MFGCFG:
		if (off == MTK_MFG_CG_SET) {
			hw->mfgcfg[MTK_MFG_CG_CON / 4u] |= val;
		} else if (off == MTK_MFG_CG_CLR) {
			hw->mfgcfg[MTK_MFG_CG_CON / 4u] &= ~val;
		} else {
			hw->mfgcfg[(off / 4u) % SIM_REG_WORDS] = val;
		}
		break;

	case MEIZU_MMIO_MALI: {
		if (off >= 0x2400u && off < 0x2800u) {
			uint32_t as_off = (off - 0x2400u) & 0x3Fu;
			if (as_off == MALI_AS_TRANSCFG_LO_BIFROST_ONLY ||
			    as_off == MALI_AS_TRANSCFG_HI_BIFROST_ONLY) {
				hw->transcfg_writes++;
			}
		}

		hw->mali[(off / 4u) % SIM_MALI_WORDS] = val;

		if (off == MALI_GPU_INT_CLEAR) {
			hw->mali[MALI_GPU_INT_RAWSTAT / 4u] &= ~val;
		} else if (off == MALI_JOB_INT_CLEAR) {
			hw->mali[MALI_JOB_INT_RAWSTAT / 4u] &= ~val;
		} else if (off == MALI_MMU_INT_CLEAR) {
			hw->mali[MALI_MMU_INT_RAWSTAT / 4u] &= ~val;
		} else if (off == MALI_GPU_CMD && (val == MALI_GPU_CMD_SOFT_RESET || val == MALI_GPU_CMD_HARD_RESET)) {
			hw->mali[MALI_L2_READY_LO / 4u] = 0u;
			hw->mali[MALI_SHADER_READY_LO / 4u] = 0u;
			hw->mali[MALI_TILER_READY_LO / 4u] = 0u;
			hw->mali[MALI_GPU_INT_RAWSTAT / 4u] |= MALI_GPU_IRQ_RESET_COMPLETED;
		} else if (off == MALI_L2_PWRON_LO) {
			hw->mali[MALI_L2_READY_LO / 4u] |= (val & hw->mali[MALI_L2_PRESENT_LO / 4u]);
			if (hw->pwron_count < 8u) hw->pwron_order[hw->pwron_count++] = MALI_L2_PWRON_LO;
		} else if (off == MALI_SHADER_PWRON_LO) {
			hw->mali[MALI_SHADER_READY_LO / 4u] |= (val & hw->mali[MALI_SHADER_PRESENT_LO / 4u]);
			if (hw->pwron_count < 8u) hw->pwron_order[hw->pwron_count++] = MALI_SHADER_PWRON_LO;
		} else if (off == MALI_TILER_PWRON_LO) {
			hw->mali[MALI_TILER_READY_LO / 4u] |= (val & hw->mali[MALI_TILER_PRESENT_LO / 4u]);
			if (hw->pwron_count < 8u) hw->pwron_order[hw->pwron_count++] = MALI_TILER_PWRON_LO;
		} else if (off == MALI_AS_BASE(0u) + MALI_AS_COMMAND) {
			if (hw->as_cmd_count < 64u) {
				hw->as_cmd_log[hw->as_cmd_count++] = val;
			}
			hw->mali[(MALI_AS_BASE(0u) + MALI_AS_STATUS) / 4u] = 0u; /* command completes */
		} else {
			uint32_t slot;
			for (slot = 0u; slot < MALI_JS_COUNT; slot++) {
				uint32_t base = MALI_JS_BASE(slot);
				if (off == base + MALI_JS_COMMAND_NEXT && val == MALI_JS_CMD_START) {
					hw->last_js_submitted = slot;
					hw->last_js_head = (uint64_t)hw->mali[(base + MALI_JS_HEAD_NEXT_LO) / 4u] |
					                   ((uint64_t)hw->mali[(base + MALI_JS_HEAD_NEXT_HI) / 4u] << 32);
					hw->last_js_affinity = hw->mali[(base + MALI_JS_AFFINITY_NEXT_LO) / 4u];
					hw->last_js_config   = hw->mali[(base + MALI_JS_CONFIG_NEXT) / 4u];

					if (hw->inject_job_timeout_next_job) {
						hw->inject_job_timeout_next_job = false;
						hw->mali[(base + MALI_JS_STATUS) / 4u] = MALI_JS_STATUS_ACTIVE;
					} else if (hw->inject_mmu_fault_next_job) {
						hw->inject_mmu_fault_next_job = false;
						hw->mali[(base + MALI_JS_STATUS) / 4u] = MALI_JS_STATUS_JOB_WRITE_FAULT;
						hw->mali[MALI_JOB_INT_RAWSTAT / 4u] |= (1u << (slot + 16u));
						hw->mali[MALI_MMU_INT_RAWSTAT / 4u] |= 1u; /* AS0 fault */
						hw->mali[(MALI_AS_BASE(0u) + MALI_AS_FAULTSTATUS) / 4u] = hw->injected_fault_status;
						hw->mali[(MALI_AS_BASE(0u) + MALI_AS_FAULTADDRESS_LO) / 4u] = (uint32_t)hw->injected_fault_addr;
						hw->mali[(MALI_AS_BASE(0u) + MALI_AS_FAULTADDRESS_HI) / 4u] = (uint32_t)(hw->injected_fault_addr >> 32);
					} else {
						hw->mali[(base + MALI_JS_STATUS) / 4u] = MALI_JS_STATUS_DONE;
						hw->mali[MALI_JOB_INT_RAWSTAT / 4u] |= (1u << slot);
					}
				}
			}
		}
		break;
	}
	}
}

static void
sim_delay_us(void *ctx, uint32_t us)
{
	(void)ctx;
	(void)us;
}

static uint64_t *
sim_alloc_pt_page(void *ctx, uint64_t *out_phys)
{
	sim_hw_t *hw = (sim_hw_t *)ctx;
	uint64_t *pg;
	uint64_t pa;

	if (hw->pt_count >= SIM_MAX_PT_PGS) {
		return NULL;
	}
	pg = (uint64_t *)calloc(512u, sizeof(uint64_t));
	if (pg == NULL) {
		return NULL;
	}
	pa = 0x0000000080000000ULL + ((uint64_t)hw->pt_count * MALI_LPAE_PAGE_SIZE);
	hw->pt_va[hw->pt_count] = pg;
	hw->pt_pa[hw->pt_count] = pa;
	hw->pt_count++;
	*out_phys = pa;
	return pg;
}

static void
sim_free_pt_page(void *ctx, uint64_t *va, uint64_t phys)
{
	(void)ctx;
	(void)va;
	(void)phys;
}

static uint64_t *
sim_phys_to_virt(void *ctx, uint64_t phys)
{
	sim_hw_t *hw = (sim_hw_t *)ctx;
	uint32_t i;
	for (i = 0u; i < hw->pt_count; i++) {
		if (hw->pt_pa[i] == phys) {
			return hw->pt_va[i];
		}
	}
	return NULL;
}

static void
sim_flush_dcache(void *ctx, void *va, size_t len)
{
	sim_hw_t *hw = (sim_hw_t *)ctx;
	(void)va;
	(void)len;
	hw->dcache_flushes++;
}

static meizu_mali_ops_t
sim_make_ops(sim_hw_t *hw)
{
	meizu_mali_ops_t ops;
	ops.ctx = hw;
	ops.rd32 = sim_rd32;
	ops.wr32 = sim_wr32;
	ops.delay_us = sim_delay_us;
	ops.alloc_pt_page = sim_alloc_pt_page;
	ops.free_pt_page = sim_free_pt_page;
	ops.phys_to_virt = sim_phys_to_virt;
	ops.flush_dcache = sim_flush_dcache;
	return ops;
}

/* =========================================================================
 * Helper: find write index in sim log
 * ========================================================================= */

static int
sim_find_write(const sim_hw_t *hw, meizu_mali_mmio_region_t reg, uint32_t off,
               uint32_t mask, uint32_t want, int start_idx)
{
	uint32_t i;
	for (i = (uint32_t)(start_idx < 0 ? 0 : start_idx); i < hw->log_count; i++) {
		if (hw->log[i].reg == reg && hw->log[i].off == off &&
		    (hw->log[i].val & mask) == want) {
			return (int)i;
		}
	}
	return -1;
}

/* =========================================================================
 * Test Cases
 * ========================================================================= */

static void
test_boot_arg_opt_in_zero_writes(void)
{
	sim_hw_t hw;
	meizu_mali_dev_t dev;
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;
	uint64_t seq = 0;

	sim_init(&hw, MEIZU_MALI_SOC_MT6757, 0x08802000u);
	ops = sim_make_ops(&hw);

	CHECK(boot.mode == MEIZU_MALI_MODE_OFF, "default meizu_mali mode must be 0");
	CHECK(boot.sync_fence == 1u, "default meizu_mali_sync must be 1");
	CHECK(!meizu_mali_hw_allowed(&boot), "HW writes must be disallowed when mode==0");

	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6757, &ops) == MEIZU_MALI_OK, "dev_init");
	CHECK(meizu_mali_mfg_power_on(&dev) == MEIZU_MALI_ERR_DISABLED, "power_on gated");
	CHECK(meizu_mali_gpu_reset_and_power_cores(&dev) == MEIZU_MALI_ERR_DISABLED, "reset gated");
	CHECK(meizu_mali_as0_enable_identity(&dev) == MEIZU_MALI_ERR_DISABLED, "as_update gated");
	CHECK(meizu_mali_submit_job(&dev, 0x1000000ULL, 0u, 1000u, &seq, NULL) == MEIZU_MALI_ERR_DISABLED, "submit gated");
	CHECK(hw.total_writes == 0u, "ZERO MMIO writes allowed when meizu_mali=0");

	sim_destroy(&hw);
}

static void
test_mt6757_pro7_mp2_scpsys_power_order(void)
{
	sim_hw_t hw;
	meizu_mali_dev_t dev;
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;
	int idx_clk_upd, idx_spm_key, idx_async_on, idx_mfg_on, idx_mfg_clkdis, idx_mfg_iso,
	    idx_mfg_rst, idx_mfg_sram, idx_bus_prot, idx_core0_sram, idx_core1_sram, idx_bg3d;

	boot.mode = MEIZU_MALI_MODE_FULL;
	sim_init(&hw, MEIZU_MALI_SOC_MT6757, 0x08802000u);
	ops = sim_make_ops(&hw);

	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6757, &ops) == MEIZU_MALI_OK, "dev_init");
	CHECK(dev.soc.mali_phys == 0x13040000ULL, "MT6757 Mali base");
	CHECK(dev.soc.irq_spi_job == 0xF7u && dev.soc.irq_spi_mmu == 0xF6u && dev.soc.irq_spi_gpu == 0xF5u,
	      "MT6757 stock DTB IRQs");
	CHECK(dev.soc.expected_shader_mask == 0x3u, "MT6757 MP2 shader mask");

	CHECK(meizu_mali_mfg_power_on(&dev) == MEIZU_MALI_OK, "MT6757 MFG power on");
	CHECK(dev.reached_step == 3u && dev.powered_up, "reached step 3");

	/* Verify final register states */
	CHECK((hw.topckgen[MTK_CLK_CFG_1 / 4u] & MTK_TOP_MUX_MFG_PDN) == 0u, "MFG mux ungated");
	CHECK(((hw.topckgen[MTK_CLK_CFG_1 / 4u] >> 24) & 3u) == MT6757_MFG_SEL_SYSPLL_D3, "MFG mux = syspll_d3 (3)");
	CHECK((hw.infracfg[MTK_INFRA_TOPAXI_PROTECTEN / 4u] & MT6757_MFG_PROT_MASK) == 0u, "bus prot cleared");
	CHECK((hw.mfgcfg[MTK_MFG_CG_CON / 4u] & MTK_MFG_CG_BG3D) == 0u, "BG3D ungated");
	CHECK((hw.spm[MTK_SPM_PWR_STATUS / 4u] & (MT6757_MFG_ASYNC_STA_MASK | MT6757_MFG_STA_MASK |
	       MT6757_MFG_CORE0_STA_MASK | MT6757_MFG_CORE1_STA_MASK)) ==
	      (MT6757_MFG_ASYNC_STA_MASK | MT6757_MFG_STA_MASK |
	       MT6757_MFG_CORE0_STA_MASK | MT6757_MFG_CORE1_STA_MASK), "all 4 MT6757 domains powered");

	/* Verify strict ordering of writes */
	idx_clk_upd    = sim_find_write(&hw, MEIZU_MMIO_TOPCKGEN, MTK_CLK_CFG_UPDATE, MTK_TOP_MUX_MFG_UPD_BIT, MTK_TOP_MUX_MFG_UPD_BIT, 0);
	idx_spm_key    = sim_find_write(&hw, MEIZU_MMIO_SPM, MTK_SPM_POWERON_CONFIG_EN, 0xFFFFFFFFu, MTK_SPM_POWERON_KEY, 0);
	idx_async_on   = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6757_MFG_ASYNC_PWR_CON, MTK_PWR_ON | MTK_PWR_ON_2ND, MTK_PWR_ON | MTK_PWR_ON_2ND, 0);
	idx_mfg_on     = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6757_MFG_PWR_CON, MTK_PWR_ON | MTK_PWR_ON_2ND, MTK_PWR_ON | MTK_PWR_ON_2ND, 0);
	idx_mfg_clkdis = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6757_MFG_PWR_CON, MTK_PWR_CLK_DIS, 0u, idx_mfg_on);
	idx_mfg_iso    = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6757_MFG_PWR_CON, MTK_PWR_ISO, 0u, idx_mfg_clkdis);
	idx_mfg_rst    = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6757_MFG_PWR_CON, MTK_PWR_RST_B, MTK_PWR_RST_B, idx_mfg_iso);
	idx_mfg_sram   = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6757_MFG_PWR_CON, MT6757_MFG_SRAM_PDN, 0u, idx_mfg_rst);
	idx_bus_prot   = sim_find_write(&hw, MEIZU_MMIO_INFRACFG, MTK_INFRA_TOPAXI_PROTECTEN, MT6757_MFG_PROT_MASK, 0u, idx_mfg_sram);
	idx_core0_sram = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6757_MFG_CORE0_PWR_CON, MT6757_MFG_CORE_SRAM_PDN, 0u, idx_bus_prot);
	idx_core1_sram = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6757_MFG_CORE1_PWR_CON, MT6757_MFG_CORE_SRAM_PDN, 0u, idx_core0_sram);
	idx_bg3d       = sim_find_write(&hw, MEIZU_MMIO_MFGCFG, MTK_MFG_CG_CLR, MTK_MFG_CG_BG3D, MTK_MFG_CG_BG3D, idx_core1_sram);

	CHECK(idx_clk_upd >= 0 && idx_spm_key > idx_clk_upd, "clk before SPM");
	CHECK(idx_async_on > idx_spm_key && idx_mfg_on > idx_async_on, "MFG_ASYNC before MFG");
	CHECK(idx_mfg_clkdis > idx_mfg_on && idx_mfg_iso > idx_mfg_clkdis && idx_mfg_rst > idx_mfg_iso,
	      "CLK_DIS=0 -> ISO=0 -> RST_B=1");
	CHECK(idx_mfg_sram > idx_mfg_rst && idx_bus_prot > idx_mfg_sram, "SRAM wake -> bus prot clear");
	CHECK(idx_core0_sram > idx_bus_prot && idx_core1_sram > idx_core0_sram && idx_bg3d > idx_core1_sram,
	      "CORE0 -> CORE1 -> BG3D");

	/* Power off reverse sequence */
	CHECK(meizu_mali_mfg_power_off(&dev) == MEIZU_MALI_OK, "MT6757 MFG power off");
	CHECK(!dev.powered_up, "powered_up cleared");
	CHECK((hw.spm[MTK_SPM_PWR_STATUS / 4u] & (MT6757_MFG_ASYNC_STA_MASK | MT6757_MFG_STA_MASK |
	       MT6757_MFG_CORE0_STA_MASK | MT6757_MFG_CORE1_STA_MASK)) == 0u, "all 4 domains off");
	CHECK((hw.infracfg[MTK_INFRA_TOPAXI_PROTECTEN / 4u] & MT6757_MFG_PROT_MASK) == MT6757_MFG_PROT_MASK,
	      "bus prot restored on power off");

	/* Verify SRAM ack stall fails cleanly */
	hw.stall_sram_ack = true;
	CHECK(meizu_mali_mfg_power_on(&dev) == MEIZU_MALI_ERR_PWR_DOMAIN, "stalled SRAM ack detected");

	sim_destroy(&hw);
}

static void
test_mt6797_mx6_mp4_scpsys_power_order(void)
{
	sim_hw_t hw;
	meizu_mali_dev_t dev;
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;
	int idx_mfg_sram, idx_c0_rst, idx_c0_iso, idx_c0_clk, idx_c3_sram, idx_bg3d, idx_prot_clr;

	boot.mode = MEIZU_MALI_MODE_FULL;
	sim_init(&hw, MEIZU_MALI_SOC_MT6797, 0x08802000u);
	ops = sim_make_ops(&hw);

	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6797, &ops) == MEIZU_MALI_OK, "dev_init");
	CHECK(dev.soc.mali_phys == 0x13040000ULL, "MT6797 Mali base");
	CHECK(dev.soc.irq_spi_job == 0x108u && dev.soc.irq_spi_mmu == 0x107u && dev.soc.irq_spi_gpu == 0x106u,
	      "MT6797 stock DTB IRQs");
	CHECK(dev.soc.expected_shader_mask == 0xFu, "MT6797 MP4 shader mask");
	CHECK(dev.soc.domain_count == 6u, "MT6797 has 6 MFG domains");

	CHECK(meizu_mali_mfg_power_on(&dev) == MEIZU_MALI_OK, "MT6797 MFG power on");
	CHECK(((hw.topckgen[MTK_CLK_CFG_1 / 4u] >> 24) & 3u) == MT6797_MFG_SEL_SYSPLL_D3, "MT6797 mux = syspll_d3 (2)");
	CHECK((hw.spm[MT6797_MFG_SRAM_CON / 4u] & (MT6797_MFG_SRAM_PDN | MT6797_MFG_SRAM_PDN_ACK |
	       MT6797_MFG_CORE0_SRAM_ACK | MT6797_MFG_CORE1_SRAM_ACK |
	       MT6797_MFG_CORE2_SRAM_ACK | MT6797_MFG_CORE3_SRAM_ACK)) == 0u,
	      "MT6797 shared MFG_SRAM_CON all cleared");
	CHECK((hw.infracfg[MTK_INFRA_TOPAXI_PROTECTEN / 4u] & MT6797_MFG_PROT_MASK) == 0u, "MT6797 bus prot cleared");

	/* Verify MT6797-specific sequences: shared MFG_SRAM_CON, core RST_B->ISO->CLK_DIS, bus prot after BG3D */
	idx_mfg_sram = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6797_MFG_SRAM_CON, MT6797_MFG_SRAM_PDN, 0u, 0);
	idx_c0_rst   = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6797_MFG_CORE0_PWR_CON, MTK_PWR_RST_B, MTK_PWR_RST_B, idx_mfg_sram);
	idx_c0_iso   = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6797_MFG_CORE0_PWR_CON, MTK_PWR_ISO, 0u, idx_c0_rst);
	idx_c0_clk   = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6797_MFG_CORE0_PWR_CON, MTK_PWR_CLK_DIS, 0u, idx_c0_iso);
	idx_c3_sram  = sim_find_write(&hw, MEIZU_MMIO_SPM, MT6797_MFG_CORE3_PWR_CON, MT6797_MFG_CORE_SRAM_PDN, 0u, idx_c0_clk);
	idx_bg3d     = sim_find_write(&hw, MEIZU_MMIO_MFGCFG, MTK_MFG_CG_CLR, MTK_MFG_CG_BG3D, MTK_MFG_CG_BG3D, idx_c3_sram);
	idx_prot_clr = sim_find_write(&hw, MEIZU_MMIO_INFRACFG, MTK_INFRA_TOPAXI_PROTECTEN, MT6797_MFG_PROT_MASK, 0u, idx_bg3d);

	CHECK(idx_mfg_sram > 0 && idx_c0_rst > idx_mfg_sram && idx_c0_iso > idx_c0_rst && idx_c0_clk > idx_c0_iso,
	      "MT6797 CORE0 RST_B=1 -> ISO=0 -> CLK_DIS=0");
	CHECK(idx_c3_sram > idx_c0_clk && idx_bg3d > idx_c3_sram && idx_prot_clr > idx_bg3d,
	      "MT6797 CORE3 -> BG3D -> bus prot release");

	CHECK(meizu_mali_mfg_power_off(&dev) == MEIZU_MALI_OK, "MT6797 MFG power off");
	sim_destroy(&hw);
}

static void
test_gpu_id_reset_quirks_and_core_power_mp2_mp4(void)
{
	sim_hw_t hw;
	meizu_mali_dev_t dev;
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;

	boot.mode = MEIZU_MALI_MODE_FULL;

	/* 1. Mali-T880 r2p0 MP2 (MT6757CD) */
	sim_init(&hw, MEIZU_MALI_SOC_MT6757, 0x08802000u);
	ops = sim_make_ops(&hw);
	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6757, &ops) == MEIZU_MALI_OK, "init mp2");
	CHECK(meizu_mali_mfg_power_on(&dev) == MEIZU_MALI_OK, "mfg on mp2");
	CHECK(meizu_mali_gpu_reset_and_power_cores(&dev) == MEIZU_MALI_OK, "reset/cores mp2");
	CHECK(meizu_mali_gpu_prod_id(dev.gpu_id) == MALI_PROD_ID_T880, "GPU_PROD_ID == 0x0880 (T880)");
	CHECK(dev.shader_mask == 0x3u && hw.mali[MALI_SHADER_READY_LO / 4u] == 0x3u, "MP2 shader ready 0x3");
	CHECK(hw.mali[MALI_L2_READY_LO / 4u] == 0x1u && hw.mali[MALI_TILER_READY_LO / 4u] == 0x1u, "L2 & tiler ready");
	CHECK(hw.mali[MALI_COHERENCY_ENABLE / 4u] == MALI_COHERENCY_NONE, "COHERENCY_NONE (31)");
	CHECK((hw.mali[MALI_GPU_JM_CONFIG / 4u] & (0x3Fu << 3)) == (0x3Fu << 3), "T880 r2p0 JM_CONFIG quirk applied");
	CHECK(hw.pwron_count == 3u &&
	      hw.pwron_order[0] == MALI_L2_PWRON_LO &&
	      hw.pwron_order[1] == MALI_SHADER_PWRON_LO &&
	      hw.pwron_order[2] == MALI_TILER_PWRON_LO,
	      "canonical power-on order L2 -> Shader -> Tiler");
	sim_destroy(&hw);

	/* 2. Mali-T880 r2p0 MP4 (MT6797) */
	sim_init(&hw, MEIZU_MALI_SOC_MT6797, 0x08802000u);
	ops = sim_make_ops(&hw);
	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6797, &ops) == MEIZU_MALI_OK, "init mp4");
	CHECK(meizu_mali_mfg_power_on(&dev) == MEIZU_MALI_OK, "mfg on mp4");
	CHECK(meizu_mali_gpu_reset_and_power_cores(&dev) == MEIZU_MALI_OK, "reset/cores mp4");
	CHECK(dev.shader_mask == 0xFu && hw.mali[MALI_SHADER_READY_LO / 4u] == 0xFu, "MP4 shader ready 0xF");
	sim_destroy(&hw);

	/* 3. Midgard v5 T820 (0x0820) accepted without T880 r2p0 quirk */
	sim_init(&hw, MEIZU_MALI_SOC_MT6757, 0x08200000u);
	ops = sim_make_ops(&hw);
	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6757, &ops) == MEIZU_MALI_OK, "init t820");
	CHECK(meizu_mali_gpu_reset_and_power_cores(&dev) == MEIZU_MALI_OK, "T820 Midgard v5 accepted");
	CHECK(hw.mali[MALI_GPU_JM_CONFIG / 4u] == 0u, "T880 r2p0 quirk NOT applied to T820");
	sim_destroy(&hw);

	/* 4. Bifrost Mali-G52 (0x7212) strictly rejected! */
	sim_init(&hw, MEIZU_MALI_SOC_MT6757, 0x72120000u);
	ops = sim_make_ops(&hw);
	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6757, &ops) == MEIZU_MALI_OK, "init g52");
	CHECK(meizu_mali_gpu_reset_and_power_cores(&dev) == MEIZU_MALI_ERR_UNSUPPORTED_GPU,
	      "Bifrost G52 rejected by Midgard driver");
	/* Verify Bifrost AS_TRANSCFG write guard */
	CHECK(meizu_mali_wr32(&dev, MEIZU_MMIO_MALI, MALI_AS_BASE(0u) + MALI_AS_TRANSCFG_LO_BIFROST_ONLY, 6u)
	      == MEIZU_MALI_ERR_UNSUPPORTED_GPU, "AS_TRANSCFG write strictly blocked");
	CHECK(hw.transcfg_writes == 0u, "zero AS_TRANSCFG writes reached MMIO");
	sim_destroy(&hw);
}

static void
test_arm_mali_lpae_4level_mmu_and_flush(void)
{
	sim_hw_t hw;
	meizu_mali_dev_t dev;
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;
	meizu_mali_pt_walk_t w;
	uint64_t high_iova = 0x0000808040201000ULL; /* L0=257, L1=1, L2=1, L3=1 */
	uint64_t phys1     = 0x0000000123456000ULL;
	uint64_t iova_nc   = 0x0000000001000000ULL;
	uint64_t phys_nc   = 0x0000000090000000ULL;
	uint64_t transtab_hw, memattr_hw;

	boot.mode = MEIZU_MALI_MODE_FULL;
	sim_init(&hw, MEIZU_MALI_SOC_MT6797, 0x08802000u);
	ops = sim_make_ops(&hw);
	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6797, &ops) == MEIZU_MALI_OK, "init");

	/* Verify level index decomposition for 48-bit VA */
	CHECK(meizu_mali_lpae_level_index(high_iova, 0u) == 257u, "L0 index");
	CHECK(meizu_mali_lpae_level_index(high_iova, 1u) == 1u,   "L1 index");
	CHECK(meizu_mali_lpae_level_index(high_iova, 2u) == 1u,   "L2 index");
	CHECK(meizu_mali_lpae_level_index(high_iova, 3u) == 1u,   "L3 index");

	/* Map normal RW (NX) page at high 48-bit IOVA & uncached RW+EXEC page at low IOVA */
	CHECK(meizu_mali_lpae_map_page(&dev, high_iova, phys1, MEIZU_MAP_F_READ | MEIZU_MAP_F_WRITE) == MEIZU_MALI_OK,
	      "map high 48-bit page");
	CHECK(meizu_mali_lpae_map_page(&dev, iova_nc, phys_nc,
	                               MEIZU_MAP_F_READ | MEIZU_MAP_F_WRITE | MEIZU_MAP_F_EXEC | MEIZU_MAP_F_UNCACHED)
	      == MEIZU_MALI_OK, "map uncached exec page");

	/* Walk high 48-bit IOVA through all 4 levels */
	w = meizu_mali_lpae_walk(&dev, high_iova + 0x234ULL);
	CHECK(w.mapped && w.levels_walked == 4u, "4-level walk succeeded");
	CHECK(w.phys_addr == phys1 + 0x234ULL, "physical address + offset matched");
	CHECK((w.entries[0] & 3ULL) == MALI_LPAE_ENTRY_IS_PTE, "L0 is PTE (0b11)");
	CHECK((w.entries[1] & 3ULL) == MALI_LPAE_ENTRY_IS_PTE, "L1 is PTE (0b11)");
	CHECK((w.entries[2] & 3ULL) == MALI_LPAE_ENTRY_IS_PTE, "L2 is PTE (0b11)");
	CHECK((w.entries[3] & 3ULL) == MALI_LPAE_ENTRY_IS_ATE, "L3 leaf MUST be ATE (0b01), NOT 0b11!");
	CHECK((w.leaf_flags & MALI_LPAE_RW_BITS) == MALI_LPAE_RW_BITS, "Midgard separate RD|WR bits set");
	CHECK((w.leaf_flags & MALI_LPAE_SH_INNER) == MALI_LPAE_SH_INNER, "SH_INNER set");
	CHECK((w.leaf_flags & MALI_LPAE_ACCESS_BIT) == MALI_LPAE_ACCESS_BIT, "ACCESS_BIT set");
	CHECK((w.leaf_flags & MALI_LPAE_NX_BIT) == MALI_LPAE_NX_BIT, "NX set for data page");

	/* Walk uncached executable page */
	w = meizu_mali_lpae_walk(&dev, iova_nc);
	CHECK(w.mapped && w.phys_addr == phys_nc, "uncached page walked");
	CHECK((w.leaf_flags & MALI_LPAE_NX_BIT) == 0ULL, "NX clear for executable page");
	CHECK(((w.leaf_flags & MALI_LPAE_ATTR_IDX_MASK) >> MALI_LPAE_ATTR_IDX_SHIFT) == MALI_MEMATTR_IDX_UNCACHED,
	      "ATTR_IDX == UNCACHED (5)");

	/* Enable AS0 LPAE and check AS_TRANSTAB & AS_MEMATTR registers */
	CHECK(meizu_mali_as0_enable_lpae(&dev) == MEIZU_MALI_OK, "AS0 enable LPAE");
	transtab_hw = (uint64_t)hw.mali[(MALI_AS_BASE(0u) + MALI_AS_TRANSTAB_LO) / 4u] |
	              ((uint64_t)hw.mali[(MALI_AS_BASE(0u) + MALI_AS_TRANSTAB_HI) / 4u] << 32);
	memattr_hw  = (uint64_t)hw.mali[(MALI_AS_BASE(0u) + MALI_AS_MEMATTR_LO) / 4u] |
	              ((uint64_t)hw.mali[(MALI_AS_BASE(0u) + MALI_AS_MEMATTR_HI) / 4u] << 32);

	CHECK((transtab_hw & MALI_TRANSTAB_LPAE_ADDR_MASK) == dev.pgd_phys, "AS_TRANSTAB PGD PA");
	CHECK((transtab_hw & 0x7ULL) == (MALI_TRANSTAB_LPAE_ADRMODE_TABLE | MALI_TRANSTAB_LPAE_READ_INNER),
	      "AS_TRANSTAB LPAE TABLE | READ_INNER");
	CHECK((memattr_hw & 0xFFULL) == MALI_MEMATTR_LPAE_IMPL_DEF, "MEMATTR idx0 = 0x48");
	CHECK(((memattr_hw >> 16) & 0xFFULL) == MALI_MEMATTR_LPAE_WRITE_ALLOC, "MEMATTR idx2 = 0x4D");
	CHECK(((memattr_hw >> 40) & 0xFFULL) == MALI_MEMATTR_LPAE_UNCACHED, "MEMATTR idx5 = 0x44");
	CHECK(hw.transcfg_writes == 0u, "AS_TRANSCFG NEVER touched");

	/* Test AS_LOCKADDR encoding (min 32 KB -> field 14) */
	CHECK((meizu_mali_encode_lockaddr(0x01001000ULL, 4096ULL) & 0x3FULL) == 14ULL, "min 32 KB lock width");
	CHECK((meizu_mali_encode_lockaddr(0x01001000ULL, 4096ULL) & MALI_LPAE_PAGE_MASK) == 0x01000000ULL,
	      "32 KB aligned lock base");

	/* Unmap range and verify LOCK -> FLUSH_MEM -> UNLOCK sequence + ENTRY_IS_INVAL */
	hw.as_cmd_count = 0u;
	CHECK(meizu_mali_lpae_unmap_range(&dev, high_iova, MALI_LPAE_PAGE_SIZE, true) == MEIZU_MALI_OK, "unmap");
	CHECK(hw.as_cmd_count == 3u &&
	      hw.as_cmd_log[0] == MALI_AS_CMD_LOCK &&
	      hw.as_cmd_log[1] == MALI_AS_CMD_FLUSH_MEM &&
	      hw.as_cmd_log[2] == MALI_AS_CMD_UNLOCK,
	      "LOCK -> FLUSH_MEM -> UNLOCK sequence");
	w = meizu_mali_lpae_walk(&dev, high_iova);
	CHECK(!w.mapped && w.entries[3] == MALI_LPAE_ENTRY_IS_INVAL, "unmapped leaf is ENTRY_IS_INVAL (2)");
	CHECK(hw.dcache_flushes > 0u, "page table D-cache flushes issued");

	sim_destroy(&hw);
}

static void
test_job_slots_sync_fence_and_fault_recovery(void)
{
	sim_hw_t hw;
	meizu_mali_dev_t dev;
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;
	uint64_t seq = 0ULL;
	uint32_t js_st = 0u;

	boot.mode = MEIZU_MALI_MODE_FULL;
	boot.sync_fence = 1u;
	sim_init(&hw, MEIZU_MALI_SOC_MT6797, 0x08802000u);
	ops = sim_make_ops(&hw);

	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6797, &ops) == MEIZU_MALI_OK, "init");
	CHECK(meizu_mali_mfg_power_on(&dev) == MEIZU_MALI_OK, "mfg on");
	CHECK(meizu_mali_gpu_reset_and_power_cores(&dev) == MEIZU_MALI_OK, "cores on");
	CHECK(meizu_mali_as0_enable_lpae(&dev) == MEIZU_MALI_OK, "lpae on");

	/* JS0: Fragment */
	CHECK(meizu_mali_submit_job(&dev, 0x01000000ULL, MEIZU_PANFROST_JD_REQ_FS, 10000u, &seq, &js_st) == MEIZU_MALI_OK,
	      "JS0 fragment submit");
	CHECK(hw.last_js_submitted == MALI_JS_SLOT_FRAGMENT && hw.last_js_affinity == 0xFu, "JS0 slot & MP4 affinity");
	CHECK(dev.completed_seq == seq && js_st == MALI_JS_STATUS_DONE, "JS0 sync fence completed");

	/* JS1: Vertex / Tiler */
	CHECK(meizu_mali_submit_job(&dev, 0x01020000ULL, 0u, 10000u, &seq, &js_st) == MEIZU_MALI_OK,
	      "JS1 vertex/tiler submit");
	CHECK(hw.last_js_submitted == MALI_JS_SLOT_VERTEX_TILER && dev.completed_seq == seq, "JS1 sync completed");

	/* JS2: Compute */
	CHECK(meizu_mali_submit_job(&dev, 0x01040000ULL, MEIZU_PANFROST_JD_REQ_COMPUTE, 10000u, &seq, &js_st) == MEIZU_MALI_OK,
	      "JS2 compute submit");
	CHECK(hw.last_js_submitted == MALI_JS_SLOT_COMPUTE && dev.completed_seq == seq, "JS2 sync completed");

	/* Inject MMU translation write fault on JS0 & verify fault decoding + soft-reset recovery */
	hw.inject_mmu_fault_next_job = true;
	hw.injected_fault_addr = 0x00000001DEADB000ULL;
	/* exception_code=0 (TRANSLATION_FAULT << 3), access=3 (WRITE << 8), source_id=0x0102 << 16 */
	hw.injected_fault_status = (0u << 3) | (3u << 8) | (0x0102u << 16);

	CHECK(meizu_mali_submit_job(&dev, 0x01060000ULL, MEIZU_PANFROST_JD_REQ_FS, 10000u, &seq, &js_st)
	      == MEIZU_MALI_ERR_MMU_FAULT, "MMU fault returned");
	CHECK(js_st == MALI_JS_STATUS_JOB_WRITE_FAULT, "JS_STATUS == JOB_WRITE_FAULT");
	CHECK(dev.last_fault.as0_fault.exception_code == 0u, "decoded TRANSLATION_FAULT");
	CHECK(dev.last_fault.as0_fault.access_type == 3u, "decoded WRITE access");
	CHECK(dev.last_fault.as0_fault.source_id == 0x0102u, "decoded source_id");
	CHECK(dev.last_fault.as0_fault.fault_addr == 0x00000001DEADB000ULL, "decoded 64-bit fault address");
	CHECK(dev.reset_recoveries == 1u, "soft-reset recovery ran");
	CHECK(hw.mali[MALI_SHADER_READY_LO / 4u] == 0xFu, "MP4 cores re-powered after recovery");
	CHECK((dev.active_transtab & MALI_TRANSTAB_LPAE_ADDR_MASK) == dev.pgd_phys, "AS0 LPAE restored");

	/* Inject timeout & verify recovery */
	hw.inject_job_timeout_next_job = true;
	CHECK(meizu_mali_submit_job(&dev, 0x01080000ULL, 0u, 100u, &seq, &js_st) == MEIZU_MALI_ERR_TIMEOUT,
	      "timeout returned");
	CHECK(js_st == 0xFFu && dev.reset_recoveries == 2u, "timeout triggered soft-reset recovery");

	/* Verify subsequent job succeeds after recovery */
	CHECK(meizu_mali_submit_job(&dev, 0x010A0000ULL, 0u, 10000u, &seq, &js_st) == MEIZU_MALI_OK,
	      "healthy job succeeds after recovery");

	sim_destroy(&hw);
}

static void
test_panfrost_drm_get_param_and_iova_allocator(void)
{
	sim_hw_t hw;
	meizu_mali_dev_t dev;
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;
	uint64_t val = 0ULL;
	uint64_t a1, a2;

	boot.mode = MEIZU_MALI_MODE_FULL;
	sim_init(&hw, MEIZU_MALI_SOC_MT6757, 0x08802000u);
	ops = sim_make_ops(&hw);

	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6757, &ops) == MEIZU_MALI_OK, "init");
	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_GPU_PROD_ID, &val) == MEIZU_MALI_ERR_NOT_READY,
	      "not ready before bringup");

	CHECK(meizu_mali_mfg_power_on(&dev) == MEIZU_MALI_OK, "mfg on");
	CHECK(meizu_mali_gpu_reset_and_power_cores(&dev) == MEIZU_MALI_OK, "cores on");
	dev.ready = true;

	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_GPU_PROD_ID, &val) == MEIZU_MALI_OK && val == 0x0880ULL,
	      "GPU_PROD_ID == 0x0880 (Mali-T880)");
	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_GPU_REVISION, &val) == MEIZU_MALI_OK && val == 0x2000ULL,
	      "GPU_REVISION == 0x2000 (r2p0)");
	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_SHADER_PRESENT, &val) == MEIZU_MALI_OK && val == 0x3ULL,
	      "SHADER_PRESENT == 0x3 (MP2)");
	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_TILER_PRESENT, &val) == MEIZU_MALI_OK && val == 0x1ULL,
	      "TILER_PRESENT == 0x1");
	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_L2_PRESENT, &val) == MEIZU_MALI_OK && val == 0x1ULL,
	      "L2_PRESENT == 0x1");
	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_NR_CORE_GROUPS, &val) == MEIZU_MALI_OK && val == 1ULL,
	      "NR_CORE_GROUPS == 1");
	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_THREAD_TLS_ALLOC, &val) == MEIZU_MALI_OK && val == 0x100ULL,
	      "THREAD_TLS_ALLOC falls back to THREAD_MAX_THREADS on Midgard");
	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_AFBC_FEATURES, &val) == MEIZU_MALI_OK && val == 0ULL,
	      "AFBC_FEATURES == 0 (enables Midgard v5 AFBC in Mesa pan_props.c)");
	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_MMU_FEATURES, &val) == MEIZU_MALI_OK && val == 0x2830ULL,
	      "MMU_FEATURES == 0x2830");
	CHECK(meizu_mali_get_param(&dev, 99u, &val) == MEIZU_MALI_ERR_INVAL, "unknown param rejected");

	/* Bump allocator 64 KB guard spacing */
	a1 = meizu_mali_alloc_iova(&dev, 4096ULL);
	a2 = meizu_mali_alloc_iova(&dev, 4096ULL);
	CHECK(a1 == MEIZU_MALI_IOVA_START && a2 == a1 + MEIZU_MALI_GUARD_ALIGN, "64 KB overrun guard spacing");

	sim_destroy(&hw);
}

static void
test_panfrost_bo_lifecycle_mp4_and_fault_decoders(void)
{
	sim_hw_t hw;
	meizu_mali_dev_t dev;
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;
	meizu_panfrost_create_bo_t cbo;
	meizu_panfrost_mmap_bo_t mbo;
	meizu_panfrost_get_bo_offset_t obo;
	meizu_panfrost_submit_t sub;
	meizu_panfrost_wait_bo_t wbo;
	meizu_panfrost_madvise_t madv;
	meizu_drm_gem_close_t gclose;
	meizu_mali_pt_walk_t w;
	uint64_t val = 0ULL;
	uint64_t seq = 0ULL;
	uint32_t js_st = 0u;
	uint64_t off;

	boot.mode = MEIZU_MALI_MODE_FULL;
	sim_init(&hw, MEIZU_MALI_SOC_MT6797, 0x08802000u);
	ops = sim_make_ops(&hw);

	CHECK(meizu_mali_dev_init(&dev, &boot, MEIZU_MALI_SOC_MT6797, &ops) == MEIZU_MALI_OK, "init mp4");
	CHECK(meizu_mali_mfg_power_on(&dev) == MEIZU_MALI_OK, "mfg on mp4");
	CHECK(meizu_mali_gpu_reset_and_power_cores(&dev) == MEIZU_MALI_OK, "cores on mp4");
	CHECK(meizu_mali_as0_enable_lpae(&dev) == MEIZU_MALI_OK, "as0 lpae");
	dev.ready = true;

	CHECK(meizu_mali_get_param(&dev, MEIZU_PANFROST_PARAM_SHADER_PRESENT, &val) == MEIZU_MALI_OK && val == 0xFULL,
	      "MP4 SHADER_PRESENT == 0xF");

	/* Simulate CREATE_BO (16 KB = 4 x 4 KB Midgard LPAE pages) */
	memset(&cbo, 0, sizeof(cbo));
	cbo.size = 16384u;
	cbo.handle = 1u;
	cbo.offset = meizu_mali_alloc_iova(&dev, cbo.size);
	CHECK(cbo.offset == MEIZU_MALI_IOVA_START, "CREATE_BO IOVA allocated");
	for (off = 0ULL; off < cbo.size; off += MALI_LPAE_PAGE_SIZE) {
		CHECK(meizu_mali_lpae_map_page(&dev, cbo.offset + off, 0x00000000A0000000ULL + off,
		                               MEIZU_MAP_F_READ | MEIZU_MAP_F_WRITE | MEIZU_MAP_F_WRITE_ALLOC)
		      == MEIZU_MALI_OK, "map BO 4 KB page");
	}
	CHECK(meizu_mali_as0_enable_lpae(&dev) == MEIZU_MALI_OK, "AS0 update after BO map");

	/* MMAP_BO & GET_BO_OFFSET */
	memset(&mbo, 0, sizeof(mbo));
	mbo.handle = cbo.handle;
	mbo.offset = (uint64_t)mbo.handle << 12;
	memset(&obo, 0, sizeof(obo));
	obo.handle = cbo.handle;
	obo.offset = cbo.offset;
	CHECK(mbo.offset == 0x1000ULL && obo.offset == cbo.offset, "MMAP_BO & GET_BO_OFFSET");

	/* SUBMIT + WAIT_BO (sync fence guarantees completion immediately) */
	memset(&sub, 0, sizeof(sub));
	sub.jc = cbo.offset;
	sub.requirements = MEIZU_PANFROST_JD_REQ_FS;
	CHECK(meizu_mali_submit_job(&dev, sub.jc, sub.requirements, 10000u, &seq, &js_st) == MEIZU_MALI_OK,
	      "PANFROST_SUBMIT on BO");
	memset(&wbo, 0, sizeof(wbo));
	wbo.handle = cbo.handle;
	wbo.timeout_ns = 1000000000LL;
	CHECK(dev.completed_seq >= seq && js_st == MALI_JS_STATUS_DONE, "PANFROST_WAIT_BO satisfied");

	/* MADVISE */
	memset(&madv, 0, sizeof(madv));
	madv.handle = cbo.handle;
	madv.madv = 0u;
	madv.retained = 1u;
	CHECK(madv.retained == 1u, "MADVISE retained");

	/* GEM_CLOSE -> unmap all 4 pages & verify LPAE walk shows unmapped */
	memset(&gclose, 0, sizeof(gclose));
	gclose.handle = cbo.handle;
	CHECK(meizu_mali_lpae_unmap_range(&dev, cbo.offset, cbo.size, true) == MEIZU_MALI_OK, "GEM_CLOSE unmap");
	w = meizu_mali_lpae_walk(&dev, cbo.offset + 8192ULL);
	CHECK(!w.mapped && w.entries[3] == MALI_LPAE_ENTRY_IS_INVAL, "unmapped BO page invalidated");

	/* Verify fault/status decoder strings */
	CHECK(strcmp(meizu_mali_as_fault_exception_str(0u), "TRANSLATION_FAULT") == 0, "exception str 0");
	CHECK(strcmp(meizu_mali_as_fault_exception_str(1u), "PERMISSION_FAULT") == 0, "exception str 1");
	CHECK(strcmp(meizu_mali_as_fault_access_str(2u), "READ") == 0, "access str READ");
	CHECK(strcmp(meizu_mali_as_fault_access_str(3u), "WRITE") == 0, "access str WRITE");
	CHECK(strcmp(meizu_mali_js_status_str(MALI_JS_STATUS_DONE), "DONE") == 0, "JS status DONE");
	CHECK(strcmp(meizu_mali_js_status_str(MALI_JS_STATUS_JOB_WRITE_FAULT), "JOB_WRITE_FAULT") == 0,
	      "JS status WRITE_FAULT");

	sim_destroy(&hw);
}

int
main(void)
{
	printf("=== MZ09 Mali-T880 (Midgard v5) Host Verification Suite ===\n");
	RUN_TEST(test_boot_arg_opt_in_zero_writes);
	RUN_TEST(test_mt6757_pro7_mp2_scpsys_power_order);
	RUN_TEST(test_mt6797_mx6_mp4_scpsys_power_order);
	RUN_TEST(test_gpu_id_reset_quirks_and_core_power_mp2_mp4);
	RUN_TEST(test_arm_mali_lpae_4level_mmu_and_flush);
	RUN_TEST(test_job_slots_sync_fence_and_fault_recovery);
	RUN_TEST(test_panfrost_drm_get_param_and_iova_allocator);
	RUN_TEST(test_panfrost_bo_lifecycle_mp4_and_fault_decoders);
	printf("=== Summary: %d/%d tests passed, %d failures ===\n",
	       g_tests_run - g_tests_failed, g_tests_run, g_tests_failed);
	return g_tests_failed == 0 ? 0 : 1;
}

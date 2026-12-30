/*
 * mtk_mali_t880_logic.h — Freestanding C11 Hardware Logic for ARM Mali-T880
 * (Midgard v5) on MediaTek MT6757CD (Meizu PRO 7 Standard, MP2) and
 * MT6797 (Meizu MX6, MP4) for HakiOS XNU.
 *
 * Pure freestanding C11: compiles cleanly under both XNU (-DKERNEL) and
 * host C11 (-std=c11 -Wall -Wextra -Werror -Wpedantic) without libc headers.
 *
 * Adapted from upstream HakiOS (remotes/upstream/mtk):
 *   - xnu/files/bsd/dev/redwood_mali.c
 *   - xnu/files/iokit/Kernel/RedwoodMali.cpp
 *   - mtkloader/mtkmali.h
 *   - docs/metal-x6826b-plan.md (synchronous fence invariant)
 *
 * Hardware register maps verified directly against vendor sources on lab-host:
 *   - MT6757CD: pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757{-pg,}.c,
 *               mali_midgard/mali-r12p1/.../platform/mt6757/mtk_config_platform.c,
 *               pro7s-stock-boot-dtb.dts
 *   - MT6797:   meizu_mx6_m95/kernel/m685/drivers/clk/mediatek/clk-mt6797{-pg,}.c,
 *               mali_midgard/mali-r12p1/.../platform/mt6797/mtk_config_platform.c,
 *               mx6-stock-boot-dtb.dts
 *   - Midgard:  mali_midgard/mali-r12p1/drivers/gpu/arm/midgard/
 *               {mali_kbase_mmu_mode_lpae.c, mali_midg_regmap.h, mali_kbase_gpu_id.h}
 *
 * SAFETY CONTRACT:
 *   Every hardware register write (TOPCKGEN, INFRACFG_AO, SPM/SCPSYS, MFGCFG,
 *   Mali-T880 MMIO) is strictly gated behind boot-arg meizu_mali=1|2 (default 0).
 *   When meizu_mali == 0, ZERO MMIO writes are ever issued.
 *   Synchronous completion fence is ON by default (meizu_mali_sync=1).
 */

#ifndef MTK_MALI_T880_LOGIC_H
#define MTK_MALI_T880_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Error codes & boot-arg safety gating
 * ========================================================================= */

typedef enum {
	MEIZU_MALI_OK = 0,
	MEIZU_MALI_ERR_DISABLED = -1,       /* meizu_mali=0: opt-in gate closed */
	MEIZU_MALI_ERR_INVAL = -2,
	MEIZU_MALI_ERR_NOMEM = -3,
	MEIZU_MALI_ERR_TIMEOUT = -4,
	MEIZU_MALI_ERR_UNSUPPORTED_GPU = -5,/* Bifrost/Valhall or unknown GPU_ID */
	MEIZU_MALI_ERR_PWR_DOMAIN = -6,
	MEIZU_MALI_ERR_BUS_PROT = -7,
	MEIZU_MALI_ERR_RESET = -8,
	MEIZU_MALI_ERR_CORES = -9,
	MEIZU_MALI_ERR_JOB_FAULT = -10,
	MEIZU_MALI_ERR_MMU_FAULT = -11,
	MEIZU_MALI_ERR_NOT_READY = -12,
	MEIZU_MALI_ERR_NOT_FOUND = -13,
	MEIZU_MALI_ERR_BUSY = -14
} meizu_mali_err_t;

typedef enum {
	MEIZU_MALI_MODE_OFF = 0,            /* default: touch ZERO registers */
	MEIZU_MALI_MODE_PROBE = 1,          /* power + reset + identity/LPAE self-test */
	MEIZU_MALI_MODE_FULL = 2            /* probe + expose RedwoodMali Panfrost ABI */
} meizu_mali_mode_t;

typedef enum {
	MEIZU_MALI_SOC_AUTO = 0,
	MEIZU_MALI_SOC_MT6757 = 1,          /* Meizu PRO 7 Standard: Mali-T880 MP2 */
	MEIZU_MALI_SOC_MT6797 = 2           /* Meizu MX6:            Mali-T880 MP4 */
} meizu_mali_soc_t;

typedef struct {
	uint32_t mode;                      /* boot-arg meizu_mali=0|1|2 (default 0) */
	uint32_t sync_fence;                /* boot-arg meizu_mali_sync=1 (default 1) */
	uint32_t soc;                       /* boot-arg meizu_mali_soc=0|1|2 */
	uint32_t trace;                     /* boot-arg meizu_mali_trace=0|1 */
} meizu_mali_boot_config_t;

static inline meizu_mali_boot_config_t
meizu_mali_default_boot_config(void)
{
	meizu_mali_boot_config_t cfg;
	cfg.mode = MEIZU_MALI_MODE_OFF;
	cfg.sync_fence = 1u;                /* rwm_async=0 rwm_finish=1 anti-tearing invariant */
	cfg.soc = MEIZU_MALI_SOC_AUTO;
	cfg.trace = 0u;
	return cfg;
}

static inline bool
meizu_mali_hw_allowed(const meizu_mali_boot_config_t *cfg)
{
	return cfg != NULL && (cfg->mode == MEIZU_MALI_MODE_PROBE || cfg->mode == MEIZU_MALI_MODE_FULL);
}

/* =========================================================================
 * 2. SoC Hardware Descriptors (MT6757CD PRO 7 MP2 & MT6797 MX6 MP4)
 * ========================================================================= */

/* Common MediaTek physical bases verified from stock DTBs */
#define MTK_TOPCKGEN_PHYS          0x10000000ULL
#define MTK_INFRACFG_AO_PHYS       0x10001000ULL
#define MTK_SPM_SCPSYS_PHYS        0x10006000ULL
#define MTK_MFGCFG_PHYS            0x13000000ULL
#define MTK_MALI_PHYS              0x13040000ULL
#define MTK_MALI_SIZE              0x00004000ULL

/* TOPCKGEN registers (identical offsets on MT6757 & MT6797) */
#define MTK_CLK_CFG_UPDATE         0x004u
#define MTK_CLK_CFG_1              0x050u
#define MTK_CLK_CFG_1_SET          0x054u
#define MTK_CLK_CFG_1_CLR          0x058u
#define MTK_TOP_MUX_MFG_SHIFT      24u
#define MTK_TOP_MUX_MFG_MASK       (0x3u << 24)
#define MTK_TOP_MUX_MFG_PDN        (1u << 31)
#define MTK_TOP_MUX_MFG_UPD_BIT    (1u << 7)

/* Parent index for always-on syspll_d3 differs by SoC!
 * MT6757 clk-mt6757.c:341: { clk26m(0), mmpll_ck(1), univpll_d3(2), syspll_d3(3) }
 * MT6797 clk-mt6797.c:615: { clk26m(0), mfgpll_ck(1), syspll_d3(2), univpll_d3(3) }
 */
#define MT6757_MFG_SEL_SYSPLL_D3   3u
#define MT6797_MFG_SEL_SYSPLL_D3   2u

/* INFRACFG_AO TOPAXI bus protection registers (MT6757 & MT6797) */
#define MTK_INFRA_TOPAXI_PROTECTEN   0x220u
#define MTK_INFRA_TOPAXI_PROTECTSTA0 0x224u
#define MTK_INFRA_TOPAXI_PROTECTSTA1 0x228u

#define MT6757_MFG_PROT_MASK       ((1u << 21) | (1u << 22))
#define MT6797_MFG_PROT_MASK       (1u << 21)

/* SPM / SCPSYS common registers & MTCMOS bits */
#define MTK_SPM_POWERON_CONFIG_EN  0x000u
#define MTK_SPM_PROJECT_CODE       0x0B16u
#define MTK_SPM_POWERON_KEY        ((MTK_SPM_PROJECT_CODE << 16) | 1u)
#define MTK_SPM_PWR_STATUS         0x180u
#define MTK_SPM_PWR_STATUS_2ND     0x184u

#define MTK_PWR_RST_B              (1u << 0)
#define MTK_PWR_ISO                (1u << 1)
#define MTK_PWR_ON                 (1u << 2)
#define MTK_PWR_ON_2ND             (1u << 3)
#define MTK_PWR_CLK_DIS            (1u << 4)

/* MT6757 SPM MFG register offsets & bitmasks (clk-mt6757-pg.c) */
#define MT6757_MFG_ASYNC_PWR_CON   0x334u
#define MT6757_MFG_PWR_CON         0x338u
#define MT6757_MFG_CORE0_PWR_CON   0x33Cu
#define MT6757_MFG_CORE1_PWR_CON   0x340u

#define MT6757_MFG_ASYNC_STA_MASK  (1u << 23)
#define MT6757_MFG_STA_MASK        (1u << 4)
#define MT6757_MFG_CORE0_STA_MASK  (1u << 31)
#define MT6757_MFG_CORE1_STA_MASK  (1u << 30)

#define MT6757_MFG_SRAM_PDN        (1u << 8)
#define MT6757_MFG_SRAM_PDN_ACK    (1u << 16)
#define MT6757_MFG_CORE_SRAM_PDN   (1u << 5)
#define MT6757_MFG_CORE_SRAM_ACK   (1u << 6)

/* MT6797 SPM MFG register offsets & bitmasks (clk-mt6797-pg.c) */
#define MT6797_MFG_ASYNC_PWR_CON   0x334u
#define MT6797_MFG_PWR_CON         0x338u
#define MT6797_MFG_SRAM_CON        0x33Cu   /* Shared SRAM PDN/ACK register on MT6797! */
#define MT6797_MFG_CORE0_PWR_CON   0x340u
#define MT6797_MFG_CORE1_PWR_CON   0x344u
#define MT6797_MFG_CORE2_PWR_CON   0x348u
#define MT6797_MFG_CORE3_PWR_CON   0x34Cu

#define MT6797_MFG_ASYNC_STA_MASK  (1u << 13)
#define MT6797_MFG_STA_MASK        (1u << 12)
#define MT6797_MFG_CORE0_STA_MASK  (1u << 11)
#define MT6797_MFG_CORE1_STA_MASK  (1u << 10)
#define MT6797_MFG_CORE2_STA_MASK  (1u << 9)
#define MT6797_MFG_CORE3_STA_MASK  (1u << 8)

#define MT6797_MFG_SRAM_PDN        (0x3u << 0)  /* in MFG_SRAM_CON (0x33C) */
#define MT6797_MFG_SRAM_PDN_ACK    (0x3u << 16) /* in MFG_SRAM_CON (0x33C) */
#define MT6797_MFG_CORE_SRAM_PDN   (1u << 8)    /* in MFG_COREn_PWR_CON */
#define MT6797_MFG_CORE0_SRAM_ACK  (1u << 20)   /* in MFG_SRAM_CON (0x33C) */
#define MT6797_MFG_CORE1_SRAM_ACK  (1u << 21)
#define MT6797_MFG_CORE2_SRAM_ACK  (1u << 22)
#define MT6797_MFG_CORE3_SRAM_ACK  (1u << 23)

/* MFGCFG / G3D_CONFIG (0x13000000) */
#define MTK_MFG_CG_CON             0x000u
#define MTK_MFG_CG_SET             0x004u
#define MTK_MFG_CG_CLR             0x008u
#define MTK_MFG_CG_BG3D            (1u << 0)

/* Stock DTB GIC SPI numbers (LEVEL_LOW = 0x08; GIC INTID = SPI + 32) */
#define MT6757_IRQ_SPI_JOB         0x0F7u   /* 247 (GIC 279), LEVEL_LOW */
#define MT6757_IRQ_SPI_MMU         0x0F6u   /* 246 (GIC 278), LEVEL_LOW */
#define MT6757_IRQ_SPI_GPU         0x0F5u   /* 245 (GIC 277), LEVEL_LOW */

#define MT6797_IRQ_SPI_JOB         0x108u   /* 264 (GIC 296), LEVEL_LOW */
#define MT6797_IRQ_SPI_MMU         0x107u   /* 263 (GIC 295), LEVEL_LOW */
#define MT6797_IRQ_SPI_GPU         0x106u   /* 262 (GIC 294), LEVEL_LOW */

#define MTK_IRQ_TRIGGER_LEVEL_LOW  0x08u

#define MEIZU_MALI_MAX_DOMAINS     6u

/* Domain release flags */
#define MEIZU_DOM_F_HAS_SRAM          (1u << 0)
#define MEIZU_DOM_F_RELEASE_BUS_PROT  (1u << 1) /* release bus-prot right after this domain (MT6757 MFG) */
#define MEIZU_DOM_F_RST_BEFORE_ISO    (1u << 2) /* MT6797 cores: RST_B=1 -> ISO=0 -> CLK_DIS=0 */

typedef struct {
	const char *name;
	uint32_t pwr_con_off;
	uint32_t sta_mask;
	uint32_t sram_pdn_reg;
	uint32_t sram_pdn_mask;
	uint32_t sram_ack_reg;
	uint32_t sram_ack_mask;
	uint32_t flags;
} meizu_mali_pwr_domain_t;

typedef struct {
	meizu_mali_soc_t soc;
	const char *soc_name;
	const char *device_name;
	uint64_t topckgen_phys;
	uint64_t infracfg_phys;
	uint64_t spm_phys;
	uint64_t mfgcfg_phys;
	uint64_t mali_phys;
	uint32_t irq_spi_job;
	uint32_t irq_spi_mmu;
	uint32_t irq_spi_gpu;
	uint32_t irq_trigger;
	uint32_t mfg_sel_syspll_d3;
	uint32_t bus_prot_mask;
	bool release_bus_prot_after_bg3d;   /* MT6797 releases MFG_PROT after BG3D clock ungate */
	uint32_t expected_shader_mask;      /* 0x3 for MP2, 0xF for MP4 */
	uint32_t domain_count;
	meizu_mali_pwr_domain_t domains[MEIZU_MALI_MAX_DOMAINS];
} meizu_mali_soc_desc_t;

static inline meizu_mali_soc_desc_t
meizu_mali_get_soc_desc(meizu_mali_soc_t soc)
{
	meizu_mali_soc_desc_t d;
	size_t i;
	for (i = 0; i < sizeof(d); i++) {
		((uint8_t *)&d)[i] = 0;
	}

	d.topckgen_phys = MTK_TOPCKGEN_PHYS;
	d.infracfg_phys = MTK_INFRACFG_AO_PHYS;
	d.spm_phys = MTK_SPM_SCPSYS_PHYS;
	d.mfgcfg_phys = MTK_MFGCFG_PHYS;
	d.mali_phys = MTK_MALI_PHYS;
	d.irq_trigger = MTK_IRQ_TRIGGER_LEVEL_LOW;

	if (soc == MEIZU_MALI_SOC_MT6797) {
		d.soc = MEIZU_MALI_SOC_MT6797;
		d.soc_name = "MT6797";
		d.device_name = "Meizu MX6 (Mali-T880 MP4)";
		d.irq_spi_job = MT6797_IRQ_SPI_JOB;
		d.irq_spi_mmu = MT6797_IRQ_SPI_MMU;
		d.irq_spi_gpu = MT6797_IRQ_SPI_GPU;
		d.mfg_sel_syspll_d3 = MT6797_MFG_SEL_SYSPLL_D3;
		d.bus_prot_mask = MT6797_MFG_PROT_MASK;
		d.release_bus_prot_after_bg3d = true;
		d.expected_shader_mask = 0xFu;
		d.domain_count = 6u;

		d.domains[0] = (meizu_mali_pwr_domain_t){
			"MFG_ASYNC", MT6797_MFG_ASYNC_PWR_CON, MT6797_MFG_ASYNC_STA_MASK,
			0u, 0u, 0u, 0u, 0u
		};
		d.domains[1] = (meizu_mali_pwr_domain_t){
			"MFG", MT6797_MFG_PWR_CON, MT6797_MFG_STA_MASK,
			MT6797_MFG_SRAM_CON, MT6797_MFG_SRAM_PDN,
			MT6797_MFG_SRAM_CON, MT6797_MFG_SRAM_PDN_ACK,
			MEIZU_DOM_F_HAS_SRAM
		};
		d.domains[2] = (meizu_mali_pwr_domain_t){
			"MFG_CORE0", MT6797_MFG_CORE0_PWR_CON, MT6797_MFG_CORE0_STA_MASK,
			MT6797_MFG_CORE0_PWR_CON, MT6797_MFG_CORE_SRAM_PDN,
			MT6797_MFG_SRAM_CON, MT6797_MFG_CORE0_SRAM_ACK,
			MEIZU_DOM_F_HAS_SRAM | MEIZU_DOM_F_RST_BEFORE_ISO
		};
		d.domains[3] = (meizu_mali_pwr_domain_t){
			"MFG_CORE1", MT6797_MFG_CORE1_PWR_CON, MT6797_MFG_CORE1_STA_MASK,
			MT6797_MFG_CORE1_PWR_CON, MT6797_MFG_CORE_SRAM_PDN,
			MT6797_MFG_SRAM_CON, MT6797_MFG_CORE1_SRAM_ACK,
			MEIZU_DOM_F_HAS_SRAM | MEIZU_DOM_F_RST_BEFORE_ISO
		};
		d.domains[4] = (meizu_mali_pwr_domain_t){
			"MFG_CORE2", MT6797_MFG_CORE2_PWR_CON, MT6797_MFG_CORE2_STA_MASK,
			MT6797_MFG_CORE2_PWR_CON, MT6797_MFG_CORE_SRAM_PDN,
			MT6797_MFG_SRAM_CON, MT6797_MFG_CORE2_SRAM_ACK,
			MEIZU_DOM_F_HAS_SRAM | MEIZU_DOM_F_RST_BEFORE_ISO
		};
		d.domains[5] = (meizu_mali_pwr_domain_t){
			"MFG_CORE3", MT6797_MFG_CORE3_PWR_CON, MT6797_MFG_CORE3_STA_MASK,
			MT6797_MFG_CORE3_PWR_CON, MT6797_MFG_CORE_SRAM_PDN,
			MT6797_MFG_SRAM_CON, MT6797_MFG_CORE3_SRAM_ACK,
			MEIZU_DOM_F_HAS_SRAM | MEIZU_DOM_F_RST_BEFORE_ISO
		};
	} else {
		/* Default / MT6757CD (Meizu PRO 7 Standard, Mali-T880 MP2) */
		d.soc = MEIZU_MALI_SOC_MT6757;
		d.soc_name = "MT6757CD";
		d.device_name = "Meizu PRO 7 Standard (Mali-T880 MP2)";
		d.irq_spi_job = MT6757_IRQ_SPI_JOB;
		d.irq_spi_mmu = MT6757_IRQ_SPI_MMU;
		d.irq_spi_gpu = MT6757_IRQ_SPI_GPU;
		d.mfg_sel_syspll_d3 = MT6757_MFG_SEL_SYSPLL_D3;
		d.bus_prot_mask = MT6757_MFG_PROT_MASK;
		d.release_bus_prot_after_bg3d = false;
		d.expected_shader_mask = 0x3u;
		d.domain_count = 4u;

		d.domains[0] = (meizu_mali_pwr_domain_t){
			"MFG_ASYNC", MT6757_MFG_ASYNC_PWR_CON, MT6757_MFG_ASYNC_STA_MASK,
			0u, 0u, 0u, 0u, 0u
		};
		d.domains[1] = (meizu_mali_pwr_domain_t){
			"MFG", MT6757_MFG_PWR_CON, MT6757_MFG_STA_MASK,
			MT6757_MFG_PWR_CON, MT6757_MFG_SRAM_PDN,
			MT6757_MFG_PWR_CON, MT6757_MFG_SRAM_PDN_ACK,
			MEIZU_DOM_F_HAS_SRAM | MEIZU_DOM_F_RELEASE_BUS_PROT
		};
		d.domains[2] = (meizu_mali_pwr_domain_t){
			"MFG_CORE0", MT6757_MFG_CORE0_PWR_CON, MT6757_MFG_CORE0_STA_MASK,
			MT6757_MFG_CORE0_PWR_CON, MT6757_MFG_CORE_SRAM_PDN,
			MT6757_MFG_CORE0_PWR_CON, MT6757_MFG_CORE_SRAM_ACK,
			MEIZU_DOM_F_HAS_SRAM
		};
		d.domains[3] = (meizu_mali_pwr_domain_t){
			"MFG_CORE1", MT6757_MFG_CORE1_PWR_CON, MT6757_MFG_CORE1_STA_MASK,
			MT6757_MFG_CORE1_PWR_CON, MT6757_MFG_CORE_SRAM_PDN,
			MT6757_MFG_CORE1_PWR_CON, MT6757_MFG_CORE_SRAM_ACK,
			MEIZU_DOM_F_HAS_SRAM
		};
	}
	return d;
}

/* =========================================================================
 * 3. ARM Mali-T880 (Midgard v5) Register Map & GPU_ID Validation
 * ========================================================================= */

/* Product IDs in GPU_ID[31:16] (mali_kbase_gpu_id.h & Mesa pan_props.c) */
#define MALI_PROD_ID_T760          0x0750u  /* Midgard v5 */
#define MALI_PROD_ID_T820          0x0820u  /* Midgard v5 (no hierarchical tiling) */
#define MALI_PROD_ID_T830          0x0830u  /* Midgard v5 (no hierarchical tiling) */
#define MALI_PROD_ID_T860          0x0860u  /* Midgard v5 */
#define MALI_PROD_ID_T880          0x0880u  /* Midgard v5 (TFRX — Meizu PRO 7 & MX6!) */
#define MALI_PROD_ID_NEW_FORMAT    0x1000u  /* Bifrost/Valhall start (>= 0x1000) */
#define MALI_PROD_ID_G52           0x7212u  /* Bifrost v7 (Infinix MT6768 — NOT Midgard!) */

static inline uint16_t
meizu_mali_gpu_prod_id(uint32_t gpu_id)
{
	return (uint16_t)(gpu_id >> 16);
}

static inline uint16_t
meizu_mali_gpu_revision(uint32_t gpu_id)
{
	return (uint16_t)(gpu_id & 0xFFFFu);
}

static inline bool
meizu_mali_is_midgard_v5(uint32_t gpu_id)
{
	uint16_t prod = meizu_mali_gpu_prod_id(gpu_id);
	return prod == MALI_PROD_ID_T880 ||
	       prod == MALI_PROD_ID_T860 ||
	       prod == MALI_PROD_ID_T830 ||
	       prod == MALI_PROD_ID_T820 ||
	       prod == MALI_PROD_ID_T760;
}

static inline bool
meizu_mali_is_bifrost_or_newer(uint32_t gpu_id)
{
	uint16_t prod = meizu_mali_gpu_prod_id(gpu_id);
	return prod != 0x6956u && prod >= MALI_PROD_ID_NEW_FORMAT;
}

/* GPU Control registers */
#define MALI_GPU_ID                0x000u
#define MALI_L2_FEATURES           0x004u
#define MALI_CORE_FEATURES         0x008u
#define MALI_TILER_FEATURES        0x00Cu
#define MALI_MEM_FEATURES          0x010u
#define MALI_MMU_FEATURES          0x014u
#define MALI_AS_PRESENT            0x018u
#define MALI_JS_PRESENT            0x01Cu
#define MALI_GPU_INT_RAWSTAT       0x020u
#define MALI_GPU_INT_CLEAR         0x024u
#define MALI_GPU_INT_MASK          0x028u
#define MALI_GPU_INT_STAT          0x02Cu
#define MALI_GPU_CMD               0x030u
#define MALI_GPU_STATUS            0x034u
#define MALI_GPU_FAULTSTATUS       0x03Cu
#define MALI_GPU_FAULTADDRESS_LO   0x040u
#define MALI_GPU_FAULTADDRESS_HI   0x044u
#define MALI_THREAD_MAX_THREADS    0x0A0u
#define MALI_THREAD_MAX_WORKGROUP  0x0A4u
#define MALI_THREAD_MAX_BARRIER    0x0A8u
#define MALI_THREAD_FEATURES       0x0ACu
#define MALI_TEXTURE_FEATURES_0    0x0B0u
#define MALI_JS_FEATURES_0         0x0C0u
#define MALI_SHADER_PRESENT_LO     0x100u
#define MALI_SHADER_PRESENT_HI     0x104u
#define MALI_TILER_PRESENT_LO      0x110u
#define MALI_TILER_PRESENT_HI      0x114u
#define MALI_L2_PRESENT_LO         0x120u
#define MALI_L2_PRESENT_HI         0x124u
#define MALI_SHADER_READY_LO       0x140u
#define MALI_TILER_READY_LO        0x150u
#define MALI_L2_READY_LO           0x160u
#define MALI_SHADER_PWRON_LO       0x180u
#define MALI_TILER_PWRON_LO        0x190u
#define MALI_L2_PWRON_LO           0x1A0u
#define MALI_SHADER_PWROFF_LO      0x1C0u
#define MALI_TILER_PWROFF_LO       0x1D0u
#define MALI_L2_PWROFF_LO          0x1E0u
#define MALI_COHERENCY_FEATURES    0x300u
#define MALI_COHERENCY_ENABLE      0x304u
#define MALI_THREAD_TLS_ALLOC      0x310u   /* Bifrost+; reads 0 on Midgard */
#define MALI_STACK_PRESENT_LO      0xE00u   /* Bifrost+; reads 0 on Midgard */
#define MALI_GPU_JM_CONFIG         0xF00u

/* GPU_CMD commands */
#define MALI_GPU_CMD_SOFT_RESET         0x01u
#define MALI_GPU_CMD_HARD_RESET         0x02u
#define MALI_GPU_CMD_CLEAN_INV_CACHES   0x08u

/* GPU_INT bits */
#define MALI_GPU_IRQ_FAULT              (1u << 0)
#define MALI_GPU_IRQ_MULTIPLE_FAULT     (1u << 7)
#define MALI_GPU_IRQ_RESET_COMPLETED    (1u << 8)
#define MALI_GPU_IRQ_POWER_CHANGED      (1u << 9)
#define MALI_GPU_IRQ_POWER_CHANGED_ALL  (1u << 10)
#define MALI_GPU_IRQ_CLEAN_CACHES_DONE  (1u << 17)

/* Coherency & T880 r2p0+ quirk */
#define MALI_COHERENCY_NONE             31u
#define MALI_JM_THROTTLE_LIMIT_SHIFT    3u
#define MALI_JM_MAX_JOB_THROTTLE_LIMIT  0x3Fu

/* Job Manager registers (JS0=fragment, JS1=vertex/tiler, JS2=compute) */
#define MALI_JOB_INT_RAWSTAT       0x1000u
#define MALI_JOB_INT_CLEAR         0x1004u
#define MALI_JOB_INT_MASK          0x1008u
#define MALI_JOB_INT_STAT          0x100Cu
#define MALI_JOB_INT_JS_STATE      0x1010u

#define MALI_JS_COUNT              3u
#define MALI_JS_SLOT_FRAGMENT      0u
#define MALI_JS_SLOT_VERTEX_TILER  1u
#define MALI_JS_SLOT_COMPUTE       2u
#define MALI_JS_BASE(n)            (0x1800u + ((uint32_t)(n) * 0x80u))

#define MALI_JS_HEAD_LO            0x00u
#define MALI_JS_HEAD_HI            0x04u
#define MALI_JS_TAIL_LO            0x08u
#define MALI_JS_TAIL_HI            0x0Cu
#define MALI_JS_AFFINITY_LO        0x10u
#define MALI_JS_AFFINITY_HI        0x14u
#define MALI_JS_CONFIG             0x18u
#define MALI_JS_COMMAND            0x20u
#define MALI_JS_STATUS             0x24u
#define MALI_JS_HEAD_NEXT_LO       0x40u
#define MALI_JS_HEAD_NEXT_HI       0x44u
#define MALI_JS_AFFINITY_NEXT_LO   0x50u
#define MALI_JS_AFFINITY_NEXT_HI   0x54u
#define MALI_JS_CONFIG_NEXT        0x58u
#define MALI_JS_COMMAND_NEXT       0x60u

#define MALI_JS_CMD_NOP            0x00u
#define MALI_JS_CMD_START          0x01u
#define MALI_JS_CMD_SOFT_STOP      0x02u
#define MALI_JS_CMD_HARD_STOP      0x03u

/* JS_CONFIG_NEXT bits (verified from mali_midg_regmap.h & mali_kbase_jm_hw.c) */
#define MALI_JS_CFG_AS(as)                  ((uint32_t)(as) & 0xFu)
#define MALI_JS_CFG_START_FLUSH_CLEAN_INV   (3u << 8)
#define MALI_JS_CFG_JOB_CHAIN_FLAG          (1u << 11)
#define MALI_JS_CFG_END_FLUSH_CLEAN_INV     (3u << 12)
#define MALI_JS_CFG_THREAD_PRI(n)           (((uint32_t)(n) & 0xFu) << 16)

#define MALI_JS_CFG_DEFAULT(as) \
	(MALI_JS_CFG_AS(as) | MALI_JS_CFG_START_FLUSH_CLEAN_INV | \
	 MALI_JS_CFG_END_FLUSH_CLEAN_INV | MALI_JS_CFG_THREAD_PRI(8u))

/* JS_STATUS exception codes */
#define MALI_JS_STATUS_NOT_STARTED          0x00u
#define MALI_JS_STATUS_DONE                 0x01u
#define MALI_JS_STATUS_INTERRUPTED          0x02u
#define MALI_JS_STATUS_STOPPED              0x03u
#define MALI_JS_STATUS_TERMINATED           0x04u
#define MALI_JS_STATUS_ACTIVE               0x08u
#define MALI_JS_STATUS_JOB_CONFIG_FAULT     0x40u
#define MALI_JS_STATUS_JOB_POWER_FAULT      0x41u
#define MALI_JS_STATUS_JOB_READ_FAULT       0x42u
#define MALI_JS_STATUS_JOB_WRITE_FAULT      0x43u
#define MALI_JS_STATUS_JOB_AFFINITY_FAULT   0x44u
#define MALI_JS_STATUS_JOB_BUS_FAULT        0x48u
#define MALI_JS_STATUS_DATA_INVALID_FAULT   0x58u
#define MALI_JS_STATUS_TILE_RANGE_FAULT     0x59u
#define MALI_JS_STATUS_OUT_OF_MEMORY        0x60u

/* MMU & Address Space registers */
#define MALI_MMU_INT_RAWSTAT       0x2000u
#define MALI_MMU_INT_CLEAR         0x2004u
#define MALI_MMU_INT_MASK          0x2008u
#define MALI_MMU_INT_STAT          0x200Cu

#define MALI_AS_BASE(as)           (0x2400u + ((uint32_t)(as) * 0x40u))
#define MALI_AS_TRANSTAB_LO        0x00u
#define MALI_AS_TRANSTAB_HI        0x04u
#define MALI_AS_MEMATTR_LO         0x08u
#define MALI_AS_MEMATTR_HI         0x0Cu
#define MALI_AS_LOCKADDR_LO        0x10u
#define MALI_AS_LOCKADDR_HI        0x14u
#define MALI_AS_COMMAND            0x18u
#define MALI_AS_FAULTSTATUS        0x1Cu
#define MALI_AS_FAULTADDRESS_LO    0x20u
#define MALI_AS_FAULTADDRESS_HI    0x24u
#define MALI_AS_STATUS             0x28u
/* Guard: AS_TRANSCFG (0x30/0x34) is Bifrost+ ONLY! NEVER write on Midgard! */
#define MALI_AS_TRANSCFG_LO_BIFROST_ONLY  0x30u
#define MALI_AS_TRANSCFG_HI_BIFROST_ONLY  0x34u

#define MALI_AS_STATUS_ACTIVE      (1u << 0)

#define MALI_AS_CMD_NOP            0x00u
#define MALI_AS_CMD_UPDATE         0x01u
#define MALI_AS_CMD_LOCK           0x02u
#define MALI_AS_CMD_UNLOCK         0x03u
#define MALI_AS_CMD_FLUSH_PT       0x04u
#define MALI_AS_CMD_FLUSH_MEM      0x05u

/* =========================================================================
 * 4. Midgard v5 ARM_MALI_LPAE 4-Level MMU Encoding
 *    (Verified from mali_kbase_mmu_mode_lpae.c & mali_midg_regmap.h)
 * ========================================================================= */

#define MALI_LPAE_PAGE_SHIFT       12u
#define MALI_LPAE_PAGE_SIZE        4096ULL
#define MALI_LPAE_PAGE_MASK        0x0000FFFFFFFFF000ULL
#define MALI_LPAE_LEVELS           4u
#define MALI_LPAE_ENTRIES_PER_LVL  512u
#define MALI_LPAE_VA_BITS          48u
#define MALI_LPAE_VA_MASK          ((1ULL << MALI_LPAE_VA_BITS) - 1ULL)

/* Entry types (bits [1:0]) — CRITICAL difference vs Bifrost AArch64!
 * On Midgard ARM_MALI_LPAE:
 *   - Intermediate L0/L1/L2 table entry: 0b11 (ENTRY_IS_PTE)
 *   - Leaf 4 KB L3 translation entry:    0b01 (ENTRY_IS_ATE)  [NOT 0b11!]
 *   - Invalid entry:                     0b10 (ENTRY_IS_INVAL) or 0b00
 */
#define MALI_LPAE_ENTRY_TYPE_MASK  3ULL
#define MALI_LPAE_ENTRY_IS_ATE     1ULL
#define MALI_LPAE_ENTRY_IS_INVAL   2ULL
#define MALI_LPAE_ENTRY_IS_PTE     3ULL

/* Leaf PTE attribute/permission flags — CRITICAL difference vs AArch64!
 * On Midgard ARM_MALI_LPAE, RD (bit 6) and WR (bit 7) are independent bits.
 */
#define MALI_LPAE_ATTR_IDX_SHIFT   2u
#define MALI_LPAE_ATTR_IDX_MASK    (7ULL << 2)
#define MALI_LPAE_RD_BIT           (1ULL << 6)
#define MALI_LPAE_WR_BIT           (1ULL << 7)
#define MALI_LPAE_RW_BITS          (MALI_LPAE_RD_BIT | MALI_LPAE_WR_BIT)
#define MALI_LPAE_SH_NONE          (0ULL << 8)
#define MALI_LPAE_SH_BOTH          (2ULL << 8)   /* inner + outer shareable */
#define MALI_LPAE_SH_INNER         (3ULL << 8)   /* inner shareable */
#define MALI_LPAE_ACCESS_BIT       (1ULL << 10)
#define MALI_LPAE_NX_BIT           (1ULL << 54)

/* AS_TRANSTAB_LPAE flags (bits [4:0]) */
#define MALI_TRANSTAB_LPAE_ADDR_MASK         0xFFFFFFFFFFFFF000ULL
#define MALI_TRANSTAB_LPAE_ADRMODE_UNMAPPED  0ULL
#define MALI_TRANSTAB_LPAE_ADRMODE_IDENTITY  2ULL
#define MALI_TRANSTAB_LPAE_ADRMODE_TABLE     3ULL
#define MALI_TRANSTAB_LPAE_READ_INNER        (1ULL << 2)
#define MALI_TRANSTAB_LPAE_SHARE_OUTER       (1ULL << 4)

/* AS_MEMATTR_LPAE byte encodings (mali_midg_regmap.h:478-486) */
#define MALI_MEMATTR_LPAE_IMPL_DEF           0x48ULL  /* idx 0: normal GPU impl-def */
#define MALI_MEMATTR_LPAE_FORCE_CACHE_ALL    0x4FULL  /* idx 1: force all cached */
#define MALI_MEMATTR_LPAE_WRITE_ALLOC        0x4DULL  /* idx 2: inner write-alloc */
#define MALI_MEMATTR_LPAE_OUTER_IMPL_DEF     0x88ULL  /* idx 3: outer impl-def */
#define MALI_MEMATTR_LPAE_OUTER_WA           0x8DULL  /* idx 4: outer write-alloc */
#define MALI_MEMATTR_LPAE_UNCACHED           0x44ULL  /* idx 5: normal non-cacheable */

#define MALI_MEMATTR_IDX_NORMAL              0u
#define MALI_MEMATTR_IDX_CACHE_ALL           1u
#define MALI_MEMATTR_IDX_WRITE_ALLOC         2u
#define MALI_MEMATTR_IDX_OUTER_NORMAL        3u
#define MALI_MEMATTR_IDX_OUTER_WA            4u
#define MALI_MEMATTR_IDX_UNCACHED            5u

static inline uint64_t
meizu_mali_lpae_memattr_default(void)
{
	return (MALI_MEMATTR_LPAE_IMPL_DEF        << (MALI_MEMATTR_IDX_NORMAL       * 8u)) |
	       (MALI_MEMATTR_LPAE_FORCE_CACHE_ALL << (MALI_MEMATTR_IDX_CACHE_ALL    * 8u)) |
	       (MALI_MEMATTR_LPAE_WRITE_ALLOC     << (MALI_MEMATTR_IDX_WRITE_ALLOC  * 8u)) |
	       (MALI_MEMATTR_LPAE_OUTER_IMPL_DEF  << (MALI_MEMATTR_IDX_OUTER_NORMAL * 8u)) |
	       (MALI_MEMATTR_LPAE_OUTER_WA        << (MALI_MEMATTR_IDX_OUTER_WA     * 8u)) |
	       (MALI_MEMATTR_LPAE_UNCACHED        << (MALI_MEMATTR_IDX_UNCACHED     * 8u));
}

static inline uint64_t
meizu_mali_lpae_transtab_table(uint64_t pgd_pa, bool share_outer)
{
	uint64_t v = (pgd_pa & MALI_TRANSTAB_LPAE_ADDR_MASK) |
	             MALI_TRANSTAB_LPAE_ADRMODE_TABLE |
	             MALI_TRANSTAB_LPAE_READ_INNER;
	if (share_outer) {
		v |= MALI_TRANSTAB_LPAE_SHARE_OUTER;
	}
	return v;
}

static inline uint64_t
meizu_mali_lpae_transtab_identity(void)
{
	return MALI_TRANSTAB_LPAE_ADRMODE_IDENTITY;
}

static inline uint64_t
meizu_mali_lpae_transtab_unmapped(void)
{
	return MALI_TRANSTAB_LPAE_ADRMODE_UNMAPPED;
}

/* Mapping flags passed to map_page */
#define MEIZU_MAP_F_READ       (1u << 0)
#define MEIZU_MAP_F_WRITE      (1u << 1)
#define MEIZU_MAP_F_EXEC       (1u << 2)
#define MEIZU_MAP_F_UNCACHED   (1u << 3)
#define MEIZU_MAP_F_WRITE_ALLOC (1u << 4)
#define MEIZU_MAP_F_SHARE_BOTH (1u << 5)

static inline uint64_t
meizu_mali_lpae_encode_table(uint64_t next_table_pa)
{
	return (next_table_pa & MALI_LPAE_PAGE_MASK) | MALI_LPAE_ENTRY_IS_PTE;
}

static inline uint64_t
meizu_mali_lpae_encode_leaf(uint64_t phys_addr, uint32_t map_flags)
{
	uint64_t attr_idx = MALI_MEMATTR_IDX_NORMAL;
	uint64_t pte = (phys_addr & MALI_LPAE_PAGE_MASK) |
	               MALI_LPAE_ENTRY_IS_ATE |
	               MALI_LPAE_ACCESS_BIT;

	if ((map_flags & MEIZU_MAP_F_UNCACHED) != 0u) {
		attr_idx = MALI_MEMATTR_IDX_UNCACHED;
	} else if ((map_flags & MEIZU_MAP_F_WRITE_ALLOC) != 0u) {
		attr_idx = MALI_MEMATTR_IDX_WRITE_ALLOC;
	}
	pte |= (attr_idx & 7ULL) << MALI_LPAE_ATTR_IDX_SHIFT;

	if ((map_flags & MEIZU_MAP_F_READ) != 0u) {
		pte |= MALI_LPAE_RD_BIT;
	}
	if ((map_flags & MEIZU_MAP_F_WRITE) != 0u) {
		pte |= MALI_LPAE_WR_BIT;
	}
	if ((map_flags & MEIZU_MAP_F_EXEC) == 0u) {
		pte |= MALI_LPAE_NX_BIT;
	}
	if ((map_flags & MEIZU_MAP_F_SHARE_BOTH) != 0u) {
		pte |= MALI_LPAE_SH_BOTH;
	} else {
		pte |= MALI_LPAE_SH_INNER;
	}
	return pte;
}

static inline uint32_t
meizu_mali_lpae_level_index(uint64_t iova, uint32_t level)
{
	/* level 0: bits 47..39, level 1: 38..30, level 2: 29..21, level 3: 20..12 */
	uint32_t shift = 39u - (level * 9u);
	return (uint32_t)((iova >> shift) & 0x1FFu);
}

/* Encode AS_LOCKADDR for [iova, iova + size).
 * Mali Midgard TRM: bits [5:0] = region_width - 1, where region size = 2^region_width
 * and minimum lock region is 32 KB (region_width = 15, field = 14).
 */
static inline uint64_t
meizu_mali_encode_lockaddr(uint64_t iova, uint64_t size)
{
	uint32_t width = 15u; /* 32 KB minimum */
	uint64_t region_size;
	uint64_t aligned_base;

	if (size == 0ULL) {
		size = MALI_LPAE_PAGE_SIZE;
	}
	while (width < 48u) {
		region_size = 1ULL << width;
		aligned_base = iova & ~(region_size - 1ULL);
		if (aligned_base + region_size >= iova + size &&
		    aligned_base + region_size > aligned_base) {
			break;
		}
		width++;
	}
	if (width >= 48u) {
		return (47ULL); /* full 48-bit address space */
	}
	region_size = 1ULL << width;
	aligned_base = iova & ~(region_size - 1ULL);
	return (aligned_base & MALI_LPAE_PAGE_MASK) | (uint64_t)(width - 1u);
}

/* =========================================================================
 * 5. Platform Callbacks & Hardware Context
 * ========================================================================= */

typedef enum {
	MEIZU_MMIO_TOPCKGEN = 0,
	MEIZU_MMIO_INFRACFG = 1,
	MEIZU_MMIO_SPM      = 2,
	MEIZU_MMIO_MFGCFG   = 3,
	MEIZU_MMIO_MALI     = 4
} meizu_mali_mmio_region_t;

typedef struct {
	void *ctx;
	uint32_t (*rd32)(void *ctx, meizu_mali_mmio_region_t reg, uint32_t off);
	void (*wr32)(void *ctx, meizu_mali_mmio_region_t reg, uint32_t off, uint32_t val);
	void (*delay_us)(void *ctx, uint32_t us);
	/* 4 KB zeroed page allocator & physical/virtual translation for LPAE tables */
	uint64_t *(*alloc_pt_page)(void *ctx, uint64_t *out_phys);
	void (*free_pt_page)(void *ctx, uint64_t *va, uint64_t phys);
	uint64_t *(*phys_to_virt)(void *ctx, uint64_t phys);
	void (*flush_dcache)(void *ctx, void *va, size_t len);
} meizu_mali_ops_t;

typedef struct {
	uint32_t raw_status;
	uint32_t exception_code;   /* bits [5:3]: 0=translation,1=perm,2=bus,3=AF,4=addr_size,5=memattr */
	uint32_t access_type;      /* bits [9:8]: 0=atomic,1=exec,2=read,3=write */
	uint32_t source_id;        /* bits [31:16] */
	uint64_t fault_addr;
} meizu_mali_as_fault_t;

typedef struct {
	uint32_t gpu_rawstat;
	uint32_t mmu_rawstat;
	uint32_t job_rawstat;
	uint32_t js_status[MALI_JS_COUNT];
	meizu_mali_as_fault_t as0_fault;
} meizu_mali_irq_snapshot_t;

typedef struct {
	uint64_t entries[MALI_LPAE_LEVELS];
	uint32_t levels_walked;
	bool mapped;
	uint64_t phys_addr;
	uint64_t leaf_flags;
} meizu_mali_pt_walk_t;

typedef struct {
	meizu_mali_boot_config_t boot;
	meizu_mali_soc_desc_t soc;
	meizu_mali_ops_t ops;

	uint32_t reached_step;      /* 0..6 (matching upstream kern.redwood.mali) */
	uint32_t gpu_id;
	uint64_t shader_present;
	uint64_t tiler_present;
	uint64_t l2_present;
	uint32_t shader_mask;

	uint64_t *pgd_va;           /* L0 root table (4 KB, 512 entries) */
	uint64_t pgd_phys;
	uint64_t active_transtab;
	uint64_t active_memattr;
	uint32_t pt_pages_allocated;

	bool powered_up;
	bool ready;

	uint64_t next_iova;
	uint64_t submit_seq;
	uint64_t completed_seq;
	uint32_t fault_count;
	uint32_t reset_recoveries;
	meizu_mali_irq_snapshot_t last_fault;
} meizu_mali_dev_t;

/* Default GPU VA window inside 48-bit Midgard LPAE space (leave low 16 MB unmapped) */
#define MEIZU_MALI_IOVA_START      0x0000000001000000ULL
#define MEIZU_MALI_IOVA_END        (1ULL << 40) /* 1 TB window within 48-bit LPAE */
#define MEIZU_MALI_GUARD_ALIGN     0x10000ULL   /* 64 KB guard spacing like redwood_mali.c */

/* =========================================================================
 * 6. Internal MMIO & Polling Helpers (Gate-Checked!)
 * ========================================================================= */

static inline uint32_t
meizu_mali_rd32(const meizu_mali_dev_t *dev, meizu_mali_mmio_region_t reg, uint32_t off)
{
	return dev->ops.rd32(dev->ops.ctx, reg, off);
}

static inline meizu_mali_err_t
meizu_mali_wr32(const meizu_mali_dev_t *dev, meizu_mali_mmio_region_t reg, uint32_t off, uint32_t val)
{
	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}
	/* Midgard guard: refuse any write to Bifrost-only AS_TRANSCFG registers */
	if (reg == MEIZU_MMIO_MALI && off >= 0x2400u && off < 0x2800u) {
		uint32_t as_off = (off - 0x2400u) & 0x3Fu;
		if (as_off == MALI_AS_TRANSCFG_LO_BIFROST_ONLY ||
		    as_off == MALI_AS_TRANSCFG_HI_BIFROST_ONLY) {
			return MEIZU_MALI_ERR_UNSUPPORTED_GPU;
		}
	}
	dev->ops.wr32(dev->ops.ctx, reg, off, val);
	return MEIZU_MALI_OK;
}

static inline bool
meizu_mali_wait_mask(const meizu_mali_dev_t *dev, meizu_mali_mmio_region_t reg,
                     uint32_t off, uint32_t mask, uint32_t want, uint32_t timeout_us)
{
	uint32_t elapsed = 0u;
	uint32_t step = 10u;

	for (;;) {
		if ((meizu_mali_rd32(dev, reg, off) & mask) == want) {
			return true;
		}
		if (elapsed >= timeout_us) {
			return false;
		}
		if (dev->ops.delay_us != NULL) {
			dev->ops.delay_us(dev->ops.ctx, step);
		}
		elapsed += step;
	}
}

/* =========================================================================
 * 7. Initialization & MediaTek SCPSYS / MFG Power-Domain Sequences
 * ========================================================================= */

static inline meizu_mali_err_t
meizu_mali_dev_init(meizu_mali_dev_t *dev,
                    const meizu_mali_boot_config_t *boot,
                    meizu_mali_soc_t soc,
                    const meizu_mali_ops_t *ops)
{
	size_t i;
	if (dev == NULL || boot == NULL || ops == NULL ||
	    ops->rd32 == NULL || ops->wr32 == NULL) {
		return MEIZU_MALI_ERR_INVAL;
	}
	for (i = 0; i < sizeof(*dev); i++) {
		((uint8_t *)dev)[i] = 0;
	}
	dev->boot = *boot;
	if (soc == MEIZU_MALI_SOC_AUTO) {
		soc = (boot->soc == MEIZU_MALI_SOC_MT6797) ? MEIZU_MALI_SOC_MT6797 : MEIZU_MALI_SOC_MT6757;
	}
	dev->soc = meizu_mali_get_soc_desc(soc);
	dev->ops = *ops;
	dev->next_iova = MEIZU_MALI_IOVA_START;
	return MEIZU_MALI_OK;
}

static inline meizu_mali_err_t
meizu_mali_bus_prot_set(meizu_mali_dev_t *dev, bool enable)
{
	uint32_t mask = dev->soc.bus_prot_mask;
	uint32_t val;
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}
	val = meizu_mali_rd32(dev, MEIZU_MMIO_INFRACFG, MTK_INFRA_TOPAXI_PROTECTEN);
	if (enable) {
		val |= mask;
	} else {
		val &= ~mask;
	}
	err = meizu_mali_wr32(dev, MEIZU_MMIO_INFRACFG, MTK_INFRA_TOPAXI_PROTECTEN, val);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_INFRACFG, MTK_INFRA_TOPAXI_PROTECTSTA1,
	                          mask, enable ? mask : 0u, 20000u)) {
		return MEIZU_MALI_ERR_BUS_PROT;
	}
	return MEIZU_MALI_OK;
}

static inline meizu_mali_err_t
meizu_mali_domain_power_on(meizu_mali_dev_t *dev, const meizu_mali_pwr_domain_t *dom)
{
	uint32_t con = dom->pwr_con_off;
	uint32_t sta = dom->sta_mask;
	uint32_t v;
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}

	/* Enable SPM register control (verified in both clk-mt6757-pg.c & clk-mt6797-pg.c) */
	err = meizu_mali_wr32(dev, MEIZU_MMIO_SPM, MTK_SPM_POWERON_CONFIG_EN, MTK_SPM_POWERON_KEY);
	if (err != MEIZU_MALI_OK) {
		return err;
	}

	/* Step 1: PWR_ON = 1, PWR_ON_2ND = 1 */
	v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) | MTK_PWR_ON;
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
	v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) | MTK_PWR_ON_2ND;
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);

	/* Step 2: Wait PWR_STATUS & PWR_STATUS_2ND */
	if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_SPM, MTK_SPM_PWR_STATUS, sta, sta, 20000u) ||
	    !meizu_mali_wait_mask(dev, MEIZU_MMIO_SPM, MTK_SPM_PWR_STATUS_2ND, sta, sta, 20000u)) {
		return MEIZU_MALI_ERR_PWR_DOMAIN;
	}

	/* Step 3: Release clock-disable, isolation, reset in exact vendor order */
	if ((dom->flags & MEIZU_DOM_F_RST_BEFORE_ISO) != 0u) {
		/* MT6797 MFG_CORE0..3: RST_B=1 -> ISO=0 -> CLK_DIS=0 */
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) | MTK_PWR_RST_B;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) & ~MTK_PWR_ISO;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) & ~MTK_PWR_CLK_DIS;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
	} else {
		/* MT6757 all MFG domains & MT6797 MFG_ASYNC/MFG: CLK_DIS=0 -> ISO=0 -> RST_B=1 */
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) & ~MTK_PWR_CLK_DIS;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) & ~MTK_PWR_ISO;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) | MTK_PWR_RST_B;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
	}

	/* Step 4: Wake SRAM & poll SRAM_PDN_ACK == 0 */
	if ((dom->flags & MEIZU_DOM_F_HAS_SRAM) != 0u) {
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, dom->sram_pdn_reg) & ~dom->sram_pdn_mask;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, dom->sram_pdn_reg, v);
		if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_SPM, dom->sram_ack_reg,
		                          dom->sram_ack_mask, 0u, 20000u)) {
			return MEIZU_MALI_ERR_PWR_DOMAIN;
		}
	}

	/* Step 5: Release bus protect immediately after MFG on MT6757 */
	if ((dom->flags & MEIZU_DOM_F_RELEASE_BUS_PROT) != 0u) {
		err = meizu_mali_bus_prot_set(dev, false);
		if (err != MEIZU_MALI_OK) {
			return err;
		}
	}
	return MEIZU_MALI_OK;
}

static inline meizu_mali_err_t
meizu_mali_domain_power_off(meizu_mali_dev_t *dev, const meizu_mali_pwr_domain_t *dom)
{
	uint32_t con = dom->pwr_con_off;
	uint32_t sta = dom->sta_mask;
	uint32_t v;
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}

	err = meizu_mali_wr32(dev, MEIZU_MMIO_SPM, MTK_SPM_POWERON_CONFIG_EN, MTK_SPM_POWERON_KEY);
	if (err != MEIZU_MALI_OK) {
		return err;
	}

	/* Set bus protect before tearing down MFG on MT6757 */
	if ((dom->flags & MEIZU_DOM_F_RELEASE_BUS_PROT) != 0u) {
		err = meizu_mali_bus_prot_set(dev, true);
		if (err != MEIZU_MALI_OK) {
			return err;
		}
	}

	/* Power down SRAM first */
	if ((dom->flags & MEIZU_DOM_F_HAS_SRAM) != 0u) {
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, dom->sram_pdn_reg) | dom->sram_pdn_mask;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, dom->sram_pdn_reg, v);
		if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_SPM, dom->sram_ack_reg,
		                          dom->sram_ack_mask, dom->sram_ack_mask, 20000u)) {
			return MEIZU_MALI_ERR_PWR_DOMAIN;
		}
	}

	if ((dom->flags & MEIZU_DOM_F_RST_BEFORE_ISO) != 0u) {
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) | MTK_PWR_CLK_DIS;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) | MTK_PWR_ISO;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
	} else {
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) | MTK_PWR_ISO;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
		v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) | MTK_PWR_CLK_DIS;
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
	}
	v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) & ~MTK_PWR_RST_B;
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
	v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) & ~MTK_PWR_ON;
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);
	v = meizu_mali_rd32(dev, MEIZU_MMIO_SPM, con) & ~MTK_PWR_ON_2ND;
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_SPM, con, v);

	if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_SPM, MTK_SPM_PWR_STATUS, sta, 0u, 20000u) ||
	    !meizu_mali_wait_mask(dev, MEIZU_MMIO_SPM, MTK_SPM_PWR_STATUS_2ND, sta, 0u, 20000u)) {
		return MEIZU_MALI_ERR_PWR_DOMAIN;
	}
	return MEIZU_MALI_OK;
}

static inline meizu_mali_err_t
meizu_mali_mfg_power_on(meizu_mali_dev_t *dev)
{
	uint32_t i;
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}

	/* Step 1: Select always-on syspll_d3 on TOP_MUX_MFG & ungate */
	err = meizu_mali_wr32(dev, MEIZU_MMIO_TOPCKGEN, MTK_CLK_CFG_1_CLR,
	                      MTK_TOP_MUX_MFG_MASK | MTK_TOP_MUX_MFG_PDN);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	err = meizu_mali_wr32(dev, MEIZU_MMIO_TOPCKGEN, MTK_CLK_CFG_1_SET,
	                      (dev->soc.mfg_sel_syspll_d3 << MTK_TOP_MUX_MFG_SHIFT) & MTK_TOP_MUX_MFG_MASK);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	err = meizu_mali_wr32(dev, MEIZU_MMIO_TOPCKGEN, MTK_CLK_CFG_UPDATE, MTK_TOP_MUX_MFG_UPD_BIT);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	dev->reached_step = 1u;

	/* Step 2: Power up SPM MTCMOS domains in vendor order */
	for (i = 0u; i < dev->soc.domain_count; i++) {
		err = meizu_mali_domain_power_on(dev, &dev->soc.domains[i]);
		if (err != MEIZU_MALI_OK) {
			return err;
		}
	}
	dev->reached_step = 2u;

	/* Step 3: Ungate BG3D inside MFGCFG (0x13000000) */
	err = meizu_mali_wr32(dev, MEIZU_MMIO_MFGCFG, MTK_MFG_CG_CLR, MTK_MFG_CG_BG3D);
	if (err != MEIZU_MALI_OK) {
		return err;
	}

	/* On MT6797, vendor mtk_config_platform.c releases MFG_PROT_MASK after BG3D + 100 us */
	if (dev->soc.release_bus_prot_after_bg3d) {
		if (dev->ops.delay_us != NULL) {
			dev->ops.delay_us(dev->ops.ctx, 100u);
		}
		err = meizu_mali_bus_prot_set(dev, false);
		if (err != MEIZU_MALI_OK) {
			return err;
		}
	}
	dev->reached_step = 3u;
	dev->powered_up = true;
	return MEIZU_MALI_OK;
}

static inline meizu_mali_err_t
meizu_mali_mfg_power_off(meizu_mali_dev_t *dev)
{
	uint32_t i;
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}
	if (dev->soc.release_bus_prot_after_bg3d) {
		err = meizu_mali_bus_prot_set(dev, true);
		if (err != MEIZU_MALI_OK) {
			return err;
		}
	}
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MFGCFG, MTK_MFG_CG_SET, MTK_MFG_CG_BG3D);

	for (i = dev->soc.domain_count; i > 0u; i--) {
		err = meizu_mali_domain_power_off(dev, &dev->soc.domains[i - 1u]);
		if (err != MEIZU_MALI_OK) {
			return err;
		}
	}
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_TOPCKGEN, MTK_CLK_CFG_1_SET, MTK_TOP_MUX_MFG_PDN);
	dev->powered_up = false;
	return MEIZU_MALI_OK;
}

/* =========================================================================
 * 8. GPU Soft-Reset, Midgard Quirks & Core Power-On (L2 -> Shader -> Tiler)
 * ========================================================================= */

static inline meizu_mali_err_t
meizu_mali_gpu_reset_and_power_cores(meizu_mali_dev_t *dev)
{
	uint32_t l2_lo, sh_lo, ti_lo;
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}

	dev->gpu_id = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_GPU_ID);
	if (meizu_mali_is_bifrost_or_newer(dev->gpu_id) || !meizu_mali_is_midgard_v5(dev->gpu_id)) {
		return MEIZU_MALI_ERR_UNSUPPORTED_GPU;
	}

	dev->shader_present = (uint64_t)meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_SHADER_PRESENT_LO) |
	                      ((uint64_t)meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_SHADER_PRESENT_HI) << 32);
	dev->tiler_present  = (uint64_t)meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_TILER_PRESENT_LO) |
	                      ((uint64_t)meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_TILER_PRESENT_HI) << 32);
	dev->l2_present     = (uint64_t)meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_L2_PRESENT_LO) |
	                      ((uint64_t)meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_L2_PRESENT_HI) << 32);

	sh_lo = (uint32_t)dev->shader_present;
	ti_lo = (uint32_t)dev->tiler_present;
	l2_lo = (uint32_t)dev->l2_present;
	dev->shader_mask = sh_lo;

	if (sh_lo == 0u || l2_lo == 0u || ti_lo == 0u) {
		return MEIZU_MALI_ERR_CORES;
	}

	/* Soft reset */
	err = meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_GPU_INT_MASK, 0u);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_GPU_INT_CLEAR, 0xFFFFFFFFu);
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_GPU_CMD, MALI_GPU_CMD_SOFT_RESET);
	if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_MALI, MALI_GPU_INT_RAWSTAT,
	                          MALI_GPU_IRQ_RESET_COMPLETED, MALI_GPU_IRQ_RESET_COMPLETED, 100000u)) {
		return MEIZU_MALI_ERR_RESET;
	}
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_GPU_INT_CLEAR, 0xFFFFFFFFu);

	/* Non-coherent MediaTek SoC: explicitly set COHERENCY_NONE (31) */
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_COHERENCY_ENABLE, MALI_COHERENCY_NONE);

	/* Mali-T880 r2p0+ (rev >= 0x2000) hardware erratum (panfrost_gpu.c:157-159) */
	if (meizu_mali_gpu_prod_id(dev->gpu_id) == MALI_PROD_ID_T880 &&
	    meizu_mali_gpu_revision(dev->gpu_id) >= 0x2000u) {
		uint32_t jm_cfg = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_GPU_JM_CONFIG);
		jm_cfg |= (MALI_JM_MAX_JOB_THROTTLE_LIMIT << MALI_JM_THROTTLE_LIMIT_SHIFT);
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_GPU_JM_CONFIG, jm_cfg);
	}

	/* Power up in canonical Midgard order: L2 -> Shader -> Tiler (panfrost_gpu.c:463-480) */
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_L2_PWRON_LO, l2_lo);
	if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_MALI, MALI_L2_READY_LO, l2_lo, l2_lo, 50000u)) {
		return MEIZU_MALI_ERR_CORES;
	}
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_SHADER_PWRON_LO, sh_lo);
	if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_MALI, MALI_SHADER_READY_LO, sh_lo, sh_lo, 50000u)) {
		return MEIZU_MALI_ERR_CORES;
	}
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_TILER_PWRON_LO, ti_lo);
	if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_MALI, MALI_TILER_READY_LO, ti_lo, ti_lo, 50000u)) {
		return MEIZU_MALI_ERR_CORES;
	}

	dev->reached_step = 4u;
	return MEIZU_MALI_OK;
}

/* =========================================================================
 * 9. Midgard ARM_MALI_LPAE 4-Level MMU & AS Command Engine
 * ========================================================================= */

static inline meizu_mali_err_t
meizu_mali_as_cmd(meizu_mali_dev_t *dev, uint32_t as_nr, uint32_t cmd)
{
	uint32_t base = MALI_AS_BASE(as_nr);
	meizu_mali_err_t err;

	err = meizu_mali_wr32(dev, MEIZU_MMIO_MALI, base + MALI_AS_COMMAND, cmd);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	if (!meizu_mali_wait_mask(dev, MEIZU_MMIO_MALI, base + MALI_AS_STATUS,
	                          MALI_AS_STATUS_ACTIVE, 0u, 50000u)) {
		return MEIZU_MALI_ERR_TIMEOUT;
	}
	return MEIZU_MALI_OK;
}

/* Program ASn TRANSTAB + MEMATTR and issue AS_COMMAND_UPDATE.
 * NEVER touches Bifrost-only AS_TRANSCFG!
 */
static inline meizu_mali_err_t
meizu_mali_as_update(meizu_mali_dev_t *dev, uint32_t as_nr, uint64_t transtab, uint64_t memattr)
{
	uint32_t base = MALI_AS_BASE(as_nr);
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}
	err = meizu_mali_wr32(dev, MEIZU_MMIO_MALI, base + MALI_AS_TRANSTAB_LO, (uint32_t)transtab);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, base + MALI_AS_TRANSTAB_HI, (uint32_t)(transtab >> 32));
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, base + MALI_AS_MEMATTR_LO, (uint32_t)memattr);
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, base + MALI_AS_MEMATTR_HI, (uint32_t)(memattr >> 32));
	err = meizu_mali_as_cmd(dev, as_nr, MALI_AS_CMD_UPDATE);
	if (err == MEIZU_MALI_OK && as_nr == 0u) {
		dev->active_transtab = transtab;
		dev->active_memattr = memattr;
	}
	return err;
}

/* Midgard region TLB/cache flush: LOCK -> FLUSH_PT or FLUSH_MEM -> UNLOCK */
static inline meizu_mali_err_t
meizu_mali_as_flush_region(meizu_mali_dev_t *dev, uint32_t as_nr,
                           uint64_t iova, uint64_t size, bool flush_mem)
{
	uint32_t base = MALI_AS_BASE(as_nr);
	uint64_t lockaddr = meizu_mali_encode_lockaddr(iova, size);
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}
	err = meizu_mali_wr32(dev, MEIZU_MMIO_MALI, base + MALI_AS_LOCKADDR_LO, (uint32_t)lockaddr);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, base + MALI_AS_LOCKADDR_HI, (uint32_t)(lockaddr >> 32));

	err = meizu_mali_as_cmd(dev, as_nr, MALI_AS_CMD_LOCK);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	err = meizu_mali_as_cmd(dev, as_nr, flush_mem ? MALI_AS_CMD_FLUSH_MEM : MALI_AS_CMD_FLUSH_PT);
	if (err != MEIZU_MALI_OK) {
		(void)meizu_mali_as_cmd(dev, as_nr, MALI_AS_CMD_UNLOCK);
		return err;
	}
	return meizu_mali_as_cmd(dev, as_nr, MALI_AS_CMD_UNLOCK);
}

static inline meizu_mali_err_t
meizu_mali_lpae_ensure_pgd(meizu_mali_dev_t *dev)
{
	if (dev->pgd_va != NULL) {
		return MEIZU_MALI_OK;
	}
	if (dev->ops.alloc_pt_page == NULL || dev->ops.phys_to_virt == NULL) {
		return MEIZU_MALI_ERR_INVAL;
	}
	dev->pgd_va = dev->ops.alloc_pt_page(dev->ops.ctx, &dev->pgd_phys);
	if (dev->pgd_va == NULL) {
		return MEIZU_MALI_ERR_NOMEM;
	}
	dev->pt_pages_allocated++;
	if (dev->ops.flush_dcache != NULL) {
		dev->ops.flush_dcache(dev->ops.ctx, dev->pgd_va, (size_t)MALI_LPAE_PAGE_SIZE);
	}
	return MEIZU_MALI_OK;
}

static inline uint64_t *
meizu_mali_lpae_next_table(meizu_mali_dev_t *dev, uint64_t *entry, bool allocate)
{
	uint64_t cur = *entry;
	uint64_t next_pa = 0ULL;
	uint64_t *next_va;

	if ((cur & MALI_LPAE_ENTRY_TYPE_MASK) == MALI_LPAE_ENTRY_IS_PTE) {
		return dev->ops.phys_to_virt(dev->ops.ctx, cur & MALI_LPAE_PAGE_MASK);
	}
	if (!allocate) {
		return NULL;
	}
	next_va = dev->ops.alloc_pt_page(dev->ops.ctx, &next_pa);
	if (next_va == NULL) {
		return NULL;
	}
	dev->pt_pages_allocated++;
	if (dev->ops.flush_dcache != NULL) {
		dev->ops.flush_dcache(dev->ops.ctx, next_va, (size_t)MALI_LPAE_PAGE_SIZE);
	}
	*entry = meizu_mali_lpae_encode_table(next_pa);
	if (dev->ops.flush_dcache != NULL) {
		dev->ops.flush_dcache(dev->ops.ctx, entry, sizeof(*entry));
	}
	return next_va;
}

static inline meizu_mali_err_t
meizu_mali_lpae_map_page(meizu_mali_dev_t *dev, uint64_t iova, uint64_t phys, uint32_t map_flags)
{
	uint64_t *table;
	uint32_t lvl;
	meizu_mali_err_t err;

	if ((iova & (MALI_LPAE_PAGE_SIZE - 1ULL)) != 0ULL ||
	    (phys & (MALI_LPAE_PAGE_SIZE - 1ULL)) != 0ULL ||
	    (iova & ~MALI_LPAE_VA_MASK) != 0ULL) {
		return MEIZU_MALI_ERR_INVAL;
	}
	err = meizu_mali_lpae_ensure_pgd(dev);
	if (err != MEIZU_MALI_OK) {
		return err;
	}

	table = dev->pgd_va;
	for (lvl = 0u; lvl < 3u; lvl++) {
		uint32_t idx = meizu_mali_lpae_level_index(iova, lvl);
		table = meizu_mali_lpae_next_table(dev, &table[idx], true);
		if (table == NULL) {
			return MEIZU_MALI_ERR_NOMEM;
		}
	}

	{
		uint32_t l3_idx = meizu_mali_lpae_level_index(iova, 3u);
		table[l3_idx] = meizu_mali_lpae_encode_leaf(phys, map_flags);
		if (dev->ops.flush_dcache != NULL) {
			dev->ops.flush_dcache(dev->ops.ctx, &table[l3_idx], sizeof(uint64_t));
		}
	}
	return MEIZU_MALI_OK;
}

static inline meizu_mali_err_t
meizu_mali_lpae_unmap_range(meizu_mali_dev_t *dev, uint64_t iova, uint64_t size, bool flush_hw)
{
	uint64_t addr;

	if ((iova & (MALI_LPAE_PAGE_SIZE - 1ULL)) != 0ULL ||
	    (size & (MALI_LPAE_PAGE_SIZE - 1ULL)) != 0ULL ||
	    size == 0ULL || (iova & ~MALI_LPAE_VA_MASK) != 0ULL) {
		return MEIZU_MALI_ERR_INVAL;
	}
	if (dev->pgd_va == NULL) {
		return MEIZU_MALI_OK;
	}

	for (addr = iova; addr < iova + size; addr += MALI_LPAE_PAGE_SIZE) {
		uint64_t *table = dev->pgd_va;
		uint32_t lvl;
		for (lvl = 0u; lvl < 3u && table != NULL; lvl++) {
			uint32_t idx = meizu_mali_lpae_level_index(addr, lvl);
			table = meizu_mali_lpae_next_table(dev, &table[idx], false);
		}
		if (table != NULL) {
			uint32_t l3_idx = meizu_mali_lpae_level_index(addr, 3u);
			table[l3_idx] = MALI_LPAE_ENTRY_IS_INVAL;
			if (dev->ops.flush_dcache != NULL) {
				dev->ops.flush_dcache(dev->ops.ctx, &table[l3_idx], sizeof(uint64_t));
			}
		}
	}

	if (flush_hw && meizu_mali_hw_allowed(&dev->boot)) {
		return meizu_mali_as_flush_region(dev, 0u, iova, size, true);
	}
	return MEIZU_MALI_OK;
}

static inline meizu_mali_pt_walk_t
meizu_mali_lpae_walk(const meizu_mali_dev_t *dev, uint64_t iova)
{
	meizu_mali_pt_walk_t w;
	uint64_t *table = dev->pgd_va;
	uint32_t lvl;

	w.entries[0] = 0ULL;
	w.entries[1] = 0ULL;
	w.entries[2] = 0ULL;
	w.entries[3] = 0ULL;
	w.levels_walked = 0u;
	w.mapped = false;
	w.phys_addr = 0ULL;
	w.leaf_flags = 0ULL;

	if (table == NULL || (iova & ~MALI_LPAE_VA_MASK) != 0ULL) {
		return w;
	}

	for (lvl = 0u; lvl < MALI_LPAE_LEVELS; lvl++) {
		uint32_t idx = meizu_mali_lpae_level_index(iova, lvl);
		uint64_t entry = table[idx];
		w.entries[lvl] = entry;
		w.levels_walked = lvl + 1u;
		if (lvl < 3u) {
			if ((entry & MALI_LPAE_ENTRY_TYPE_MASK) != MALI_LPAE_ENTRY_IS_PTE) {
				return w;
			}
			table = dev->ops.phys_to_virt(dev->ops.ctx, entry & MALI_LPAE_PAGE_MASK);
			if (table == NULL) {
				return w;
			}
		} else {
			if ((entry & MALI_LPAE_ENTRY_TYPE_MASK) == MALI_LPAE_ENTRY_IS_ATE) {
				w.mapped = true;
				w.phys_addr = (entry & MALI_LPAE_PAGE_MASK) | (iova & (MALI_LPAE_PAGE_SIZE - 1ULL));
				w.leaf_flags = entry & ~MALI_LPAE_PAGE_MASK;
			}
		}
	}
	return w;
}

static inline meizu_mali_err_t
meizu_mali_as0_enable_lpae(meizu_mali_dev_t *dev)
{
	meizu_mali_err_t err = meizu_mali_lpae_ensure_pgd(dev);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	return meizu_mali_as_update(dev, 0u,
	                            meizu_mali_lpae_transtab_table(dev->pgd_phys, false),
	                            meizu_mali_lpae_memattr_default());
}

static inline meizu_mali_err_t
meizu_mali_as0_enable_identity(meizu_mali_dev_t *dev)
{
	return meizu_mali_as_update(dev, 0u,
	                            meizu_mali_lpae_transtab_identity(),
	                            meizu_mali_lpae_memattr_default());
}

/* =========================================================================
 * 10. GPU/MMU/JOB IRQ & Fault Decoding + Job Manager (JS0/JS1/JS2)
 * ========================================================================= */

static inline meizu_mali_as_fault_t
meizu_mali_decode_as_fault(uint32_t faultstatus, uint32_t addr_lo, uint32_t addr_hi)
{
	meizu_mali_as_fault_t f;
	f.raw_status = faultstatus;
	f.exception_code = (faultstatus >> 3) & 0x7u;
	f.access_type = (faultstatus >> 8) & 0x3u;
	f.source_id = (faultstatus >> 16) & 0xFFFFu;
	f.fault_addr = (uint64_t)addr_lo | ((uint64_t)addr_hi << 32);
	return f;
}

static inline const char *
meizu_mali_as_fault_exception_str(uint32_t code)
{
	switch (code) {
	case 0u: return "TRANSLATION_FAULT";
	case 1u: return "PERMISSION_FAULT";
	case 2u: return "TRANSTAB_BUS_FAULT";
	case 3u: return "ACCESS_FLAG_FAULT";
	case 4u: return "ADDRESS_SIZE_FAULT";
	case 5u: return "MEMORY_ATTRIBUTES_FAULT";
	default: return "UNKNOWN_MMU_FAULT";
	}
}

static inline const char *
meizu_mali_as_fault_access_str(uint32_t access_type)
{
	switch (access_type) {
	case 0u: return "ATOMIC";
	case 1u: return "EXECUTE";
	case 2u: return "READ";
	case 3u: return "WRITE";
	default: return "UNKNOWN";
	}
}

static inline const char *
meizu_mali_js_status_str(uint32_t status)
{
	switch (status) {
	case MALI_JS_STATUS_NOT_STARTED:        return "NOT_STARTED";
	case MALI_JS_STATUS_DONE:               return "DONE";
	case MALI_JS_STATUS_INTERRUPTED:        return "INTERRUPTED";
	case MALI_JS_STATUS_STOPPED:            return "STOPPED";
	case MALI_JS_STATUS_TERMINATED:         return "TERMINATED";
	case MALI_JS_STATUS_ACTIVE:             return "ACTIVE";
	case MALI_JS_STATUS_JOB_CONFIG_FAULT:   return "JOB_CONFIG_FAULT";
	case MALI_JS_STATUS_JOB_POWER_FAULT:    return "JOB_POWER_FAULT";
	case MALI_JS_STATUS_JOB_READ_FAULT:     return "JOB_READ_FAULT";
	case MALI_JS_STATUS_JOB_WRITE_FAULT:    return "JOB_WRITE_FAULT";
	case MALI_JS_STATUS_JOB_AFFINITY_FAULT: return "JOB_AFFINITY_FAULT";
	case MALI_JS_STATUS_JOB_BUS_FAULT:      return "JOB_BUS_FAULT";
	case MALI_JS_STATUS_DATA_INVALID_FAULT: return "DATA_INVALID_FAULT";
	case MALI_JS_STATUS_TILE_RANGE_FAULT:   return "TILE_RANGE_FAULT";
	case MALI_JS_STATUS_OUT_OF_MEMORY:      return "OUT_OF_MEMORY";
	default:                                return "UNKNOWN_JS_STATUS";
	}
}

static inline meizu_mali_irq_snapshot_t
meizu_mali_capture_irqs(const meizu_mali_dev_t *dev)
{
	meizu_mali_irq_snapshot_t s;
	uint32_t slot;
	uint32_t as0 = MALI_AS_BASE(0u);

	s.gpu_rawstat = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_GPU_INT_RAWSTAT);
	s.mmu_rawstat = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_MMU_INT_RAWSTAT);
	s.job_rawstat = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_JOB_INT_RAWSTAT);
	for (slot = 0u; slot < MALI_JS_COUNT; slot++) {
		s.js_status[slot] = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_JS_BASE(slot) + MALI_JS_STATUS);
	}
	s.as0_fault = meizu_mali_decode_as_fault(
		meizu_mali_rd32(dev, MEIZU_MMIO_MALI, as0 + MALI_AS_FAULTSTATUS),
		meizu_mali_rd32(dev, MEIZU_MMIO_MALI, as0 + MALI_AS_FAULTADDRESS_LO),
		meizu_mali_rd32(dev, MEIZU_MMIO_MALI, as0 + MALI_AS_FAULTADDRESS_HI));
	return s;
}

/* Panfrost job requirements flags (panfrost_drm.h + Midgard compute routing) */
#define MEIZU_PANFROST_JD_REQ_FS      (1u << 0)  /* JS0: Fragment */
#define MEIZU_PANFROST_JD_REQ_CYCLE   (1u << 1)
#define MEIZU_PANFROST_JD_REQ_COMPUTE (1u << 16) /* JS2: Compute (internal/explicit) */

static inline uint32_t
meizu_mali_select_job_slot(uint32_t requirements)
{
	if ((requirements & MEIZU_PANFROST_JD_REQ_FS) != 0u) {
		return MALI_JS_SLOT_FRAGMENT;      /* JS0 */
	}
	if ((requirements & MEIZU_PANFROST_JD_REQ_COMPUTE) != 0u) {
		return MALI_JS_SLOT_COMPUTE;       /* JS2 */
	}
	return MALI_JS_SLOT_VERTEX_TILER;          /* JS1 */
}

/* Soft-reset recovery after job timeout or MMU fault: restores cores + AS0 LPAE */
static inline meizu_mali_err_t
meizu_mali_recover_from_fault(meizu_mali_dev_t *dev)
{
	meizu_mali_err_t err;

	err = meizu_mali_gpu_reset_and_power_cores(dev);
	if (err != MEIZU_MALI_OK) {
		return err;
	}
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_MMU_INT_CLEAR, 0xFFFFFFFFu);
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_JOB_INT_CLEAR, 0xFFFFFFFFu);
	if (dev->pgd_va != NULL) {
		err = meizu_mali_as0_enable_lpae(dev);
		if (err != MEIZU_MALI_OK) {
			return err;
		}
	}
	dev->reset_recoveries++;
	return MEIZU_MALI_OK;
}

/* Submit one job chain on JS0/JS1/JS2 and (when sync_fence=1, the default)
 * synchronously wait for completion before returning, matching the
 * rwm_async=0 rwm_finish=1 anti-tearing invariant from docs/metal-x6826b-plan.md.
 */
static inline meizu_mali_err_t
meizu_mali_submit_job(meizu_mali_dev_t *dev,
                      uint64_t jc_iova,
                      uint32_t requirements,
                      uint32_t timeout_us,
                      uint64_t *out_seq,
                      uint32_t *out_js_status)
{
	uint32_t slot = meizu_mali_select_job_slot(requirements);
	uint32_t js_base = MALI_JS_BASE(slot);
	uint32_t done_bit = 1u << slot;
	uint32_t err_bit  = 1u << (slot + 16u);
	uint32_t irq_mask = done_bit | err_bit;
	uint32_t raw;
	uint64_t seq;
	meizu_mali_err_t err;

	if (!meizu_mali_hw_allowed(&dev->boot)) {
		return MEIZU_MALI_ERR_DISABLED;
	}
	if (jc_iova == 0ULL) {
		return MEIZU_MALI_ERR_INVAL;
	}

	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_JOB_INT_CLEAR, irq_mask);
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, js_base + MALI_JS_HEAD_NEXT_LO, (uint32_t)jc_iova);
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, js_base + MALI_JS_HEAD_NEXT_HI, (uint32_t)(jc_iova >> 32));
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, js_base + MALI_JS_AFFINITY_NEXT_LO, dev->shader_mask);
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, js_base + MALI_JS_AFFINITY_NEXT_HI, 0u);
	(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, js_base + MALI_JS_CONFIG_NEXT, MALI_JS_CFG_DEFAULT(0u));
	err = meizu_mali_wr32(dev, MEIZU_MMIO_MALI, js_base + MALI_JS_COMMAND_NEXT, MALI_JS_CMD_START);
	if (err != MEIZU_MALI_OK) {
		return err;
	}

	seq = ++dev->submit_seq;
	if (out_seq != NULL) {
		*out_seq = seq;
	}

	/* Synchronous completion fence (default ON: meizu_mali_sync=1) */
	if (dev->boot.sync_fence != 0u) {
		bool got_irq = false;
		uint32_t elapsed = 0u;
		while (elapsed <= timeout_us) {
			raw = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_JOB_INT_RAWSTAT);
			if ((raw & irq_mask) != 0u) {
				got_irq = true;
				break;
			}
			if (elapsed == timeout_us) {
				break;
			}
			if (dev->ops.delay_us != NULL) {
				dev->ops.delay_us(dev->ops.ctx, 10u);
			}
			elapsed += 10u;
		}

		raw = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_JOB_INT_RAWSTAT);
		if (!got_irq || (raw & err_bit) != 0u || (raw & done_bit) == 0u) {
			uint32_t st = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, js_base + MALI_JS_STATUS);
			dev->fault_count++;
			dev->last_fault = meizu_mali_capture_irqs(dev);
			if (out_js_status != NULL) {
				*out_js_status = got_irq ? st : 0xFFu;
			}
			(void)meizu_mali_recover_from_fault(dev);
			if (dev->last_fault.mmu_rawstat != 0u) {
				return MEIZU_MALI_ERR_MMU_FAULT;
			}
			return got_irq ? MEIZU_MALI_ERR_JOB_FAULT : MEIZU_MALI_ERR_TIMEOUT;
		}

		if (out_js_status != NULL) {
			*out_js_status = MALI_JS_STATUS_DONE;
		}
		(void)meizu_mali_wr32(dev, MEIZU_MMIO_MALI, MALI_JOB_INT_CLEAR, irq_mask);
		dev->completed_seq = seq;
	}
	return MEIZU_MALI_OK;
}

/* =========================================================================
 * 11. Panfrost DRM / redwood_drm.c Compatibility Layer
 *     (Verified against Mesa 25.0.7 include/drm-uapi/panfrost_drm.h &
 *      upstream RedwoodMali.cpp)
 * ========================================================================= */

/* DRM / Panfrost / Redwood ioctl selectors (low byte of DRM ioctl number) */
#define MEIZU_DRM_IOCTL_GEM_CLOSE             0x09u
#define MEIZU_DRM_IOCTL_PANFROST_SUBMIT       0x40u
#define MEIZU_DRM_IOCTL_PANFROST_WAIT_BO      0x41u
#define MEIZU_DRM_IOCTL_PANFROST_CREATE_BO    0x42u
#define MEIZU_DRM_IOCTL_PANFROST_MMAP_BO      0x43u
#define MEIZU_DRM_IOCTL_PANFROST_GET_PARAM    0x44u
#define MEIZU_DRM_IOCTL_PANFROST_GET_BO_OFF   0x45u
#define MEIZU_DRM_IOCTL_PANFROST_MADVISE      0x48u
#define MEIZU_REDWOOD_IOCTL_SURFACE_SEQ       0x7Cu
#define MEIZU_REDWOOD_IOCTL_WAIT              0x7Du
#define MEIZU_REDWOOD_IOCTL_SURFACE           0x7Eu

/* DRM_PANFROST_PARAM_* enum values (Mesa 25.0.7 panfrost_drm.h) */
#define MEIZU_PANFROST_PARAM_GPU_PROD_ID          0u
#define MEIZU_PANFROST_PARAM_GPU_REVISION         1u
#define MEIZU_PANFROST_PARAM_SHADER_PRESENT       2u
#define MEIZU_PANFROST_PARAM_TILER_PRESENT        3u
#define MEIZU_PANFROST_PARAM_L2_PRESENT           4u
#define MEIZU_PANFROST_PARAM_STACK_PRESENT        5u
#define MEIZU_PANFROST_PARAM_AS_PRESENT           6u
#define MEIZU_PANFROST_PARAM_JS_PRESENT           7u
#define MEIZU_PANFROST_PARAM_L2_FEATURES          8u
#define MEIZU_PANFROST_PARAM_CORE_FEATURES        9u
#define MEIZU_PANFROST_PARAM_TILER_FEATURES       10u
#define MEIZU_PANFROST_PARAM_MEM_FEATURES         11u
#define MEIZU_PANFROST_PARAM_MMU_FEATURES         12u
#define MEIZU_PANFROST_PARAM_THREAD_FEATURES      13u
#define MEIZU_PANFROST_PARAM_MAX_THREADS          14u
#define MEIZU_PANFROST_PARAM_MAX_WORKGROUP_SZ     15u
#define MEIZU_PANFROST_PARAM_MAX_BARRIER_SZ       16u
#define MEIZU_PANFROST_PARAM_COHERENCY_FEATURES   17u
#define MEIZU_PANFROST_PARAM_TEXTURE_FEATURES0    18u
#define MEIZU_PANFROST_PARAM_TEXTURE_FEATURES3    21u
#define MEIZU_PANFROST_PARAM_JS_FEATURES0         22u
#define MEIZU_PANFROST_PARAM_JS_FEATURES15        37u
#define MEIZU_PANFROST_PARAM_NR_CORE_GROUPS       38u
#define MEIZU_PANFROST_PARAM_THREAD_TLS_ALLOC     39u
#define MEIZU_PANFROST_PARAM_AFBC_FEATURES        40u

typedef struct {
	uint32_t param;
	uint32_t pad;
	uint64_t value;
} meizu_panfrost_get_param_t;

typedef struct {
	uint32_t size;
	uint32_t flags;
	uint32_t handle;
	uint32_t pad;
	uint64_t offset;
} meizu_panfrost_create_bo_t;

typedef struct {
	uint32_t handle;
	uint32_t flags;
	uint64_t offset;
} meizu_panfrost_mmap_bo_t;

typedef struct {
	uint32_t handle;
	uint32_t pad;
	uint64_t offset;
} meizu_panfrost_get_bo_offset_t;

typedef struct {
	uint32_t handle;
	uint32_t pad;
	int64_t timeout_ns;
} meizu_panfrost_wait_bo_t;

typedef struct {
	uint64_t jc;
	uint64_t in_syncs;
	uint32_t in_sync_count;
	uint32_t out_sync;
	uint64_t bo_handles;
	uint32_t bo_handle_count;
	uint32_t requirements;
} meizu_panfrost_submit_t;

typedef struct {
	uint32_t handle;
	uint32_t madv;
	uint32_t retained;
} meizu_panfrost_madvise_t;

typedef struct {
	uint32_t handle;
	uint32_t pad;
} meizu_drm_gem_close_t;

static inline meizu_mali_err_t
meizu_mali_get_param(const meizu_mali_dev_t *dev, uint32_t which, uint64_t *value)
{
	static const uint16_t simple_reg[22] = {
		0u, 0u, 0u, 0u, 0u,
		MALI_STACK_PRESENT_LO,    /* 5:  STACK_PRESENT (0 on Midgard) */
		MALI_AS_PRESENT,          /* 6:  AS_PRESENT */
		MALI_JS_PRESENT,          /* 7:  JS_PRESENT */
		MALI_L2_FEATURES,         /* 8:  L2_FEATURES */
		MALI_CORE_FEATURES,       /* 9:  CORE_FEATURES */
		MALI_TILER_FEATURES,      /* 10: TILER_FEATURES */
		MALI_MEM_FEATURES,        /* 11: MEM_FEATURES */
		MALI_MMU_FEATURES,        /* 12: MMU_FEATURES */
		MALI_THREAD_FEATURES,     /* 13: THREAD_FEATURES */
		MALI_THREAD_MAX_THREADS,  /* 14: MAX_THREADS */
		MALI_THREAD_MAX_WORKGROUP,/* 15: MAX_WORKGROUP_SZ */
		MALI_THREAD_MAX_BARRIER,  /* 16: MAX_BARRIER_SZ */
		MALI_COHERENCY_FEATURES,  /* 17: COHERENCY_FEATURES */
		MALI_TEXTURE_FEATURES_0,  /* 18: TEXTURE_FEATURES0 */
		MALI_TEXTURE_FEATURES_0 + 4u,
		MALI_TEXTURE_FEATURES_0 + 8u,
		MALI_TEXTURE_FEATURES_0 + 12u
	};

	if (dev == NULL || value == NULL) {
		return MEIZU_MALI_ERR_INVAL;
	}
	if (!dev->ready) {
		return MEIZU_MALI_ERR_NOT_READY;
	}

	switch (which) {
	case MEIZU_PANFROST_PARAM_GPU_PROD_ID:
		*value = (uint64_t)meizu_mali_gpu_prod_id(dev->gpu_id);
		return MEIZU_MALI_OK;
	case MEIZU_PANFROST_PARAM_GPU_REVISION:
		*value = (uint64_t)meizu_mali_gpu_revision(dev->gpu_id);
		return MEIZU_MALI_OK;
	case MEIZU_PANFROST_PARAM_SHADER_PRESENT:
		*value = dev->shader_present;
		return MEIZU_MALI_OK;
	case MEIZU_PANFROST_PARAM_TILER_PRESENT:
		*value = dev->tiler_present;
		return MEIZU_MALI_OK;
	case MEIZU_PANFROST_PARAM_L2_PRESENT:
		*value = dev->l2_present;
		return MEIZU_MALI_OK;
	case MEIZU_PANFROST_PARAM_NR_CORE_GROUPS:
		*value = 1ULL;
		return MEIZU_MALI_OK;
	case MEIZU_PANFROST_PARAM_THREAD_TLS_ALLOC: {
		/* Midgard does not implement 0x310; fall back to THREAD_MAX_THREADS */
		uint32_t tls = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_THREAD_TLS_ALLOC);
		uint32_t max_t = meizu_mali_rd32(dev, MEIZU_MMIO_MALI, MALI_THREAD_MAX_THREADS);
		*value = (uint64_t)(tls >= max_t ? tls : max_t);
		return MEIZU_MALI_OK;
	}
	case MEIZU_PANFROST_PARAM_AFBC_FEATURES:
		/* Mesa pan_props.c:178 enables Midgard v5 AFBC when arch >= 5 && reg == 0 */
		*value = 0ULL;
		return MEIZU_MALI_OK;
	default:
		if (which >= MEIZU_PANFROST_PARAM_JS_FEATURES0 &&
		    which <= MEIZU_PANFROST_PARAM_JS_FEATURES15) {
			*value = (uint64_t)meizu_mali_rd32(
				dev, MEIZU_MMIO_MALI,
				MALI_JS_FEATURES_0 + (which - MEIZU_PANFROST_PARAM_JS_FEATURES0) * 4u);
			return MEIZU_MALI_OK;
		}
		if (which < 22u && simple_reg[which] != 0u) {
			*value = (uint64_t)meizu_mali_rd32(dev, MEIZU_MMIO_MALI, simple_reg[which]);
			return MEIZU_MALI_OK;
		}
		return MEIZU_MALI_ERR_INVAL;
	}
}

/* Bump allocator for 64 KB-separated GPU IOVAs (matches redwood_mali.c overrun guard) */
static inline uint64_t
meizu_mali_alloc_iova(meizu_mali_dev_t *dev, uint64_t size)
{
	uint64_t aligned;
	uint64_t addr;

	if (dev == NULL || size == 0ULL) {
		return 0ULL;
	}
	aligned = (size + (MEIZU_MALI_GUARD_ALIGN - 1ULL)) & ~(MEIZU_MALI_GUARD_ALIGN - 1ULL);
	if (aligned < size || dev->next_iova + aligned > MEIZU_MALI_IOVA_END) {
		return 0ULL;
	}
	addr = dev->next_iova;
	dev->next_iova += aligned;
	return addr;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_MALI_T880_LOGIC_H */

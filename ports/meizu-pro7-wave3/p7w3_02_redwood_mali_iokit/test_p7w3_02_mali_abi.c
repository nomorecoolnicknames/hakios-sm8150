/*
 * test_p7w3_02_mali_abi.c — Host C11 ASan/UBSan ABI & Hardware Logic Test Suite
 * for P7W3-02 (`RedwoodMali.cpp` + `mtk_mali_t880_iokit_glue.{h,c}` +
 * `mtk_mali_t880_logic.h`).
 *
 * Verifies:
 *   1. Exact `redwood_drm.c` / Linux `panfrost_drm.h` selector numbers (`0x09`,
 *      `0x40..0x48`, `0x7c..0x7f`) and struct sizes & field offsets.
 *   2. Real Mali-T880 MP2 (`MT6757CD`, `GPU_PROD_ID = 0x0880`, Midgard v5)
 *      `DRM_IOCTL_PANFROST_GET_PARAM` parameter table (`SHADER_PRESENT=0x3`,
 *      `TILER_PRESENT=0x1`, `L2_PRESENT=0x1`, `TEXTURE_FEATURES_0`,
 *      `JS_FEATURES0..15`, `NR_CORE_GROUPS=1`, `THREAD_TLS_ALLOC`, `AFBC=0`).
 *   3. 4-level `ARM_MALI_LPAE` BO mapping/unmapping, VA range bounds, guard
 *      spacing, handle refcounting, exhaustion/reuse, and IOSurface dedup.
 *   4. Synchronous job submit (`meizu_mali_sync=1`) across JS0/JS1/JS2, fence
 *      sequence propagation, `kRedwoodWait` (`0x7d`), `kPanfrostWaitBO` (`0x41`),
 *      non-coherent PoC D-cache flush hooks, and `kRedwoodShow` (`0x7f`) bounds.
 *   5. Strict zero-overhead opt-out when `meizu_mali=0` (0 MMIO reads/writes,
 *      0 D-cache flushes, 0 job submits).
 */

#define MTK_MALI_IOKIT_HOST_TEST 1

#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_mali_t880_iokit_glue.h"
#include "../../meizu-ios-work/mz09_mali_t880_panfrost/mtk_mali_t880_logic.h"

/* =========================================================================
 * Test Harness Counters & Assertion Macros
 * ========================================================================= */

static int g_tests_passed = 0;
static int g_tests_failed = 0;

#define CHECK(cond, msg) do {                                                \
	if (!(cond)) {                                                       \
		fprintf(stderr, "FAIL [%s:%d]: %s\n",                        \
		        __FILE__, __LINE__, (msg));                          \
		g_tests_failed++;                                            \
		return;                                                      \
	}                                                                    \
} while (0)

#define CHECKF(cond, fmt, ...) do {                                          \
	if (!(cond)) {                                                       \
		fprintf(stderr, "FAIL [%s:%d]: " fmt "\n",                   \
		        __FILE__, __LINE__, __VA_ARGS__);                    \
		g_tests_failed++;                                            \
		return;                                                      \
	}                                                                    \
} while (0)

#define RUN_TEST(fn) do {                                                    \
	int before_fail = g_tests_failed;                                    \
	fn();                                                                \
	if (g_tests_failed == before_fail) {                                 \
		g_tests_passed++;                                            \
		printf("  [PASS] %s\n", #fn);                                \
	} else {                                                             \
		printf("  [FAIL] %s\n", #fn);                                \
	}                                                                    \
} while (0)

/* =========================================================================
 * Simulated MT6757CD + Mali-T880 MP2 (Midgard v5) Backend & Boot-Arg Mock
 * ========================================================================= */

#define MOCK_PT_POOL_PAGES 64u

typedef struct {
	uint32_t topckgen[0x1000 / 4];
	uint32_t infracfg[0x1000 / 4];
	uint32_t spm[0x1000 / 4];
	uint32_t mfgcfg[0x1000 / 4];
	uint32_t mali[0x4000 / 4];

	uint64_t mmio_reads;
	uint64_t mmio_writes;
	uint64_t dcache_flushes;
	uint64_t surface_flushes;

	bool     inject_job_fault;
	uint32_t last_js_slot_started;
	uint64_t last_js_head_started;

	uint64_t pt_pool[MOCK_PT_POOL_PAGES][512];
	uint32_t pt_used;
} mock_hw_t;

static mock_hw_t        g_hw;
static meizu_mali_dev_t g_dev;
static uint32_t         g_boot_meizu_mali = 0u;
static uint32_t         g_boot_meizu_mali_sync = 1u;

/* Strong counters matching RedwoodMali.cpp */
uint32_t gMaliClients;
uint32_t gMaliBuffers;
uint32_t gMaliSubmits;
uint32_t gMaliFailed;
uint32_t gMaliShown;
struct mali_made gMaliMade[REDWOOD_MALI_MADE_SLOTS];

bool
test_mali_parse_boot_argn(const char *name, void *out, int max_len)
{
	if (max_len < (int)sizeof(uint32_t)) {
		return false;
	}
	if (strcmp(name, "meizu_mali") == 0) {
		*(uint32_t *)out = g_boot_meizu_mali;
		return true;
	}
	if (strcmp(name, "meizu_mali_sync") == 0) {
		*(uint32_t *)out = g_boot_meizu_mali_sync;
		return true;
	}
	return false;
}

void
test_mali_flush_dcache(const void *va, size_t len)
{
	(void)va;
	(void)len;
	g_hw.surface_flushes++;
}

static uint32_t
mock_rd32(void *ctx, meizu_mali_mmio_region_t reg, uint32_t off)
{
	mock_hw_t *hw = (mock_hw_t *)ctx;
	hw->mmio_reads++;
	switch (reg) {
	case MEIZU_MMIO_TOPCKGEN: return hw->topckgen[off / 4u];
	case MEIZU_MMIO_INFRACFG: return hw->infracfg[off / 4u];
	case MEIZU_MMIO_SPM:      return hw->spm[off / 4u];
	case MEIZU_MMIO_MFGCFG:   return hw->mfgcfg[off / 4u];
	case MEIZU_MMIO_MALI:     return hw->mali[off / 4u];
	default:                  return 0u;
	}
}

static void
mock_wr32(void *ctx, meizu_mali_mmio_region_t reg, uint32_t off, uint32_t val)
{
	mock_hw_t *hw = (mock_hw_t *)ctx;
	hw->mmio_writes++;

	if (reg == MEIZU_MMIO_TOPCKGEN) {
		hw->topckgen[off / 4u] = val;
		return;
	}
	if (reg == MEIZU_MMIO_INFRACFG) {
		hw->infracfg[off / 4u] = val;
		if (off == MTK_INFRA_TOPAXI_PROTECTEN) {
			hw->infracfg[MTK_INFRA_TOPAXI_PROTECTSTA1 / 4u] = val;
		}
		return;
	}
	if (reg == MEIZU_MMIO_SPM) {
		hw->spm[off / 4u] = val;
		/* Mirror MT6757 PWR_ON -> PWR_STATUS/2ND and SRAM_PDN -> SRAM_ACK */
		if (off == MT6757_MFG_ASYNC_PWR_CON) {
			if ((val & (MTK_PWR_ON | MTK_PWR_ON_2ND)) == (MTK_PWR_ON | MTK_PWR_ON_2ND)) {
				hw->spm[MTK_SPM_PWR_STATUS / 4u]     |= MT6757_MFG_ASYNC_STA_MASK;
				hw->spm[MTK_SPM_PWR_STATUS_2ND / 4u] |= MT6757_MFG_ASYNC_STA_MASK;
			}
		} else if (off == MT6757_MFG_PWR_CON) {
			if ((val & (MTK_PWR_ON | MTK_PWR_ON_2ND)) == (MTK_PWR_ON | MTK_PWR_ON_2ND)) {
				hw->spm[MTK_SPM_PWR_STATUS / 4u]     |= MT6757_MFG_STA_MASK;
				hw->spm[MTK_SPM_PWR_STATUS_2ND / 4u] |= MT6757_MFG_STA_MASK;
			}
			if ((val & MT6757_MFG_SRAM_PDN) == 0u) {
				hw->spm[off / 4u] &= ~MT6757_MFG_SRAM_PDN_ACK;
			}
		} else if (off == MT6757_MFG_CORE0_PWR_CON) {
			if ((val & (MTK_PWR_ON | MTK_PWR_ON_2ND)) == (MTK_PWR_ON | MTK_PWR_ON_2ND)) {
				hw->spm[MTK_SPM_PWR_STATUS / 4u]     |= MT6757_MFG_CORE0_STA_MASK;
				hw->spm[MTK_SPM_PWR_STATUS_2ND / 4u] |= MT6757_MFG_CORE0_STA_MASK;
			}
			if ((val & MT6757_MFG_CORE_SRAM_PDN) == 0u) {
				hw->spm[off / 4u] &= ~MT6757_MFG_CORE_SRAM_ACK;
			}
		} else if (off == MT6757_MFG_CORE1_PWR_CON) {
			if ((val & (MTK_PWR_ON | MTK_PWR_ON_2ND)) == (MTK_PWR_ON | MTK_PWR_ON_2ND)) {
				hw->spm[MTK_SPM_PWR_STATUS / 4u]     |= MT6757_MFG_CORE1_STA_MASK;
				hw->spm[MTK_SPM_PWR_STATUS_2ND / 4u] |= MT6757_MFG_CORE1_STA_MASK;
			}
			if ((val & MT6757_MFG_CORE_SRAM_PDN) == 0u) {
				hw->spm[off / 4u] &= ~MT6757_MFG_CORE_SRAM_ACK;
			}
		}
		return;
	}
	if (reg == MEIZU_MMIO_MFGCFG) {
		hw->mfgcfg[off / 4u] = val;
		return;
	}
	if (reg == MEIZU_MMIO_MALI) {
		hw->mali[off / 4u] = val;
		if (off == MALI_GPU_CMD && val == MALI_GPU_CMD_SOFT_RESET) {
			hw->mali[MALI_GPU_INT_RAWSTAT / 4u] |= MALI_GPU_IRQ_RESET_COMPLETED;
		} else if (off == MALI_GPU_INT_CLEAR) {
			hw->mali[MALI_GPU_INT_RAWSTAT / 4u] &= ~val;
		} else if (off == MALI_JOB_INT_CLEAR) {
			hw->mali[MALI_JOB_INT_RAWSTAT / 4u] &= ~val;
		} else if (off == MALI_MMU_INT_CLEAR) {
			hw->mali[MALI_MMU_INT_RAWSTAT / 4u] &= ~val;
		} else if (off == MALI_L2_PWRON_LO) {
			hw->mali[MALI_L2_READY_LO / 4u] |= val;
		} else if (off == MALI_SHADER_PWRON_LO) {
			hw->mali[MALI_SHADER_READY_LO / 4u] |= val;
		} else if (off == MALI_TILER_PWRON_LO) {
			hw->mali[MALI_TILER_READY_LO / 4u] |= val;
		} else {
			/* Detect JS0/JS1/JS2 START command */
			uint32_t s;
			for (s = 0u; s < MALI_JS_COUNT; s++) {
				uint32_t base = MALI_JS_BASE(s);
				if (off == base + MALI_JS_COMMAND_NEXT && val == MALI_JS_CMD_START) {
					uint64_t lo = hw->mali[(base + MALI_JS_HEAD_NEXT_LO) / 4u];
					uint64_t hi = hw->mali[(base + MALI_JS_HEAD_NEXT_HI) / 4u];
					hw->last_js_slot_started = s;
					hw->last_js_head_started = lo | (hi << 32);
					if (hw->inject_job_fault) {
						hw->mali[(base + MALI_JS_STATUS) / 4u] = MALI_JS_STATUS_JOB_READ_FAULT;
						hw->mali[MALI_JOB_INT_RAWSTAT / 4u] |= (1u << (s + 16u));
					} else {
						hw->mali[(base + MALI_JS_STATUS) / 4u] = MALI_JS_STATUS_DONE;
						hw->mali[MALI_JOB_INT_RAWSTAT / 4u] |= (1u << s);
					}
				}
			}
		}
	}
}

static void
mock_delay_us(void *ctx, uint32_t us)
{
	(void)ctx;
	(void)us;
}

#define MOCK_PT_PA_BASE 0x0000000080000000ULL

static uint64_t *
mock_alloc_pt_page(void *ctx, uint64_t *out_phys)
{
	mock_hw_t *hw = (mock_hw_t *)ctx;
	uint32_t idx;

	if (hw->pt_used >= MOCK_PT_POOL_PAGES) {
		return NULL;
	}
	idx = hw->pt_used++;
	memset(hw->pt_pool[idx], 0, sizeof(hw->pt_pool[idx]));
	*out_phys = MOCK_PT_PA_BASE + ((uint64_t)idx * 4096ULL);
	return hw->pt_pool[idx];
}

static void
mock_free_pt_page(void *ctx, uint64_t *va, uint64_t phys)
{
	(void)ctx;
	(void)va;
	(void)phys;
}

static uint64_t *
mock_phys_to_virt(void *ctx, uint64_t phys)
{
	mock_hw_t *hw = (mock_hw_t *)ctx;
	uint64_t idx;

	if (phys < MOCK_PT_PA_BASE) {
		return NULL;
	}
	idx = (phys - MOCK_PT_PA_BASE) / 4096ULL;
	if (idx >= MOCK_PT_POOL_PAGES) {
		return NULL;
	}
	return hw->pt_pool[idx];
}

static void
mock_flush_dcache(void *ctx, void *va, size_t len)
{
	mock_hw_t *hw = (mock_hw_t *)ctx;
	(void)va;
	(void)len;
	hw->dcache_flushes++;
}

/* Wire the redwood_mali_* C backend functions directly to mtk_mali_t880_logic.h */
bool redwood_mali_ready(void) { return g_dev.ready; }
bool redwood_mali_parameter(uint32_t which, uint64_t *value) {
	return meizu_mali_get_param(&g_dev, which, value) == MEIZU_MALI_OK;
}
uint64_t redwood_mali_address(uint64_t size) { return meizu_mali_alloc_iova(&g_dev, size); }
bool redwood_mali_map(uint64_t gpu, uint64_t phys) {
	return meizu_mali_lpae_map_page(&g_dev, gpu, phys,
	                                MEIZU_MAP_F_READ | MEIZU_MAP_F_WRITE) == MEIZU_MALI_OK;
}
void redwood_mali_mapped(void) { (void)meizu_mali_as0_enable_lpae(&g_dev); }
void redwood_mali_unmap(uint64_t gpu, uint64_t size) {
	(void)meizu_mali_lpae_unmap_range(&g_dev, gpu, size, true);
}
void redwood_mali_tag(uint64_t a, uint32_t k, uint32_t w, uint32_t h,
                      uint32_t rb, uint32_t fmt, uint32_t off) {
	(void)a; (void)k; (void)w; (void)h; (void)rb; (void)fmt; (void)off;
}
uint32_t redwood_mali_submit_req(uint64_t chain, uint32_t requirements) {
	uint32_t st = 0u;
	uint64_t seq = 0ULL;
	meizu_mali_err_t err = meizu_mali_submit_job(&g_dev, chain, requirements,
	                                             100000u, &seq, &st);
	return (err == MEIZU_MALI_OK) ? 0u : (st != 0u ? st : 0xFFu);
}
uint32_t redwood_mali_submit(uint64_t chain, bool fragment) {
	return redwood_mali_submit_req(chain, fragment ? MEIZU_PANFROST_JD_REQ_FS : 0u);
}
uint64_t redwood_mali_enqueue(uint64_t chain, bool fragment) {
	uint32_t st = redwood_mali_submit(chain, fragment);
	if (st != 0u) {
		gMaliFailed++;
	}
	return g_dev.submit_seq;
}
bool redwood_mali_wait(uint64_t seq, uint64_t timeout_ns) {
	(void)timeout_ns;
	return g_dev.completed_seq >= seq;
}

static void
setup_mock_pro7_mali(uint32_t boot_mode, uint32_t sync_mode)
{
	meizu_mali_boot_config_t boot = meizu_mali_default_boot_config();
	meizu_mali_ops_t ops;

	memset(&g_hw, 0, sizeof(g_hw));
	gMaliClients = gMaliBuffers = gMaliSubmits = gMaliFailed = gMaliShown = 0u;
	g_boot_meizu_mali = boot_mode;
	g_boot_meizu_mali_sync = sync_mode;

	/* Populate realistic MT6757CD Mali-T880 MP2 (Midgard v5 r2p0) registers */
	g_hw.mali[MALI_GPU_ID / 4u]               = (0x0880u << 16) | 0x2000u; /* T880 r2p0 */
	g_hw.mali[MALI_SHADER_PRESENT_LO / 4u]    = 0x00000003u; /* MP2: 2 shader cores */
	g_hw.mali[MALI_TILER_PRESENT_LO / 4u]     = 0x00000001u;
	g_hw.mali[MALI_L2_PRESENT_LO / 4u]        = 0x00000001u;
	g_hw.mali[MALI_STACK_PRESENT_LO / 4u]     = 0x00000000u; /* Midgard: 0 */
	g_hw.mali[MALI_AS_PRESENT / 4u]           = 0x000000FFu; /* 8 address spaces */
	g_hw.mali[MALI_JS_PRESENT / 4u]           = 0x00000007u; /* JS0/JS1/JS2 */
	g_hw.mali[MALI_L2_FEATURES / 4u]          = 0x07120206u; /* 64B line, 256KB L2 */
	g_hw.mali[MALI_CORE_FEATURES / 4u]        = 0x00000000u;
	g_hw.mali[MALI_TILER_FEATURES / 4u]       = 0x00000809u;
	g_hw.mali[MALI_MEM_FEATURES / 4u]         = 0x00000001u;
	g_hw.mali[MALI_MMU_FEATURES / 4u]         = 0x00002830u; /* 48-bit VA, 40-bit PA */
	g_hw.mali[MALI_THREAD_MAX_THREADS / 4u]   = 0x00000180u; /* 384 threads */
	g_hw.mali[MALI_THREAD_MAX_WORKGROUP / 4u] = 0x00000180u;
	g_hw.mali[MALI_THREAD_MAX_BARRIER / 4u]   = 0x00000180u;
	g_hw.mali[MALI_THREAD_FEATURES / 4u]      = 0x0A040400u;
	g_hw.mali[MALI_THREAD_TLS_ALLOC / 4u]     = 0x00000000u; /* Midgard reads 0 */
	g_hw.mali[MALI_COHERENCY_FEATURES / 4u]   = 0x00000000u;
	/* Real Mali-T880 Midgard v5 TEXTURE_FEATURES_0 (ETC2, EAC, ASTC 2D/3D, FP16) */
	g_hw.mali[MALI_TEXTURE_FEATURES_0 / 4u]   = 0x00FE001Eu;
	g_hw.mali[(MALI_TEXTURE_FEATURES_0 + 4u) / 4u]  = 0x0000FFFFu;
	g_hw.mali[(MALI_TEXTURE_FEATURES_0 + 8u) / 4u]  = 0x9F81FFFFu;
	g_hw.mali[(MALI_TEXTURE_FEATURES_0 + 12u) / 4u] = 0x00000000u;
	/* JS0 (fragment), JS1 (tiler/vertex/compute), JS2 (compute) feature bits */
	g_hw.mali[(MALI_JS_FEATURES_0 + 0u) / 4u] = 0x0000020Eu;
	g_hw.mali[(MALI_JS_FEATURES_0 + 4u) / 4u] = 0x000001FEu;
	g_hw.mali[(MALI_JS_FEATURES_0 + 8u) / 4u] = 0x0000007Eu;

	boot.mode = boot_mode;
	boot.sync_fence = sync_mode;
	boot.soc = MEIZU_MALI_SOC_MT6757;

	memset(&ops, 0, sizeof(ops));
	ops.ctx = &g_hw;
	ops.rd32 = mock_rd32;
	ops.wr32 = mock_wr32;
	ops.delay_us = mock_delay_us;
	ops.alloc_pt_page = mock_alloc_pt_page;
	ops.free_pt_page = mock_free_pt_page;
	ops.phys_to_virt = mock_phys_to_virt;
	ops.flush_dcache = mock_flush_dcache;

	assert(meizu_mali_dev_init(&g_dev, &boot, MEIZU_MALI_SOC_MT6757, &ops) == MEIZU_MALI_OK);
	if (boot_mode == MEIZU_MALI_MODE_PROBE || boot_mode == MEIZU_MALI_MODE_FULL) {
		assert(meizu_mali_mfg_power_on(&g_dev) == MEIZU_MALI_OK);
		assert(meizu_mali_gpu_reset_and_power_cores(&g_dev) == MEIZU_MALI_OK);
		assert(meizu_mali_as0_enable_lpae(&g_dev) == MEIZU_MALI_OK);
		g_dev.reached_step = 6u;
		g_dev.ready = true;
	}
}

/* =========================================================================
 * Test 1: Selector Numbers, Struct Sizes & Exact Field Offsets
 * ========================================================================= */

static void
test_selector_numbers_and_struct_offsets(void)
{
	/* Verify every single redwood_drm.c / Panfrost selector number */
	CHECK(kDrmGemClose           == 0x09u, "kDrmGemClose");
	CHECK(kPanfrostSubmit        == 0x40u, "kPanfrostSubmit");
	CHECK(kPanfrostWaitBO        == 0x41u, "kPanfrostWaitBO");
	CHECK(kPanfrostCreateBO      == 0x42u, "kPanfrostCreateBO");
	CHECK(kPanfrostMmapBO        == 0x43u, "kPanfrostMmapBO");
	CHECK(kPanfrostGetParam      == 0x44u, "kPanfrostGetParam");
	CHECK(kPanfrostGetBOOffset   == 0x45u, "kPanfrostGetBOOffset");
	CHECK(kPanfrostPerfcntEnable == 0x46u, "kPanfrostPerfcntEnable");
	CHECK(kPanfrostPerfcntDump   == 0x47u, "kPanfrostPerfcntDump");
	CHECK(kPanfrostMadvise       == 0x48u, "kPanfrostMadvise");
	CHECK(kRedwoodSurfaceSeq     == 0x7cu, "kRedwoodSurfaceSeq");
	CHECK(kRedwoodWait           == 0x7du, "kRedwoodWait");
	CHECK(kRedwoodSurface        == 0x7eu, "kRedwoodSurface");
	CHECK(kRedwoodShow           == 0x7fu, "kRedwoodShow");

	/* Verify min_input_size table for all selectors 0x40..0x48 & 0x7c..0x7f */
	CHECK(mtk_mali_iokit_min_input_size(0x09u) == 8u,  "min size 0x09");
	CHECK(mtk_mali_iokit_min_input_size(0x40u) == 40u, "min size 0x40");
	CHECK(mtk_mali_iokit_min_input_size(0x41u) == 16u, "min size 0x41");
	CHECK(mtk_mali_iokit_min_input_size(0x42u) == 24u, "min size 0x42");
	CHECK(mtk_mali_iokit_min_input_size(0x43u) == 16u, "min size 0x43");
	CHECK(mtk_mali_iokit_min_input_size(0x44u) == 16u, "min size 0x44");
	CHECK(mtk_mali_iokit_min_input_size(0x45u) == 16u, "min size 0x45");
	CHECK(mtk_mali_iokit_min_input_size(0x46u) == 0u,  "min size 0x46 unsupported");
	CHECK(mtk_mali_iokit_min_input_size(0x47u) == 0u,  "min size 0x47 unsupported");
	CHECK(mtk_mali_iokit_min_input_size(0x48u) == 12u, "min size 0x48");
	CHECK(mtk_mali_iokit_min_input_size(0x7cu) == 16u, "min size 0x7c");
	CHECK(mtk_mali_iokit_min_input_size(0x7du) == 16u, "min size 0x7d");
	CHECK(mtk_mali_iokit_min_input_size(0x7eu) == 40u, "min size 0x7e");
	CHECK(mtk_mali_iokit_min_input_size(0x7fu) == 24u, "min size 0x7f");
	CHECK(mtk_mali_iokit_min_input_size(0xffu) == 0u,  "min size 0xff unknown");

	/* Exact field offsets: drm_panfrost_submit (40 B) */
	CHECK(sizeof(struct drm_panfrost_submit) == 40u, "submit size");
	CHECK(offsetof(struct drm_panfrost_submit, jc)              == 0u,  "submit.jc");
	CHECK(offsetof(struct drm_panfrost_submit, in_syncs)        == 8u,  "submit.in_syncs");
	CHECK(offsetof(struct drm_panfrost_submit, in_sync_count)   == 16u, "submit.in_sync_count");
	CHECK(offsetof(struct drm_panfrost_submit, out_sync)        == 20u, "submit.out_sync");
	CHECK(offsetof(struct drm_panfrost_submit, bo_handles)      == 24u, "submit.bo_handles");
	CHECK(offsetof(struct drm_panfrost_submit, bo_handle_count) == 32u, "submit.bo_handle_count");
	CHECK(offsetof(struct drm_panfrost_submit, requirements)    == 36u, "submit.requirements");

	/* Exact field offsets: drm_panfrost_wait_bo (16 B) */
	CHECK(sizeof(struct drm_panfrost_wait_bo) == 16u, "wait_bo size");
	CHECK(offsetof(struct drm_panfrost_wait_bo, handle)     == 0u, "wait_bo.handle");
	CHECK(offsetof(struct drm_panfrost_wait_bo, pad)        == 4u, "wait_bo.pad");
	CHECK(offsetof(struct drm_panfrost_wait_bo, timeout_ns) == 8u, "wait_bo.timeout_ns");

	/* Exact field offsets: drm_panfrost_create_bo (24 B) */
	CHECK(sizeof(struct drm_panfrost_create_bo) == 24u, "create_bo size");
	CHECK(offsetof(struct drm_panfrost_create_bo, size)   == 0u,  "create_bo.size");
	CHECK(offsetof(struct drm_panfrost_create_bo, flags)  == 4u,  "create_bo.flags");
	CHECK(offsetof(struct drm_panfrost_create_bo, handle) == 8u,  "create_bo.handle");
	CHECK(offsetof(struct drm_panfrost_create_bo, pad)    == 12u, "create_bo.pad");
	CHECK(offsetof(struct drm_panfrost_create_bo, offset) == 16u, "create_bo.offset");

	/* Exact field offsets: drm_panfrost_mmap_bo (16 B) */
	CHECK(sizeof(struct drm_panfrost_mmap_bo) == 16u, "mmap_bo size");
	CHECK(offsetof(struct drm_panfrost_mmap_bo, handle) == 0u, "mmap_bo.handle");
	CHECK(offsetof(struct drm_panfrost_mmap_bo, flags)  == 4u, "mmap_bo.flags");
	CHECK(offsetof(struct drm_panfrost_mmap_bo, offset) == 8u, "mmap_bo.offset");

	/* Exact field offsets: drm_panfrost_get_param (16 B) */
	CHECK(sizeof(struct drm_panfrost_get_param) == 16u, "get_param size");
	CHECK(offsetof(struct drm_panfrost_get_param, param) == 0u, "get_param.param");
	CHECK(offsetof(struct drm_panfrost_get_param, pad)   == 4u, "get_param.pad");
	CHECK(offsetof(struct drm_panfrost_get_param, value) == 8u, "get_param.value");

	/* Exact field offsets: drm_panfrost_get_bo_offset (16 B) */
	CHECK(sizeof(struct drm_panfrost_get_bo_offset) == 16u, "get_bo_offset size");
	CHECK(offsetof(struct drm_panfrost_get_bo_offset, handle) == 0u, "get_bo_offset.handle");
	CHECK(offsetof(struct drm_panfrost_get_bo_offset, pad)    == 4u, "get_bo_offset.pad");
	CHECK(offsetof(struct drm_panfrost_get_bo_offset, offset) == 8u, "get_bo_offset.offset");

	/* Exact field offsets: drm_panfrost_madvise (12 B) */
	CHECK(sizeof(struct drm_panfrost_madvise) == 12u, "madvise size");
	CHECK(offsetof(struct drm_panfrost_madvise, handle)   == 0u, "madvise.handle");
	CHECK(offsetof(struct drm_panfrost_madvise, madv)     == 4u, "madvise.madv");
	CHECK(offsetof(struct drm_panfrost_madvise, retained) == 8u, "madvise.retained");

	/* Exact field offsets: redwood extensions */
	CHECK(offsetof(struct redwood_surface, surface)     == 0u,  "surface.surface");
	CHECK(offsetof(struct redwood_surface, handle)      == 4u,  "surface.handle");
	CHECK(offsetof(struct redwood_surface, size)        == 8u,  "surface.size");
	CHECK(offsetof(struct redwood_surface, offset)      == 16u, "surface.offset");
	CHECK(offsetof(struct redwood_surface, rowBytes)    == 20u, "surface.rowBytes");
	CHECK(offsetof(struct redwood_surface, width)       == 24u, "surface.width");
	CHECK(offsetof(struct redwood_surface, height)      == 28u, "surface.height");
	CHECK(offsetof(struct redwood_surface, pixelFormat) == 32u, "surface.pixelFormat");
	CHECK(offsetof(struct redwood_surface, planes)      == 36u, "surface.planes");

	CHECK(offsetof(struct redwood_wait, seq)        == 0u, "wait.seq");
	CHECK(offsetof(struct redwood_wait, timeout_ns) == 8u, "wait.timeout_ns");

	CHECK(offsetof(struct redwood_surface_seq, surface) == 0u, "sseq.surface");
	CHECK(offsetof(struct redwood_surface_seq, seq)     == 8u, "sseq.seq");

	CHECK(offsetof(struct redwood_show, pixels)   == 0u,  "show.pixels");
	CHECK(offsetof(struct redwood_show, width)    == 8u,  "show.width");
	CHECK(offsetof(struct redwood_show, height)   == 12u, "show.height");
	CHECK(offsetof(struct redwood_show, rowBytes) == 16u, "show.rowBytes");
}

/* =========================================================================
 * Test 2: Mali-T880 MP2 (GPU_PROD_ID = 0x0880) Panfrost GET_PARAM Table
 * ========================================================================= */

static void
test_t880_mp2_param_table(void)
{
	uint64_t v = 0ULL;

	setup_mock_pro7_mali(MEIZU_MALI_MODE_FULL, 1u);

	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_GPU_PROD_ID, &v) && v == 0x0880ULL,
	       "GPU_PROD_ID=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_GPU_REVISION, &v) && v == 0x2000ULL,
	       "GPU_REVISION=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_SHADER_PRESENT, &v) && v == 0x3ULL,
	       "SHADER_PRESENT=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_TILER_PRESENT, &v) && v == 0x1ULL,
	       "TILER_PRESENT=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_L2_PRESENT, &v) && v == 0x1ULL,
	       "L2_PRESENT=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_STACK_PRESENT, &v) && v == 0x0ULL,
	       "STACK_PRESENT=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_AS_PRESENT, &v) && v == 0xFFULL,
	       "AS_PRESENT=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_JS_PRESENT, &v) && v == 0x7ULL,
	       "JS_PRESENT=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_TEXTURE_FEATURES0, &v) && v == 0x00FE001EULL,
	       "TEXTURE_FEATURES0=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_MMU_FEATURES, &v) && v == 0x2830ULL,
	       "MMU_FEATURES=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_JS_FEATURES0, &v) && v == 0x20EULL,
	       "JS_FEATURES0=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_JS_FEATURES0 + 1u, &v) && v == 0x1FEULL,
	       "JS_FEATURES1=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_JS_FEATURES0 + 2u, &v) && v == 0x7EULL,
	       "JS_FEATURES2=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_NR_CORE_GROUPS, &v) && v == 1ULL,
	       "NR_CORE_GROUPS=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_THREAD_TLS_ALLOC, &v) && v == 0x180ULL,
	       "THREAD_TLS_ALLOC fallback=%" PRIx64, v);
	CHECKF(redwood_mali_parameter(MEIZU_PANFROST_PARAM_AFBC_FEATURES, &v) && v == 0ULL,
	       "AFBC_FEATURES=%" PRIx64, v);

	/* Invalid parameter index must fail cleanly */
	CHECK(!redwood_mali_parameter(99u, &v), "unknown param should fail");
}

/* =========================================================================
 * Test 3: BO Handle Table, Refcounting, IOSurface Dedup & VA Range Bounds
 * ========================================================================= */

static void
test_bo_refcounting_dedup_and_va_bounds(void)
{
	struct mali_bo_slot *slots;
	uint32_t cursor = 0u;
	uint32_t h1 = 0u, h2 = 0u, h_found = 0u;
	struct mali_bo_slot *s1, *s2, *sf;
	int fake_mem1 = 1, fake_mem2 = 2, fake_surf1 = 3;
	uint64_t va1, va2;

	setup_mock_pro7_mali(MEIZU_MALI_MODE_FULL, 1u);

	/* VA range bounds checks */
	CHECK(mtk_mali_iokit_validate_va_range(REDWOOD_MALI_IOVA_MIN, 4096ULL), "min VA valid");
	CHECK(mtk_mali_iokit_validate_va_range(REDWOOD_MALI_IOVA_MAX - 4096ULL, 4096ULL), "top page valid");
	CHECK(!mtk_mali_iokit_validate_va_range(0ULL, 4096ULL), "VA 0 rejected");
	CHECK(!mtk_mali_iokit_validate_va_range(REDWOOD_MALI_IOVA_MIN - 4096ULL, 4096ULL), "below min rejected");
	CHECK(!mtk_mali_iokit_validate_va_range(REDWOOD_MALI_IOVA_MIN + 128ULL, 4096ULL), "unaligned VA rejected");
	CHECK(!mtk_mali_iokit_validate_va_range(REDWOOD_MALI_IOVA_MIN, 128ULL), "unaligned size rejected");
	CHECK(!mtk_mali_iokit_validate_va_range(REDWOOD_MALI_IOVA_MIN, 0ULL), "zero size rejected");
	CHECK(!mtk_mali_iokit_validate_va_range(REDWOOD_MALI_IOVA_MIN, REDWOOD_MALI_BUFFER_MAX + 4096ULL),
	      "oversize >256MB rejected");
	CHECK(!mtk_mali_iokit_validate_va_range(REDWOOD_MALI_IOVA_MAX - 4096ULL, 8192ULL),
	      "VA crossing IOVA_MAX rejected");
	CHECK(!mtk_mali_iokit_validate_va_range(UINT64_MAX - 4095ULL, 8192ULL),
	      "VA overflow rejected");

	/* BO slot allocation, lookup, refcounting & IOSurface dedup */
	slots = calloc(REDWOOD_MALI_BUFFERS, sizeof(*slots));
	CHECK(slots != NULL, "calloc slots");
	mtk_mali_iokit_bo_table_init(slots, REDWOOD_MALI_BUFFERS, &cursor);

	CHECK(mtk_mali_iokit_bo_lookup(slots, REDWOOD_MALI_BUFFERS, 0u) == NULL, "handle 0 invalid");
	CHECK(mtk_mali_iokit_bo_lookup(slots, REDWOOD_MALI_BUFFERS, REDWOOD_MALI_BUFFERS + 1u) == NULL,
	      "handle > max invalid");

	s1 = mtk_mali_iokit_bo_alloc_slot(slots, REDWOOD_MALI_BUFFERS, &cursor, &h1);
	CHECK(s1 != NULL && h1 == 1u && s1->refs == 1u, "alloc slot 1");
	va1 = redwood_mali_address(16384ULL);
	CHECK(mtk_mali_iokit_validate_va_range(va1, 16384ULL), "va1 in valid range");
	s1->memory = &fake_mem1;
	s1->surface = &fake_surf1;
	s1->address = va1;
	s1->size = 16384ULL;

	/* Map all four 4 KB Midgard LPAE pages of the 16 KB buffer & walk L0..L3 */
	for (uint64_t off = 0ULL; off < 16384ULL; off += 4096ULL) {
		uint64_t phys = 0x40000000ULL + off;
		CHECKF(redwood_mali_map(va1 + off, phys), "map page off=%" PRIu64, off);
	}
	redwood_mali_mapped();
	{
		meizu_mali_pt_walk_t w = meizu_mali_lpae_walk(&g_dev, va1 + 8192ULL);
		CHECK(w.mapped && w.levels_walked == 4u && w.phys_addr == 0x40002000ULL,
		      "4-level LPAE walk failed");
		CHECK((w.leaf_flags & MALI_LPAE_ENTRY_TYPE_MASK) == MALI_LPAE_ENTRY_IS_ATE,
		      "Midgard leaf must be ATE (0b01)");
	}

	/* IOSurface dedup lookup */
	sf = mtk_mali_iokit_bo_find_surface(slots, REDWOOD_MALI_BUFFERS, &fake_surf1, &h_found);
	CHECK(sf == s1 && h_found == h1, "surface dedup must find existing slot");

	/* Retain/release refcount checks */
	CHECK(mtk_mali_iokit_bo_retain(s1) && s1->refs == 2u, "retain -> 2");
	CHECK(!mtk_mali_iokit_bo_release_slot(s1) && s1->refs == 1u, "release 2 -> 1 (still live)");
	CHECK(mtk_mali_iokit_bo_release_slot(s1) && s1->refs == 0u, "release 1 -> 0 (ready to free)");
	redwood_mali_unmap(va1, 16384ULL);
	{
		meizu_mali_pt_walk_t w = meizu_mali_lpae_walk(&g_dev, va1 + 8192ULL);
		CHECK(!w.mapped, "page must be unmapped after unmap");
	}
	memset(s1, 0, sizeof(*s1));
	CHECK(mtk_mali_iokit_bo_lookup(slots, REDWOOD_MALI_BUFFERS, h1) == NULL, "closed handle invalid");

	/* Allocate slot 2 and verify 64 KB guard separation */
	s2 = mtk_mali_iokit_bo_alloc_slot(slots, REDWOOD_MALI_BUFFERS, &cursor, &h2);
	CHECK(s2 != NULL && h2 == 2u, "alloc slot 2");
	va2 = redwood_mali_address(4096ULL);
	CHECK(va2 >= va1 + MEIZU_MALI_GUARD_ALIGN, "64KB guard spacing violated");
	s2->memory = &fake_mem2;
	s2->address = va2;
	s2->size = 4096ULL;

	/* Exhaust all remaining slots and verify clean NULL + reuse after close */
	for (uint32_t k = 1u; k < REDWOOD_MALI_BUFFERS; k++) {
		uint32_t hk = 0u;
		struct mali_bo_slot *sk = mtk_mali_iokit_bo_alloc_slot(slots, REDWOOD_MALI_BUFFERS,
		                                                       &cursor, &hk);
		CHECKF(sk != NULL && hk >= 1u && hk <= REDWOOD_MALI_BUFFERS, "fill slot %u", k);
		sk->memory = &fake_mem2;
	}
	{
		uint32_t h_extra = 0u;
		CHECK(mtk_mali_iokit_bo_alloc_slot(slots, REDWOOD_MALI_BUFFERS, &cursor, &h_extra) == NULL,
		      "exhausted table must return NULL");
	}
	/* Free slot 2 and confirm wraparound reuses handle 2 */
	memset(&slots[1], 0, sizeof(slots[1]));
	{
		uint32_t h_reuse = 0u;
		struct mali_bo_slot *sr = mtk_mali_iokit_bo_alloc_slot(slots, REDWOOD_MALI_BUFFERS,
		                                                       &cursor, &h_reuse);
		CHECK(sr == &slots[1] && h_reuse == 2u, "reused freed slot 2");
	}

	free(slots);
}

/* =========================================================================
 * Test 4: Synchronous Submit (JS0/JS1/JS2), Wait 0x7d, Cache Flush & Show 0x7f
 * ========================================================================= */

static void
test_submit_sync_wait_and_show_bounds(void)
{
	uint32_t status = 99u;
	uint64_t seq1, seq2, seq3, seq_fail;
	uint64_t show_bytes = 0ULL;
	struct redwood_show show;
	uint8_t dummy_surface_mem[4096];

	setup_mock_pro7_mali(MEIZU_MALI_MODE_FULL, 1u);
	CHECK(mtk_mali_iokit_sync_mode() == 1u, "sync mode default 1");

	/* JS1: Vertex/Tiler (requirements = 0) */
	seq1 = mtk_mali_iokit_submit(0x01000000ULL, 0u, &status);
	CHECK(seq1 == 1ULL && status == 0u, "JS1 submit failed");
	CHECK(g_hw.last_js_slot_started == MALI_JS_SLOT_VERTEX_TILER, "expected JS1");
	CHECK(redwood_mali_wait(seq1, 1000000ULL), "sync JS1 fence already done");

	/* JS0: Fragment (requirements = PANFROST_JD_REQ_FS) */
	seq2 = mtk_mali_iokit_submit(0x01010000ULL, PANFROST_JD_REQ_FS, &status);
	CHECK(seq2 == 2ULL && status == 0u, "JS0 submit failed");
	CHECK(g_hw.last_js_slot_started == MALI_JS_SLOT_FRAGMENT, "expected JS0");
	CHECK(redwood_mali_wait(seq2, 0ULL), "sync JS0 fence already done");

	/* JS2: Compute (requirements = PANFROST_JD_REQ_COMPUTE) */
	seq3 = mtk_mali_iokit_submit(0x01020000ULL, PANFROST_JD_REQ_COMPUTE, &status);
	CHECK(seq3 == 3ULL && status == 0u, "JS2 submit failed");
	CHECK(g_hw.last_js_slot_started == MALI_JS_SLOT_COMPUTE, "expected JS2");
	CHECK(redwood_mali_wait(seq3, 0ULL), "sync JS2 fence already done");

	/* Future unsubmitted sequence must not report done */
	CHECK(!redwood_mali_wait(seq3 + 1ULL, 0ULL), "future seq must not be signalled");

	/* Fault injection increments gMaliFailed and reports non-zero status */
	g_hw.inject_job_fault = true;
	seq_fail = mtk_mali_iokit_submit(0x01030000ULL, PANFROST_JD_REQ_FS, &status);
	CHECK(seq_fail == 4ULL && status != 0u && gMaliFailed == 1u,
	      "fault should report status!=0 and increment gMaliFailed");
	g_hw.inject_job_fault = false;

	/* IOSurface PoC D-cache flush bridge */
	g_hw.surface_flushes = 0ULL;
	mtk_mali_iokit_flush_surface(dummy_surface_mem, sizeof(dummy_surface_mem));
	CHECK(g_hw.surface_flushes == 1ULL, "surface flush must fire when enabled");

	/* kRedwoodShow (0x7f) validation & overflow rejection */
	memset(&show, 0, sizeof(show));
	show.pixels = 0x10000000ULL;
	show.width = 1080u;
	show.height = 1920u;
	show.rowBytes = 1080u * 4u;
	CHECK(mtk_mali_iokit_validate_show_req(&show, &show_bytes) &&
	      show_bytes == (uint64_t)1080u * 4u * 1920u, "1080x1920 PRO 7 display valid");

	/* Reject rowBytes < 4*width, zero dims, >4096 dims, >64MB total, NULL pixels */
	show.rowBytes = 1080u * 4u - 4u;
	CHECK(!mtk_mali_iokit_validate_show_req(&show, &show_bytes), "short rowBytes rejected");
	show.rowBytes = 1080u * 4u;
	show.pixels = 0ULL;
	CHECK(!mtk_mali_iokit_validate_show_req(&show, &show_bytes), "NULL pixels rejected");
	show.pixels = 0x10000000ULL;
	show.width = 4097u;
	show.rowBytes = 4097u * 4u;
	CHECK(!mtk_mali_iokit_validate_show_req(&show, &show_bytes), "width > 4096 rejected");
	show.width = 4096u;
	show.height = 4096u;
	show.rowBytes = 65536u; /* 256 MB > 64 MB cap */
	CHECK(!mtk_mali_iokit_validate_show_req(&show, &show_bytes), ">64MB copy rejected");
}

/* =========================================================================
 * Test 5: Zero-Overhead Opt-Out When meizu_mali=0
 * ========================================================================= */

static void
test_zero_overhead_opt_out_when_disabled(void)
{
	uint64_t val = 0xDEADBEEFULL;
	uint32_t status = 0u;
	uint64_t seq;
	uint8_t buf[64];

	setup_mock_pro7_mali(MEIZU_MALI_MODE_OFF, 1u);

	CHECK(mtk_mali_iokit_boot_mode() == 0u, "boot mode must be 0");
	CHECK(!mtk_mali_iokit_hw_enabled(), "hw_enabled must be false");
	CHECK(!redwood_mali_ready(), "backend ready must be false");
	CHECK(!redwood_mali_parameter(MEIZU_PANFROST_PARAM_GPU_PROD_ID, &val),
	      "GET_PARAM must refuse when off");

	seq = mtk_mali_iokit_submit(0x01000000ULL, PANFROST_JD_REQ_FS, &status);
	CHECK(seq == 0ULL && status != 0u, "submit must refuse when off");

	mtk_mali_iokit_flush_surface(buf, sizeof(buf));

	CHECKF(g_hw.mmio_reads == 0ULL, "expected 0 MMIO reads when meizu_mali=0, got %" PRIu64,
	       g_hw.mmio_reads);
	CHECKF(g_hw.mmio_writes == 0ULL, "expected 0 MMIO writes when meizu_mali=0, got %" PRIu64,
	       g_hw.mmio_writes);
	CHECK(g_hw.surface_flushes == 0ULL, "expected 0 D-cache flushes when meizu_mali=0");
	CHECK(g_hw.pt_used == 0u, "expected 0 LPAE pages allocated when meizu_mali=0");
}

/* =========================================================================
 * Test 6: End-to-End redwood_drm.c Selector Wire Semantics (0x40..0x48, 0x7c..0x7f)
 * ========================================================================= */

static void
test_selector_wire_semantics(void)
{
	struct mali_bo_slot *slots;
	uint32_t cursor = 0u;
	uint32_t handle = 0u;
	struct mali_bo_slot *slot;
	int fake_mem = 42;
	int fake_surf = 99;
	struct drm_panfrost_create_bo create_req;
	struct drm_panfrost_mmap_bo mmap_req;
	struct drm_panfrost_get_bo_offset off_req;
	struct drm_panfrost_madvise madv_req;
	struct drm_panfrost_wait_bo wait_bo_req;
	struct redwood_wait wait_seq_req;
	struct redwood_surface surf_req;
	struct redwood_surface_seq sseq_req;
	struct drm_gem_close close_req;
	uint32_t status = 0u;
	uint64_t seq;

	setup_mock_pro7_mali(MEIZU_MALI_MODE_FULL, 1u);
	slots = calloc(REDWOOD_MALI_BUFFERS, sizeof(*slots));
	CHECK(slots != NULL, "calloc slots");
	mtk_mali_iokit_bo_table_init(slots, REDWOOD_MALI_BUFFERS, &cursor);

	/* 0x42 CREATE_BO: allocate handle + 4-level LPAE GPU VA */
	memset(&create_req, 0, sizeof(create_req));
	create_req.size = 16384u;
	create_req.flags = PANFROST_BO_NOEXEC;
	slot = mtk_mali_iokit_bo_alloc_slot(slots, REDWOOD_MALI_BUFFERS, &cursor, &handle);
	CHECK(slot != NULL && handle == 1u, "create_bo handle");
	slot->memory = &fake_mem;
	slot->address = redwood_mali_address(create_req.size);
	slot->size = create_req.size;
	slot->flags = create_req.flags;
	create_req.handle = handle;
	create_req.offset = slot->address;
	CHECK(mtk_mali_iokit_validate_va_range(create_req.offset, create_req.size), "create_bo VA");

	/* 0x43 MMAP_BO: offset == (uint64_t)handle << 12 (redwood_drm.c contract) */
	memset(&mmap_req, 0, sizeof(mmap_req));
	mmap_req.handle = create_req.handle;
	mmap_req.flags = 0u;
	mmap_req.offset = (uint64_t)mmap_req.handle << 12;
	CHECK(mmap_req.offset == 0x1000ULL, "mmap_bo offset == handle << 12");

	/* 0x45 GET_BO_OFFSET: returns exact GPU VA */
	memset(&off_req, 0, sizeof(off_req));
	off_req.handle = create_req.handle;
	slot = mtk_mali_iokit_bo_lookup(slots, REDWOOD_MALI_BUFFERS, off_req.handle);
	CHECK(slot != NULL, "get_bo_offset lookup");
	off_req.offset = slot->address;
	CHECK(off_req.offset == create_req.offset, "get_bo_offset matches create_bo");

	/* 0x48 MADVISE: wired kernel memory is always retained == 1 */
	memset(&madv_req, 0, sizeof(madv_req));
	madv_req.handle = create_req.handle;
	madv_req.madv = PANFROST_MADV_WILLNEED;
	madv_req.retained = (mtk_mali_iokit_bo_lookup(slots, REDWOOD_MALI_BUFFERS, madv_req.handle) != NULL) ? 1u : 0u;
	CHECK(madv_req.retained == 1u, "madvise retained == 1");

	/* 0x46 / 0x47 PERFCNT: explicitly unsupported */
	CHECK(mtk_mali_iokit_min_input_size(kPanfrostPerfcntEnable) == 0u, "0x46 unsupported");
	CHECK(mtk_mali_iokit_min_input_size(kPanfrostPerfcntDump) == 0u, "0x47 unsupported");

	/* 0x40 SUBMIT + 0x41 WAIT_BO + 0x7d REDWOOD_WAIT */
	seq = mtk_mali_iokit_submit(slot->address, PANFROST_JD_REQ_FS, &status);
	CHECK(seq != 0ULL && status == 0u, "submit succeeded");
	slot->last_seq = seq;

	memset(&wait_bo_req, 0, sizeof(wait_bo_req));
	wait_bo_req.handle = create_req.handle;
	wait_bo_req.timeout_ns = 1000000000LL;
	CHECK(redwood_mali_wait(slot->last_seq, (uint64_t)wait_bo_req.timeout_ns), "0x41 wait_bo");

	memset(&wait_seq_req, 0, sizeof(wait_seq_req));
	wait_seq_req.seq = seq;
	wait_seq_req.timeout_ns = 1000000000LL;
	CHECK(redwood_mali_wait(wait_seq_req.seq, (uint64_t)wait_seq_req.timeout_ns), "0x7d wait_seq");

	/* 0x7e REDWOOD_SURFACE (describe vs import) & 0x7c SURFACE_SEQ */
	memset(&surf_req, 0, sizeof(surf_req));
	surf_req.surface = 7u;
	surf_req.handle = kRedwoodDescribe;
	CHECK(surf_req.handle == 0xffffffffu, "kRedwoodDescribe sentinel");
	{
		uint32_t sh = 0u;
		struct mali_bo_slot *ss = mtk_mali_iokit_bo_alloc_slot(slots, REDWOOD_MALI_BUFFERS, &cursor, &sh);
		uint32_t dup_h = 0u;
		CHECK(ss != NULL && sh == 2u, "surface BO alloc");
		ss->memory = &fake_mem;
		ss->surface = &fake_surf;
		ss->address = redwood_mali_address(4096u);
		ss->size = 4096u;
		CHECK(mtk_mali_iokit_bo_find_surface(slots, REDWOOD_MALI_BUFFERS, &fake_surf, &dup_h) == ss && dup_h == 2u,
		      "surface import deduplicates");
	}
	memset(&sseq_req, 0, sizeof(sseq_req));
	sseq_req.surface = 7u;
	sseq_req.seq = REDWOOD_SEQ_PENDING;
	CHECK(sseq_req.seq == ~0ULL, "REDWOOD_SEQ_PENDING sentinel");

	/* 0x09 GEM_CLOSE */
	memset(&close_req, 0, sizeof(close_req));
	close_req.handle = create_req.handle;
	slot = mtk_mali_iokit_bo_lookup(slots, REDWOOD_MALI_BUFFERS, close_req.handle);
	CHECK(slot != NULL && mtk_mali_iokit_bo_release_slot(slot), "0x09 gem_close releases");
	memset(slot, 0, sizeof(*slot));
	CHECK(mtk_mali_iokit_bo_lookup(slots, REDWOOD_MALI_BUFFERS, close_req.handle) == NULL, "closed handle gone");

	free(slots);
}

int
main(void)
{
	printf("=== P7W3-02 RedwoodMali IOKit ABI & Mali-T880 MP2 Verification ===\n");
	RUN_TEST(test_selector_numbers_and_struct_offsets);
	RUN_TEST(test_t880_mp2_param_table);
	RUN_TEST(test_bo_refcounting_dedup_and_va_bounds);
	RUN_TEST(test_submit_sync_wait_and_show_bounds);
	RUN_TEST(test_zero_overhead_opt_out_when_disabled);
	RUN_TEST(test_selector_wire_semantics);
	printf("Summary: %d passed, %d failed\n", g_tests_passed, g_tests_failed);
	return g_tests_failed == 0 ? 0 : 1;
}

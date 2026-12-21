/*
 * Track F44-01 Host C11 ASan+UBSan Verification Suite.
 *
 * Tests vayu_venus_f44_logic.h exhaustively:
 *   1. SM8150 HFI shared-memory layout alignment & zero SFR/UC collision
 *   2. Apps-SMMU 4 KiB L3 page-index math for 3 MiB standalone & 3 MiB + 32/48/64 MiB pool
 *   3. Early XNU-12377 Normal-NC carveout bounds, opt-in default=0, and ZERO WB physmap alias
 *   4. VIDC_CTRL_INIT arg0 classification & mandatory show_sfr() on every timeout/error
 *   5. shared_for_device()/shared_for_cpu() NC dsb-sy-only vs WB cache-sync & overflow rejection
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "vayu_venus_f44_logic.h"

static uint64_t g_checks = 0;
static uint64_t g_failures = 0;

#define CHECK(expr) do { \
	g_checks++; \
	if (!(expr)) { \
		g_failures++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); \
	} \
} while (0)

static void
test_layout_and_boot_regs(void)
{
	struct vayu_venus_f44_layout l = vayu_venus_f44_default_layout();
	struct vayu_venus_f44_boot_regs r = vayu_venus_f44_compute_boot_regs(&l);

	CHECK(vayu_venus_f44_validate_layout(&l, &r));
	CHECK(l.iova_base == 0x25800000ULL);
	CHECK(l.table_off == 0x0U);
	CHECK(l.table_bytes == 0xc0U);
	CHECK(l.queues_off == 0xc0U);
	CHECK(l.queue_count == 3U);
	CHECK(l.queue_bytes == 0xc8000U);
	CHECK(l.sfr_off == 0x259000U);
	CHECK(l.sfr_bytes == 0x1000U);
	CHECK(l.qdss_off == 0x25a000U);
	CHECK(l.shared_bytes == 0x300000U);
	CHECK(l.pool_iova == 0x25b00000ULL);

	/* Boot register exact Linux hfi_venus.c values */
	CHECK(r.uc_region_addr == 0x25800000U);
	CHECK(r.uc_region_size == 0x00300000U);
	CHECK(r.sciacmdarg2 == 0x25800000U);
	CHECK(r.sciacmdarg1 == 1U);
	CHECK(r.sfr_addr == 0x25a59000U);
	CHECK(r.sfr_addr != r.uc_region_addr);
	CHECK(r.wrapper_intr_mask == 0x8U);
	CHECK(r.clear_arg0_first == 1U);

	/* Zero overlap between table, 3 queues, SFR, QDSS */
	uint32_t q0_start = l.queues_off;
	uint32_t q1_start = q0_start + l.queue_bytes;
	uint32_t q2_start = q1_start + l.queue_bytes;
	uint32_t q2_end   = q2_start + l.queue_bytes;
	CHECK(q0_start == 0xc0U);
	CHECK(q1_start == 0xc80c0U);
	CHECK(q2_start == 0x1900c0U);
	CHECK(q2_end == 0x2580c0U);
	CHECK(l.sfr_off >= q2_end);
	CHECK(l.sfr_off + l.sfr_bytes <= l.qdss_off);
	CHECK(l.qdss_off + l.qdss_bytes <= l.shared_bytes);

	/* Negative regression tests: old i27-f43 (table @ 0x1000, SFR @ 0x0) MUST FAIL */
	struct vayu_venus_f44_layout bad_f43 = l;
	bad_f43.sfr_off = 0x0U;
	bad_f43.table_off = 0x1000U;
	bad_f43.queues_off = 0x10c0U;
	bad_f43.shared_bytes = 0x2600000U;
	bad_f43.pool_iova = bad_f43.iova_base + bad_f43.shared_bytes;
	struct vayu_venus_f44_boot_regs bad_f43_regs = vayu_venus_f44_compute_boot_regs(&bad_f43);
	CHECK(!vayu_venus_f44_validate_layout(&bad_f43, &bad_f43_regs));

	/* Negative regression test: old i27-f43b (UC_REGION_ADDR == SFR_ADDR == 0x25800000 != ARG2) MUST FAIL */
	struct vayu_venus_f44_boot_regs bad_f43b_regs = r;
	bad_f43b_regs.sfr_addr = bad_f43b_regs.uc_region_addr;
	CHECK(!vayu_venus_f44_validate_layout(&l, &bad_f43b_regs));

	struct vayu_venus_f44_boot_regs bad_arg2 = r;
	bad_arg2.sciacmdarg2 = 0x25801000U;
	CHECK(!vayu_venus_f44_validate_layout(&l, &bad_arg2));

	/* Negative test: misaligned IOVA base or wrong intr_mask */
	struct vayu_venus_f44_layout bad_iova = l;
	bad_iova.iova_base = 0x25801000ULL;
	CHECK(!vayu_venus_f44_validate_layout(&bad_iova, &r));

	struct vayu_venus_f44_boot_regs bad_mask = r;
	bad_mask.wrapper_intr_mask = 0x0U;
	CHECK(!vayu_venus_f44_validate_layout(&l, &bad_mask));
}

static void
test_smmu_l3_math(void)
{
	const uint64_t shared_pa = 0x1ffc00000ULL; /* 2 MiB-aligned NC carveout */
	const uint64_t pool_pa   = 0x180000000ULL;
	struct vayu_venus_f44_smmu_plan plan;

	/* Case 1: M1 standalone — 3 MiB (768 pages, NOT a multiple of 512!), pool_bytes = 0 */
	CHECK(vayu_venus_f44_smmu_plan_init(VAYU_VENUS_F44_IOVA, shared_pa,
	    VAYU_VENUS_F44_SHARED_BYTES, 0ULL, 0ULL, &plan));
	CHECK(plan.l1_index == 0U);
	CHECK(plan.l2_start == 300U); /* 0x25800000 >> 21 */
	CHECK(plan.thirds == 2U);     /* ceil(3 MiB / 2 MiB) = 2 */
	CHECK(plan.shared_pages == 768U);
	CHECK(plan.pool_pages == 0U);
	CHECK(plan.total_pages == 768U);
	CHECK(plan.table_bytes_raw == (2ULL + 2ULL) * 4096ULL);

	/* Verify every single PTE in L3 tables t=0, t=1 */
	for (uint32_t t = 0; t < plan.thirds; t++) {
		for (uint32_t p = 0; p < 512U; p++) {
			uint64_t iova = 0, phys = 0;
			bool mapped = vayu_venus_f44_smmu_pte_phys(&plan, shared_pa, 0ULL,
			    t, p, &iova, &phys, VAYU_VENUS_F44_IOVA);
			uint32_t idx = t * 512U + p;
			if (idx < 768U) {
				CHECK(mapped);
				CHECK(iova == VAYU_VENUS_F44_IOVA + 4096ULL * idx);
				CHECK(phys == shared_pa + 4096ULL * idx);
			} else {
				/* t=1, p=256..511 MUST remain unmapped (PTE = 0) */
				CHECK(!mapped);
			}
		}
	}

	/* Case 2: M2/M3 — 3 MiB shared (768 pages) + 64 MiB pool (16384 pages) = 67 MiB (17152 pages) */
	const uint64_t pool_sizes[] = { 0x2000000ULL, 0x3000000ULL, 0x4000000ULL }; /* 32, 48, 64 MiB */
	for (size_t s = 0; s < sizeof(pool_sizes) / sizeof(pool_sizes[0]); s++) {
		uint64_t psz = pool_sizes[s];
		CHECK(vayu_venus_f44_smmu_plan_init(VAYU_VENUS_F44_IOVA, shared_pa,
		    VAYU_VENUS_F44_SHARED_BYTES, pool_pa, psz, &plan));
		CHECK(plan.l1_index == 0U);
		CHECK(plan.l2_start == 300U);
		CHECK(plan.shared_pages == 768U);
		CHECK(plan.pool_pages == (uint32_t)(psz >> 12));
		CHECK(plan.total_pages == 768U + (uint32_t)(psz >> 12));
		CHECK(plan.l2_start + plan.thirds <= 512U);

		if (psz == 0x4000000ULL) {
			CHECK(plan.thirds == 34U); /* ceil(67 MiB / 2 MiB) = 34 */
			CHECK(plan.total_pages == 17152U);
		}

		/* Verify EVERY single PTE across all L3 tables, especially the seam at t=1, p=255->256 */
		uint64_t seam_iova = 0, seam_phys = 0;
		CHECK(vayu_venus_f44_smmu_pte_phys(&plan, shared_pa, pool_pa, 1U, 255U,
		    &seam_iova, &seam_phys, VAYU_VENUS_F44_IOVA));
		CHECK(seam_iova == 0x25aff000ULL);
		CHECK(seam_phys == shared_pa + 0x2ff000ULL);

		CHECK(vayu_venus_f44_smmu_pte_phys(&plan, shared_pa, pool_pa, 1U, 256U,
		    &seam_iova, &seam_phys, VAYU_VENUS_F44_IOVA));
		CHECK(seam_iova == VAYU_VENUS_F44_POOL_IOVA); /* exact 0x25b00000! */
		CHECK(seam_phys == pool_pa);

		for (uint32_t t = 0; t < plan.thirds; t++) {
			for (uint32_t p = 0; p < 512U; p++) {
				uint64_t iova = 0, phys = 0;
				bool mapped = vayu_venus_f44_smmu_pte_phys(&plan, shared_pa, pool_pa,
				    t, p, &iova, &phys, VAYU_VENUS_F44_IOVA);
				uint32_t idx = t * 512U + p;
				if (idx < plan.shared_pages) {
					CHECK(mapped);
					CHECK(iova == VAYU_VENUS_F44_IOVA + 4096ULL * idx);
					CHECK(phys == shared_pa + 4096ULL * idx);
				} else if (idx < plan.total_pages) {
					CHECK(mapped);
					CHECK(iova == VAYU_VENUS_F44_POOL_IOVA + 4096ULL * (idx - plan.shared_pages));
					CHECK(phys == pool_pa + 4096ULL * (idx - plan.shared_pages));
				} else {
					CHECK(!mapped);
				}
			}
		}
	}

	/* Negative SMMU tests: misaligned IOVA, unaligned PA/bytes, L2 table overflow past 1 GiB, u64 wrap */
	CHECK(!vayu_venus_f44_smmu_plan_init(0x25900000ULL, shared_pa, 0x300000ULL, 0ULL, 0ULL, &plan));
	CHECK(!vayu_venus_f44_smmu_plan_init(VAYU_VENUS_F44_IOVA, shared_pa + 0x100ULL, 0x300000ULL, 0ULL, 0ULL, &plan));
	CHECK(!vayu_venus_f44_smmu_plan_init(VAYU_VENUS_F44_IOVA, shared_pa, 0x300100ULL, 0ULL, 0ULL, &plan));
	CHECK(!vayu_venus_f44_smmu_plan_init(VAYU_VENUS_F44_IOVA, 0ULL, 0x300000ULL, 0ULL, 0ULL, &plan));
	CHECK(!vayu_venus_f44_smmu_plan_init(VAYU_VENUS_F44_IOVA, shared_pa, 0x300000ULL, 0ULL, 0x4000000ULL, &plan));
	/* Crossing 1 GiB boundary from 0x25800000: 0x40000000 - 0x25800000 = 0x1a800000 (424 MiB) */
	CHECK(!vayu_venus_f44_smmu_plan_init(VAYU_VENUS_F44_IOVA, shared_pa, 0x300000ULL, pool_pa, 0x1b000000ULL, &plan));
	CHECK(!vayu_venus_f44_smmu_plan_init(VAYU_VENUS_F44_IOVA, UINT64_MAX - 0x1000ULL, 0x300000ULL, 0ULL, 0ULL, &plan));
}

static void
test_nc_carveout_and_zero_wb_alias(void)
{
	struct vayu_venus_f44_nc_carveout_res res;

	/* 1. Default opt-in = false MUST do nothing */
	CHECK(!vayu_venus_f44_nc_carveout(0x100000000ULL, 0x100000000ULL, 0x108000000ULL, false, &res));
	CHECK(!res.active);
	CHECK(res.carve_pa == 0ULL);
	CHECK(res.carve_size == 0ULL);
	CHECK(res.new_mem_size == 0x100000000ULL);

	/* 2. Typical vayu 4 GiB / 6 GiB / 2.5 GiB windows with vayu_venus_nc=1 */
	const struct {
		uint64_t phys_base;
		uint64_t mem_size;
		uint64_t top_kern;
		uint64_t expect_pa;
	} cases[] = {
		/* 32 MiB-aligned top (carve_pa falls at +28 MiB inside last 32 MiB twig -> L3 split!) */
		{ 0x100000000ULL, 0x100000000ULL, 0x106000000ULL, 0x1ffc00000ULL },
		/* Exact 32 MiB + 4 MiB top (carve_pa falls exactly on 32 MiB L2 boundary!) */
		{ 0x100000000ULL, 0x100400000ULL, 0x106000000ULL, 0x200000000ULL },
		/* Non-2 MiB-aligned top (16 KiB-aligned + 0x100000 slack above 2 MiB boundary) */
		{ 0x80000000ULL,  0x80100000ULL,  0x84000000ULL,  0xffc00000ULL },
		/* Non-32 MiB-aligned base (e.g. 0x80800000 + 0x7f800000 = 0x100000000) */
		{ 0x80800000ULL,  0x7f800000ULL,  0x84000000ULL,  0xffc00000ULL },
		/* 6 GiB RAM above 4 GiB */
		{ 0x100000000ULL, 0x180000000ULL, 0x108000000ULL, 0x27fc00000ULL },
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		CHECK(vayu_venus_f44_nc_carveout(cases[i].phys_base, cases[i].mem_size,
		    cases[i].top_kern, true, &res));
		CHECK(res.active);
		CHECK(res.carve_pa == cases[i].expect_pa);
		CHECK(res.carve_size == VAYU_VENUS_F44_NC_CARVEOUT_BYTES);
		CHECK((res.carve_pa & (VAYU_VENUS_F44_NC_CARVEOUT_ALIGN - 1ULL)) == 0ULL);
		CHECK((res.carve_pa & VAYU_VENUS_F44_XNU_PAGE_MASK) == 0ULL);
		CHECK(res.carve_size >= VAYU_VENUS_F44_SHARED_BYTES);
		CHECK(res.carve_size <= VAYU_VENUS_F44_HANDOFF_MAX_BYTES);
		CHECK(res.new_avail_end == res.carve_pa);
		CHECK(res.new_mem_size == res.carve_pa - cases[i].phys_base);
		CHECK((res.new_mem_size & VAYU_VENUS_F44_XNU_PAGE_MASK) == 0ULL);

		/* CRITICAL: prove ZERO WB L2-block or L3-page physmap overlap after shrinking avail_end! */
		CHECK(!vayu_venus_f44_physmap_overlaps(cases[i].phys_base, res.new_avail_end,
		    res.carve_pa, res.carve_size));
		/* Contrast: BEFORE shrinking avail_end, the physmap WOULD have overlapped (proving test sensitivity) */
		CHECK(vayu_venus_f44_physmap_overlaps(cases[i].phys_base,
		    cases[i].phys_base + cases[i].mem_size, res.carve_pa, res.carve_size));
		/* Last managed page right below carve_pa MUST still be mapped in physmap */
		CHECK(vayu_venus_f44_physmap_overlaps(cases[i].phys_base, res.new_avail_end,
		    res.carve_pa - VAYU_VENUS_F44_XNU_PAGE_SIZE, VAYU_VENUS_F44_XNU_PAGE_SIZE));
	}

	/* 3. Guardrail rejections: insufficient headroom (< 64 MiB), bad alignment, wraparound */
	CHECK(!vayu_venus_f44_nc_carveout(0x100000000ULL, 0x04400000ULL, 0x100100000ULL, true, &res)); /* only 63 MiB headroom */
	CHECK(!vayu_venus_f44_nc_carveout(0x100000000ULL, 0x04000000ULL, 0x101000000ULL, true, &res));
	CHECK(!vayu_venus_f44_nc_carveout(0x100000000ULL, 0ULL,          0x100000000ULL, true, &res));
	CHECK(!vayu_venus_f44_nc_carveout(0x100001000ULL, 0x20000000ULL, 0x104000000ULL, true, &res)); /* not 16K aligned */
	CHECK(!vayu_venus_f44_nc_carveout(UINT64_MAX - 0x10000ULL, 0x20000000ULL, 0x100000000ULL, true, &res));
}

static void
test_vidc_ctrl_init_and_sync_barriers(void)
{
	/* VIDC_CTRL_INIT classification */
	struct vayu_venus_f44_init_outcome o;

	o = vayu_venus_f44_classify_init_arg0(1U);
	CHECK(o.status == VAYU_VENUS_F44_INIT_OK && !o.call_show_sfr && !o.call_regs_dump);

	o = vayu_venus_f44_classify_init_arg0(0U);
	CHECK(o.status == VAYU_VENUS_F44_INIT_TIMEOUT && o.call_show_sfr && o.call_regs_dump);

	o = vayu_venus_f44_classify_init_arg0(0xffffffffU);
	CHECK(o.status == VAYU_VENUS_F44_INIT_TIMEOUT && o.call_show_sfr && o.call_regs_dump);

	o = vayu_venus_f44_classify_init_arg0(0x4U);
	CHECK(o.status == VAYU_VENUS_F44_INIT_BAD_UC_REGION && o.call_show_sfr && o.call_regs_dump);

	o = vayu_venus_f44_classify_init_arg0(0x5U);
	CHECK(o.status == VAYU_VENUS_F44_INIT_BAD_UC_REGION && o.call_show_sfr && o.call_regs_dump);

	o = vayu_venus_f44_classify_init_arg0(0x2U);
	CHECK(o.status == VAYU_VENUS_F44_INIT_FW_ERROR && o.call_show_sfr && o.call_regs_dump);

	o = vayu_venus_f44_classify_init_arg0(0x80U);
	CHECK(o.status == VAYU_VENUS_F44_INIT_FW_ERROR && o.call_show_sfr && o.call_regs_dump);

	/* Sync / barrier planning: WB mode vs NC mode */
	const uint64_t kva = 0xfffffe0010000000ULL;
	struct vayu_venus_f44_sync_plan sp;

	/* queues_alloc() full initial sync: [0, VENUS_SFR_OFF + VENUS_SFR_BYTES) = [0, 0x25a000) */
	sp = vayu_venus_f44_plan_sync(kva, VAYU_VENUS_F44_SHARED_BYTES, false,
	    0U, VAYU_VENUS_F44_SFR_OFF + VAYU_VENUS_F44_SFR_BYTES);
	CHECK(sp.kind == VAYU_VENUS_F44_SYNC_DMA_CACHE_OP);
	CHECK(sp.line_start == 0ULL);
	CHECK(sp.line_end == 0x25a000ULL);

	/* Same call in NC mode -> pure dsb sy (ZERO dc cvac/civac!) */
	sp = vayu_venus_f44_plan_sync(kva, VAYU_VENUS_F44_SHARED_BYTES, true,
	    0U, VAYU_VENUS_F44_SFR_OFF + VAYU_VENUS_F44_SFR_BYTES);
	CHECK(sp.kind == VAYU_VENUS_F44_SYNC_DSB_SY_ONLY);
	CHECK(sp.line_start == 0ULL);
	CHECK(sp.line_end == 0x25a000ULL);

	/* Table sync (0x0, 0xc0) in NC mode -> pure dsb sy (protects adjacent read_idx/write_idx!) */
	sp = vayu_venus_f44_plan_sync(kva, VAYU_VENUS_F44_SHARED_BYTES, true,
	    VAYU_VENUS_F44_TABLE_OFF, VAYU_VENUS_F44_TABLE_BYTES);
	CHECK(sp.kind == VAYU_VENUS_F44_SYNC_DSB_SY_ONLY);
	CHECK(sp.line_start == 0ULL);
	CHECK(sp.line_end == 0xc0ULL);

	/* SFR sync (0x259000, 0x1000) in WB and NC modes */
	sp = vayu_venus_f44_plan_sync(kva, VAYU_VENUS_F44_SHARED_BYTES, false,
	    VAYU_VENUS_F44_SFR_OFF, VAYU_VENUS_F44_SFR_BYTES);
	CHECK(sp.kind == VAYU_VENUS_F44_SYNC_DMA_CACHE_OP);
	CHECK(sp.line_start == 0x259000ULL);
	CHECK(sp.line_end == 0x25a000ULL);

	/* Sub-line ring word sync rounds to 64B line in WB, pure dsb sy in NC */
	sp = vayu_venus_f44_plan_sync(kva, VAYU_VENUS_F44_SHARED_BYTES, false, 0xc4U, 4U);
	CHECK(sp.kind == VAYU_VENUS_F44_SYNC_DMA_CACHE_OP);
	CHECK(sp.line_start == 0xc0ULL);
	CHECK(sp.line_end == 0x100ULL);

	sp = vayu_venus_f44_plan_sync(kva, VAYU_VENUS_F44_SHARED_BYTES, true, 0xc4U, 4U);
	CHECK(sp.kind == VAYU_VENUS_F44_SYNC_DSB_SY_ONLY);

	/* Out-of-bounds, null KVA, and overflow rejections */
	sp = vayu_venus_f44_plan_sync(0ULL, VAYU_VENUS_F44_SHARED_BYTES, true, 0U, 0xc0U);
	CHECK(sp.kind == VAYU_VENUS_F44_SYNC_REJECT);

	sp = vayu_venus_f44_plan_sync(kva, VAYU_VENUS_F44_SHARED_BYTES, true,
	    VAYU_VENUS_F44_SHARED_BYTES, 4U);
	CHECK(sp.kind == VAYU_VENUS_F44_SYNC_REJECT);

	sp = vayu_venus_f44_plan_sync(kva, VAYU_VENUS_F44_SHARED_BYTES, false,
	    0x100U, UINT64_MAX - 0x10ULL);
	CHECK(sp.kind == VAYU_VENUS_F44_SYNC_REJECT);
}

int
main(void)
{
	test_layout_and_boot_regs();
	test_smmu_l3_math();
	test_nc_carveout_and_zero_wb_alias();
	test_vidc_ctrl_init_and_sync_barriers();

	printf("F44-01 host test suite: %" PRIu64 " checks, %" PRIu64 " failures\n",
	    g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}

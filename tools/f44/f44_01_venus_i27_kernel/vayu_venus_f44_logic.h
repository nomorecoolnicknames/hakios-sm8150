/*
 * Copyright (c) 2026 HakiOS (vayu port). All rights reserved.
 *
 * Track F44-01: SM8150 Venus VIDC_CTRL_INIT Layout + XNU-12377 Alias-Free
 * Normal-NC HFI (`vayu_wcomb_handoff`) pure freestanding C11 logic.
 *
 * Zero kernel headers, zero global mutable state: every invariant checked by
 * host ASan+UBSan tests (test_f44_01.c) mirrors the exact arithmetic patched
 * into:
 *   - bsd/dev/vayu_venus.c
 *   - osfmk/arm64/arm_vm_init.c
 *   - osfmk/arm/pmap/pmap.c
 */
#ifndef _VAYU_VENUS_F44_LOGIC_H_
#define _VAYU_VENUS_F44_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- SM8150 Venus HFI shared-memory layout (matches Linux hfi_venus.c) ---- */

#define VAYU_VENUS_F44_IOVA                 0x25800000ULL   /* 1 MiB & 2 MiB aligned */
#define VAYU_VENUS_F44_TABLE_OFF            0x0U
#define VAYU_VENUS_F44_TABLE_BYTES          0xc0U           /* 0x18 + 3 * 0x38 */
#define VAYU_VENUS_F44_QHDR_OFF             0x18U
#define VAYU_VENUS_F44_QHDR_BYTES           0x38U
#define VAYU_VENUS_F44_QUEUE_COUNT          3U
#define VAYU_VENUS_F44_QUEUE_BYTES          0xc8000U        /* 1024 * 50 * 16 */
#define VAYU_VENUS_F44_QUEUES_OFF           (VAYU_VENUS_F44_TABLE_OFF + VAYU_VENUS_F44_TABLE_BYTES)
#define VAYU_VENUS_F44_QUEUE_AREA_BYTES \
	((VAYU_VENUS_F44_QUEUES_OFF + VAYU_VENUS_F44_QUEUE_COUNT * VAYU_VENUS_F44_QUEUE_BYTES + 0xfffU) & ~0xfffU)
#define VAYU_VENUS_F44_SFR_OFF              VAYU_VENUS_F44_QUEUE_AREA_BYTES /* 0x259000 */
#define VAYU_VENUS_F44_SFR_BYTES            0x1000U
#define VAYU_VENUS_F44_QDSS_OFF             (VAYU_VENUS_F44_SFR_OFF + VAYU_VENUS_F44_SFR_BYTES) /* 0x25a000 */
#define VAYU_VENUS_F44_QDSS_BYTES           0x1000U
#define VAYU_VENUS_F44_SHARED_BYTES         0x300000U       /* 3 MiB = Linux SHARED_QSIZE */
#define VAYU_VENUS_F44_POOL_IOVA            (VAYU_VENUS_F44_IOVA + VAYU_VENUS_F44_SHARED_BYTES) /* 0x25b00000 */
#define VAYU_VENUS_F44_DMA_LINE             64U

/* Linux hfi_venus_io.h: bit 3 = A2HVCODEC masked; A2HCPU (bit 2) & A2HWD (bit 4) unmasked */
#define VAYU_VENUS_F44_WRAPPER_INTR_MASK_BOOT 0x8U

/* Early kernel Normal-NC carveout for vayu_venus_nc=1 (opt-in, default 0) */
#define VAYU_VENUS_F44_NC_CARVEOUT_BYTES    0x400000ULL     /* 4 MiB */
#define VAYU_VENUS_F44_NC_CARVEOUT_ALIGN    0x200000ULL     /* 2 MiB */
#define VAYU_VENUS_F44_NC_MIN_HEADROOM      0x4000000ULL    /* 64 MiB above topOfKernelData */
#define VAYU_VENUS_F44_XNU_PAGE_SIZE        0x4000ULL       /* 16 KiB CPU page */
#define VAYU_VENUS_F44_XNU_PAGE_MASK        (VAYU_VENUS_F44_XNU_PAGE_SIZE - 1ULL)
#define VAYU_VENUS_F44_XNU_L2_TWIG_SIZE     0x2000000ULL    /* 32 MiB ARM64 16K-granule L2 block */
#define VAYU_VENUS_F44_HANDOFF_MAX          4U
#define VAYU_VENUS_F44_HANDOFF_MAX_BYTES    (64ULL << 20)

/* Apps-SMMU 4 KiB granule PTE constants */
#define VAYU_VENUS_F44_SMMU_PAGE_SIZE       0x1000ULL
#define VAYU_VENUS_F44_SMMU_L2_SPAN         0x200000ULL     /* 512 * 4 KiB = 2 MiB */
#define VAYU_VENUS_F44_SMMU_L2_ENTRIES      512U
#define VAYU_VENUS_F44_SMMU_L3_ENTRIES      512U

/* Compile-time self-checks matching Linux hfi_venus.c exact arithmetic */
_Static_assert(VAYU_VENUS_F44_TABLE_OFF == 0x0U, "table must start at offset 0");
_Static_assert(VAYU_VENUS_F44_QUEUES_OFF == 0xc0U, "queues must start at 0xc0");
_Static_assert(VAYU_VENUS_F44_QUEUE_AREA_BYTES == 0x259000U, "aligned queue area must be 0x259000");
_Static_assert(VAYU_VENUS_F44_SFR_OFF == 0x259000U, "SFR must start at 0x259000");
_Static_assert(VAYU_VENUS_F44_QDSS_OFF == 0x25a000U, "QDSS must start at 0x25a000");
_Static_assert(VAYU_VENUS_F44_SHARED_BYTES == 0x300000U, "SHARED_QSIZE must be 3 MiB");
_Static_assert(VAYU_VENUS_F44_POOL_IOVA == 0x25b00000ULL, "pool IOVA must be 0x25b00000");
_Static_assert((VAYU_VENUS_F44_IOVA & 0x1fffffULL) == 0ULL, "VENUS_IOVA must be 2 MiB aligned");
_Static_assert((VAYU_VENUS_F44_NC_CARVEOUT_BYTES >= VAYU_VENUS_F44_SHARED_BYTES),
    "NC carveout must cover VENUS_SHARED_BYTES");

/* ---- 1. Layout & Boot-Register Validation ---- */

struct vayu_venus_f44_layout {
	uint64_t iova_base;
	uint32_t table_off;
	uint32_t table_bytes;
	uint32_t queues_off;
	uint32_t queue_count;
	uint32_t queue_bytes;
	uint32_t sfr_off;
	uint32_t sfr_bytes;
	uint32_t qdss_off;
	uint32_t qdss_bytes;
	uint32_t shared_bytes;
	uint64_t pool_iova;
};

struct vayu_venus_f44_boot_regs {
	uint32_t uc_region_addr;
	uint32_t uc_region_size;
	uint32_t sciacmdarg2;
	uint32_t sciacmdarg1;
	uint32_t sfr_addr;
	uint32_t wrapper_intr_mask;
	uint32_t clear_arg0_first;
};

static inline struct vayu_venus_f44_layout
vayu_venus_f44_default_layout(void)
{
	struct vayu_venus_f44_layout l;

	l.iova_base    = VAYU_VENUS_F44_IOVA;
	l.table_off    = VAYU_VENUS_F44_TABLE_OFF;
	l.table_bytes  = VAYU_VENUS_F44_TABLE_BYTES;
	l.queues_off   = VAYU_VENUS_F44_QUEUES_OFF;
	l.queue_count  = VAYU_VENUS_F44_QUEUE_COUNT;
	l.queue_bytes  = VAYU_VENUS_F44_QUEUE_BYTES;
	l.sfr_off      = VAYU_VENUS_F44_SFR_OFF;
	l.sfr_bytes    = VAYU_VENUS_F44_SFR_BYTES;
	l.qdss_off     = VAYU_VENUS_F44_QDSS_OFF;
	l.qdss_bytes   = VAYU_VENUS_F44_QDSS_BYTES;
	l.shared_bytes = VAYU_VENUS_F44_SHARED_BYTES;
	l.pool_iova    = VAYU_VENUS_F44_POOL_IOVA;
	return l;
}

static inline struct vayu_venus_f44_boot_regs
vayu_venus_f44_compute_boot_regs(const struct vayu_venus_f44_layout *l)
{
	struct vayu_venus_f44_boot_regs r;
	uint32_t table_iova = (uint32_t)(l->iova_base + l->table_off);
	uint32_t sfr_iova   = (uint32_t)(l->iova_base + l->sfr_off);

	r.uc_region_addr    = table_iova;
	r.uc_region_size    = l->shared_bytes;
	r.sciacmdarg2       = table_iova;
	r.sciacmdarg1       = 1U;
	r.sfr_addr          = sfr_iova;
	r.wrapper_intr_mask = VAYU_VENUS_F44_WRAPPER_INTR_MASK_BOOT;
	r.clear_arg0_first  = 1U;
	return r;
}

static inline bool
vayu_venus_f44_validate_layout(const struct vayu_venus_f44_layout *l,
    const struct vayu_venus_f44_boot_regs *r)
{
	uint64_t queues_end, sfr_end, qdss_end, table_iova, sfr_iova;

	if (l == NULL || r == NULL) {
		return false;
	}
	/* 32-bit firmware IOVA space & 1 MiB / 2 MiB base alignment */
	if (l->iova_base == 0ULL || (l->iova_base >> 32) != 0ULL) {
		return false;
	}
	if ((l->iova_base & 0x1fffffULL) != 0ULL) {
		return false;
	}
	/* Table at offset 0 -> UC_REGION_ADDR == CPU_CS_SCIACMDARG2 == 1 MiB-aligned table IOVA */
	if (l->table_off != 0U || l->table_bytes != VAYU_VENUS_F44_TABLE_BYTES) {
		return false;
	}
	if ((l->table_off % VAYU_VENUS_F44_DMA_LINE) != 0U ||
	    (l->table_bytes % VAYU_VENUS_F44_DMA_LINE) != 0U ||
	    (l->queues_off % VAYU_VENUS_F44_DMA_LINE) != 0U ||
	    (l->sfr_off % VAYU_VENUS_F44_DMA_LINE) != 0U ||
	    (l->sfr_bytes % VAYU_VENUS_F44_DMA_LINE) != 0U) {
		return false;
	}
	if (l->queues_off < l->table_off + l->table_bytes) {
		return false;
	}
	if (l->queue_count == 0U || l->queue_bytes == 0U) {
		return false;
	}
	queues_end = (uint64_t)l->queues_off + (uint64_t)l->queue_count * (uint64_t)l->queue_bytes;
	/* SFR must sit strictly after all queues, 4 KiB-aligned, zero collision with table/UC_REGION_ADDR */
	if (l->sfr_off < queues_end || (l->sfr_off & 0xfffU) != 0U || l->sfr_bytes < 0x1000U) {
		return false;
	}
	sfr_end = (uint64_t)l->sfr_off + (uint64_t)l->sfr_bytes;
	if (l->qdss_off < sfr_end || (l->qdss_off & 0xfffU) != 0U) {
		return false;
	}
	qdss_end = (uint64_t)l->qdss_off + (uint64_t)l->qdss_bytes;
	/* UC_REGION_SIZE must be 1 MiB-aligned and cover table + queues + SFR + QDSS */
	if (l->shared_bytes < qdss_end || (l->shared_bytes & 0xfffffU) != 0U) {
		return false;
	}
	/* Pool starts contiguously right after shared region in smmu_up() */
	if (l->pool_iova != l->iova_base + (uint64_t)l->shared_bytes) {
		return false;
	}
	table_iova = l->iova_base + l->table_off;
	sfr_iova   = l->iova_base + l->sfr_off;
	/* Boot register consistency checks */
	if (r->uc_region_addr != (uint32_t)table_iova ||
	    (r->uc_region_addr & 0xfffffU) != 0U ||
	    r->sciacmdarg2 != r->uc_region_addr ||
	    r->uc_region_size != l->shared_bytes ||
	    r->sciacmdarg1 != 1U ||
	    r->sfr_addr != (uint32_t)sfr_iova ||
	    r->sfr_addr == r->uc_region_addr ||
	    r->wrapper_intr_mask != VAYU_VENUS_F44_WRAPPER_INTR_MASK_BOOT ||
	    r->clear_arg0_first == 0U) {
		return false;
	}
	return true;
}

/* ---- 2. SMMU Stage-1 4 KiB L3 Page-Index Math ---- */

struct vayu_venus_f44_smmu_plan {
	uint32_t l1_index;
	uint32_t l2_start;
	uint32_t thirds;
	uint32_t shared_pages;
	uint32_t pool_pages;
	uint32_t total_pages;
	uint64_t total_bytes;
	uint64_t table_bytes_raw;
};

static inline bool
vayu_venus_f44_smmu_plan_init(uint64_t iova_base, uint64_t shared_pa, uint64_t shared_bytes,
    uint64_t pool_pa, uint64_t pool_bytes, struct vayu_venus_f44_smmu_plan *out)
{
	uint64_t total, thirds64, pages64, shared_pages64, pool_pages64;
	uint32_t l2_start;

	if (out == NULL) {
		return false;
	}
	if ((iova_base & (VAYU_VENUS_F44_SMMU_L2_SPAN - 1ULL)) != 0ULL) {
		return false;
	}
	if (shared_pa == 0ULL || shared_bytes == 0ULL ||
	    (shared_pa & 0xfffULL) != 0ULL || (shared_bytes & 0xfffULL) != 0ULL) {
		return false;
	}
	if (pool_bytes != 0ULL && (pool_pa == 0ULL || (pool_pa & 0xfffULL) != 0ULL ||
	    (pool_bytes & 0xfffULL) != 0ULL)) {
		return false;
	}
	if (__builtin_add_overflow(shared_pa, shared_bytes, &total)) {
		return false;
	}
	if (pool_bytes != 0ULL && __builtin_add_overflow(pool_pa, pool_bytes, &total)) {
		return false;
	}
	if (__builtin_add_overflow(shared_bytes, pool_bytes, &total)) {
		return false;
	}
	if (__builtin_add_overflow(total, VAYU_VENUS_F44_SMMU_L2_SPAN - 1ULL, &thirds64)) {
		return false;
	}
	thirds64 >>= 21;
	l2_start = (uint32_t)((iova_base >> 21) & 0x1ffULL);
	/* Must not cross 1 GiB L1 boundary (second[0..511]) */
	if (thirds64 == 0ULL || (uint64_t)l2_start + thirds64 > VAYU_VENUS_F44_SMMU_L2_ENTRIES) {
		return false;
	}
	pages64        = total >> 12;
	shared_pages64 = shared_bytes >> 12;
	pool_pages64   = pool_bytes >> 12;
	if (pages64 > UINT32_MAX || shared_pages64 + pool_pages64 != pages64) {
		return false;
	}

	out->l1_index        = (uint32_t)((iova_base >> 30) & 0x1ffULL);
	out->l2_start        = l2_start;
	out->thirds          = (uint32_t)thirds64;
	out->shared_pages    = (uint32_t)shared_pages64;
	out->pool_pages      = (uint32_t)pool_pages64;
	out->total_pages     = (uint32_t)pages64;
	out->total_bytes     = total;
	out->table_bytes_raw = (2ULL + thirds64) * VAYU_VENUS_F44_SMMU_PAGE_SIZE;
	return true;
}

/*
 * Compute the physical address programmed into third[p] of L3 table t, mirroring
 * smmu_up()'s inner loop exactly. Returns false when (t, p) is unmapped (PTE = 0).
 */
static inline bool
vayu_venus_f44_smmu_pte_phys(const struct vayu_venus_f44_smmu_plan *plan,
    uint64_t shared_pa, uint64_t pool_pa, uint32_t t, uint32_t p,
    uint64_t *iova_out, uint64_t *phys_out, uint64_t iova_base)
{
	uint32_t index;

	if (plan == NULL || t >= plan->thirds || p >= VAYU_VENUS_F44_SMMU_L3_ENTRIES) {
		return false;
	}
	index = t * VAYU_VENUS_F44_SMMU_L3_ENTRIES + p;
	if (index >= plan->total_pages) {
		return false;
	}
	if (iova_out != NULL) {
		*iova_out = iova_base + 4096ULL * (uint64_t)index;
	}
	if (phys_out != NULL) {
		if (index < plan->shared_pages) {
			*phys_out = shared_pa + 4096ULL * (uint64_t)index;
		} else {
			*phys_out = pool_pa + 4096ULL * (uint64_t)(index - plan->shared_pages);
		}
	}
	return true;
}

/* ---- 3. Early XNU-12377 Alias-Free Normal-NC Carveout (Option B2) ---- */

struct vayu_venus_f44_nc_carveout_res {
	bool     active;
	uint64_t carve_pa;
	uint64_t carve_size;
	uint64_t new_mem_size;
	uint64_t new_avail_end;
};

static inline bool
vayu_venus_f44_nc_carveout(uint64_t phys_base, uint64_t mem_size,
    uint64_t top_of_kernel_data, bool enabled,
    struct vayu_venus_f44_nc_carveout_res *out)
{
	uint64_t win_end, carve_end, carve_pa;

	if (out == NULL) {
		return false;
	}
	out->active        = false;
	out->carve_pa      = 0ULL;
	out->carve_size    = 0ULL;
	out->new_mem_size  = mem_size;
	out->new_avail_end = phys_base + mem_size;

	if (!enabled) {
		return false;
	}
	if (mem_size == 0ULL || (phys_base & VAYU_VENUS_F44_XNU_PAGE_MASK) != 0ULL ||
	    (mem_size & VAYU_VENUS_F44_XNU_PAGE_MASK) != 0ULL) {
		return false;
	}
	if (__builtin_add_overflow(phys_base, mem_size, &win_end)) {
		return false;
	}
	if (top_of_kernel_data < phys_base || top_of_kernel_data >= win_end) {
		return false;
	}
	carve_end = win_end & ~(VAYU_VENUS_F44_NC_CARVEOUT_ALIGN - 1ULL);
	if (carve_end < VAYU_VENUS_F44_NC_CARVEOUT_BYTES) {
		return false;
	}
	carve_pa = carve_end - VAYU_VENUS_F44_NC_CARVEOUT_BYTES;
	if (carve_pa <= top_of_kernel_data ||
	    (carve_pa - top_of_kernel_data) < VAYU_VENUS_F44_NC_MIN_HEADROOM) {
		return false;
	}
	if (carve_pa < phys_base || carve_end > win_end) {
		return false;
	}
	if ((carve_pa & VAYU_VENUS_F44_XNU_PAGE_MASK) != 0ULL ||
	    VAYU_VENUS_F44_NC_CARVEOUT_BYTES > VAYU_VENUS_F44_HANDOFF_MAX_BYTES) {
		return false;
	}

	out->active        = true;
	out->carve_pa      = carve_pa;
	out->carve_size    = VAYU_VENUS_F44_NC_CARVEOUT_BYTES;
	out->new_mem_size  = carve_pa - phys_base;
	out->new_avail_end = carve_pa;
	return true;
}

/*
 * Check whether arm_vm_page_granular_prot() mapping [phys_base, real_avail_end)
 * creates ANY WB L2 block (32 MiB) or WB L3 page (16 KiB) overlapping [pa, pa + size).
 * Mirrors arm_vm_init.c:1209-1395 exact block & ragged-edge logic.
 */
static inline bool
vayu_venus_f44_physmap_overlaps(uint64_t phys_base, uint64_t real_avail_end,
    uint64_t check_pa, uint64_t check_size)
{
	uint64_t check_end, align_start, block_end;

	if (check_size == 0ULL || real_avail_end <= phys_base) {
		return false;
	}
	if (__builtin_add_overflow(check_pa, check_size, &check_end)) {
		return true;
	}
	/* Leading ragged L3 pages before first 32 MiB L2 boundary */
	align_start = (phys_base + VAYU_VENUS_F44_XNU_L2_TWIG_SIZE - 1ULL) &
	    ~(VAYU_VENUS_F44_XNU_L2_TWIG_SIZE - 1ULL);
	if (align_start > real_avail_end) {
		align_start = real_avail_end;
	}
	if (phys_base < align_start) {
		/* L3 maps whole 16 KiB pages in [phys_base, round_page(align_start)) */
		uint64_t l3_end = (align_start + VAYU_VENUS_F44_XNU_PAGE_MASK) & ~VAYU_VENUS_F44_XNU_PAGE_MASK;
		if (phys_base < check_end && l3_end > check_pa) {
			return true;
		}
	}
	/* Full 32 MiB L2 blocks while (real_avail_end - align_start) >= 32 MiB */
	block_end = align_start;
	while (real_avail_end >= block_end &&
	    (real_avail_end - block_end) >= VAYU_VENUS_F44_XNU_L2_TWIG_SIZE) {
		uint64_t next_block = block_end + VAYU_VENUS_F44_XNU_L2_TWIG_SIZE;
		if (block_end < check_end && next_block > check_pa) {
			return true;
		}
		block_end = next_block;
	}
	/* Trailing ragged L3 pages [block_end, round_page(real_avail_end)) */
	if (block_end < real_avail_end) {
		uint64_t l3_end = (real_avail_end + VAYU_VENUS_F44_XNU_PAGE_MASK) & ~VAYU_VENUS_F44_XNU_PAGE_MASK;
		if (block_end < check_end && l3_end > check_pa) {
			return true;
		}
	}
	return false;
}

/* ---- 4. VIDC_CTRL_INIT Classification & HFI Sync/Barrier Decision ---- */

enum vayu_venus_f44_init_status {
	VAYU_VENUS_F44_INIT_OK = 0,
	VAYU_VENUS_F44_INIT_TIMEOUT,
	VAYU_VENUS_F44_INIT_BAD_UC_REGION,
	VAYU_VENUS_F44_INIT_FW_ERROR,
};

struct vayu_venus_f44_init_outcome {
	enum vayu_venus_f44_init_status status;
	bool call_show_sfr;
	bool call_regs_dump;
};

static inline struct vayu_venus_f44_init_outcome
vayu_venus_f44_classify_init_arg0(uint32_t arg0)
{
	struct vayu_venus_f44_init_outcome o;

	if (arg0 == 0U || arg0 == 0xffffffffU) {
		o.status         = VAYU_VENUS_F44_INIT_TIMEOUT;
		o.call_show_sfr  = true;
		o.call_regs_dump = true;
		return o;
	}
	if ((arg0 & 0xfeU) == 4U) {
		o.status         = VAYU_VENUS_F44_INIT_BAD_UC_REGION;
		o.call_show_sfr  = true;
		o.call_regs_dump = true;
		return o;
	}
	if ((arg0 & 0xfeU) != 0U) {
		o.status         = VAYU_VENUS_F44_INIT_FW_ERROR;
		o.call_show_sfr  = true;
		o.call_regs_dump = true;
		return o;
	}
	o.status         = VAYU_VENUS_F44_INIT_OK;
	o.call_show_sfr  = false;
	o.call_regs_dump = false;
	return o;
}

enum vayu_venus_f44_sync_kind {
	VAYU_VENUS_F44_SYNC_REJECT = 0,
	VAYU_VENUS_F44_SYNC_DMA_CACHE_OP,   /* WB mode: vayu_dma_sync_for_{device,cpu} */
	VAYU_VENUS_F44_SYNC_DSB_SY_ONLY,    /* NC mode: pure dsb sy, zero dc cvac/civac */
};

struct vayu_venus_f44_sync_plan {
	enum vayu_venus_f44_sync_kind kind;
	uint64_t line_start;
	uint64_t line_end;
};

static inline struct vayu_venus_f44_sync_plan
vayu_venus_f44_plan_sync(uint64_t shared_kva, uint64_t shared_bytes, bool is_nc,
    uint32_t offset, uint64_t bytes)
{
	struct vayu_venus_f44_sync_plan p;
	uint64_t span_bytes, raw_end, aligned_end;

	p.kind       = VAYU_VENUS_F44_SYNC_REJECT;
	p.line_start = 0ULL;
	p.line_end   = 0ULL;

	if (shared_kva == 0ULL || shared_bytes == 0ULL) {
		return p;
	}
	span_bytes = (bytes == 0ULL) ? 1ULL : bytes;
	if (__builtin_add_overflow((uint64_t)offset, span_bytes, &raw_end)) {
		return p;
	}
	if (__builtin_add_overflow(raw_end, (uint64_t)(VAYU_VENUS_F44_DMA_LINE - 1U), &aligned_end)) {
		return p;
	}
	aligned_end &= ~(uint64_t)(VAYU_VENUS_F44_DMA_LINE - 1U);
	if (aligned_end > shared_bytes) {
		return p;
	}

	p.line_start = (uint64_t)(offset & ~(uint32_t)(VAYU_VENUS_F44_DMA_LINE - 1U));
	p.line_end   = aligned_end;
	p.kind       = is_nc ? VAYU_VENUS_F44_SYNC_DSB_SY_ONLY : VAYU_VENUS_F44_SYNC_DMA_CACHE_OP;
	return p;
}

#endif /* _VAYU_VENUS_F44_LOGIC_H_ */

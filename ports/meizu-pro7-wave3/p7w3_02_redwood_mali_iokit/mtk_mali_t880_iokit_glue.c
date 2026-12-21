/*
 * mtk_mali_t880_iokit_glue.c — Shared C11 Glue Layer between
 * bsd/dev/mtk_mali_t880.c and iokit/Kernel/RedwoodMali.cpp.
 *
 * Provides:
 *   - Strict boot-arg opt-in gate (`meizu_mali=1|2`, default `0` -> zero work)
 *   - Synchronous completion flag query (`meizu_mali_sync`, default `1`)
 *   - Unified JS0 (fragment) / JS1 (vertex/tiler) / JS2 (compute) submit bridge
 *   - PoC D-cache flush helper for non-coherent MediaTek MT6757CD IOSurfaces
 *   - Exact selector minimum-size table, 48-bit Midgard LPAE VA bounds checks,
 *     redwood_show overflow checks, and per-client BO slot refcount management
 *
 * Compiles identically under XNU-8796 (`xnu-clang -DKERNEL`) and host C11
 * (`gcc` / `clang` ASan+UBSan) when `MTK_MALI_IOKIT_HOST_TEST` is defined.
 */

#if !defined(MTK_MALI_IOKIT_HOST_TEST)
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>

extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
#else
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
/* Host test hooks supplied by test_p7w3_02_mali_abi.c */
extern bool     test_mali_parse_boot_argn(const char *name, void *out, int max_len);
extern void     test_mali_flush_dcache(const void *va, size_t len);
#endif

#include "mtk_mali_t880_iokit_glue.h"

/* Monotonic sequence mirror for JS2 compute submits alongside redwood_mali_enqueue */
static uint64_t g_iokit_last_seq;

/* =========================================================================
 * 1. Strict Boot-Arg Opt-In Gate (meizu_mali=1|2; default 0 -> zero work)
 * ========================================================================= */

static bool
glue_parse_u32_boot_arg(const char *name, uint32_t *out)
{
#if !defined(MTK_MALI_IOKIT_HOST_TEST)
	return PE_parse_boot_argn(name, out, (int)sizeof(*out));
#else
	return test_mali_parse_boot_argn(name, out, (int)sizeof(*out));
#endif
}

uint32_t
mtk_mali_iokit_boot_mode(void)
{
	uint32_t mode = 0u;
	if (!glue_parse_u32_boot_arg("meizu_mali", &mode)) {
		return 0u;
	}
	return mode;
}

bool
mtk_mali_iokit_hw_enabled(void)
{
	uint32_t mode = mtk_mali_iokit_boot_mode();
	return mode == 1u || mode == 2u;
}

uint32_t
mtk_mali_iokit_sync_mode(void)
{
	uint32_t sync = 1u;
	(void)glue_parse_u32_boot_arg("meizu_mali_sync", &sync);
	return sync;
}

/* =========================================================================
 * 2. Job Submission & Non-Coherent IOSurface Cache Maintenance Bridge
 * ========================================================================= */

uint64_t
mtk_mali_iokit_submit(uint64_t chain, uint32_t requirements, uint32_t *out_status)
{
	uint32_t status = 0u;
	uint64_t seq = 0ULL;

	if (!mtk_mali_iokit_hw_enabled() || !redwood_mali_ready() || chain == 0ULL) {
		if (out_status != NULL) {
			*out_status = (chain == 0ULL) ? 0u : 0xFFu;
		}
		return 0ULL;
	}

	if ((requirements & PANFROST_JD_REQ_COMPUTE) != 0u) {
		/* Explicit Midgard JS2 compute submission */
		status = redwood_mali_submit_req(chain, requirements);
		if (status != 0u) {
			gMaliFailed++;
		}
		seq = ++g_iokit_last_seq;
	} else {
		/* Standard Panfrost JS0 (fragment) / JS1 (vertex+tiler) submission
		 * through redwood_mali_enqueue (synchronous when meizu_mali_sync=1). */
		uint32_t failed_before = gMaliFailed;
		bool fragment = (requirements & PANFROST_JD_REQ_FS) != 0u;

		seq = redwood_mali_enqueue(chain, fragment);
		if (gMaliFailed != failed_before) {
			status = 0xFFu;
		}
		if (seq > g_iokit_last_seq) {
			g_iokit_last_seq = seq;
		}
	}

	if (out_status != NULL) {
		*out_status = status;
	}
	return seq;
}

void
mtk_mali_iokit_flush_surface(const void *va, size_t len)
{
	if (va == NULL || len == 0u) {
		return;
	}
	if (!mtk_mali_iokit_hw_enabled()) {
		return;
	}
#if !defined(MTK_MALI_IOKIT_HOST_TEST)
	FlushPoC_DcacheRegion((vm_offset_t)va, len);
#else
	test_mali_flush_dcache(va, len);
#endif
}

/* =========================================================================
 * 3. ABI Bounds & Validation Helpers
 * ========================================================================= */

bool
mtk_mali_iokit_validate_va_range(uint64_t gpu_va, uint64_t size)
{
	if (size == 0ULL || size > REDWOOD_MALI_BUFFER_MAX) {
		return false;
	}
	if ((gpu_va & (REDWOOD_MALI_GPU_PAGE_SIZE - 1ULL)) != 0ULL ||
	    (size & (REDWOOD_MALI_GPU_PAGE_SIZE - 1ULL)) != 0ULL) {
		return false;
	}
	if (gpu_va < REDWOOD_MALI_IOVA_MIN || gpu_va >= REDWOOD_MALI_IOVA_MAX) {
		return false;
	}
	if (size > REDWOOD_MALI_IOVA_MAX - gpu_va) {
		return false;
	}
	return true;
}

bool
mtk_mali_iokit_validate_show_req(const struct redwood_show *show, uint64_t *out_bytes)
{
	uint64_t min_row;
	uint64_t total_bytes;

	if (show == NULL || show->pixels == 0ULL) {
		return false;
	}
	if (show->width == 0u || show->width > REDWOOD_MALI_SHOW_MAX_DIM ||
	    show->height == 0u || show->height > REDWOOD_MALI_SHOW_MAX_DIM) {
		return false;
	}
	min_row = (uint64_t)show->width * 4ULL;
	if ((uint64_t)show->rowBytes < min_row) {
		return false;
	}
	total_bytes = (uint64_t)show->rowBytes * (uint64_t)show->height;
	if (total_bytes == 0ULL || total_bytes > REDWOOD_MALI_SHOW_MAX_BYTES) {
		return false;
	}
	if (out_bytes != NULL) {
		*out_bytes = total_bytes;
	}
	return true;
}

size_t
mtk_mali_iokit_min_input_size(uint32_t selector)
{
	switch (selector) {
	case kDrmGemClose:         return sizeof(struct drm_gem_close);
	case kPanfrostSubmit:      return sizeof(struct drm_panfrost_submit);
	case kPanfrostWaitBO:      return sizeof(struct drm_panfrost_wait_bo);
	case kPanfrostCreateBO:    return sizeof(struct drm_panfrost_create_bo);
	case kPanfrostMmapBO:      return sizeof(struct drm_panfrost_mmap_bo);
	case kPanfrostGetParam:    return sizeof(struct drm_panfrost_get_param);
	case kPanfrostGetBOOffset: return sizeof(struct drm_panfrost_get_bo_offset);
	case kPanfrostMadvise:     return sizeof(struct drm_panfrost_madvise);
	case kRedwoodSurfaceSeq:   return sizeof(struct redwood_surface_seq);
	case kRedwoodWait:         return sizeof(struct redwood_wait);
	case kRedwoodSurface:      return sizeof(struct redwood_surface);
	case kRedwoodShow:         return sizeof(struct redwood_show);
	case kPanfrostPerfcntEnable:
	case kPanfrostPerfcntDump:
	default:
		return 0u;
	}
}

/* =========================================================================
 * 4. Per-Client BO Handle Table & Refcount Management
 * ========================================================================= */

void
mtk_mali_iokit_bo_table_init(struct mali_bo_slot *slots, uint32_t capacity,
                             uint32_t *next_cursor)
{
	uint32_t i;

	if (slots != NULL) {
		for (i = 0u; i < capacity; i++) {
			slots[i].memory = NULL;
			slots[i].surface = NULL;
			slots[i].address = 0ULL;
			slots[i].size = 0ULL;
			slots[i].last_seq = 0ULL;
			slots[i].refs = 0u;
			slots[i].flags = 0u;
		}
	}
	if (next_cursor != NULL) {
		*next_cursor = 0u;
	}
}

struct mali_bo_slot *
mtk_mali_iokit_bo_alloc_slot(struct mali_bo_slot *slots, uint32_t capacity,
                             uint32_t *next_cursor, uint32_t *out_handle)
{
	uint32_t start;
	uint32_t n;

	if (slots == NULL || capacity == 0u || next_cursor == NULL || out_handle == NULL) {
		return NULL;
	}
	start = *next_cursor % capacity;
	for (n = 0u; n < capacity; n++) {
		uint32_t idx = (start + n) % capacity;
		if (slots[idx].memory == NULL && slots[idx].refs == 0u) {
			*out_handle = idx + 1u;
			*next_cursor = (idx + 1u) % capacity;
			slots[idx].refs = 1u;
			return &slots[idx];
		}
	}
	return NULL;
}

struct mali_bo_slot *
mtk_mali_iokit_bo_lookup(struct mali_bo_slot *slots, uint32_t capacity,
                         uint32_t handle)
{
	if (slots == NULL || handle == 0u || handle > capacity) {
		return NULL;
	}
	if (slots[handle - 1u].memory == NULL || slots[handle - 1u].refs == 0u) {
		return NULL;
	}
	return &slots[handle - 1u];
}

struct mali_bo_slot *
mtk_mali_iokit_bo_find_surface(struct mali_bo_slot *slots, uint32_t capacity,
                               const void *surface, uint32_t *out_handle)
{
	uint32_t i;

	if (slots == NULL || surface == NULL) {
		return NULL;
	}
	for (i = 0u; i < capacity; i++) {
		if (slots[i].memory != NULL && slots[i].refs > 0u &&
		    slots[i].surface == surface) {
			if (out_handle != NULL) {
				*out_handle = i + 1u;
			}
			return &slots[i];
		}
	}
	return NULL;
}

bool
mtk_mali_iokit_bo_retain(struct mali_bo_slot *slot)
{
	if (slot == NULL || slot->memory == NULL || slot->refs == 0u ||
	    slot->refs == UINT32_MAX) {
		return false;
	}
	slot->refs++;
	return true;
}

bool
mtk_mali_iokit_bo_release_slot(struct mali_bo_slot *slot)
{
	if (slot == NULL || slot->refs == 0u) {
		return false;
	}
	slot->refs--;
	return slot->refs == 0u;
}

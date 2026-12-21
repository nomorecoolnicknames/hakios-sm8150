/*
 * mtk_mali_t880_iokit_glue.h — Shared C/C++ ABI & Glue Interface between
 * bsd/dev/mtk_mali_t880.c and iokit/Kernel/RedwoodMali.cpp for Meizu PRO 7
 * (MT6757CD, ARM Mali-T880 MP2, Midgard v5, GPU_PROD_ID = 0x0880).
 *
 * Matches Mesa 25.0.7 Panfrost Midgard v5 (`tools/mesa/redwood-drm/redwood_drm.c`
 * and `xf86drm.h`) and Linux `include/uapi/drm/panfrost_drm.h` selector numbers
 * and structure layouts verbatim.
 *
 * Compiles cleanly under:
 *   - XNU-8796 kernel C   (xnu-clang, -DKERNEL)
 *   - XNU-8796 kernel C++ (xnu-clang++, -std=gnu++1z -fapple-kext)
 *   - Host C11            (gcc / clang -std=c11 -Wall -Wextra -Werror)
 */

#ifndef MTK_MALI_T880_IOKIT_GLUE_H
#define MTK_MALI_T880_IOKIT_GLUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Service Name, Limits & GPU MMU Constants (Midgard v5 4-Level LPAE)
 * ========================================================================= */

#define REDWOOD_MALI_SERVICE_NAME     "RedwoodMali"
#define REDWOOD_MALI_CLIENT_CLASS     "RedwoodMaliUserClient"

#define REDWOOD_MALI_BUFFERS          4096u
#define REDWOOD_MALI_BUFFER_MAX       (256ull << 20)   /* 256 MiB per BO */
#define REDWOOD_MALI_GPU_PAGE_SIZE    4096ull          /* ARM_MALI_LPAE 4 KB leaf page */
#define REDWOOD_MALI_SUBMIT_MAX_BOS   4096u
#define REDWOOD_MALI_SUBMIT_CHUNK     64u
#define REDWOOD_MALI_MADE_SLOTS       32u
#define REDWOOD_MALI_SHOW_MAX_DIM     4096u
#define REDWOOD_MALI_SHOW_MAX_BYTES   (64ull << 20)    /* 4096*4096*4 max framebuffer copy */

/* 48-bit Midgard ARM_MALI_LPAE valid IOVA window (mirrors mtk_mali_t880_logic.h) */
#define REDWOOD_MALI_IOVA_MIN         0x0000000001000000ULL
#define REDWOOD_MALI_IOVA_MAX         (1ULL << 40)

/* Buffer kind tags recorded in mtk_mali_t880.c fault tracker */
#define REDWOOD_MALI_TAG_BO           1u
#define REDWOOD_MALI_TAG_IOSURFACE    2u

/* =========================================================================
 * 2. Panfrost DRM & Redwood IOKit External Method Selectors
 *    (Low byte of Linux DRM ioctl numbers, matching redwood_drm.c)
 * ========================================================================= */

enum {
	kDrmGemClose            = 0x09u, /* struct drm_gem_close (8 B) */
	kPanfrostSubmit         = 0x40u, /* struct drm_panfrost_submit (40 B) */
	kPanfrostWaitBO         = 0x41u, /* struct drm_panfrost_wait_bo (16 B) */
	kPanfrostCreateBO       = 0x42u, /* struct drm_panfrost_create_bo (24 B) */
	kPanfrostMmapBO         = 0x43u, /* struct drm_panfrost_mmap_bo (16 B) */
	kPanfrostGetParam       = 0x44u, /* struct drm_panfrost_get_param (16 B) */
	kPanfrostGetBOOffset    = 0x45u, /* struct drm_panfrost_get_bo_offset (16 B) */
	kPanfrostPerfcntEnable  = 0x46u, /* unsupported on Darwin (kIOReturnUnsupported) */
	kPanfrostPerfcntDump    = 0x47u, /* unsupported on Darwin (kIOReturnUnsupported) */
	kPanfrostMadvise        = 0x48u, /* struct drm_panfrost_madvise (12 B) */
	kRedwoodSurfaceSeq      = 0x7cu, /* struct redwood_surface_seq (16 B) */
	kRedwoodWait            = 0x7du, /* struct redwood_wait (16 B) */
	kRedwoodSurface         = 0x7eu, /* struct redwood_surface (40 B) */
	kRedwoodShow            = 0x7fu, /* struct redwood_show (24 B) */
};

/* =========================================================================
 * 3. Panfrost DRM & Redwood ABI Structures (Exact Wire Layout)
 * ========================================================================= */

#define PANFROST_JD_REQ_FS            (1u << 0)
#define PANFROST_JD_REQ_CYCLE_COUNT   (1u << 1)
#define PANFROST_JD_REQ_COMPUTE       (1u << 16) /* Internal JS2 routing extension */

#define PANFROST_BO_NOEXEC            1u
#define PANFROST_BO_HEAP              2u

#define PANFROST_MADV_WILLNEED        0u
#define PANFROST_MADV_DONTNEED        1u

#define kRedwoodDescribe              0xffffffffu
#define REDWOOD_SEQ_PENDING           (~0ull)

struct drm_gem_close {
	uint32_t handle;
	uint32_t pad;
};

struct drm_panfrost_submit {
	uint64_t jc;
	uint64_t in_syncs;
	uint32_t in_sync_count;
	uint32_t out_sync;
	uint64_t bo_handles;
	uint32_t bo_handle_count;
	uint32_t requirements;
};

struct drm_panfrost_wait_bo {
	uint32_t handle;
	uint32_t pad;
	int64_t  timeout_ns;
};

struct drm_panfrost_create_bo {
	uint32_t size;
	uint32_t flags;
	uint32_t handle;
	uint32_t pad;
	uint64_t offset;
};

struct drm_panfrost_mmap_bo {
	uint32_t handle;
	uint32_t flags;
	uint64_t offset;
};

struct drm_panfrost_get_param {
	uint32_t param;
	uint32_t pad;
	uint64_t value;
};

struct drm_panfrost_get_bo_offset {
	uint32_t handle;
	uint32_t pad;
	uint64_t offset;
};

struct drm_panfrost_madvise {
	uint32_t handle;
	uint32_t madv;
	uint32_t retained;
};

struct redwood_surface {
	uint32_t surface;       /* IOSurface ID */
	uint32_t handle;        /* kRedwoodDescribe (0xffffffff) or returned BO handle */
	uint64_t size;          /* page-rounded byte size of pixel memory */
	uint32_t offset;        /* pixel start offset */
	uint32_t rowBytes;      /* stride in bytes */
	uint32_t width;
	uint32_t height;
	uint32_t pixelFormat;
	uint32_t planes;
};

struct redwood_wait {
	uint64_t seq;
	int64_t  timeout_ns;
};

struct redwood_surface_seq {
	uint32_t surface;
	uint32_t pad;
	uint64_t seq;
};

struct redwood_show {
	uint64_t pixels;
	uint32_t width;
	uint32_t height;
	uint32_t rowBytes;
	uint32_t pad;
};

/* Compile-time ABI size assertions (C11 & C++17) */
#if defined(__cplusplus)
#define REDWOOD_MALI_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define REDWOOD_MALI_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

REDWOOD_MALI_STATIC_ASSERT(sizeof(struct drm_gem_close) == 8u, "drm_gem_close size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct drm_panfrost_submit) == 40u, "drm_panfrost_submit size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct drm_panfrost_wait_bo) == 16u, "drm_panfrost_wait_bo size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct drm_panfrost_create_bo) == 24u, "drm_panfrost_create_bo size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct drm_panfrost_mmap_bo) == 16u, "drm_panfrost_mmap_bo size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct drm_panfrost_get_param) == 16u, "drm_panfrost_get_param size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct drm_panfrost_get_bo_offset) == 16u, "drm_panfrost_get_bo_offset size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct drm_panfrost_madvise) == 12u, "drm_panfrost_madvise size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct redwood_surface) == 40u, "redwood_surface size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct redwood_wait) == 16u, "redwood_wait size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct redwood_surface_seq) == 16u, "redwood_surface_seq size");
REDWOOD_MALI_STATIC_ASSERT(sizeof(struct redwood_show) == 24u, "redwood_show size");

/* =========================================================================
 * 4. Shared Diagnostics & BO Slot Metadata
 * ========================================================================= */

struct mali_made {
	uint64_t address;
	uint64_t size;
	uint32_t asked;
	uint32_t flags;
};

/* Pure C per-client BO slot header (embedded in RedwoodMaliUserClient's table
 * and unit-tested directly under host ASan/UBSan). */
struct mali_bo_slot {
	void    *memory;        /* IOMemoryDescriptor * in kernel, opaque token in tests */
	void    *surface;       /* MiniIOSurface * in kernel, opaque token in tests */
	uint64_t address;       /* 48-bit Midgard ARM_MALI_LPAE GPU VA */
	uint64_t size;          /* byte size (multiple of 4096) */
	uint64_t last_seq;      /* last submitted job sequence naming this BO */
	uint32_t refs;          /* BO slot reference count (1 while live, 0 when free) */
	uint32_t flags;         /* creation flags (PANFROST_BO_*) */
};

/* =========================================================================
 * 5. Backend Symbols Exported by bsd/dev/mtk_mali_t880.c
 * ========================================================================= */

bool     redwood_mali_ready(void);
bool     redwood_mali_parameter(uint32_t which, uint64_t *value);
uint64_t redwood_mali_address(uint64_t size);
bool     redwood_mali_map(uint64_t gpu, uint64_t phys);
void     redwood_mali_mapped(void);
void     redwood_mali_unmap(uint64_t gpu, uint64_t size);
void     redwood_mali_tag(uint64_t address, uint32_t kind, uint32_t width,
                          uint32_t height, uint32_t row_bytes, uint32_t format,
                          uint32_t offset);
uint32_t redwood_mali_submit_req(uint64_t chain, uint32_t requirements);
uint32_t redwood_mali_submit(uint64_t chain, bool fragment);
uint64_t redwood_mali_enqueue(uint64_t chain, bool fragment);
bool     redwood_mali_wait(uint64_t seq, uint64_t timeout_ns);

/* =========================================================================
 * 6. Strong Symbols Exported by iokit/Kernel/RedwoodMali.cpp
 *    (Override weak defaults in bsd/dev/mtk_pro7_registry.c)
 * ========================================================================= */

void RedwoodMaliStart(void);
extern uint32_t gMaliClients;
extern uint32_t gMaliBuffers;
extern uint32_t gMaliSubmits;
extern uint32_t gMaliFailed;
extern uint32_t gMaliShown;
extern struct mali_made gMaliMade[REDWOOD_MALI_MADE_SLOTS];

/* Framebuffer debug blitter exported by iokit/Kernel/MiniIOMobileFramebuffer.cpp */
void MiniIOMobileFramebufferShow(const uint8_t *pixels, uint32_t width,
                                 uint32_t height, uint32_t rowBytes);

/* =========================================================================
 * 7. C Glue Helpers Implemented in bsd/dev/mtk_mali_t880_iokit_glue.c
 * ========================================================================= */

/* Strict boot-arg gate: returns 0 (off), 1 (probe), or 2 (full). */
uint32_t mtk_mali_iokit_boot_mode(void);
bool     mtk_mali_iokit_hw_enabled(void);
uint32_t mtk_mali_iokit_sync_mode(void);

/* Unified JS0 (fragment) / JS1 (vertex/tiler) / JS2 (compute) submit bridge.
 * Returns job sequence number (or 0 if disabled/invalid) and writes hardware
 * completion status (0 = OK, non-zero = fault/timeout) into *out_status. */
uint64_t mtk_mali_iokit_submit(uint64_t chain, uint32_t requirements,
                               uint32_t *out_status);

/* Non-coherent MediaTek SoC PoC D-cache clean+invalidate for cached IOSurface
 * pixel buffers shared between Cortex-A53 CPU and Mali-T880 (COHERENCY_NONE). */
void     mtk_mali_iokit_flush_surface(const void *va, size_t len);

/* ABI & bounds validation helpers (shared by RedwoodMali.cpp & host tests). */
bool     mtk_mali_iokit_validate_va_range(uint64_t gpu_va, uint64_t size);
bool     mtk_mali_iokit_validate_show_req(const struct redwood_show *show,
                                          uint64_t *out_bytes);
size_t   mtk_mali_iokit_min_input_size(uint32_t selector);

/* Per-client BO handle table helpers (handles are 1-based: 1..capacity). */
void     mtk_mali_iokit_bo_table_init(struct mali_bo_slot *slots,
                                      uint32_t capacity,
                                      uint32_t *next_cursor);
struct mali_bo_slot *mtk_mali_iokit_bo_alloc_slot(struct mali_bo_slot *slots,
                                                  uint32_t capacity,
                                                  uint32_t *next_cursor,
                                                  uint32_t *out_handle);
struct mali_bo_slot *mtk_mali_iokit_bo_lookup(struct mali_bo_slot *slots,
                                              uint32_t capacity,
                                              uint32_t handle);
struct mali_bo_slot *mtk_mali_iokit_bo_find_surface(struct mali_bo_slot *slots,
                                                    uint32_t capacity,
                                                    const void *surface,
                                                    uint32_t *out_handle);
bool     mtk_mali_iokit_bo_retain(struct mali_bo_slot *slot);
bool     mtk_mali_iokit_bo_release_slot(struct mali_bo_slot *slot);

#ifdef __cplusplus
}
#endif

#endif /* MTK_MALI_T880_IOKIT_GLUE_H */

#!/usr/bin/env python3
"""
Track F44-01: SM8150 Venus VIDC_CTRL_INIT Layout + XNU-12377 Alias-Free Normal-NC
HFI (`vayu_wcomb_handoff`) Kernel Patcher.

Brace-checked, 2-pass idempotent patcher for XNU-12377 (`vayu-shared`):
  1. bsd/dev/vayu_venus.c:
     - Matches Linux `hfi_venus.c` SM8150 shared-memory layout:
       VENUS_TABLE_OFF=0x0 (g_table_iova=0x25800000, 1 MiB-aligned),
       VENUS_QUEUES_OFF=0xc0 (3 * 0xc8000 = 0x258000),
       VENUS_SFR_OFF=0x259000 (g_sfr_iova=0x25a59000, strictly after queues),
       VENUS_SHARED_BYTES=0x300000 (3 MiB = Linux SHARED_QSIZE),
       VENUS_POOL_IOVA=0x25b00000 (VENUS_IOVA + VENUS_SHARED_BYTES).
     - Hardens `smmu_up()` bounds (2 MiB base alignment, 1 GiB L2 table bound,
       overflow check; verified for 768 shared + 16384 pool = 17152 4 KiB pages).
     - In `venus_run()`: clears `CPU_CS_SCIACMDARG0=0`, writes `UC_REGION_ADDR =
       g_table_iova`, `UC_REGION_SIZE = VENUS_SHARED_BYTES`, `CPU_CS_SCIACMDARG2 =
       g_table_iova`, `CPU_CS_SCIACMDARG1 = 1`, `SFR_ADDR = g_sfr_iova`, writes
       `WRAPPER_INTR_MASK = 0x8` (mask `A2HVCODEC`, matching Linux `hfi_venus.c`),
       and calls `show_sfr()` on ANY `VIDC_CTRL_INIT` timeout or error.
     - Updates `queues_alloc()` WB sync to `shared_for_device(0, VENUS_SFR_OFF +
       VENUS_SFR_BYTES)` so both `table` (0x0) and `SFR` (0x259000) are cleaned.
     - Opt-in Normal-NC HFI (`vayu_venus_nc=1`, default 0): calls
       `vayu_venus_nc_handoff_get(&pa, &sz)`, maps permanently via
       `ml_io_map_wcomb(pa, VENUS_SHARED_BYTES)` (Normal NC, Outer Shareable,
       zero WB alias), zeroes via volatile 64-bit stores, turns `shared_for_device()`
       / `shared_for_cpu()` into pure `dsb sy` barriers (zero `dc cvac`/`dc civac`
       clobber of adjacent `read_idx`/`write_idx`), keeps M2/M3 pool as fast WB
       `vayu_dma_alloc()`, and preserves `vayu_venus_hfi=1` + `step_m2`.
  2. osfmk/arm64/arm_vm_init.c:
     - When `vayu_venus_nc=1` in boot-args (default 0, `#if defined(ARM64_BOARD_CONFIG_VAYU) && !KASAN`),
       carves out 4 MiB (`0x400000`, 2 MiB-aligned) from top of kernel RAM BEFORE
       `hakios_extra_ram_init()`, `avail_end`, `arm_vm_physmap_init()`, and
       `ml_static_mfree()`, so the slice is NEVER mapped WB in physmap or `vm_pages`.
  3. osfmk/arm/pmap/pmap.c:
     - Registers the carved-out slice in `vayu_wcomb_handoff[]` (free slot 4 of
       `VAYU_HANDOFF_MAX=4`) inside `vayu_wcomb_setup()`, and exports
       `bool vayu_venus_nc_handoff_get(uint64_t *pa, uint64_t *size)`.

Usage:
  python3 apply_f44_01_venus_i27.py --tree /path/to/vayu-shared --dry-run
  python3 apply_f44_01_venus_i27.py --tree /path/to/vayu-shared --check
  python3 apply_f44_01_venus_i27.py --tree /path/to/vayu-shared --apply
  python3 apply_f44_01_venus_i27.py --tree /path/to/vayu-shared --self-test
"""

from __future__ import annotations

import argparse
import difflib
import os
import shutil
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Tuple

# ---- Unique idempotency markers ----
M_VENUS_IMASK   = "/* F44_01_VENUS_WRAPPER_INTR_MASK */"
M_VENUS_NC_DECL = "/* F44_01_VENUS_NC_STATE */"
M_VENUS_SMMU    = "/* F44_01_VENUS_SMMU_BOUNDS */"
M_VENUS_LAYOUT  = "/* F44_01_VENUS_LINUX_HFI_LAYOUT */"
M_VENUS_SYNC    = "/* F44_01_VENUS_NC_BARRIER_SYNC */"
M_VENUS_QUEUES  = "/* F44_01_VENUS_QUEUES_NC_AND_LAYOUT */"
M_VENUS_RUN     = "/* F44_01_VENUS_RUN_LINUX_INIT */"
M_VENUS_BOOTARG = "/* F44_01_VENUS_NC_BOOTARG */"

M_VM_DECL       = "/* F44_01_ARM_VM_VENUS_NC_CARVEOUT_DECL */"
M_VM_CALL       = "/* F44_01_ARM_VM_VENUS_NC_CARVEOUT_CALL */"
M_VM_LOG        = "/* F44_01_ARM_VM_VENUS_NC_CARVEOUT_LOG */"

M_PMAP_EXTERN   = "/* F44_01_PMAP_VENUS_NC_EXTERN */"
M_PMAP_HANDOFF  = "/* F44_01_PMAP_VENUS_NC_HANDOFF_SLOT */"
M_PMAP_GETTER   = "/* F44_01_PMAP_VENUS_NC_GETTER */"
M_PMAP_STUB     = "/* F44_01_PMAP_VENUS_NC_STUB */"

VENUS_MARKERS = (
    M_VENUS_IMASK,
    M_VENUS_NC_DECL,
    M_VENUS_SMMU,
    M_VENUS_LAYOUT,
    M_VENUS_SYNC,
    M_VENUS_QUEUES,
    M_VENUS_RUN,
    M_VENUS_BOOTARG,
)
ARM_VM_MARKERS = (M_VM_DECL, M_VM_CALL, M_VM_LOG)
PMAP_MARKERS   = (M_PMAP_EXTERN, M_PMAP_HANDOFF, M_PMAP_GETTER, M_PMAP_STUB)


def count_c_delimiters(src: str, label: str, allow_negative: bool = False) -> Tuple[int, int, int]:
    """Lexer-aware C brace/paren/bracket net count ignoring comments and literals."""
    i = 0
    n = len(src)
    curly = 0
    paren = 0
    square = 0
    line = 1
    while i < n:
        ch = src[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        if ch == "/" and i + 1 < n and src[i + 1] == "/":
            i += 2
            while i < n and src[i] != "\n":
                i += 1
            continue
        if ch == "/" and i + 1 < n and src[i + 1] == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                if src[i] == "\n":
                    line += 1
                i += 1
            if i + 1 >= n:
                raise RuntimeError(f"{label}: unterminated /* comment")
            i += 2
            continue
        if ch in ('"', "'"):
            quote = ch
            i += 1
            while i < n:
                if src[i] == "\\" and i + 1 < n:
                    if src[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if src[i] == quote:
                    i += 1
                    break
                if src[i] == "\n":
                    line += 1
                i += 1
            continue
        if ch == "{":
            curly += 1
        elif ch == "}":
            curly -= 1
            if not allow_negative and curly < 0:
                raise RuntimeError(f"{label}: unmatched '}}' at line {line}")
        elif ch == "(":
            paren += 1
        elif ch == ")":
            paren -= 1
            if not allow_negative and paren < 0:
                raise RuntimeError(f"{label}: unmatched ')' at line {line}")
        elif ch == "[":
            square += 1
        elif ch == "]":
            square -= 1
            if not allow_negative and square < 0:
                raise RuntimeError(f"{label}: unmatched ']' at line {line}")
        i += 1

    return curly, paren, square


def check_c_balance(src: str, label: str, expected: Tuple[int, int, int] = (0, 0, 0)) -> None:
    """Verify delimiter balance matches expected tuple (handles XNU #if/#else shared braces)."""
    got = count_c_delimiters(src, label, allow_negative=False)
    if got != expected:
        raise RuntimeError(
            f"{label}: delimiter balance mismatch: got (curly={got[0]}, paren={got[1]}, square={got[2]}), "
            f"expected (curly={expected[0]}, paren={expected[1]}, square={expected[2]})"
        )


def atomic_write(path: Path, data: str) -> None:
    fd, tmp_name = tempfile.mkstemp(prefix=path.name + ".", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as f:
            f.write(data)
        os.replace(tmp_name, path)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


@dataclass(frozen=True)
class Hunk:
    name: str
    marker: str
    old: str
    new: str


def build_venus_hunks() -> List[Hunk]:
    return [
        Hunk(
            name="venus_wrapper_intr_mask_const",
            marker=M_VENUS_IMASK,
            old="""\
#define WRAPPER_INTR_STATUS     0x0c
#define WRAPPER_INTR_MASK       0x10
#define WRAPPER_INTR_CLEAR      0x14
""",
            new="""\
#define WRAPPER_INTR_STATUS     0x0c
#define WRAPPER_INTR_MASK       0x10
/* F44_01_VENUS_WRAPPER_INTR_MASK */
#define WRAPPER_INTR_MASK_A2HVCODEC_MASK (1u << 3) /* 0x8: mask A2HVCODEC (Linux hfi_venus.c) */
#define WRAPPER_INTR_CLEAR      0x14
""",
        ),
        Hunk(
            name="venus_nc_state_and_extern",
            marker=M_VENUS_NC_DECL,
            old="""\
static vm_offset_t g_shared_kva;        /* the HFI block of vayu_dma_alloc(): write-back, every queue access */
static uint64_t g_shared_pa, g_shared_bytes;
static uint32_t g_table_iova, g_sfr_iova;

/*
 * M2/M3's buffers: one contiguous block of ours, right after the 38 MB HFI block in the same
 * venus_ns IOVA pool (0x27e00000 = 0x25800000 + 0x2600000), mapped by the same SMMU context.
 * The CPU alias is cached: every hand-off does its own cache maintenance (clean before the
 * firmware reads, invalidate before we read what it wrote).
 */
""",
            new="""\
/* F44_01_VENUS_NC_STATE */
extern bool vayu_venus_nc_handoff_get(uint64_t *pa, uint64_t *size);

static vm_offset_t g_shared_kva;        /* HFI block VA: Normal-NC handoff (vayu_venus_nc=1) or WB vayu_dma_alloc() */
static vm_offset_t g_shared_nc_kva;     /* cached permanent ml_io_map_wcomb() VA for vayu_venus_nc=1 */
static bool g_shared_is_nc;             /* true: alias-free Normal-NC handoff (pure dsb sy, zero dc civac) */
static uint32_t g_nc_req;               /* vayu_venus_nc=1 boot-arg mirror for startup log */
static uint64_t g_shared_pa, g_shared_bytes;
static uint32_t g_table_iova, g_sfr_iova;

/*
 * M2/M3's buffers: one contiguous block of ours, right after the 3 MB HFI block in the same
 * venus_ns IOVA pool (0x25b00000 = 0x25800000 + 0x300000), mapped by the same SMMU context.
 * The CPU alias is cached WB RAM: every hand-off does its own cache maintenance (clean before the
 * firmware reads, invalidate before we read what it wrote).
 */
""",
        ),
        Hunk(
            name="venus_smmu_up_bounds",
            marker=M_VENUS_SMMU,
            old="""\
/*
 * The queues' and (M2) the buffer pool's physical pages at VENUS_IOVA behind a stage-1 context
 * of ours: context first, then the match register, exactly vayu_camera.c's order
 * (vayu_camera.c:2403-2521). The two blocks are contiguous in IOVA space -- the pool starts
 * at VENUS_IOVA + VENUS_SHARED_BYTES, a 2 MB boundary -- but not in physical memory.
 */
static bool
smmu_up(uint64_t pa, uint64_t bytes, uint64_t pool_pa, uint64_t pool_bytes)
{
	/* F43_02_VENUS_SMMU_SEES_AFTER_FIND */
	uint64_t *root, *second, *third, table_pa, table_root, total = bytes + pool_bytes;
	uint32_t thirds = (uint32_t)((total + 0x1fffff) >> 21), pages = (uint32_t)(total >> 12);
	uint32_t shared_pages = (uint32_t)(bytes >> 12);
	uint32_t value, sees = 0;

	if (bytes == 0 || pa == 0 || (bytes & 0xfff) != 0 ||
	    (pool_bytes != 0 && (pool_pa == 0 || (pool_bytes & 0xfff) != 0))) {
		say("vayu-venus: 1: FAILED: no queue memory to map\\n");
		return false;
	}
""",
            new="""\
/*
 * The queues' and (M2) the buffer pool's physical pages at VENUS_IOVA behind a stage-1 context
 * of ours: context first, then the match register, exactly vayu_camera.c's order
 * (vayu_camera.c:2403-2521). The two blocks are contiguous in IOVA space (4 KB L3 pages; the
 * pool starts at VENUS_IOVA + VENUS_SHARED_BYTES = 0x25b00000) -- but not in physical memory.
 */
/* F44_01_VENUS_SMMU_BOUNDS */
static bool
smmu_up(uint64_t pa, uint64_t bytes, uint64_t pool_pa, uint64_t pool_bytes)
{
	/* F43_02_VENUS_SMMU_SEES_AFTER_FIND */
	uint64_t *root, *second, *third, table_pa, table_root, total;
	uint32_t thirds, pages, shared_pages, l2_start;
	uint32_t value, sees = 0;

	if ((VENUS_IOVA & 0x1fffffull) != 0 || bytes == 0 || pa == 0 || (pa & 0xfff) != 0 ||
	    (bytes & 0xfff) != 0 ||
	    (pool_bytes != 0 && (pool_pa == 0 || (pool_pa & 0xfff) != 0 || (pool_bytes & 0xfff) != 0)) ||
	    __builtin_add_overflow(bytes, pool_bytes, &total)) {
		say("vayu-venus: 1: FAILED: no queue memory to map\\n");
		return false;
	}
	thirds = (uint32_t)((total + 0x1fffffull) >> 21);
	pages = (uint32_t)(total >> 12);
	shared_pages = (uint32_t)(bytes >> 12);
	l2_start = (uint32_t)((VENUS_IOVA >> 21) & 0x1ffu);
	if (thirds == 0 || l2_start + thirds > 512u) {
		say("vayu-venus: 1: FAILED: SMMU mapping %llu KB at %#llx overflows L2 table\\n",
		    (unsigned long long)(total >> 10), (unsigned long long)VENUS_IOVA);
		return false;
	}
""",
        ),
        Hunk(
            name="venus_linux_hfi_layout",
            marker=M_VENUS_LAYOUT,
            old="""\
#define VENUS_SFR_OFF           0
#define VENUS_SFR_BYTES         0x1000
#define VENUS_TABLE_OFF         0x1000
/* The table and the queue headers are sys/vayu_venus_hfi.h's, so the host test checks these bytes. */
#define VENUS_TABLE_BYTES       VAYU_HFI_TABLE_BYTES
#define VENUS_QHDR_OFF          VAYU_HFI_QHDR_OFFSET  /* sizeof(struct hfi_queue_table_header) */
#define VENUS_QHDR_BYTES        VAYU_HFI_QHDR_BYTES   /* sizeof(struct hfi_queue_header) */
#define VENUS_QUEUE_COUNT       VAYU_HFI_IFACEQ_NUM
#define VENUS_QUEUE_BYTES       VAYU_HFI_QUEUE_BYTES  /* 1024 * 50 * 16, hfi_venus.c:36-44 */
#define VENUS_QUEUES_OFF        (VENUS_TABLE_OFF + VENUS_TABLE_BYTES)
#define VENUS_SHARED_BYTES      0x2600000       /* ALIGN(4K + table + 3 rings + 4K, 1M), hfi_venus.c:88-94 */
#define VENUS_POOL_IOVA         (VENUS_IOVA + VENUS_SHARED_BYTES)       /* 0x27e00000 */

/* The one block must hold what the firmware is told it holds. */
#if VENUS_SHARED_BYTES < (VENUS_SFR_BYTES + VENUS_TABLE_BYTES + VENUS_QUEUE_COUNT * VENUS_QUEUE_BYTES)
#error "the HFI shared block is smaller than the SFR, table and queues"
#endif
#if VENUS_POOL_IOVA != 0x27e00000ull
#error "M2's buffers are expected at 0x27e00000, right after the HFI block"
#endif
""",
            new="""\
/* F44_01_VENUS_LINUX_HFI_LAYOUT */
/* Exact Linux hfi_venus.c SM8150 layout (table @ 0x0, queues @ 0xc0, SFR @ 0x259000, SHARED_QSIZE = 3 MiB) */
#define VENUS_TABLE_OFF         0x0
/* The table and the queue headers are sys/vayu_venus_hfi.h's, so the host test checks these bytes. */
#define VENUS_TABLE_BYTES       VAYU_HFI_TABLE_BYTES  /* 0xc0 */
#define VENUS_QHDR_OFF          VAYU_HFI_QHDR_OFFSET  /* sizeof(struct hfi_queue_table_header) = 0x18 */
#define VENUS_QHDR_BYTES        VAYU_HFI_QHDR_BYTES   /* sizeof(struct hfi_queue_header) = 0x38 */
#define VENUS_QUEUE_COUNT       VAYU_HFI_IFACEQ_NUM   /* 3 */
#define VENUS_QUEUE_BYTES       VAYU_HFI_QUEUE_BYTES  /* 1024 * 50 * 16 = 0xc8000, hfi_venus.c:36-44 */
#define VENUS_QUEUES_OFF        (VENUS_TABLE_OFF + VENUS_TABLE_BYTES)   /* 0xc0 */
#define VENUS_QUEUE_AREA_BYTES  ((VENUS_QUEUES_OFF + VENUS_QUEUE_COUNT * VENUS_QUEUE_BYTES + 0xfffu) & ~0xfffu) /* 0x259000 */
#define VENUS_SFR_OFF           VENUS_QUEUE_AREA_BYTES                  /* 0x259000 (IOVA 0x25a59000) */
#define VENUS_SFR_BYTES         0x1000
#define VENUS_QDSS_OFF          (VENUS_SFR_OFF + VENUS_SFR_BYTES)       /* 0x25a000 */
#define VENUS_QDSS_BYTES        0x1000
#define VENUS_SHARED_BYTES      0x300000        /* ALIGN(0x259000 + 4K + 4K, 1M) = 3 MiB (Linux SHARED_QSIZE) */
#define VENUS_POOL_IOVA         (VENUS_IOVA + VENUS_SHARED_BYTES)       /* 0x25b00000 */

/* The one block must hold what the firmware is told it holds, with zero SFR/table collision. */
#if VENUS_TABLE_OFF != 0 || VENUS_SFR_OFF != 0x259000
#error "HFI layout must place table at 0x0 and SFR after the queues at 0x259000"
#endif
#if VENUS_SHARED_BYTES < (VENUS_QDSS_OFF + VENUS_QDSS_BYTES)
#error "the HFI shared block is smaller than table, queues, SFR and QDSS"
#endif
#if VENUS_POOL_IOVA != 0x25b00000ull
#error "M2's buffers are expected at 0x25b00000, right after the 3 MiB HFI block"
#endif
""",
        ),
        Hunk(
            name="venus_nc_barrier_sync",
            marker=M_VENUS_SYNC,
            old="""\
static uint32_t
line_end(uint32_t offset, uint64_t bytes)
{
	uint64_t end = (uint64_t)offset + (bytes == 0 ? 1 : bytes);

	return (uint32_t)((end + VENUS_DMA_LINE - 1) & ~(uint64_t)(VENUS_DMA_LINE - 1));
}

/* [offset, offset + bytes) of this side's writes out to memory, before the firmware may read them */
static bool
shared_for_device(uint32_t offset, uint64_t bytes)
{
	uint32_t start = line_start(offset), end = line_end(offset, bytes);

	if (g_shared_kva == 0 || (uint64_t)end > g_shared_bytes) {
		return false;
	}
	return vayu_dma_sync_for_device(g_shared_kva + start, end - start);
}

/* the firmware's bytes in [offset, offset + bytes) seen: this side wrote nothing of those lines since the last clean */
static bool
shared_for_cpu(uint32_t offset, uint64_t bytes)
{
	uint32_t start = line_start(offset), end = line_end(offset, bytes);

	if (g_shared_kva == 0 || (uint64_t)end > g_shared_bytes) {
		return false;
	}
	return vayu_dma_sync_for_cpu(g_shared_kva + start, end - start);
}
""",
            new="""\
/* F44_01_VENUS_NC_BARRIER_SYNC */
/* Overflow-safe 64B line end + pure dsb sy when Normal-NC handoff (zero dc cvac/civac clobber of adjacent indices) */
static bool
line_end(uint32_t offset, uint64_t bytes, uint64_t *end_out)
{
	uint64_t span = bytes == 0 ? 1ULL : bytes, raw_end, aligned_end;

	if (__builtin_add_overflow((uint64_t)offset, span, &raw_end) ||
	    __builtin_add_overflow(raw_end, (uint64_t)(VENUS_DMA_LINE - 1), &aligned_end)) {
		return false;
	}
	*end_out = aligned_end & ~(uint64_t)(VENUS_DMA_LINE - 1);
	return true;
}

/* [offset, offset + bytes) of this side's writes out to memory, before the firmware may read them */
static bool
shared_for_device(uint32_t offset, uint64_t bytes)
{
	uint64_t aligned_end = 0;
	uint32_t start;

	if (g_shared_kva == 0 || !line_end(offset, bytes, &aligned_end) || aligned_end > g_shared_bytes) {
		return false;
	}
	if (g_shared_is_nc) {
		__asm__ volatile ("dsb sy" : : : "memory");
		return true;
	}
	start = line_start(offset);
	return vayu_dma_sync_for_device(g_shared_kva + start, (vm_size_t)(aligned_end - start));
}

/* the firmware's bytes in [offset, offset + bytes) seen: this side wrote nothing of those lines since the last clean */
static bool
shared_for_cpu(uint32_t offset, uint64_t bytes)
{
	uint64_t aligned_end = 0;
	uint32_t start;

	if (g_shared_kva == 0 || !line_end(offset, bytes, &aligned_end) || aligned_end > g_shared_bytes) {
		return false;
	}
	if (g_shared_is_nc) {
		__asm__ volatile ("dsb sy" : : : "memory");
		return true;
	}
	start = line_start(offset);
	return vayu_dma_sync_for_cpu(g_shared_kva + start, (vm_size_t)(aligned_end - start));
}
""",
        ),
        Hunk(
            name="venus_queues_alloc_and_free_nc",
            marker=M_VENUS_QUEUES,
            old="""\
static bool
queues_alloc(void)
{
	volatile uint32_t *table;
	uint64_t pa = 0;

	if (!cache_line_ok()) {
		return false;
	}
	if (vayu_dma_alloc(VENUS_SHARED_BYTES, 0, 0, &g_shared_kva, &pa) != KERN_SUCCESS) {
		say("vayu-venus: 1: FAILED: no %u KB of contiguous memory for the HFI queues\\n",
		    VENUS_SHARED_BYTES >> 10);
		g_shared_kva = 0;
		return false;
	}
	g_shared_pa = pa;
	g_shared_bytes = VENUS_SHARED_BYTES;
	g_table_iova = (uint32_t)VENUS_IOVA + VENUS_TABLE_OFF;
	g_sfr_iova = (uint32_t)VENUS_IOVA + VENUS_SFR_OFF;

	/* the SFR: buf_size, then the firmware's text, hfi_cmds.h:243-246 */
	shared32(VENUS_SFR_OFF)[0] = VENUS_SFR_BYTES;

	table = shared32(VENUS_TABLE_OFF);
	vayu_hfi_table_init(table);

	for (unsigned i = 0; i < VENUS_QUEUE_COUNT; i++) {
		vayu_hfi_queue_header_init(shared32(queue_header_off(i)), i,
		    (uint32_t)VENUS_IOVA + queue_data_off(i));
	}
	__asm__ volatile ("dmb sy" : : : "memory");
	if (!shared_for_device(VENUS_SFR_OFF, VENUS_TABLE_OFF + VENUS_TABLE_BYTES)) {
		say("vayu-venus: 1: FAILED: the SFR and the queue table cannot be made visible to the firmware\\n");
		vayu_dma_free(g_shared_kva, g_shared_bytes);
		g_shared_kva = 0;
		g_shared_pa = 0;
		g_shared_bytes = 0;
		return false;
	}
	g_queues_ready = true;
	say("vayu-venus: 1: HFI queues: %u KB of contiguous memory, phys %#llx, IOVA %#llx, table %#x, SFR %#x, "
	    "%u rings of %u KB; write-back, synced by hand\\n", VENUS_SHARED_BYTES >> 10,
	    (unsigned long long)g_shared_pa, (unsigned long long)VENUS_IOVA, g_table_iova, g_sfr_iova,
	    VENUS_QUEUE_COUNT, VENUS_QUEUE_BYTES >> 10);
	return true;
}

static void
queues_free(void)
{
	if (g_shared_kva != 0) {
		vayu_dma_free(g_shared_kva, g_shared_bytes);
		g_shared_kva = 0;
	}
	g_shared_pa = 0;
	g_shared_bytes = 0;
	g_queues_ready = false;
}
""",
            new="""\
/* F44_01_VENUS_QUEUES_NC_AND_LAYOUT */
static bool
queues_alloc(void)
{
	volatile uint32_t *table;
	uint64_t pa = 0, nc_pa = 0, nc_sz = 0;

	if (!cache_line_ok()) {
		return false;
	}
	if (vayu_venus_nc_handoff_get(&nc_pa, &nc_sz)) {
		if (nc_pa == 0 || (nc_pa & 0x3fffULL) != 0 || nc_sz < VENUS_SHARED_BYTES) {
			say("vayu-venus: 1: FAILED: invalid Normal-NC handoff %#llx/%#llx\\n",
			    (unsigned long long)nc_pa, (unsigned long long)nc_sz);
			return false;
		}
		if (g_shared_nc_kva == 0) {
			g_shared_nc_kva = ml_io_map_wcomb((vm_offset_t)nc_pa, VENUS_SHARED_BYTES);
			if (g_shared_nc_kva == 0) {
				say("vayu-venus: 1: FAILED: ml_io_map_wcomb(%#llx, %#x) returned 0\\n",
				    (unsigned long long)nc_pa, VENUS_SHARED_BYTES);
				return false;
			}
		}
		g_shared_kva = g_shared_nc_kva;
		g_shared_pa = nc_pa;
		g_shared_bytes = VENUS_SHARED_BYTES;
		g_shared_is_nc = true;
		/* Zero via volatile 64-bit stores (never uses DC ZVA; safe on all NC mappings). */
		{
			volatile uint64_t *z = (volatile uint64_t *)g_shared_kva;
			size_t qwords = VENUS_SHARED_BYTES / sizeof(uint64_t);
			for (size_t i = 0; i < qwords; i++) {
				z[i] = 0;
			}
		}
		__asm__ volatile ("dsb sy" : : : "memory");
	} else {
		if (vayu_dma_alloc(VENUS_SHARED_BYTES, 0, 0, &g_shared_kva, &pa) != KERN_SUCCESS) {
			say("vayu-venus: 1: FAILED: no %u KB of contiguous memory for the HFI queues\\n",
			    VENUS_SHARED_BYTES >> 10);
			g_shared_kva = 0;
			return false;
		}
		g_shared_pa = pa;
		g_shared_bytes = VENUS_SHARED_BYTES;
		g_shared_is_nc = false;
	}
	g_table_iova = (uint32_t)VENUS_IOVA + VENUS_TABLE_OFF;
	g_sfr_iova = (uint32_t)VENUS_IOVA + VENUS_SFR_OFF;

	/* the SFR: buf_size, then the firmware's text, hfi_cmds.h:243-246 */
	shared32(VENUS_SFR_OFF)[0] = VENUS_SFR_BYTES;

	table = shared32(VENUS_TABLE_OFF);
	vayu_hfi_table_init(table);

	for (unsigned i = 0; i < VENUS_QUEUE_COUNT; i++) {
		vayu_hfi_queue_header_init(shared32(queue_header_off(i)), i,
		    (uint32_t)VENUS_IOVA + queue_data_off(i));
	}
	__asm__ volatile ("dmb sy" : : : "memory");
	/* Clean table (0x0), zeroed rings (0xc0..0x2580c0), and SFR (0x259000..0x25a000); pure dsb sy in NC mode. */
	if (!shared_for_device(0, VENUS_SFR_OFF + VENUS_SFR_BYTES)) {
		say("vayu-venus: 1: FAILED: the SFR and the queue table cannot be made visible to the firmware\\n");
		if (!g_shared_is_nc) {
			vayu_dma_free(g_shared_kva, g_shared_bytes);
		}
		g_shared_kva = 0;
		g_shared_pa = 0;
		g_shared_bytes = 0;
		g_shared_is_nc = false;
		return false;
	}
	g_queues_ready = true;
	say("vayu-venus: 1: HFI queues: %u KB of contiguous memory, phys %#llx, IOVA %#llx, table %#x, SFR %#x, "
	    "%u rings of %u KB; %s\\n", VENUS_SHARED_BYTES >> 10,
	    (unsigned long long)g_shared_pa, (unsigned long long)VENUS_IOVA, g_table_iova, g_sfr_iova,
	    VENUS_QUEUE_COUNT, VENUS_QUEUE_BYTES >> 10,
	    g_shared_is_nc ? "Normal-NC handoff (alias-free, dsb sy)" : "write-back, synced by hand");
	return true;
}

static void
queues_free(void)
{
	if (g_shared_kva != 0) {
		if (!g_shared_is_nc) {
			vayu_dma_free(g_shared_kva, g_shared_bytes);
		}
		g_shared_kva = 0;
	}
	g_shared_pa = 0;
	g_shared_bytes = 0;
	g_shared_is_nc = false;
	g_queues_ready = false;
}
""",
        ),
        Hunk(
            name="venus_run_linux_vidc_ctrl_init",
            marker=M_VENUS_RUN,
            old="""\
static bool
venus_run(void)
{
	uint32_t arg0 = 0, version;

	/* F43_02B_VENUS_UC_REGION_BASE: UC_REGION_ADDR must be 1MB-aligned VENUS_IOVA (0x25800000) so it covers SFR (0x25800000) + table (0x25801000) without overflowing 0x27e00000 */
	uint32_t uc_base = (uint32_t)VENUS_IOVA;
	if (!put(venus_va + CPU_CS_BASE, "UC_REGION_ADDR", UC_REGION_ADDR, uc_base, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "UC_REGION_SIZE", UC_REGION_SIZE, VENUS_SHARED_BYTES, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG2", CPU_CS_SCIACMDARG2, g_table_iova, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG1", CPU_CS_SCIACMDARG1, 1, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "SFR_ADDR", SFR_ADDR, g_sfr_iova, ~0u)) {
		say("vayu-venus: 1: FAILED: the firmware's registers did not take what was written\\n");
		return false;
	}
	say("vayu-venus: 1: registers: UC region %#x/%#x, table %#x, SFR %#x (read back); VIDC_CTRL_INIT\\n",
	    uc_base, VENUS_SHARED_BYTES, g_table_iova, g_sfr_iova);
	/* F43_02_VENUS_RUN_POLL_AND_ERR */
	wr(venus_va + CPU_CS_BASE + VIDC_CTRL_INIT, 1);
	__asm__ volatile ("dsb sy" : : : "memory");
	for (unsigned i = 0; i < 500; i++) {
		arg0 = rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0);
		if (arg0 != 0) {
			break;
		}
		IOSleep(1);
	}
	if (arg0 == 0 || arg0 == 0xffffffffu) {
		say("vayu-venus: 1: FAILED: the firmware did not answer VIDC_CTRL_INIT (arg0 %#x after 500 ms: "
		    "no clock, no power, or nothing behind the bus)\\n", arg0);
		venus_regs_dump("VIDC_CTRL_INIT");
		return false;
	}
	if ((arg0 & 0xfe) == 4) {
		say("vayu-venus: 1: FAILED: the firmware says the UC region is invalid (arg0 %#x)\\n", arg0);
		return false;
	}
	if ((arg0 & 0xfe) != 0) {
		say("vayu-venus: 1: FAILED: the firmware reported VIDC_CTRL_INIT error %#x (arg0 %#x)\\n",
		    arg0 & 0xfe, arg0);
		venus_regs_dump("VIDC_CTRL_INIT");
		return false;
	}
""",
            new="""\
/* F44_01_VENUS_RUN_LINUX_INIT */
static bool
venus_run(void)
{
	uint32_t arg0 = 0, version;

	/* Clear SCIACMDARG0 before programming UC_REGION/table/SFR (matches Linux hfi_venus.c). */
	wr(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0, 0);
	__asm__ volatile ("dsb sy" : : : "memory");

	/* UC_REGION_ADDR == CPU_CS_SCIACMDARG2 == g_table_iova (0x25800000, 1 MiB-aligned); SFR sits at 0x25a59000. */
	if (!put(venus_va + CPU_CS_BASE, "UC_REGION_ADDR", UC_REGION_ADDR, g_table_iova, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "UC_REGION_SIZE", UC_REGION_SIZE, VENUS_SHARED_BYTES, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG2", CPU_CS_SCIACMDARG2, g_table_iova, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG1", CPU_CS_SCIACMDARG1, 1, ~0u) ||
	    !put(venus_va + CPU_CS_BASE, "SFR_ADDR", SFR_ADDR, g_sfr_iova, ~0u)) {
		say("vayu-venus: 1: FAILED: the firmware's registers did not take what was written\\n");
		return false;
	}
	say("vayu-venus: 1: registers: UC region %#x/%#x, table %#x, SFR %#x (read back); intr_mask %#x; VIDC_CTRL_INIT\\n",
	    g_table_iova, VENUS_SHARED_BYTES, g_table_iova, g_sfr_iova, WRAPPER_INTR_MASK_A2HVCODEC_MASK);
	/* F43_02_VENUS_RUN_POLL_AND_ERR + F44_01: mask A2HVCODEC (0x8) alongside VIDC_CTRL_INIT, matching hfi_venus.c */
	wr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, WRAPPER_INTR_MASK_A2HVCODEC_MASK);
	wr(venus_va + CPU_CS_BASE + VIDC_CTRL_INIT, 1);
	__asm__ volatile ("dsb sy" : : : "memory");
	for (unsigned i = 0; i < 500; i++) {
		arg0 = rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0);
		if (arg0 != 0) {
			break;
		}
		IOSleep(1);
	}
	if (arg0 == 0 || arg0 == 0xffffffffu) {
		say("vayu-venus: 1: FAILED: the firmware did not answer VIDC_CTRL_INIT (arg0 %#x after 500 ms: "
		    "no clock, no power, or nothing behind the bus)\\n", arg0);
		venus_regs_dump("VIDC_CTRL_INIT");
		show_sfr();
		return false;
	}
	if ((arg0 & 0xfe) == 4) {
		say("vayu-venus: 1: FAILED: the firmware says the UC region is invalid (arg0 %#x)\\n", arg0);
		venus_regs_dump("VIDC_CTRL_INIT");
		show_sfr();
		return false;
	}
	if ((arg0 & 0xfe) != 0) {
		say("vayu-venus: 1: FAILED: the firmware reported VIDC_CTRL_INIT error %#x (arg0 %#x)\\n",
		    arg0 & 0xfe, arg0);
		venus_regs_dump("VIDC_CTRL_INIT");
		show_sfr();
		return false;
	}
""",
        ),
        Hunk(
            name="venus_nc_bootarg_log",
            marker=M_VENUS_BOOTARG,
            old="""\
	say("vayu-venus: vayu_venus27=%u real=%u hfi=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x "
	    "bcm=%u pwr=%u memprot=%u regs=%u voted=%u\\n",
	    g_level, g_real, g_hfi, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug,
	    g_bcm, g_pwr, g_memprot, g_regs, g_voted);
""",
            new="""\
	/* F44_01_VENUS_NC_BOOTARG */
	PE_parse_boot_argn("vayu_venus_nc", &g_nc_req, sizeof(g_nc_req));
	say("vayu-venus: vayu_venus27=%u real=%u hfi=%u nc=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x "
	    "bcm=%u pwr=%u memprot=%u regs=%u voted=%u\\n",
	    g_level, g_real, g_hfi, g_nc_req, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug,
	    g_bcm, g_pwr, g_memprot, g_regs, g_voted);
""",
        ),
    ]


def build_arm_vm_hunks() -> List[Hunk]:
    return [
        Hunk(
            name="arm_vm_venus_nc_decl",
            marker=M_VM_DECL,
            old="""\
SECURITY_READ_ONLY_LATE(static ptov_table_entry)        ptov_table[PTOV_TABLE_SIZE];
SECURITY_READ_ONLY_LATE(static boolean_t)               kva_active = FALSE;
""",
            new="""\
SECURITY_READ_ONLY_LATE(static ptov_table_entry)        ptov_table[PTOV_TABLE_SIZE];
SECURITY_READ_ONLY_LATE(static boolean_t)               kva_active = FALSE;
#if defined(ARM64_BOARD_CONFIG_VAYU)
/* F44_01_ARM_VM_VENUS_NC_CARVEOUT_DECL */
extern uint64_t vayu_venus_nc_pa;
extern uint64_t vayu_venus_nc_size;
SECURITY_READ_ONLY_LATE(uint64_t) vayu_venus_nc_pa = 0;
SECURITY_READ_ONLY_LATE(uint64_t) vayu_venus_nc_size = 0;

#if !KASAN
static void
vayu_venus_nc_carveout(boot_args *args)
{
	uint32_t on = 0;
	const uint64_t nc_bytes = 0x400000ULL;       /* 4 MiB (>= 3 MiB Venus SHARED_QSIZE) */
	const uint64_t nc_align = 0x200000ULL;       /* 2 MiB aligned (stops ARM_PTE_HINT cleanly) */
	const uint64_t min_headroom = 0x4000000ULL;  /* keep >= 64 MiB above topOfKernelData */
	uint64_t win_end, carve_end, carve_pa;

	if (!PE_parse_boot_argn("vayu_venus_nc", &on, sizeof(on)) || on == 0) {
		return;
	}
	if (mem_size == 0 || (gPhysBase & PAGE_MASK) != 0 || (mem_size & PAGE_MASK) != 0) {
		return;
	}
	if (__builtin_add_overflow((uint64_t)gPhysBase, (uint64_t)mem_size, &win_end)) {
		return;
	}
	if (args->topOfKernelData < gPhysBase || args->topOfKernelData >= win_end) {
		return;
	}
	carve_end = win_end & ~(nc_align - 1ULL);
	if (carve_end < nc_bytes) {
		return;
	}
	carve_pa = carve_end - nc_bytes;
	if (carve_pa <= args->topOfKernelData ||
	    (carve_pa - args->topOfKernelData) < min_headroom ||
	    carve_pa < gPhysBase || carve_end > win_end) {
		return;
	}
	vayu_venus_nc_pa = carve_pa;
	vayu_venus_nc_size = nc_bytes;
	mem_size = (vm_offset_t)(carve_pa - gPhysBase);
	gPhysSize = mem_size;
	real_phys_size = mem_size;
}
#endif /* !KASAN */
#endif /* ARM64_BOARD_CONFIG_VAYU */
""",
        ),
        Hunk(
            name="arm_vm_venus_nc_carveout_call",
            marker=M_VM_CALL,
            old="""\
	gPhysSize = mem_size = ((gPhysBase + args->memSize) & ~PAGE_MASK) - gPhysBase;
	mem_actual = args->memSizeActual ? args->memSizeActual : mem_size;

	if ((memory_size != 0) && (mem_size > memory_size)) {
""",
            new="""\
	gPhysSize = mem_size = ((gPhysBase + args->memSize) & ~PAGE_MASK) - gPhysBase;
	mem_actual = args->memSizeActual ? args->memSizeActual : mem_size;
#if defined(ARM64_BOARD_CONFIG_VAYU) && !KASAN
	/* F44_01_ARM_VM_VENUS_NC_CARVEOUT_CALL */
	/* Opt-in vayu_venus_nc=1 carves out 4 MiB before extra_ram/physmap/vm_pages */
	vayu_venus_nc_carveout(args);
#endif

	if ((memory_size != 0) && (mem_size > memory_size)) {
""",
        ),
        Hunk(
            name="arm_vm_venus_nc_finalize_log",
            marker=M_VM_LOG,
            old="""\
#if __ARM_KERNEL_PROTECT__
	arm_vm_populate_kernel_el0_mappings();
#endif /* __ARM_KERNEL_PROTECT__ */
""",
            new="""\
#if defined(ARM64_BOARD_CONFIG_VAYU)
	/* F44_01_ARM_VM_VENUS_NC_CARVEOUT_LOG */
	if (vayu_venus_nc_size != 0) {
		printf("vayu: venus_nc carveout [%#llx, %#llx) (%llu MiB, alias-free outside physmap/vm_pages)\\n",
		    (unsigned long long)vayu_venus_nc_pa,
		    (unsigned long long)(vayu_venus_nc_pa + vayu_venus_nc_size),
		    (unsigned long long)(vayu_venus_nc_size >> 20));
	}
#endif

#if __ARM_KERNEL_PROTECT__
	arm_vm_populate_kernel_el0_mappings();
#endif /* __ARM_KERNEL_PROTECT__ */
""",
        ),
    ]


def build_pmap_hunks() -> List[Hunk]:
    return [
        Hunk(
            name="pmap_venus_nc_extern",
            marker=M_PMAP_EXTERN,
            old="""\
#include <arm/vayu_mem_rules.h>

SECURITY_READ_ONLY_LATE(bool) vayu_wcomb_safe = false;
""",
            new="""\
#include <arm/vayu_mem_rules.h>

/* F44_01_PMAP_VENUS_NC_EXTERN */
extern uint64_t vayu_venus_nc_pa;
extern uint64_t vayu_venus_nc_size;

SECURITY_READ_ONLY_LATE(bool) vayu_wcomb_safe = false;
""",
        ),
        Hunk(
            name="pmap_venus_nc_handoff_slot",
            marker=M_PMAP_HANDOFF,
            old="""\
	if (SecureDTLookupEntry(NULL, "/pram", &entry) == kSuccess &&
	    SecureDTGetProperty(entry, "reg", &prop, &size) == kSuccess && size >= 16) {
		uint64_t reg[2];

		__builtin_memcpy(reg, prop, sizeof(reg));
		vayu_wcomb_handoff_add("/pram", reg[0], reg[1]);
	}
	vayu_wcomb_safe = true;
}
""",
            new="""\
	if (SecureDTLookupEntry(NULL, "/pram", &entry) == kSuccess &&
	    SecureDTGetProperty(entry, "reg", &prop, &size) == kSuccess && size >= 16) {
		uint64_t reg[2];

		__builtin_memcpy(reg, prop, sizeof(reg));
		vayu_wcomb_handoff_add("/pram", reg[0], reg[1]);
	}
	/* F44_01_PMAP_VENUS_NC_HANDOFF_SLOT */
	/* Slot 4 of VAYU_HANDOFF_MAX=4 for opt-in vayu_venus_nc=1 */
	if (vayu_venus_nc_pa != 0 && vayu_venus_nc_size != 0) {
		vayu_wcomb_handoff_add("vayu-venus-nc", vayu_venus_nc_pa, vayu_venus_nc_size);
	}
	vayu_wcomb_safe = true;
}
""",
        ),
        Hunk(
            name="pmap_venus_nc_getter",
            marker=M_PMAP_GETTER,
            old="""\
#define pmap_wcomb_normal(pa) vayu_pmap_wcomb_normal(trunc_page(pa), trunc_page(pa) + PAGE_SIZE, VM_WIMG_WCOMB)
#define pmap_wcomb_normal_rt(pa) vayu_pmap_wcomb_normal(trunc_page(pa), trunc_page(pa) + PAGE_SIZE, VM_WIMG_RT)
#define pmap_wcomb_normal_bd(start, end) vayu_pmap_wcomb_normal((start), (end), VM_WIMG_WCOMB)
#elif defined(ARM64_BOARD_CONFIG_SWEET) || defined(ARM64_BOARD_CONFIG_A5XELTE)
""",
            new="""\
/* F44_01_PMAP_VENUS_NC_GETTER */
bool vayu_venus_nc_handoff_get(uint64_t *pa, uint64_t *size);
bool
vayu_venus_nc_handoff_get(uint64_t *pa, uint64_t *size)
{
	uint64_t bad = 0;

	if (pa != NULL) {
		*pa = 0;
	}
	if (size != NULL) {
		*size = 0;
	}
	if (vayu_venus_nc_pa == 0 || vayu_venus_nc_size == 0) {
		return false;
	}
	if (vayu_wcomb_safe &&
	    !vayu_wcomb_normal_range(vayu_venus_nc_pa, vayu_venus_nc_pa + vayu_venus_nc_size,
	    PAGE_MASK, &vayu_wcomb_map, &bad)) {
		return false;
	}
	if (pa != NULL) {
		*pa = vayu_venus_nc_pa;
	}
	if (size != NULL) {
		*size = vayu_venus_nc_size;
	}
	return true;
}

#define pmap_wcomb_normal(pa) vayu_pmap_wcomb_normal(trunc_page(pa), trunc_page(pa) + PAGE_SIZE, VM_WIMG_WCOMB)
#define pmap_wcomb_normal_rt(pa) vayu_pmap_wcomb_normal(trunc_page(pa), trunc_page(pa) + PAGE_SIZE, VM_WIMG_RT)
#define pmap_wcomb_normal_bd(start, end) vayu_pmap_wcomb_normal((start), (end), VM_WIMG_WCOMB)
#elif defined(ARM64_BOARD_CONFIG_SWEET) || defined(ARM64_BOARD_CONFIG_A5XELTE)
""",
        ),
        Hunk(
            name="pmap_venus_nc_non_vayu_stub",
            marker=M_PMAP_STUB,
            old="""\
#if !defined(ARM64_BOARD_CONFIG_VAYU)
#define pmap_wcomb_normal_rt(pa) pmap_wcomb_normal(pa)
#define pmap_wcomb_normal_bd(start, end) ((void)(end), pmap_wcomb_normal(start))
#endif
""",
            new="""\
#if !defined(ARM64_BOARD_CONFIG_VAYU)
#define pmap_wcomb_normal_rt(pa) pmap_wcomb_normal(pa)
#define pmap_wcomb_normal_bd(start, end) ((void)(end), pmap_wcomb_normal(start))
/* F44_01_PMAP_VENUS_NC_STUB */
bool vayu_venus_nc_handoff_get(uint64_t *pa, uint64_t *size);
bool
vayu_venus_nc_handoff_get(uint64_t *pa, uint64_t *size)
{
	if (pa != NULL) {
		*pa = 0;
	}
	if (size != NULL) {
		*size = 0;
	}
	return false;
}
#endif
""",
        ),
    ]


def apply_hunks(src: str, hunks: List[Hunk], label: str) -> Tuple[str, List[str]]:
    base_balance = count_c_delimiters(src, f"{label} (pre)")
    out = src
    statuses: List[str] = []
    for h in hunks:
        old_bal = count_c_delimiters(h.old, f"{label}:{h.name}:old", allow_negative=True)
        new_bal = count_c_delimiters(h.new, f"{label}:{h.name}:new", allow_negative=True)
        if old_bal != new_bal:
            raise RuntimeError(
                f"{label}: hunk '{h.name}' alters delimiter balance: old={old_bal} vs new={new_bal}"
            )
        if h.marker in out:
            statuses.append(f"{h.name}: already-applied")
            continue
        count = out.count(h.old)
        if count != 1:
            raise RuntimeError(
                f"{label}: hunk '{h.name}' expected 1 exact anchor match, found {count}"
            )
        out = out.replace(h.old, h.new, 1)
        if h.marker not in out:
            raise RuntimeError(f"{label}: marker '{h.marker}' missing after '{h.name}'")
        statuses.append(f"{h.name}: applied")
    check_c_balance(out, label, expected=base_balance)
    return out, statuses


def check_markers(src: str, markers: Tuple[str, ...]) -> Tuple[bool, List[str]]:
    missing = [m for m in markers if m not in src]
    return len(missing) == 0, missing


def resolve_targets(args: argparse.Namespace) -> Dict[str, Tuple[Path, List[Hunk], Tuple[str, ...]]]:
    if args.tree:
        root = Path(args.tree)
        venus_p = root / "bsd/dev/vayu_venus.c"
        vm_p    = root / "osfmk/arm64/arm_vm_init.c"
        pmap_p  = root / "osfmk/arm/pmap/pmap.c"
    else:
        venus_p = Path(args.venus_c) if args.venus_c else None
        vm_p    = Path(args.arm_vm_init_c) if args.arm_vm_init_c else None
        pmap_p  = Path(args.pmap_c) if args.pmap_c else None

    if not venus_p or not vm_p or not pmap_p:
        raise SystemExit("ERROR: pass --tree <vayu-shared> OR all of --venus-c, --arm-vm-init-c, --pmap-c")

    return {
        "bsd/dev/vayu_venus.c":        (venus_p, build_venus_hunks(), VENUS_MARKERS),
        "osfmk/arm64/arm_vm_init.c":   (vm_p, build_arm_vm_hunks(), ARM_VM_MARKERS),
        "osfmk/arm/pmap/pmap.c":       (pmap_p, build_pmap_hunks(), PMAP_MARKERS),
    }


def run_self_test(targets: Dict[str, Tuple[Path, List[Hunk], Tuple[str, ...]]]) -> int:
    with tempfile.TemporaryDirectory(prefix="f44_01_selftest_") as td:
        td_path = Path(td)
        for rel, (src_path, hunks, markers) in targets.items():
            if not src_path.is_file():
                print(f"FAIL: missing target file {src_path}", file=sys.stderr)
                return 2
            dst = td_path / rel.replace("/", "__")
            shutil.copy2(src_path, dst)
            orig = dst.read_text(encoding="utf-8")
            orig_bal = count_c_delimiters(orig, f"{rel} (orig)")

            # Pass 1
            p1, st1 = apply_hunks(orig, hunks, f"{rel} (pass 1)")
            check_c_balance(p1, f"{rel} (pass 1)", expected=orig_bal)
            ok1, miss1 = check_markers(p1, markers)
            if not ok1:
                print(f"FAIL: {rel} pass 1 missing markers: {miss1}", file=sys.stderr)
                return 2
            atomic_write(dst, p1)

            # Pass 2 (idempotency)
            p2_in = dst.read_text(encoding="utf-8")
            p2, st2 = apply_hunks(p2_in, hunks, f"{rel} (pass 2)")
            check_c_balance(p2, f"{rel} (pass 2)", expected=orig_bal)
            if p2 != p1:
                print(f"FAIL: {rel} pass 2 is not byte-for-byte idempotent!", file=sys.stderr)
                return 2
            if not all("already-applied" in s for s in st2):
                print(f"FAIL: {rel} pass 2 unexpected statuses: {st2}", file=sys.stderr)
                return 2
            print(
                f"SELF-TEST OK: {rel} ({len(hunks)} hunks, 2-pass idempotent, "
                f"delimiter delta=0 [base={orig_bal}])"
            )
            for s in st1:
                print(f"  - {s}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="F44-01 SM8150 Venus VIDC_CTRL_INIT + Normal-NC HFI patcher")
    ap.add_argument("--tree", help="Path to vayu-shared root")
    ap.add_argument("--venus-c", help="Path to bsd/dev/vayu_venus.c")
    ap.add_argument("--arm-vm-init-c", help="Path to osfmk/arm64/arm_vm_init.c")
    ap.add_argument("--pmap-c", help="Path to osfmk/arm/pmap/pmap.c")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--dry-run", action="store_true", help="Compute patch in memory and print unified diff")
    mode.add_argument("--check", action="store_true", help="Exit 0 iff all markers are present and balanced")
    mode.add_argument("--apply", action="store_true", help="Apply patch atomically (2-pass verified)")
    mode.add_argument("--self-test", action="store_true", help="Copy files to temp dir and run 2-pass idempotency test")
    args = ap.parse_args()

    targets = resolve_targets(args)

    if args.self_test:
        return run_self_test(targets)

    if args.check:
        all_ok = True
        for rel, (path, _hunks, markers) in targets.items():
            src = path.read_text(encoding="utf-8")
            bal = count_c_delimiters(src, rel)
            ok, missing = check_markers(src, markers)
            if ok:
                print(f"CHECK OK: {rel} ({len(markers)}/{len(markers)} markers present, bal={bal})")
            else:
                print(f"CHECK MISSING: {rel}: {missing}")
                all_ok = False
        return 0 if all_ok else 1

    for rel, (path, hunks, markers) in targets.items():
        orig = path.read_text(encoding="utf-8")
        patched, statuses = apply_hunks(orig, hunks, rel)
        ok, missing = check_markers(patched, markers)
        if not ok:
            raise RuntimeError(f"{rel}: markers missing after patch: {missing}")
        # Verify pass-2 idempotency in memory before writing anything
        patched2, _ = apply_hunks(patched, hunks, f"{rel} (verify pass 2)")
        if patched2 != patched:
            raise RuntimeError(f"{rel}: pass-2 idempotency verification failed")

        if args.dry_run:
            diff = difflib.unified_diff(
                orig.splitlines(keepends=True),
                patched.splitlines(keepends=True),
                fromfile=f"a/{rel}",
                tofile=f"b/{rel}",
            )
            sys.stdout.writelines(diff)
            print(f"# DRY-RUN OK: {rel} ({', '.join(statuses)})")
        elif args.apply:
            if patched != orig:
                atomic_write(path, patched)
            print(f"APPLY OK: {rel} ({', '.join(statuses)})")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())

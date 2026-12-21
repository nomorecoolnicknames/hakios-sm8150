#!/usr/bin/env python3
"""
Track F43-02: SM8150 Venus Apps-SMMU (qcom,qsmmu-v500) Fix Patcher.
Brace-checked, 2-pass idempotent patcher for XNU-12377 (vayu-shared/bsd/dev/vayu_venus.c).

Fixes:
  1. smmu_up() (`vayu_venus.c:1566` -> after `:1577`):
     - Moves `sees = (1u << 31) | ((g_smmu_sid_mask & 0x7fffu) << 16) | (g_smmu_sid & 0x7fffu)`
       AFTER `if (!smmu_find())` so `g_smmu_sid`/`g_smmu_sid_mask` are initialized (0x2300/0x60
       or 0x1300/0x60) instead of 0/0 (which produced HYP-denylisted 0x80000000).
     - Validates `g_smmu_sid != 0`, 15-bit range, and `(sees & 0x80007fffu) != 0x80000000u`
       (and `!= 0x800002e0u`) before allocating tables or touching SMMU registers.
     - Validates `kvtophys(g_smmu_tables)` is non-zero and 4 KiB-aligned, resets
       `g_smmu_match = ~0u; g_smmu_context = 0;` on pre-programming failures so `smmu_down()`
       cannot clobber an unowned CB, adds `"memory"` clobber to page-table `dsb sy`, and adds
       a trailing `dsb sy` after SMR write+readback before `firmware_up()`.
  2. Bidirectional 15-bit SMR overlap check (`smmu_find():1515` and `smmu_families():1423`):
     - Replaces `((stream ^ g_smmu_sid) & ~mask) == 0` with
       `((stream ^ g_smmu_sid) & ~(mask | g_smmu_sid_mask) & 0x7fffu) == 0`
       (matching `vayu_ipa_smmu.c:168` / `vayu_wifi_smmu.c:174` generalized to both masks),
       and applies the same bidirectional check in `smmu_families()`.
  3. CB selection (`smmu_find():1529-1550`):
     - Matches `vayu_wifi_smmu.c:204-212`: iterates all unreferenced CBs and skips any CB
       whose `(sctlr & 1) != 0` instead of aborting on the first enabled CB; cleans up
       `g_smmu_match` / `g_smmu_context` on every failure path.
  4. Post-smmu_up() concrete secondary fixes:
     - `show_sfr()`: invalidates SFR cache (`shared_for_cpu`) + `dmb sy` BEFORE reading `sfr[0]`.
     - `venus_run()`: adds `dsb sy` after `VIDC_CTRL_INIT <- 1`, expands cold-boot poll window
       from 100 ms to 500 ms (still exits immediately once `arg0 != 0`), and catches any
       non-zero `(arg0 & 0xfe)` firmware init error code.
     - `SCM_FOUR_VALUES`: fixes `0x11114ull` -> `4ull` (Qualcomm SCM uses 2-bit arg types with
       `VAL = 0`, matching `vayu_pas.c:1937-1939, 1979`; gated behind existing `vayu_venus_memprot`).

Usage:
  python3 apply_f43_02_venus_smmu.py --venus-c /path/to/vayu_venus.c --dry-run
  python3 apply_f43_02_venus_smmu.py --venus-c /path/to/vayu_venus.c --check
  python3 apply_f43_02_venus_smmu.py --venus-c /path/to/vayu_venus.c --apply
  python3 apply_f43_02_venus_smmu.py --tree /path/to/vayu-shared --dry-run|--check|--apply
  python3 apply_f43_02_venus_smmu.py --venus-c /path/to/vayu_venus.c --self-test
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
from typing import List, Tuple

MARKER_FAMILIES = "/* F43_02_VENUS_SMMU_OVERLAP_FAMILIES */"
MARKER_FIND = "/* F43_02_VENUS_SMMU_FIND_SCAN */"
MARKER_SEES = "/* F43_02_VENUS_SMMU_SEES_AFTER_FIND */"
MARKER_SMMU_BARRIER = "/* F43_02_VENUS_SMMU_POST_SMR_DSB */"
MARKER_SFR = "/* F43_02_VENUS_SFR_CACHE_ORDER */"
MARKER_RUN = "/* F43_02_VENUS_RUN_POLL_AND_ERR */"
MARKER_SCM = "/* F43_02_VENUS_SCM_FOUR_VALUES */"

ALL_MARKERS = (
    MARKER_FAMILIES,
    MARKER_FIND,
    MARKER_SEES,
    MARKER_SMMU_BARRIER,
    MARKER_SFR,
    MARKER_RUN,
    MARKER_SCM,
)


def check_c_balance(src: str, label: str) -> None:
    """Lexer-aware C brace/paren/bracket balance check ignoring comments and literals."""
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
            if curly < 0:
                raise RuntimeError(f"{label}: unmatched '}}' at line {line}")
        elif ch == "(":
            paren += 1
        elif ch == ")":
            paren -= 1
            if paren < 0:
                raise RuntimeError(f"{label}: unmatched ')' at line {line}")
        elif ch == "[":
            square += 1
        elif ch == "]":
            square -= 1
            if square < 0:
                raise RuntimeError(f"{label}: unmatched ']' at line {line}")
        i += 1

    if curly != 0 or paren != 0 or square != 0:
        raise RuntimeError(
            f"{label}: unbalanced delimiters after patch "
            f"(curly={curly}, paren={paren}, square={square})"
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
    anchor: str
    replacement: str


# ---- Hunk 1: smmu_families() bidirectional 15-bit overlap check ------------------------------------

HUNK_1_ANCHOR = """\t\tfor (uint32_t n = 0; n < matches && SMMU_SMR(n) < 0xc00; n++) {
\t\t\tuint32_t smr = rd(g_smmu_va + SMMU_SMR(n));

\t\t\tif ((smr >> 31) == 0 || ((families[i] ^ (smr & 0x7fff)) & ~((smr >> 16) & 0x7fff)) != 0) {
\t\t\t\tcontinue;
\t\t\t}"""

HUNK_1_REPLACE = f"""\t\t{MARKER_FAMILIES}
\t\tfor (uint32_t n = 0; n < matches && SMMU_SMR(n) < 0xc00; n++) {{
\t\t\tuint32_t smr = rd(g_smmu_va + SMMU_SMR(n));

\t\t\tif ((smr >> 31) == 0 ||
\t\t\t    ((families[i] ^ (smr & 0x7fffu)) & ~(((smr >> 16) & 0x7fffu) | VENUS_SID_MASK) & 0x7fffu) != 0) {{
\t\t\t\tcontinue;
\t\t\t}}"""


# ---- Hunk 2: smmu_find() bidirectional overlap + active-CB skipping + clean fail state -------------

HUNK_2_ANCHOR = """\tg_smmu_match = ~0u;
\tfor (uint32_t n = 0; n < matches && SMMU_SMR(n) < 0xc00; n++) {
\t\tuint32_t smr = rd(g_smmu_va + SMMU_SMR(n)), s2cr = rd(g_smmu_va + SMMU_S2CR(n));
\t\tuint32_t stream = smr & 0x7fff, mask = (smr >> 16) & 0x7fff;

\t\tif ((smr >> 31) != 0) {
\t\t\tused[s2cr & 0xff] = true;
\t\t\tif (((stream ^ g_smmu_sid) & ~mask) == 0) {
\t\t\t\tsay("vayu-venus: 1: FAILED: match register %u covers streams %#x/%#x already "
\t\t\t\t    "(smr %#x, s2cr %#x): somebody's, left alone\\n", n, g_smmu_sid, g_smmu_sid_mask, smr, s2cr);
\t\t\t\treturn false;
\t\t\t}
\t\t} else if (g_smmu_match == ~0u) {
\t\t\tg_smmu_match = n;
\t\t\tg_smmu_old_smr = smr;
\t\t\tg_smmu_old_s2cr = s2cr;
\t\t}
\t}
\tif (g_real != 0) {
\t\tsmmu_families(matches);
\t}
\tfor (g_smmu_context_n = 0; g_smmu_context_n < contexts && used[g_smmu_context_n]; g_smmu_context_n++) {
\t}
\tif (g_smmu_match == ~0u || g_smmu_context_n >= contexts) {
\t\tsay("vayu-venus: 1: FAILED: no match register or no context left\\n");
\t\treturn false;
\t}
\tg_smmu_second = ml_io_map(APPS_SMMU_PHYS + page, 0x1000);
\tg_smmu_context = ml_io_map(APPS_SMMU_PHYS + (uint64_t)(pages + g_smmu_context_n) * page, 0x1000);
\tif (g_smmu_second == 0 || g_smmu_context == 0) {
\t\tsay("vayu-venus: 1: FAILED: match register %u and context %u cannot be mapped\\n",
\t\t    g_smmu_match, g_smmu_context_n);
\t\treturn false;
\t}
\tg_smmu_old_sctlr = rd(g_smmu_context + SMMU_CB_SCTLR);
\tsay("vayu-venus: 1: smmu: free: match register %u (smr %#x, s2cr %#x), context %u at %#lx (sctlr %#x)\\n",
\t    g_smmu_match, g_smmu_old_smr, g_smmu_old_s2cr, g_smmu_context_n,
\t    (unsigned long)(APPS_SMMU_PHYS + (pages + g_smmu_context_n) * page), g_smmu_old_sctlr);
\tif ((g_smmu_old_sctlr & 1) != 0) {
\t\tsay("vayu-venus: 1: FAILED: context %u is on although no stream uses it: somebody's, left alone\\n",
\t\t    g_smmu_context_n);
\t\treturn false;
\t}"""

HUNK_2_REPLACE = f"""\t{MARKER_FIND}
\tg_smmu_match = ~0u;
\tg_smmu_context = 0;
\tfor (uint32_t n = 0; n < matches && SMMU_SMR(n) < 0xc00; n++) {{
\t\tuint32_t smr = rd(g_smmu_va + SMMU_SMR(n)), s2cr = rd(g_smmu_va + SMMU_S2CR(n));
\t\tuint32_t stream = smr & 0x7fffu, mask = (smr >> 16) & 0x7fffu;

\t\tif ((smr >> 31) != 0) {{
\t\t\tused[s2cr & 0xff] = true;
\t\t\tif (((stream ^ g_smmu_sid) & ~(mask | g_smmu_sid_mask) & 0x7fffu) == 0) {{
\t\t\t\tsay("vayu-venus: 1: FAILED: match register %u overlaps streams %#x/%#x already "
\t\t\t\t    "(smr %#x, s2cr %#x): somebody's, left alone\\n", n, g_smmu_sid, g_smmu_sid_mask, smr, s2cr);
\t\t\t\tg_smmu_match = ~0u;
\t\t\t\treturn false;
\t\t\t}}
\t\t}} else if (g_smmu_match == ~0u) {{
\t\t\tg_smmu_match = n;
\t\t\tg_smmu_old_smr = smr;
\t\t\tg_smmu_old_s2cr = s2cr;
\t\t}}
\t}}
\tif (g_real != 0) {{
\t\tsmmu_families(matches);
\t}}
\tif (g_smmu_match == ~0u) {{
\t\tsay("vayu-venus: 1: FAILED: no match register left\\n");
\t\treturn false;
\t}}
\tif (g_smmu_second == 0) {{
\t\tg_smmu_second = ml_io_map(APPS_SMMU_PHYS + page, 0x1000);
\t}}
\tif (g_smmu_second == 0) {{
\t\tsay("vayu-venus: 1: FAILED: SMMU global-1 page cannot be mapped for match register %u\\n",
\t\t    g_smmu_match);
\t\tg_smmu_match = ~0u;
\t\treturn false;
\t}}
\tfor (g_smmu_context_n = 0; g_smmu_context_n < contexts; g_smmu_context_n++) {{
\t\tvm_offset_t cb_va;
\t\tuint32_t cb_sctlr;

\t\tif (used[g_smmu_context_n]) {{
\t\t\tcontinue;
\t\t}}
\t\tcb_va = ml_io_map(APPS_SMMU_PHYS + (uint64_t)(pages + g_smmu_context_n) * page, 0x1000);
\t\tif (cb_va == 0) {{
\t\t\tsay("vayu-venus: 1: FAILED: match register %u and context %u cannot be mapped\\n",
\t\t\t    g_smmu_match, g_smmu_context_n);
\t\t\tg_smmu_match = ~0u;
\t\t\treturn false;
\t\t}}
\t\tcb_sctlr = rd(cb_va + SMMU_CB_SCTLR);
\t\tif ((cb_sctlr & 1u) != 0) {{
\t\t\tsay("vayu-venus: 1: smmu: unreferenced context %u is already on (sctlr %#x); trying the next\\n",
\t\t\t    g_smmu_context_n, cb_sctlr);
\t\t\tcontinue;
\t\t}}
\t\tg_smmu_context = cb_va;
\t\tg_smmu_old_sctlr = cb_sctlr;
\t\tbreak;
\t}}
\tif (g_smmu_context == 0 || g_smmu_context_n >= contexts) {{
\t\tsay("vayu-venus: 1: FAILED: no free disabled context left (match register %u)\\n", g_smmu_match);
\t\tg_smmu_match = ~0u;
\t\treturn false;
\t}}
\tsay("vayu-venus: 1: smmu: free: match register %u (smr %#x, s2cr %#x), context %u at %#lx (sctlr %#x)\\n",
\t    g_smmu_match, g_smmu_old_smr, g_smmu_old_s2cr, g_smmu_context_n,
\t    (unsigned long)(APPS_SMMU_PHYS + (pages + g_smmu_context_n) * page), g_smmu_old_sctlr);"""


# ---- Hunk 3: smmu_up() compute sees AFTER smmu_find() + HYP denylist guard + table PA + dsb sy -----

HUNK_3_ANCHOR = """\tuint64_t *root, *second, *third, table_root, total = bytes + pool_bytes;
\tuint32_t thirds = (uint32_t)((total + 0x1fffff) >> 21), pages = (uint32_t)(total >> 12);
\tuint32_t shared_pages = (uint32_t)(bytes >> 12);
\tuint32_t value, sees = 1u << 31 | g_smmu_sid_mask << 16 | g_smmu_sid;

\tif (bytes == 0 || pa == 0 || (bytes & 0xfff) != 0 ||
\t    (pool_bytes != 0 && (pool_pa == 0 || (pool_bytes & 0xfff) != 0))) {
\t\tsay("vayu-venus: 1: FAILED: no queue memory to map\\n");
\t\treturn false;
\t}
\thakios_smmu_lock();
\tif (!smmu_find()) {
\t\thakios_smmu_unlock();
\t\treturn false;
\t}
\tg_smmu_tables_bytes = round_page((vm_size_t)((2 + thirds) * 4096));
\tg_smmu_tables = 0;
\tif (kmem_alloc(kernel_map, &g_smmu_tables, (vm_size_t)g_smmu_tables_bytes,
\t    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
\t\tsay("vayu-venus: 1: FAILED: no memory for the SMMU page tables\\n");
\t\thakios_smmu_unlock();
\t\treturn false;
\t}
\troot = (uint64_t *)g_smmu_tables;
\tsecond = (uint64_t *)(g_smmu_tables + 4096);
\troot[(VENUS_IOVA >> 30) & 0x1ff] = kvtophys((vm_offset_t)second) | 3;
\tfor (uint32_t t = 0; t < thirds; t++) {
\t\tthird = (uint64_t *)(g_smmu_tables + (2 + t) * 4096);

\t\tsecond[((VENUS_IOVA >> 21) & 0x1ff) + t] = kvtophys((vm_offset_t)third) | 3;
\t\tfor (uint32_t p = 0; p < 512 && t * 512 + p < pages; p++) {
\t\t\tuint32_t index = t * 512 + p;
\t\t\tuint64_t phys = index < shared_pages ? pa + 4096ull * index :
\t\t\t                pool_pa + 4096ull * (index - shared_pages);

\t\t\tthird[p] = phys | VENUS_PTE;
\t\t}
\t}
\tfor (vm_offset_t line = g_smmu_tables; line < g_smmu_tables + (2 + thirds) * 4096; line += 64) {
\t\t__asm__ volatile ("dc civac, %0" : : "r" (line));
\t}
\t__asm__ volatile ("dsb sy");
\ttable_root = kvtophys(g_smmu_tables) | (uint64_t)g_smmu_context_n << 48;"""

HUNK_3_REPLACE = f"""\t{MARKER_SEES}
\tuint64_t *root, *second, *third, table_pa, table_root, total = bytes + pool_bytes;
\tuint32_t thirds = (uint32_t)((total + 0x1fffff) >> 21), pages = (uint32_t)(total >> 12);
\tuint32_t shared_pages = (uint32_t)(bytes >> 12);
\tuint32_t value, sees = 0;

\tif (bytes == 0 || pa == 0 || (bytes & 0xfff) != 0 ||
\t    (pool_bytes != 0 && (pool_pa == 0 || (pool_bytes & 0xfff) != 0))) {{
\t\tsay("vayu-venus: 1: FAILED: no queue memory to map\\n");
\t\treturn false;
\t}}
\thakios_smmu_lock();
\tif (!smmu_find()) {{
\t\thakios_smmu_unlock();
\t\treturn false;
\t}}
\t/* Compute SMR AFTER smmu_find() has initialized g_smmu_sid/g_smmu_sid_mask, and guard HYP denylist. */
\tsees = (1u << 31) | ((g_smmu_sid_mask & 0x7fffu) << 16) | (g_smmu_sid & 0x7fffu);
\tif (g_smmu_sid == 0 || (g_smmu_sid & ~0x7fffu) != 0 || (g_smmu_sid_mask & ~0x7fffu) != 0 ||
\t    (sees & 0x80007fffu) == 0x80000000u || (sees & 0x80007fffu) == 0x800002e0u) {{
\t\tsay("vayu-venus: 1: FAILED: refusing invalid/HYP-denylisted SMR %#x (sid %#x mask %#x)\\n",
\t\t    sees, g_smmu_sid, g_smmu_sid_mask);
\t\tg_smmu_match = ~0u;
\t\tg_smmu_context = 0;
\t\thakios_smmu_unlock();
\t\treturn false;
\t}}
\tg_smmu_tables_bytes = round_page((vm_size_t)((2 + thirds) * 4096));
\tg_smmu_tables = 0;
\tif (kmem_alloc(kernel_map, &g_smmu_tables, (vm_size_t)g_smmu_tables_bytes,
\t    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {{
\t\tsay("vayu-venus: 1: FAILED: no memory for the SMMU page tables\\n");
\t\tg_smmu_match = ~0u;
\t\tg_smmu_context = 0;
\t\thakios_smmu_unlock();
\t\treturn false;
\t}}
\ttable_pa = kvtophys(g_smmu_tables);
\tif (table_pa == 0 || (table_pa & 0x0000fffffffff000ULL) != table_pa) {{
\t\tsay("vayu-venus: 1: FAILED: SMMU table root PA %#llx is invalid\\n", (unsigned long long)table_pa);
\t\tkmem_free(kernel_map, g_smmu_tables, (vm_size_t)g_smmu_tables_bytes);
\t\tg_smmu_tables = 0;
\t\tg_smmu_tables_bytes = 0;
\t\tg_smmu_match = ~0u;
\t\tg_smmu_context = 0;
\t\thakios_smmu_unlock();
\t\treturn false;
\t}}
\troot = (uint64_t *)g_smmu_tables;
\tsecond = (uint64_t *)(g_smmu_tables + 4096);
\troot[(VENUS_IOVA >> 30) & 0x1ff] = kvtophys((vm_offset_t)second) | 3;
\tfor (uint32_t t = 0; t < thirds; t++) {{
\t\tthird = (uint64_t *)(g_smmu_tables + (2 + t) * 4096);

\t\tsecond[((VENUS_IOVA >> 21) & 0x1ff) + t] = kvtophys((vm_offset_t)third) | 3;
\t\tfor (uint32_t p = 0; p < 512 && t * 512 + p < pages; p++) {{
\t\t\tuint32_t index = t * 512 + p;
\t\t\tuint64_t phys = index < shared_pages ? pa + 4096ull * index :
\t\t\t                pool_pa + 4096ull * (index - shared_pages);

\t\t\tthird[p] = phys | VENUS_PTE;
\t\t}}
\t}}
\tfor (vm_offset_t line = g_smmu_tables; line < g_smmu_tables + (2 + thirds) * 4096; line += 64) {{
\t\t__asm__ volatile ("dc civac, %0" : : "r" (line));
\t}}
\t__asm__ volatile ("dsb sy" : : : "memory");
\ttable_root = table_pa | (uint64_t)g_smmu_context_n << 48;"""


# ---- Hunk 3b: smmu_up() diagnostics on SMR put() fail + trailing dsb sy before firmware_up() -------

HUNK_3B_ANCHOR = """\tif (!put(g_smmu_va, "smmu s2cr", SMMU_S2CR(g_smmu_match), g_smmu_context_n, 0x300ff) ||
\t    !put(g_smmu_va, "smmu smr", SMMU_SMR(g_smmu_match), sees, ~0u)) {
\t\thakios_smmu_unlock();
\t\treturn false;
\t}
\tif (rd(g_smmu_va + SMMU_SMR(g_smmu_match)) != sees ||
\t    (rd(g_smmu_va + SMMU_S2CR(g_smmu_match)) & 0x300ff) != g_smmu_context_n ||
\t    (rd(g_smmu_context + SMMU_CB_SCTLR) & 1) == 0 ||
\t    rd(g_smmu_context + SMMU_CB_TTBR0) != (uint32_t)table_root) {
\t\tsay("vayu-venus: 1: FAILED: the SMMU did not take what was written (smr %#x s2cr %#x sctlr %#x ttbr0 %#x): "
\t\t    "the hypervisor may own it\\n", rd(g_smmu_va + SMMU_SMR(g_smmu_match)),
\t\t    rd(g_smmu_va + SMMU_S2CR(g_smmu_match)), rd(g_smmu_context + SMMU_CB_SCTLR),
\t\t    rd(g_smmu_context + SMMU_CB_TTBR0));
\t\tsmmu_rejected(sees, g_smmu_context_n, (uint32_t)table_root);
\t\thakios_smmu_unlock();
\t\treturn false;
\t}
\thakios_smmu_unlock();"""

HUNK_3B_REPLACE = f"""\t{MARKER_SMMU_BARRIER}
\tif (!put(g_smmu_va, "smmu s2cr", SMMU_S2CR(g_smmu_match), g_smmu_context_n, 0x300ff) ||
\t    !put(g_smmu_va, "smmu smr", SMMU_SMR(g_smmu_match), sees, ~0u)) {{
\t\tsmmu_rejected(sees, g_smmu_context_n, (uint32_t)table_root);
\t\thakios_smmu_unlock();
\t\treturn false;
\t}}
\tif (rd(g_smmu_va + SMMU_SMR(g_smmu_match)) != sees ||
\t    (rd(g_smmu_va + SMMU_S2CR(g_smmu_match)) & 0x300ff) != g_smmu_context_n ||
\t    (rd(g_smmu_context + SMMU_CB_SCTLR) & 1) == 0 ||
\t    rd(g_smmu_context + SMMU_CB_TTBR0) != (uint32_t)table_root) {{
\t\tsay("vayu-venus: 1: FAILED: the SMMU did not take what was written (smr %#x s2cr %#x sctlr %#x ttbr0 %#x): "
\t\t    "the hypervisor may own it\\n", rd(g_smmu_va + SMMU_SMR(g_smmu_match)),
\t\t    rd(g_smmu_va + SMMU_S2CR(g_smmu_match)), rd(g_smmu_context + SMMU_CB_SCTLR),
\t\t    rd(g_smmu_context + SMMU_CB_TTBR0));
\t\tsmmu_rejected(sees, g_smmu_context_n, (uint32_t)table_root);
\t\thakios_smmu_unlock();
\t\treturn false;
\t}}
\t__asm__ volatile ("dsb sy" : : : "memory");
\thakios_smmu_unlock();"""


# ---- Hunk 4: show_sfr() invalidate cache BEFORE reading sfr[0] -------------------------------------

HUNK_4_ANCHOR = """static void
show_sfr(void)
{
\tvolatile uint32_t *sfr = shared32(VENUS_SFR_OFF);
\tuint32_t size = sfr[0];
\tchar text[200];

\tif (size < 8 || size > VENUS_SFR_BYTES) {
\t\treturn;
\t}
\tif (!shared_for_cpu(VENUS_SFR_OFF, VENUS_SFR_BYTES)) {
\t\treturn;
\t}
\tprintable(text, sizeof(text), (const uint8_t *)(g_shared_kva + VENUS_SFR_OFF + 4), size - 4);
\tsay("vayu-venus: 1: SFR: \\"%s\\"\\n", text);
}"""

HUNK_4_REPLACE = f"""{MARKER_SFR}
static void
show_sfr(void)
{{
\tvolatile uint32_t *sfr;
\tuint32_t size;
\tchar text[200];

\tif (!shared_for_cpu(VENUS_SFR_OFF, VENUS_SFR_BYTES)) {{
\t\treturn;
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tsfr = shared32(VENUS_SFR_OFF);
\tsize = sfr[0];
\tif (size < 8 || size > VENUS_SFR_BYTES) {{
\t\treturn;
\t}}
\tprintable(text, sizeof(text), (const uint8_t *)(g_shared_kva + VENUS_SFR_OFF + 4), size - 4);
\tsay("vayu-venus: 1: SFR: \\"%s\\"\\n", text);
}}"""


# ---- Hunk 5: venus_run() dsb sy + 500 ms poll + full (arg0 & 0xfe) error check ---------------------

HUNK_5_ANCHOR = """\twr(venus_va + CPU_CS_BASE + VIDC_CTRL_INIT, 1);
\tfor (unsigned i = 0; i < 100; i++) {
\t\targ0 = rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0);
\t\tif (arg0 != 0) {
\t\t\tbreak;
\t\t}
\t\tIOSleep(1);
\t}
\tif (arg0 == 0 || arg0 == 0xffffffffu) {
\t\tsay("vayu-venus: 1: FAILED: the firmware did not answer VIDC_CTRL_INIT (arg0 %#x after 100 ms: "
\t\t    "no clock, no power, or nothing behind the bus)\\n", arg0);
\t\tvenus_regs_dump("VIDC_CTRL_INIT");
\t\treturn false;
\t}
\tif ((arg0 & 0xfe) == 4) {
\t\tsay("vayu-venus: 1: FAILED: the firmware says the UC region is invalid (arg0 %#x)\\n", arg0);
\t\treturn false;
\t}"""

HUNK_5_REPLACE = f"""\t{MARKER_RUN}
\twr(venus_va + CPU_CS_BASE + VIDC_CTRL_INIT, 1);
\t__asm__ volatile ("dsb sy" : : : "memory");
\tfor (unsigned i = 0; i < 500; i++) {{
\t\targ0 = rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0);
\t\tif (arg0 != 0) {{
\t\t\tbreak;
\t\t}}
\t\tIOSleep(1);
\t}}
\tif (arg0 == 0 || arg0 == 0xffffffffu) {{
\t\tsay("vayu-venus: 1: FAILED: the firmware did not answer VIDC_CTRL_INIT (arg0 %#x after 500 ms: "
\t\t    "no clock, no power, or nothing behind the bus)\\n", arg0);
\t\tvenus_regs_dump("VIDC_CTRL_INIT");
\t\treturn false;
\t}}
\tif ((arg0 & 0xfe) == 4) {{
\t\tsay("vayu-venus: 1: FAILED: the firmware says the UC region is invalid (arg0 %#x)\\n", arg0);
\t\treturn false;
\t}}
\tif ((arg0 & 0xfe) != 0) {{
\t\tsay("vayu-venus: 1: FAILED: the firmware reported VIDC_CTRL_INIT error %#x (arg0 %#x)\\n",
\t\t    arg0 & 0xfe, arg0);
\t\tvenus_regs_dump("VIDC_CTRL_INIT");
\t\treturn false;
\t}}"""


# ---- Hunk 6: SCM_FOUR_VALUES 2-bit arginfo fix (gated behind opt-in vayu_venus_memprot) ------------

HUNK_6_ANCHOR = """ * Two namings of the same call are tried: the vendor BSP's SMC service (0x0c, the one this
 * kernel's MEM_PROT_ASSIGN uses, vayu_pas.c:1647-1660) and mainline's QCOM_SCM_SVC_MP 0x04 /
 * 0x0d.  The four values are plain VAL arguments: vayu_scm.c puts the type word in x1, so the
 * layout here is 4 << 0 | 1 << 4 | 1 << 8 | 1 << 12 | 1 << 16.
 */
#define SCM_FOUR_VALUES          0x11114ull"""

HUNK_6_REPLACE = f""" * Two namings of the same call are tried: the vendor BSP's SMC service (0x0c, the one this
 * kernel's MEM_PROT_ASSIGN uses, vayu_pas.c:1647-1660) and mainline's QCOM_SCM_SVC_MP 0x04 /
 * 0x0d.  The four values are plain VAL arguments: Qualcomm SCM encodes 4-bit nargs + 2-bit
 * type per arg (VAL=0, RO=1, RW=2), matching vayu_pas.c's SCM_ONE_VALUE=1 / SCM_THREE_VALUES=3.
 */
{MARKER_SCM}
#define SCM_FOUR_VALUES          4ull"""


HUNKS: Tuple[Hunk, ...] = (
    Hunk("smmu_families_overlap", MARKER_FAMILIES, HUNK_1_ANCHOR, HUNK_1_REPLACE),
    Hunk("smmu_find_overlap_and_cb_scan", MARKER_FIND, HUNK_2_ANCHOR, HUNK_2_REPLACE),
    Hunk("smmu_up_sees_after_find_and_guard", MARKER_SEES, HUNK_3_ANCHOR, HUNK_3_REPLACE),
    Hunk("smmu_up_post_smr_barrier", MARKER_SMMU_BARRIER, HUNK_3B_ANCHOR, HUNK_3B_REPLACE),
    Hunk("show_sfr_cache_order", MARKER_SFR, HUNK_4_ANCHOR, HUNK_4_REPLACE),
    Hunk("venus_run_poll_and_err", MARKER_RUN, HUNK_5_ANCHOR, HUNK_5_REPLACE),
    Hunk("scm_four_values_arginfo", MARKER_SCM, HUNK_6_ANCHOR, HUNK_6_REPLACE),
)


def verify_post_patch_invariants(src: str, label: str) -> None:
    """Verify structural and semantic invariants on patched vayu_venus.c."""
    check_c_balance(src, label)

    for m in ALL_MARKERS:
        if m not in src:
            raise RuntimeError(f"{label}: missing expected marker {m}")

    # Invariant 1: premature sees initializer before smmu_find() must be gone.
    if "sees = 1u << 31 | g_smmu_sid_mask << 16 | g_smmu_sid;" in src:
        raise RuntimeError(f"{label}: old premature sees computation still present!")

    # Invariant 2: sees computation must appear AFTER `if (!smmu_find())`.
    idx_find = src.find("if (!smmu_find()) {")
    idx_sees = src.find("sees = (1u << 31) | ((g_smmu_sid_mask & 0x7fffu) << 16) | (g_smmu_sid & 0x7fffu);")
    idx_smr_write = src.find('!put(g_smmu_va, "smmu smr", SMMU_SMR(g_smmu_match), sees, ~0u)')
    if idx_find < 0 or idx_sees < 0 or idx_smr_write < 0:
        raise RuntimeError(f"{label}: missing smmu_find/sees/SMR anchors after patch")
    if not (idx_find < idx_sees < idx_smr_write):
        raise RuntimeError(
            f"{label}: ordering broken (find={idx_find}, sees={idx_sees}, smr_write={idx_smr_write})"
        )

    # Invariant 3: HYP denylist guard present between sees computation and SMR write.
    idx_deny = src.find("(sees & 0x80007fffu) == 0x80000000u")
    if not (idx_sees < idx_deny < idx_smr_write):
        raise RuntimeError(f"{label}: HYP denylist guard not positioned between sees and SMR write")

    # Invariant 4: bidirectional overlap formula present and old buggy one gone.
    if "((stream ^ g_smmu_sid) & ~mask) == 0" in src:
        raise RuntimeError(f"{label}: old unidirectional overlap check still present!")
    if "((stream ^ g_smmu_sid) & ~(mask | g_smmu_sid_mask) & 0x7fffu) == 0" not in src:
        raise RuntimeError(f"{label}: bidirectional overlap check missing in smmu_find()!")

    # Invariant 5: active-CB skip loop present, old single-CB abort gone.
    if "context %u is on although no stream uses it: somebody's, left alone" in src:
        raise RuntimeError(f"{label}: old single-CB abort still present!")
    if "unreferenced context %u is already on (sctlr %#x); trying the next" not in src:
        raise RuntimeError(f"{label}: active-CB skip logic missing!")

    # Invariant 6: SCM_FOUR_VALUES fixed to 4ull.
    if "#define SCM_FOUR_VALUES          0x11114ull" in src:
        raise RuntimeError(f"{label}: old buggy SCM_FOUR_VALUES 0x11114ull still present!")
    if "#define SCM_FOUR_VALUES          4ull" not in src:
        raise RuntimeError(f"{label}: SCM_FOUR_VALUES 4ull missing!")


def patch_source(src: str, label: str) -> Tuple[str, List[str], List[str]]:
    """Apply all hunks idempotently in memory. Returns (new_src, applied_names, skipped_names)."""
    out = src
    applied: List[str] = []
    skipped: List[str] = []

    for h in HUNKS:
        if h.marker in out:
            skipped.append(h.name)
            continue
        cnt = out.count(h.anchor)
        if cnt != 1:
            raise RuntimeError(
                f"{label}: hunk '{h.name}' expected 1 occurrence of anchor, found {cnt}"
            )
        out = out.replace(h.anchor, h.replacement, 1)
        applied.append(h.name)

    verify_post_patch_invariants(out, label)
    return out, applied, skipped


def check_status(src: str, label: str) -> Tuple[bool, List[str], List[str]]:
    present = [h.name for h in HUNKS if h.marker in src]
    missing = [h.name for h in HUNKS if h.marker not in src]
    if not missing:
        verify_post_patch_invariants(src, label)
        return True, present, missing
    return False, present, missing


def resolve_venus_c(args: argparse.Namespace) -> Path:
    if args.venus_c:
        p = Path(args.venus_c)
    elif args.tree:
        p = Path(args.tree) / "bsd" / "dev" / "vayu_venus.c"
    else:
        raise SystemExit("ERROR: specify --venus-c PATH or --tree PATH")
    if not p.is_file():
        raise SystemExit(f"ERROR: file not found: {p}")
    return p


def run_self_test(src_path: Path) -> int:
    with tempfile.TemporaryDirectory(prefix="f43_02_selftest_") as td:
        tmp_c = Path(td) / "vayu_venus.c"
        shutil.copy2(src_path, tmp_c)
        orig_bytes = tmp_c.read_bytes()
        orig_text = orig_bytes.decode("utf-8")

        already, _, _ = check_status(orig_text, str(tmp_c))
        if already:
            print("[self-test] input file is already patched; verifying idempotent pass...")
            patched, applied, skipped = patch_source(orig_text, str(tmp_c))
            assert not applied and len(skipped) == len(HUNKS)
            assert patched == orig_text
            print("[self-test] PASS (already-patched idempotency verified)")
            return 0

        # 1. --check on unpatched must be False
        ok_before, _, missing_before = check_status(orig_text, str(tmp_c))
        assert not ok_before and len(missing_before) == len(HUNKS)

        # 2. --dry-run must succeed and leave file untouched
        patched_1, applied_1, skipped_1 = patch_source(orig_text, str(tmp_c))
        assert len(applied_1) == len(HUNKS) and not skipped_1
        assert tmp_c.read_bytes() == orig_bytes

        # 3. --apply writes patched output
        atomic_write(tmp_c, patched_1)
        ok_after, present_after, missing_after = check_status(tmp_c.read_text("utf-8"), str(tmp_c))
        assert ok_after and len(present_after) == len(HUNKS) and not missing_after

        # 4. 2nd --apply pass must be a strict no-op (exact byte equality)
        patched_2, applied_2, skipped_2 = patch_source(tmp_c.read_text("utf-8"), str(tmp_c))
        assert not applied_2 and len(skipped_2) == len(HUNKS)
        assert patched_2 == patched_1

        print(
            f"[self-test] PASS: {len(HUNKS)} hunks applied cleanly, C delimiters balanced, "
            f"all invariants verified, 2nd pass byte-identical."
        )
        return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="F43-02 SM8150 Venus SMMU idempotent patcher")
    ap.add_argument("--venus-c", help="Path to bsd/dev/vayu_venus.c")
    ap.add_argument("--tree", help="Path to vayu-shared root (resolves bsd/dev/vayu_venus.c)")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--dry-run", action="store_true", help="Validate and show diff without writing")
    mode.add_argument("--check", action="store_true", help="Exit 0 iff patch is already applied")
    mode.add_argument("--apply", action="store_true", help="Idempotently apply patch in place")
    mode.add_argument("--self-test", action="store_true", help="Run full temp-copy self-test")
    args = ap.parse_args()

    target = resolve_venus_c(args)

    if args.self_test:
        return run_self_test(target)

    src = target.read_text(encoding="utf-8")
    label = str(target)

    if args.check:
        ok, present, missing = check_status(src, label)
        if ok:
            print(f"[check] APPLIED ({len(present)}/{len(HUNKS)} hunks): {label}")
            return 0
        print(
            f"[check] NOT APPLIED ({len(present)}/{len(HUNKS)} present, "
            f"missing: {', '.join(missing)}): {label}"
        )
        return 1

    new_src, applied, skipped = patch_source(src, label)

    if args.dry_run:
        if not applied:
            print(f"[dry-run] ALREADY APPLIED ({len(skipped)}/{len(HUNKS)} hunks): {label}")
            return 0
        diff = list(
            difflib.unified_diff(
                src.splitlines(keepends=True),
                new_src.splitlines(keepends=True),
                fromfile=f"a/{target.name}",
                tofile=f"b/{target.name}",
                n=2,
            )
        )
        print(
            f"[dry-run] OK: would apply {len(applied)} hunks ({', '.join(applied)}), "
            f"skip {len(skipped)}; C balance & invariants PASS"
        )
        sys.stdout.writelines(diff)
        return 0

    if args.apply:
        if not applied:
            print(f"[apply] ALREADY APPLIED (no-op, {len(skipped)}/{len(HUNKS)} hunks): {label}")
            return 0
        atomic_write(target, new_src)
        print(
            f"[apply] APPLIED {len(applied)} hunks ({', '.join(applied)}) to {label}; "
            f"C balance & invariants PASS"
        )
        return 0

    return 2


if __name__ == "__main__":
    raise SystemExit(main())

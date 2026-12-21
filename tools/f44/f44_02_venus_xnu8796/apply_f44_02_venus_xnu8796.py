#!/usr/bin/env python3
"""
Track F44-02: SM8150 Venus Multi-OS Backport Patcher for XNU-8796 (iOS 16.5 & macOS 13.4).
Brace-checked, 2-pass idempotent patcher against byte-identical:
  - bsd/sys/vayu_venus_pwr.h (i16-f12 & mac-f12)
  - bsd/dev/vayu_venus.c     (i16-f12 & mac-f12)

Combines ALL SM8150 Venus fixes from F42-06 + F43-02 + R44-01 + R44-08:
  1. F42-06 (vayu_venus_pwr.h + vayu_venus.c):
     - 19-step Power Mode 4 (vayu_venus_pwr=4: base clks -> PLL0 -> per-domain GDSC/core/AXI ->
       deferred tolerant wrapper MMCC handshake -> resets), modes 0..3 unchanged.
     - Gates gcc video_axi0 (0xb024) on (g_gdsc_mask & 2) and gcc video_axi1 (0xb028) on
       (g_gdsc_mask & 4) in gcc_video_rest_up() and venus_resets().
     - Adds g_voted (vayu_venus_voted=1, auto-enabled for Mode 4) so SM8150 voted branches
       (0x8f4/0x890/0x8d0) with CLK_OFF=0 succeed cleanly.
     - Exact 17-step reverse teardown in venus_power_down() and vayu_venus_quiesce().
  2. F43-02 (vayu_venus.c):
     - Bidirectional 15-bit Apps-SMMU SMR overlap mask:
       ((stream ^ g_smmu_sid) & ~(mask | g_smmu_sid_mask) & 0x7fffu) == 0.
     - Active-CB skipping in smmu_find() (unmaps skipped CBs; clean ~0u fail state).
     - Computes SMR `sees` AFTER smmu_find() with SM8150 HYP denylist guard
       (rejects 0x80000000 and 0x800002e0 under 0x80007fffu), validates table/L3 PAs & L2
       bounds, adds memory clobbers and trailing `dsb sy`.
     - Fixes SCM_FOUR_VALUES from broken 0x11114ull to 4ull (4 plain VAL arguments).
     - Fixes show_sfr() to invalidate SFR cache + `dmb sy` BEFORE reading sfr[0], and calls
       show_sfr() on VIDC_CTRL_INIT timeout and firmware error.
  3. R44-01 (vayu_venus.c):
     - Exact SM8150 / Linux hfi_venus.c 3 MiB HFI shared layout:
       VENUS_TABLE_OFF = 0x0, VENUS_QUEUES_OFF = 0xc0, VENUS_SFR_OFF = 0x259000,
       VENUS_SHARED_BYTES = 0x300000 (3 MiB), VENUS_POOL_IOVA = 0x25b00000.
     - UC_REGION_ADDR = CPU_CS_SCIACMDARG2 = 0x25800000, UC_REGION_SIZE = 0x300000,
       SFR_ADDR = 0x25a59000, CPU_CS_SCIACMDARG0 = 0 pre-clear, WRAPPER_INTR_MASK = 0x8
       (overridable via vayu_venus_imask), 500 ms VIDC_CTRL_INIT poll + full (arg0 & 0xfe) check.
     - Exact SMMU L3 4 KiB page-table mapping for 3 MiB shared block + pool at 0x25b00000.
  4. R44-08 (vayu_venus.c):
     - Respects XNU-8796 XNU_MONITOR=0 / __ARM_PTE_PHYSMAP__=0 WB L2 physmap: default safe
       mode (vayu_venus_wcomb=0) uses pure WB kmem_alloc_contig() + explicit 64-byte-line
       cache-sync helpers (shared_for_device / shared_for_cpu / table_for_device / table_for_cpu),
       eliminating unsafe WB/NC alias crashes. Optional vayu_venus_wcomb=1 enables diagnostic A/B.
     - Strictly opt-in: vayu_venus=0 default untouched.

Usage:
  python3 apply_f44_02_venus_xnu8796.py --tree /path/to/xnu8796-tree [--dry-run|--check|--apply]
  python3 apply_f44_02_venus_xnu8796.py --venus-c ... --venus-pwr-h ... [--dry-run|--check|--apply]
  python3 apply_f44_02_venus_xnu8796.py --venus-c ... --venus-pwr-h ... --self-test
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

# ---- Markers ---------------------------------------------------------------------------------------

MARKER_PWR_H = "/* F44_02_VENUS_XNU8796_PWR_MODE4 */"

MARKER_STATE = "/* F44_02_X8796_STATE_VARS */"
MARKER_GCC = "/* F44_02_X8796_GCC_GATING */"
MARKER_GDSC = "/* F44_02_X8796_DEFERRED_MMCC */"
MARKER_VOTED = "/* F44_02_X8796_CC_VOTED */"
MARKER_MODE4_EXEC = "/* F44_02_X8796_MODE4_EXEC */"
MARKER_SMMU_FIND = "/* F44_02_X8796_SMMU_FIND */"
MARKER_SMMU_UP = "/* F44_02_X8796_SMMU_UP */"
MARKER_HFI_LAYOUT = "/* F44_02_X8796_HFI_LAYOUT_AND_SYNC */"
MARKER_HFI_SYNC = "/* F44_02_X8796_HFI_SYNC_AND_SFR */"
MARKER_VENUS_RUN = "/* F44_02_X8796_VENUS_RUN */"
MARKER_SCM = "/* F44_02_X8796_SCM_FOUR_VALUES */"
MARKER_QUIESCE = "/* F44_02_X8796_MODE4_QUIESCE */"
MARKER_INIT = "/* F44_02_X8796_INIT_ARGS */"

ALL_VENUS_C_MARKERS = (
    MARKER_STATE,
    MARKER_GCC,
    MARKER_GDSC,
    MARKER_VOTED,
    MARKER_MODE4_EXEC,
    MARKER_SMMU_FIND,
    MARKER_SMMU_UP,
    MARKER_HFI_LAYOUT,
    MARKER_HFI_SYNC,
    MARKER_VENUS_RUN,
    MARKER_SCM,
    MARKER_QUIESCE,
    MARKER_INIT,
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


# ============================================================================
# Target A: bsd/sys/vayu_venus_pwr.h (F42-06 Mode 4)
# ============================================================================

PWR_H_ANCHOR = """\tVAYU_VENUS_POWER_RESETS,        /* the four block resets, the interrupt mask, the ack */
\tVAYU_VENUS_POWER_STEPS
};

#define VAYU_VENUS_POWER_LEGACY         0u      /* k25: GDSCs first, MMCC CONTROL <- 0, fatal */
#define VAYU_VENUS_POWER_CLOCKS_FIRST_1 1u      /* clocks first, MMCC CONTROL <- 1, tolerant */
#define VAYU_VENUS_POWER_CLOCKS_FIRST_0 2u      /* clocks first, MMCC CONTROL <- 0, tolerant */
#define VAYU_VENUS_POWER_LEGACY_1       3u      /* k25 order, MMCC CONTROL <- 1, tolerant */
#define VAYU_VENUS_POWER_MODES          4u

/*
 * The value written to WRAPPER_VCODEC0_MMCC_POWER_CONTROL in this mode, or -1 for the k25
 * handshake (CONTROL <- 0, and a missing acknowledgement is a failure).
 */
static inline int
vayu_venus_mmcc_control(uint32_t mode)
{
\tswitch (mode) {
\tcase VAYU_VENUS_POWER_CLOCKS_FIRST_1:
\tcase VAYU_VENUS_POWER_LEGACY_1:
\t\treturn 1;
\tcase VAYU_VENUS_POWER_CLOCKS_FIRST_0:
\t\treturn 0;
\tdefault:
\t\treturn -1;
\t}
}

/* True for the modes whose order is clocks first; the k25 order is what everything else gets. */
static inline int
vayu_venus_clocks_first(uint32_t mode)
{
\treturn mode == VAYU_VENUS_POWER_CLOCKS_FIRST_1 || mode == VAYU_VENUS_POWER_CLOCKS_FIRST_0;
}

/*
 * Fill steps[0..count) with the order for `mode' and return the count, or 0 if the buffer is
 * too small.  Every step appears exactly once.  An unknown mode gets the k25 order: nothing
 * new is ever run by accident.
 */
static inline unsigned
vayu_venus_power_plan(uint32_t mode, uint8_t *steps, unsigned capacity)
{
\tstatic const uint8_t legacy[] = {
\t\tVAYU_VENUS_POWER_RAILS, VAYU_VENUS_POWER_BCM, VAYU_VENUS_POWER_GCC_AHB,
\t\tVAYU_VENUS_POWER_GDSC_MVSC, VAYU_VENUS_POWER_GDSC_MVS0, VAYU_VENUS_POWER_GDSC_MVS1,
\t\tVAYU_VENUS_POWER_GCC_REST, VAYU_VENUS_POWER_CC_XO, VAYU_VENUS_POWER_PLL0,
\t\tVAYU_VENUS_POWER_IRIS_RCG, VAYU_VENUS_POWER_IRIS_AHB, VAYU_VENUS_POWER_MVSC_CORE,
\t\tVAYU_VENUS_POWER_MVS0_CORE, VAYU_VENUS_POWER_MVS1_CORE, VAYU_VENUS_POWER_RESETS,
\t};
\tstatic const uint8_t clocks_first[] = {
\t\tVAYU_VENUS_POWER_RAILS, VAYU_VENUS_POWER_BCM, VAYU_VENUS_POWER_GCC_AHB,
\t\tVAYU_VENUS_POWER_GCC_REST, VAYU_VENUS_POWER_CC_XO, VAYU_VENUS_POWER_PLL0,
\t\tVAYU_VENUS_POWER_IRIS_RCG, VAYU_VENUS_POWER_IRIS_AHB, VAYU_VENUS_POWER_MVSC_CORE,
\t\tVAYU_VENUS_POWER_MVS0_CORE, VAYU_VENUS_POWER_MVS1_CORE, VAYU_VENUS_POWER_GDSC_MVSC,
\t\tVAYU_VENUS_POWER_GDSC_MVS0, VAYU_VENUS_POWER_GDSC_MVS1, VAYU_VENUS_POWER_RESETS,
\t};
\tconst uint8_t *from = vayu_venus_clocks_first(mode) ? clocks_first : legacy;
\tunsigned count = vayu_venus_clocks_first(mode) ?
\t    (unsigned)(sizeof(clocks_first) / sizeof(clocks_first[0])) :
\t    (unsigned)(sizeof(legacy) / sizeof(legacy[0]));

\tif (steps == 0 || capacity < count) {
\t\treturn 0;
\t}
\tfor (unsigned i = 0; i < count; i++) {
\t\tsteps[i] = from[i];
\t}
\treturn count;
}

static inline const char *
vayu_venus_power_step_name(uint32_t step)
{
\tswitch (step) {
\tcase VAYU_VENUS_POWER_RAILS: return "rails";
\tcase VAYU_VENUS_POWER_BCM: return "bcm";
\tcase VAYU_VENUS_POWER_GCC_AHB: return "gcc video_ahb";
\tcase VAYU_VENUS_POWER_GCC_REST: return "gcc video_xo/axic/axi0/axi1";
\tcase VAYU_VENUS_POWER_CC_XO: return "video_cc_xo";
\tcase VAYU_VENUS_POWER_PLL0: return "pll0";
\tcase VAYU_VENUS_POWER_IRIS_RCG: return "iris_clk_src";
\tcase VAYU_VENUS_POWER_IRIS_AHB: return "video_cc_iris_ahb";
\tcase VAYU_VENUS_POWER_MVSC_CORE: return "video_cc_mvsc_core";
\tcase VAYU_VENUS_POWER_MVS0_CORE: return "video_cc_mvs0_core";
\tcase VAYU_VENUS_POWER_MVS1_CORE: return "video_cc_mvs1_core";
\tcase VAYU_VENUS_POWER_GDSC_MVSC: return "GDSC mvsc";
\tcase VAYU_VENUS_POWER_GDSC_MVS0: return "GDSC mvs0";
\tcase VAYU_VENUS_POWER_GDSC_MVS1: return "GDSC mvs1";
\tcase VAYU_VENUS_POWER_RESETS: return "resets";
\tdefault: return "?";
\t}
}"""

PWR_H_REPLACE = f"""\tVAYU_VENUS_POWER_RESETS,        /* the four block resets, the interrupt mask, the ack */
\t{MARKER_PWR_H}
\tVAYU_VENUS_POWER_GCC_XO,        /* gcc video_xo 0xb040 */
\tVAYU_VENUS_POWER_GCC_AXIC,      /* gcc video_axic 0xb02c (after GDSC_MVSC + MVSC_CORE) */
\tVAYU_VENUS_POWER_GCC_AXI0,      /* gcc video_axi0 0xb024 (after GDSC_MVS0 + MVS0_CORE, mask & 2) */
\tVAYU_VENUS_POWER_GCC_AXI1,      /* gcc video_axi1 0xb028 (after GDSC_MVS1 + MVS1_CORE, mask & 4) */
\tVAYU_VENUS_POWER_MMCC_HANDSHAKE,/* deferred wrapper MMCC 0x94/0x90 (+0x114/0x110) + HW_CONTROL */
\tVAYU_VENUS_POWER_STEPS
}};

#define VAYU_VENUS_POWER_LEGACY         0u      /* k25: GDSCs first, MMCC CONTROL <- 0, fatal */
#define VAYU_VENUS_POWER_CLOCKS_FIRST_1 1u      /* clocks first, MMCC CONTROL <- 1, tolerant */
#define VAYU_VENUS_POWER_CLOCKS_FIRST_0 2u      /* clocks first, MMCC CONTROL <- 0, tolerant */
#define VAYU_VENUS_POWER_LEGACY_1       3u      /* k25 order, MMCC CONTROL <- 1, tolerant */
#define VAYU_VENUS_POWER_GDSC_THEN_REST 4u      /* F42-06: base clks -> per-domain GDSC/core/AXI -> deferred MMCC -> resets */
#define VAYU_VENUS_POWER_MODES          5u

/*
 * The value written to WRAPPER_VCODEC0_MMCC_POWER_CONTROL in this mode, or -1 for the k25
 * handshake (CONTROL <- 0, and a missing acknowledgement is a failure).
 */
static inline int
vayu_venus_mmcc_control(uint32_t mode)
{{
\tswitch (mode) {{
\tcase VAYU_VENUS_POWER_CLOCKS_FIRST_1:
\tcase VAYU_VENUS_POWER_LEGACY_1:
\tcase VAYU_VENUS_POWER_GDSC_THEN_REST:
\t\treturn 1;
\tcase VAYU_VENUS_POWER_CLOCKS_FIRST_0:
\t\treturn 0;
\tdefault:
\t\treturn -1;
\t}}
}}

/* True for the modes whose order is clocks first; the k25 order is what everything else gets. */
static inline int
vayu_venus_clocks_first(uint32_t mode)
{{
\treturn mode == VAYU_VENUS_POWER_CLOCKS_FIRST_1 || mode == VAYU_VENUS_POWER_CLOCKS_FIRST_0;
}}

/* True when wrapper MMCC handshake and GDSC HW_CONTROL are deferred until after core+AXI clocks. */
static inline int
vayu_venus_mmcc_deferred(uint32_t mode)
{{
\treturn mode == VAYU_VENUS_POWER_GDSC_THEN_REST;
}}

static inline const char *
vayu_venus_power_mode_name(uint32_t mode)
{{
\tswitch (mode) {{
\tcase VAYU_VENUS_POWER_CLOCKS_FIRST_1:
\tcase VAYU_VENUS_POWER_CLOCKS_FIRST_0:
\t\treturn "clocks first";
\tcase VAYU_VENUS_POWER_LEGACY_1:
\t\treturn "the k25 order (tolerant)";
\tcase VAYU_VENUS_POWER_GDSC_THEN_REST:
\t\treturn "GDSC-then-AXI (deferred MMCC)";
\tdefault:
\t\treturn "the k25 order";
\t}}
}}

/*
 * Fill steps[0..count) with the order for `mode' and return the count, or 0 if the buffer is
 * too small.  An unknown mode gets the k25 order: nothing new is ever run by accident.
 */
static inline unsigned
vayu_venus_power_plan(uint32_t mode, uint8_t *steps, unsigned capacity)
{{
\tstatic const uint8_t legacy[] = {{
\t\tVAYU_VENUS_POWER_RAILS, VAYU_VENUS_POWER_BCM, VAYU_VENUS_POWER_GCC_AHB,
\t\tVAYU_VENUS_POWER_GDSC_MVSC, VAYU_VENUS_POWER_GDSC_MVS0, VAYU_VENUS_POWER_GDSC_MVS1,
\t\tVAYU_VENUS_POWER_GCC_REST, VAYU_VENUS_POWER_CC_XO, VAYU_VENUS_POWER_PLL0,
\t\tVAYU_VENUS_POWER_IRIS_RCG, VAYU_VENUS_POWER_IRIS_AHB, VAYU_VENUS_POWER_MVSC_CORE,
\t\tVAYU_VENUS_POWER_MVS0_CORE, VAYU_VENUS_POWER_MVS1_CORE, VAYU_VENUS_POWER_RESETS,
\t}};
\tstatic const uint8_t clocks_first[] = {{
\t\tVAYU_VENUS_POWER_RAILS, VAYU_VENUS_POWER_BCM, VAYU_VENUS_POWER_GCC_AHB,
\t\tVAYU_VENUS_POWER_GCC_REST, VAYU_VENUS_POWER_CC_XO, VAYU_VENUS_POWER_PLL0,
\t\tVAYU_VENUS_POWER_IRIS_RCG, VAYU_VENUS_POWER_IRIS_AHB, VAYU_VENUS_POWER_MVSC_CORE,
\t\tVAYU_VENUS_POWER_MVS0_CORE, VAYU_VENUS_POWER_MVS1_CORE, VAYU_VENUS_POWER_GDSC_MVSC,
\t\tVAYU_VENUS_POWER_GDSC_MVS0, VAYU_VENUS_POWER_GDSC_MVS1, VAYU_VENUS_POWER_RESETS,
\t}};
\tstatic const uint8_t gdsc_then_rest[] = {{
\t\tVAYU_VENUS_POWER_RAILS, VAYU_VENUS_POWER_BCM, VAYU_VENUS_POWER_GCC_AHB,
\t\tVAYU_VENUS_POWER_CC_XO, VAYU_VENUS_POWER_GCC_XO,
\t\tVAYU_VENUS_POWER_PLL0, VAYU_VENUS_POWER_IRIS_RCG, VAYU_VENUS_POWER_IRIS_AHB,
\t\tVAYU_VENUS_POWER_GDSC_MVSC, VAYU_VENUS_POWER_MVSC_CORE, VAYU_VENUS_POWER_GCC_AXIC,
\t\tVAYU_VENUS_POWER_GDSC_MVS0, VAYU_VENUS_POWER_MVS0_CORE, VAYU_VENUS_POWER_GCC_AXI0,
\t\tVAYU_VENUS_POWER_GDSC_MVS1, VAYU_VENUS_POWER_MVS1_CORE, VAYU_VENUS_POWER_GCC_AXI1,
\t\tVAYU_VENUS_POWER_MMCC_HANDSHAKE, VAYU_VENUS_POWER_RESETS,
\t}};
\tconst uint8_t *from;
\tunsigned count;

\tif (mode == VAYU_VENUS_POWER_GDSC_THEN_REST) {{
\t\tfrom = gdsc_then_rest;
\t\tcount = (unsigned)(sizeof(gdsc_then_rest) / sizeof(gdsc_then_rest[0]));
\t}} else if (vayu_venus_clocks_first(mode)) {{
\t\tfrom = clocks_first;
\t\tcount = (unsigned)(sizeof(clocks_first) / sizeof(clocks_first[0]));
\t}} else {{
\t\tfrom = legacy;
\t\tcount = (unsigned)(sizeof(legacy) / sizeof(legacy[0]));
\t}}

\tif (steps == 0 || capacity < count) {{
\t\treturn 0;
\t}}
\tfor (unsigned i = 0; i < count; i++) {{
\t\tsteps[i] = from[i];
\t}}
\treturn count;
}}

static inline const char *
vayu_venus_power_step_name(uint32_t step)
{{
\tswitch (step) {{
\tcase VAYU_VENUS_POWER_RAILS: return "rails";
\tcase VAYU_VENUS_POWER_BCM: return "bcm";
\tcase VAYU_VENUS_POWER_GCC_AHB: return "gcc video_ahb";
\tcase VAYU_VENUS_POWER_GCC_REST: return "gcc video_xo/axic/axi0/axi1";
\tcase VAYU_VENUS_POWER_CC_XO: return "video_cc_xo";
\tcase VAYU_VENUS_POWER_PLL0: return "pll0";
\tcase VAYU_VENUS_POWER_IRIS_RCG: return "iris_clk_src";
\tcase VAYU_VENUS_POWER_IRIS_AHB: return "video_cc_iris_ahb";
\tcase VAYU_VENUS_POWER_MVSC_CORE: return "video_cc_mvsc_core";
\tcase VAYU_VENUS_POWER_MVS0_CORE: return "video_cc_mvs0_core";
\tcase VAYU_VENUS_POWER_MVS1_CORE: return "video_cc_mvs1_core";
\tcase VAYU_VENUS_POWER_GDSC_MVSC: return "GDSC mvsc";
\tcase VAYU_VENUS_POWER_GDSC_MVS0: return "GDSC mvs0";
\tcase VAYU_VENUS_POWER_GDSC_MVS1: return "GDSC mvs1";
\tcase VAYU_VENUS_POWER_RESETS: return "resets";
\tcase VAYU_VENUS_POWER_GCC_XO: return "gcc video_xo";
\tcase VAYU_VENUS_POWER_GCC_AXIC: return "gcc video_axic";
\tcase VAYU_VENUS_POWER_GCC_AXI0: return "gcc video_axi0";
\tcase VAYU_VENUS_POWER_GCC_AXI1: return "gcc video_axi1";
\tcase VAYU_VENUS_POWER_MMCC_HANDSHAKE: return "wrapper MMCC handshake";
\tdefault: return "?";
\t}}
}}"""

PWR_H_HUNKS: List[Hunk] = [
    Hunk("pwr_h_mode4", MARKER_PWR_H, PWR_H_ANCHOR, PWR_H_REPLACE),
]


# ============================================================================
# Target B: bsd/dev/vayu_venus.c (F42-06 + F43-02 + R44-01 + R44-08)
# ============================================================================

# ---- Hunk 0: Update top-of-file HFI doc comment (0x2600000 -> 0x300000) ----------------------------

HUNK_DOC_ANCHOR = """ *               UC_REGION_ADDR 0x64 = table IOVA, UC_REGION_SIZE 0x68 = 0x2600000,"""

HUNK_DOC_REPLACE = """ *               UC_REGION_ADDR 0x64 = table IOVA (0x25800000), UC_REGION_SIZE 0x68 = 0x300000,"""

# ---- Hunk 1: Boot-arg & state variables ------------------------------------------------------------

HUNK_STATE_ANCHOR = """#define VENUS_INTR_ALL          0x1c            /* A2HWD | A2HVCODEC | A2HCPU; mask all for M1 */"""

HUNK_STATE_REPLACE = f"""{MARKER_STATE}
#define VENUS_INTR_ALL          0x1c            /* A2HWD | A2HVCODEC | A2HCPU */
#define VENUS_INTR_MASK_BOOT    0x8u            /* hfi_venus.c WRAPPER_INTR_MASK_A2HVCODEC_MASK */"""

HUNK_STATE_VARS_ANCHOR = """static uint32_t g_pwr = VAYU_VENUS_POWER_LEGACY;  /* vayu_venus_pwr: the power-up order and MMCC polarity */
static uint32_t g_memprot;              /* vayu_venus_memprot: 0 none, 1/2 the CP ranges of TrustZone */
static uint32_t g_regs;                 /* vayu_venus_regs=1: dump the power registers after a good power-up */"""

HUNK_STATE_VARS_REPLACE = """static uint32_t g_pwr = VAYU_VENUS_POWER_LEGACY;  /* vayu_venus_pwr: the power-up order and MMCC polarity */
static uint32_t g_memprot;              /* vayu_venus_memprot: 0 none, 1/2 the CP ranges of TrustZone */
static uint32_t g_regs;                 /* vayu_venus_regs=1: dump the power registers after a good power-up */
static uint32_t g_voted;                /* vayu_venus_voted=1: a voted branch is on when CLK_OFF is clear */
static uint32_t g_intr_mask = VENUS_INTR_MASK_BOOT; /* vayu_venus_imask: WRAPPER_INTR_MASK at boot (default 0x8) */
static uint32_t g_wcomb;                /* vayu_venus_wcomb=1: opt-in WCOMB alias (default 0: safe WB + sync) */"""

HUNK_SMMU_SHARED_STATE_ANCHOR = """static bool g_power_started, g_power_up;
static bool g_smmu_on;
static uint32_t g_smmu_match = ~0u, g_smmu_context_n, g_smmu_old_smr, g_smmu_old_s2cr, g_smmu_old_sctlr;
static vm_offset_t g_smmu_va, g_smmu_second, g_smmu_context, g_smmu_tables;
static uint64_t g_smmu_tables_bytes;

static vm_offset_t g_shared_kva;        /* the kmem_alloc_contig() address (cached, never touched) */
static vm_offset_t g_shared;            /* the same memory, VM_WIMG_WCOMB: every queue access */
static uint64_t g_shared_bytes;
static uint32_t g_table_iova, g_sfr_iova;

/*
 * M2/M3's buffers: one contiguous block of ours, right after the 38 MB HFI block in the same
 * venus_ns IOVA pool (0x27e00000 = 0x25800000 + 0x2600000), mapped by the same SMMU context.
 * The CPU alias is cached: every hand-off does its own cache maintenance (clean before the
 * firmware reads, invalidate before we read what it wrote).
 */"""

HUNK_SMMU_SHARED_STATE_REPLACE = """static bool g_power_started, g_power_up;
static bool g_smmu_on;
static uint32_t g_smmu_match = ~0u, g_smmu_context_n, g_smmu_old_smr, g_smmu_old_s2cr, g_smmu_old_sctlr;
static uint32_t g_smmu_sid, g_smmu_sid_mask;
static vm_offset_t g_smmu_va, g_smmu_second, g_smmu_context, g_smmu_tables;
static uint64_t g_smmu_tables_bytes;

static vm_offset_t g_shared_kva;        /* kmem_alloc_contig() WB address (3 MiB HFI block) */
static vm_offset_t g_shared;            /* active CPU mapping (WB default; WCOMB only if vayu_venus_wcomb=1) */
static bool g_shared_is_wcomb;          /* true iff g_shared is a separate ml_io_map_unmappable() WCOMB alias */
static uint64_t g_shared_bytes;
static uint32_t g_table_iova, g_sfr_iova;

/*
 * M2/M3's buffers: one contiguous block of ours, right after the 3 MiB HFI block in the same
 * venus_ns IOVA pool (0x25b00000 = 0x25800000 + 0x300000), mapped at 4 KiB granularity by the
 * same SMMU context. The CPU mapping is cached WB with explicit 64-byte-line cache sync.
 */"""

# ---- Hunk 2: GCC gating + gcc_branch_down() --------------------------------------------------------

HUNK_GCC_ANCHOR = """static bool
gcc_video_rest_up(void)
{
\tfor (unsigned i = 1; i < sizeof(g_gcc) / sizeof(g_gcc[0]); i++) {
\t\tif (!gcc_branch_up(&g_gcc[i])) {
\t\t\treturn false;
\t\t}
\t}
\treturn true;
}

static void
gcc_video_down(void)
{
\tfor (int i = (int)(sizeof(g_gcc) / sizeof(g_gcc[0])) - 1; i >= 0; i--) {
\t\tstruct venus_gcc_branch *b = &g_gcc[i];
\t\tuint32_t value;

\t\tif (!*b->ours) {
\t\t\tcontinue;
\t\t}
\t\tvalue = rd(gcc_va + b->cbcr);
\t\twr(gcc_va + b->cbcr, value & ~1u);
\t\tif (!b->delay) {
\t\t\t(void)wait_bits(gcc_va, b->cbcr, 1u << 31, true, 500, &value);
\t\t} else {
\t\t\tdelay(10);
\t\t\tvalue = rd(gcc_va + b->cbcr);
\t\t}
\t\tsay("vayu-venus: 1: %s off (cbcr %#x = %#x)\\n", b->name, b->cbcr, value);
\t\t*b->ours = false;
\t}
}"""

HUNK_GCC_REPLACE = f"""{MARKER_GCC}
static void
gcc_branch_down(struct venus_gcc_branch *b)
{{
\tuint32_t value;

\tif (gcc_va == 0 || !*b->ours) {{
\t\treturn;
\t}}
\tvalue = rd(gcc_va + b->cbcr);
\twr(gcc_va + b->cbcr, value & ~1u);
\tif (!b->delay) {{
\t\t(void)wait_bits(gcc_va, b->cbcr, 1u << 31, true, 500, &value);
\t}} else {{
\t\tdelay(10);
\t\tvalue = rd(gcc_va + b->cbcr);
\t}}
\tsay("vayu-venus: 1: %s off (cbcr %#x = %#x)\\n", b->name, b->cbcr, value);
\t*b->ours = false;
}}

static bool
gcc_video_rest_up(void)
{{
\tfor (unsigned i = 1; i < sizeof(g_gcc) / sizeof(g_gcc[0]); i++) {{
\t\tif (g_gcc[i].cbcr == 0xb024 && (g_gdsc_mask & 2u) == 0) {{
\t\t\tsay("vayu-venus: 1: %s: not asked for (vayu_venus_gdsc %#x), left as found\\n",
\t\t\t    g_gcc[i].name, g_gdsc_mask);
\t\t\tcontinue;
\t\t}}
\t\tif (g_gcc[i].cbcr == 0xb028 && (g_gdsc_mask & 4u) == 0) {{
\t\t\tsay("vayu-venus: 1: %s: not asked for (vayu_venus_gdsc %#x), left as found\\n",
\t\t\t    g_gcc[i].name, g_gdsc_mask);
\t\t\tcontinue;
\t\t}}
\t\tif (!gcc_branch_up(&g_gcc[i])) {{
\t\t\treturn false;
\t\t}}
\t}}
\treturn true;
}}

static void
gcc_video_down(void)
{{
\tfor (int i = (int)(sizeof(g_gcc) / sizeof(g_gcc[0])) - 1; i >= 0; i--) {{
\t\tgcc_branch_down(&g_gcc[i]);
\t}}
}}"""

# ---- Hunk 3: Deferred wrapper MMCC handshake -------------------------------------------------------

HUNK_GDSC_ANCHOR = """static bool
gdsc_up(struct venus_gdsc *g)
{
\tuint32_t value;
\tunsigned index = (unsigned)(g - g_gdsc);
\tint mmcc = vayu_venus_mmcc_control(g_pwr);
\tbool acked = false, turned_on = false;

\tif ((g_gdsc_mask & g->mask) == 0) {
\t\tsay("vayu-venus: 1: %s GDSC: not asked for (vayu_venus_gdsc %#x), left as found (%#x)\\n",
\t\t    g->name, g_gdsc_mask, rd(videoc_va + g->offset));
\t\treturn true;
\t}
\tvalue = rd(videoc_va + g->offset);
\tif ((value & (1u << 31)) != 0) {
\t\tsay("vayu-venus: 1: %s GDSC: on already (%#x), left on\\n", g->name, value);
\t} else {
\t\tg_gdsc_ours[index] = true;
\t\tturned_on = true;
\t\tif (g->hw_trigger) {
\t\t\tgdsc_hw_record(g, index);
\t\t}
\t\t/* SW_COLLAPSE cleared, and SW_OVERRIDE (bit 2) too: the hardware state machine sequences. */
\t\tvalue = rd(videoc_va + g->offset);
\t\twr(videoc_va + g->offset, value & ~(1u | 1u << 2));
\t\tif (!wait_bits(videoc_va, g->offset, 1u << 31, true, 5000, &value)) {
\t\t\tsay("vayu-venus: 1: FAILED: %s GDSC did not come on (%#x)\\n", g->name, value);
\t\t\treturn false;
\t\t}
\t\tsay("vayu-venus: 1: %s GDSC on (%#x)\\n", g->name, value);
\t\t/*
\t\t * The k25 order handed the domain back to the hardware trigger here.  With the MMCC
\t\t * handshake asked for (vayu_venus_pwr 1/3), the trigger is set only after the
\t\t * handshake acknowledged: a hardware-triggered domain whose MMCC has not asked for
\t\t * power is collapsed by the trigger again.
\t\t */
\t\tif (g->hw_trigger && mmcc < 0) {
\t\t\twr(videoc_va + g->offset, rd(videoc_va + g->offset) | (1u << 1));
\t\t\tdelay(1);
\t\t\tsay("vayu-venus: 1: %s GDSC hardware trigger on (gdscr %#x)\\n", g->name,
\t\t\t    rd(videoc_va + g->offset));
\t\t}
\t}
\tif (g->ctrl != 0) {
\t\tg_wrapper_old[index] = rd(venus_va + WRAPPER_BASE + g->ctrl);
\t\tg_wrapper_ours[index] = true;
\t\tsay("vayu-venus: 1: %s MMCC: status %#x, control %#x before; writing %d%s\\n", g->name,
\t\t    rd(venus_va + WRAPPER_BASE + g->status), g_wrapper_old[index],
\t\t    mmcc < 0 ? 0 : mmcc, mmcc < 0 ? " (the k25 handshake, a missing ack is fatal)" : "");
\t\twr(venus_va + WRAPPER_BASE + g->ctrl, mmcc < 0 ? 0 : (uint32_t)mmcc);
\t\tacked = wait_bits(venus_va + WRAPPER_BASE, g->status, 1u << 1, true,
\t\t    mmcc < 0 ? 1000 : 2000, &value);
\t\tif (!acked) {
\t\t\tif (mmcc < 0) {
\t\t\t\tsay("vayu-venus: 1: FAILED: %s MMCC handshake did not acknowledge (status %#x)\\n",
\t\t\t\t    g->name, value);
\t\t\t\treturn false;
\t\t\t}
\t\t\t/*
\t\t\t * The tolerant modes go on: PWR_ON is what the ARM9 and its AXI port need, and a
\t\t\t * wrong polarity guess must not hide the rest of the bring-up (VIDC_CTRL_INIT,
\t\t\t * SYS_INIT).  The domain is left under software control, never to the trigger.
\t\t\t */
\t\t\tsay("vayu-venus: 1: %s MMCC handshake: control %d, status %#x after 2 ms: NO ACK; "
\t\t\t    "the domain stays under software control (gdscr %#x)\\n", g->name,
\t\t\t    mmcc < 0 ? 0 : mmcc, value, rd(videoc_va + g->offset));
\t\t} else {
\t\t\tsay("vayu-venus: 1: %s MMCC handshake: control %#x -> %d, status %#x (acknowledged)\\n",
\t\t\t    g->name, g_wrapper_old[index], mmcc < 0 ? 0 : mmcc, value);
\t\t}
\t}
\tif (g->hw_trigger && mmcc >= 0 && acked && turned_on) {
\t\twr(videoc_va + g->offset, rd(videoc_va + g->offset) | (1u << 1));
\t\tdelay(1);
\t\tsay("vayu-venus: 1: %s GDSC hardware trigger on after the handshake (gdscr %#x)\\n", g->name,
\t\t    rd(videoc_va + g->offset));
\t}
\treturn true;
}

static void
gdsc_down(struct venus_gdsc *g)
{
\tuint32_t value;
\tunsigned index = (unsigned)(g - g_gdsc);

\tif (g_wrapper_ours[index] && g->ctrl != 0) {
\t\twr(venus_va + WRAPPER_BASE + g->ctrl, g_wrapper_old[index]);
\t\t(void)wait_bits(venus_va + WRAPPER_BASE, g->status, 1u << 1,
\t\t    g_wrapper_old[index] == 0, 1000, &value);
\t\tg_wrapper_ours[index] = false;
\t\tsay("vayu-venus: 1: %s MMCC handshake put back to %#x (status %#x)\\n",
\t\t    g->name, g_wrapper_old[index], value);
\t}"""

HUNK_GDSC_REPLACE = f"""{MARKER_GDSC}
static bool
gdsc_mmcc_handshake(struct venus_gdsc *g)
{{
\tuint32_t value;
\tunsigned index = (unsigned)(g - g_gdsc);
\tint mmcc = vayu_venus_mmcc_control(g_pwr);
\tbool acked = false;

\tif ((g_gdsc_mask & g->mask) == 0 || g->ctrl == 0) {{
\t\treturn true;
\t}}
\tg_wrapper_old[index] = rd(venus_va + WRAPPER_BASE + g->ctrl);
\tg_wrapper_ours[index] = true;
\tsay("vayu-venus: 1: %s MMCC: status %#x, control %#x before; writing %d%s\\n", g->name,
\t    rd(venus_va + WRAPPER_BASE + g->status), g_wrapper_old[index],
\t    mmcc < 0 ? 0 : mmcc, mmcc < 0 ? " (the k25 handshake, a missing ack is fatal)" : "");
\twr(venus_va + WRAPPER_BASE + g->ctrl, mmcc < 0 ? 0 : (uint32_t)mmcc);
\tacked = wait_bits(venus_va + WRAPPER_BASE, g->status, 1u << 1, true,
\t    mmcc < 0 ? 1000 : 2000, &value);
\tif (!acked) {{
\t\tif (mmcc < 0) {{
\t\t\tsay("vayu-venus: 1: FAILED: %s MMCC handshake did not acknowledge (status %#x)\\n",
\t\t\t    g->name, value);
\t\t\treturn false;
\t\t}}
\t\t/*
\t\t * Tolerant modes keep the domain under software control (bit 1 HW_CONTROL stays 0)
\t\t * so bring-up continues through VIDC_CTRL_INIT / SYS_INIT.
\t\t */
\t\tsay("vayu-venus: 1: %s MMCC handshake: control %d, status %#x after 2 ms: NO ACK; "
\t\t    "the domain stays under software control (gdscr %#x)\\n", g->name,
\t\t    mmcc < 0 ? 0 : mmcc, value, rd(videoc_va + g->offset));
\t\treturn true;
\t}}
\tsay("vayu-venus: 1: %s MMCC handshake: control %#x -> %d, status %#x (acknowledged)\\n",
\t    g->name, g_wrapper_old[index], mmcc < 0 ? 0 : mmcc, value);
\tif (g->hw_trigger && mmcc >= 0 && g_gdsc_ours[index]) {{
\t\twr(videoc_va + g->offset, rd(videoc_va + g->offset) | (1u << 1));
\t\tdelay(1);
\t\tsay("vayu-venus: 1: %s GDSC hardware trigger on after the handshake (gdscr %#x)\\n", g->name,
\t\t    rd(videoc_va + g->offset));
\t}}
\treturn true;
}}

static void
gdsc_mmcc_down(struct venus_gdsc *g)
{{
\tuint32_t value;
\tunsigned index = (unsigned)(g - g_gdsc);

\tif (venus_va != 0 && g_wrapper_ours[index] && g->ctrl != 0) {{
\t\twr(venus_va + WRAPPER_BASE + g->ctrl, g_wrapper_old[index]);
\t\t(void)wait_bits(venus_va + WRAPPER_BASE, g->status, 1u << 1,
\t\t    g_wrapper_old[index] == 0, 1000, &value);
\t\tg_wrapper_ours[index] = false;
\t\tsay("vayu-venus: 1: %s MMCC handshake put back to %#x (status %#x)\\n",
\t\t    g->name, g_wrapper_old[index], value);
\t}}
}}

static bool
gdsc_up(struct venus_gdsc *g)
{{
\tuint32_t value;
\tunsigned index = (unsigned)(g - g_gdsc);
\tint mmcc = vayu_venus_mmcc_control(g_pwr);

\tif ((g_gdsc_mask & g->mask) == 0) {{
\t\tsay("vayu-venus: 1: %s GDSC: not asked for (vayu_venus_gdsc %#x), left as found (%#x)\\n",
\t\t    g->name, g_gdsc_mask, rd(videoc_va + g->offset));
\t\treturn true;
\t}}
\tvalue = rd(videoc_va + g->offset);
\tif ((value & (1u << 31)) != 0) {{
\t\tsay("vayu-venus: 1: %s GDSC: on already (%#x), left on\\n", g->name, value);
\t}} else {{
\t\tg_gdsc_ours[index] = true;
\t\tif (g->hw_trigger) {{
\t\t\tgdsc_hw_record(g, index);
\t\t}}
\t\t/* SW_COLLAPSE cleared, and SW_OVERRIDE (bit 2) too: the hardware state machine sequences. */
\t\tvalue = rd(videoc_va + g->offset);
\t\twr(videoc_va + g->offset, value & ~(1u | 1u << 2));
\t\tif (!wait_bits(videoc_va, g->offset, 1u << 31, true, 5000, &value)) {{
\t\t\tsay("vayu-venus: 1: FAILED: %s GDSC did not come on (%#x)\\n", g->name, value);
\t\t\treturn false;
\t\t}}
\t\tsay("vayu-venus: 1: %s GDSC on (%#x)\\n", g->name, value);
\t\tif (g->hw_trigger && mmcc < 0) {{
\t\t\twr(videoc_va + g->offset, rd(videoc_va + g->offset) | (1u << 1));
\t\t\tdelay(1);
\t\t\tsay("vayu-venus: 1: %s GDSC hardware trigger on (gdscr %#x)\\n", g->name,
\t\t\t    rd(videoc_va + g->offset));
\t\t}}
\t}}
\tif (g->ctrl != 0 && vayu_venus_mmcc_deferred(g_pwr)) {{
\t\tsay("vayu-venus: 1: %s MMCC handshake and HW_CONTROL deferred until after core+AXI clocks\\n",
\t\t    g->name);
\t\treturn true;
\t}}
\treturn gdsc_mmcc_handshake(g);
}}

static void
gdsc_down(struct venus_gdsc *g)
{{
\tuint32_t value;
\tunsigned index = (unsigned)(g - g_gdsc);

\tgdsc_mmcc_down(g);"""

# ---- Hunk 4: cc_branch_up() g_voted support + safe teardown guard ----------------------------------

HUNK_VOTED_ANCHOR = """\tif (b->voted) {
\t\t/*
\t\t * BRANCH_HALT_VOTED: the CBCR has no CLK_OFF bit to poll (the vendor driver's
\t\t * clk_branch does not wait on one either); the enable bit is the whole answer.
\t\t * k25 waited on bit 31 here, which a voted branch never sets.
\t\t */
\t\tdelay(10);
\t\tvalue = rd(videoc_va + b->cbcr);
\t\tif ((value & 1u) == 0) {
\t\t\tsay("vayu-venus: 1: FAILED: %s does not take its enable (voted branch, cbcr %#x = %#x)\\n",
\t\t\t    b->name, b->cbcr, value);
\t\t\treturn false;
\t\t}
\t\tsay("vayu-venus: 1: %s: cbcr %#x -> %#x (on, voted branch)\\n", b->name, b->cbcr, value);
\t\treturn true;
\t}"""

HUNK_VOTED_REPLACE = f"""\t{MARKER_VOTED}
\tif (b->voted) {{
\t\t/*
\t\t * SM8150 BRANCH_HALT_VOTED branches (0x8f4/0x890/0x8d0) read 0 after enable write
\t\t * (enable bit 0 clear, CLK_OFF bit 31 clear: not halted). With g_voted=1 (auto-set
\t\t * for Mode 4 or via vayu_venus_voted=1), CLK_OFF==0 counts as on.
\t\t */
\t\tdelay(10);
\t\tvalue = rd(videoc_va + b->cbcr);
\t\tif ((value & 1u) == 0) {{
\t\t\tif (g_voted != 0 && (value & (1u << 31)) == 0) {{
\t\t\t\tsay("vayu-venus: 1: %s: cbcr %#x = %#x (enable bit reads 0, CLK_OFF clear: "
\t\t\t\t    "not halted, taken as on; vayu_venus_voted=1)\\n", b->name, b->cbcr, value);
\t\t\t\treturn true;
\t\t\t}}
\t\t\tsay("vayu-venus: 1: FAILED: %s does not take its enable (voted branch, cbcr %#x = %#x)\\n",
\t\t\t    b->name, b->cbcr, value);
\t\t\treturn false;
\t\t}}
\t\tsay("vayu-venus: 1: %s: cbcr %#x -> %#x (on, voted branch)\\n", b->name, b->cbcr, value);
\t\treturn true;
\t}}"""

# ---- Hunk 5: Mode 4 venus_resets / venus_power_step / venus_power_up / venus_power_down ------------

HUNK_MODE4_EXEC_ANCHOR = """/* The four block resets, then the firmware's line masked and its leftovers acknowledged. */
static void
venus_resets(void)
{
\tvenus_reset_pulse(gcc_va, "gcc video_axic", 0xb02c);
\tvenus_reset_pulse(videoc_va, "video_cc mvsc_core", 0x850);
\tvenus_reset_pulse(gcc_va, "gcc video_axi0", 0xb024);
\tvenus_reset_pulse(gcc_va, "gcc video_axi1", 0xb028);
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, 0);
\twr(venus_va + CPU_CS_BASE + CPU_CS_A2HSOFTINTCLR, 1);
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_CLEAR, VENUS_INTR_ALL);
}

/* One step of vayu_venus_power_plan().  False stops the power-up; the teardown runs in reverse. */
static bool
venus_power_step(uint32_t step)
{
\tswitch (step) {
\tcase VAYU_VENUS_POWER_RAILS:
\t\treturn rails_up();
\tcase VAYU_VENUS_POWER_BCM:
\t\treturn bcm_up();
\tcase VAYU_VENUS_POWER_GCC_AHB:
\t\treturn gcc_video_ahb_up();
\tcase VAYU_VENUS_POWER_GCC_REST:
\t\treturn gcc_video_rest_up();
\tcase VAYU_VENUS_POWER_CC_XO:
\t\treturn cc_branch_up(&g_cc[0]);
\tcase VAYU_VENUS_POWER_PLL0:
\t\treturn pll0_up();
\tcase VAYU_VENUS_POWER_IRIS_RCG:
\t\treturn iris_rcg_up();
\tcase VAYU_VENUS_POWER_IRIS_AHB:
\t\treturn cc_branch_up(&g_cc[1]);
\tcase VAYU_VENUS_POWER_MVSC_CORE:
\t\treturn cc_branch_up(&g_cc[2]);
\tcase VAYU_VENUS_POWER_MVS0_CORE:
\t\tif ((g_gdsc_mask & 2u) == 0) {
\t\t\tsay("vayu-venus: 1: video_cc_mvs0_core: not asked for (vayu_venus_gdsc %#x), left as found\\n",
\t\t\t    g_gdsc_mask);
\t\t\treturn true;
\t\t}
\t\treturn cc_branch_up(&g_cc[3]);
\tcase VAYU_VENUS_POWER_MVS1_CORE:
\t\tif ((g_gdsc_mask & 4u) == 0) {
\t\t\tsay("vayu-venus: 1: video_cc_mvs1_core: not asked for (vayu_venus_gdsc %#x), left as found\\n",
\t\t\t    g_gdsc_mask);
\t\t\treturn true;
\t\t}
\t\treturn cc_branch_up(&g_cc[4]);
\tcase VAYU_VENUS_POWER_GDSC_MVSC:
\t\treturn gdsc_up(&g_gdsc[0]);
\tcase VAYU_VENUS_POWER_GDSC_MVS0:
\t\treturn gdsc_up(&g_gdsc[1]);
\tcase VAYU_VENUS_POWER_GDSC_MVS1:
\t\treturn gdsc_up(&g_gdsc[2]);
\tcase VAYU_VENUS_POWER_RESETS:
\t\tvenus_resets();
\t\treturn true;
\tdefault:
\t\tsay("vayu-venus: 1: FAILED: power step %u is not one of the plan's\\n", step);
\t\treturn false;
\t}
}

static bool
venus_power_up(void)
{
\tuint8_t plan[VAYU_VENUS_POWER_STEPS];
\tunsigned steps;

\tif (!blocks_map()) {
\t\treturn false;
\t}
\tg_power_started = true;
\tsteps = vayu_venus_power_plan(g_pwr, plan, sizeof(plan));
\tif (steps == 0) {
\t\tsay("vayu-venus: 1: FAILED: no power plan for vayu_venus_pwr=%u\\n", g_pwr);
\t\treturn false;
\t}
\tsay("vayu-venus: 1: power-up plan %u (%s, MMCC control %d): %u steps\\n", g_pwr,
\t    vayu_venus_clocks_first(g_pwr) ? "clocks first" : "the k25 order",
\t    vayu_venus_mmcc_control(g_pwr), steps);
\tfor (unsigned i = 0; i < steps; i++) {
\t\tsay("vayu-venus: 1: power step %u/%u: %s\\n", i + 1, steps,
\t\t    vayu_venus_power_step_name(plan[i]));
\t\tif (!venus_power_step(plan[i])) {
\t\t\tsay("vayu-venus: 1: FAILED: power step %u/%u (%s); the teardown runs in reverse\\n",
\t\t\t    i + 1, steps, vayu_venus_power_step_name(plan[i]));
\t\t\tvenus_regs_dump("the failed step");
\t\t\treturn false;
\t\t}
\t}
\tg_power_up = true;
\tif (g_regs) {
\t\tvenus_regs_dump("after power-up");
\t}
\tsay("vayu-venus: 1: powered: rails, BCM%s, GCC, GDSCs %#x, PLL0 %s, iris RCG, branches, %u-step "
\t    "plan %u; the firmware's interrupt is masked\\n", g_bcm_voted ? " (video NoC/DDR)" : "", g_gdsc_mask,
\t    g_xo ? "skipped" : "at 2 x the iris rate", steps, g_pwr);
\treturn true;
}

static void
venus_power_down(void)
{
\tfor (int i = (int)(sizeof(g_cc) / sizeof(g_cc[0])) - 1; i >= 0; i--) {
\t\tcc_branch_down(&g_cc[i]);
\t}
\tiris_rcg_down();
\tpll0_down();
\tfor (int i = (int)(sizeof(g_gdsc) / sizeof(g_gdsc[0])) - 1; i >= 0; i--) {
\t\tgdsc_down(&g_gdsc[i]);
\t}
\tgcc_video_down();
\tbcm_down();                             /* last: nothing above may touch DDR after this */"""

HUNK_MODE4_EXEC_REPLACE = f"""{MARKER_MODE4_EXEC}
/* The active block resets (gated on g_gdsc_mask), then the firmware's line masked and acked. */
static void
venus_resets(void)
{{
\tvenus_reset_pulse(gcc_va, "gcc video_axic", 0xb02c);
\tvenus_reset_pulse(videoc_va, "video_cc mvsc_core", 0x850);
\tif ((g_gdsc_mask & 2u) != 0) {{
\t\tvenus_reset_pulse(gcc_va, "gcc video_axi0", 0xb024);
\t}} else {{
\t\tsay("vayu-venus: 1: reset gcc video_axi0 (0xb024): skipped (vayu_venus_gdsc %#x)\\n",
\t\t    g_gdsc_mask);
\t}}
\tif ((g_gdsc_mask & 4u) != 0) {{
\t\tvenus_reset_pulse(gcc_va, "gcc video_axi1", 0xb028);
\t}} else {{
\t\tsay("vayu-venus: 1: reset gcc video_axi1 (0xb028): skipped (vayu_venus_gdsc %#x)\\n",
\t\t    g_gdsc_mask);
\t}}
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, 0);
\twr(venus_va + CPU_CS_BASE + CPU_CS_A2HSOFTINTCLR, 1);
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_CLEAR, VENUS_INTR_ALL);
}}

/* One step of vayu_venus_power_plan().  False stops the power-up; the teardown runs in reverse. */
static bool
venus_power_step(uint32_t step)
{{
\tswitch (step) {{
\tcase VAYU_VENUS_POWER_RAILS:
\t\treturn rails_up();
\tcase VAYU_VENUS_POWER_BCM:
\t\treturn bcm_up();
\tcase VAYU_VENUS_POWER_GCC_AHB:
\t\treturn gcc_video_ahb_up();
\tcase VAYU_VENUS_POWER_GCC_REST:
\t\treturn gcc_video_rest_up();
\tcase VAYU_VENUS_POWER_GCC_XO:
\t\treturn gcc_branch_up(&g_gcc[1]);
\tcase VAYU_VENUS_POWER_GCC_AXIC:
\t\treturn gcc_branch_up(&g_gcc[2]);
\tcase VAYU_VENUS_POWER_GCC_AXI0:
\t\tif ((g_gdsc_mask & 2u) == 0) {{
\t\t\tsay("vayu-venus: 1: gcc video_axi0: not asked for (vayu_venus_gdsc %#x), left as found\\n",
\t\t\t    g_gdsc_mask);
\t\t\treturn true;
\t\t}}
\t\treturn gcc_branch_up(&g_gcc[3]);
\tcase VAYU_VENUS_POWER_GCC_AXI1:
\t\tif ((g_gdsc_mask & 4u) == 0) {{
\t\t\tsay("vayu-venus: 1: gcc video_axi1: not asked for (vayu_venus_gdsc %#x), left as found\\n",
\t\t\t    g_gdsc_mask);
\t\t\treturn true;
\t\t}}
\t\treturn gcc_branch_up(&g_gcc[4]);
\tcase VAYU_VENUS_POWER_CC_XO:
\t\treturn cc_branch_up(&g_cc[0]);
\tcase VAYU_VENUS_POWER_PLL0:
\t\treturn pll0_up();
\tcase VAYU_VENUS_POWER_IRIS_RCG:
\t\treturn iris_rcg_up();
\tcase VAYU_VENUS_POWER_IRIS_AHB:
\t\treturn cc_branch_up(&g_cc[1]);
\tcase VAYU_VENUS_POWER_MVSC_CORE:
\t\treturn cc_branch_up(&g_cc[2]);
\tcase VAYU_VENUS_POWER_MVS0_CORE:
\t\tif ((g_gdsc_mask & 2u) == 0) {{
\t\t\tsay("vayu-venus: 1: video_cc_mvs0_core: not asked for (vayu_venus_gdsc %#x), left as found\\n",
\t\t\t    g_gdsc_mask);
\t\t\treturn true;
\t\t}}
\t\treturn cc_branch_up(&g_cc[3]);
\tcase VAYU_VENUS_POWER_MVS1_CORE:
\t\tif ((g_gdsc_mask & 4u) == 0) {{
\t\t\tsay("vayu-venus: 1: video_cc_mvs1_core: not asked for (vayu_venus_gdsc %#x), left as found\\n",
\t\t\t    g_gdsc_mask);
\t\t\treturn true;
\t\t}}
\t\treturn cc_branch_up(&g_cc[4]);
\tcase VAYU_VENUS_POWER_GDSC_MVSC:
\t\treturn gdsc_up(&g_gdsc[0]);
\tcase VAYU_VENUS_POWER_GDSC_MVS0:
\t\treturn gdsc_up(&g_gdsc[1]);
\tcase VAYU_VENUS_POWER_GDSC_MVS1:
\t\treturn gdsc_up(&g_gdsc[2]);
\tcase VAYU_VENUS_POWER_MMCC_HANDSHAKE:
\t\tif (!gdsc_mmcc_handshake(&g_gdsc[1])) {{
\t\t\treturn false;
\t\t}}
\t\treturn gdsc_mmcc_handshake(&g_gdsc[2]);
\tcase VAYU_VENUS_POWER_RESETS:
\t\tvenus_resets();
\t\treturn true;
\tdefault:
\t\tsay("vayu-venus: 1: FAILED: power step %u is not one of the plan's\\n", step);
\t\treturn false;
\t}}
}}

static bool
venus_power_up(void)
{{
\tuint8_t plan[VAYU_VENUS_POWER_STEPS];
\tunsigned steps;

\tif (!blocks_map()) {{
\t\treturn false;
\t}}
\tg_power_started = true;
\tsteps = vayu_venus_power_plan(g_pwr, plan, sizeof(plan));
\tif (steps == 0) {{
\t\tsay("vayu-venus: 1: FAILED: no power plan for vayu_venus_pwr=%u\\n", g_pwr);
\t\treturn false;
\t}}
\tsay("vayu-venus: 1: power-up plan %u (%s, MMCC control %d): %u steps\\n", g_pwr,
\t    vayu_venus_power_mode_name(g_pwr), vayu_venus_mmcc_control(g_pwr), steps);
\tfor (unsigned i = 0; i < steps; i++) {{
\t\tsay("vayu-venus: 1: power step %u/%u: %s\\n", i + 1, steps,
\t\t    vayu_venus_power_step_name(plan[i]));
\t\tif (!venus_power_step(plan[i])) {{
\t\t\tsay("vayu-venus: 1: FAILED: power step %u/%u (%s); the teardown runs in reverse\\n",
\t\t\t    i + 1, steps, vayu_venus_power_step_name(plan[i]));
\t\t\tvenus_regs_dump("the failed step");
\t\t\treturn false;
\t\t}}
\t}}
\tg_power_up = true;
\tif (g_regs) {{
\t\tvenus_regs_dump("after power-up");
\t}}
\tsay("vayu-venus: 1: powered: rails, BCM%s, GCC, GDSCs %#x, PLL0 %s, iris RCG, branches, %u-step "
\t    "plan %u; the firmware's interrupt is masked\\n", g_bcm_voted ? " (video NoC/DDR)" : "", g_gdsc_mask,
\t    g_xo ? "skipped" : "at 2 x the iris rate", steps, g_pwr);
\treturn true;
}}

static void
venus_power_down(void)
{{
\tif (vayu_venus_mmcc_deferred(g_pwr)) {{
\t\t/* Exact 17-step reverse teardown of mode 4: MMCC -> per-domain AXI/core/GDSC -> base clks -> BCM */
\t\tgdsc_mmcc_down(&g_gdsc[2]);
\t\tgdsc_mmcc_down(&g_gdsc[1]);
\t\tgcc_branch_down(&g_gcc[4]);     /* gcc video_axi1 */
\t\tif (videoc_va != 0) {{
\t\t\tcc_branch_down(&g_cc[4]);       /* video_cc_mvs1_core */
\t\t\tgdsc_down(&g_gdsc[2]);          /* GDSC mvs1 */
\t\t}}
\t\tgcc_branch_down(&g_gcc[3]);     /* gcc video_axi0 */
\t\tif (videoc_va != 0) {{
\t\t\tcc_branch_down(&g_cc[3]);       /* video_cc_mvs0_core */
\t\t\tgdsc_down(&g_gdsc[1]);          /* GDSC mvs0 */
\t\t}}
\t\tgcc_branch_down(&g_gcc[2]);     /* gcc video_axic */
\t\tif (videoc_va != 0) {{
\t\t\tcc_branch_down(&g_cc[2]);       /* video_cc_mvsc_core */
\t\t\tgdsc_down(&g_gdsc[0]);          /* GDSC mvsc */
\t\t\tcc_branch_down(&g_cc[1]);       /* video_cc_iris_ahb */
\t\t\tiris_rcg_down();
\t\t\tpll0_down();
\t\t}}
\t\tgcc_branch_down(&g_gcc[1]);     /* gcc video_xo */
\t\tif (videoc_va != 0) {{
\t\t\tcc_branch_down(&g_cc[0]);       /* video_cc_xo */
\t\t}}
\t\tgcc_branch_down(&g_gcc[0]);     /* gcc video_ahb */
\t}} else {{
\t\tif (videoc_va != 0) {{
\t\t\tfor (int i = (int)(sizeof(g_cc) / sizeof(g_cc[0])) - 1; i >= 0; i--) {{
\t\t\t\tcc_branch_down(&g_cc[i]);
\t\t\t}}
\t\t\tiris_rcg_down();
\t\t\tpll0_down();
\t\t\tfor (int i = (int)(sizeof(g_gdsc) / sizeof(g_gdsc[0])) - 1; i >= 0; i--) {{
\t\t\t\tgdsc_down(&g_gdsc[i]);
\t\t\t}}
\t\t}}
\t\tgcc_video_down();
\t}}
\tbcm_down();                             /* last: nothing above may touch DDR after this */"""

# ---- Hunk 6: Apps-SMMU smmu_find() (F43-02 bidirectional 15-bit overlap + active-CB skip) ----------

HUNK_SMMU_FIND_ANCHOR = """\tpage = (idr1 >> 31) ? 0x10000 : 0x1000;
\tpages = 2u << ((idr1 >> 28) & 7);
\tg_smmu_match = ~0u;
\tfor (uint32_t n = 0; n < matches && SMMU_SMR(n) < 0xc00; n++) {
\t\tuint32_t smr = rd(g_smmu_va + SMMU_SMR(n)), s2cr = rd(g_smmu_va + SMMU_S2CR(n));
\t\tuint32_t stream = smr & 0x7fff, mask = (smr >> 16) & 0x7fff;

\t\tif ((smr >> 31) != 0) {
\t\t\tused[s2cr & 0xff] = true;
\t\t\tif (((stream ^ VENUS_SID) & ~mask) == 0) {
\t\t\t\tsay("vayu-venus: 1: FAILED: match register %u covers streams %#x/%#x already "
\t\t\t\t    "(smr %#x, s2cr %#x): somebody's, left alone\\n", n, VENUS_SID, VENUS_SID_MASK, smr, s2cr);
\t\t\t\treturn false;
\t\t\t}
\t\t} else if (g_smmu_match == ~0u) {
\t\t\tg_smmu_match = n;
\t\t\tg_smmu_old_smr = smr;
\t\t\tg_smmu_old_s2cr = s2cr;
\t\t}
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

HUNK_SMMU_FIND_REPLACE = f"""\t{MARKER_SMMU_FIND}
\tpage = (idr1 >> 31) ? 0x10000 : 0x1000;
\tpages = 2u << ((idr1 >> 28) & 7);
\tg_smmu_sid = VENUS_SID;
\tg_smmu_sid_mask = VENUS_SID_MASK;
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
\t\t\tml_io_unmap(cb_va, 0x1000);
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

# ---- Hunk 7: Apps-SMMU smmu_up() (sees after smmu_find, HYP guard, L3 3MiB+pool validation, dsb) ---

HUNK_SMMU_UP_ANCHOR = """/*
 * The queues' and (M2) the buffer pool's physical pages at VENUS_IOVA behind a stage-1 context
 * of ours: context first, then the match register, exactly vayu_camera.c's order
 * (vayu_camera.c:2403-2521). The two blocks are contiguous in IOVA space -- the pool starts
 * at VENUS_IOVA + VENUS_SHARED_BYTES, a 2 MB boundary -- but not in physical memory.
 */
static bool
smmu_up(vm_offset_t base, uint64_t bytes, vm_offset_t pool, uint64_t pool_bytes)
{
\tuint64_t *root, *second, *third, table_root, total = bytes + pool_bytes;
\tuint32_t thirds = (uint32_t)((total + 0x1fffff) >> 21), pages = (uint32_t)(total >> 12);
\tuint32_t shared_pages = (uint32_t)(bytes >> 12);
\tuint32_t value, sees = 1u << 31 | (uint32_t)VENUS_SID_MASK << 16 | VENUS_SID;

\tif (bytes == 0 || base == 0 || (bytes & 0xfff) != 0 ||
\t    (pool_bytes != 0 && (pool == 0 || (pool_bytes & 0xfff) != 0))) {
\t\tsay("vayu-venus: 1: FAILED: no queue memory to map\\n");
\t\treturn false;
\t}
\tlck_mtx_lock(&hakios_smmu_lock);
\tif (!smmu_find()) {
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}
\tg_smmu_tables_bytes = round_page((vm_size_t)((2 + thirds) * 4096));
\tg_smmu_tables = 0;
\tif (kmem_alloc(kernel_map, &g_smmu_tables, (vm_size_t)g_smmu_tables_bytes,
\t    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
\t\tsay("vayu-venus: 1: FAILED: no memory for the SMMU page tables\\n");
\t\tlck_mtx_unlock(&hakios_smmu_lock);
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
\t\t\tvm_offset_t phys = index < shared_pages ? base + 4096ull * index :
\t\t\t                   pool + 4096ull * (index - shared_pages);

\t\t\tthird[p] = kvtophys(phys) | VENUS_PTE;
\t\t}
\t}
\tfor (vm_offset_t line = g_smmu_tables; line < g_smmu_tables + (2 + thirds) * 4096; line += 64) {
\t\t__asm__ volatile ("dc civac, %0" : : "r" (line));
\t}
\t__asm__ volatile ("dsb sy");
\ttable_root = kvtophys(g_smmu_tables) | (uint64_t)g_smmu_context_n << 48;
\tsay("vayu-venus: 1: smmu: context %u gets our tables for %llu KB at %#llx%s; match register %u sends "
\t    "streams %#x/%#x through it\\n", g_smmu_context_n, (unsigned long long)(total >> 10),
\t    (unsigned long long)VENUS_IOVA,
\t    pool_bytes != 0 ? " and the buffer pool after them" : "",
\t    g_smmu_match, VENUS_SID, VENUS_SID_MASK);
\tif (!put(g_smmu_context, "smmu sctlr", SMMU_CB_SCTLR, 0, ~0u) ||
\t    !put(g_smmu_second, "smmu cba2r", SMMU_CBA2R(g_smmu_context_n), SMMU_CBA2R_64_BIT, ~0u) ||
\t    !put(g_smmu_second, "smmu cbar", SMMU_CBAR(g_smmu_context_n), SMMU_CBAR_STAGE_1, 0x30000) ||
\t    !put(g_smmu_context, "smmu tcr2", SMMU_CB_TCR2, SMMU_TCR2, SMMU_TCR2) ||
\t    !put(g_smmu_context, "smmu tcr", SMMU_CB_TCR, SMMU_TCR_39_BITS, ~0u) ||
\t    !put(g_smmu_context, "smmu ttbr0", SMMU_CB_TTBR0, (uint32_t)table_root, ~0u) ||
\t    !put(g_smmu_context, "smmu ttbr0 high", SMMU_CB_TTBR0 + 4, (uint32_t)(table_root >> 32), ~0u) ||
\t    !put(g_smmu_context, "smmu ttbr1", SMMU_CB_TTBR1, 0, ~0u) ||
\t    !put(g_smmu_context, "smmu ttbr1 high", SMMU_CB_TTBR1 + 4, 0, ~0u) ||
\t    !put(g_smmu_context, "smmu mair0", SMMU_CB_MAIR0, SMMU_MAIR0, ~0u) ||
\t    !put(g_smmu_context, "smmu mair1", SMMU_CB_MAIR1, 0, ~0u)) {
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}
\twr(g_smmu_context + SMMU_CB_FSR, SMMU_FSR_ALL);
\twr(g_smmu_context + SMMU_CB_TLBIASID, g_smmu_context_n);
\twr(g_smmu_context + SMMU_CB_TLBSYNC, 1);
\tif (!wait_bits(g_smmu_context, SMMU_CB_TLBSTATUS, 1, false, 10000, &value)) {
\t\tsay("vayu-venus: 1: FAILED: the SMMU does not finish forgetting old translations (tlbstatus %#x)\\n", value);
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}
\tif (!put(g_smmu_context, "smmu sctlr", SMMU_CB_SCTLR, SMMU_SCTLR_ON, 1)) {
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}
\tg_smmu_on = true;
\tif (!put(g_smmu_va, "smmu s2cr", SMMU_S2CR(g_smmu_match), g_smmu_context_n, 0x300ff) ||
\t    !put(g_smmu_va, "smmu smr", SMMU_SMR(g_smmu_match), sees, ~0u)) {
\t\tlck_mtx_unlock(&hakios_smmu_lock);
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
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}
\tlck_mtx_unlock(&hakios_smmu_lock);
\tsay("vayu-venus: 1: smmu: streams %#x/%#x go through context %u with our page tables\\n",
\t    VENUS_SID, VENUS_SID_MASK, g_smmu_context_n);
\treturn true;
}"""

HUNK_SMMU_UP_REPLACE = f"""{MARKER_SMMU_UP}
/*
 * The 3 MiB HFI block (0x25800000..0x25afffff) and (M2) the buffer pool (0x25b00000+)
 * mapped at 4 KiB L3 granularity behind a stage-1 context of ours: context first, then
 * the match register. Notice 0x25b00000 starts at L2 slot 301, L3 index 256 (1 MiB boundary).
 */
static bool
smmu_up(vm_offset_t base, uint64_t bytes, vm_offset_t pool, uint64_t pool_bytes)
{{
\tuint64_t *root, *second, *third, table_pa, table_root, total = bytes + pool_bytes;
\tuint32_t l2_start = (uint32_t)((VENUS_IOVA >> 21) & 0x1ffu);
\tuint32_t thirds = (uint32_t)((total + 0x1fffffULL) >> 21), pages = (uint32_t)(total >> 12);
\tuint32_t shared_pages = (uint32_t)(bytes >> 12);
\tuint32_t value, sees = 0;

\tif (bytes == 0 || base == 0 || (bytes & 0xfff) != 0 ||
\t    (pool_bytes != 0 && (pool == 0 || (pool_bytes & 0xfff) != 0)) ||
\t    total < bytes || l2_start + thirds > 512u) {{
\t\tsay("vayu-venus: 1: FAILED: invalid queue/pool geometry to map (%llu + %llu bytes)\\n",
\t\t    (unsigned long long)bytes, (unsigned long long)pool_bytes);
\t\treturn false;
\t}}
\tlck_mtx_lock(&hakios_smmu_lock);
\tif (!smmu_find()) {{
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}}
\t/* Compute SMR AFTER smmu_find() initializes g_smmu_sid/g_smmu_sid_mask; guard SM8150 HYP denylist. */
\tsees = (1u << 31) | ((g_smmu_sid_mask & 0x7fffu) << 16) | (g_smmu_sid & 0x7fffu);
\tif (g_smmu_sid == 0 || (g_smmu_sid & ~0x7fffu) != 0 || (g_smmu_sid_mask & ~0x7fffu) != 0 ||
\t    (sees & 0x80007fffu) == 0x80000000u || (sees & 0x80007fffu) == 0x800002e0u) {{
\t\tsay("vayu-venus: 1: FAILED: refusing invalid/HYP-denylisted SMR %#x (sid %#x mask %#x)\\n",
\t\t    sees, g_smmu_sid, g_smmu_sid_mask);
\t\tml_io_unmap(g_smmu_context, 0x1000);
\t\tg_smmu_context = 0;
\t\tg_smmu_match = ~0u;
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}}
\tg_smmu_tables_bytes = round_page((vm_size_t)((2 + thirds) * 4096));
\tg_smmu_tables = 0;
\tif (kmem_alloc(kernel_map, &g_smmu_tables, (vm_size_t)g_smmu_tables_bytes,
\t    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {{
\t\tsay("vayu-venus: 1: FAILED: no memory for the SMMU page tables\\n");
\t\tml_io_unmap(g_smmu_context, 0x1000);
\t\tg_smmu_context = 0;
\t\tg_smmu_match = ~0u;
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}}
\ttable_pa = kvtophys(g_smmu_tables);
\tif (table_pa == 0 || (table_pa & 0x0000fffffffff000ULL) != table_pa) {{
\t\tsay("vayu-venus: 1: FAILED: SMMU table root PA %#llx is invalid\\n", (unsigned long long)table_pa);
\t\tkmem_free(kernel_map, g_smmu_tables, (vm_size_t)g_smmu_tables_bytes);
\t\tg_smmu_tables = 0;
\t\tg_smmu_tables_bytes = 0;
\t\tml_io_unmap(g_smmu_context, 0x1000);
\t\tg_smmu_context = 0;
\t\tg_smmu_match = ~0u;
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}}
\troot = (uint64_t *)g_smmu_tables;
\tsecond = (uint64_t *)(g_smmu_tables + 4096);
\troot[(VENUS_IOVA >> 30) & 0x1ff] = kvtophys((vm_offset_t)second) | 3;
\tfor (uint32_t t = 0; t < thirds; t++) {{
\t\tthird = (uint64_t *)(g_smmu_tables + (2 + t) * 4096);

\t\tsecond[l2_start + t] = kvtophys((vm_offset_t)third) | 3;
\t\tfor (uint32_t p = 0; p < 512 && t * 512 + p < pages; p++) {{
\t\t\tuint32_t index = t * 512 + p;
\t\t\tvm_offset_t phys = index < shared_pages ? base + 4096ull * index :
\t\t\t                   pool + 4096ull * (index - shared_pages);
\t\t\tuint64_t page_pa = kvtophys(phys);

\t\t\tif (page_pa == 0 || (page_pa & 0x0000fffffffff000ULL) != page_pa) {{
\t\t\t\tsay("vayu-venus: 1: FAILED: SMMU L3 page %u PA %#llx is invalid\\n",
\t\t\t\t    index, (unsigned long long)page_pa);
\t\t\t\tkmem_free(kernel_map, g_smmu_tables, (vm_size_t)g_smmu_tables_bytes);
\t\t\t\tg_smmu_tables = 0;
\t\t\t\tg_smmu_tables_bytes = 0;
\t\t\t\tml_io_unmap(g_smmu_context, 0x1000);
\t\t\t\tg_smmu_context = 0;
\t\t\t\tg_smmu_match = ~0u;
\t\t\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\t\t\treturn false;
\t\t\t}}
\t\t\tthird[p] = page_pa | VENUS_PTE;
\t\t}}
\t}}
\tfor (vm_offset_t line = g_smmu_tables; line < g_smmu_tables + (2 + thirds) * 4096; line += 64) {{
\t\t__asm__ volatile ("dc civac, %0" : : "r" (line) : "memory");
\t}}
\t__asm__ volatile ("dsb sy" : : : "memory");
\ttable_root = table_pa | (uint64_t)g_smmu_context_n << 48;
\tsay("vayu-venus: 1: smmu: context %u gets our tables for %llu KB (%u L3 tables) at %#llx%s; "
\t    "match register %u sends streams %#x/%#x through it\\n", g_smmu_context_n,
\t    (unsigned long long)(total >> 10), thirds, (unsigned long long)VENUS_IOVA,
\t    pool_bytes != 0 ? " and the buffer pool at 0x25b00000" : "",
\t    g_smmu_match, g_smmu_sid, g_smmu_sid_mask);
\tif (!put(g_smmu_context, "smmu sctlr", SMMU_CB_SCTLR, 0, ~0u) ||
\t    !put(g_smmu_second, "smmu cba2r", SMMU_CBA2R(g_smmu_context_n), SMMU_CBA2R_64_BIT, ~0u) ||
\t    !put(g_smmu_second, "smmu cbar", SMMU_CBAR(g_smmu_context_n), SMMU_CBAR_STAGE_1, 0x30000) ||
\t    !put(g_smmu_context, "smmu tcr2", SMMU_CB_TCR2, SMMU_TCR2, SMMU_TCR2) ||
\t    !put(g_smmu_context, "smmu tcr", SMMU_CB_TCR, SMMU_TCR_39_BITS, ~0u) ||
\t    !put(g_smmu_context, "smmu ttbr0", SMMU_CB_TTBR0, (uint32_t)table_root, ~0u) ||
\t    !put(g_smmu_context, "smmu ttbr0 high", SMMU_CB_TTBR0 + 4, (uint32_t)(table_root >> 32), ~0u) ||
\t    !put(g_smmu_context, "smmu ttbr1", SMMU_CB_TTBR1, 0, ~0u) ||
\t    !put(g_smmu_context, "smmu ttbr1 high", SMMU_CB_TTBR1 + 4, 0, ~0u) ||
\t    !put(g_smmu_context, "smmu mair0", SMMU_CB_MAIR0, SMMU_MAIR0, ~0u) ||
\t    !put(g_smmu_context, "smmu mair1", SMMU_CB_MAIR1, 0, ~0u)) {{
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}}
\twr(g_smmu_context + SMMU_CB_FSR, SMMU_FSR_ALL);
\twr(g_smmu_context + SMMU_CB_TLBIASID, g_smmu_context_n);
\twr(g_smmu_context + SMMU_CB_TLBSYNC, 1);
\tif (!wait_bits(g_smmu_context, SMMU_CB_TLBSTATUS, 1, false, 10000, &value)) {{
\t\tsay("vayu-venus: 1: FAILED: the SMMU does not finish forgetting old translations (tlbstatus %#x)\\n", value);
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}}
\tif (!put(g_smmu_context, "smmu sctlr", SMMU_CB_SCTLR, SMMU_SCTLR_ON, 1)) {{
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}}
\tg_smmu_on = true;
\tif (!put(g_smmu_va, "smmu s2cr", SMMU_S2CR(g_smmu_match), g_smmu_context_n, 0x300ff) ||
\t    !put(g_smmu_va, "smmu smr", SMMU_SMR(g_smmu_match), sees, ~0u)) {{
\t\tlck_mtx_unlock(&hakios_smmu_lock);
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
\t\tlck_mtx_unlock(&hakios_smmu_lock);
\t\treturn false;
\t}}
\t__asm__ volatile ("dsb sy" : : : "memory");
\tlck_mtx_unlock(&hakios_smmu_lock);
\tsay("vayu-venus: 1: smmu: streams %#x/%#x go through context %u with our page tables\\n",
\t    g_smmu_sid, g_smmu_sid_mask, g_smmu_context_n);
\treturn true;
}}"""

# ---- Hunk 8: R44-01 3 MiB HFI Layout + R44-08 Cache-Sync Helpers + queues_alloc()/queues_free() ----

HUNK_HFI_LAYOUT_ANCHOR = """/* ---- the HFI shared memory ------------------------------------------------------------------------ */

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

static volatile uint32_t *
shared32(uint32_t offset)
{
\treturn (volatile uint32_t *)(g_shared + offset);
}

static uint32_t
queue_header_off(unsigned index)
{
\treturn VENUS_TABLE_OFF + VENUS_QHDR_OFF + VENUS_QHDR_BYTES * index;
}

static uint32_t
queue_data_off(unsigned index)
{
\treturn VENUS_QUEUES_OFF + VENUS_QUEUE_BYTES * index;
}

/*
 * The one contiguous block: SFR (4 KB), the table (0xc0), the three rings.  It is kmem_alloc_contig()'d
 * (the SMMU needs physical pages), written through a VM_WIMG_WCOMB alias, and the cached alias is
 * cleaned after the allocation so no stale line can ever be written back over the firmware's queue.
 */
static bool
queues_alloc(void)
{
\tvolatile uint32_t *table;

\tif (kmem_alloc_contig(kernel_map, &g_shared_kva, VENUS_SHARED_BYTES, PAGE_MASK, 0, 0,
\t    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
\t\tsay("vayu-venus: 1: FAILED: no %u KB of contiguous memory for the HFI queues\\n",
\t\t    VENUS_SHARED_BYTES >> 10);
\t\tg_shared_kva = 0;
\t\treturn false;
\t}
\tfor (vm_offset_t line = g_shared_kva; line < g_shared_kva + VENUS_SHARED_BYTES; line += 64) {
\t\t__asm__ volatile ("dc civac, %0" : : "r" (line));
\t}
\t__asm__ volatile ("dsb sy");
\tg_shared = ml_io_map_unmappable(kvtophys(g_shared_kva), VENUS_SHARED_BYTES, VM_WIMG_WCOMB);
\tif (g_shared == 0) {
\t\tsay("vayu-venus: 1: FAILED: the HFI queues cannot be mapped uncached\\n");
\t\tkmem_free(kernel_map, g_shared_kva, VENUS_SHARED_BYTES);
\t\tg_shared_kva = 0;
\t\treturn false;
\t}
\tg_shared_bytes = VENUS_SHARED_BYTES;
\tg_table_iova = (uint32_t)VENUS_IOVA + VENUS_TABLE_OFF;
\tg_sfr_iova = (uint32_t)VENUS_IOVA + VENUS_SFR_OFF;

\t/* the SFR: buf_size, then the firmware's text, hfi_cmds.h:243-246 */
\tshared32(VENUS_SFR_OFF)[0] = VENUS_SFR_BYTES;

\ttable = shared32(VENUS_TABLE_OFF);
\tvayu_hfi_table_init(table);

\tfor (unsigned i = 0; i < VENUS_QUEUE_COUNT; i++) {
\t\tvayu_hfi_queue_header_init(shared32(queue_header_off(i)), i,
\t\t    (uint32_t)VENUS_IOVA + queue_data_off(i));
\t}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tg_queues_ready = true;
\tsay("vayu-venus: 1: HFI queues: %u KB of contiguous memory, phys %#llx, IOVA %#llx, table %#x, SFR %#x, "
\t    "%u rings of %u KB\\n", VENUS_SHARED_BYTES >> 10, (unsigned long long)kvtophys(g_shared_kva),
\t    (unsigned long long)VENUS_IOVA, g_table_iova, g_sfr_iova, VENUS_QUEUE_COUNT, VENUS_QUEUE_BYTES >> 10);
\treturn true;
}

static void
queues_free(void)
{
\tif (g_shared != 0) {
\t\tml_io_unmap(g_shared, g_shared_bytes);
\t\tg_shared = 0;
\t}
\tif (g_shared_kva != 0) {
\t\tkmem_free(kernel_map, g_shared_kva, g_shared_bytes);
\t\tg_shared_kva = 0;
\t}
\tg_shared_bytes = 0;
\tg_queues_ready = false;
}

/* ---- M2/M3's buffer pool, right after the HFI block in the same SMMU context ---------------------- */

static void
cache_clean(vm_offset_t address, uint64_t bytes)
{
\tfor (vm_offset_t line = address & ~(vm_offset_t)63; line < address + bytes; line += 64) {
\t\t__asm__ volatile ("dc civac, %0" : : "r" (line) : "memory");
\t}
\t__asm__ volatile ("dsb sy" : : : "memory");
}

static void
cache_invalidate(vm_offset_t address, uint64_t bytes)
{
\tfor (vm_offset_t line = address & ~(vm_offset_t)63; line < address + bytes; line += 64) {
\t\t__asm__ volatile ("dc ivac, %0" : : "r" (line) : "memory");
\t}
\t__asm__ volatile ("dsb sy" : : : "memory");
}"""

HUNK_HFI_LAYOUT_REPLACE = f"""/* ---- the HFI shared memory (R44-01 exact 3 MiB SM8150 layout + R44-08 cache-sync) ---------------- */
{MARKER_HFI_LAYOUT}

#define VENUS_DMA_LINE          64u
#define VENUS_TABLE_OFF         0
/* The table and the queue headers are sys/vayu_venus_hfi.h's, so the host test checks these bytes. */
#define VENUS_TABLE_BYTES       VAYU_HFI_TABLE_BYTES          /* 0xc0 */
#define VENUS_QHDR_OFF          VAYU_HFI_QHDR_OFFSET          /* 0x18 */
#define VENUS_QHDR_BYTES        VAYU_HFI_QHDR_BYTES           /* 0x38 */
#define VENUS_QUEUE_COUNT       VAYU_HFI_IFACEQ_NUM           /* 3 */
#define VENUS_QUEUE_BYTES       VAYU_HFI_QUEUE_BYTES          /* 0xc8000 = 1024 * 50 * 16 */
#define VENUS_QUEUES_OFF        (VENUS_TABLE_OFF + VENUS_TABLE_BYTES) /* 0xc0 */
#define VENUS_QUEUE_AREA_BYTES  ((VENUS_QUEUES_OFF + VENUS_QUEUE_COUNT * VENUS_QUEUE_BYTES + 0xfffu) & ~0xfffu) /* 0x259000 */
#define VENUS_SFR_OFF           VENUS_QUEUE_AREA_BYTES        /* 0x259000 */
#define VENUS_SFR_BYTES         0x1000
#define VENUS_QDSS_OFF          (VENUS_SFR_OFF + VENUS_SFR_BYTES) /* 0x25a000 */
#define VENUS_QDSS_BYTES        0x1000
/* Exact Linux hfi_venus.c SHARED_QSIZE = ALIGN(0x259000 + 0x1000 + 0x1000, 0x100000) = 0x300000 (3 MiB). */
#define VENUS_SHARED_BYTES      0x300000
#define VENUS_POOL_IOVA         (VENUS_IOVA + VENUS_SHARED_BYTES) /* 0x25b00000 */

#if VENUS_SHARED_BYTES < (VENUS_QDSS_OFF + VENUS_QDSS_BYTES)
#error "the HFI shared block is smaller than the table, queues, SFR and QDSS"
#endif
#if VENUS_POOL_IOVA != 0x25b00000ull
#error "M2's buffers are expected at 0x25b00000, right after the 3 MiB HFI block"
#endif

static void
cache_clean(vm_offset_t address, uint64_t bytes)
{{
\tfor (vm_offset_t line = address & ~(vm_offset_t)(VENUS_DMA_LINE - 1u);
\t    line < address + bytes; line += VENUS_DMA_LINE) {{
\t\t__asm__ volatile ("dc civac, %0" : : "r" (line) : "memory");
\t}}
\t__asm__ volatile ("dsb sy" : : : "memory");
}}

static void
cache_invalidate(vm_offset_t address, uint64_t bytes)
{{
\tfor (vm_offset_t line = address & ~(vm_offset_t)(VENUS_DMA_LINE - 1u);
\t    line < address + bytes; line += VENUS_DMA_LINE) {{
\t\t__asm__ volatile ("dc ivac, %0" : : "r" (line) : "memory");
\t}}
\t__asm__ volatile ("dsb sy" : : : "memory");
}}

static uint32_t
venus_line_start(uint32_t offset)
{{
\treturn offset & ~(VENUS_DMA_LINE - 1u);
}}

static uint32_t
venus_line_end(uint32_t offset, uint64_t bytes)
{{
\tuint64_t end = ((uint64_t)offset + bytes + (VENUS_DMA_LINE - 1u)) & ~(uint64_t)(VENUS_DMA_LINE - 1u);

\treturn (uint32_t)end;
}}

/*
 * Explicit HFI DMA cache-sync helpers (R44-08): on XNU-8796 (XNU_MONITOR=0, __ARM_PTE_PHYSMAP__=0),
 * the physical aperture maps RAM with WB L2 blocks, so default mode uses pure WB kmem_alloc_contig()
 * with explicit 64-byte-line maintenance (zero WB/NC alias hazard). When diagnostic vayu_venus_wcomb=1
 * is explicitly set, g_shared is mapped WCOMB and barriers alone order accesses.
 */
static bool
shared_for_device(uint32_t offset, uint64_t bytes)
{{
\tuint32_t start, end;

\tif (g_shared == 0 || g_shared_kva == 0 || bytes == 0 ||
\t    (uint64_t)offset > g_shared_bytes || bytes > g_shared_bytes - offset) {{
\t\treturn false;
\t}}
\tstart = venus_line_start(offset);
\tend = venus_line_end(offset, bytes);
\tif ((uint64_t)end > g_shared_bytes || end <= start) {{
\t\treturn false;
\t}}
\tif (g_shared_is_wcomb) {{
\t\t__asm__ volatile ("dmb sy" : : : "memory");
\t\treturn true;
\t}}
\tcache_clean(g_shared_kva + start, end - start);
\treturn true;
}}

static bool
shared_for_cpu(uint32_t offset, uint64_t bytes)
{{
\tuint32_t start, end;

\tif (g_shared == 0 || g_shared_kva == 0 || bytes == 0 ||
\t    (uint64_t)offset > g_shared_bytes || bytes > g_shared_bytes - offset) {{
\t\treturn false;
\t}}
\tstart = venus_line_start(offset);
\tend = venus_line_end(offset, bytes);
\tif ((uint64_t)end > g_shared_bytes || end <= start) {{
\t\treturn false;
\t}}
\tif (g_shared_is_wcomb) {{
\t\t__asm__ volatile ("dmb sy" : : : "memory");
\t\treturn true;
\t}}
\tcache_invalidate(g_shared_kva + start, end - start);
\treturn true;
}}

static bool
table_for_device(void)
{{
\treturn shared_for_device(VENUS_TABLE_OFF, VENUS_TABLE_BYTES);
}}

static bool
table_for_cpu(void)
{{
\treturn shared_for_cpu(VENUS_TABLE_OFF, VENUS_TABLE_BYTES);
}}

static bool
cache_line_ok(void)
{{
\tuint64_t ctr = __builtin_arm_rsr64("CTR_EL0");
\tuint32_t dline = 4u << ((ctr >> 16) & 0xfu);
\tuint32_t cwg = (uint32_t)((ctr >> 24) & 0xfu);

\tif (dline != VENUS_DMA_LINE || (cwg != 0 && (4u << cwg) > VENUS_DMA_LINE)) {{
\t\tsay("vayu-venus: 1: FAILED: CTR_EL0 %#llx: %u-byte cache line, CWG %u (expected %u)\\n",
\t\t    (unsigned long long)ctr, dline, cwg ? 4u << cwg : 0u, VENUS_DMA_LINE);
\t\treturn false;
\t}}
\tif ((VENUS_TABLE_OFF % VENUS_DMA_LINE) != 0 || (VENUS_TABLE_BYTES % VENUS_DMA_LINE) != 0 ||
\t    (VENUS_QUEUES_OFF % VENUS_DMA_LINE) != 0 || (VENUS_SFR_OFF % VENUS_DMA_LINE) != 0) {{
\t\tsay("vayu-venus: 1: FAILED: HFI table/queues/SFR not 64-byte cache-line aligned\\n");
\t\treturn false;
\t}}
\treturn true;
}}

static volatile uint32_t *
shared32(uint32_t offset)
{{
\treturn (volatile uint32_t *)(g_shared + offset);
}}

static uint32_t
queue_header_off(unsigned index)
{{
\treturn VENUS_TABLE_OFF + VENUS_QHDR_OFF + VENUS_QHDR_BYTES * index;
}}

static uint32_t
queue_data_off(unsigned index)
{{
\treturn VENUS_QUEUES_OFF + VENUS_QUEUE_BYTES * index;
}}

/*
 * Exact 3 MiB contiguous HFI shared block: table (0x0..0xbf), 3 rings (0xc0..0x2580bf),
 * SFR (0x259000..0x259fff), QDSS (0x25a000..0x25afff). Default mode uses pure WB memory
 * with explicit 64-byte-line cache sync (no WB/NC alias against XNU-8796 L2 physmap).
 */
static bool
queues_alloc(void)
{{
\tvolatile uint32_t *table;

\tif (!cache_line_ok()) {{
\t\treturn false;
\t}}
\tif (kmem_alloc_contig(kernel_map, &g_shared_kva, VENUS_SHARED_BYTES, PAGE_MASK, 0, 0,
\t    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {{
\t\tsay("vayu-venus: 1: FAILED: no %u KB of contiguous memory for the HFI queues\\n",
\t\t    VENUS_SHARED_BYTES >> 10);
\t\tg_shared_kva = 0;
\t\treturn false;
\t}}
\tcache_clean(g_shared_kva, VENUS_SHARED_BYTES);
\tif (g_wcomb != 0) {{
\t\tg_shared = ml_io_map_unmappable(kvtophys(g_shared_kva), VENUS_SHARED_BYTES, VM_WIMG_WCOMB);
\t\tif (g_shared == 0) {{
\t\t\tsay("vayu-venus: 1: FAILED: the HFI queues cannot be mapped WCOMB\\n");
\t\t\tkmem_free(kernel_map, g_shared_kva, VENUS_SHARED_BYTES);
\t\t\tg_shared_kva = 0;
\t\t\treturn false;
\t\t}}
\t\tg_shared_is_wcomb = true;
\t\tsay("vayu-venus: 1: HFI queues: diagnostic vayu_venus_wcomb=1 active (WCOMB alias over L2 WB physmap)\\n");
\t}} else {{
\t\tg_shared = g_shared_kva;
\t\tg_shared_is_wcomb = false;
\t}}
\tg_shared_bytes = VENUS_SHARED_BYTES;
\tg_table_iova = (uint32_t)VENUS_IOVA + VENUS_TABLE_OFF;
\tg_sfr_iova = (uint32_t)VENUS_IOVA + VENUS_SFR_OFF;

\t/* the SFR at 0x259000 (IOVA 0x25a59000): buf_size, then the firmware's text */
\tshared32(VENUS_SFR_OFF)[0] = VENUS_SFR_BYTES;

\ttable = shared32(VENUS_TABLE_OFF);
\tvayu_hfi_table_init(table);

\tfor (unsigned i = 0; i < VENUS_QUEUE_COUNT; i++) {{
\t\tvayu_hfi_queue_header_init(shared32(queue_header_off(i)), i,
\t\t    (uint32_t)VENUS_IOVA + queue_data_off(i));
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tif (!shared_for_device(VENUS_TABLE_OFF, VENUS_TABLE_BYTES) ||
\t    !shared_for_device(VENUS_SFR_OFF, VENUS_SFR_BYTES)) {{
\t\tsay("vayu-venus: 1: FAILED: HFI table/SFR cache sync failed\\n");
\t\tif (g_shared_is_wcomb && g_shared != 0) {{
\t\t\tml_io_unmap(g_shared, g_shared_bytes);
\t\t}}
\t\tg_shared = 0;
\t\tg_shared_is_wcomb = false;
\t\tkmem_free(kernel_map, g_shared_kva, g_shared_bytes);
\t\tg_shared_kva = 0;
\t\tg_shared_bytes = 0;
\t\treturn false;
\t}}
\tg_queues_ready = true;
\tsay("vayu-venus: 1: HFI queues: %u KB contiguous, phys %#llx, IOVA %#llx, table %#x, SFR %#x, "
\t    "%u rings of %u KB (%s)\\n", VENUS_SHARED_BYTES >> 10, (unsigned long long)kvtophys(g_shared_kva),
\t    (unsigned long long)VENUS_IOVA, g_table_iova, g_sfr_iova, VENUS_QUEUE_COUNT, VENUS_QUEUE_BYTES >> 10,
\t    g_shared_is_wcomb ? "WCOMB diagnostic" : "WB + explicit 64B cache sync");
\treturn true;
}}

static void
queues_free(void)
{{
\tif (g_shared_is_wcomb && g_shared != 0) {{
\t\tml_io_unmap(g_shared, g_shared_bytes);
\t}}
\tg_shared = 0;
\tg_shared_is_wcomb = false;
\tif (g_shared_kva != 0) {{
\t\tkmem_free(kernel_map, g_shared_kva, g_shared_bytes);
\t\tg_shared_kva = 0;
\t}}
\tg_shared_bytes = 0;
\tg_queues_ready = false;
}}

/* ---- M2/M3's buffer pool, right after the 3 MiB HFI block in the same SMMU context ---------------- */"""

# ---- Hunk 9: hfi_write(), hfi_read(), and show_sfr() cache sync + dmb sy ---------------------------

HUNK_HFI_SYNC_ANCHOR = """static bool
hfi_write(const void *packet, uint32_t size, bool sync)
{
\tconst uint32_t *src = packet;
\tvolatile uint32_t *qhdr = shared32(queue_header_off(0));
\tuint32_t base = queue_data_off(0), dwords = size >> 2;
\tuint32_t rd_idx, wr_idx, qsize, empty, first;

\tif (!g_queues_ready || size < 8 || (size & 3) != 0 || dwords > VAYU_HFI_PACKET_MAX / 4) {
\t\tsay("vayu-venus: 1: HFI: a packet of %u bytes is not sent\\n", size);
\t\treturn false;
\t}
\trd_idx = qhdr[12];
\twr_idx = qhdr[13];
\tqsize = qhdr[3];
\tif (!vayu_hfi_ring_index_ok(qsize, rd_idx) || !vayu_hfi_ring_index_ok(qsize, wr_idx)) {
\t\tsay("vayu-venus: 1: HFI: the command queue's indices are bad (read %u, write %u, size %u)\\n",
\t\t    rd_idx, wr_idx, qsize);
\t\treturn false;
\t}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tempty = vayu_hfi_ring_free(qsize, rd_idx, wr_idx);
\tif (empty <= dwords) {
\t\tqhdr[9] = 1;                    /* tx_req: it is full */
\t\tsay("vayu-venus: 1: HFI: the command queue is full (%u free, %u wanted)\\n", empty, dwords);
\t\treturn false;
\t}
\tqhdr[9] = 0;
\tfirst = qsize - wr_idx;
\tif (first > dwords) {
\t\tfirst = dwords;
\t}
\tfor (uint32_t i = 0; i < first; i++) {
\t\t*(volatile uint32_t *)(g_shared + base + ((wr_idx + i) << 2)) = src[i];
\t}
\tfor (uint32_t i = first; i < dwords; i++) {
\t\t*(volatile uint32_t *)(g_shared + base + ((i - first) << 2)) = src[i];
\t}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tqhdr[13] = vayu_hfi_ring_advance(qsize, wr_idx, dwords);
\tif (sync) {
\t\tshared32(queue_header_off(1))[8] = 1;   /* the message queue's rx_req */
\t}
\t__asm__ volatile ("dmb sy" : : : "memory");
\thfi_doorbell();
\treturn true;
}

/* One packet out of the message queue; 0: none. */
static uint32_t
hfi_read(void *packet, uint32_t max)
{
\tvolatile uint32_t *qhdr = shared32(queue_header_off(1));
\tuint32_t base = queue_data_off(1);
\tuint32_t *to = packet;
\tuint32_t rd_idx, wr_idx, qsize, dwords, first;

\tif (!g_queues_ready) {
\t\treturn 0;
\t}
\trd_idx = qhdr[12];
\twr_idx = qhdr[13];
\tqsize = qhdr[3];
\tif (rd_idx == wr_idx || qsize == 0) {
\t\treturn 0;
\t}
\tif (!vayu_hfi_ring_index_ok(qsize, rd_idx) || !vayu_hfi_ring_index_ok(qsize, wr_idx)) {
\t\tsay("vayu-venus: 1: HFI: the message queue's indices are bad (read %u, write %u, size %u)\\n",
\t\t    rd_idx, wr_idx, qsize);
\t\treturn 0;
\t}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tdwords = *(volatile uint32_t *)(g_shared + base + (rd_idx << 2)) >> 2;
\tif (dwords < 2 || dwords > VAYU_HFI_MESSAGE_MAX / 4 || dwords > max / 4) {
\t\tsay("vayu-venus: 1: HFI: a bad message (dwords %u, read %u, size %u): the queue is dropped\\n",
\t\t    dwords, rd_idx, qsize);
\t\tqhdr[12] = wr_idx;
\t\treturn 0;
\t}
\tfirst = qsize - rd_idx;
\tif (first > dwords) {
\t\tfirst = dwords;
\t}
\tfor (uint32_t i = 0; i < first; i++) {
\t\tto[i] = *(volatile uint32_t *)(g_shared + base + ((rd_idx + i) << 2));
\t}
\tfor (uint32_t i = first; i < dwords; i++) {
\t\tto[i] = *(volatile uint32_t *)(g_shared + base + ((i - first) << 2));
\t}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tqhdr[12] = vayu_hfi_ring_advance(qsize, rd_idx, dwords);
\t/* The firmware is asked for another interrupt only when the queue is empty (hfi_venus.c:288-303). */
\tqhdr[8] = qhdr[12] == qhdr[13] ? 1u : 0u;
\tif (qhdr[9] != 0) {             /* the firmware asked for the queue to be read */
\t\tqhdr[9] = 0;
\t\thfi_doorbell();
\t}
\t__asm__ volatile ("dmb sy" : : : "memory");
\treturn dwords << 2;
}

static void
printable(char *to, size_t size, const uint8_t *from, uint32_t length)
{
\tuint32_t i;

\tif (length >= size) {
\t\tlength = (uint32_t)size - 1;
\t}
\tfor (i = 0; i < length; i++) {
\t\tuint8_t c = from[i];

\t\tto[i] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
\t}
\tto[i] = 0;
}

/* The SFR, if the firmware left text there (hfi_venus.c:1034-1052). */
static void
show_sfr(void)
{
\tvolatile uint32_t *sfr = shared32(VENUS_SFR_OFF);
\tuint32_t size = sfr[0];
\tchar text[200];

\tif (size < 8 || size > VENUS_SFR_BYTES) {
\t\treturn;
\t}
\tprintable(text, sizeof(text), (const uint8_t *)(g_shared + VENUS_SFR_OFF + 4), size - 4);
\tsay("vayu-venus: 1: SFR: \\"%s\\"\\n", text);
}"""

HUNK_HFI_SYNC_REPLACE = f"""{MARKER_HFI_SYNC}
static bool
hfi_write(const void *packet, uint32_t size, bool sync)
{{
\tconst uint32_t *src = packet;
\tvolatile uint32_t *qhdr;
\tuint32_t base = queue_data_off(0), dwords = size >> 2;
\tuint32_t rd_idx, wr_idx, qsize, empty, first;

\tif (!g_queues_ready || size < 8 || (size & 3) != 0 || dwords > VAYU_HFI_PACKET_MAX / 4) {{
\t\tsay("vayu-venus: 1: HFI: a packet of %u bytes is not sent\\n", size);
\t\treturn false;
\t}}
\tif (!table_for_cpu()) {{
\t\tsay("vayu-venus: 1: HFI: the queue table cannot be synced for CPU read\\n");
\t\treturn false;
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tqhdr = shared32(queue_header_off(0));
\trd_idx = qhdr[12];
\twr_idx = qhdr[13];
\tqsize = qhdr[3];
\tif (!vayu_hfi_ring_index_ok(qsize, rd_idx) || !vayu_hfi_ring_index_ok(qsize, wr_idx)) {{
\t\tsay("vayu-venus: 1: HFI: the command queue's indices are bad (read %u, write %u, size %u)\\n",
\t\t    rd_idx, wr_idx, qsize);
\t\treturn false;
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tempty = vayu_hfi_ring_free(qsize, rd_idx, wr_idx);
\tif (empty <= dwords) {{
\t\tqhdr[9] = 1;                    /* tx_req: it is full */
\t\t(void)table_for_device();
\t\tsay("vayu-venus: 1: HFI: the command queue is full (%u free, %u wanted)\\n", empty, dwords);
\t\treturn false;
\t}}
\tqhdr[9] = 0;
\tfirst = qsize - wr_idx;
\tif (first > dwords) {{
\t\tfirst = dwords;
\t}}
\tfor (uint32_t i = 0; i < first; i++) {{
\t\t*(volatile uint32_t *)(g_shared + base + ((wr_idx + i) << 2)) = src[i];
\t}}
\tfor (uint32_t i = first; i < dwords; i++) {{
\t\t*(volatile uint32_t *)(g_shared + base + ((i - first) << 2)) = src[i];
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tif (!shared_for_device(base + (wr_idx << 2), (uint64_t)first << 2) ||
\t    (dwords > first && !shared_for_device(base, (uint64_t)(dwords - first) << 2))) {{
\t\tsay("vayu-venus: 1: HFI: command ring cache sync failed\\n");
\t\treturn false;
\t}}
\tqhdr[13] = vayu_hfi_ring_advance(qsize, wr_idx, dwords);
\tif (sync) {{
\t\tshared32(queue_header_off(1))[8] = 1;   /* the message queue's rx_req */
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tif (!table_for_device()) {{
\t\tsay("vayu-venus: 1: HFI: queue table cache sync failed\\n");
\t\treturn false;
\t}}
\thfi_doorbell();
\treturn true;
}}

/* One packet out of the message queue; 0: none. */
static uint32_t
hfi_read(void *packet, uint32_t max)
{{
\tvolatile uint32_t *qhdr;
\tuint32_t base = queue_data_off(1);
\tuint32_t *to = packet;
\tuint32_t rd_idx, wr_idx, qsize, dwords, first;
\tbool need_doorbell;

\tif (!g_queues_ready || !table_for_cpu()) {{
\t\treturn 0;
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tqhdr = shared32(queue_header_off(1));
\trd_idx = qhdr[12];
\twr_idx = qhdr[13];
\tqsize = qhdr[3];
\tif (rd_idx == wr_idx || qsize == 0) {{
\t\treturn 0;
\t}}
\tif (!vayu_hfi_ring_index_ok(qsize, rd_idx) || !vayu_hfi_ring_index_ok(qsize, wr_idx)) {{
\t\tsay("vayu-venus: 1: HFI: the message queue's indices are bad (read %u, write %u, size %u)\\n",
\t\t    rd_idx, wr_idx, qsize);
\t\treturn 0;
\t}}
\tif (!shared_for_cpu(base + (rd_idx << 2), sizeof(uint32_t))) {{
\t\treturn 0;
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tdwords = *(volatile uint32_t *)(g_shared + base + (rd_idx << 2)) >> 2;
\tif (dwords < 2 || dwords > VAYU_HFI_MESSAGE_MAX / 4 || dwords > max / 4) {{
\t\tsay("vayu-venus: 1: HFI: a bad message (dwords %u, read %u, size %u): the queue is dropped\\n",
\t\t    dwords, rd_idx, qsize);
\t\tqhdr[12] = wr_idx;
\t\t(void)table_for_device();
\t\treturn 0;
\t}}
\tfirst = qsize - rd_idx;
\tif (first > dwords) {{
\t\tfirst = dwords;
\t}}
\tif (!shared_for_cpu(base + (rd_idx << 2), (uint64_t)first << 2) ||
\t    (dwords > first && !shared_for_cpu(base, (uint64_t)(dwords - first) << 2))) {{
\t\treturn 0;
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tfor (uint32_t i = 0; i < first; i++) {{
\t\tto[i] = *(volatile uint32_t *)(g_shared + base + ((rd_idx + i) << 2));
\t}}
\tfor (uint32_t i = first; i < dwords; i++) {{
\t\tto[i] = *(volatile uint32_t *)(g_shared + base + ((i - first) << 2));
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\tqhdr[12] = vayu_hfi_ring_advance(qsize, rd_idx, dwords);
\t/* The firmware is asked for another interrupt only when the queue is empty (hfi_venus.c:288-303). */
\tqhdr[8] = qhdr[12] == qhdr[13] ? 1u : 0u;
\tneed_doorbell = (qhdr[9] != 0);
\tif (need_doorbell) {{            /* the firmware asked for the queue to be read */
\t\tqhdr[9] = 0;
\t}}
\t__asm__ volatile ("dmb sy" : : : "memory");
\t(void)table_for_device();
\tif (need_doorbell) {{
\t\thfi_doorbell();
\t}}
\treturn dwords << 2;
}}

static void
printable(char *to, size_t size, const uint8_t *from, uint32_t length)
{{
\tuint32_t i;

\tif (length >= size) {{
\t\tlength = (uint32_t)size - 1;
\t}}
\tfor (i = 0; i < length; i++) {{
\t\tuint8_t c = from[i];

\t\tto[i] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
\t}}
\tto[i] = 0;
}}

/* The SFR, if the firmware left text there (hfi_venus.c:1034-1052); cache invalidated + dmb sy BEFORE reading sfr[0]. */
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
\tprintable(text, sizeof(text), (const uint8_t *)(g_shared + VENUS_SFR_OFF + 4), size - 4);
\tsay("vayu-venus: 1: SFR: \\"%s\\"\\n", text);
}}"""

# ---- Hunk 10: venus_run() (R44-01 boot regs + ARG0 pre-clear + IMASK=0x8 + 500ms + show_sfr) -------

HUNK_VENUS_RUN_ANCHOR = """static bool
venus_run(void)
{
\tuint32_t arg0 = 0, version;

\tif (!put(venus_va + CPU_CS_BASE, "UC_REGION_ADDR", UC_REGION_ADDR, g_table_iova, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "UC_REGION_SIZE", UC_REGION_SIZE, VENUS_SHARED_BYTES, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG2", CPU_CS_SCIACMDARG2, g_table_iova, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG1", CPU_CS_SCIACMDARG1, 1, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "SFR_ADDR", SFR_ADDR, g_sfr_iova, ~0u)) {
\t\tsay("vayu-venus: 1: FAILED: the firmware's registers did not take what was written\\n");
\t\treturn false;
\t}
\tsay("vayu-venus: 1: registers: UC region %#x/%#x, table %#x, SFR %#x (read back); VIDC_CTRL_INIT\\n",
\t    g_table_iova, VENUS_SHARED_BYTES, g_table_iova, g_sfr_iova);
\twr(venus_va + CPU_CS_BASE + VIDC_CTRL_INIT, 1);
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

HUNK_VENUS_RUN_REPLACE = f"""{MARKER_VENUS_RUN}
static bool
venus_run(void)
{{
\tuint32_t arg0 = 0, version;
\tuint32_t uc_base = g_table_iova;                /* == 0x25800000 (1 MiB-aligned, == CPU_CS_SCIACMDARG2) */
\tuint32_t uc_size = (uint32_t)g_shared_bytes;    /* == 0x300000 (3 MiB, exact Linux SHARED_QSIZE) */

\tif (!put(venus_va + CPU_CS_BASE, "UC_REGION_ADDR", UC_REGION_ADDR, uc_base, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "UC_REGION_SIZE", UC_REGION_SIZE, uc_size, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG2", CPU_CS_SCIACMDARG2, g_table_iova, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG1", CPU_CS_SCIACMDARG1, 1, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "SFR_ADDR", SFR_ADDR, g_sfr_iova, ~0u)) {{
\t\tsay("vayu-venus: 1: FAILED: the firmware's registers did not take what was written\\n");
\t\treturn false;
\t}}
\tsay("vayu-venus: 1: registers: UC region %#x/%#x, table %#x, SFR %#x, imask %#x (read back); VIDC_CTRL_INIT\\n",
\t    uc_base, uc_size, g_table_iova, g_sfr_iova, g_intr_mask);
\twr(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0, 0);
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, g_intr_mask);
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
\t\tshow_sfr();
\t\treturn false;
\t}}
\tif ((arg0 & 0xfe) != 0) {{
\t\tif ((arg0 & 0xfe) == 4) {{
\t\t\tsay("vayu-venus: 1: FAILED: the firmware says the UC region is invalid (arg0 %#x)\\n", arg0);
\t\t}} else {{
\t\t\tsay("vayu-venus: 1: FAILED: the firmware reported VIDC_CTRL_INIT error (arg0 %#x)\\n", arg0);
\t\t}}
\t\tvenus_regs_dump("VIDC_CTRL_INIT");
\t\tshow_sfr();
\t\treturn false;
\t}}"""

# ---- Hunk 11: SCM_FOUR_VALUES = 4ull (F43-02 fix of 0x11114ull) ------------------------------------

HUNK_SCM_ANCHOR = """ * Two namings of the same call are tried: the vendor BSP's SMC service (0x0c, the one this
 * kernel's MEM_PROT_ASSIGN uses, vayu_pas.c:1647-1660) and mainline's QCOM_SCM_SVC_MP 0x04 /
 * 0x0d.  The four values are plain VAL arguments: vayu_scm.c puts the type word in x1, so the
 * layout here is 4 << 0 | 1 << 4 | 1 << 8 | 1 << 12 | 1 << 16.
 */
#define SCM_FOUR_VALUES          0x11114ull"""

HUNK_SCM_REPLACE = f""" * Two namings of the same call are tried: the vendor BSP's SMC service (0x0c, the one this
 * kernel's MEM_PROT_ASSIGN uses, vayu_pas.c:1647-1660) and mainline's QCOM_SCM_SVC_MP 0x04 /
 * 0x0d.  Qualcomm SCM arginfo uses 4-bit count in bits [3:0] and 2-bit types per argument
 * starting at bit 4 (VAL = 0, RO = 1, RW = 2, BUFVAL = 3), so 4 plain VAL args encode as 4ull.
 */
{MARKER_SCM}
#define SCM_FOUR_VALUES          4ull"""

# ---- Hunk 12: venus_down() + vayu_venus_quiesce() Mode 4 reverse cut -------------------------------

HUNK_QUIESCE_ANCHOR = """\tif (videoc_va != 0) {
\t\tvenus_power_down();
\t}
\tsay("vayu-venus: 1: everything taken down\\n");
}

/* ---- the panic path ------------------------------------------------------------------------------- */

void
vayu_venus_quiesce(void)
{
\tchar line[160];

\tif (!g_firmware_up && !g_smmu_on && !g_power_started) {
\t\treturn;
\t}
\tg_leaving = true;
\tvayu_scm_quiescing();           /* the shutdown below is asked without the shared lock (vayu_scm.c) */
\tloader_log_line("vayu-venus: quiesce: the kernel is on its way back to the loader");
\tif (g_power_up && venus_va != 0) {
\t\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, 0);
\t\twr(venus_va + CPU_CS_BASE + CPU_CS_A2HSOFTINTCLR, 1);
\t\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_CLEAR, VENUS_INTR_ALL);
\t}
\tif (g_firmware_up) {
\t\tuint64_t answer = ~0ull;
\t\tint32_t result = venus_scm(g_scm_convention, SCM_PAS_SHUTDOWN, 1, venus.pas_id, 0, 0, &answer);

\t\tg_firmware_up = false;
\t\tsnprintf(line, sizeof(line), "vayu-venus: quiesce: PAS shutdown: %d, answer %#llx", result, answer);
\t\tloader_log_line(line);
\t}
\tif (g_smmu_match != ~0u) {
\t\tsmmu_down_quiesce();
\t\tloader_log_line("vayu-venus: quiesce: the SMMU's match register and context put back");
\t}
\tif (videoc_va != 0) {
\t\tif (g_rcg_set) {
\t\t\twr(videoc_va + VIDEOC_IRIS_CFG, g_rcg_old);
\t\t\twr(videoc_va + VIDEOC_IRIS_CMD, rd(videoc_va + VIDEOC_IRIS_CMD) | VIDEOC_CMD_UPDATE);
\t\t\tg_rcg_set = false;
\t\t}
\t\tif (g_pll0_ours) {
\t\t\twr(videoc_va + VIDEOC_PLL0 + PLL_MODE,
\t\t\t    rd(videoc_va + VIDEOC_PLL0 + PLL_MODE) & ~PLL_OUTCTRL);
\t\t\twr(videoc_va + VIDEOC_PLL0 + PLL_USER_CTL,
\t\t\t    rd(videoc_va + VIDEOC_PLL0 + PLL_USER_CTL) & ~PLL_OUT_MASK);
\t\t\twr(videoc_va + VIDEOC_PLL0 + PLL_OPMODE, PLL_STANDBY);
\t\t\tg_pll0_ours = false;
\t\t}
\t\tfor (int i = (int)(sizeof(g_cc) / sizeof(g_cc[0])) - 1; i >= 0; i--) {
\t\t\tif (*g_cc[i].ours) {
\t\t\t\twr(videoc_va + g_cc[i].cbcr, rd(videoc_va + g_cc[i].cbcr) & ~1u);
\t\t\t\t*g_cc[i].ours = false;
\t\t\t}
\t\t}
\t\tfor (int i = (int)(sizeof(g_gdsc) / sizeof(g_gdsc[0])) - 1; i >= 0; i--) {
\t\t\tif (g_wrapper_ours[i] && g_gdsc[i].ctrl != 0) {
\t\t\t\twr(venus_va + WRAPPER_BASE + g_gdsc[i].ctrl, g_wrapper_old[i]);
\t\t\t\tg_wrapper_ours[i] = false;
\t\t\t}
\t\t\tif (g_gdsc_ours[i]) {
\t\t\t\tif (g_gdsc[i].hw_trigger) {
\t\t\t\t\t/* HW_CONTROL first, or the switch ignores SW_COLLAPSE (gdsc.c:222-241) */
\t\t\t\t\twr(videoc_va + g_gdsc[i].offset,
\t\t\t\t\t    rd(videoc_va + g_gdsc[i].offset) & ~(1u << 1));
\t\t\t\t}
\t\t\t\twr(videoc_va + g_gdsc[i].offset, rd(videoc_va + g_gdsc[i].offset) | 1u);
\t\t\t\tg_gdsc_ours[i] = false;
\t\t\t}
\t\t}
\t\tloader_log_line("vayu-venus: quiesce: PLL0, RCG, branches and GDSCs cut (no poll); the shared rails stay");
\t}
\tif (gcc_va != 0) {
\t\tfor (int i = (int)(sizeof(g_gcc) / sizeof(g_gcc[0])) - 1; i >= 0; i--) {
\t\t\tif (*g_gcc[i].ours) {
\t\t\t\twr(gcc_va + g_gcc[i].cbcr, rd(gcc_va + g_gcc[i].cbcr) & ~1u);
\t\t\t\t*g_gcc[i].ours = false;
\t\t\t}
\t\t}
\t}"""

HUNK_QUIESCE_REPLACE = f"""\t{MARKER_QUIESCE}
\tif (g_power_started) {{
\t\tvenus_power_down();
\t}}
\tsay("vayu-venus: 1: everything taken down\\n");
}}

/* ---- the panic path ------------------------------------------------------------------------------- */

void
vayu_venus_quiesce(void)
{{
\tchar line[160];

\tif (!g_firmware_up && !g_smmu_on && !g_power_started) {{
\t\treturn;
\t}}
\tg_leaving = true;
\tvayu_scm_quiescing();           /* the shutdown below is asked without the shared lock (vayu_scm.c) */
\tloader_log_line("vayu-venus: quiesce: the kernel is on its way back to the loader");
\tif (g_power_up && venus_va != 0) {{
\t\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, 0);
\t\twr(venus_va + CPU_CS_BASE + CPU_CS_A2HSOFTINTCLR, 1);
\t\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_CLEAR, VENUS_INTR_ALL);
\t}}
\tif (g_firmware_up) {{
\t\tuint64_t answer = ~0ull;
\t\tint32_t result = venus_scm(g_scm_convention, SCM_PAS_SHUTDOWN, 1, venus.pas_id, 0, 0, &answer);

\t\tg_firmware_up = false;
\t\tsnprintf(line, sizeof(line), "vayu-venus: quiesce: PAS shutdown: %d, answer %#llx", result, answer);
\t\tloader_log_line(line);
\t}}
\tif (g_smmu_match != ~0u) {{
\t\tsmmu_down_quiesce();
\t\tloader_log_line("vayu-venus: quiesce: the SMMU's match register and context put back");
\t}}
\tif (venus_va != 0) {{
\t\tfor (int i = (int)(sizeof(g_gdsc) / sizeof(g_gdsc[0])) - 1; i >= 0; i--) {{
\t\t\tif (g_wrapper_ours[i] && g_gdsc[i].ctrl != 0) {{
\t\t\t\twr(venus_va + WRAPPER_BASE + g_gdsc[i].ctrl, g_wrapper_old[i]);
\t\t\t\tg_wrapper_ours[i] = false;
\t\t\t}}
\t\t}}
\t}}
\tif (vayu_venus_mmcc_deferred(g_pwr)) {{
\t\t/* Mode 4 panic/quiesce cut in exact reverse domain order (no poll, no sleep): AXI -> core -> GDSC */
\t\tfor (int dom = 2; dom >= 0; dom--) {{
\t\t\tint gcc_idx = dom == 2 ? 4 : (dom == 1 ? 3 : 2);
\t\t\tint cc_idx = dom == 2 ? 4 : (dom == 1 ? 3 : 2);

\t\t\tif (gcc_va != 0 && *g_gcc[gcc_idx].ours) {{
\t\t\t\twr(gcc_va + g_gcc[gcc_idx].cbcr, rd(gcc_va + g_gcc[gcc_idx].cbcr) & ~1u);
\t\t\t\t*g_gcc[gcc_idx].ours = false;
\t\t\t}}
\t\t\tif (videoc_va != 0 && *g_cc[cc_idx].ours) {{
\t\t\t\twr(videoc_va + g_cc[cc_idx].cbcr, rd(videoc_va + g_cc[cc_idx].cbcr) & ~1u);
\t\t\t\t*g_cc[cc_idx].ours = false;
\t\t\t}}
\t\t\tif (videoc_va != 0 && g_gdsc_ours[dom]) {{
\t\t\t\tif (g_gdsc[dom].hw_trigger) {{
\t\t\t\t\twr(videoc_va + g_gdsc[dom].offset,
\t\t\t\t\t    rd(videoc_va + g_gdsc[dom].offset) & ~(1u << 1));
\t\t\t\t}}
\t\t\t\twr(videoc_va + g_gdsc[dom].offset, rd(videoc_va + g_gdsc[dom].offset) | 1u);
\t\t\t\tg_gdsc_ours[dom] = false;
\t\t\t}}
\t\t}}
\t\tif (videoc_va != 0) {{
\t\t\tif (*g_cc[1].ours) {{
\t\t\t\twr(videoc_va + g_cc[1].cbcr, rd(videoc_va + g_cc[1].cbcr) & ~1u);
\t\t\t\t*g_cc[1].ours = false;
\t\t\t}}
\t\t\tif (g_rcg_set) {{
\t\t\t\twr(videoc_va + VIDEOC_IRIS_CFG, g_rcg_old);
\t\t\t\twr(videoc_va + VIDEOC_IRIS_CMD, rd(videoc_va + VIDEOC_IRIS_CMD) | VIDEOC_CMD_UPDATE);
\t\t\t\tg_rcg_set = false;
\t\t\t}}
\t\t\tif (g_pll0_ours) {{
\t\t\t\twr(videoc_va + VIDEOC_PLL0 + PLL_MODE,
\t\t\t\t    rd(videoc_va + VIDEOC_PLL0 + PLL_MODE) & ~PLL_OUTCTRL);
\t\t\t\twr(videoc_va + VIDEOC_PLL0 + PLL_USER_CTL,
\t\t\t\t    rd(videoc_va + VIDEOC_PLL0 + PLL_USER_CTL) & ~PLL_OUT_MASK);
\t\t\t\twr(videoc_va + VIDEOC_PLL0 + PLL_OPMODE, PLL_STANDBY);
\t\t\t\tg_pll0_ours = false;
\t\t\t}}
\t\t}}
\t\tif (gcc_va != 0 && *g_gcc[1].ours) {{
\t\t\twr(gcc_va + g_gcc[1].cbcr, rd(gcc_va + g_gcc[1].cbcr) & ~1u);
\t\t\t*g_gcc[1].ours = false;
\t\t}}
\t\tif (videoc_va != 0 && *g_cc[0].ours) {{
\t\t\twr(videoc_va + g_cc[0].cbcr, rd(videoc_va + g_cc[0].cbcr) & ~1u);
\t\t\t*g_cc[0].ours = false;
\t\t}}
\t\tif (gcc_va != 0 && *g_gcc[0].ours) {{
\t\t\twr(gcc_va + g_gcc[0].cbcr, rd(gcc_va + g_gcc[0].cbcr) & ~1u);
\t\t\t*g_gcc[0].ours = false;
\t\t}}
\t\tloader_log_line("vayu-venus: quiesce: mode 4 AXI, cores, GDSCs, PLL0, RCG, AHB cut (no poll); shared rails stay");
\t}} else {{
\t\tif (videoc_va != 0) {{
\t\t\tif (g_rcg_set) {{
\t\t\t\twr(videoc_va + VIDEOC_IRIS_CFG, g_rcg_old);
\t\t\t\twr(videoc_va + VIDEOC_IRIS_CMD, rd(videoc_va + VIDEOC_IRIS_CMD) | VIDEOC_CMD_UPDATE);
\t\t\t\tg_rcg_set = false;
\t\t\t}}
\t\t\tif (g_pll0_ours) {{
\t\t\t\twr(videoc_va + VIDEOC_PLL0 + PLL_MODE,
\t\t\t\t    rd(videoc_va + VIDEOC_PLL0 + PLL_MODE) & ~PLL_OUTCTRL);
\t\t\t\twr(videoc_va + VIDEOC_PLL0 + PLL_USER_CTL,
\t\t\t\t    rd(videoc_va + VIDEOC_PLL0 + PLL_USER_CTL) & ~PLL_OUT_MASK);
\t\t\t\twr(videoc_va + VIDEOC_PLL0 + PLL_OPMODE, PLL_STANDBY);
\t\t\t\tg_pll0_ours = false;
\t\t\t}}
\t\t\tfor (int i = (int)(sizeof(g_cc) / sizeof(g_cc[0])) - 1; i >= 0; i--) {{
\t\t\t\tif (*g_cc[i].ours) {{
\t\t\t\t\twr(videoc_va + g_cc[i].cbcr, rd(videoc_va + g_cc[i].cbcr) & ~1u);
\t\t\t\t\t*g_cc[i].ours = false;
\t\t\t\t}}
\t\t\t}}
\t\t\tfor (int i = (int)(sizeof(g_gdsc) / sizeof(g_gdsc[0])) - 1; i >= 0; i--) {{
\t\t\t\tif (g_gdsc_ours[i]) {{
\t\t\t\t\tif (g_gdsc[i].hw_trigger) {{
\t\t\t\t\t\t/* HW_CONTROL first, or the switch ignores SW_COLLAPSE (gdsc.c:222-241) */
\t\t\t\t\t\twr(videoc_va + g_gdsc[i].offset,
\t\t\t\t\t\t    rd(videoc_va + g_gdsc[i].offset) & ~(1u << 1));
\t\t\t\t\t}}
\t\t\t\t\twr(videoc_va + g_gdsc[i].offset, rd(videoc_va + g_gdsc[i].offset) | 1u);
\t\t\t\t\tg_gdsc_ours[i] = false;
\t\t\t\t}}
\t\t\t}}
\t\t\tloader_log_line("vayu-venus: quiesce: PLL0, RCG, branches and GDSCs cut (no poll); the shared rails stay");
\t\t}}
\t\tif (gcc_va != 0) {{
\t\t\tfor (int i = (int)(sizeof(g_gcc) / sizeof(g_gcc[0])) - 1; i >= 0; i--) {{
\t\t\t\tif (*g_gcc[i].ours) {{
\t\t\t\t\twr(gcc_va + g_gcc[i].cbcr, rd(gcc_va + g_gcc[i].cbcr) & ~1u);
\t\t\t\t\t*g_gcc[i].ours = false;
\t\t\t\t}}
\t\t\t}}
\t\t}}
\t}}"""

# ---- Hunk 13: vayu_venus_init() opt-in boot-args (vayu_venus=0 default preserved!) -----------------

HUNK_INIT_ANCHOR = """\tPE_parse_boot_argn("vayu_venus_pwr", &g_pwr, sizeof(g_pwr));
\tif (g_pwr >= VAYU_VENUS_POWER_MODES) {
\t\tsay("vayu-venus: vayu_venus_pwr=%u is not one of 0/1/2/3; 0 (the k25 order) is used\\n", g_pwr);
\t\tg_pwr = VAYU_VENUS_POWER_LEGACY;
\t}
\tPE_parse_boot_argn("vayu_venus_memprot", &g_memprot, sizeof(g_memprot));
\tif (g_memprot > 2) {
\t\tsay("vayu-venus: vayu_venus_memprot=%u is not 0/1/2; 0 (no call) is used\\n", g_memprot);
\t\tg_memprot = 0;
\t}
\tPE_parse_boot_argn("vayu_venus_regs", &g_regs, sizeof(g_regs));"""

HUNK_INIT_REPLACE = f"""\t{MARKER_INIT}
\tPE_parse_boot_argn("vayu_venus_pwr", &g_pwr, sizeof(g_pwr));
\tif (g_pwr >= VAYU_VENUS_POWER_MODES) {{
\t\tsay("vayu-venus: vayu_venus_pwr=%u is not one of 0..4; 0 (the k25 order) is used\\n", g_pwr);
\t\tg_pwr = VAYU_VENUS_POWER_LEGACY;
\t}}
\t{{
\t\tbool have_voted = PE_parse_boot_argn("vayu_venus_voted", &g_voted, sizeof(g_voted));
\t\tif (!have_voted && g_pwr == VAYU_VENUS_POWER_GDSC_THEN_REST) {{
\t\t\tg_voted = 1u;
\t\t}}
\t}}
\tPE_parse_boot_argn("vayu_venus_imask", &g_intr_mask, sizeof(g_intr_mask));
\tPE_parse_boot_argn("vayu_venus_wcomb", &g_wcomb, sizeof(g_wcomb));
\tPE_parse_boot_argn("vayu_venus_memprot", &g_memprot, sizeof(g_memprot));
\tif (g_memprot > 2) {{
\t\tsay("vayu-venus: vayu_venus_memprot=%u is not 0/1/2; 0 (no call) is used\\n", g_memprot);
\t\tg_memprot = 0;
\t}}
\tPE_parse_boot_argn("vayu_venus_regs", &g_regs, sizeof(g_regs));"""

HUNK_INIT_LOG_ANCHOR = """\tsay("vayu-venus: vayu_venus=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x bcm=%u "
\t    "pwr=%u memprot=%u regs=%u\\n",
\t    g_level, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug, g_bcm,
\t    g_pwr, g_memprot, g_regs);"""

HUNK_INIT_LOG_REPLACE = """\tsay("vayu-venus: vayu_venus=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x bcm=%u "
\t    "pwr=%u voted=%u imask=%#x wcomb=%u memprot=%u regs=%u\\n",
\t    g_level, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug, g_bcm,
\t    g_pwr, g_voted, g_intr_mask, g_wcomb, g_memprot, g_regs);"""


VENUS_C_HUNKS: List[Hunk] = [
    Hunk("00_doc_uc_region_size", "UC_REGION_SIZE 0x68 = 0x300000", HUNK_DOC_ANCHOR, HUNK_DOC_REPLACE),
    Hunk("01_intr_mask_boot_const", MARKER_STATE, HUNK_STATE_ANCHOR, HUNK_STATE_REPLACE),
    Hunk("01b_state_boot_vars", "static uint32_t g_voted;", HUNK_STATE_VARS_ANCHOR, HUNK_STATE_VARS_REPLACE),
    Hunk("01c_smmu_and_shared_state", "static bool g_shared_is_wcomb;", HUNK_SMMU_SHARED_STATE_ANCHOR, HUNK_SMMU_SHARED_STATE_REPLACE),
    Hunk("02_gcc_gating", MARKER_GCC, HUNK_GCC_ANCHOR, HUNK_GCC_REPLACE),
    Hunk("03_gdsc_deferred_mmcc", MARKER_GDSC, HUNK_GDSC_ANCHOR, HUNK_GDSC_REPLACE),
    Hunk("04_cc_branch_voted", MARKER_VOTED, HUNK_VOTED_ANCHOR, HUNK_VOTED_REPLACE),
    Hunk("05_mode4_exec_and_down", MARKER_MODE4_EXEC, HUNK_MODE4_EXEC_ANCHOR, HUNK_MODE4_EXEC_REPLACE),
    Hunk("06_smmu_find_f43", MARKER_SMMU_FIND, HUNK_SMMU_FIND_ANCHOR, HUNK_SMMU_FIND_REPLACE),
    Hunk("07_smmu_up_f43_r44", MARKER_SMMU_UP, HUNK_SMMU_UP_ANCHOR, HUNK_SMMU_UP_REPLACE),
    Hunk("08_hfi_layout_and_sync", MARKER_HFI_LAYOUT, HUNK_HFI_LAYOUT_ANCHOR, HUNK_HFI_LAYOUT_REPLACE),
    Hunk("09_hfi_rw_and_show_sfr", MARKER_HFI_SYNC, HUNK_HFI_SYNC_ANCHOR, HUNK_HFI_SYNC_REPLACE),
    Hunk("10_venus_run_r44", MARKER_VENUS_RUN, HUNK_VENUS_RUN_ANCHOR, HUNK_VENUS_RUN_REPLACE),
    Hunk("11_scm_four_values", MARKER_SCM, HUNK_SCM_ANCHOR, HUNK_SCM_REPLACE),
    Hunk("12_mode4_quiesce", MARKER_QUIESCE, HUNK_QUIESCE_ANCHOR, HUNK_QUIESCE_REPLACE),
    Hunk("13_init_boot_args", MARKER_INIT, HUNK_INIT_ANCHOR, HUNK_INIT_REPLACE),
    Hunk("13b_init_log_line", "voted=%u imask=%#x wcomb=%u", HUNK_INIT_LOG_ANCHOR, HUNK_INIT_LOG_REPLACE),
]


# ============================================================================
# Post-Patch Invariants
# ============================================================================

def verify_pwr_h_invariants(src: str, label: str) -> None:
    check_c_balance(src, label)
    required = [
        MARKER_PWR_H,
        "VAYU_VENUS_POWER_GCC_XO",
        "VAYU_VENUS_POWER_GCC_AXIC",
        "VAYU_VENUS_POWER_GCC_AXI0",
        "VAYU_VENUS_POWER_GCC_AXI1",
        "VAYU_VENUS_POWER_MMCC_HANDSHAKE",
        "#define VAYU_VENUS_POWER_GDSC_THEN_REST 4u",
        "#define VAYU_VENUS_POWER_MODES          5u",
        "vayu_venus_mmcc_deferred(uint32_t mode)",
        "vayu_venus_power_mode_name(uint32_t mode)",
    ]
    for tok in required:
        if tok not in src:
            raise RuntimeError(f"{label}: missing required token {tok!r}")


def verify_venus_c_invariants(src: str, label: str) -> None:
    check_c_balance(src, label)
    for m in ALL_VENUS_C_MARKERS:
        if m not in src:
            raise RuntimeError(f"{label}: missing marker {m}")

    # Strictly forbidden legacy bugs
    forbidden = [
        ("0x11114ull", "broken SCM_FOUR_VALUES=0x11114ull still present"),
        ("0x2600000", "legacy 38 MiB VENUS_SHARED_BYTES=0x2600000 still present"),
        ("0x27e00000", "legacy VENUS_POOL_IOVA=0x27e00000 still present"),
        ("0x96e00000", "forbidden PIL address 0x96e00000 present"),
        ("((stream ^ VENUS_SID) & ~mask) == 0", "legacy 1-way SMR overlap still present"),
    ]
    for tok, msg in forbidden:
        if tok in src:
            raise RuntimeError(f"{label}: {msg}")

    # Strictly required invariants
    required = [
        # Opt-in guard untouched
        'if (!PE_parse_boot_argn("vayu_venus", &g_level, sizeof(g_level)) || g_level == 0)',
        # PIL region intact
        ".pas_id = 9",
        ".memory = 0x97600000, .memory_size = 0x500000",
        # F42-06 Mode 4 + g_voted
        "VAYU_VENUS_POWER_GDSC_THEN_REST",
        "VAYU_VENUS_POWER_MMCC_HANDSHAKE",
        "if (g_voted != 0 && (value & (1u << 31)) == 0)",
        "gdsc_mmcc_handshake(",
        "gdsc_mmcc_down(",
        # F43-02 SMMU + SCM
        "((stream ^ g_smmu_sid) & ~(mask | g_smmu_sid_mask) & 0x7fffu) == 0",
        "(sees & 0x80007fffu) == 0x80000000u || (sees & 0x80007fffu) == 0x800002e0u",
        "#define SCM_FOUR_VALUES          4ull",
        # R44-01 3 MiB HFI layout & boot regs
        "#define VENUS_TABLE_OFF         0",
        "#define VENUS_QUEUES_OFF        (VENUS_TABLE_OFF + VENUS_TABLE_BYTES)",
        "#define VENUS_SFR_OFF           VENUS_QUEUE_AREA_BYTES",
        "#define VENUS_SHARED_BYTES      0x300000",
        "#if VENUS_POOL_IOVA != 0x25b00000ull",
        "wr(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0, 0);",
        "wr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, g_intr_mask);",
        "#define VENUS_INTR_MASK_BOOT    0x8u",
        # R44-08 safe WB default + cache sync
        "g_shared = g_shared_kva;",
        "g_shared_is_wcomb = false;",
        "shared_for_device(VENUS_TABLE_OFF, VENUS_TABLE_BYTES)",
        "shared_for_device(VENUS_SFR_OFF, VENUS_SFR_BYTES)",
    ]
    for tok in required:
        if tok not in src:
            raise RuntimeError(f"{label}: missing required invariant {tok!r}")

    # Verify ordering inside smmu_up(): `sees = (1u << 31)` comes AFTER `if (!smmu_find())`
    smmu_up_pos = src.find("static bool\nsmmu_up(")
    if smmu_up_pos < 0:
        raise RuntimeError(f"{label}: smmu_up() not found")
    smmu_up_body = src[smmu_up_pos : smmu_up_pos + 2200]
    find_pos = smmu_up_body.find("if (!smmu_find())")
    sees_pos = smmu_up_body.find("sees = (1u << 31)")
    if find_pos < 0 or sees_pos < 0 or sees_pos <= find_pos:
        raise RuntimeError(f"{label}: sees must be computed AFTER smmu_find() in smmu_up()")

    # Verify show_sfr() invalidates cache + dmb sy BEFORE reading sfr[0]
    sfr_pos = src.find("static void\nshow_sfr(void)")
    if sfr_pos < 0:
        raise RuntimeError(f"{label}: show_sfr() not found")
    sfr_body = src[sfr_pos : sfr_pos + 600]
    sync_pos = sfr_body.find("shared_for_cpu(VENUS_SFR_OFF, VENUS_SFR_BYTES)")
    dmb_pos = sfr_body.find('__asm__ volatile ("dmb sy"')
    read_pos = sfr_body.find("size = sfr[0];")
    if sync_pos < 0 or dmb_pos < 0 or read_pos < 0 or not (sync_pos < dmb_pos < read_pos):
        raise RuntimeError(f"{label}: show_sfr() must call shared_for_cpu() + dmb sy BEFORE sfr[0]")

    # Verify show_sfr() is called on BOTH timeout and error paths in venus_run()
    run_pos = src.find("static bool\nvenus_run(void)")
    if run_pos < 0:
        raise RuntimeError(f"{label}: venus_run() not found")
    run_body = src[run_pos : run_pos + 2500]
    if run_body.count("show_sfr();") < 2:
        raise RuntimeError(f"{label}: venus_run() must call show_sfr() on both timeout and error")


# ============================================================================
# Core Engine
# ============================================================================

def apply_hunks_in_memory(
    src: str, hunks: List[Hunk], label: str
) -> Tuple[str, List[str], List[str]]:
    dst = src
    applied: List[str] = []
    skipped: List[str] = []
    for h in hunks:
        if h.marker in dst:
            skipped.append(h.name)
            continue
        cnt = dst.count(h.anchor)
        if cnt != 1:
            raise RuntimeError(
                f"{label}: hunk {h.name}: expected 1 occurrence of anchor, found {cnt}"
            )
        dst = dst.replace(h.anchor, h.replacement, 1)
        applied.append(h.name)
    return dst, applied, skipped


def process_file(
    path: Path,
    hunks: List[Hunk],
    verifier,
    mode: str,
    show_diff: bool = False,
) -> Tuple[str, int]:
    src = path.read_text(encoding="utf-8")
    dst, applied, skipped = apply_hunks_in_memory(src, hunks, str(path))

    if mode == "check":
        if not applied and len(skipped) == len(hunks):
            verifier(src, str(path))
            return "ALREADY_APPLIED", 0
        if applied and not skipped:
            verifier(dst, str(path))
            return f"WOULD_PATCH ({len(applied)} hunks)", 2
        raise RuntimeError(
            f"{path}: partial patch state (applied={applied}, skipped={skipped})"
        )

    verifier(dst, str(path))
    if not applied:
        return "ALREADY_APPLIED", 0

    if mode == "dry-run":
        if show_diff:
            diff = difflib.unified_diff(
                src.splitlines(keepends=True),
                dst.splitlines(keepends=True),
                fromfile=f"a/{path.name}",
                tofile=f"b/{path.name}",
            )
            sys.stdout.writelines(diff)
        return f"DRY_RUN_OK ({len(applied)} hunks)", 0

    if mode == "apply":
        atomic_write(path, dst)
        return f"PATCHED ({len(applied)} hunks)", 0

    raise ValueError(f"Unknown mode: {mode}")


def run_self_test(venus_c: Path, venus_pwr_h: Path) -> int:
    with tempfile.TemporaryDirectory(prefix="f44_02_selftest_") as td:
        tmp_c = Path(td) / "vayu_venus.c"
        tmp_h = Path(td) / "vayu_venus_pwr.h"
        shutil.copy2(venus_c, tmp_c)
        shutil.copy2(venus_pwr_h, tmp_h)

        # 1. Pre-check
        st_h0, _ = process_file(tmp_h, PWR_H_HUNKS, verify_pwr_h_invariants, "check")
        st_c0, _ = process_file(tmp_c, VENUS_C_HUNKS, verify_venus_c_invariants, "check")
        print(f"[self-test] pre-check:  pwr.h={st_h0}, venus.c={st_c0}")

        # 2. Pass 1 apply
        st_h1, _ = process_file(tmp_h, PWR_H_HUNKS, verify_pwr_h_invariants, "apply")
        st_c1, _ = process_file(tmp_c, VENUS_C_HUNKS, verify_venus_c_invariants, "apply")
        pass1_h = tmp_h.read_bytes()
        pass1_c = tmp_c.read_bytes()
        print(f"[self-test] pass 1:     pwr.h={st_h1}, venus.c={st_c1}")

        # 3. Pass 2 idempotency
        st_h2, _ = process_file(tmp_h, PWR_H_HUNKS, verify_pwr_h_invariants, "apply")
        st_c2, _ = process_file(tmp_c, VENUS_C_HUNKS, verify_venus_c_invariants, "apply")
        pass2_h = tmp_h.read_bytes()
        pass2_c = tmp_c.read_bytes()
        if st_h2 != "ALREADY_APPLIED" or st_c2 != "ALREADY_APPLIED":
            raise RuntimeError(f"self-test: pass 2 not idempotent (pwr.h={st_h2}, venus.c={st_c2})")
        if pass1_h != pass2_h or pass1_c != pass2_c:
            raise RuntimeError("self-test: pass 2 bytes differ from pass 1")
        print(f"[self-test] pass 2:     pwr.h={st_h2}, venus.c={st_c2} (byte-identical)")

        # 4. Post-check
        st_h3, rc_h3 = process_file(tmp_h, PWR_H_HUNKS, verify_pwr_h_invariants, "check")
        st_c3, rc_c3 = process_file(tmp_c, VENUS_C_HUNKS, verify_venus_c_invariants, "check")
        if rc_h3 != 0 or rc_c3 != 0:
            raise RuntimeError(f"self-test: post-check failed (rc_h={rc_h3}, rc_c={rc_c3})")
        print(f"[self-test] post-check: pwr.h={st_h3}, venus.c={st_c3}")
        print(
            f"SELF-TEST PASS: {len(PWR_H_HUNKS)} pwr.h hunk + {len(VENUS_C_HUNKS)} venus.c hunks "
            "applied cleanly, C delimiters balanced, all invariants verified, 2nd pass byte-identical."
        )
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(
        description="F44-02 SM8150 Venus Multi-OS Backport Patcher (XNU-8796: iOS 16.5 & macOS 13.4)"
    )
    ap.add_argument("--tree", type=Path, help="Path to XNU-8796 tree (contains bsd/dev/vayu_venus.c & bsd/sys/vayu_venus_pwr.h)")
    ap.add_argument("--venus-c", type=Path, help="Path to bsd/dev/vayu_venus.c")
    ap.add_argument("--venus-pwr-h", type=Path, help="Path to bsd/sys/vayu_venus_pwr.h")
    grp = ap.add_mutually_exclusive_group()
    grp.add_argument("--dry-run", action="store_true", help="Validate & preview without modifying files")
    grp.add_argument("--check", action="store_true", help="Exit 0 if already applied, 2 if unpatched")
    grp.add_argument("--apply", action="store_true", help="Apply patch atomically")
    grp.add_argument("--self-test", action="store_true", help="Run 2-pass idempotency self-test on temp copies")
    ap.add_argument("--diff", action="store_true", help="With --dry-run, print unified diff")
    args = ap.parse_args()

    venus_c = args.venus_c
    venus_pwr_h = args.venus_pwr_h
    if args.tree:
        if venus_c is None:
            venus_c = args.tree / "bsd/dev/vayu_venus.c"
        if venus_pwr_h is None:
            venus_pwr_h = args.tree / "bsd/sys/vayu_venus_pwr.h"

    if args.self_test:
        if venus_c is None or venus_pwr_h is None:
            ap.error("--self-test requires --tree or both --venus-c and --venus-pwr-h")
        return run_self_test(venus_c, venus_pwr_h)

    if venus_c is None and venus_pwr_h is None:
        ap.error("Specify --tree or at least one of --venus-c / --venus-pwr-h")

    mode = "dry-run"
    if args.check:
        mode = "check"
    elif args.apply:
        mode = "apply"

    rc = 0
    if venus_pwr_h is not None:
        st, r = process_file(venus_pwr_h, PWR_H_HUNKS, verify_pwr_h_invariants, mode, args.diff)
        print(f"{venus_pwr_h}: {st}")
        rc = max(rc, r)
    if venus_c is not None:
        st, r = process_file(venus_c, VENUS_C_HUNKS, verify_venus_c_invariants, mode, args.diff)
        print(f"{venus_c}: {st}")
        rc = max(rc, r)
    return rc


if __name__ == "__main__":
    sys.exit(main())

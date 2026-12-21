#!/usr/bin/env python3
"""
Track F45-03: Official Xiaomi POCO X3 Pro (vayu, SM8150) VPU5 Venus Backport Patcher
for XNU-8796 (iOS 16.5 i16-f12 & macOS 13.4 mac-f12).

Applies ALL FOUR exact SM8150 VPU5 (WRAPPER_HW_VERSION = 0x5010002f) fixes from
Xiaomi vayu-r-oss drivers/media/platform/msm/vidc/{venus_hfi.c,vidc_hfi_io.h} cleanly
on top of F44-02 XNU-8796 bsd/dev/vayu_venus.c (and can automatically stage F44-02 first
when pointed at a pre-F44-02 local tree such as rb-k33/tree):

  1. QCOM_SCM_MP_VIDEO_VAR = SCM_CALL(0x0c, 0x08) (QCOM_SCM_SVC_MP = 0x0c,
     QCOM_SCM_MP_VIDEO_VAR = 0x08) -- replacing broken (0x0c, 0x02) RESTORE_SEC_CFG (-5)
     and (0x04, 0x0d) (-1) -- called AFTER auth_and_reset() with SM8150 VPU5 range
     (0, 0x25800000, 0x01000000, 0x24800000) (g_memprot defaults to 2; 0 disables).
  2. clock_config_on_enable_vpu5(): writes VIDC_WRAPPER_CPU_CGC_DIS (WRAPPER_BASE + 0x2010)
     = 0 AND VIDC_WRAPPER_CPU_CLOCK_CONFIG (WRAPPER_BASE + 0x2000) = 0 after clocks/resets
     are enabled AND before VIDC_CTRL_INIT, with readback clk_cfg diagnostics.
  3. setup_dsp_uc_memmap_vpu5(): writes and verifies inside venus_run() before VIDC_CTRL_INIT:
       - HFI_DSP_QTBL_ADDR      (CPU_CS_BASE + 0x34) = g_table_iova (0x25800000)
       - HFI_DSP_UC_REGION_ADDR (CPU_CS_BASE + 0x38) = g_table_iova (0x25800000)
       - HFI_DSP_UC_REGION_SIZE (CPU_CS_BASE + 0x3c) = VENUS_SHARED_BYTES (0x300000)
  4. interrupt_init_vpu5(): preserves VPU5 WRAPPER_INTR_MASK reset value 0x1f6 (all masked)
     and clears ONLY 0x10 | 0x04 (A2HWD | A2HCPU) -> 0x1e2, leaving bit 3 (A2HVCODEC) and
     upper bits masked (NEVER writing 0x8 directly; resets/teardown/quiesce mask to 0x1f6,
     NOT 0). Explicit vayu_venus_imask=... still supported as a single-variable override.
  5. bounds & clk_cfg diagnostics in venus_mem_protect(), venus_run(), and venus_regs_dump().

Strictly opt-in: vayu_venus=0 (default/absent) leaves all Venus hardware untouched.

Usage:
  python3 apply_f45_03_venus_vpu5_8796.py --tree /path/to/xnu8796-tree [--dry-run|--check|--apply]
  python3 apply_f45_03_venus_vpu5_8796.py --venus-c /path/to/vayu_venus.c [--dry-run|--check|--apply]
  python3 apply_f45_03_venus_vpu5_8796.py --tree /path/to/xnu8796-tree --self-test
  python3 apply_f45_03_venus_vpu5_8796.py --venus-c /path/to/vayu_venus.c --self-test
"""

from __future__ import annotations

import argparse
import difflib
import importlib.util
import os
import shutil
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import List, Optional, Tuple

# ---- Prerequisite F44-02 Marker & F45-03 Markers --------------------------------------------------

F44_02_PREREQ_MARKER = "/* F44_02_X8796_VENUS_RUN */"

MARKER_VPU5_REGS = "/* F45_03_X8796_VPU5_REGS */"
MARKER_VPU5_STATE = "/* F45_03_X8796_VPU5_STATE */"
MARKER_VPU5_CLK_DUMP = "/* F45_03_X8796_VPU5_CLK_CFG_AND_DUMP */"
MARKER_VPU5_RUN = "/* F45_03_X8796_VPU5_VENUS_RUN */"
MARKER_VPU5_MEMPROT = "/* F45_03_X8796_VPU5_MEMPROT */"
MARKER_VPU5_DOWN_MASK = "/* F45_03_X8796_VPU5_MASK_ON_DOWN */"
MARKER_VPU5_INIT = "/* F45_03_X8796_VPU5_INIT_ARGS */"

ALL_F45_03_MARKERS = (
    MARKER_VPU5_REGS,
    MARKER_VPU5_STATE,
    MARKER_VPU5_CLK_DUMP,
    MARKER_VPU5_RUN,
    MARKER_VPU5_MEMPROT,
    MARKER_VPU5_DOWN_MASK,
    MARKER_VPU5_INIT,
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
# F45-03 Hunks on top of F44-02 bsd/dev/vayu_venus.c (i16-f12 & mac-f12)
# ============================================================================

# ---- Hunk 1: VPU5 register offsets (0x2000, 0x34/0x38/0x3c) & VPU5 intr mask constants -------------

HUNK_01_ANCHOR = """#define WRAPPER_POWER_STATUS    0x44            /* hfi_venus_io.h:116 */
#define WRAPPER_CPU_CGC_DIS     0x2010          /* hfi_venus_io.h:129 */
#define WRAPPER_CPU_STATUS      0x2014          /* hfi_venus_io.h:130; bit 0 WFI */
#define WRAPPER_CPU_STATUS_WFI  (1u << 0)
#define WRAPPER_VCODEC0_STATUS  0x90            /* hfi_venus_io.h:139-144 */
#define WRAPPER_VCODEC0_CTRL    0x94
#define WRAPPER_VCODEC1_STATUS  0x110
#define WRAPPER_VCODEC1_CTRL    0x114

#define CPU_BASE                0x000c0000      /* hfi_venus_io.h:18-21 */
#define CPU_CS_BASE             (CPU_BASE + 0x12000)
#define CPU_IC_BASE             (CPU_BASE + 0x1f000)
#define CPU_CS_A2HSOFTINTCLR    0x1c
#define CPU_IC_SOFTINT          0x18
#define CPU_IC_SOFTINT_H2A      (1u << 15)
#define VIDC_CTRL_INIT          0x48
#define CPU_CS_SCIACMDARG0      0x4c
#define CPU_CS_SCIACMDARG1      0x50
#define CPU_CS_SCIACMDARG2      0x54
#define SFR_ADDR                0x5c
#define UC_REGION_ADDR          0x64
#define UC_REGION_SIZE          0x68

/* F44_02_X8796_STATE_VARS */
#define VENUS_INTR_ALL          0x1c            /* A2HWD | A2HVCODEC | A2HCPU */
#define VENUS_INTR_MASK_BOOT    0x8u            /* hfi_venus.c WRAPPER_INTR_MASK_A2HVCODEC_MASK */"""

HUNK_01_REPLACE = f"""{MARKER_VPU5_REGS}
#define WRAPPER_POWER_STATUS    0x44            /* hfi_venus_io.h:116 */
#define WRAPPER_CPU_CLOCK_CONFIG 0x2000         /* vayu-r-oss vidc_hfi_io.h: VIDC_WRAPPER_CPU_CLOCK_CONFIG */
#define WRAPPER_CPU_CGC_DIS     0x2010          /* vayu-r-oss vidc_hfi_io.h: VIDC_WRAPPER_CPU_CGC_DIS */
#define WRAPPER_CPU_STATUS      0x2014          /* hfi_venus_io.h:130; bit 0 WFI */
#define WRAPPER_CPU_STATUS_WFI  (1u << 0)
#define WRAPPER_VCODEC0_STATUS  0x90            /* hfi_venus_io.h:139-144 */
#define WRAPPER_VCODEC0_CTRL    0x94
#define WRAPPER_VCODEC1_STATUS  0x110
#define WRAPPER_VCODEC1_CTRL    0x114

#define CPU_BASE                0x000c0000      /* hfi_venus_io.h:18-21 */
#define CPU_CS_BASE             (CPU_BASE + 0x12000)
#define CPU_IC_BASE             (CPU_BASE + 0x1f000)
#define CPU_CS_A2HSOFTINTCLR    0x1c
#define CPU_IC_SOFTINT          0x18
#define CPU_IC_SOFTINT_H2A      (1u << 15)
#define HFI_DSP_QTBL_ADDR       0x34            /* vayu-r-oss vidc_hfi_io.h: setup_dsp_uc_memmap_vpu5() */
#define HFI_DSP_UC_REGION_ADDR  0x38            /* vayu-r-oss vidc_hfi_io.h: setup_dsp_uc_memmap_vpu5() */
#define HFI_DSP_UC_REGION_SIZE  0x3c            /* vayu-r-oss vidc_hfi_io.h: setup_dsp_uc_memmap_vpu5() */
#define VIDC_CTRL_INIT          0x48
#define CPU_CS_SCIACMDARG0      0x4c
#define CPU_CS_SCIACMDARG1      0x50
#define CPU_CS_SCIACMDARG2      0x54
#define SFR_ADDR                0x5c
#define UC_REGION_ADDR          0x64
#define UC_REGION_SIZE          0x68

/* F44_02_X8796_STATE_VARS */
#define VENUS_VPU5_HW_VERSION   0x5010002fu     /* vayu SM8150 VPU5 WRAPPER_HW_VERSION */
#define VENUS_INTR_ALL          0x1c            /* A2HWD | A2HVCODEC | A2HCPU */
#define VENUS_VPU5_INTR_A2HCPU  0x004u          /* bit 2 */
#define VENUS_VPU5_INTR_A2HVCODEC 0x008u        /* bit 3 (kept masked on VPU5) */
#define VENUS_VPU5_INTR_A2HWD   0x010u          /* bit 4 */
#define VENUS_VPU5_INTR_MASK_RESET 0x1f6u       /* vayu-r-oss VPU5 WRAPPER_INTR_MASK reset (all masked) */
#define VENUS_VPU5_INTR_UNMASK  (VENUS_VPU5_INTR_A2HWD | VENUS_VPU5_INTR_A2HCPU) /* 0x14 */
#define VENUS_INTR_MASK_BOOT    (VENUS_VPU5_INTR_MASK_RESET & ~VENUS_VPU5_INTR_UNMASK) /* 0x1e2 */"""

# ---- Hunk 2: State variables (g_memprot=2 VPU5 default, g_intr_mask_override, g_memprot_ok) --------

HUNK_02_ANCHOR = """static uint32_t g_pwr = VAYU_VENUS_POWER_LEGACY;  /* vayu_venus_pwr: the power-up order and MMCC polarity */
static uint32_t g_memprot;              /* vayu_venus_memprot: 0 none, 1/2 the CP ranges of TrustZone */
static uint32_t g_regs;                 /* vayu_venus_regs=1: dump the power registers after a good power-up */
static uint32_t g_voted;                /* vayu_venus_voted=1: a voted branch is on when CLK_OFF is clear */
static uint32_t g_intr_mask = VENUS_INTR_MASK_BOOT; /* vayu_venus_imask: WRAPPER_INTR_MASK at boot (default 0x8) */
static uint32_t g_wcomb;                /* vayu_venus_wcomb=1: opt-in WCOMB alias (default 0: safe WB + sync) */"""

HUNK_02_REPLACE = f"""{MARKER_VPU5_STATE}
static uint32_t g_pwr = VAYU_VENUS_POWER_LEGACY;  /* vayu_venus_pwr: the power-up order and MMCC polarity */
static uint32_t g_memprot = 2u;         /* vayu_venus_memprot: 0 skip, 1 legacy 0x70800000, 2 SM8150 VPU5 0x25800000 */
static uint32_t g_regs;                 /* vayu_venus_regs=1: dump the power registers after a good power-up */
static uint32_t g_voted;                /* vayu_venus_voted=1: a voted branch is on when CLK_OFF is clear */
static uint32_t g_intr_mask = VENUS_INTR_MASK_BOOT; /* vayu_venus_imask: explicit override (default VPU5 RMW -> 0x1e2) */
static bool g_intr_mask_override;       /* true iff vayu_venus_imask was explicitly provided */
static bool g_memprot_ok;               /* true iff post-auth_and_reset() QCOM_SCM_MP_VIDEO_VAR succeeded */
static uint32_t g_wcomb;                /* vayu_venus_wcomb=1: opt-in WCOMB alias (default 0: safe WB + sync) */"""

# ---- Hunk 3: venus_regs_dump() clk_cfg/dsp/bounds + clock_config_on_enable_vpu5() + interrupt_init_vpu5() + venus_resets() ----

HUNK_03_ANCHOR = """\tif (venus_va != 0) {
\t\tsay("vayu-venus: 1: regs (%s) wrapper: hw %#x, power %#x, mmcc0 status %#x control %#x, "
\t\t    "mmcc1 status %#x control %#x, intr status %#x mask %#x\\n", when,
\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_HW_VERSION), rd(venus_va + WRAPPER_BASE + WRAPPER_POWER_STATUS),
\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC0_STATUS), rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC0_CTRL),
\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC1_STATUS), rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC1_CTRL),
\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_INTR_STATUS), rd(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK));
\t\tif (g_power_up) {
\t\t\tsay("vayu-venus: 1: regs (%s) cpu: arg0 %#x, arg1 %#x, arg2 %#x, uc %#x/%#x, sfr %#x, "
\t\t\t    "status %#x%s, cgc_dis %#x\\n", when,
\t\t\t    rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0), rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG1),
\t\t\t    rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG2), rd(venus_va + CPU_CS_BASE + UC_REGION_ADDR),
\t\t\t    rd(venus_va + CPU_CS_BASE + UC_REGION_SIZE), rd(venus_va + CPU_CS_BASE + SFR_ADDR),
\t\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_STATUS),
\t\t\t    (rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_STATUS) & WRAPPER_CPU_STATUS_WFI) != 0 ? " (WFI)" : "",
\t\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_CGC_DIS));
\t\t}
\t}
}

/* F44_02_X8796_MODE4_EXEC */
/* The active block resets (gated on g_gdsc_mask), then the firmware's line masked and acked. */
static void
venus_resets(void)
{
\tvenus_reset_pulse(gcc_va, "gcc video_axic", 0xb02c);
\tvenus_reset_pulse(videoc_va, "video_cc mvsc_core", 0x850);
\tif ((g_gdsc_mask & 2u) != 0) {
\t\tvenus_reset_pulse(gcc_va, "gcc video_axi0", 0xb024);
\t} else {
\t\tsay("vayu-venus: 1: reset gcc video_axi0 (0xb024): skipped (vayu_venus_gdsc %#x)\\n",
\t\t    g_gdsc_mask);
\t}
\tif ((g_gdsc_mask & 4u) != 0) {
\t\tvenus_reset_pulse(gcc_va, "gcc video_axi1", 0xb028);
\t} else {
\t\tsay("vayu-venus: 1: reset gcc video_axi1 (0xb028): skipped (vayu_venus_gdsc %#x)\\n",
\t\t    g_gdsc_mask);
\t}
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, 0);
\twr(venus_va + CPU_CS_BASE + CPU_CS_A2HSOFTINTCLR, 1);
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_CLEAR, VENUS_INTR_ALL);
}"""

HUNK_03_REPLACE = f"""\t{MARKER_VPU5_CLK_DUMP}
\tif (venus_va != 0) {{
\t\tsay("vayu-venus: 1: regs (%s) wrapper: hw %#x, power %#x, mmcc0 status %#x control %#x, "
\t\t    "mmcc1 status %#x control %#x, intr status %#x mask %#x\\n", when,
\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_HW_VERSION), rd(venus_va + WRAPPER_BASE + WRAPPER_POWER_STATUS),
\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC0_STATUS), rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC0_CTRL),
\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC1_STATUS), rd(venus_va + WRAPPER_BASE + WRAPPER_VCODEC1_CTRL),
\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_INTR_STATUS), rd(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK));
\t\tif (g_power_up) {{
\t\t\tsay("vayu-venus: 1: regs (%s) cpu: arg0 %#x, arg1 %#x, arg2 %#x, uc %#x/%#x, sfr %#x, "
\t\t\t    "status %#x%s, cgc_dis %#x, clk_cfg %#x\\n", when,
\t\t\t    rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0), rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG1),
\t\t\t    rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG2), rd(venus_va + CPU_CS_BASE + UC_REGION_ADDR),
\t\t\t    rd(venus_va + CPU_CS_BASE + UC_REGION_SIZE), rd(venus_va + CPU_CS_BASE + SFR_ADDR),
\t\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_STATUS),
\t\t\t    (rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_STATUS) & WRAPPER_CPU_STATUS_WFI) != 0 ? " (WFI)" : "",
\t\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_CGC_DIS),
\t\t\t    rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_CLOCK_CONFIG));
\t\t\tsay("vayu-venus: 1: regs (%s) dsp/bounds: dsp_qtbl %#x, dsp_uc %#x/%#x, "
\t\t\t    "shared [%#x..%#x), sfr %#x, memprot=%u(%s)\\n", when,
\t\t\t    rd(venus_va + CPU_CS_BASE + HFI_DSP_QTBL_ADDR),
\t\t\t    rd(venus_va + CPU_CS_BASE + HFI_DSP_UC_REGION_ADDR),
\t\t\t    rd(venus_va + CPU_CS_BASE + HFI_DSP_UC_REGION_SIZE),
\t\t\t    g_table_iova, g_table_iova + (uint32_t)g_shared_bytes, g_sfr_iova,
\t\t\t    g_memprot, g_memprot == 0u ? "off" : (g_memprot_ok ? "ok" : "unconfirmed"));
\t\t}}
\t}}
}}

/*
 * Official Xiaomi vayu-r-oss __clock_config_on_enable_vpu5():
 * Must clear VIDC_WRAPPER_CPU_CGC_DIS (WRAPPER_BASE + 0x2010) and
 * VIDC_WRAPPER_CPU_CLOCK_CONFIG (WRAPPER_BASE + 0x2000) to 0 after clocks/resets
 * are enabled AND before VIDC_CTRL_INIT.
 */
static void
clock_config_on_enable_vpu5(const char *when)
{{
\tuint32_t cgc_before = rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_CGC_DIS);
\tuint32_t clk_before = rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_CLOCK_CONFIG);
\tuint32_t cgc_after, clk_after;

\twr(venus_va + WRAPPER_BASE + WRAPPER_CPU_CGC_DIS, 0u);
\twr(venus_va + WRAPPER_BASE + WRAPPER_CPU_CLOCK_CONFIG, 0u);
\tcgc_after = rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_CGC_DIS);
\tclk_after = rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_CLOCK_CONFIG);
\tsay("vayu-venus: 1: vpu5 clk_cfg (%s): cgc_dis %#x -> %#x, clk_cfg %#x -> %#x%s\\n",
\t    when, cgc_before, cgc_after, clk_before, clk_after,
\t    (cgc_after == 0u && clk_after == 0u) ? "" : " (NON-ZERO READBACK)");
}}

/*
 * Official Xiaomi vayu-r-oss __interrupt_init_vpu5():
 * Reset value of WRAPPER_INTR_MASK is 0x1f6 (all masked). Clear ONLY A2HWD | A2HCPU
 * (0x10 | 0x04) -> 0x1e2, preserving A2HVCODEC bit 3 and upper masked bits (never write
 * 0x8 directly). Explicit vayu_venus_imask overrides for single-variable diagnostics.
 */
static void
interrupt_init_vpu5(void)
{{
\tuint32_t before = rd(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK);
\tuint32_t seed = (before == 0u || before == 0xffffffffu) ? VENUS_VPU5_INTR_MASK_RESET : before;
\tuint32_t want = g_intr_mask_override ? g_intr_mask : (seed & ~VENUS_VPU5_INTR_UNMASK);
\tuint32_t after;

\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, want);
\tafter = rd(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK);
\tsay("vayu-venus: 1: vpu5 intr_mask: %#x -> %#x (readback %#x, %s)\\n",
\t    before, want, after,
\t    g_intr_mask_override ? "vayu_venus_imask override" : "cleared A2HWD|A2HCPU 0x14");
}}

/* F44_02_X8796_MODE4_EXEC */
/* The active block resets (gated on g_gdsc_mask), VPU5 clk_cfg clear, then all interrupts masked (0x1f6). */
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
\tclock_config_on_enable_vpu5("after resets");
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, VENUS_VPU5_INTR_MASK_RESET);
\twr(venus_va + CPU_CS_BASE + CPU_CS_A2HSOFTINTCLR, 1);
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_CLEAR, VENUS_INTR_ALL);
}}"""

# ---- Hunk 4: venus_run() with clock_config_on_enable_vpu5(), setup_dsp_uc_memmap_vpu5(), interrupt_init_vpu5(), bounds diag ----

HUNK_04_ANCHOR = """/* F44_02_X8796_VENUS_RUN */
static bool
venus_run(void)
{
\tuint32_t arg0 = 0, version;
\tuint32_t uc_base = g_table_iova;                /* == 0x25800000 (1 MiB-aligned, == CPU_CS_SCIACMDARG2) */
\tuint32_t uc_size = (uint32_t)g_shared_bytes;    /* == 0x300000 (3 MiB, exact Linux SHARED_QSIZE) */

\tif (!put(venus_va + CPU_CS_BASE, "UC_REGION_ADDR", UC_REGION_ADDR, uc_base, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "UC_REGION_SIZE", UC_REGION_SIZE, uc_size, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG2", CPU_CS_SCIACMDARG2, g_table_iova, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG1", CPU_CS_SCIACMDARG1, 1, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "SFR_ADDR", SFR_ADDR, g_sfr_iova, ~0u)) {
\t\tsay("vayu-venus: 1: FAILED: the firmware's registers did not take what was written\\n");
\t\treturn false;
\t}
\tsay("vayu-venus: 1: registers: UC region %#x/%#x, table %#x, SFR %#x, imask %#x (read back); VIDC_CTRL_INIT\\n",
\t    uc_base, uc_size, g_table_iova, g_sfr_iova, g_intr_mask);
\twr(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0, 0);
\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, g_intr_mask);
\twr(venus_va + CPU_CS_BASE + VIDC_CTRL_INIT, 1);
\t__asm__ volatile ("dsb sy" : : : "memory");
\tfor (unsigned i = 0; i < 500; i++) {
\t\targ0 = rd(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0);
\t\tif (arg0 != 0) {
\t\t\tbreak;
\t\t}
\t\tIOSleep(1);
\t}
\tif (arg0 == 0 || arg0 == 0xffffffffu) {
\t\tsay("vayu-venus: 1: FAILED: the firmware did not answer VIDC_CTRL_INIT (arg0 %#x after 500 ms: "
\t\t    "no clock, no power, or nothing behind the bus)\\n", arg0);
\t\tvenus_regs_dump("VIDC_CTRL_INIT");
\t\tshow_sfr();
\t\treturn false;
\t}
\tif ((arg0 & 0xfe) != 0) {
\t\tif ((arg0 & 0xfe) == 4) {
\t\t\tsay("vayu-venus: 1: FAILED: the firmware says the UC region is invalid (arg0 %#x)\\n", arg0);
\t\t} else {
\t\t\tsay("vayu-venus: 1: FAILED: the firmware reported VIDC_CTRL_INIT error (arg0 %#x)\\n", arg0);
\t\t}
\t\tvenus_regs_dump("VIDC_CTRL_INIT");
\t\tshow_sfr();
\t\treturn false;
\t}
\tversion = rd(venus_va + WRAPPER_BASE + WRAPPER_HW_VERSION);
\tsay("vayu-venus: 1: the firmware took VIDC_CTRL_INIT (arg0 %#x); wrapper version %u.%u.%u%s; "
\t    "cpu status %#x%s\\n", arg0,
\t    (version >> 28) & 0xf, (version >> 16) & 0xfff, version & 0xffff,
\t    version == 0xffffffffu ? " (ALL ONES: the block may not be powered)" : "",
\t    rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_STATUS),
\t    (rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_STATUS) & WRAPPER_CPU_STATUS_WFI) != 0 ? " (WFI)" : "");
\treturn true;
}"""

HUNK_04_REPLACE = f"""/* F44_02_X8796_VENUS_RUN */
{MARKER_VPU5_RUN}
static bool
venus_run(void)
{{
\tuint32_t arg0 = 0, version;
\tuint32_t uc_base = g_table_iova;                /* == 0x25800000 (1 MiB-aligned, == CPU_CS_SCIACMDARG2) */
\tuint32_t uc_size = (uint32_t)g_shared_bytes;    /* == 0x300000 (3 MiB, exact Linux SHARED_QSIZE) */
\tbool bounds_ok = (uc_base == (uint32_t)VENUS_IOVA) &&
\t    (uc_size == VENUS_SHARED_BYTES) &&
\t    (g_sfr_iova > uc_base) &&
\t    ((uint64_t)g_sfr_iova + VENUS_SFR_BYTES <= (uint64_t)uc_base + uc_size);

\tsay("vayu-venus: 1: vpu5 bounds: %s uc=[%#x..%#x) (%#x), dsp_qtbl=%#x, dsp_uc=[%#x..%#x), "
\t    "sfr=%#x, pool=[%#x..%#x), memprot=%u(%s)\\n",
\t    bounds_ok ? "OK" : "MISMATCH",
\t    uc_base, uc_base + uc_size, uc_size,
\t    g_table_iova, uc_base, uc_base + uc_size,
\t    g_sfr_iova,
\t    g_pool_bytes != 0 ? g_pool_iova : 0u,
\t    g_pool_bytes != 0 ? g_pool_iova + (uint32_t)g_pool_bytes : 0u,
\t    g_memprot, g_memprot == 0u ? "off" : (g_memprot_ok ? "ok" : "unconfirmed"));
\t/* Fix #2 (vayu-r-oss clock_config_on_enable_vpu5): clear 0x2010 and 0x2000 after auth_and_reset() & before VIDC_CTRL_INIT. */
\tclock_config_on_enable_vpu5("before VIDC_CTRL_INIT");
\t/* Fix #3 (vayu-r-oss setup_dsp_uc_memmap_vpu5): program DSP QTBL/UC region regs alongside CPU UC regs. */
\tif (!put(venus_va + CPU_CS_BASE, "UC_REGION_ADDR", UC_REGION_ADDR, uc_base, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "UC_REGION_SIZE", UC_REGION_SIZE, uc_size, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG2", CPU_CS_SCIACMDARG2, g_table_iova, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "CPU_CS_SCIACMDARG1", CPU_CS_SCIACMDARG1, 1, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "SFR_ADDR", SFR_ADDR, g_sfr_iova, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "HFI_DSP_QTBL_ADDR", HFI_DSP_QTBL_ADDR, g_table_iova, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "HFI_DSP_UC_REGION_ADDR", HFI_DSP_UC_REGION_ADDR, uc_base, ~0u) ||
\t    !put(venus_va + CPU_CS_BASE, "HFI_DSP_UC_REGION_SIZE", HFI_DSP_UC_REGION_SIZE, uc_size, ~0u)) {{
\t\tsay("vayu-venus: 1: FAILED: the firmware's registers did not take what was written\\n");
\t\treturn false;
\t}}
\twr(venus_va + CPU_CS_BASE + CPU_CS_SCIACMDARG0, 0);
\t/* Fix #4 (vayu-r-oss interrupt_init_vpu5): clear ONLY A2HWD|A2HCPU (0x14) from 0x1f6 -> 0x1e2. */
\tinterrupt_init_vpu5();
\tsay("vayu-venus: 1: registers: UC %#x/%#x, DSP %#x/%#x/%#x, table %#x, SFR %#x (read back); VIDC_CTRL_INIT\\n",
\t    uc_base, uc_size, g_table_iova, uc_base, uc_size, g_table_iova, g_sfr_iova);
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
\t}}
\tversion = rd(venus_va + WRAPPER_BASE + WRAPPER_HW_VERSION);
\tsay("vayu-venus: 1: the firmware took VIDC_CTRL_INIT (arg0 %#x); wrapper version %u.%u.%u (%#x%s); "
\t    "cpu status %#x%s, cgc_dis %#x, clk_cfg %#x, intr_mask %#x\\n", arg0,
\t    (version >> 28) & 0xf, (version >> 16) & 0xfff, version & 0xffff, version,
\t    version == 0xffffffffu ? ", ALL ONES" : (version == VENUS_VPU5_HW_VERSION ? ", VPU5" : ""),
\t    rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_STATUS),
\t    (rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_STATUS) & WRAPPER_CPU_STATUS_WFI) != 0 ? " (WFI)" : "",
\t    rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_CGC_DIS),
\t    rd(venus_va + WRAPPER_BASE + WRAPPER_CPU_CLOCK_CONFIG),
\t    rd(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK));
\treturn true;
}}"""

# ---- Hunk 5: QCOM_SCM_MP_VIDEO_VAR = SCM_CALL(0x0c, 0x08) + post-auth_and_reset() ordering ---------

HUNK_05_ANCHOR = """/*
 * TrustZone's MEM_PROTECT_VIDEO_VAR: the ranges the video firmware may keep for content
 * protection, given once before it is authenticated (mainline venus firmware.c calls
 * qcom_scm_mem_protect_video_var() from venus_boot(), with the SoC's cp_* table).  The port
 * does not need it for a non-secure session, which is all M2/M3 opens, so it is behind
 * vayu_venus_memprot and its failure never stops the boot -- but the answer is logged, because
 * a secure session later would need it.
 *
 * Two namings of the same call are tried: the vendor BSP's SMC service (0x0c, the one this
 * kernel's MEM_PROT_ASSIGN uses, vayu_pas.c:1647-1660) and mainline's QCOM_SCM_SVC_MP 0x04 /
 * 0x0d.  Qualcomm SCM arginfo uses 4-bit count in bits [3:0] and 2-bit types per argument
 * starting at bit 4 (VAL = 0, RO = 1, RW = 2, BUFVAL = 3), so 4 plain VAL args encode as 4ull.
 */
/* F44_02_X8796_SCM_FOUR_VALUES */
#define SCM_FOUR_VALUES          4ull
#define SCM_MP_VIDEO_VAR_VENDOR  SCM_CALL(0x0c, 0x02)
#define SCM_MP_VIDEO_VAR_LINUX   SCM_CALL(0x04, 0x0d)

struct venus_memprot_range {
\tconst char *name;
\tuint32_t cp_start, cp_size, nonpixel_start, nonpixel_size;
};

/*
 * The SoC's table.  Mainline has no sm8150 entry; the two HFI 4xx parts that carry one -- sdm845
 * v2 (core.c:998-1001) and sc7180 (:1049-1052) -- both say 0x70800000, and the HFI 6xx sc7280
 * (:1173-1176) says 0x25800000.  Every one of them puts the *non-pixel* range at
 * 0x01000000+0x24800000, which ends exactly at the 0x25800000 this port maps the HFI block and
 * the buffer pool behind (VENUS_IOVA): the non-secure side of the map is the same everywhere,
 * only the protected size differs.  So 0x70800000 is asked first, sc7280's second.
 */
static const struct venus_memprot_range g_memprot_ranges[] = {
\t{ "0x70800000, the HFI 4xx tables (sdm845 v2, sc7180)", 0, 0x70800000, 0x01000000, 0x24800000 },
\t{ "0x25800000, the HFI 6xx sc7280's table", 0, 0x25800000, 0x01000000, 0x24800000 },
};

/* The one call with four values (vayu_scm_call() itself takes four; venus_scm()'s callers use three). */
static int32_t
venus_scm4(uint64_t convention, uint64_t command, uint64_t first, uint64_t second, uint64_t third,
    uint64_t fourth, uint64_t *answer)
{
\tuint64_t function = convention | SCM_SIP | command;

\treturn vayu_scm_call(function, SCM_FOUR_VALUES, first, second, third, fourth, answer);
}

static bool
venus_mem_protect(void)
{
\tstatic const struct {
\t\tuint64_t command;
\t\tconst char *name;
\t} commands[] = {
\t\t{ SCM_MP_VIDEO_VAR_VENDOR, "svc 0x0c cmd 0x02 (the vendor BSP's service, as MEM_PROT_ASSIGN)" },
\t\t{ SCM_MP_VIDEO_VAR_LINUX, "svc 0x04 cmd 0x0d (mainline qcom_scm's)" },
\t};
\tconst struct venus_memprot_range *range;

\tif (g_memprot == 0 || g_memprot > sizeof(g_memprot_ranges) / sizeof(g_memprot_ranges[0])) {
\t\treturn true;
\t}
\trange = &g_memprot_ranges[g_memprot - 1];
\tsay("vayu-venus: 1: TrustZone memprot: CP %#x+%#x, nonpixel %#x+%#x (%s)\\n", range->cp_start,
\t    range->cp_size, range->nonpixel_start, range->nonpixel_size, range->name);
\tfor (unsigned c = 0; c < sizeof(commands) / sizeof(commands[0]); c++) {
\t\tfor (unsigned attempt = 0; attempt < 2; attempt++) {
\t\t\tuint64_t convention = attempt == 0 ? g_scm_convention : 0;
\t\t\tuint64_t answer = ~0ull;
\t\t\tint32_t result = venus_scm4(convention, commands[c].command, range->cp_start,
\t\t\t    range->cp_size, range->nonpixel_start, range->nonpixel_size, &answer);

\t\t\tsay("vayu-venus: 1: TrustZone memprot, %s, %s: %d, answer %#llx\\n", commands[c].name,
\t\t\t    convention == SCM_64 ? "SMC64" : "SMC32", result, answer);
\t\t\tif (result == 0 && answer == 0) {
\t\t\t\treturn true;
\t\t\t}
\t\t\tif (result != -1) {     /* a real refusal: the other convention will not help */
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t}
\tsay("vayu-venus: 1: TrustZone did not take the memprot ranges; going on without them: a "
\t    "non-secure session (M2/M3) does not need them, a secure one would\\n");
\treturn false;
}

/*
 * The image is in place (vayu_pas_load()).  Ask TrustZone to authenticate and release it; if the
 * 64-bit convention answers "not available", try the 32-bit one, as vayu_pas.c does once.
 */
static bool
auth_and_reset(void)
{
\tuint64_t answer = ~0ull;
\tint32_t result;

\tfor (unsigned attempt = 0; attempt < 2; attempt++) {
\t\tuint64_t convention = attempt == 0 ? SCM_64 : 0;

\t\tresult = venus_scm(convention, SCM_PAS_AUTH_AND_RESET, 1, venus.pas_id, 0, 0, &answer);
\t\tsay("vayu-venus: 1: TrustZone AUTH_AND_RESET (image %u, %s): %d, answer %#llx\\n",
\t\t    venus.pas_id, convention == SCM_64 ? "SMC64" : "SMC32", result, answer);
\t\tif (result == 0 && answer == 0) {
\t\t\tg_scm_convention = convention;
\t\t\treturn true;
\t\t}
\t\tif (result != -1) {             /* a real refusal; the other convention will not help */
\t\t\tbreak;
\t\t}
\t}
\tsay("vayu-venus: 1: FAILED: TrustZone does not authenticate image %u\\n", venus.pas_id);
\treturn false;
}

static bool
firmware_up(void)
{
\tuint64_t answer = ~0ull;
\tint32_t result;

\tif (!vayu_pas_supported(&venus)) {
\t\tsay("vayu-venus: 1: FAILED: TrustZone does not answer IS_CALL_AVAILABLE either way\\n");
\t\treturn false;
\t}
\tif (!vayu_pas_load(&venus)) {
\t\tsay("vayu-venus: 1: FAILED: Venus's image is not loaded\\n");
\t\treturn false;
\t}
\t/* Before TrustZone authenticates it: the ranges it may keep (mainline venus_boot()'s order). */
\t(void)venus_mem_protect();
\tif (!auth_and_reset()) {
\t\treturn false;
\t}
\tg_firmware_up = true;
\t/* mainline venus_resume(): qcom_scm_set_remote_state(1, 0), its EINVAL ignored (firmware.c:61-67) */
\tresult = venus_scm(g_scm_convention, SCM_BOOT_SET_REMOTE_STATE, 2, 1, 0, 0, &answer);
\tsay("vayu-venus: 1: TrustZone SET_REMOTE_STATE(1): %d, answer %#llx%s\\n", result, answer,
\t    result == 0 ? "" : " (ignored, as mainline ignores -EINVAL)");
\treturn true;
}"""

HUNK_05_REPLACE = f"""/*
 * TrustZone's QCOM_SCM_MP_VIDEO_VAR (official Xiaomi vayu-r-oss SM8150 VPU5):
 *   QCOM_SCM_SVC_MP = 0x0c, QCOM_SCM_MP_VIDEO_VAR = 0x08 -> SCM_CALL(0x0c, 0x08).
 *   NOT (0x0c, 0x02) (RESTORE_SEC_CFG -> -5) and NOT (0x04, 0x0d) (-1).
 *   Qualcomm SCM arginfo encodes 4 plain VAL arguments as 4ull.
 *   MUST be called AFTER auth_and_reset() with (0, 0x25800000, 0x01000000, 0x24800000).
 */
/* F44_02_X8796_SCM_FOUR_VALUES */
{MARKER_VPU5_MEMPROT}
#define SCM_FOUR_VALUES          4ull
#define QCOM_SCM_SVC_MP          0x0cu
#define QCOM_SCM_MP_VIDEO_VAR    0x08u
#define SCM_MP_VIDEO_VAR         SCM_CALL(QCOM_SCM_SVC_MP, QCOM_SCM_MP_VIDEO_VAR)

struct venus_memprot_range {{
\tconst char *name;
\tuint32_t cp_start, cp_size, nonpixel_start, nonpixel_size;
}};

/*
 * Range 2 (default on vayu SM8150 VPU5): CP 0+0x25800000, nonpixel 0x01000000+0x24800000,
 * matching VENUS_IOVA = 0x25800000 with zero overlap. Range 1 is kept only as a legacy
 * diagnostic toggle (vayu_venus_memprot=1); 0 skips the call for A/B diagnosis.
 */
static const struct venus_memprot_range g_memprot_ranges[] = {{
\t{{ "0x70800000, legacy HFI 4xx (sdm845 v2, sc7180; overlaps 0x25800000!)", 0, 0x70800000, 0x01000000, 0x24800000 }},
\t{{ "0x25800000, SM8150 VPU5 (official Xiaomi vayu-r-oss)", 0, 0x25800000, 0x01000000, 0x24800000 }},
}};

/* The one call with four values (vayu_scm_call() itself takes four; venus_scm()'s callers use three). */
static int32_t
venus_scm4(uint64_t convention, uint64_t command, uint64_t first, uint64_t second, uint64_t third,
    uint64_t fourth, uint64_t *answer)
{{
\tuint64_t function = convention | SCM_SIP | command;

\treturn vayu_scm_call(function, SCM_FOUR_VALUES, first, second, third, fourth, answer);
}}

static bool
venus_mem_protect(void)
{{
\tconst struct venus_memprot_range *range;
\tuint64_t cp_end, nonpixel_end;

\tg_memprot_ok = false;
\tif (g_memprot == 0 || g_memprot > sizeof(g_memprot_ranges) / sizeof(g_memprot_ranges[0])) {{
\t\tsay("vayu-venus: 1: TrustZone memprot: skipped (vayu_venus_memprot=%u)\\n", g_memprot);
\t\treturn true;
\t}}
\trange = &g_memprot_ranges[g_memprot - 1];
\tcp_end = (uint64_t)range->cp_start + (uint64_t)range->cp_size;
\tnonpixel_end = (uint64_t)range->nonpixel_start + (uint64_t)range->nonpixel_size;
\tsay("vayu-venus: 1: TrustZone memprot bounds: CP [%#x..%#llx), nonpixel [%#x..%#llx), "
\t    "ns_iova=%#llx (%s)%s\\n",
\t    range->cp_start, (unsigned long long)cp_end,
\t    range->nonpixel_start, (unsigned long long)nonpixel_end,
\t    (unsigned long long)VENUS_IOVA, range->name,
\t    cp_end > VENUS_IOVA ? " [WARNING: CP OVERLAPS VENUS_IOVA]" : "");
\tfor (unsigned attempt = 0; attempt < 2; attempt++) {{
\t\tuint64_t convention = attempt == 0 ? g_scm_convention : 0;
\t\tuint64_t answer = ~0ull;
\t\tint32_t result = venus_scm4(convention, SCM_MP_VIDEO_VAR, range->cp_start,
\t\t    range->cp_size, range->nonpixel_start, range->nonpixel_size, &answer);

\t\tsay("vayu-venus: 1: TrustZone QCOM_SCM_MP_VIDEO_VAR (svc 0x0c cmd 0x08), %s: %d, answer %#llx\\n",
\t\t    convention == SCM_64 ? "SMC64" : "SMC32", result, answer);
\t\tif (result == 0 && answer == 0) {{
\t\t\tg_memprot_ok = true;
\t\t\treturn true;
\t\t}}
\t\tif (result != -1) {{     /* a real refusal: the other convention will not help */
\t\t\tbreak;
\t\t}}
\t}}
\tsay("vayu-venus: 1: TrustZone QCOM_SCM_MP_VIDEO_VAR did not take bounds; continuing for diagnostics\\n");
\treturn false;
}}

/*
 * The image is in place (vayu_pas_load()).  Ask TrustZone to authenticate and release it; if the
 * 64-bit convention answers "not available", try the 32-bit one, as vayu_pas.c does once.
 */
static bool
auth_and_reset(void)
{{
\tuint64_t answer = ~0ull;
\tint32_t result;

\tfor (unsigned attempt = 0; attempt < 2; attempt++) {{
\t\tuint64_t convention = attempt == 0 ? SCM_64 : 0;

\t\tresult = venus_scm(convention, SCM_PAS_AUTH_AND_RESET, 1, venus.pas_id, 0, 0, &answer);
\t\tsay("vayu-venus: 1: TrustZone AUTH_AND_RESET (image %u, %s): %d, answer %#llx\\n",
\t\t    venus.pas_id, convention == SCM_64 ? "SMC64" : "SMC32", result, answer);
\t\tif (result == 0 && answer == 0) {{
\t\t\tg_scm_convention = convention;
\t\t\treturn true;
\t\t}}
\t\tif (result != -1) {{             /* a real refusal; the other convention will not help */
\t\t\tbreak;
\t\t}}
\t}}
\tsay("vayu-venus: 1: FAILED: TrustZone does not authenticate image %u\\n", venus.pas_id);
\treturn false;
}}

static bool
firmware_up(void)
{{
\tuint64_t answer = ~0ull;
\tint32_t result;

\tg_memprot_ok = false;
\tif (!vayu_pas_supported(&venus)) {{
\t\tsay("vayu-venus: 1: FAILED: TrustZone does not answer IS_CALL_AVAILABLE either way\\n");
\t\treturn false;
\t}}
\tif (!vayu_pas_load(&venus)) {{
\t\tsay("vayu-venus: 1: FAILED: Venus's image is not loaded\\n");
\t\treturn false;
\t}}
\tif (!auth_and_reset()) {{
\t\treturn false;
\t}}
\tg_firmware_up = true;
\t/*
\t * Fix #1 (official Xiaomi vayu-r-oss SM8150 VPU5 ordering): QCOM_SCM_MP_VIDEO_VAR
\t * (0x0c, 0x08) MUST be called AFTER auth_and_reset() so TrustZone programs the video
\t * XPU bounds (0, 0x25800000, 0x01000000, 0x24800000) on the running subsystem.
\t */
\t(void)venus_mem_protect();
\t/* mainline venus_resume(): qcom_scm_set_remote_state(1, 0), its EINVAL ignored (firmware.c:61-67) */
\tresult = venus_scm(g_scm_convention, SCM_BOOT_SET_REMOTE_STATE, 2, 1, 0, 0, &answer);
\tsay("vayu-venus: 1: TrustZone SET_REMOTE_STATE(1): %d, answer %#llx%s\\n", result, answer,
\t    result == 0 ? "" : " (ignored, as mainline ignores -EINVAL)");
\treturn true;
}}"""

# ---- Hunk 6: Mask all wrapper interrupts to 0x1f6 (NOT 0) on venus_down() and vayu_venus_quiesce() --

HUNK_06_ANCHOR = """static void
venus_down(void)
{
\tif (g_power_up && venus_va != 0) {
\t\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, 0);
\t\thfi_irq_ack();
\t}
\tfirmware_down();
\tsmmu_down();
\tqueues_free();
\tpool_free();
\t/* F44_02_X8796_MODE4_QUIESCE */
\tif (g_power_started) {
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
\t}"""

HUNK_06_REPLACE = f"""{MARKER_VPU5_DOWN_MASK}
static void
venus_down(void)
{{
\tif (g_power_up && venus_va != 0) {{
\t\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, VENUS_VPU5_INTR_MASK_RESET);
\t\thfi_irq_ack();
\t}}
\tfirmware_down();
\tsmmu_down();
\tqueues_free();
\tpool_free();
\t/* F44_02_X8796_MODE4_QUIESCE */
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
\t\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, VENUS_VPU5_INTR_MASK_RESET);
\t\twr(venus_va + CPU_CS_BASE + CPU_CS_A2HSOFTINTCLR, 1);
\t\twr(venus_va + WRAPPER_BASE + WRAPPER_INTR_CLEAR, VENUS_INTR_ALL);
\t}}"""

# ---- Hunk 7: vayu_venus_init() boot-arg parsing (g_intr_mask_override + g_memprot=2 default clamp) --

HUNK_07_ANCHOR = """\tPE_parse_boot_argn("vayu_venus_imask", &g_intr_mask, sizeof(g_intr_mask));
\tPE_parse_boot_argn("vayu_venus_wcomb", &g_wcomb, sizeof(g_wcomb));
\tPE_parse_boot_argn("vayu_venus_memprot", &g_memprot, sizeof(g_memprot));
\tif (g_memprot > 2) {
\t\tsay("vayu-venus: vayu_venus_memprot=%u is not 0/1/2; 0 (no call) is used\\n", g_memprot);
\t\tg_memprot = 0;
\t}"""

HUNK_07_REPLACE = f"""\t{MARKER_VPU5_INIT}
\tg_intr_mask_override = PE_parse_boot_argn("vayu_venus_imask", &g_intr_mask, sizeof(g_intr_mask));
\tPE_parse_boot_argn("vayu_venus_wcomb", &g_wcomb, sizeof(g_wcomb));
\tPE_parse_boot_argn("vayu_venus_memprot", &g_memprot, sizeof(g_memprot));
\tif (g_memprot > 2) {{
\t\tsay("vayu-venus: vayu_venus_memprot=%u is not 0/1/2; 2 (SM8150 VPU5 0x25800000) is used\\n", g_memprot);
\t\tg_memprot = 2u;
\t}}"""

HUNK_07B_ANCHOR = """\tsay("vayu-venus: vayu_venus=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x bcm=%u "
\t    "pwr=%u voted=%u imask=%#x wcomb=%u memprot=%u regs=%u\\n",
\t    g_level, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug, g_bcm,
\t    g_pwr, g_voted, g_intr_mask, g_wcomb, g_memprot, g_regs);"""

HUNK_07B_REPLACE = """\tsay("vayu-venus: vayu_venus=%u wait=%u secs=%u rails=%u level=%u rate=%u xo=%u gdsc=%#x debug=%#x bcm=%u "
\t    "pwr=%u voted=%u imask=%#x%s wcomb=%u memprot=%u regs=%u\\n",
\t    g_level, g_wait_ms, g_secs, g_rails, g_rail_level, g_rate_mhz, g_xo, g_gdsc_mask, g_debug, g_bcm,
\t    g_pwr, g_voted, g_intr_mask, g_intr_mask_override ? "(override)" : "(vpu5)",
\t    g_wcomb, g_memprot, g_regs);"""


F45_03_HUNKS: List[Hunk] = [
    Hunk("01_vpu5_regs_and_intr_defs", MARKER_VPU5_REGS, HUNK_01_ANCHOR, HUNK_01_REPLACE),
    Hunk("02_vpu5_boot_vars", MARKER_VPU5_STATE, HUNK_02_ANCHOR, HUNK_02_REPLACE),
    Hunk("03_vpu5_clk_cfg_intr_dump_resets", MARKER_VPU5_CLK_DUMP, HUNK_03_ANCHOR, HUNK_03_REPLACE),
    Hunk("04_vpu5_venus_run", MARKER_VPU5_RUN, HUNK_04_ANCHOR, HUNK_04_REPLACE),
    Hunk("05_vpu5_scm_memprot_ordering", MARKER_VPU5_MEMPROT, HUNK_05_ANCHOR, HUNK_05_REPLACE),
    Hunk("06_vpu5_down_and_quiesce_mask", MARKER_VPU5_DOWN_MASK, HUNK_06_ANCHOR, HUNK_06_REPLACE),
    Hunk("07_vpu5_init_args", MARKER_VPU5_INIT, HUNK_07_ANCHOR, HUNK_07_REPLACE),
    Hunk("07b_vpu5_init_log", "g_intr_mask_override ? \"(override)\" : \"(vpu5)\"", HUNK_07B_ANCHOR, HUNK_07B_REPLACE),
]


# ============================================================================
# Post-Patch Invariants (Verifies F44-02 + ALL 4 F45-03 VPU5 Fixes)
# ============================================================================

def verify_f45_03_invariants(src: str, label: str) -> None:
    check_c_balance(src, label)
    for m in ALL_F45_03_MARKERS:
        if m not in src:
            raise RuntimeError(f"{label}: missing F45-03 marker {m}")

    # Strictly forbidden legacy bugs (both F44-02 and pre-VPU5)
    forbidden = [
        ("SCM_CALL(0x0c, 0x02)", "broken RESTORE_SEC_CFG SCM_CALL(0x0c, 0x02) still present"),
        ("SCM_CALL(0x04, 0x0d)", "broken mainline SCM_CALL(0x04, 0x0d) still present"),
        ("SCM_MP_VIDEO_VAR_VENDOR", "legacy SCM_MP_VIDEO_VAR_VENDOR macro still present"),
        ("SCM_MP_VIDEO_VAR_LINUX", "legacy SCM_MP_VIDEO_VAR_LINUX macro still present"),
        ("#define VENUS_INTR_MASK_BOOT    0x8u", "broken VENUS_INTR_MASK_BOOT=0x8u still present"),
        ("wr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, 0);", "broken WRAPPER_INTR_MASK<-0 still present"),
        ("wr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, g_intr_mask);", "raw WRAPPER_INTR_MASK<-g_intr_mask still present"),
        ("0x11114ull", "broken SCM_FOUR_VALUES=0x11114ull still present"),
        ("0x2600000", "legacy 38 MiB VENUS_SHARED_BYTES=0x2600000 still present"),
        ("0x96e00000", "forbidden PIL address 0x96e00000 present"),
    ]
    for tok, msg in forbidden:
        if tok in src:
            raise RuntimeError(f"{label}: {msg}")

    # Strictly required F45-03 + F44-02 invariants
    required = [
        # Opt-in guard untouched
        'if (!PE_parse_boot_argn("vayu_venus", &g_level, sizeof(g_level)) || g_level == 0)',
        # PIL region intact
        ".pas_id = 9",
        ".memory = 0x97600000, .memory_size = 0x500000",
        # Fix #1: QCOM_SCM_MP_VIDEO_VAR = (0x0c, 0x08) + SCM_FOUR_VALUES = 4ull + SM8150 range default
        "#define SCM_FOUR_VALUES          4ull",
        "#define QCOM_SCM_SVC_MP          0x0cu",
        "#define QCOM_SCM_MP_VIDEO_VAR    0x08u",
        "#define SCM_MP_VIDEO_VAR         SCM_CALL(QCOM_SCM_SVC_MP, QCOM_SCM_MP_VIDEO_VAR)",
        "static uint32_t g_memprot = 2u;",
        "0, 0x25800000, 0x01000000, 0x24800000",
        # Fix #2: clock_config_on_enable_vpu5() (0x2010 & 0x2000)
        "#define WRAPPER_CPU_CLOCK_CONFIG 0x2000",
        "#define WRAPPER_CPU_CGC_DIS     0x2010",
        "wr(venus_va + WRAPPER_BASE + WRAPPER_CPU_CGC_DIS, 0u);",
        "wr(venus_va + WRAPPER_BASE + WRAPPER_CPU_CLOCK_CONFIG, 0u);",
        'clock_config_on_enable_vpu5("after resets");',
        'clock_config_on_enable_vpu5("before VIDC_CTRL_INIT");',
        # Fix #3: setup_dsp_uc_memmap_vpu5() (0x34, 0x38, 0x3c)
        "#define HFI_DSP_QTBL_ADDR       0x34",
        "#define HFI_DSP_UC_REGION_ADDR  0x38",
        "#define HFI_DSP_UC_REGION_SIZE  0x3c",
        '!put(venus_va + CPU_CS_BASE, "HFI_DSP_QTBL_ADDR", HFI_DSP_QTBL_ADDR, g_table_iova, ~0u)',
        '!put(venus_va + CPU_CS_BASE, "HFI_DSP_UC_REGION_ADDR", HFI_DSP_UC_REGION_ADDR, uc_base, ~0u)',
        '!put(venus_va + CPU_CS_BASE, "HFI_DSP_UC_REGION_SIZE", HFI_DSP_UC_REGION_SIZE, uc_size, ~0u)',
        # Fix #4: interrupt_init_vpu5() (0x1f6 & ~0x14 -> 0x1e2)
        "#define VENUS_VPU5_INTR_MASK_RESET 0x1f6u",
        "#define VENUS_VPU5_INTR_UNMASK  (VENUS_VPU5_INTR_A2HWD | VENUS_VPU5_INTR_A2HCPU)",
        "#define VENUS_INTR_MASK_BOOT    (VENUS_VPU5_INTR_MASK_RESET & ~VENUS_VPU5_INTR_UNMASK)",
        "interrupt_init_vpu5();",
        "wr(venus_va + WRAPPER_BASE + WRAPPER_INTR_MASK, VENUS_VPU5_INTR_MASK_RESET);",
        # Diagnostics: bounds & clk_cfg
        "vpu5 bounds:",
        "vpu5 clk_cfg",
        "clk_cfg %#x",
        "dsp/bounds:",
    ]
    for tok in required:
        if tok not in src:
            raise RuntimeError(f"{label}: missing required invariant {tok!r}")

    # Ordering check 1: Inside firmware_up(), venus_mem_protect() MUST come AFTER auth_and_reset()!
    fw_pos = src.find("static bool\nfirmware_up(void)")
    if fw_pos < 0:
        raise RuntimeError(f"{label}: firmware_up() not found")
    fw_body = src[fw_pos : fw_pos + 1400]
    auth_pos = fw_body.find("if (!auth_and_reset())")
    mp_pos = fw_body.find("(void)venus_mem_protect();")
    if auth_pos < 0 or mp_pos < 0 or mp_pos <= auth_pos:
        raise RuntimeError(
            f"{label}: venus_mem_protect() MUST be called AFTER auth_and_reset() in firmware_up()"
        )

    # Ordering check 2: Inside venus_run(), clock_config_on_enable_vpu5(), DSP memmap, and
    # interrupt_init_vpu5() MUST ALL precede VIDC_CTRL_INIT!
    run_pos = src.find("static bool\nvenus_run(void)")
    if run_pos < 0:
        raise RuntimeError(f"{label}: venus_run() not found")
    run_body = src[run_pos : run_pos + 3600]
    clk_pos = run_body.find('clock_config_on_enable_vpu5("before VIDC_CTRL_INIT")')
    dsp_pos = run_body.find("HFI_DSP_UC_REGION_SIZE")
    intr_pos = run_body.find("interrupt_init_vpu5();")
    ctrl_pos = run_body.find("wr(venus_va + CPU_CS_BASE + VIDC_CTRL_INIT, 1);")
    if min(clk_pos, dsp_pos, intr_pos, ctrl_pos) < 0:
        raise RuntimeError(f"{label}: missing VPU5 sequence call inside venus_run()")
    if not (clk_pos < dsp_pos < intr_pos < ctrl_pos):
        raise RuntimeError(
            f"{label}: venus_run() ordering invalid (clk={clk_pos}, dsp={dsp_pos}, intr={intr_pos}, ctrl={ctrl_pos})"
        )
    if run_body.count("show_sfr();") < 2:
        raise RuntimeError(f"{label}: venus_run() must keep show_sfr() on both timeout and error paths")


# ============================================================================
# Optional F44-02 Prerequisite Staging (for pre-F44-02 local trees like rb-k33)
# ============================================================================

def load_f44_02_module(explicit_path: Optional[Path] = None):
    candidates: List[Path] = []
    if explicit_path is not None:
        candidates.append(explicit_path)
    here = Path(__file__).resolve().parent
    candidates.append(here.parent.parent / "f44-work" / "f44_02_venus_xnu8796" / "apply_f44_02_venus_xnu8796.py")
    candidates.append(Path("/home/vlad/brawl2/f44-work/f44_02_venus_xnu8796/apply_f44_02_venus_xnu8796.py"))
    for cand in candidates:
        if cand.is_file():
            spec = importlib.util.spec_from_file_location("apply_f44_02_venus_xnu8796", str(cand))
            if spec and spec.loader:
                mod = importlib.util.module_from_spec(spec)
                sys.modules[spec.name] = mod
                spec.loader.exec_module(mod)
                return mod, cand
    return None, None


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


def process_venus_c(
    path: Path,
    mode: str,
    show_diff: bool = False,
    require_f44_02: bool = False,
    f44_02_path: Optional[Path] = None,
) -> Tuple[str, int]:
    src = path.read_text(encoding="utf-8")
    working = src
    staged_f44 = False
    f44_applied: List[str] = []

    if F44_02_PREREQ_MARKER not in working:
        if require_f44_02:
            raise RuntimeError(
                f"{path}: missing F44-02 prerequisite ({F44_02_PREREQ_MARKER}); "
                "apply F44-02 first or omit --require-f44-02 to auto-stage it."
            )
        f44_mod, f44_file = load_f44_02_module(f44_02_path)
        if f44_mod is None:
            raise RuntimeError(
                f"{path}: pre-F44-02 vayu_venus.c detected, but apply_f44_02_venus_xnu8796.py "
                "was not found to stage the F44-02 prerequisite."
            )
        working, f44_applied, _ = f44_mod.apply_hunks_in_memory(
            working, f44_mod.VENUS_C_HUNKS, f"{path} [F44-02 prereq from {f44_file.name}]"
        )
        f44_mod.verify_venus_c_invariants(working, f"{path} [after F44-02 prereq]")
        staged_f44 = True

    dst, applied, skipped = apply_hunks_in_memory(working, F45_03_HUNKS, str(path))

    if mode == "check":
        if not staged_f44 and not applied and len(skipped) == len(F45_03_HUNKS):
            verify_f45_03_invariants(src, str(path))
            return "ALREADY_APPLIED", 0
        if applied and not skipped:
            verify_f45_03_invariants(dst, str(path))
            prefix = f"F44-02({len(f44_applied)})+" if staged_f44 else ""
            return f"WOULD_PATCH ({prefix}F45-03:{len(applied)} hunks)", 2
        raise RuntimeError(
            f"{path}: partial F45-03 patch state (applied={applied}, skipped={skipped})"
        )

    verify_f45_03_invariants(dst, str(path))
    if not staged_f44 and not applied:
        return "ALREADY_APPLIED", 0

    prefix = f"F44-02:{len(f44_applied)} + " if staged_f44 else ""
    if mode == "dry-run":
        if show_diff:
            diff = difflib.unified_diff(
                src.splitlines(keepends=True),
                dst.splitlines(keepends=True),
                fromfile=f"a/{path.name}",
                tofile=f"b/{path.name}",
            )
            sys.stdout.writelines(diff)
        return f"DRY_RUN_OK ({prefix}F45-03:{len(applied)} hunks)", 0

    if mode == "apply":
        atomic_write(path, dst)
        return f"PATCHED ({prefix}F45-03:{len(applied)} hunks)", 0

    raise ValueError(f"Unknown mode: {mode}")


def process_pwr_h_if_needed(
    path: Path,
    mode: str,
    show_diff: bool = False,
    f44_02_path: Optional[Path] = None,
) -> Tuple[str, int]:
    src = path.read_text(encoding="utf-8")
    if "/* F44_02_VENUS_XNU8796_PWR_MODE4 */" in src:
        check_c_balance(src, str(path))
        return "ALREADY_F44_02 (no F45-03 changes needed)", 0
    f44_mod, _ = load_f44_02_module(f44_02_path)
    if f44_mod is None:
        raise RuntimeError(
            f"{path}: pre-F44-02 vayu_venus_pwr.h detected, but apply_f44_02_venus_xnu8796.py was not found."
        )
    return f44_mod.process_file(
        path, f44_mod.PWR_H_HUNKS, f44_mod.verify_pwr_h_invariants, mode, show_diff
    )


def run_self_test(
    venus_c: Path,
    venus_pwr_h: Optional[Path],
    require_f44_02: bool = False,
    f44_02_path: Optional[Path] = None,
) -> int:
    with tempfile.TemporaryDirectory(prefix="f45_03_selftest_") as td:
        tmp_c = Path(td) / "vayu_venus.c"
        shutil.copy2(venus_c, tmp_c)
        tmp_h: Optional[Path] = None
        if venus_pwr_h is not None and venus_pwr_h.is_file():
            tmp_h = Path(td) / "vayu_venus_pwr.h"
            shutil.copy2(venus_pwr_h, tmp_h)

        # 1. Pre-check
        st_c0, _ = process_venus_c(tmp_c, "check", False, require_f44_02, f44_02_path)
        st_h0 = "n/a"
        if tmp_h is not None:
            st_h0, _ = process_pwr_h_if_needed(tmp_h, "check", False, f44_02_path)
        print(f"[self-test] pre-check:  venus.c={st_c0}, pwr.h={st_h0}")

        # 2. Pass 1 apply
        st_c1, _ = process_venus_c(tmp_c, "apply", False, require_f44_02, f44_02_path)
        st_h1 = "n/a"
        if tmp_h is not None:
            st_h1, _ = process_pwr_h_if_needed(tmp_h, "apply", False, f44_02_path)
        pass1_c = tmp_c.read_bytes()
        pass1_h = tmp_h.read_bytes() if tmp_h is not None else b""
        print(f"[self-test] pass 1:     venus.c={st_c1}, pwr.h={st_h1}")

        # 3. Pass 2 idempotency (strictly with require_f44_02=True now!)
        st_c2, _ = process_venus_c(tmp_c, "apply", False, True, f44_02_path)
        pass2_c = tmp_c.read_bytes()
        if st_c2 != "ALREADY_APPLIED":
            raise RuntimeError(f"self-test: pass 2 venus.c not idempotent ({st_c2})")
        if pass1_c != pass2_c:
            raise RuntimeError("self-test: pass 2 venus.c bytes differ from pass 1")
        if tmp_h is not None:
            st_h2, _ = process_pwr_h_if_needed(tmp_h, "apply", False, f44_02_path)
            if tmp_h.read_bytes() != pass1_h:
                raise RuntimeError("self-test: pass 2 pwr.h bytes differ from pass 1")
            print(f"[self-test] pass 2:     venus.c={st_c2}, pwr.h={st_h2} (byte-identical)")
        else:
            print(f"[self-test] pass 2:     venus.c={st_c2} (byte-identical)")

        # 4. Post-check
        st_c3, rc_c3 = process_venus_c(tmp_c, "check", False, True, f44_02_path)
        if rc_c3 != 0 or st_c3 != "ALREADY_APPLIED":
            raise RuntimeError(f"self-test: post-check failed (rc={rc_c3}, st={st_c3})")
        print(f"[self-test] post-check: venus.c={st_c3}")
        print(
            f"SELF-TEST PASS: {len(F45_03_HUNKS)} F45-03 VPU5 hunks applied cleanly, "
            "C delimiters balanced, all VPU5 + F44-02 invariants verified, 2nd pass byte-identical."
        )
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(
        description="F45-03 SM8150 VPU5 Venus Backport Patcher for XNU-8796 (iOS 16.5 & macOS 13.4)"
    )
    ap.add_argument("--tree", type=Path, help="Path to XNU-8796 tree (contains bsd/dev/vayu_venus.c)")
    ap.add_argument("--venus-c", type=Path, help="Path to bsd/dev/vayu_venus.c")
    ap.add_argument("--venus-pwr-h", type=Path, help="Optional path to bsd/sys/vayu_venus_pwr.h")
    ap.add_argument(
        "--require-f44-02",
        action="store_true",
        help="Fail instead of auto-staging F44-02 if vayu_venus.c is pre-F44-02",
    )
    ap.add_argument(
        "--f44-02-patcher",
        type=Path,
        default=None,
        help="Optional explicit path to apply_f44_02_venus_xnu8796.py for pre-F44-02 trees",
    )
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
        if venus_pwr_h is None and (args.tree / "bsd/sys/vayu_venus_pwr.h").is_file():
            venus_pwr_h = args.tree / "bsd/sys/vayu_venus_pwr.h"

    if venus_c is None:
        ap.error("Specify --tree or --venus-c")

    if args.self_test:
        return run_self_test(venus_c, venus_pwr_h, args.require_f44_02, args.f44_02_patcher)

    mode = "dry-run"
    if args.check:
        mode = "check"
    elif args.apply:
        mode = "apply"

    rc = 0
    if venus_pwr_h is not None:
        st_h, r_h = process_pwr_h_if_needed(venus_pwr_h, mode, args.diff, args.f44_02_patcher)
        print(f"{venus_pwr_h}: {st_h}")
        rc = max(rc, r_h)
    st_c, r_c = process_venus_c(
        venus_c, mode, args.diff, args.require_f44_02, args.f44_02_patcher
    )
    print(f"{venus_c}: {st_c}")
    rc = max(rc, r_c)
    return rc


if __name__ == "__main__":
    sys.exit(main())

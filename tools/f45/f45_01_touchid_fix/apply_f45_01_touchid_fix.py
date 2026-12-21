#!/usr/bin/env python3
"""
apply_f45_01_touchid_fix.py -- Idempotent, brace-checked patcher for Round F45-01:
  Root-cause fix for the Goodix GF3626 Touch ID "phantom wrong-finger on air +
  unresponsive enrolled finger" bug on POCO X3 Pro (vayu, SM8150) across BOTH
  iOS 16.5 (XNU-8796) and iOS 27 (XNU-12377).

All new runtime behaviors are strictly opt-in behind `vayu_fp_f45=1` / `vayu_f45=1`
(default 0 -> preserves exact existing behavior; explicit `<flag>=0` always wins).

Targets supported (pass any combination):
  iOS 16.5 kernel:
    --i16-vayu-fp-ta-h   bsd/sys/vayu_fp_ta.h   (declares vayu_fp_ta_gf_recal_fdt)
    --i16-vayu-fp-ta     bsd/dev/vayu_fp_ta.c   (copies vayu_fp_f45_logic.h; 32 GPFILE slots;
                                                 all-0x00/0xFF SFS validation; late-mount
                                                 SET_ACTIVE_GROUP reload; fixes GF_CMD_IRQ
                                                 best_fid=0 overwrite & ta_rc_err poisoning
                                                 & 0xffffffff DMA garbage; adds FDT recal)
    --i16-vayu-fp        bsd/dev/vayu_fp.c      (all-0x00/0xFF chip_id & SPI garbage rejection;
                                                 replaces perpetual allow_high=true with
                                                 vayu_fp_f45_irq_sm rising-edge debounce +
                                                 stuck-HIGH detector + mandatory finger-lift +
                                                 clean-air FDT drift storm recalibration)
  Shared ObjC userland (iOS 16.5 + iOS 27 F43-07 port):
    --vayu-biod          ul/userland/src/vayu_biod.c
                                                (copies vayu_fp_f45_logic.h; NEVER rewrites
                                                 transient/fatal/quality errors to -ENOENT;
                                                 validates fid != 0xffffffff; arms gBioSleepFix
                                                 under f45/f43/bio_f41/bio27/f38 with =0 override)
  iOS 27 kernel & legacy pure-C userland:
    --i27-vayu-fp        i27 bsd/dev/vayu_fp.c  (copies vayu_fp_f45_logic.h; adds vayu_fp_tz_only=1;
                                                 rejects all-0x00/0xFF SPI reads in fp_read_sensor;
                                                 2-sample rising-edge debounce in fp_irq_thread;
                                                 'P'-group VAYU_FP_IOC_BIO_* honest ENOTCONN bridge)
    --i27-vayu-biod-c    i27 legacy pure-C ul/userland/src/vayu_biod.c
                                                (stops instant phantom matchResult:0/ENOENT on air)

Modes:
  --dry-run   Validate anchors, 2-pass idempotency, and brace balance in memory; zero disk writes.
  --check     Exit 0 iff every specified target carries all F45-01 markers and passes brace checks.
  --apply     Apply atomically (idempotent: Pass 2 makes 0 edits).
"""

from __future__ import annotations

import argparse
import os
import sys
import tempfile
from pathlib import Path
from typing import Iterable, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
LOGIC_HEADER_SRC = SCRIPT_DIR / "vayu_fp_f45_logic.h"


def check_brace_balance(text: str, label: str) -> None:
    """Lexical C/ObjC brace/paren/bracket checker (ignores comments, strings, char literals)."""
    depth_brace = 0
    depth_paren = 0
    depth_brack = 0
    i = 0
    n = len(text)
    line = 1
    in_line_comment = False
    in_block_comment = False
    in_str = False
    in_char = False

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if in_line_comment:
            if ch == "\n":
                in_line_comment = False
                line += 1
            i += 1
            continue
        if in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                i += 2
                continue
            if ch == "\n":
                line += 1
            i += 1
            continue
        if in_str:
            if ch == "\\" and i + 1 < n:
                if nxt == "\n":
                    line += 1
                i += 2
                continue
            if ch == '"':
                in_str = False
            elif ch == "\n":
                line += 1
            i += 1
            continue
        if in_char:
            if ch == "\\" and i + 1 < n:
                if nxt == "\n":
                    line += 1
                i += 2
                continue
            if ch == "'":
                in_char = False
            elif ch == "\n":
                line += 1
            i += 1
            continue

        if ch == "/" and nxt == "/":
            in_line_comment = True
            i += 2
            continue
        if ch == "/" and nxt == "*":
            in_block_comment = True
            i += 2
            continue
        if ch == '"':
            in_str = True
            i += 1
            continue
        if ch == "'":
            in_char = True
            i += 1
            continue

        if ch == "\n":
            line += 1
        elif ch == "{":
            depth_brace += 1
        elif ch == "}":
            depth_brace -= 1
            if depth_brace < 0:
                raise RuntimeError(f"{label}:{line}: unmatched '}}'")
        elif ch == "(":
            depth_paren += 1
        elif ch == ")":
            depth_paren -= 1
            if depth_paren < 0:
                raise RuntimeError(f"{label}:{line}: unmatched ')'")
        elif ch == "[":
            depth_brack += 1
        elif ch == "]":
            depth_brack -= 1
            if depth_brack < 0:
                raise RuntimeError(f"{label}:{line}: unmatched ']'")
        i += 1

    if in_block_comment or in_str or in_char:
        raise RuntimeError(
            f"{label}: unterminated literal/comment "
            f"(block={in_block_comment}, str={in_str}, char={in_char})"
        )
    if depth_brace != 0 or depth_paren != 0 or depth_brack != 0:
        raise RuntimeError(
            f"{label}: unbalanced delimiters "
            f"(braces={depth_brace}, parens={depth_paren}, brackets={depth_brack})"
        )


def apply_replace_any(
    text: str, marker: str, variants: Iterable[Tuple[str, str]], label: str
) -> Tuple[str, int]:
    """Idempotent single-anchor replacement supporting multiple known base revisions."""
    if marker in text:
        return text, 0
    for old, new in variants:
        cnt = text.count(old)
        if cnt == 1:
            return text.replace(old, new, 1), 1
        if cnt > 1:
            raise RuntimeError(f"[{label}] anchor matched {cnt} times (expected unique match)")
    raise RuntimeError(f"[{label}] no anchor variant matched (and marker {marker!r} absent)")


# =============================================================================
# 1. iOS 16.5 bsd/sys/vayu_fp_ta.h
# =============================================================================

I16_TA_H_MARKERS = (
    "/* F45-01: clean-air FDT recalibration helper */",
)


def patch_i16_vayu_fp_ta_h(text: str) -> Tuple[str, int]:
    edits = 0
    text, c = apply_replace_any(
        text,
        I16_TA_H_MARKERS[0],
        [(
            "int vayu_fp_ta_gf_remove(uint32_t group_id, uint32_t finger_id, int32_t *ta_rc_out);\n",
            "int vayu_fp_ta_gf_remove(uint32_t group_id, uint32_t finger_id, int32_t *ta_rc_out);\n"
            "/* F45-01: clean-air FDT recalibration helper */\n"
            "int vayu_fp_ta_gf_recal_fdt(int32_t *ta_rc_out);\n",
        )],
        "vayu_fp_ta.h FDT recal decl",
    )
    edits += c
    check_brace_balance(text, "vayu_fp_ta.h")
    return text, edits


# =============================================================================
# 2. iOS 16.5 bsd/dev/vayu_fp_ta.c
# =============================================================================

I16_TA_C_MARKERS = (
    "/* F45-01: hardware-accurate Touch ID logic */",
    "/* F45-01: expanded GPFILE slots (5 fingers + cal/OTP/FDT/nav/group) */",
    "/* F45-01: reject all-0x00/0xFF corrupted SFS calibration blobs */",
    "/* F45-01: track manifest preload count + late-mount active-group reload */",
    "/* F45-01: GF_CMD_IRQ accumulator fixes best_fid=0 freeze, ta_rc_err poison & 0xffffffff garbage */",
    "/* F45-01: invalidate stale gf_fdt_base.so and recalibrate FDT on clean air */",
)


def patch_i16_vayu_fp_ta_c(text: str) -> Tuple[str, int]:
    edits = 0

    # 2a. Include <sys/vayu_fp_f45_logic.h>
    text, c = apply_replace_any(
        text,
        I16_TA_C_MARKERS[0],
        [
            (
                "#include <sys/vayu_fp_ta.h>\n"
                "#include <sys/vayu_fp_f43_logic.h> /* F43-11: shared TA default resolver */\n",
                "#include <sys/vayu_fp_ta.h>\n"
                "#include <sys/vayu_fp_f43_logic.h> /* F43-11: shared TA default resolver */\n"
                "#include <sys/vayu_fp_f45_logic.h> /* F45-01: hardware-accurate Touch ID logic */\n",
            ),
            (
                "#include <sys/vayu_fp_ta.h>\n"
                "#include <sys/vayu_scm.h>\n",
                "#include <sys/vayu_fp_ta.h>\n"
                "#include <sys/vayu_fp_f45_logic.h> /* F45-01: hardware-accurate Touch ID logic */\n"
                "#include <sys/vayu_scm.h>\n",
            ),
        ],
        "vayu_fp_ta.c include",
    )
    edits += c

    # 2b. Expand TA_GPFILE_MAX_FILES 16 -> 32 + track late-mount reload state
    text, c = apply_replace_any(
        text,
        I16_TA_C_MARKERS[1],
        [(
            "#define TA_GPFILE_MAX_FILES     16u\n",
            "/* F45-01: expanded GPFILE slots (5 fingers + cal/OTP/FDT/nav/group) */\n"
            "#define TA_GPFILE_MAX_FILES     32u\n",
        )],
        "vayu_fp_ta.c TA_GPFILE_MAX_FILES",
    )
    edits += c

    # 2c. Reject all-0x00 / all-0xFF corrupted SFS blobs on preload
    text, c = apply_replace_any(
        text,
        I16_TA_C_MARKERS[2],
        [(
            "\tif (err != 0 || resid != 0) {\n"
            "\t\tkfree_data(buf, sz);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tstruct ta_gpfile_slot *s = ta_gpfile_alloc_slot(name);\n",
            "\tif (err != 0 || resid != 0) {\n"
            "\t\tkfree_data(buf, sz);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\t/* F45-01: reject all-0x00/0xFF corrupted SFS calibration blobs */\n"
            "\tif (!vayu_fp_f45_sfs_blob_valid(buf, sz, 4u)) {\n"
            "\t\tnote(\"gpfile: ignoring corrupted all-0x00/0xFF SFS blob %s (%u B)\\n\", full, sz);\n"
            "\t\tkfree_data(buf, sz);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tstruct ta_gpfile_slot *s = ta_gpfile_alloc_slot(name);\n",
        )],
        "vayu_fp_ta.c SFS blob validation",
    )
    edits += c

    # 2d. Track late-mount preload and trigger GF_CMD_SET_ACTIVE_GROUP(0) reload
    text, c = apply_replace_any(
        text,
        I16_TA_C_MARKERS[3],
        [(
            "static bool      ta_gpfile_preloaded = false;\n"
            "static uint32_t  ta_gpfile_req_count = 0;\n",
            "static bool      ta_gpfile_preloaded = false;\n"
            "static uint32_t  ta_gpfile_req_count = 0;\n"
            "/* F45-01: track manifest preload count + late-mount active-group reload */\n"
            "static uint32_t  ta_gpfile_preloaded_files = 0;\n"
            "static bool      ta_gf_bringup_done = false;\n"
            "static bool      ta_gf_group_reloaded = false;\n"
            "static bool      ta_gf_group_reloading = false;\n",
        )],
        "vayu_fp_ta.c late-mount tracking vars",
    )
    edits += c

    # Increment ta_gpfile_preloaded_files when preload succeeds, and reload group in vayu_fp_ta_gf_cmd
    text, c = apply_replace_any(
        text,
        "ta_gpfile_preloaded_files++;",
        [(
            "\ts->deleted = false;\n"
            "\tnote(\"gpfile: preloaded %s (%u B)\\n\", full, sz);\n",
            "\ts->deleted = false;\n"
            "\tta_gpfile_preloaded_files++;\n"
            "\tnote(\"gpfile: preloaded %s (%u B)\\n\", full, sz);\n",
        )],
        "vayu_fp_ta.c count preloaded files",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        "vayu_fp_f45_need_group_reload(",
        [(
            "\tif (ta_gpfile_registered && !ta_gpfile_preloaded && rootvnode != NULLVP) {\n"
            "\t\tta_gpfile_preload_manifest();\n"
            "\t}\n",
            "\tif (ta_gpfile_registered && !ta_gpfile_preloaded && rootvnode != NULLVP) {\n"
            "\t\tuint32_t before = ta_gpfile_preloaded_files;\n"
            "\t\tta_gpfile_preload_manifest();\n"
            "\t\tuint32_t loaded_now = ta_gpfile_preloaded_files - before;\n"
            "\t\tif (!ta_gf_group_reloading &&\n"
            "\t\t    vayu_fp_f45_need_group_reload(ta_gf_bringup_done, ta_gpfile_preloaded,\n"
            "\t\t        loaded_now, ta_gf_group_reloaded)) {\n"
            "\t\t\tta_gf_group_reloading = true;\n"
            "\t\t\tta_gf_group_reloaded = true;\n"
            "\t\t\tuint8_t gbuf[192];\n"
            "\t\t\tint32_t grc = -1;\n"
            "\t\t\tmemset(gbuf, 0, sizeof(gbuf));\n"
            "\t\t\t*(uint32_t *)(gbuf + 96) = 0;\n"
            "\t\t\t(void)vayu_fp_ta_gf_cmd(1, GF_CMD_SET_ACTIVE_GROUP, gbuf, sizeof(gbuf), &grc);\n"
            "\t\t\tnote(\"gpfile: late-mount reload (%u file(s)) -> SET_ACTIVE_GROUP(0) rc=%d\\n\",\n"
            "\t\t\t    loaded_now, grc);\n"
            "\t\t\tta_gf_group_reloading = false;\n"
            "\t\t}\n"
            "\t}\n",
        )],
        "vayu_fp_ta.c late-mount group reload",
    )
    edits += c

    # Mark ta_gf_bringup_done in ta_gf_bringup_real()
    text, c = apply_replace_any(
        text,
        "ta_gf_bringup_done = true;",
        [(
            "\t\tta_gpfile_flush_if_dirty_unlocked();\n"
            "\t\treturn;\n"
            "\t}\n"
            "\t(void)ta_gf_run_step(10);\n",
            "\t\tta_gpfile_flush_if_dirty_unlocked();\n"
            "\t\tta_gf_bringup_done = true;\n"
            "\t\treturn;\n"
            "\t}\n"
            "\t(void)ta_gf_run_step(10);\n"
            "\tta_gf_bringup_done = true;\n",
        )],
        "vayu_fp_ta.c mark bringup done",
    )
    edits += c

    # 2e. Fix vayu_fp_ta_gf_irq() best_fid=0 freeze, ta_rc_err poisoning, and 0xffffffff garbage
    old_gf_irq = (
        "\tuint32_t step = 1;\n"
        "\tint32_t ta_rc = -1;\n"
        "\tint32_t ta_rc_err = 0;\n"
        "\tuint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0, extra = 0;\n"
        "\tuint32_t best_irq = 0, best_op = 0, best_mode = 0, best_grp = 0, best_fid = 0, best_rem = 0;\n"
        "\tbool have_best = false;\n"
        "\n"
        "\tfor (unsigned pass = 0; pass < 8; pass++) {\n"
        "\t\tstruct gf_qsee_cmd req;\n"
        "\t\tstruct gf_qsee_rsp rsp;\n"
        "\t\tuint32_t rsp_len = 0;\n"
        "\t\tuint32_t flush_len = (GF_IRQ_LEN + 128u + PAGE_MASK) & ~(uint32_t)PAGE_MASK;\n"
        "\t\tif (flush_len > ta_gf_big_size) flush_len = ta_gf_big_size;\n"
        "\n"
        "\t\tif (pass == 0) {\n"
        "\t\t\tta_memzero_safe(ta_gf_big, flush_len);\n"
        "\t\t}\n"
        "\t\t*(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_STEP) = step;\n"
        "\t\t__asm__ volatile(\"dsb sy\" ::: \"memory\");\n"
        "\t\tFlushPoC_DcacheRegion((vm_offset_t)ta_gf_big, flush_len);\n"
        "\n"
        "\t\tmemset(&req, 0, sizeof(req));\n"
        "\t\tmemset(&rsp, 0, sizeof(rsp));\n"
        "\t\treq.data_addr = (uint32_t)ta_gf_big_phys;\n"
        "\t\treq.cmd_token_id = ta_gf_token++;\n"
        "\t\treq.operation_id = 1;\n"
        "\t\treq.timestamp = mach_absolute_time();\n"
        "\t\treq.cmd_id = GF_CMD_IRQ;\n"
        "\t\treq.payload_len = GF_IRQ_LEN;\n"
        "\n"
        "\t\terr = ta_send(ta_app_id, &req, (uint32_t)sizeof(req), &rsp, (uint32_t)sizeof(rsp), &rsp_len);\n"
        "\t\tFlushPoC_DcacheRegion((vm_offset_t)ta_gf_big, flush_len);\n"
        "\t\tta_rc = rsp.ta_result;\n"
        "\t\tirq_type = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_TYPE);\n"
        "\t\top       = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_OP);\n"
        "\t\tmode     = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_MODE);\n"
        "\t\tgrp      = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_GROUP);\n"
        "\t\tfid      = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_FINGER);\n"
        "\t\trem      = *(volatile uint16_t *)(ta_gf_big + GF_IRQ_OFF_REM);\n"
        "\t\textra    = *(volatile uint32_t *)(ta_gf_big + 0x4fcccu);\n"
        "\t\tuint32_t next_step = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_STEP);\n"
        "\t\tif (ta_gf_img != 0 && step == GF_IRQ_STEP_POLLING) {\n"
        "\t\t\tuint32_t nonzero = 0, energy = 0;\n"
        "\t\t\tfor (uint32_t off = 0x100u; off < 0x4fc00u; off += 4u) {\n"
        "\t\t\t\tuint32_t w = *(volatile uint32_t *)(ta_gf_big + off);\n"
        "\t\t\t\tif (w != 0) { nonzero++; energy += w & 0xffu; }\n"
        "\t\t\t}\n"
        "\t\t\tnote(\"gf_img(step=%u): nonzero_words=%u low_byte_sum=%u\\n\", step, nonzero, energy);\n"
        "\t\t}\n"
        "\t\tif (ta_rc != 0 && ta_rc_err == 0) ta_rc_err = ta_rc;\n"
        "\t\tif ((irq_type & 0x80u) != 0 && !have_best) {\n"
        "\t\t\tbest_irq = irq_type; best_op = op; best_mode = mode;\n"
        "\t\t\tbest_grp = grp; best_fid = fid; best_rem = rem;\n"
        "\t\t\thave_best = true;\n"
        "\t\t}\n"
        "\t\tnote(\"gf_irq(pass=%u in_step=%u): err=%d ta_rc=%d irq=%#x op=%u mode=%u grp=%u fid=%u rem=%u ex=%u out_step=%u\\n\",\n"
        "\t\t    pass, step, err, ta_rc, irq_type, op, mode, grp, fid, rem, extra, next_step);\n"
        "\t\tif (err != 0) break;\n"
        "\t\tif (ta_rc != 0) {\n"
        "\t\t\tif (ta_gf_drain != 0 && next_step == GF_IRQ_STEP_PROCESS && step != GF_IRQ_STEP_PROCESS) {\n"
        "\t\t\t\tstep = GF_IRQ_STEP_PROCESS;\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\t/* Goodix GF_IRQ_STEP: 1=GET_IRQ 2=POLLING 3=PRE_IMG 4=GET_IMG 5=POST_IMG 6=CLEAR_IRQ 7=PROCESS */\n"
        "\t\tif (next_step >= GF_IRQ_STEP_POLLING && next_step != step &&\n"
        "\t\t    (next_step <= GF_IRQ_STEP_CLEAR_IRQ ||\n"
        "\t\t     (ta_gf_drain != 0 && next_step <= GF_IRQ_STEP_PROCESS))) {\n"
        "\t\t\tstep = next_step;\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n"
        "\t\tbreak;\n"
        "\t}\n"
        "\tlck_mtx_unlock(ta_gf_lock);\n"
        "\tta_gpfile_flush_if_dirty_unlocked();\n"
        "\tif (have_best && (irq_type & 0x80u) == 0) {\n"
        "\t\tirq_type = best_irq; op = best_op; mode = best_mode;\n"
        "\t\tgrp = best_grp; fid = best_fid; rem = best_rem;\n"
        "\t}\n"
        "\tif (irq_type_out) *irq_type_out = irq_type;\n"
        "\tif (op_out) *op_out = op;\n"
        "\tif (mode_out) *mode_out = mode;\n"
        "\tif (group_out) *group_out = grp;\n"
        "\tif (finger_out) *finger_out = fid;\n"
        "\tif (samples_rem_out) *samples_rem_out = rem;\n"
        "\tif (ta_rc_out) *ta_rc_out = ta_rc_err != 0 ? ta_rc_err : ta_rc;\n"
        "\treturn err;\n"
    )
    new_gf_irq = (
        "\t/* F45-01: GF_CMD_IRQ accumulator fixes best_fid=0 freeze, ta_rc_err poison & 0xffffffff garbage */\n"
        "\tuint32_t step = 1;\n"
        "\tint32_t ta_rc = -1;\n"
        "\tuint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0, extra = 0;\n"
        "\tstruct vayu_fp_f45_gf_irq_acc acc;\n"
        "\tvayu_fp_f45_gf_acc_init(&acc);\n"
        "\n"
        "\tfor (unsigned pass = 0; pass < 8; pass++) {\n"
        "\t\tstruct gf_qsee_cmd req;\n"
        "\t\tstruct gf_qsee_rsp rsp;\n"
        "\t\tuint32_t rsp_len = 0;\n"
        "\t\tuint32_t flush_len = (GF_IRQ_LEN + 128u + PAGE_MASK) & ~(uint32_t)PAGE_MASK;\n"
        "\t\tif (flush_len > ta_gf_big_size) flush_len = ta_gf_big_size;\n"
        "\n"
        "\t\tif (pass == 0) {\n"
        "\t\t\tta_memzero_safe(ta_gf_big, flush_len);\n"
        "\t\t}\n"
        "\t\t*(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_STEP) = step;\n"
        "\t\t__asm__ volatile(\"dsb sy\" ::: \"memory\");\n"
        "\t\tFlushPoC_DcacheRegion((vm_offset_t)ta_gf_big, flush_len);\n"
        "\n"
        "\t\tmemset(&req, 0, sizeof(req));\n"
        "\t\tmemset(&rsp, 0, sizeof(rsp));\n"
        "\t\treq.data_addr = (uint32_t)ta_gf_big_phys;\n"
        "\t\treq.cmd_token_id = ta_gf_token++;\n"
        "\t\treq.operation_id = 1;\n"
        "\t\treq.timestamp = mach_absolute_time();\n"
        "\t\treq.cmd_id = GF_CMD_IRQ;\n"
        "\t\treq.payload_len = GF_IRQ_LEN;\n"
        "\n"
        "\t\terr = ta_send(ta_app_id, &req, (uint32_t)sizeof(req), &rsp, (uint32_t)sizeof(rsp), &rsp_len);\n"
        "\t\tFlushPoC_DcacheRegion((vm_offset_t)ta_gf_big, flush_len);\n"
        "\t\tta_rc = rsp.ta_result;\n"
        "\t\tirq_type = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_TYPE);\n"
        "\t\top       = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_OP);\n"
        "\t\tmode     = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_MODE);\n"
        "\t\tgrp      = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_GROUP);\n"
        "\t\tfid      = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_FINGER);\n"
        "\t\trem      = *(volatile uint16_t *)(ta_gf_big + GF_IRQ_OFF_REM);\n"
        "\t\textra    = *(volatile uint32_t *)(ta_gf_big + 0x4fcccu);\n"
        "\t\tuint32_t next_step = *(volatile uint32_t *)(ta_gf_big + GF_IRQ_OFF_STEP);\n"
        "\t\tif (ta_gf_img != 0 && step == GF_IRQ_STEP_POLLING) {\n"
        "\t\t\tuint32_t nonzero = 0, energy = 0;\n"
        "\t\t\tfor (uint32_t off = 0x100u; off < 0x4fc00u; off += 4u) {\n"
        "\t\t\t\tuint32_t w = *(volatile uint32_t *)(ta_gf_big + off);\n"
        "\t\t\t\tif (w != 0) { nonzero++; energy += w & 0xffu; }\n"
        "\t\t\t}\n"
        "\t\t\tnote(\"gf_img(step=%u): nonzero_words=%u low_byte_sum=%u\\n\", step, nonzero, energy);\n"
        "\t\t}\n"
        "\t\tif (err == 0) {\n"
        "\t\t\tvayu_fp_f45_gf_acc_feed(&acc, irq_type, op, mode, grp, fid, rem, ta_rc);\n"
        "\t\t}\n"
        "\t\tnote(\"gf_irq(pass=%u in_step=%u): err=%d ta_rc=%d irq=%#x op=%u mode=%u grp=%u fid=%u rem=%u ex=%u out_step=%u\\n\",\n"
        "\t\t    pass, step, err, ta_rc, irq_type, op, mode, grp, fid, rem, extra, next_step);\n"
        "\t\tif (err != 0) break;\n"
        "\t\tif (ta_rc != 0) {\n"
        "\t\t\tif (ta_gf_drain != 0 && next_step == GF_IRQ_STEP_PROCESS && step != GF_IRQ_STEP_PROCESS) {\n"
        "\t\t\t\tstep = GF_IRQ_STEP_PROCESS;\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\t/* Goodix GF_IRQ_STEP: 1=GET_IRQ 2=POLLING 3=PRE_IMG 4=GET_IMG 5=POST_IMG 6=CLEAR_IRQ 7=PROCESS */\n"
        "\t\tif (next_step >= GF_IRQ_STEP_POLLING && next_step != step &&\n"
        "\t\t    (next_step <= GF_IRQ_STEP_CLEAR_IRQ ||\n"
        "\t\t     (ta_gf_drain != 0 && next_step <= GF_IRQ_STEP_PROCESS))) {\n"
        "\t\t\tstep = next_step;\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n"
        "\t\tbreak;\n"
        "\t}\n"
        "\tlck_mtx_unlock(ta_gf_lock);\n"
        "\tta_gpfile_flush_if_dirty_unlocked();\n"
        "\t{\n"
        "\t\tuint32_t final_irq = 0, final_fid = 0;\n"
        "\t\tint32_t final_rc = ta_rc;\n"
        "\t\tenum vayu_fp_f45_gf_outcome out = vayu_fp_f45_gf_acc_finalize(&acc, &final_irq, &final_fid, &final_rc);\n"
        "\t\tif (out == VAYU_FP_F45_GF_GARBAGE && err == 0) {\n"
        "\t\t\terr = EIO;\n"
        "\t\t}\n"
        "\t\tif (irq_type_out) *irq_type_out = final_irq;\n"
        "\t\tif (op_out) *op_out = acc.op;\n"
        "\t\tif (mode_out) *mode_out = acc.mode;\n"
        "\t\tif (group_out) *group_out = acc.grp;\n"
        "\t\tif (finger_out) *finger_out = final_fid;\n"
        "\t\tif (samples_rem_out) *samples_rem_out = acc.rem;\n"
        "\t\tif (ta_rc_out) *ta_rc_out = final_rc;\n"
        "\t}\n"
        "\treturn err;\n"
    )
    text, c = apply_replace_any(
        text,
        I16_TA_C_MARKERS[4],
        [(old_gf_irq, new_gf_irq)],
        "vayu_fp_ta.c vayu_fp_ta_gf_irq accumulator",
    )
    edits += c

    # 2f. Add vayu_fp_ta_gf_recal_fdt() right after vayu_fp_ta_gf_remove()
    recal_fn = (
        "/* F45-01: invalidate stale gf_fdt_base.so and recalibrate FDT on clean air */\n"
        "int\n"
        "vayu_fp_ta_gf_recal_fdt(int32_t *ta_rc_out)\n"
        "{\n"
        "\tint32_t rc = -1;\n"
        "\tuint8_t buf[192];\n"
        "\n"
        "\tif (!ta_gf_real_enabled || ta_app_id == 0) {\n"
        "\t\tif (ta_rc_out) *ta_rc_out = -1;\n"
        "\t\treturn ENOTCONN;\n"
        "\t}\n"
        "\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\tlck_mtx_lock(ta_smc_lock);\n"
        "\t{\n"
        "\t\tstruct ta_gpfile_slot *fdt = ta_gpfile_find(\"gf_fdt_base.so\");\n"
        "\t\tif (fdt != NULL) {\n"
        "\t\t\tif (fdt->data != NULL && fdt->size > 0) {\n"
        "\t\t\t\tkfree_data(fdt->data, fdt->size);\n"
        "\t\t\t}\n"
        "\t\t\tfdt->data = NULL;\n"
        "\t\t\tfdt->size = 0;\n"
        "\t\t\tfdt->deleted = true;\n"
        "\t\t\tfdt->dirty = true;\n"
        "\t\t}\n"
        "\t}\n"
        "\tlck_mtx_unlock(ta_smc_lock);\n"
        "\tta_gpfile_flush_if_dirty_unlocked();\n"
        "\tmemset(buf, 0, sizeof(buf));\n"
        "\tint err = vayu_fp_ta_gf_cmd(1, GF_CMD_INIT_FINISHED, buf, sizeof(buf), &rc);\n"
        "\tta_gpfile_flush_if_dirty_unlocked();\n"
        "\tnote(\"gf_recal_fdt: cleared stale gf_fdt_base.so + INIT_FINISHED -> err=%d ta_rc=%d\\n\", err, rc);\n"
        "\tif (ta_rc_out) *ta_rc_out = rc;\n"
        "\treturn err;\n"
        "}\n\n"
    )
    text, c = apply_replace_any(
        text,
        I16_TA_C_MARKERS[5],
        [(
            "static int\n"
            "ta_gf_run_step(int step)\n",
            recal_fn + "static int\n"
            "ta_gf_run_step(int step)\n",
        )],
        "vayu_fp_ta.c vayu_fp_ta_gf_recal_fdt",
    )
    edits += c

    check_brace_balance(text, "vayu_fp_ta.c")
    return text, edits


# =============================================================================
# 3. iOS 16.5 bsd/dev/vayu_fp.c
# =============================================================================

I16_FP_C_MARKERS = (
    "/* F45-01: IRQ debounce, lift gate & FDT drift guard */",
    "/* F45-01: opt-in vayu_fp_f45 / vayu_f45 state */",
    "/* F45-01: reject dead-bus 0x00000000 / 0xffffffff chip_id */",
    "/* F45-01: hardware-accurate rising-edge debounce + lift gate + FDT drift guard */",
    "/* F45-01: parse vayu_fp_f45 / vayu_f45 with explicit =0 override */",
)


def patch_i16_vayu_fp_c(text: str) -> Tuple[str, int]:
    edits = 0

    # 3a. Include <sys/vayu_fp_f45_logic.h>
    text, c = apply_replace_any(
        text,
        I16_FP_C_MARKERS[0],
        [
            (
                "#include <sys/vayu_fp_f43_logic.h> /* F43-11: shared GF_CMD & routing logic */\n",
                "#include <sys/vayu_fp_f43_logic.h> /* F43-11: shared GF_CMD & routing logic */\n"
                "#include <sys/vayu_fp_f45_logic.h> /* F45-01: IRQ debounce, lift gate & FDT drift guard */\n",
            ),
            (
                "#include <sys/vayu_fp.h>\n"
                "#include <sys/vayu_fp_ta.h>\n",
                "#include <sys/vayu_fp.h>\n"
                "#include <sys/vayu_fp_ta.h>\n"
                "#include <sys/vayu_fp_f45_logic.h> /* F45-01: IRQ debounce, lift gate & FDT drift guard */\n",
            ),
        ],
        "vayu_fp.c include",
    )
    edits += c

    # 3b. F45-01 state vars
    text, c = apply_replace_any(
        text,
        I16_FP_C_MARKERS[1],
        [(
            "static uint32_t fp_qual_retry;",
            "/* F45-01: opt-in vayu_fp_f45 / vayu_f45 state */\n"
            "static struct vayu_fp_f45_cfg fp_f45_cfg;\n"
            "static struct vayu_fp_f45_fdt_guard fp_f45_fdt;\n"
            "static bool fp_f45_fdt_inited;\n"
            "static uint32_t fp_qual_retry;",
        )],
        "vayu_fp.c f45 state vars",
    )
    edits += c

    # 3c. Reject all-0x00 / all-0xFF SPI chip_id in fp_probe()
    text, c = apply_replace_any(
        text,
        I16_FP_C_MARKERS[2],
        [(
            "\t\t\tif (chip_error == 0) {\n"
            "\t\t\t\tfp.chip.fc_chip_id = id;\n"
            "\t\t\t\tfp.chip.fc_flags |= VAYU_FP_CF_PROBED;\n"
            "\t\t\t\tfp_say(\"chip: register %#06x answers %#010x\\n\", GF_REG_CHIP_ID, id);\n"
            "\t\t\t} else {\n",
            "\t\t\t/* F45-01: reject dead-bus 0x00000000 / 0xffffffff chip_id */\n"
            "\t\t\tif (chip_error == 0 && vayu_fp_f45_chip_id_valid(id)) {\n"
            "\t\t\t\tfp.chip.fc_chip_id = id;\n"
            "\t\t\t\tfp.chip.fc_flags |= VAYU_FP_CF_PROBED;\n"
            "\t\t\t\tfp_say(\"chip: register %#06x answers %#010x\\n\", GF_REG_CHIP_ID, id);\n"
            "\t\t\t} else if (chip_error == 0) {\n"
            "\t\t\t\tfp.chip.fc_chip_id = id;\n"
            "\t\t\t\tfp_say(\"chip: register %#06x returned dead-bus %#010x (all-0x00/0xFF rejected)\\n\",\n"
            "\t\t\t\t    GF_REG_CHIP_ID, id);\n"
            "\t\t\t} else {\n",
        )],
        "vayu_fp.c fp_probe chip_id bus-garbage guard",
    )
    edits += c

    # 3d. Replace perpetual allow_high=true auth loop with opt-in F45-01 debounced SM
    f45_auth_block = (
        "\t\t/* F45-01: hardware-accurate rising-edge debounce + lift gate + FDT drift guard */\n"
        "\t\tif (fp_f45_cfg.f45_enabled) {\n"
        "\t\t\tstruct vayu_fp_f45_irq_sm irq_sm;\n"
        "\t\t\tuint64_t end_us = fp_now_us() + (uint64_t)wait_ms * 1000u;\n"
        "\t\t\tbool clean_idle_seen = false;\n"
        "\t\t\tif (!fp_f45_fdt_inited) {\n"
        "\t\t\t\tvayu_fp_f45_fdt_init(&fp_f45_fdt);\n"
        "\t\t\t\tfp_f45_fdt_inited = true;\n"
        "\t\t\t}\n"
        "\t\t\tvayu_fp_f45_irq_init(&irq_sm, fp_f45_cfg.lift_low_samples,\n"
        "\t\t\t    fp_f45_cfg.edge_high_samples, fp_f45_cfg.max_pre_drains, 5u);\n"
        "\t\t\tauth->finger_id = 0;\n"
        "\t\t\tauth->result = -EAGAIN;\n"
        "\t\t\t/* Wait for clean air-idle LOW (draining any pre-lock residual IRQ safely) */\n"
        "\t\t\tif (fp.irq_pin != 0) {\n"
        "\t\t\t\tuint64_t lift_deadline = fp_now_us() + 400000ULL;\n"
        "\t\t\t\twhile (fp_now_us() < lift_deadline && irq_sm.state != VAYU_FP_F45_IRQ_ARMED) {\n"
        "\t\t\t\t\tif (fp_gf_cancel_req != 0) {\n"
        "\t\t\t\t\t\tauth->result = -ECANCELED;\n"
        "\t\t\t\t\t\tfp_bio_auth_release(pid);\n"
        "\t\t\t\t\t\treturn 0;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tint lvl = (*(volatile uint32_t *)(fp.irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;\n"
        "\t\t\t\t\tenum vayu_fp_f45_irq_action act = vayu_fp_f45_irq_sample(&irq_sm, lvl);\n"
        "\t\t\t\t\tif (act == VAYU_FP_F45_ACT_DRAIN) {\n"
        "\t\t\t\t\t\tuint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;\n"
        "\t\t\t\t\t\tint32_t d_rc = 0;\n"
        "\t\t\t\t\t\t(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);\n"
        "\t\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\t\t\t\t} else if (act == VAYU_FP_F45_ACT_FAULT_BACKOFF) {\n"
        "\t\t\t\t\t\tfp_say(\"auth(f45): GPIO %u stuck HIGH on idle air -> FDT recal/backoff (0 false NO_MATCH)\\n\",\n"
        "\t\t\t\t\t\t    fp_gpio_irq);\n"
        "\t\t\t\t\t\tif (fp_f45_cfg.fdt_auto_recal) {\n"
        "\t\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);\n"
        "\t\t\t\t\t\t\tvayu_fp_f45_fdt_note_recalibrated(&fp_f45_fdt);\n"
        "\t\t\t\t\t\t}\n"
        "\t\t\t\t\t\tauth->result = -EAGAIN;\n"
        "\t\t\t\t\t\tfp_bio_auth_release(pid);\n"
        "\t\t\t\t\t\treturn 0;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (irq_sm.state == VAYU_FP_F45_IRQ_ARMED) {\n"
        "\t\t\t\t\tclean_idle_seen = true;\n"
        "\t\t\t\t\tvayu_fp_f45_fdt_note_clean_idle(&fp_f45_fdt);\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\t/* Now arm AUTH_START cleanly and wait ONLY for a debounced rising edge */\n"
        "\t\t\terror = vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc);\n"
        "\t\t\tif (error != 0) {\n"
        "\t\t\t\tfp_say(\"auth(f45): AUTH_START err=%d ta_rc=%d\\n\", error, ta_rc);\n"
        "\t\t\t\tauth->finger_id = 0;\n"
        "\t\t\t\tauth->result = -error;\n"
        "\t\t\t\tfp_bio_auth_release(pid);\n"
        "\t\t\t\treturn error;\n"
        "\t\t\t}\n"
        "\t\t\twhile (fp_now_us() < end_us) {\n"
        "\t\t\t\tif (fp_gf_cancel_req != 0) {\n"
        "\t\t\t\t\tauth->result = -ECANCELED;\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (fp.irq_pin == 0) {\n"
        "\t\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);\n"
        "\t\t\t\t\tcontinue;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tint lvl = (*(volatile uint32_t *)(fp.irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;\n"
        "\t\t\t\tenum vayu_fp_f45_irq_action act = vayu_fp_f45_irq_sample(&irq_sm, lvl);\n"
        "\t\t\t\tif (act == VAYU_FP_F45_ACT_NONE) {\n"
        "\t\t\t\t\tdelay_for_interval(fp_irq_poll_us != 0 ? fp_irq_poll_us : 2000u, NSEC_PER_USEC);\n"
        "\t\t\t\t\tcontinue;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (act == VAYU_FP_F45_ACT_FAULT_BACKOFF) {\n"
        "\t\t\t\t\tfp_say(\"auth(f45): stuck-HIGH IRQ fault during wait -> silent -EAGAIN\\n\");\n"
        "\t\t\t\t\tif (fp_f45_cfg.fdt_auto_recal) {\n"
        "\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);\n"
        "\t\t\t\t\t\tvayu_fp_f45_fdt_note_recalibrated(&fp_f45_fdt);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tauth->result = -EAGAIN;\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (act == VAYU_FP_F45_ACT_DRAIN) {\n"
        "\t\t\t\t\tuint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;\n"
        "\t\t\t\t\tint32_t d_rc = 0;\n"
        "\t\t\t\t\t(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);\n"
        "\t\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);\n"
        "\t\t\t\t\tcontinue;\n"
        "\t\t\t\t}\n"
        "\t\t\t\t/* act == VAYU_FP_F45_ACT_CAPTURE: genuine debounced rising edge */\n"
        "\t\t\t\tif (fp_btn_guard >= 2) {\n"
        "\t\t\t\t\tfp_auth_guard_until_us = fp_now_us() + 700000ULL;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tuint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0;\n"
        "\t\t\t\tint gerr = vayu_fp_ta_gf_irq(&irq_type, &op, &mode, &grp, &fid, &rem, &ta_rc);\n"
        "\t\t\t\tif (gerr != 0 || irq_type == 0xffffffffu || fid == 0xffffffffu) {\n"
        "\t\t\t\t\tfp_say(\"auth(f45): transient SPI/DMA err=%d irq=%#x -> silent retry\\n\", gerr, irq_type);\n"
        "\t\t\t\t\tvayu_fp_f45_irq_require_lift(&irq_sm);\n"
        "\t\t\t\t\tdelay_for_interval(15, NSEC_PER_MSEC);\n"
        "\t\t\t\t\tcontinue;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif ((irq_type & VAYU_FP_F45_GF_IRQ_IMAGE) == 0u) {\n"
        "\t\t\t\t\t/* RESET / FDT_UP / NAV / UPDATE_BASE: NOT a finger mismatch */\n"
        "\t\t\t\t\tvayu_fp_f45_irq_require_lift(&irq_sm);\n"
        "\t\t\t\t\tcontinue;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (ta_rc == 0 && vayu_fp_f45_finger_id_valid(fid)) {\n"
        "\t\t\t\t\tfp_say(\"auth(f45): REAL MATCH fid=%u grp=%u!\\n\", fid, grp);\n"
        "\t\t\t\t\tvayu_fp_f45_fdt_note_clean_idle(&fp_f45_fdt);\n"
        "\t\t\t\t\tauth->finger_id = fid;\n"
        "\t\t\t\t\tauth->result = 0;\n"
        "\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\t\t\t\t(void)fp_wait_irq_low(400);\n"
        "\t\t\t\t\tfp_bio_auth_release(pid);\n"
        "\t\t\t\t\treturn 0;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (ta_rc == VAYU_FP_F45_GF_ERR_NOT_MATCH) {\n"
        "\t\t\t\t\tbool accept = vayu_fp_f45_fdt_accept_mismatch(&fp_f45_fdt,\n"
        "\t\t\t\t\t    fp_now_us(), clean_idle_seen, 0u);\n"
        "\t\t\t\t\tclean_idle_seen = false;\n"
        "\t\t\t\t\tif (!accept && fp_f45_cfg.fdt_auto_recal) {\n"
        "\t\t\t\t\t\tfp_say(\"auth(f45): air-drift FDT storm detected -> recalibrating (suppressing phantom -ENOENT)\\n\");\n"
        "\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);\n"
        "\t\t\t\t\t\tvayu_fp_f45_fdt_note_recalibrated(&fp_f45_fdt);\n"
        "\t\t\t\t\t\tauth->result = -EAGAIN;\n"
        "\t\t\t\t\t\tbreak;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tfp_say(\"auth(f45): genuine wrong finger (ta_rc=1064) -> -ENOENT + wait lift\\n\");\n"
        "\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\t\t\t\t(void)fp_wait_irq_low(400);\n"
        "\t\t\t\t\tauth->finger_id = 0;\n"
        "\t\t\t\t\tauth->result = -ENOENT;\n"
        "\t\t\t\t\tfp_bio_auth_release(pid);\n"
        "\t\t\t\t\treturn 0;\n"
        "\t\t\t\t}\n"
        "\t\t\t\t/* Quality / partial capture code (1094..1099 etc.): silent re-arm, NEVER -ENOENT */\n"
        "\t\t\t\tfp_say(\"auth(f45): quality/non-match ta_rc=%d -> silent re-arm\\n\", ta_rc);\n"
        "\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\t\t\tvayu_fp_f45_irq_require_lift(&irq_sm);\n"
        "\t\t\t\tif (fp_gf_op_id_on != 0) op_id = ++fp_gf_op_id;\n"
        "\t\t\t\tif (vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc) != 0) break;\n"
        "\t\t\t}\n"
        "\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\t\tfp_bio_auth_release(pid);\n"
        "\t\t\treturn 0;\n"
        "\t\t}\n"
    )
    text, c = apply_replace_any(
        text,
        I16_FP_C_MARKERS[3],
        [
            (
                "\t\tuint32_t start_cgen = __atomic_load_n(&fp_gf_cancel_gen, __ATOMIC_ACQUIRE);\n"
                "\t\tfp_gf_cancel_req = 0;\n",
                "\t\tuint32_t start_cgen = __atomic_load_n(&fp_gf_cancel_gen, __ATOMIC_ACQUIRE);\n"
                "\t\tfp_gf_cancel_req = 0;\n" + f45_auth_block,
            ),
            (
                "\t\tfp_gf_cancel_req = 0;\n"
                "\t\tif (fp_auth_settle == 1) {\n",
                "\t\tfp_gf_cancel_req = 0;\n" + f45_auth_block + "\t\tif (fp_auth_settle == 1) {\n",
            ),
        ],
        "vayu_fp.c fp_bio_auth F45-01 debounced SM",
    )
    edits += c

    # 3e. Parse vayu_fp_f45 / vayu_f45 in fp_parse_args()
    f45_parse = (
        "\t/* F45-01: parse vayu_fp_f45 / vayu_f45 with explicit =0 override */\n"
        "\t{\n"
        "\t\tstruct vayu_fp_f45_boot_inputs fin;\n"
        "\t\tmemset(&fin, 0, sizeof(fin));\n"
        "\t\tfin.has_f45 = PE_parse_boot_argn(\"vayu_f45\", &fin.f45, sizeof(fin.f45));\n"
        "\t\tfin.has_fp_f45 = PE_parse_boot_argn(\"vayu_fp_f45\", &fin.fp_f45, sizeof(fin.fp_f45));\n"
        "\t\tfin.has_fdt_recal = PE_parse_boot_argn(\"vayu_fp_fdt_recal\", &fin.fdt_recal, sizeof(fin.fdt_recal));\n"
        "\t\tvayu_fp_f45_resolve_cfg(&fin, &fp_f45_cfg);\n"
        "\t}\n"
    )
    text, c = apply_replace_any(
        text,
        I16_FP_C_MARKERS[4],
        [
            (
                "\t(void)PE_parse_boot_argn(\"vayu_fp_sleep_fix\", &fp_sleep_fix, sizeof(fp_sleep_fix));\n",
                "\t(void)PE_parse_boot_argn(\"vayu_fp_sleep_fix\", &fp_sleep_fix, sizeof(fp_sleep_fix));\n" + f45_parse,
            ),
            (
                "\t(void)PE_parse_boot_argn(\"vayu_fp_qual_retry\", &fp_qual_retry, sizeof(fp_qual_retry));\n",
                "\t(void)PE_parse_boot_argn(\"vayu_fp_qual_retry\", &fp_qual_retry, sizeof(fp_qual_retry));\n" + f45_parse,
            ),
        ],
        "vayu_fp.c fp_parse_args F45-01",
    )
    edits += c

    check_brace_balance(text, "vayu_fp.c")
    return text, edits


# =============================================================================
# 4. Shared ObjC ul/userland/src/vayu_biod.c (iOS 16.5 + iOS 27 F43-07 port)
# =============================================================================

BIOD_MARKERS = (
    "/* F45-01: strict no-phantom auth classifier */",
    "/* F45-01: reject 0xffffffff garbage finger_id */",
    "/* F45-01: NEVER convert transient/fatal/quality err to phantom -ENOENT */",
    "/* F45-01: umbrella sleep_fix + f45 flag parsing with explicit =0 override */",
)


def patch_vayu_biod_c(text: str) -> Tuple[str, int]:
    edits = 0

    # 4a. Include "vayu_fp_f45_logic.h"
    text, c = apply_replace_any(
        text,
        BIOD_MARKERS[0],
        [
            (
                "#include \"vayu_fp_f43_logic.h\" /* F43-11: shared fatal-vs-transient auth classifier */\n",
                "#include \"vayu_fp_f43_logic.h\" /* F43-11: shared fatal-vs-transient auth classifier */\n"
                "#include \"vayu_fp_f45_logic.h\" /* F45-01: strict no-phantom auth classifier */\n",
            ),
            (
                "#include \"hakios_bio.h\"\n"
                "#include \"vayu_fp.h\"\n",
                "#include \"hakios_bio.h\"\n"
                "#include \"vayu_fp.h\"\n"
                "#include \"vayu_fp_f45_logic.h\" /* F45-01: strict no-phantom auth classifier */\n",
            ),
        ],
        "vayu_biod.c include",
    )
    edits += c

    # Ensure gBioSleepFix & gFpF45Enabled exist even on pre-m07 trees
    if "gBioSleepFix" not in text:
        text, c = apply_replace_any(
            text,
            "static bool             gFpF45Enabled;",
            [(
                "static bool             gExtendCommit;",
                "static bool             gExtendCommit;\n"
                "static bool             gBioSleepFix;\n"
                "static bool             gFpF45Enabled;",
            )],
            "vayu_biod.c globals (pre-m07)",
        )
        edits += c
    elif "gFpF45Enabled" not in text:
        text, c = apply_replace_any(
            text,
            "static bool             gFpF45Enabled;",
            [(
                "static bool             gBioSleepFix;",
                "static bool             gBioSleepFix;\n"
                "static bool             gFpF45Enabled;",
            )],
            "vayu_biod.c gFpF45Enabled global",
        )
        edits += c

    # 4b. Reject 0xffffffff garbage finger_id on match check
    text, c = apply_replace_any(
        text,
        BIOD_MARKERS[1],
        [(
            "\t\tif (answer.result == 0 && answer.finger_id != 0) {\n",
            "\t\t/* F45-01: reject 0xffffffff garbage finger_id */\n"
            "\t\tif (answer.result == 0 && vayu_fp_f45_finger_id_valid(answer.finger_id)) {\n",
        )],
        "vayu_biod.c finger_id validation",
    )
    edits += c

    # 4c. Replace transient-to-ENOENT rewrite with strict F45-01 classifier (supports pre-f43, f43_11, and m07)
    f45_classify_block = (
        "\t\t/* F45-01: NEVER convert transient/fatal/quality err to phantom -ENOENT */\n"
        "\t\tif (gFpF45Enabled || gBioSleepFix) {\n"
        "\t\t\tenum vayu_fp_f45_biod_action f45_act = vayu_fp_f45_biod_classify(\n"
        "\t\t\t    answer.result, answer.finger_id, extendEnroll, gBioSleepFix, &faults, 6u);\n"
        "\t\t\tif (f45_act == VAYU_FP_F45_BIOD_RETRY_SILENT) {\n"
        "\t\t\t\tbdlog(\"match(f45): transient err rc=%d -> silent retry %u/6 (cid=%llu)\",\n"
        "\t\t\t\t    answer.result, faults, (unsigned long long)targetCid);\n"
        "\t\t\t\tusleep(80 * 1000);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tif (f45_act == VAYU_FP_F45_BIOD_ABORT_QUIET) {\n"
        "\t\t\t\tbdlog(\"match(f45): fatal/exhausted err rc=%d (NOT a finger mismatch) -> BK_STATUS_CANCELLED (cid=%llu)\",\n"
        "\t\t\t\t    answer.result, (unsigned long long)targetCid);\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\tif (f45_act == VAYU_FP_F45_BIOD_WAIT_AGAIN) {\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t}\n"
    )
    text, c = apply_replace_any(
        text,
        BIOD_MARKERS[2],
        [
            (
                "\t\t/* F43-11: classify sensor/TA auth result; NEVER turn fatal errno into phantom NO_MATCH */\n",
                f45_classify_block +
                "\t\t/* F43-11: classify sensor/TA auth result; NEVER turn fatal errno into phantom NO_MATCH */\n",
            ),
            (
                "\t\tif (gBioSleepFix && !extendEnroll && error == 0 && answer.result == -EAGAIN) {\n",
                f45_classify_block +
                "\t\tif (gBioSleepFix && !extendEnroll && error == 0 && answer.result == -EAGAIN) {\n",
            ),
            (
                "\t\tif (!extendEnroll && answer.result < 0 && answer.result != -EAGAIN &&\n"
                "\t\t    answer.result != -ECANCELED && answer.result != -ENOENT &&\n"
                "\t\t    answer.result != -ENODEV && answer.result != -EBADF) {\n",
                f45_classify_block +
                "\t\tif (!extendEnroll && answer.result < 0 && answer.result != -EAGAIN &&\n"
                "\t\t    answer.result != -ECANCELED && answer.result != -ENOENT &&\n"
                "\t\t    answer.result != -ENODEV && answer.result != -EBADF) {\n",
            ),
        ],
        "vayu_biod.c match classifier",
    )
    edits += c

    # 4d. Parse vayu_f45 / vayu_fp_f45 / umbrella sleep_fix with explicit =0 override
    f45_biod_parse = (
        "\t\t/* F45-01: umbrella sleep_fix + f45 flag parsing with explicit =0 override */\n"
        "\t\t{\n"
        "\t\t\tstruct vayu_fp_f45_boot_inputs bin;\n"
        "\t\t\tstruct vayu_fp_f45_cfg bcfg;\n"
        "\t\t\tmemset(&bin, 0, sizeof(bin));\n"
        "\t\t\tbin.has_f45 = strstr(gBootArgs, \"vayu_f45=\") != NULL;\n"
        "\t\t\tbin.f45 = (uint32_t)(boot_arg(\"vayu_f45\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_fp_f45 = strstr(gBootArgs, \"vayu_fp_f45=\") != NULL;\n"
        "\t\t\tbin.fp_f45 = (uint32_t)(boot_arg(\"vayu_fp_f45\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_f43 = strstr(gBootArgs, \"vayu_f43=\") != NULL;\n"
        "\t\t\tbin.f43 = (uint32_t)(boot_arg(\"vayu_f43\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_bio_f41 = strstr(gBootArgs, \"vayu_bio_unlock_f41=\") != NULL;\n"
        "\t\t\tbin.bio_f41 = (uint32_t)(boot_arg(\"vayu_bio_unlock_f41\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_bio27 = strstr(gBootArgs, \"vayu_bio27=\") != NULL;\n"
        "\t\t\tbin.bio27 = (uint32_t)(boot_arg(\"vayu_bio27\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_f38 = strstr(gBootArgs, \"vayu_f38=\") != NULL;\n"
        "\t\t\tbin.f38 = (uint32_t)(boot_arg(\"vayu_f38\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_f39_hw = strstr(gBootArgs, \"vayu_f39_hw=\") != NULL;\n"
        "\t\t\tbin.f39_hw = (uint32_t)(boot_arg(\"vayu_f39_hw\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_bio_sleep_fix = strstr(gBootArgs, \"vayu_bio_sleep_fix=\") != NULL;\n"
        "\t\t\tbin.bio_sleep_fix = (uint32_t)(boot_arg(\"vayu_bio_sleep_fix\") > 0 ? 1 : 0);\n"
        "\t\t\tvayu_fp_f45_resolve_cfg(&bin, &bcfg);\n"
        "\t\t\tgFpF45Enabled = bcfg.f45_enabled;\n"
        "\t\t\tif (bcfg.bio_sleep_fix) {\n"
        "\t\t\t\tgBioSleepFix = true;\n"
        "\t\t\t} else if (bin.has_bio_sleep_fix) {\n"
        "\t\t\t\tgBioSleepFix = false;\n"
        "\t\t\t}\n"
        "\t\t}\n"
    )
    text, c = apply_replace_any(
        text,
        BIOD_MARKERS[3],
        [(
            "\t\t(void) mkdir(\"/private/var/db/vayu-fp-sfs\", 0700);\n",
            f45_biod_parse + "\t\t(void) mkdir(\"/private/var/db/vayu-fp-sfs\", 0700);\n",
        )],
        "vayu_biod.c F45-01 boot-arg parsing",
    )
    edits += c

    check_brace_balance(text, "vayu_biod.c")
    return text, edits


# =============================================================================
# 5. iOS 27 bsd/dev/vayu_fp.c (XNU-12377)
# =============================================================================

I27_FP_C_MARKERS = (
    "/* F45-01: shared IRQ debounce & SPI garbage guard */",
    "/* F45-01: vayu_fp_tz_only=1 safe AP MMIO skip */",
    "/* F45-01: 2-sample debounced rising-edge-only IRQ filter */",
    "/* F45-01: reject all-0x00 / all-0xFF dead-bus SPI capture */",
    "/* F45-01: 'P'-group biometric ioctl bridge (honest ENOTCONN until TA wired) */",
)


def patch_i27_vayu_fp_c(text: str) -> Tuple[str, int]:
    edits = 0

    # 5a. Include <sys/vayu_fp_f45_logic.h>
    text, c = apply_replace_any(
        text,
        I27_FP_C_MARKERS[0],
        [
            (
                "#include <sys/vayu_fp.h>\n"
                "#include <sys/vayu_fp_ta.h>             /* the trusted app's channel, bsd/dev/vayu_fp_ta.c */\n",
                "#include <sys/vayu_fp.h>\n"
                "#include <sys/vayu_fp_ta.h>             /* the trusted app's channel, bsd/dev/vayu_fp_ta.c */\n"
                "#include <sys/vayu_fp_f45_logic.h> /* F45-01: shared IRQ debounce & SPI garbage guard */\n",
            ),
            (
                "#include <sys/vayu_fp.h>\n"
                "#include <sys/vayu_fp_ta.h>\n",
                "#include <sys/vayu_fp.h>\n"
                "#include <sys/vayu_fp_ta.h>\n"
                "#include <sys/vayu_fp_f45_logic.h> /* F45-01: shared IRQ debounce & SPI garbage guard */\n",
            ),
        ],
        "i27 vayu_fp.c include",
    )
    edits += c

    # 5b. Add vayu_fp_tz_only + vayu_fp_f45 boot-arg vars & probe skip
    text, c = apply_replace_any(
        text,
        I27_FP_C_MARKERS[1],
        [(
            "static uint32_t fp_dummy;                       /* vayu_fp_dummy=: clocks inside the capture's read frame */\n",
            "static uint32_t fp_dummy;                       /* vayu_fp_dummy=: clocks inside the capture's read frame */\n"
            "/* F45-01: vayu_fp_tz_only=1 safe AP MMIO skip */\n"
            "static uint32_t fp_tz_only;                     /* vayu_fp_tz_only=1: skip TZ-owned SE3 AP MMIO */\n"
            "static struct vayu_fp_f45_cfg fp_f45_cfg;\n",
        )],
        "i27 vayu_fp.c fp_tz_only var",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        "if (fp_tz_only != 0) {",
        [(
            "\tnote(\"probe: the SE at phys 0x%08llx (spi@88c000 = qupv3_se3_spi of QUP wrapper 0), read-only\\n\",\n"
            "\t    (unsigned long long)fp_se_phys);\n"
            "\tfp_se = ml_io_map((vm_offset_t)fp_se_phys, (vm_size_t)fp_se_size);\n",
            "\tif (fp_tz_only != 0) {\n"
            "\t\tnote(\"probe: skipped AP MMIO on SE3 0x%08llx (vayu_fp_tz_only=1: TZ-owned)\\n\",\n"
            "\t\t    (unsigned long long)fp_se_phys);\n"
            "\t\tfp_se = 0;\n"
            "\t\tfp_event_post(VAYU_FP_EVENT_REPORT, 0, NULL, 0);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tnote(\"probe: the SE at phys 0x%08llx (spi@88c000 = qupv3_se3_spi of QUP wrapper 0), read-only\\n\",\n"
            "\t    (unsigned long long)fp_se_phys);\n"
            "\tfp_se = ml_io_map((vm_offset_t)fp_se_phys, (vm_size_t)fp_se_size);\n",
        )],
        "i27 vayu_fp.c fp_probe tz_only skip",
    )
    edits += c

    # 5c. Debounced rising-edge-only filter in fp_irq_thread() under vayu_fp_f45=1
    old_irq_thr = (
        "static void\n"
        "fp_irq_thread(__unused void *parameter, __unused wait_result_t result)\n"
        "{\n"
        "\twhile (!fp_irq_stop) {\n"
        "\t\tbool level = (*(volatile uint32_t *)(fp_irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;\n"
        "\n"
        "\t\tif (level != fp_irq_level) {\n"
        "\t\t\tfp_irq_level = level;\n"
        "\t\t\tnote(\"interrupt line is now %s\\n\", level ? \"high\" : \"low\");\n"
        "\t\t\tfp_event_post(VAYU_FP_EVENT_IRQ, level ? 1 : 0, NULL, 0);\n"
        "\t\t}\n"
        "\t\tdelay_for_interval(fp_irq_poll, NSEC_PER_MSEC);\n"
        "\t}\n"
        "}\n"
    )
    new_irq_thr = (
        "static void\n"
        "fp_irq_thread(__unused void *parameter, __unused wait_result_t result)\n"
        "{\n"
        "\t/* F45-01: 2-sample debounced rising-edge-only IRQ filter */\n"
        "\tstruct vayu_fp_f45_irq_sm irq_sm;\n"
        "\tvayu_fp_f45_irq_init(&irq_sm, fp_f45_cfg.lift_low_samples,\n"
        "\t    fp_f45_cfg.edge_high_samples, fp_f45_cfg.max_pre_drains, 5u);\n"
        "\twhile (!fp_irq_stop) {\n"
        "\t\tbool level = (*(volatile uint32_t *)(fp_irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;\n"
        "\n"
        "\t\tif (fp_f45_cfg.f45_enabled) {\n"
        "\t\t\tenum vayu_fp_f45_irq_action act = vayu_fp_f45_irq_sample(&irq_sm, level ? 1 : 0);\n"
        "\t\t\tfp_irq_level = level;\n"
        "\t\t\tif (act == VAYU_FP_F45_ACT_CAPTURE) {\n"
        "\t\t\t\tnote(\"interrupt line rising edge (debounced)\\n\");\n"
        "\t\t\t\tfp_event_post(VAYU_FP_EVENT_IRQ, 1, NULL, 0);\n"
        "\t\t\t\tvayu_fp_f45_irq_require_lift(&irq_sm);\n"
        "\t\t\t}\n"
        "\t\t} else if (level != fp_irq_level) {\n"
        "\t\t\tfp_irq_level = level;\n"
        "\t\t\tnote(\"interrupt line is now %s\\n\", level ? \"high\" : \"low\");\n"
        "\t\t\tfp_event_post(VAYU_FP_EVENT_IRQ, level ? 1 : 0, NULL, 0);\n"
        "\t\t}\n"
        "\t\tdelay_for_interval(fp_irq_poll, NSEC_PER_MSEC);\n"
        "\t}\n"
        "}\n"
    )
    text, c = apply_replace_any(
        text,
        I27_FP_C_MARKERS[2],
        [(old_irq_thr, new_irq_thr)],
        "i27 vayu_fp.c fp_irq_thread debounce",
    )
    edits += c

    # 5d. Reject all-0x00 / all-0xFF dead-bus SPI frames in fp_read_sensor()
    text, c = apply_replace_any(
        text,
        I27_FP_C_MARKERS[3],
        [(
            "\terror = fp_transfer(tx, frame, total, elapsed_us);\n"
            "\tif (error == 0) {\n"
            "\t\tmemcpy(rx, frame + header, capacity);\n"
            "\t\tlck_mtx_lock(fp_lock);\n"
            "\t\tfp_xfers++;\n"
            "\t\tlck_mtx_unlock(fp_lock);\n"
            "\t}\n",
            "\terror = fp_transfer(tx, frame, total, elapsed_us);\n"
            "\tif (error == 0) {\n"
            "\t\t/* F45-01: reject all-0x00 / all-0xFF dead-bus SPI capture */\n"
            "\t\tif (fp_f45_cfg.f45_enabled && vayu_fp_f45_buf_is_bus_garbage(frame + header, capacity)) {\n"
            "\t\t\tnote(\"capture: rejecting dead-bus all-0x00/0xFF SPI frame (%u B)\\n\", capacity);\n"
            "\t\t\terror = EIO;\n"
            "\t\t} else {\n"
            "\t\t\tmemcpy(rx, frame + header, capacity);\n"
            "\t\t\tlck_mtx_lock(fp_lock);\n"
            "\t\t\tfp_xfers++;\n"
            "\t\t\tlck_mtx_unlock(fp_lock);\n"
            "\t\t}\n"
            "\t}\n",
        )],
        "i27 vayu_fp.c fp_read_sensor bus-garbage guard",
    )
    edits += c

    # 5e. Add 'P'-group biometric ioctl bridge returning honest ENOTCONN when TA not wired
    text, c = apply_replace_any(
        text,
        I27_FP_C_MARKERS[4],
        [(
            "\tdefault:\n"
            "\t\treturn fp_ioctl_common(cmd, data);\n",
            "\tdefault:\n"
            "\t\t/* F45-01: 'P'-group biometric ioctl bridge (honest ENOTCONN until TA wired) */\n"
            "\t\tif (fp_f45_cfg.f45_enabled && IOCGROUP(cmd) == 'P') {\n"
            "\t\t\treturn ENOTCONN;\n"
            "\t\t}\n"
            "\t\treturn fp_ioctl_common(cmd, data);\n",
        )],
        "i27 vayu_fp.c 'P'-group ENOTCONN bridge",
    )
    edits += c

    # Parse vayu_fp_tz_only + vayu_fp_f45 / vayu_f45 in vayu_fp_init()
    text, c = apply_replace_any(
        text,
        "PE_parse_boot_argn(\"vayu_fp_tz_only\"",
        [(
            "\t(void)PE_parse_boot_argn(\"vayu_fp_dummy\", &fp_dummy, sizeof(fp_dummy));\n",
            "\t(void)PE_parse_boot_argn(\"vayu_fp_dummy\", &fp_dummy, sizeof(fp_dummy));\n"
            "\t(void)PE_parse_boot_argn(\"vayu_fp_tz_only\", &fp_tz_only, sizeof(fp_tz_only));\n"
            "\t{\n"
            "\t\tstruct vayu_fp_f45_boot_inputs fin;\n"
            "\t\tmemset(&fin, 0, sizeof(fin));\n"
            "\t\tfin.has_f45 = PE_parse_boot_argn(\"vayu_f45\", &fin.f45, sizeof(fin.f45));\n"
            "\t\tfin.has_fp_f45 = PE_parse_boot_argn(\"vayu_fp_f45\", &fin.fp_f45, sizeof(fin.fp_f45));\n"
            "\t\tvayu_fp_f45_resolve_cfg(&fin, &fp_f45_cfg);\n"
            "\t}\n",
        )],
        "i27 vayu_fp.c vayu_fp_init boot-args",
    )
    edits += c

    check_brace_balance(text, "i27 vayu_fp.c")
    return text, edits


# =============================================================================
# 6. iOS 27 Legacy Pure-C ul/userland/src/vayu_biod.c
# =============================================================================

I27_BIOD_C_MARKERS = (
    "/* F45-01: NEVER emit phantom matchResult:0/ENOENT on air */",
)


def patch_i27_vayu_biod_c(text: str) -> Tuple[str, int]:
    edits = 0
    old_match = (
        "\t} else if (strncmp(sel_name, \"match:\", 6) == 0 || strcmp(sel_name, \"match\") == 0) {\n"
        "\t\t/* Never fabricate a match: refuse honestly and notify delegate of no match. */\n"
        "\t\tbdlog(\"xpc match from pid %d: refused (ENOENT: no enrolled identities)\", pid);\n"
        "\t\terr_obj = ns_error_make(\"com.hakios.vayu-biod\", ENOENT, \"no enrolled identities\");\n"
        "\t\tscalar = 0;\n"
        "\t\tnotify_delegate_xpc(slot, \"matchResult:details:client:\", ns_number_int(0),\n"
        "\t\t    ns_number_int(ENOENT));\n"
    )
    new_match = (
        "\t} else if (strncmp(sel_name, \"match:\", 6) == 0 || strcmp(sel_name, \"match\") == 0) {\n"
        "\t\t/* F45-01: NEVER emit phantom matchResult:0/ENOENT on air */\n"
        "\t\tbdlog(\"xpc match from pid %d: refused (ENOTCONN: TA not wired; suppressing phantom NO_MATCH)\", pid);\n"
        "\t\terr_obj = ns_error_make(\"com.hakios.vayu-biod\", ENOTCONN, \"biometric TA not connected\");\n"
        "\t\tscalar = 0;\n"
    )
    text, c = apply_replace_any(
        text,
        I27_BIOD_C_MARKERS[0],
        [(old_match, new_match)],
        "i27 legacy vayu_biod.c match:",
    )
    edits += c
    check_brace_balance(text, "i27 vayu_biod.c")
    return text, edits


# =============================================================================
# Atomic Writer & Driver
# =============================================================================

def write_atomic(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.f45_01.", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as f:
            f.write(content)
        os.replace(tmp_name, path)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def sync_header_if_needed(dst_hdr: Path, dry_run: bool, check_only: bool) -> Tuple[bool, str]:
    src_text = LOGIC_HEADER_SRC.read_text(encoding="utf-8")
    if dst_hdr.exists() and dst_hdr.read_text(encoding="utf-8") == src_text:
        return False, "up-to-date"
    if check_only:
        return True, "missing-or-differs"
    if dry_run:
        return True, "would-install"
    write_atomic(dst_hdr, src_text)
    return True, "installed"


def process_target(
    path: Path,
    label: str,
    patch_fn,
    markers: Tuple[str, ...],
    hdr_dst: Path | None,
    mode: str,
) -> bool:
    if not path.exists():
        raise FileNotFoundError(f"{label}: file not found: {path}")
    orig = path.read_text(encoding="utf-8")

    if mode == "check":
        missing = [m for m in markers if m not in orig]
        check_brace_balance(orig, label)
        hdr_missing = False
        hdr_state = "n/a"
        if hdr_dst is not None:
            hdr_missing, hdr_state = sync_header_if_needed(hdr_dst, dry_run=False, check_only=True)
        if missing or hdr_missing:
            print(f"[CHECK FAIL] {label}: missing_markers={len(missing)} header={hdr_state}")
            for m in missing:
                print(f"    missing: {m}")
            return False
        print(f"[CHECK OK]   {label}: all {len(markers)} markers present, braces OK, header={hdr_state}")
        return True

    pass1, edits1 = patch_fn(orig)
    pass2, edits2 = patch_fn(pass1)
    if edits2 != 0 or pass2 != pass1:
        raise RuntimeError(f"[{label}] idempotency failure: pass2 edits={edits2}")

    hdr_state = "n/a"
    if hdr_dst is not None:
        _, hdr_state = sync_header_if_needed(
            hdr_dst, dry_run=(mode == "dry-run"), check_only=False
        )

    if mode == "dry-run":
        print(
            f"[DRY-RUN OK] {label}: pass1_edits={edits1}, pass2_edits={edits2} "
            f"(idempotent, braces OK, header={hdr_state})"
        )
        return True

    if pass1 != orig:
        write_atomic(path, pass1)
        print(
            f"[APPLIED]    {label}: pass1_edits={edits1}, pass2_edits={edits2} "
            f"(braces OK, header={hdr_state})"
        )
    else:
        print(
            f"[UNCHANGED]  {label}: already applied (pass2_edits={edits2}, "
            f"braces OK, header={hdr_state})"
        )
    return True


def main() -> int:
    ap = argparse.ArgumentParser(description="Idempotent F45-01 Touch ID fix patcher (iOS 16.5 + iOS 27)")
    mg = ap.add_mutually_exclusive_group(required=True)
    mg.add_argument("--dry-run", action="store_true", help="Verify anchors & 2-pass idempotency without writing")
    mg.add_argument("--check", action="store_true", help="Exit 0 iff all targets are patched & valid")
    mg.add_argument("--apply", action="store_true", help="Apply patches atomically")

    ap.add_argument("--i16-vayu-fp-ta-h", type=Path, help="Path to iOS 16.5 bsd/sys/vayu_fp_ta.h")
    ap.add_argument("--i16-vayu-fp-ta", type=Path, help="Path to iOS 16.5 bsd/dev/vayu_fp_ta.c")
    ap.add_argument("--i16-vayu-fp", type=Path, help="Path to iOS 16.5 bsd/dev/vayu_fp.c")
    ap.add_argument("--vayu-biod", type=Path, help="Path to ObjC ul/userland/src/vayu_biod.c")
    ap.add_argument("--i27-vayu-fp", type=Path, help="Path to iOS 27 bsd/dev/vayu_fp.c")
    ap.add_argument("--i27-vayu-biod-c", type=Path, help="Path to iOS 27 legacy pure-C vayu_biod.c")
    ap.add_argument("--i16-hdr-dir", type=Path, help="Override dest dir for i16 sys/vayu_fp_f45_logic.h")
    ap.add_argument("--i27-hdr-dir", type=Path, help="Override dest dir for i27 sys/vayu_fp_f45_logic.h")
    ap.add_argument("--ul-hdr-dir", type=Path, help="Override dest dir for userland vayu_fp_f45_logic.h")
    args = ap.parse_args()

    if not LOGIC_HEADER_SRC.exists():
        print(f"ERROR: missing logic header: {LOGIC_HEADER_SRC}", file=sys.stderr)
        return 2

    if not any([
        args.i16_vayu_fp_ta_h, args.i16_vayu_fp_ta, args.i16_vayu_fp,
        args.vayu_biod, args.i27_vayu_fp, args.i27_vayu_biod_c
    ]):
        print("ERROR: specify at least one target", file=sys.stderr)
        return 2

    mode = "dry-run" if args.dry_run else ("check" if args.check else "apply")
    ok = True

    if args.i16_vayu_fp_ta_h:
        ok &= process_target(
            args.i16_vayu_fp_ta_h, "i16 bsd/sys/vayu_fp_ta.h",
            patch_i16_vayu_fp_ta_h, I16_TA_H_MARKERS, None, mode,
        )

    if args.i16_vayu_fp_ta:
        hdr_dir = args.i16_hdr_dir or (args.i16_vayu_fp_ta.parent.parent / "sys")
        ok &= process_target(
            args.i16_vayu_fp_ta, "i16 bsd/dev/vayu_fp_ta.c",
            patch_i16_vayu_fp_ta_c, I16_TA_C_MARKERS, hdr_dir / "vayu_fp_f45_logic.h", mode,
        )

    if args.i16_vayu_fp:
        hdr_dir = args.i16_hdr_dir or (args.i16_vayu_fp.parent.parent / "sys")
        ok &= process_target(
            args.i16_vayu_fp, "i16 bsd/dev/vayu_fp.c",
            patch_i16_vayu_fp_c, I16_FP_C_MARKERS,
            None if args.i16_vayu_fp_ta else (hdr_dir / "vayu_fp_f45_logic.h"), mode,
        )

    if args.vayu_biod:
        ul_hdr_dir = args.ul_hdr_dir or args.vayu_biod.parent
        ok &= process_target(
            args.vayu_biod, "ul/userland/src/vayu_biod.c",
            patch_vayu_biod_c, BIOD_MARKERS, ul_hdr_dir / "vayu_fp_f45_logic.h", mode,
        )

    if args.i27_vayu_fp:
        hdr_dir = args.i27_hdr_dir or (args.i27_vayu_fp.parent.parent / "sys")
        ok &= process_target(
            args.i27_vayu_fp, "i27 bsd/dev/vayu_fp.c",
            patch_i27_vayu_fp_c, I27_FP_C_MARKERS, hdr_dir / "vayu_fp_f45_logic.h", mode,
        )

    if args.i27_vayu_biod_c:
        ok &= process_target(
            args.i27_vayu_biod_c, "i27 legacy vayu_biod.c",
            patch_i27_vayu_biod_c, I27_BIOD_C_MARKERS, None, mode,
        )

    if mode == "check":
        print("F45-01 CHECK:", "ALL APPLIED" if ok else "NOT FULLY APPLIED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

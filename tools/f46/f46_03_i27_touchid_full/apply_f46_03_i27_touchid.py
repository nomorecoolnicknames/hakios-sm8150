#!/usr/bin/env python3
"""
apply_f46_03_i27_touchid.py -- 2-pass idempotent, brace-checked patcher for Track F46-03:
  Full Goodix GF3626 Touch ID ('P'-group 120-byte struct vayu_fp_info biometric ioctl ABI +
  gfvayu QSEE TA app 0x3 + ALL 7 F45-01 anti-phantom-air / real-match safety invariants +
  arm64e pac_ret=0 vayu_biod) for iOS 27 (24A446, XNU-12377 vayu-shared).

Strict opt-in guarantees:
  - Behind `vayu_fp_bio_ta=1` and `vayu_fp_f45=1` (default 0 -> 100% legacy behavior).
  - Explicit `=0` override ALWAYS wins over umbrellas (`vayu_f46=1`, `vayu_f45=1`, `vayu_bio27=1`).
  - Touch ID / biometric scope only, zero secrets, zero live-tree writes in `--check` / `--dry-run`.

Targets:
  Kernel (`--vayu-shared <dir>` or individual flags):
    - bsd/sys/vayu_fp_ta.h         (declares vayu_fp_ta_gf_recal_fdt)
    - bsd/dev/vayu_fp_ta.c         (copies bsd/sys/vayu_fp_f46_logic.h; 32 GPFILE slots;
                                    all-0x00/0xFF SFS validation; late-mount SET_ACTIVE_GROUP(0)
                                    reload; GF_CMD_IRQ fid-preserving & anti-poison accumulator;
                                    vayu_fp_ta_gf_recal_fdt; vayu_fp_bio_ta=1 gfvayu app 0x3
                                    bringup; F45-01 debounced ta_gf_auth)
    - bsd/dev/vayu_fp.c            (copies bsd/sys/vayu_fp_f46_logic.h; SE3 tz_only skip that
                                    PRESERVES GPIO 37/120 TLMM + ldoa17; 2-sample debounced
                                    rising-edge fp_irq_thread; all-0x00/0xFF DMA rejection in
                                    fp_read_sensor; full 'P'-group 120-byte struct vayu_fp_info
                                    biometric ioctl suite with all 7 F45-01 safety invariants)
  Userland (`--patch-userland-dir <staged-dir>`):
    - vayu_biod.c                  (copies vayu_fp_f46_logic.h; -fno-ptrauth-returns guard;
                                    vayu_bio27/vayu_fp_bio_ta/vayu_fp_f45 startup; 0xffffffff
                                    fid rejection; strict ZERO-phantom-ENOENT classifier)
    - inject_bio.c                 (-fno-ptrauth-returns guard; vayu_bio27/vayu_fp_bio_ta/f45
                                    recognition; 120-byte 'P'-group VAYU_FP_IOC_BIO_INFO probe)
    - passcoded.m                  (-fno-ptrauth-returns guard; 8KB bootargs buffer; vayu_bio27/
                                    vayu_fp_bio_ta/f45 BFU recognition preserving =0 override)

Modes:
  --check / --dry-run  Read-only verification: checks anchors, 2-pass idempotency, and lexical
                       brace/paren/bracket balance in memory; ZERO disk writes.
  --verify-applied     Exit 0 iff every specified target already has all F46-03 markers & header.
  --apply              Apply patches atomically (idempotent: Pass 2 makes 0 edits).
"""

from __future__ import annotations

import argparse
import os
import sys
import tempfile
from pathlib import Path
from typing import Iterable, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
LOGIC_HEADER_SRC = SCRIPT_DIR / "vayu_fp_f46_logic.h"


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
# 1. iOS 27 vayu-shared/bsd/sys/vayu_fp_ta.h
# =============================================================================

TA_H_MARKERS = (
    "/* F46-03: clean-air FDT recalibration helper */",
)


def patch_i27_vayu_fp_ta_h(text: str) -> Tuple[str, int]:
    edits = 0
    text, c = apply_replace_any(
        text,
        TA_H_MARKERS[0],
        [(
            "int vayu_fp_ta_gf_remove(uint32_t group_id, uint32_t finger_id, int32_t *ta_rc_out);\n",
            "int vayu_fp_ta_gf_remove(uint32_t group_id, uint32_t finger_id, int32_t *ta_rc_out);\n"
            "/* F46-03: clean-air FDT recalibration helper */\n"
            "int vayu_fp_ta_gf_recal_fdt(int32_t *ta_rc_out);\n",
        )],
        "vayu-shared bsd/sys/vayu_fp_ta.h",
    )
    edits += c
    check_brace_balance(text, "bsd/sys/vayu_fp_ta.h")
    return text, edits


# =============================================================================
# 2. iOS 27 vayu-shared/bsd/dev/vayu_fp_ta.c
# =============================================================================

TA_C_MARKERS = (
    "/* F46-03: shared 'P'-group ABI & F45-01 Touch ID safety logic */",
    "/* F46-03: expanded GPFILE slots (32: 5 fingers + cal/OTP/FDT/nav/group) */",
    "/* F46-03: late-mount GPFILE reload + F45/bio_ta opt-in state */",
    "/* F46-03: reject corrupted all-0x00/0xFF SFS blobs when F45 enabled */",
    "/* F46-03: GF_CMD_IRQ accumulator fixes best_fid=0 freeze, ta_rc_err poison & 0xffffffff garbage */",
    "/* F46-03: invalidate stale gf_fdt_base.so and recalibrate FDT on clean air */",
    "/* F46-03: ensure bringup runs for already-loaded gfvayu (e.g. app 0x3) */",
    "/* F46-03: parse vayu_fp_bio_ta + vayu_fp_f45 with explicit =0 override */",
    "/* F46-03: F45-01 debounced rising-edge + mandatory lift gate in ta_gf_auth */",
)


def patch_i27_vayu_fp_ta_c(text: str) -> Tuple[str, int]:
    edits = 0

    # 2a. Include <sys/vayu_fp_f46_logic.h>
    text, c = apply_replace_any(
        text,
        TA_C_MARKERS[0],
        [(
            "#include <sys/vayu_fp_ta.h>\n"
            "#include <sys/vayu_fw_part.h>",
            "#include <sys/vayu_fp_ta.h>\n"
            "#include <sys/vayu_fp_f46_logic.h> /* F46-03: shared 'P'-group ABI & F45-01 Touch ID safety logic */\n"
            "#include <sys/vayu_fw_part.h>",
        )],
        "vayu_fp_ta.c include",
    )
    edits += c

    # 2b. Expand TA_GPFILE_MAX_FILES 16 -> 32
    text, c = apply_replace_any(
        text,
        TA_C_MARKERS[1],
        [(
            "#define TA_GPFILE_MAX_FILES     16u\n",
            "/* F46-03: expanded GPFILE slots (32: 5 fingers + cal/OTP/FDT/nav/group) */\n"
            "#define TA_GPFILE_MAX_FILES     32u\n",
        )],
        "vayu_fp_ta.c TA_GPFILE_MAX_FILES",
    )
    edits += c

    # 2c. Late-mount GPFILE reload + F46/F45 opt-in state vars
    text, c = apply_replace_any(
        text,
        TA_C_MARKERS[2],
        [(
            "static bool      ta_gpfile_preloaded = false;\n"
            "static uint32_t  ta_gpfile_req_count = 0;\n",
            "static bool      ta_gpfile_preloaded = false;\n"
            "static uint32_t  ta_gpfile_req_count = 0;\n"
            "/* F46-03: late-mount GPFILE reload + F45/bio_ta opt-in state */\n"
            "static uint32_t  ta_gpfile_preloaded_files = 0;\n"
            "static bool      ta_gf_bringup_done = false;\n"
            "static bool      ta_gf_group_reloaded = false;\n"
            "static bool      ta_gf_group_reloading = false;\n"
            "static uint32_t  ta_qsee_app_arg = 0;\n"
            "static struct vayu_fp_f46_cfg       ta_f46_cfg;\n"
            "static struct vayu_fp_f46_fdt_guard ta_f46_fdt;\n"
            "static bool      ta_f46_fdt_inited = false;\n",
        )],
        "vayu_fp_ta.c F46 state vars",
    )
    edits += c

    # 2d. Reject all-0x00 / all-0xFF corrupted SFS blobs on preload (opt-in under f45)
    text, c = apply_replace_any(
        text,
        TA_C_MARKERS[3],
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
            "\t/* F46-03: reject corrupted all-0x00/0xFF SFS blobs when F45 enabled */\n"
            "\tif (ta_f46_cfg.f45_enabled && !vayu_fp_f46_sfs_blob_valid(buf, sz, 4u)) {\n"
            "\t\tnote(\"gpfile: ignoring corrupted all-0x00/0xFF SFS blob %s (%u B)\\n\", full, sz);\n"
            "\t\tkfree_data(buf, sz);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tstruct ta_gpfile_slot *s = ta_gpfile_alloc_slot(name);\n",
        )],
        "vayu_fp_ta.c SFS blob validation",
    )
    edits += c

    # 2e. Count preloaded GPFILEs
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
        "vayu_fp_ta.c preloaded counter",
    )
    edits += c

    # 2f. Late-mount GPFILE preload -> automatic GF_CMD_SET_ACTIVE_GROUP(0) reload
    text, c = apply_replace_any(
        text,
        "vayu_fp_f46_need_group_reload(",
        [(
            "\tif (ta_gpfile_registered && !ta_gpfile_preloaded && rootvnode != NULLVP) {\n"
            "\t\tta_gpfile_preload_manifest();\n"
            "\t}\n",
            "\tif (ta_gpfile_registered && !ta_gpfile_preloaded && rootvnode != NULLVP) {\n"
            "\t\tuint32_t before = ta_gpfile_preloaded_files;\n"
            "\t\tta_gpfile_preload_manifest();\n"
            "\t\tuint32_t loaded_now = ta_gpfile_preloaded_files - before;\n"
            "\t\tif ((ta_f46_cfg.f45_enabled || ta_f46_cfg.bio_ta_enabled) &&\n"
            "\t\t    !ta_gf_group_reloading &&\n"
            "\t\t    vayu_fp_f46_need_group_reload(ta_gf_bringup_done, ta_gpfile_preloaded,\n"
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
        "vayu_fp_ta.c late-mount SET_ACTIVE_GROUP reload",
    )
    edits += c

    # 2g. GF_CMD_IRQ multi-step accumulator (opt-in under f45_enabled; preserves legacy when 0)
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
        "\t/* F46-03: GF_CMD_IRQ accumulator fixes best_fid=0 freeze, ta_rc_err poison & 0xffffffff garbage */\n"
        "\tuint32_t step = 1;\n"
        "\tint32_t ta_rc = -1;\n"
        "\tint32_t ta_rc_err = 0;\n"
        "\tuint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0, extra = 0;\n"
        "\tuint32_t best_irq = 0, best_op = 0, best_mode = 0, best_grp = 0, best_fid = 0, best_rem = 0;\n"
        "\tbool have_best = false;\n"
        "\tstruct vayu_fp_f46_gf_irq_acc acc;\n"
        "\tvayu_fp_f46_gf_acc_init(&acc);\n"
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
        "\t\t\tvayu_fp_f46_gf_acc_feed(&acc, irq_type, op, mode, grp, fid, rem, ta_rc);\n"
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
        "\tif (ta_f46_cfg.f45_enabled) {\n"
        "\t\tuint32_t final_irq = 0, final_fid = 0;\n"
        "\t\tint32_t final_rc = ta_rc;\n"
        "\t\tenum vayu_fp_f46_gf_outcome out = vayu_fp_f46_gf_acc_finalize(&acc, &final_irq, &final_fid, &final_rc);\n"
        "\t\tif (out == VAYU_FP_F46_GF_GARBAGE && err == 0) {\n"
        "\t\t\terr = EIO;\n"
        "\t\t}\n"
        "\t\tif (irq_type_out) *irq_type_out = final_irq;\n"
        "\t\tif (op_out) *op_out = acc.op;\n"
        "\t\tif (mode_out) *mode_out = acc.mode;\n"
        "\t\tif (group_out) *group_out = acc.grp;\n"
        "\t\tif (finger_out) *finger_out = final_fid;\n"
        "\t\tif (samples_rem_out) *samples_rem_out = acc.rem;\n"
        "\t\tif (ta_rc_out) *ta_rc_out = final_rc;\n"
        "\t\treturn err;\n"
        "\t}\n"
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
    text, c = apply_replace_any(
        text,
        TA_C_MARKERS[4],
        [(old_gf_irq, new_gf_irq)],
        "vayu_fp_ta.c vayu_fp_ta_gf_irq accumulator",
    )
    edits += c

    # 2h. Add vayu_fp_ta_gf_recal_fdt() before ta_gf_run_step()
    recal_fn = (
        "/* F46-03: invalidate stale gf_fdt_base.so and recalibrate FDT on clean air */\n"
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
        TA_C_MARKERS[5],
        [(
            "static int\n"
            "ta_gf_run_step(int step)\n",
            recal_fn + "static int\n"
            "ta_gf_run_step(int step)\n",
        )],
        "vayu_fp_ta.c vayu_fp_ta_gf_recal_fdt",
    )
    edits += c

    # 2i. Mark ta_gf_bringup_done in ta_gf_bringup_real()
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
        "vayu_fp_ta.c mark ta_gf_bringup_done",
    )
    edits += c

    # 2j. In vayu_fp_ta_stage(): run ta_gf_bringup_real() even when lookup finds already-loaded gfvayu (app 0x3)
    text, c = apply_replace_any(
        text,
        TA_C_MARKERS[6],
        [(
            "\tif (ta_ioctl_lookup(&lookup) != 0) {\n"
            "\t\tuint32_t started_id = 0;\n"
            "\t\tif (ta_start_enabled && ta_load_start(&started_id) == 0 && started_id != 0) {\n"
            "\t\t\tlookup.app_id = started_id;\n"
            "\t\t\tlookup.status = 0;\n"
            "\t\t\terror = 0;\n"
            "\t\t} else {\n"
            "\t\t\terror = lookup.status != 0 ? lookup.status : EIO;\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t}\n",
            "\tif (ta_ioctl_lookup(&lookup) != 0) {\n"
            "\t\tuint32_t started_id = 0;\n"
            "\t\tif (ta_start_enabled && ta_load_start(&started_id) == 0 && started_id != 0) {\n"
            "\t\t\tlookup.app_id = started_id;\n"
            "\t\t\tlookup.status = 0;\n"
            "\t\t\terror = 0;\n"
            "\t\t} else if (ta_f46_cfg.bio_ta_enabled && ta_qsee_app_arg != 0) {\n"
            "\t\t\tta_app_id = ta_qsee_app_arg;\n"
            "\t\t\tlookup.app_id = ta_qsee_app_arg;\n"
            "\t\t\tlookup.status = 0;\n"
            "\t\t\terror = 0;\n"
            "\t\t\tnote(\"stage(f46): adopted explicit app_id=%#x\\n\", ta_app_id);\n"
            "\t\t} else {\n"
            "\t\t\terror = lookup.status != 0 ? lookup.status : EIO;\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t}\n"
            "\t/* F46-03: ensure bringup runs for already-loaded gfvayu (e.g. app 0x3) */\n"
            "\tif (ta_f46_cfg.bio_ta_enabled && ta_app_id != 0 && ta_gf_real_enabled && !ta_gf_bringup_done) {\n"
            "\t\tta_gf_bringup_real();\n"
            "\t}\n",
        )],
        "vayu_fp_ta.c vayu_fp_ta_stage bringup for app 0x3",
    )
    edits += c

    # 2k. In vayu_fp_ta_init(): parse vayu_fp_bio_ta / vayu_fp_f45 / vayu_f45 / vayu_f46 / vayu_fp_fdt_recal
    #     and auto-arm gfvayu TA defaults under vayu_fp_bio_ta=1 (explicit =0 ALWAYS wins)
    f46_ta_init = (
        "\t/* F46-03: parse vayu_fp_bio_ta + vayu_fp_f45 with explicit =0 override */\n"
        "\t{\n"
        "\t\tstruct vayu_fp_f46_boot_inputs fin;\n"
        "\t\tuint32_t tmp = 0;\n"
        "\t\tmemset(&fin, 0, sizeof(fin));\n"
        "\t\tfin.has_f46 = PE_parse_boot_argn(\"vayu_f46\", &fin.f46, sizeof(fin.f46));\n"
        "\t\tfin.has_f45 = PE_parse_boot_argn(\"vayu_f45\", &fin.f45, sizeof(fin.f45));\n"
        "\t\tfin.has_fp_f45 = PE_parse_boot_argn(\"vayu_fp_f45\", &fin.fp_f45, sizeof(fin.fp_f45));\n"
        "\t\tfin.has_fp_bio_ta = PE_parse_boot_argn(\"vayu_fp_bio_ta\", &fin.fp_bio_ta, sizeof(fin.fp_bio_ta));\n"
        "\t\tfin.has_fdt_recal = PE_parse_boot_argn(\"vayu_fp_fdt_recal\", &fin.fdt_recal, sizeof(fin.fdt_recal));\n"
        "\t\tvayu_fp_f46_resolve_cfg(&fin, &ta_f46_cfg);\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_qsee_app\", &tmp, sizeof(tmp)) && tmp != 0) {\n"
        "\t\t\tta_qsee_app_arg = tmp;\n"
        "\t\t} else if (PE_parse_boot_argn(\"vayu_fp_ta_app_id\", &tmp, sizeof(tmp)) && tmp != 0) {\n"
        "\t\t\tta_qsee_app_arg = tmp;\n"
        "\t\t}\n"
        "\t\tif (ta_f46_cfg.bio_ta_enabled) {\n"
        "\t\t\tuint32_t dummy = 0;\n"
        "\t\t\tif (!PE_parse_boot_argn(\"vayu_fp_ta_scm\", &dummy, sizeof(dummy))) ta_scm = true;\n"
        "\t\t\tif (!PE_parse_boot_argn(\"vayu_fp_ta_start\", &dummy, sizeof(dummy))) ta_start_enabled = true;\n"
        "\t\t\tif (!PE_parse_boot_argn(\"vayu_fp_ta_cmnlib\", &dummy, sizeof(dummy))) ta_start_cmnlib = true;\n"
        "\t\t\tif (!PE_parse_boot_argn(\"vayu_fp_gf_real\", &dummy, sizeof(dummy))) ta_gf_real_enabled = true;\n"
        "\t\t\tif (!PE_parse_boot_argn(\"vayu_fp_ta_region\", &dummy, sizeof(dummy))) ta_region = true;\n"
        "\t\t\tif (!PE_parse_boot_argn(\"vayu_fp_ta_load\", &dummy, sizeof(dummy))) ta_load = true;\n"
        "\t\t\tif (!PE_parse_boot_argn(\"vayu_fp_gpfile\", &dummy, sizeof(dummy))) ta_gpfile_mode = 2u;\n"
        "\t\t\tnote(\"f46: vayu_fp_bio_ta=1 armed gfvayu TA (scm=%d start=%d cmnlib=%d gf_real=%d region=%d gpfile=%u f45=%d)\\n\",\n"
        "\t\t\t    ta_scm ? 1 : 0, ta_start_enabled ? 1 : 0, ta_start_cmnlib ? 1 : 0,\n"
        "\t\t\t    ta_gf_real_enabled ? 1 : 0, ta_region ? 1 : 0, ta_gpfile_mode,\n"
        "\t\t\t    ta_f46_cfg.f45_enabled ? 1 : 0);\n"
        "\t\t}\n"
        "\t}\n"
    )
    text, c = apply_replace_any(
        text,
        TA_C_MARKERS[7],
        [(
            "\tif (ta_start_enabled && ta_scm && ta_start_pre_va == 0) {\n",
            f46_ta_init + "\tif (ta_start_enabled && ta_scm && ta_start_pre_va == 0) {\n",
        )],
        "vayu_fp_ta.c vayu_fp_ta_init F46 opt-in",
    )
    edits += c

    # 2l. Wire F45-01 debounced rising-edge + mandatory lift gate in ta_gf_auth() ('T'-group AUTH)
    f46_ta_gf_auth = (
        "\t/* F46-03: F45-01 debounced rising-edge + mandatory lift gate in ta_gf_auth */\n"
        "\tif (ta_f46_cfg.f45_enabled) {\n"
        "\t\tstruct vayu_fp_f46_irq_sm irq_sm;\n"
        "\t\tbool clean_idle_seen = false;\n"
        "\t\tif (!ta_f46_fdt_inited) {\n"
        "\t\t\tvayu_fp_f46_fdt_init(&ta_f46_fdt);\n"
        "\t\t\tta_f46_fdt_inited = true;\n"
        "\t\t}\n"
        "\t\tif (ta_irq_pin == 0) {\n"
        "\t\t\tgf->gf_result = -EBUSY;\n"
        "\t\t\treturn EBUSY;\n"
        "\t\t}\n"
        "\t\tvayu_fp_f46_irq_init(&irq_sm, ta_f46_cfg.lift_low_samples,\n"
        "\t\t    ta_f46_cfg.edge_high_samples, ta_f46_cfg.max_pre_drains, 5u);\n"
        "\t\t{\n"
        "\t\t\tuint64_t lift_dl = ta_now_us() + 400000ULL;\n"
        "\t\t\twhile (ta_now_us() < lift_dl && irq_sm.state != VAYU_FP_F46_IRQ_ARMED) {\n"
        "\t\t\t\tif (ta_gf_cancel_req != 0) {\n"
        "\t\t\t\t\tgf->gf_result = -ECANCELED;\n"
        "\t\t\t\t\treturn ECANCELED;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tenum vayu_fp_f46_irq_action act = vayu_fp_f46_irq_sample(&irq_sm, ta_irq_level());\n"
        "\t\t\t\tif (act == VAYU_FP_F46_ACT_DRAIN) {\n"
        "\t\t\t\t\tuint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;\n"
        "\t\t\t\t\tint32_t d_rc = 0;\n"
        "\t\t\t\t\t(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);\n"
        "\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\t\t\t} else if (act == VAYU_FP_F46_ACT_FAULT_BACKOFF) {\n"
        "\t\t\t\t\tif (ta_f46_cfg.fdt_auto_recal) {\n"
        "\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);\n"
        "\t\t\t\t\t\tvayu_fp_f46_fdt_note_recalibrated(&ta_f46_fdt);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tgf->gf_result = -EAGAIN;\n"
        "\t\t\t\t\treturn EAGAIN;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);\n"
        "\t\t\t}\n"
        "\t\t\tif (irq_sm.state == VAYU_FP_F46_IRQ_ARMED) {\n"
        "\t\t\t\tclean_idle_seen = true;\n"
        "\t\t\t\tvayu_fp_f46_fdt_note_clean_idle(&ta_f46_fdt);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif (ta_gf_op_id_on) {\n"
        "\t\t\tlck_mtx_lock(ta_lock);\n"
        "\t\t\top_id = ++ta_gf_op_id;\n"
        "\t\t\tlck_mtx_unlock(ta_lock);\n"
        "\t\t}\n"
        "\t\terror = vayu_fp_ta_gf_auth_start(gf->gf_group, op_id, &ta_rc);\n"
        "\t\tgf->gf_ta_result = ta_rc;\n"
        "\t\tif (error != 0) {\n"
        "\t\t\tgf->gf_result = -error;\n"
        "\t\t\treturn error;\n"
        "\t\t}\n"
        "\t\tdeadline = ta_now_us() + (uint64_t)timeout_ms * 1000ull;\n"
        "\t\twhile (ta_now_us() < deadline) {\n"
        "\t\t\tif (ta_gf_cancel_req != 0) {\n"
        "\t\t\t\tresult = ECANCELED;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\tenum vayu_fp_f46_irq_action act = vayu_fp_f46_irq_sample(&irq_sm, ta_irq_level());\n"
        "\t\t\tif (act == VAYU_FP_F46_ACT_NONE) {\n"
        "\t\t\t\tdelay_for_interval(TA_IRQ_POLL_US, NSEC_PER_USEC);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tif (act == VAYU_FP_F46_ACT_FAULT_BACKOFF) {\n"
        "\t\t\t\tif (ta_f46_cfg.fdt_auto_recal) {\n"
        "\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);\n"
        "\t\t\t\t\tvayu_fp_f46_fdt_note_recalibrated(&ta_f46_fdt);\n"
        "\t\t\t\t}\n"
        "\t\t\t\tresult = EAGAIN;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\tif (act == VAYU_FP_F46_ACT_DRAIN) {\n"
        "\t\t\t\tuint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;\n"
        "\t\t\t\tint32_t d_rc = 0;\n"
        "\t\t\t\t(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);\n"
        "\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tuint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0;\n"
        "\t\t\terror = vayu_fp_ta_gf_irq(&irq_type, &op, &mode, &grp, &fid, &rem, &ta_rc);\n"
        "\t\t\tgf->gf_irq = irq_type;\n"
        "\t\t\tgf->gf_step = rem;\n"
        "\t\t\tgf->gf_ta_result = ta_rc;\n"
        "\t\t\tif (error != 0 || irq_type == 0xffffffffu || fid == 0xffffffffu) {\n"
        "\t\t\t\tvayu_fp_f46_irq_require_lift(&irq_sm);\n"
        "\t\t\t\tdelay_for_interval(15, NSEC_PER_MSEC);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tif ((irq_type & VAYU_FP_F46_GF_IRQ_IMAGE) == 0u) {\n"
        "\t\t\t\tvayu_fp_f46_irq_require_lift(&irq_sm);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tif (ta_rc == 0 && vayu_fp_f46_finger_id_valid(fid)) {\n"
        "\t\t\t\tvayu_fp_f46_fdt_note_clean_idle(&ta_f46_fdt);\n"
        "\t\t\t\tgf->gf_finger = fid;\n"
        "\t\t\t\tif (grp != 0) gf->gf_group = grp;\n"
        "\t\t\t\tgf->gf_result = 0;\n"
        "\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\t\t\t(void)ta_wait_irq_low(400);\n"
        "\t\t\t\treturn 0;\n"
        "\t\t\t}\n"
        "\t\t\tif (ta_rc == VAYU_FP_F46_GF_ERR_NOT_MATCH) {\n"
        "\t\t\t\tbool accept = vayu_fp_f46_fdt_accept_mismatch(&ta_f46_fdt,\n"
        "\t\t\t\t    ta_now_us(), clean_idle_seen, 0u);\n"
        "\t\t\t\tclean_idle_seen = false;\n"
        "\t\t\t\tif (!accept && ta_f46_cfg.fdt_auto_recal) {\n"
        "\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);\n"
        "\t\t\t\t\tvayu_fp_f46_fdt_note_recalibrated(&ta_f46_fdt);\n"
        "\t\t\t\t\tresult = EAGAIN;\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\t\t\t(void)ta_wait_irq_low(400);\n"
        "\t\t\t\tgf->gf_finger = 0;\n"
        "\t\t\t\tgf->gf_result = -ENOENT;\n"
        "\t\t\t\treturn ENOENT;\n"
        "\t\t\t}\n"
        "\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\t\tvayu_fp_f46_irq_require_lift(&irq_sm);\n"
        "\t\t\tif (ta_gf_op_id_on) {\n"
        "\t\t\t\tlck_mtx_lock(ta_lock);\n"
        "\t\t\t\top_id = ++ta_gf_op_id;\n"
        "\t\t\t\tlck_mtx_unlock(ta_lock);\n"
        "\t\t\t}\n"
        "\t\t\tif (vayu_fp_ta_gf_auth_start(gf->gf_group, op_id, &ta_rc) != 0) break;\n"
        "\t\t}\n"
        "\t\t(void)vayu_fp_ta_gf_cancel(NULL);\n"
        "\t\tgf->gf_result = -result;\n"
        "\t\treturn result;\n"
        "\t}\n"
    )
    text, c = apply_replace_any(
        text,
        TA_C_MARKERS[8],
        [(
            "\tta_gf_cancel_req = 0;\n"
            "\tif (ta_gf_f15 >= 2u) {\n",
            "\tta_gf_cancel_req = 0;\n" + f46_ta_gf_auth + "\tif (ta_gf_f15 >= 2u) {\n",
        )],
        "vayu_fp_ta.c ta_gf_auth F45 debounced SM",
    )
    edits += c

    check_brace_balance(text, "bsd/dev/vayu_fp_ta.c")
    return text, edits


# =============================================================================
# 3. iOS 27 vayu-shared/bsd/dev/vayu_fp.c
# =============================================================================

FP_C_MARKERS = (
    "/* F46-03: 'P'-group 120B ABI + F45-01 safety logic */",
    "/* F46-03: 'P'-group biometric TA + F45-01 safety state */",
    "/* F46-03: tz_only skips TZ-owned SE3 MMIO while preserving GPIO 37/120 + ldoa17 */",
    "/* F46-03: 2-sample debounced rising-edge-only IRQ filter */",
    "/* F46-03: reject all-0x00 / all-0xFF dead-bus SPI capture */",
    "/* F46-03: full 'P'-group 120-byte struct vayu_fp_info biometric ioctl face */",
    "/* F46-03: dispatch 'P'-group biometric ioctls when opt-in active */",
    "/* F46-03: parse vayu_fp_bio_ta + vayu_fp_f45 + vayu_fp_tz_only (default OFF) */",
)


FP_BIO_P_GROUP_BLOCK = """/* F46-03: full 'P'-group 120-byte struct vayu_fp_info biometric ioctl face */

static bool
fp_bio_opened(uint32_t magic, uint32_t version, const char *what)
{
	if (magic != VAYU_FP_MAGIC || version != VAYU_FP_VERSION) {
		note("bio(%s): magic %#x version %u != (%#x, %u)\\n", what, magic, version,
		    VAYU_FP_MAGIC, VAYU_FP_VERSION);
		return false;
	}
	return true;
}

static bool
fp_bio_ta_ensure(void)
{
	struct vayu_fp_ta_state st;

	if (vayu_fp_ta_ready()) {
		return true;
	}
	if (!fp_f46_cfg.bio_ta_enabled || fp_level < 2u) {
		return false;
	}
	if (fp_bio_ta_tried) {
		return vayu_fp_ta_ready();
	}
	lck_mtx_lock(fp_bio_cmd_lock);
	if (!vayu_fp_ta_ready() && !fp_bio_ta_tried) {
		fp_bio_ta_tried = true;
		memset(&st, 0, sizeof(st));
		int err = vayu_fp_ta_stage(&st);
		note("bio: vayu_fp_bio_ta=1 lazy stage -> err=%d ready=%u app=%#x note=%s\\n",
		    err, st.ts_ready, st.ts_app_id, st.ts_note);
	}
	lck_mtx_unlock(fp_bio_cmd_lock);
	return vayu_fp_ta_ready();
}

static int
fp_bio_irq_level(void)
{
	return fp_irq_pin != 0 &&
	    (*(volatile uint32_t *)(fp_irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;
}

static bool
fp_bio_wait_irq_low(uint32_t timeout_ms)
{
	uint64_t deadline;

	if (fp_irq_pin == 0) {
		return false;
	}
	deadline = fp_now_us() + (uint64_t)(timeout_ms != 0 ? timeout_ms : 400u) * 1000ULL;
	for (;;) {
		if (fp_gf_cancel_req != 0) {
			return false;
		}
		if (fp_bio_irq_level() == 0) {
			return true;
		}
		if (fp_now_us() >= deadline) {
			return false;
		}
		delay_for_interval(2000u, NSEC_PER_USEC);
	}
}

static bool
fp_bio_wait_irq_rising(uint32_t timeout_ms, bool allow_high)
{
	uint64_t deadline;
	int prev;

	if (fp_irq_pin == 0) {
		return false;
	}
	deadline = fp_now_us() + (uint64_t)(timeout_ms != 0 ? timeout_ms : 4000u) * 1000ULL;
	prev = fp_bio_irq_level();
	if (allow_high && prev != 0) {
		return true;
	}
	for (;;) {
		int lvl;

		if (fp_gf_cancel_req != 0) {
			return false;
		}
		lvl = fp_bio_irq_level();
		if (lvl != 0 && prev == 0) {
			return true;
		}
		prev = lvl;
		if (fp_now_us() >= deadline) {
			return false;
		}
		delay_for_interval(2000u, NSEC_PER_USEC);
	}
}

static void
fp_bio_auth_release(int pid)
{
	if (pid == 0) {
		return;
	}
	lck_mtx_lock(fp_lock);
	if (fp_auth_owner == pid) {
		fp_auth_owner = 0;
	}
	lck_mtx_unlock(fp_lock);
}

static int
fp_bio_p_info(struct vayu_fp_info *info)
{
	struct vayu_fp_ta_state ta;
	struct vayu_fp_f46_info_inputs in;

	if (!fp_bio_opened(info->magic, info->version, "info")) {
		return EINVAL;
	}
	(void)fp_bio_ta_ensure();
	memset(&ta, 0, sizeof(ta));
	vayu_fp_ta_state_get(&ta);

	memset(&in, 0, sizeof(in));
	lck_mtx_lock(fp_lock);
	in.level = fp_level;
	in.se_ready = fp_se_ready;
	in.tz_only = fp_f46_cfg.tz_only;
	in.irq_pin_mapped = (fp_irq_pin != 0);
	in.irq_poll_active = (fp_irq_poll != 0 && fp_irq_pin != 0);
	in.ta_ready = (ta.ts_ready != 0);
	in.gf_real_enabled = vayu_fp_ta_gf_real_enabled();
	in.gf_sensor_ready = vayu_fp_ta_gf_sensor_ready();
	in.enrolled = fp_bio_enrolled;
	in.transfers = fp_xfers;
	in.faults = fp_bio_faults;
	in.chip_id = 0;
	in.ta_version = ta.ts_version;
	lck_mtx_unlock(fp_lock);

	vayu_fp_f46_bio_info_fill(&in, info);
	snprintf(info->detail, sizeof(info->detail), "i27 ta=%s app=%#x irq=%d f45=%d",
	    ta.ts_ready != 0 ? "up" : "down", ta.ts_app_id,
	    in.irq_pin_mapped ? 1 : 0, fp_f46_cfg.f45_enabled ? 1 : 0);
	return 0;
}

static int
fp_bio_p_ids(struct vayu_fp_ids *ids)
{
	uint32_t fids[VAYU_FP_MAX_FINGERS];
	uint32_t cnt = 0;
	int32_t ta_rc = -1;
	int error;

	if (!fp_bio_opened(ids->magic, ids->version, "ids")) {
		return EINVAL;
	}
	if (!fp_bio_ta_ensure() || !vayu_fp_ta_gf_real_enabled()) {
		return ENOTCONN;
	}
	memset(fids, 0, sizeof(fids));
	error = vayu_fp_ta_gf_enumerate(fids, VAYU_FP_MAX_FINGERS, &cnt, &ta_rc);
	if (error != 0) {
		note("bio(ids): enumerate err=%d ta_rc=%d\\n", error, ta_rc);
		return error;
	}
	ids->magic = VAYU_FP_MAGIC;
	ids->version = VAYU_FP_VERSION;
	ids->count = cnt > VAYU_FP_MAX_FINGERS ? VAYU_FP_MAX_FINGERS : cnt;
	lck_mtx_lock(fp_lock);
	fp_bio_enrolled = ids->count;
	lck_mtx_unlock(fp_lock);
	for (uint32_t i = 0; i < ids->count; i++) {
		ids->fingers[i].finger_id = fids[i];
		ids->fingers[i].flags = VAYU_FP_ID_ENROLLED;
		ids->fingers[i].created = 0;
		ids->fingers[i].name[0] = 0;
	}
	return 0;
}

static int
fp_bio_p_enroll(struct vayu_fp_enroll *enroll, int pid)
{
	int32_t ta_rc = -1;
	uint32_t wanted;
	int error;

	if (!fp_bio_opened(enroll->magic, enroll->version, "enroll")) {
		return EINVAL;
	}
	if (!fp_bio_ta_ensure() || !vayu_fp_ta_gf_real_enabled()) {
		enroll->result = -ENOTCONN;
		return ENOTCONN;
	}
	lck_mtx_lock(fp_lock);
	if (fp_bio_owner != 0 && fp_bio_owner != pid) {
		lck_mtx_unlock(fp_lock);
		enroll->result = -EBUSY;
		return EBUSY;
	}
	if (enroll->action == VAYU_FP_ENROLL_START) {
		fp_bio_owner = pid;
	}
	lck_mtx_unlock(fp_lock);

	enroll->magic = VAYU_FP_MAGIC;
	enroll->version = VAYU_FP_VERSION;
	wanted = enroll->samples_wanted;

	if (enroll->action == VAYU_FP_ENROLL_START) {
		fp_gf_cancel_req = 0;
		fp_gf_enroll_fid = 0;
		fp_gf_enroll_done = 0;
		error = vayu_fp_ta_gf_enroll_start(0, &ta_rc);
		if (error != 0) {
			enroll->result = -error;
			lck_mtx_lock(fp_lock);
			fp_bio_owner = 0;
			lck_mtx_unlock(fp_lock);
			return error;
		}
		enroll->finger_id = 0;
		enroll->samples_done = 0;
		enroll->result = 0;
		return 0;
	}

	if (enroll->action == VAYU_FP_ENROLL_STEP) {
		uint64_t end_us = fp_now_us() + 4500000ULL;
		struct vayu_fp_f46_irq_sm irq_sm;
		bool allow_high = true;

		if (fp_irq_pin == 0) {
			enroll->result = -ENXIO;
			return ENXIO;
		}
		vayu_fp_f46_irq_init(&irq_sm, fp_f46_cfg.lift_low_samples,
		    fp_f46_cfg.edge_high_samples, fp_f46_cfg.max_pre_drains, 5u);
		while (fp_now_us() < end_us) {
			if (fp_gf_cancel_req != 0) {
				enroll->result = -ECANCELED;
				return ECANCELED;
			}
			if (fp_f46_cfg.f45_enabled) {
				enum vayu_fp_f46_irq_action act = vayu_fp_f46_irq_sample(&irq_sm, fp_bio_irq_level());
				if (act == VAYU_FP_F46_ACT_NONE) {
					delay_for_interval(2000u, NSEC_PER_USEC);
					continue;
				}
				if (act == VAYU_FP_F46_ACT_DRAIN) {
					uint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;
					int32_t d_rc = 0;
					(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);
					delay_for_interval(10, NSEC_PER_MSEC);
					continue;
				}
				if (act == VAYU_FP_F46_ACT_FAULT_BACKOFF) {
					enroll->result = -EAGAIN;
					return EAGAIN;
				}
			} else {
				uint32_t rem_ms = (uint32_t)((end_us - fp_now_us()) / 1000ULL);
				if (rem_ms == 0) {
					break;
				}
				bool fired = fp_bio_wait_irq_rising(rem_ms > 1000u ? 1000u : rem_ms, allow_high);
				allow_high = false;
				if (!fired) {
					continue;
				}
			}
			uint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0;
			error = vayu_fp_ta_gf_irq(&irq_type, &op, &mode, &grp, &fid, &rem, &ta_rc);
			if (error != 0 || ta_rc != 0 || (irq_type & VAYU_FP_F46_GF_IRQ_IMAGE) == 0u ||
			    irq_type == 0xffffffffu || fid == 0xffffffffu) {
				vayu_fp_f46_irq_require_lift(&irq_sm);
				delay_for_interval(50, NSEC_PER_MSEC);
				continue;
			}
			if (!vayu_fp_f46_finger_id_valid(fid) && fp_gf_enroll_fid == 0) {
				vayu_fp_f46_irq_require_lift(&irq_sm);
				delay_for_interval(80, NSEC_PER_MSEC);
				continue;
			}
			if (vayu_fp_f46_finger_id_valid(fid)) {
				fp_gf_enroll_fid = fid;
			}
			if (wanted != 0 && rem <= wanted) {
				fp_gf_enroll_done = wanted - rem;
				enroll->samples_wanted = wanted;
			} else {
				fp_gf_enroll_done++;
				enroll->samples_wanted = fp_gf_enroll_done + rem;
			}
			enroll->finger_id = fp_gf_enroll_fid;
			enroll->samples_done = fp_gf_enroll_done;
			enroll->result = 0;
			return 0;
		}
		enroll->result = -EAGAIN;
		return EAGAIN;
	}

	if (enroll->action == VAYU_FP_ENROLL_FINISH) {
		uint32_t fid = enroll->finger_id != 0 ? enroll->finger_id : fp_gf_enroll_fid;
		memset(enroll->token, 0, sizeof(enroll->token));
		error = vayu_fp_ta_gf_enroll_save(0, fid, enroll->token, &ta_rc);
		enroll->finger_id = fid;
		enroll->result = error != 0 ? -error : 0;
		lck_mtx_lock(fp_lock);
		fp_bio_owner = 0;
		if (error == 0 && fp_bio_enrolled < VAYU_FP_MAX_FINGERS) {
			fp_bio_enrolled++;
		}
		lck_mtx_unlock(fp_lock);
		return error;
	}

	fp_gf_cancel_req = 1;
	(void)vayu_fp_ta_gf_cancel(&ta_rc);
	lck_mtx_lock(fp_lock);
	fp_bio_owner = 0;
	lck_mtx_unlock(fp_lock);
	enroll->result = 0;
	return 0;
}

static int
fp_bio_p_auth(struct vayu_fp_auth *auth, int pid)
{
	int32_t ta_rc = -1;
	uint32_t wait_ms;
	uint64_t op_id;
	int error;

	if (!fp_bio_opened(auth->magic, auth->version, "auth")) {
		return EINVAL;
	}
	auth->magic = VAYU_FP_MAGIC;
	auth->version = VAYU_FP_VERSION;
	auth->finger_id = 0;

	if (!fp_bio_ta_ensure() || !vayu_fp_ta_gf_real_enabled()) {
		auth->result = -ENOTCONN;
		return ENOTCONN;
	}
	if (fp_irq_pin == 0) {
		auth->result = -ENXIO;
		return ENXIO;
	}

	lck_mtx_lock(fp_lock);
	if (fp_bio_owner != 0 || (fp_auth_owner != 0 && fp_auth_owner != pid)) {
		lck_mtx_unlock(fp_lock);
		auth->result = -EBUSY;
		return EBUSY;
	}
	fp_auth_owner = pid;
	op_id = ++fp_gf_op_id;
	lck_mtx_unlock(fp_lock);

	wait_ms = auth->timeout_ms != 0 ? auth->timeout_ms : 5000u;
	fp_gf_cancel_req = 0;
	auth->result = -EAGAIN;

	if (fp_f46_cfg.f45_enabled) {
		struct vayu_fp_f46_irq_sm irq_sm;
		uint64_t end_us = fp_now_us() + (uint64_t)wait_ms * 1000ULL;
		bool clean_idle_seen = false;

		if (!fp_f46_fdt_inited) {
			vayu_fp_f46_fdt_init(&fp_f46_fdt);
			fp_f46_fdt_inited = true;
		}
		vayu_fp_f46_irq_init(&irq_sm, fp_f46_cfg.lift_low_samples,
		    fp_f46_cfg.edge_high_samples, fp_f46_cfg.max_pre_drains, 5u);

		/* Mandatory lift / clean-air idle settle before arming AUTH_START */
		{
			uint64_t lift_deadline = fp_now_us() + 400000ULL;
			while (fp_now_us() < lift_deadline && irq_sm.state != VAYU_FP_F46_IRQ_ARMED) {
				if (fp_gf_cancel_req != 0) {
					auth->result = -ECANCELED;
					fp_bio_auth_release(pid);
					return 0;
				}
				enum vayu_fp_f46_irq_action act = vayu_fp_f46_irq_sample(&irq_sm, fp_bio_irq_level());
				if (act == VAYU_FP_F46_ACT_DRAIN) {
					uint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;
					int32_t d_rc = 0;
					(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);
					(void)vayu_fp_ta_gf_cancel(NULL);
				} else if (act == VAYU_FP_F46_ACT_FAULT_BACKOFF) {
					note("auth(f46/f45): GPIO %u stuck HIGH on idle air -> FDT recal/backoff (0 phantom ENOENT)\\n",
					    fp_gpio_irq);
					if (fp_f46_cfg.fdt_auto_recal) {
						(void)vayu_fp_ta_gf_recal_fdt(NULL);
						vayu_fp_f46_fdt_note_recalibrated(&fp_f46_fdt);
					}
					auth->result = -EAGAIN;
					fp_bio_auth_release(pid);
					return 0;
				}
				delay_for_interval(10, NSEC_PER_MSEC);
			}
			if (irq_sm.state == VAYU_FP_F46_IRQ_ARMED) {
				clean_idle_seen = true;
				vayu_fp_f46_fdt_note_clean_idle(&fp_f46_fdt);
			}
		}

		error = vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc);
		if (error != 0) {
			auth->result = -error;
			fp_bio_auth_release(pid);
			return error;
		}

		while (fp_now_us() < end_us) {
			if (fp_gf_cancel_req != 0) {
				auth->result = -ECANCELED;
				break;
			}
			enum vayu_fp_f46_irq_action act = vayu_fp_f46_irq_sample(&irq_sm, fp_bio_irq_level());
			if (act == VAYU_FP_F46_ACT_NONE) {
				delay_for_interval(2000u, NSEC_PER_USEC);
				continue;
			}
			if (act == VAYU_FP_F46_ACT_FAULT_BACKOFF) {
				if (fp_f46_cfg.fdt_auto_recal) {
					(void)vayu_fp_ta_gf_recal_fdt(NULL);
					vayu_fp_f46_fdt_note_recalibrated(&fp_f46_fdt);
				}
				auth->result = -EAGAIN;
				break;
			}
			if (act == VAYU_FP_F46_ACT_DRAIN) {
				uint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;
				int32_t d_rc = 0;
				(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);
				delay_for_interval(10, NSEC_PER_MSEC);
				continue;
			}
			/* Genuine 2-sample debounced rising edge */
			uint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0;
			int gerr = vayu_fp_ta_gf_irq(&irq_type, &op, &mode, &grp, &fid, &rem, &ta_rc);
			if (gerr != 0 || irq_type == 0xffffffffu || fid == 0xffffffffu) {
				lck_mtx_lock(fp_lock);
				fp_bio_faults++;
				lck_mtx_unlock(fp_lock);
				vayu_fp_f46_irq_require_lift(&irq_sm);
				delay_for_interval(15, NSEC_PER_MSEC);
				continue;
			}
			if ((irq_type & VAYU_FP_F46_GF_IRQ_IMAGE) == 0u) {
				vayu_fp_f46_irq_require_lift(&irq_sm);
				continue;
			}
			if (ta_rc == 0 && vayu_fp_f46_finger_id_valid(fid)) {
				note("auth(f46/f45): REAL MATCH fid=%u grp=%u!\\n", fid, grp);
				vayu_fp_f46_fdt_note_clean_idle(&fp_f46_fdt);
				auth->finger_id = fid;
				auth->result = 0;
				(void)vayu_fp_ta_gf_cancel(NULL);
				(void)fp_bio_wait_irq_low(400);
				fp_bio_auth_release(pid);
				return 0;
			}
			if (ta_rc == VAYU_FP_F46_GF_ERR_NOT_MATCH) {
				bool accept = vayu_fp_f46_fdt_accept_mismatch(&fp_f46_fdt,
				    fp_now_us(), clean_idle_seen, 0u);
				clean_idle_seen = false;
				if (!accept && fp_f46_cfg.fdt_auto_recal) {
					note("auth(f46/f45): air-drift FDT storm -> recalibrating (suppressing phantom ENOENT)\\n");
					(void)vayu_fp_ta_gf_recal_fdt(NULL);
					vayu_fp_f46_fdt_note_recalibrated(&fp_f46_fdt);
					auth->result = -EAGAIN;
					break;
				}
				note("auth(f46/f45): genuine wrong finger (ta_rc=1064) -> -ENOENT + wait lift\\n");
				(void)vayu_fp_ta_gf_cancel(NULL);
				(void)fp_bio_wait_irq_low(400);
				auth->finger_id = 0;
				auth->result = -ENOENT;
				fp_bio_auth_release(pid);
				return 0;
			}
			/* Quality / non-match code (1094..1099, 1062): silent re-arm, NEVER -ENOENT */
			(void)vayu_fp_ta_gf_cancel(NULL);
			vayu_fp_f46_irq_require_lift(&irq_sm);
			lck_mtx_lock(fp_lock);
			op_id = ++fp_gf_op_id;
			lck_mtx_unlock(fp_lock);
			if (vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc) != 0) {
				break;
			}
		}
		(void)vayu_fp_ta_gf_cancel(NULL);
		fp_bio_auth_release(pid);
		return 0;
	}

	/* Non-F45 baseline bio_ta path */
	error = vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc);
	if (error != 0) {
		auth->result = -error;
		fp_bio_auth_release(pid);
		return error;
	}
	{
		uint64_t end_us = fp_now_us() + (uint64_t)wait_ms * 1000ULL;
		while (fp_now_us() < end_us) {
			if (fp_gf_cancel_req != 0) {
				auth->result = -ECANCELED;
				break;
			}
			uint32_t rem_ms = (uint32_t)((end_us - fp_now_us()) / 1000ULL);
			if (rem_ms == 0) {
				break;
			}
			if (!fp_bio_wait_irq_rising(rem_ms > 1000u ? 1000u : rem_ms, false)) {
				continue;
			}
			uint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0;
			if (vayu_fp_ta_gf_irq(&irq_type, &op, &mode, &grp, &fid, &rem, &ta_rc) == 0 &&
			    (irq_type & VAYU_FP_F46_GF_IRQ_IMAGE) != 0u) {
				if (ta_rc == 0 && vayu_fp_f46_finger_id_valid(fid)) {
					auth->finger_id = fid;
					auth->result = 0;
					(void)vayu_fp_ta_gf_cancel(NULL);
					fp_bio_auth_release(pid);
					return 0;
				}
				auth->finger_id = 0;
				auth->result = (ta_rc == VAYU_FP_F46_GF_ERR_NOT_MATCH) ? -ENOENT : -EIO;
				(void)vayu_fp_ta_gf_cancel(NULL);
				fp_bio_auth_release(pid);
				return 0;
			}
		}
	}
	(void)vayu_fp_ta_gf_cancel(NULL);
	fp_bio_auth_release(pid);
	return 0;
}

static int
fp_bio_p_cancel(struct vayu_fp_cancel *cancel)
{
	int32_t ta_rc = -1;
	int error = 0;

	if (!fp_bio_opened(cancel->magic, cancel->version, "cancel")) {
		return EINVAL;
	}
	cancel->magic = VAYU_FP_MAGIC;
	cancel->version = VAYU_FP_VERSION;
	fp_gf_cancel_req = 1;
	if (vayu_fp_ta_ready() && vayu_fp_ta_gf_real_enabled()) {
		error = vayu_fp_ta_gf_cancel(&ta_rc);
		if (fp_f46_cfg.f45_enabled && !fp_bio_wait_irq_low(5)) {
			uint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;
			int32_t d_rc = 0;
			(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);
		}
	}
	cancel->result = error != 0 ? -error : 0;
	return error;
}

static int
fp_bio_p_remove(struct vayu_fp_remove *remove)
{
	int32_t ta_rc = -1;
	int error;

	if (!fp_bio_opened(remove->magic, remove->version, "remove")) {
		return EINVAL;
	}
	remove->magic = VAYU_FP_MAGIC;
	remove->version = VAYU_FP_VERSION;
	if (!fp_bio_ta_ensure() || !vayu_fp_ta_gf_real_enabled()) {
		remove->result = -ENOTCONN;
		return ENOTCONN;
	}
	error = vayu_fp_ta_gf_remove(0, remove->finger_id, &ta_rc);
	remove->result = error != 0 ? -error : 0;
	return error;
}

static int
fp_bio_p_detect(struct vayu_fp_detect *detect)
{
	uint64_t deadline;
	struct vayu_fp_f46_irq_sm irq_sm;

	if (!fp_bio_opened(detect->magic, detect->version, "detect")) {
		return EINVAL;
	}
	detect->magic = VAYU_FP_MAGIC;
	detect->version = VAYU_FP_VERSION;
	if (fp_irq_pin == 0) {
		detect->result = -ENXIO;
		return ENXIO;
	}
	vayu_fp_f46_irq_init(&irq_sm, fp_f46_cfg.lift_low_samples,
	    fp_f46_cfg.edge_high_samples, fp_f46_cfg.max_pre_drains, 5u);
	deadline = fp_now_us() + (uint64_t)(detect->timeout_ms != 0 ? detect->timeout_ms : 1000u) * 1000ULL;
	while (fp_now_us() < deadline) {
		if (vayu_fp_f46_irq_sample(&irq_sm, fp_bio_irq_level()) == VAYU_FP_F46_ACT_CAPTURE) {
			detect->result = 1;
			return 0;
		}
		delay_for_interval(2000u, NSEC_PER_USEC);
	}
	detect->result = 0;
	return 0;
}

static int
fp_bio_p_dispatch(u_long cmd, caddr_t data, int pid)
{
	if (!fp_f46_cfg.bio_ta_enabled) {
		/* F45-01 active without bio_ta=1: honest ENOTCONN (never phantom ENOENT or ENOTTY) */
		return ENOTCONN;
	}
	switch (cmd) {
	case VAYU_FP_IOC_BIO_INFO:
		return fp_bio_p_info((struct vayu_fp_info *)(void *)data);
	case VAYU_FP_IOC_BIO_IDS:
		return fp_bio_p_ids((struct vayu_fp_ids *)(void *)data);
	case VAYU_FP_IOC_BIO_ENROLL:
		return fp_bio_p_enroll((struct vayu_fp_enroll *)(void *)data, pid);
	case VAYU_FP_IOC_BIO_AUTH:
		return fp_bio_p_auth((struct vayu_fp_auth *)(void *)data, pid);
	case VAYU_FP_IOC_BIO_CANCEL:
		return fp_bio_p_cancel((struct vayu_fp_cancel *)(void *)data);
	case VAYU_FP_IOC_BIO_REMOVE:
		return fp_bio_p_remove((struct vayu_fp_remove *)(void *)data);
	case VAYU_FP_IOC_BIO_DETECT:
		return fp_bio_p_detect((struct vayu_fp_detect *)(void *)data);
	case VAYU_FP_IOC_BIO_CAPTURE:
		return EOPNOTSUPP;
	default:
		return ENOTTY;
	}
}

"""


def patch_i27_vayu_fp_c(text: str) -> Tuple[str, int]:
    edits = 0

    # 3a. Include <sys/vayu_fp_f46_logic.h>
    text, c = apply_replace_any(
        text,
        FP_C_MARKERS[0],
        [(
            "#include <sys/vayu_fp.h>\n"
            "#include <sys/vayu_fp_ta.h>             /* the trusted app's channel, bsd/dev/vayu_fp_ta.c */\n",
            "#include <sys/vayu_fp.h>\n"
            "#include <sys/vayu_fp_ta.h>             /* the trusted app's channel, bsd/dev/vayu_fp_ta.c */\n"
            "#include <sys/vayu_fp_f46_logic.h>      /* F46-03: 'P'-group 120B ABI + F45-01 safety logic */\n",
        )],
        "vayu_fp.c include",
    )
    edits += c

    # 3b. State vars + fp_bio_cmd_lock
    text, c = apply_replace_any(
        text,
        FP_C_MARKERS[1],
        [(
            "static uint32_t fp_dummy;                       /* vayu_fp_dummy=: clocks inside the capture's read frame */\n",
            "static uint32_t fp_dummy;                       /* vayu_fp_dummy=: clocks inside the capture's read frame */\n"
            "/* F46-03: 'P'-group biometric TA + F45-01 safety state */\n"
            "static struct vayu_fp_f46_cfg       fp_f46_cfg;\n"
            "static struct vayu_fp_f46_fdt_guard fp_f46_fdt;\n"
            "static bool fp_f46_fdt_inited;\n"
            "static bool fp_bio_ta_tried;\n"
            "static uint32_t fp_bio_enrolled;\n"
            "static uint64_t fp_bio_faults;\n"
            "static int fp_bio_owner;\n"
            "static int fp_auth_owner;\n"
            "static volatile int fp_gf_cancel_req;\n"
            "static uint32_t fp_gf_enroll_fid;\n"
            "static uint32_t fp_gf_enroll_done;\n"
            "static uint64_t fp_gf_op_id;\n",
        )],
        "vayu_fp.c F46 state vars",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        "static lck_mtx_t *const fp_bio_cmd_lock = &fp_bio_cmd_lock_storage;",
        [(
            "static LCK_MTX_DECLARE(fp_rst_lock_storage, &fp_lock_group);\n"
            "static lck_mtx_t *const fp_rst_lock = &fp_rst_lock_storage;\n",
            "static LCK_MTX_DECLARE(fp_rst_lock_storage, &fp_lock_group);\n"
            "static lck_mtx_t *const fp_rst_lock = &fp_rst_lock_storage;\n"
            "static LCK_MTX_DECLARE(fp_bio_cmd_lock_storage, &fp_lock_group);\n"
            "static lck_mtx_t *const fp_bio_cmd_lock = &fp_bio_cmd_lock_storage;\n",
        )],
        "vayu_fp.c fp_bio_cmd_lock",
    )
    edits += c

    # 3c. In fp_probe(): skip ONLY TZ-owned SE3 MMIO when tz_only is true, STILL map GPIO 37/120 + ldoa17!
    text, c = apply_replace_any(
        text,
        FP_C_MARKERS[2],
        [(
            "\tnote(\"probe: the SE at phys 0x%08llx (spi@88c000 = qupv3_se3_spi of QUP wrapper 0), read-only\\n\",\n"
            "\t    (unsigned long long)fp_se_phys);\n"
            "\tfp_se = ml_io_map((vm_offset_t)fp_se_phys, (vm_size_t)fp_se_size);\n",
            "\t/* F46-03: tz_only skips TZ-owned SE3 MMIO while preserving GPIO 37/120 + ldoa17 */\n"
            "\tif (fp_f46_cfg.tz_only) {\n"
            "\t\tnote(\"probe: skipped AP MMIO on TZ-owned SE3 0x%08llx (tz_only=1); resolving GPIO 37/120 pins\\n\",\n"
            "\t\t    (unsigned long long)fp_se_phys);\n"
            "\t\tfp_se = 0;\n"
            "\t\tgoto fp_probe_pins;\n"
            "\t}\n"
            "\tnote(\"probe: the SE at phys 0x%08llx (spi@88c000 = qupv3_se3_spi of QUP wrapper 0), read-only\\n\",\n"
            "\t    (unsigned long long)fp_se_phys);\n"
            "\tfp_se = ml_io_map((vm_offset_t)fp_se_phys, (vm_size_t)fp_se_size);\n",
        )],
        "vayu_fp.c fp_probe tz_only skip",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        "fp_probe_pins:\n",
        [(
            "\tfp_se_ready = true;\n"
            "\n"
            "\tif (fp_tile_scan != 0) {\n",
            "\tfp_se_ready = true;\n"
            "\n"
            "fp_probe_pins:\n"
            "\tif (fp_tile_scan != 0) {\n",
        )],
        "vayu_fp.c fp_probe_pins label",
    )
    edits += c

    # 3d. Debounced rising-edge-only filter in fp_irq_thread() under f45_enabled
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
        "\t/* F46-03: 2-sample debounced rising-edge-only IRQ filter */\n"
        "\tstruct vayu_fp_f46_irq_sm irq_sm;\n"
        "\tvayu_fp_f46_irq_init(&irq_sm, fp_f46_cfg.lift_low_samples,\n"
        "\t    fp_f46_cfg.edge_high_samples, fp_f46_cfg.max_pre_drains, 5u);\n"
        "\twhile (!fp_irq_stop) {\n"
        "\t\tbool level = (*(volatile uint32_t *)(fp_irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;\n"
        "\n"
        "\t\tif (fp_f46_cfg.f45_enabled) {\n"
        "\t\t\tenum vayu_fp_f46_irq_action act = vayu_fp_f46_irq_sample(&irq_sm, level ? 1 : 0);\n"
        "\t\t\tfp_irq_level = level;\n"
        "\t\t\tif (act == VAYU_FP_F46_ACT_CAPTURE) {\n"
        "\t\t\t\tnote(\"interrupt line rising edge (2-sample debounced)\\n\");\n"
        "\t\t\t\tfp_event_post(VAYU_FP_EVENT_IRQ, 1, NULL, 0);\n"
        "\t\t\t\tvayu_fp_f46_irq_require_lift(&irq_sm);\n"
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
        FP_C_MARKERS[3],
        [(old_irq_thr, new_irq_thr)],
        "vayu_fp.c fp_irq_thread debounce",
    )
    edits += c

    # 3e. Reject all-0x00 / all-0xFF dead-bus SPI frames in fp_read_sensor()
    text, c = apply_replace_any(
        text,
        FP_C_MARKERS[4],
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
            "\t\t/* F46-03: reject all-0x00 / all-0xFF dead-bus SPI capture */\n"
            "\t\tif (fp_f46_cfg.f45_enabled && vayu_fp_f46_buf_is_bus_garbage(frame + header, capacity)) {\n"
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
        "vayu_fp.c fp_read_sensor bus-garbage guard",
    )
    edits += c

    # 3f. Insert full 'P'-group biometric ioctl implementation before fp_ioctl()
    text, c = apply_replace_any(
        text,
        FP_C_MARKERS[5],
        [(
            "static int\n"
            "fp_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flag, __unused struct proc *p)\n",
            FP_BIO_P_GROUP_BLOCK +
            "static int\n"
            "fp_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flag, struct proc *p)\n",
        )],
        "vayu_fp.c 'P'-group biometric implementation",
    )
    edits += c

    # 3g. Wire 'P'-group dispatch inside fp_ioctl() default branch (default OFF -> legacy ENOTTY)
    text, c = apply_replace_any(
        text,
        FP_C_MARKERS[6],
        [(
            "\t\t{\n"
            "\t\t\tint error = fp_ioctl_common(cmd, data);\n"
            "\n"
            "\t\t\tif (error != ENOTTY) {\n"
            "\t\t\t\treturn error;\n"
            "\t\t\t}\n"
            "\t\t\tif (cmd == VAYU_FP_TA_IOC_BIO_INFO) {\n"
            "\t\t\t\treturn fp_ioctl_bio_info(data);\n"
            "\t\t\t}\n"
            "\t\t\treturn vayu_fp_ta_ioctl(cmd, data);\n"
            "\t\t}\n",
            "\t\t{\n"
            "\t\t\tint error;\n"
            "\t\t\t/* F46-03: dispatch 'P'-group biometric ioctls when opt-in active */\n"
            "\t\t\tif ((fp_f46_cfg.bio_ta_enabled || fp_f46_cfg.f45_enabled) &&\n"
            "\t\t\t    VAYU_FP_BIO_CMD_GROUP(cmd) == VAYU_FP_BIO_MAGIC) {\n"
            "\t\t\t\treturn fp_bio_p_dispatch(cmd, data, p != NULL ? proc_pid(p) : 0);\n"
            "\t\t\t}\n"
            "\t\t\terror = fp_ioctl_common(cmd, data);\n"
            "\n"
            "\t\t\tif (error != ENOTTY) {\n"
            "\t\t\t\treturn error;\n"
            "\t\t\t}\n"
            "\t\t\tif (cmd == VAYU_FP_TA_IOC_BIO_INFO) {\n"
            "\t\t\t\treturn fp_ioctl_bio_info(data);\n"
            "\t\t\t}\n"
            "\t\t\treturn vayu_fp_ta_ioctl(cmd, data);\n"
            "\t\t}\n",
        )],
        "vayu_fp.c fp_ioctl 'P'-group dispatch",
    )
    edits += c

    # 3h. Parse vayu_fp_bio_ta + vayu_fp_f45 + vayu_fp_tz_only in vayu_fp_init() (strict opt-in)
    f46_fp_init = (
        "\t/* F46-03: parse vayu_fp_bio_ta + vayu_fp_f45 + vayu_fp_tz_only (default OFF) */\n"
        "\t{\n"
        "\t\tstruct vayu_fp_f46_boot_inputs fin;\n"
        "\t\tuint32_t bio27_hw = 0;\n"
        "\t\tmemset(&fin, 0, sizeof(fin));\n"
        "\t\tfin.has_f46 = PE_parse_boot_argn(\"vayu_f46\", &fin.f46, sizeof(fin.f46));\n"
        "\t\tfin.has_f45 = PE_parse_boot_argn(\"vayu_f45\", &fin.f45, sizeof(fin.f45));\n"
        "\t\tfin.has_fp_f45 = PE_parse_boot_argn(\"vayu_fp_f45\", &fin.fp_f45, sizeof(fin.fp_f45));\n"
        "\t\tfin.has_fp_bio_ta = PE_parse_boot_argn(\"vayu_fp_bio_ta\", &fin.fp_bio_ta, sizeof(fin.fp_bio_ta));\n"
        "\t\tfin.has_fp_tz_only = PE_parse_boot_argn(\"vayu_fp_tz_only\", &fin.fp_tz_only, sizeof(fin.fp_tz_only));\n"
        "\t\tfin.has_fdt_recal = PE_parse_boot_argn(\"vayu_fp_fdt_recal\", &fin.fdt_recal, sizeof(fin.fdt_recal));\n"
        "\t\tvayu_fp_f46_resolve_cfg(&fin, &fp_f46_cfg);\n"
        "\t\tfp_level = 0;\n"
        "\t\tbool has_real_arg = PE_parse_boot_argn(\"vayu_fp_real\", &fp_level, sizeof(fp_level));\n"
        "\t\tif (!has_real_arg && fp_f46_cfg.bio_ta_enabled) {\n"
        "\t\t\tfp_level = 2;\n"
        "\t\t} else if ((!has_real_arg || fp_level == 0) && !has_real_arg &&\n"
        "\t\t    PE_parse_boot_argn(\"vayu_bio27_hw\", &bio27_hw, sizeof(bio27_hw)) && bio27_hw != 0) {\n"
        "\t\t\tfp_level = 1;\n"
        "\t\t}\n"
        "\t}\n"
    )
    text, c = apply_replace_any(
        text,
        FP_C_MARKERS[7],
        [
            (
                "\t/* F43-07: vayu_bio27_hw safe read-only alias (default 0; vayu_bio27=1 alone never touches QSEECOM) */\n"
                "\t{\n"
                "\t\tuint32_t bio27_hw = 0;\n"
                "\t\tfp_level = 0;\n"
                "\t\tbool has_real = PE_parse_boot_argn(\"vayu_fp_real\", &fp_level, sizeof(fp_level)) && fp_level != 0;\n"
                "\t\tif (!has_real && PE_parse_boot_argn(\"vayu_bio27_hw\", &bio27_hw, sizeof(bio27_hw)) && bio27_hw != 0) {\n"
                "\t\t\tfp_level = 1;\n"
                "\t\t}\n"
                "\t}\n",
                f46_fp_init,
            ),
            (
                "\tif (!vayu27_enabled() || !PE_parse_boot_argn(\"vayu_fp_real\", &fp_level, sizeof(fp_level)) || fp_level == 0) {\n",
                f46_fp_init + "\tif (!vayu27_enabled() || fp_level == 0) {\n",
            ),
        ],
        "vayu_fp.c vayu_fp_init opt-in boot-args",
    )
    edits += c

    # Auto-enable read-only fp_tile_scan=1 under vayu_fp_bio_ta=1 when tile_scan not explicitly given
    text, c = apply_replace_any(
        text,
        "/* F46-03: read-only TLMM tile scan default under bio_ta */",
        [(
            "\t(void)PE_parse_boot_argn(\"vayu_fp_tile_scan\", &fp_tile_scan, sizeof(fp_tile_scan));\n",
            "\t/* F46-03: read-only TLMM tile scan default under bio_ta */\n"
            "\tif (!PE_parse_boot_argn(\"vayu_fp_tile_scan\", &fp_tile_scan, sizeof(fp_tile_scan)) &&\n"
            "\t    fp_f46_cfg.bio_ta_enabled && (fp_irq_tile == 0 || fp_rst_tile == 0)) {\n"
            "\t\tfp_tile_scan = 1;\n"
            "\t}\n",
        )],
        "vayu_fp.c read-only tile scan default under bio_ta",
    )
    edits += c

    check_brace_balance(text, "bsd/dev/vayu_fp.c")
    return text, edits


# =============================================================================
# 4. Staged arm64e iOS 27 Userland Sources (vayu_biod.c, inject_bio.c, passcoded.m)
# =============================================================================

PTRAUTH_GUARD = (
    "/* F46-03: iOS 27 SM8150 arm64e PAC-return=0 compile guard */\n"
    "#if defined(__arm64e__) && defined(__has_feature)\n"
    "#if __has_feature(ptrauth_returns)\n"
    '#error "iOS 27 SM8150 arm64e binaries MUST be built with -fno-ptrauth-returns"\n'
    "#endif\n"
    "#endif\n"
)

BIOD_MARKERS = (
    "/* F46-03: iOS 27 SM8150 arm64e PAC-return=0 compile guard */",
    "/* F46-03: shared strict zero-phantom-ENOENT auth classifier */",
    "/* F46-03: reject 0xffffffff garbage finger_id */",
    "/* F46-03: NEVER convert transient/fatal/quality err to phantom -ENOENT */",
    "/* F46-03: recognize vayu_bio27 / vayu_fp_bio_ta / vayu_fp_f45 */",
    "/* F46-03: umbrella sleep_fix + f45 flag parsing with explicit =0 override */",
)


def patch_userland_vayu_biod(text: str) -> Tuple[str, int]:
    edits = 0

    text, c = apply_replace_any(
        text,
        BIOD_MARKERS[0],
        [(
            "#include <IOKit/IOKitLib.h>\n",
            PTRAUTH_GUARD + "#include <IOKit/IOKitLib.h>\n",
        )],
        "vayu_biod.c arm64e guard",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        BIOD_MARKERS[1],
        [(
            "#include \"hakios_bio.h\"\n"
            "#include \"vayu_fp.h\"\n",
            "#include \"hakios_bio.h\"\n"
            "#include \"vayu_fp.h\"\n"
            "#include \"vayu_fp_f46_logic.h\" /* F46-03: shared strict zero-phantom-ENOENT auth classifier */\n",
        )],
        "vayu_biod.c include vayu_fp_f46_logic.h",
    )
    edits += c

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
            "vayu_biod.c globals",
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
            "vayu_biod.c gFpF45Enabled",
        )
        edits += c

    text, c = apply_replace_any(
        text,
        BIOD_MARKERS[2],
        [
            (
                "\t\tif (answer.result == 0 && answer.finger_id != 0) {\n",
                "\t\t/* F46-03: reject 0xffffffff garbage finger_id */\n"
                "\t\tif (answer.result == 0 && vayu_fp_f46_finger_id_valid(answer.finger_id)) {\n",
            ),
            (
                "\t\tif (answer.result == 0 && vayu_fp_f45_finger_id_valid(answer.finger_id)) {\n",
                "\t\t/* F46-03: reject 0xffffffff garbage finger_id */\n"
                "\t\tif (answer.result == 0 && vayu_fp_f46_finger_id_valid(answer.finger_id)) {\n",
            ),
        ],
        "vayu_biod.c finger_id validation",
    )
    edits += c

    f46_classify = (
        "\t\t/* F46-03: NEVER convert transient/fatal/quality err to phantom -ENOENT */\n"
        "\t\tif (gFpF45Enabled || gBioSleepFix) {\n"
        "\t\t\tenum vayu_fp_f46_biod_action f46_act = vayu_fp_f46_biod_classify(\n"
        "\t\t\t    answer.result, answer.finger_id, extendEnroll, gBioSleepFix, &faults, 6u);\n"
        "\t\t\tif (f46_act == VAYU_FP_F46_BIOD_RETRY_SILENT) {\n"
        "\t\t\t\tbdlog(\"match(f46): transient err rc=%d -> silent retry %u/6 (cid=%llu)\",\n"
        "\t\t\t\t    answer.result, faults, (unsigned long long)targetCid);\n"
        "\t\t\t\tusleep(80 * 1000);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tif (f46_act == VAYU_FP_F46_BIOD_ABORT_QUIET) {\n"
        "\t\t\t\tbdlog(\"match(f46): fatal/exhausted err rc=%d (NOT a finger mismatch) -> BK_STATUS_CANCELLED (cid=%llu)\",\n"
        "\t\t\t\t    answer.result, (unsigned long long)targetCid);\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t\tif (f46_act == VAYU_FP_F46_BIOD_WAIT_AGAIN) {\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t}\n"
    )
    text, c = apply_replace_any(
        text,
        BIOD_MARKERS[3],
        [
            (
                "\t\tif (!extendEnroll && answer.result < 0 && answer.result != -EAGAIN &&\n"
                "\t\t    answer.result != -ECANCELED && answer.result != -ENOENT &&\n"
                "\t\t    answer.result != -ENODEV && answer.result != -EBADF) {\n",
                f46_classify +
                "\t\tif (!extendEnroll && answer.result < 0 && answer.result != -EAGAIN &&\n"
                "\t\t    answer.result != -ECANCELED && answer.result != -ENOENT &&\n"
                "\t\t    answer.result != -ENODEV && answer.result != -EBADF) {\n",
            ),
            (
                "\t\t/* F45-01: NEVER convert transient/fatal/quality err to phantom -ENOENT */\n",
                f46_classify +
                "\t\t/* F45-01: NEVER convert transient/fatal/quality err to phantom -ENOENT */\n",
            ),
        ],
        "vayu_biod.c zero-phantom-ENOENT classifier",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        BIOD_MARKERS[4],
        [
            (
                "\t\t\tlong own = boot_arg(\"vayu_biod\");\n"
                "\n"
                "\t\t\tif (own > 0 && level <= 0) {\n"
                "\t\t\t\tlevel = own;\n"
                "\t\t\t}\n",
                "\t\t\tlong own = boot_arg(\"vayu_biod\");\n"
                "\t\t\t/* F46-03: recognize vayu_bio27 / vayu_fp_bio_ta / vayu_fp_f45 */\n"
                "\t\t\tlong bio27 = boot_arg(\"vayu_bio27\");\n"
                "\t\t\tlong bio_ta = boot_arg(\"vayu_fp_bio_ta\");\n"
                "\t\t\tlong fp_f45 = boot_arg(\"vayu_fp_f45\");\n"
                "\n"
                "\t\t\tif (own > 0 && level <= 0) {\n"
                "\t\t\t\tlevel = own;\n"
                "\t\t\t}\n"
                "\t\t\tif (bio27 > 0 && level <= 0) {\n"
                "\t\t\t\tlevel = bio27;\n"
                "\t\t\t}\n"
                "\t\t\tif (bio_ta > 0 && level <= 0) {\n"
                "\t\t\t\tlevel = bio_ta;\n"
                "\t\t\t}\n"
                "\t\t\tif (fp_f45 > 0 && level <= 0) {\n"
                "\t\t\t\tlevel = fp_f45;\n"
                "\t\t\t}\n",
            ),
            (
                "\t\t\t/* F43-07: recognize vayu_bio27=1 */\n"
                "\t\t\tlong bio27 = boot_arg(\"vayu_bio27\");\n",
                "\t\t\t/* F46-03: recognize vayu_bio27 / vayu_fp_bio_ta / vayu_fp_f45 */\n"
                "\t\t\tlong bio27 = boot_arg(\"vayu_bio27\") > 0 ? boot_arg(\"vayu_bio27\") :\n"
                "\t\t\t    (boot_arg(\"vayu_fp_bio_ta\") > 0 ? boot_arg(\"vayu_fp_bio_ta\") : boot_arg(\"vayu_fp_f45\"));\n",
            ),
        ],
        "vayu_biod.c startup flags",
    )
    edits += c

    f46_biod_parse = (
        "\t\t/* F46-03: umbrella sleep_fix + f45 flag parsing with explicit =0 override */\n"
        "\t\t{\n"
        "\t\t\tstruct vayu_fp_f46_boot_inputs bin;\n"
        "\t\t\tstruct vayu_fp_f46_cfg bcfg;\n"
        "\t\t\tmemset(&bin, 0, sizeof(bin));\n"
        "\t\t\tbin.has_f46 = strstr(gBootArgs, \"vayu_f46=\") != NULL;\n"
        "\t\t\tbin.f46 = (uint32_t)(boot_arg(\"vayu_f46\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_f45 = strstr(gBootArgs, \"vayu_f45=\") != NULL;\n"
        "\t\t\tbin.f45 = (uint32_t)(boot_arg(\"vayu_f45\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_fp_f45 = strstr(gBootArgs, \"vayu_fp_f45=\") != NULL;\n"
        "\t\t\tbin.fp_f45 = (uint32_t)(boot_arg(\"vayu_fp_f45\") > 0 ? 1 : 0);\n"
        "\t\t\tbin.has_fp_bio_ta = strstr(gBootArgs, \"vayu_fp_bio_ta=\") != NULL;\n"
        "\t\t\tbin.fp_bio_ta = (uint32_t)(boot_arg(\"vayu_fp_bio_ta\") > 0 ? 1 : 0);\n"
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
        "\t\t\tvayu_fp_f46_resolve_cfg(&bin, &bcfg);\n"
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
        BIOD_MARKERS[5],
        [(
            "\t\t(void) mkdir(\"/private/var/db/vayu-fp-sfs\", 0700);\n",
            f46_biod_parse + "\t\t(void) mkdir(\"/private/var/db/vayu-fp-sfs\", 0700);\n",
        )],
        "vayu_biod.c boot-arg parsing",
    )
    edits += c

    check_brace_balance(text, "vayu_biod.c")
    return text, edits


INJECT_MARKERS = (
    "/* F46-03: iOS 27 SM8150 arm64e PAC-return=0 compile guard */",
    "/* F46-03: bio_mg_active i27 + bio_ta */",
    "/* F46-03: enabled i27 + bio_ta */",
    "/* F46-03: bio_driver_usable 'P'-group 120B ABI */",
)


def patch_userland_inject_bio(text: str) -> Tuple[str, int]:
    edits = 0

    text, c = apply_replace_any(
        text,
        INJECT_MARKERS[0],
        [(
            "#include <IOKit/IOKitLib.h>\n",
            PTRAUTH_GUARD + "#include <IOKit/IOKitLib.h>\n",
        )],
        "inject_bio.c arm64e guard",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        INJECT_MARKERS[1],
        [
            (
                "\tif (cached < 0) {\n"
                "\t\tcached = (boot_arg(\"vayu_bio\") > 0 && bio_mesa_present()) ? 1 : 0;\n"
                "\t}\n",
                "\tif (cached < 0) {\n"
                "\t\t/* F46-03: bio_mg_active i27 + bio_ta */\n"
                "\t\tcached = ((boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_bio27\") > 0 ||\n"
                "\t\t    boot_arg(\"vayu_fp_bio_ta\") > 0) && bio_mesa_present()) ? 1 : 0;\n"
                "\t}\n",
            ),
            (
                "\t\t/* F43-07: bio_mg_active vayu_bio27 */\n"
                "\t\tcached = ((boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_bio27\") > 0) && bio_mesa_present()) ? 1 : 0;\n",
                "\t\t/* F46-03: bio_mg_active i27 + bio_ta */\n"
                "\t\tcached = ((boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_bio27\") > 0 ||\n"
                "\t\t    boot_arg(\"vayu_fp_bio_ta\") > 0) && bio_mesa_present()) ? 1 : 0;\n",
            ),
        ],
        "inject_bio.c bio_mg_active",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        INJECT_MARKERS[2],
        [
            (
                "\tif (answer < 0) {\n"
                "\t\tanswer = boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_fp_real\") > 0;\n"
                "\t}\n",
                "\tif (answer < 0) {\n"
                "\t\t/* F46-03: enabled i27 + bio_ta */\n"
                "\t\tanswer = boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_bio27\") > 0 ||\n"
                "\t\t    boot_arg(\"vayu_fp_real\") > 0 || boot_arg(\"vayu_bio27_hw\") > 0 ||\n"
                "\t\t    boot_arg(\"vayu_fp_bio_ta\") > 0 || boot_arg(\"vayu_fp_f45\") > 0;\n"
                "\t}\n",
            ),
            (
                "\t\t/* F43-07: enabled vayu_bio27 */\n"
                "\t\tanswer = boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_bio27\") > 0 ||\n"
                "\t\t    boot_arg(\"vayu_fp_real\") > 0 || boot_arg(\"vayu_bio27_hw\") > 0;\n",
                "\t\t/* F46-03: enabled i27 + bio_ta */\n"
                "\t\tanswer = boot_arg(\"vayu_bio\") > 0 || boot_arg(\"vayu_bio27\") > 0 ||\n"
                "\t\t    boot_arg(\"vayu_fp_real\") > 0 || boot_arg(\"vayu_bio27_hw\") > 0 ||\n"
                "\t\t    boot_arg(\"vayu_fp_bio_ta\") > 0 || boot_arg(\"vayu_fp_f45\") > 0;\n",
            ),
        ],
        "inject_bio.c enabled()",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        INJECT_MARKERS[3],
        [
            (
                "\tif (boot_arg(\"vayu_fp_gf_real\") <= 0 && boot_arg(\"vayu_fp_real\") <= 0) {\n"
                "\t\treturn false;\n"
                "\t}\n"
                "\t/* f41-03: real struct vayu_fp_info ABI */\n"
                "\tif (boot_arg(\"vayu_bio_unlock_f41\") > 0) {\n",
                "\t/* F46-03: bio_driver_usable 'P'-group 120B ABI */\n"
                "\tif (boot_arg(\"vayu_fp_gf_real\") <= 0 && boot_arg(\"vayu_fp_real\") <= 0 &&\n"
                "\t    boot_arg(\"vayu_bio27_hw\") <= 0 && boot_arg(\"vayu_fp_bio_ta\") <= 0) {\n"
                "\t\treturn false;\n"
                "\t}\n"
                "\tif (boot_arg(\"vayu_bio_unlock_f41\") > 0 || boot_arg(\"vayu_bio27\") > 0 ||\n"
                "\t    boot_arg(\"vayu_fp_bio_ta\") > 0 || boot_arg(\"vayu_fp_f45\") > 0) {\n",
            ),
            (
                "\t/* F43-07: bio_driver_usable vayu_bio27_hw */\n"
                "\tif (boot_arg(\"vayu_fp_gf_real\") <= 0 && boot_arg(\"vayu_fp_real\") <= 0 &&\n"
                "\t    boot_arg(\"vayu_bio27_hw\") <= 0) {\n"
                "\t\treturn false;\n"
                "\t}\n"
                "\t/* f41-03: real struct vayu_fp_info ABI */\n"
                "\tif (boot_arg(\"vayu_bio_unlock_f41\") > 0) {\n",
                "\t/* F46-03: bio_driver_usable 'P'-group 120B ABI */\n"
                "\tif (boot_arg(\"vayu_fp_gf_real\") <= 0 && boot_arg(\"vayu_fp_real\") <= 0 &&\n"
                "\t    boot_arg(\"vayu_bio27_hw\") <= 0 && boot_arg(\"vayu_fp_bio_ta\") <= 0) {\n"
                "\t\treturn false;\n"
                "\t}\n"
                "\tif (boot_arg(\"vayu_bio_unlock_f41\") > 0 || boot_arg(\"vayu_bio27\") > 0 ||\n"
                "\t    boot_arg(\"vayu_fp_bio_ta\") > 0 || boot_arg(\"vayu_fp_f45\") > 0) {\n",
            ),
        ],
        "inject_bio.c bio_driver_usable 'P'-group",
    )
    edits += c

    check_brace_balance(text, "inject_bio.c")
    return text, edits


PASSCODED_MARKERS = (
    "/* F46-03: iOS 27 SM8150 arm64e PAC-return=0 compile guard */",
    "/* F46-03: 8KB bootargs buffer in debugging() */",
    "/* F46-03: bio_bfu_ok recognizes vayu_bio27 + vayu_fp_bio_ta + vayu_fp_f45 */",
)


def patch_userland_passcoded(text: str) -> Tuple[str, int]:
    edits = 0

    text, c = apply_replace_any(
        text,
        PASSCODED_MARKERS[0],
        [(
            "#include <IOKit/IOKitLib.h>\n",
            PTRAUTH_GUARD + "#include <IOKit/IOKitLib.h>\n",
        )],
        "passcoded.m arm64e guard",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        PASSCODED_MARKERS[1],
        [
            (
                "static bool\n"
                "debugging(void)\n"
                "{\n"
                "\tstatic int known = -1;\n"
                "\tchar args[4096];\n",
                "static bool\n"
                "debugging(void)\n"
                "{\n"
                "\tstatic int known = -1;\n"
                "\t/* F46-03: 8KB bootargs buffer in debugging() */\n"
                "\tchar args[8192];\n",
            ),
            (
                "\t/* F43-07: 8KB bootargs buffer in debugging() */\n"
                "\tchar args[8192];\n",
                "\t/* F46-03: 8KB bootargs buffer in debugging() */\n"
                "\tchar args[8192];\n",
            ),
        ],
        "passcoded.m 8KB debugging buffer",
    )
    edits += c

    text, c = apply_replace_any(
        text,
        PASSCODED_MARKERS[2],
        [
            (
                "\treturn strstr(args, \"vayu_bio_bfu_ok=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_bio_unlock_f41=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_f37=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_f38=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_f39_hw=1\") != NULL;\n",
                "\t/* F46-03: bio_bfu_ok recognizes vayu_bio27 + vayu_fp_bio_ta + vayu_fp_f45 */\n"
                "\treturn strstr(args, \"vayu_bio_bfu_ok=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_bio_unlock_f41=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_bio27=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_fp_bio_ta=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_fp_f45=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_f37=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_f38=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_f39_hw=1\") != NULL;\n",
            ),
            (
                "\t/* F43-07: bio_bfu_ok recognizes vayu_bio27=1 (vayu_bio_bfu_ok=0 above still overrides) */\n"
                "\treturn strstr(args, \"vayu_bio_bfu_ok=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_bio_unlock_f41=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_bio27=1\") != NULL ||\n",
                "\t/* F46-03: bio_bfu_ok recognizes vayu_bio27 + vayu_fp_bio_ta + vayu_fp_f45 */\n"
                "\treturn strstr(args, \"vayu_bio_bfu_ok=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_bio_unlock_f41=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_bio27=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_fp_bio_ta=1\") != NULL ||\n"
                "\t    strstr(args, \"vayu_fp_f45=1\") != NULL ||\n",
            ),
        ],
        "passcoded.m bio_bfu_ok",
    )
    edits += c

    check_brace_balance(text, "passcoded.m")
    return text, edits


# =============================================================================
# Atomic Writer & Driver
# =============================================================================

def write_atomic(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.f46_03.", dir=str(path.parent))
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


def sync_header_if_needed(dst_hdr: Path, dry_run: bool, verify_only: bool) -> Tuple[bool, str]:
    src_text = LOGIC_HEADER_SRC.read_text(encoding="utf-8")
    if dst_hdr.exists() and dst_hdr.read_text(encoding="utf-8") == src_text:
        return False, "up-to-date"
    if verify_only:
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

    if mode == "verify-applied":
        missing = [m for m in markers if m not in orig]
        check_brace_balance(orig, label)
        hdr_missing = False
        hdr_state = "n/a"
        if hdr_dst is not None:
            hdr_missing, hdr_state = sync_header_if_needed(hdr_dst, dry_run=False, verify_only=True)
        if missing or hdr_missing:
            print(f"[VERIFY FAIL] {label}: missing_markers={len(missing)} header={hdr_state}")
            for m in missing:
                print(f"    missing: {m}")
            return False
        print(f"[VERIFY OK]   {label}: all {len(markers)} markers present, braces OK, header={hdr_state}")
        return True

    pass1, edits1 = patch_fn(orig)
    pass2, edits2 = patch_fn(pass1)
    if edits2 != 0 or pass2 != pass1:
        raise RuntimeError(f"[{label}] idempotency failure: pass2 edits={edits2}")
    missing_after = [m for m in markers if m not in pass1]
    if missing_after:
        raise RuntimeError(f"[{label}] missing expected markers after pass1: {missing_after}")

    hdr_state = "n/a"
    if hdr_dst is not None:
        _, hdr_state = sync_header_if_needed(
            hdr_dst, dry_run=(mode == "check"), verify_only=False
        )

    if mode == "check":
        status = "ALREADY-APPLIED" if edits1 == 0 else "WOULD-APPLY"
        print(
            f"[CHECK OK]    {label}: {status} (pass1_edits={edits1}, pass2_edits={edits2}, "
            f"markers={len(markers)}/{len(markers)}, braces OK, header={hdr_state})"
        )
        return True

    if pass1 != orig:
        write_atomic(path, pass1)
        print(
            f"[APPLIED]     {label}: pass1_edits={edits1}, pass2_edits={edits2} "
            f"(markers={len(markers)}/{len(markers)}, braces OK, header={hdr_state})"
        )
    else:
        print(
            f"[UNCHANGED]   {label}: already applied (pass2_edits={edits2}, "
            f"markers={len(markers)}/{len(markers)}, braces OK, header={hdr_state})"
        )
    return True


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Track F46-03 iOS 27 (XNU-12377 vayu-shared) Goodix GF3626 Touch ID patcher"
    )
    mg = ap.add_mutually_exclusive_group(required=True)
    mg.add_argument(
        "--check", "--dry-run", dest="check", action="store_true",
        help="Read-only dry-run: verify anchors, 2-pass idempotency, and brace balance with zero writes",
    )
    mg.add_argument(
        "--verify-applied", action="store_true",
        help="Exit 0 iff all targets already carry F46-03 markers, header, and balanced braces",
    )
    mg.add_argument(
        "--apply", action="store_true",
        help="Apply patches atomically (idempotent: Pass 2 makes 0 edits)",
    )

    ap.add_argument("--vayu-shared", type=Path, help="Path to vayu-shared root (resolves bsd/sys/vayu_fp_ta.h, bsd/dev/vayu_fp_ta.c, bsd/dev/vayu_fp.c)")
    ap.add_argument("--vayu-fp-ta-h", type=Path, help="Explicit path to vayu-shared/bsd/sys/vayu_fp_ta.h")
    ap.add_argument("--vayu-fp-ta", type=Path, help="Explicit path to vayu-shared/bsd/dev/vayu_fp_ta.c")
    ap.add_argument("--vayu-fp", type=Path, help="Explicit path to vayu-shared/bsd/dev/vayu_fp.c")
    ap.add_argument("--patch-userland-dir", type=Path, help="Staged dir containing vayu_biod.c, inject_bio.c, passcoded.m")
    args = ap.parse_args()

    if not LOGIC_HEADER_SRC.is_file():
        print(f"ERROR: missing logic header: {LOGIC_HEADER_SRC}", file=sys.stderr)
        return 2

    ta_h = args.vayu_fp_ta_h or (args.vayu_shared / "bsd/sys/vayu_fp_ta.h" if args.vayu_shared else None)
    ta_c = args.vayu_fp_ta or (args.vayu_shared / "bsd/dev/vayu_fp_ta.c" if args.vayu_shared else None)
    fp_c = args.vayu_fp or (args.vayu_shared / "bsd/dev/vayu_fp.c" if args.vayu_shared else None)

    if not any([ta_h, ta_c, fp_c, args.patch_userland_dir]):
        print("ERROR: specify --vayu-shared, individual kernel paths, and/or --patch-userland-dir", file=sys.stderr)
        return 2

    mode = "check" if args.check else ("verify-applied" if args.verify_applied else "apply")
    ok = True

    if ta_h:
        ok &= process_target(ta_h, "vayu-shared/bsd/sys/vayu_fp_ta.h", patch_i27_vayu_fp_ta_h, TA_H_MARKERS, None, mode)

    if ta_c:
        hdr_dst = ta_c.parent.parent / "sys" / "vayu_fp_f46_logic.h"
        ok &= process_target(ta_c, "vayu-shared/bsd/dev/vayu_fp_ta.c", patch_i27_vayu_fp_ta_c, TA_C_MARKERS, hdr_dst, mode)

    if fp_c:
        hdr_dst = None if ta_c else (fp_c.parent.parent / "sys" / "vayu_fp_f46_logic.h")
        ok &= process_target(fp_c, "vayu-shared/bsd/dev/vayu_fp.c", patch_i27_vayu_fp_c, FP_C_MARKERS, hdr_dst, mode)

    if args.patch_userland_dir:
        d = args.patch_userland_dir
        ok &= process_target(
            d / "vayu_biod.c", "userland/vayu_biod.c", patch_userland_vayu_biod,
            BIOD_MARKERS, d / "vayu_fp_f46_logic.h", mode,
        )
        ok &= process_target(
            d / "inject_bio.c", "userland/inject_bio.c", patch_userland_inject_bio,
            INJECT_MARKERS, None, mode,
        )
        ok &= process_target(
            d / "passcoded.m", "userland/passcoded.m", patch_userland_passcoded,
            PASSCODED_MARKERS, None, mode,
        )

    if mode == "verify-applied":
        print("F46-03 VERIFY:", "ALL APPLIED" if ok else "NOT FULLY APPLIED")
    elif mode == "check":
        print("F46-03 CHECK:", "ALL PASS (read-only, 2-pass idempotent, braces balanced)" if ok else "FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

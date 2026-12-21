#!/usr/bin/env python3
"""
apply_f43_11_touchid_fix.py -- Idempotent, brace-checked patcher for Round F43-11:
  Permanently eradicates the i16-f42 Touch ID phantom wrong-finger ("Повторите ввод") bug
  on POCO X3 Pro (vayu, SM8150, Goodix GF3626 / gfvayu TA).

Targets:
  1. bsd/dev/vayu_fp_ta.c   (copies vayu_fp_f43_logic.h -> bsd/sys/vayu_fp_f43_logic.h)
  2. bsd/dev/vayu_fp.c      (extracts fp_ta_arm_gf_codes(), fixes APP_LOOKUP & no_assign,
                             returns ENOTCONN directly when gf_real && !fp.ta_ready)
  3. ul/userland/src/vayu_biod.c (copies vayu_fp_f43_logic.h -> ul/userland/src/vayu_fp_f43_logic.h,
                             classifies fatal vs transient auth errors; compatible with F43-07 i27)

Modes:
  --dry-run   Validate all anchors, idempotency (2-pass in memory), and brace balance; no disk writes.
  --check     Exit 0 iff all target files already carry every F43-11 marker and pass brace checks.
  --apply     Apply patches atomically (idempotent: Pass 2 makes 0 changes).

Usage:
  python3 apply_f43_11_touchid_fix.py --dry-run \\
      --vayu-fp-ta /path/to/bsd/dev/vayu_fp_ta.c \\
      --vayu-fp    /path/to/bsd/dev/vayu_fp.c \\
      --vayu-biod  /path/to/ul/userland/src/vayu_biod.c
"""

from __future__ import annotations

import argparse
import os
import sys
import tempfile
from pathlib import Path
from typing import Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
LOGIC_HEADER_SRC = SCRIPT_DIR / "vayu_fp_f43_logic.h"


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
            f"(block_comment={in_block_comment}, str={in_str}, char={in_char})"
        )
    if depth_brace != 0 or depth_paren != 0 or depth_brack != 0:
        raise RuntimeError(
            f"{label}: unbalanced delimiters "
            f"(braces={depth_brace}, parens={depth_paren}, brackets={depth_brack})"
        )


def apply_replace(
    text: str, marker: str, old: str, new: str, label: str
) -> Tuple[str, int]:
    """Idempotent single-anchor replacement."""
    if marker in text:
        return text, 0
    cnt = text.count(old)
    if cnt == 0:
        raise RuntimeError(f"[{label}] anchor not found (and marker {marker!r} absent)")
    if cnt > 1:
        raise RuntimeError(f"[{label}] anchor matched {cnt} times (expected unique match)")
    return text.replace(old, new, 1), 1


# =============================================================================
# 1. Patch bsd/dev/vayu_fp_ta.c
# =============================================================================

TA_MARKERS = (
    "/* F43-11: shared TA default resolver */",
    "/* F43-11: ta_no_assign_allowed umbrella + explicit =0 override */",
    "/* F43-11: vayu_fp_ta_init umbrella defaults + explicit =0 overrides */",
)


def patch_vayu_fp_ta_text(text: str) -> Tuple[str, int]:
    edits = 0

    # 1a. Include <sys/vayu_fp_f43_logic.h>
    text, c = apply_replace(
        text,
        TA_MARKERS[0],
        "#include <sys/vayu_fp_ta.h>\n"
        "#include <sys/vayu_scm.h>\n",
        "#include <sys/vayu_fp_ta.h>\n"
        "#include <sys/vayu_fp_f43_logic.h> /* F43-11: shared TA default resolver */\n"
        "#include <sys/vayu_scm.h>\n",
        "vayu_fp_ta.c include",
    )
    edits += c

    # 1b. ta_no_assign_allowed()
    old_no_assign = (
        "static bool\n"
        "ta_no_assign_allowed(void)\n"
        "{\n"
        "\tuint32_t v = 0, f20 = 0;\n"
        "\n"
        "\tif (PE_parse_boot_argn(\"vayu_f20\", &f20, sizeof(f20)) && f20 != 0) {\n"
        "\t\tv = 1;\n"
        "\t}\n"
        "\t(void)PE_parse_boot_argn(\"vayu_fp_ta_no_assign\", &v, sizeof(v));\n"
        "\treturn v != 0;\n"
        "}\n"
    )
    new_no_assign = (
        "static bool\n"
        "ta_no_assign_allowed(void)\n"
        "{\n"
        "\t/* F43-11: ta_no_assign_allowed umbrella + explicit =0 override */\n"
        "\tuint32_t f20 = 0, bio_f41 = 0, f43 = 0, gf_real = 0, bio = 0, explicit_v = 0;\n"
        "\tbool has_explicit = false;\n"
        "\n"
        "\t(void)PE_parse_boot_argn(\"vayu_f20\", &f20, sizeof(f20));\n"
        "\t(void)PE_parse_boot_argn(\"vayu_bio_unlock_f41\", &bio_f41, sizeof(bio_f41));\n"
        "\t(void)PE_parse_boot_argn(\"vayu_f43\", &f43, sizeof(f43));\n"
        "\t(void)PE_parse_boot_argn(\"vayu_fp_gf_real\", &gf_real, sizeof(gf_real));\n"
        "\t(void)PE_parse_boot_argn(\"vayu_bio\", &bio, sizeof(bio));\n"
        "\thas_explicit = PE_parse_boot_argn(\"vayu_fp_ta_no_assign\", &explicit_v, sizeof(explicit_v));\n"
        "\treturn vayu_fp_f43_resolve_no_assign(f20, bio_f41, f43, gf_real, bio,\n"
        "\t    has_explicit, explicit_v);\n"
        "}\n"
    )
    text, c = apply_replace(
        text,
        TA_MARKERS[1],
        old_no_assign,
        new_no_assign,
        "vayu_fp_ta.c ta_no_assign_allowed",
    )
    edits += c

    # 1c. vayu_fp_ta_init()
    old_init = (
        "void\n"
        "vayu_fp_ta_init(uint32_t level)\n"
        "{\n"
        "\tuint32_t load = 0, scm = 0, region = 0, start_arg = 0, f20 = 0;\n"
        "\n"
        "\tta_level = level;\n"
        "\tif (PE_parse_boot_argn(\"vayu_f20\", &f20, sizeof(f20)) && f20 != 0) {\n"
        "\t\tta_scm = true;\n"
        "\t\tta_region = true;\n"
        "\t\tta_start_enabled = true;\n"
        "\t\tta_start_cmnlib = true;\n"
        "\t\tta_gf_real_enabled = true;\n"
        "\t\tta_gpfile_mode = 2;\n"
        "\t\tta_gf_min_tpl = 12;\n"
        "\t\tta_gf_raw_errno = true;\n"
        "\t}\n"
        "\tif (PE_parse_boot_argn(\"vayu_fp_ta_load\", &load, sizeof(load))) {\n"
        "\t\tta_load = load != 0;\n"
        "\t}\n"
        "\tif (PE_parse_boot_argn(\"vayu_fp_ta_scm\", &scm, sizeof(scm))) {\n"
        "\t\tta_scm = scm != 0;\n"
        "\t}\n"
        "\tif (PE_parse_boot_argn(\"vayu_fp_ta_region\", &region, sizeof(region))) {\n"
        "\t\tta_region = region != 0;\n"
        "\t}\n"
        "\tif (PE_parse_boot_argn(\"vayu_fp_ta_start\", &start_arg, sizeof(start_arg))) {\n"
        "\t\tta_start_enabled = start_arg != 0;\n"
        "\t}\n"
        "\t{\n"
        "\t\tuint32_t v = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_ta_notif\", &v, sizeof(v))) { ta_start_notif = v != 0; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_ta_imgbody\", &v, sizeof(v))) { ta_start_imgbody = v != 0; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_ta_cmnlib\", &v, sizeof(v))) { ta_start_cmnlib = v != 0; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_gf_real\", &v, sizeof(v))) { ta_gf_real_enabled = v != 0; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_gpfile\", &v, sizeof(v))) { ta_gpfile_mode = v; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_gf_auto\", &v, sizeof(v))) { ta_gf_auto_enabled = v != 0; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_f37\", &v, sizeof(v)) && v != 0) { ta_gf_min_tpl = 18; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_min_tpl\", &v, sizeof(v))) { ta_gf_min_tpl = v; }\n"
        "\t\t/* vayu_fp_f15 no longer sets ta_gf_drain=1 (pass=2 double-consumed Phase 1 steps); vayu_fp_gf_drain stays opt-in */\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_gf_drain\", &v, sizeof(v))) { ta_gf_drain = v != 0; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_gf_raw_errno\", &v, sizeof(v))) { ta_gf_raw_errno = v != 0; }\n"
    )
    new_init = (
        "void\n"
        "vayu_fp_ta_init(uint32_t level)\n"
        "{\n"
        "\t/* F43-11: vayu_fp_ta_init umbrella defaults + explicit =0 overrides */\n"
        "\tstruct vayu_fp_f43_ta_inputs f43_in;\n"
        "\tstruct vayu_fp_f43_ta_cfg f43_cfg;\n"
        "\n"
        "\tta_level = level;\n"
        "\tmemset(&f43_in, 0, sizeof(f43_in));\n"
        "\tmemset(&f43_cfg, 0, sizeof(f43_cfg));\n"
        "\t(void)PE_parse_boot_argn(\"vayu_f20\", &f43_in.vayu_f20, sizeof(f43_in.vayu_f20));\n"
        "\t(void)PE_parse_boot_argn(\"vayu_bio_unlock_f41\", &f43_in.vayu_bio_unlock_f41, sizeof(f43_in.vayu_bio_unlock_f41));\n"
        "\t(void)PE_parse_boot_argn(\"vayu_f43\", &f43_in.vayu_f43, sizeof(f43_in.vayu_f43));\n"
        "\t(void)PE_parse_boot_argn(\"vayu_bio\", &f43_in.vayu_bio, sizeof(f43_in.vayu_bio));\n"
        "\t(void)PE_parse_boot_argn(\"vayu_f37\", &f43_in.vayu_f37, sizeof(f43_in.vayu_f37));\n"
        "\tf43_in.has_ta_load = PE_parse_boot_argn(\"vayu_fp_ta_load\", &f43_in.ta_load_arg, sizeof(f43_in.ta_load_arg));\n"
        "\tf43_in.has_ta_scm = PE_parse_boot_argn(\"vayu_fp_ta_scm\", &f43_in.ta_scm_arg, sizeof(f43_in.ta_scm_arg));\n"
        "\tf43_in.has_ta_region = PE_parse_boot_argn(\"vayu_fp_ta_region\", &f43_in.ta_region_arg, sizeof(f43_in.ta_region_arg));\n"
        "\tf43_in.has_ta_start = PE_parse_boot_argn(\"vayu_fp_ta_start\", &f43_in.ta_start_arg, sizeof(f43_in.ta_start_arg));\n"
        "\tf43_in.has_ta_cmnlib = PE_parse_boot_argn(\"vayu_fp_ta_cmnlib\", &f43_in.ta_cmnlib_arg, sizeof(f43_in.ta_cmnlib_arg));\n"
        "\tf43_in.has_gf_real = PE_parse_boot_argn(\"vayu_fp_gf_real\", &f43_in.gf_real_arg, sizeof(f43_in.gf_real_arg));\n"
        "\tf43_in.vayu_fp_gf_real_arg = f43_in.has_gf_real ? f43_in.gf_real_arg : 0;\n"
        "\tf43_in.has_gpfile = PE_parse_boot_argn(\"vayu_fp_gpfile\", &f43_in.gpfile_arg, sizeof(f43_in.gpfile_arg));\n"
        "\tf43_in.has_min_tpl = PE_parse_boot_argn(\"vayu_fp_min_tpl\", &f43_in.min_tpl_arg, sizeof(f43_in.min_tpl_arg));\n"
        "\tf43_in.has_gf_raw_errno = PE_parse_boot_argn(\"vayu_fp_gf_raw_errno\", &f43_in.gf_raw_errno_arg, sizeof(f43_in.gf_raw_errno_arg));\n"
        "\tf43_in.has_no_assign = PE_parse_boot_argn(\"vayu_fp_ta_no_assign\", &f43_in.no_assign_arg, sizeof(f43_in.no_assign_arg));\n"
        "\tvayu_fp_f43_resolve_ta_cfg(&f43_in, &f43_cfg);\n"
        "\tta_load = f43_cfg.ta_load;\n"
        "\tta_scm = f43_cfg.ta_scm;\n"
        "\tta_region = f43_cfg.ta_region;\n"
        "\tta_start_enabled = f43_cfg.ta_start_enabled;\n"
        "\tta_start_cmnlib = f43_cfg.ta_start_cmnlib;\n"
        "\tta_gf_real_enabled = f43_cfg.ta_gf_real_enabled;\n"
        "\tta_gpfile_mode = f43_cfg.ta_gpfile_mode;\n"
        "\tta_gf_min_tpl = f43_cfg.ta_gf_min_tpl;\n"
        "\tta_gf_raw_errno = f43_cfg.ta_gf_raw_errno;\n"
        "\t{\n"
        "\t\tuint32_t v = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_ta_notif\", &v, sizeof(v))) { ta_start_notif = v != 0; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_ta_imgbody\", &v, sizeof(v))) { ta_start_imgbody = v != 0; }\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_gf_auto\", &v, sizeof(v))) { ta_gf_auto_enabled = v != 0; }\n"
        "\t\t/* vayu_fp_f15 no longer sets ta_gf_drain=1 (pass=2 double-consumed Phase 1 steps); vayu_fp_gf_drain stays opt-in */\n"
        "\t\tv = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_fp_gf_drain\", &v, sizeof(v))) { ta_gf_drain = v != 0; }\n"
    )
    text, c = apply_replace(
        text,
        TA_MARKERS[2],
        old_init,
        new_init,
        "vayu_fp_ta.c vayu_fp_ta_init",
    )
    edits += c

    check_brace_balance(text, "vayu_fp_ta.c")
    return text, edits


# =============================================================================
# 2. Patch bsd/dev/vayu_fp.c
# =============================================================================

FP_MARKERS = (
    "/* F43-11: shared GF_CMD & routing logic */",
    "/* F43-11: extracted override-preserving GF_CMD table armer */",
    "/* F43-11: fp_ta_start no_assign umbrella + explicit =0 override */",
    "no lookup (GF_CMD table armed)",
    "/* F43-11: arm GF_CMD table on direct APP_LOOKUP success */",
    "/* F43-11: arm GF_CMD table whenever fp.ta_ready is true */",
    "/* F43-11: gf_real && !fp.ta_ready -> ENOTCONN (ids) */",
    "/* F43-11: gf_real && !fp.ta_ready -> ENOTCONN (auth) */",
)


def patch_vayu_fp_text(text: str) -> Tuple[str, int]:
    edits = 0

    # 2a. Include <sys/vayu_fp_f43_logic.h>
    text, c = apply_replace(
        text,
        FP_MARKERS[0],
        "#include <sys/vayu_fp.h>\n"
        "#include <sys/vayu_fp_ta.h>\n",
        "#include <sys/vayu_fp.h>\n"
        "#include <sys/vayu_fp_ta.h>\n"
        "#include <sys/vayu_fp_f43_logic.h> /* F43-11: shared GF_CMD & routing logic */\n",
        "vayu_fp.c include",
    )
    edits += c

    # 2b. Extract fp_ta_arm_gf_codes(void) and call from fp_ta_from_loader()
    old_loader = (
        "static bool\n"
        "fp_ta_from_loader(void)\n"
        "{\n"
        "\tstruct vayu_fp_ta_state state;\n"
        "\tint error;\n"
        "\n"
        "\tmemset(&state, 0, sizeof(state));\n"
        "\terror = vayu_fp_ta_stage(&state);\n"
        "\tif (error != 0 || state.ts_ready == 0 || state.ts_app_id == 0) {\n"
        "\t\tfp_say(\"ta: the loader did not reach it either (%d: image %u, app %#x, load %u%s)\\n\",\n"
        "\t\t    error, state.ts_image, state.ts_app_id, state.ts_load,\n"
        "\t\t    error == EACCES ? \" -- vayu_fp_ta_load=1 is what allows the image to be placed\" : \"\");\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tfp.app_id = state.ts_app_id;\n"
        "\tfp.ta_ready = true;\n"
        "\tif (vayu_fp_ta_gf_real_enabled()) {\n"
        "\t\t/* Exact 0-indexed GF_CMD_* IDs verified from gfvayu.b04 + Android logcat */\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_PRE_ENROLL].code = 1006;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_ENROLL].code = 1007;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_POST_ENROLL].code = 1008;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_CANCEL].code = 1009;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_CANCEL_OPERATION].code = 1009;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_AUTHENTICATE].code = 1010;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_GET_AUTH_ID].code = 1011;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_SAVE].code = 1012;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_REMOVE].code = 1013;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_SET_ACTIVE_GROUP].code = 1014;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_ENUMERATE].code = 1015;\n"
        "\t\tfp_ta_rows[VAYU_FP_TA_GET_ID_LIST].code = 1015;\n"
        "\t\tif (vayu_fp_ta_gf_sensor_ready()) {\n"
        "\t\t\tfp.chip.fc_chip_id = 0x36260001u; /* GF_CHIP_3626ZS1 confirmed by TA */\n"
        "\t\t\tfp.chip.fc_flags |= VAYU_FP_CF_PROBED | VAYU_FP_CF_TA;\n"
        "\t\t}\n"
        "\t} else {\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_PRE_ENROLL].code == 0) fp_ta_rows[VAYU_FP_TA_PRE_ENROLL].code = 1007;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_ENROLL].code == 0) fp_ta_rows[VAYU_FP_TA_ENROLL].code = 1008;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_POST_ENROLL].code == 0) fp_ta_rows[VAYU_FP_TA_POST_ENROLL].code = 1009;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_CANCEL].code == 0) fp_ta_rows[VAYU_FP_TA_CANCEL].code = 1010;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_CANCEL_OPERATION].code == 0) fp_ta_rows[VAYU_FP_TA_CANCEL_OPERATION].code = 1010;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_AUTHENTICATE].code == 0) fp_ta_rows[VAYU_FP_TA_AUTHENTICATE].code = 1011;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_GET_AUTH_ID].code == 0) fp_ta_rows[VAYU_FP_TA_GET_AUTH_ID].code = 1012;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_SAVE].code == 0) fp_ta_rows[VAYU_FP_TA_SAVE].code = 1013;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_REMOVE].code == 0) fp_ta_rows[VAYU_FP_TA_REMOVE].code = 1014;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_SET_ACTIVE_GROUP].code == 0) fp_ta_rows[VAYU_FP_TA_SET_ACTIVE_GROUP].code = 1015;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_ENUMERATE].code == 0) fp_ta_rows[VAYU_FP_TA_ENUMERATE].code = 1016;\n"
        "\t\tif (fp_ta_rows[VAYU_FP_TA_GET_ID_LIST].code == 0) fp_ta_rows[VAYU_FP_TA_GET_ID_LIST].code = 1016;\n"
        "\t}\n"
        "\tfp_say(\"ta: \\\"%s\\\" is app %#x, from the loader (load %u, %llu bytes of image, GF_CMD table armed)\\n\",\n"
        "\t    FP_QSEE_APP_NAME, fp.app_id, state.ts_load, (unsigned long long)state.ts_image_bytes);\n"
        "\treturn true;\n"
        "}\n"
    )
    new_loader = (
        "/* F43-11: extracted override-preserving GF_CMD table armer */\n"
        "static void\n"
        "fp_ta_arm_gf_codes(void)\n"
        "{\n"
        "\tbool gf_real = vayu_fp_ta_gf_real_enabled();\n"
        "\tstatic const struct vayu_fp_f43_gf_cmd_slot slots[] = {\n"
        "\t\t{ VAYU_FP_TA_PRE_ENROLL,       VAYU_FP_F43_GF_CMD_PRE_ENROLL,       VAYU_FP_F43_LEG_CMD_PRE_ENROLL },\n"
        "\t\t{ VAYU_FP_TA_ENROLL,           VAYU_FP_F43_GF_CMD_ENROLL,           VAYU_FP_F43_LEG_CMD_ENROLL },\n"
        "\t\t{ VAYU_FP_TA_POST_ENROLL,      VAYU_FP_F43_GF_CMD_POST_ENROLL,      VAYU_FP_F43_LEG_CMD_POST_ENROLL },\n"
        "\t\t{ VAYU_FP_TA_CANCEL,           VAYU_FP_F43_GF_CMD_CANCEL,           VAYU_FP_F43_LEG_CMD_CANCEL },\n"
        "\t\t{ VAYU_FP_TA_CANCEL_OPERATION, VAYU_FP_F43_GF_CMD_CANCEL,           VAYU_FP_F43_LEG_CMD_CANCEL },\n"
        "\t\t{ VAYU_FP_TA_AUTHENTICATE,     VAYU_FP_F43_GF_CMD_AUTHENTICATE,     VAYU_FP_F43_LEG_CMD_AUTHENTICATE },\n"
        "\t\t{ VAYU_FP_TA_GET_AUTH_ID,      VAYU_FP_F43_GF_CMD_GET_AUTH_ID,      VAYU_FP_F43_LEG_CMD_GET_AUTH_ID },\n"
        "\t\t{ VAYU_FP_TA_SAVE,             VAYU_FP_F43_GF_CMD_SAVE,             VAYU_FP_F43_LEG_CMD_SAVE },\n"
        "\t\t{ VAYU_FP_TA_REMOVE,           VAYU_FP_F43_GF_CMD_REMOVE,           VAYU_FP_F43_LEG_CMD_REMOVE },\n"
        "\t\t{ VAYU_FP_TA_SET_ACTIVE_GROUP, VAYU_FP_F43_GF_CMD_SET_ACTIVE_GROUP, VAYU_FP_F43_LEG_CMD_SET_ACTIVE_GROUP },\n"
        "\t\t{ VAYU_FP_TA_ENUMERATE,        VAYU_FP_F43_GF_CMD_ENUMERATE,        VAYU_FP_F43_LEG_CMD_ENUMERATE },\n"
        "\t\t{ VAYU_FP_TA_GET_ID_LIST,      VAYU_FP_F43_GF_CMD_ENUMERATE,        VAYU_FP_F43_LEG_CMD_ENUMERATE },\n"
        "\t};\n"
        "\n"
        "\tfor (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {\n"
        "\t\tuint32_t op = slots[i].op_index;\n"
        "\t\tif (op < VAYU_FP_TA_COUNT) {\n"
        "\t\t\tfp_ta_rows[op].code = vayu_fp_f43_arm_code_slot(\n"
        "\t\t\t    fp_ta_rows[op].code, gf_real,\n"
        "\t\t\t    slots[i].gf_real_code, slots[i].legacy_code);\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (gf_real && vayu_fp_ta_gf_sensor_ready()) {\n"
        "\t\tfp.chip.fc_chip_id = 0x36260001u; /* GF_CHIP_3626ZS1 confirmed by TA */\n"
        "\t\tfp.chip.fc_flags |= VAYU_FP_CF_PROBED | VAYU_FP_CF_TA;\n"
        "\t}\n"
        "}\n"
        "\n"
        "static bool\n"
        "fp_ta_from_loader(void)\n"
        "{\n"
        "\tstruct vayu_fp_ta_state state;\n"
        "\tint error;\n"
        "\n"
        "\tmemset(&state, 0, sizeof(state));\n"
        "\terror = vayu_fp_ta_stage(&state);\n"
        "\tif (error != 0 || state.ts_ready == 0 || state.ts_app_id == 0) {\n"
        "\t\tfp_say(\"ta: the loader did not reach it either (%d: image %u, app %#x, load %u%s)\\n\",\n"
        "\t\t    error, state.ts_image, state.ts_app_id, state.ts_load,\n"
        "\t\t    error == EACCES ? \" -- vayu_fp_ta_load=1 is what allows the image to be placed\" : \"\");\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tfp.app_id = state.ts_app_id;\n"
        "\tfp.ta_ready = true;\n"
        "\tfp_ta_arm_gf_codes();\n"
        "\tfp_say(\"ta: \\\"%s\\\" is app %#x, from the loader (load %u, %llu bytes of image, GF_CMD table armed)\\n\",\n"
        "\t    FP_QSEE_APP_NAME, fp.app_id, state.ts_load, (unsigned long long)state.ts_image_bytes);\n"
        "\treturn true;\n"
        "}\n"
    )
    text, c = apply_replace(
        text,
        FP_MARKERS[1],
        old_loader,
        new_loader,
        "vayu_fp.c fp_ta_arm_gf_codes + fp_ta_from_loader",
    )
    edits += c

    # 2c. fp_ta_start(): align no_assign with ta_no_assign_allowed umbrella + explicit =0 override
    old_start_noassign = (
        "\t{\n"
        "\t\tuint32_t no_assign = 0;\n"
        "\t\tbool contig = false;\n"
        "\t\tPE_parse_boot_argn(\"vayu_fp_ta_no_assign\", &no_assign, sizeof(no_assign));\n"
        "\t\tif (no_assign != 0) {\n"
    )
    new_start_noassign = (
        "\t{\n"
        "\t\t/* F43-11: fp_ta_start no_assign umbrella + explicit =0 override */\n"
        "\t\tuint32_t f20 = 0, bio_f41 = 0, f43 = 0, gf_real = 0, bio = 0, no_assign_arg = 0;\n"
        "\t\tbool has_no_assign = false;\n"
        "\t\tuint32_t no_assign = 0;\n"
        "\t\tbool contig = false;\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_f20\", &f20, sizeof(f20));\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_bio_unlock_f41\", &bio_f41, sizeof(bio_f41));\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_f43\", &f43, sizeof(f43));\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_fp_gf_real\", &gf_real, sizeof(gf_real));\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_bio\", &bio, sizeof(bio));\n"
        "\t\thas_no_assign = PE_parse_boot_argn(\"vayu_fp_ta_no_assign\", &no_assign_arg, sizeof(no_assign_arg));\n"
        "\t\tno_assign = vayu_fp_f43_resolve_no_assign(f20, bio_f41, f43, gf_real, bio,\n"
        "\t\t    has_no_assign, no_assign_arg) ? 1u : 0u;\n"
        "\t\tif (no_assign != 0) {\n"
    )
    text, c = apply_replace(
        text,
        FP_MARKERS[2],
        old_start_noassign,
        new_start_noassign,
        "vayu_fp.c fp_ta_start no_assign",
    )
    edits += c

    # 2d. fp_ta_start(): arm GF_CMD table on fp_ta_app_id_arg AND direct APP_LOOKUP success
    old_start_end = (
        "\tif (fp_ta_app_id_arg != 0) {\n"
        "\t\tfp.app_id = fp_ta_app_id_arg;\n"
        "\t\tfp.ta_ready = true;\n"
        "\t\tfp_say(\"ta: app id %#x given (vayu_fp_ta_app_id), no lookup\\n\", fp.app_id);\n"
        "\t\treturn true;\n"
        "\t}\n"
    )
    new_start_end_appid = (
        "\tif (fp_ta_app_id_arg != 0) {\n"
        "\t\tfp.app_id = fp_ta_app_id_arg;\n"
        "\t\tfp.ta_ready = true;\n"
        "\t\tfp_ta_arm_gf_codes();\n"
        "\t\tfp_say(\"ta: app id %#x given (vayu_fp_ta_app_id), no lookup (GF_CMD table armed)\\n\", fp.app_id);\n"
        "\t\treturn true;\n"
        "\t}\n"
    )
    text, c = apply_replace(
        text,
        FP_MARKERS[3],
        old_start_end,
        new_start_end_appid,
        "vayu_fp.c fp_ta_start app_id_arg",
    )
    edits += c

    old_lookup_ok = (
        "\tfp.app_id = (uint32_t)answers[2];\n"
        "\tfp.ta_ready = true;\n"
        "\tfp_say(\"ta: \\\"%s\\\" is app %#x\\n\", name, fp.app_id);\n"
        "\treturn true;\n"
    )
    new_lookup_ok = (
        "\t/* F43-11: arm GF_CMD table on direct APP_LOOKUP success */\n"
        "\tfp.app_id = (uint32_t)answers[2];\n"
        "\tfp.ta_ready = true;\n"
        "\tfp_ta_arm_gf_codes();\n"
        "\tfp_say(\"ta: \\\"%s\\\" is app %#x (GF_CMD table armed)\\n\", name, fp.app_id);\n"
        "\treturn true;\n"
    )
    text, c = apply_replace(
        text,
        FP_MARKERS[4],
        old_lookup_ok,
        new_lookup_ok,
        "vayu_fp.c fp_ta_start APP_LOOKUP direct success",
    )
    edits += c

    # 2e. fp_bio_ta_ready(): arm GF_CMD table whenever fp.ta_ready is true
    old_ready = (
        "static bool\n"
        "fp_bio_ta_ready(void)\n"
        "{\n"
        "\tbool ready;\n"
        "\n"
        "\tif (fp.ta_ready) {\n"
        "\t\treturn true;\n"
        "\t}\n"
        "\tif (fp_bio_ta == 0 || fp_level < 2) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\t/*\n"
        "\t * Once per boot, and the answer stays: a bring-up that failed is said in the log with the step\n"
        "\t * that failed, and every later operation of this face answers \"not connected\" without asking\n"
        "\t * TrustZone again.  (Without this latch a boot whose client stayed down re-ran the whole\n"
        "\t * sequence -- allocator, MEM_PROT_ASSIGN, the lookup -- on every ioctl of BiometricKit's daemon.)\n"
        "\t */\n"
        "\tif (fp.ta_tried) {\n"
        "\t\treturn fp.ta_ready;\n"
        "\t}\n"
        "\tlck_mtx_lock(fp_cmd_lock);\n"
        "\tif (fp.ta_ready) {\n"
        "\t\tready = true;\n"
        "\t} else if (fp.ta_tried) {\n"
        "\t\tready = false;\n"
        "\t} else {\n"
        "\t\tfp.ta_tried = true;\n"
        "\t\tfp_say(\"ta: vayu_fp_bio_ta=1: the biometrics face brings the client up (level %u)\\n\",\n"
        "\t\t    fp_level);\n"
        "\t\tready = fp_ta_start();\n"
        "\t\tfp_say(\"ta: the client is %s this boot\\n\",\n"
        "\t\t    ready ? \"up\" : \"down (the loader's own line above says at which step)\");\n"
        "\t}\n"
        "\tlck_mtx_unlock(fp_cmd_lock);\n"
        "\treturn ready;\n"
        "}\n"
    )
    new_ready = (
        "static bool\n"
        "fp_bio_ta_ready(void)\n"
        "{\n"
        "\tbool ready;\n"
        "\n"
        "\t/* F43-11: arm GF_CMD table whenever fp.ta_ready is true */\n"
        "\tif (fp.ta_ready) {\n"
        "\t\tfp_ta_arm_gf_codes();\n"
        "\t\treturn true;\n"
        "\t}\n"
        "\tif (fp_bio_ta == 0 || fp_level < 2) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\t/*\n"
        "\t * Once per boot, and the answer stays: a bring-up that failed is said in the log with the step\n"
        "\t * that failed, and every later operation of this face answers \"not connected\" without asking\n"
        "\t * TrustZone again.  (Without this latch a boot whose client stayed down re-ran the whole\n"
        "\t * sequence -- allocator, MEM_PROT_ASSIGN, the lookup -- on every ioctl of BiometricKit's daemon.)\n"
        "\t */\n"
        "\tif (fp.ta_tried) {\n"
        "\t\tif (fp.ta_ready) {\n"
        "\t\t\tfp_ta_arm_gf_codes();\n"
        "\t\t}\n"
        "\t\treturn fp.ta_ready;\n"
        "\t}\n"
        "\tlck_mtx_lock(fp_cmd_lock);\n"
        "\tif (fp.ta_ready) {\n"
        "\t\tfp_ta_arm_gf_codes();\n"
        "\t\tready = true;\n"
        "\t} else if (fp.ta_tried) {\n"
        "\t\tready = false;\n"
        "\t} else {\n"
        "\t\tfp.ta_tried = true;\n"
        "\t\tfp_say(\"ta: vayu_fp_bio_ta=1: the biometrics face brings the client up (level %u)\\n\",\n"
        "\t\t    fp_level);\n"
        "\t\tready = fp_ta_start();\n"
        "\t\tif (ready && fp.ta_ready) {\n"
        "\t\t\tfp_ta_arm_gf_codes();\n"
        "\t\t}\n"
        "\t\tfp_say(\"ta: the client is %s this boot\\n\",\n"
        "\t\t    ready ? \"up\" : \"down (the loader's own line above says at which step)\");\n"
        "\t}\n"
        "\tlck_mtx_unlock(fp_cmd_lock);\n"
        "\treturn ready;\n"
        "}\n"
    )
    text, c = apply_replace(
        text,
        FP_MARKERS[5],
        old_ready,
        new_ready,
        "vayu_fp.c fp_bio_ta_ready",
    )
    edits += c

    # 2f. fp_bio_ids(): return ENOTCONN directly when gf_real && !fp.ta_ready
    old_ids = (
        "\tif (!fp_bio_opened(ids->magic, ids->version, \"ids\")) {\n"
        "\t\treturn EINVAL;\n"
        "\t}\n"
        "\tif (vayu_fp_ta_gf_real_enabled() && fp.ta_ready) {\n"
    )
    new_ids = (
        "\tif (!fp_bio_opened(ids->magic, ids->version, \"ids\")) {\n"
        "\t\treturn EINVAL;\n"
        "\t}\n"
        "\t/* F43-11: gf_real && !fp.ta_ready -> ENOTCONN (ids) */\n"
        "\t{\n"
        "\t\tenum vayu_fp_f43_bio_route route = vayu_fp_f43_route_bio_op(\n"
        "\t\t    vayu_fp_ta_gf_real_enabled(), fp.ta_ready);\n"
        "\t\tif (route == VAYU_FP_F43_ROUTE_ENOTCONN) {\n"
        "\t\t\tfp_say(\"ids(gf_real): TA is not ready -> ENOTCONN (no legacy fallthrough)\\n\");\n"
        "\t\t\treturn ENOTCONN;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (vayu_fp_ta_gf_real_enabled() && fp.ta_ready) {\n"
    )
    text, c = apply_replace(
        text,
        FP_MARKERS[6],
        old_ids,
        new_ids,
        "vayu_fp.c fp_bio_ids ENOTCONN guard",
    )
    edits += c

    # 2g. fp_bio_auth(): return ENOTCONN directly when gf_real && !fp.ta_ready
    old_auth = (
        "\tmemset(&request, 0, sizeof(request));\n"
        "\tauth->magic = VAYU_FP_MAGIC;\n"
        "\tauth->version = VAYU_FP_VERSION;\n"
        "\tif (vayu_fp_ta_gf_real_enabled() && fp.ta_ready) {\n"
    )
    new_auth = (
        "\tmemset(&request, 0, sizeof(request));\n"
        "\tauth->magic = VAYU_FP_MAGIC;\n"
        "\tauth->version = VAYU_FP_VERSION;\n"
        "\t/* F43-11: gf_real && !fp.ta_ready -> ENOTCONN (auth) */\n"
        "\t{\n"
        "\t\tenum vayu_fp_f43_bio_route route = vayu_fp_f43_route_bio_op(\n"
        "\t\t    vayu_fp_ta_gf_real_enabled(), fp.ta_ready);\n"
        "\t\tif (route == VAYU_FP_F43_ROUTE_ENOTCONN) {\n"
        "\t\t\tfp_say(\"auth(gf_real): TA is not ready -> ENOTCONN (no legacy fallthrough)\\n\");\n"
        "\t\t\tauth->finger_id = 0;\n"
        "\t\t\tauth->result = -ENOTCONN;\n"
        "\t\t\treturn ENOTCONN;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (vayu_fp_ta_gf_real_enabled() && fp.ta_ready) {\n"
    )
    text, c = apply_replace(
        text,
        FP_MARKERS[7],
        old_auth,
        new_auth,
        "vayu_fp.c fp_bio_auth ENOTCONN guard",
    )
    edits += c

    check_brace_balance(text, "vayu_fp.c")
    return text, edits


# =============================================================================
# 3. Patch ul/userland/src/vayu_biod.c (100% compatible with F43-07 i27 patcher)
# =============================================================================

BIOD_MARKERS = (
    "/* F43-11: shared fatal-vs-transient auth classifier */",
    "/* F43-11: classify sensor/TA auth result; NEVER turn fatal errno into phantom NO_MATCH */",
)


def patch_vayu_biod_text(text: str) -> Tuple[str, int]:
    edits = 0

    # 3a. Include "vayu_fp_f43_logic.h" after "vayu_fp.h" (disjoint from F43-07's IOKitLib.h anchor)
    text, c = apply_replace(
        text,
        BIOD_MARKERS[0],
        "#include \"hakios_bio.h\"\n"
        "#include \"vayu_fp.h\"\n",
        "#include \"hakios_bio.h\"\n"
        "#include \"vayu_fp.h\"\n"
        "#include \"vayu_fp_f43_logic.h\" /* F43-11: shared fatal-vs-transient auth classifier */\n",
        "vayu_biod.c include",
    )
    edits += c

    # 3b. Match loop: exclude fatal/TA-down errors from -ENOENT rewrite & abort cleanly
    old_match = (
        "\t\tif (!extendEnroll && answer.result < 0 && answer.result != -EAGAIN &&\n"
        "\t\t    answer.result != -ECANCELED && answer.result != -ENOENT &&\n"
        "\t\t    answer.result != -ENODEV && answer.result != -EBADF) {\n"
        "\t\t\tif (gBioSleepFix && faults < 4) {\n"
        "\t\t\t\tfaults++;\n"
        "\t\t\t\tbdlog(\"match: transient wake/quality err rc=%d -> silent retry %u/4 (cid=%llu)\",\n"
        "\t\t\t\t    answer.result, faults, (unsigned long long)targetCid);\n"
        "\t\t\t\tusleep(60 * 1000);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tbdlog(\"match: capture quality err rc=%d -> retryable non-match (cid=%llu continuous=%d)\",\n"
        "\t\t\t    answer.result, (unsigned long long)targetCid, continuous ? 1 : 0);\n"
        "\t\t\tanswer.result = -ENOENT;\n"
        "\t\t}\n"
        "\t\tif (extendEnroll && answer.result < 0 && answer.result != -EAGAIN &&\n"
        "\t\t    answer.result != -ECANCELED && answer.result != -ENOENT) {\n"
    )
    new_match = (
        "\t\t/* F43-11: classify sensor/TA auth result; NEVER turn fatal errno into phantom NO_MATCH */\n"
        "\t\tenum vayu_fp_f43_auth_action auth_act = vayu_fp_f43_classify_auth_rc(answer.result);\n"
        "\t\tif (auth_act == VAYU_FP_F43_AUTH_FATAL) {\n"
        "\t\t\tbdlog(\"match: fatal sensor/TA err rc=%d (NOT a finger mismatch); aborting match (cid=%llu)\",\n"
        "\t\t\t    answer.result, (unsigned long long)targetCid);\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tif (!extendEnroll && auth_act == VAYU_FP_F43_AUTH_TRANSIENT) {\n"
        "\t\t\tif (vayu_fp_f43_should_silent_retry(auth_act, extendEnroll, gBioSleepFix, faults)) {\n"
        "\t\t\t\tfaults++;\n"
        "\t\t\t\tbdlog(\"match: transient wake/quality err rc=%d -> silent retry %u/4 (cid=%llu)\",\n"
        "\t\t\t\t    answer.result, faults, (unsigned long long)targetCid);\n"
        "\t\t\t\tusleep(60 * 1000);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tbdlog(\"match: capture quality err rc=%d -> retryable non-match (cid=%llu continuous=%d)\",\n"
        "\t\t\t    answer.result, (unsigned long long)targetCid, continuous ? 1 : 0);\n"
        "\t\t\tanswer.result = -ENOENT;\n"
        "\t\t}\n"
        "\t\tif (extendEnroll && auth_act == VAYU_FP_F43_AUTH_TRANSIENT) {\n"
    )
    text, c = apply_replace(
        text,
        BIOD_MARKERS[1],
        old_match,
        new_match,
        "vayu_biod.c match fatal-vs-transient classifier",
    )
    edits += c

    check_brace_balance(text, "vayu_biod.c")
    return text, edits


def write_atomic(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.f43_11.", dir=str(path.parent))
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
    parser = argparse.ArgumentParser(
        description="Idempotent F43-11 Touch ID phantom wrong-finger fix patcher"
    )
    mode_grp = parser.add_mutually_exclusive_group(required=True)
    mode_grp.add_argument("--dry-run", action="store_true", help="Verify anchors & 2-pass idempotency without writing")
    mode_grp.add_argument("--check", action="store_true", help="Exit 0 iff all targets are patched & valid")
    mode_grp.add_argument("--apply", action="store_true", help="Apply patches atomically")

    parser.add_argument("--vayu-fp-ta", type=Path, help="Path to bsd/dev/vayu_fp_ta.c")
    parser.add_argument("--vayu-fp", type=Path, help="Path to bsd/dev/vayu_fp.c")
    parser.add_argument("--vayu-biod", type=Path, help="Path to ul/userland/src/vayu_biod.c")
    parser.add_argument(
        "--kernel-hdr-dir",
        type=Path,
        help="Optional explicit destination directory for kernel sys/vayu_fp_f43_logic.h (default: <bsd>/sys/)",
    )
    parser.add_argument(
        "--ul-hdr-dir",
        type=Path,
        help="Optional explicit destination directory for userland vayu_fp_f43_logic.h (default: vayu_biod.c parent)",
    )
    args = parser.parse_args()

    if not LOGIC_HEADER_SRC.exists():
        print(f"ERROR: missing logic header: {LOGIC_HEADER_SRC}", file=sys.stderr)
        return 2

    if not (args.vayu_fp_ta or args.vayu_fp or args.vayu_biod):
        print("ERROR: specify at least one target (--vayu-fp-ta, --vayu-fp, --vayu-biod)", file=sys.stderr)
        return 2

    mode = "dry-run" if args.dry_run else ("check" if args.check else "apply")
    ok = True

    if args.vayu_fp_ta:
        kern_hdr_dir = args.kernel_hdr_dir or (args.vayu_fp_ta.parent.parent / "sys")
        ok &= process_target(
            args.vayu_fp_ta,
            "bsd/dev/vayu_fp_ta.c",
            patch_vayu_fp_ta_text,
            TA_MARKERS,
            kern_hdr_dir / "vayu_fp_f43_logic.h",
            mode,
        )

    if args.vayu_fp:
        kern_hdr_dir = args.kernel_hdr_dir or (args.vayu_fp.parent.parent / "sys")
        ok &= process_target(
            args.vayu_fp,
            "bsd/dev/vayu_fp.c",
            patch_vayu_fp_text,
            FP_MARKERS,
            None if args.vayu_fp_ta else (kern_hdr_dir / "vayu_fp_f43_logic.h"),
            mode,
        )

    if args.vayu_biod:
        ul_hdr_dir = args.ul_hdr_dir or args.vayu_biod.parent
        ok &= process_target(
            args.vayu_biod,
            "ul/userland/src/vayu_biod.c",
            patch_vayu_biod_text,
            BIOD_MARKERS,
            ul_hdr_dir / "vayu_fp_f43_logic.h",
            mode,
        )

    if mode == "check":
        print("F43-11 CHECK:", "ALL APPLIED" if ok else "NOT FULLY APPLIED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""
apply_f43_06_i27_cell_umbrella.py — Brace-checked, 2-pass idempotent patcher for
HakiOS iOS 27 (XNU 12377 / macbuild:~/hakios-build/vayu-shared/) — Track F43-06.

Applies:
  1. Cmdline Umbrella (`bsd/sys/vayu_i27_f43_umbrella.h`, `bsd/sys/vayu_12377_abi.h`,
     `bsd/dev/vayu_board.c`, and all boot-arg consumers):
     - Adds cached `vayu_i27_f43_on()`, `vayu_cell27_data_on()`, `vayu_arg_or()`,
       `vayu_arg_eq1_or()` (explicit `=0` ALWAYS overrides!).
     - Under `vayu_i27_f43=1`: implies `vayu_bt_ble_fix=1`, `vayu_bt_ssp_fix=1`,
       `vayu_bt_airpods=1`, `vayu_bt_adv_bridge=1`, `vayu_venus_vt=1`,
       `vayu_venus_regs=1`, `vayu_sleep_f41=1`, `vayu_voice_f41=1` (+ optional
       userland `--prefs-logic`, `--wallpaper-logic`, `--preboot-c` for
       `vayu_prefs27_f41=1` and `vayu_wallpaper27_f41=1`).
     - Under `vayu_cell27_data=1` (ONLY when `vayu_cell27=1`): implies `vayu_ipa=1`,
       `vayu_ipa_data=1`, `vayu_wds=1`, `vayu_wds_default=1`,
       `vayu_ipa_filter_accept=1`, `vayu_ipa_qmi_vendor_acks=1`,
       `vayu_ipa_flt_lift=1`, `vayu_cell_failover=1`.
  2. CRITICAL IPA `flt_lift` Fix (`bsd/dev/vayu_ipa_data.c`):
     - Adds `flt_lift` + `flt_lifted`, resolves default-on under `vayu_cell_failover=1`
       or `vayu_cell27_data=1` (explicit `vayu_ipa_flt_lift=0` ALWAYS disables).
     - Fixes hardcoded `false` in `vayu_f42_ipa_format_banner()` at `:2252`.
     - Fixes `vayu_ipa_data_filter_error()` at `:2302` so it does NOT poison
       `filter_failed=true; ready=false;` when `flt_lift == 1`.
  3. Wires `bsd/sys/vayu_i27_cell_wda_f39.h` into:
     - `bsd/dev/vayu_cell_data.c`: `wda_dl_agg=0` + 1-shot `data_wda_normalize()` behind
       `vayu_cell27_data=1` / `vayu_i27_f43=1` / `vayu_i27_f38=1` / `vayu_i27_f39_hw=1`.
     - `bsd/sys/vayu_cell_net.h` + `bsd/dev/vayu_cell_net.c` + `bsd/dev/vayu_wifi_sta.c`:
       RX MRU floor `1500` + `vayu_i27_route_reassert_plan()` protecting Wi-Fi `en0`
       default route on BOTH initial bringup and Wi-Fi-loss failover.
     - `bsd/dev/vayu_sms.c`: `vayu_i27_sms_refresh_state` (QMI error 47 `DEVICE_NOT_READY`
       bounded 5 s retry + skip 20-slot sweep + quiet 0-message log dedup).
  4. Ports F42-03 `bsd/dev/vayu_voice.c`:
     - `vayu_f42_voice_select_audio_path()` (VoLTE vs CSFB) + `record_generation++`
       on dial refusal + `route_fix_arg`/`nolist_arg`/`bind_fix_arg` behind
       `vayu_voice_f41=1` / `vayu_i27_f43=1` (explicit `=0` ALWAYS overrides).

Usage:
  python3 apply_f43_06_i27_cell_umbrella.py --tree /path/to/vayu-shared [--dry-run]
  python3 apply_f43_06_i27_cell_umbrella.py --tree /path/to/vayu-shared \\
      --prefs-logic /path/to/vayu_f42_05_logic.h \\
      --wallpaper-logic /path/to/vayu_f41_05_logic.h \\
      --preboot-c /path/to/vayu_preboot.f42.c [--dry-run]
"""
from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def count_c_balance(text: str) -> tuple[int, int, int]:
    """Count {}, (), [] balance ignoring C/C++ strings, char literals, and comments."""
    braces = 0
    parens = 0
    brackets = 0
    i = 0
    n = len(text)
    in_line_comment = False
    in_block_comment = False
    in_str = False
    in_chr = False
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if in_line_comment:
            if c == "\n":
                in_line_comment = False
            i += 1
            continue
        if in_block_comment:
            if c == "*" and nxt == "/":
                in_block_comment = False
                i += 2
                continue
            i += 1
            continue
        if in_str:
            if c == "\\":
                i += 2
                continue
            if c == '"':
                in_str = False
            i += 1
            continue
        if in_chr:
            if c == "\\":
                i += 2
                continue
            if c == "'":
                in_chr = False
            i += 1
            continue
        if c == "/" and nxt == "/":
            in_line_comment = True
            i += 2
            continue
        if c == "/" and nxt == "*":
            in_block_comment = True
            i += 2
            continue
        if c == '"':
            in_str = True
            i += 1
            continue
        if c == "'":
            in_chr = True
            i += 1
            continue
        if c == "{":
            braces += 1
        elif c == "}":
            braces -= 1
        elif c == "(":
            parens += 1
        elif c == ")":
            parens -= 1
        elif c == "[":
            brackets += 1
        elif c == "]":
            brackets -= 1
        i += 1
    return braces, parens, brackets


def apply_edits(path: Path, edits: list[tuple[str, str, str, str]], dry_run: bool) -> tuple[int, int]:
    if not path.exists():
        raise FileNotFoundError(f"Missing target file: {path}")
    orig = path.read_text(encoding="utf-8")
    before = count_c_balance(orig)
    cur = orig
    applied = 0
    skipped = 0
    for name, marker, target, replacement in edits:
        if marker in cur:
            skipped += 1
            print(f"  [SKIP]  {path.name}: {name}")
            continue
        cnt = cur.count(target)
        if cnt != 1:
            raise RuntimeError(
                f"Anchor mismatch in {path.name} [{name}]: expected 1 occurrence, found {cnt}"
            )
        if count_c_balance(target) != count_c_balance(replacement):
            raise RuntimeError(
                f"Edit balance delta mismatch in {path.name} [{name}]: "
                f"target={count_c_balance(target)} replacement={count_c_balance(replacement)}"
            )
        cur = cur.replace(target, replacement, 1)
        applied += 1
        print(f"  [APPLY] {path.name}: {name}")
    after = count_c_balance(cur)
    if after != before:
        raise RuntimeError(
            f"C balance delta FAILED for {path.name}: before={before} after={after}"
        )
    if applied > 0 and not dry_run:
        path.write_text(cur, encoding="utf-8")
    return applied, skipped


def install_header(dst_dir: Path, dry_run: bool) -> tuple[int, int]:
    src = HERE / "vayu_i27_f43_umbrella.h"
    dst = dst_dir / "vayu_i27_f43_umbrella.h"
    if not src.exists():
        raise FileNotFoundError(f"Header missing next to patcher: {src}")
    want = src.read_text(encoding="utf-8")
    if dst.exists() and dst.read_text(encoding="utf-8") == want:
        print(f"  [SKIP]  {dst.name}: already up to date")
        return 0, 1
    if not dry_run:
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dst)
    print(f"  [APPLY] {dst.name}: installed")
    return 1, 0


def build_kernel_plan(tree: Path) -> list[tuple[Path, list[tuple[str, str, str, str]]]]:
    dev = tree / "bsd/dev"
    sys_dir = tree / "bsd/sys"
    iokit_arm = tree / "iokit/Kernel/arm"
    plan: list[tuple[Path, list[tuple[str, str, str, str]]]] = []

    # 1. bsd/sys/vayu_12377_abi.h — export umbrella & explicit-override helpers
    plan.append((
        sys_dir / "vayu_12377_abi.h",
        [
            (
                "export_f43_umbrella_helpers",
                "vayu_cell27_data_on",
                "bool vayu27_enabled(void);\n"
                "bool vayu_apps27_enabled(void);\n",
                "bool vayu27_enabled(void);\n"
                "bool vayu_apps27_enabled(void);\n"
                "/* F43-06: cached iOS 27 & cellular data umbrellas; explicit =0 always overrides. */\n"
                "bool vayu_i27_f43_on(void);\n"
                "bool vayu_cell27_data_on(void);\n"
                "bool vayu_arg_or(const char *name, bool umbrella_implied);\n"
                "bool vayu_arg_eq1_or(const char *name, bool umbrella_implied);\n",
            ),
        ],
    ))

    # 2. bsd/dev/vayu_board.c — implement vayu_i27_f43_on(), vayu_cell27_data_on(), vayu_arg_or(), vayu_arg_eq1_or()
    plan.append((
        dev / "vayu_board.c",
        [
            (
                "impl_f43_umbrella_helpers",
                "vayu_cell27_data_on",
                "bool\n"
                "vayu_apps27_enabled(void)\n"
                "{\n"
                "\tstatic int known = -1;\n"
                "\n"
                "\tif (known < 0) {\n"
                "\t\tknown = (vayu27_enabled() && vayu_arg(\"vayu_apps27_fix\")) ? 1 : 0;\n"
                "\t}\n"
                "\treturn known == 1;\n"
                "}\n",
                "bool\n"
                "vayu_apps27_enabled(void)\n"
                "{\n"
                "\tstatic int known = -1;\n"
                "\n"
                "\tif (known < 0) {\n"
                "\t\tknown = (vayu27_enabled() && vayu_arg(\"vayu_apps27_fix\")) ? 1 : 0;\n"
                "\t}\n"
                "\treturn known == 1;\n"
                "}\n"
                "\n"
                "/* F43-06: vayu_i27_f43=1 umbrella (cached once like vayu27_enabled; explicit =0 overrides). */\n"
                "bool\n"
                "vayu_i27_f43_on(void)\n"
                "{\n"
                "\tstatic int known = -1;\n"
                "\n"
                "\tif (known < 0) {\n"
                "\t\tknown = (vayu27_enabled() && vayu_arg(\"vayu_i27_f43\")) ? 1 : 0;\n"
                "\t}\n"
                "\treturn known == 1;\n"
                "}\n"
                "\n"
                "/* F43-06: vayu_cell27_data=1 umbrella (active ONLY when vayu27=1 && vayu_cell27=1; explicit =0 overrides). */\n"
                "bool\n"
                "vayu_cell27_data_on(void)\n"
                "{\n"
                "\tstatic int known = -1;\n"
                "\n"
                "\tif (known < 0) {\n"
                "\t\tuint32_t c27 = 0, d27 = 0;\n"
                "\t\tbool has_c27 = PE_parse_boot_argn(\"vayu_cell27\", &c27, sizeof(c27)) && c27 == 1;\n"
                "\t\tbool has_d27 = PE_parse_boot_argn(\"vayu_cell27_data\", &d27, sizeof(d27)) && d27 == 1;\n"
                "\t\tknown = (vayu27_enabled() && has_c27 && has_d27) ? 1 : 0;\n"
                "\t}\n"
                "\treturn known == 1;\n"
                "}\n"
                "\n"
                "bool\n"
                "vayu_arg_or(const char *name, bool umbrella_implied)\n"
                "{\n"
                "\tuint32_t value = 0;\n"
                "\n"
                "\tif (PE_parse_boot_argn(name, &value, sizeof(value))) {\n"
                "\t\treturn value != 0;\n"
                "\t}\n"
                "\treturn umbrella_implied;\n"
                "}\n"
                "\n"
                "bool\n"
                "vayu_arg_eq1_or(const char *name, bool umbrella_implied)\n"
                "{\n"
                "\tuint32_t value = 0;\n"
                "\n"
                "\tif (PE_parse_boot_argn(name, &value, sizeof(value))) {\n"
                "\t\treturn value == 1;\n"
                "\t}\n"
                "\treturn umbrella_implied;\n"
                "}\n",
            ),
        ],
    ))

    # 3. bsd/dev/vayu_bt.c — wire vayu_bt_ble_fix, vayu_bt_airpods, vayu_bt_adv_bridge, vayu_bt_ssp_fix under vayu_i27_f43=1
    plan.append((
        dev / "vayu_bt.c",
        [
            (
                "bt_ble_airpods_adv_bridge_f43",
                "F43_06_BT_UMBRELLA",
                "\tvalue = 0;\n"
                "\tif (PE_parse_boot_argn(\"vayu_bt_ble_fix\", &value, sizeof(value)) && value != 0) {\n"
                "\t\tg_ble_fix_enabled = true;\n"
                "\t\tg_lelegacy_enabled = true;\n"
                "\t\tif (g_randaddr_mode == 0) {\n"
                "\t\t\tg_randaddr_mode = 1;\n"
                "\t\t}\n"
                "\t}\n"
                "\t/* F41_09_I27_BT_BOOTARGS: opt-in vayu_bt_airpods=1 & vayu_bt_adv_bridge=1|2 */\n"
                "\t{\n"
                "\t\tuint32_t ap_v = 0, ad_f38 = 0, f41 = 0, br_v = 0;\n"
                "\t\tbool has_br;\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_bt_airpods\", &ap_v, sizeof(ap_v));\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f38\", &ad_f38, sizeof(ad_f38));\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_f41_conn\", &f41, sizeof(f41));\n"
                "\t\tg_airpods_mode = (ap_v != 0);\n"
                "\t\thas_br = PE_parse_boot_argn(\"vayu_bt_adv_bridge\", &br_v, sizeof(br_v));\n"
                "\t\tif (!has_br) {\n"
                "\t\t\tbr_v = (g_airpods_mode || ad_f38 != 0 || f41 != 0) ? 1U : 0U;\n"
                "\t\t}\n",
                "\t/* F43_06_BT_UMBRELLA: vayu_i27_f43=1 implies ble_fix, airpods, adv_bridge (explicit =0 overrides) */\n"
                "\tif (vayu_arg_or(\"vayu_bt_ble_fix\", vayu_i27_f43_on())) {\n"
                "\t\tg_ble_fix_enabled = true;\n"
                "\t\tg_lelegacy_enabled = true;\n"
                "\t\tif (g_randaddr_mode == 0) {\n"
                "\t\t\tg_randaddr_mode = 1;\n"
                "\t\t}\n"
                "\t}\n"
                "\t/* F41_09_I27_BT_BOOTARGS: opt-in vayu_bt_airpods=1 & vayu_bt_adv_bridge=1|2 */\n"
                "\t{\n"
                "\t\tuint32_t ad_f38 = 0, f41 = 0, br_v = 0;\n"
                "\t\tbool has_br;\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f38\", &ad_f38, sizeof(ad_f38));\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_f41_conn\", &f41, sizeof(f41));\n"
                "\t\tg_airpods_mode = vayu_arg_or(\"vayu_bt_airpods\", vayu_i27_f43_on());\n"
                "\t\thas_br = PE_parse_boot_argn(\"vayu_bt_adv_bridge\", &br_v, sizeof(br_v));\n"
                "\t\tif (!has_br) {\n"
                "\t\t\tbr_v = (g_airpods_mode || ad_f38 != 0 || f41 != 0 || vayu_i27_f43_on()) ? 1U : 0U;\n"
                "\t\t}\n",
            ),
            (
                "bt_ssp_fix_f43",
                "F43_06_BT_SSP_UMBRELLA",
                "\tvalue = 0;\n"
                "\tif (PE_parse_boot_argn(\"vayu_bt_ssp_fix\", &value, sizeof(value))) {\n"
                "\t\tg_ssp_fix = value != 0;\n"
                "\t}\n",
                "\t/* F43_06_BT_SSP_UMBRELLA: vayu_i27_f43=1 implies vayu_bt_ssp_fix=1 (explicit =0 overrides) */\n"
                "\tg_ssp_fix = vayu_arg_or(\"vayu_bt_ssp_fix\", vayu_i27_f43_on());\n",
            ),
        ],
    ))

    # 4. bsd/dev/vayu_venus.c — wire vayu_venus_vt and vayu_venus_regs under vayu_i27_f43=1
    plan.append((
        dev / "vayu_venus.c",
        [
            (
                "venus_vt_f43",
                "F43_06_VENUS_VT_UMBRELLA",
                "\t/* N03_VENUS_VT_INIT: strictly opt-in behind vayu_venus_vt=1 (default 0: zero change) */\n"
                "\tPE_parse_boot_argn(\"vayu_venus_vt\", &g_vt_mode, sizeof(g_vt_mode));\n",
                "\t/* N03_VENUS_VT_INIT + F43_06_VENUS_VT_UMBRELLA: vayu_i27_f43=1 implies vayu_venus_vt=1 (explicit =0 overrides) */\n"
                "\tif (!PE_parse_boot_argn(\"vayu_venus_vt\", &g_vt_mode, sizeof(g_vt_mode)) && vayu_i27_f43_on()) {\n"
                "\t\tg_vt_mode = 1;\n"
                "\t}\n",
            ),
            (
                "venus_regs_f43",
                "F43_06_VENUS_REGS_UMBRELLA",
                "\tPE_parse_boot_argn(\"vayu_venus_regs\", &g_regs, sizeof(g_regs));\n",
                "\t/* F43_06_VENUS_REGS_UMBRELLA: vayu_i27_f43=1 implies vayu_venus_regs=1 (explicit =0 overrides) */\n"
                "\tif (!PE_parse_boot_argn(\"vayu_venus_regs\", &g_regs, sizeof(g_regs)) && vayu_i27_f43_on()) {\n"
                "\t\tg_regs = 1;\n"
                "\t}\n",
            ),
        ],
    ))

    # 5. vayu_sleep_f41 consumers under vayu_i27_f43=1 (explicit =0 overrides)
    plan.append((
        dev / "vayu_display_power.c",
        [
            (
                "dp_resume_vsync_f43",
                "vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on()) && vayu_vsync_set_paused != NULL) {  /* F41_06_DP_RESUME_VSYNC",
                "\t\t\tif (vayu_arg(\"vayu_sleep_f41\") && vayu_vsync_set_paused != NULL) {  /* F41_06_DP_RESUME_VSYNC */",
                "\t\t\tif (vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on()) && vayu_vsync_set_paused != NULL) {  /* F41_06_DP_RESUME_VSYNC + F43_06 */",
            ),
            (
                "dp_state_pause_f43",
                "vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on()) && vayu_vsync_set_paused != NULL) {  /* F41_06_DP_STATE_PAUSE",
                "\t\t\t\tif (vayu_arg(\"vayu_sleep_f41\") && vayu_vsync_set_paused != NULL) {  /* F41_06_DP_STATE_PAUSE */",
                "\t\t\t\tif (vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on()) && vayu_vsync_set_paused != NULL) {  /* F41_06_DP_STATE_PAUSE + F43_06 */",
            ),
            (
                "dp_wake_order_f43",
                "vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on())) {  /* F41_06_DP_WAKE_ORDER",
                "\tif (vayu_arg(\"vayu_sleep_f41\")) {  /* F41_06_DP_WAKE_ORDER: INTF_START -> VSYNC_RESUME -> FB_WAKE -> WLED_ON -> CPUFREQ */",
                "\tif (vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on())) {  /* F41_06_DP_WAKE_ORDER + F43_06: INTF_START -> VSYNC_RESUME -> FB_WAKE -> WLED_ON -> CPUFREQ */",
            ),
        ],
    ))

    plan.append((
        dev / "vayu_cpufreq.c",
        [
            (
                "cpufreq_sleep_f41_f43",
                "F43_06_CPUFREQ_SLEEP_UMBRELLA",
                "\tuint32_t f41 = 0;\n"
                "\tif (!PE_parse_boot_argn(\"vayu_sleep_f41\", &f41, sizeof(f41)) || f41 == 0) {\n"
                "\t\treturn;\n"
                "\t}\n",
                "\t/* F43_06_CPUFREQ_SLEEP_UMBRELLA: vayu_i27_f43=1 implies vayu_sleep_f41=1 (explicit =0 overrides) */\n"
                "\tif (!vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on())) {\n"
                "\t\treturn;\n"
                "\t}\n",
            ),
        ],
    ))

    plan.append((
        dev / "vayu_input.c",
        [
            (
                "input_sleep_f41_f43",
                "vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on())",
                "\t\tif (vayu_input_should_wake_display(type, finger, vayu_arg(\"vayu_sleep_wake27\"),\n"
                "\t\t    vayu_display_is_off(), vayu_arg(\"vayu_sleep_f41\"))) {\n",
                "\t\tif (vayu_input_should_wake_display(type, finger, vayu_arg(\"vayu_sleep_wake27\"),\n"
                "\t\t    vayu_display_is_off(), vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on()))) {\n",
            ),
        ],
    ))

    plan.append((
        iokit_arm / "SweetPlatformExpert.cpp",
        [
            (
                "pe_extern_f43",
                "vayu_i27_f43_on(void)",
                "extern \"C\" bool vayu_arg(const char *name);\n",
                "extern \"C\" bool vayu_arg(const char *name);\n"
                "extern \"C\" bool vayu_i27_f43_on(void);\n"
                "extern \"C\" bool vayu_arg_or(const char *name, bool umbrella_implied);\n",
            ),
            (
                "pe_sleep_backoff_f43",
                "vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on())",
                "\t\tuint32_t backoff = vayu_sleep_kernel_refuse_backoff_ms(vayu_arg(\"vayu_sleep_f41\"), n);\n",
                "\t\tuint32_t backoff = vayu_sleep_kernel_refuse_backoff_ms(vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on()), n);\n",
            ),
        ],
    ))

    plan.append((
        iokit_arm / "SweetFramebuffer.cpp",
        [
            (
                "fb_extern_f43",
                "vayu_i27_f43_on(void)",
                "extern \"C\" bool vayu27_enabled(void);           /* bsd/dev/vayu_board.c */\n",
                "extern \"C\" bool vayu27_enabled(void);           /* bsd/dev/vayu_board.c */\n"
                "extern \"C\" bool vayu_i27_f43_on(void);\n"
                "extern \"C\" bool vayu_arg_or(const char *name, bool umbrella_implied);\n",
            ),
            (
                "fb_sleep_f41_f43",
                "F43_06_FB_SLEEP_UMBRELLA",
                "\t(void)PE_parse_boot_argn(\"vayu_sleep_f41\", &sleep_f41, sizeof(sleep_f41));  /* F41_06_FB_NOSLEEP_CPU */\n",
                "\t/* F43_06_FB_SLEEP_UMBRELLA: vayu_i27_f43=1 implies vayu_sleep_f41=1 (explicit =0 overrides) */\n"
                "\tsleep_f41 = vayu_arg_or(\"vayu_sleep_f41\", vayu_i27_f43_on()) ? 1 : 0;  /* F41_06_FB_NOSLEEP_CPU */\n",
            ),
        ],
    ))

    # 6. Cellular vayu_cell27_data=1 umbrella consumers (ONLY when vayu_cell27=1; explicit =0 overrides)
    plan.append((
        dev / "vayu_ipa.c",
        [
            (
                "ipa_include_abi",
                "<sys/vayu_12377_abi.h>",
                "#include <sys/vayu_cell27.h>\n",
                "#include <sys/vayu_12377_abi.h>\n"
                "#include <sys/vayu_cell27.h>\n",
            ),
            (
                "ipa_prepare_cell27_data",
                "F43_06_IPA_PREPARE_UMBRELLA",
                "\tif (!PE_parse_boot_argn(\"vayu_ipa\", &enabled, sizeof(enabled)) || enabled != 1) {\n"
                "\t\tif (enabled != 0) say(\"vayu-ipa: vayu_ipa=%u refused: only 1 enables IPA\\n\", enabled);\n"
                "\t\treturn;\n"
                "\t}\n",
                "\t/* F43_06_IPA_PREPARE_UMBRELLA: vayu_cell27_data=1 implies vayu_ipa=1 (explicit =0 overrides) */\n"
                "\tif (!PE_parse_boot_argn(\"vayu_ipa\", &enabled, sizeof(enabled))) {\n"
                "\t\tenabled = vayu_cell27_data_on() ? 1 : 0;\n"
                "\t}\n"
                "\tif (enabled != 1) {\n"
                "\t\tif (enabled != 0) say(\"vayu-ipa: vayu_ipa=%u refused: only 1 enables IPA\\n\", enabled);\n"
                "\t\treturn;\n"
                "\t}\n",
            ),
            (
                "ipa_probe_cell27_data",
                "F43_06_IPA_PROBE_UMBRELLA",
                "\tif (!PE_parse_boot_argn(\"vayu_ipa\", &enabled, sizeof(enabled)) || enabled != 1) {\n"
                "\t\treturn -1;\n"
                "\t}\n",
                "\t/* F43_06_IPA_PROBE_UMBRELLA */\n"
                "\tif (!vayu_arg_eq1_or(\"vayu_ipa\", vayu_cell27_data_on())) {\n"
                "\t\treturn -1;\n"
                "\t}\n",
            ),
        ],
    ))

    plan.append((
        dev / "vayu_ipa_qmi.c",
        [
            (
                "ipa_qmi_start_cell27_data",
                "F43_06_IPA_QMI_UMBRELLA",
                "\tif (!PE_parse_boot_argn(\"vayu_ipa\", &enabled, sizeof(enabled)) || enabled != 1) {\n"
                "\t\tif (enabled != 0) say(\"vayu-ipa: vayu_ipa=%u refused: only 1 enables the IPA path\\n\", enabled);\n"
                "\t\treturn;\n"
                "\t}\n",
                "\t/* F43_06_IPA_QMI_UMBRELLA: vayu_cell27_data=1 implies vayu_ipa=1 (explicit =0 overrides) */\n"
                "\tif (!PE_parse_boot_argn(\"vayu_ipa\", &enabled, sizeof(enabled))) {\n"
                "\t\tenabled = vayu_cell27_data_on() ? 1 : 0;\n"
                "\t}\n"
                "\tif (enabled != 1) {\n"
                "\t\tif (enabled != 0) say(\"vayu-ipa: vayu_ipa=%u refused: only 1 enables the IPA path\\n\", enabled);\n"
                "\t\treturn;\n"
                "\t}\n",
            ),
            (
                "ipa_qmi_vendor_acks_filter_accept_f43",
                "F43_06_IPA_QMI_FILTER_UMBRELLA",
                "\tPE_parse_boot_argn(\"vayu_ipa_qmi_vendor_acks\", &qmi_vendor_acks, sizeof(qmi_vendor_acks));\n"
                "\tif (qmi_vendor_acks > 1) qmi_vendor_acks = 0;\n"
                "\tPE_parse_boot_argn(\"vayu_ipa_flt_ack\", &qmi_filter_ack, sizeof(qmi_filter_ack));\n"
                "\tif (qmi_filter_ack > 1) qmi_filter_ack = 0;\n"
                "\tPE_parse_boot_argn(\"vayu_ipa_filter_accept\", &qmi_filter_accept, sizeof(qmi_filter_accept));\n"
                "\tif (qmi_filter_accept > 1) qmi_filter_accept = 0;\n",
                "\t/* F43_06_IPA_QMI_FILTER_UMBRELLA: vayu_cell27_data=1 implies filter_accept=1 & vendor_acks=1 (explicit =0 overrides) */\n"
                "\tqmi_vendor_acks = vayu_arg_eq1_or(\"vayu_ipa_qmi_vendor_acks\", vayu_cell27_data_on()) ? 1 : 0;\n"
                "\tPE_parse_boot_argn(\"vayu_ipa_flt_ack\", &qmi_filter_ack, sizeof(qmi_filter_ack));\n"
                "\tif (qmi_filter_ack > 1) qmi_filter_ack = 0;\n"
                "\tqmi_filter_accept = vayu_arg_eq1_or(\"vayu_ipa_filter_accept\", vayu_cell27_data_on()) ? 1 : 0;\n",
            ),
        ],
    ))

    plan.append((
        dev / "vayu_modem.c",
        [
            (
                "modem_client_ipa_wanted_f43",
                "F43_06_MODEM_IPA_UMBRELLA",
                "\treturn PE_parse_boot_argn(\"vayu_ipa\", &enabled, sizeof(enabled)) && enabled == 1;\n",
                "\t(void)enabled;\n"
                "\t/* F43_06_MODEM_IPA_UMBRELLA: vayu_cell27_data=1 implies vayu_ipa=1 (explicit =0 overrides) */\n"
                "\treturn vayu_arg_eq1_or(\"vayu_ipa\", vayu_cell27_data_on());\n",
            ),
        ],
    ))

    plan.append((
        dev / "vayu_pas.c",
        [
            (
                "pas_ipa_smp2p_f43",
                "F43_06_PAS_IPA_UMBRELLA",
                "\tif (rp->smem_host == 1 && rp->smp2p_ours == 428 &&\n"
                "\t    PE_parse_boot_argn(\"vayu_ipa\", &ipa_arg, sizeof(ipa_arg)) && ipa_arg == 1 && ipa_firmware_up()) {\n",
                "\t(void)ipa_arg;\n"
                "\t/* F43_06_PAS_IPA_UMBRELLA: vayu_cell27_data=1 implies vayu_ipa=1 (explicit =0 overrides) */\n"
                "\tif (rp->smem_host == 1 && rp->smp2p_ours == 428 &&\n"
                "\t    vayu_arg_eq1_or(\"vayu_ipa\", vayu_cell27_data_on()) && ipa_firmware_up()) {\n",
            ),
        ],
    ))

    plan.append((
        dev / "vayu_cell.c",
        [
            (
                "cell_want_wds_f43",
                "F43_06_CELL_WDS_UMBRELLA",
                "\t\tbool want_wds = PE_parse_boot_argn(\"vayu_wds\", &wds, sizeof(wds)) && wds == 1;\n",
                "\t\t(void)wds;\n"
                "\t\t/* F43_06_CELL_WDS_UMBRELLA: vayu_cell27_data=1 implies vayu_wds=1 (explicit =0 overrides) */\n"
                "\t\tbool want_wds = vayu_arg_eq1_or(\"vayu_wds\", vayu_cell27_data_on());\n",
            ),
        ],
    ))

    plan.append((
        dev / "hakios.mpss.c",
        [
            (
                "mpss_include_abi",
                "<sys/vayu_12377_abi.h>",
                "#include <pexpert/pexpert.h>\n",
                "#include <pexpert/pexpert.h>\n"
                "#include <sys/vayu_12377_abi.h>\n",
            ),
            (
                "mpss_wds_f43",
                "F43_06_MPSS_WDS_UMBRELLA",
                "\tif (PE_parse_boot_argn(\"vayu_wds\", &vayu_wds, sizeof(vayu_wds)) && vayu_wds == 1) {\n",
                "\t(void)vayu_wds;\n"
                "\t/* F43_06_MPSS_WDS_UMBRELLA: vayu_cell27_data=1 implies vayu_wds=1 (explicit =0 overrides) */\n"
                "\tif (vayu_arg_eq1_or(\"vayu_wds\", vayu_cell27_data_on())) {\n",
            ),
        ],
    ))

    # 7. CRITICAL IPA flt_lift Fix (bsd/dev/vayu_ipa_data.c)
    plan.append((
        dev / "vayu_ipa_data.c",
        [
            (
                "ipa_data_includes_f43",
                "<sys/vayu_i27_f43_umbrella.h>",
                "#include <sys/vayu_f42_03_logic.h>\n",
                "#include <sys/vayu_12377_abi.h>\n"
                "#include <sys/vayu_f42_03_logic.h>\n"
                "#include <sys/vayu_i27_f43_umbrella.h>\n",
            ),
            (
                "ipa_data_flt_lift_statics",
                "static uint32_t flt_lift;",
                "static bool prepared, ready, filter_failed, stopping, thread_running;\n",
                "static bool prepared, ready, filter_failed, stopping, thread_running;\n"
                "/* F43-06: vayu_ipa_flt_lift=1 (or default-on via vayu_cell_failover=1 / vayu_cell27_data=1):\n"
                " * unimplemented optional modem filter requests are counted/logged without poisoning ready=false. */\n"
                "static uint32_t flt_lift;\n"
                "static uint64_t flt_lifted;\n",
            ),
            (
                "ipa_data_umbrella_gate",
                "F43_06_IPA_DATA_UMBRELLA",
                "\tif (!PE_parse_boot_argn(\"vayu_ipa_data\", &enabled, sizeof(enabled)) || enabled == 0) return true;\n",
                "\t/* F43_06_IPA_DATA_UMBRELLA: vayu_cell27_data=1 implies vayu_ipa_data=1 (explicit =0 overrides) */\n"
                "\tif (!PE_parse_boot_argn(\"vayu_ipa_data\", &enabled, sizeof(enabled))) {\n"
                "\t\tenabled = vayu_cell27_data_on() ? 1 : 0;\n"
                "\t}\n"
                "\tif (enabled == 0) return true;\n",
            ),
            (
                "ipa_data_parse_flt_lift",
                "vayu_f43_ipa_resolve_flt_lift",
                "\tPE_parse_boot_argn(\"vayu_ipa_flt_diag\", &flt_diag, sizeof(flt_diag));\n"
                "\tif (flt_diag > 1) flt_diag = 0;\n",
                "\tPE_parse_boot_argn(\"vayu_ipa_flt_diag\", &flt_diag, sizeof(flt_diag));\n"
                "\t{\n"
                "\t\tuint32_t flt_lift_raw = 0;\n"
                "\t\tbool has_flt_lift = PE_parse_boot_argn(\"vayu_ipa_flt_lift\", &flt_lift_raw, sizeof(flt_lift_raw));\n"
                "\t\tbool cell_failover_on = vayu_arg_or(\"vayu_cell_failover\", vayu_cell27_data_on());\n"
                "\t\tflt_lift = vayu_f43_ipa_resolve_flt_lift(vayu_cell27_data_on(),\n"
                "\t\t    cell_failover_on ? 1u : 0u, has_flt_lift, flt_lift_raw);\n"
                "\t\tflt_lifted = 0;\n"
                "\t\tif (flt_lift != 0) {\n"
                "\t\t\tsay(\"vayu-ipa-data: vayu_ipa_flt_lift=1%s: a modem filter request this AP cannot answer is \"\n"
                "\t\t\t    \"counted and said, and it no longer closes the data path\\n\",\n"
                "\t\t\t    !has_flt_lift ? (vayu_cell27_data_on() ? \" (via vayu_cell27_data=1)\" : \" (via vayu_cell_failover=1)\") : \"\");\n"
                "\t\t}\n"
                "\t}\n"
                "\tif (flt_diag > 1) flt_diag = 0;\n",
            ),
            (
                "ipa_data_fix_banner_flt_lift",
                "vayu_f42_ipa_format_banner(qmi_fa, qmi_va, flt_lift == 1, filter_failed",
                "\t{\n"
                "\t\tuint32_t qmi_fa = 0, qmi_va = 0;\n"
                "\t\tchar ipa_banner[256];\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_ipa_filter_accept\", &qmi_fa, sizeof(qmi_fa)) && qmi_fa > 1) qmi_fa = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_ipa_qmi_vendor_acks\", &qmi_va, sizeof(qmi_va)) && qmi_va > 1) qmi_va = 0;\n"
                "\t\t(void)vayu_f42_ipa_format_banner(qmi_fa == 1, qmi_va == 1, false, filter_failed,\n"
                "\t\t    ipa_banner, sizeof(ipa_banner));\n"
                "\t\tsay(\"%s\", ipa_banner);\n"
                "\t}\n",
                "\t{\n"
                "\t\tbool qmi_fa = vayu_arg_eq1_or(\"vayu_ipa_filter_accept\", vayu_cell27_data_on());\n"
                "\t\tbool qmi_va = vayu_arg_eq1_or(\"vayu_ipa_qmi_vendor_acks\", vayu_cell27_data_on());\n"
                "\t\tchar ipa_banner[256];\n"
                "\t\t(void)vayu_f42_ipa_format_banner(qmi_fa, qmi_va, flt_lift == 1, filter_failed,\n"
                "\t\t    ipa_banner, sizeof(ipa_banner));\n"
                "\t\tsay(\"%s\", ipa_banner);\n"
                "\t}\n",
            ),
            (
                "ipa_data_fix_filter_error_no_latch",
                "vayu_f43_ipa_filter_error_step",
                "void\n"
                "vayu_ipa_data_filter_error(void)\n"
                "{\n"
                "\tif (!filter_failed) say(\"vayu-ipa-data: modem requested unimplemented filter installation; WDS/data blocked\\n\");\n"
                "\tfilter_failed = true;\n"
                "\tready = false;\n"
                "}\n",
                "void\n"
                "vayu_ipa_data_filter_error(void)\n"
                "{\n"
                "\tif (vayu_f43_ipa_filter_error_step(flt_lift, &filter_failed, &ready, &flt_lifted)) {\n"
                "\t\tif (flt_lift == 1) {\n"
                "\t\t\tsay(\"vayu-ipa-data: vayu_ipa_flt_lift=1: modem filter request not implemented \"\n"
                "\t\t\t    \"(%llu so far); the data path is not closed by it\\n\",\n"
                "\t\t\t    (unsigned long long)flt_lifted);\n"
                "\t\t} else {\n"
                "\t\t\tsay(\"vayu-ipa-data: modem requested unimplemented filter installation; WDS/data blocked\\n\");\n"
                "\t\t}\n"
                "\t}\n"
                "}\n",
            ),
        ],
    ))

    # 8. bsd/dev/vayu_cell_data.c — wire wda_dl_agg=0 + 1-shot normalize + vayu_cell27_data=1
    plan.append((
        dev / "vayu_cell_data.c",
        [
            (
                "cell_data_includes_f43",
                "<sys/vayu_i27_cell_wda_f39.h>",
                "#include <sys/vayu_cell_data.h>\n",
                "#include <sys/vayu_cell_data.h>\n"
                "#include <sys/vayu_bb_qmux.h>\n"
                "#include <sys/vayu_i27_cell_wda_f39.h>\n"
                "#include <sys/vayu_i27_f43_umbrella.h>\n",
            ),
            (
                "cell_data_wda_fields",
                "struct vayu_i27_wda_state f39_wda;",
                "\tuint32_t wda_ul_agg, wda_dl_datagrams, wda_dl_size;\n",
                "\tuint32_t wda_ul_agg, wda_dl_agg, wda_dl_datagrams, wda_dl_size;\n"
                "\tstruct vayu_i27_wda_state f39_wda;\n",
            ),
            (
                "cell_data_wda_normalize_helper",
                "data_wda_normalize(",
                "static void\n"
                "data_wda(void)\n"
                "{\n"
                "\tstruct vayu_cell_wda_set_format_req req = { 0 };\n"
                "\tstruct vayu_cell_wda_set_format_resp resp = { 0 };\n"
                "\tint ret;\n"
                "\n"
                "\treq.link_layer_protocol = VAYU_CELL_RAW_IP;\n"
                "\treq.uplink_aggregation = data.wda_ul_agg;      /* VAYU_CELL_QMAP unless vayu_cell_wda_ul_agg=0 */\n"
                "\treq.downlink_aggregation = VAYU_CELL_QMAP;\n",
                "static void\n"
                "data_wda_normalize(struct vayu_cell_wda_set_format_req *req,\n"
                "    struct vayu_cell_wda_set_format_resp *resp)\n"
                "{\n"
                "\tstruct vayu_bbq_norm_stats norm;\n"
                "\tstruct vayu_cell_wda_set_format_req clean = *req;\n"
                "\tstruct vayu_cell_wda_set_format_resp second = { 0 };\n"
                "\tuint8_t normalized[sizeof(data.raw_reply)];\n"
                "\tenum vayu_i27_wda_action act;\n"
                "\tint ret;\n"
                "\n"
                "\tact = vayu_i27_wda_decide(&data.f39_wda, req->downlink_aggregation,\n"
                "\t    resp->dl_valid, resp->dl, resp->dl_size_valid, resp->dl_size);\n"
                "\tif (act == VAYU_WDA_ACT_ACCEPT) {\n"
                "\t\treturn;\n"
                "\t}\n"
                "\tif (data.raw_length > 0) {\n"
                "\t\tuint32_t nlen = vayu_bbq_wda_normalize_resp(data.raw_reply, (uint32_t)data.raw_length,\n"
                "\t\t    normalized, (uint32_t)sizeof(normalized), VAYU_BBQ_NORM_STRIP_APPLE, &norm);\n"
                "\t\tif (nlen != 0) {\n"
                "\t\t\tsay(\"vayu-cell-data: f43 WDA normalize: %u -> %u bytes, rewritten %u, stripped %u, 0x16 %#x -> %#x\\n\",\n"
                "\t\t\t    norm.in_len, norm.out_len, norm.rewritten, norm.stripped, norm.dl_size_old, norm.dl_size_new);\n"
                "\t\t}\n"
                "\t}\n"
                "\tif (act == VAYU_WDA_ACT_ACCEPT_BENIGN_DL0) {\n"
                "\t\tsay(\"vayu-cell-data: f43 WDA: DL agg=0 already active; small TLV 0x16 (%#x) is benign, no retry\\n\",\n"
                "\t\t    resp->dl_size);\n"
                "\t\treturn;\n"
                "\t}\n"
                "\tclean.downlink_aggregation = 0;\n"
                "\tclean.downlink_max_datagrams = 1;\n"
                "\tclean.downlink_max_size = VAYU_BBQ_WDA_DL_SIZE_FIX;\n"
                "\tdata.raw_want = true;\n"
                "\tret = data_request(\"WDA Set Data Format (f43 normalize 1-shot)\", data.wda_node, data.wda_port,\n"
                "\t    VAYU_CELL_WDA_SET_DATA_FORMAT, vayu_cell_wda_set_format_req_ei, &clean,\n"
                "\t    vayu_cell_wda_set_format_resp_ei, &second, &second.result);\n"
                "\tdata.raw_want = false;\n"
                "\tif (data_idempotent_ok(ret, (struct vayu_cell_result_resp *)&second)) {\n"
                "\t\t*resp = second;\n"
                "\t\treq->downlink_aggregation = clean.downlink_aggregation;\n"
                "\t\treq->downlink_max_datagrams = clean.downlink_max_datagrams;\n"
                "\t\treq->downlink_max_size = clean.downlink_max_size;\n"
                "\t}\n"
                "}\n"
                "\n"
                "static void\n"
                "data_wda(void)\n"
                "{\n"
                "\tstruct vayu_cell_wda_set_format_req req = { 0 };\n"
                "\tstruct vayu_cell_wda_set_format_resp resp = { 0 };\n"
                "\tint ret;\n"
                "\n"
                "\treq.link_layer_protocol = VAYU_CELL_RAW_IP;\n"
                "\treq.uplink_aggregation = data.wda_ul_agg;      /* VAYU_CELL_QMAP unless vayu_cell_wda_ul_agg=0 */\n"
                "\treq.downlink_aggregation = data.wda_dl_agg;    /* F43-06: 0 under vayu_cell27_data=1 / vayu_i27_f43=1 */\n",
            ),
            (
                "cell_data_invoke_wda_normalize",
                "data_wda_normalize(&req, &resp);",
                "\tif (data_idempotent_ok(ret, (struct vayu_cell_result_resp *)&resp)) {\n"
                "\t\tsay(\"vayu-cell-data: WDA data format accepted\\n\");\n",
                "\tif (data_idempotent_ok(ret, (struct vayu_cell_result_resp *)&resp)) {\n"
                "\t\tdata_wda_normalize(&req, &resp);\n"
                "\t\tsay(\"vayu-cell-data: WDA data format accepted\\n\");\n",
            ),
            (
                "cell_data_want_wds_umbrella",
                "F43_06_CELL_DATA_WDS_UMBRELLA",
                "\twant_wds = PE_parse_boot_argn(\"vayu_wds\", &wds, sizeof(wds)) && wds == 1;\n",
                "\t/* F43_06_CELL_DATA_WDS_UMBRELLA: vayu_cell27_data=1 implies vayu_wds=1 (explicit =0 overrides) */\n"
                "\tif (!PE_parse_boot_argn(\"vayu_wds\", &wds, sizeof(wds))) {\n"
                "\t\twds = vayu_cell27_data_on() ? 1 : 0;\n"
                "\t}\n"
                "\twant_wds = (wds == 1);\n",
            ),
            (
                "cell_data_init_wda_dl_agg",
                "vayu_i27_wda_state_init(&data.f39_wda",
                "\t\tdata.wda_ul_agg = VAYU_CELL_QMAP;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_cell_wda_ul_agg\", &v, sizeof(v)) && v == 0) {\n"
                "\t\t\tdata.wda_ul_agg = 0;\n"
                "\t\t}\n",
                "\t\tdata.wda_ul_agg = VAYU_CELL_QMAP;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_cell_wda_ul_agg\", &v, sizeof(v)) && v == 0) {\n"
                "\t\t\tdata.wda_ul_agg = 0;\n"
                "\t\t}\n"
                "\t\t{\n"
                "\t\t\tuint32_t f38 = 0, f39 = 0, dl_v = 0, norm_v = 0;\n"
                "\t\t\tbool umb = vayu_cell27_data_on() || vayu_i27_f43_on() ||\n"
                "\t\t\t    (PE_parse_boot_argn(\"vayu_i27_f38\", &f38, sizeof(f38)) && f38 != 0) ||\n"
                "\t\t\t    (PE_parse_boot_argn(\"vayu_i27_f39_hw\", &f39, sizeof(f39)) && f39 != 0);\n"
                "\t\t\tbool has_dl = PE_parse_boot_argn(\"vayu_cell_wda_dl_agg\", &dl_v, sizeof(dl_v));\n"
                "\t\t\tbool has_norm = PE_parse_boot_argn(\"vayu_cell_wda_norm\", &norm_v, sizeof(norm_v));\n"
                "\t\t\tvayu_i27_wda_state_init(&data.f39_wda, umb, has_dl, dl_v, has_norm, norm_v == 1);\n"
                "\t\t\tdata.wda_dl_agg = data.f39_wda.wda_dl_agg;\n"
                "\t\t}\n",
            ),
        ],
    ))

    # 9. bsd/sys/vayu_cell_net.h + bsd/dev/vayu_cell_net.c + bsd/dev/vayu_wifi_sta.c
    plan.append((
        sys_dir / "vayu_cell_net.h",
        [
            (
                "cell_net_h_export_reassert",
                "vayu_cell_net_reassert_default(void);",
                "void vayu_cell_net_get_status(struct vayu_cell_net_status *status);\n",
                "/* F43-06: Reassert pdp_ip0/en1 default route without hijacking en0 Wi-Fi default route. */\n"
                "void vayu_cell_net_reassert_default(void);\n"
                "void vayu_cell_net_get_status(struct vayu_cell_net_status *status);\n",
            ),
        ],
    ))

    plan.append((
        dev / "vayu_cell_net.c",
        [
            (
                "cell_net_includes_f43",
                "<sys/vayu_i27_cell_wda_f39.h>",
                "#include <sys/vayu_cell_net.h>\n",
                "#include <sys/vayu_cell_net.h>\n"
                "#include <sys/vayu_i27_cell_wda_f39.h>\n"
                "#include <sys/vayu_i27_f43_umbrella.h>\n",
            ),
            (
                "cell_net_struct_fields",
                "bool     route_reassert;",
                "\tbool     pending;\n",
                "\tbool     pending;\n"
                "\tbool     route_reassert;\n"
                "\tbool     mru_floor;\n",
            ),
            (
                "cell_net_apply_en0_safe_route",
                "F43_06_EN0_SAFE_APPLY_ROUTE",
                "\tif (cell_net.default_route && applied->fully_configured) {\n"
                "\t\tapplied->route_set = cell_net_route_add(request->gateway);\n"
                "\t}\n",
                "\t/* F43_06_EN0_SAFE_APPLY_ROUTE: protect active Wi-Fi en0 default route via vayu_i27_route_reassert_plan() */\n"
                "\tif (cell_net.default_route && applied->fully_configured) {\n"
                "\t\tif (cell_net.mru_floor) {\n"
                "\t\t\tstruct sockaddr_in dst = { .sin_len = sizeof(dst), .sin_family = AF_INET };\n"
                "\t\t\tstruct rtentry *rt = rtalloc1((struct sockaddr *)&dst, 0, 0);\n"
                "\t\t\tchar cur_if[IFNAMSIZ] = \"\";\n"
                "\t\t\tbool has_cur = false;\n"
                "\t\t\tenum vayu_i27_route_action ract;\n"
                "\n"
                "\t\t\tif (rt != NULL) {\n"
                "\t\t\t\thas_cur = true;\n"
                "\t\t\t\tif (rt->rt_ifp != NULL) {\n"
                "\t\t\t\t\tsnprintf(cur_if, sizeof(cur_if), \"%s%u\",\n"
                "\t\t\t\t\t    ifnet_name(rt->rt_ifp), ifnet_unit(rt->rt_ifp));\n"
                "\t\t\t\t}\n"
                "\t\t\t\trtfree(rt);\n"
                "\t\t\t}\n"
                "\t\t\tract = vayu_i27_route_reassert_plan(cell_net.default_route, request->up,\n"
                "\t\t\t    applied->fully_configured, request->gateway, has_cur, cur_if, cell_net.name);\n"
                "\t\t\tif (ract == VAYU_ROUTE_ACT_SKIP_OTHER_IF) {\n"
                "\t\t\t\tsay(\"vayu-cell-net: default route belongs to %s; keeping it intact (no hijack)\\n\",\n"
                "\t\t\t\t    cur_if);\n"
                "\t\t\t\tapplied->route_set = false;\n"
                "\t\t\t} else if (ract == VAYU_ROUTE_ACT_DELETE_AND_ADD) {\n"
                "\t\t\t\tcell_net_route_delete(request->gateway);\n"
                "\t\t\t\tapplied->route_set = cell_net_route_add(request->gateway);\n"
                "\t\t\t} else if (ract == VAYU_ROUTE_ACT_ADD_ONLY) {\n"
                "\t\t\t\tapplied->route_set = cell_net_route_add(request->gateway);\n"
                "\t\t\t}\n"
                "\t\t} else {\n"
                "\t\t\tapplied->route_set = cell_net_route_add(request->gateway);\n"
                "\t\t}\n"
                "\t}\n",
            ),
            (
                "cell_net_thread_reassert_loop",
                "vayu_i27_route_reassert_plan(cell_net.default_route, request.up",
                "\t\twhile (!cell_net.pending) {\n"
                "\t\t\tmsleep(&cell_net.pending, &cell_net_lock, PZERO, \"vayu-cell-net\", NULL);\n"
                "\t\t}\n"
                "\t\trequest = cell_net.request;\n"
                "\t\tcell_net.pending = false;\n"
                "\t\tapplied = cell_net.applied;\n"
                "\t\tlck_mtx_unlock(&cell_net_lock);\n"
                "\n"
                "\t\tcell_net_apply(&request, &applied, &so);\n"
                "\n"
                "\t\tlck_mtx_lock(&cell_net_lock);\n"
                "\t\tcell_net.applied = applied;\n"
                "\t\tcell_net.applied_generation = request.generation;\n",
                "\t\tbool do_pending = false;\n"
                "\t\tbool do_reassert = false;\n"
                "\n"
                "\t\twhile (!cell_net.pending && !cell_net.route_reassert) {\n"
                "\t\t\tmsleep(&cell_net.pending, &cell_net_lock, PZERO, \"vayu-cell-net\", NULL);\n"
                "\t\t}\n"
                "\t\tdo_pending = cell_net.pending;\n"
                "\t\tdo_reassert = cell_net.route_reassert;\n"
                "\t\trequest = cell_net.request;\n"
                "\t\tcell_net.pending = false;\n"
                "\t\tcell_net.route_reassert = false;\n"
                "\t\tapplied = cell_net.applied;\n"
                "\t\tlck_mtx_unlock(&cell_net_lock);\n"
                "\n"
                "\t\tif (do_pending) {\n"
                "\t\t\tcell_net_apply(&request, &applied, &so);\n"
                "\t\t} else if (do_reassert && cell_net.default_route && request.up &&\n"
                "\t\t    applied.fully_configured && applied.gateway != 0) {\n"
                "\t\t\tstruct sockaddr_in dst = { .sin_len = sizeof(dst), .sin_family = AF_INET };\n"
                "\t\t\tstruct rtentry *rt = rtalloc1((struct sockaddr *)&dst, 0, 0);\n"
                "\t\t\tchar cur_if[IFNAMSIZ] = \"\";\n"
                "\t\t\tbool has_cur = false;\n"
                "\t\t\tenum vayu_i27_route_action ract;\n"
                "\n"
                "\t\t\tif (rt != NULL) {\n"
                "\t\t\t\thas_cur = true;\n"
                "\t\t\t\tif (rt->rt_ifp != NULL) {\n"
                "\t\t\t\t\tsnprintf(cur_if, sizeof(cur_if), \"%s%u\",\n"
                "\t\t\t\t\t    ifnet_name(rt->rt_ifp), ifnet_unit(rt->rt_ifp));\n"
                "\t\t\t\t}\n"
                "\t\t\t\trtfree(rt);\n"
                "\t\t\t}\n"
                "\t\t\tract = vayu_i27_route_reassert_plan(cell_net.default_route, request.up,\n"
                "\t\t\t    applied.fully_configured, applied.gateway, has_cur, cur_if, cell_net.name);\n"
                "\t\t\tif (ract == VAYU_ROUTE_ACT_SKIP_OTHER_IF) {\n"
                "\t\t\t\tsay(\"vayu-cell-net: default route belongs to another interface (%s); leaving it intact\\n\",\n"
                "\t\t\t\t    cur_if);\n"
                "\t\t\t} else if (ract == VAYU_ROUTE_ACT_DELETE_AND_ADD) {\n"
                "\t\t\t\tcell_net_route_delete(applied.gateway);\n"
                "\t\t\t\tapplied.route_set = cell_net_route_add(applied.gateway);\n"
                "\t\t\t} else if (ract == VAYU_ROUTE_ACT_ADD_ONLY) {\n"
                "\t\t\t\tapplied.route_set = cell_net_route_add(applied.gateway);\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\n"
                "\t\tlck_mtx_lock(&cell_net_lock);\n"
                "\t\tcell_net.applied = applied;\n"
                "\t\tif (do_pending) {\n"
                "\t\t\tcell_net.applied_generation = request.generation;\n"
                "\t\t}\n",
            ),
            (
                "cell_net_init_umbrella",
                "F43_06_CELL_NET_WDS_UMBRELLA",
                "\twant_wds = PE_parse_boot_argn(\"vayu_wds\", &wds, sizeof(wds)) && wds == 1;\n",
                "\t/* F43_06_CELL_NET_WDS_UMBRELLA: vayu_cell27_data=1 implies vayu_wds=1 (explicit =0 overrides) */\n"
                "\tif (!PE_parse_boot_argn(\"vayu_wds\", &wds, sizeof(wds))) {\n"
                "\t\twds = vayu_cell27_data_on() ? 1 : 0;\n"
                "\t}\n"
                "\twant_wds = (wds == 1);\n",
            ),
            (
                "cell_net_init_wds_default_and_mru",
                "F43_06_CELL_NET_DEFAULT_UMBRELLA",
                "\t\tPE_parse_boot_argn(\"vayu_wds_default\", &wds_default, sizeof(wds_default));\n"
                "\t\tcell_net.default_route = wds_default == 1;\n",
                "\t\t/* F43_06_CELL_NET_DEFAULT_UMBRELLA: vayu_cell27_data=1 implies vayu_wds_default=1 (explicit =0 overrides) */\n"
                "\t\tcell_net.default_route = vayu_arg_eq1_or(\"vayu_wds_default\", vayu_cell27_data_on());\n"
                "\t\tcell_net.mru_floor = vayu_cell27_data_on() || vayu_i27_f43_on();\n"
                "\t\t(void)wds_default;\n",
            ),
            (
                "cell_net_rx_mru_floor",
                "vayu_f43_cell_rx_limit(",
                "\tifp = cell_net.ifp;\n"
                "\tif (ifp == NULL || total > ifnet_mtu(ifp) ||\n"
                "\t    (ifnet_flags(ifp) & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) {\n",
                "\tifp = cell_net.ifp;\n"
                "\tif (ifp == NULL || total > vayu_f43_cell_rx_limit(ifnet_mtu(ifp), cell_net.mru_floor) ||\n"
                "\t    (ifnet_flags(ifp) & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) {\n",
            ),
            (
                "cell_net_reassert_fn",
                "vayu_cell_net_reassert_default(void)\n{",
                "void\n"
                "vayu_cell_net_get_status(struct vayu_cell_net_status *status)\n",
                "void\n"
                "vayu_cell_net_reassert_default(void)\n"
                "{\n"
                "\tlck_mtx_lock(&cell_net_lock);\n"
                "\tif (cell_net.thread_started && cell_net.default_route && cell_net.request.up &&\n"
                "\t    cell_net.applied.fully_configured && cell_net.applied.gateway != 0) {\n"
                "\t\tcell_net.route_reassert = true;\n"
                "\t\twakeup(&cell_net.pending);\n"
                "\t}\n"
                "\tlck_mtx_unlock(&cell_net_lock);\n"
                "}\n"
                "\n"
                "void\n"
                "vayu_cell_net_get_status(struct vayu_cell_net_status *status)\n",
            ),
        ],
    ))

    plan.append((
        dev / "vayu_wifi_sta.c",
        [
            (
                "wifi_sta_include_cell_net",
                "<sys/vayu_cell_net.h>",
                "#include <sys/vayu_wifi_net.h>\n",
                "#include <sys/vayu_cell_net.h>\n"
                "#include <sys/vayu_wifi_net.h>\n",
            ),
            (
                "wifi_sta_leave_reassert_cell",
                "F43_06_STA_LEAVE_CELL_FAILOVER",
                "\tvayu_rsn_forget();\n"
                "\to->log(\"vayu-wifi: W25r leave: OK the network is left\\n\");\n",
                "\tvayu_rsn_forget();\n"
                "\t/* F43_06_STA_LEAVE_CELL_FAILOVER: restore pdp_ip0 default route when Wi-Fi leaves */\n"
                "\tif (vayu_arg_or(\"vayu_cell_failover\", vayu_cell27_data_on())) {\n"
                "\t\tvayu_cell_net_reassert_default();\n"
                "\t}\n"
                "\to->log(\"vayu-wifi: W25r leave: OK the network is left\\n\");\n",
            ),
            (
                "wifi_sta_ap_left_reassert_cell",
                "F43_06_STA_AP_LEFT_CELL_FAILOVER",
                "\t\tif (vayu_net_linked() && st.ap_left) {\n"
                "\t\t\to->log(\"vayu-wifi: W25r station: the AP is gone (reason %u), the link is down\\n\", st.ap_reason);\n"
                "\t\t\tvayu_net_stop();\n"
                "\t\t\tjoin_finish(o, true, true, true, true);\n"
                "\t\t}\n",
                "\t\tif (vayu_net_linked() && st.ap_left) {\n"
                "\t\t\to->log(\"vayu-wifi: W25r station: the AP is gone (reason %u), the link is down\\n\", st.ap_reason);\n"
                "\t\t\tvayu_net_stop();\n"
                "\t\t\tjoin_finish(o, true, true, true, true);\n"
                "\t\t\t/* F43_06_STA_AP_LEFT_CELL_FAILOVER */\n"
                "\t\t\tif (vayu_arg_or(\"vayu_cell_failover\", vayu_cell27_data_on())) {\n"
                "\t\t\t\tvayu_cell_net_reassert_default();\n"
                "\t\t\t}\n"
                "\t\t}\n",
            ),
        ],
    ))

    # 10. bsd/dev/vayu_sms.c — wire vayu_i27_sms_refresh_state (QMI err 47 backoff + quiet log dedup)
    plan.append((
        dev / "vayu_sms.c",
        [
            (
                "sms_include_wda_f39",
                "<sys/vayu_i27_cell_wda_f39.h>",
                "#include <sys/vayu_sms.h>\n",
                "#include <sys/vayu_sms.h>\n"
                "#include <sys/vayu_i27_cell_wda_f39.h>\n",
            ),
            (
                "sms_state_f39_refresh",
                "struct vayu_i27_sms_refresh_state f39_refresh;",
                "\tuint64_t next_refresh_ms, next_config_ms;\n",
                "\tuint64_t next_refresh_ms, next_config_ms;\n"
                "\tstruct vayu_i27_sms_refresh_state f39_refresh;\n",
            ),
            (
                "sms_err47_backoff",
                "vayu_i27_sms_on_list_reply(&sms.f39_refresh",
                "\t\tif (ret == 0) {\n"
                "\t\t\tif (response.list10_valid) {\n",
                "\t\t{\n"
                "\t\t\tbool sched_retry = false;\n"
                "\t\t\tuint64_t retry_ms = 0;\n"
                "\t\t\tif (vayu_i27_sms_on_list_reply(&sms.f39_refresh, ret, response.result.error,\n"
                "\t\t\t    now_ms(), &sched_retry, &retry_ms)) {\n"
                "\t\t\t\tif (sched_retry) {\n"
                "\t\t\t\t\tsms.next_refresh_ms = retry_ms;\n"
                "\t\t\t\t\tsay(\"vayu-sms: storage %u not ready (QMI err 47); skipping sweep, retry %u/%u in 5s\\n\",\n"
                "\t\t\t\t\t    (unsigned int)storage, sms.f39_refresh.not_ready_retries,\n"
                "\t\t\t\t\t    VAYU_SMS_NOT_READY_MAX_RETRIES);\n"
                "\t\t\t\t}\n"
                "\t\t\t\treturn 0;\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\t\tif (ret == 0) {\n"
                "\t\t\tif (response.list10_valid) {\n",
            ),
            (
                "sms_quiet_zero_dedup",
                "vayu_i27_sms_should_log_count(&sms.f39_refresh",
                "\t\t\tsay(\"vayu-sms: list messages: tag %u answered; storage %u lists %u message(s)\\n\",\n"
                "\t\t\t    (unsigned int)tags[attempt], (unsigned int)storage, (unsigned int)list.count);\n",
                "\t\t\tif (vayu_i27_sms_should_log_count(&sms.f39_refresh, quiet, list.count)) {\n"
                "\t\t\t\tsay(\"vayu-sms: list messages: tag %u answered; storage %u lists %u message(s)\\n\",\n"
                "\t\t\t\t    (unsigned int)tags[attempt], (unsigned int)storage, (unsigned int)list.count);\n"
                "\t\t\t}\n",
            ),
        ],
    ))

    # 11. bsd/dev/vayu_voice.c — port F42-03 audio path selection + dial refusal record_generation++ + vayu_voice_f41/vayu_i27_f43
    plan.append((
        dev / "vayu_voice.c",
        [
            (
                "voice_includes_f43",
                "<sys/vayu_f42_03_logic.h>",
                "#include <sys/vayu_cell27.h>\n",
                "#include <sys/vayu_12377_abi.h>\n"
                "#include <sys/vayu_cell27.h>\n"
                "#include <sys/vayu_f42_03_logic.h>\n"
                "#include <sys/vayu_i27_f43_umbrella.h>\n",
            ),
            (
                "voice_state_f41_fields",
                "uint32_t voice_f41_arg, route_fix_arg;",
                "\tuint32_t nolist_arg, bind_fix_arg;\n",
                "\tuint32_t nolist_arg, bind_fix_arg;\n"
                "\tuint32_t voice_f41_arg, route_fix_arg;\n",
            ),
            (
                "voice_select_audio_path_f42",
                "vayu_f42_voice_select_audio_path(",
                "\tfor (uint32_t i = 0; i < calls->count; i++) {\n"
                "\t\tuint32_t one = (calls->call[i].mode == VAYU_VOICE_MODE_LTE ||\n"
                "\t\t    calls->call[i].type == VAYU_VOICE_TYPE_VOICE_IP) ? 2 : 3;\n",
                "\tfor (uint32_t i = 0; i < calls->count; i++) {\n"
                "\t\tbool volte_act = (calls->call[i].mode == VAYU_VOICE_MODE_LTE &&\n"
                "\t\t    (calls->call[i].state == VAYU_VOICE_STATE_CONVERSATION ||\n"
                "\t\t     calls->call[i].state == VAYU_VOICE_STATE_HOLD));\n"
                "\t\tuint32_t one = vayu_f42_voice_select_audio_path(voice.voice_f41_arg != 0,\n"
                "\t\t    calls->call[i].state, calls->call[i].mode, calls->call[i].type,\n"
                "\t\t    voice.call_type_arg, volte_act);\n",
            ),
            (
                "voice_dial_refusal_bump_gen",
                "F43-06 / F42-03: bump record_generation on dial refusal",
                "\t\t\tlck_mtx_lock(&vayu_voice_lock);\n"
                "\t\t\tmemset(&voice.calls, 0, sizeof(voice.calls));\n"
                "\t\t\tlck_mtx_unlock(&vayu_voice_lock);\n",
                "\t\t\tlck_mtx_lock(&vayu_voice_lock);\n"
                "\t\t\tmemset(&voice.calls, 0, sizeof(voice.calls));\n"
                "\t\t\tif (voice.voice_f41_arg != 0 && voice.real != 0) {\n"
                "\t\t\t\t/* F43-06 / F42-03: bump record_generation on dial refusal so apphangd ends immediately */\n"
                "\t\t\t\tvoice.record_generation++;\n"
                "\t\t\t\tvoice.record_ms = now_ms();\n"
                "\t\t\t}\n"
                "\t\t\tlck_mtx_unlock(&vayu_voice_lock);\n",
            ),
            (
                "voice_start_f41_umbrella",
                "vayu_f42_voice_resolve_route_fix(",
                "\tvoice.nolist_arg = 0;\n"
                "\tvoice.bind_fix_arg = 0;\n"
                "\t{\n"
                "\t\tuint32_t nf15 = 0;\n"
                "\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_net_f15\", &nf15, sizeof(nf15)) && nf15 != 0) {\n"
                "\t\t\tvoice.nolist_arg = 1;\n"
                "\t\t\tvoice.bind_fix_arg = 1;\n"
                "\t\t}\n"
                "\t}\n"
                "\t(void)PE_parse_boot_argn(\"vayu_call_nolist\", &voice.nolist_arg, sizeof(voice.nolist_arg));\n"
                "\t(void)PE_parse_boot_argn(\"vayu_call_bind_sub_fix\", &voice.bind_fix_arg,\n"
                "\t    sizeof(voice.bind_fix_arg));\n",
                "\tvoice.voice_f41_arg = vayu_arg_or(\"vayu_voice_f41\", vayu_i27_f43_on()) ? 1u : 0u;\n"
                "\t{\n"
                "\t\tuint32_t rf_raw = 0;\n"
                "\t\tbool has_rf = PE_parse_boot_argn(\"vayu_voice_route_fix\", &rf_raw, sizeof(rf_raw));\n"
                "\t\tvoice.route_fix_arg = vayu_f42_voice_resolve_route_fix(voice.voice_f41_arg, has_rf, rf_raw);\n"
                "\t}\n"
                "\tvoice.nolist_arg = 0;\n"
                "\tvoice.bind_fix_arg = 0;\n"
                "\t{\n"
                "\t\tuint32_t nf15 = 0;\n"
                "\n"
                "\t\tif ((PE_parse_boot_argn(\"vayu_net_f15\", &nf15, sizeof(nf15)) && nf15 != 0) ||\n"
                "\t\t    voice.voice_f41_arg != 0) {\n"
                "\t\t\tvoice.nolist_arg = 1;\n"
                "\t\t\tvoice.bind_fix_arg = 1;\n"
                "\t\t}\n"
                "\t}\n"
                "\t(void)PE_parse_boot_argn(\"vayu_call_nolist\", &voice.nolist_arg, sizeof(voice.nolist_arg));\n"
                "\t(void)PE_parse_boot_argn(\"vayu_call_bind_sub_fix\", &voice.bind_fix_arg,\n"
                "\t    sizeof(voice.bind_fix_arg));\n",
            ),
        ],
    ))

    return plan


def build_optional_userland_plan(
    prefs_logic: Path | None,
    wallpaper_logic: Path | None,
    preboot_c: Path | None,
) -> list[tuple[Path, list[tuple[str, str, str, str]]]]:
    plan: list[tuple[Path, list[tuple[str, str, str, str]]]] = []
    if prefs_logic is not None:
        plan.append((
            prefs_logic,
            [
                (
                    "prefs27_f41_honors_i27_f43",
                    "vayu_i27_f43",
                    "\tif (vf42_arg(args, \"nbdroot_launchd_merge\", val, sizeof(val))) {\n"
                    "\t\treturn atoi(val) != 0 ? 1 : 0;\n"
                    "\t}\n"
                    "\treturn 0;\n",
                    "\tif (vf42_arg(args, \"vayu_i27_f43\", val, sizeof(val))) {\n"
                    "\t\treturn atoi(val) != 0 ? 1 : 0;\n"
                    "\t}\n"
                    "\tif (vf42_arg(args, \"nbdroot_launchd_merge\", val, sizeof(val))) {\n"
                    "\t\treturn atoi(val) != 0 ? 1 : 0;\n"
                    "\t}\n"
                    "\treturn 0;\n",
                ),
            ],
        ))
    if wallpaper_logic is not None:
        plan.append((
            wallpaper_logic,
            [
                (
                    "wallpaper27_f41_honors_i27_f43",
                    "vayu_i27_f43",
                    "\tif (vf41_arg(bootargs, \"vayu_wallpaper27\", val, sizeof(val))) {\n"
                    "\t\treturn atoi(val) != 0 ? 1 : 0;\n"
                    "\t}\n"
                    "\treturn 0;\n",
                    "\tif (vf41_arg(bootargs, \"vayu_wallpaper27\", val, sizeof(val))) {\n"
                    "\t\treturn atoi(val) != 0 ? 1 : 0;\n"
                    "\t}\n"
                    "\tif (vf41_arg(bootargs, \"vayu_i27_f43\", val, sizeof(val))) {\n"
                    "\t\treturn atoi(val) != 0 ? 1 : 0;\n"
                    "\t}\n"
                    "\treturn 0;\n",
                ),
            ],
        ))
    if preboot_c is not None:
        plan.append((
            preboot_c,
            [
                (
                    "preboot_action_e_honors_i27_f43",
                    "vayu_i27_f43",
                    "    if (vmc_bootarg_on(bootargs, \"vayu_wallpaper27_f41\")) {\n"
                    "        preboot_log(\"Action E: vayu_wallpaper27_f41=1 active; preserving PRBPosterExtensionDataStore\");\n",
                    "    if (vmc_bootarg_on(bootargs, \"vayu_wallpaper27_f41\") ||\n"
                    "        (vmc_bootarg_on(bootargs, \"vayu_i27_f43\") && strstr(bootargs, \"vayu_wallpaper27_f41=0\") == NULL)) {\n"
                    "        preboot_log(\"Action E: vayu_wallpaper27_f41=1 active; preserving PRBPosterExtensionDataStore\");\n",
                ),
            ],
        ))
    return plan


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Apply F43-06 iOS 27 cmdline umbrella & cellular parity patches to vayu-shared."
    )
    ap.add_argument("--tree", type=Path, required=True, help="Path to XNU 12377 vayu-shared tree")
    ap.add_argument("--prefs-logic", type=Path, default=None, help="Optional path to vayu_f42_05_logic.h")
    ap.add_argument("--wallpaper-logic", type=Path, default=None, help="Optional path to vayu_f41_05_logic.h")
    ap.add_argument("--preboot-c", type=Path, default=None, help="Optional path to vayu_preboot.f42.c")
    ap.add_argument("--dry-run", action="store_true", help="Validate anchors and brace balance without writing")
    args = ap.parse_args()

    total_applied = 0
    total_skipped = 0

    a, s = install_header(args.tree / "bsd/sys", args.dry_run)
    total_applied += a
    total_skipped += s

    for path, edits in build_kernel_plan(args.tree):
        a, s = apply_edits(path, edits, args.dry_run)
        total_applied += a
        total_skipped += s

    for path, edits in build_optional_userland_plan(
        args.prefs_logic, args.wallpaper_logic, args.preboot_c
    ):
        a, s = apply_edits(path, edits, args.dry_run)
        total_applied += a
        total_skipped += s

    print(
        f"\n[f43-06 i27_cell_umbrella] summary: applied={total_applied} skipped={total_skipped} dry_run={args.dry_run}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())

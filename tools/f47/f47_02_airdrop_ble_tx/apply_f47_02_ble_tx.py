#!/usr/bin/env python3
"""
apply_f47_02_ble_tx.py -- Track F47-02 idempotent, brace-checked patcher for:
  - i16   (i16-f12/tree)
  - i27   (vayu-shared)
  - mac13 (mac-f12/tree)

Installs bsd/sys/vayu_bt_airdrop_f47_logic.h and patches bsd/dev/vayu_bt.c to wire:
  1. Opt-in vayu_airdrop_f47=1 / vayu_bt_adv_bridge=2|3 (default 0; keeps vayu_airdrop_f38=1 safe)
  2. Full Broadcom Multi-Adv 0xfd48..0xfd4e -> legacy LE 0x2005/0x2006/0x2008/0x2009/0x200a TX
     (with Core 5.x §7.8.4 scan pause/resume around 0x2005 and unique 0..7 instance allocation)
  3. Full H4 packet-boundary RX filter (zero 0x3e scan report or ACL/SCO corruption)
  4. Safe redacted telemetry (Continuity type name + AD length + CC status ONLY; zero MACs/hashes)
  5. On mac13: opt-in tty leinit (vayu_bt_tty_leinit=1 / vayu_airdrop_f47=1) + 0xfce2/0x36
     vayu_bt_vsc_dup=16 to cure 16x reason=718 macOS bluetoothd restarts.

Usage:
  python3 apply_f47_02_ble_tx.py --target i16|i27|mac13 --tree /abs/path/to/tree [--dry-run]
"""

import argparse
import os
import shutil
import sys
from pathlib import Path

MARKER = "F47_02_AIRDROP_BLE_TX"


def check_c_braces(src: str, label: str) -> None:
    """Verify balanced {} outside C comments, strings, and char literals."""
    depth = 0
    i = 0
    n = len(src)
    line = 1
    in_line_comment = False
    in_block_comment = False
    in_str = False
    in_char = False

    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if c == "\n":
            line += 1
            in_line_comment = False
            i += 1
            continue
        if in_line_comment:
            i += 1
            continue
        if in_block_comment:
            if c == "*" and nxt == "/":
                in_block_comment = False
                i += 2
            else:
                i += 1
            continue
        if in_str:
            if c == "\\":
                i += 2
            elif c == '"':
                in_str = False
                i += 1
            else:
                i += 1
            continue
        if in_char:
            if c == "\\":
                i += 2
            elif c == "'":
                in_char = False
                i += 1
            else:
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
            in_char = True
            i += 1
            continue
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth < 0:
                raise RuntimeError(f"{label}: negative brace depth at line {line}")
        i += 1

    if depth != 0:
        raise RuntimeError(f"{label}: unbalanced braces (final depth={depth})")


def replace_once(src: str, old: str, new: str, tag: str) -> str:
    cnt = src.count(old)
    if cnt != 1:
        raise RuntimeError(f"[{tag}] expected anchor count 1, got {cnt}")
    return src.replace(old, new, 1)


def patch_i16(src: str) -> str:
    if MARKER in src:
        return src

    # 1. Include header
    src = replace_once(
        src,
        "#include <sys/vayu_bt_adv_bridge.h>\n",
        "#include <sys/vayu_bt_adv_bridge.h>\n"
        "#include <sys/vayu_bt_airdrop_f47_logic.h> /* F47_02_AIRDROP_BLE_TX */\n",
        "i16:include",
    )

    # 2. State globals
    src = replace_once(
        src,
        "static uint32_t g_adv_bridge_logs;\n",
        "static uint32_t g_adv_bridge_logs;\n"
        "static struct vayu_f47_bridge g_f47_bridge; /* F47_02_AIRDROP_BLE_TX */\n"
        "static volatile bool g_f47_reset_pending;\n"
        "static uint32_t g_f47_logs;\n",
        "i16:globals",
    )

    # 3. Reconnect reset flag
    src = replace_once(
        src,
        "\t\tg_adv_bridge_reset_pending = true;\n",
        "\t\tg_adv_bridge_reset_pending = true;\n"
        "\t\tg_f47_reset_pending = true;\n",
        "i16:reconnect_reset",
    )

    # 4. RX filter in bt_h4_rx_feed()
    src = replace_once(
        src,
        "\tif (g_adv_bridge_mode != 0) { /* f40 N06: always run framed H4 RX filter to keep packet boundaries locked */\n"
        "\t\tuint8_t ab_evts = 0;\n"
        "\t\tuint8_t ab_filtered[BT_TTY_IO_SIZE + 8];\n"
        "\t\tkept = (uint32_t)vayu_bt_adv_bridge_rx_filter(&g_adv_bridge, out, kept,\n"
        "\t\t    ab_filtered, sizeof(ab_filtered), &ab_evts);\n"
        "\t\tmemcpy(out, ab_filtered, kept);\n"
        "\t\tg_ble_adv_on = g_adv_bridge.hw_adv_on;\n"
        "\t\tif (ab_evts != 0 && g_adv_bridge_logs < 64) {\n"
        "\t\t\tg_adv_bridge_logs++;\n"
        "\t\t\tprintf(\"vayu-bt: adv_bridge: controller CC %#06x status %#x (real, hidden; adv=%u ok=%u err=%u)\\n\",\n"
        "\t\t\t    (unsigned)g_adv_bridge.last_cc_opcode, (unsigned)g_adv_bridge.last_cc_status,\n"
        "\t\t\t    g_adv_bridge.hw_adv_on ? 1u : 0u, (unsigned)g_adv_bridge.rx_cc_ok,\n"
        "\t\t\t    (unsigned)g_adv_bridge.rx_cc_err);\n"
        "\t\t}\n"
        "\t}\n",
        "\tif (g_adv_bridge_mode >= 2) { /* F47_02_AIRDROP_BLE_TX: framed H4 RX filter */\n"
        "\t\tuint8_t f47_evts = 0;\n"
        "\t\tuint8_t f47_filtered[BT_TTY_IO_SIZE + 8];\n"
        "\t\tkept = (uint32_t)vayu_f47_rx_filter(&g_f47_bridge, out, kept,\n"
        "\t\t    f47_filtered, sizeof(f47_filtered), &f47_evts);\n"
        "\t\tmemcpy(out, f47_filtered, kept);\n"
        "\t\tg_ble_adv_on = g_f47_bridge.hw_adv_on;\n"
        "\t\tif (f47_evts != 0 && (g_adv_bridge_mode >= 3 || g_f47_bridge.last_cc_status != 0) && g_f47_logs < 64) {\n"
        "\t\t\tg_f47_logs++;\n"
        "\t\t\tprintf(\"vayu-bt: f47_ble: controller CC %#06x status %#x (real, hidden; adv=%u ok=%u err=%u)\\n\",\n"
        "\t\t\t    (unsigned)g_f47_bridge.last_cc_opcode, (unsigned)g_f47_bridge.last_cc_status,\n"
        "\t\t\t    g_f47_bridge.hw_adv_on ? 1u : 0u, (unsigned)g_f47_bridge.rx_cc_ok,\n"
        "\t\t\t    (unsigned)g_f47_bridge.rx_cc_err);\n"
        "\t\t}\n"
        "\t} else if (g_adv_bridge_mode != 0) { /* f40 N06: always run framed H4 RX filter to keep packet boundaries locked */\n"
        "\t\tuint8_t ab_evts = 0;\n"
        "\t\tuint8_t ab_filtered[BT_TTY_IO_SIZE + 8];\n"
        "\t\tkept = (uint32_t)vayu_bt_adv_bridge_rx_filter(&g_adv_bridge, out, kept,\n"
        "\t\t    ab_filtered, sizeof(ab_filtered), &ab_evts);\n"
        "\t\tmemcpy(out, ab_filtered, kept);\n"
        "\t\tg_ble_adv_on = g_adv_bridge.hw_adv_on;\n"
        "\t\tif (ab_evts != 0 && g_adv_bridge_logs < 64) {\n"
        "\t\t\tg_adv_bridge_logs++;\n"
        "\t\t\tprintf(\"vayu-bt: adv_bridge: controller CC %#06x status %#x (real, hidden; adv=%u ok=%u err=%u)\\n\",\n"
        "\t\t\t    (unsigned)g_adv_bridge.last_cc_opcode, (unsigned)g_adv_bridge.last_cc_status,\n"
        "\t\t\t    g_adv_bridge.hw_adv_on ? 1u : 0u, (unsigned)g_adv_bridge.rx_cc_ok,\n"
        "\t\t\t    (unsigned)g_adv_bridge.rx_cc_err);\n"
        "\t\t}\n"
        "\t}\n",
        "i16:rx_filter",
    )

    # 5. leinit interaction (do not clobber RPA already set by 0xfd48; notify bridge when leinit runs)
    src = replace_once(
        src,
        "\tif (bt_ble_fix_enabled() && (g_ble_adv_on || g_ble_rand_set || g_randaddr_pending)) {\n"
        "\t\tg_leinit_sent = true;\n"
        "\t\tprintf(\"vayu-bt: leinit: skipped (adv=%u rand_set=%u rand_pend=%u)\\n\",\n"
        "\t\t    g_ble_adv_on ? 1u : 0u, g_ble_rand_set ? 1u : 0u, g_randaddr_pending ? 1u : 0u);\n"
        "\t\treturn;\n"
        "\t}\n",
        "\tif ((bt_ble_fix_enabled() && (g_ble_adv_on || g_ble_rand_set || g_randaddr_pending)) ||\n"
        "\t    (g_adv_bridge_mode >= 2 && g_f47_bridge.hw_rand_addr_valid)) {\n"
        "\t\tg_leinit_sent = true;\n"
        "\t\tprintf(\"vayu-bt: leinit: skipped (adv=%u rand_set=%u rand_pend=%u f47_rand=%u)\\n\",\n"
        "\t\t    g_ble_adv_on ? 1u : 0u, g_ble_rand_set ? 1u : 0u, g_randaddr_pending ? 1u : 0u,\n"
        "\t\t    g_f47_bridge.hw_rand_addr_valid ? 1u : 0u);\n"
        "\t\treturn;\n"
        "\t}\n",
        "i16:leinit_skip",
    )

    src = replace_once(
        src,
        "\tbt_vsc_tx_emit(out, out_len, set_random, sizeof(set_random));\n"
        "\tvayu_bt_leinit_rx_reset(&g_leinit_rx);\n",
        "\tbt_vsc_tx_emit(out, out_len, set_random, sizeof(set_random));\n"
        "\tif (g_adv_bridge_mode >= 2) {\n"
        "\t\tvayu_f47_note_external_randaddr(&g_f47_bridge, g_leinit_random_addr);\n"
        "\t}\n"
        "\tvayu_bt_leinit_rx_reset(&g_leinit_rx);\n",
        "i16:leinit_note",
    )

    # 6. TX dispatch in bt_vsc_tx_feed()
    src = replace_once(
        src,
        "\t\t\tif (!tx->streaming && g_adv_bridge_mode != 0) {\n",
        "\t\t\tif (!tx->streaming && g_adv_bridge_mode >= 2) {\n"
        "\t\t\t\tuint8_t f47_cmds[VAYU_F47_OUT_MAX];\n"
        "\t\t\t\tstruct vayu_f47_tx_result f47_r = vayu_f47_handle_tx_cmd(&g_f47_bridge,\n"
        "\t\t\t\t    tx->pkt, tx->got, f47_cmds, sizeof(f47_cmds));\n"
        "\t\t\t\tif (f47_r.consumed) {\n"
        "\t\t\t\t\tif (f47_r.hci_len != 0) {\n"
        "\t\t\t\t\t\tbt_vsc_tx_emit(out, out_len, f47_cmds, f47_r.hci_len);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tg_ble_adv_on = g_f47_bridge.hw_adv_on;\n"
        "\t\t\t\t\tg_ble_rand_set = g_f47_bridge.hw_rand_addr_valid;\n"
        "\t\t\t\t\tif ((f47_r.hci_len != 0 || f47_r.continuity_seen ||\n"
        "\t\t\t\t\t    (g_adv_bridge_mode >= 3 && !f47_r.is_rx_filter_noop)) && g_f47_logs < 64) {\n"
        "\t\t\t\t\t\tg_f47_logs++;\n"
        "\t\t\t\t\t\tprintf(\"vayu-bt: f47_ble: op %#06x inst=%u ad_len=%u continuity=%s -> %uB legacy LE (adv=%u cc_st=%#x)\\n\",\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.reply_opcode, (unsigned)f47_r.inst_id,\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.ad_len, vayu_f47_continuity_name(f47_r.continuity_type),\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.hci_len, g_f47_bridge.hw_adv_on ? 1u : 0u,\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.reply_status);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tbt_vsc_answer(f47_r.reply_opcode, BT_VSC_CC, f47_r.reply_status,\n"
        "\t\t\t\t\t    f47_r.reply_nparams, f47_r.reply_nparams != 0 ? &f47_r.reply_param0 : NULL);\n"
        "\t\t\t\t\ttx->got = 0;\n"
        "\t\t\t\t\ttx->want = 0;\n"
        "\t\t\t\t\ttx->streaming = false;\n"
        "\t\t\t\t\tcontinue;\n"
        "\t\t\t\t}\n"
        "\t\t\t} else if (!tx->streaming && g_adv_bridge_mode != 0) {\n",
        "i16:tx_feed",
    )

    # 7. IO thread reset
    src = replace_once(
        src,
        "\t\tif (g_adv_bridge_reset_pending) {\n"
        "\t\t\tg_adv_bridge_reset_pending = false;\n"
        "\t\t\tvayu_bt_adv_bridge_reset(&g_adv_bridge, (uint8_t)g_adv_bridge_mode);\n"
        "\t\t\tg_adv_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\t}\n",
        "\t\tif (g_adv_bridge_reset_pending) {\n"
        "\t\t\tg_adv_bridge_reset_pending = false;\n"
        "\t\t\tvayu_bt_adv_bridge_reset(&g_adv_bridge, (uint8_t)(g_adv_bridge_mode == 1 ? 1 : 0));\n"
        "\t\t\tg_adv_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\t}\n"
        "\t\tif (g_f47_reset_pending) {\n"
        "\t\t\tg_f47_reset_pending = false;\n"
        "\t\t\tvayu_f47_bridge_reset(&g_f47_bridge, (uint8_t)(g_adv_bridge_mode >= 2 ? g_adv_bridge_mode : 0));\n"
        "\t\t\tg_f47_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\t}\n",
        "i16:io_reset",
    )

    # 8. Boot-args in vayu_bt_init()
    src = replace_once(
        src,
        "\t{\n"
        "\t\tuint32_t f38 = 0, f38_u = 0, f39 = 0, ab = 0;\n"
        "\t\tif ((PE_parse_boot_argn(\"vayu_airdrop_f38\", &f38, sizeof(f38)) && f38 != 0) ||\n"
        "\t\t    (PE_parse_boot_argn(\"vayu_f38\", &f38_u, sizeof(f38_u)) && f38_u != 0) ||\n"
        "\t\t    (PE_parse_boot_argn(\"vayu_f39_net\", &f39, sizeof(f39)) && f39 != 0)) {\n"
        "\t\t\tab = 1;\n"
        "\t\t}\n"
        "\t\t{\n"
        "\t\t\tuint32_t ap = 0;\n"
        "\t\t\tbool has_ab = PE_parse_boot_argn(\"vayu_bt_adv_bridge\", &ab, sizeof(ab));\n"
        "\t\t\tif (PE_parse_boot_argn(\"vayu_bt_airpods\", &ap, sizeof(ap)) && ap != 0) {\n"
        "\t\t\t\tg_airpods_mode = true;\n"
        "\t\t\t\tif (!has_ab && ab == 0) {\n"
        "\t\t\t\t\tab = 1;\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tg_adv_bridge_mode = ab > 2 ? 2 : ab;\n"
        "\t\tvayu_bt_adv_bridge_reset(&g_adv_bridge, (uint8_t)g_adv_bridge_mode);\n"
        "\t\tg_adv_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\tif (g_airpods_mode) {\n"
        "\t\t\tprintf(\"vayu-bt: airpods: vayu_bt_airpods=1 (ext_adv 0x0d=on, adv_bridge=%u, tx_floor>=100ms)\\n\",\n"
        "\t\t\t    (unsigned)g_adv_bridge_mode);\n"
        "\t\t}\n"
        "\t\tif (g_adv_bridge_mode != 0) {\n"
        "\t\t\tif (g_adv_bridge_mode >= 2 && g_randaddr_mode < 2) {\n"
        "\t\t\t\tg_randaddr_mode = 2;\n"
        "\t\t\t}\n"
        "\t\t\tprintf(\"vayu-bt: adv_bridge: mode %u (0xfce9/0xfd54 -> legacy LE 0x2006/0x2008/0x200a; \"\n"
        "\t\t\t    \"vayu_airdrop_f38=%u)\\n\", (unsigned)g_adv_bridge_mode, (unsigned)f38);\n"
        "\t\t}\n"
        "\t}\n",
        "\t{\n"
        "\t\tuint32_t f38 = 0, f38_u = 0, f39 = 0, f47 = 0, ab = 0;\n"
        "\t\tif ((PE_parse_boot_argn(\"vayu_airdrop_f38\", &f38, sizeof(f38)) && f38 != 0) ||\n"
        "\t\t    (PE_parse_boot_argn(\"vayu_f38\", &f38_u, sizeof(f38_u)) && f38_u != 0) ||\n"
        "\t\t    (PE_parse_boot_argn(\"vayu_f39_net\", &f39, sizeof(f39)) && f39 != 0)) {\n"
        "\t\t\tab = 1;\n"
        "\t\t}\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_airdrop_f47\", &f47, sizeof(f47)) && f47 != 0) {\n"
        "\t\t\tab = 3;\n"
        "\t\t}\n"
        "\t\t{\n"
        "\t\t\tuint32_t ap = 0;\n"
        "\t\t\tbool has_ab = PE_parse_boot_argn(\"vayu_bt_adv_bridge\", &ab, sizeof(ab));\n"
        "\t\t\tif (PE_parse_boot_argn(\"vayu_bt_airpods\", &ap, sizeof(ap)) && ap != 0) {\n"
        "\t\t\t\tg_airpods_mode = true;\n"
        "\t\t\t\tif (!has_ab && ab == 0) {\n"
        "\t\t\t\t\tab = 1;\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tg_adv_bridge_mode = ab > 3 ? 3 : ab;\n"
        "\t\tvayu_bt_adv_bridge_reset(&g_adv_bridge, (uint8_t)(g_adv_bridge_mode == 1 ? 1 : 0));\n"
        "\t\tg_adv_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\tvayu_f47_bridge_reset(&g_f47_bridge, (uint8_t)(g_adv_bridge_mode >= 2 ? g_adv_bridge_mode : 0));\n"
        "\t\tg_f47_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\tif (g_airpods_mode) {\n"
        "\t\t\tprintf(\"vayu-bt: airpods: vayu_bt_airpods=1 (ext_adv 0x0d=on, adv_bridge=%u, tx_floor>=100ms)\\n\",\n"
        "\t\t\t    (unsigned)g_adv_bridge_mode);\n"
        "\t\t}\n"
        "\t\tif (g_adv_bridge_mode >= 2) {\n"
        "\t\t\tg_lelegacy_enabled = true;\n"
        "\t\t\tif (g_randaddr_mode < 2) {\n"
        "\t\t\t\tg_randaddr_mode = 2;\n"
        "\t\t\t}\n"
        "\t\t\tprintf(\"vayu-bt: f47_ble: mode %u (0xfd48..0xfd4e multi-adv -> legacy LE 0x2005/0x2006/0x2008/0x2009/0x200a; \"\n"
        "\t\t\t    \"vayu_airdrop_f47=%u)\\n\", (unsigned)g_adv_bridge_mode, (unsigned)f47);\n"
        "\t\t} else if (g_adv_bridge_mode != 0) {\n"
        "\t\t\tprintf(\"vayu-bt: adv_bridge: mode %u (0xfce9/0xfd54 -> legacy LE 0x2006/0x2008/0x200a; \"\n"
        "\t\t\t    \"vayu_airdrop_f38=%u)\\n\", (unsigned)g_adv_bridge_mode, (unsigned)f38);\n"
        "\t\t}\n"
        "\t}\n",
        "i16:bootargs",
    )

    return src


def patch_i27(src: str) -> str:
    if MARKER in src:
        return src

    # 1. Include header
    src = replace_once(
        src,
        "#include <sys/vayu_bt_adv_bridge.h>\n",
        "#include <sys/vayu_bt_adv_bridge.h>\n"
        "#include <sys/vayu_bt_airdrop_f47_logic.h> /* F47_02_AIRDROP_BLE_TX */\n",
        "i27:include",
    )

    # 2. State globals
    src = replace_once(
        src,
        "static volatile bool g_adv_bridge_reset_pending;\n",
        "static volatile bool g_adv_bridge_reset_pending;\n"
        "static struct vayu_f47_bridge g_f47_bridge; /* F47_02_AIRDROP_BLE_TX */\n"
        "static volatile bool g_f47_reset_pending;\n"
        "static uint32_t g_f47_logs;\n",
        "i27:globals",
    )

    # 3. Reconnect reset
    src = replace_once(
        src,
        "\t\tg_adv_bridge_reset_pending = true; /* F42_09_BT_KCTL_RESET_BRIDGE */\n",
        "\t\tg_adv_bridge_reset_pending = true; /* F42_09_BT_KCTL_RESET_BRIDGE */\n"
        "\t\tg_f47_reset_pending = true;\n",
        "i27:reconnect_reset",
    )

    # 4. RX filter in bt_h4_rx_feed()
    src = replace_once(
        src,
        "\t/* F41_09_I27_BT_RX_BRIDGE_FILTER: always feed H4 packet-boundary framer when bridge is active */\n"
        "\tif (g_adv_bridge_mode != 0 && kept != 0) {\n"
        "\t\tuint8_t br_out[BT_TTY_IO_SIZE + 8];\n"
        "\t\tuint8_t br_evts = 0;\n"
        "\t\tsize_t br_kept = vayu_bt_adv_bridge_rx_filter(&g_adv_bridge, out, kept,\n"
        "\t\t    br_out, sizeof(br_out), &br_evts);\n"
        "\t\tmemcpy(out, br_out, br_kept);\n"
        "\t\tkept = (uint32_t)br_kept;\n"
        "\t}\n",
        "\t/* F47_02_AIRDROP_BLE_TX + F41_09_I27_BT_RX_BRIDGE_FILTER */\n"
        "\tif (g_adv_bridge_mode >= 2 && kept != 0) {\n"
        "\t\tuint8_t f47_out[BT_TTY_IO_SIZE + 8];\n"
        "\t\tuint8_t f47_evts = 0;\n"
        "\t\tsize_t f47_kept = vayu_f47_rx_filter(&g_f47_bridge, out, kept,\n"
        "\t\t    f47_out, sizeof(f47_out), &f47_evts);\n"
        "\t\tmemcpy(out, f47_out, f47_kept);\n"
        "\t\tkept = (uint32_t)f47_kept;\n"
        "\t\tif (f47_evts != 0 && (g_adv_bridge_mode >= 3 || g_f47_bridge.last_cc_status != 0) && g_f47_logs < 64) {\n"
        "\t\t\tg_f47_logs++;\n"
        "\t\t\tprintf(\"vayu-bt: f47_ble: controller CC %#06x status %#x (real, hidden; adv=%u ok=%u err=%u)\\n\",\n"
        "\t\t\t    (unsigned)g_f47_bridge.last_cc_opcode, (unsigned)g_f47_bridge.last_cc_status,\n"
        "\t\t\t    g_f47_bridge.hw_adv_on ? 1u : 0u, (unsigned)g_f47_bridge.rx_cc_ok,\n"
        "\t\t\t    (unsigned)g_f47_bridge.rx_cc_err);\n"
        "\t\t}\n"
        "\t} else if (g_adv_bridge_mode != 0 && kept != 0) {\n"
        "\t\tuint8_t br_out[BT_TTY_IO_SIZE + 8];\n"
        "\t\tuint8_t br_evts = 0;\n"
        "\t\tsize_t br_kept = vayu_bt_adv_bridge_rx_filter(&g_adv_bridge, out, kept,\n"
        "\t\t    br_out, sizeof(br_out), &br_evts);\n"
        "\t\tmemcpy(out, br_out, br_kept);\n"
        "\t\tkept = (uint32_t)br_kept;\n"
        "\t}\n",
        "i27:rx_filter",
    )

    # 5. leinit interaction
    src = replace_once(
        src,
        "\tg_leinit_sent = true;\n"
        "\tif (!g_leinit_addr_valid) {\n"
        "\t\tprintf(\"vayu-bt: leinit: no valid NVM BD_ADDR; not inventing a random address\\n\");\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tmemcpy(set_random + 4, g_leinit_random_addr, 6);\n"
        "\tbt_vsc_tx_emit(out, out_len, disable_scan, sizeof(disable_scan));\n"
        "\tbt_vsc_tx_emit(out, out_len, set_random, sizeof(set_random));\n",
        "\tif (g_adv_bridge_mode >= 2 && g_f47_bridge.hw_rand_addr_valid) {\n"
        "\t\tg_leinit_sent = true;\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tg_leinit_sent = true;\n"
        "\tif (!g_leinit_addr_valid) {\n"
        "\t\tprintf(\"vayu-bt: leinit: no valid NVM BD_ADDR; not inventing a random address\\n\");\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tmemcpy(set_random + 4, g_leinit_random_addr, 6);\n"
        "\tbt_vsc_tx_emit(out, out_len, disable_scan, sizeof(disable_scan));\n"
        "\tbt_vsc_tx_emit(out, out_len, set_random, sizeof(set_random));\n"
        "\tif (g_adv_bridge_mode >= 2) {\n"
        "\t\tvayu_f47_note_external_randaddr(&g_f47_bridge, g_leinit_random_addr);\n"
        "\t}\n",
        "i27:leinit",
    )

    # 6. TX dispatch in bt_vsc_tx_feed()
    src = replace_once(
        src,
        "\t\t\t/* F42_09_BT_TX_FEED_SERIAL: emit adv_bridge commands in strict FIFO order via bt_vsc_tx_emit */\n"
        "\t\t\tif (!tx->streaming && g_adv_bridge_mode != 0) {\n",
        "\t\t\t/* F47_02_AIRDROP_BLE_TX + F42_09_BT_TX_FEED_SERIAL */\n"
        "\t\t\tif (!tx->streaming && g_adv_bridge_mode >= 2) {\n"
        "\t\t\t\tuint8_t f47_cmds[VAYU_F47_OUT_MAX];\n"
        "\t\t\t\tstruct vayu_f47_tx_result f47_r = vayu_f47_handle_tx_cmd(&g_f47_bridge,\n"
        "\t\t\t\t    tx->pkt, tx->got, f47_cmds, sizeof(f47_cmds));\n"
        "\t\t\t\tif (f47_r.consumed) {\n"
        "\t\t\t\t\tif (f47_r.hci_len != 0) {\n"
        "\t\t\t\t\t\tbt_vsc_tx_emit(out, out_len, f47_cmds, f47_r.hci_len);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tif ((f47_r.hci_len != 0 || f47_r.continuity_seen ||\n"
        "\t\t\t\t\t    (g_adv_bridge_mode >= 3 && !f47_r.is_rx_filter_noop)) && g_f47_logs < 64) {\n"
        "\t\t\t\t\t\tg_f47_logs++;\n"
        "\t\t\t\t\t\tprintf(\"vayu-bt: f47_ble: op %#06x inst=%u ad_len=%u continuity=%s -> %uB legacy LE (adv=%u cc_st=%#x)\\n\",\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.reply_opcode, (unsigned)f47_r.inst_id,\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.ad_len, vayu_f47_continuity_name(f47_r.continuity_type),\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.hci_len, g_f47_bridge.hw_adv_on ? 1u : 0u,\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.reply_status);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tbt_vsc_answer(f47_r.reply_opcode, BT_VSC_CC, f47_r.reply_status,\n"
        "\t\t\t\t\t    f47_r.reply_nparams, f47_r.reply_nparams != 0 ? &f47_r.reply_param0 : NULL);\n"
        "\t\t\t\t\ttx->got = 0;\n"
        "\t\t\t\t\ttx->want = 0;\n"
        "\t\t\t\t\ttx->streaming = false;\n"
        "\t\t\t\t\tcontinue;\n"
        "\t\t\t\t}\n"
        "\t\t\t} else if (!tx->streaming && g_adv_bridge_mode != 0) {\n",
        "i27:tx_feed",
    )

    # 7. IO thread reset
    src = replace_once(
        src,
        "\t\tif (g_adv_bridge_reset_pending) {\n"
        "\t\t\tvayu_bt_adv_bridge_reset(&g_adv_bridge, (uint8_t)g_adv_bridge_mode);\n"
        "\t\t\tg_adv_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\t\tg_adv_bridge_reset_pending = false;\n"
        "\t\t}\n",
        "\t\tif (g_adv_bridge_reset_pending) {\n"
        "\t\t\tvayu_bt_adv_bridge_reset(&g_adv_bridge, (uint8_t)(g_adv_bridge_mode == 1 ? 1 : 0));\n"
        "\t\t\tg_adv_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\t\tg_adv_bridge_reset_pending = false;\n"
        "\t\t}\n"
        "\t\tif (g_f47_reset_pending) {\n"
        "\t\t\tvayu_f47_bridge_reset(&g_f47_bridge, (uint8_t)(g_adv_bridge_mode >= 2 ? g_adv_bridge_mode : 0));\n"
        "\t\t\tg_f47_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\t\tg_f47_reset_pending = false;\n"
        "\t\t}\n",
        "i27:io_reset",
    )

    # 8. Boot-args in vayu_bt_init()
    src = replace_once(
        src,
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
        "\t\t}\n"
        "\t\tg_adv_bridge_mode = br_v > 2U ? 2U : br_v;\n"
        "\t\tvayu_bt_adv_bridge_reset(&g_adv_bridge, (uint8_t)g_adv_bridge_mode);\n"
        "\t\tg_adv_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\tif (g_adv_bridge_mode != 0 || g_airpods_mode) {\n"
        "\t\t\tprintf(\"vayu-bt: i27 continuity: airpods=%u adv_bridge=%u (H4 framed RX + 0x3e/0x0d)\\n\",\n"
        "\t\t\t    g_airpods_mode ? 1U : 0U, (unsigned)g_adv_bridge_mode);\n"
        "\t\t}\n"
        "\t}\n",
        "\t/* F47_02_AIRDROP_BLE_TX + F41_09_I27_BT_BOOTARGS */\n"
        "\t{\n"
        "\t\tuint32_t ad_f38 = 0, f41 = 0, f47 = 0, br_v = 0;\n"
        "\t\tbool has_br;\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f38\", &ad_f38, sizeof(ad_f38));\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_f41_conn\", &f41, sizeof(f41));\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f47\", &f47, sizeof(f47));\n"
        "\t\tg_airpods_mode = vayu_arg_or(\"vayu_bt_airpods\", vayu_i27_f43_on());\n"
        "\t\thas_br = PE_parse_boot_argn(\"vayu_bt_adv_bridge\", &br_v, sizeof(br_v));\n"
        "\t\tif (!has_br) {\n"
        "\t\t\tif (f47 != 0) {\n"
        "\t\t\t\tbr_v = 3U;\n"
        "\t\t\t} else {\n"
        "\t\t\t\tbr_v = (g_airpods_mode || ad_f38 != 0 || f41 != 0 || vayu_i27_f43_on()) ? 1U : 0U;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tg_adv_bridge_mode = br_v > 3U ? 3U : br_v;\n"
        "\t\tvayu_bt_adv_bridge_reset(&g_adv_bridge, (uint8_t)(g_adv_bridge_mode == 1U ? 1U : 0U));\n"
        "\t\tg_adv_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\tvayu_f47_bridge_reset(&g_f47_bridge, (uint8_t)(g_adv_bridge_mode >= 2U ? g_adv_bridge_mode : 0U));\n"
        "\t\tg_f47_bridge.airpods_floor = g_airpods_mode;\n"
        "\t\tif (g_adv_bridge_mode >= 2U) {\n"
        "\t\t\tg_lelegacy_enabled = true;\n"
        "\t\t\tif (g_randaddr_mode < 2) {\n"
        "\t\t\t\tg_randaddr_mode = 2;\n"
        "\t\t\t}\n"
        "\t\t\tprintf(\"vayu-bt: f47_ble: i27 mode %u (0xfd48..0xfd4e multi-adv -> legacy LE; vayu_airdrop_f47=%u)\\n\",\n"
        "\t\t\t    (unsigned)g_adv_bridge_mode, (unsigned)f47);\n"
        "\t\t} else if (g_adv_bridge_mode != 0 || g_airpods_mode) {\n"
        "\t\t\tprintf(\"vayu-bt: i27 continuity: airpods=%u adv_bridge=%u (H4 framed RX + 0x3e/0x0d)\\n\",\n"
        "\t\t\t    g_airpods_mode ? 1U : 0U, (unsigned)g_adv_bridge_mode);\n"
        "\t\t}\n"
        "\t}\n",
        "i27:bootargs",
    )

    return src


def patch_mac13(src: str) -> str:
    if MARKER in src:
        return src

    # 1. Include header + globals (F47 bridge + tty leinit + vsc_dup)
    src = replace_once(
        src,
        "#include <sys/vayu_bt_adv_bridge.h>\n"
        "static uint32_t g_randaddr_mode;        /* vayu_bt_randaddr: 0 off, 1/2 0xfd48 -> real 0x2005 */\n"
        "static bool g_adv_bridge_enabled;       /* f39: vayu_bt_adv_bridge=1 / vayu_mac_airdrop=1 */\n"
        "static vayu_bt_adv_bridge_t g_adv_bridge;\n",
        "#include <sys/vayu_bt_adv_bridge.h>\n"
        "#include <sys/vayu_bt_airdrop_f47_logic.h> /* F47_02_AIRDROP_BLE_TX */\n"
        "static uint32_t g_randaddr_mode;        /* vayu_bt_randaddr: 0 off, 1/2 0xfd48 -> real 0x2005 */\n"
        "static bool g_adv_bridge_enabled;       /* f39: vayu_bt_adv_bridge=1 / vayu_mac_airdrop=1 */\n"
        "static vayu_bt_adv_bridge_t g_adv_bridge;\n"
        "static uint32_t g_f47_bridge_mode;      /* F47_02_AIRDROP_BLE_TX: 0=off, 2=madv, 3=madv+verbose */\n"
        "static struct vayu_f47_bridge g_f47_bridge;\n"
        "static volatile bool g_f47_reset_pending;\n"
        "static uint32_t g_f47_logs;\n"
        "static bool g_tty_leinit_enabled;       /* vayu_bt_tty_leinit=1 / vayu_airdrop_f47=1: leinit on macOS tty */\n",
        "mac13:include_globals",
    )

    # 2. tty open/close reset hooks for macOS bluetoothd reconnects
    src = replace_once(
        src,
        "\t\t/* the tty's reader is a new H4 parser too: start it at a packet boundary */\n"
        "\t\tg_rx_fresh_request = true;\n",
        "\t\t/* the tty's reader is a new H4 parser too: start it at a packet boundary */\n"
        "\t\tg_rx_fresh_request = true;\n"
        "\t\tif (g_tty_leinit_enabled || g_f47_bridge_mode >= 2) {\n"
        "\t\t\tg_leinit_reset_pending = true;\n"
        "\t\t\tg_f47_reset_pending = true;\n"
        "\t\t\tg_randaddr_reset_pending = true;\n"
        "\t\t}\n",
        "mac13:tty_open",
    )

    src = replace_once(
        src,
        "\t(void)bt_tty_stop(tp, FREAD | FWRITE);\n"
        "\ttty_unlock(tp);\n",
        "\t(void)bt_tty_stop(tp, FREAD | FWRITE);\n"
        "\tif (g_tty_leinit_enabled || g_f47_bridge_mode >= 2) {\n"
        "\t\tg_leinit_reset_pending = true;\n"
        "\t\tg_f47_reset_pending = true;\n"
        "\t\tg_randaddr_reset_pending = true;\n"
        "\t}\n"
        "\ttty_unlock(tp);\n",
        "mac13:tty_close",
    )

    # 3. kctl disconnect reset
    src = replace_once(
        src,
        "\t\tg_leinit_reset_pending = true; /* the io thread resets at its next clean boundary */\n"
        "\t\tg_randaddr_reset_pending = true;\n",
        "\t\tg_leinit_reset_pending = true; /* the io thread resets at its next clean boundary */\n"
        "\t\tg_randaddr_reset_pending = true;\n"
        "\t\tg_f47_reset_pending = true;\n",
        "mac13:kctl_disconnect",
    )

    # 4. RX filter in bt_h4_rx_feed() (after leinit filter; sized for BT_TTY_IO_SIZE * 2 + 8 for vayu_bt_rx_big=1!)
    src = replace_once(
        src,
        "\t\tif (events & VAYU_BT_LEINIT_RX_RANDOM_COMPLETE) {\n"
        "\t\t\tprintf(\"vayu-bt: leinit: controller's Set Random Address status %#x (hidden from bluetoothd)\\n\",\n"
        "\t\t\t    random_status);\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn kept;\n",
        "\t\tif (events & VAYU_BT_LEINIT_RX_RANDOM_COMPLETE) {\n"
        "\t\t\tprintf(\"vayu-bt: leinit: controller's Set Random Address status %#x (hidden from bluetoothd)\\n\",\n"
        "\t\t\t    random_status);\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (g_f47_bridge_mode >= 2 && kept != 0) {\n"
        "\t\tuint8_t f47_out[BT_TTY_IO_SIZE * 2 + 8];\n"
        "\t\tuint8_t f47_evts = 0;\n"
        "\t\tsize_t f47_kept = vayu_f47_rx_filter(&g_f47_bridge, out, kept,\n"
        "\t\t    f47_out, sizeof(f47_out), &f47_evts);\n"
        "\t\tmemcpy(out, f47_out, f47_kept);\n"
        "\t\tkept = (uint32_t)f47_kept;\n"
        "\t\tif (f47_evts != 0 && (g_f47_bridge_mode >= 3 || g_f47_bridge.last_cc_status != 0) && g_f47_logs < 64) {\n"
        "\t\t\tg_f47_logs++;\n"
        "\t\t\tprintf(\"vayu-bt: f47_ble: controller CC %#06x status %#x (real, hidden; adv=%u ok=%u err=%u)\\n\",\n"
        "\t\t\t    (unsigned)g_f47_bridge.last_cc_opcode, (unsigned)g_f47_bridge.last_cc_status,\n"
        "\t\t\t    g_f47_bridge.hw_adv_on ? 1u : 0u, (unsigned)g_f47_bridge.rx_cc_ok,\n"
        "\t\t\t    (unsigned)g_f47_bridge.rx_cc_err);\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn kept;\n",
        "mac13:rx_filter",
    )

    # 5. Add 0xfce2/0x36 (vayu_bt_vsc_dup) rule + globals + finder + tx_filter handling
    src = replace_once(
        src,
        "\t{ .opcode = 0xfce2, .action = BT_VSC_CC, .status = 0, .nparams = 0, .params = NULL,\n"
        "\t    .subop = 0x15, .has_subop = 1, .opt_in = 1 },\n"
        "};\n",
        "\t{ .opcode = 0xfce2, .action = BT_VSC_CC, .status = 0, .nparams = 0, .params = NULL,\n"
        "\t    .subop = 0x15, .has_subop = 1, .opt_in = 1 },\n"
        "\t{ .opcode = 0xfce2, .action = BT_VSC_CC, .status = 0, .nparams = 0, .params = NULL,\n"
        "\t    .subop = 0x36, .has_subop = 1, .opt_in = 1 },\n"
        "};\n",
        "mac13:vsc_rule_dup",
    )

    src = replace_once(
        src,
        "static uint8_t g_olympic_zeros[8];      /* the answer's body while g_olympic_bytes is set */\n",
        "static uint8_t g_olympic_zeros[8];      /* the answer's body while g_olympic_bytes is set */\n"
        "static uint8_t g_dup_bytes;             /* vayu_bt_vsc_dup: 0xfce2/0x36 zero bytes (default 16 under f47) */\n"
        "static uint8_t g_dup_zeros[16];\n",
        "mac13:vsc_dup_globals",
    )

    src = replace_once(
        src,
        "\t\t/* an opt-in rule (the 0x15 experiment) is off until its knob is set */\n"
        "\t\tif (rule->opt_in && g_olympic_bytes == 0) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n",
        "\t\t/* opt-in rules: 0x36 uses vayu_bt_vsc_dup, 0x15 uses vayu_bt_vsc_olympic */\n"
        "\t\tif (rule->opt_in) {\n"
        "\t\t\tif (rule->subop == 0x36 && g_dup_bytes == 0) {\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tif (rule->subop != 0x36 && g_olympic_bytes == 0) {\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t}\n",
        "mac13:vsc_find_dup",
    )

    src = replace_once(
        src,
        "\t\tif (rule->has_subop && rule->opt_in && g_olympic_bytes != 0) {\n"
        "\t\t\t/* vayu_bt_vsc_olympic=N: N zero bytes, the length still being the open question */\n"
        "\t\t\tnparams = g_olympic_bytes;\n"
        "\t\t\tparams = g_olympic_zeros;\n"
        "\t\t}\n",
        "\t\tif (rule->has_subop && rule->opt_in && rule->subop == 0x36) {\n"
        "\t\t\tnparams = g_dup_bytes;\n"
        "\t\t\tparams = g_dup_zeros;\n"
        "\t\t} else if (rule->has_subop && rule->opt_in && g_olympic_bytes != 0) {\n"
        "\t\t\t/* vayu_bt_vsc_olympic=N: N zero bytes, the length still being the open question */\n"
        "\t\t\tnparams = g_olympic_bytes;\n"
        "\t\t\tparams = g_olympic_zeros;\n"
        "\t\t}\n",
        "mac13:vsc_filter_dup",
    )

    # 6. tty leinit fix in bt_leinit_before_scan_params()
    src = replace_once(
        src,
        "\tif (tx != &g_vsc_kctl || !g_leinit_enabled || g_leinit_sent ||\n"
        "\t    tx->got != 11 || tx->pkt[0] != BT_H4_CMD || bt_le16(tx->pkt + 1) != 0x200b ||\n"
        "\t    tx->pkt[3] != 7 || (tx->pkt[9] & 3) != 1) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tg_leinit_sent = true;\n"
        "\tif (!g_leinit_addr_valid) {\n"
        "\t\tprintf(\"vayu-bt: leinit: no valid NVM BD_ADDR; not inventing a random address\\n\");\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tmemcpy(set_random + 4, g_leinit_random_addr, 6);\n"
        "\tbt_vsc_tx_emit(out, out_len, disable_scan, sizeof(disable_scan));\n"
        "\tbt_vsc_tx_emit(out, out_len, set_random, sizeof(set_random));\n",
        "\tif ((tx != &g_vsc_kctl && !(g_tty_leinit_enabled && tx == &g_vsc_tty)) ||\n"
        "\t    !g_leinit_enabled || g_leinit_sent ||\n"
        "\t    tx->got != 11 || tx->pkt[0] != BT_H4_CMD || bt_le16(tx->pkt + 1) != 0x200b ||\n"
        "\t    tx->pkt[3] != 7 || (tx->pkt[9] & 3) != 1) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (g_f47_bridge_mode >= 2 && g_f47_bridge.hw_rand_addr_valid) {\n"
        "\t\tg_leinit_sent = true;\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tg_leinit_sent = true;\n"
        "\tif (!g_leinit_addr_valid) {\n"
        "\t\tprintf(\"vayu-bt: leinit: no valid NVM BD_ADDR; not inventing a random address\\n\");\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tmemcpy(set_random + 4, g_leinit_random_addr, 6);\n"
        "\tbt_vsc_tx_emit(out, out_len, disable_scan, sizeof(disable_scan));\n"
        "\tbt_vsc_tx_emit(out, out_len, set_random, sizeof(set_random));\n"
        "\tif (g_f47_bridge_mode >= 2) {\n"
        "\t\tvayu_f47_note_external_randaddr(&g_f47_bridge, g_leinit_random_addr);\n"
        "\t}\n",
        "mac13:leinit_tty",
    )

    # 7. TX dispatch in bt_vsc_tx_feed()
    src = replace_once(
        src,
        "\t\t\tif (!tx->streaming && bt_randaddr_tx(tx, out, out_len)) {\n",
        "\t\t\tif (!tx->streaming && g_f47_bridge_mode >= 2) {\n"
        "\t\t\t\tuint8_t f47_cmds[VAYU_F47_OUT_MAX];\n"
        "\t\t\t\tstruct vayu_f47_tx_result f47_r = vayu_f47_handle_tx_cmd(&g_f47_bridge,\n"
        "\t\t\t\t    tx->pkt, tx->got, f47_cmds, sizeof(f47_cmds));\n"
        "\t\t\t\tif (f47_r.consumed) {\n"
        "\t\t\t\t\tif (f47_r.hci_len != 0) {\n"
        "\t\t\t\t\t\tbt_vsc_tx_emit(out, out_len, f47_cmds, f47_r.hci_len);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tif ((f47_r.hci_len != 0 || f47_r.continuity_seen ||\n"
        "\t\t\t\t\t    (g_f47_bridge_mode >= 3 && !f47_r.is_rx_filter_noop)) && g_f47_logs < 64) {\n"
        "\t\t\t\t\t\tg_f47_logs++;\n"
        "\t\t\t\t\t\tprintf(\"vayu-bt: f47_ble: op %#06x inst=%u ad_len=%u continuity=%s -> %uB legacy LE (adv=%u cc_st=%#x)\\n\",\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.reply_opcode, (unsigned)f47_r.inst_id,\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.ad_len, vayu_f47_continuity_name(f47_r.continuity_type),\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.hci_len, g_f47_bridge.hw_adv_on ? 1u : 0u,\n"
        "\t\t\t\t\t\t    (unsigned)f47_r.reply_status);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tbt_vsc_answer(f47_r.reply_opcode, BT_VSC_CC, f47_r.reply_status,\n"
        "\t\t\t\t\t    f47_r.reply_nparams, f47_r.reply_nparams != 0 ? &f47_r.reply_param0 : NULL);\n"
        "\t\t\t\t\ttx->got = 0;\n"
        "\t\t\t\t\ttx->want = 0;\n"
        "\t\t\t\t\ttx->streaming = false;\n"
        "\t\t\t\t\tcontinue;\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\tif (!tx->streaming && bt_randaddr_tx(tx, out, out_len)) {\n",
        "mac13:tx_feed",
    )

    # 8. IO thread reset + bypass guards
    src = replace_once(
        src,
        "\t\tif (g_leinit_reset_pending) {\n"
        "\t\t\tvayu_bt_leinit_rx_reset(&g_leinit_rx);\n"
        "\t\t\tg_leinit_reset_pending = false;\n"
        "\t\t\tif (bt_ble_fix_enabled()) {\n"
        "\t\t\t\tg_leinit_sent = false;\n"
        "\t\t\t}\n"
        "\t\t}\n",
        "\t\tif (g_leinit_reset_pending) {\n"
        "\t\t\tvayu_bt_leinit_rx_reset(&g_leinit_rx);\n"
        "\t\t\tg_leinit_reset_pending = false;\n"
        "\t\t\tif (bt_ble_fix_enabled() || g_tty_leinit_enabled || g_f47_bridge_mode >= 2) {\n"
        "\t\t\t\tg_leinit_sent = false;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif (g_f47_reset_pending) {\n"
        "\t\t\tg_f47_reset_pending = false;\n"
        "\t\t\tvayu_f47_bridge_reset(&g_f47_bridge, (uint8_t)g_f47_bridge_mode);\n"
        "\t\t}\n",
        "mac13:io_reset",
    )

    old_bypass = "\t\t\t\tif (g_vsc_mode == 0 && !g_leinit_enabled && g_randaddr_mode == 0) {\n"
    new_bypass = "\t\t\t\tif (g_vsc_mode == 0 && !g_leinit_enabled && g_randaddr_mode == 0 && !g_adv_bridge_enabled && g_f47_bridge_mode == 0) {\n"
    if src.count(old_bypass) != 2:
        raise RuntimeError(f"[mac13:io_bypass] expected 2 occurrences, got {src.count(old_bypass)}")
    src = src.replace(old_bypass, new_bypass)

    # 9. Boot-args in vayu_bt_init()
    src = replace_once(
        src,
        "\t{\n"
        "\t\tuint32_t br = 0, f39 = 0, ad = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_mac_f39\", &f39, sizeof(f39)) && f39 != 0) br = 1;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_mac_airdrop\", &ad, sizeof(ad))) br = ad != 0 ? 1 : 0;\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_bt_adv_bridge\", &br, sizeof(br));\n"
        "\t\tg_adv_bridge_enabled = br != 0;\n"
        "\t\tif (g_adv_bridge_enabled) {\n"
        "\t\t\tvayu_bt_adv_bridge_init(&g_adv_bridge);\n"
        "\t\t\tprintf(\"vayu-bt: f39: vayu_bt_adv_bridge=1 (0xfce9 -> legacy LE 0x2005/0x2006/0x2008/0x200a)\\n\");\n"
        "\t\t}\n"
        "\t}\n",
        "\t{\n"
        "\t\tuint32_t br = 0, f39 = 0, ad = 0, f47 = 0, tty_li = 0, dup = 0;\n"
        "\t\tbool has_tty_li, has_dup;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_mac_f39\", &f39, sizeof(f39)) && f39 != 0) br = 1;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_mac_airdrop\", &ad, sizeof(ad))) br = ad != 0 ? 1 : 0;\n"
        "\t\tif (PE_parse_boot_argn(\"vayu_airdrop_f47\", &f47, sizeof(f47)) && f47 != 0) br = 3;\n"
        "\t\t(void)PE_parse_boot_argn(\"vayu_bt_adv_bridge\", &br, sizeof(br));\n"
        "\t\tif (br > 3) br = 3;\n"
        "\t\thas_tty_li = PE_parse_boot_argn(\"vayu_bt_tty_leinit\", &tty_li, sizeof(tty_li));\n"
        "\t\tg_tty_leinit_enabled = has_tty_li ? (tty_li != 0) : (f47 != 0);\n"
        "\t\tif (g_tty_leinit_enabled) {\n"
        "\t\t\tg_leinit_enabled = true;\n"
        "\t\t\tg_lelegacy_enabled = true;\n"
        "\t\t\tprintf(\"vayu-bt: f47_ble: macOS tty leinit enabled (0x200c(0)+0x2005 before 0x200b on tty; cures reason=718)\\n\");\n"
        "\t\t}\n"
        "\t\thas_dup = PE_parse_boot_argn(\"vayu_bt_vsc_dup\", &dup, sizeof(dup));\n"
        "\t\tif (!has_dup && f47 != 0) {\n"
        "\t\t\tdup = sizeof(g_dup_zeros);\n"
        "\t\t}\n"
        "\t\tif (dup > sizeof(g_dup_zeros)) dup = sizeof(g_dup_zeros);\n"
        "\t\tg_dup_bytes = (uint8_t)dup;\n"
        "\t\tif (g_dup_bytes != 0) {\n"
        "\t\t\tprintf(\"vayu-bt: vsc: 0xfce2/0x36 (RETAIN_LE_SCAN_DUPLICATES_ON_START) answered with CC status 0 and %u zero byte(s)\\n\",\n"
        "\t\t\t    (unsigned)g_dup_bytes);\n"
        "\t\t}\n"
        "\t\tif (br >= 2) {\n"
        "\t\t\tg_adv_bridge_enabled = false;\n"
        "\t\t\tg_f47_bridge_mode = br;\n"
        "\t\t\tg_lelegacy_enabled = true;\n"
        "\t\t\tvayu_f47_bridge_reset(&g_f47_bridge, (uint8_t)g_f47_bridge_mode);\n"
        "\t\t\tprintf(\"vayu-bt: f47_ble: mac13 mode %u (0xfd48..0xfd4e multi-adv -> legacy LE; vayu_airdrop_f47=%u)\\n\",\n"
        "\t\t\t    (unsigned)g_f47_bridge_mode, (unsigned)f47);\n"
        "\t\t} else {\n"
        "\t\t\tg_f47_bridge_mode = 0;\n"
        "\t\t\tvayu_f47_bridge_reset(&g_f47_bridge, 0);\n"
        "\t\t\tg_adv_bridge_enabled = br != 0;\n"
        "\t\t\tif (g_adv_bridge_enabled) {\n"
        "\t\t\t\tvayu_bt_adv_bridge_init(&g_adv_bridge);\n"
        "\t\t\t\tprintf(\"vayu-bt: f39: vayu_bt_adv_bridge=1 (0xfce9 -> legacy LE 0x2005/0x2006/0x2008/0x200a)\\n\");\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n",
        "mac13:bootargs",
    )

    return src


PATCHERS = {
    "i16": patch_i16,
    "i27": patch_i27,
    "mac13": patch_mac13,
}


def main() -> int:
    ap = argparse.ArgumentParser(description="Apply Track F47-02 BLE Continuity TX Bridge patch.")
    ap.add_argument("--target", required=True, choices=sorted(PATCHERS.keys()))
    ap.add_argument("--tree", required=True, help="Path to kernel tree root containing bsd/dev/vayu_bt.c")
    ap.add_argument("--dry-run", action="store_true", help="Verify anchors & braces without writing files")
    args = ap.parse_args()

    tree = Path(args.tree).resolve()
    bt_c = tree / "bsd" / "dev" / "vayu_bt.c"
    hdr_dst = tree / "bsd" / "sys" / "vayu_bt_airdrop_f47_logic.h"
    hdr_src = Path(__file__).resolve().parent / "vayu_bt_airdrop_f47_logic.h"

    if not bt_c.is_file():
        print(f"ERROR: missing {bt_c}", file=sys.stderr)
        return 2
    if not hdr_src.is_file():
        print(f"ERROR: missing {hdr_src}", file=sys.stderr)
        return 2

    orig = bt_c.read_text(encoding="utf-8")
    check_c_braces(orig, f"{bt_c} (before)")

    patched = PATCHERS[args.target](orig)
    check_c_braces(patched, f"{bt_c} (after)")

    hdr_text = hdr_src.read_text(encoding="utf-8")
    check_c_braces(hdr_text, str(hdr_src))

    c_changed = patched != orig
    h_changed = (not hdr_dst.is_file()) or (hdr_dst.read_text(encoding="utf-8") != hdr_text)

    if args.dry_run:
        print(f"[DRY-RUN] target={args.target} c_changed={c_changed} h_changed={h_changed} braces=OK")
        return 0

    if h_changed:
        hdr_dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(hdr_src, hdr_dst)
    if c_changed:
        bt_c.write_text(patched, encoding="utf-8")

    print(f"[OK] target={args.target} c_changed={c_changed} h_changed={h_changed} braces=OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

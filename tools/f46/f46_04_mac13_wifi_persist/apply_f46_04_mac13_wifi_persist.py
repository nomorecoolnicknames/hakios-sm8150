#!/usr/bin/env python3
"""
apply_f46_04_mac13_wifi_persist.py -- Brace-checked, 2-pass idempotent opt-in patcher for F46-04:
Fixes macOS 13.4 long-run Wi-Fi `en0` & `awdl0` disappearance behind `vayu_wifi_persist=1` (default 0).

Targets (ONLY under the caller-provided --kernel-tree path; never touches live trees by default):
  1. Installs `bsd/sys/vayu_mac13_wifi_persist_f46_logic.h` (pure C11 logic header).
  2. Patches `bsd/dev/vayu_modem.c`:
     - Parses opt-in `vayu_wifi_persist` (default 0), `vayu_modem_keep` (default 0), and
       `vayu_modem_fw_wait` (default 0; 30s effective default when `vayu_wifi_persist=1`).
     - Adds `fw_wait()` before `step_up()` so UFS `fw_part=1` mount races never skip modem/Wi-Fi
       bringup (preventing `en0` + `awdl0` from never attaching).
     - Replaces the finite `for (s = 1; s <= listen_s; s++)` (which killed Wi-Fi + MPSS at
       T=3600s under `vayu_modem_listen=3600` even with `vayu_modem_keep_wifi=1`!) with
       `vayu_f46_modem_listen_should_continue()` + hourly heartbeat log + clean `quiesced` exit.
     - Fixes `modem_thread()` so when `vayu_modem_keep_wifi=1` leaves Wi-Fi running after MPSS
       FATAL (and `vayu_wifi_persist=1`), `vayu_glink_down()` and `vayu_pas_stop(&mpss)` are not
       executed underneath the live WLAN driver (while reboot `vayu_modem_quiesce()` still stops).
  3. Patches `bsd/dev/vayu_wifi.c`:
     - Parses opt-in `vayu_wifi_persist` (default 0).
     - When `vayu_wifi_persist=1`: raises boot `wifi_reattach` to >= 3, tracks healthy session
       uptime across `vayu_wifi_ce_stage()`, and uses `vayu_f46_recover_decide()` (rolling window
       that resets after 5 min healthy uptime + bounded exponential backoff) so long-run PFRs
       recover cleanly without exhausting the legacy `wifi_recover=1` cap or spinning on crash loops.
  4. Patches `bsd/dev/vayu_wifi_awdl.c`:
     - Parses cached opt-in `vayu_wifi_persist` (default 0).
     - In `vayu_awdl_iface_create()`: when `awdl0` is already attached after a K29 recovery
       (`vayu_awdl_reset()` cleared `awdl.up` and stopped the heartbeat), re-arms `awdl.up = true`,
       restores `IFF_UP | IFF_RUNNING`, and restarts `awdl_hb_start()`.
     - In `vayu_awdl_iface_delete()`: refuses spurious `ifnet_detach(awdl0)` while
       `vayu_wifi_persist=1` is active so `awdl0` never vanishes from `ifconfig -a`.

Usage:
  python3 apply_f46_04_mac13_wifi_persist.py --kernel-tree /path/to/mac-f12/tree [--check]
"""

import argparse
import pathlib
import shutil
import sys

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
HEADER_NAME = "vayu_mac13_wifi_persist_f46_logic.h"
MARKER = "/* F46_04_MAC13_WIFI_PERSIST */"


def strip_c_comments_and_strings(src: str) -> str:
    out = []
    i = 0
    n = len(src)
    state = "code"
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if state == "code":
            if c == "/" and nxt == "/":
                state = "line_comment"
                i += 2
                continue
            if c == "/" and nxt == "*":
                state = "block_comment"
                i += 2
                continue
            if c == '"':
                state = "string"
                i += 1
                continue
            if c == "'":
                state = "char"
                i += 1
                continue
            out.append(c)
            i += 1
        elif state == "line_comment":
            if c == "\n":
                state = "code"
                out.append("\n")
            i += 1
        elif state == "block_comment":
            if c == "*" and nxt == "/":
                state = "code"
                i += 2
            else:
                if c == "\n":
                    out.append("\n")
                i += 1
        elif state == "string":
            if c == "\\" and i + 1 < n:
                i += 2
            elif c == '"':
                state = "code"
                i += 1
            else:
                i += 1
        elif state == "char":
            if c == "\\" and i + 1 < n:
                i += 2
            elif c == "'":
                state = "code"
                i += 1
            else:
                i += 1
    return "".join(out)


def verify_braces_balanced(src: str, label: str) -> None:
    stripped = strip_c_comments_and_strings(src)
    depth = 0
    paren = 0
    for idx, ch in enumerate(stripped):
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth < 0:
                raise RuntimeError(f"{label}: negative brace depth at stripped offset {idx}")
        elif ch == "(":
            paren += 1
        elif ch == ")":
            paren -= 1
            if paren < 0:
                raise RuntimeError(f"{label}: negative paren depth at stripped offset {idx}")
    if depth != 0:
        raise RuntimeError(f"{label}: unbalanced braces (final depth={depth})")
    if paren != 0:
        raise RuntimeError(f"{label}: unbalanced parens (final depth={paren})")


def replace_once(src: str, old: str, new: str, label: str) -> str:
    count = src.count(old)
    if count != 1:
        raise RuntimeError(f"{label}: expected 1 match for anchor, found {count}:\n{old[:200]}")
    return src.replace(old, new, 1)


def patch_vayu_modem_c(path: pathlib.Path, check: bool) -> bool:
    orig = path.read_text(encoding="utf-8")
    if MARKER in orig:
        verify_braces_balanced(orig, str(path))
        print(f"[ok] {path}: already patched (idempotent)")
        return False

    src = orig

    # 1. Include <kern/kalloc.h> and F46 logic header.
    src = replace_once(
        src,
        "#include <kern/clock.h>\n#include <kern/thread.h>",
        "#include <kern/clock.h>\n"
        "#include <kern/kalloc.h> " + MARKER + "\n"
        "#include <kern/thread.h>",
        f"{path}:includes-kalloc",
    )
    src = replace_once(
        src,
        "#include <sys/vayu_wifi.h>",
        "#include <sys/vayu_wifi.h>\n"
        "#include <sys/vayu_mac13_wifi_persist_f46_logic.h> " + MARKER,
        f"{path}:includes-f46",
    )

    # 2. Add opt-in state globals & hakios_image_file_once extern.
    src = replace_once(
        src,
        "static uint32_t level, wait_s = 15, listen_s = 20, secs = 2;",
        "static uint32_t level, wait_s = 15, listen_s = 20, secs = 2;\n"
        "static uint32_t fw_wait_s, modem_keep, wifi_persist; " + MARKER + "\n"
        "static volatile bool quiesced; " + MARKER + "\n"
        "static bool wifi_left_running; " + MARKER + "\n"
        "extern const uint8_t *hakios_image_file_once(const char *dir, const char *name, "
        "uint64_t *size, uint64_t *allocated); " + MARKER,
        f"{path}:globals",
    )

    # 3. Replace step_link() finite listen_s loop + keep_wifi handling with F46 opt-in logic.
    old_step_link_hdr = (
        "\tsay(\"vayu-modem: 3: GLINK with the modem, QRTR on IPCRTR (%u s)\\n\", listen_s);\n"
    )
    new_step_link_hdr = (
        "\tif (wifi_persist != 0 || modem_keep != 0) { " + MARKER + "\n"
        "\t\tsay(\"vayu-modem: 3: GLINK with the modem, QRTR on IPCRTR (persistent: "
        "vayu_wifi_persist=%u vayu_modem_keep=%u; wlfw_wait=%u s)\\n\", wifi_persist, modem_keep, listen_s);\n"
        "\t} else {\n"
        "\t\tsay(\"vayu-modem: 3: GLINK with the modem, QRTR on IPCRTR (%u s)\\n\", listen_s);\n"
        "\t}\n"
    )
    src = replace_once(src, old_step_link_hdr, new_step_link_hdr, f"{path}:step_link-banner")

    old_loop_head = (
        "\tfor (s = 1; s <= listen_s; s++) {\n"
        "\t\tdelay_for_interval(1, NSEC_PER_SEC);\n"
    )
    new_loop_head = (
        "\tfor (s = 1; vayu_f46_modem_listen_should_continue(wifi_persist != 0, modem_keep != 0, "
        "quiesced, s, listen_s); s++) { " + MARKER + "\n"
        "\t\tdelay_for_interval(1, NSEC_PER_SEC);\n"
        "\t\tif (quiesced) {\n"
        "\t\t\theard = s;\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t\tif (vayu_f46_modem_should_log_heartbeat(wifi_persist != 0, modem_keep != 0, s)) {\n"
        "\t\t\tsay(\"vayu-modem: 3: +%u s: modem/wifi alive (\\\"slave-kernel\\\" %#x), %u services\\n\", s,\n"
        "\t\t\t    vayu_pas_state(&mpss), vayu_qrtr_services(&qrtr));\n"
        "\t\t}\n"
    )
    src = replace_once(src, old_loop_head, new_loop_head, f"{path}:step_link-loop")

    old_keep_block = (
        "\tif (modem_fatal && keep_wifi != 0) {\n"
        "\t\t/* the modem is gone, its WLFW is gone with it; the WLAN itself and its CE rings are not */\n"
        "\t\tsay(\"vayu-modem: the modem is lost; the WLAN and its QRTR transport are left running \"\n"
        "\t\t    \"(vayu_modem_keep_wifi=1)\\n\");\n"
        "\t} else {\n"
        "\t\tvayu_wifi_stop();\n"
        "\t}\n"
        "\tvayu_ipa_stop();\n"
        "\tvayu_rmtfs_stop();\n"
        "\tif (!(modem_fatal && keep_wifi != 0)) {\n"
        "\t\tvayu_qrtr_detach(&qrtr);\n"
        "\t}\n"
    )
    new_keep_block = (
        "\twifi_left_running = vayu_f46_modem_should_keep_wifi(wifi_persist != 0, modem_fatal, "
        "keep_wifi != 0, quiesced); " + MARKER + "\n"
        "\tif (wifi_left_running) {\n"
        "\t\t/* the modem is gone, its WLFW is gone with it; the WLAN itself and its CE rings are not */\n"
        "\t\tsay(\"vayu-modem: the modem is lost; the WLAN and its QRTR transport are left running \"\n"
        "\t\t    \"(vayu_modem_keep_wifi=1)\\n\");\n"
        "\t} else {\n"
        "\t\tvayu_wifi_stop();\n"
        "\t}\n"
        "\tvayu_ipa_stop();\n"
        "\tvayu_rmtfs_stop();\n"
        "\tif (!wifi_left_running) {\n"
        "\t\tvayu_qrtr_detach(&qrtr);\n"
        "\t}\n"
    )
    src = replace_once(src, old_keep_block, new_keep_block, f"{path}:step_link-keep-wifi")

    # 4. Add fw_wait() helper and call before step_up(), plus guard GLINK/MPSS teardown in modem_thread().
    old_modem_thread_start = (
        "static void\n"
        "modem_thread(void *arg __unused, wait_result_t wr __unused)\n"
    )
    new_modem_thread_start = (
        "/* F46-04: wait for fw/modem.mdt when vayu_modem_fw_wait or vayu_wifi_persist=1 is set. */\n"
        "static void\n"
        "vayu_f46_fw_wait(void) " + MARKER + "\n"
        "{\n"
        "\tuint32_t eff_wait = vayu_f46_modem_effective_fw_wait_s(wifi_persist != 0, fw_wait_s);\n"
        "\tuint64_t size = 0, allocated = 0;\n"
        "\tconst uint8_t *header;\n"
        "\tuint32_t waited = 0;\n"
        "\n"
        "\tif (eff_wait == 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\twhile ((header = hakios_image_file_once(\"fw\", \"modem.mdt\", &size, &allocated)) == NULL &&\n"
        "\t    waited < eff_wait && !quiesced) {\n"
        "\t\tif (waited == 0) {\n"
        "\t\t\tsay(\"vayu-modem: 2: waiting up to %u s for fw/modem.mdt (fw_part/storage)\\n\", eff_wait);\n"
        "\t\t}\n"
        "\t\tdelay_for_interval(1, NSEC_PER_SEC);\n"
        "\t\twaited++;\n"
        "\t}\n"
        "\tif (header == NULL) {\n"
        "\t\tsay(\"vayu-modem: 2: no fw/modem.mdt after %u s\\n\", waited);\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tsay(\"vayu-modem: 2: fw/modem.mdt found after %u s (%llu bytes)\\n\", waited, size);\n"
        "\tif (allocated != 0) {\n"
        "\t\tuint8_t *ours = __DECONST(uint8_t *, header);\n"
        "\t\tkfree_data(ours, allocated);\n"
        "\t}\n"
        "}\n\n"
        "static void\n"
        "modem_thread(void *arg __unused, wait_result_t wr __unused)\n"
    )
    src = replace_once(src, old_modem_thread_start, new_modem_thread_start, f"{path}:fw_wait-def")

    old_step_up_call = (
        "\t\t/* IPA firmware and its SMP2P/filter prerequisites must exist before MPSS starts. */\n"
        "\t\tvayu_ipa_prepare();\n"
        "\t\tif (step_up()) {\n"
    )
    new_step_up_call = (
        "\t\t/* IPA firmware and its SMP2P/filter prerequisites must exist before MPSS starts. */\n"
        "\t\tvayu_ipa_prepare();\n"
        "\t\tvayu_f46_fw_wait(); " + MARKER + "\n"
        "\t\tif (step_up()) {\n"
    )
    src = replace_once(src, old_step_up_call, new_step_up_call, f"{path}:fw_wait-call")

    old_teardown = (
        "\tif (glink_prepared) {\n"
        "\t\tvayu_glink_down(&glink);\n"
        "\t}\n"
        "\tif (mpss.started) {\n"
        "\t\tvayu_pas_stop(&mpss, \"the probe is over\");\n"
        "\t}\n"
        "\tvayu_ipa_prepare_stop();\n"
        "\tsay(\"vayu-modem: everything taken down\\n\");\n"
    )
    new_teardown = (
        "\tif (vayu_f46_modem_should_teardown_mpss(wifi_persist != 0, wifi_left_running, quiesced)) { " + MARKER + "\n"
        "\t\tif (glink_prepared) {\n"
        "\t\t\tvayu_glink_down(&glink);\n"
        "\t\t}\n"
        "\t\tif (mpss.started) {\n"
        "\t\t\tvayu_pas_stop(&mpss, \"the probe is over\");\n"
        "\t\t}\n"
        "\t\tvayu_ipa_prepare_stop();\n"
        "\t\tsay(\"vayu-modem: everything taken down\\n\");\n"
        "\t} else {\n"
        "\t\tsay(\"vayu-modem: preserving GLINK/MPSS state while WLAN stays alive (vayu_wifi_persist=1)\\n\");\n"
        "\t}\n"
    )
    src = replace_once(src, old_teardown, new_teardown, f"{path}:mpss-teardown-guard")

    # 5. Mark quiesced on shutdown/reboot.
    old_quiesce = (
        "void\n"
        "vayu_modem_quiesce(void)\n"
        "{\n"
        "\tif (mpss.started) {\n"
    )
    new_quiesce = (
        "void\n"
        "vayu_modem_quiesce(void)\n"
        "{\n"
        "\tquiesced = true; " + MARKER + "\n"
        "\tif (mpss.started) {\n"
    )
    src = replace_once(src, old_quiesce, new_quiesce, f"{path}:quiesce")

    # 6. Parse opt-in boot-args in vayu_modem_init().
    old_init_keep = (
        "\tPE_parse_boot_argn(\"vayu_modem_keep_wifi\", &keep_wifi, sizeof(keep_wifi));\n"
    )
    new_init_keep = (
        "\tPE_parse_boot_argn(\"vayu_modem_keep_wifi\", &keep_wifi, sizeof(keep_wifi));\n"
        "\tPE_parse_boot_argn(\"vayu_modem_keep\", &modem_keep, sizeof(modem_keep)); " + MARKER + "\n"
        "\tPE_parse_boot_argn(\"vayu_modem_fw_wait\", &fw_wait_s, sizeof(fw_wait_s)); " + MARKER + "\n"
        "\tPE_parse_boot_argn(\"vayu_wifi_persist\", &wifi_persist, sizeof(wifi_persist)); " + MARKER + "\n"
    )
    src = replace_once(src, old_init_keep, new_init_keep, f"{path}:init-parse")

    old_init_say = (
        "\tsay(\"vayu-modem: vayu_modem=%u vayu_modem_wait=%u vayu_modem_listen=%u vayu_modem_secs=%u vayu_modem_cx=%u vayu_modem_rails=%u \"\n"
        "\t    \"vayu_pause=%u vayu_modem_chan=%u vayu_modem_gsi=%u vayu_modem_keep_wifi=%u\\n\", level, wait_s, listen_s, secs, cx, rails, pause, chan, gsi, keep_wifi);\n"
    )
    new_init_say = (
        "\tsay(\"vayu-modem: vayu_modem=%u vayu_modem_wait=%u vayu_modem_listen=%u vayu_modem_secs=%u vayu_modem_cx=%u vayu_modem_rails=%u \"\n"
        "\t    \"vayu_pause=%u vayu_modem_chan=%u vayu_modem_gsi=%u vayu_modem_keep_wifi=%u\\n\", level, wait_s, listen_s, secs, cx, rails, pause, chan, gsi, keep_wifi);\n"
        "\tif (wifi_persist != 0 || modem_keep != 0 || fw_wait_s != 0) { " + MARKER + "\n"
        "\t\tsay(\"vayu-modem: vayu_wifi_persist=%u vayu_modem_keep=%u vayu_modem_fw_wait=%u (eff=%u s)\\n\",\n"
        "\t\t    wifi_persist, modem_keep, fw_wait_s,\n"
        "\t\t    vayu_f46_modem_effective_fw_wait_s(wifi_persist != 0, fw_wait_s));\n"
        "\t}\n"
    )
    src = replace_once(src, old_init_say, new_init_say, f"{path}:init-log")

    verify_braces_balanced(src, str(path))
    if not check:
        path.write_text(src, encoding="utf-8")
    print(f"[patch] {path}: {'check OK' if check else 'updated'} (+{len(src) - len(orig)} B)")
    return True


def patch_vayu_wifi_c(path: pathlib.Path, check: bool) -> bool:
    orig = path.read_text(encoding="utf-8")
    if MARKER in orig:
        verify_braces_balanced(orig, str(path))
        print(f"[ok] {path}: already patched (idempotent)")
        return False

    src = orig

    # 1. Include F46 logic header.
    src = replace_once(
        src,
        "#include <sys/vayu_wifi_smmu.h>",
        "#include <sys/vayu_wifi_smmu.h>\n"
        "#include <sys/vayu_mac13_wifi_persist_f46_logic.h> " + MARKER,
        f"{path}:include",
    )

    # 2. Add wifi_persist flag, recovery state, and monotonic clock helper.
    src = replace_once(
        src,
        "static uint32_t wifi_recover = 1;         /* vayu_wifi_recover=N: 0 off; N = attempts after a PFR */\n"
        "static uint32_t wifi_recover_runs;        /* how many recoveries were actually started */",
        "static uint32_t wifi_recover = 1;         /* vayu_wifi_recover=N: 0 off; N = attempts after a PFR */\n"
        "static uint32_t wifi_recover_runs;        /* how many recoveries were actually started */\n"
        "static uint32_t wifi_persist;             /* vayu_wifi_persist=1: long-run en0/awdl0 persistence */ " + MARKER + "\n"
        "static vayu_f46_recover_state_t wifi_f46_recover; " + MARKER + "\n"
        "static uint64_t\n"
        "vayu_wifi_f46_now_ms(void) " + MARKER + "\n"
        "{\n"
        "\tuint64_t ns = 0;\n"
        "\tabsolutetime_to_nanoseconds(mach_absolute_time(), &ns);\n"
        "\treturn ns / 1000000ULL;\n"
        "}",
        f"{path}:globals",
    )

    # 3. Record CE stage entry timestamp so healthy session duration is measured across vayu_sta_run().
    old_ce_call = (
        "\t\t\t\tce_result = vayu_wifi_ce_stage(\n"
        "\t\t\t\t    wlan_cfg_ret == 0 && wlan_mode_ret == 0, vayu_wifi_ce_abort);\n"
    )
    new_ce_call = (
        "\t\t\t\t{ uint64_t ce_enter_ms = vayu_wifi_f46_now_ms(); " + MARKER + "\n"
        "\t\t\t\tce_result = vayu_wifi_ce_stage(\n"
        "\t\t\t\t    wlan_cfg_ret == 0 && wlan_mode_ret == 0, vayu_wifi_ce_abort);\n"
        "\t\t\t\tif (ce_result == VAYU_CE_READY) {\n"
        "\t\t\t\t\tvayu_f46_recover_note_ready(&wifi_f46_recover, ce_enter_ms);\n"
        "\t\t\t\t} }\n"
    )
    src = replace_once(src, old_ce_call, new_ce_call, f"{path}:ce-stage-ts")

    # 4. Replace K29 recovery gate with rolling-window + backoff logic (exact legacy when wifi_persist==0).
    old_recover_block = (
        "\tif (wifi_stock2 == 0 && wifi_recover != 0 && wifi_recover_runs < wifi_recover &&\n"
        "\t    !wlfw.stop && (vayu_pdm_pfr_seen || (wifi_smp2p != 0 && vayu_wifi_smp2p_stop()))) {\n"
        "\t\tconst char *why = vayu_pdm_pfr_seen ? \"pd-mapper PFR\" : \"SMP2P early-crash-ind\";\n"
        "\n"
        "\t\tsay(\"vayu-wifi: recover %u/%u: %s after the CE stage; resetting CE/HTC and \"\n"
        "\t\t    \"waiting for a new WLFW\\n\", wifi_recover_runs + 1, wifi_recover, why);\n"
        "\t\tvayu_wifi_ce_reset(why);\n"
        "\t\tvayu_wifi_htcc_reset(why);\n"
        "\t\tif (vayu_wifi_wait_new_server() && vayu_wifi_smp2p_recover_clear()) {\n"
        "\t\t\twifi_recover_runs++;\n"
        "\t\t\tsay(\"vayu-wifi: recovered after PFR: new WLFW at port %u; re-running the \"\n"
        "\t\t\t    \"handshake, CE and WMI on the new instance\\n\", wlfw.port);\n"
        "\t\t\twlfw.fw_ready = false;\n"
        "\t\t\twlfw.msa_ready = false;\n"
        "\t\t\twlfw.cap_ok = false;\n"
        "\t\t\tgoto wlfw_sequence;\n"
        "\t\t}\n"
        "\t\tsay(\"vayu-wifi: recover: giving up (no new WLFW server or the crash bit is still \"\n"
        "\t\t    \"set); the CE stage stays stopped\\n\");\n"
        "\t}\n"
    )
    new_recover_block = (
        "\t{ uint32_t f46_backoff_ms = 0; " + MARKER + "\n"
        "\tbool f46_fault = vayu_pdm_pfr_seen || (wifi_smp2p != 0 && vayu_wifi_smp2p_stop());\n"
        "\tif (wifi_stock2 == 0 && wifi_recover != 0 &&\n"
        "\t    vayu_f46_recover_decide(&wifi_f46_recover, vayu_wifi_f46_now_ms(), wlfw.stop, f46_fault,\n"
        "\t        &f46_backoff_ms)) {\n"
        "\t\tconst char *why = vayu_pdm_pfr_seen ? \"pd-mapper PFR\" : \"SMP2P early-crash-ind\";\n"
        "\n"
        "\t\tsay(\"vayu-wifi: recover %u/%u (persist=%u win=%u backoff=%u ms): %s after the CE stage; \"\n"
        "\t\t    \"resetting CE/HTC and waiting for a new WLFW\\n\", wifi_recover_runs + 1,\n"
        "\t\t    wifi_persist != 0 ? VAYU_WIFI_PERSIST_RECOVER_MAX_WINDOW : wifi_recover,\n"
        "\t\t    wifi_persist, wifi_f46_recover.window_runs + 1, f46_backoff_ms, why);\n"
        "\t\tif (f46_backoff_ms != 0 && !wlfw.stop) {\n"
        "\t\t\tdelay_for_interval(f46_backoff_ms, NSEC_PER_MSEC);\n"
        "\t\t}\n"
        "\t\tvayu_wifi_ce_reset(why);\n"
        "\t\tvayu_wifi_htcc_reset(why);\n"
        "\t\tif (!wlfw.stop && vayu_wifi_wait_new_server() && vayu_wifi_smp2p_recover_clear()) {\n"
        "\t\t\twifi_recover_runs++;\n"
        "\t\t\tvayu_f46_recover_commit(&wifi_f46_recover);\n"
        "\t\t\tsay(\"vayu-wifi: recovered after PFR: new WLFW at port %u; re-running the \"\n"
        "\t\t\t    \"handshake, CE and WMI on the new instance\\n\", wlfw.port);\n"
        "\t\t\twlfw.fw_ready = false;\n"
        "\t\t\twlfw.msa_ready = false;\n"
        "\t\t\twlfw.cap_ok = false;\n"
        "\t\t\tgoto wlfw_sequence;\n"
        "\t\t}\n"
        "\t\tsay(\"vayu-wifi: recover: giving up (no new WLFW server or the crash bit is still \"\n"
        "\t\t    \"set); the CE stage stays stopped\\n\");\n"
        "\t} }\n"
    )
    src = replace_once(src, old_recover_block, new_recover_block, f"{path}:recover-block")

    # 5. Parse vayu_wifi_persist in vayu_wifi_start() and initialize wifi_f46_recover.
    old_parse = (
        "\tif (wifi_recover > 3) wifi_recover = 3;\n"
    )
    new_parse = (
        "\tif (wifi_recover > 3) wifi_recover = 3;\n"
        "\twifi_persist = 0; " + MARKER + "\n"
        "\tPE_parse_boot_argn(\"vayu_wifi_persist\", &wifi_persist, sizeof(wifi_persist));\n"
        "\twifi_reattach = vayu_f46_recover_effective_reattach(wifi_persist != 0, wifi_reattach);\n"
        "\tvayu_f46_recover_init(&wifi_f46_recover, wifi_persist != 0, wifi_recover);\n"
    )
    src = replace_once(src, old_parse, new_parse, f"{path}:start-parse")

    verify_braces_balanced(src, str(path))
    if not check:
        path.write_text(src, encoding="utf-8")
    print(f"[patch] {path}: {'check OK' if check else 'updated'} (+{len(src) - len(orig)} B)")
    return True


def patch_vayu_wifi_awdl_c(path: pathlib.Path, check: bool) -> bool:
    orig = path.read_text(encoding="utf-8")
    if MARKER in orig:
        verify_braces_balanced(orig, str(path))
        print(f"[ok] {path}: already patched (idempotent)")
        return False

    src = orig

    # 1. Include F46 logic header.
    src = replace_once(
        src,
        "#include <sys/vayu_wifi_awdl.h>",
        "#include <sys/vayu_wifi_awdl.h>\n"
        "#include <sys/vayu_mac13_wifi_persist_f46_logic.h> " + MARKER,
        f"{path}:include",
    )

    # 2. Add cached boot-arg helper for vayu_wifi_persist.
    src = replace_once(
        src,
        "static void awdl_hb_start(void);\nstatic void awdl_hb_stop(void);",
        "static void awdl_hb_start(void);\n"
        "static void awdl_hb_stop(void);\n\n"
        "static bool\n"
        "awdl_wifi_persist_enabled(void) " + MARKER + "\n"
        "{\n"
        "\tstatic int cached = -1;\n"
        "\tif (cached < 0) {\n"
        "\t\tuint32_t v = 0;\n"
        "\t\tcached = (PE_parse_boot_argn(\"vayu_wifi_persist\", &v, sizeof(v)) && v != 0) ? 1 : 0;\n"
        "\t}\n"
        "\treturn cached != 0;\n"
        "}",
        f"{path}:persist-helper",
    )

    # 3. Re-arm awdl.up + IFF_UP|IFF_RUNNING + AirDrop heartbeat when already attached after K29 recovery.
    old_create_early = (
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\tif (awdl.attached && awdl.ifp != NULL) {\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\treturn 0;\n"
        "\t}\n"
    )
    new_create_early = (
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\tif (awdl.attached && awdl.ifp != NULL) {\n"
        "\t\tbool rearm = vayu_f46_awdl_reattach_needs_rearm(awdl_wifi_persist_enabled(), true, awdl.up); " + MARKER + "\n"
        "\t\tifnet_t existing = awdl.ifp;\n"
        "\t\tif (rearm) {\n"
        "\t\t\tawdl.up = true;\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\tif (rearm) {\n"
        "\t\t\tifnet_set_flags(existing, IFF_UP | IFF_RUNNING, IFF_UP | IFF_RUNNING);\n"
        "\t\t\tawdl_hb_start();\n"
        "\t\t\tif (awdl.log != NULL) {\n"
        "\t\t\t\tawdl.log(\"vayu-wifi: awdl0: re-armed after recovery (vayu_wifi_persist=1)\\n\");\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\treturn 0;\n"
        "\t}\n"
    )
    src = replace_once(src, old_create_early, new_create_early, f"{path}:iface-create-rearm")

    # 4. Guard vayu_awdl_iface_delete() against spurious ifnet_detach(awdl0) when vayu_wifi_persist=1.
    old_delete = (
        "void\n"
        "vayu_awdl_iface_delete(void)\n"
        "{\n"
        "\tifnet_t ifp;\n"
        "\n"
        "\tif (!awdl.attached) {\n"
        "\t\treturn;\n"
        "\t}\n"
    )
    new_delete = (
        "void\n"
        "vayu_awdl_iface_delete(void)\n"
        "{\n"
        "\tifnet_t ifp;\n"
        "\n"
        "\tif (!awdl.attached) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (!vayu_f46_awdl_should_allow_delete(awdl_wifi_persist_enabled(), false)) { " + MARKER + "\n"
        "\t\tif (awdl.log != NULL) {\n"
        "\t\t\tawdl.log(\"vayu-wifi: awdl0: ignoring VIRTUAL_IF_DELETE (vayu_wifi_persist=1)\\n\");\n"
        "\t\t}\n"
        "\t\treturn;\n"
        "\t}\n"
    )
    src = replace_once(src, old_delete, new_delete, f"{path}:iface-delete-guard")

    verify_braces_balanced(src, str(path))
    if not check:
        path.write_text(src, encoding="utf-8")
    print(f"[patch] {path}: {'check OK' if check else 'updated'} (+{len(src) - len(orig)} B)")
    return True


def install_logic_header(kernel_tree: pathlib.Path, check: bool) -> bool:
    src_hdr = SCRIPT_DIR / HEADER_NAME
    if not src_hdr.is_file():
        raise FileNotFoundError(f"Missing logic header next to patcher: {src_hdr}")
    dst_hdr = kernel_tree / "bsd" / "sys" / HEADER_NAME
    src_bytes = src_hdr.read_bytes()
    if dst_hdr.is_file() and dst_hdr.read_bytes() == src_bytes:
        print(f"[ok] {dst_hdr}: already up to date (idempotent)")
        return False
    if not check:
        dst_hdr.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src_hdr, dst_hdr)
    print(f"[copy] {dst_hdr}: {'would install' if check else 'installed'} ({len(src_bytes)} B)")
    return True


def main() -> int:
    ap = argparse.ArgumentParser(
        description="F46-04 macOS 13.4 long-run Wi-Fi en0 & awdl0 persistence patcher (opt-in vayu_wifi_persist=1)"
    )
    ap.add_argument("--kernel-tree", type=pathlib.Path, required=True, help="Path to mac-f12 XNU tree (copy/staging)")
    ap.add_argument("--check", action="store_true", help="Dry-run verification without modifying files")
    args = ap.parse_args()

    kt = args.kernel_tree.resolve()
    modem_c = kt / "bsd" / "dev" / "vayu_modem.c"
    wifi_c = kt / "bsd" / "dev" / "vayu_wifi.c"
    awdl_c = kt / "bsd" / "dev" / "vayu_wifi_awdl.c"

    for p in (modem_c, wifi_c, awdl_c):
        if not p.is_file():
            print(f"[ERROR] missing target file: {p}", file=sys.stderr)
            return 2

    install_logic_header(kt, args.check)
    patch_vayu_modem_c(modem_c, args.check)
    patch_vayu_wifi_c(wifi_c, args.check)
    patch_vayu_wifi_awdl_c(awdl_c, args.check)
    print("[DONE] F46-04 macOS 13.4 Wi-Fi persistence patcher completed cleanly.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

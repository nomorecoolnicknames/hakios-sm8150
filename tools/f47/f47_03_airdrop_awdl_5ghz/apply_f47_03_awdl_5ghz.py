#!/usr/bin/env python3
"""
apply_f47_03_awdl_5ghz.py -- Track F47-03 2-pass idempotent, brace-checked patcher for:
  - i16-f12     (iOS 16.5 / XNU 22)
  - vayu-shared (iOS 27   / XNU 25)
  - mac-f12     (macOS 13 / XNU 22)

Applies strictly opt-in (vayu_airdrop_f47=1, vayu_awdl_chan=, vayu_awdl_dwell_ms=, default 0 =
exact legacy behavior) fixes:
  1. Installs bsd/sys/vayu_awdl_f47_logic.h (and bsd/sys/vayu_wifi_awdl_proto.h where missing).
  2. Parses WMI 0x7006 (TLV tag 0x1a7) in bsd/dev/vayu_wifi_wmi.c -> vayu_awdl_mgmt_tx_compl(),
     preserving ap1 (0x41000000/0x4100) and en0 STA mgmt TX completions.
  3. Updates bsd/dev/vayu_wifi_ap.c to use dual 32/16-bit AP desc_id tagging under f47=1 and
     never swallow AWDL/STA 0x7006 completions (fixing mac-f12 & vayu-shared ap.c too).
  4. Updates bsd/dev/vayu_wifi_scan.c:
     - Isolates AWDL dwell scan_id (0xa047) in scan_event() -> vayu_awdl_scan_event()
     - Forwards 802.11 Action frames (0xd0) in mgmt_rx() -> vayu_awdl_rx_action()
     - Exposes vayu_scan_freq_allowed(), vayu_scan_in_progress(), vayu_scan_sta_tx_consec_fail_count().
  5. Updates bsd/dev/vayu_wifi_sta.c:
     - Exposes vayu_sta_current_chan() and vayu_sta_is_joining().
  6. Updates bsd/dev/vayu_wifi_awdl.c with full i16/i27/mac13 parity:
     - awdl_tx_enabled(), in6_domifattach(awdl0) + IFEF_AWDL, 64B WMI mgmt preview, static TX/RX
       staging buffers, DECAP_NATIVE_WIFI, 71B Sync TLV, Election v2, OPCLASS encoding
     - Dual 32/16-bit desc_id tagging + real 0x7006 tx_ok/tx_fail/last_st accounting
     - 5 GHz AWDL social channel (149 / 44) matched to en0 STA band + regulatory rules
     - STA-safe brief passive off-channel dwell scheduler (WMI_START_SCAN 0xa047, 40ms default).
"""

import argparse
import os
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
MARKER = "F47_03_AWDL_5GHZ"


def check_braces(path: str, src: str) -> None:
    """Verify balanced {}, (), [] ignoring C strings, char literals, and comments."""
    stack = []
    pairs = {"}": "{", ")": "(", "]": "["}
    i = 0
    n = len(src)
    line = 1
    while i < n:
        c = src[i]
        if c == "\n":
            line += 1
            i += 1
            continue
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            while i < n and src[i] != "\n":
                i += 1
            continue
        if c == "/" and i + 1 < n and src[i + 1] == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                if src[i] == "\n":
                    line += 1
                i += 1
            i += 2
            continue
        if c in ('"', "'"):
            q = c
            i += 1
            while i < n and src[i] != q:
                if src[i] == "\\" and i + 1 < n:
                    if src[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if src[i] == "\n":
                    line += 1
                i += 1
            i += 1
            continue
        if c in "{([":
            stack.append((c, line))
        elif c in "})]":
            if not stack or stack[-1][0] != pairs[c]:
                top = stack[-1] if stack else ("<empty>", 0)
                raise RuntimeError(
                    f"Brace/paren mismatch in {path} at line {line}: got '{c}', expected match for {top}"
                )
            stack.pop()
        i += 1
    if stack:
        raise RuntimeError(f"Unclosed delimiter in {path}: {stack[-1]}")


def detect_target(tree: str) -> str:
    awdl_c = os.path.join(tree, "bsd/dev/vayu_wifi_awdl.c")
    if not os.path.isfile(awdl_c):
        raise RuntimeError(f"Not a valid HakiOS vayu tree (missing {awdl_c})")
    txt = open(awdl_c, "r", encoding="utf-8").read()
    if "vayu_dma_compat.h" in txt or "vayu_display_power.h" in txt:
        return "i27"
    if "vayu_mac13_net_sweetd_f44_logic.h" in txt or "awdl_hb_cb" in txt:
        return "mac13"
    return "i16"


def write_if_changed(path: str, content: str, dry_run: bool, stats: dict) -> bool:
    old = open(path, "r", encoding="utf-8").read() if os.path.isfile(path) else None
    check_braces(path, content)
    if old == content:
        stats["unchanged"].append(path)
        return False
    if not dry_run:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(content)
    stats["modified"].append(path)
    return True


def replace_once(src: str, old: str, new: str, desc: str, path: str) -> str:
    cnt = src.count(old)
    if cnt != 1:
        raise RuntimeError(f"Anchor '{desc}' in {path} matched {cnt} times (expected 1)")
    return src.replace(old, new, 1)


def patch_awdl_h(tree: str, dry_run: bool, stats: dict) -> None:
    path = os.path.join(tree, "bsd/sys/vayu_wifi_awdl.h")
    src = open(path, "r", encoding="utf-8").read()
    if f"{MARKER}_HDR" in src:
        write_if_changed(path, src, dry_run, stats)
        return
    anchor = "/* Hook from vayu_wifi_wmi.c: returns non-zero if frame was an Apple AWDL Action Frame consumed here. */\nint  vayu_awdl_wmi_rx(uint32_t event_id, const uint8_t *p, uint32_t len);"
    addition = (
        anchor
        + "\n/* " + MARKER + "_HDR: F47-03 5 GHz AWDL, 0x7006 completion, Action RX & dwell hooks */\n"
        + "bool vayu_awdl_f47_enabled(void);\n"
        + "int  vayu_awdl_mgmt_tx_compl(uint32_t desc_id, uint32_t status);\n"
        + "int  vayu_awdl_rx_action(const uint8_t *f, uint32_t flen, int16_t rssi, uint8_t rx_chan);\n"
        + "int  vayu_awdl_scan_event(uint32_t ev, uint32_t reason, uint32_t freq, uint32_t scan_id);"
    )
    src = replace_once(src, anchor, addition, "vayu_awdl_wmi_rx decl", path)
    write_if_changed(path, src, dry_run, stats)


def patch_sta_h(tree: str, dry_run: bool, stats: dict) -> None:
    path = os.path.join(tree, "bsd/sys/vayu_wifi_sta.h")
    src = open(path, "r", encoding="utf-8").read()
    if f"{MARKER}_STA_HDR" in src:
        write_if_changed(path, src, dry_run, stats)
        return
    anchor = "bool vayu_sta_serving(void);"
    addition = (
        anchor
        + "\n/* " + MARKER + "_STA_HDR: read-only STA channel & join-busy queries for AWDL 5 GHz band match */\n"
        + "uint8_t vayu_sta_current_chan(void);\n"
        + "bool vayu_sta_is_joining(void);"
    )
    src = replace_once(src, anchor, addition, "vayu_sta_serving decl", path)
    write_if_changed(path, src, dry_run, stats)


def patch_scan_h(tree: str, dry_run: bool, stats: dict) -> None:
    path = os.path.join(tree, "bsd/sys/vayu_wifi_scan.h")
    src = open(path, "r", encoding="utf-8").read()
    if f"{MARKER}_SCAN_HDR" in src:
        write_if_changed(path, src, dry_run, stats)
        return
    anchor = "#endif /* _SYS_VAYU_WIFI_SCAN_H_ */"
    addition = (
        "/* " + MARKER + "_SCAN_HDR: regulatory & scan-state helpers for STA-safe AWDL dwell */\n"
        + "bool vayu_scan_freq_allowed(uint32_t freq);\n"
        + "bool vayu_scan_in_progress(void);\n"
        + "uint32_t vayu_scan_sta_tx_consec_fail_count(void);\n\n"
        + anchor
    )
    src = replace_once(src, anchor, addition, "scan.h endif", path)
    write_if_changed(path, src, dry_run, stats)


def patch_sta_c(tree: str, dry_run: bool, stats: dict) -> None:
    path = os.path.join(tree, "bsd/dev/vayu_wifi_sta.c")
    src = open(path, "r", encoding="utf-8").read()
    if f"{MARKER}_STA_GETTERS" in src:
        write_if_changed(path, src, dry_run, stats)
        return
    anchor = (
        "bool\n"
        "vayu_sta_serving(void)\n"
        "{\n"
        "\tbool serving;\n"
        "\n"
        "\tlck_mtx_lock(&sta_req_lock);\n"
        "\tserving = req.service;\n"
        "\tlck_mtx_unlock(&sta_req_lock);\n"
        "\treturn serving;\n"
        "}"
    )
    addition = (
        anchor
        + "\n\n/* " + MARKER + "_STA_GETTERS: read-only STA channel & join-busy state for AWDL 5 GHz */\n"
        + "uint8_t\n"
        + "vayu_sta_current_chan(void)\n"
        + "{\n"
        + "\tif (!sta_active || st.state != ST_WINDOW) {\n"
        + "\t\treturn 0U;\n"
        + "\t}\n"
        + "\treturn (uint8_t)st.chan;\n"
        + "}\n\n"
        + "bool\n"
        + "vayu_sta_is_joining(void)\n"
        + "{\n"
        + "\treturn sta_active && (st.state == ST_START || st.state == ST_AUTH || st.state == ST_ASSOC);\n"
        + "}"
    )
    src = replace_once(src, anchor, addition, "vayu_sta_serving body", path)
    write_if_changed(path, src, dry_run, stats)


def patch_scan_c(tree: str, dry_run: bool, stats: dict) -> None:
    path = os.path.join(tree, "bsd/dev/vayu_wifi_scan.c")
    src = open(path, "r", encoding="utf-8").read()
    if f"{MARKER}_SCAN_C" in src:
        write_if_changed(path, src, dry_run, stats)
        return

    # 1. Isolate AWDL dwell scan_id (0xa047) inside scan_event()
    ev_anchor = (
        "\te = rd32(p + 4);\n"
        "\treason = rd32(p + 8);\n"
        "\tfreq = rd32(p + 12);\n"
        "\tsc.scan_events++;"
    )
    ev_new = (
        "\te = rd32(p + 4);\n"
        "\treason = rd32(p + 8);\n"
        "\tfreq = rd32(p + 12);\n"
        "\t/* " + MARKER + "_SCAN_C: route AWDL dwell scan_id (0xa047) without touching iOS scan state */\n"
        "\tif (vayu_awdl_f47_enabled() && vayu_awdl_scan_event(e, reason, freq, rd32(p + 20)) != 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tsc.scan_events++;"
    )
    src = replace_once(src, ev_anchor, ev_new, "scan_event body", path)

    # 2. Forward 802.11 Mgmt Action frames (0xd0) in mgmt_rx() to vayu_awdl_rx_action()
    rx_anchor = (
        "\tif (flen < 36 || (f[0] & 0x0cU) != 0 || ((f[0] >> 4) != 8 && (f[0] >> 4) != 5)) {\n"
        "\t\tsc.other_mgmt++;\n"
        "\t\treturn;                 /* beacons and probe responses only */\n"
        "\t}"
    )
    rx_new = (
        "\tif (flen < 36 || (f[0] & 0x0cU) != 0 || ((f[0] >> 4) != 8 && (f[0] >> 4) != 5)) {\n"
        "\t\tif (vayu_awdl_f47_enabled() && flen >= 25U && (f[0] & 0xfcU) == 0xd0U) {\n"
        "\t\t\tif (vayu_awdl_rx_action(f, flen, (int16_t)((int32_t)snr - 95), (uint8_t)chan) != 0) {\n"
        "\t\t\t\treturn;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tsc.other_mgmt++;\n"
        "\t\treturn;                 /* beacons and probe responses only */\n"
        "\t}"
    )
    src = replace_once(src, rx_anchor, rx_new, "mgmt_rx other_mgmt", path)

    # 3. Export vayu_scan_freq_allowed(), vayu_scan_in_progress(), vayu_scan_sta_tx_consec_fail_count()
    has_consec = "tx_consec_fail" in src
    fail_ret = "tx_consec_fail" if has_consec else "0U"
    helpers = (
        "\n\n/* " + MARKER + "_SCAN_HELPERS: read-only regulatory & scan health queries */\n"
        + "bool\n"
        + "vayu_scan_freq_allowed(uint32_t freq)\n"
        + "{\n"
        + "\treturn freq_allowed(freq);\n"
        + "}\n\n"
        + "bool\n"
        + "vayu_scan_in_progress(void)\n"
        + "{\n"
        + "\treturn sc.started && !sc.done;\n"
        + "}\n\n"
        + "uint32_t\n"
        + "vayu_scan_sta_tx_consec_fail_count(void)\n"
        + "{\n"
        + "\treturn " + fail_ret + ";\n"
        + "}\n"
    )
    src = src.rstrip() + helpers
    write_if_changed(path, src, dry_run, stats)


def patch_wmi_c(tree: str, dry_run: bool, stats: dict) -> None:
    path = os.path.join(tree, "bsd/dev/vayu_wifi_wmi.c")
    src = open(path, "r", encoding="utf-8").read()
    if f"{MARKER}_WMI_0x7006" in src:
        write_if_changed(path, src, dry_run, stats)
        return

    inc_anchor = "#include <sys/vayu_wifi_awdl.h>"
    inc_new = (
        inc_anchor
        + "\n#include <sys/vayu_awdl_f47_logic.h> /* " + MARKER + "_WMI_0x7006 */"
    )
    src = replace_once(src, inc_anchor, inc_new, "wmi.c include awdl.h", path)

    rx_anchor = (
        "\tif (vayu_ap_wmi_rx(id, d + 4, len - 4) != 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (vayu_awdl_wmi_rx(id, d + 4, len - 4) != 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tvayu_sta_wmi_rx(id, d + 4, len - 4);"
    )
    rx_new = (
        "\tif (vayu_ap_wmi_rx(id, d + 4, len - 4) != 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\t/* " + MARKER + ": parse WMI 0x7006 (tag 0x1a7) and dispatch AWDL completions */\n"
        "\tif (id == VAYU_AWDL_F47_WMI_EV_MGMT_TX_COMPL && vayu_awdl_f47_enabled()) {\n"
        "\t\tstruct vayu_awdl_f47_tx_compl tc;\n"
        "\t\tif (vayu_awdl_f47_parse_mgmt_tx_compl(d + 4, len - 4, &tc) &&\n"
        "\t\t    vayu_awdl_mgmt_tx_compl(tc.desc_id, tc.status) != 0) {\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (vayu_awdl_wmi_rx(id, d + 4, len - 4) != 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tvayu_sta_wmi_rx(id, d + 4, len - 4);\n"
        "\tif (id == VAYU_AWDL_F47_WMI_EV_MGMT_TX_COMPL && vayu_awdl_f47_enabled()) {\n"
        "\t\twmi.other++;\n"
        "\t\treturn; /* parsed tag 0x1a7 above; STA completion already handled */\n"
        "\t}"
    )
    src = replace_once(src, rx_anchor, rx_new, "wmi.c vayu_wmi_rx dispatch", path)
    write_if_changed(path, src, dry_run, stats)


def patch_ap_c(tree: str, target: str, dry_run: bool, stats: dict) -> None:
    path = os.path.join(tree, "bsd/dev/vayu_wifi_ap.c")
    src = open(path, "r", encoding="utf-8").read()
    if f"{MARKER}_AP_COMPL" in src:
        write_if_changed(path, src, dry_run, stats)
        return

    inc_anchor = "#include <sys/vayu_wifi_ap.h>"
    inc_new = (
        inc_anchor
        + "\n#include <sys/vayu_wifi_awdl.h> /* " + MARKER + "_AP_COMPL */\n"
        + "#include <sys/vayu_awdl_f47_logic.h>"
    )
    src = replace_once(src, inc_anchor, inc_new, "ap.c include ap.h", path)

    if target == "i16":
        tag_anchor = "\tp = ap_put32(p, vayu_f39_ap_tag_desc_id(ap.desc, ap.f39_hotspot_fix)); /* desc_id, echoed by MGMT_TX_COMPLETION */"
        tag_new = (
            "\tp = ap_put32(p, vayu_awdl_f47_enabled() ? vayu_awdl_f47_make_ap_desc_id(ap.desc) :\n"
            "\t    vayu_f39_ap_tag_desc_id(ap.desc, ap.f39_hotspot_fix)); /* desc_id, echoed by MGMT_TX_COMPLETION */"
        )
        src = replace_once(src, tag_anchor, tag_new, "ap.c i16 desc_id tag", path)

        rx_anchor = (
            "\tcase EV_MGMT_TX_COMPL:\n"
            "\t\t/* f39 M08 Fix 2: consume only AP's 0x41000000U desc_id; leave awdl0 & en0 completions */\n"
            "\t\treturn vayu_f39_ap_should_consume_mgmt_compl(p, len, ap.f39_hotspot_fix);"
        )
        rx_new = (
            "\tcase EV_MGMT_TX_COMPL:\n"
            "\t\tif (vayu_awdl_f47_enabled()) {\n"
            "\t\t\tstruct vayu_awdl_f47_tx_compl tc;\n"
            "\t\t\treturn (vayu_awdl_f47_parse_mgmt_tx_compl(p, len, &tc) &&\n"
            "\t\t\t    vayu_awdl_f47_is_ap_desc_id(tc.desc_id)) ? 1 : 0;\n"
            "\t\t}\n"
            "\t\t/* f39 M08 Fix 2: consume only AP's 0x41000000U desc_id; leave awdl0 & en0 completions */\n"
            "\t\treturn vayu_f39_ap_should_consume_mgmt_compl(p, len, ap.f39_hotspot_fix);"
        )
        src = replace_once(src, rx_anchor, rx_new, "ap.c i16 EV_MGMT_TX_COMPL", path)
    else:
        tag_anchor = "\tp = ap_put32(p, ap.desc);               /* desc_id, echoed by MGMT_TX_COMPLETION */"
        tag_new = (
            "\tp = ap_put32(p, vayu_awdl_f47_enabled() ? vayu_awdl_f47_make_ap_desc_id(ap.desc) : ap.desc);\n"
            "\t                                        /* desc_id, echoed by MGMT_TX_COMPLETION */"
        )
        src = replace_once(src, tag_anchor, tag_new, f"ap.c {target} desc_id tag", path)

        rx_anchor = "\tcase EV_MGMT_TX_COMPL:\n\t\treturn 1;"
        rx_new = (
            "\tcase EV_MGMT_TX_COMPL:\n"
            "\t\tif (vayu_awdl_f47_enabled()) {\n"
            "\t\t\tstruct vayu_awdl_f47_tx_compl tc;\n"
            "\t\t\treturn (vayu_awdl_f47_parse_mgmt_tx_compl(p, len, &tc) &&\n"
            "\t\t\t    vayu_awdl_f47_is_ap_desc_id(tc.desc_id)) ? 1 : 0;\n"
            "\t\t}\n"
            "\t\treturn 1;"
        )
        src = replace_once(src, rx_anchor, rx_new, f"ap.c {target} EV_MGMT_TX_COMPL", path)

    write_if_changed(path, src, dry_run, stats)


def patch_awdl_c_i16(tree: str, dry_run: bool, stats: dict) -> None:
    path = os.path.join(tree, "bsd/dev/vayu_wifi_awdl.c")
    src = open(path, "r", encoding="utf-8").read()
    if f"{MARKER}_AWDL_C" in src:
        write_if_changed(path, src, dry_run, stats)
        return

    # 1. Includes
    inc_anchor = "#include <sys/vayu_wifi_awdl_proto.h>"
    inc_new = (
        inc_anchor
        + "\n#include <sys/vayu_awdl_f47_logic.h> /* " + MARKER + "_AWDL_C */\n"
        + "#include <sys/vayu_wifi_ap.h>\n"
        + "#include <sys/vayu_wifi_sta.h>"
    )
    src = replace_once(src, inc_anchor, inc_new, "i16 awdl.c includes", path)

    # 2. F47 state & resolvers right after awdl_proto declaration
    st_anchor = "static struct awdl_proto_state awdl_proto;"
    st_new = (
        st_anchor
        + "\n/* " + MARKER + "_STATE: opt-in F47-03 config, 0x7006 tracker, STA-safe dwell scheduler */\n"
        + "static bool awdl_f47_checked;\n"
        + "static struct vayu_awdl_f47_cfg awdl_f47_cfg;\n"
        + "static struct vayu_awdl_f47_tx_tracker awdl_f47_tx;\n"
        + "static struct vayu_awdl_f47_dwell_sched awdl_f47_dwell;\n"
        + "static uint32_t awdl_f47_other_action_rx;\n"
        + "static bool awdl_f47_manual_chan;\n"
        + "static volatile bool awdl_f47_dwell_wait_foreign;\n"
        + "static volatile bool awdl_f47_dwell_wait_done;\n"
        + "static volatile uint16_t awdl_f47_dwell_tx_freq;\n\n"
        + "static void\n"
        + "awdl_f47_ensure_cfg(void)\n"
        + "{\n"
        + "\tif (!awdl_f47_checked) {\n"
        + "\t\tuint32_t f47 = 0, f38 = 0, f39 = 0, f41 = 0, wawdl = 0, atx = 0, achan = 0, adwell = 0;\n"
        + "\t\tbool has_wawdl, has_atx, has_achan, has_adwell;\n"
        + "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f47\", &f47, sizeof(f47));\n"
        + "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f38\", &f38, sizeof(f38));\n"
        + "\t\t(void)PE_parse_boot_argn(\"vayu_f39_net\", &f39, sizeof(f39));\n"
        + "\t\t(void)PE_parse_boot_argn(\"vayu_f41_conn\", &f41, sizeof(f41));\n"
        + "\t\thas_wawdl = PE_parse_boot_argn(\"vayu_wifi_awdl\", &wawdl, sizeof(wawdl));\n"
        + "\t\thas_atx = PE_parse_boot_argn(\"vayu_awdl_tx\", &atx, sizeof(atx));\n"
        + "\t\thas_achan = PE_parse_boot_argn(\"vayu_awdl_chan\", &achan, sizeof(achan));\n"
        + "\t\thas_adwell = PE_parse_boot_argn(\"vayu_awdl_dwell_ms\", &adwell, sizeof(adwell));\n"
        + "\t\tvayu_awdl_f47_resolve_cfg(f47, f38, f39, f41, 0U,\n"
        + "\t\t    has_wawdl, wawdl, has_atx, atx, has_achan, achan, has_adwell, adwell,\n"
        + "\t\t    &awdl_f47_cfg);\n"
        + "\t\tawdl_f47_checked = true;\n"
        + "\t}\n"
        + "}\n\n"
        + "bool\n"
        + "vayu_awdl_f47_enabled(void)\n"
        + "{\n"
        + "\tawdl_f47_ensure_cfg();\n"
        + "\treturn awdl_f47_cfg.f47_enabled;\n"
        + "}"
    )
    src = replace_once(src, st_anchor, st_new, "i16 awdl.c f47 state", path)

    # 3. Make awdl_tx_enabled() & vayu_awdl_enabled() honor vayu_airdrop_f47=1 too
    tx_en_anchor = (
        "static bool\n"
        "awdl_tx_enabled(void) /* F41_09_AWDL_TX_RESOLVE */\n"
        "{\n"
        "\tif (awdl_tx_gate < 0) {"
    )
    tx_en_new = (
        "static bool\n"
        "awdl_tx_enabled(void) /* F41_09_AWDL_TX_RESOLVE */\n"
        "{\n"
        "\tif (awdl_tx_gate < 0) {\n"
        "\t\tawdl_f47_ensure_cfg();\n"
        "\t\tif (awdl_f47_cfg.f47_enabled) {\n"
        "\t\t\tawdl_tx_gate = awdl_f47_cfg.awdl_tx_on ? 1 : 0;\n"
        "\t\t\treturn awdl_tx_gate > 0;\n"
        "\t\t}"
    )
    src = replace_once(src, tx_en_anchor, tx_en_new, "i16 awdl_tx_enabled", path)

    en_anchor = (
        "bool\n"
        "vayu_awdl_enabled(void) /* F41_09_AWDL_ENABLE_RESOLVE */\n"
        "{\n"
        "\tif (awdl.boot_checked < 0) {"
    )
    en_new = (
        "bool\n"
        "vayu_awdl_enabled(void) /* F41_09_AWDL_ENABLE_RESOLVE */\n"
        "{\n"
        "\tif (awdl.boot_checked < 0) {\n"
        "\t\tawdl_f47_ensure_cfg();\n"
        "\t\tif (awdl_f47_cfg.f47_enabled) {\n"
        "\t\t\tawdl.boot_checked = awdl_f47_cfg.awdl_on ? 1 : 0;\n"
        "\t\t\treturn awdl.boot_checked != 0;\n"
        "\t\t}"
    )
    src = replace_once(src, en_anchor, en_new, "i16 vayu_awdl_enabled", path)

    # 4. Reset F47 state in vayu_awdl_reset()
    rst_anchor = (
        "\tawdl_mgmt_tx_ok = 0;\n"
        "\tawdl_mgmt_tx_fail = 0;"
    )
    rst_new = (
        "\tawdl_mgmt_tx_ok = 0;\n"
        "\tawdl_mgmt_tx_fail = 0;\n"
        "\tawdl_f47_ensure_cfg();\n"
        "\tvayu_awdl_f47_tx_tracker_reset(&awdl_f47_tx);\n"
        "\tvayu_awdl_f47_dwell_init(&awdl_f47_dwell, awdl_f47_cfg.f47_enabled,\n"
        "\t    awdl_f47_cfg.dwell_ms, awdl_f47_cfg.chan_override);\n"
        "\tawdl_f47_other_action_rx = 0;\n"
        "\tawdl_f47_manual_chan = (awdl_f47_cfg.chan_override != 0U);\n"
        "\tawdl_f47_dwell_wait_foreign = false;\n"
        "\tawdl_f47_dwell_wait_done = false;\n"
        "\tawdl_f47_dwell_tx_freq = 0;\n"
        "\tif (awdl_f47_cfg.f47_enabled) {\n"
        "\t\tuint8_t init_ch = vayu_awdl_f47_select_social_chan(0U, awdl_f47_cfg.chan_override,\n"
        "\t\t    true, true, true);\n"
        "\t\tawdl.chan = init_ch;\n"
        "\t\tawdl.freq = vayu_awdl_f47_chan_to_freq(init_ch);\n"
        "\t}"
    )
    src = replace_once(src, rst_anchor, rst_new, "i16 vayu_awdl_reset", path)

    # 5. Dual 32/16-bit desc_id tag + inflight tracking in awdl_mgmt_tx()
    desc_anchor = "\tdesc_id = AWDL_DESC_TAG_MAGIC | (awdl.desc & 0x00ffffffU);"
    desc_new = (
        "\tdesc_id = vayu_awdl_f47_enabled() ? vayu_awdl_f47_make_awdl_desc_id(awdl.desc) :\n"
        "\t    (AWDL_DESC_TAG_MAGIC | (awdl.desc & 0x00ffffffU));"
    )
    src = replace_once(src, desc_anchor, desc_new, "i16 awdl_mgmt_tx desc_id", path)

    send_anchor = (
        "\trc = awdl.ops->wmi_send(m, (uint32_t)(p - m), 250);\n"
        "\tif (rc != 0) {\n"
        "\t\tawdl.mgmt_tx_err++;\n"
        "\t}"
    )
    send_new = (
        "\tif (vayu_awdl_f47_enabled()) {\n"
        "\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\tvayu_awdl_f47_tx_tracker_submit(&awdl_f47_tx, desc_id);\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t}\n"
        "\trc = awdl.ops->wmi_send(m, (uint32_t)(p - m), 250);\n"
        "\tif (rc != 0) {\n"
        "\t\tawdl.mgmt_tx_err++;\n"
        "\t}"
    )
    src = replace_once(src, send_anchor, send_new, "i16 awdl_mgmt_tx submit", path)

    # 6. Add vayu_awdl_mgmt_tx_compl(), vayu_awdl_rx_action(), vayu_awdl_scan_event() + fix vayu_awdl_wmi_rx()
    wmi_rx_anchor = (
        "int\n"
        "vayu_awdl_wmi_rx(uint32_t event_id, const uint8_t *p, uint32_t len)\n"
        "{\n"
        "\tconst uint8_t *hdr = NULL, *f = NULL;\n"
        "\tuint32_t o, l, tag, hlen = 0, flen = 0;\n"
        "\tint16_t rssi = -60;\n"
        "\n"
        "\tif (!awdl.on || p == NULL || len < 8) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (event_id == AWDL_EV_MGMT_TX_COMPL && awdl_tx_enabled()) {\n"
        "\t\t/* WMI_TLV_MGMT_TX_COMPLETION_EVENTID: TLV header (4B) + desc_id(0), pdev(4), status(8) */\n"
        "\t\tuint32_t tlen = awdl_rd16(p);\n"
        "\t\tif (len >= 16 && tlen >= 12) {\n"
        "\t\t\tuint32_t desc_id = awdl_rd32(p + 4);\n"
        "\t\t\tuint32_t status = awdl_rd32(p + 12);\n"
        "\t\t\tif ((desc_id & AWDL_DESC_TAG_MASK) == AWDL_DESC_TAG_MAGIC) {\n"
        "\t\t\t\tif (status == 0) awdl_mgmt_tx_ok++;\n"
        "\t\t\t\telse awdl_mgmt_tx_fail++;\n"
        "\t\t\t\treturn 1;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (event_id != AWDL_EV_MGMT_RX) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tfor (o = 0; o + 4 <= len; o += 4 + l) {\n"
        "\t\tl = awdl_rd16(p + o);\n"
        "\t\ttag = awdl_rd16(p + o + 2);\n"
        "\t\tif (o + 4 + l > len) break;\n"
        "\t\tif (tag == AWDL_TAG_MGMT_RX_HDR && hdr == NULL) {\n"
        "\t\t\thdr = p + o + 4;\n"
        "\t\t\thlen = l;\n"
        "\t\t} else if (tag == AWDL_TAG_ARRAY_BYTE && f == NULL) {\n"
        "\t\t\tf = p + o + 4;\n"
        "\t\t\tflen = l;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (f == NULL || flen < 40) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (hdr != NULL && hlen >= 16) {\n"
        "\t\t/* WMI_TLV_MGMT_RX_HDR: channel, snr (offset 4) */\n"
        "\t\trssi = (int16_t)((int32_t)awdl_rd32(hdr + 4) - 95);\n"
        "\t}\n"
        "\treturn awdl_parse_action_frame(f, flen, rssi) ? 1 : 0;\n"
        "}"
    )
    wmi_rx_new = (
        "int\n"
        "vayu_awdl_mgmt_tx_compl(uint32_t desc_id, uint32_t status)\n"
        "{\n"
        "\tbool matched;\n"
        "\n"
        "\tif (!awdl.on || !vayu_awdl_f47_enabled()) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\tmatched = vayu_awdl_f47_tx_tracker_complete(&awdl_f47_tx, desc_id, status, 0U);\n"
        "\tif (matched) {\n"
        "\t\tawdl_mgmt_tx_ok = awdl_f47_tx.tx_ok;\n"
        "\t\tawdl_mgmt_tx_fail = awdl_f47_tx.tx_fail;\n"
        "\t}\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\treturn matched ? 1 : 0;\n"
        "}\n\n"
        "int\n"
        "vayu_awdl_rx_action(const uint8_t *f, uint32_t flen, int16_t rssi, uint8_t rx_chan)\n"
        "{\n"
        "\tenum vayu_awdl_f47_rx_kind kind;\n"
        "\tuint8_t subtype = 0;\n"
        "\n"
        "\tif (!awdl.on || f == NULL || flen < 25U) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tkind = vayu_awdl_f47_classify_action(f, flen, &subtype);\n"
        "\tif (kind == VAYU_AWDL_F47_RX_AWDL_AF) {\n"
        "\t\t(void)rx_chan;\n"
        "\t\treturn awdl_parse_action_frame(f, flen, rssi) ? 1 : 0;\n"
        "\t}\n"
        "\tif (kind == VAYU_AWDL_F47_RX_OTHER_ACTION) {\n"
        "\t\tawdl_f47_other_action_rx++;\n"
        "\t}\n"
        "\treturn 0;\n"
        "}\n\n"
        "int\n"
        "vayu_awdl_scan_event(uint32_t ev, uint32_t reason, uint32_t freq, uint32_t scan_id)\n"
        "{\n"
        "\tbool handled;\n"
        "\tuint16_t tx_freq = 0U;\n"
        "\tuint64_t now;\n"
        "\n"
        "\tif (!awdl.on || !vayu_awdl_f47_enabled()) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tnow = awdl_now_ms();\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\thandled = vayu_awdl_f47_dwell_on_scan_event(&awdl_f47_dwell,\n"
        "\t    ev, reason, freq, scan_id, now, &tx_freq);\n"
        "\tif (handled) {\n"
        "\t\tif (tx_freq != 0U) {\n"
        "\t\t\tawdl_f47_dwell_tx_freq = tx_freq;\n"
        "\t\t\tawdl_f47_dwell_wait_foreign = true;\n"
        "\t\t}\n"
        "\t\tif (!awdl_f47_dwell.in_flight) {\n"
        "\t\t\tawdl_f47_dwell_wait_done = true;\n"
        "\t\t}\n"
        "\t}\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\treturn handled ? 1 : 0;\n"
        "}\n\n"
        "int\n"
        "vayu_awdl_wmi_rx(uint32_t event_id, const uint8_t *p, uint32_t len)\n"
        "{\n"
        "\tconst uint8_t *hdr = NULL, *f = NULL;\n"
        "\tuint32_t o, l, tag, hlen = 0, flen = 0;\n"
        "\tint16_t rssi = -60;\n"
        "\n"
        "\tif (!awdl.on || p == NULL || len < 8) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (event_id == AWDL_EV_MGMT_TX_COMPL && awdl_tx_enabled()) {\n"
        "\t\tif (vayu_awdl_f47_enabled()) {\n"
        "\t\t\tstruct vayu_awdl_f47_tx_compl tc;\n"
        "\t\t\tif (vayu_awdl_f47_parse_mgmt_tx_compl(p, len, &tc)) {\n"
        "\t\t\t\treturn vayu_awdl_mgmt_tx_compl(tc.desc_id, tc.status);\n"
        "\t\t\t}\n"
        "\t\t\treturn 0;\n"
        "\t\t}\n"
        "\t\t/* legacy pre-f47 path */\n"
        "\t\tuint32_t tlen = awdl_rd16(p);\n"
        "\t\tif (len >= 16 && tlen >= 12) {\n"
        "\t\t\tuint32_t desc_id = awdl_rd32(p + 4);\n"
        "\t\t\tuint32_t status = awdl_rd32(p + 12);\n"
        "\t\t\tif ((desc_id & AWDL_DESC_TAG_MASK) == AWDL_DESC_TAG_MAGIC) {\n"
        "\t\t\t\tif (status == 0) awdl_mgmt_tx_ok++;\n"
        "\t\t\t\telse awdl_mgmt_tx_fail++;\n"
        "\t\t\t\treturn 1;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (event_id != AWDL_EV_MGMT_RX) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (vayu_awdl_f47_enabled()) {\n"
        "\t\tstruct vayu_awdl_f47_mgmt_rx mrx;\n"
        "\t\tif (!vayu_awdl_f47_parse_mgmt_rx(p, len, &mrx)) {\n"
        "\t\t\treturn 0;\n"
        "\t\t}\n"
        "\t\treturn vayu_awdl_rx_action(mrx.frame, mrx.frame_len, mrx.rssi, (uint8_t)mrx.chan);\n"
        "\t}\n"
        "\tfor (o = 0; o + 4 <= len; o += 4 + l) {\n"
        "\t\tl = awdl_rd16(p + o);\n"
        "\t\ttag = awdl_rd16(p + o + 2);\n"
        "\t\tif (o + 4 + l > len) break;\n"
        "\t\tif (tag == AWDL_TAG_MGMT_RX_HDR && hdr == NULL) {\n"
        "\t\t\thdr = p + o + 4;\n"
        "\t\t\thlen = l;\n"
        "\t\t} else if (tag == AWDL_TAG_ARRAY_BYTE && f == NULL) {\n"
        "\t\t\tf = p + o + 4;\n"
        "\t\t\tflen = l;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (f == NULL || flen < 40) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (hdr != NULL && hlen >= 16) {\n"
        "\t\t/* WMI_TLV_MGMT_RX_HDR: channel, snr (offset 4) */\n"
        "\t\trssi = (int16_t)((int32_t)awdl_rd32(hdr + 4) - 95);\n"
        "\t}\n"
        "\treturn awdl_parse_action_frame(f, flen, rssi) ? 1 : 0;\n"
        "}"
    )
    src = replace_once(src, wmi_rx_anchor, wmi_rx_new, "i16 vayu_awdl_wmi_rx", path)

    # 7. Update vayu_awdl_poll() with 5 GHz social channel matching & STA-safe off-channel dwell
    poll_anchor = (
        "\tnow = awdl_now_ms();\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\tawdl_run_election_locked(now);\n"
        "\tif (awdl.last_psf_ms != 0 && now - awdl.last_psf_ms < AWDL_PSF_PERIOD_MS) {\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tawdl.last_psf_ms = now;\n"
        "\tawdl.tick_count++;\n"
        "\tsubtype = (awdl.is_master && (awdl.tick_count % AWDL_MIF_EVERY) == 0) ?\n"
        "\t    AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
        "\tfreq = awdl.freq;\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\n"
        "\tif (!awdl_tx_enabled()) return;\n"
        "\t/* When en0 STA is already on the same social channel, chanfreq=0 avoids off-channel dwell. */\n"
        "\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
        "\tif (flen != 0 && awdl_mgmt_tx(frame, flen, freq) == 0) {\n"
        "\t\tif (subtype == AWDL_SUBTYPE_MIF) awdl.mif_tx++;\n"
        "\t\telse awdl.psf_tx++;\n"
        "\t}"
    )
    poll_new = (
        "\tnow = awdl_now_ms();\n"
        "\tif (vayu_awdl_f47_enabled()) {\n"
        "\t\tuint8_t sta_ch = vayu_sta_current_chan();\n"
        "\t\tbool allow_149 = vayu_scan_freq_allowed(VAYU_AWDL_F47_FREQ_149);\n"
        "\t\tbool allow_44 = vayu_scan_freq_allowed(VAYU_AWDL_F47_FREQ_44);\n"
        "\t\tuint8_t want_ch, cur_ch;\n"
        "\t\tuint16_t tx_freq;\n"
        "\t\tuint16_t dwell_freqs[VAYU_AWDL_F47_DWELL_MAX_CHANS];\n"
        "\t\tuint32_t dwell_n = 0U;\n"
        "\t\tbool do_dwell = false;\n"
        "\t\tuint32_t dwell_ms = 0U;\n"
        "\n"
        "\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\tawdl_run_election_locked(now);\n"
        "\t\twant_ch = vayu_awdl_f47_select_social_chan(sta_ch,\n"
        "\t\t    awdl_f47_manual_chan ? awdl.chan : awdl_f47_cfg.chan_override,\n"
        "\t\t    allow_149, allow_44, true);\n"
        "\t\tif (awdl.chan != want_ch) {\n"
        "\t\t\tawdl.chan = want_ch;\n"
        "\t\t\tawdl.freq = vayu_awdl_f47_chan_to_freq(want_ch);\n"
        "\t\t\tif (awdl.log != NULL) {\n"
        "\t\t\t\tawdl.log(\"vayu-wifi: awdl: f47 social channel -> ch %u (%u MHz, opclass %#06x, sta ch %u)\\n\",\n"
        "\t\t\t\t    awdl.chan, awdl.freq, vayu_awdl_f47_chan_to_opclass(awdl.chan), sta_ch);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tcur_ch = awdl.chan;\n"
        "\t\ttx_freq = vayu_awdl_f47_mgmt_tx_freq(sta_ch, cur_ch,\n"
        "\t\t    awdl_f47_dwell.foreign_active, awdl_f47_dwell.foreign_freq, true);\n"
        "\t\tif (tx_freq == VAYU_AWDL_F47_TX_DEFER && ops != NULL && ops->wmi_send != NULL &&\n"
        "\t\t    ops->wait != NULL && awdl_tx_enabled()) {\n"
        "\t\t\tdo_dwell = vayu_awdl_f47_dwell_should_start(&awdl_f47_dwell, now, sta_ch,\n"
        "\t\t\t    vayu_sta_is_joining(), vayu_scan_in_progress(), vayu_ap_is_up(),\n"
        "\t\t\t    (awdl_out_save_arg > 0 && vayu_cpufreq_display_is_off()),\n"
        "\t\t\t    vayu_scan_sta_tx_consec_fail_count(), cur_ch, allow_149, allow_44,\n"
        "\t\t\t    dwell_freqs, &dwell_n);\n"
        "\t\t\tdwell_ms = awdl_f47_dwell.dwell_ms;\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\n"
        "\t\tif (do_dwell && dwell_n != 0U) {\n"
        "\t\t\tuint8_t scmd[256];\n"
        "\t\t\tuint32_t slen = vayu_awdl_f47_build_dwell_scan_cmd(scmd, sizeof(scmd),\n"
        "\t\t\t    0U, dwell_freqs, dwell_n, dwell_ms);\n"
        "\t\t\tawdl_f47_dwell_wait_foreign = false;\n"
        "\t\t\tawdl_f47_dwell_wait_done = false;\n"
        "\t\t\tawdl_f47_dwell_tx_freq = 0U;\n"
        "\t\t\tif (slen != 0U && ops->wmi_send(scmd, slen, 250) == 0) {\n"
        "\t\t\t\t/* Wait briefly for FOREIGN_CHANNEL, transmit on-channel, finish passive dwell */\n"
        "\t\t\t\tuint32_t step = 0U;\n"
        "\t\t\t\tuint32_t budget = dwell_ms * dwell_n + 80U;\n"
        "\t\t\t\twhile (step < budget && !awdl_f47_dwell_wait_foreign && !awdl_f47_dwell_wait_done) {\n"
        "\t\t\t\t\tif (ops->wait(NULL, 5) < 0) break;\n"
        "\t\t\t\t\tstep += 5U;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (awdl_f47_dwell_wait_foreign && awdl_f47_dwell_tx_freq != 0U) {\n"
        "\t\t\t\t\tuint16_t ftx = awdl_f47_dwell_tx_freq;\n"
        "\t\t\t\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\t\t\t\tawdl.last_psf_ms = awdl_now_ms();\n"
        "\t\t\t\t\tawdl.tick_count++;\n"
        "\t\t\t\t\tsubtype = (awdl.is_master && (awdl.tick_count % AWDL_MIF_EVERY) == 0) ?\n"
        "\t\t\t\t\t    AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
        "\t\t\t\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\t\t\t\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
        "\t\t\t\t\tif (flen != 0 && awdl_mgmt_tx(frame, flen, ftx) == 0) {\n"
        "\t\t\t\t\t\tif (subtype == AWDL_SUBTYPE_MIF) awdl.mif_tx++;\n"
        "\t\t\t\t\t\telse awdl.psf_tx++;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t\twhile (step < budget && !awdl_f47_dwell_wait_done) {\n"
        "\t\t\t\t\tif (ops->wait(NULL, 5) < 0) break;\n"
        "\t\t\t\t\tstep += 5U;\n"
        "\t\t\t\t}\n"
        "\t\t\t} else {\n"
        "\t\t\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\t\t\tvayu_awdl_f47_dwell_abort_send_fail(&awdl_f47_dwell, awdl_now_ms());\n"
        "\t\t\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\t\t}\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t\tif (tx_freq == VAYU_AWDL_F47_TX_DEFER) {\n"
        "\t\t\treturn; /* avoid guaranteed off-channel status=1 DISCARD */\n"
        "\t\t}\n"
        "\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\tif (awdl.last_psf_ms != 0 && now - awdl.last_psf_ms < AWDL_PSF_PERIOD_MS) {\n"
        "\t\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t\tawdl.last_psf_ms = now;\n"
        "\t\tawdl.tick_count++;\n"
        "\t\tsubtype = (awdl.is_master && (awdl.tick_count % AWDL_MIF_EVERY) == 0) ?\n"
        "\t\t    AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\tif (!awdl_tx_enabled()) return;\n"
        "\t\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
        "\t\tif (flen != 0 && awdl_mgmt_tx(frame, flen, tx_freq) == 0) {\n"
        "\t\t\tif (subtype == AWDL_SUBTYPE_MIF) awdl.mif_tx++;\n"
        "\t\t\telse awdl.psf_tx++;\n"
        "\t\t}\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\tawdl_run_election_locked(now);\n"
        "\tif (awdl.last_psf_ms != 0 && now - awdl.last_psf_ms < AWDL_PSF_PERIOD_MS) {\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tawdl.last_psf_ms = now;\n"
        "\tawdl.tick_count++;\n"
        "\tsubtype = (awdl.is_master && (awdl.tick_count % AWDL_MIF_EVERY) == 0) ?\n"
        "\t    AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
        "\tfreq = awdl.freq;\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\n"
        "\tif (!awdl_tx_enabled()) return;\n"
        "\t/* When en0 STA is already on the same social channel, chanfreq=0 avoids off-channel dwell. */\n"
        "\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
        "\tif (flen != 0 && awdl_mgmt_tx(frame, flen, freq) == 0) {\n"
        "\t\tif (subtype == AWDL_SUBTYPE_MIF) awdl.mif_tx++;\n"
        "\t\telse awdl.psf_tx++;\n"
        "\t}"
    )
    src = replace_once(src, poll_anchor, poll_new, "i16 vayu_awdl_poll", path)

    # 8. Mark manual channel override in vayu_awdl_set_channel()
    setch_anchor = (
        "\tawdl.chan = ch;\n"
        "\tawdl.freq = awdl_chan_to_freq(ch);"
    )
    setch_new = (
        "\tawdl.chan = ch;\n"
        "\tawdl.freq = awdl_chan_to_freq(ch);\n"
        "\tawdl_f47_manual_chan = true;\n"
        "\tawdl_f47_dwell.pinned_chan = ch;"
    )
    src = replace_once(src, setch_anchor, setch_new, "i16 vayu_awdl_set_channel", path)

    # 9. Extend kern.awdl_ctl diagnostic output under f47=1 (legacy string preserved when f47=0)
    ctl_anchor = (
        "\tchar buf[192];\n"
        "\tstruct vayu_awdl_status st;\n"
        "\tint err;\n"
        "\n"
        "\t(void)oidp; (void)arg1; (void)arg2;\n"
        "\tif (req->newptr == USER_ADDR_NULL) {\n"
        "\t\tvayu_awdl_get_status(&st);\n"
        "\t\tsnprintf(buf, sizeof(buf),\n"
        "\t\t    \"on=%u up=%u txen=%u v6=%u ch=%u role=%s peers=%u psf=%u mif=%u tx_ok=%u tx_fail=%u af_rx=%u tx=%u rx=%u drop=%u mac=..%02x:%02x\",\n"
        "\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, awdl_tx_enabled() ? 1 : 0, awdl_ipv6_ready ? 1 : 0,\n"
        "\t\t    st.chan, st.is_master ? \"master\" : \"slave\",\n"
        "\t\t    st.peer_count, st.psf_tx, st.mif_tx, awdl_mgmt_tx_ok, awdl_mgmt_tx_fail, st.af_rx,\n"
        "\t\t    st.data_tx, st.data_rx, st.data_drop, st.mac[4], st.mac[5]);\n"
        "\t\treturn SYSCTL_OUT(req, buf, strlen(buf) + 1);\n"
        "\t}"
    )
    ctl_new = (
        "\tchar buf[288];\n"
        "\tstruct vayu_awdl_status st;\n"
        "\tint err;\n"
        "\n"
        "\t(void)oidp; (void)arg1; (void)arg2;\n"
        "\tif (req->newptr == USER_ADDR_NULL) {\n"
        "\t\tvayu_awdl_get_status(&st);\n"
        "\t\tif (vayu_awdl_f47_enabled()) {\n"
        "\t\t\tuint32_t last_st, d_ok, d_req, oc_tx, act_rx;\n"
        "\t\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\t\tlast_st = awdl_f47_tx.last_tx_status;\n"
        "\t\t\td_ok = awdl_f47_dwell.dwells_ok;\n"
        "\t\t\td_req = awdl_f47_dwell.dwells_req;\n"
        "\t\t\toc_tx = awdl_f47_dwell.offchan_tx_triggers;\n"
        "\t\t\tact_rx = awdl_f47_other_action_rx;\n"
        "\t\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\t\tsnprintf(buf, sizeof(buf),\n"
        "\t\t\t    \"on=%u up=%u txen=%u v6=%u f47=1 ch=%u freq=%u opc=%#06x role=%s peers=%u psf=%u mif=%u tx_ok=%u tx_fail=%u last_st=%u dwell=%u/%u oc_tx=%u af_rx=%u act_rx=%u tx=%u rx=%u drop=%u mac=..%02x:%02x\",\n"
        "\t\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, awdl_tx_enabled() ? 1 : 0, awdl_ipv6_ready ? 1 : 0,\n"
        "\t\t\t    st.chan, st.freq, vayu_awdl_f47_chan_to_opclass(st.chan),\n"
        "\t\t\t    st.is_master ? \"master\" : \"slave\",\n"
        "\t\t\t    st.peer_count, st.psf_tx, st.mif_tx, awdl_mgmt_tx_ok, awdl_mgmt_tx_fail,\n"
        "\t\t\t    last_st, d_ok, d_req, oc_tx, st.af_rx, act_rx,\n"
        "\t\t\t    st.data_tx, st.data_rx, st.data_drop, st.mac[4], st.mac[5]);\n"
        "\t\t} else {\n"
        "\t\t\tsnprintf(buf, sizeof(buf),\n"
        "\t\t\t    \"on=%u up=%u txen=%u v6=%u ch=%u role=%s peers=%u psf=%u mif=%u tx_ok=%u tx_fail=%u af_rx=%u tx=%u rx=%u drop=%u mac=..%02x:%02x\",\n"
        "\t\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, awdl_tx_enabled() ? 1 : 0, awdl_ipv6_ready ? 1 : 0,\n"
        "\t\t\t    st.chan, st.is_master ? \"master\" : \"slave\",\n"
        "\t\t\t    st.peer_count, st.psf_tx, st.mif_tx, awdl_mgmt_tx_ok, awdl_mgmt_tx_fail, st.af_rx,\n"
        "\t\t\t    st.data_tx, st.data_rx, st.data_drop, st.mac[4], st.mac[5]);\n"
        "\t\t}\n"
        "\t\treturn SYSCTL_OUT(req, buf, strlen(buf) + 1);\n"
        "\t}"
    )
    src = replace_once(src, ctl_anchor, ctl_new, "i16 awdl_ctl_sysctl", path)

    write_if_changed(path, src, dry_run, stats)


def patch_awdl_c_parity(tree: str, target: str, dry_run: bool, stats: dict) -> None:
    """Full AWDL parity + F47-03 port for vayu-shared (i27) and mac-f12 (mac13)."""
    path = os.path.join(tree, "bsd/dev/vayu_wifi_awdl.c")
    src = open(path, "r", encoding="utf-8").read()
    if f"{MARKER}_AWDL_C" in src:
        write_if_changed(path, src, dry_run, stats)
        return

    # 1. Includes: netinet6/in6_var.h, in6_ifattach.h, awdl_proto.h, f47_logic.h, ap.h, sta.h
    inc_anchor = "#include <sys/vayu_wifi_awdl.h>"
    inc_new = (
        "#include <netinet6/in6_var.h>\n"
        "#include <netinet6/in6_ifattach.h>\n"
        + inc_anchor + "\n"
        "#include <sys/vayu_wifi_awdl_proto.h>\n"
        "#include <sys/vayu_awdl_f47_logic.h> /* " + MARKER + "_AWDL_C */\n"
        "#include <sys/vayu_wifi_ap.h>\n"
        "#include <sys/vayu_wifi_sta.h>"
    )
    src = replace_once(src, inc_anchor, inc_new, f"{target} awdl.c includes", path)

    # 2. Constants: add 0x7006, desc_id tags, fix AWDL_MGMT_FRAME_MAX 384 -> 64 (WCN3990 limit)
    const_anchor = (
        "#define AWDL_EV_MGMT_RX         0x7001U\n"
        "#define AWDL_CMD_MGMT_TX_SEND   0x7008U\n"
        "#define AWDL_TAG_ARRAY_BYTE     0x11U\n"
        "#define AWDL_TAG_MGMT_RX_HDR    0x2cU\n"
        "#define AWDL_TAG_MGMT_TX        0x1a6U\n"
        "\n"
        "#define AWDL_MGMT_SLOTS         8U\n"
        "#define AWDL_MGMT_SLOT_SZ       512U\n"
        "#define AWDL_MGMT_FRAME_MAX     384U"
    )
    const_new = (
        "#define AWDL_EV_MGMT_RX         0x7001U\n"
        "#define AWDL_EV_MGMT_TX_COMPL   0x7006U\n"
        "#define AWDL_CMD_MGMT_TX_SEND   0x7008U\n"
        "#define AWDL_TAG_ARRAY_BYTE     0x11U\n"
        "#define AWDL_TAG_MGMT_RX_HDR    0x2cU\n"
        "#define AWDL_TAG_MGMT_TX        0x1a6U\n"
        "#define AWDL_DESC_TAG_MASK      0xff000000U\n"
        "#define AWDL_DESC_TAG_MAGIC     0x5a000000U\n"
        "\n"
        "#define AWDL_MGMT_SLOTS         8U\n"
        "#define AWDL_MGMT_SLOT_SZ       512U\n"
        "#define AWDL_MGMT_FRAME_MAX     64U     /* WMI_TLV_MGMT_TX_FRAME_MAX_LEN on WCN3990 */"
    )
    src = replace_once(src, const_anchor, const_new, f"{target} awdl.c constants", path)

    # 3. Locks, static TX/RX staging buffers, awdl_tx_enabled(), F47 state
    lock_anchor = (
        "static LCK_GRP_DECLARE(awdl_mgmt_lck_grp, \"vayu-wifi-awdl-mgmt\");\n"
        "static LCK_MTX_DECLARE(awdl_mgmt_lock, &awdl_mgmt_lck_grp);"
    )
    if target == "mac13":
        cfg_parse = (
            "\t\tuint32_t f47 = 0, f38 = 0, f39 = 0, f41 = 0, macad = 0, wawdl = 0, atx = 0, achan = 0, adwell = 0;\n"
            "\t\tbool has_wawdl, has_atx, has_achan, has_adwell;\n"
            "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f47\", &f47, sizeof(f47));\n"
            "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f38\", &f38, sizeof(f38));\n"
            "\t\t(void)PE_parse_boot_argn(\"vayu_f39_net\", &f39, sizeof(f39));\n"
            "\t\t(void)PE_parse_boot_argn(\"vayu_f41_conn\", &f41, sizeof(f41));\n"
            "\t\t(void)PE_parse_boot_argn(\"vayu_mac_airdrop\", &macad, sizeof(macad));\n"
            "\t\thas_wawdl = PE_parse_boot_argn(\"vayu_wifi_awdl\", &wawdl, sizeof(wawdl));\n"
            "\t\thas_atx = PE_parse_boot_argn(\"vayu_awdl_tx\", &atx, sizeof(atx));\n"
            "\t\thas_achan = PE_parse_boot_argn(\"vayu_awdl_chan\", &achan, sizeof(achan));\n"
            "\t\thas_adwell = PE_parse_boot_argn(\"vayu_awdl_dwell_ms\", &adwell, sizeof(adwell));\n"
            "\t\tvayu_awdl_f47_resolve_cfg(f47, f38, f39, f41, macad,\n"
            "\t\t    has_wawdl, wawdl, has_atx, atx, has_achan, achan, has_adwell, adwell,\n"
            "\t\t    &awdl_f47_cfg);"
        )
    else:
        cfg_parse = (
            "\t\tuint32_t f47 = 0, f38 = 0, f39 = 0, f41 = 0, wawdl = 0, atx = 0, achan = 0, adwell = 0;\n"
            "\t\tbool has_wawdl, has_atx, has_achan, has_adwell;\n"
            "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f47\", &f47, sizeof(f47));\n"
            "\t\t(void)PE_parse_boot_argn(\"vayu_airdrop_f38\", &f38, sizeof(f38));\n"
            "\t\t(void)PE_parse_boot_argn(\"vayu_f39_net\", &f39, sizeof(f39));\n"
            "\t\t(void)PE_parse_boot_argn(\"vayu_f41_conn\", &f41, sizeof(f41));\n"
            "\t\thas_wawdl = PE_parse_boot_argn(\"vayu_wifi_awdl\", &wawdl, sizeof(wawdl));\n"
            "\t\thas_atx = PE_parse_boot_argn(\"vayu_awdl_tx\", &atx, sizeof(atx));\n"
            "\t\thas_achan = PE_parse_boot_argn(\"vayu_awdl_chan\", &achan, sizeof(achan));\n"
            "\t\thas_adwell = PE_parse_boot_argn(\"vayu_awdl_dwell_ms\", &adwell, sizeof(adwell));\n"
            "\t\tvayu_awdl_f47_resolve_cfg(f47, f38, f39, f41, 0U,\n"
            "\t\t    has_wawdl, wawdl, has_atx, atx, has_achan, achan, has_adwell, adwell,\n"
            "\t\t    &awdl_f47_cfg);"
        )

    lock_new = (
        lock_anchor + "\n"
        "static LCK_GRP_DECLARE(awdl_tx_lck_grp, \"vayu-wifi-awdl-tx\");\n"
        "static LCK_MTX_DECLARE(awdl_tx_lock, &awdl_tx_lck_grp);\n"
        "static uint8_t awdl_eth_tx_buf[VAYU_AWDL_MTU + ETHER_HDR_LEN + 16];\n"
        "static uint8_t awdl_80211_tx_buf[40 + VAYU_AWDL_MTU + 16];\n"
        "static int32_t awdl_tx_gate = -1;\n"
        "static bool awdl_ipv6_ready;\n"
        "static uint32_t awdl_mgmt_tx_ok;\n"
        "static uint32_t awdl_mgmt_tx_fail;\n"
        "static struct awdl_proto_state awdl_proto;\n"
        "static bool awdl_f47_checked;\n"
        "static struct vayu_awdl_f47_cfg awdl_f47_cfg;\n"
        "static struct vayu_awdl_f47_tx_tracker awdl_f47_tx;\n"
        "static struct vayu_awdl_f47_dwell_sched awdl_f47_dwell;\n"
        "static uint32_t awdl_f47_other_action_rx;\n"
        "static bool awdl_f47_manual_chan;\n"
        "static volatile bool awdl_f47_dwell_wait_foreign;\n"
        "static volatile bool awdl_f47_dwell_wait_done;\n"
        "static volatile uint16_t awdl_f47_dwell_tx_freq;\n\n"
        "static void\n"
        "awdl_f47_ensure_cfg(void)\n"
        "{\n"
        "\tif (!awdl_f47_checked) {\n"
        + cfg_parse + "\n"
        "\t\tawdl_f47_checked = true;\n"
        "\t}\n"
        "}\n\n"
        "bool\n"
        "vayu_awdl_f47_enabled(void)\n"
        "{\n"
        "\tawdl_f47_ensure_cfg();\n"
        "\treturn awdl_f47_cfg.f47_enabled;\n"
        "}\n\n"
        "static bool\n"
        "awdl_tx_enabled(void)\n"
        "{\n"
        "\tif (awdl_tx_gate < 0) {\n"
        "\t\tawdl_f47_ensure_cfg();\n"
        "\t\tawdl_tx_gate = awdl_f47_cfg.awdl_tx_on ? 1 : 0;\n"
        "\t}\n"
        "\treturn awdl_tx_gate > 0;\n"
        "}"
    )
    src = replace_once(src, lock_anchor, lock_new, f"{target} awdl.c state/tx_gate", path)

    # 4. vayu_awdl_enabled() honors vayu_airdrop_f47=1
    if target == "i27":
        en_anchor = (
            "bool\n"
            "vayu_awdl_enabled(void) /* F41_09_I27_AWDL_UMBRELLA */\n"
            "{\n"
            "\tif (awdl.boot_checked < 0) {"
        )
        en_new = (
            "bool\n"
            "vayu_awdl_enabled(void) /* F41_09_I27_AWDL_UMBRELLA */\n"
            "{\n"
            "\tif (awdl.boot_checked < 0) {\n"
            "\t\tawdl_f47_ensure_cfg();\n"
            "\t\tif (awdl_f47_cfg.f47_enabled) {\n"
            "\t\t\tawdl.boot_checked = awdl_f47_cfg.awdl_on ? 1 : 0;\n"
            "\t\t\treturn awdl.boot_checked != 0;\n"
            "\t\t}"
        )
    else:
        en_anchor = (
            "bool\n"
            "vayu_awdl_enabled(void)\n"
            "{\n"
            "\tif (awdl.boot_checked < 0) { /* F41_08_MAC13_AWDL_AIRDROP: align with vayu_bt.c */"
        )
        en_new = (
            "bool\n"
            "vayu_awdl_enabled(void)\n"
            "{\n"
            "\tif (awdl.boot_checked < 0) { /* F41_08_MAC13_AWDL_AIRDROP: align with vayu_bt.c */\n"
            "\t\tawdl_f47_ensure_cfg();\n"
            "\t\tif (awdl_f47_cfg.f47_enabled) {\n"
            "\t\t\tuint32_t ad_hb = 0;\n"
            "\t\t\t(void)PE_parse_boot_argn(\"vayu_mac_airdrop\", &ad_hb, sizeof(ad_hb));\n"
            "\t\t\tawdl.airdrop_hb_enabled = (ad_hb != 0 && awdl_f47_cfg.awdl_on);\n"
            "\t\t\tawdl.boot_checked = awdl_f47_cfg.awdl_on ? 1 : 0;\n"
            "\t\t\treturn awdl.boot_checked != 0;\n"
            "\t\t}"
        )
    src = replace_once(src, en_anchor, en_new, f"{target} vayu_awdl_enabled", path)

    # 5. vayu_awdl_reset()
    rst_anchor = "\tmemset(awdl.peers, 0, sizeof(awdl.peers));"
    rst_new = (
        "\tmemset(awdl.peers, 0, sizeof(awdl.peers));\n"
        "\tmemset(&awdl_proto, 0, sizeof(awdl_proto));\n"
        "\tawdl_mgmt_tx_ok = 0;\n"
        "\tawdl_mgmt_tx_fail = 0;\n"
        "\tawdl_f47_ensure_cfg();\n"
        "\tvayu_awdl_f47_tx_tracker_reset(&awdl_f47_tx);\n"
        "\tvayu_awdl_f47_dwell_init(&awdl_f47_dwell, awdl_f47_cfg.f47_enabled,\n"
        "\t    awdl_f47_cfg.dwell_ms, awdl_f47_cfg.chan_override);\n"
        "\tawdl_f47_other_action_rx = 0;\n"
        "\tawdl_f47_manual_chan = (awdl_f47_cfg.chan_override != 0U);\n"
        "\tawdl_f47_dwell_wait_foreign = false;\n"
        "\tawdl_f47_dwell_wait_done = false;\n"
        "\tawdl_f47_dwell_tx_freq = 0;\n"
        "\tif (awdl_f47_cfg.f47_enabled) {\n"
        "\t\tuint8_t init_ch = vayu_awdl_f47_select_social_chan(0U, awdl_f47_cfg.chan_override,\n"
        "\t\t    true, true, true);\n"
        "\t\tawdl.chan = init_ch;\n"
        "\t\tawdl.freq = vayu_awdl_f47_chan_to_freq(init_ch);\n"
        "\t}"
    )
    src = replace_once(src, rst_anchor, rst_new, f"{target} vayu_awdl_reset", path)

    # 6. awdl_mgmt_tx() 64B preview + dual 32/16-bit desc_id + inflight submit
    tx_anchor = (
        "\tbuf_len = ((len < AWDL_MGMT_FRAME_MAX ? len : AWDL_MGMT_FRAME_MAX) + 3U) & ~3U;\n"
        "\tawdl.desc++;\n"
        "\tslot = awdl.desc % AWDL_MGMT_SLOTS;\n"
        "\td = (volatile uint8_t *)(awdl.mgmt_va + slot * AWDL_MGMT_SLOT_SZ);\n"
        "\tfor (i = 0; i < AWDL_MGMT_SLOT_SZ; i++) {\n"
        "\t\td[i] = 0;\n"
        "\t}\n"
        "\tfor (i = 0; i < len; i++) {\n"
        "\t\td[i] = f[i];\n"
        "\t}\n"
        "\t__asm__ volatile(\"dsb sy\" ::: \"memory\");\n"
        "\tpa = awdl.mgmt_pa + slot * AWDL_MGMT_SLOT_SZ;\n"
        "\n"
        "\tp = m;\n"
        "\tp = awdl_put32(p, AWDL_CMD_MGMT_TX_SEND);\n"
        "\tp = awdl_put32(p, (AWDL_TAG_MGMT_TX << 16) | 28U);\n"
        "\tp = awdl_put32(p, 0U);                  /* vdev 0 (shared radio STA vdev) */\n"
        "\tp = awdl_put32(p, awdl.desc);           /* desc_id */\n"
        "\tp = awdl_put32(p, chanfreq);            /* social channel frequency (MHz) or 0 */\n"
        "\tp = awdl_put32(p, (uint32_t)pa);\n"
        "\tp = awdl_put32(p, (uint32_t)(pa >> 32));\n"
        "\tp = awdl_put32(p, len);\n"
        "\tp = awdl_put32(p, len < AWDL_MGMT_FRAME_MAX ? len : AWDL_MGMT_FRAME_MAX);\n"
        "\tp = awdl_put32(p, (AWDL_TAG_ARRAY_BYTE << 16) | buf_len);\n"
        "\tmemset(p, 0, buf_len);\n"
        "\tmemcpy(p, f, len < AWDL_MGMT_FRAME_MAX ? len : AWDL_MGMT_FRAME_MAX);\n"
        "\tp += buf_len;\n"
        "\n"
        "\trc = awdl.ops->wmi_send(m, (uint32_t)(p - m), 250);"
    )
    tx_new = (
        "\tuint32_t preview = len < AWDL_MGMT_FRAME_MAX ? len : AWDL_MGMT_FRAME_MAX;\n"
        "\tuint32_t desc_id;\n"
        "\tbuf_len = (preview + 3U) & ~3U;\n"
        "\tawdl.desc++;\n"
        "\tdesc_id = vayu_awdl_f47_enabled() ? vayu_awdl_f47_make_awdl_desc_id(awdl.desc) :\n"
        "\t    (awdl_tx_enabled() ? (AWDL_DESC_TAG_MAGIC | (awdl.desc & 0x00ffffffU)) : awdl.desc);\n"
        "\tslot = awdl.desc % AWDL_MGMT_SLOTS;\n"
        "\td = (volatile uint8_t *)(awdl.mgmt_va + slot * AWDL_MGMT_SLOT_SZ);\n"
        "\tfor (i = 0; i < AWDL_MGMT_SLOT_SZ; i++) {\n"
        "\t\td[i] = i < len ? f[i] : 0;\n"
        "\t}\n"
        "\t__asm__ volatile(\"dsb sy\" ::: \"memory\");\n"
        "\tpa = awdl.mgmt_pa + slot * AWDL_MGMT_SLOT_SZ;\n"
        "\n"
        "\tp = m;\n"
        "\tp = awdl_put32(p, AWDL_CMD_MGMT_TX_SEND);\n"
        "\tp = awdl_put32(p, (AWDL_TAG_MGMT_TX << 16) | 28U);\n"
        "\tp = awdl_put32(p, 0U);                  /* vdev 0 (shared radio STA vdev) */\n"
        "\tp = awdl_put32(p, desc_id);             /* tagged desc_id for 0x7006 matching */\n"
        "\tp = awdl_put32(p, chanfreq);            /* social channel frequency (MHz) or 0 */\n"
        "\tp = awdl_put32(p, (uint32_t)pa);\n"
        "\tp = awdl_put32(p, (uint32_t)(pa >> 32));\n"
        "\tp = awdl_put32(p, len);\n"
        "\tp = awdl_put32(p, buf_len);             /* 4-byte padded inline preview <= 64B */\n"
        "\tp = awdl_put32(p, (AWDL_TAG_ARRAY_BYTE << 16) | buf_len);\n"
        "\tmemset(p, 0, buf_len);\n"
        "\tmemcpy(p, f, preview);\n"
        "\tp += buf_len;\n"
        "\n"
        "\tif (vayu_awdl_f47_enabled()) {\n"
        "\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\tvayu_awdl_f47_tx_tracker_submit(&awdl_f47_tx, desc_id);\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t}\n"
        "\trc = awdl.ops->wmi_send(m, (uint32_t)(p - m), 250);"
    )
    src = replace_once(src, tx_anchor, tx_new, f"{target} awdl_mgmt_tx", path)

    # 7. awdl_build_action_frame() -> use awdl_proto_build_af() (71B Sync TLV, Election v2, OPCLASS) when awdl_tx_enabled()
    baf_anchor = (
        "\taw_seq = ++awdl.aw_seq;\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\n"
        "\tif (cap < 256) {"
    )
    baf_new = (
        "\taw_seq = ++awdl.aw_seq;\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\n"
        "\tif (awdl_tx_enabled()) {\n"
        "\t\tuint32_t n;\n"
        "\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\tmemcpy(awdl_proto.mac, awdl.mac, 6);\n"
        "\t\tmemcpy(awdl_proto.master_addr, awdl.master_addr, 6);\n"
        "\t\tmemcpy(awdl_proto.sync_addr, awdl.is_master ? awdl.mac : awdl.master_addr, 6);\n"
        "\t\tawdl_proto.chan = awdl.chan;\n"
        "\t\tawdl_proto.freq = awdl.freq;\n"
        "\t\tawdl_proto.is_master = awdl.is_master;\n"
        "\t\tawdl_proto.self_metric = awdl.self_metric;\n"
        "\t\tawdl_proto.master_metric = awdl.master_metric;\n"
        "\t\tawdl_proto.self_counter = awdl.self_counter;\n"
        "\t\tawdl_proto.master_counter = awdl.master_counter;\n"
        "\t\tawdl_proto.distance = awdl.distance;\n"
        "\t\tawdl_proto.election_id = awdl.election_id;\n"
        "\t\tawdl_proto.aw_seq = (uint16_t)(aw_seq - 1U);\n"
        "\t\tn = awdl_proto_build_af(&awdl_proto, buf, cap, subtype, awdl_now_tu());\n"
        "\t\tawdl.aw_seq = awdl_proto.aw_seq;\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\treturn n;\n"
        "\t}\n"
        "\tif (cap < 256) {"
    )
    src = replace_once(src, baf_anchor, baf_new, f"{target} awdl_build_action_frame", path)

    # 8. awdl_parse_action_frame() -> use awdl_proto_parse_af() + awdl_proto_peer_update() when awdl_tx_enabled()
    paf_anchor = "\t/* 24B 802.11 header + 4B vendor OUI + 12B AWDL fixed header = 40B minimum */\n\tif (flen < 40) return false;"
    paf_new = (
        paf_anchor + "\n"
        "\tif (awdl_tx_enabled()) {\n"
        "\t\tstruct awdl_proto_parsed_af paf;\n"
        "\t\tif (!awdl_proto_parse_af(f, flen, awdl.chan, &paf)) return false;\n"
        "\t\tnow = awdl_now_ms();\n"
        "\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\tawdl.af_rx++;\n"
        "\t\tmemcpy(awdl_proto.mac, awdl.mac, 6);\n"
        "\t\tawdl_proto.self_metric = awdl.self_metric;\n"
        "\t\tawdl_proto.self_counter = awdl.self_counter;\n"
        "\t\tuint32_t act_peers = 0;\n"
        "\t\tbool is_new = awdl_proto_peer_update(&awdl_proto, &paf, rssi, now, &act_peers);\n"
        "\t\tmemcpy(awdl.master_addr, awdl_proto.master_addr, 6);\n"
        "\t\tawdl.master_metric = awdl_proto.master_metric;\n"
        "\t\tawdl.master_counter = awdl_proto.master_counter;\n"
        "\t\tawdl.distance = awdl_proto.distance;\n"
        "\t\tawdl.is_master = awdl_proto.is_master;\n"
        "\t\tfor (unsigned i = 0; i < VAYU_AWDL_MAX_PEERS; i++) {\n"
        "\t\t\tawdl.peers[i].used = awdl_proto.peers[i].used;\n"
        "\t\t\tmemcpy(awdl.peers[i].mac, awdl_proto.peers[i].mac, 6);\n"
        "\t\t\tmemcpy(awdl.peers[i].master_addr, awdl_proto.peers[i].master_addr, 6);\n"
        "\t\t\tawdl.peers[i].master_metric = awdl_proto.peers[i].master_metric;\n"
        "\t\t\tawdl.peers[i].self_metric = awdl_proto.peers[i].self_metric;\n"
        "\t\t\tawdl.peers[i].master_counter = awdl_proto.peers[i].master_counter;\n"
        "\t\t\tawdl.peers[i].distance = awdl_proto.peers[i].distance;\n"
        "\t\t\tawdl.peers[i].rssi = awdl_proto.peers[i].rssi;\n"
        "\t\t\tawdl.peers[i].channel = awdl_proto.peers[i].channel;\n"
        "\t\t\tawdl.peers[i].version = awdl_proto.peers[i].version;\n"
        "\t\t\tawdl.peers[i].device_class = awdl_proto.peers[i].device_class;\n"
        "\t\t\tawdl.peers[i].last_ms = awdl_proto.peers[i].last_ms;\n"
        "\t\t}\n"
        "\t\tif (is_new && awdl.log != NULL) {\n"
        "\t\t\tawdl.log(\"vayu-wifi: awdl: peer discovered xx:xx:xx:xx:%02x:%02x ch=%u rssi=%d metric=%u v2=%u (peers=%u)\\n\",\n"
        "\t\t\t    paf.sa[4], paf.sa[5], paf.channel, (int)rssi, paf.master_metric,\n"
        "\t\t\t    paf.has_elec_v2 ? 1u : 0u, act_peers);\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\treturn true;\n"
        "\t}"
    )
    src = replace_once(src, paf_anchor, paf_new, f"{target} awdl_parse_action_frame", path)

    # 9. vayu_awdl_wmi_rx() + vayu_awdl_mgmt_tx_compl() + vayu_awdl_rx_action() + vayu_awdl_scan_event()
    wmi_rx_anchor = (
        "int\n"
        "vayu_awdl_wmi_rx(uint32_t event_id, const uint8_t *p, uint32_t len)\n"
        "{\n"
        "\tconst uint8_t *hdr = NULL, *f = NULL;\n"
        "\tuint32_t o, l, tag, hlen = 0, flen = 0;\n"
        "\tint16_t rssi = -60;\n"
        "\n"
        "\tif (!awdl.on || event_id != AWDL_EV_MGMT_RX || p == NULL || len < 8) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tfor (o = 0; o + 4 <= len; o += 4 + l) {\n"
        "\t\tl = awdl_rd16(p + o);\n"
        "\t\ttag = awdl_rd16(p + o + 2);\n"
        "\t\tif (o + 4 + l > len) break;\n"
        "\t\tif (tag == AWDL_TAG_MGMT_RX_HDR && hdr == NULL) {\n"
        "\t\t\thdr = p + o + 4;\n"
        "\t\t\thlen = l;\n"
        "\t\t} else if (tag == AWDL_TAG_ARRAY_BYTE && f == NULL) {\n"
        "\t\t\tf = p + o + 4;\n"
        "\t\t\tflen = l;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (f == NULL || flen < 40) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (hdr != NULL && hlen >= 16) {\n"
        "\t\t/* WMI_TLV_MGMT_RX_HDR: channel, snr (offset 4) */\n"
        "\t\trssi = (int16_t)((int32_t)awdl_rd32(hdr + 4) - 95);\n"
        "\t}\n"
        "\treturn awdl_parse_action_frame(f, flen, rssi) ? 1 : 0;\n"
        "}"
    )
    wmi_rx_new = (
        "int\n"
        "vayu_awdl_mgmt_tx_compl(uint32_t desc_id, uint32_t status)\n"
        "{\n"
        "\tbool matched;\n"
        "\n"
        "\tif (!awdl.on || !vayu_awdl_f47_enabled()) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\tmatched = vayu_awdl_f47_tx_tracker_complete(&awdl_f47_tx, desc_id, status, 0U);\n"
        "\tif (matched) {\n"
        "\t\tawdl_mgmt_tx_ok = awdl_f47_tx.tx_ok;\n"
        "\t\tawdl_mgmt_tx_fail = awdl_f47_tx.tx_fail;\n"
        "\t}\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\treturn matched ? 1 : 0;\n"
        "}\n\n"
        "int\n"
        "vayu_awdl_rx_action(const uint8_t *f, uint32_t flen, int16_t rssi, uint8_t rx_chan)\n"
        "{\n"
        "\tenum vayu_awdl_f47_rx_kind kind;\n"
        "\tuint8_t subtype = 0;\n"
        "\n"
        "\tif (!awdl.on || f == NULL || flen < 25U) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tkind = vayu_awdl_f47_classify_action(f, flen, &subtype);\n"
        "\tif (kind == VAYU_AWDL_F47_RX_AWDL_AF) {\n"
        "\t\t(void)rx_chan;\n"
        "\t\treturn awdl_parse_action_frame(f, flen, rssi) ? 1 : 0;\n"
        "\t}\n"
        "\tif (kind == VAYU_AWDL_F47_RX_OTHER_ACTION) {\n"
        "\t\tawdl_f47_other_action_rx++;\n"
        "\t}\n"
        "\treturn 0;\n"
        "}\n\n"
        "int\n"
        "vayu_awdl_scan_event(uint32_t ev, uint32_t reason, uint32_t freq, uint32_t scan_id)\n"
        "{\n"
        "\tbool handled;\n"
        "\tuint16_t tx_freq = 0U;\n"
        "\tuint64_t now;\n"
        "\n"
        "\tif (!awdl.on || !vayu_awdl_f47_enabled()) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tnow = awdl_now_ms();\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\thandled = vayu_awdl_f47_dwell_on_scan_event(&awdl_f47_dwell,\n"
        "\t    ev, reason, freq, scan_id, now, &tx_freq);\n"
        "\tif (handled) {\n"
        "\t\tif (tx_freq != 0U) {\n"
        "\t\t\tawdl_f47_dwell_tx_freq = tx_freq;\n"
        "\t\t\tawdl_f47_dwell_wait_foreign = true;\n"
        "\t\t}\n"
        "\t\tif (!awdl_f47_dwell.in_flight) {\n"
        "\t\t\tawdl_f47_dwell_wait_done = true;\n"
        "\t\t}\n"
        "\t}\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\treturn handled ? 1 : 0;\n"
        "}\n\n"
        "int\n"
        "vayu_awdl_wmi_rx(uint32_t event_id, const uint8_t *p, uint32_t len)\n"
        "{\n"
        "\tconst uint8_t *hdr = NULL, *f = NULL;\n"
        "\tuint32_t o, l, tag, hlen = 0, flen = 0;\n"
        "\tint16_t rssi = -60;\n"
        "\n"
        "\tif (!awdl.on || p == NULL || len < 8) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (event_id == AWDL_EV_MGMT_TX_COMPL && vayu_awdl_f47_enabled()) {\n"
        "\t\tstruct vayu_awdl_f47_tx_compl tc;\n"
        "\t\tif (vayu_awdl_f47_parse_mgmt_tx_compl(p, len, &tc)) {\n"
        "\t\t\treturn vayu_awdl_mgmt_tx_compl(tc.desc_id, tc.status);\n"
        "\t\t}\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (event_id != AWDL_EV_MGMT_RX) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (vayu_awdl_f47_enabled()) {\n"
        "\t\tstruct vayu_awdl_f47_mgmt_rx mrx;\n"
        "\t\tif (!vayu_awdl_f47_parse_mgmt_rx(p, len, &mrx)) {\n"
        "\t\t\treturn 0;\n"
        "\t\t}\n"
        "\t\treturn vayu_awdl_rx_action(mrx.frame, mrx.frame_len, mrx.rssi, (uint8_t)mrx.chan);\n"
        "\t}\n"
        "\tfor (o = 0; o + 4 <= len; o += 4 + l) {\n"
        "\t\tl = awdl_rd16(p + o);\n"
        "\t\ttag = awdl_rd16(p + o + 2);\n"
        "\t\tif (o + 4 + l > len) break;\n"
        "\t\tif (tag == AWDL_TAG_MGMT_RX_HDR && hdr == NULL) {\n"
        "\t\t\thdr = p + o + 4;\n"
        "\t\t\thlen = l;\n"
        "\t\t} else if (tag == AWDL_TAG_ARRAY_BYTE && f == NULL) {\n"
        "\t\t\tf = p + o + 4;\n"
        "\t\t\tflen = l;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (f == NULL || flen < 40) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (hdr != NULL && hlen >= 16) {\n"
        "\t\t/* WMI_TLV_MGMT_RX_HDR: channel, snr (offset 4) */\n"
        "\t\trssi = (int16_t)((int32_t)awdl_rd32(hdr + 4) - 95);\n"
        "\t}\n"
        "\treturn awdl_parse_action_frame(f, flen, rssi) ? 1 : 0;\n"
        "}"
    )
    src = replace_once(src, wmi_rx_anchor, wmi_rx_new, f"{target} vayu_awdl_wmi_rx", path)

    # 10. awdl_ifnet_output() + vayu_awdl_rx_data(): stack-safe static buffers + DECAP_NATIVE_WIFI parity
    out_anchor = (
        "static errno_t\n"
        "awdl_ifnet_output(ifnet_t ifp, mbuf_t m)\n"
        "{\n"
        "\tuint8_t eth[VAYU_AWDL_MTU + ETHER_HDR_LEN + 16];\n"
        "\tuint8_t f80211[24 + 8 + 8 + VAYU_AWDL_MTU + 16];\n"
        "\tsize_t len;\n"
        "\tuint16_t etype, dseq;\n"
        "\tuint8_t *p;\n"
        "\tint rc;\n"
        "\n"
        "\tif (m == NULL) return 0;\n"
        "\tlen = mbuf_pkthdr_len(m);\n"
        "\tif (!awdl.on || !awdl.up || len < ETHER_HDR_LEN || len > VAYU_AWDL_MTU + ETHER_HDR_LEN) {\n"
        "\t\tawdl.data_drop++;\n"
        "\t\tmbuf_freem(m);\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (mbuf_copydata(m, 0, len, eth) != 0) {\n"
        "\t\tawdl.data_drop++;\n"
        "\t\tmbuf_freem(m);\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tbpf_tap_out(ifp, DLT_EN10MB, m, NULL, 0);\n"
        "\tmbuf_freem(m);\n"
        "\n"
        "\t/*\n"
        "\t * Encapsulate into 802.11 AWDL Data frame:\n"
        "\t *  - 24B 802.11 Data header: ToDS=0/FromDS=0, addr1=DA, addr2=awdl_mac, addr3=00:25:00:ff:94:73\n"
        "\t *  - 8B Apple AWDL LLC/SNAP: aa aa 03 00 17 f2 08 00\n"
        "\t *  - 8B AWDL Data header: 03 04 <seq LE16> 00 00 <ethertype BE16>\n"
        "\t *  - Payload (IPv6 packet, etc.)\n"
        "\t */\n"
        "\tetype = (uint16_t)(((uint16_t)eth[12] << 8) | eth[13]);\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\tdseq = ++awdl.data_seq;\n"
        "\tmemset(f80211, 0, 40);\n"
        "\tf80211[0] = 0x08; f80211[1] = 0x00;     /* Data frame, IBSS/P2P (ToDS=0 FromDS=0) */\n"
        "\tmemcpy(f80211 + 4, eth, 6);             /* addr1 = DA (multicast ff02::fb or peer MAC) */\n"
        "\tmemcpy(f80211 + 10, awdl.mac, 6);       /* addr2 = SA */\n"
        "\tmemcpy(f80211 + 16, awdl_bssid_const, 6); /* addr3 = 00:25:00:ff:94:73 */\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\n"
        "\tp = f80211 + 24;\n"
        "\tmemcpy(p, awdl_snap_hdr, 8);\n"
        "\tp += 8;\n"
        "\tp[0] = 0x03; p[1] = 0x04;               /* AWDL Data header type/version */\n"
        "\tp[2] = (uint8_t)dseq; p[3] = (uint8_t)(dseq >> 8);\n"
        "\tp[4] = 0x00; p[5] = 0x00;\n"
        "\tp[6] = (uint8_t)(etype >> 8); p[7] = (uint8_t)etype;\n"
        "\tp += 8;\n"
        "\tmemcpy(p, eth + ETHER_HDR_LEN, len - ETHER_HDR_LEN);\n"
        "\tp += (len - ETHER_HDR_LEN);\n"
        "\n"
        "\t/* Transmit clear over HTT data ring on vdev 0 (honest count on error/unassociated). */\n"
        "\trc = vayu_scan_tx_frame_vdev(f80211, (uint32_t)(p - f80211), true, 0);\n"
        "\tif (rc == 0) {\n"
        "\t\tawdl.data_tx++;\n"
        "\t} else {\n"
        "\t\tawdl.data_drop++;\n"
        "\t}\n"
        "\treturn 0;\n"
        "}\n"
        "\n"
        "int\n"
        "vayu_awdl_rx_data(const uint8_t *f, uint32_t len, uint32_t decap, uint32_t hdr)\n"
        "{\n"
        "\tconst uint8_t *da, *sa, *body;\n"
        "\tuint32_t blen;\n"
        "\tuint16_t etype;\n"
        "\tmbuf_t m = NULL;\n"
        "\tuint8_t *out;\n"
        "\tstruct ifnet_stat_increment_param stats;\n"
        "\n"
        "\tif (!awdl.on || !awdl.attached || awdl.ifp == NULL || f == NULL) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (decap != 0 || hdr < 24 || len < hdr + 16) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\t/* Match Apple AWDL BSSID (addr3) OR Apple AWDL LLC/SNAP (aa:aa:03:00:17:f2:08:00) */\n"
        "\tif (memcmp(f + hdr, awdl_snap_hdr, 8) != 0) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\t/* AWDL Data header: 8B starting at f + hdr + 8; ethertype at +14..+15 (BE16) */\n"
        "\tbody = f + hdr + 16;\n"
        "\tblen = len - (hdr + 16);\n"
        "\tif (blen == 0 || blen > VAYU_AWDL_MTU) {\n"
        "\t\treturn 1;\n"
        "\t}\n"
        "\tda = f + 4;\n"
        "\tsa = f + 10;\n"
        "\tetype = (uint16_t)(((uint16_t)f[hdr + 14] << 8) | f[hdr + 15]);\n"
        "\n"
        "\tif (mbuf_allocpacket(MBUF_DONTWAIT, ETHER_HDR_LEN + blen, NULL, &m) != 0 || m == NULL) {\n"
        "\t\tawdl.data_drop++;\n"
        "\t\treturn 1;\n"
        "\t}\n"
        "\tout = mbuf_data(m);\n"
        "\tmemcpy(out, da, 6);\n"
        "\tmemcpy(out + 6, sa, 6);\n"
        "\tout[12] = (uint8_t)(etype >> 8);\n"
        "\tout[13] = (uint8_t)etype;\n"
        "\tmemcpy(out + ETHER_HDR_LEN, body, blen);\n"
        "\tmbuf_setlen(m, ETHER_HDR_LEN + blen);\n"
        "\tmbuf_pkthdr_setlen(m, ETHER_HDR_LEN + blen);\n"
        "\tmbuf_pkthdr_setrcvif(m, awdl.ifp);\n"
        "\tbpf_tap_in(awdl.ifp, DLT_EN10MB, m, NULL, 0);\n"
        "\tmbuf_pkthdr_setheader(m, out);\n"
        "\tmbuf_pkthdr_adjustlen(m, -ETHER_HDR_LEN);\n"
        "\tmbuf_setdata(m, out + ETHER_HDR_LEN, blen);\n"
        "\n"
        "\tmemset(&stats, 0, sizeof(stats));\n"
        "\tstats.packets_in = 1;\n"
        "\tstats.bytes_in = ETHER_HDR_LEN + blen;\n"
        "\tawdl.data_rx++;\n"
        "\t(void)ifnet_input(awdl.ifp, m, &stats);\n"
        "\treturn 1;\n"
        "}"
    )
    out_new = (
        "static errno_t\n"
        "awdl_ifnet_output(ifnet_t ifp, mbuf_t m)\n"
        "{\n"
        "\tsize_t len;\n"
        "\tuint32_t flen;\n"
        "\tbool is_mcast, has_peer;\n"
        "\tint rc;\n"
        "\n"
        "\tif (m == NULL) return 0;\n"
        "\tlen = mbuf_pkthdr_len(m);\n"
        "\tif (!awdl.on || !awdl.up || len <= ETHER_HDR_LEN || len > VAYU_AWDL_MTU + ETHER_HDR_LEN) {\n"
        "\t\tawdl.data_drop++;\n"
        "\t\tmbuf_freem(m);\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tbpf_tap_out(ifp, DLT_EN10MB, m, NULL, 0);\n"
        "\tlck_mtx_lock(&awdl_tx_lock);\n"
        "\tif (mbuf_copydata(m, 0, len, awdl_eth_tx_buf) != 0) {\n"
        "\t\tlck_mtx_unlock(&awdl_tx_lock);\n"
        "\t\tawdl.data_drop++;\n"
        "\t\tmbuf_freem(m);\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tis_mcast = (awdl_eth_tx_buf[0] & 0x01U) != 0;\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\thas_peer = false;\n"
        "\tfor (unsigned i = 0; i < VAYU_AWDL_MAX_PEERS; i++) {\n"
        "\t\tif (awdl.peers[i].used) { has_peer = true; break; }\n"
        "\t}\n"
        "\tmemcpy(awdl_proto.mac, awdl.mac, 6);\n"
        "\tawdl_proto.data_seq = awdl.data_seq;\n"
        "\tflen = awdl_proto_encap_eth(&awdl_proto, awdl_eth_tx_buf, (uint32_t)len,\n"
        "\t    awdl_80211_tx_buf, (uint32_t)sizeof(awdl_80211_tx_buf));\n"
        "\tawdl.data_seq = awdl_proto.data_seq;\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\tif (flen == 0 || !awdl_tx_enabled()) {\n"
        "\t\tlck_mtx_unlock(&awdl_tx_lock);\n"
        "\t\tawdl.data_drop++;\n"
        "\t\tmbuf_freem(m);\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tif (!has_peer && !is_mcast) {\n"
        "\t\tlck_mtx_unlock(&awdl_tx_lock);\n"
        "\t\tawdl.data_drop++;\n"
        "\t\tmbuf_freem(m);\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\trc = vayu_scan_tx_frame_vdev(awdl_80211_tx_buf, flen, true, 0);\n"
        "\tlck_mtx_unlock(&awdl_tx_lock);\n"
        "\tmbuf_freem(m);\n"
        "\tif (rc == 0) {\n"
        "\t\tawdl.data_tx++;\n"
        "\t} else {\n"
        "\t\tawdl.data_drop++;\n"
        "\t}\n"
        "\treturn 0;\n"
        "}\n\n"
        "int\n"
        "vayu_awdl_rx_data(const uint8_t *f, uint32_t len, uint32_t decap, uint32_t hdr)\n"
        "{\n"
        "\tstatic uint8_t rx_eth[ETHER_HDR_LEN + VAYU_AWDL_MTU + 16];\n"
        "\tuint32_t elen, blen;\n"
        "\tuint16_t etype = 0, dseq = 0;\n"
        "\tmbuf_t m = NULL;\n"
        "\tuint8_t *out;\n"
        "\tstruct ifnet_stat_increment_param stats;\n"
        "\n"
        "\tif (!awdl.on || !awdl.attached || awdl.ifp == NULL || f == NULL) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\t/* Accept DECAP_RAW (0), DECAP_NATIVE_WIFI (1 -- WCN3990 default!), and DECAP_8023 (3). */\n"
        "\telen = awdl_proto_decap_80211(f, len, decap, hdr, rx_eth, (uint32_t)sizeof(rx_eth), &etype, &dseq);\n"
        "\tif (elen <= ETHER_HDR_LEN) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tblen = elen - ETHER_HDR_LEN;\n"
        "\tif (mbuf_allocpacket(MBUF_DONTWAIT, elen, NULL, &m) != 0 || m == NULL) {\n"
        "\t\tawdl.data_drop++;\n"
        "\t\treturn 1;\n"
        "\t}\n"
        "\tout = mbuf_data(m);\n"
        "\tmemcpy(out, rx_eth, elen);\n"
        "\tmbuf_setlen(m, ETHER_HDR_LEN + blen);\n"
        "\tmbuf_pkthdr_setlen(m, ETHER_HDR_LEN + blen);\n"
        "\tmbuf_pkthdr_setrcvif(m, awdl.ifp);\n"
        "\tbpf_tap_in(awdl.ifp, DLT_EN10MB, m, NULL, 0);\n"
        "\tmbuf_pkthdr_setheader(m, out);\n"
        "\tmbuf_pkthdr_adjustlen(m, -ETHER_HDR_LEN);\n"
        "\tmbuf_setdata(m, out + ETHER_HDR_LEN, blen);\n"
        "\n"
        "\tmemset(&stats, 0, sizeof(stats));\n"
        "\tstats.packets_in = 1;\n"
        "\tstats.bytes_in = ETHER_HDR_LEN + blen;\n"
        "\tawdl.data_rx++;\n"
        "\t(void)ifnet_input(awdl.ifp, m, &stats);\n"
        "\treturn 1;\n"
        "}"
    )
    src = replace_once(src, out_anchor, out_new, f"{target} awdl_ifnet_output+rx_data", path)

    # 11. In mac13, guard awdl_hb_cb() so it doesn't spam off-channel status=1 DISCARDs when f47=1
    if target == "mac13":
        hb_anchor = (
            "\tif (act == VAYU_AWDL_HB_ACT_TX_PSF || act == VAYU_AWDL_HB_ACT_TX_MIF) {\n"
            "\t\tsubtype = (act == VAYU_AWDL_HB_ACT_TX_MIF) ? AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
            "\t\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
            "\t\tif (flen != 0) {\n"
            "\t\t\tdid_tx = true;\n"
            "\t\t\ttx_ok = (awdl_mgmt_tx(frame, flen, freq) == 0);\n"
            "\t\t}\n"
            "\t}"
        )
        hb_new = (
            "\tif (act == VAYU_AWDL_HB_ACT_TX_PSF || act == VAYU_AWDL_HB_ACT_TX_MIF) {\n"
            "\t\tuint16_t hb_tx_freq = vayu_awdl_f47_enabled() ?\n"
            "\t\t    vayu_awdl_f47_mgmt_tx_freq(vayu_sta_current_chan(), awdl.chan,\n"
            "\t\t        awdl_f47_dwell.foreign_active, awdl_f47_dwell.foreign_freq, true) : freq;\n"
            "\t\tif (hb_tx_freq != VAYU_AWDL_F47_TX_DEFER) {\n"
            "\t\t\tsubtype = (act == VAYU_AWDL_HB_ACT_TX_MIF) ? AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
            "\t\t\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
            "\t\t\tif (flen != 0) {\n"
            "\t\t\t\tdid_tx = true;\n"
            "\t\t\t\ttx_ok = (awdl_mgmt_tx(frame, flen, hb_tx_freq) == 0);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}"
        )
        src = replace_once(src, hb_anchor, hb_new, "mac13 awdl_hb_cb f47 guard", path)

    # 12. Port IFEF_AWDL + in6_domifattach(ifp) in vayu_awdl_iface_create()
    ll_anchor = "\t(void)ifnet_set_lladdr(ifp, awdl.mac, ETHER_ADDR_LEN);"
    ll_new = (
        ll_anchor + "\n"
        "\tif (awdl_tx_enabled()) {\n"
        "\t\t/* Native AWDL eflag + ensure IPv6 fe80:: link-local is enabled */\n"
        "\t\t(void)ifnet_set_eflags(ifp, IFEF_AWDL, IFEF_AWDL | IFEF_IPV6_DISABLED | IFEF_NOAUTOIPV6LL);\n"
        "\t}"
    )
    src = replace_once(src, ll_anchor, ll_new, f"{target} IFEF_AWDL", path)

    bpf_anchor = "\tbpfattach(ifp, DLT_EN10MB, ETHER_HDR_LEN);"
    bpf_new = (
        bpf_anchor + "\n"
        "\tif (awdl_tx_enabled()) {\n"
        "\t\terrno_t v6err = in6_domifattach(ifp);\n"
        "\t\tawdl_ipv6_ready = (v6err == 0 || v6err == EEXIST);\n"
        "\t\tif (awdl.log != NULL) {\n"
        "\t\t\tawdl.log(\"vayu-wifi: awdl0: IFEF_AWDL + PF_INET6 (fe80::) attach: %d (%s)\\n\",\n"
        "\t\t\t    v6err, awdl_ipv6_ready ? \"ready\" : \"err\");\n"
        "\t\t}\n"
        "\t}"
    )
    src = replace_once(src, bpf_anchor, bpf_new, f"{target} in6_domifattach", path)

    # 13. Update vayu_awdl_poll() with 5 GHz social channel matching & STA-safe off-channel dwell
    disp_off_expr = "(awdl_out_save_arg > 0 && vayu_display_is_off())" if target == "i27" else "false"
    poll_anchor = (
        "\tnow = awdl_now_ms();\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\tawdl_run_election_locked(now);\n"
        "\tif (awdl.last_psf_ms != 0 && now - awdl.last_psf_ms < AWDL_PSF_PERIOD_MS) {\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tawdl.last_psf_ms = now;\n"
        "\tawdl.tick_count++;\n"
        "\tsubtype = (awdl.is_master && (awdl.tick_count % AWDL_MIF_EVERY) == 0) ?\n"
        "\t    AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
        "\tfreq = awdl.freq;\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\n"
        "\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
        "\tif (flen != 0 && awdl_mgmt_tx(frame, flen, freq) == 0) {\n"
        "\t\tif (subtype == AWDL_SUBTYPE_MIF) awdl.mif_tx++;\n"
        "\t\telse awdl.psf_tx++;\n"
        "\t}"
    )
    poll_new = (
        "\tnow = awdl_now_ms();\n"
        "\tif (vayu_awdl_f47_enabled()) {\n"
        "\t\tuint8_t sta_ch = vayu_sta_current_chan();\n"
        "\t\tbool allow_149 = vayu_scan_freq_allowed(VAYU_AWDL_F47_FREQ_149);\n"
        "\t\tbool allow_44 = vayu_scan_freq_allowed(VAYU_AWDL_F47_FREQ_44);\n"
        "\t\tuint8_t want_ch, cur_ch;\n"
        "\t\tuint16_t tx_freq;\n"
        "\t\tuint16_t dwell_freqs[VAYU_AWDL_F47_DWELL_MAX_CHANS];\n"
        "\t\tuint32_t dwell_n = 0U;\n"
        "\t\tbool do_dwell = false;\n"
        "\t\tuint32_t dwell_ms = 0U;\n"
        "\n"
        "\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\tawdl_run_election_locked(now);\n"
        "\t\twant_ch = vayu_awdl_f47_select_social_chan(sta_ch,\n"
        "\t\t    awdl_f47_manual_chan ? awdl.chan : awdl_f47_cfg.chan_override,\n"
        "\t\t    allow_149, allow_44, true);\n"
        "\t\tif (awdl.chan != want_ch) {\n"
        "\t\t\tawdl.chan = want_ch;\n"
        "\t\t\tawdl.freq = vayu_awdl_f47_chan_to_freq(want_ch);\n"
        "\t\t\tif (awdl.log != NULL) {\n"
        "\t\t\t\tawdl.log(\"vayu-wifi: awdl: f47 social channel -> ch %u (%u MHz, opclass %#06x, sta ch %u)\\n\",\n"
        "\t\t\t\t    awdl.chan, awdl.freq, vayu_awdl_f47_chan_to_opclass(awdl.chan), sta_ch);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tcur_ch = awdl.chan;\n"
        "\t\ttx_freq = vayu_awdl_f47_mgmt_tx_freq(sta_ch, cur_ch,\n"
        "\t\t    awdl_f47_dwell.foreign_active, awdl_f47_dwell.foreign_freq, true);\n"
        "\t\tif (tx_freq == VAYU_AWDL_F47_TX_DEFER && ops != NULL && ops->wmi_send != NULL &&\n"
        "\t\t    ops->wait != NULL && awdl_tx_enabled()) {\n"
        "\t\t\tdo_dwell = vayu_awdl_f47_dwell_should_start(&awdl_f47_dwell, now, sta_ch,\n"
        "\t\t\t    vayu_sta_is_joining(), vayu_scan_in_progress(), vayu_ap_is_up(),\n"
        "\t\t\t    " + disp_off_expr + ",\n"
        "\t\t\t    vayu_scan_sta_tx_consec_fail_count(), cur_ch, allow_149, allow_44,\n"
        "\t\t\t    dwell_freqs, &dwell_n);\n"
        "\t\t\tdwell_ms = awdl_f47_dwell.dwell_ms;\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\n"
        "\t\tif (do_dwell && dwell_n != 0U) {\n"
        "\t\t\tuint8_t scmd[256];\n"
        "\t\t\tuint32_t slen = vayu_awdl_f47_build_dwell_scan_cmd(scmd, sizeof(scmd),\n"
        "\t\t\t    0U, dwell_freqs, dwell_n, dwell_ms);\n"
        "\t\t\tawdl_f47_dwell_wait_foreign = false;\n"
        "\t\t\tawdl_f47_dwell_wait_done = false;\n"
        "\t\t\tawdl_f47_dwell_tx_freq = 0U;\n"
        "\t\t\tif (slen != 0U && ops->wmi_send(scmd, slen, 250) == 0) {\n"
        "\t\t\t\tuint32_t step = 0U;\n"
        "\t\t\t\tuint32_t budget = dwell_ms * dwell_n + 80U;\n"
        "\t\t\t\twhile (step < budget && !awdl_f47_dwell_wait_foreign && !awdl_f47_dwell_wait_done) {\n"
        "\t\t\t\t\tif (ops->wait(NULL, 5) < 0) break;\n"
        "\t\t\t\t\tstep += 5U;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tif (awdl_f47_dwell_wait_foreign && awdl_f47_dwell_tx_freq != 0U) {\n"
        "\t\t\t\t\tuint16_t ftx = awdl_f47_dwell_tx_freq;\n"
        "\t\t\t\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\t\t\t\tawdl.last_psf_ms = awdl_now_ms();\n"
        "\t\t\t\t\tawdl.tick_count++;\n"
        "\t\t\t\t\tsubtype = (awdl.is_master && (awdl.tick_count % AWDL_MIF_EVERY) == 0) ?\n"
        "\t\t\t\t\t    AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
        "\t\t\t\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\t\t\t\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
        "\t\t\t\t\tif (flen != 0 && awdl_mgmt_tx(frame, flen, ftx) == 0) {\n"
        "\t\t\t\t\t\tif (subtype == AWDL_SUBTYPE_MIF) awdl.mif_tx++;\n"
        "\t\t\t\t\t\telse awdl.psf_tx++;\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t\twhile (step < budget && !awdl_f47_dwell_wait_done) {\n"
        "\t\t\t\t\tif (ops->wait(NULL, 5) < 0) break;\n"
        "\t\t\t\t\tstep += 5U;\n"
        "\t\t\t\t}\n"
        "\t\t\t} else {\n"
        "\t\t\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\t\t\tvayu_awdl_f47_dwell_abort_send_fail(&awdl_f47_dwell, awdl_now_ms());\n"
        "\t\t\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\t\t}\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t\tif (tx_freq == VAYU_AWDL_F47_TX_DEFER) {\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t\tlck_mtx_lock(&awdl_lock);\n"
        "\t\tif (awdl.last_psf_ms != 0 && now - awdl.last_psf_ms < AWDL_PSF_PERIOD_MS) {\n"
        "\t\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t\tawdl.last_psf_ms = now;\n"
        "\t\tawdl.tick_count++;\n"
        "\t\tsubtype = (awdl.is_master && (awdl.tick_count % AWDL_MIF_EVERY) == 0) ?\n"
        "\t\t    AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\tif (!awdl_tx_enabled()) return;\n"
        "\t\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
        "\t\tif (flen != 0 && awdl_mgmt_tx(frame, flen, tx_freq) == 0) {\n"
        "\t\t\tif (subtype == AWDL_SUBTYPE_MIF) awdl.mif_tx++;\n"
        "\t\t\telse awdl.psf_tx++;\n"
        "\t\t}\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tlck_mtx_lock(&awdl_lock);\n"
        "\tawdl_run_election_locked(now);\n"
        "\tif (awdl.last_psf_ms != 0 && now - awdl.last_psf_ms < AWDL_PSF_PERIOD_MS) {\n"
        "\t\tlck_mtx_unlock(&awdl_lock);\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tawdl.last_psf_ms = now;\n"
        "\tawdl.tick_count++;\n"
        "\tsubtype = (awdl.is_master && (awdl.tick_count % AWDL_MIF_EVERY) == 0) ?\n"
        "\t    AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;\n"
        "\tfreq = awdl.freq;\n"
        "\tlck_mtx_unlock(&awdl_lock);\n"
        "\n"
        "\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);\n"
        "\tif (flen != 0 && awdl_mgmt_tx(frame, flen, freq) == 0) {\n"
        "\t\tif (subtype == AWDL_SUBTYPE_MIF) awdl.mif_tx++;\n"
        "\t\telse awdl.psf_tx++;\n"
        "\t}"
    )
    src = replace_once(src, poll_anchor, poll_new, f"{target} vayu_awdl_poll", path)

    # 14. vayu_awdl_set_channel()
    setch_anchor = (
        "\tawdl.chan = ch;\n"
        "\tawdl.freq = awdl_chan_to_freq(ch);"
    )
    setch_new = (
        "\tawdl.chan = ch;\n"
        "\tawdl.freq = awdl_chan_to_freq(ch);\n"
        "\tawdl_f47_manual_chan = true;\n"
        "\tawdl_f47_dwell.pinned_chan = ch;"
    )
    src = replace_once(src, setch_anchor, setch_new, f"{target} vayu_awdl_set_channel", path)

    # 15. kern.awdl_ctl diagnostic string
    if target == "i27":
        ctl_anchor = (
            "\tchar buf[192];\n"
            "\tstruct vayu_awdl_status st;\n"
            "\tint err;\n"
            "\n"
            "\t(void)oidp; (void)arg1; (void)arg2;\n"
            "\tif (req->newptr == USER_ADDR_NULL) {\n"
            "\t\tvayu_awdl_get_status(&st);\n"
            "\t\tsnprintf(buf, sizeof(buf),\n"
            "\t\t    \"on=%u up=%u ch=%u role=%s peers=%u psf_tx=%u mif_tx=%u af_rx=%u tx=%u rx=%u drop=%u err=%u mac=..%02x:%02x\",\n"
            "\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, st.chan,\n"
            "\t\t    st.is_master ? \"master\" : \"slave\",\n"
            "\t\t    st.peer_count, st.psf_tx, st.mif_tx, st.af_rx,\n"
            "\t\t    st.data_tx, st.data_rx, st.data_drop, st.mgmt_tx_err,\n"
            "\t\t    st.mac[4], st.mac[5]);\n"
            "\t\treturn SYSCTL_OUT(req, buf, strlen(buf) + 1);\n"
            "\t}"
        )
        ctl_new = (
            "\tchar buf[288];\n"
            "\tstruct vayu_awdl_status st;\n"
            "\tint err;\n"
            "\n"
            "\t(void)oidp; (void)arg1; (void)arg2;\n"
            "\tif (req->newptr == USER_ADDR_NULL) {\n"
            "\t\tvayu_awdl_get_status(&st);\n"
            "\t\tif (vayu_awdl_f47_enabled()) {\n"
            "\t\t\tuint32_t last_st, d_ok, d_req, oc_tx, act_rx;\n"
            "\t\t\tlck_mtx_lock(&awdl_lock);\n"
            "\t\t\tlast_st = awdl_f47_tx.last_tx_status;\n"
            "\t\t\td_ok = awdl_f47_dwell.dwells_ok;\n"
            "\t\t\td_req = awdl_f47_dwell.dwells_req;\n"
            "\t\t\toc_tx = awdl_f47_dwell.offchan_tx_triggers;\n"
            "\t\t\tact_rx = awdl_f47_other_action_rx;\n"
            "\t\t\tlck_mtx_unlock(&awdl_lock);\n"
            "\t\t\tsnprintf(buf, sizeof(buf),\n"
            "\t\t\t    \"on=%u up=%u txen=%u v6=%u f47=1 ch=%u freq=%u opc=%#06x role=%s peers=%u psf=%u mif=%u tx_ok=%u tx_fail=%u last_st=%u dwell=%u/%u oc_tx=%u af_rx=%u act_rx=%u tx=%u rx=%u drop=%u mac=..%02x:%02x\",\n"
            "\t\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, awdl_tx_enabled() ? 1 : 0, awdl_ipv6_ready ? 1 : 0,\n"
            "\t\t\t    st.chan, st.freq, vayu_awdl_f47_chan_to_opclass(st.chan),\n"
            "\t\t\t    st.is_master ? \"master\" : \"slave\",\n"
            "\t\t\t    st.peer_count, st.psf_tx, st.mif_tx, awdl_mgmt_tx_ok, awdl_mgmt_tx_fail,\n"
            "\t\t\t    last_st, d_ok, d_req, oc_tx, st.af_rx, act_rx,\n"
            "\t\t\t    st.data_tx, st.data_rx, st.data_drop, st.mac[4], st.mac[5]);\n"
            "\t\t} else {\n"
            "\t\t\tsnprintf(buf, sizeof(buf),\n"
            "\t\t\t    \"on=%u up=%u ch=%u role=%s peers=%u psf_tx=%u mif_tx=%u af_rx=%u tx=%u rx=%u drop=%u err=%u mac=..%02x:%02x\",\n"
            "\t\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, st.chan,\n"
            "\t\t\t    st.is_master ? \"master\" : \"slave\",\n"
            "\t\t\t    st.peer_count, st.psf_tx, st.mif_tx, st.af_rx,\n"
            "\t\t\t    st.data_tx, st.data_rx, st.data_drop, st.mgmt_tx_err,\n"
            "\t\t\t    st.mac[4], st.mac[5]);\n"
            "\t\t}\n"
            "\t\treturn SYSCTL_OUT(req, buf, strlen(buf) + 1);\n"
            "\t}"
        )
    else:
        ctl_anchor = (
            "\tchar buf[256];\n"
            "\tstruct vayu_awdl_status st;\n"
            "\tint err;\n"
            "\n"
            "\t(void)oidp; (void)arg1; (void)arg2;\n"
            "\tif (req->newptr == USER_ADDR_NULL) {\n"
            "\t\tbool iokit_ok, hb_run;\n"
            "\t\tuint32_t hb_ticks;\n"
            "\t\tvayu_awdl_get_status(&st);\n"
            "\t\tlck_mtx_lock(&awdl_lock);\n"
            "\t\tiokit_ok = awdl.hb.iokit_published;\n"
            "\t\thb_run = awdl.hb.running;\n"
            "\t\thb_ticks = awdl.hb.hb_ticks;\n"
            "\t\tlck_mtx_unlock(&awdl_lock);\n"
            "\t\tsnprintf(buf, sizeof(buf),\n"
            "\t\t    \"on=%u up=%u ch=%u role=%s peers=%u psf_tx=%u mif_tx=%u af_rx=%u tx=%u rx=%u drop=%u err=%u iokit=%u hb=%u hbt=%u mac=..%02x:%02x\",\n"
            "\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, st.chan,\n"
            "\t\t    st.is_master ? \"master\" : \"slave\",\n"
            "\t\t    st.peer_count, st.psf_tx, st.mif_tx, st.af_rx,\n"
            "\t\t    st.data_tx, st.data_rx, st.data_drop, st.mgmt_tx_err,\n"
            "\t\t    iokit_ok ? 1U : 0U, hb_run ? 1U : 0U, hb_ticks,\n"
            "\t\t    st.mac[4], st.mac[5]);\n"
            "\t\treturn SYSCTL_OUT(req, buf, strlen(buf) + 1);\n"
            "\t}"
        )
        ctl_new = (
            "\tchar buf[320];\n"
            "\tstruct vayu_awdl_status st;\n"
            "\tint err;\n"
            "\n"
            "\t(void)oidp; (void)arg1; (void)arg2;\n"
            "\tif (req->newptr == USER_ADDR_NULL) {\n"
            "\t\tbool iokit_ok, hb_run;\n"
            "\t\tuint32_t hb_ticks, last_st, d_ok, d_req, oc_tx, act_rx;\n"
            "\t\tvayu_awdl_get_status(&st);\n"
            "\t\tlck_mtx_lock(&awdl_lock);\n"
            "\t\tiokit_ok = awdl.hb.iokit_published;\n"
            "\t\thb_run = awdl.hb.running;\n"
            "\t\thb_ticks = awdl.hb.hb_ticks;\n"
            "\t\tlast_st = awdl_f47_tx.last_tx_status;\n"
            "\t\td_ok = awdl_f47_dwell.dwells_ok;\n"
            "\t\td_req = awdl_f47_dwell.dwells_req;\n"
            "\t\toc_tx = awdl_f47_dwell.offchan_tx_triggers;\n"
            "\t\tact_rx = awdl_f47_other_action_rx;\n"
            "\t\tlck_mtx_unlock(&awdl_lock);\n"
            "\t\tif (vayu_awdl_f47_enabled()) {\n"
            "\t\t\tsnprintf(buf, sizeof(buf),\n"
            "\t\t\t    \"on=%u up=%u txen=%u v6=%u f47=1 ch=%u freq=%u opc=%#06x role=%s peers=%u psf=%u mif=%u tx_ok=%u tx_fail=%u last_st=%u dwell=%u/%u oc_tx=%u af_rx=%u act_rx=%u tx=%u rx=%u drop=%u iokit=%u hb=%u hbt=%u mac=..%02x:%02x\",\n"
            "\t\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, awdl_tx_enabled() ? 1 : 0, awdl_ipv6_ready ? 1 : 0,\n"
            "\t\t\t    st.chan, st.freq, vayu_awdl_f47_chan_to_opclass(st.chan),\n"
            "\t\t\t    st.is_master ? \"master\" : \"slave\",\n"
            "\t\t\t    st.peer_count, st.psf_tx, st.mif_tx, awdl_mgmt_tx_ok, awdl_mgmt_tx_fail,\n"
            "\t\t\t    last_st, d_ok, d_req, oc_tx, st.af_rx, act_rx,\n"
            "\t\t\t    st.data_tx, st.data_rx, st.data_drop,\n"
            "\t\t\t    iokit_ok ? 1U : 0U, hb_run ? 1U : 0U, hb_ticks,\n"
            "\t\t\t    st.mac[4], st.mac[5]);\n"
            "\t\t} else {\n"
            "\t\t\tsnprintf(buf, sizeof(buf),\n"
            "\t\t\t    \"on=%u up=%u ch=%u role=%s peers=%u psf_tx=%u mif_tx=%u af_rx=%u tx=%u rx=%u drop=%u err=%u iokit=%u hb=%u hbt=%u mac=..%02x:%02x\",\n"
            "\t\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, st.chan,\n"
            "\t\t\t    st.is_master ? \"master\" : \"slave\",\n"
            "\t\t\t    st.peer_count, st.psf_tx, st.mif_tx, st.af_rx,\n"
            "\t\t\t    st.data_tx, st.data_rx, st.data_drop, st.mgmt_tx_err,\n"
            "\t\t\t    iokit_ok ? 1U : 0U, hb_run ? 1U : 0U, hb_ticks,\n"
            "\t\t\t    st.mac[4], st.mac[5]);\n"
            "\t\t}\n"
            "\t\treturn SYSCTL_OUT(req, buf, strlen(buf) + 1);\n"
            "\t}"
        )
    src = replace_once(src, ctl_anchor, ctl_new, f"{target} awdl_ctl_sysctl", path)

    write_if_changed(path, src, dry_run, stats)


def install_headers(tree: str, proto_src: str, dry_run: bool, stats: dict) -> None:
    logic_src = os.path.join(SCRIPT_DIR, "vayu_awdl_f47_logic.h")
    if not os.path.isfile(logic_src):
        raise RuntimeError(f"Missing sibling header: {logic_src}")
    logic_dst = os.path.join(tree, "bsd/sys/vayu_awdl_f47_logic.h")
    write_if_changed(logic_dst, open(logic_src, "r", encoding="utf-8").read(), dry_run, stats)

    proto_dst = os.path.join(tree, "bsd/sys/vayu_wifi_awdl_proto.h")
    if not os.path.isfile(proto_dst):
        if proto_src and os.path.isfile(proto_src):
            proto_txt = open(proto_src, "r", encoding="utf-8").read()
        else:
            proto_txt = EMBEDDED_AWDL_PROTO_H
        write_if_changed(proto_dst, proto_txt, dry_run, stats)
    else:
        check_braces(proto_dst, open(proto_dst, "r", encoding="utf-8").read())
        stats["unchanged"].append(proto_dst)


def main() -> int:
    ap = argparse.ArgumentParser(description="Apply Track F47-03 AWDL 5 GHz + 0x7006 + Parity patch")
    ap.add_argument("tree", help="Root of i16-f12/tree, vayu-shared, or mac-f12/tree")
    ap.add_argument("--target", choices=["auto", "i16", "i27", "mac13"], default="auto")
    ap.add_argument("--proto-src", default="", help="Optional path to vayu_wifi_awdl_proto.h")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    tree = os.path.abspath(args.tree)
    target = detect_target(tree) if args.target == "auto" else args.target
    stats = {"modified": [], "unchanged": []}

    install_headers(tree, args.proto_src, args.dry_run, stats)
    patch_awdl_h(tree, args.dry_run, stats)
    patch_sta_h(tree, args.dry_run, stats)
    patch_scan_h(tree, args.dry_run, stats)
    patch_sta_c(tree, args.dry_run, stats)
    patch_scan_c(tree, args.dry_run, stats)
    patch_wmi_c(tree, args.dry_run, stats)
    patch_ap_c(tree, target, args.dry_run, stats)
    if target == "i16":
        patch_awdl_c_i16(tree, args.dry_run, stats)
    else:
        patch_awdl_c_parity(tree, target, args.dry_run, stats)

    mode = "DRY-RUN" if args.dry_run else "APPLIED"
    print(f"[F47-03] {mode} target={target} tree={tree}: "
          f"{len(stats['modified'])} modified, {len(stats['unchanged'])} unchanged (all brace-checked)")
    for p in stats["modified"]:
        print(f"  M {os.path.relpath(p, tree)}")
    return 0


EMBEDDED_AWDL_PROTO_H = r'''/*
 * vayu_wifi_awdl_proto.h -- Pure-C Apple AWDL protocol engine (Action Frames, Election,
 * Peer Table, and IPv6 LLC/SNAP data encap/decap) for HakiOS vayu (WCN3990).
 *
 * Wire formats cross-checked against Apple 802.11 AWDL & seemoo-lab/owl:
 *  - Action Frame (PSF subtype 0x00 / MIF subtype 0x03):
 *      24B 802.11 Action hdr (fc=0x00d0, DA=ff:.., SA=awdl_mac, BSSID=00:25:00:ff:94:73)
 *    +  4B Vendor Action hdr (0x7f, 00:17:f2)
 *    + 12B AWDL Fixed Header (type=0x08, ver=0x10, subtype, rsvd=0, phy_tx, target_tx)
 *    + TLVs:
 *        0x04 Synchronization Parameters (71B: 33B header incl. ap_alignment + 6B chanseq + 16x2B)
 *        0x05 Election Parameters v1 (21B)
 *        0x17 Election Parameters v2 (32B: iOS 16+ master/sync/counters/metrics)
 *        0x07 Channel Sequence (38B: 6B header + 16x2B OPCLASS slots)
 *        0x0c Data Path State (16B)
 *        0x10 Synchronization Tree (6B master / 12B slave)
 *        0x15 Version (2B: 0x10 v1.0, 0x02 iOS)
 *  - Data Frame (IPv6 fe80:: / ff02::fb mDNS over AWDL):
 *      24B 802.11 Data hdr (fc=0x0008, ToDS=0/FromDS=0, A1=DA, A2=SA, A3=00:25:00:ff:94:73)
 *    +  8B Apple AWDL LLC/SNAP (aa:aa:03:00:17:f2:08:00)
 *    +  8B AWDL Data hdr (03 04 <seq LE16> 00 00 <ethertype BE16>)
 *    +  Payload (<= 1484B MTU)
 *
 * Supports WCN3990 RX decap modes: DECAP_RAW (0), DECAP_NATIVE_WIFI (1), and DECAP_8023 (3).
 * Zero kernel-only dependencies; compiled directly in both XNU and host C11 unit tests.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _SYS_VAYU_WIFI_AWDL_PROTO_H_
#define _SYS_VAYU_WIFI_AWDL_PROTO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define AWDL_PROTO_MAX_PEERS            16U
#define AWDL_PROTO_MTU                  1484U
#define AWDL_PROTO_ETHER_HDR_LEN        14U
#define AWDL_PROTO_PEER_EXPIRE_MS       6000U

/* 802.11 / Apple AWDL wire constants */
#define AWDL_PROTO_ACTION_VENDOR        0x7fU
#define AWDL_PROTO_TYPE                 0x08U
#define AWDL_PROTO_VERSION_1_0          0x10U
#define AWDL_PROTO_SUBTYPE_PSF          0x00U
#define AWDL_PROTO_SUBTYPE_MIF          0x03U

#define AWDL_PROTO_TLV_SYNC_PARAMS      0x04U
#define AWDL_PROTO_TLV_ELECTION_V1      0x05U
#define AWDL_PROTO_TLV_CHANSEQ          0x07U
#define AWDL_PROTO_TLV_DATAPATH         0x0cU
#define AWDL_PROTO_TLV_SYNCTREE         0x10U
#define AWDL_PROTO_TLV_ARPA             0x14U
#define AWDL_PROTO_TLV_VERSION          0x15U
#define AWDL_PROTO_TLV_ELECTION_V2      0x17U

#define AWDL_PROTO_CHAN_ENC_LEGACY      0x00U
#define AWDL_PROTO_CHAN_ENC_OPCLASS     0x01U

/* WCN3990 HTT RX decap modes (vayu_wifi_scan.c) */
#define AWDL_PROTO_DECAP_RAW            0U
#define AWDL_PROTO_DECAP_NATIVE_WIFI    1U
#define AWDL_PROTO_DECAP_ETH2           2U
#define AWDL_PROTO_DECAP_8023           3U

static const uint8_t awdl_proto_bssid[6] = { 0x00, 0x25, 0x00, 0xff, 0x94, 0x73 };
static const uint8_t awdl_proto_oui[3]   = { 0x00, 0x17, 0xf2 };
static const uint8_t awdl_proto_bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
static const uint8_t awdl_proto_snap[8]  = { 0xaa, 0xaa, 0x03, 0x00, 0x17, 0xf2, 0x08, 0x00 };

struct awdl_proto_peer {
	bool     used;
	uint8_t  mac[6];
	uint8_t  master_addr[6];
	uint8_t  sync_addr[6];
	uint32_t master_metric;
	uint32_t self_metric;
	uint32_t master_counter;
	uint32_t distance;
	int16_t  rssi;
	uint8_t  channel;
	uint8_t  version;
	uint8_t  device_class;
	uint16_t aw_seq;
	uint64_t last_ms;
};

struct awdl_proto_state {
	uint8_t  mac[6];
	uint8_t  master_addr[6];
	uint8_t  sync_addr[6];
	uint8_t  chan;
	uint16_t freq;
	bool     is_master;
	uint32_t self_metric;
	uint32_t master_metric;
	uint32_t self_counter;
	uint32_t master_counter;
	uint32_t distance;
	uint32_t election_id;
	uint16_t aw_seq;
	uint16_t data_seq;
	struct awdl_proto_peer peers[AWDL_PROTO_MAX_PEERS];
};

struct awdl_proto_parsed_af {
	uint8_t  subtype;
	uint8_t  version;
	uint8_t  sa[6];
	uint8_t  bssid[6];
	uint32_t phy_tx_time;
	uint32_t target_tx_time;
	uint8_t  master_addr[6];
	uint8_t  sync_addr[6];
	uint32_t master_metric;
	uint32_t self_metric;
	uint32_t master_counter;
	uint32_t distance;
	uint16_t election_id;
	uint16_t aw_seq;
	uint8_t  channel;
	uint8_t  peer_version;
	uint8_t  device_class;
	bool     has_sync;
	bool     has_elec_v1;
	bool     has_elec_v2;
	bool     has_chanseq;
	bool     has_datapath;
	bool     has_version;
};

static inline uint16_t
awdl_proto_rd16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t
awdl_proto_rd32(const uint8_t *p)
{
	return (uint32_t)awdl_proto_rd16(p) | ((uint32_t)awdl_proto_rd16(p + 2) << 16);
}

static inline uint8_t *
awdl_proto_put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xffU);
	p[1] = (uint8_t)(v >> 8);
	return p + 2;
}

static inline uint8_t *
awdl_proto_put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffU);
	p[1] = (uint8_t)((v >> 8) & 0xffU);
	p[2] = (uint8_t)((v >> 16) & 0xffU);
	p[3] = (uint8_t)(v >> 24);
	return p + 4;
}

static inline uint16_t
awdl_proto_chan_to_freq(uint8_t ch)
{
	if (ch >= 1U && ch <= 13U) return (uint16_t)(2407U + (uint16_t)ch * 5U);
	if (ch == 14U) return 2484U;
	if (ch >= 36U && ch <= 165U) return (uint16_t)(5000U + (uint16_t)ch * 5U);
	return 2437U;
}

static inline uint8_t
awdl_proto_freq_to_chan(uint32_t freq)
{
	if (freq >= 2412U && freq <= 2472U) return (uint8_t)((freq - 2407U) / 5U);
	if (freq == 2484U) return 14U;
	if (freq >= 5180U && freq <= 5825U) return (uint8_t)((freq - 5000U) / 5U);
	return 0U;
}

/* OPCLASS channel encoding (2 bytes: [chan, opclass]), used by iOS 13..16+ AWDL. */
static inline uint16_t
awdl_proto_chan_encode_opclass(uint8_t ch)
{
	uint8_t opclass = 81U;  /* 2.4 GHz 20 MHz (ch 1..13) */
	if (ch >= 36U && ch <= 48U) {
		opclass = 115U; /* 5 GHz UNII-1 20 MHz */
	} else if (ch >= 149U && ch <= 165U) {
		opclass = 124U; /* 5 GHz UNII-3 20 MHz */
	} else if (ch > 14U) {
		opclass = 118U; /* 5 GHz mid-band */
	}
	return (uint16_t)((uint16_t)ch | ((uint16_t)opclass << 8));
}

static inline uint8_t
awdl_proto_chan_decode(uint16_t slot, uint8_t enc)
{
	if (slot == 0U) {
		return 0U;
	}
	if (enc == AWDL_PROTO_CHAN_ENC_OPCLASS) {
		return (uint8_t)(slot & 0xffU);
	}
	/* Legacy encoding: low byte flags (0x10/0x20), high byte channel */
	return (uint8_t)(slot >> 8);
}

static inline void
awdl_proto_state_init(struct awdl_proto_state *st, const uint8_t mac[6], uint8_t social_chan)
{
	memset(st, 0, sizeof(*st));
	if (mac != NULL) {
		memcpy(st->mac, mac, 6);
	}
	memcpy(st->master_addr, st->mac, 6);
	memcpy(st->sync_addr, st->mac, 6);
	st->chan = (social_chan == 6U || social_chan == 44U || social_chan == 149U) ? social_chan : 6U;
	st->freq = awdl_proto_chan_to_freq(st->chan);
	st->is_master = true;
	st->self_metric = 60U;
	st->master_metric = 60U;
}

static inline uint8_t *
awdl_proto_put_tlv(uint8_t *p, uint8_t *end, uint8_t type, const void *val, uint16_t len)
{
	if (p == NULL || (size_t)(end - p) < (size_t)len + 3U) {
		return NULL;
	}
	p[0] = type;
	p[1] = (uint8_t)(len & 0xffU);
	p[2] = (uint8_t)(len >> 8);
	if (len != 0U && val != NULL) {
		memcpy(p + 3, val, len);
	}
	return p + 3 + len;
}

/*
 * Build a spec-compliant Apple AWDL Vendor Action Frame (PSF=0x00 or MIF=0x03).
 * Returns total 802.11 frame length in bytes, or 0 on insufficient buffer capacity.
 */
static inline uint32_t
awdl_proto_build_af(struct awdl_proto_state *st, uint8_t *buf, uint32_t cap,
    uint8_t subtype, uint32_t now_tu)
{
	uint8_t *p = buf, *end = buf + cap;
	uint16_t ch_enc, aw_seq;

	if (st == NULL || buf == NULL || cap < 280U) {
		return 0U;
	}
	memset(buf, 0, cap);
	aw_seq = ++st->aw_seq;
	ch_enc = awdl_proto_chan_encode_opclass(st->chan);

	/* 24B 802.11 Mgmt Action header */
	p[0] = 0xd0U;
	p[1] = 0x00U;
	memcpy(p + 4, awdl_proto_bcast, 6);     /* addr1 = broadcast */
	memcpy(p + 10, st->mac, 6);             /* addr2 = our awdl0 MAC */
	memcpy(p + 16, awdl_proto_bssid, 6);    /* addr3 = 00:25:00:ff:94:73 */
	p += 24;

	/* 4B Vendor Action OUI + 12B AWDL Fixed Header */
	*p++ = AWDL_PROTO_ACTION_VENDOR;
	memcpy(p, awdl_proto_oui, 3);
	p += 3;
	*p++ = AWDL_PROTO_TYPE;
	*p++ = AWDL_PROTO_VERSION_1_0;
	*p++ = subtype;
	*p++ = 0x00U;
	p = awdl_proto_put32(p, now_tu);        /* phy_tx_time */
	p = awdl_proto_put32(p, now_tu);        /* target_tx_time */

	/* TLV 0x04: Synchronization Parameters (71 bytes: exact seemoo-lab/owl wire.h layout) */
	{
		uint8_t sync[71];
		memset(sync, 0, sizeof(sync));
		sync[0] = st->chan;                     /* next_aw_channel */
		sync[1] = 16U; sync[2] = 0U;            /* tx_down_counter = 16 TU */
		sync[3] = st->chan;                     /* master_channel */
		sync[4] = 0U;                           /* guard_time */
		sync[5] = 16U; sync[6] = 0U;            /* aw_period = 16 TU */
		sync[7] = 110U; sync[8] = 0U;           /* af_period = 110 TU */
		sync[9] = 0x00U; sync[10] = 0x18U;      /* awdl_flags */
		sync[11] = 16U; sync[12] = 0U;          /* aw_ext_len */
		sync[13] = 16U; sync[14] = 0U;          /* aw_com_len */
		sync[15] = 16U; sync[16] = 0U;          /* remaining_aw_len */
		sync[17] = 3U; sync[18] = 3U; sync[19] = 3U; sync[20] = 3U;
		memcpy(sync + 21, st->master_addr, 6);  /* master_addr */
		sync[27] = 4U;                          /* presence_mode = 4 */
		sync[28] = 0U;                          /* reserved */
		sync[29] = (uint8_t)(aw_seq & 0xffU);
		sync[30] = (uint8_t)(aw_seq >> 8);
		sync[31] = 0U; sync[32] = 0U;           /* ap_alignment (LE16) */
		/* Embedded 6-byte chanseq header at offset 33..38 */
		sync[33] = 15U;                         /* count - 1 = 15 (16 slots) */
		sync[34] = AWDL_PROTO_CHAN_ENC_OPCLASS; /* OPCLASS encoding */
		sync[35] = 0U;                          /* duplicate count */
		sync[36] = 3U;                          /* step count */
		sync[37] = 0xffU; sync[38] = 0xffU;     /* fill channel = repeat */
		/* 16 x 2B OPCLASS channel slots at offset 39..70 */
		for (unsigned s = 0; s < 16U; s++) {
			uint16_t sv = (s < 4U || (s >= 8U && s < 12U)) ? ch_enc : 0U;
			sync[39 + s * 2U] = (uint8_t)(sv & 0xffU);
			sync[39 + s * 2U + 1U] = (uint8_t)(sv >> 8);
		}
		p = awdl_proto_put_tlv(p, end, AWDL_PROTO_TLV_SYNC_PARAMS, sync, sizeof(sync));
	}

	/* TLV 0x05: Election Parameters v1 (21 bytes) */
	{
		uint8_t e1[21];
		uint8_t *q = e1;
		memset(e1, 0, sizeof(e1));
		*q++ = 0U;                              /* flags */
		q = awdl_proto_put16(q, (uint16_t)st->election_id);
		*q++ = (uint8_t)st->distance;
		*q++ = 0U;                              /* unknown */
		memcpy(q, st->master_addr, 6); q += 6;
		q = awdl_proto_put32(q, st->master_metric);
		q = awdl_proto_put32(q, st->self_metric);
		(void)awdl_proto_put16(q, 0U);          /* pad */
		p = awdl_proto_put_tlv(p, end, AWDL_PROTO_TLV_ELECTION_V1, e1, sizeof(e1));
	}

	/* TLV 0x17: Election Parameters v2 (32 bytes, modern iOS 16+) */
	{
		uint8_t e2[32];
		uint8_t *q = e2;
		memset(e2, 0, sizeof(e2));
		memcpy(q, st->master_addr, 6); q += 6;  /* top_master_addr */
		memcpy(q, st->sync_addr, 6); q += 6;    /* sync_addr */
		q = awdl_proto_put32(q, st->master_counter);
		q = awdl_proto_put32(q, st->distance);
		q = awdl_proto_put32(q, st->master_metric);
		q = awdl_proto_put32(q, st->self_metric);
		q = awdl_proto_put32(q, st->self_counter);
		p = awdl_proto_put_tlv(p, end, AWDL_PROTO_TLV_ELECTION_V2, e2, sizeof(e2));
	}

	/* TLV 0x07: Channel Sequence (38 bytes: 6B header + 16x2B OPCLASS slots) */
	{
		uint8_t cseq[38];
		memset(cseq, 0, sizeof(cseq));
		cseq[0] = 15U;
		cseq[1] = AWDL_PROTO_CHAN_ENC_OPCLASS;
		cseq[2] = 0U;
		cseq[3] = 3U;
		cseq[4] = 0xffU; cseq[5] = 0xffU;
		for (unsigned s = 0; s < 16U; s++) {
			uint16_t sv = (s < 4U || (s >= 8U && s < 12U)) ? ch_enc : 0U;
			cseq[6 + s * 2U] = (uint8_t)(sv & 0xffU);
			cseq[6 + s * 2U + 1U] = (uint8_t)(sv >> 8);
		}
		p = awdl_proto_put_tlv(p, end, AWDL_PROTO_TLV_CHANSEQ, cseq, sizeof(cseq));
	}

	/* TLV 0x0c: Data Path State (16 bytes) */
	{
		uint8_t dp[16];
		memset(dp, 0, sizeof(dp));
		dp[0] = 0x03U; dp[1] = 0x80U;
		dp[2] = 'U'; dp[3] = 'S'; dp[4] = 0x04U;
		dp[5] = (st->chan == 6U) ? 0x01U : (st->chan == 44U ? 0x02U : 0x04U);
		memcpy(dp + 8, st->mac, 6);
		p = awdl_proto_put_tlv(p, end, AWDL_PROTO_TLV_DATAPATH, dp, sizeof(dp));
	}

	/* TLV 0x10: Synchronization Tree (6B when master, 12B when slave) */
	if (st->is_master) {
		p = awdl_proto_put_tlv(p, end, AWDL_PROTO_TLV_SYNCTREE, st->master_addr, 6U);
	} else {
		uint8_t tree[12];
		memcpy(tree, st->master_addr, 6);
		memcpy(tree + 6, st->mac, 6);
		p = awdl_proto_put_tlv(p, end, AWDL_PROTO_TLV_SYNCTREE, tree, 12U);
	}

	/* TLV 0x15: Version (2 bytes: v1.0, device_class=iOS 0x02) */
	{
		uint8_t ver[2] = { AWDL_PROTO_VERSION_1_0, 0x02U };
		p = awdl_proto_put_tlv(p, end, AWDL_PROTO_TLV_VERSION, ver, sizeof(ver));
	}

	return p != NULL ? (uint32_t)(p - buf) : 0U;
}

/* Parse an incoming 802.11 Apple AWDL Action Frame (starting at 802.11 MAC header). */
static inline bool
awdl_proto_parse_af(const uint8_t *f, uint32_t flen, uint8_t rx_chan_hint,
    struct awdl_proto_parsed_af *out)
{
	const uint8_t *body, *end;

	if (f == NULL || out == NULL || flen < 40U) {
		return false;
	}
	if ((f[0] & 0xfcU) != 0xd0U) {          /* Mgmt Action */
		return false;
	}
	if (f[24] != AWDL_PROTO_ACTION_VENDOR) {
		return false;
	}
	if (memcmp(f + 25, awdl_proto_oui, 3) != 0) {
		return false;
	}
	if (f[28] != AWDL_PROTO_TYPE) {
		return false;
	}
	uint8_t subtype = f[30];
	if (subtype != AWDL_PROTO_SUBTYPE_PSF && subtype != AWDL_PROTO_SUBTYPE_MIF) {
		return false;
	}

	memset(out, 0, sizeof(*out));
	out->version = f[29];
	out->subtype = subtype;
	memcpy(out->sa, f + 10, 6);
	memcpy(out->bssid, f + 16, 6);
	memcpy(out->master_addr, out->sa, 6);
	memcpy(out->sync_addr, out->sa, 6);
	out->phy_tx_time = awdl_proto_rd32(f + 32);
	out->target_tx_time = awdl_proto_rd32(f + 36);
	out->channel = rx_chan_hint != 0U ? rx_chan_hint : 6U;

	body = f + 40;
	end = f + flen;
	while (body + 3 <= end) {
		uint8_t t = body[0];
		uint16_t l = awdl_proto_rd16(body + 1);
		body += 3;
		if (body + l > end) {
			break;
		}
		if (t == AWDL_PROTO_TLV_SYNC_PARAMS && l >= 27U) {
			out->has_sync = true;
			if (body[3] != 0U) out->channel = body[3];
			else if (body[0] != 0U) out->channel = body[0];
			if (!out->has_elec_v2) {
				memcpy(out->master_addr, body + 21, 6);
			}
			if (l >= 31U) {
				out->aw_seq = awdl_proto_rd16(body + 29);
			}
		} else if (t == AWDL_PROTO_TLV_ELECTION_V1 && l >= 19U) {
			out->has_elec_v1 = true;
			out->election_id = awdl_proto_rd16(body + 1);
			if (!out->has_elec_v2) {
				out->distance = body[3];
				memcpy(out->master_addr, body + 5, 6);
				out->master_metric = awdl_proto_rd32(body + 11);
				out->self_metric = awdl_proto_rd32(body + 15);
			}
		} else if (t == AWDL_PROTO_TLV_ELECTION_V2 && l >= 28U) {
			/* Modern iOS 16 Election v2 takes precedence over v1 */
			out->has_elec_v2 = true;
			memcpy(out->master_addr, body, 6);
			memcpy(out->sync_addr, body + 6, 6);
			out->master_counter = awdl_proto_rd32(body + 12);
			out->distance = awdl_proto_rd32(body + 16);
			out->master_metric = awdl_proto_rd32(body + 20);
			out->self_metric = awdl_proto_rd32(body + 24);
		} else if (t == AWDL_PROTO_TLV_CHANSEQ && l >= 8U) {
			out->has_chanseq = true;
			uint8_t enc = body[1];
			uint8_t ch = awdl_proto_chan_decode(awdl_proto_rd16(body + 6), enc);
			if (ch != 0U && !out->has_sync) {
				out->channel = ch;
			}
		} else if (t == AWDL_PROTO_TLV_DATAPATH && l >= 14U) {
			out->has_datapath = true;
		} else if (t == AWDL_PROTO_TLV_VERSION && l >= 2U) {
			out->has_version = true;
			out->peer_version = body[0];
			out->device_class = body[1];
		}
		body += l;
	}
	return true;
}

/* Run Apple AWDL master election across active peers (expires stale peers > 6000ms). */
static inline uint32_t
awdl_proto_run_election(struct awdl_proto_state *st, uint64_t now_ms)
{
	uint8_t best_addr[6];
	uint8_t best_sync[6];
	uint32_t best_metric = st->self_metric;
	uint32_t best_counter = st->self_counter;
	uint32_t best_dist = 0U;
	bool self_wins = true;
	uint32_t active = 0U;

	memcpy(best_addr, st->mac, 6);
	memcpy(best_sync, st->mac, 6);
	for (unsigned i = 0; i < AWDL_PROTO_MAX_PEERS; i++) {
		struct awdl_proto_peer *pr = &st->peers[i];
		if (!pr->used) {
			continue;
		}
		if (now_ms >= pr->last_ms && now_ms - pr->last_ms > AWDL_PROTO_PEER_EXPIRE_MS) {
			pr->used = false;
			continue;
		}
		active++;
		if (pr->master_metric > best_metric ||
		    (pr->master_metric == best_metric && memcmp(pr->master_addr, best_addr, 6) > 0)) {
			best_metric = pr->master_metric;
			best_counter = pr->master_counter;
			memcpy(best_addr, pr->master_addr, 6);
			memcpy(best_sync, pr->mac, 6);
			best_dist = pr->distance + 1U;
			self_wins = false;
		}
	}
	memcpy(st->master_addr, best_addr, 6);
	memcpy(st->sync_addr, self_wins ? st->mac : best_sync, 6);
	st->master_metric = best_metric;
	st->master_counter = best_counter;
	st->distance = self_wins ? 0U : best_dist;
	st->is_master = self_wins;
	return active;
}

/* Insert or update a peer from a parsed Action Frame; returns true if peer is newly discovered. */
static inline bool
awdl_proto_peer_update(struct awdl_proto_state *st, const struct awdl_proto_parsed_af *af,
    int16_t rssi, uint64_t now_ms, uint32_t *active_out)
{
	int slot = -1;
	int oldest_slot = 0;
	uint64_t oldest_ms = UINT64_MAX;
	bool is_new = false;

	if (memcmp(af->sa, st->mac, 6) == 0) {
		uint32_t active = awdl_proto_run_election(st, now_ms);
		if (active_out != NULL) *active_out = active;
		return false;
	}
	for (unsigned i = 0; i < AWDL_PROTO_MAX_PEERS; i++) {
		if (st->peers[i].used && memcmp(st->peers[i].mac, af->sa, 6) == 0) {
			slot = (int)i;
			break;
		}
		if (!st->peers[i].used && slot < 0) {
			slot = (int)i;
		}
		if (st->peers[i].used && st->peers[i].last_ms < oldest_ms) {
			oldest_ms = st->peers[i].last_ms;
			oldest_slot = (int)i;
		}
	}
	if (slot < 0) {
		/* Table full: evict least-recently-heard peer */
		slot = oldest_slot;
		st->peers[slot].used = false;
	}
	is_new = !st->peers[slot].used;
	st->peers[slot].used = true;
	memcpy(st->peers[slot].mac, af->sa, 6);
	memcpy(st->peers[slot].master_addr, af->master_addr, 6);
	memcpy(st->peers[slot].sync_addr, af->sync_addr, 6);
	st->peers[slot].master_metric = af->master_metric != 0U ? af->master_metric : 60U;
	st->peers[slot].self_metric = af->self_metric != 0U ? af->self_metric : 60U;
	st->peers[slot].master_counter = af->master_counter;
	st->peers[slot].distance = af->distance;
	st->peers[slot].rssi = rssi;
	st->peers[slot].channel = af->channel != 0U ? af->channel : 6U;
	st->peers[slot].version = af->peer_version;
	st->peers[slot].device_class = af->device_class;
	st->peers[slot].aw_seq = af->aw_seq;
	st->peers[slot].last_ms = now_ms;

	uint32_t active = awdl_proto_run_election(st, now_ms);
	if (active_out != NULL) *active_out = active;
	return is_new;
}

/*
 * Encapsulate an Ethernet frame (e.g. IPv6 0x86dd) into an 802.11 Apple AWDL Data frame:
 *   24B 802.11 Data (ToDS=0/FromDS=0) + 8B Apple LLC/SNAP + 8B AWDL Data hdr + payload.
 * Returns total 802.11 frame length, or 0 on error.
 */
static inline uint32_t
awdl_proto_encap_eth(struct awdl_proto_state *st, const uint8_t *eth, uint32_t eth_len,
    uint8_t *out80211, uint32_t out_cap)
{
	uint32_t payload_len;
	uint16_t etype, dseq;
	uint8_t *p;

	if (st == NULL || eth == NULL || out80211 == NULL ||
	    eth_len <= AWDL_PROTO_ETHER_HDR_LEN ||
	    eth_len > AWDL_PROTO_ETHER_HDR_LEN + AWDL_PROTO_MTU) {
		return 0U;
	}
	payload_len = eth_len - AWDL_PROTO_ETHER_HDR_LEN;
	if (40U + payload_len > out_cap) {
		return 0U;
	}
	etype = (uint16_t)(((uint16_t)eth[12] << 8) | eth[13]);
	dseq = ++st->data_seq;

	memset(out80211, 0, 40U);
	out80211[0] = 0x08U; out80211[1] = 0x00U;       /* Data, IBSS/P2P */
	memcpy(out80211 + 4, eth, 6);                   /* A1 = DA */
	memcpy(out80211 + 10, st->mac, 6);              /* A2 = SA (awdl0 MAC) */
	memcpy(out80211 + 16, awdl_proto_bssid, 6);     /* A3 = 00:25:00:ff:94:73 */
	p = out80211 + 24;
	memcpy(p, awdl_proto_snap, 8);
	p += 8;
	p[0] = 0x03U; p[1] = 0x04U;                     /* AWDL Data magic/version */
	p[2] = (uint8_t)(dseq & 0xffU);
	p[3] = (uint8_t)(dseq >> 8);
	p[4] = 0x00U; p[5] = 0x00U;
	p[6] = (uint8_t)(etype >> 8);                   /* EtherType BE16 (0x86dd) */
	p[7] = (uint8_t)(etype & 0xffU);
	p += 8;
	memcpy(p, eth + AWDL_PROTO_ETHER_HDR_LEN, payload_len);
	return 40U + payload_len;
}

/*
 * Decapsulate an incoming WCN3990 frame (DECAP_RAW=0, DECAP_NATIVE_WIFI=1, or DECAP_8023=3)
 * carrying Apple AWDL LLC/SNAP (aa:aa:03:00:17:f2:08:00) into an Ethernet frame.
 * Returns total Ethernet length (>14) if matched and decapsulated, or 0 if not an AWDL frame
 * (so non-AWDL en0 frames pass through untouched!).
 */
static inline uint32_t
awdl_proto_decap_80211(const uint8_t *f, uint32_t len, uint32_t decap, uint32_t hdr,
    uint8_t *eth_out, uint32_t eth_cap, uint16_t *etype_out, uint16_t *dseq_out)
{
	const uint8_t *da, *sa, *snap, *body;
	uint32_t blen;
	uint16_t etype, dseq;

	if (f == NULL || eth_out == NULL) {
		return 0U;
	}
	if (decap == AWDL_PROTO_DECAP_RAW || decap == AWDL_PROTO_DECAP_NATIVE_WIFI) {
		if (hdr < 24U || len < hdr + 16U || (f[0] & 0x0cU) != 0x08U) {
			return 0U;
		}
		snap = f + hdr;
		if (memcmp(snap, awdl_proto_snap, 8) != 0) {
			return 0U;
		}
		da = f + 4;
		sa = f + 10;
	} else if (decap == AWDL_PROTO_DECAP_8023) {
		if (hdr != 14U || len < 14U + 16U) {
			return 0U;
		}
		snap = f + 14;
		if (memcmp(snap, awdl_proto_snap, 8) != 0) {
			return 0U;
		}
		da = f;
		sa = f + 6;
	} else {
		return 0U;
	}

	/* Verify AWDL Data header: 8B after LLC/SNAP; magic bytes 03 04 or version 03 xx */
	if (snap[8] != 0x03U) {
		return 0U;
	}
	dseq = awdl_proto_rd16(snap + 10);
	etype = (uint16_t)(((uint16_t)snap[14] << 8) | snap[15]);
	body = snap + 16;
	blen = len - (uint32_t)(body - f);
	if (blen == 0U || blen > AWDL_PROTO_MTU || AWDL_PROTO_ETHER_HDR_LEN + blen > eth_cap) {
		return 0U;
	}

	memcpy(eth_out, da, 6);
	memcpy(eth_out + 6, sa, 6);
	eth_out[12] = (uint8_t)(etype >> 8);
	eth_out[13] = (uint8_t)(etype & 0xffU);
	memcpy(eth_out + AWDL_PROTO_ETHER_HDR_LEN, body, blen);
	if (etype_out != NULL) *etype_out = etype;
	if (dseq_out != NULL) *dseq_out = dseq;
	return AWDL_PROTO_ETHER_HDR_LEN + blen;
}

#endif /* _SYS_VAYU_WIFI_AWDL_PROTO_H_ */
'''


if __name__ == "__main__":
    sys.exit(main())

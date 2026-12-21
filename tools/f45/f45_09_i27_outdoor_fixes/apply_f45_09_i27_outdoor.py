#!/usr/bin/env python3
"""
apply_f45_09_i27_outdoor.py — Clean, brace-checked, 2-pass idempotent kernel patcher
for HakiOS iOS 27 (XNU 12377 / macbuild:/Volumes/VladBuild/home/hakios-build/vayu-shared)
Track F45-09: Port proven f41-04 outdoor Wi-Fi link-loss, cellular failover/voice CSFB,
and safe idle power-save fixes to iOS 27.

All new behavior is strictly opt-in (default OFF = 0) behind three explicit boot-args:
  - vayu_wifi_linkloss=1   (unicast-only TX slot tracking, IFF_RUNNING sync on wireless en0,
                            en0 route/IPv4 flush under vayu_wifi_dhcp=2, WMI disconnect
                            filtering + BMISS vdev params 10/25, silence/TX-fail link loss)
  - vayu_cell27_outdoor=1  (pdp_ip0 stale en0/en2 default-route eviction when en0 is down,
                            WDS sub_done reset, WDS 0x0022 DISCONNECTED auto-reconnect,
                            DATA_FAILED 10s PSS recovery, voice 15s CSFB dial timeout +
                            timeout verify, NAS cs_attach_state == 2 CS+PS re-attach)
  - vayu_i27_power_save=1  (GPU idle 257 MHz / 400 ms / screen-off 1 Hz poll, L3 low row 0,
                            USB unplugged 200 ms, Wi-Fi PS + AWDL screen-off pause, adaptive
                            GLINK/IPA/HTC/NFC/voice idle poll backoff, display_off_intf +
                            touch_off_hz=5, screen-off cpufreq busy_floor relaxation;
                            ZERO PMIC writes)

Usage:
  python3 apply_f45_09_i27_outdoor.py --tree /Volumes/VladBuild/home/hakios-build/vayu-shared --check
  python3 apply_f45_09_i27_outdoor.py --tree /Volumes/VladBuild/home/hakios-build/vayu-shared
"""
from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def count_c_balance(text: str) -> tuple[int, int, int]:
    """Count {}, (), [] balance ignoring C strings, char literals, and comments."""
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
    """Apply (name, marker, target, replacement) edits idempotently with brace verification."""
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


def install_header(tree: Path, dry_run: bool) -> tuple[int, int]:
    src = HERE / "vayu_i27_outdoor_f45_logic.h"
    dst = tree / "bsd" / "sys" / "vayu_i27_outdoor_f45_logic.h"
    if not src.exists():
        raise FileNotFoundError(f"Header missing next to patcher: {src}")
    want = src.read_text(encoding="utf-8")
    if count_c_balance(want) != (0, 0, 0):
        raise RuntimeError(f"Header balance check FAILED: {count_c_balance(want)}")
    if dst.exists() and dst.read_text(encoding="utf-8") == want:
        print(f"  [SKIP]  {dst.name}: already up to date")
        return 0, 1
    if not dry_run:
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dst)
    print(f"  [APPLY] {dst.name}: installed into bsd/sys/")
    return 1, 0


def build_patch_plan(tree: Path) -> list[tuple[Path, list[tuple[str, str, str, str]]]]:
    dev = tree / "bsd" / "dev"
    sys_dir = tree / "bsd" / "sys"
    plan: list[tuple[Path, list[tuple[str, str, str, str]]]] = []

    # ==================================================================
    # PART 1: Wi-Fi Link-Loss (vayu_wifi_linkloss=1, default 0)
    # ==================================================================

    # 1a. bsd/dev/hakios.net.c — sync IFF_RUNNING with physical link state
    plan.append((
        dev / "hakios.net.c",
        [
            (
                "include_f45_logic",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <pexpert/pexpert.h>\n",
                "#include <pexpert/pexpert.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n",
            ),
            (
                "linkloss_bootarg_helper",
                "hakios_net_f45_linkloss_en",
                "static struct net_if net_ifs[HAKIOS_NET_UNITS];\n",
                "static struct net_if net_ifs[HAKIOS_NET_UNITS];\n"
                "static int hakios_net_f45_linkloss_cached = -1;\n"
                "static bool\n"
                "hakios_net_f45_linkloss_en(void)\n"
                "{\n"
                "\tif (hakios_net_f45_linkloss_cached < 0) {\n"
                "\t\tuint32_t v = 0;\n"
                "\t\thakios_net_f45_linkloss_cached =\n"
                "\t\t    (PE_parse_boot_argn(\"vayu_wifi_linkloss\", &v, sizeof(v)) && v != 0) ? 1 : 0;\n"
                "\t}\n"
                "\treturn hakios_net_f45_linkloss_cached != 0;\n"
                "}\n",
            ),
            (
                "siocsifflags_sync_iff_running",
                "vayu_f45_ifnet_should_run",
                "\tcase SIOCSIFFLAGS:\n"
                "\t\t/* running whenever it is up: the link is there or it is not, nothing is switched on */\n"
                "\t\tifnet_set_flags(ifp, (ifnet_flags(ifp) & IFF_UP) ? IFF_RUNNING : 0, IFF_RUNNING);\n"
                "\t\tbreak;\n",
                "\tcase SIOCSIFFLAGS: {\n"
                "\t\t/* F45-09 (vayu_wifi_linkloss=1): IFF_RUNNING follows physical link state on wireless en0 */\n"
                "\t\tbool run = vayu_f45_ifnet_should_run(\n"
                "\t\t    hakios_net_f45_linkloss_en() && n->link != NULL && n->link->wireless,\n"
                "\t\t    (ifnet_flags(ifp) & IFF_UP) != 0, n->up);\n"
                "\t\tifnet_set_flags(ifp, run ? IFF_RUNNING : 0, IFF_RUNNING);\n"
                "\t\tbreak;\n"
                "\t}\n",
            ),
            (
                "link_state_unit_clear_iff_running",
                "F45-09: sync IFF_RUNNING on link transition",
                "\tn->up = up;\n"
                "\tprintf(\"net: en%u's link (%s) is %s\\n\", n->unit, n->link->name, up ? \"up\" : \"down\");\n"
                "\tnet_link_event(n->ifp, up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF);\n",
                "\tn->up = up;\n"
                "\tif (hakios_net_f45_linkloss_en() && n->ifp != NULL && n->link != NULL && n->link->wireless) {\n"
                "\t\t/* F45-09: sync IFF_RUNNING on link transition so configd/BSD immediately see carrier drop */\n"
                "\t\tbool run = vayu_f45_ifnet_should_run(true, (ifnet_flags(n->ifp) & IFF_UP) != 0, up);\n"
                "\t\tifnet_set_flags(n->ifp, run ? IFF_RUNNING : 0, IFF_RUNNING);\n"
                "\t}\n"
                "\tprintf(\"net: en%u's link (%s) is %s\\n\", n->unit, n->link->name, up ? \"up\" : \"down\");\n"
                "\tnet_link_event(n->ifp, up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF);\n",
            ),
        ],
    ))

    # 1b. bsd/sys/vayu_wifi_scan.h — export tx_consec_fail helpers
    plan.append((
        sys_dir / "vayu_wifi_scan.h",
        [
            (
                "export_tx_consec_fail_helpers",
                "vayu_scan_tx_consec_fail(",
                "void vayu_scan_tx_stats(uint32_t wmi_credits, uint32_t queued);\n",
                "void vayu_scan_tx_stats(uint32_t wmi_credits, uint32_t queued);\n"
                "/* F45-09 (vayu_wifi_linkloss=1): consecutive unicast STA HTT TX failures since last ACK/RX. */\n"
                "uint32_t vayu_scan_tx_consec_fail(void);\n"
                "void vayu_scan_tx_consec_fail_reset(void);\n",
            ),
        ],
    ))

    # 1c. bsd/dev/vayu_wifi_scan.c — unicast-only TX slot tracking & stale BSS pruning
    plan.append((
        dev / "vayu_wifi_scan.c",
        [
            (
                "include_f45_logic_and_sta",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <sys/vayu_wifi_scan.h>\n",
                "#include <sys/vayu_wifi_scan.h>\n"
                "#include <sys/vayu_wifi_sta.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n",
            ),
            (
                "declare_unicast_slot_tracking",
                "scan_f45_wifi_linkloss",
                "static uint32_t tx_status[8];           /* completions by the firmware's status nibble */\n",
                "static uint32_t tx_status[8];           /* completions by the firmware's status nibble */\n"
                "static volatile uint32_t tx_consec_fail;\n"
                "static bool scan_roam_fix;\n"
                "static bool scan_f45_wifi_linkloss;     /* F45-09 (vayu_wifi_linkloss=1): unicast-only TX liveness */\n"
                "static uint8_t tx_slot_vdev[TX_SLOTS];\n"
                "static uint8_t tx_slot_sta_unicast[TX_SLOTS];\n",
            ),
            (
                "parse_vayu_wifi_linkloss_in_scan_reset",
                "scan_f45_wifi_linkloss = (ll != 0);",
                "\tPE_parse_boot_argn(\"vayu_wifi_scan\", &mode, sizeof(mode));\n"
                "\tvayu_scan_mode = mode == 1 ? 1 : 0;\n",
                "\tPE_parse_boot_argn(\"vayu_wifi_scan\", &mode, sizeof(mode));\n"
                "\tvayu_scan_mode = mode == 1 ? 1 : 0;\n"
                "\t{\n"
                "\t\tuint32_t ll = 0, rf = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_wifi_linkloss\", &ll, sizeof(ll)) && ll != 0) rf = 1;\n"
                "\t\tPE_parse_boot_argn(\"vayu_wifi_roam_fix\", &rf, sizeof(rf));\n"
                "\t\tscan_roam_fix = (rf != 0);\n"
                "\t\tscan_f45_wifi_linkloss = (ll != 0);\n"
                "\t\ttx_consec_fail = 0;\n"
                "\t\tzero(tx_slot_vdev, (uint32_t)sizeof(tx_slot_vdev));\n"
                "\t\tzero(tx_slot_sta_unicast, (uint32_t)sizeof(tx_slot_sta_unicast));\n"
                "\t}\n",
            ),
            (
                "note_rx_in_ord_clears_tx_consec_fail",
                "vayu_sta_note_rx_ok()",
                "\tif (p[0] == T2H_RX_IN_ORD_PADDR_IND && len >= 8 && sc.htt_va != 0 && sc.ring_n != 0) {\n"
                "\t\thtt_in_ord(p, len, true);\n"
                "\t\tsc.in_ord_parsed = true;\n"
                "\t}\n",
                "\tif (p[0] == T2H_RX_IN_ORD_PADDR_IND && len >= 8 && sc.htt_va != 0 && sc.ring_n != 0) {\n"
                "\t\ttx_consec_fail = 0;\n"
                "\t\tif (scan_f45_wifi_linkloss) {\n"
                "\t\t\tvayu_sta_note_rx_ok();\n"
                "\t\t}\n"
                "\t\thtt_in_ord(p, len, true);\n"
                "\t\tsc.in_ord_parsed = true;\n"
                "\t}\n",
            ),
            (
                "tag_unicast_sta_slot_on_tx",
                "vayu_f45_tx_is_sta_unicast",
                "\ttx_busy[id >> 6] |= 1ULL << (id & 63);\n"
                "\tpa = tx_pool_pa + (uint64_t)id * TX_SLOT_SIZE;\n",
                "\ttx_busy[id >> 6] |= 1ULL << (id & 63);\n"
                "\ttx_slot_vdev[id] = (uint8_t)vdev;\n"
                "\ttx_slot_sta_unicast[id] = vayu_f45_tx_is_sta_unicast(vdev, f, len) ? 1U : 0U;\n"
                "\tpa = tx_pool_pa + (uint64_t)id * TX_SLOT_SIZE;\n",
            ),
            (
                "clear_slot_tags_on_send_fail",
                "tx_slot_sta_unicast[id] = 0U; /* send_fail */",
                "\t\tif (rc != VAYU_HTCC_TX_UNKNOWN) {\n"
                "\t\t\ttx_busy[id >> 6] &= ~(1ULL << (id & 63));\n"
                "\t\t}\n",
                "\t\tif (rc != VAYU_HTCC_TX_UNKNOWN) {\n"
                "\t\t\ttx_slot_vdev[id] = 0U;\n"
                "\t\t\ttx_slot_sta_unicast[id] = 0U; /* send_fail */\n"
                "\t\t\ttx_busy[id >> 6] &= ~(1ULL << (id & 63));\n"
                "\t\t}\n",
            ),
            (
                "htt_tx_compl_unicast_only_liveness",
                "sta_uc_n",
                "\tlck_mtx_lock(&tx_lock);\n"
                "\tfor (i = 0; i < n && 4 + 2 * (i + 1) <= len; i++) {\n"
                "\t\tuint32_t id = rd16(p + 4 + 2 * i);\n"
                "\n"
                "\t\tif (id < TX_SLOTS) {\n"
                "\t\t\ttx_busy[id >> 6] &= ~(1ULL << (id & 63));\n"
                "\t\t}\n"
                "\t}\n"
                "\tlck_mtx_unlock(&tx_lock);\n"
                "\ttx_done += n;\n"
                "\tif (n != 0) {\n"
                "\t\tvayu_net_tx_kick();             /* W25p: send what the pool had no room for */\n"
                "\t}\n"
                "\tif (st < 8) {\n"
                "\t\ttx_status[st] += n;\n"
                "\t}\n"
                "\tif (st != 0) {\n"
                "\t\ttx_fail += n;\n"
                "\t\tif (tx_fail <= 4 && slog != NULL) {\n"
                "\t\t\tslog(\"vayu-wifi: W25 tx: ERROR %u completion(s) status %u\\n\", n, st);\n"
                "\t\t}\n"
                "\t}\n"
                "}\n",
                "\tuint32_t sta_uc_n = 0;\n"
                "\n"
                "\tlck_mtx_lock(&tx_lock);\n"
                "\tfor (i = 0; i < n && 4 + 2 * (i + 1) <= len; i++) {\n"
                "\t\tuint32_t id = rd16(p + 4 + 2 * i);\n"
                "\n"
                "\t\tif (id < TX_SLOTS) {\n"
                "\t\t\tif (tx_slot_vdev[id] == 0U && tx_slot_sta_unicast[id] != 0U) {\n"
                "\t\t\t\tsta_uc_n++;\n"
                "\t\t\t}\n"
                "\t\t\ttx_slot_vdev[id] = 0U;\n"
                "\t\t\ttx_slot_sta_unicast[id] = 0U;\n"
                "\t\t\ttx_busy[id >> 6] &= ~(1ULL << (id & 63));\n"
                "\t\t}\n"
                "\t}\n"
                "\tlck_mtx_unlock(&tx_lock);\n"
                "\ttx_done += n;\n"
                "\tif (n != 0) {\n"
                "\t\tvayu_net_tx_kick();             /* W25p: send what the pool had no room for */\n"
                "\t}\n"
                "\tif (st < 8) {\n"
                "\t\ttx_status[st] += n;\n"
                "\t}\n"
                "\tif (st != 0) {\n"
                "\t\ttx_fail += n;\n"
                "\t\tif (scan_f45_wifi_linkloss) {\n"
                "\t\t\ttx_consec_fail += sta_uc_n;\n"
                "\t\t}\n"
                "\t\tif (tx_fail <= 4 && slog != NULL) {\n"
                "\t\t\tslog(\"vayu-wifi: W25 tx: ERROR %u completion(s) status %u\\n\", n, st);\n"
                "\t\t}\n"
                "\t} else if (n != 0 && scan_f45_wifi_linkloss) {\n"
                "\t\t/* F45-09: multicast/broadcast TX status=0 must NOT refresh AP liveness outdoors */\n"
                "\t\tif (sta_uc_n != 0U) {\n"
                "\t\t\ttx_consec_fail = 0;\n"
                "\t\t\tvayu_sta_note_tx_ok();\n"
                "\t\t}\n"
                "\t}\n"
                "}\n"
                "\n"
                "uint32_t\n"
                "vayu_scan_tx_consec_fail(void)\n"
                "{\n"
                "\treturn tx_consec_fail;\n"
                "}\n"
                "\n"
                "void\n"
                "vayu_scan_tx_consec_fail_reset(void)\n"
                "{\n"
                "\ttx_consec_fail = 0;\n"
                "}\n",
            ),
            (
                "prune_stale_bss_on_scan_again",
                "scan_started_ms = scan_now_ms()",
                "\t/* The counters and the ended-ness go; the list stays, and this scan's beacons update it (an\n"
                "\t * access point that is no longer heard keeps the age of its last beacon).  A scan that fails\n"
                "\t * then leaves the last list to iOS rather than an empty one. */\n"
                "\tlck_mtx_lock(&bss_lock);\n",
                "\t/* The counters and the ended-ness go; the list stays, and this scan's beacons update it (an\n"
                "\t * access point that is no longer heard keeps the age of its last beacon).  A scan that fails\n"
                "\t * then leaves the last list to iOS rather than an empty one. */\n"
                "\tuint64_t scan_started_ms = scan_now_ms();\n"
                "\tlck_mtx_lock(&bss_lock);\n",
            ),
            (
                "prune_stale_bss_after_scan_wait",
                "pruned %u stale BSSID(s)",
                "\t(void)o->wait(NULL, 200);\n"
                "\to->log(\"vayu-wifi: W25r scan: done: %u beacons, %u unique BSSIDs, end %#x reason %u\\n\",\n",
                "\t(void)o->wait(NULL, 200);\n"
                "\tif ((scan_roam_fix || scan_f45_wifi_linkloss) && sc.done && sc.done_event == SCAN_EV_COMPLETED) {\n"
                "\t\tuint32_t keep = 0, pruned = 0;\n"
                "\t\tlck_mtx_lock(&bss_lock);\n"
                "\t\tfor (i = 0; i < sc.nbss; i++) {\n"
                "\t\t\tif (sc.bss[i].seen_ms >= scan_started_ms) {\n"
                "\t\t\t\tif (keep != i) {\n"
                "\t\t\t\t\tsc.bss[keep] = sc.bss[i];\n"
                "\t\t\t\t}\n"
                "\t\t\t\tkeep++;\n"
                "\t\t\t} else {\n"
                "\t\t\t\tpruned++;\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\t\tsc.nbss = keep;\n"
                "\t\tlck_mtx_unlock(&bss_lock);\n"
                "\t\tif (pruned != 0) {\n"
                "\t\t\to->log(\"vayu-wifi: W25r scan: pruned %u stale BSSID(s), %u fresh (f45_linkloss)\\n\", pruned, keep);\n"
                "\t\t}\n"
                "\t}\n"
                "\to->log(\"vayu-wifi: W25r scan: done: %u beacons, %u unique BSSIDs, end %#x reason %u\\n\",\n",
            ),
        ],
    ))

    # 1d. bsd/sys/vayu_wifi_net.h — export vayu_net_lease_drop()
    plan.append((
        sys_dir / "vayu_wifi_net.h",
        [
            (
                "export_vayu_net_lease_drop",
                "vayu_net_lease_drop(void);",
                "void vayu_net_summary(void);\n",
                "void vayu_net_summary(void);\n"
                "/* F45-09 (vayu_wifi_linkloss=1): flush en0 route & IPv4 lease even under vayu_wifi_dhcp=2. */\n"
                "void vayu_net_lease_drop(void);\n",
            ),
        ],
    ))

    # 1e. bsd/dev/vayu_wifi_net.c — vayu_net_lease_drop() + sta_power(false) leave
    plan.append((
        dev / "vayu_wifi_net.c",
        [
            (
                "include_f45_logic",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <sys/vayu_wifi27.h>\n",
                "#include <sys/vayu_wifi27.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n",
            ),
            (
                "add_f45_linkloss_field",
                "f45_wifi_linkloss",
                "\tbool fallback_armed, fallback_said, fallback_bound;\n",
                "\tbool fallback_armed, fallback_said, fallback_bound;\n"
                "\tbool f45_wifi_linkloss;         /* F45-09 (vayu_wifi_linkloss=1): flush en0 route/IP on link loss */\n",
            ),
            (
                "sta_power_off_leaves_active_link",
                "F45-09: power 0 leaves active link",
                "static int\n"
                "sta_power(bool on)\n"
                "{\n"
                "\tnet.log(\"vayu-wifi: W25 sta: power %u (taken; the radio is up)\\n\", on ? 1 : 0);\n"
                "\treturn 0;\n"
                "}\n",
                "static int\n"
                "sta_power(bool on)\n"
                "{\n"
                "\tif (net.f45_wifi_linkloss && !on && net.linked && vayu_sta_serving()) {\n"
                "\t\t/* F45-09: power 0 leaves active link cleanly so en0 drops carrier outdoors */\n"
                "\t\tnet.log(\"vayu-wifi: W25 sta: power 0 -> leaving active link (vayu_wifi_linkloss=1)\\n\");\n"
                "\t\t(void)vayu_sta_ask_leave();\n"
                "\t\treturn 0;\n"
                "\t}\n"
                "\tnet.log(\"vayu-wifi: W25 sta: power %u (taken; the radio is up)\\n\", on ? 1 : 0);\n"
                "\treturn 0;\n"
                "}\n",
            ),
            (
                "parse_vayu_wifi_linkloss_in_net_reset",
                "net.f45_wifi_linkloss = (ll != 0);",
                "\tPE_parse_boot_argn(\"vayu_wifi_a80211\", &wifi_a80211, sizeof(wifi_a80211));\n",
                "\t{\n"
                "\t\tuint32_t ll = 0;\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_wifi_linkloss\", &ll, sizeof(ll));\n"
                "\t\tnet.f45_wifi_linkloss = (ll != 0);\n"
                "\t}\n"
                "\tPE_parse_boot_argn(\"vayu_wifi_a80211\", &wifi_a80211, sizeof(wifi_a80211));\n",
            ),
            (
                "implement_vayu_net_lease_drop",
                "void\nvayu_net_lease_drop(void)",
                "void\n"
                "vayu_net_stop(void)\n",
                "void\n"
                "vayu_net_lease_drop(void)\n"
                "{\n"
                "\tstruct sockaddr_in dst, rtmask, gateway;\n"
                "\tstruct ifreq ifr;\n"
                "\tsocket_t so = NULL;\n"
                "\tuint32_t ip = ip4_host(net.lease_ip), gw = ip4_host(net.router);\n"
                "\n"
                "\tif ((net.fallback_bound || net.dhcp_mode == 1) && ip != 0) {\n"
                "\t\tif (gw != 0) {\n"
                "\t\t\tmemset(&dst, 0, sizeof(dst));\n"
                "\t\t\tdst.sin_len = sizeof(dst);\n"
                "\t\t\tdst.sin_family = AF_INET;\n"
                "\t\t\tmemset(&rtmask, 0, sizeof(rtmask));\n"
                "\t\t\trtmask.sin_len = sizeof(rtmask);\n"
                "\t\t\trtmask.sin_family = AF_INET;\n"
                "\t\t\tmemset(&gateway, 0, sizeof(gateway));\n"
                "\t\t\tgateway.sin_len = sizeof(gateway);\n"
                "\t\t\tgateway.sin_family = AF_INET;\n"
                "\t\t\tgateway.sin_addr.s_addr = htonl(gw);\n"
                "\t\t\t(void)rtrequest(RTM_DELETE, (struct sockaddr *)(void *)&dst,\n"
                "\t\t\t    (struct sockaddr *)(void *)&gateway,\n"
                "\t\t\t    (struct sockaddr *)(void *)&rtmask, RTF_UP | RTF_GATEWAY | RTF_STATIC, NULL);\n"
                "\t\t}\n"
                "\t\tif (sock_socket(PF_INET, SOCK_DGRAM, 0, NULL, NULL, &so) == 0) {\n"
                "\t\t\tstruct sockaddr_in *sin;\n"
                "\t\t\tmemset(&ifr, 0, sizeof(ifr));\n"
                "\t\t\tstrlcpy(ifr.ifr_name, \"en0\", sizeof(ifr.ifr_name));\n"
                "\t\t\tsin = (struct sockaddr_in *)(void *)&ifr.ifr_addr;\n"
                "\t\t\tsin->sin_len = sizeof(*sin);\n"
                "\t\t\tsin->sin_family = AF_INET;\n"
                "\t\t\tsin->sin_addr.s_addr = htonl(ip);\n"
                "\t\t\t(void)sock_ioctl(so, SIOCDIFADDR, &ifr);\n"
                "\t\t\tsock_close(so);\n"
                "\t\t\tso = NULL;\n"
                "\t\t}\n"
                "\t\tmemset(net.lease_ip, 0, sizeof(net.lease_ip));\n"
                "\t\tmemset(net.router, 0, sizeof(net.router));\n"
                "\t\tnet.log(\"vayu-wifi: f45_linkloss: dropped kernel lease on en0\\n\");\n"
                "\t}\n"
                "\tif (!net.f45_wifi_linkloss) {\n"
                "\t\treturn;\n"
                "\t}\n"
                "\t/* F45-09: flush configd en0 default route & IPv4 even under vayu_wifi_dhcp=2 */\n"
                "\t{\n"
                "\t\tstruct sockaddr_in d0, m0;\n"
                "\t\tstruct rtentry *rt;\n"
                "\t\tmemset(&d0, 0, sizeof(d0));\n"
                "\t\td0.sin_len = sizeof(d0);\n"
                "\t\td0.sin_family = AF_INET;\n"
                "\t\tmemset(&m0, 0, sizeof(m0));\n"
                "\t\tm0.sin_len = sizeof(m0);\n"
                "\t\tm0.sin_family = AF_INET;\n"
                "\t\trt = rtalloc1((struct sockaddr *)(void *)&d0, 0, 0);\n"
                "\t\tif (rt != NULL) {\n"
                "\t\t\tbool is_en0 = (rt->rt_ifp != NULL &&\n"
                "\t\t\t    strcmp(ifnet_name(rt->rt_ifp), \"en\") == 0 &&\n"
                "\t\t\t    ifnet_unit(rt->rt_ifp) == 0);\n"
                "\t\t\trtfree(rt);\n"
                "\t\t\tif (is_en0) {\n"
                "\t\t\t\t(void)rtrequest(RTM_DELETE, (struct sockaddr *)(void *)&d0,\n"
                "\t\t\t\t    NULL, (struct sockaddr *)(void *)&m0, 0, NULL);\n"
                "\t\t\t\tnet.log(\"vayu-wifi: f45_linkloss: flushed stale configd default route on en0\\n\");\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\t}\n"
                "\tif (sock_socket(PF_INET, SOCK_DGRAM, 0, NULL, NULL, &so) == 0) {\n"
                "\t\tuint32_t flushed = 0;\n"
                "\t\tfor (uint32_t pass = 0; pass < 8; pass++) {\n"
                "\t\t\tmemset(&ifr, 0, sizeof(ifr));\n"
                "\t\t\tstrlcpy(ifr.ifr_name, \"en0\", sizeof(ifr.ifr_name));\n"
                "\t\t\tif (sock_ioctl(so, SIOCGIFADDR, &ifr) != 0) {\n"
                "\t\t\t\tbreak;\n"
                "\t\t\t}\n"
                "\t\t\tif (sock_ioctl(so, SIOCDIFADDR, &ifr) != 0) {\n"
                "\t\t\t\tbreak;\n"
                "\t\t\t}\n"
                "\t\t\tflushed++;\n"
                "\t\t}\n"
                "\t\tif (flushed > 0) {\n"
                "\t\t\tnet.log(\"vayu-wifi: f45_linkloss: flushed %u stale IPv4 addr(s) on en0\\n\", flushed);\n"
                "\t\t}\n"
                "\t\tsock_close(so);\n"
                "\t}\n"
                "}\n"
                "\n"
                "void\n"
                "vayu_net_stop(void)\n",
            ),
        ],
    ))

    # 1f. bsd/sys/vayu_wifi_sta.h — export unicast TX/RX liveness callbacks
    plan.append((
        sys_dir / "vayu_wifi_sta.h",
        [
            (
                "export_sta_liveness_callbacks",
                "vayu_sta_note_tx_ok(void);",
                "bool vayu_sta_serving(void);\n",
                "bool vayu_sta_serving(void);\n"
                "/* F45-09 (vayu_wifi_linkloss=1): unicast ACKed TX / RX proves AP reachability outdoors. */\n"
                "void vayu_sta_note_tx_ok(void);\n"
                "void vayu_sta_note_rx_ok(void);\n",
            ),
        ],
    ))

    # 1g. bsd/dev/vayu_wifi_sta.c — WMI disconnect filter, BMISS params, silence/TX-fail eval, Wi-Fi PS
    plan.append((
        dev / "vayu_wifi_sta.c",
        [
            (
                "include_clock_h",
                "#include <kern/clock.h>",
                "#include <kern/locks.h>\n",
                "#include <kern/clock.h>\n"
                "#include <kern/locks.h>\n",
            ),
            (
                "include_f45_logic_and_display",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <sys/vayu_wifi_smmu.h>\n",
                "#include <sys/vayu_wifi_smmu.h>\n"
                "#include <sys/vayu_display_power.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n",
            ),
            (
                "define_ev_roam",
                "#define EV_ROAM",
                "#define EV_MGMT_TX_COMPL        0x7006U\n",
                "#define EV_MGMT_TX_COMPL        0x7006U\n"
                "#define EV_ROAM                 0xb001U\n",
            ),
            (
                "declare_f45_sta_state",
                "wifi_linkloss_f45",
                "static bool roam_fix;                   /* vayu_wifi_roam_fix=1: another BSSID of the same network */\n",
                "static bool roam_fix;                   /* vayu_wifi_roam_fix=1: another BSSID of the same network */\n"
                "static bool wifi_linkloss_f45;          /* F45-09 (vayu_wifi_linkloss=1): strict BMISS/disconnect & flush */\n"
                "static bool wifi_ps_f45;                /* F45-09 (vayu_wifi_ps=1 / vayu_i27_power_save=1): keep STA PS */\n"
                "static uint64_t sta_last_heard_ms;\n"
                "static bool sta_link_proven;\n",
            ),
            (
                "define_sta_now_ms_and_liveness_callbacks",
                "sta_now_ms(void)",
                "void\n"
                "vayu_sta_reset(int (*log)(const char *format, ...))\n",
                "static uint64_t\n"
                "sta_now_ms(void)\n"
                "{\n"
                "\tuint64_t ns = 0;\n"
                "\tabsolutetime_to_nanoseconds(mach_absolute_time(), &ns);\n"
                "\treturn ns / 1000000ULL;\n"
                "}\n"
                "\n"
                "void\n"
                "vayu_sta_note_tx_ok(void)\n"
                "{\n"
                "\tif (wifi_linkloss_f45 && sta_active && st.state == ST_WINDOW) {\n"
                "\t\tsta_last_heard_ms = sta_now_ms();\n"
                "\t\tsta_link_proven = true;\n"
                "\t}\n"
                "}\n"
                "\n"
                "void\n"
                "vayu_sta_note_rx_ok(void)\n"
                "{\n"
                "\tif (wifi_linkloss_f45 && sta_active && st.state == ST_WINDOW) {\n"
                "\t\tsta_last_heard_ms = sta_now_ms();\n"
                "\t\tsta_link_proven = true;\n"
                "\t}\n"
                "}\n"
                "\n"
                "void\n"
                "vayu_sta_reset(int (*log)(const char *format, ...))\n",
            ),
            (
                "parse_linkloss_and_wifi_ps_in_sta_reset",
                "wifi_linkloss_f45 = (ll != 0);",
                "\tmode = 0;\n"
                "\tPE_parse_boot_argn(\"vayu_wifi_roam_fix\", &mode, sizeof(mode));\n"
                "\troam_fix = mode != 0;\n",
                "\t{\n"
                "\t\tuint32_t ll = 0, pwr = 0, ps = 0;\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_wifi_linkloss\", &ll, sizeof(ll));\n"
                "\t\twifi_linkloss_f45 = (ll != 0);\n"
                "\t\tmode = wifi_linkloss_f45 ? 1U : 0U;\n"
                "\t\tPE_parse_boot_argn(\"vayu_wifi_roam_fix\", &mode, sizeof(mode));\n"
                "\t\troam_fix = mode != 0;\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_i27_power_save\", &pwr, sizeof(pwr));\n"
                "\t\tps = (pwr != 0) ? 1U : 0U;\n"
                "\t\tPE_parse_boot_argn(\"vayu_wifi_ps\", &ps, sizeof(ps));\n"
                "\t\twifi_ps_f45 = (ps != 0);\n"
                "\t\tsta_last_heard_ms = 0;\n"
                "\t\tsta_link_proven = false;\n"
                "\t\tif (wifi_linkloss_f45) {\n"
                "\t\t\ttlog(\"vayu-wifi: F45-09 vayu_wifi_linkloss=1: unicast TX liveness, BMISS 10/25, \"\n"
                "\t\t\t    \"WMI disconnect filter, IFF_RUNNING sync, en0 flush\\n\");\n"
                "\t\t}\n"
                "\t\tif (wifi_ps_f45) {\n"
                "\t\t\ttlog(\"vayu-wifi: F45-09 vayu_wifi_ps=1: keeping STA power-save enabled on join\\n\");\n"
                "\t\t}\n"
                "\t}\n",
            ),
            (
                "filter_wmi_vdev_stopped",
                "vayu_f45_wmi_event_is_sta_disconnect(EV_VDEV_STOPPED",
                "\tcase EV_VDEV_STOPPED:\n"
                "\t\t(void)first_tlv(p, len, v, 1);\n"
                "\t\tst.stopped = true;\n"
                "\t\ttlog(\"vayu-wifi: w23: VDEV_STOPPED vdev %u\\n\", v[0]);\n"
                "\t\tbreak;\n",
                "\tcase EV_VDEV_STOPPED:\n"
                "\t\t(void)first_tlv(p, len, v, 1);\n"
                "\t\tif (!wifi_linkloss_f45 || v[0] == 0U) {\n"
                "\t\t\tst.stopped = true;\n"
                "\t\t}\n"
                "\t\tif (wifi_linkloss_f45 && st.state == ST_WINDOW) {\n"
                "\t\t\tuint32_t dreason = 0;\n"
                "\t\t\tif (vayu_f45_wmi_event_is_sta_disconnect(EV_VDEV_STOPPED, v[0], 0, NULL, st.bssid, &dreason)) {\n"
                "\t\t\t\tst.ap_left = true;\n"
                "\t\t\t\tst.ap_reason = dreason;\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\t\ttlog(\"vayu-wifi: w23: VDEV_STOPPED vdev %u (state %u)\\n\", v[0], st.state);\n"
                "\t\tbreak;\n",
            ),
            (
                "filter_wmi_kickout_and_roam",
                "vayu_f45_wmi_event_is_sta_disconnect(EV_PEER_STA_KICKOUT",
                "\tcase EV_PEER_STA_KICKOUT:\n"
                "\t\tst.w_kickout++;\n"
                "\t\ttlog(\"vayu-wifi: w23: PEER_STA_KICKOUT (state %u)\\n\", st.state);\n"
                "\t\tbreak;\n",
                "\tcase EV_PEER_STA_KICKOUT: {\n"
                "\t\tconst uint8_t *pmac = (len >= 10U && rd16(p) >= 6U) ? (p + 4) : NULL;\n"
                "\t\tuint32_t dreason = 0;\n"
                "\t\tst.w_kickout++;\n"
                "\t\tif (wifi_linkloss_f45 && st.state == ST_WINDOW &&\n"
                "\t\t    vayu_f45_wmi_event_is_sta_disconnect(EV_PEER_STA_KICKOUT, 0, 0, pmac, st.bssid, &dreason)) {\n"
                "\t\t\tst.ap_left = true;\n"
                "\t\t\tst.ap_reason = dreason;\n"
                "\t\t}\n"
                "\t\ttlog(\"vayu-wifi: w23: PEER_STA_KICKOUT (state %u%s)\\n\", st.state,\n"
                "\t\t    st.ap_left ? \", link lost\" : \"\");\n"
                "\t\tbreak;\n"
                "\t}\n"
                "\tcase EV_ROAM:\n"
                "\t\tl = first_tlv(p, len, v, 2);\n"
                "\t\tif (l >= 8) {\n"
                "\t\t\tuint32_t dreason = 0;\n"
                "\t\t\ttlog(\"vayu-wifi: w23: ROAM_EVENT vdev %u reason %u (state %u)\\n\", v[0], v[1], st.state);\n"
                "\t\t\tif (wifi_linkloss_f45 && st.state == ST_WINDOW &&\n"
                "\t\t\t    vayu_f45_wmi_event_is_sta_disconnect(EV_ROAM, v[0], v[1], NULL, st.bssid, &dreason)) {\n"
                "\t\t\t\tst.ap_left = true;\n"
                "\t\t\t\tst.ap_reason = dreason;\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\t\tbreak;\n",
            ),
            (
                "skip_ps_off_when_wifi_ps_enabled",
                "if (!wifi_ps_f45) {",
                "\t(void)ps_off(o);\n",
                "\tif (!wifi_ps_f45) {\n"
                "\t\t(void)ps_off(o);\n"
                "\t}\n",
            ),
            (
                "configure_bmiss_vdev_params_after_vdev_up",
                "vayu_f45_wifi_build_vdev_set_param",
                "\tif (vdev_up(o) != 0) {\n"
                "\t\to->log(\"vayu-wifi: W25 S2 join: ERROR VDEV_UP not sent\\n\");\n"
                "\t\tgoto teardown;\n"
                "\t}\n"
                "\to->log(\"vayu-wifi: W25 S2 join: OK PEER_ASSOC (%s) + VDEV_UP sent\\n\", st.rsn ? \"rsn, 4way\" : \"open\");\n",
                "\tif (vdev_up(o) != 0) {\n"
                "\t\to->log(\"vayu-wifi: W25 S2 join: ERROR VDEV_UP not sent\\n\");\n"
                "\t\tgoto teardown;\n"
                "\t}\n"
                "\tif (wifi_linkloss_f45) {\n"
                "\t\tuint8_t bm[VAYU_F45_WMI_VDEV_SET_PARAM_LEN];\n"
                "\t\tuint32_t blen;\n"
                "\t\tblen = vayu_f45_wifi_build_vdev_set_param(bm, sizeof(bm), 0U,\n"
                "\t\t    VAYU_F45_VDEV_PARAM_BMISS_FIRST_BCNT, VAYU_F45_WIFI_BMISS_FIRST_DEFAULT);\n"
                "\t\tif (blen != 0U) (void)o->wmi_send(bm, blen, CREDIT_WAIT_MS);\n"
                "\t\tblen = vayu_f45_wifi_build_vdev_set_param(bm, sizeof(bm), 0U,\n"
                "\t\t    VAYU_F45_VDEV_PARAM_BMISS_FINAL_BCNT, VAYU_F45_WIFI_BMISS_FINAL_DEFAULT);\n"
                "\t\tif (blen != 0U) (void)o->wmi_send(bm, blen, CREDIT_WAIT_MS);\n"
                "\t}\n"
                "\to->log(\"vayu-wifi: W25 S2 join: OK PEER_ASSOC (%s) + VDEV_UP sent\\n\", st.rsn ? \"rsn, 4way\" : \"open\");\n",
            ),
            (
                "init_sta_liveness_clock_on_link_up",
                "sta_last_heard_ms = sta_now_ms(); /* F45-09 */",
                "\tst.state = ST_WINDOW;\n"
                "\to->log(\"vayu-wifi: W25 S2 join: OK done (auth %u, assoc %u aid %u, mgmt tx %u completions %u)\\n\",\n",
                "\tst.state = ST_WINDOW;\n"
                "\tsta_last_heard_ms = sta_now_ms(); /* F45-09 */\n"
                "\tsta_link_proven = false;\n"
                "\tvayu_scan_tx_consec_fail_reset();\n"
                "\to->log(\"vayu-wifi: W25 S2 join: OK done (auth %u, assoc %u aid %u, mgmt tx %u completions %u)\\n\",\n",
            ),
            (
                "flush_lease_on_sta_leave",
                "F45_09_STA_LEAVE_FLUSH",
                "\tif (vayu_net_linked()) {\n"
                "\t\tvayu_net_stop();\n"
                "\t}\n"
                "\tjoin_finish(o, st.state >= ST_START && st.state != ST_DONE,\n"
                "\t    st.state >= ST_AUTH && st.state != ST_DONE, st.state >= ST_AUTH && st.state != ST_DONE,\n"
                "\t    st.state >= ST_ASSOC && st.state != ST_DONE);\n"
                "\tvayu_rsn_forget();\n"
                "\t/* F43_06_STA_LEAVE_CELL_FAILOVER: restore pdp_ip0 default route when Wi-Fi leaves */\n"
                "\tif (vayu_arg_or(\"vayu_cell_failover\", vayu_cell27_data_on())) {\n"
                "\t\tvayu_cell_net_reassert_default();\n"
                "\t}\n",
                "\t/* F45_09_STA_LEAVE_FLUSH: flush en0 route/IPv4 before link-down when vayu_wifi_linkloss=1 */\n"
                "\tif (vayu_net_linked()) {\n"
                "\t\tif (wifi_linkloss_f45) {\n"
                "\t\t\tvayu_net_lease_drop();\n"
                "\t\t}\n"
                "\t\tvayu_net_stop();\n"
                "\t}\n"
                "\tjoin_finish(o, st.state >= ST_START && st.state != ST_DONE,\n"
                "\t    st.state >= ST_AUTH && st.state != ST_DONE, st.state >= ST_AUTH && st.state != ST_DONE,\n"
                "\t    st.state >= ST_ASSOC && st.state != ST_DONE);\n"
                "\tvayu_rsn_forget();\n"
                "\tvayu_scan_tx_consec_fail_reset();\n"
                "\t/* F43_06_STA_LEAVE_CELL_FAILOVER + F45-09: restore pdp_ip0 default route when Wi-Fi leaves */\n"
                "\tif (vayu_arg_or(\"vayu_cell_failover\", vayu_cell27_data_on()) || wifi_linkloss_f45 ||\n"
                "\t    vayu_arg(\"vayu_cell27_outdoor\")) {\n"
                "\t\tvayu_cell_net_reassert_default();\n"
                "\t}\n",
            ),
            (
                "eval_link_loss_in_sta_run_loop",
                "vayu_f45_wifi_link_eval(",
                "\t\t/* W25 S5/S6: let iOS see the link, and prove the path with our own DHCP when asked */\n"
                "\t\tif (vayu_net_linked() && st.ap_left) {\n"
                "\t\t\to->log(\"vayu-wifi: W25r station: the AP is gone (reason %u), the link is down\\n\", st.ap_reason);\n"
                "\t\t\tvayu_net_stop();\n"
                "\t\t\tjoin_finish(o, true, true, true, true);\n"
                "\t\t\t/* F43_06_STA_AP_LEFT_CELL_FAILOVER */\n"
                "\t\t\tif (vayu_arg_or(\"vayu_cell_failover\", vayu_cell27_data_on())) {\n"
                "\t\t\t\tvayu_cell_net_reassert_default();\n"
                "\t\t\t}\n"
                "\t\t}\n",
                "\t\t/* W25 S5/S6 + F45-09: link-loss evaluation (AP disconnect, unicast TX-fail, silence) */\n"
                "\t\t{\n"
                "\t\t\tuint64_t lnow = sta_now_ms();\n"
                "\t\t\tstruct vayu_f45_wifi_link_actions lact = vayu_f45_wifi_link_eval(\n"
                "\t\t\t    wifi_linkloss_f45, vayu_net_linked(), st.ap_left,\n"
                "\t\t\t    vayu_scan_tx_consec_fail(), lnow, sta_last_heard_ms,\n"
                "\t\t\t    st.bintval, sta_link_proven);\n"
                "\t\t\tif (lact.drop_link) {\n"
                "\t\t\t\tif (lact.cause == VAYU_F45_WIFI_LOSS_AP_LEFT) {\n"
                "\t\t\t\t\to->log(\"vayu-wifi: W25r station: the AP is gone (reason %u), the link is down\\n\", st.ap_reason);\n"
                "\t\t\t\t} else if (lact.cause == VAYU_F45_WIFI_LOSS_TX_FAIL) {\n"
                "\t\t\t\t\to->log(\"vayu-wifi: W25r station: %u consecutive unicast HTT TX failures (%llu ms silence) -> link down (f45_linkloss)\\n\",\n"
                "\t\t\t\t\t    vayu_scan_tx_consec_fail(), (unsigned long long)(lnow >= sta_last_heard_ms ? lnow - sta_last_heard_ms : 0ULL));\n"
                "\t\t\t\t} else {\n"
                "\t\t\t\t\to->log(\"vayu-wifi: W25r station: AP silent for %llu ms (proven=%u) -> link down (f45_linkloss)\\n\",\n"
                "\t\t\t\t\t    (unsigned long long)(lnow >= sta_last_heard_ms ? lnow - sta_last_heard_ms : 0ULL), sta_link_proven ? 1u : 0u);\n"
                "\t\t\t\t}\n"
                "\t\t\t\tif (lact.flush_en0_route_and_ip) {\n"
                "\t\t\t\t\tvayu_net_lease_drop();\n"
                "\t\t\t\t}\n"
                "\t\t\t\tvayu_net_stop();\n"
                "\t\t\t\tjoin_finish(o, true, true, true, true);\n"
                "\t\t\t\tst.ap_left = false;\n"
                "\t\t\t\tvayu_scan_tx_consec_fail_reset();\n"
                "\t\t\t\tif (lact.emit_sta_lost) {\n"
                "\t\t\t\t\thakios_sta_lost(0);\n"
                "\t\t\t\t}\n"
                "\t\t\t\t/* F43_06_STA_AP_LEFT_CELL_FAILOVER + F45-09 */\n"
                "\t\t\t\tif (lact.reassert_cell_default ||\n"
                "\t\t\t\t    vayu_arg_or(\"vayu_cell_failover\", vayu_cell27_data_on()) ||\n"
                "\t\t\t\t    vayu_arg(\"vayu_cell27_outdoor\")) {\n"
                "\t\t\t\t\tvayu_cell_net_reassert_default();\n"
                "\t\t\t\t}\n"
                "\t\t\t}\n"
                "\t\t}\n",
            ),
        ],
    ))

    # 1h. bsd/dev/vayu_wifi_rsn.c — wire vayu_wifi_linkloss=1 into rsn.roam_fix
    plan.append((
        dev / "vayu_wifi_rsn.c",
        [
            (
                "wire_rsn_roam_fix_to_linkloss",
                "vayu_wifi_linkloss",
                "\tenabled = 0;\n"
                "\tPE_parse_boot_argn(\"vayu_wifi_roam_fix\", &enabled, sizeof(enabled));\n"
                "\trsn.roam_fix = enabled != 0;\n",
                "\t{\n"
                "\t\tuint32_t ll = 0;\n"
                "\t\tenabled = (PE_parse_boot_argn(\"vayu_wifi_linkloss\", &ll, sizeof(ll)) && ll != 0) ? 1 : 0;\n"
                "\t}\n"
                "\tPE_parse_boot_argn(\"vayu_wifi_roam_fix\", &enabled, sizeof(enabled));\n"
                "\trsn.roam_fix = enabled != 0;\n",
            ),
        ],
    ))

    # ==================================================================
    # PART 2: Cellular Data & Voice CSFB Failover (vayu_cell27_outdoor=1)
    # ==================================================================

    # 2a. bsd/dev/vayu_cell_net.c — evict stale en0/en2 default route when en0 link is down
    plan.append((
        dev / "vayu_cell_net.c",
        [
            (
                "include_f45_logic_and_weak_wifi_linked",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <sys/vayu_i27_f43_umbrella.h>\n",
                "#include <sys/vayu_i27_f43_umbrella.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n"
                "extern bool vayu_net_linked(void) __attribute__((weak));\n",
            ),
            (
                "add_outdoor_f45_fields",
                "bool     outdoor_f45;",
                "\tbool     mru_floor;\n",
                "\tbool     mru_floor;\n"
                "\tbool     outdoor_f45;           /* F45-09 (vayu_cell27_outdoor=1): evict stale en0/en2 default route */\n"
                "\tbool     en2_isolate;           /* F45-09 (vayu_en2_isolate=1): evict stale en2 0.0.0.0/0 */\n",
            ),
            (
                "apply_route_evict_stale_en0_en2",
                "VAYU_F45_ROUTE_EVICT_STALE_AND_ADD /* apply */",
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
                "\t\t\t}\n",
                "\t\t\tif (cell_net.outdoor_f45) {\n"
                "\t\t\t\tbool wifi_up = (vayu_net_linked != NULL) ? vayu_net_linked() : false;\n"
                "\t\t\t\tenum vayu_f45_route_action oact = vayu_f45_cell_outdoor_route_plan(\n"
                "\t\t\t\t    true, cell_net.default_route, request->up, applied->fully_configured,\n"
                "\t\t\t\t    request->gateway, has_cur, cur_if, cell_net.name, wifi_up, cell_net.en2_isolate);\n"
                "\t\t\t\tif (oact == VAYU_F45_ROUTE_EVICT_STALE_AND_ADD /* apply */) {\n"
                "\t\t\t\t\tstruct sockaddr_in m0 = { .sin_len = sizeof(m0), .sin_family = AF_INET };\n"
                "\t\t\t\t\tint derr = rtrequest(RTM_DELETE, (struct sockaddr *)&dst, NULL,\n"
                "\t\t\t\t\t    (struct sockaddr *)&m0, 0, NULL);\n"
                "\t\t\t\t\tsay(\"vayu-cell-net: vayu_cell27_outdoor=1: evicted stale %s default route (%d) -> installing %s\\n\",\n"
                "\t\t\t\t\t    cur_if, derr, cell_net.name);\n"
                "\t\t\t\t\tapplied->route_set = cell_net_route_add(request->gateway);\n"
                "\t\t\t\t} else if (oact == VAYU_F45_ROUTE_REPLACE_OURS) {\n"
                "\t\t\t\t\tcell_net_route_delete(request->gateway);\n"
                "\t\t\t\t\tapplied->route_set = cell_net_route_add(request->gateway);\n"
                "\t\t\t\t} else if (oact == VAYU_F45_ROUTE_ADD_ONLY) {\n"
                "\t\t\t\t\tapplied->route_set = cell_net_route_add(request->gateway);\n"
                "\t\t\t\t} else if (oact == VAYU_F45_ROUTE_KEEP_OTHER_IF) {\n"
                "\t\t\t\t\tsay(\"vayu-cell-net: default route belongs to active %s; keeping it intact (no hijack)\\n\",\n"
                "\t\t\t\t\t    cur_if);\n"
                "\t\t\t\t\tapplied->route_set = false;\n"
                "\t\t\t\t}\n"
                "\t\t\t} else {\n"
                "\t\t\t\tract = vayu_i27_route_reassert_plan(cell_net.default_route, request->up,\n"
                "\t\t\t\t    applied->fully_configured, request->gateway, has_cur, cur_if, cell_net.name);\n"
                "\t\t\t\tif (ract == VAYU_ROUTE_ACT_SKIP_OTHER_IF) {\n"
                "\t\t\t\t\tsay(\"vayu-cell-net: default route belongs to %s; keeping it intact (no hijack)\\n\",\n"
                "\t\t\t\t\t    cur_if);\n"
                "\t\t\t\t\tapplied->route_set = false;\n"
                "\t\t\t\t} else if (ract == VAYU_ROUTE_ACT_DELETE_AND_ADD) {\n"
                "\t\t\t\t\tcell_net_route_delete(request->gateway);\n"
                "\t\t\t\t\tapplied->route_set = cell_net_route_add(request->gateway);\n"
                "\t\t\t\t} else if (ract == VAYU_ROUTE_ACT_ADD_ONLY) {\n"
                "\t\t\t\t\tapplied->route_set = cell_net_route_add(request->gateway);\n"
                "\t\t\t\t}\n"
                "\t\t\t}\n",
            ),
            (
                "reassert_route_evict_stale_en0_en2",
                "VAYU_F45_ROUTE_EVICT_STALE_AND_ADD /* reassert */",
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
                "\t\t\t}\n",
                "\t\t\tif (cell_net.outdoor_f45) {\n"
                "\t\t\t\tbool wifi_up = (vayu_net_linked != NULL) ? vayu_net_linked() : false;\n"
                "\t\t\t\tenum vayu_f45_route_action oact = vayu_f45_cell_outdoor_route_plan(\n"
                "\t\t\t\t    true, cell_net.default_route, request.up, applied.fully_configured,\n"
                "\t\t\t\t    applied.gateway, has_cur, cur_if, cell_net.name, wifi_up, cell_net.en2_isolate);\n"
                "\t\t\t\tif (oact == VAYU_F45_ROUTE_EVICT_STALE_AND_ADD /* reassert */) {\n"
                "\t\t\t\t\tstruct sockaddr_in m0 = { .sin_len = sizeof(m0), .sin_family = AF_INET };\n"
                "\t\t\t\t\tint derr = rtrequest(RTM_DELETE, (struct sockaddr *)&dst, NULL,\n"
                "\t\t\t\t\t    (struct sockaddr *)&m0, 0, NULL);\n"
                "\t\t\t\t\tsay(\"vayu-cell-net: vayu_cell27_outdoor=1: reassert evicted stale %s default route (%d) -> installing %s\\n\",\n"
                "\t\t\t\t\t    cur_if, derr, cell_net.name);\n"
                "\t\t\t\t\tapplied.route_set = cell_net_route_add(applied.gateway);\n"
                "\t\t\t\t} else if (oact == VAYU_F45_ROUTE_REPLACE_OURS) {\n"
                "\t\t\t\t\tcell_net_route_delete(applied.gateway);\n"
                "\t\t\t\t\tapplied.route_set = cell_net_route_add(applied.gateway);\n"
                "\t\t\t\t} else if (oact == VAYU_F45_ROUTE_ADD_ONLY) {\n"
                "\t\t\t\t\tapplied.route_set = cell_net_route_add(applied.gateway);\n"
                "\t\t\t\t} else if (oact == VAYU_F45_ROUTE_KEEP_OTHER_IF) {\n"
                "\t\t\t\t\tsay(\"vayu-cell-net: default route belongs to active %s; leaving it intact\\n\",\n"
                "\t\t\t\t\t    cur_if);\n"
                "\t\t\t\t}\n"
                "\t\t\t} else {\n"
                "\t\t\t\tract = vayu_i27_route_reassert_plan(cell_net.default_route, request.up,\n"
                "\t\t\t\t    applied.fully_configured, applied.gateway, has_cur, cur_if, cell_net.name);\n"
                "\t\t\t\tif (ract == VAYU_ROUTE_ACT_SKIP_OTHER_IF) {\n"
                "\t\t\t\t\tsay(\"vayu-cell-net: default route belongs to another interface (%s); leaving it intact\\n\",\n"
                "\t\t\t\t\t    cur_if);\n"
                "\t\t\t\t} else if (ract == VAYU_ROUTE_ACT_DELETE_AND_ADD) {\n"
                "\t\t\t\t\tcell_net_route_delete(applied.gateway);\n"
                "\t\t\t\t\tapplied.route_set = cell_net_route_add(applied.gateway);\n"
                "\t\t\t\t} else if (ract == VAYU_ROUTE_ACT_ADD_ONLY) {\n"
                "\t\t\t\t\tapplied.route_set = cell_net_route_add(applied.gateway);\n"
                "\t\t\t\t}\n"
                "\t\t\t}\n",
            ),
            (
                "init_outdoor_f45_and_en2_isolate",
                "cell_net.outdoor_f45 =",
                "\t\tcell_net.mru_floor = vayu_cell27_data_on() || vayu_i27_f43_on();\n",
                "\t\tcell_net.outdoor_f45 = vayu_arg(\"vayu_cell27_outdoor\");\n"
                "\t\tcell_net.en2_isolate = vayu_arg_or(\"vayu_en2_isolate\", cell_net.outdoor_f45);\n"
                "\t\tcell_net.mru_floor = vayu_cell27_data_on() || vayu_i27_f43_on() || cell_net.outdoor_f45;\n"
                "\t\tif (cell_net.outdoor_f45) {\n"
                "\t\t\tsay(\"vayu-cell-net: F45-09 vayu_cell27_outdoor=1: evict stale en0/en2 default route on Wi-Fi drop (en2_isolate=%u)\\n\",\n"
                "\t\t\t    cell_net.en2_isolate ? 1u : 0u);\n"
                "\t\t}\n",
            ),
        ],
    ))

    # 2b. bsd/dev/vayu_cell_data.c — sub_done reset, WDS 0x0022 handler, DATA_FAILED 10s recovery
    plan.append((
        dev / "vayu_cell_data.c",
        [
            (
                "include_f45_logic",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <sys/vayu_i27_f43_umbrella.h>\n",
                "#include <sys/vayu_i27_f43_umbrella.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n",
            ),
            (
                "declare_cell_outdoor_f45_before_session_inc",
                "static uint32_t cell_outdoor_f45;",
                "#include \"vayu_cell_session.inc\"\n",
                "static uint32_t cell_outdoor_f45;       /* F45-09 (vayu_cell27_outdoor=1): sub_done reset, WDS 0x22 reconnect, DATA_FAILED 10s */\n"
                "#include \"vayu_cell_session.inc\"\n",
            ),
            (
                "reset_sub_done_on_data_cleanup",
                "F45-09: reset sub_done on cleanup",
                "\tdata.cleanup = false;\n"
                "\tif (data.restart && !data.session_uncertain) {\n",
                "\tdata.cleanup = false;\n"
                "\tif (cell_outdoor_f45 != 0) {\n"
                "\t\t/* F45-09: reset sub_done on cleanup so fresh WDS session re-binds cleanly */\n"
                "\t\tdata.sub_done = false;\n"
                "\t}\n"
                "\tif (data.restart && !data.session_uncertain) {\n",
            ),
            (
                "data_failed_10s_pss_recovery",
                "vayu_f45_cell_data_failed_decide(",
                "\tif (data.stage == DATA_FAILED || data.stage == DATA_PORT) {\n"
                "\t\treturn;\n"
                "\t}\n",
                "\tif (data.stage == DATA_PORT) {\n"
                "\t\treturn;\n"
                "\t}\n"
                "\tif (data.stage == DATA_FAILED) {\n"
                "\t\tif (cell_outdoor_f45 != 0 && !data.stop && data.wds_there) {\n"
                "\t\t\tstruct vayu_cell_wds_pss_resp pss = { 0 };\n"
                "\t\t\tint pret = data_request(\"WDS Get Packet Service Status (f45 outdoor recovery)\",\n"
                "\t\t\t    data.wds_node, data.wds_port, VAYU_CELL_WDS_GET_PACKET_SERVICE_STATUS,\n"
                "\t\t\t    NULL, NULL, vayu_cell_wds_pss_resp_ei, &pss, &pss.result);\n"
                "\t\t\tenum vayu_f45_data_failed_action dact = vayu_f45_cell_data_failed_decide(\n"
                "\t\t\t    true, data.stop, data.wds_there, pret, pss.status_valid != 0, pss.status);\n"
                "\t\t\tif (dact == VAYU_F45_DATA_REC_RESTART_DPM_2S) {\n"
                "\t\t\t\tsay(\"vayu-cell-data: f45 outdoor recovery: WDS DISCONNECTED -> clearing session_uncertain and restarting PDN\\n\");\n"
                "\t\t\t\tdata.session_uncertain = false;\n"
                "\t\t\t\tdata.wds_handle = 0;\n"
                "\t\t\t\tdata.sub_done = false;\n"
                "\t\t\t\tdata.stop_attempts = 0;\n"
                "\t\t\t\tdata.stage = DATA_DPM;\n"
                "\t\t\t\tdata.stage_attempts = 0;\n"
                "\t\t\t\tdata.next_ms = now_ms() + 2000;\n"
                "\t\t\t} else if (dact == VAYU_F45_DATA_REC_ADOPT_SETTINGS_NOW) {\n"
                "\t\t\t\tsay(\"vayu-cell-data: f45 outdoor recovery: WDS CONNECTED -> adopting settings\\n\");\n"
                "\t\t\t\tdata.session_uncertain = false;\n"
                "\t\t\t\tdata.stop_attempts = 0;\n"
                "\t\t\t\tdata.stage = DATA_SETTINGS;\n"
                "\t\t\t\tdata.stage_attempts = 0;\n"
                "\t\t\t\tdata.next_ms = now_ms();\n"
                "\t\t\t} else {\n"
                "\t\t\t\tdata.next_ms = now_ms() + 10000;\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\t\treturn;\n"
                "\t}\n",
            ),
            (
                "register_session_handlers_for_wds_ind",
                "(cell_session_diag == 1 || cell_outdoor_f45 != 0) ? session_handlers : NULL",
                "\tret = qmi_handle_init(&data.qmi, DATA_HANDLE_MAX, &data_qmi_ops, cell_session_diag == 1 ? session_handlers : NULL);\n",
                "\tret = qmi_handle_init(&data.qmi, DATA_HANDLE_MAX, &data_qmi_ops,\n"
                "\t    (cell_session_diag == 1 || cell_outdoor_f45 != 0) ? session_handlers : NULL);\n",
            ),
            (
                "parse_vayu_cell27_outdoor_in_data_start",
                "cell_outdoor_f45 = vayu_arg_or(",
                "\tPE_parse_boot_argn(\"vayu_cell_session_diag\", &cell_session_diag, sizeof(cell_session_diag));\n",
                "\tPE_parse_boot_argn(\"vayu_cell_session_diag\", &cell_session_diag, sizeof(cell_session_diag));\n"
                "\tcell_outdoor_f45 = vayu_arg_or(\"vayu_cell_roam_fix\", vayu_arg(\"vayu_cell27_outdoor\")) ? 1u : 0u;\n"
                "\tif (cell_outdoor_f45 != 0) {\n"
                "\t\tsay(\"vayu-cell-data: F45-09 vayu_cell27_outdoor=1: sub_done reset + WDS 0x0022 auto-reconnect + DATA_FAILED 10s recovery\\n\");\n"
                "\t}\n",
            ),
            (
                "default_watch_up_under_outdoor",
                "if (cell_outdoor_f45 != 0) watch = 1;",
                "\t\tuint32_t watch = 0;\n"
                "\n"
                "\t\tPE_parse_boot_argn(\"vayu_cell_data_watch\", &watch, sizeof(watch));\n",
                "\t\tuint32_t watch = 0;\n"
                "\n"
                "\t\tif (cell_outdoor_f45 != 0) watch = 1;\n"
                "\t\tPE_parse_boot_argn(\"vayu_cell_data_watch\", &watch, sizeof(watch));\n",
            ),
        ],
    ))

    # 2c. bsd/dev/vayu_cell_session.inc — WDS 0x0022 PKT_SRVC_STATUS_IND auto-reconnect
    plan.append((
        dev / "vayu_cell_session.inc",
        [
            (
                "wds_0x22_auto_reconnect",
                "vayu_f45_wds_ind_should_reconnect(",
                "\tif (cell_session_diag != 1 || !data.wds_there || from->sq_node != data.wds_node || from->sq_port != data.wds_port) return;\n"
                "\tconst uint8_t *p = raw;\n"
                "\tif (txn->raw_length < 7 || (vayu_session_le16(p + 3) != 1 && vayu_session_le16(p + 3) != 0x22)) return;\n"
                "\tstruct session_record r = { .ms = now_ms(), .generation = data.wds_generation,\n"
                "\t    .handle_generation = data.wds_handle_generation, .cleanup = data.cleanup_seq };\n"
                "\tr.decoded = vayu_session_decode_ex(p, txn->raw_length, &r.message, &r.ind, CELL_POLICY_PRIVATE);\n",
                "\tif ((cell_session_diag != 1 && cell_outdoor_f45 == 0) || !data.wds_there || from->sq_node != data.wds_node || from->sq_port != data.wds_port) return;\n"
                "\tconst uint8_t *p = raw;\n"
                "\tif (txn->raw_length < 7 || (vayu_session_le16(p + 3) != 1 && vayu_session_le16(p + 3) != 0x22)) return;\n"
                "\tstruct session_record r = { .ms = now_ms(), .generation = data.wds_generation,\n"
                "\t    .handle_generation = data.wds_handle_generation, .cleanup = data.cleanup_seq };\n"
                "\tr.decoded = vayu_session_decode_ex(p, txn->raw_length, &r.message, &r.ind, CELL_POLICY_PRIVATE);\n"
                "\tif (vayu_f45_wds_ind_should_reconnect(cell_outdoor_f45 != 0, r.decoded, r.message,\n"
                "\t    r.ind.valid, r.ind.status, data.stage == DATA_UP, data.cleanup, data.stop)) {\n"
                "\t\tsay(\"vayu-cell-data: WDS 0x0022 PKT_SRVC_STATUS_IND DISCONNECTED (end=%u type=%u reason=%u) -> auto-reconnecting (f45_outdoor)\\n\",\n"
                "\t\t    (unsigned)r.ind.end, (unsigned)r.ind.reason_type, (unsigned)r.ind.reason);\n"
                "\t\tdata.wds_handle = 0;\n"
                "\t\tdata.session_uncertain = false;\n"
                "\t\tdata.sub_done = false;\n"
                "\t\tdata.cleanup = true;\n"
                "\t\tdata.restart = true;\n"
                "\t\tdata.cleanup_seq++;\n"
                "\t\tdata.next_ms = now_ms() + 1000;\n"
                "\t}\n"
                "\tif (cell_session_diag != 1) return;\n",
            ),
        ],
    ))

    # 2d. bsd/dev/vayu_voice.c — 15s CSFB DIAL_CALL timeout + timeout verify + power_save idle 60s
    plan.append((
        dev / "vayu_voice.c",
        [
            (
                "include_f45_logic",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <sys/vayu_i27_f43_umbrella.h>\n",
                "#include <sys/vayu_i27_f43_umbrella.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n",
            ),
            (
                "add_cell_outdoor_f45_field",
                "uint32_t cell_outdoor_f45;",
                "\tuint32_t voice_f41_arg, route_fix_arg;\n",
                "\tuint32_t voice_f41_arg, route_fix_arg;\n"
                "\tuint32_t cell_outdoor_f45;      /* F45-09 (vayu_cell27_outdoor=1): 15s CSFB dial timeout + verify */\n",
            ),
            (
                "extend_dial_timeout_15s_for_csfb",
                "vayu_f45_voice_dial_timeout_ms(",
                "\tret = hakios_qmi_txn_wait_ms(&txn, VOICE_REPLY_MS);\n"
                "\tvoice.raw_length = ret < 0 ? 0 : (uint32_t)txn.raw_length;\n"
                "\tif (ret < 0) {\n"
                "\t\tvoice.failures++;\n"
                "\t\tif (!quiet) {\n"
                "\t\t\tif (ret == -ETIMEDOUT) {\n"
                "\t\t\t\tsay(\"vayu-voice: %s: no reply in %u ms\\n\", what, VOICE_REPLY_MS);\n",
                "\tuint32_t wait_ms = (message == VAYU_VOICE_QMI_DIAL_CALL)\n"
                "\t    ? vayu_f45_voice_dial_timeout_ms(voice.cell_outdoor_f45 != 0)\n"
                "\t    : VOICE_REPLY_MS;\n"
                "\tret = hakios_qmi_txn_wait_ms(&txn, wait_ms);\n"
                "\tvoice.raw_length = ret < 0 ? 0 : (uint32_t)txn.raw_length;\n"
                "\tif (ret < 0) {\n"
                "\t\tvoice.failures++;\n"
                "\t\tif (!quiet) {\n"
                "\t\t\tif (ret == -ETIMEDOUT) {\n"
                "\t\t\t\tsay(\"vayu-voice: %s: no reply in %u ms\\n\", what, wait_ms);\n",
            ),
            (
                "dial_timeout_verify_before_wipe",
                "F45-09: verify modem call list before wiping on CSFB timeout",
                "\t\tif (ret != 0) {\n"
                "\t\t\tvoice_line(\"ERR dial %s: the modem refused (%d)\", tail, ret);\n",
                "\t\tif (ret != 0) {\n"
                "\t\t\tif (voice.cell_outdoor_f45 != 0 && ret == -ETIMEDOUT) {\n"
                "\t\t\t\t/* F45-09: verify modem call list before wiping on CSFB timeout */\n"
                "\t\t\t\t(void)voice_get_calls(\"dial timeout verify\", false);\n"
                "\t\t\t\tif (voice.calls.count > 0) {\n"
                "\t\t\t\t\tvoice_line(\"OK dial %s: accepted after CSFB delay, call id %u\", tail,\n"
                "\t\t\t\t\t    (unsigned int)voice.calls.call[0].id);\n"
                "\t\t\t\t\treturn;\n"
                "\t\t\t\t}\n"
                "\t\t\t}\n"
                "\t\t\tvoice_line(\"ERR dial %s: the modem refused (%d)\", tail, ret);\n",
            ),
            (
                "wire_voice_poll_idle_to_i27_power_save",
                "vayu_i27_power_save",
                "\t\tif (PE_parse_boot_argn(\"vayu_net_f15\", &nf15, sizeof(nf15)) && nf15 != 0) poll_idle_s = 60;\n",
                "\t\tuint32_t pwr = 0;\n"
                "\t\tif ((PE_parse_boot_argn(\"vayu_net_f15\", &nf15, sizeof(nf15)) && nf15 != 0) ||\n"
                "\t\t    (PE_parse_boot_argn(\"vayu_i27_power_save\", &pwr, sizeof(pwr)) && pwr != 0)) poll_idle_s = 60;\n",
            ),
            (
                "parse_vayu_cell27_outdoor_in_voice_start",
                "voice.cell_outdoor_f45 =",
                "\tvoice.voice_f41_arg = vayu_arg_or(\"vayu_voice_f41\", vayu_i27_f43_on()) ? 1u : 0u;\n",
                "\tvoice.voice_f41_arg = vayu_arg_or(\"vayu_voice_f41\", vayu_i27_f43_on()) ? 1u : 0u;\n"
                "\tvoice.cell_outdoor_f45 = vayu_arg(\"vayu_cell27_outdoor\") ? 1u : 0u;\n"
                "\tif (voice.cell_outdoor_f45 != 0) {\n"
                "\t\tsay(\"vayu-voice: F45-09 vayu_cell27_outdoor=1: 15s CSFB DIAL_CALL timeout + timeout verify\\n\");\n"
                "\t}\n",
            ),
        ],
    ))

    # 2e. bsd/dev/vayu_cell.c — cs_attach_state == 2 CS+PS re-attach recovery
    plan.append((
        dev / "vayu_cell.c",
        [
            (
                "include_f45_logic",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <sys/vayu_pas.h>\n",
                "#include <sys/vayu_pas.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n",
            ),
            (
                "add_cs_reattach_fields",
                "cs_reattach_next_ms",
                "\tuint64_t ps_attach_next_ms;\n",
                "\tuint64_t ps_attach_next_ms;\n"
                "\tuint32_t outdoor_f45_arg, cs_reattach_sent; /* F45-09 (vayu_cell27_outdoor=1): CS re-attach */\n"
                "\tuint64_t cs_reattach_next_ms;\n",
            ),
            (
                "cs_attach_state_2_reattach_recovery",
                "vayu_f45_voice_cs_attach_step(",
                "\t\tvayu_cell_data_registered(cell.last_registered);\n",
                "\t\t{\n"
                "\t\t\tstruct vayu_f45_cs_attach_result cs_act = vayu_f45_voice_cs_attach_step(\n"
                "\t\t\t    cell.outdoor_f45_arg != 0 && cell.nas_there,\n"
                "\t\t\t    cell.last_registered, serving->cs_attach_state,\n"
                "\t\t\t    cell.cs_reattach_sent, VAYU_F45_CS_REATTACH_MAX_TRIES,\n"
                "\t\t\t    now_ms(), cell.cs_reattach_next_ms);\n"
                "\t\t\tif (cs_act.reset_counter) {\n"
                "\t\t\t\tcell.cs_reattach_sent = 0;\n"
                "\t\t\t}\n"
                "\t\t\tif (cs_act.send_nas_ssp) {\n"
                "\t\t\t\tstruct vayu_cell_nas_ssp_req req = {\n"
                "\t\t\t\t\t.duration_valid = 1,\n"
                "\t\t\t\t\t.duration = VAYU_CELL_NAS_CHANGE_POWER_CYCLE,\n"
                "\t\t\t\t\t.domain_valid = 1,\n"
                "\t\t\t\t\t.domain = VAYU_CELL_NAS_DOMAIN_CS_PS,\n"
                "\t\t\t\t};\n"
                "\t\t\t\tstruct vayu_cell_nas_register_resp rsp = { 0 };\n"
                "\t\t\t\tcell.cs_reattach_sent++;\n"
                "\t\t\t\tcell.cs_reattach_next_ms = now_ms() + VAYU_F45_CS_REATTACH_COOLDOWN_MS;\n"
                "\t\t\t\tret = cell_request(\"cs reattach\", cell.nas_node, cell.nas_port,\n"
                "\t\t\t\t    VAYU_CELL_NAS_SET_SYSTEM_SELECTION_PREF, vayu_cell_nas_ssp_req_ei, &req,\n"
                "\t\t\t\t    vayu_cell_nas_register_resp_ei, &rsp, &rsp.result);\n"
                "\t\t\t\tsay(\"vayu-cell: F45-09 vayu_cell27_outdoor=1: CS detached (state=2) -> NAS SSP domain=CS+PS (%u/%u): %s\\n\",\n"
                "\t\t\t\t    cell.cs_reattach_sent, VAYU_F45_CS_REATTACH_MAX_TRIES,\n"
                "\t\t\t\t    ret == 0 ? \"the modem agreed\" : \"refused\");\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\t\tvayu_cell_data_registered(cell.last_registered);\n",
            ),
            (
                "parse_vayu_cell27_outdoor_in_cell_start",
                "cell.outdoor_f45_arg =",
                "\tcell.ps_attach_arg = 0;\n"
                "\tcell.ps_attach_sent = 0;\n"
                "\tcell.ps_attach_next_ms = 0;\n",
                "\tcell.ps_attach_arg = 0;\n"
                "\tcell.ps_attach_sent = 0;\n"
                "\tcell.ps_attach_next_ms = 0;\n"
                "\tcell.outdoor_f45_arg = vayu_arg(\"vayu_cell27_outdoor\") ? 1u : 0u;\n"
                "\tcell.cs_reattach_sent = 0;\n"
                "\tcell.cs_reattach_next_ms = 0;\n"
                "\tif (cell.outdoor_f45_arg != 0) {\n"
                "\t\tsay(\"vayu-cell: F45-09 vayu_cell27_outdoor=1: CS detached (cs_attach_state==2) auto NAS SSP CS+PS recovery\\n\");\n"
                "\t}\n",
            ),
        ],
    ))

    # ==================================================================
    # PART 3: Safe Idle Power-Save (vayu_i27_power_save=1, default 0)
    #         ZERO PMIC register writes; explicit per-knob =0 overrides
    # ==================================================================

    # 3a. bsd/dev/vayu_adreno.c — GPU idle 257 MHz / 400 ms + screen-off 1 Hz poll + cold idle
    plan.append((
        dev / "vayu_adreno.c",
        [
            (
                "include_display_and_f45_logic",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <sys/vayu_scm.h>\n",
                "#include <sys/vayu_scm.h>\n"
                "#include <sys/vayu_display_power.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n",
            ),
            (
                "declare_gpu_power_save_f45",
                "gpu_power_save_f45",
                "static bool gpu_idle_on, gpu_idle_refused;\n",
                "static bool gpu_idle_on, gpu_idle_refused, gpu_power_save_f45;\n",
            ),
            (
                "gpu_idle_thread_screen_off_and_cold_idle",
                "vayu_f45_gpu_idle_poll_ms(",
                "\t\t\tif (gpu_last_submit != 0 && now - gpu_last_submit >= after && vayu_gpu_done(gpu_fence) &&\n"
                "\t\t\t    (hakios_display_frames == NULL || !hakios_display_frames())) {\n"
                "\t\t\t\tif (gpu_vote_speed(gpu_idle_speed, \"the speed wanted (idle)\", true)) {\n"
                "\t\t\t\t\tprintf(\"vayu: gpu idle: no submission for %u ms and no frame on the panel: %u MHz\\n\", gpu_idle_ms,\n"
                "\t\t\t\t\t    core_speeds[core_speed].khz / 1000);\n"
                "\t\t\t\t} else {\n"
                "\t\t\t\t\tgpu_idle_refused = true;\n"
                "\t\t\t\t\tprintf(\"vayu: gpu idle: the GMU did not take the idle speed; staying at %u MHz for this run\\n\",\n"
                "\t\t\t\t\t    core_speeds[core_speed].khz / 1000);\n"
                "\t\t\t\t}\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\t\tdelay_for_interval(100, NSEC_PER_MSEC);\n",
                "\t\t\t/* F45-09 (vayu_i27_power_save=1): screen-off immediate GPU idle, cold-boot idle, 1s sleep */\n"
                "\t\t\tbool disp_off = gpu_power_save_f45 && vayu_display_is_off();\n"
                "\t\t\tuint64_t cold_thresh = 0;\n"
                "\t\t\tnanoseconds_to_absolutetime(10000ULL * NSEC_PER_MSEC, &cold_thresh);\n"
                "\t\t\tbool idle_due = (gpu_last_submit != 0 && now - gpu_last_submit >= after) ||\n"
                "\t\t\t    (gpu_power_save_f45 && gpu_last_submit == 0 && now >= cold_thresh);\n"
                "\t\t\tif ((disp_off || idle_due) && vayu_gpu_done(gpu_fence) &&\n"
                "\t\t\t    (disp_off || hakios_display_frames == NULL || !hakios_display_frames())) {\n"
                "\t\t\t\tif (gpu_vote_speed(gpu_idle_speed, \"the speed wanted (idle)\", true)) {\n"
                "\t\t\t\t\tstatic uint32_t idle_down_said = 0;\n"
                "\t\t\t\t\tif (!gpu_power_save_f45 || ++idle_down_said <= 6) {\n"
                "\t\t\t\t\t\tprintf(\"vayu: gpu idle: no submission for %u ms and no frame on the panel: %u MHz\\n\", gpu_idle_ms,\n"
                "\t\t\t\t\t\t    core_speeds[core_speed].khz / 1000);\n"
                "\t\t\t\t\t}\n"
                "\t\t\t\t} else {\n"
                "\t\t\t\t\tgpu_idle_refused = true;\n"
                "\t\t\t\t\tprintf(\"vayu: gpu idle: the GMU did not take the idle speed; staying at %u MHz for this run\\n\",\n"
                "\t\t\t\t\t    core_speeds[core_speed].khz / 1000);\n"
                "\t\t\t\t}\n"
                "\t\t\t}\n"
                "\t\t}\n"
                "\t\tdelay_for_interval(vayu_f45_gpu_idle_poll_ms(gpu_power_save_f45, vayu_display_is_off(),\n"
                "\t\t    core_speed == gpu_idle_speed), NSEC_PER_MSEC);\n",
            ),
            (
                "wire_gpu_idle_to_i27_power_save",
                "gpu_power_save_f45 = true;",
                "\tPE_parse_boot_argn(\"vayu_gpu_idle\", &idle, sizeof(idle));\n"
                "\tPE_parse_boot_argn(\"vayu_gpu_idle_speed\", &speed, sizeof(speed));\n"
                "\tPE_parse_boot_argn(\"vayu_gpu_idle_ms\", &ms, sizeof(ms));\n",
                "\t{\n"
                "\t\tuint32_t pwr = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_power_save\", &pwr, sizeof(pwr)) && pwr != 0) {\n"
                "\t\t\tidle = 1;\n"
                "\t\t\tms = 400;\n"
                "\t\t\tgpu_power_save_f45 = true;\n"
                "\t\t}\n"
                "\t}\n"
                "\tPE_parse_boot_argn(\"vayu_gpu_idle\", &idle, sizeof(idle));\n"
                "\tPE_parse_boot_argn(\"vayu_gpu_idle_speed\", &speed, sizeof(speed));\n"
                "\tPE_parse_boot_argn(\"vayu_gpu_idle_ms\", &ms, sizeof(ms));\n",
            ),
        ],
    ))

    # 3b. bsd/dev/vayu_cpufreq.c — L3 low row 0 + screen-off cpufreq floor relaxation
    plan.append((
        dev / "vayu_cpufreq.c",
        [
            (
                "include_f45_logic",
                "vayu_i27_outdoor_f45_logic.h",
                "#include <sys/vayu_tzlog.h>\n",
                "#include <sys/vayu_tzlog.h>\n"
                "#include <sys/vayu_i27_outdoor_f45_logic.h>\n",
            ),
            (
                "wire_l3_low_to_i27_power_save",
                "F45-09: L3 low via vayu_i27_power_save",
                "\t\tuint32_t _f38 = 0, _l3low = 0;\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_i27_f38\", &_f38, sizeof(_f38));\n"
                "\t\t_l3low = (_f38 != 0) ? 1u : 0u;\n",
                "\t\t/* F45-09: L3 low via vayu_i27_power_save (explicit vayu_l3_low=0 overrides) */\n"
                "\t\tuint32_t _f38 = 0, _pwr = 0, _l3low = 0;\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_i27_f38\", &_f38, sizeof(_f38));\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_i27_power_save\", &_pwr, sizeof(_pwr));\n"
                "\t\t_l3low = (_f38 != 0 || _pwr != 0) ? 1u : 0u;\n",
            ),
            (
                "declare_cpufreq_power_save_f45",
                "static bool cpufreq_power_save_f45;",
                "static struct vayu_cf33_policy f33_policy;\n",
                "static struct vayu_cf33_policy f33_policy;\n"
                "static bool cpufreq_power_save_f45;     /* F45-09 (vayu_i27_power_save=1): screen-off floor relaxation */\n",
            ),
            (
                "relax_screen_off_busy_floor",
                "vayu_f45_cpufreq_should_relax_screen_off_floor(",
                "\tin.wake = wake && vayu_cf33_wake_domain(domain, governor.wake_boost_all != 0);\n"
                "\tin.screen_hold = governor.screen_hold;\n"
                "\tvayu_cf33_decide(&f33_policy, &in, &f33_ladder[domain], &governor.floor[domain]);\n",
                "\tin.wake = wake && vayu_cf33_wake_domain(domain, governor.wake_boost_all != 0);\n"
                "\tin.screen_hold = governor.screen_hold;\n"
                "\tif (vayu_f45_cpufreq_should_relax_screen_off_floor(cpufreq_power_save_f45,\n"
                "\t    governor.screen_hold, in.wake)) {\n"
                "\t\tmemset(&governor.floor[domain], 0, sizeof(governor.floor[domain]));\n"
                "\t} else {\n"
                "\t\tvayu_cf33_decide(&f33_policy, &in, &f33_ladder[domain], &governor.floor[domain]);\n"
                "\t}\n",
            ),
            (
                "wire_governor_power_init_to_i27_power_save",
                "cpufreq_power_save_f45 = true;",
                "\tPE_parse_boot_argn(\"cpufreq_gov_prop\", &prop, sizeof(prop));\n",
                "\t{\n"
                "\t\tuint32_t _pwr = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_power_save\", &_pwr, sizeof(_pwr)) && _pwr != 0) {\n"
                "\t\t\tcpufreq_power_save_f45 = true;\n"
                "\t\t\tscreen = 1;\n"
                "\t\t\tpct = 75;\n"
                "\t\t\tidle_tick = 1000;\n"
                "\t\t\ttell(\"cpufreq: vayu: F45-09 vayu_i27_power_save=1: screen_off=1, screen-off floor relaxation, touch_boost_pct=75, idle_tick=1000\\n\");\n"
                "\t\t}\n"
                "\t}\n"
                "\tPE_parse_boot_argn(\"cpufreq_gov_prop\", &prop, sizeof(prop));\n",
            ),
        ],
    ))

    # 3c. bsd/dev/vayu_display_power.c — display_off_intf=1 + touch_off_hz=5 defaults
    plan.append((
        dev / "vayu_display_power.c",
        [
            (
                "wire_display_off_intf_to_i27_power_save",
                "vayu_i27_power_save",
                "\tconfigured = true;\n"
                "\tPE_parse_boot_argn(\"display_off_intf\", &intf_off, sizeof(intf_off));\n",
                "\tconfigured = true;\n"
                "\t{\n"
                "\t\tuint32_t pwr = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_power_save\", &pwr, sizeof(pwr)) && pwr != 0) {\n"
                "\t\t\tintf_off = 1;\n"
                "\t\t\ttouch_off_hz = 5;\n"
                "\t\t}\n"
                "\t}\n"
                "\tPE_parse_boot_argn(\"display_off_intf\", &intf_off, sizeof(intf_off));\n",
            ),
        ],
    ))

    # 3d. bsd/dev/vayu_usbnet.c — usb_unplugged_ms=200 under vayu_i27_power_save=1
    plan.append((
        dev / "vayu_usbnet.c",
        [
            (
                "wire_usb_unplugged_200ms_to_i27_power_save",
                "vayu_i27_power_save",
                "\t{\n"
                "\t\tuint32_t _f38 = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_f38\", &_f38, sizeof(_f38)) && _f38 != 0) {\n"
                "\t\t\tusb_stable = 1;\n"
                "\t\t\tusb_unplugged_ms = 200;\n"
                "\t\t}\n"
                "\t}\n",
                "\t{\n"
                "\t\tuint32_t _f38 = 0, _pwr = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_f38\", &_f38, sizeof(_f38)) && _f38 != 0) {\n"
                "\t\t\tusb_stable = 1;\n"
                "\t\t\tusb_unplugged_ms = 200;\n"
                "\t\t}\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_power_save\", &_pwr, sizeof(_pwr)) && _pwr != 0) {\n"
                "\t\t\tusb_unplugged_ms = 200;\n"
                "\t\t}\n"
                "\t}\n",
            ),
        ],
    ))

    # 3e. bsd/dev/vayu_pas.c — glink_idle_ms=10 (25 ms screen-off) after 90s warmup
    plan.append((
        dev / "vayu_pas.c",
        [
            (
                "include_display_power_h",
                "#include <sys/vayu_display_power.h>",
                "#include <sys/vayu_12377_abi.h>\n",
                "#include <sys/vayu_12377_abi.h>\n"
                "#include <sys/vayu_display_power.h>\n",
            ),
            (
                "wire_glink_idle_to_i27_power_save",
                "vayu_i27_power_save",
                "\tif (glink_idle_ms_arg < 0) {\n"
                "\t\tuint32_t _v = 0, _f38 = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_f38\", &_f38, sizeof(_f38)) && _f38 != 0) _v = 10;\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_glink_idle_ms\", &_v, sizeof(_v));\n"
                "\t\tif (_v > 50) _v = 50;\n"
                "\t\tglink_idle_ms_arg = (int32_t)_v;\n"
                "\t}\n"
                "\tbzero(&last, sizeof(last));\n"
                "\ttheir_words(g->rp, &last);\n"
                "\twhile (g->thread_wanted) {\n"
                "\t\tuint32_t _us = 1000;\n"
                "\t\tif (glink_idle_ms_arg > 1 && idle_passes >= 100 && now_us() >= 90ULL * 1000000ULL) {\n"
                "\t\t\t_us = (uint32_t)glink_idle_ms_arg * 1000u;\n"
                "\t\t}\n",
                "\tif (glink_idle_ms_arg < 0) {\n"
                "\t\tuint32_t _v = 0, _f38 = 0, _pwr = 0;\n"
                "\t\tif ((PE_parse_boot_argn(\"vayu_i27_f38\", &_f38, sizeof(_f38)) && _f38 != 0) ||\n"
                "\t\t    (PE_parse_boot_argn(\"vayu_i27_power_save\", &_pwr, sizeof(_pwr)) && _pwr != 0)) _v = 10;\n"
                "\t\t(void)PE_parse_boot_argn(\"vayu_glink_idle_ms\", &_v, sizeof(_v));\n"
                "\t\tif (_v > 50) _v = 50;\n"
                "\t\tglink_idle_ms_arg = (int32_t)_v;\n"
                "\t}\n"
                "\tbzero(&last, sizeof(last));\n"
                "\ttheir_words(g->rp, &last);\n"
                "\twhile (g->thread_wanted) {\n"
                "\t\tuint32_t _us = 1000;\n"
                "\t\tif (glink_idle_ms_arg > 1 && idle_passes >= 100 && now_us() >= 90ULL * 1000000ULL) {\n"
                "\t\t\tuint32_t _ms = (uint32_t)glink_idle_ms_arg;\n"
                "\t\t\tif (vayu_display_is_off() && _ms < 25u) _ms = 25u;\n"
                "\t\t\t_us = _ms * 1000u;\n"
                "\t\t}\n",
            ),
        ],
    ))

    # 3f. bsd/dev/vayu_ipa_data.c — adaptive ipa_idle_ms (20 ms on / 50 ms screen-off)
    plan.append((
        dev / "vayu_ipa_data.c",
        [
            (
                "include_display_power_h",
                "#include <sys/vayu_display_power.h>",
                "#include <sys/vayu_i27_f43_umbrella.h>\n",
                "#include <sys/vayu_i27_f43_umbrella.h>\n"
                "#include <sys/vayu_display_power.h>\n",
            ),
            (
                "declare_ipa_tx_seq_and_idle_arg",
                "static volatile uint32_t ipa_tx_seq;",
                "bool\n"
                "vayu_ipa_data_transmit(uint8_t mux, const void *packet, size_t length)\n"
                "{\n",
                "static volatile uint32_t ipa_tx_seq;\n"
                "static int32_t ipa_idle_ms_arg = -1;\n"
                "\n"
                "bool\n"
                "vayu_ipa_data_transmit(uint8_t mux, const void *packet, size_t length)\n"
                "{\n"
                "\t__atomic_add_fetch(&ipa_tx_seq, 1, __ATOMIC_RELEASE);\n",
            ),
            (
                "adaptive_ipa_data_thread_backoff",
                "vayu_ipa_idle_ms",
                "static void\n"
                "ipa_data_thread(void *argument __unused, wait_result_t wait __unused)\n"
                "{\n"
                "\twhile (!stopping) {\n"
                "\t\tif (ready) {\n"
                "\t\t\tlck_mtx_lock(&ipa_data_lock);\n"
                "\t\t\tchannel_events(WAN_RX, receive_event, NULL);\n"
                "\t\t\tchannel_events(LAN_RX, receive_event, NULL);\n"
                "\t\t\tchannel_events(WAN_TX, transmit_event, NULL);\n"
                "\t\t\tlck_mtx_unlock(&ipa_data_lock);\n"
                "\t\t}\n"
                "\t\tdelay_for_interval(2, NSEC_PER_MSEC);\n"
                "\t}\n",
                "static void\n"
                "ipa_data_thread(void *argument __unused, wait_result_t wait __unused)\n"
                "{\n"
                "\tuint32_t idle_passes = 0;\n"
                "\tuint32_t last_tx = __atomic_load_n(&ipa_tx_seq, __ATOMIC_ACQUIRE);\n"
                "\n"
                "\tif (ipa_idle_ms_arg < 0) {\n"
                "\t\tuint32_t v = 0, pwr = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_power_save\", &pwr, sizeof(pwr)) && pwr != 0) v = 20;\n"
                "\t\tPE_parse_boot_argn(\"vayu_ipa_idle_ms\", &v, sizeof(v));\n"
                "\t\tif (v > 50) v = 50;\n"
                "\t\tipa_idle_ms_arg = (int32_t)v;\n"
                "\t}\n"
                "\twhile (!stopping) {\n"
                "\t\tunsigned ev = 0;\n"
                "\t\tif (ready) {\n"
                "\t\t\tlck_mtx_lock(&ipa_data_lock);\n"
                "\t\t\tev += channel_events(WAN_RX, receive_event, NULL);\n"
                "\t\t\tev += channel_events(LAN_RX, receive_event, NULL);\n"
                "\t\t\tev += channel_events(WAN_TX, transmit_event, NULL);\n"
                "\t\t\tlck_mtx_unlock(&ipa_data_lock);\n"
                "\t\t}\n"
                "\t\tuint32_t cur_tx = __atomic_load_n(&ipa_tx_seq, __ATOMIC_ACQUIRE);\n"
                "\t\tif (ev != 0 || cur_tx != last_tx) {\n"
                "\t\t\tlast_tx = cur_tx;\n"
                "\t\t\tidle_passes = 0;\n"
                "\t\t} else if (idle_passes < 1000) {\n"
                "\t\t\tidle_passes++;\n"
                "\t\t}\n"
                "\t\tuint32_t ms = 2;\n"
                "\t\tif (ipa_idle_ms_arg > 2 && idle_passes >= 25) {\n"
                "\t\t\tms = (uint32_t)ipa_idle_ms_arg;\n"
                "\t\t\tif (vayu_display_is_off() && ms < 50) ms = 50;\n"
                "\t\t}\n"
                "\t\tdelay_for_interval(ms, NSEC_PER_MSEC);\n"
                "\t}\n",
            ),
        ],
    ))

    # 3g. bsd/dev/vayu_wifi_htc_connect.c — adaptive Wi-Fi HTC poll backoff
    plan.append((
        dev / "vayu_wifi_htc_connect.c",
        [
            (
                "include_display_power_h",
                "#include <sys/vayu_display_power.h>",
                "#include <sys/vayu_wifi27.h>\n",
                "#include <sys/vayu_wifi27.h>\n"
                "#include <sys/vayu_display_power.h>\n",
            ),
            (
                "adaptive_htcc_wait_backoff",
                "htcc_idle_step_ms(",
                "static bool htcc_stopped;       /* poll() said stop: the CE block may be down, no reads */\n"
                "\n"
                "static bool\n"
                "htcc_wait(bool (*done)(void), uint32_t ms)\n"
                "{\n"
                "\tuint32_t waited;\n"
                "\n"
                "\tfor (waited = 0; waited < ms; waited++) {\n"
                "\t\tif (!htcc_ops->poll()) {\n"
                "\t\t\thtcc_stopped = true;\n"
                "\t\t\treturn false;\n"
                "\t\t}\n"
                "\t\tif (done != NULL && done()) {\n"
                "\t\t\treturn true;\n"
                "\t\t}\n"
                "\t\thtcc_ops->delay_ms(1);\n"
                "\t}\n"
                "\treturn done == NULL;\n"
                "}\n",
                "static bool htcc_stopped;       /* poll() said stop: the CE block may be down, no reads */\n"
                "static int32_t htcc_idle_ms_arg = -1;\n"
                "\n"
                "static uint32_t\n"
                "htcc_idle_step_ms(void)\n"
                "{\n"
                "\tif (htcc_idle_ms_arg < 0) {\n"
                "\t\tuint32_t v = 0, pwr = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_power_save\", &pwr, sizeof(pwr)) && pwr != 0) v = 20;\n"
                "\t\tPE_parse_boot_argn(\"vayu_wifi_poll_idle_ms\", &v, sizeof(v));\n"
                "\t\tif (v > 100) v = 100;\n"
                "\t\thtcc_idle_ms_arg = (int32_t)v;\n"
                "\t}\n"
                "\tif (htcc_idle_ms_arg <= 1) {\n"
                "\t\treturn 1;\n"
                "\t}\n"
                "\tif (vayu_display_is_off() && !vayu_net_linked()) {\n"
                "\t\treturn (uint32_t)(htcc_idle_ms_arg < 50 ? 50 : htcc_idle_ms_arg);\n"
                "\t}\n"
                "\treturn (uint32_t)htcc_idle_ms_arg;\n"
                "}\n"
                "\n"
                "static bool\n"
                "htcc_wait(bool (*done)(void), uint32_t ms)\n"
                "{\n"
                "\tuint32_t waited = 0;\n"
                "\n"
                "\twhile (waited < ms) {\n"
                "\t\tuint32_t step = 1;\n"
                "\t\tif (!htcc_ops->poll()) {\n"
                "\t\t\thtcc_stopped = true;\n"
                "\t\t\treturn false;\n"
                "\t\t}\n"
                "\t\tif (done != NULL && done()) {\n"
                "\t\t\treturn true;\n"
                "\t\t}\n"
                "\t\tif (done == NULL) {\n"
                "\t\t\tstep = htcc_idle_step_ms();\n"
                "\t\t\tif (step > ms - waited) step = ms - waited;\n"
                "\t\t}\n"
                "\t\thtcc_ops->delay_ms(step);\n"
                "\t\twaited += step;\n"
                "\t}\n"
                "\treturn done == NULL;\n"
                "}\n",
            ),
        ],
    ))

    # 3h. bsd/dev/vayu_wifi_awdl.c — pause AWDL PSF beacons when display is off
    plan.append((
        dev / "vayu_wifi_awdl.c",
        [
            (
                "include_display_power_and_flag",
                "awdl_out_save_arg",
                "#include <sys/vayu_wifi_scan.h>\n",
                "#include <sys/vayu_wifi_scan.h>\n"
                "#include <sys/vayu_display_power.h>\n"
                "static int32_t awdl_out_save_arg = -1;\n",
            ),
            (
                "pause_awdl_psf_when_display_off",
                "vayu_i27_power_save",
                "\tif (!awdl.on || !awdl.up || awdl.sync_enabled == 0) {\n"
                "\t\treturn;\n"
                "\t}\n",
                "\tif (!awdl.on || !awdl.up || awdl.sync_enabled == 0) {\n"
                "\t\treturn;\n"
                "\t}\n"
                "\tif (awdl_out_save_arg < 0) {\n"
                "\t\tuint32_t v = 0, pwr = 0;\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_power_save\", &pwr, sizeof(pwr)) && pwr != 0) v = 1;\n"
                "\t\tPE_parse_boot_argn(\"vayu_wifi_out_save\", &v, sizeof(v));\n"
                "\t\tawdl_out_save_arg = v != 0 ? 1 : 0;\n"
                "\t}\n"
                "\tif (awdl_out_save_arg > 0 && vayu_display_is_off()) {\n"
                "\t\treturn;\n"
                "\t}\n",
            ),
        ],
    ))

    # 3i. bsd/dev/vayu_nfc.c — bridge_idle_ms=50 under vayu_i27_power_save=1
    plan.append((
        dev / "vayu_nfc.c",
        [
            (
                "wire_nfc_idle_to_i27_power_save",
                "vayu_i27_power_save",
                "\t\tuint32_t idle = 0, after = 1000;\n"
                "\n"
                "\t\tPE_parse_boot_argn(\"vayu_nfc_idle_ms\", &idle, sizeof(idle));\n",
                "\t\tuint32_t idle = 0, after = 1000, pwr = 0;\n"
                "\n"
                "\t\tif (PE_parse_boot_argn(\"vayu_i27_power_save\", &pwr, sizeof(pwr)) && pwr != 0) idle = 50;\n"
                "\t\tPE_parse_boot_argn(\"vayu_nfc_idle_ms\", &idle, sizeof(idle));\n",
            ),
        ],
    ))

    return plan


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Apply F45-09 outdoor Wi-Fi link-loss, cellular/voice failover, and idle power-save fixes to iOS 27 vayu-shared."
    )
    ap.add_argument("--tree", required=True, type=Path, help="Path to XNU 12377 vayu-shared tree")
    ap.add_argument(
        "--check",
        "--dry-run",
        dest="check",
        action="store_true",
        help="Validate all anchors and C brace balance without modifying any files",
    )
    args = ap.parse_args()

    total_applied = 0
    total_skipped = 0

    a, s = install_header(args.tree, args.check)
    total_applied += a
    total_skipped += s

    for path, edits in build_patch_plan(args.tree):
        a, s = apply_edits(path, edits, args.check)
        total_applied += a
        total_skipped += s

    mode = "CHECK (dry-run)" if args.check else "APPLY"
    print(f"\n[f45-09 i27_outdoor] {mode} summary: applied={total_applied} skipped={total_skipped}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

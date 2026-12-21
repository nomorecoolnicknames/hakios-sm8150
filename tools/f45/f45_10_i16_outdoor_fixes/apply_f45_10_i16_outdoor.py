#!/usr/bin/env python3
"""
apply_f45_10_i16_outdoor.py — Brace-checked, 2-pass idempotent patcher for HakiOS iOS 16.5 (vayu)
Track F45-10: Fixes the remaining 4 outdoor daily-driver bugs identified by F45-06:

  1. Userland net_test.m (vayu_cell_failover=1):
     - Fixes cell_net_wifi_sta_linked() fail-OPEN bug: sysctlbyname("kern.vayu_wifi_sta")
       errors now return false (fail-CLOSED) via vayu_f45_wifi_sta_linked_from_sysctl().
     - Adds active stale Wi-Fi configd key scrubbing (vayu_f45_wifi_configd_scrub_step):
       when en0 link drops, sets State:/Network/Interface/en0/Link Active=NO, removes
       stale State:/Network/Interface/en0/IPv4 and State:/Network/Service/<wifi>/{IPv4,DNS}
       (with PrimaryRank="Never" fallback if key removal is rejected), and forces
       immediate pdp_ip0 PrimaryRank="First" failover.
     - Fixes rank log/retry sync so f41_rank stays aligned when retrying Global/IPv4 election.
  2. Kernel bsd/dev/vayu_cell_data.c:
     - Fixes wda_dl_agg=0 enforcement under vayu_cell_failover=1 via vayu_f45_resolve_wda_dl_cfg()
       so data.wda_dl_agg = 0 is guaranteed whenever vayu_cell_failover != 0 (not only when
       vayu_f37 != 0), while preserving explicit vayu_cell_wda_dl_agg=N override precedence.
  3. Userland apphangd.m:
     - Upgrades native XPC class/selector scan (apple_tu_discover_interfaces,
       apple_tu_xpc_interface, apple_tu_xpc_interface_for_protocol, telephony_classes)
       to discover TUCallServicesInterface / TUCallCenter / CSDCallStateController /
       CSDCallCenter / CX* / NSXPCInterface categories with ranked side-safe matching
       (vayu_f45_xpc_rank_candidate) so callstatecontroller resolves Apple's native XPC
       interface instead of falling back to manual.
  4. Cmdline budget verifier (--cmdline-file [--apply-cmdline]):
     - Verifies vayu_en2_isolate=1 presence and strict +355 <= 3950 B budget.

Usage:
  python3 apply_f45_10_i16_outdoor.py --tree /path/to/i16-f12/tree --ul-src /path/to/i16-f12/ul/userland/src [--dry-run]
  python3 apply_f45_10_i16_outdoor.py --cmdline-file /path/to/cmdline.txt [--apply-cmdline] [--dry-run]
"""
from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
HEADER_NAME = "vayu_i16_outdoor_f45_logic.h"
CMDLINE_LOADER_SUFFIX = 355
CMDLINE_PACK_CAP = 3950
CMDLINE_XNU_CAP = 4095


def check_c_balance(text: str, label: str) -> None:
    """Verify balanced {}, (), [] ignoring C/ObjC strings, char literals, and comments."""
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
            if braces < 0:
                raise RuntimeError(f"Negative brace depth in {label} at offset {i}")
        elif c == "(":
            parens += 1
        elif c == ")":
            parens -= 1
            if parens < 0:
                raise RuntimeError(f"Negative paren depth in {label} at offset {i}")
        elif c == "[":
            brackets += 1
        elif c == "]":
            brackets -= 1
            if brackets < 0:
                raise RuntimeError(f"Negative bracket depth in {label} at offset {i}")
        i += 1
    if braces != 0 or parens != 0 or brackets != 0:
        raise RuntimeError(
            f"C/ObjC balance check FAILED for {label}: braces={braces} parens={parens} brackets={brackets}"
        )


def apply_edits(path: Path, edits: list[tuple[str, str, str, str]], dry_run: bool) -> tuple[int, int]:
    if not path.exists():
        raise FileNotFoundError(f"Missing target file: {path}")
    orig = path.read_text(encoding="utf-8")
    check_c_balance(orig, f"{path.name} (before)")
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
        cur = cur.replace(target, replacement, 1)
        applied += 1
        print(f"  [APPLY] {path.name}: {name}")
    check_c_balance(cur, f"{path.name} (after)")
    if applied > 0 and not dry_run:
        path.write_text(cur, encoding="utf-8")
    return applied, skipped


def install_header(dst_dir: Path, dry_run: bool) -> tuple[int, int]:
    src = HERE / HEADER_NAME
    dst = dst_dir / HEADER_NAME
    if not src.exists():
        raise FileNotFoundError(f"Header missing next to patcher: {src}")
    want = src.read_text(encoding="utf-8")
    if dst.exists() and dst.read_text(encoding="utf-8") == want:
        print(f"  [SKIP]  {dst}: already up to date")
        return 0, 1
    if not dry_run:
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dst)
    print(f"  [APPLY] {dst}: installed")
    return 1, 0


def build_kernel_plan(tree: Path) -> list[tuple[Path, list[tuple[str, str, str, str]]]]:
    dev = tree / "bsd/dev"
    return [
        (
            dev / "vayu_cell_data.c",
            [
                (
                    "include_f45_outdoor_logic",
                    HEADER_NAME,
                    "#include <sys/vayu_pas.h>\n",
                    "#include <sys/vayu_pas.h>\n"
                    f"#include <sys/{HEADER_NAME}>\n",
                ),
                (
                    "enforce_wda_dl_agg_zero_on_cell_failover",
                    "vayu_f45_resolve_wda_dl_cfg",
                    '\t\tdata.wda_dl_agg = VAYU_CELL_QMAP;\n'
                    '\t\t{\n'
                    '\t\t\t/* f41-04: vayu_cell_failover enforces WDA DL agg=0 + 1x16384 */\n'
                    '\t\t\tuint32_t f37 = 0, f38 = 0, cf = 0;\n'
                    '\t\t\tif (PE_parse_boot_argn("vayu_f37", &f37, sizeof(f37)) && f37 != 0) data.wda_dl_agg = 0;\n'
                    '\t\t\tif ((PE_parse_boot_argn("vayu_f38", &f38, sizeof(f38)) && f38 != 0) ||\n'
                    '\t\t\t    (PE_parse_boot_argn("vayu_cell_failover", &cf, sizeof(cf)) && cf != 0)) cell_lte_fix = 1;\n'
                    '\t\t\tPE_parse_boot_argn("vayu_lte_fix", &cell_lte_fix, sizeof(cell_lte_fix));\n'
                    '\t\t\tif (cell_lte_fix != 0) {\n'
                    '\t\t\t\tdata.wda_dl_agg = 0;\n'
                    '\t\t\t\tuint32_t tmp = 0;\n'
                    '\t\t\t\tif (!PE_parse_boot_argn("vayu_cell_wda_dl_datagrams", &tmp, sizeof(tmp))) {\n'
                    '\t\t\t\t\tdata.wda_dl_datagrams = 1;\n'
                    '\t\t\t\t}\n'
                    '\t\t\t\tif (!PE_parse_boot_argn("vayu_cell_wda_dl_size", &tmp, sizeof(tmp))) {\n'
                    '\t\t\t\t\tdata.wda_dl_size = VAYU_BBQ_WDA_DL_SIZE_FIX;\n'
                    '\t\t\t\t}\n'
                    '\t\t\t}\n'
                    '\t\t}\n'
                    '\t\tv = data.wda_dl_agg;\n'
                    '\t\tif (PE_parse_boot_argn("vayu_cell_wda_dl_agg", &v, sizeof(v)) && v <= 0x11) {\n'
                    '\t\t\tdata.wda_dl_agg = v;\n'
                    '\t\t}\n',
                    '\t\t{\n'
                    '\t\t\t/* f45-10: enforce data.wda_dl_agg = 0 whenever vayu_cell_failover != 0 (not only vayu_f37) */\n'
                    '\t\t\tuint32_t f37 = 0, f38 = 0, cf = 0, lte_val = 0, tmp = 0, agg_val = 0;\n'
                    '\t\t\tbool has_lte, has_dgrams, has_sz, has_agg;\n'
                    '\t\t\tstruct vayu_f45_wda_cfg wcfg;\n'
                    '\t\t\t(void)PE_parse_boot_argn("vayu_f37", &f37, sizeof(f37));\n'
                    '\t\t\t(void)PE_parse_boot_argn("vayu_f38", &f38, sizeof(f38));\n'
                    '\t\t\t(void)PE_parse_boot_argn("vayu_cell_failover", &cf, sizeof(cf));\n'
                    '\t\t\thas_lte = PE_parse_boot_argn("vayu_lte_fix", &lte_val, sizeof(lte_val));\n'
                    '\t\t\thas_dgrams = PE_parse_boot_argn("vayu_cell_wda_dl_datagrams", &tmp, sizeof(tmp));\n'
                    '\t\t\thas_sz = PE_parse_boot_argn("vayu_cell_wda_dl_size", &tmp, sizeof(tmp));\n'
                    '\t\t\thas_agg = PE_parse_boot_argn("vayu_cell_wda_dl_agg", &agg_val, sizeof(agg_val));\n'
                    '\t\t\twcfg = vayu_f45_resolve_wda_dl_cfg(VAYU_CELL_QMAP, data.wda_dl_datagrams,\n'
                    '\t\t\t    data.wda_dl_size, VAYU_BBQ_WDA_DL_SIZE_FIX,\n'
                    '\t\t\t    f37, f38, cf, has_lte, lte_val, has_dgrams, has_sz, has_agg, agg_val);\n'
                    '\t\t\tdata.wda_dl_agg = wcfg.wda_dl_agg;\n'
                    '\t\t\tdata.wda_dl_datagrams = wcfg.wda_dl_datagrams;\n'
                    '\t\t\tdata.wda_dl_size = wcfg.wda_dl_size;\n'
                    '\t\t\tcell_lte_fix = wcfg.cell_lte_fix;\n'
                    '\t\t}\n',
                ),
            ],
        )
    ]


def build_userland_plan(ul_src: Path) -> list[tuple[Path, list[tuple[str, str, str, str]]]]:
    plan: list[tuple[Path, list[tuple[str, str, str, str]]]] = []

    # ------------------------------------------------------------------
    # 1. net_test.m — fail-CLOSED kern.vayu_wifi_sta + stale Wi-Fi scrub
    # ------------------------------------------------------------------
    plan.append((
        ul_src / "net_test.m",
        [
            (
                "include_f45_outdoor_logic",
                HEADER_NAME,
                '#include "vayu_street_net_power_logic.h"\n',
                '#include "vayu_street_net_power_logic.h"\n'
                f'#include "{HEADER_NAME}"\n',
            ),
            (
                "fix_wifi_sta_linked_fail_closed_and_add_configd_scrub",
                "vayu_f45_wifi_sta_linked_from_sysctl",
                'static bool\n'
                'cell_net_wifi_sta_linked(void)\n'
                '{\n'
                '\tchar sta[384] = "";\n'
                '\tsize_t len = sizeof(sta) - 1;\n'
                '\tif (sysctlbyname("kern.vayu_wifi_sta", sta, &len, NULL, 0) != 0) {\n'
                '\t\treturn true; /* fallback to SCDynamicStore if sysctl absent */\n'
                '\t}\n'
                '\tsta[len < sizeof(sta) ? len : sizeof(sta) - 1] = 0;\n'
                '\treturn strstr(sta, "state=4") != NULL;\n'
                '}\n',
                'static bool\n'
                'cell_net_wifi_sta_linked(void)\n'
                '{\n'
                '\tchar sta[384] = "";\n'
                '\tsize_t len = sizeof(sta) - 1;\n'
                '\tint rc = sysctlbyname("kern.vayu_wifi_sta", sta, &len, NULL, 0);\n'
                '\tif (rc != 0) {\n'
                '\t\t/* f45-10: fail-CLOSED (false) when Wi-Fi STA kernel state cannot be verified */\n'
                '\t\treturn vayu_f45_wifi_sta_linked_from_sysctl(rc, NULL, 0);\n'
                '\t}\n'
                '\tsize_t used = len < sizeof(sta) ? len : sizeof(sta) - 1;\n'
                '\tsta[used] = 0;\n'
                '\treturn vayu_f45_wifi_sta_linked_from_sysctl(0, sta, used);\n'
                '}\n'
                '\n'
                '/* f45-10: Enumerate SCDynamicStore service UUIDs attached to Wi-Fi en0 (excluding kCellSvc). */\n'
                'static NSArray<NSString *> *\n'
                'cell_net_find_en0_wifi_services(SCDynamicStoreRef st, NSString *cellSvcUuid)\n'
                '{\n'
                '\tNSMutableSet<NSString *> *uuids = [NSMutableSet set];\n'
                '\tif (st == NULL) {\n'
                '\t\treturn @[];\n'
                '\t}\n'
                '\tNSArray *stateV4Keys = CFBridgingRelease(SCDynamicStoreCopyKeyList(\n'
                '\t    st, CFSTR("State:/Network/Service/[^/]+/IPv4")));\n'
                '\tif ([stateV4Keys isKindOfClass:NSArray.class]) {\n'
                '\t\tfor (id kObj in stateV4Keys) {\n'
                '\t\t\tif (![kObj isKindOfClass:NSString.class]) continue;\n'
                '\t\t\tNSString *key = (NSString *)kObj;\n'
                '\t\t\tNSArray<NSString *> *parts = [key componentsSeparatedByString:@"/"];\n'
                '\t\t\tif (parts.count < 5) continue;\n'
                '\t\t\tNSString *svc = parts[3];\n'
                '\t\t\tNSDictionary *val = CFBridgingRelease(SCDynamicStoreCopyValue(st, (__bridge CFStringRef)key));\n'
                '\t\t\tNSString *ifn = [val isKindOfClass:NSDictionary.class] ? val[@"InterfaceName"] : nil;\n'
                '\t\t\tif ([ifn isKindOfClass:NSString.class] &&\n'
                '\t\t\t    vayu_f45_service_is_en0_wifi(svc.UTF8String, cellSvcUuid.UTF8String, ifn.UTF8String)) {\n'
                '\t\t\t\t[uuids addObject:svc];\n'
                '\t\t\t}\n'
                '\t\t}\n'
                '\t}\n'
                '\tNSArray *setupIfKeys = CFBridgingRelease(SCDynamicStoreCopyKeyList(\n'
                '\t    st, CFSTR("Setup:/Network/Service/[^/]+/Interface")));\n'
                '\tif ([setupIfKeys isKindOfClass:NSArray.class]) {\n'
                '\t\tfor (id kObj in setupIfKeys) {\n'
                '\t\t\tif (![kObj isKindOfClass:NSString.class]) continue;\n'
                '\t\t\tNSString *key = (NSString *)kObj;\n'
                '\t\t\tNSArray<NSString *> *parts = [key componentsSeparatedByString:@"/"];\n'
                '\t\t\tif (parts.count < 5) continue;\n'
                '\t\t\tNSString *svc = parts[3];\n'
                '\t\t\tNSDictionary *val = CFBridgingRelease(SCDynamicStoreCopyValue(st, (__bridge CFStringRef)key));\n'
                '\t\t\tNSString *dev = [val isKindOfClass:NSDictionary.class] ? val[@"DeviceName"] : nil;\n'
                '\t\t\tif (![dev isKindOfClass:NSString.class] ||\n'
                '\t\t\t    !vayu_f45_service_is_en0_wifi(svc.UTF8String, cellSvcUuid.UTF8String, dev.UTF8String)) {\n'
                '\t\t\t\tcontinue;\n'
                '\t\t\t}\n'
                '\t\t\tNSString *sk4 = [NSString stringWithFormat:@"State:/Network/Service/%@/IPv4", svc];\n'
                '\t\t\tNSString *skd = [NSString stringWithFormat:@"State:/Network/Service/%@/DNS", svc];\n'
                '\t\t\tif (CFBridgingRelease(SCDynamicStoreCopyValue(st, (__bridge CFStringRef)sk4)) != nil ||\n'
                '\t\t\t    CFBridgingRelease(SCDynamicStoreCopyValue(st, (__bridge CFStringRef)skd)) != nil) {\n'
                '\t\t\t\t[uuids addObject:svc];\n'
                '\t\t\t}\n'
                '\t\t}\n'
                '\t}\n'
                '\treturn uuids.allObjects;\n'
                '}\n'
                '\n'
                '/* f45-10: Actively scrub stale Wi-Fi configd keys when en0 link drops outdoors.\n'
                ' * Returns true if stale Wi-Fi state was scrubbed (caller should re-evaluate cellular rank). */\n'
                'static bool\n'
                'cell_net_scrub_stale_wifi_configd(SCDynamicStoreRef st, NSString *cellSvcUuid,\n'
                '    struct vayu_f45_wifi_scrub_state *scrubState, bool staUp)\n'
                '{\n'
                '\tif (st == NULL || scrubState == NULL) {\n'
                '\t\treturn false;\n'
                '\t}\n'
                '\tNSDictionary *en0Link = CFBridgingRelease(SCDynamicStoreCopyValue(st, CFSTR("State:/Network/Interface/en0/Link")));\n'
                '\tNSDictionary *en0V4 = CFBridgingRelease(SCDynamicStoreCopyValue(st, CFSTR("State:/Network/Interface/en0/IPv4")));\n'
                '\tBOOL en0Active = [en0Link isKindOfClass:NSDictionary.class] && [en0Link[@"Active"] boolValue];\n'
                '\tBOOL en0HasIp = [en0V4 isKindOfClass:NSDictionary.class] &&\n'
                '\t    [en0V4[@"Addresses"] isKindOfClass:NSArray.class] && ((NSArray *)en0V4[@"Addresses"]).count > 0;\n'
                '\tNSArray<NSString *> *wifiSvcs = staUp ? @[] : cell_net_find_en0_wifi_services(st, cellSvcUuid);\n'
                '\tstruct vayu_f45_wifi_scrub_actions act = vayu_f45_wifi_configd_scrub_step(\n'
                '\t    true, scrubState, staUp, en0Active ? true : false, en0HasIp ? true : false,\n'
                '\t    wifiSvcs.count > 0);\n'
                '\tif (!act.scrub_now) {\n'
                '\t\treturn false;\n'
                '\t}\n'
                '\tNSMutableDictionary *toSet = [NSMutableDictionary dictionary];\n'
                '\tNSMutableArray<NSString *> *toRemove = [NSMutableArray array];\n'
                '\tif (act.set_en0_link_inactive) {\n'
                '\t\ttoSet[@"State:/Network/Interface/en0/Link"] = @{ @"Active" : @NO };\n'
                '\t}\n'
                '\tif (act.remove_en0_ipv4) {\n'
                '\t\t[toRemove addObject:@"State:/Network/Interface/en0/IPv4"];\n'
                '\t}\n'
                '\tif (act.remove_wifi_svc_ipv4_dns) {\n'
                '\t\tfor (NSString *svc in wifiSvcs) {\n'
                '\t\t\t[toRemove addObject:[NSString stringWithFormat:@"State:/Network/Service/%@/IPv4", svc]];\n'
                '\t\t\t[toRemove addObject:[NSString stringWithFormat:@"State:/Network/Service/%@/DNS", svc]];\n'
                '\t\t}\n'
                '\t}\n'
                '\tBOOL ok = SCDynamicStoreSetMultiple(st,\n'
                '\t    toSet.count > 0 ? (__bridge CFDictionaryRef)toSet : NULL,\n'
                '\t    toRemove.count > 0 ? (__bridge CFArrayRef)toRemove : NULL,\n'
                '\t    NULL);\n'
                '\tif (!ok && act.demote_wifi_rank_fallback && wifiSvcs.count > 0) {\n'
                '\t\t/* Fallback: if IPConfiguration holds a session lock on removal, demote Wi-Fi PrimaryRank=Never */\n'
                '\t\tNSMutableDictionary *demote = [NSMutableDictionary dictionary];\n'
                '\t\tdemote[@"State:/Network/Interface/en0/Link"] = @{ @"Active" : @NO };\n'
                '\t\tfor (NSString *svc in wifiSvcs) {\n'
                '\t\t\tNSString *k = [NSString stringWithFormat:@"State:/Network/Service/%@/IPv4", svc];\n'
                '\t\t\tNSDictionary *cur = CFBridgingRelease(SCDynamicStoreCopyValue(st, (__bridge CFStringRef)k));\n'
                '\t\t\tif ([cur isKindOfClass:NSDictionary.class]) {\n'
                '\t\t\t\tNSMutableDictionary *mut = [cur mutableCopy];\n'
                '\t\t\t\tmut[@"PrimaryRank"] = @"Never";\n'
                '\t\t\t\tdemote[k] = mut;\n'
                '\t\t\t}\n'
                '\t\t}\n'
                '\t\tok = SCDynamicStoreSetMultiple(st, (__bridge CFDictionaryRef)demote, NULL, NULL);\n'
                '\t}\n'
                '\tprintf("net_test: cell-net: f45-10 scrubbed stale Wi-Fi configd keys (edge=%d svcs=%lu en0Act=%d en0Ip=%d ok=%d)\\n",\n'
                '\t    act.link_drop_edge ? 1 : 0, (unsigned long)wifiSvcs.count,\n'
                '\t    en0Active ? 1 : 0, en0HasIp ? 1 : 0, ok ? 1 : 0);\n'
                '\treturn act.force_cell_republish;\n'
                '}\n',
            ),
            (
                "init_wifi_scrub_state_in_cell_net",
                "wifi_scrub_f45",
                '\tenum vayu_f41_rank f41_rank = VAYU_F41_RANK_LAST;\n'
                '\tNSString *lastSig = nil;\n',
                '\tenum vayu_f41_rank f41_rank = VAYU_F41_RANK_LAST;\n'
                '\tstruct vayu_f45_wifi_scrub_state wifi_scrub_f45;\n'
                '\tvayu_f45_wifi_scrub_state_init(&wifi_scrub_f45);\n'
                '\tNSString *lastSig = nil;\n',
            ),
            (
                "invoke_wifi_scrub_each_tick_in_cell_net",
                "staUpTick = cell_failover_f41",
                '\t\t\tif (up == 1 &&\n'
                '\t\t\t    sysctl_line("kern.vayu.cellular_ip", ipbuf, sizeof(ipbuf)) != NULL && ipbuf[0] != 0 &&\n'
                '\t\t\t    show(ifbuf, true)) {\n',
                '\t\t\tbool staUpTick = cell_failover_f41 ? cell_net_wifi_sta_linked() : false;\n'
                '\t\t\tif (cell_failover_f41 && cell_net_scrub_stale_wifi_configd(st, kCellSvc, &wifi_scrub_f45, staUpTick)) {\n'
                '\t\t\t\tlastSig = nil;\n'
                '\t\t\t}\n'
                '\t\t\tif (up == 1 &&\n'
                '\t\t\t    sysctl_line("kern.vayu.cellular_ip", ipbuf, sizeof(ipbuf)) != NULL && ipbuf[0] != 0 &&\n'
                '\t\t\t    show(ifbuf, true)) {\n',
            ),
            (
                "reuse_fail_closed_sta_tick_and_sync_rank_retry",
                "/* f45-10: reuse fail-closed staUpTick */",
                '\t\t\t\t\t\tbool staUp = cell_net_wifi_sta_linked();\n'
                '\t\t\t\t\t\tstruct vayu_f41_failover_decision dec = vayu_f41_cell_failover_eval(\n',
                '\t\t\t\t\t\t/* f45-10: reuse fail-closed staUpTick */\n'
                '\t\t\t\t\t\tbool staUp = staUpTick;\n'
                '\t\t\t\t\t\tstruct vayu_f41_failover_decision dec = vayu_f41_cell_failover_eval(\n',
            ),
            (
                "fix_rank_log_and_retry_sync",
                "retrying promoted",
                '\t\t\t\t\t\tprintf("net_test: cell-net: published %s (%s/%s, %lu DNS, rank=%s)\\n",\n'
                '\t\t\t\t\t\t    ifbuf, mask_ipv4_tail(ip).UTF8String, mask.UTF8String,\n'
                '\t\t\t\t\t\t    (unsigned long)servers.count, use_rank_last ? "Last" : "default");\n'
                '\t\t\t\t\t\t/* Give IPMonitor 2 s to elect Global/IPv4 and Global/DNS; if PrimaryRank=Last\n'
                '\t\t\t\t\t\t * prevented election while no other Global/IPv4 exists, retry without PrimaryRank. */\n'
                '\t\t\t\t\t\tsleep(2);\n'
                '\t\t\t\t\t\tNSDictionary *g4 = CFBridgingRelease(SCDynamicStoreCopyValue(st, CFSTR("State:/Network/Global/IPv4")));\n'
                '\t\t\t\t\t\tNSDictionary *gd = CFBridgingRelease(SCDynamicStoreCopyValue(st, CFSTR("State:/Network/Global/DNS")));\n'
                '\t\t\t\t\t\tNSString *prim = [g4 isKindOfClass:NSDictionary.class] ? g4[@"PrimaryInterface"] : nil;\n'
                '\t\t\t\t\t\tNSArray *gdns = [gd isKindOfClass:NSDictionary.class] ? gd[@"ServerAddresses"] : nil;\n'
                '\t\t\t\t\t\tprintf("net_test: cell-net: Global/IPv4 PrimaryInterface=%s Global/DNS=%lu server(s)\\n",\n'
                '\t\t\t\t\t\t    prim ? prim.UTF8String : "(none)", (unsigned long)(gdns ? gdns.count : 0));\n'
                '\t\t\t\t\t\tif (prim == nil && use_rank_last) {\n'
                '\t\t\t\t\t\t\tprintf("net_test: cell-net: no Global/IPv4 with PrimaryRank=Last; retrying with default rank\\n");\n'
                '\t\t\t\t\t\t\tuse_rank_last = false;\n'
                '\t\t\t\t\t\t\tlastSig = nil;\n'
                '\t\t\t\t\t\t\tcontinue;\n'
                '\t\t\t\t\t\t}\n',
                '\t\t\t\t\t\tconst char *rankStr = (cell_failover_f41 && f41_rank == VAYU_F41_RANK_FIRST)\n'
                '\t\t\t\t\t\t    ? "First" : (use_rank_last ? "Last" : "default");\n'
                '\t\t\t\t\t\tprintf("net_test: cell-net: published %s (%s/%s, %lu DNS, rank=%s)\\n",\n'
                '\t\t\t\t\t\t    ifbuf, mask_ipv4_tail(ip).UTF8String, mask.UTF8String,\n'
                '\t\t\t\t\t\t    (unsigned long)servers.count, rankStr);\n'
                '\t\t\t\t\t\t/* Give IPMonitor 2 s to elect Global/IPv4 and Global/DNS; if PrimaryRank=Last\n'
                '\t\t\t\t\t\t * prevented election while no other Global/IPv4 exists, retry promoted. */\n'
                '\t\t\t\t\t\tsleep(2);\n'
                '\t\t\t\t\t\tNSDictionary *g4 = CFBridgingRelease(SCDynamicStoreCopyValue(st, CFSTR("State:/Network/Global/IPv4")));\n'
                '\t\t\t\t\t\tNSDictionary *gd = CFBridgingRelease(SCDynamicStoreCopyValue(st, CFSTR("State:/Network/Global/DNS")));\n'
                '\t\t\t\t\t\tNSString *prim = [g4 isKindOfClass:NSDictionary.class] ? g4[@"PrimaryInterface"] : nil;\n'
                '\t\t\t\t\t\tNSArray *gdns = [gd isKindOfClass:NSDictionary.class] ? gd[@"ServerAddresses"] : nil;\n'
                '\t\t\t\t\t\tprintf("net_test: cell-net: Global/IPv4 PrimaryInterface=%s Global/DNS=%lu server(s)\\n",\n'
                '\t\t\t\t\t\t    prim ? prim.UTF8String : "(none)", (unsigned long)(gdns ? gdns.count : 0));\n'
                '\t\t\t\t\t\tif (prim == nil && use_rank_last) {\n'
                '\t\t\t\t\t\t\tprintf("net_test: cell-net: no Global/IPv4 with PrimaryRank=Last; retrying promoted\\n");\n'
                '\t\t\t\t\t\t\tuse_rank_last = false;\n'
                '\t\t\t\t\t\t\tif (cell_failover_f41) {\n'
                '\t\t\t\t\t\t\t\tf41_rank = VAYU_F41_RANK_FIRST;\n'
                '\t\t\t\t\t\t\t}\n'
                '\t\t\t\t\t\t\tlastSig = nil;\n'
                '\t\t\t\t\t\t\tcontinue;\n'
                '\t\t\t\t\t\t}\n',
            ),
        ],
    ))

    # ------------------------------------------------------------------
    # 2. apphangd.m — native XPC class scan for callstatecontroller
    #    (TUCallCenter / CSDCallStateController / TUCallServicesInterface)
    # ------------------------------------------------------------------
    plan.append((
        ul_src / "apphangd.m",
        [
            (
                "include_f45_outdoor_logic",
                HEADER_NAME,
                '#include "vayu_f42_03_logic.h"\n',
                '#include "vayu_f42_03_logic.h"\n'
                f'#include "{HEADER_NAME}"\n',
            ),
            (
                "expand_telephony_classes_fallback_prefixes",
                "vayu_f45_xpc_secure_class_allowed",
                '\t\tconst char *extra_foundation[] = {\n'
                '\t\t\t"NSOrderedSet", "NSIndexSet", "NSValue", "NSLocale",\n'
                '\t\t\t"NSPersonNameComponents", "NSDateComponents", "NSAttributedString",\n'
                '\t\t};\n'
                '\t\tfor (unsigned e = 0; e < sizeof(extra_foundation) / sizeof(extra_foundation[0]); e++) {\n'
                '\t\t\tClass fc = NSClassFromString([NSString stringWithUTF8String:extra_foundation[e]]);\n'
                '\t\t\tif (fc != Nil && [fc conformsToProtocol:@protocol(NSSecureCoding)]) {\n'
                '\t\t\t\t[classes addObject:fc];\n'
                '\t\t\t}\n'
                '\t\t}\n'
                '\t}\n'
                '\tcount = objc_getClassList(NULL, 0);\n'
                '\tif (count > 0) {\n'
                '\t\tClass *list = calloc((size_t)count, sizeof(Class));\n'
                '\t\tif (list != NULL) {\n'
                '\t\t\tcount = objc_getClassList(list, count);\n'
                '\t\t\tfor (i = 0; i < count; i++) {\n'
                '\t\t\t\tconst char *name = class_getName(list[i]);\n'
                '\t\t\t\tBOOL match = (name != NULL && strncmp(name, "TU", 2) == 0);\n'
                '\t\t\t\tif (!match && apphang_calls_fix_enabled() && name != NULL) {\n'
                '\t\t\t\t\tmatch = (strncmp(name, "CX", 2) == 0 || strncmp(name, "CN", 2) == 0);\n'
                '\t\t\t\t}\n'
                '\t\t\t\tif (match && [list[i] conformsToProtocol:@protocol(NSSecureCoding)]) {\n'
                '\t\t\t\t\t[classes addObject:list[i]];\n'
                '\t\t\t\t}\n'
                '\t\t\t}\n'
                '\t\t\tfree(list);\n'
                '\t\t}\n'
                '\t}\n',
                '\t\tconst char *extra_foundation[] = {\n'
                '\t\t\t"NSOrderedSet", "NSMutableOrderedSet", "NSIndexSet", "NSValue", "NSLocale",\n'
                '\t\t\t"NSPersonNameComponents", "NSDateComponents", "NSAttributedString",\n'
                '\t\t\t"NSMutableAttributedString", "NSCharacterSet",\n'
                '\t\t};\n'
                '\t\tfor (unsigned e = 0; e < sizeof(extra_foundation) / sizeof(extra_foundation[0]); e++) {\n'
                '\t\t\tClass fc = NSClassFromString([NSString stringWithUTF8String:extra_foundation[e]]);\n'
                '\t\t\tif (fc != Nil && [fc conformsToProtocol:@protocol(NSSecureCoding)]) {\n'
                '\t\t\t\t[classes addObject:fc];\n'
                '\t\t\t}\n'
                '\t\t}\n'
                '\t}\n'
                '\tcount = objc_getClassList(NULL, 0);\n'
                '\tif (count > 0) {\n'
                '\t\tClass *list = calloc((size_t)count, sizeof(Class));\n'
                '\t\tif (list != NULL) {\n'
                '\t\t\tcount = objc_getClassList(list, count);\n'
                '\t\t\tfor (i = 0; i < count; i++) {\n'
                '\t\t\t\tconst char *name = class_getName(list[i]);\n'
                '\t\t\t\tBOOL match = apphang_calls_fix_enabled()\n'
                '\t\t\t\t    ? (vayu_f45_xpc_secure_class_allowed(name) ? YES : NO)\n'
                '\t\t\t\t    : (name != NULL && strncmp(name, "TU", 2) == 0);\n'
                '\t\t\t\tif (match && [list[i] conformsToProtocol:@protocol(NSSecureCoding)]) {\n'
                '\t\t\t\t\t[classes addObject:list[i]];\n'
                '\t\t\t\t}\n'
                '\t\t\t}\n'
                '\t\t\tfree(list);\n'
                '\t\t}\n'
                '\t}\n',
            ),
            (
                "upgrade_native_xpc_discovery_and_ranked_resolver",
                "vayu_f45_xpc_rank_candidate",
                'struct tu_discovered_iface {\n'
                '\tClass cls;\n'
                '\tSEL sel;\n'
                '\tProtocol *proto;\n'
                '\tchar proto_name[128];\n'
                '\tchar source[192];\n'
                '};\n'
                '\n'
                '#define TU_DISCOVERED_MAX 64\n'
                'static struct tu_discovered_iface g_tu_ifaces[TU_DISCOVERED_MAX];\n'
                'static unsigned g_tu_iface_count = 0;\n'
                '\n'
                'static BOOL\n'
                'tu_selector_looks_like_xpc_interface(const char *sel_name)\n'
                '{\n'
                '\tif (sel_name == NULL || strchr(sel_name, \':\') != NULL) {\n'
                '\t\treturn NO;\n'
                '\t}\n'
                '\tif (strstr(sel_name, "XPCInterface") != NULL) {\n'
                '\t\treturn YES;\n'
                '\t}\n'
                '\tif (apphang_voice_f41_enabled() && (strstr(sel_name, "daemonXPCInterface") != NULL ||\n'
                '\t    strstr(sel_name, "Observer") != NULL || strstr(sel_name, "Delegate") != NULL) &&\n'
                '\t    strstr(sel_name, "Interface") != NULL) {\n'
                '\t\treturn YES;\n'
                '\t}\n'
                '\tif (strstr(sel_name, "Interface") != NULL &&\n'
                '\t    (strstr(sel_name, "callServices") != NULL || strstr(sel_name, "CallServices") != NULL ||\n'
                '\t     strstr(sel_name, "Daemon") != NULL || strstr(sel_name, "Server") != NULL ||\n'
                '\t     strstr(sel_name, "Client") != NULL || strstr(sel_name, "Conduit") != NULL ||\n'
                '\t     strstr(sel_name, "CallCenter") != NULL)) {\n'
                '\t\treturn YES;\n'
                '\t}\n'
                '\treturn NO;\n'
                '}\n'
                '\n'
                'static void\n'
                'apple_tu_discover_interfaces(void)\n'
                '{\n'
                '\tint count;\n'
                '\tClass *list;\n'
                '\tClass xpc_cls = [NSXPCInterface class];\n'
                '\n'
                '\tif (!apphang_calls_fix_enabled()) {\n'
                '\t\treturn;\n'
                '\t}\n'
                '\tg_tu_iface_count = 0;\n'
                '\tcount = objc_getClassList(NULL, 0);\n'
                '\tif (count <= 0) {\n'
                '\t\treturn;\n'
                '\t}\n'
                '\tlist = calloc((size_t)count, sizeof(Class));\n'
                '\tif (list == NULL) {\n'
                '\t\treturn;\n'
                '\t}\n'
                '\tcount = objc_getClassList(list, count);\n'
                '\tfor (int i = 0; i < count && g_tu_iface_count < TU_DISCOVERED_MAX; i++) {\n'
                '\t\tClass cls = list[i];\n'
                '\t\tconst char *cname = class_getName(cls);\n'
                '\t\tconst char *img = class_getImageName(cls);\n'
                '\t\tBOOL candidate = (cls == xpc_cls) ||\n'
                '\t\t    (cname != NULL && strncmp(cname, "TU", 2) == 0) ||\n'
                '\t\t    (img != NULL && strstr(img, "TelephonyUtilities") != NULL);\n'
                '\t\tif (!candidate) {\n'
                '\t\t\tcontinue;\n'
                '\t\t}\n'
                '\t\tClass meta = object_getClass((id)cls);\n'
                '\t\tif (meta == Nil) {\n'
                '\t\t\tcontinue;\n'
                '\t\t}\n'
                '\t\tunsigned int mcount = 0;\n'
                '\t\tMethod *methods = class_copyMethodList(meta, &mcount);\n'
                '\t\tfor (unsigned int m = 0; m < mcount && g_tu_iface_count < TU_DISCOVERED_MAX; m++) {\n'
                '\t\t\tSEL sel = method_getName(methods[m]);\n'
                '\t\t\tconst char *sname = sel != NULL ? sel_getName(sel) : NULL;\n'
                '\t\t\tconst char *enc = method_getTypeEncoding(methods[m]);\n'
                '\t\t\tif (!tu_selector_looks_like_xpc_interface(sname)) {\n'
                '\t\t\t\tcontinue;\n'
                '\t\t\t}\n'
                '\t\t\tif (method_getNumberOfArguments(methods[m]) != 2 || enc == NULL || enc[0] != \'@\') {\n'
                '\t\t\t\tcontinue;\n'
                '\t\t\t}\n'
                '\t\t\t@try {\n'
                '\t\t\t\tid obj = ((id (*)(id, SEL))objc_msgSend)(cls, sel);\n'
                '\t\t\t\tif (obj != nil && [obj isKindOfClass:xpc_cls]) {\n'
                '\t\t\t\t\tNSXPCInterface *iface = (NSXPCInterface *)obj;\n'
                '\t\t\t\t\tProtocol *p = iface.protocol;\n'
                '\t\t\t\t\tif (p != nil) {\n'
                '\t\t\t\t\t\tconst char *pname = protocol_getName(p);\n'
                '\t\t\t\t\t\tstruct tu_discovered_iface *slot = &g_tu_ifaces[g_tu_iface_count++];\n'
                '\t\t\t\t\t\tslot->cls = cls;\n'
                '\t\t\t\t\t\tslot->sel = sel;\n'
                '\t\t\t\t\t\tslot->proto = p;\n'
                '\t\t\t\t\t\tsnprintf(slot->proto_name, sizeof(slot->proto_name), "%s",\n'
                '\t\t\t\t\t\t    pname != NULL ? pname : "?");\n'
                '\t\t\t\t\t\tsnprintf(slot->source, sizeof(slot->source), "+[%s %s]",\n'
                '\t\t\t\t\t\t    cname != NULL ? cname : "?", sname);\n'
                '\t\t\t\t\t\tapphanglog("apple-iface-scan: %s -> %s", slot->source, slot->proto_name);\n'
                '\t\t\t\t\t\tif (strstr(slot->proto_name, "Server") != NULL ||\n'
                '\t\t\t\t\t\t    strstr(slot->proto_name, "Daemon") != NULL) {\n'
                '\t\t\t\t\t\t\tadd_protocol_methods(p);\n'
                '\t\t\t\t\t\t}\n'
                '\t\t\t\t\t}\n'
                '\t\t\t\t}\n'
                '\t\t\t} @catch (NSException *e) {\n'
                '\t\t\t\tapphanglog("apple-iface-scan: +[%s %s] threw %s: %s",\n'
                '\t\t\t\t    cname ? cname : "?", sname, e.name.UTF8String, e.reason.UTF8String);\n'
                '\t\t\t}\n'
                '\t\t}\n'
                '\t\tfree(methods);\n'
                '\t}\n'
                '\tfree(list);\n'
                '\tapphanglog("apple-iface-scan: discovered %u native TelephonyUtilities NSXPCInterface(s)",\n'
                '\t    g_tu_iface_count);\n'
                '}\n'
                '\n'
                'static NSXPCInterface *\n'
                'apple_tu_xpc_interface_for_protocol(NSString *protocolName, NSString *fallbackProtocol, NSString **usedSource)\n'
                '{\n'
                '\tif (!apphang_calls_fix_enabled() || protocolName == nil || g_tu_iface_count == 0) {\n'
                '\t\treturn nil;\n'
                '\t}\n'
                '\tconst char *want = protocolName.UTF8String;\n'
                '\tconst char *fb = fallbackProtocol != nil ? fallbackProtocol.UTF8String : NULL;\n'
                '\t/* Pass 1: exact protocol name match. */\n'
                '\tfor (unsigned i = 0; i < g_tu_iface_count; i++) {\n'
                '\t\tif (strcmp(g_tu_ifaces[i].proto_name, want) == 0) {\n'
                '\t\t\t@try {\n'
                '\t\t\t\tid obj = ((id (*)(id, SEL))objc_msgSend)(g_tu_ifaces[i].cls, g_tu_ifaces[i].sel);\n'
                '\t\t\t\tif (obj != nil && [obj isKindOfClass:[NSXPCInterface class]]) {\n'
                '\t\t\t\t\tif (usedSource != NULL) {\n'
                '\t\t\t\t\t\t*usedSource = [NSString stringWithUTF8String:g_tu_ifaces[i].source];\n'
                '\t\t\t\t\t}\n'
                '\t\t\t\t\treturn (NSXPCInterface *)obj;\n'
                '\t\t\t\t}\n'
                '\t\t\t} @catch (__unused NSException *e) {\n'
                '\t\t\t}\n'
                '\t\t}\n'
                '\t}\n'
                '\t/* Pass 2: fallback protocol name or protocol conformance (e.g. TUCallServicesXPCServer adopts TUCallCenterXPCServer). */\n'
                '\tProtocol *want_p = NSProtocolFromString(protocolName);\n'
                '\tProtocol *fb_p = fallbackProtocol != nil ? NSProtocolFromString(fallbackProtocol) : nil;\n'
                '\tfor (unsigned i = 0; i < g_tu_iface_count; i++) {\n'
                '\t\tBOOL ok = (fb != NULL && strcmp(g_tu_ifaces[i].proto_name, fb) == 0) ||\n'
                '\t\t    (want_p != nil && protocol_conformsToProtocol(g_tu_ifaces[i].proto, want_p)) ||\n'
                '\t\t    (fb_p != nil && protocol_conformsToProtocol(g_tu_ifaces[i].proto, fb_p));\n'
                '\t\tif (ok) {\n'
                '\t\t\t@try {\n'
                '\t\t\t\tid obj = ((id (*)(id, SEL))objc_msgSend)(g_tu_ifaces[i].cls, g_tu_ifaces[i].sel);\n'
                '\t\t\t\tif (obj != nil && [obj isKindOfClass:[NSXPCInterface class]]) {\n'
                '\t\t\t\t\tif (usedSource != NULL) {\n'
                '\t\t\t\t\t\t*usedSource = [NSString stringWithUTF8String:g_tu_ifaces[i].source];\n'
                '\t\t\t\t\t}\n'
                '\t\t\t\t\treturn (NSXPCInterface *)obj;\n'
                '\t\t\t\t}\n'
                '\t\t\t} @catch (__unused NSException *e) {\n'
                '\t\t\t}\n'
                '\t\t}\n'
                '\t}\n'
                '\treturn nil;\n'
                '}\n'
                '\n'
                'static NSXPCInterface *\n'
                'apple_tu_xpc_interface(NSString *selectorName, NSString **usedSource)\n'
                '{\n'
                '\tstatic const char *const kOwners[] = {\n'
                '\t\t"NSXPCInterface",\n'
                '\t\t"TUCallServicesInterface",\n'
                '\t\t"TUCallProviderManagerXPCClient",\n'
                '\t\t"TUCallCapabilitiesXPCClient",\n'
                '\t\t"TUCallHistoryControllerXPCClient",\n'
                '\t\t"TUCallHistoryManagerXPCClient",\n'
                '\t\t"TUConversationManagerXPCClient",\n'
                '\t\t"TUNeighborhoodActivityConduitXPCClient",\n'
                '\t};\n',
                'struct tu_discovered_iface {\n'
                '\tClass cls;\n'
                '\tSEL sel;\n'
                '\tProtocol *proto;\n'
                '\tchar class_name[96];\n'
                '\tchar sel_name[96];\n'
                '\tchar proto_name[128];\n'
                '\tchar source[208];\n'
                '};\n'
                '\n'
                '#define TU_DISCOVERED_MAX 256\n'
                'static struct tu_discovered_iface g_tu_ifaces[TU_DISCOVERED_MAX];\n'
                'static unsigned g_tu_iface_count = 0;\n'
                '\n'
                'static BOOL\n'
                'tu_selector_looks_like_xpc_interface(const char *sel_name)\n'
                '{\n'
                '\treturn vayu_f45_xpc_selector_side(sel_name) != VAYU_F45_XPC_SIDE_NONE ? YES : NO;\n'
                '}\n'
                '\n'
                'static void\n'
                'apple_tu_scan_one_class(Class cls, Class xpc_cls)\n'
                '{\n'
                '\tconst char *cname = class_getName(cls);\n'
                '\tBOOL is_xpc = (cls == xpc_cls);\n'
                '\tClass meta = object_getClass((id)cls);\n'
                '\tif (meta == Nil) {\n'
                '\t\treturn;\n'
                '\t}\n'
                '\tunsigned int mcount = 0;\n'
                '\tMethod *methods = class_copyMethodList(meta, &mcount);\n'
                '\tfor (unsigned int m = 0; m < mcount && g_tu_iface_count < TU_DISCOVERED_MAX; m++) {\n'
                '\t\tSEL sel = method_getName(methods[m]);\n'
                '\t\tconst char *sname = sel != NULL ? sel_getName(sel) : NULL;\n'
                '\t\tconst char *enc = method_getTypeEncoding(methods[m]);\n'
                '\t\tif (!tu_selector_looks_like_xpc_interface(sname)) {\n'
                '\t\t\tcontinue;\n'
                '\t\t}\n'
                '\t\tif (is_xpc && !vayu_f45_xpc_selector_is_telephony_nsxpc(sname)) {\n'
                '\t\t\tcontinue;\n'
                '\t\t}\n'
                '\t\tif (method_getNumberOfArguments(methods[m]) != 2 || enc == NULL || enc[0] != \'@\') {\n'
                '\t\t\tcontinue;\n'
                '\t\t}\n'
                '\t\t@try {\n'
                '\t\t\tid obj = ((id (*)(id, SEL))objc_msgSend)(cls, sel);\n'
                '\t\t\tif (obj != nil && [obj isKindOfClass:xpc_cls]) {\n'
                '\t\t\t\tNSXPCInterface *iface = (NSXPCInterface *)obj;\n'
                '\t\t\t\tProtocol *p = iface.protocol;\n'
                '\t\t\t\tif (p != nil) {\n'
                '\t\t\t\t\tconst char *pname = protocol_getName(p);\n'
                '\t\t\t\t\tstruct tu_discovered_iface *slot = &g_tu_ifaces[g_tu_iface_count++];\n'
                '\t\t\t\t\tslot->cls = cls;\n'
                '\t\t\t\t\tslot->sel = sel;\n'
                '\t\t\t\t\tslot->proto = p;\n'
                '\t\t\t\t\tsnprintf(slot->class_name, sizeof(slot->class_name), "%s",\n'
                '\t\t\t\t\t    cname != NULL ? cname : "?");\n'
                '\t\t\t\t\tsnprintf(slot->sel_name, sizeof(slot->sel_name), "%s", sname);\n'
                '\t\t\t\t\tsnprintf(slot->proto_name, sizeof(slot->proto_name), "%s",\n'
                '\t\t\t\t\t    pname != NULL ? pname : "?");\n'
                '\t\t\t\t\tsnprintf(slot->source, sizeof(slot->source), "+[%s %s]",\n'
                '\t\t\t\t\t    slot->class_name, slot->sel_name);\n'
                '\t\t\t\t\tapphanglog("apple-iface-scan: %s -> %s", slot->source, slot->proto_name);\n'
                '\t\t\t\t\tif (vayu_f45_xpc_protocol_side(slot->proto_name) == VAYU_F45_XPC_SIDE_SERVER ||\n'
                '\t\t\t\t\t    vayu_f45_xpc_selector_side(slot->sel_name) == VAYU_F45_XPC_SIDE_SERVER) {\n'
                '\t\t\t\t\t\tadd_protocol_methods(p);\n'
                '\t\t\t\t\t}\n'
                '\t\t\t\t}\n'
                '\t\t\t}\n'
                '\t\t} @catch (NSException *e) {\n'
                '\t\t\tapphanglog("apple-iface-scan: +[%s %s] threw %s: %s",\n'
                '\t\t\t    cname ? cname : "?", sname, e.name.UTF8String, e.reason.UTF8String);\n'
                '\t\t}\n'
                '\t}\n'
                '\tfree(methods);\n'
                '}\n'
                '\n'
                'static void\n'
                'apple_tu_discover_interfaces(void)\n'
                '{\n'
                '\tint count;\n'
                '\tClass *list;\n'
                '\tClass xpc_cls = [NSXPCInterface class];\n'
                '\n'
                '\tif (!apphang_calls_fix_enabled()) {\n'
                '\t\treturn;\n'
                '\t}\n'
                '\tg_tu_iface_count = 0;\n'
                '\tcount = objc_getClassList(NULL, 0);\n'
                '\tif (count <= 0) {\n'
                '\t\treturn;\n'
                '\t}\n'
                '\tlist = calloc((size_t)count, sizeof(Class));\n'
                '\tif (list == NULL) {\n'
                '\t\treturn;\n'
                '\t}\n'
                '\tcount = objc_getClassList(list, count);\n'
                '\t/* f45-10 Pass 1: TU* / CSD* / CX* and TelephonyUtilities/CallServices/CallKit classes first */\n'
                '\tfor (int i = 0; i < count && g_tu_iface_count < TU_DISCOVERED_MAX; i++) {\n'
                '\t\tClass cls = list[i];\n'
                '\t\tif (cls == xpc_cls) {\n'
                '\t\t\tcontinue;\n'
                '\t\t}\n'
                '\t\tconst char *cname = class_getName(cls);\n'
                '\t\tconst char *img = class_getImageName(cls);\n'
                '\t\tif (!vayu_f45_xpc_class_candidate(cname, img, false)) {\n'
                '\t\t\tcontinue;\n'
                '\t\t}\n'
                '\t\tapple_tu_scan_one_class(cls, xpc_cls);\n'
                '\t}\n'
                '\t/* f45-10 Pass 2: NSXPCInterface telephony categories */\n'
                '\tif (g_tu_iface_count < TU_DISCOVERED_MAX) {\n'
                '\t\tapple_tu_scan_one_class(xpc_cls, xpc_cls);\n'
                '\t}\n'
                '\tfree(list);\n'
                '\tapphanglog("apple-iface-scan: f45-10 discovered %u native TU/CSD/CX NSXPCInterface(s)",\n'
                '\t    g_tu_iface_count);\n'
                '}\n'
                '\n'
                'static NSXPCInterface *\n'
                'apple_tu_xpc_interface_for_protocol(NSString *protocolName, NSString *fallbackProtocol, NSString **usedSource)\n'
                '{\n'
                '\tif (!apphang_calls_fix_enabled() || protocolName == nil || g_tu_iface_count == 0) {\n'
                '\t\treturn nil;\n'
                '\t}\n'
                '\tconst char *want = protocolName.UTF8String;\n'
                '\tconst char *fb = fallbackProtocol != nil ? fallbackProtocol.UTF8String : NULL;\n'
                '\tenum vayu_f45_xpc_side wanted_side = vayu_f45_xpc_protocol_side(want);\n'
                '\tif (wanted_side != VAYU_F45_XPC_SIDE_SERVER && wanted_side != VAYU_F45_XPC_SIDE_CLIENT) {\n'
                '\t\twanted_side = VAYU_F45_XPC_SIDE_SERVER;\n'
                '\t}\n'
                '\tProtocol *want_p = NSProtocolFromString(protocolName);\n'
                '\tProtocol *fb_p = fallbackProtocol != nil ? NSProtocolFromString(fallbackProtocol) : nil;\n'
                '\tint best_score = 0;\n'
                '\tint best_idx = -1;\n'
                '\tfor (unsigned i = 0; i < g_tu_iface_count; i++) {\n'
                '\t\tbool c_to_w = (want_p != nil && protocol_conformsToProtocol(g_tu_ifaces[i].proto, want_p)) ? true : false;\n'
                '\t\tbool c_to_f = (fb_p != nil && protocol_conformsToProtocol(g_tu_ifaces[i].proto, fb_p)) ? true : false;\n'
                '\t\tbool w_to_c = (want_p != nil && protocol_conformsToProtocol(want_p, g_tu_ifaces[i].proto)) ? true : false;\n'
                '\t\tint score = vayu_f45_xpc_rank_candidate(want, fb, wanted_side,\n'
                '\t\t    g_tu_ifaces[i].class_name, g_tu_ifaces[i].sel_name, g_tu_ifaces[i].proto_name,\n'
                '\t\t    c_to_w, c_to_f, w_to_c);\n'
                '\t\tif (score > best_score) {\n'
                '\t\t\tbest_score = score;\n'
                '\t\t\tbest_idx = (int)i;\n'
                '\t\t}\n'
                '\t}\n'
                '\tif (best_idx >= 0) {\n'
                '\t\tstruct tu_discovered_iface *hit = &g_tu_ifaces[best_idx];\n'
                '\t\t@try {\n'
                '\t\t\tid obj = ((id (*)(id, SEL))objc_msgSend)(hit->cls, hit->sel);\n'
                '\t\t\tif (obj != nil && [obj isKindOfClass:[NSXPCInterface class]]) {\n'
                '\t\t\t\tif (usedSource != NULL) {\n'
                '\t\t\t\t\t*usedSource = [NSString stringWithUTF8String:hit->source];\n'
                '\t\t\t\t}\n'
                '\t\t\t\treturn (NSXPCInterface *)obj;\n'
                '\t\t\t}\n'
                '\t\t} @catch (__unused NSException *e) {\n'
                '\t\t}\n'
                '\t}\n'
                '\treturn nil;\n'
                '}\n'
                '\n'
                'static NSXPCInterface *\n'
                'apple_tu_xpc_interface(NSString *selectorName, NSString **usedSource)\n'
                '{\n'
                '\tstatic const char *const kOwners[] = {\n'
                '\t\t"NSXPCInterface",\n'
                '\t\t"TUCallServicesInterface",\n'
                '\t\t"TUCallCenter",\n'
                '\t\t"CSDCallStateController",\n'
                '\t\t"CSDCallCenter",\n'
                '\t\t"TUCallServicesXPCClient",\n'
                '\t\t"TUCallCenterXPCClient",\n'
                '\t\t"TUCallProviderManagerXPCClient",\n'
                '\t\t"TUCallCapabilitiesXPCClient",\n'
                '\t\t"TUCallHistoryControllerXPCClient",\n'
                '\t\t"TUCallHistoryManagerXPCClient",\n'
                '\t\t"TUConversationManagerXPCClient",\n'
                '\t\t"TUNeighborhoodActivityConduitXPCClient",\n'
                '\t};\n',
            ),
            (
                "probe_callstate_alt_selectors_before_manual",
                "kCallStateAltSrvSels",
                '\t\tNSXPCInterface *apple_srv = apple_tu_xpc_interface(server_iface_sel, &srv_src);\n'
                '\t\tif (apple_srv == nil && protocol_name != nil) {\n'
                '\t\t\tNSString *fb = [protocol_name isEqualToString:@"TUCallServicesXPCServer"] ?\n'
                '\t\t\t    @"TUCallCenterXPCServer" : nil;\n'
                '\t\t\tapple_srv = apple_tu_xpc_interface_for_protocol(protocol_name, fb, &srv_src);\n'
                '\t\t}\n',
                '\t\tNSXPCInterface *apple_srv = apple_tu_xpc_interface(server_iface_sel, &srv_src);\n'
                '\t\tif (apple_srv == nil && protocol_name != nil) {\n'
                '\t\t\tNSString *fb = [protocol_name isEqualToString:@"TUCallServicesXPCServer"] ?\n'
                '\t\t\t    @"TUCallCenterXPCServer" : nil;\n'
                '\t\t\tapple_srv = apple_tu_xpc_interface_for_protocol(protocol_name, fb, &srv_src);\n'
                '\t\t}\n'
                '\t\tif (apple_srv == nil && apphang_calls_fix_enabled() &&\n'
                '\t\t    [self.serviceName rangeOfString:@"callstatecontroller"].location != NSNotFound) {\n'
                '\t\t\tstatic NSString *const kCallStateAltSrvSels[] = {\n'
                '\t\t\t\t@"callServicesDaemonDelegateXPCInterface",\n'
                '\t\t\t\t@"callCenterServerXPCInterface",\n'
                '\t\t\t\t@"callStateControllerServerXPCInterface",\n'
                '\t\t\t\t@"serverXPCInterface",\n'
                '\t\t\t};\n'
                '\t\t\tfor (unsigned k = 0; k < sizeof(kCallStateAltSrvSels) / sizeof(kCallStateAltSrvSels[0]) && apple_srv == nil; k++) {\n'
                '\t\t\t\tapple_srv = apple_tu_xpc_interface(kCallStateAltSrvSels[k], &srv_src);\n'
                '\t\t\t}\n'
                '\t\t}\n',
            ),
            (
                "probe_callstate_alt_client_selectors",
                "kCallStateAltCliSels",
                '\t\t\t\t\tif (cli_proto != nil) {\n'
                '\t\t\t\t\t\tremote = apple_tu_xpc_interface_for_protocol(cli_proto, cli_fb, &apple_cli_src);\n'
                '\t\t\t\t\t}\n'
                '\t\t\t\t}\n',
                '\t\t\t\t\tif (cli_proto != nil) {\n'
                '\t\t\t\t\t\tremote = apple_tu_xpc_interface_for_protocol(cli_proto, cli_fb, &apple_cli_src);\n'
                '\t\t\t\t\t}\n'
                '\t\t\t\t\tif (remote == nil &&\n'
                '\t\t\t\t\t    [self.serviceName rangeOfString:@"callstatecontroller"].location != NSNotFound) {\n'
                '\t\t\t\t\t\tstatic NSString *const kCallStateAltCliSels[] = {\n'
                '\t\t\t\t\t\t\t@"callServicesDaemonObserverXPCInterface",\n'
                '\t\t\t\t\t\t\t@"callCenterClientXPCInterface",\n'
                '\t\t\t\t\t\t\t@"callStateControllerClientXPCInterface",\n'
                '\t\t\t\t\t\t\t@"clientXPCInterface",\n'
                '\t\t\t\t\t\t};\n'
                '\t\t\t\t\t\tfor (unsigned k = 0; k < sizeof(kCallStateAltCliSels) / sizeof(kCallStateAltCliSels[0]) && remote == nil; k++) {\n'
                '\t\t\t\t\t\t\tremote = apple_tu_xpc_interface(kCallStateAltCliSels[k], &apple_cli_src);\n'
                '\t\t\t\t\t\t}\n'
                '\t\t\t\t\t}\n'
                '\t\t\t\t}\n',
            ),
            (
                "optional_callkit_dlopen_before_discovery",
                "CallKit.framework/CallKit",
                '\t\t\tapple_tu_discover_interfaces();\n',
                '\t\t\tif (apphang_calls_fix_enabled()) {\n'
                '\t\t\t\t(void)dlopen("/System/Library/Frameworks/CallKit.framework/CallKit", RTLD_LAZY);\n'
                '\t\t\t}\n'
                '\t\t\tapple_tu_discover_interfaces();\n',
            ),
        ],
    ))

    return plan


def audit_or_update_cmdline(cmdline_path: Path, apply_cmdline: bool, dry_run: bool) -> int:
    if not cmdline_path.exists():
        raise FileNotFoundError(f"Missing cmdline file: {cmdline_path}")
    lines = cmdline_path.read_text(encoding="utf-8").splitlines()
    cmd_idx = -1
    for idx, line in enumerate(lines):
        s = line.strip()
        if s and not s.startswith("#") and "ufs=2" in s:
            cmd_idx = idx
    if cmd_idx < 0:
        raise RuntimeError(f"Could not locate payload cmdline line in {cmdline_path}")

    raw = lines[cmd_idx].strip()
    words = raw.split()
    has_en2 = any(w == "vayu_en2_isolate=1" for w in words)
    changed = False

    if apply_cmdline and not has_en2:
        words = [w for w in words if w.split("=", 1)[0] != "vayu_en2_isolate"]
        words.append("vayu_en2_isolate=1")
        candidate = " ".join(words)
        if len(candidate) + CMDLINE_LOADER_SUFFIX > CMDLINE_PACK_CAP:
            # Safe compaction documented in i16_f43_cmdline_delta.txt:81-83
            if "vayu_modem_keep=1" in words and any(w.startswith("vayu_modem_listen=") for w in words):
                words = [w for w in words if not w.startswith("vayu_modem_listen=")]
                candidate = " ".join(words)
        if len(candidate) + CMDLINE_LOADER_SUFFIX > CMDLINE_PACK_CAP:
            raise RuntimeError(
                f"Cmdline budget EXCEEDED after adding vayu_en2_isolate=1: "
                f"{len(candidate)} + {CMDLINE_LOADER_SUFFIX} = {len(candidate) + CMDLINE_LOADER_SUFFIX} > {CMDLINE_PACK_CAP}"
            )
        raw = candidate
        lines[cmd_idx] = raw
        has_en2 = True
        changed = True
        if not dry_run:
            cmdline_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    total = len(raw) + CMDLINE_LOADER_SUFFIX
    pack_margin = CMDLINE_PACK_CAP - total
    xnu_margin = CMDLINE_XNU_CAP - total
    print(
        f"  [CMDLINE] {cmdline_path.name}: raw={len(raw)} B  +355={total} B / {CMDLINE_PACK_CAP} B "
        f"(pack_margin={pack_margin} B, xnu_margin={xnu_margin} B)  "
        f"vayu_en2_isolate=1:{'YES' if has_en2 else 'MISSING'}  changed={changed}"
    )
    if total > CMDLINE_PACK_CAP:
        raise RuntimeError(f"Cmdline over strict pack cap: {total} > {CMDLINE_PACK_CAP}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Apply F45-10 outdoor daily-driver fixes to iOS 16.5 (i16-f12) kernel & userland."
    )
    ap.add_argument("--tree", type=Path, help="Path to i16-f12/tree (kernel)")
    ap.add_argument("--ul-src", type=Path, help="Path to i16-f12/ul/userland/src (userland)")
    ap.add_argument("--cmdline-file", type=Path, help="Optional cmdline file to audit/update")
    ap.add_argument("--apply-cmdline", action="store_true", help="Ensure vayu_en2_isolate=1 in --cmdline-file")
    ap.add_argument("--dry-run", action="store_true", help="Validate anchors and brace balance without writing")
    args = ap.parse_args()

    if args.tree is None and args.ul_src is None and args.cmdline_file is None:
        ap.error("Provide at least one of --tree, --ul-src, or --cmdline-file")

    total_applied = 0
    total_skipped = 0

    if args.tree is not None:
        a, s = install_header(args.tree / "bsd/sys", args.dry_run)
        total_applied += a
        total_skipped += s
        for path, edits in build_kernel_plan(args.tree):
            a, s = apply_edits(path, edits, args.dry_run)
            total_applied += a
            total_skipped += s

    if args.ul_src is not None:
        a, s = install_header(args.ul_src, args.dry_run)
        total_applied += a
        total_skipped += s
        for path, edits in build_userland_plan(args.ul_src):
            a, s = apply_edits(path, edits, args.dry_run)
            total_applied += a
            total_skipped += s

    if args.cmdline_file is not None:
        audit_or_update_cmdline(args.cmdline_file, args.apply_cmdline, args.dry_run)

    print(
        f"\n[f45-10 i16 outdoor] summary: applied={total_applied} skipped={total_skipped} dry_run={args.dry_run}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())

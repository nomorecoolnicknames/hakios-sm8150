#!/usr/bin/env python3
"""
apply_f46_10_i27_miremote_settings.py -- 2-pass idempotent, brace-checked patcher for Round f46 (F46-10):
  1. --validate-plists: validates com.hakios.lsreg27.plist & vayu_lsreg_f46_entitlements.plist.
  2. --miremote-plist PATH: idempotently updates MiRemote.app/Info.plist for iOS 27 LaunchServices
     (CFBundleIdentifier, CFBundleExecutable, CFBundleIconFiles + CFBundleIcons,
      LSApplicationCategoryType=public.app-category.utilities, DTSDKName=iphoneos27.2, v2.9.0/29).
  3. --launchd-plist PATH: idempotently registers /System/Library/LaunchDaemons/com.hakios.lsreg27.plist
     into iOS 27 /xpc/launchd.plist (verifying KeepAlive=False, RunAtLoad=True, 0 MachServices conflicts).
  4. --launchd-merge-dir DIR: idempotently patches vayu_launchd_merge_rules.f44.{h,c} to protect
     "vayu_lsreg" in VLM_PROTECTED_COMMS and register com.hakios.lsreg27 live when
     /private/bootstrap/bin/vayu_lsreg is present.
  5. --prefs27-dir DIR: idempotently patches vayu_f42_05_logic.h & vayu_libprefs27.f42.m with all
     F46-10 Settings -> General -> About fixes:
       - Fixes F42 vayu_cell27=1 regression where SEID / Postponement / empty-SIM guards were skipped
       - Forces SecureElement=false regardless of vayu_cell27 (vayu has no Apple SE)
       - Adds vayu_prefs27_f46 & vayu_about27_allow_postpone boot-arg gates (mg_patch stays 0 default)
       - Adds iOS 27 Liquid Glass nav bar (largeTitleDisplayMode=Never) & dark/light color/bg polish
       - Hides stale blank EXHost subviews in vp42_populate_inset_table before overlaying UITableView

Strict rules:
  - 2-pass idempotent (pass 2 makes 0 edits, byte-identical output)
  - C/ObjC brace balance check before writing any source file
  - Supports --dry-run / --check (never mutates target when set)

SPDX-License-Identifier: MIT
"""
from __future__ import annotations

import argparse
import os
import plistlib
import sys
from pathlib import Path
from typing import Any

SCRIPT_DIR = Path(__file__).resolve().parent
LSREG_PLIST_KEY = "/System/Library/LaunchDaemons/com.hakios.lsreg27.plist"
LSREG_LABEL = "com.hakios.lsreg27"
LSREG_BIN = "/private/bootstrap/bin/vayu_lsreg"


def check_c_braces(src: str, label: str) -> None:
    """Verify balanced {} outside C/ObjC comments and string/char literals."""
    depth = 0
    i = 0
    n = len(src)
    in_line_comment = False
    in_block_comment = False
    in_str = False
    in_char = False
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if in_line_comment:
            if c == "\n":
                in_line_comment = False
        elif in_block_comment:
            if c == "*" and nxt == "/":
                in_block_comment = False
                i += 1
        elif in_str:
            if c == "\\":
                i += 1
            elif c == '"':
                in_str = False
        elif in_char:
            if c == "\\":
                i += 1
            elif c == "'":
                in_char = False
        else:
            if c == "/" and nxt == "/":
                in_line_comment = True
                i += 1
            elif c == "/" and nxt == "*":
                in_block_comment = True
                i += 1
            elif c == '"':
                in_str = True
            elif c == "'":
                in_char = True
            elif c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth < 0:
                    raise RuntimeError(f"{label}: negative brace depth at offset {i}")
        i += 1
    if depth != 0:
        raise RuntimeError(f"{label}: unbalanced braces (final depth={depth})")


def write_atomic(path: Path, data: bytes) -> None:
    tmp = path.with_name(path.name + ".f46tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def load_lsreg_daemon_dict() -> dict[str, Any]:
    p = SCRIPT_DIR / "com.hakios.lsreg27.plist"
    with p.open("rb") as fh:
        d = plistlib.load(fh)
    if not isinstance(d, dict):
        raise RuntimeError(f"{p}: root is not dict")
    if d.get("Label") != LSREG_LABEL:
        raise RuntimeError(f"{p}: unexpected Label={d.get('Label')!r}")
    pa = d.get("ProgramArguments")
    if not isinstance(pa, list) or not pa or pa[0] != LSREG_BIN:
        raise RuntimeError(f"{p}: unexpected ProgramArguments={pa!r}")
    if d.get("RunAtLoad") is not True:
        raise RuntimeError(f"{p}: RunAtLoad must be True")
    if d.get("KeepAlive") is not False:
        raise RuntimeError(f"{p}: KeepAlive must be False (no crash-loop)")
    if d.get("AbandonProcessGroup") is not True:
        raise RuntimeError(f"{p}: AbandonProcessGroup must be True")
    if "MachServices" in d:
        raise RuntimeError(f"{p}: lsreg27 must claim 0 MachServices")
    return d


def validate_shipped_plists() -> tuple[int, int]:
    """Validate com.hakios.lsreg27.plist and vayu_lsreg_f46_entitlements.plist."""
    d = load_lsreg_daemon_dict()
    ent_path = SCRIPT_DIR / "vayu_lsreg_f46_entitlements.plist"
    with ent_path.open("rb") as fh:
        ent = plistlib.load(fh)
    if not isinstance(ent, dict):
        raise RuntimeError(f"{ent_path}: root is not dict")
    for req_bool in (
        "platform-application",
        "com.apple.private.security.no-sandbox",
        "com.apple.private.security.no-container",
        "com.apple.lsapplicationworkspace.rebuildappdatabases",
        "com.apple.private.coreservices.canmaplsdatabase",
        "com.apple.private.InstallCoordination.allowed",
        "com.apple.private.MobileContainerManager.allowed",
    ):
        if ent.get(req_bool) is not True:
            raise RuntimeError(f"{ent_path}: missing required entitlement {req_bool}")
    spi = ent.get("com.apple.private.mobileinstall.allowedSPI")
    if not isinstance(spi, list) or "InstallForLaunchServices" not in spi or "Register" not in spi:
        raise RuntimeError(f"{ent_path}: incomplete com.apple.private.mobileinstall.allowedSPI")
    print(f"  [PLIST OK] com.hakios.lsreg27.plist (Label={d['Label']}, KeepAlive=False, MachServices=0)")
    print(f"  [PLIST OK] vayu_lsreg_f46_entitlements.plist ({len(ent)} keys, {len(spi)} MobileInstallation SPIs)")
    return (0, 2)


def patch_miremote_info_plist(plist_path: Path, dry_run: bool) -> tuple[int, int]:
    """Ensure MiRemote.app/Info.plist has all required iOS 27 LaunchServices & IconServices keys."""
    with plist_path.open("rb") as fh:
        orig_bytes = fh.read()
    pl = plistlib.loads(orig_bytes)
    if not isinstance(pl, dict):
        raise RuntimeError(f"{plist_path}: root is not dict")

    desired_top = {
        "CFBundleIdentifier": "com.hakios.miremote",
        "CFBundleExecutable": "MiRemote",
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": "2.9.0",
        "CFBundleVersion": "29",
        "DTSDKName": "iphoneos27.2",
        "LSApplicationCategoryType": "public.app-category.utilities",
        "LSRequiresIPhoneOS": True,
        "CFBundleIconFiles": [
            "AppIcon60x60@2x.png",
            "AppIcon60x60@3x.png",
        ],
        "CFBundleIcons": {
            "CFBundlePrimaryIcon": {
                "CFBundleIconFiles": ["AppIcon60x60"],
                "CFBundleIconName": "AppIcon",
            }
        },
    }

    applied = 0
    skipped = 0
    for k, v in desired_top.items():
        if pl.get(k) == v:
            skipped += 1
        else:
            pl[k] = v
            applied += 1

    # Also ensure UIRequiredDeviceCapabilities includes arm64 (never arm64e-only lock)
    caps = pl.get("UIRequiredDeviceCapabilities")
    if not isinstance(caps, list) or "arm64" not in caps:
        pl["UIRequiredDeviceCapabilities"] = ["arm64"]
        applied += 1
    else:
        skipped += 1

    if applied > 0 and not dry_run:
        out_bytes = plistlib.dumps(pl, fmt=plistlib.FMT_XML, sort_keys=True)
        write_atomic(plist_path, out_bytes)

    mode = "dry-run" if dry_run else "applied"
    print(f"  [Info.plist] {plist_path}: {mode} changes={applied} already_ok={skipped}")
    return (applied, skipped)


def patch_launchd_plist(launchd_path: Path, dry_run: bool) -> tuple[int, int]:
    """Idempotently register com.hakios.lsreg27.plist into iOS 27 /xpc/launchd.plist."""
    raw = launchd_path.read_bytes()
    is_bplist = raw.startswith(b"bplist00")
    root = plistlib.loads(raw)
    if not isinstance(root, dict) or not isinstance(root.get("LaunchDaemons"), dict):
        raise RuntimeError(f"{launchd_path}: missing LaunchDaemons dict")

    daemons: dict[str, Any] = root["LaunchDaemons"]
    want = load_lsreg_daemon_dict()
    cur = daemons.get(LSREG_PLIST_KEY)
    if cur == want:
        print(f"  [launchd.plist] {launchd_path}: already has {LSREG_LABEL} (0 edits)")
        return (0, 1)

    daemons[LSREG_PLIST_KEY] = want
    if not dry_run:
        fmt = plistlib.FMT_BINARY if is_bplist else plistlib.FMT_XML
        out_bytes = plistlib.dumps(root, fmt=fmt)
        write_atomic(launchd_path, out_bytes)

    mode = "dry-run" if dry_run else "applied"
    print(f"  [launchd.plist] {launchd_path}: {mode} registered {LSREG_LABEL} (total={len(daemons)})")
    return (1, 0)


def apply_replacements(
    path: Path,
    edits: list[tuple[str, str, str]],
    dry_run: bool,
) -> tuple[int, int]:
    """Apply marker-guarded, 2-pass idempotent edits to a C/ObjC source file with brace check."""
    text = path.read_text(encoding="utf-8")
    applied = 0
    skipped = 0
    for marker, target, replacement in edits:
        if marker in text:
            skipped += 1
            continue
        cnt = text.count(target)
        if cnt != 1:
            raise RuntimeError(
                f"{path}: anchor for {marker} matched {cnt} times (expected 1)"
            )
        text = text.replace(target, replacement, 1)
        applied += 1

    check_c_braces(text, str(path))
    if applied > 0 and not dry_run:
        write_atomic(path, text.encode("utf-8"))
    mode = "dry-run" if dry_run else "applied"
    print(f"  [patch] {path.name}: {mode} edits={applied} skipped={skipped} braces=OK")
    return (applied, skipped)


def patch_launchd_merge_dir(merge_dir: Path, dry_run: bool) -> tuple[int, int]:
    """Patch vayu_launchd_merge_rules.f44.{h,c} to protect vayu_lsreg and register com.hakios.lsreg27."""
    h_path = merge_dir / "vayu_launchd_merge_rules.f44.h"
    c_path = merge_dir / "vayu_launchd_merge_rules.f44.c"
    if not h_path.is_file() or not c_path.is_file():
        raise RuntimeError(f"{merge_dir}: expected vayu_launchd_merge_rules.f44.{{h,c}}")

    h_edits = [
        (
            "F46_10_LSREG27_KEY",
            '#define VLM_KEY_DEAD_BT_KICK    "/System/Library/LaunchDaemons/com.hakios.vayu-bt-kick.plist"',
            '#define VLM_KEY_DEAD_BT_KICK    "/System/Library/LaunchDaemons/com.hakios.vayu-bt-kick.plist"\n'
            '/* F46_10_LSREG27_KEY */\n'
            '#define VLM_KEY_LSREG27         "/System/Library/LaunchDaemons/com.hakios.lsreg27.plist"\n'
            '#define VLM_LABEL_LSREG27       "com.hakios.lsreg27"\n'
            '#define VLM_BIN_LSREG27         "/private/bootstrap/bin/vayu_lsreg"',
        ),
        (
            "F46_10_PROTECT_VAYU_LSREG",
            '    "MobileSafari", "MiRemote", "vayu_irsend"\n};',
            '    "MobileSafari", "MiRemote", "vayu_irsend", "vayu_lsreg", "lsreg27" /* F46_10_PROTECT_VAYU_LSREG */\n};',
        ),
    ]

    c_edits = [
        (
            "F46_10_VLM_MERGE_LSREG27_FN",
            "/* Step 2 + 3 + 4: Read actual launchd.plist (ZERO .base check), merge targeted entries, write atomically. */",
            """/* F46_10_VLM_MERGE_LSREG27_FN: Register one-shot com.hakios.lsreg27 when /private/bootstrap/bin/vayu_lsreg exists */
static void
vlm_merge_lsreg27(CFMutableDictionaryRef launch_daemons)
{
    if (access(VLM_BIN_LSREG27, X_OK) != 0) {
        vlm_log("step 3f: %s absent (skipping com.hakios.lsreg27)", VLM_BIN_LSREG27);
        return;
    }
    CFStringRef key = vlm_cfstr(VLM_KEY_LSREG27);
    if (key == NULL) return;
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (d == NULL) {
        CFRelease(key);
        return;
    }
    vlm_dict_set_cstr(d, "Label", VLM_LABEL_LSREG27);
    CFMutableArrayRef prog = CFArrayCreateMutable(kCFAllocatorDefault, 2, &kCFTypeArrayCallBacks);
    if (prog != NULL) {
        CFStringRef a0 = vlm_cfstr(VLM_BIN_LSREG27);
        CFStringRef a1 = vlm_cfstr("--daemon");
        if (a0 != NULL) { CFArrayAppendValue(prog, a0); CFRelease(a0); }
        if (a1 != NULL) { CFArrayAppendValue(prog, a1); CFRelease(a1); }
        CFStringRef pk = vlm_cfstr("ProgramArguments");
        if (pk != NULL) { CFDictionarySetValue(d, pk, prog); CFRelease(pk); }
        CFRelease(prog);
    }
    vlm_dict_set_cstr(d, "UserName", "root");
    vlm_dict_set_bool(d, "RunAtLoad", true);
    vlm_dict_set_bool(d, "KeepAlive", false);
    vlm_dict_set_cstr(d, "ProcessType", "Background");
    vlm_dict_set_bool(d, "AbandonProcessGroup", true);
    vlm_dict_set_int32(d, "ThrottleInterval", 30);
    vlm_dict_set_cstr(d, "StandardOutPath", "/private/var/tmp/vayu-lsreg27.log");
    vlm_dict_set_cstr(d, "StandardErrorPath", "/private/var/tmp/vayu-lsreg27.log");
    CFDictionarySetValue(launch_daemons, key, d);
    CFRelease(d);
    CFRelease(key);
    vlm_log("step 3f: registered %s (%s --daemon, KeepAlive=false, MachServices=0)",
            VLM_LABEL_LSREG27, VLM_BIN_LSREG27);
}

/* Step 2 + 3 + 4: Read actual launchd.plist (ZERO .base check), merge targeted entries, write atomically. */""",
        ),
        (
            "F46_10_CALL_MERGE_LSREG27",
            "    vlm_purge_dead_jobs(launch_daemons);",
            "    vlm_purge_dead_jobs(launch_daemons);\n"
            "    vlm_merge_lsreg27(launch_daemons); /* F46_10_CALL_MERGE_LSREG27 */",
        ),
    ]

    a1, s1 = apply_replacements(h_path, h_edits, dry_run)
    a2, s2 = apply_replacements(c_path, c_edits, dry_run)
    return (a1 + a2, s1 + s2)


def patch_prefs27_dir(prefs_dir: Path, dry_run: bool) -> tuple[int, int]:
    """Apply all F46-10 Settings -> General -> About fixes to vayu_f42_05_logic.h & vayu_libprefs27.f42.m."""
    h_path = prefs_dir / "vayu_f42_05_logic.h"
    m_path = prefs_dir / "vayu_libprefs27.f42.m"
    if not h_path.is_file() or not m_path.is_file():
        raise RuntimeError(f"{prefs_dir}: expected vayu_f42_05_logic.h and vayu_libprefs27.f42.m")

    h_edits = [
        (
            "F46_10_PREFS27_GATE",
            """\tif (vf42_arg(args, "vayu_prefs27_f42", val, sizeof(val))) {
\t\treturn atoi(val) != 0 ? 1 : 0;
\t}""",
            """\t/* F46_10_PREFS27_GATE: accept vayu_prefs27_f46 (highest precedence) & vayu_i27_f46 */
\tif (vf42_arg(args, "vayu_prefs27_f46", val, sizeof(val))) {
\t\treturn atoi(val) != 0 ? 1 : 0;
\t}
\tif (vf42_arg(args, "vayu_prefs27_f42", val, sizeof(val))) {
\t\treturn atoi(val) != 0 ? 1 : 0;
\t}""",
        ),
        (
            "F46_10_SE_ALWAYS_FALSE",
            """\tif (!has_cell) {
\t\tif (strcmp(name, "cellular-data") == 0 || strcmp(name, "CellularData") == 0) {
\t\t\tif (answer != NULL) *answer = false;
\t\t\tif (why != NULL) *why = "no cellular line";
\t\t\treturn true;
\t\t}
\t\tif (strcmp(name, "SecureElement") == 0) {
\t\t\tif (answer != NULL) *answer = false;
\t\t\tif (why != NULL) *why = "no secure element";
\t\t\treturn true;
\t\t}
\t}""",
            """\t/* F46_10_SE_ALWAYS_FALSE: POCO X3 Pro has NO Apple SecureElement even when vayu_cell27=1 */
\tif (strcmp(name, "SecureElement") == 0) {
\t\tif (answer != NULL) *answer = false;
\t\tif (why != NULL) *why = "no secure element on vayu";
\t\treturn true;
\t}
\tif (!has_cell) {
\t\tif (strcmp(name, "cellular-data") == 0 || strcmp(name, "CellularData") == 0) {
\t\t\tif (answer != NULL) *answer = false;
\t\t\tif (why != NULL) *why = "no cellular line";
\t\t\treturn true;
\t\t}
\t}""",
        ),
    ]

    m_edits = [
        (
            "F46_10_CELL_COLORS_POLISH",
            """            if (tl != nil) {
                ((void (*)(id, SEL, id))objc_msgSend)(tl, sel_registerName("setText:"), row[@"k"]);
            }
            if (dl != nil) {
                ((void (*)(id, SEL, id))objc_msgSend)(dl, sel_registerName("setText:"), row[@"v"]);
                if ([dl respondsToSelector:sel_registerName("setAdjustsFontSizeToFitWidth:")]) {
                    ((void (*)(id, SEL, BOOL))objc_msgSend)(dl, sel_registerName("setAdjustsFontSizeToFitWidth:"), YES);
                }
                if ([dl respondsToSelector:sel_registerName("setMinimumScaleFactor:")]) {
                    ((void (*)(id, SEL, double))objc_msgSend)(dl, sel_registerName("setMinimumScaleFactor:"), 0.75);
                }
            }""",
            """            /* F46_10_CELL_COLORS_POLISH: crisp dark/light colors + middle truncation */
            Class uicCls = objc_lookUpClass("UIColor");
            if (uicCls != Nil) {
                id cellBg = vp42_get((id)uicCls, sel_registerName("secondarySystemGroupedBackgroundColor"));
                if (cellBg != nil && [cell respondsToSelector:sel_registerName("setBackgroundColor:")]) {
                    ((void (*)(id, SEL, id))objc_msgSend)(cell, sel_registerName("setBackgroundColor:"), cellBg);
                }
            }
            if (tl != nil) {
                ((void (*)(id, SEL, id))objc_msgSend)(tl, sel_registerName("setText:"), row[@"k"]);
                if (uicCls != Nil) {
                    id lblCol = vp42_get((id)uicCls, sel_registerName("labelColor"));
                    if (lblCol != nil && [tl respondsToSelector:sel_registerName("setTextColor:")]) {
                        ((void (*)(id, SEL, id))objc_msgSend)(tl, sel_registerName("setTextColor:"), lblCol);
                    }
                }
            }
            if (dl != nil) {
                ((void (*)(id, SEL, id))objc_msgSend)(dl, sel_registerName("setText:"), row[@"v"]);
                if (uicCls != Nil) {
                    id secCol = vp42_get((id)uicCls, sel_registerName("secondaryLabelColor"));
                    if (secCol != nil && [dl respondsToSelector:sel_registerName("setTextColor:")]) {
                        ((void (*)(id, SEL, id))objc_msgSend)(dl, sel_registerName("setTextColor:"), secCol);
                    }
                }
                if ([dl respondsToSelector:sel_registerName("setLineBreakMode:")]) {
                    ((void (*)(id, SEL, NSInteger))objc_msgSend)(dl, sel_registerName("setLineBreakMode:"), (NSInteger)5);
                }
                if ([dl respondsToSelector:sel_registerName("setAdjustsFontSizeToFitWidth:")]) {
                    ((void (*)(id, SEL, BOOL))objc_msgSend)(dl, sel_registerName("setAdjustsFontSizeToFitWidth:"), YES);
                }
                if ([dl respondsToSelector:sel_registerName("setMinimumScaleFactor:")]) {
                    ((void (*)(id, SEL, double))objc_msgSend)(dl, sel_registerName("setMinimumScaleFactor:"), 0.75);
                }
            }""",
        ),
        (
            "F46_10_OVERLAY_BG_POLISH",
            """    ((void (*)(id, SEL, id))objc_msgSend)(view, sel_registerName("addSubview:"), tv);
    ((void (*)(id, SEL))objc_msgSend)(tv, sel_registerName("reloadData"));

    NSString *title = is_ru ? @"Об этом устройстве" : @"About";
    ((void (*)(id, SEL, id))objc_msgSend)(vc, sel_registerName("setTitle:"), title);
    id navItem = vp42_get(vc, sel_registerName("navigationItem"));
    if (navItem != nil) {
        ((void (*)(id, SEL, id))objc_msgSend)(navItem, sel_registerName("setTitle:"), title);
    }""",
            """    /* F46_10_OVERLAY_BG_POLISH: hide stale blank/EXHost subviews + set grouped bg + Never large title */
    NSArray *oldSubs = (NSArray *)vp42_get(view, sel_registerName("subviews"));
    if ([oldSubs isKindOfClass:[NSArray class]]) {
        for (id oldSub in oldSubs) {
            if ([oldSub respondsToSelector:sel_registerName("setHidden:")]) {
                ((void (*)(id, SEL, BOOL))objc_msgSend)(oldSub, sel_registerName("setHidden:"), YES);
            }
        }
    }
    Class uicCls = objc_lookUpClass("UIColor");
    if (uicCls != Nil) {
        id grpBg = vp42_get((id)uicCls, sel_registerName("systemGroupedBackgroundColor"));
        if (grpBg != nil) {
            if ([view respondsToSelector:sel_registerName("setBackgroundColor:")]) {
                ((void (*)(id, SEL, id))objc_msgSend)(view, sel_registerName("setBackgroundColor:"), grpBg);
            }
            if ([tv respondsToSelector:sel_registerName("setBackgroundColor:")]) {
                ((void (*)(id, SEL, id))objc_msgSend)(tv, sel_registerName("setBackgroundColor:"), grpBg);
            }
        }
    }
    if ([tv respondsToSelector:sel_registerName("setCellLayoutMarginsFollowReadableWidth:")]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(tv, sel_registerName("setCellLayoutMarginsFollowReadableWidth:"), YES);
    }
    ((void (*)(id, SEL, id))objc_msgSend)(view, sel_registerName("addSubview:"), tv);
    ((void (*)(id, SEL))objc_msgSend)(tv, sel_registerName("reloadData"));

    NSString *title = is_ru ? @"Об этом устройстве" : @"About";
    ((void (*)(id, SEL, id))objc_msgSend)(vc, sel_registerName("setTitle:"), title);
    id navItem = vp42_get(vc, sel_registerName("navigationItem"));
    if (navItem != nil) {
        ((void (*)(id, SEL, id))objc_msgSend)(navItem, sel_registerName("setTitle:"), title);
        if ([navItem respondsToSelector:sel_registerName("setLargeTitleDisplayMode:")]) {
            ((void (*)(id, SEL, NSInteger))objc_msgSend)(navItem, sel_registerName("setLargeTitleDisplayMode:"), (NSInteger)2);
        }
    }""",
        ),
        (
            "F46_10_VC_POLISH",
            """    id navItem = vp42_get(vc, sel_registerName("navigationItem"));
    if (navItem != nil) {
        ((void (*)(id, SEL, id))objc_msgSend)(navItem, sel_registerName("setTitle:"), title);
    }
    id tv = vp42_get(vc, sel_registerName("tableView"));
    if (tv != nil) {
        ((void (*)(id, SEL, id))objc_msgSend)(tv, sel_registerName("setDataSource:"), ds);
        ((void (*)(id, SEL))objc_msgSend)(tv, sel_registerName("reloadData"));
    }""",
            """    /* F46_10_VC_POLISH: Liquid Glass nav bar (largeTitleDisplayMode=Never) + grouped bg */
    id navItem = vp42_get(vc, sel_registerName("navigationItem"));
    if (navItem != nil) {
        ((void (*)(id, SEL, id))objc_msgSend)(navItem, sel_registerName("setTitle:"), title);
        if ([navItem respondsToSelector:sel_registerName("setLargeTitleDisplayMode:")]) {
            ((void (*)(id, SEL, NSInteger))objc_msgSend)(navItem, sel_registerName("setLargeTitleDisplayMode:"), (NSInteger)2);
        }
    }
    id tv = vp42_get(vc, sel_registerName("tableView"));
    if (tv != nil) {
        Class uicCls = objc_lookUpClass("UIColor");
        if (uicCls != Nil) {
            id grpBg = vp42_get((id)uicCls, sel_registerName("systemGroupedBackgroundColor"));
            if (grpBg != nil && [tv respondsToSelector:sel_registerName("setBackgroundColor:")]) {
                ((void (*)(id, SEL, id))objc_msgSend)(tv, sel_registerName("setBackgroundColor:"), grpBg);
            }
        }
        if ([tv respondsToSelector:sel_registerName("setCellLayoutMarginsFollowReadableWidth:")]) {
            ((void (*)(id, SEL, BOOL))objc_msgSend)(tv, sel_registerName("setCellLayoutMarginsFollowReadableWidth:"), YES);
        }
        ((void (*)(id, SEL, id))objc_msgSend)(tv, sel_registerName("setDataSource:"), ds);
        ((void (*)(id, SEL))objc_msgSend)(tv, sel_registerName("reloadData"));
    }""",
        ),
        (
            "F46_10_SEID_POSTPONE_CELL27_FIX",
            """static id
swizzled_subscriptionContexts(id self, SEL _cmd)
{
    typedef id (*Fn)(id, SEL);
    id res = ((Fn)orig_sim_ctx)(self, _cmd);
    if (g_about_fix && !g_cell27 && res != nil && [res respondsToSelector:@selector(count)] &&
        [(NSArray *)res count] == 0) {
        return nil;
    }
    return res;
}

static NSUInteger
swizzled_mobileEquipmentInfoLength(id self, SEL _cmd)
{
    typedef NSUInteger (*Fn)(id, SEL);
    NSUInteger len = ((Fn)orig_mei_len)(self, _cmd);
    if (g_about_fix && !g_cell27 && len <= 1) {
        return 2;
    }
    return len;
}

static void
swizzled_fetchActivationPolicyState(id self, SEL _cmd)
{
    typedef void (*Fn)(id, SEL);
    if (g_about_fix && !g_cell27) {
        return; /* avoids CoreTelephony postponement XPC stall on Wi-Fi-only / no-SIM boot */
    }
    @try {
        ((Fn)orig_postpone_fetch)(self, _cmd);
    } @catch (NSException *ex) {
        vp42_log("CTPostponement.ex", [[ex reason] UTF8String]);
    }
}

static void
swizzled_setupSEIDSpecifier(id self, SEL _cmd)
{
    typedef void (*Fn)(id, SEL);
    if (g_about_fix && !g_cell27) {
        return; /* avoids SEID / SecureElement XPC hang when no Apple SE is present */
    }
    @try {
        ((Fn)orig_seid_setup)(self, _cmd);
    } @catch (NSException *ex) {
        vp42_log("PSGSEID.ex", [[ex reason] UTF8String]);
    }
}""",
            """/* F46_10_SEID_POSTPONE_CELL27_FIX: keep SEID / Postponement / empty-SIM guards active even when vayu_cell27=1 */
static id
swizzled_subscriptionContexts(id self, SEL _cmd)
{
    typedef id (*Fn)(id, SEL);
    id res = ((Fn)orig_sim_ctx)(self, _cmd);
    if (g_about_fix && res != nil && [res respondsToSelector:@selector(count)] &&
        [(NSArray *)res count] == 0) {
        return nil;
    }
    return res;
}

static NSUInteger
swizzled_mobileEquipmentInfoLength(id self, SEL _cmd)
{
    typedef NSUInteger (*Fn)(id, SEL);
    NSUInteger len = ((Fn)orig_mei_len)(self, _cmd);
    if (g_about_fix && len <= 1) {
        return 2;
    }
    return len;
}

static void
swizzled_fetchActivationPolicyState(id self, SEL _cmd)
{
    typedef void (*Fn)(id, SEL);
    char allow_val[16] = "";
    int allow_postpone = (vf42_arg(cached_bootargs, "vayu_about27_allow_postpone", allow_val, sizeof(allow_val)) &&
                          atoi(allow_val) != 0) ? 1 : 0;
    if (g_about_fix && !allow_postpone) {
        return; /* avoids CoreTelephony postponement XPC stall (ctshimd has no postponement service) */
    }
    @try {
        ((Fn)orig_postpone_fetch)(self, _cmd);
    } @catch (NSException *ex) {
        vp42_log("CTPostponement.ex", [[ex reason] UTF8String]);
    }
}

static void
swizzled_setupSEIDSpecifier(id self, SEL _cmd)
{
    typedef void (*Fn)(id, SEL);
    if (g_about_fix) {
        return; /* POCO X3 Pro (vayu) has NO Apple Secure Element even when vayu_cell27=1 */
    }
    @try {
        ((Fn)orig_seid_setup)(self, _cmd);
    } @catch (NSException *ex) {
        vp42_log("PSGSEID.ex", [[ex reason] UTF8String]);
    }
}""",
        ),
        (
            "F46_10_LOADED_BANNER",
            """    snprintf(msg, sizeof(msg), "loaded (f42 pid=%d fail_open=%d mg_patch=%d)",
        (int)getpid(), gs.failed_open, g_mg_patch);""",
            """    /* F46_10_LOADED_BANNER */
    snprintf(msg, sizeof(msg), "loaded (f46 pid=%d fail_open=%d mg_patch=%d cell27=%d)",
        (int)getpid(), gs.failed_open, g_mg_patch, g_cell27);""",
        ),
    ]

    a1, s1 = apply_replacements(h_path, h_edits, dry_run)
    a2, s2 = apply_replacements(m_path, m_edits, dry_run)
    return (a1 + a2, s1 + s2)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="F46-10 iOS 27 MiRemote LS + Settings/About idempotent patcher")
    ap.add_argument("--validate-plists", action="store_true", help="Validate shipped F46-10 plists")
    ap.add_argument("--miremote-plist", type=Path, help="Patch MiRemote.app/Info.plist")
    ap.add_argument("--launchd-plist", type=Path, help="Register com.hakios.lsreg27 in /xpc/launchd.plist")
    ap.add_argument("--launchd-merge-dir", type=Path, help="Patch vayu_launchd_merge_rules.f44.{h,c}")
    ap.add_argument("--prefs27-dir", type=Path, help="Patch vayu_f42_05_logic.h & vayu_libprefs27.f42.m")
    ap.add_argument("--dry-run", "--check", dest="dry_run", action="store_true", help="Read-only check without writing")
    args = ap.parse_args(argv)

    if not any([
        args.validate_plists,
        args.miremote_plist,
        args.launchd_plist,
        args.launchd_merge_dir,
        args.prefs27_dir,
    ]):
        ap.print_help()
        return 2

    total_applied = 0
    total_skipped = 0

    if args.validate_plists:
        a, s = validate_shipped_plists()
        total_applied += a
        total_skipped += s

    if args.miremote_plist:
        a, s = patch_miremote_info_plist(args.miremote_plist, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.launchd_plist:
        a, s = patch_launchd_plist(args.launchd_plist, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.launchd_merge_dir:
        a, s = patch_launchd_merge_dir(args.launchd_merge_dir, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.prefs27_dir:
        a, s = patch_prefs27_dir(args.prefs27_dir, args.dry_run)
        total_applied += a
        total_skipped += s

    print(f"F46-10 patcher complete: applied={total_applied} skipped={total_skipped} dry_run={int(args.dry_run)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

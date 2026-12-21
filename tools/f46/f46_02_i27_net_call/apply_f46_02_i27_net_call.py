#!/usr/bin/env python3
"""
apply_f46_02_i27_net_call.py — Brace-checked, 2-pass idempotent patcher & plist integrator
for HakiOS iOS 27 (vayu / SM8150) Track F46-02:

  1. --stage-userland <dir>
     Patches staged copies of ctshimd.m & apphangd.m (plus installs vayu_i27_net_call_f46_logic.h)
     for iOS 27 arm64e (-fno-ptrauth-returns -fno-ptrauth-calls, pac_ret=0, pac_call=0):
       - Compile-time ptrauth_returns & ptrauth_calls guards
       - iPhoneOS 27 SDK <xpc/xpc.h> + __asm libSystem.tbd bindings
       - iOS 27 vayu_sms.h v2 #ifdef guards
       - iOS 27 umbrella boot-arg resolution (vayu_i27_f43=1, vayu_cell27=1 + vayu_cell27_data=1 /
         vayu_cell27_outdoor=1, explicit =0 ALWAYS overrides)
       - Ensures F45-10 native callstatecontroller XPC class/selector discovery is present in apphangd.m

  2. --launchd-plist <path>
     Registers com.hakios.net_test, com.hakios.ctshimd, and com.hakios.apphangd into a
     /private/bootstrap/xpc/launchd.plist or /System/Library/xpc/launchd.plist copy using
     plistlib, strips/disables conflicting stock com.apple.telephonyutilities.callservicesd
     (and com.apple.CommCenter if present), and verifies ZERO duplicate MachServices across
     all enabled LaunchDaemons. Strictly 2-pass idempotent.

  3. --launchd-merge-dir <dir>
     Patches copies of vayu_launchd_merge_rules.f44.{h,c} so pre-PID-1 vayu_launchd_merge
     protects "net_test", enforces -fno-ptrauth-calls, and (when opted in via
     vayu_f46_launchd_daemons_enabled(bootargs)) registers com.hakios.{net_test,ctshimd,apphangd}
     into live /System/Library/xpc/launchd.plist and disabled*.plist.

  4. --vayu-shared <dir> (optional)
     Exports read-only kern.vayu_wifi_sta SYSCTL_PROC in bsd/dev/vayu_wifi_sta.c (zero secrets,
     matching i16-f12 state=%u format) so net_test_i27.m can read kern.vayu_wifi_sta natively
     in addition to its ENOENT SIOCGIFFLAGS(en0) fallback.

Never mutates live trees unless explicitly pointed at them; use --dry-run / --check for read-only checks.
"""
from __future__ import annotations

import argparse
import os
import plistlib
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
F45_10_DIR = HERE.parent.parent / "f45-work" / "f45_10_i16_outdoor_fixes"
F46_HEADER = "vayu_i27_net_call_f46_logic.h"
F45_HEADER = "vayu_i16_outdoor_f45_logic.h"

DAEMON_PLIST_SPECS = [
    (
        "/System/Library/LaunchDaemons/com.hakios.net_test.plist",
        HERE / "com.hakios.net_test.plist",
    ),
    (
        "/System/Library/LaunchDaemons/com.hakios.ctshimd.plist",
        HERE / "com.hakios.ctshimd.plist",
    ),
    (
        "/System/Library/LaunchDaemons/com.hakios.apphangd.plist",
        HERE / "com.hakios.apphangd.plist",
    ),
]

CONFLICTING_STOCK_KEYS = (
    "/System/Library/LaunchDaemons/com.apple.CommCenter.plist",
    "/System/Library/LaunchDaemons/com.apple.telephonyutilities.callservicesd.plist",
)
CONFLICTING_STOCK_LABELS = (
    "com.apple.CommCenter",
    "com.apple.telephonyutilities.callservicesd",
)


def check_c_balance(text: str, label: str) -> None:
    """Verify balanced {}, (), [] ignoring C/ObjC strings, char literals, and comments."""
    braces = 0
    parens = 0
    brackets = 0
    i = 0
    n = len(text)
    in_line = False
    in_block = False
    in_str = False
    in_chr = False
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if in_line:
            if c == "\n":
                in_line = False
            i += 1
            continue
        if in_block:
            if c == "*" and nxt == "/":
                in_block = False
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
            in_line = True
            i += 2
            continue
        if c == "/" and nxt == "*":
            in_block = True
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


def install_header(src: Path, dst_dir: Path, dry_run: bool) -> tuple[int, int]:
    dst = dst_dir / src.name
    if not src.exists():
        raise FileNotFoundError(f"Source header missing: {src}")
    want = src.read_text(encoding="utf-8")
    if dst.exists() and dst.read_text(encoding="utf-8") == want:
        print(f"  [SKIP]  {dst.name}: already up to date in {dst_dir}")
        return 0, 1
    if not dry_run:
        dst_dir.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dst)
    print(f"  [APPLY] {dst.name}: installed into {dst_dir}")
    return 1, 0


def guard_ctshim_wap_push(ct_path: Path, dry_run: bool) -> tuple[int, int]:
    """Guard i16 v4 WAP-push fields in ctshimd.m when compiling against i27 vayu_sms.h v2."""
    orig = ct_path.read_text(encoding="utf-8")
    check_c_balance(orig, "ctshimd.m (before wap guard)")
    if "#ifdef VAYU_SMS_F_PORT_ADDRESSING" in orig and "#ifdef VAYU_SMS_F_WAP_PUSH" in orig:
        print("  [SKIP]  ctshimd.m: guard_i27_vayu_sms_v2_wap_fields")
        return 0, 1
    lines = orig.splitlines(True)
    out_lines: list[str] = []
    i = 0
    guarded_port = 0
    guarded_wap = 0
    while i < len(lines):
        if "VAYU_SMS_F_PORT_ADDRESSING" in lines[i]:
            out_lines.append("#ifdef VAYU_SMS_F_PORT_ADDRESSING\n")
            out_lines.append(lines[i])
            out_lines.append('#else\n\t\t    "",\n#endif\n')
            guarded_port += 1
            i += 1
        elif "if ((get.message.flags & VAYU_SMS_F_WAP_PUSH) != 0) {" in lines[i]:
            out_lines.append("#ifdef VAYU_SMS_F_WAP_PUSH\n")
            depth = 0
            while i < len(lines):
                depth += lines[i].count("{") - lines[i].count("}")
                out_lines.append(lines[i])
                i += 1
                if depth == 0:
                    break
            out_lines.append("#endif\n")
            guarded_wap += 1
        else:
            out_lines.append(lines[i])
            i += 1
    if guarded_port != 1 or guarded_wap != 1:
        raise RuntimeError(
            f"ctshimd.m WAP-push guard mismatch: port={guarded_port} wap={guarded_wap}"
        )
    cur = "".join(out_lines)
    check_c_balance(cur, "ctshimd.m (after wap guard)")
    if not dry_run:
        ct_path.write_text(cur, encoding="utf-8")
    print("  [APPLY] ctshimd.m: guard_i27_vayu_sms_v2_wap_fields")
    return 1, 0


def patch_staged_userland(stage_dir: Path, dry_run: bool) -> tuple[int, int]:
    applied = 0
    skipped = 0

    a, s = install_header(HERE / F46_HEADER, stage_dir, dry_run)
    applied += a
    skipped += s
    if not (stage_dir / F45_HEADER).exists() and (F45_10_DIR / F45_HEADER).exists():
        a, s = install_header(F45_10_DIR / F45_HEADER, stage_dir, dry_run)
        applied += a
        skipped += s

    # --- 1. ctshimd.m ---
    ct_path = stage_dir / "ctshimd.m"
    if ct_path.exists():
        ct_edits = [
            (
                "add_pac_compile_guard_and_f46_header",
                F46_HEADER,
                '#include "vayu_sms.h"\n',
                '#if defined(__has_feature)\n'
                '#if __has_feature(ptrauth_returns)\n'
                '#error "ctshimd.m MUST be compiled with -fno-ptrauth-returns for SM8150 iOS 27"\n'
                '#endif\n'
                '#if __has_feature(ptrauth_calls)\n'
                '#error "ctshimd.m MUST be compiled with -fno-ptrauth-calls for SM8150 iOS 27"\n'
                '#endif\n'
                '#endif\n'
                '#include "vayu_sms.h"\n'
                f'#include "{F46_HEADER}"\n',
            ),
            (
                "ios27_sdk_xpc_header_guard_and_asm_links",
                "vayu_i27_xpc_connection_create_mach_service",
                'typedef void *xpc_object_t;\n',
                '#if __has_include(<xpc/xpc.h>)\n'
                '#include <xpc/xpc.h>\n'
                '/* iPhoneOS 27 SDK marks these API_UNAVAILABLE(ios) while exporting them in libSystem.tbd -> libxpc.dylib */\n'
                'extern xpc_connection_t vayu_i27_xpc_connection_create_mach_service(const char *name, dispatch_queue_t queue, uint64_t flags) __asm("_xpc_connection_create_mach_service");\n'
                'extern pid_t vayu_i27_xpc_connection_get_pid(xpc_connection_t connection) __asm("_xpc_connection_get_pid");\n'
                '#define xpc_connection_create_mach_service vayu_i27_xpc_connection_create_mach_service\n'
                '#define xpc_connection_get_pid vayu_i27_xpc_connection_get_pid\n'
                '#else\n'
                'typedef void *xpc_object_t;\n',
            ),
            (
                "close_ios27_sdk_xpc_header_guard",
                'extern char *xpc_copy_description(xpc_object_t object);\n#endif',
                'extern char *xpc_copy_description(xpc_object_t object);\n',
                'extern char *xpc_copy_description(xpc_object_t object);\n#endif\n',
            ),
            (
                "f46_ctshim_i27_umbrella_voice_sanitize",
                "vayu_f46_resolve_ctshim_cfg",
                '\tif (value != nil && bootarg_eq_one("vayu_voice_f41")) {\n',
                '\t{\n'
                '\t\tchar ba_v[4096] = "";\n'
                '\t\tsize_t ba_vlen = sizeof(ba_v) - 1;\n'
                '\t\tif (sysctlbyname("kern.bootargs", ba_v, &ba_vlen, NULL, 0) == 0) {\n'
                '\t\t\tba_v[ba_vlen < sizeof(ba_v) ? ba_vlen : sizeof(ba_v) - 1] = 0;\n'
                '\t\t}\n'
                '\t\tstruct vayu_f46_ctshim_cfg ccfg = vayu_f46_resolve_ctshim_cfg(ba_v);\n'
                '\t\tif (value != nil && ccfg.voice_f41) {\n'
                '\t\t\tchar buf[64];\n'
                '\t\t\tsize_t n = vayu_f41_voice_sanitize_dial(value.UTF8String, buf, sizeof(buf), keys ? true : false);\n'
                '\t\t\treturn n > 0 ? [NSString stringWithUTF8String:buf] : nil;\n'
                '\t\t}\n'
                '\t}\n'
                '\tif (0 && value != nil) {\n',
            ),
            (
                "f46_ctshim_i27_umbrella_hotspot_fix",
                "f46-02: i27 umbrella hotspot_fix",
                '\t\tint f41 = ct_boot_flag_int("vayu_f41_conn");\n'
                '\t\tint hs_arg = ct_boot_flag_int("vayu_hotspot");\n'
                '\t\tint hf = ct_boot_arg_int("vayu_hotspot_fix");\n'
                '\t\tg_hotspot_fix = (hf >= 0) ? (hf != 0) : ((f38 != 0 || f39 != 0 || f41 != 0 || hs_arg != 0) ? 1 : 0);\n',
                '\t\tint f41 = ct_boot_flag_int("vayu_f41_conn");\n'
                '\t\tint i27_f43 = ct_boot_flag_int("vayu_i27_f43");\n'
                '\t\tint c27_on = ct_boot_flag_int("vayu_cell27") != 0 ? 1 : 0;\n'
                '\t\tint c27_data = (c27_on && (ct_boot_flag_int("vayu_cell27_data") != 0 || ct_boot_flag_int("vayu_cell27_outdoor") != 0)) ? 1 : 0;\n'
                '\t\tint hs_arg = ct_boot_flag_int("vayu_hotspot");\n'
                '\t\tint hf = ct_boot_arg_int("vayu_hotspot_fix");\n'
                '\t\t/* f46-02: i27 umbrella hotspot_fix (explicit vayu_hotspot_fix=0 overrides) */\n'
                '\t\tg_hotspot_fix = (hf >= 0) ? (hf != 0) : ((f38 != 0 || f39 != 0 || f41 != 0 || i27_f43 != 0 || c27_data != 0 || hs_arg != 0) ? 1 : 0);\n',
            ),
        ]
        a, s = apply_edits(ct_path, ct_edits, dry_run)
        applied += a
        skipped += s
        a, s = guard_ctshim_wap_push(ct_path, dry_run)
        applied += a
        skipped += s

    # --- 2. apphangd.m ---
    ah_path = stage_dir / "apphangd.m"
    if ah_path.exists():
        # If staged apphangd.m does not yet have F45-10 native callstatecontroller XPC discovery,
        # apply F45-10 userland edits cleanly first!
        ah_txt = ah_path.read_text(encoding="utf-8")
        if "vayu_f45_xpc_rank_candidate" not in ah_txt:
            sys.path.insert(0, str(F45_10_DIR))
            import apply_f45_10_i16_outdoor as f45_10  # type: ignore
            for tpath, tedits in f45_10.build_userland_plan(stage_dir):
                if tpath.name == "apphangd.m":
                    a, s = apply_edits(tpath, tedits, dry_run)
                    applied += a
                    skipped += s

        ah_edits = [
            (
                "add_pac_compile_guard_and_f46_header",
                F46_HEADER,
                f'#include "{F45_HEADER}"\n',
                '#if defined(__has_feature)\n'
                '#if __has_feature(ptrauth_returns)\n'
                '#error "apphangd.m MUST be compiled with -fno-ptrauth-returns for SM8150 iOS 27"\n'
                '#endif\n'
                '#if __has_feature(ptrauth_calls)\n'
                '#error "apphangd.m MUST be compiled with -fno-ptrauth-calls for SM8150 iOS 27"\n'
                '#endif\n'
                '#endif\n'
                f'#include "{F45_HEADER}"\n'
                f'#include "{F46_HEADER}"\n',
            ),
            (
                "f46_apphang_i27_umbrella_calls_and_voice_gates",
                "vayu_f46_resolve_apphang_cfg",
                '/* f38: opt-in gate (vayu_calls_fix=1 or vayu_f38=1 unless vayu_calls_fix=0). */\n'
                'static BOOL\n'
                'apphang_calls_fix_enabled(void)\n'
                '{\n'
                '\tstatic int cached = -1;\n'
                '\tif (cached < 0) {\n'
                '\t\tchar args[4096];\n'
                '\t\tsize_t size = sizeof(args) - 1;\n'
                '\t\tmemset(args, 0, sizeof(args));\n'
                '\t\tif (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0) {\n'
                '\t\t\targs[size < sizeof(args) ? size : sizeof(args) - 1] = 0;\n'
                '\t\t\tif (strstr(args, "vayu_calls_fix=0") != NULL) {\n'
                '\t\t\t\tcached = 0;\n'
                '\t\t\t} else if (strstr(args, "vayu_calls_fix=1") != NULL ||\n'
                '\t\t\t    strstr(args, "vayu_f38=1") != NULL ||\n'
                '\t\t\t    strstr(args, "vayu_voice_f41=1") != NULL) {\n'
                '\t\t\t\tcached = 1;\n'
                '\t\t\t} else {\n'
                '\t\t\t\tcached = 0;\n'
                '\t\t\t}\n'
                '\t\t} else {\n'
                '\t\t\tcached = 0;\n'
                '\t\t}\n'
                '\t}\n'
                '\treturn cached != 0;\n'
                '}\n'
                '\n'
                'static BOOL\n'
                'apphang_voice_f41_enabled(void)\n'
                '{\n'
                '\tstatic int cached = -1;\n'
                '\tif (cached < 0) {\n'
                '\t\tchar args[4096];\n'
                '\t\tsize_t size = sizeof(args) - 1;\n'
                '\t\tmemset(args, 0, sizeof(args));\n'
                '\t\tif (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0) {\n'
                '\t\t\targs[size < sizeof(args) ? size : sizeof(args) - 1] = 0;\n'
                '\t\t\tcached = (strstr(args, "vayu_voice_f41=1") != NULL && strstr(args, "vayu_voice_f41=0") == NULL) ? 1 : 0;\n'
                '\t\t} else {\n'
                '\t\t\tcached = 0;\n'
                '\t\t}\n'
                '\t}\n'
                '\treturn cached != 0;\n'
                '}\n',
                '/* f38/f46-02: opt-in gate honoring i16 flags + iOS 27 umbrellas (explicit =0 overrides). */\n'
                'static struct vayu_f46_apphang_cfg\n'
                'apphang_f46_boot_cfg(void)\n'
                '{\n'
                '\tstatic bool ready = false;\n'
                '\tstatic struct vayu_f46_apphang_cfg cached;\n'
                '\tif (!ready) {\n'
                '\t\tchar args[4096];\n'
                '\t\tsize_t size = sizeof(args) - 1;\n'
                '\t\tmemset(args, 0, sizeof(args));\n'
                '\t\tif (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0) {\n'
                '\t\t\targs[size < sizeof(args) ? size : sizeof(args) - 1] = 0;\n'
                '\t\t\tcached = vayu_f46_resolve_apphang_cfg(args);\n'
                '\t\t} else {\n'
                '\t\t\tmemset(&cached, 0, sizeof(cached));\n'
                '\t\t}\n'
                '\t\tready = true;\n'
                '\t}\n'
                '\treturn cached;\n'
                '}\n'
                '\n'
                'static BOOL\n'
                'apphang_calls_fix_enabled(void)\n'
                '{\n'
                '\treturn apphang_f46_boot_cfg().calls_fix ? YES : NO;\n'
                '}\n'
                '\n'
                'static BOOL\n'
                'apphang_voice_f41_enabled(void)\n'
                '{\n'
                '\treturn apphang_f46_boot_cfg().voice_f41 ? YES : NO;\n'
                '}\n',
            ),
        ]
        a, s = apply_edits(ah_path, ah_edits, dry_run)
        applied += a
        skipped += s

    return applied, skipped


def validate_daemon_plists() -> list[tuple[str, dict]]:
    loaded: list[tuple[str, dict]] = []
    seen_labels: set[str] = set()
    seen_mach: dict[str, str] = {}
    for ld_key, plist_path in DAEMON_PLIST_SPECS:
        if not plist_path.exists():
            raise FileNotFoundError(f"Missing daemon plist: {plist_path}")
        with plist_path.open("rb") as f:
            data = plistlib.load(f)
        if not isinstance(data, dict):
            raise RuntimeError(f"{plist_path.name}: top-level plist must be dict")
        label = data.get("Label")
        prog = data.get("ProgramArguments")
        if not isinstance(label, str) or not label.startswith("com.hakios."):
            raise RuntimeError(f"{plist_path.name}: invalid Label={label!r}")
        if label in seen_labels:
            raise RuntimeError(f"Duplicate daemon Label: {label}")
        seen_labels.add(label)
        if not isinstance(prog, list) or not prog or not str(prog[0]).startswith("/private/bootstrap/bin/"):
            raise RuntimeError(f"{plist_path.name}: invalid ProgramArguments={prog!r}")
        ms = data.get("MachServices")
        if ms is not None:
            if not isinstance(ms, dict):
                raise RuntimeError(f"{plist_path.name}: MachServices must be dict")
            for svc, val in ms.items():
                if not val:
                    continue
                if svc in seen_mach:
                    raise RuntimeError(
                        f"Duplicate MachService {svc!r} across {seen_mach[svc]} and {label}"
                    )
                if "identityservicesd" in svc:
                    raise RuntimeError(
                        f"{plist_path.name}: forbidden identityservicesd MachService {svc!r}"
                    )
                seen_mach[svc] = label
        loaded.append((ld_key, data))
    return loaded


def patch_launchd_plist(plist_path: Path, dry_run: bool) -> tuple[int, int]:
    """Register com.hakios.{net_test,ctshimd,apphangd} in a launchd.plist job cache."""
    if not plist_path.exists():
        raise FileNotFoundError(f"Missing launchd.plist: {plist_path}")
    raw = plist_path.read_bytes()
    fmt = plistlib.FMT_BINARY if raw.startswith(b"bplist") else plistlib.FMT_XML
    root = plistlib.loads(raw)
    if not isinstance(root, dict) or not isinstance(root.get("LaunchDaemons"), dict):
        raise RuntimeError(f"{plist_path}: missing LaunchDaemons dictionary")
    ld = root["LaunchDaemons"]

    daemons = validate_daemon_plists()
    claimed_mach: set[str] = set()
    for _, d in daemons:
        ms = d.get("MachServices")
        if isinstance(ms, dict):
            claimed_mach.update(k for k, v in ms.items() if v)

    applied = 0
    skipped = 0

    # 1. Disable & strip conflicting stock telephony daemons (CommCenter / callservicesd)
    for k, entry in list(ld.items()):
        if not isinstance(entry, dict):
            continue
        lbl = entry.get("Label", "")
        is_conflict = (k in CONFLICTING_STOCK_KEYS) or (lbl in CONFLICTING_STOCK_LABELS)
        if not is_conflict:
            continue
        changed = False
        if entry.get("Disabled") is not True:
            entry["Disabled"] = True
            changed = True
        if entry.get("ThrottleInterval") != 300:
            entry["ThrottleInterval"] = 300
            changed = True
        for drop_k in ("KeepAlive", "RunAtLoad", "LaunchEvents", "EnableTransactions"):
            if drop_k in entry:
                del entry[drop_k]
                changed = True
        ms = entry.get("MachServices")
        if isinstance(ms, dict):
            overlapping = [m for m in list(ms.keys()) if m in claimed_mach]
            if overlapping:
                for m in overlapping:
                    del ms[m]
                if not ms:
                    del entry["MachServices"]
                changed = True
        if changed:
            applied += 1
            print(f"  [APPLY] {plist_path.name}: disabled conflicting stock job {lbl or k}")
        else:
            skipped += 1
            print(f"  [SKIP]  {plist_path.name}: conflicting stock job {lbl or k} already neutralized")

    # 2. Insert/update our 3 F46-02 LaunchDaemons
    for ld_key, daemon_dict in daemons:
        if ld.get(ld_key) == daemon_dict:
            skipped += 1
            print(f"  [SKIP]  {plist_path.name}: {daemon_dict['Label']} already registered")
        else:
            ld[ld_key] = daemon_dict
            applied += 1
            print(f"  [APPLY] {plist_path.name}: registered {daemon_dict['Label']} -> {ld_key}")

    # 3. Audit ZERO duplicate MachServices across all enabled LaunchDaemons for our claimed services
    owners: dict[str, list[str]] = {}
    for k, entry in ld.items():
        if not isinstance(entry, dict) or entry.get("Disabled") is True:
            continue
        ms = entry.get("MachServices")
        if not isinstance(ms, dict):
            continue
        lbl = str(entry.get("Label") or k)
        for svc, v in ms.items():
            if svc in claimed_mach and v:
                owners.setdefault(svc, []).append(lbl)
    dups = {svc: own for svc, own in owners.items() if len(own) != 1}
    if dups:
        raise RuntimeError(f"MachServices conflict audit FAILED in {plist_path}: {dups}")
    print(f"  [AUDIT] {plist_path.name}: all {len(claimed_mach)} claimed MachServices have unique owners (0 conflicts)")

    if applied > 0 and not dry_run:
        out_bytes = plistlib.dumps(root, fmt=fmt)
        tmp = plist_path.with_suffix(plist_path.suffix + ".f46.tmp")
        tmp.write_bytes(out_bytes)
        os.replace(tmp, plist_path)
    return applied, skipped


def patch_launchd_merge_dir(merge_dir: Path, dry_run: bool) -> tuple[int, int]:
    """Upgrade copies of vayu_launchd_merge_rules.f44.{h,c} with F46-02 cellular daemon registration."""
    applied = 0
    skipped = 0
    a, s = install_header(HERE / F46_HEADER, merge_dir, dry_run)
    applied += a
    skipped += s

    hdr = merge_dir / "vayu_launchd_merge_rules.f44.h"
    src = merge_dir / "vayu_launchd_merge_rules.f44.c"

    a, s = apply_edits(
        hdr,
        [
            (
                "protect_net_test_in_vlm_protected_comms",
                '"net_test", "ctshimd", "apphangd"',
                '    "biometrickitd", "vayu_biod", "CommCenter", "ctshimd", "apphangd",\n',
                '    "biometrickitd", "vayu_biod", "CommCenter", "net_test", "ctshimd", "apphangd",\n',
            ),
        ],
        dry_run,
    )
    applied += a
    skipped += s

    a, s = apply_edits(
        src,
        [
            (
                "add_ptrauth_calls_guard_and_f46_header",
                F46_HEADER,
                '#if __has_feature(ptrauth_returns)\n'
                '#error "vayu_launchd_merge_rules.f44.c MUST be compiled with -fno-ptrauth-returns"\n'
                '#endif\n'
                '#endif\n',
                '#if __has_feature(ptrauth_returns)\n'
                '#error "vayu_launchd_merge_rules.f44.c MUST be compiled with -fno-ptrauth-returns"\n'
                '#endif\n'
                '#if __has_feature(ptrauth_calls)\n'
                '#error "vayu_launchd_merge_rules.f44.c MUST be compiled with -fno-ptrauth-calls"\n'
                '#endif\n'
                '#endif\n'
                f'#include "{F46_HEADER}"\n',
            ),
            (
                "add_f46_cell_daemons_merge_step",
                "vlm_merge_f46_cell_daemons",
                '/* Step 2 + 3 + 4: Read actual launchd.plist (ZERO .base check), merge targeted entries, write atomically. */\n',
                'static bool g_f46_register_cell_daemons = false;\n'
                '\n'
                'static void\n'
                'vlm_neutralize_conflict_job(CFMutableDictionaryRef launch_daemons, const char *daemon_key)\n'
                '{\n'
                '    CFStringRef k = vlm_cfstr(daemon_key);\n'
                '    if (k == NULL) return;\n'
                '    CFTypeRef ex = CFDictionaryGetValue(launch_daemons, k);\n'
                '    if (ex != NULL && CFGetTypeID(ex) == CFDictionaryGetTypeID()) {\n'
                '        CFMutableDictionaryRef d = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, (CFDictionaryRef)ex);\n'
                '        if (d != NULL) {\n'
                '            vlm_dict_set_bool(d, "Disabled", true);\n'
                '            vlm_dict_set_int32(d, "ThrottleInterval", VLM_DISABLE_THROTTLE);\n'
                '            for (size_t i = 0; i < 5u; i++) {\n'
                '                (void)vlm_dict_remove_key(d, VLM_DISABLE_REMOVE_KEYS[i]);\n'
                '            }\n'
                '            CFDictionarySetValue(launch_daemons, k, d);\n'
                '            CFRelease(d);\n'
                '            vlm_log("step 3e: neutralized conflicting stock telephony job %s", daemon_key);\n'
                '        }\n'
                '    }\n'
                '    CFRelease(k);\n'
                '}\n'
                '\n'
                'static void\n'
                'vlm_install_hakios_job(CFMutableDictionaryRef launch_daemons, const char *daemon_key,\n'
                '                       const char *label, const char *bin_path, const char *arg1,\n'
                '                       bool keepalive_always, const char *const *mach_svcs, size_t n_mach)\n'
                '{\n'
                '    CFMutableDictionaryRef job = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,\n'
                '        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);\n'
                '    if (job == NULL) return;\n'
                '    vlm_dict_set_cstr(job, "Label", label);\n'
                '    vlm_dict_set_cstr(job, "LimitLoadToSessionType", "System");\n'
                '    vlm_dict_set_cstr(job, "UserName", "root");\n'
                '    vlm_dict_set_bool(job, "RunAtLoad", true);\n'
                '    vlm_dict_set_int32(job, "ThrottleInterval", 5);\n'
                '    vlm_dict_set_cstr(job, "StandardOutPath", "/dev/console");\n'
                '    vlm_dict_set_cstr(job, "StandardErrorPath", "/dev/console");\n'
                '    vlm_dict_set_bool(job, "AbandonProcessGroup", true);\n'
                '    if (keepalive_always) {\n'
                '        vlm_dict_set_bool(job, "KeepAlive", true);\n'
                '    } else {\n'
                '        CFMutableDictionaryRef ka = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,\n'
                '            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);\n'
                '        if (ka != NULL) {\n'
                '            vlm_dict_set_bool(ka, "SuccessfulExit", false);\n'
                '            CFStringRef kk = vlm_cfstr("KeepAlive");\n'
                '            if (kk != NULL) { CFDictionarySetValue(job, kk, ka); CFRelease(kk); }\n'
                '            CFRelease(ka);\n'
                '        }\n'
                '    }\n'
                '    CFMutableArrayRef prog = CFArrayCreateMutable(kCFAllocatorDefault, 2, &kCFTypeArrayCallBacks);\n'
                '    if (prog != NULL) {\n'
                '        CFStringRef p0 = vlm_cfstr(bin_path);\n'
                '        if (p0 != NULL) { CFArrayAppendValue(prog, p0); CFRelease(p0); }\n'
                '        if (arg1 != NULL) {\n'
                '            CFStringRef p1 = vlm_cfstr(arg1);\n'
                '            if (p1 != NULL) { CFArrayAppendValue(prog, p1); CFRelease(p1); }\n'
                '        }\n'
                '        CFStringRef pk = vlm_cfstr("ProgramArguments");\n'
                '        if (pk != NULL) { CFDictionarySetValue(job, pk, prog); CFRelease(pk); }\n'
                '        CFRelease(prog);\n'
                '    }\n'
                '    if (mach_svcs != NULL && n_mach > 0u) {\n'
                '        CFMutableDictionaryRef ms = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,\n'
                '            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);\n'
                '        if (ms != NULL) {\n'
                '            for (size_t i = 0; i < n_mach; i++) {\n'
                '                vlm_dict_set_bool(ms, mach_svcs[i], true);\n'
                '            }\n'
                '            CFStringRef mk = vlm_cfstr("MachServices");\n'
                '            if (mk != NULL) { CFDictionarySetValue(job, mk, ms); CFRelease(mk); }\n'
                '            CFRelease(ms);\n'
                '        }\n'
                '    }\n'
                '    CFStringRef dk = vlm_cfstr(daemon_key);\n'
                '    if (dk != NULL) {\n'
                '        CFDictionarySetValue(launch_daemons, dk, job);\n'
                '        CFRelease(dk);\n'
                '    }\n'
                '    CFRelease(job);\n'
                '    vlm_log("step 3e: registered %s (%s, mach=%zu)", label, bin_path, n_mach);\n'
                '}\n'
                '\n'
                '/* Step 3e (F46-02): Register net_test, ctshimd, apphangd into launchd.plist when opted in. */\n'
                'static void\n'
                'vlm_merge_f46_cell_daemons(CFMutableDictionaryRef launch_daemons)\n'
                '{\n'
                '    if (!g_f46_register_cell_daemons) {\n'
                '        return;\n'
                '    }\n'
                '    vlm_neutralize_conflict_job(launch_daemons, VAYU_F46_CONFLICT_COMMCENTER_KEY);\n'
                '    vlm_neutralize_conflict_job(launch_daemons, VAYU_F46_CONFLICT_CALLSERVICES_KEY);\n'
                '    vlm_install_hakios_job(launch_daemons, VAYU_F46_KEY_NET_TEST, VAYU_F46_LABEL_NET_TEST,\n'
                '        VAYU_F46_BIN_NET_TEST, "cell-net", false, NULL, 0u);\n'
                '    vlm_install_hakios_job(launch_daemons, VAYU_F46_KEY_CTSHIMD, VAYU_F46_LABEL_CTSHIMD,\n'
                '        VAYU_F46_BIN_CTSHIMD, NULL, true, VAYU_F46_CTSHIMD_MACH_SERVICES, VAYU_F46_CTSHIMD_MACH_COUNT);\n'
                '    vlm_install_hakios_job(launch_daemons, VAYU_F46_KEY_APPHANGD, VAYU_F46_LABEL_APPHANGD,\n'
                '        VAYU_F46_BIN_APPHANGD, NULL, true, VAYU_F46_APPHANGD_MACH_SERVICES, VAYU_F46_APPHANGD_MACH_COUNT);\n'
                '}\n'
                '\n'
                '/* Step 2 + 3 + 4: Read actual launchd.plist (ZERO .base check), merge targeted entries, write atomically. */\n',
            ),
            (
                "invoke_f46_cell_daemons_merge",
                "vlm_merge_f46_cell_daemons(launch_daemons);",
                '    vlm_purge_dead_jobs(launch_daemons);\n',
                '    vlm_purge_dead_jobs(launch_daemons);\n'
                '    vlm_merge_f46_cell_daemons(launch_daemons);\n',
            ),
            (
                "enable_f46_cell_daemons_in_disabled_plists",
                "VAYU_F46_CONFLICT_COMMCENTER_LBL",
                '    /* 2. Strictly enforce all VLM_UNDISABLE_COUNT (7) essential daemons <false/> (enabled) */\n'
                '    for (size_t i = 0; i < VLM_UNDISABLE_COUNT; i++) {\n'
                '        if (vlm_dict_ensure_bool(dict, VLM_UNDISABLE_LABELS[i], false)) {\n'
                '            enabled_changed++;\n'
                '        }\n'
                '    }\n',
                '    /* 2. Strictly enforce all VLM_UNDISABLE_COUNT (7) essential daemons <false/> (enabled) */\n'
                '    for (size_t i = 0; i < VLM_UNDISABLE_COUNT; i++) {\n'
                '        if (vlm_dict_ensure_bool(dict, VLM_UNDISABLE_LABELS[i], false)) {\n'
                '            enabled_changed++;\n'
                '        }\n'
                '    }\n'
                '    if (g_f46_register_cell_daemons) {\n'
                '        if (vlm_dict_ensure_bool(dict, VAYU_F46_CONFLICT_COMMCENTER_LBL, true)) disabled_changed++;\n'
                '        if (vlm_dict_ensure_bool(dict, VAYU_F46_CONFLICT_CALLSERVICES_LBL, true)) disabled_changed++;\n'
                '        if (vlm_dict_ensure_bool(dict, VAYU_F46_LABEL_NET_TEST, false)) enabled_changed++;\n'
                '        if (vlm_dict_ensure_bool(dict, VAYU_F46_LABEL_CTSHIMD, false)) enabled_changed++;\n'
                '        if (vlm_dict_ensure_bool(dict, VAYU_F46_LABEL_APPHANGD, false)) enabled_changed++;\n'
                '    }\n',
            ),
            (
                "wire_f46_bootarg_and_cli_flag_in_main",
                "--register-cell-daemons",
                '        } else if (strcmp(argv[i], "--log-path") == 0 && i + 1 < argc) {\n'
                '            log_path = argv[++i];\n'
                '        }\n',
                '        } else if (strcmp(argv[i], "--log-path") == 0 && i + 1 < argc) {\n'
                '            log_path = argv[++i];\n'
                '        } else if (strcmp(argv[i], "--register-cell-daemons") == 0) {\n'
                '            g_f46_register_cell_daemons = true;\n'
                '        }\n',
            ),
            (
                "resolve_f46_cell_daemons_bootarg_in_main",
                "vayu_f46_launchd_daemons_enabled",
                '    if (!force && !vlm_check_bootarg()) {\n',
                '    if (!g_f46_register_cell_daemons) {\n'
                '        char ba_f46[VLM_BOOTARGS_MAX];\n'
                '        size_t bl_f46 = sizeof(ba_f46) - 1u;\n'
                '        memset(ba_f46, 0, sizeof(ba_f46));\n'
                '        if (sysctlbyname("kern.bootargs", ba_f46, &bl_f46, NULL, 0) == 0) {\n'
                '            ba_f46[bl_f46 < sizeof(ba_f46) ? bl_f46 : sizeof(ba_f46) - 1u] = \'\\0\';\n'
                '            g_f46_register_cell_daemons = vayu_f46_launchd_daemons_enabled(ba_f46);\n'
                '        }\n'
                '    }\n'
                '    if (!force && !vlm_check_bootarg()) {\n',
            ),
        ],
        dry_run,
    )
    applied += a
    skipped += s
    return applied, skipped


def patch_vayu_shared_wifi_sysctl(vayu_shared: Path, dry_run: bool) -> tuple[int, int]:
    """Optional: export read-only kern.vayu_wifi_sta SYSCTL_PROC in vayu-shared/bsd/dev/vayu_wifi_sta.c."""
    sta_c = vayu_shared / "bsd/dev/vayu_wifi_sta.c"
    return apply_edits(
        sta_c,
        [
            (
                "include_sys_sysctl_h",
                "#include <sys/sysctl.h>",
                "#include <sys/errno.h>\n",
                "#include <sys/errno.h>\n"
                "#include <sys/sysctl.h>\n",
            ),
            (
                "export_kern_vayu_wifi_sta_sysctl",
                "sta_status_sysctl_i27",
                '\to->log("vayu-wifi: W25r station: the run is over\\n");\n'
                '\treturn 0;\n'
                '}\n',
                '\to->log("vayu-wifi: W25r station: the run is over\\n");\n'
                '\treturn 0;\n'
                '}\n'
                '\n'
                '/* f46-02: read-only kern.vayu_wifi_sta status sysctl (matches i16 state=4 contract, zero secrets). */\n'
                'static int\n'
                'sta_status_sysctl_i27 SYSCTL_HANDLER_ARGS\n'
                '{\n'
                '\tchar text[256];\n'
                '\tsnprintf(text, sizeof(text),\n'
                '\t    "state=%u active=%u mode=%u have=%u chan=%u band=%s rssi=%d width=%u center1=%u bcn=%u "\n'
                '\t    "ssid_len=%u bssid_tail=%02x:%02x rsn=%u\\n",\n'
                '\t    st.state, sta_active ? 1U : 0U, vayu_sta_mode, st.have ? 1U : 0U, st.chan,\n'
                '\t    st.chan < 15 ? "2.4" : "5", st.rssi, st.width, st.center1, st.bintval, st.ssid_len,\n'
                '\t    st.bssid[4], st.bssid[5], st.rsn ? 1U : 0U);\n'
                '\treturn sysctl_handle_string(oidp, text, sizeof(text), req);\n'
                '}\n'
                'SYSCTL_PROC(_kern, OID_AUTO, vayu_wifi_sta, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,\n'
                '    sta_status_sysctl_i27, "A", "vayu i27 Wi-Fi station status (state=4 when linked)");\n',
            ),
        ],
        dry_run,
    )


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Apply F46-02 iOS 27 net_test / ctshimd / apphangd + launchd registration patches."
    )
    ap.add_argument("--stage-userland", type=Path, help="Staged copy of userland src (ctshimd.m, apphangd.m)")
    ap.add_argument("--launchd-plist", type=Path, help="Copy of launchd.plist to register the 3 daemons in")
    ap.add_argument("--launchd-merge-dir", type=Path, help="Staged copy of vayu_launchd_merge_rules.f44.{h,c} dir")
    ap.add_argument("--vayu-shared", type=Path, help="Optional copy of vayu-shared to export kern.vayu_wifi_sta")
    ap.add_argument("--validate-plists", action="store_true", help="Validate local com.hakios.*.plist files via plistlib")
    ap.add_argument("--dry-run", "--check", dest="dry_run", action="store_true", help="Validate without modifying files")
    args = ap.parse_args()

    if not any([args.stage_userland, args.launchd_plist, args.launchd_merge_dir, args.vayu_shared, args.validate_plists]):
        ap.error("Provide at least one target option (--stage-userland, --launchd-plist, --launchd-merge-dir, --vayu-shared, --validate-plists)")

    total_applied = 0
    total_skipped = 0

    if args.validate_plists:
        loaded = validate_daemon_plists()
        print(f"  [PLIST] validated {len(loaded)} daemon plist(s) cleanly via plistlib (0 conflicts)")

    if args.stage_userland is not None:
        a, s = patch_staged_userland(args.stage_userland, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.launchd_plist is not None:
        a, s = patch_launchd_plist(args.launchd_plist, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.launchd_merge_dir is not None:
        a, s = patch_launchd_merge_dir(args.launchd_merge_dir, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.vayu_shared is not None:
        a, s = patch_vayu_shared_wifi_sysctl(args.vayu_shared, args.dry_run)
        total_applied += a
        total_skipped += s

    print(f"\n[f46-02 i27 net+call] summary: applied={total_applied} skipped={total_skipped} dry_run={args.dry_run}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

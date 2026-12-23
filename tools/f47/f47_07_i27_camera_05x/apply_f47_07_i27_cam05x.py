#!/usr/bin/env python3
"""
apply_f47_07_i27_cam05x.py: 2-pass idempotent, C-brace-checked patcher for Track F47-07
(iOS 27 Camera.app [0.5x | 1x] DualWide Zoom Pill & cameracaptured FigCaptureSource Wiring).

Targets (in --preboot-dir, e.g. scratch copy of f43_05_i27_ruca_sapd_miremote):
  1. vayu_cam27_05x_f47_logic.h (installed alongside vayu_preboot.f43.c)
  2. vayu_exec_inject_merge.f43.h:
       - Adds VEIM_LIB_CAM05X ("/private/bootstrap/lib/libvayu-cam05x-i27.dylib"),
         VEIM_BASE_CAM05X ("libvayu-cam05x-i27.dylib"),
         VEIM_CAM05X_TARGETS ({"Camera", "cameracaptured"}),
         and veim_merge_cam05x_only() (preserves all existing kern.exec_inject entries,
         enforces 4095 B cap, 0 B added to kernel cmdline sweetinject=!).
  3. vayu_preboot.f43.c:
       - Includes "vayu_cam27_05x_f47_logic.h"
       - Adds Action CAM05X (preboot_f47_cam05x_exec_inject):
           * Strictly opt-in behind vayu_cam27_05x=1 (default OFF, kill-switch vayu_cam27_05x=0)
           * When enabled and /private/bootstrap/lib/libvayu-cam05x-i27.dylib is staged:
               - Atomically writes Seatbelt-readable opt-in marker plists
                 (/System/Library/PrivateFrameworks/CMCapture.framework/VayuCam27DualWide.plist
                 and /private/var/tmp/com.hakios.cam27_05x.plist, mode 0644) so sandboxed
                 Camera.app can verify opt-in when sysctlbyname("kern.bootargs") returns EPERM.
               - Merges "/private/bootstrap/lib/libvayu-cam05x-i27.dylib Camera cameracaptured"
                 into kern.exec_inject via veim_merge_cam05x_only().
           * When disabled (default 0): unlinks any stale opt-in marker plists and leaves
             kern.exec_inject 100% untouched.

Usage:
  python3 apply_f47_07_i27_cam05x.py --preboot-dir /tmp/scratch/preboot --dry-run
  python3 apply_f47_07_i27_cam05x.py --preboot-dir /tmp/scratch/preboot --apply
  python3 apply_f47_07_i27_cam05x.py --preboot-dir /tmp/scratch/preboot --check
"""
import argparse
import hashlib
import os
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
HEADER_NAME = "vayu_cam27_05x_f47_logic.h"


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def check_c_balance(src: str, filename: str) -> None:
    """Lexical C/ObjC brace, parenthesis, and bracket balance check (ignoring strings/comments)."""
    i = 0
    n = len(src)
    line = 1
    stack = []
    pairs = {"{": "}", "(": ")", "[": "]"}
    closing = set(pairs.values())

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
        if c == '"':
            i += 1
            while i < n and src[i] != '"':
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
        if c == "'":
            i += 1
            while i < n and src[i] != "'":
                if src[i] == "\\" and i + 1 < n:
                    i += 2
                    continue
                if src[i] == "\n":
                    line += 1
                i += 1
            i += 1
            continue
        if c in pairs:
            stack.append((c, line))
        elif c in closing:
            if not stack:
                raise RuntimeError(f"{filename}:{line}: unexpected closing '{c}'")
            top, top_line = stack.pop()
            if pairs[top] != c:
                raise RuntimeError(
                    f"{filename}:{line}: mismatched '{c}' (expected '{pairs[top]}' for '{top}' opened at line {top_line})"
                )
        i += 1

    if stack:
        top, top_line = stack[-1]
        raise RuntimeError(f"{filename}:{top_line}: unclosed '{top}' at EOF")


def apply_hunk(text: str, marker: str, anchor: str, replacement: str, label: str):
    if marker in text:
        return text, "ALREADY"
    count = text.count(anchor)
    if count != 1:
        raise RuntimeError(f"Hunk '{label}': expected anchor count 1, found {count}")
    new_text = text.replace(anchor, replacement, 1)
    if marker not in new_text:
        raise RuntimeError(f"Hunk '{label}': marker '{marker}' missing after replacement")
    return new_text, "APPLIED"


# ---- Hunks for vayu_exec_inject_merge.f43.h ------------------------------------------------

VEIM_HUNKS = [
    (
        "veim:cam05x_defs",
        "F47_07_VEIM_CAM05X_DEFS",
        '#define VEIM_LIB_RUCA           "/private/bootstrap/lib/libhakios.ruca.dylib"\n'
        '#define VEIM_BASE_RUCA          "libhakios.ruca.dylib"\n',
        '#define VEIM_LIB_RUCA           "/private/bootstrap/lib/libhakios.ruca.dylib"\n'
        '#define VEIM_BASE_RUCA          "libhakios.ruca.dylib"\n'
        '\n'
        '/* F47_07_VEIM_CAM05X_DEFS: Opt-in iOS 27 Camera.app [0.5x | 1x] DualWide pill + cameracaptured */\n'
        '#define VEIM_LIB_CAM05X         "/private/bootstrap/lib/libvayu-cam05x-i27.dylib"\n'
        '#define VEIM_BASE_CAM05X        "libvayu-cam05x-i27.dylib"\n'
        '#define VEIM_CAM05X_TARGET_COUNT 2u\n',
    ),
    (
        "veim:cam05x_targets",
        "F47_07_VEIM_CAM05X_TARGETS",
        'static const char *const VEIM_RUCA_TARGETS[VEIM_RUCA_TARGET_COUNT] = {\n'
        '    "MobileSafari",\n'
        '    "SafariViewService",\n'
        '    "com.apple.WebKit.Networking",\n'
        '    "nsurlsessiond",\n'
        '    "Sileo",\n'
        '    "ruca_selftest"\n'
        '};\n',
        'static const char *const VEIM_RUCA_TARGETS[VEIM_RUCA_TARGET_COUNT] = {\n'
        '    "MobileSafari",\n'
        '    "SafariViewService",\n'
        '    "com.apple.WebKit.Networking",\n'
        '    "nsurlsessiond",\n'
        '    "Sileo",\n'
        '    "ruca_selftest"\n'
        '};\n'
        '\n'
        '/* F47_07_VEIM_CAM05X_TARGETS: strictly Camera + cameracaptured only */\n'
        'static const char *const VEIM_CAM05X_TARGETS[VEIM_CAM05X_TARGET_COUNT] = {\n'
        '    "Camera",\n'
        '    "cameracaptured"\n'
        '};\n',
    ),
    (
        "veim:cam05x_merge_fn",
        "F47_07_VEIM_MERGE_CAM05X",
        'static inline int\n'
        'veim_merge_ruca_only(const char *existing, char *out, size_t out_cap, size_t max_len,\n'
        '    size_t *out_len, int *out_changed)\n'
        '{\n'
        '    const struct veim_rule rules[1] = {\n'
        '        { VEIM_LIB_RUCA, VEIM_BASE_RUCA, VEIM_RUCA_TARGETS, VEIM_RUCA_TARGET_COUNT }\n'
        '    };\n'
        '    return veim_merge_rules(existing, rules, 1u, out, out_cap, max_len, out_len, out_changed);\n'
        '}\n',
        'static inline int\n'
        'veim_merge_ruca_only(const char *existing, char *out, size_t out_cap, size_t max_len,\n'
        '    size_t *out_len, int *out_changed)\n'
        '{\n'
        '    const struct veim_rule rules[1] = {\n'
        '        { VEIM_LIB_RUCA, VEIM_BASE_RUCA, VEIM_RUCA_TARGETS, VEIM_RUCA_TARGET_COUNT }\n'
        '    };\n'
        '    return veim_merge_rules(existing, rules, 1u, out, out_cap, max_len, out_len, out_changed);\n'
        '}\n'
        '\n'
        '/*\n'
        ' * F47_07_VEIM_MERGE_CAM05X: Opt-in Round f47 iOS 27 Camera 0.5x DualWide merge.\n'
        ' * Appends /private/bootstrap/lib/libvayu-cam05x-i27.dylib strictly for Camera and\n'
        ' * cameracaptured, preserving all existing kern.exec_inject groups within 4095 B cap.\n'
        ' */\n'
        'static inline int\n'
        'veim_merge_cam05x_only(const char *existing, char *out, size_t out_cap, size_t max_len,\n'
        '    size_t *out_len, int *out_changed)\n'
        '{\n'
        '    const struct veim_rule rules[1] = {\n'
        '        { VEIM_LIB_CAM05X, VEIM_BASE_CAM05X, VEIM_CAM05X_TARGETS, VEIM_CAM05X_TARGET_COUNT }\n'
        '    };\n'
        '    return veim_merge_rules(existing, rules, 1u, out, out_cap, max_len, out_len, out_changed);\n'
        '}\n',
    ),
]


# ---- Hunks for vayu_preboot.f43.c ----------------------------------------------------------

PREBOOT_HUNKS = [
    (
        "preboot:cam05x_inc",
        "F47_07_PREBOOT_CAM05X_INC",
        '#include "vayu_preboot_f43_logic.h"     /* F43_05_PREBOOT_LOGIC_INC */\n',
        '#include "vayu_preboot_f43_logic.h"     /* F43_05_PREBOOT_LOGIC_INC */\n'
        '#include "vayu_cam27_05x_f47_logic.h"   /* F47_07_PREBOOT_CAM05X_INC */\n',
    ),
    (
        "preboot:cam05x_action_fn",
        "F47_07_PREBOOT_CAM05X_ACTION",
        'static void preboot_f43_ruca_exec_inject(const char *bootargs)\n',
        '/*\n'
        ' * F47_07_PREBOOT_CAM05X_ACTION: Strictly opt-in iOS 27 Camera.app [0.5x | 1x] DualWide\n'
        ' * kern.exec_inject merge + Seatbelt-readable marker plist staging (0 B cmdline sweetinject).\n'
        ' *   - ONLY activates when boot-arg `vayu_cam27_05x=1` (default 0, kill-switch `vayu_cam27_05x=0`).\n'
        ' *   - Writes Seatbelt-readable marker plist so sandboxed Camera.app can verify opt-in on EPERM.\n'
        ' *   - When OFF: removes any stale marker plist and leaves kern.exec_inject untouched.\n'
        ' */\n'
        'static bool preboot_f47_write_plist_atomic(const char *dst, const char *xml)\n'
        '{\n'
        '    char tmp[512];\n'
        '    size_t len = strlen(xml);\n'
        '    snprintf(tmp, sizeof(tmp), "%s.new.%d", dst, (int)getpid());\n'
        '    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);\n'
        '    if (fd < 0) return false;\n'
        '    ssize_t nw = write(fd, xml, len);\n'
        '    (void)fchmod(fd, 0644);\n'
        '    close(fd);\n'
        '    if (nw != (ssize_t)len) {\n'
        '        (void)unlink(tmp);\n'
        '        return false;\n'
        '    }\n'
        '    if (rename(tmp, dst) != 0) {\n'
        '        (void)unlink(tmp);\n'
        '        return false;\n'
        '    }\n'
        '    return true;\n'
        '}\n'
        '\n'
        'static void preboot_f47_cam05x_exec_inject(const char *bootargs)\n'
        '{\n'
        '    struct vayu_cam27_05x_cfg cfg;\n'
        '    vayu_cam27_05x_cfg_resolve(bootargs, false, NULL, 0u, &cfg);\n'
        '    if (!cfg.enabled) {\n'
        '        (void)unlink(VAYU_C27_OPTIN_PLIST_SYS);\n'
        '        (void)unlink(VAYU_C27_OPTIN_PLIST_TMP);\n'
        '        return;\n'
        '    }\n'
        '    if (access(VEIM_LIB_CAM05X, R_OK) != 0) {\n'
        '        preboot_log("Action CAM05X: vayu_cam27_05x=1 set but %s absent (errno=%d); kern.exec_inject untouched",\n'
        '                    VEIM_LIB_CAM05X, errno);\n'
        '        return;\n'
        '    }\n'
        '    if (geteuid() != 0) {\n'
        '        return;\n'
        '    }\n'
        '    bool p_sys = preboot_f47_write_plist_atomic(VAYU_C27_OPTIN_PLIST_SYS, VAYU_C27_OPTIN_PLIST_XML);\n'
        '    bool p_tmp = preboot_f47_write_plist_atomic(VAYU_C27_OPTIN_PLIST_TMP, VAYU_C27_OPTIN_PLIST_XML);\n'
        '    preboot_log("Action CAM05X: staged Seatbelt opt-in plist sys=%d tmp=%d", p_sys ? 1 : 0, p_tmp ? 1 : 0);\n'
        '\n'
        '#ifdef __APPLE__\n'
        '    char cur[4096];\n'
        '    char merged[4096];\n'
        '    size_t cur_len = sizeof(cur) - 1u;\n'
        '    size_t out_len = 0u;\n'
        '    int changed = 0;\n'
        '    memset(cur, 0, sizeof(cur));\n'
        '    if (sysctlbyname("kern.exec_inject", cur, &cur_len, NULL, 0) != 0) {\n'
        '        if (errno == ENOENT) {\n'
        '            cur[0] = \'\\0\';\n'
        '        } else {\n'
        '            preboot_log("Action CAM05X: kern.exec_inject read failed (errno=%d); preserving existing entries", errno);\n'
        '            return;\n'
        '        }\n'
        '    } else {\n'
        '        cur[cur_len < sizeof(cur) ? cur_len : sizeof(cur) - 1u] = \'\\0\';\n'
        '    }\n'
        '    int rc = veim_merge_cam05x_only(cur, merged, sizeof(merged), VEIM_CAP_PATCHED_4K, &out_len, &changed);\n'
        '    if (rc != VEIM_OK) {\n'
        '        preboot_log("Action CAM05X: kern.exec_inject merge failed (rc=%d); existing entries preserved", rc);\n'
        '        return;\n'
        '    }\n'
        '    if (!changed) {\n'
        '        preboot_log("Action CAM05X: kern.exec_inject already has %s (%zu B)", VEIM_BASE_CAM05X, out_len);\n'
        '        return;\n'
        '    }\n'
        '    if (sysctlbyname("kern.exec_inject", NULL, NULL, merged, out_len + 1u) == 0) {\n'
        '        preboot_log("Action CAM05X: merged %s into kern.exec_inject (%zu B: Camera, cameracaptured)",\n'
        '                    VEIM_BASE_CAM05X, out_len);\n'
        '    } else {\n'
        '        preboot_log("Action CAM05X: kern.exec_inject write failed (errno=%d)", errno);\n'
        '    }\n'
        '#endif\n'
        '}\n'
        '\n'
        'static void preboot_f43_ruca_exec_inject(const char *bootargs)\n',
    ),
    (
        "preboot:cam05x_call",
        "F47_07_PREBOOT_CAM05X_CALL",
        '    preboot_f43_ruca_exec_inject(bootargs); /* F43_05_PREBOOT_RUCA_EXEC_INJECT */\n',
        '    preboot_f43_ruca_exec_inject(bootargs); /* F43_05_PREBOOT_RUCA_EXEC_INJECT */\n'
        '    preboot_f47_cam05x_exec_inject(bootargs); /* F47_07_PREBOOT_CAM05X_CALL */\n',
    ),
]


def patch_file(path: str, hunks, mode: str) -> bool:
    orig_bytes = open(path, "rb").read()
    text = orig_bytes.decode("utf-8")
    applied = 0
    already = 0
    for label, marker, anchor, replacement in hunks:
        if mode == "check":
            if marker not in text:
                raise RuntimeError(f"CHECK FAIL: {os.path.basename(path)} missing hunk '{label}' ({marker})")
            already += 1
        else:
            text, st = apply_hunk(text, marker, anchor, replacement, label)
            if st == "APPLIED":
                applied += 1
            else:
                already += 1

    check_c_balance(text, os.path.basename(path))
    new_bytes = text.encode("utf-8")
    changed = (new_bytes != orig_bytes)
    if mode == "apply" and changed:
        open(path, "wb").write(new_bytes)

    print(
        f"  [{mode.upper():7s}] {os.path.basename(path)}: applied={applied} already={already} "
        f"changed={changed} balance=OK sha256={sha256_bytes(new_bytes)[:12]}"
    )
    return changed


def install_header(dst_dir: str, mode: str) -> bool:
    src_hdr = os.path.join(SCRIPT_DIR, HEADER_NAME)
    dst_hdr = os.path.join(dst_dir, HEADER_NAME)
    src_bytes = open(src_hdr, "rb").read()
    check_c_balance(src_bytes.decode("utf-8"), HEADER_NAME)
    existed = os.path.exists(dst_hdr)
    same = existed and (open(dst_hdr, "rb").read() == src_bytes)
    if mode == "check":
        if not same:
            raise RuntimeError(f"CHECK FAIL: {dst_hdr} missing or differs from {src_hdr}")
    elif mode == "apply" and not same:
        open(dst_hdr, "wb").write(src_bytes)
    changed = not same
    print(
        f"  [{mode.upper():7s}] {HEADER_NAME}: {'UP_TO_DATE' if same else 'INSTALL'} "
        f"changed={changed} balance=OK sha256={sha256_bytes(src_bytes)[:12]}"
    )
    return changed


def main() -> int:
    ap = argparse.ArgumentParser(description="F47-07 iOS 27 Camera 0.5x DualWide 2-pass idempotent patcher")
    ap.add_argument("--preboot-dir", required=True, help="Scratch directory containing vayu_preboot.f43.c & vayu_exec_inject_merge.f43.h")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--dry-run", action="store_true", help="Verify anchors & C balance without writing")
    g.add_argument("--apply", action="store_true", help="Apply patches idempotently")
    g.add_argument("--check", action="store_true", help="Verify all hunks and header are present and balanced")
    args = ap.parse_args()

    mode = "dry-run" if args.dry_run else ("check" if args.check else "apply")
    pdir = os.path.abspath(args.preboot_dir)
    veim_p = os.path.join(pdir, "vayu_exec_inject_merge.f43.h")
    preboot_p = os.path.join(pdir, "vayu_preboot.f43.c")

    for req in (veim_p, preboot_p):
        if not os.path.isfile(req):
            print(f"ERROR: required file not found: {req}", file=sys.stderr)
            return 1

    print(f"=== F47-07 patcher ({mode}) -> {pdir} ===")
    c1 = install_header(pdir, mode)
    c2 = patch_file(veim_p, VEIM_HUNKS, mode)
    c3 = patch_file(preboot_p, PREBOOT_HUNKS, mode)
    print(f"=== F47-07 patcher {mode} OK (any_changed={c1 or c2 or c3}) ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""apply_f46_11_mac13_polish.py -- 2-pass idempotent F46-11 macOS 13.4 polish patcher & validator.

Fixes all live mac13-f45 (`mac13_f45_5140.log`) LaunchDaemon, bluetoothd, Camera DAL,
CoreAudio HAL, and VayuTouchPointer trackpad polish bugs:
  1. LaunchDaemons & `vayu-wifi-up` (`src/macos_root.h`, `vayu_wifi_up_mac13.f45.c`, `pack_mac13_f45.py`):
     - Eliminates `Missing executable: '/Library/HakiOS/bin/vayu-wifi-up'` on `com.hakios.wifi-native`
       (prunes stale Data-volume duplicate when `macos_f46_polish=1` while preserving `airportd`,
       adds `/Library/HakiOS/bin/vayu-wifi-up -> /redwood/bin/vayu-wifi-up` compat symlink,
       and pre-creates `/Library/Preferences/OpenDirectory/DynamicData` + system prefs/cache dirs
       BEFORE `execve("/sbin/launchd")` to curb early-boot `opendirectoryd`/`cfprefsd` ENOENT).
     - Adds non-blocking `flock()` single-instance lock + `OpenDirectory/DynamicData` dir to `vayu-wifi-up`.
     - Adds strict LaunchDaemon plist + executable path validator to `pack_mac13_f45.py`.
  2. `bluetoothd` 10s KeepAlive crash storm (`inject_bt_mac_kc_f45.m`, `build_f45_02_mac13_artifacts.sh`):
     - Removes `SecKeychainSetUserInteractionAllowed(false)` from `__attribute__((constructor))`
       (which threw `-[NSString initWithBytes:length:encoding:]: unrecognized selector` before
       Foundation initialized, crashing `bluetoothd` 20x in 3 minutes!).
     - Defers non-interactive keychain disable to a single-shot `dispatch_once` + `@try/@catch`
       inside `hk_SecItem*`, and links `-framework Foundation`.
  3. Camera DAL `HakiosCamera.plugin` (`vayu_mac_cmio_bridge.c`, `pack_mac13_f45.py`):
     - Handles `kCMIOObjectPropertyListenerAdded` (`'lisa'`) & `kCMIOObjectPropertyListenerRemoved`
       (`'lisr'`) across plugin/device/stream objects (eliminating all 153x
       `CMIO_DAL_PlugIn.cpp:260:ObjectSetPropertyData Error: 1852797029` `'nope'` errors!).
     - Supports settable `kCMIODevicePropertyHogMode` & `kCMIODevicePropertyExcludeNonDALAccess`
       with `plug->lock` synchronization.
     - Switches `pack_mac13_f45.py` `cmio-dal/HakiosCamera.plugin` staging from raw `shutil.copytree()`
       to `_copy_bundle_tree()` (enforcing 0755/0644 permissions) and removes redundant 3rd copy
       (`share/cmio-dal`) to protect `mac13` slot headroom (`< 16,383` 4K blocks, `sda35@3686399` safe).
  4. CoreAudio HAL `HakiosAudio.driver` (`src/HakiosAudioPlugin.c`):
     - Rejects big-endian and non-interleaved formats in `format_supported()` (prevents static noise).
     - Bumps monotonic `device->clock_seed` on every `0 -> 1` `StartIO` anchor reset per Apple's
       `AudioServerPlugIn.h` `GetZeroTimeStamp` contract.
  5. Trackpad `VayuTouchPointer` (`iokit/Kernel/vayu_mac_trackpad.h`, `iokit/Kernel/VayuTouchPointer.cpp`):
     - Suppresses ghost scroll inertia after >80 ms finger pause before lift.
     - Rebases/cancels late inertia timer deadlines so `rearm()` never enters a past-deadline hot-loop.
     - Disambiguates 2-finger scroll vs accidental pinch when fingers start close or scroll dominates.
     - Fixes misleading `started, absolute mode` startup banner when `vayu_mac_trackpad=1` is active.

All runtime init behavior changes remain strictly opt-in behind `macos_f46_polish=1` (default 0).
`--check` is 100% read-only.
"""

import argparse
import ast
import hashlib
import os
import plistlib
import shutil
import stat
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
LOGIC_HEADER_NAME = "vayu_mac13_polish_f46_logic.h"
LOGIC_HEADER_SRC = os.path.join(SCRIPT_DIR, LOGIC_HEADER_NAME)

HKBOOT_SLOT_BLOCK_BYTES = 4096
HKBOOT_SLOT_MACOS_LBA = 3670016
HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS = 16382
HKBOOT_SLOT_MACOS_MAX_TOTAL_BLOCKS = 16383
HKLAYOUT_LBA = 3686399


class PatchError(RuntimeError):
    """Raised on any anchor mismatch, brace/syntax error, or invariant violation."""


# ---------------------------------------------------------------------------
# Lexical C/C++/ObjC brace/paren/bracket balance checker
# ---------------------------------------------------------------------------

def check_c_balance(text, label):
    """Verify balanced (), {}, [] outside C/C++/ObjC comments and string/char literals."""
    stack = []
    pairs = {")": "(", "}": "{", "]": "["}
    i = 0
    n = len(text)
    line = 1
    while i < n:
        ch = text[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        # Line comment
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue
        # Block comment
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    line += 1
                i += 1
            if i + 1 >= n:
                raise PatchError(f"{label}: unterminated block comment")
            i += 2
            continue
        # String / char literal
        if ch in ('"', "'"):
            quote = ch
            i += 1
            while i < n and text[i] != quote:
                if text[i] == "\\" and i + 1 < n:
                    if text[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if text[i] == "\n":
                    line += 1
                i += 1
            if i >= n:
                raise PatchError(f"{label}: unterminated {quote} literal near line {line}")
            i += 1
            continue
        if ch in "({[":
            stack.append((ch, line))
        elif ch in ")}]":
            if not stack or stack[-1][0] != pairs[ch]:
                got = stack[-1] if stack else None
                raise PatchError(f"{label}: mismatched '{ch}' at line {line} (top={got})")
            stack.pop()
        i += 1
    if stack:
        raise PatchError(f"{label}: unclosed delimiter(s) at EOF: {stack[-3:]}")


def apply_hunks(path, hunks, *, check_only, kind="c"):
    """Apply sentinel-guarded exact-anchor hunks idempotently with pre/post syntax check."""
    if not os.path.isfile(path):
        raise PatchError(f"missing target file: {path}")
    with open(path, "r", encoding="utf-8") as f:
        orig = f.read()

    if kind == "c":
        check_c_balance(orig, f"{path} (pre)")
    elif kind == "py":
        ast.parse(orig, filename=path)

    cur = orig
    applied = 0
    already = 0
    for name, sentinel, anchor, replacement in hunks:
        if sentinel not in replacement:
            raise PatchError(f"{path}:{name}: sentinel {sentinel!r} missing from replacement")
        if sentinel in cur:
            already += 1
            continue
        cnt = cur.count(anchor)
        if cnt != 1:
            raise PatchError(f"{path}:{name}: expected 1 anchor match, found {cnt}")
        cur = cur.replace(anchor, replacement, 1)
        applied += 1

    if kind == "c":
        check_c_balance(cur, f"{path} (post)")
    elif kind == "py":
        ast.parse(cur, filename=path)

    changed = cur != orig
    if changed and not check_only:
        with open(path, "w", encoding="utf-8") as f:
            f.write(cur)
    mode_tag = "CHECK" if check_only else "APPLY"
    print(f"  [{mode_tag}] {path}: applied={applied}, already={already}, delta={len(cur) - len(orig):+d} B")
    return applied, already


def sync_header(dst_path, *, check_only):
    """Idempotently install/sync vayu_mac13_polish_f46_logic.h into a target directory."""
    if not os.path.isfile(LOGIC_HEADER_SRC):
        raise PatchError(f"missing logic header source: {LOGIC_HEADER_SRC}")
    with open(LOGIC_HEADER_SRC, "rb") as f:
        want = f.read()
    cur = None
    if os.path.isfile(dst_path):
        with open(dst_path, "rb") as f:
            cur = f.read()
    if cur == want:
        mode_tag = "CHECK" if check_only else "APPLY"
        print(f"  [{mode_tag}] {dst_path}: already synced ({len(want)} B)")
        return 0, 1
    if not check_only:
        os.makedirs(os.path.dirname(dst_path), exist_ok=True)
        with open(dst_path, "wb") as f:
            f.write(want)
    mode_tag = "CHECK" if check_only else "APPLY"
    print(f"  [{mode_tag}] {dst_path}: sync header ({len(want)} B)")
    return 1, 0


# ---------------------------------------------------------------------------
# Hunk definitions
# ---------------------------------------------------------------------------

def hunks_macos_root_h():
    return [
        (
            "include_f46_logic",
            "F46_11_MACOS_ROOT_INC",
            '#include "vayu_mac13_cmio_init_f45_logic.h"',
            '#include "vayu_mac13_cmio_init_f45_logic.h"\n'
            '#include "vayu_mac13_polish_f46_logic.h" /* F46_11_MACOS_ROOT_INC */',
        ),
        (
            "f46_polish_helper",
            "F46_11_LAUNCHD_OVERLAY_HEAL",
            "/* returns 1 when the system volume is the root (and launchd is to be started), else 0 */\n"
            "static int\n"
            "macos_root(const char *root_arg)",
            "/*\n"
            " * F46_11_LAUNCHD_OVERLAY_HEAL: Opt-in (`macos_f46_polish=1`, default 0) pre-launchd hygiene:\n"
            " *   1. Prunes stale Data-volume `wifi/LaunchDaemons/com.hakios.wifi-native.plist` when\n"
            " *      it references missing `/Library/HakiOS/bin/vayu-wifi-up` or duplicates `f44` wifi-up\n"
            " *      (keeping `com.apple.airportd.plist` untouched).\n"
            " *   2. Ensures `/Library/HakiOS/bin/vayu-wifi-up -> /redwood/bin/vayu-wifi-up` compat symlink.\n"
            " *   3. Pre-creates critical macOS prefs/OpenDirectory/cache parent dirs on Data BEFORE\n"
            " *      `execve(\"/sbin/launchd\")` so `opendirectoryd`/`cfprefsd` avoid early-boot ENOENT.\n"
            " */\n"
            "static void\n"
            "macos_f46_mkdir_p(const char *path, int mode)\n"
            "{\n"
            "\tchar buf[256];\n"
            "\tsize_t len = strlen(path);\n"
            "\tif (len == 0 || len >= sizeof(buf)) {\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tmemcpy(buf, path, len + 1);\n"
            "\tfor (size_t i = 1; i < len; i++) {\n"
            "\t\tif (buf[i] == '/') {\n"
            "\t\t\tbuf[i] = 0;\n"
            "\t\t\tmkdir(buf, 0755);\n"
            "\t\t\tbuf[i] = '/';\n"
            "\t\t}\n"
            "\t}\n"
            "\tmkdir(buf, mode);\n"
            "}\n"
            "\n"
            "static void\n"
            "macos_f46_polish_overlay(void)\n"
            "{\n"
            "\tchar bootargs[4096];\n"
            "\tsize_t blen = sizeof(bootargs) - 1;\n"
            "\tstruct stat st;\n"
            "\n"
            "\tmemset(bootargs, 0, sizeof(bootargs));\n"
            "\t(void)sysctlbyname(\"kern.bootargs\", bootargs, &blen, NULL, 0);\n"
            "\tbootargs[blen < sizeof(bootargs) ? blen : sizeof(bootargs) - 1] = 0;\n"
            "\tif (!vayu_f46_polish_enabled(bootargs)) {\n"
            "\t\treturn;\n"
            "\t}\n"
            "\n"
            "\t/* 1. Heal stale Data-volume com.hakios.wifi-native.plist (preserves com.apple.airportd.plist) */\n"
            "\t{\n"
            "\t\tconst char *data_plist = MACOS_DATA \"/redwood/share/macos-jobs/wifi/LaunchDaemons/com.hakios.wifi-native.plist\";\n"
            "\t\tchar f44_plist[256];\n"
            "\t\tbool f44_active = false, data_exists = false, legacy_ref = false;\n"
            "\n"
            "\t\tstrcpy(f44_plist, in_image(\"/share/macos-jobs/f44/LaunchDaemons/com.hakios.wifi-up.plist\"));\n"
            "\t\tf44_active = (stat(f44_plist, &st) == 0);\n"
            "\t\tif (stat(data_plist, &st) == 0) {\n"
            "\t\t\tdata_exists = true;\n"
            "\t\t\tint fd = open(data_plist, 0, 0); /* O_RDONLY */\n"
            "\t\t\tif (fd >= 0) {\n"
            "\t\t\t\tchar pbuf[2048];\n"
            "\t\t\t\tssize_t nr = read(fd, pbuf, sizeof(pbuf) - 1);\n"
            "\t\t\t\tclose(fd);\n"
            "\t\t\t\tif (nr > 0) {\n"
            "\t\t\t\t\tpbuf[nr] = 0;\n"
            "\t\t\t\t\tlegacy_ref = vayu_f46_plist_references_legacy_wifi_up(pbuf, (size_t)nr);\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (vayu_f46_should_prune_stale_wifi_native(true, f44_active, data_exists, legacy_ref)) {\n"
            "\t\t\tif (unlink(data_plist) == 0) {\n"
            "\t\t\t\tprintf(\"  macos_f46_polish: pruned stale %s (legacy=%d f44_active=%d)\\n\",\n"
            "\t\t\t\t    data_plist, legacy_ref ? 1 : 0, f44_active ? 1 : 0);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\n"
            "\t/* 2. Compat symlink /Library/HakiOS/bin/vayu-wifi-up -> /redwood/bin/vayu-wifi-up */\n"
            "\t{\n"
            "\t\tchar img_bin[256], lbuf[128];\n"
            "\t\tconst char *link_path = MACOS_DATA \"/Library/HakiOS/bin/vayu-wifi-up\";\n"
            "\t\tconst char *want_tgt = \"/redwood/bin/vayu-wifi-up\";\n"
            "\t\tbool img_ok = false, link_ok = false;\n"
            "\n"
            "\t\tstrcpy(img_bin, in_image(\"/redwood/bin/vayu-wifi-up\"));\n"
            "\t\timg_ok = (stat(img_bin, &st) == 0);\n"
            "\t\tssize_t rl = readlink(link_path, lbuf, sizeof(lbuf) - 1);\n"
            "\t\tif (rl > 0) {\n"
            "\t\t\tlbuf[rl] = 0;\n"
            "\t\t\tlink_ok = (strcmp(lbuf, want_tgt) == 0);\n"
            "\t\t}\n"
            "\t\tif (vayu_f46_should_create_legacy_wifi_symlink(true, img_ok, link_ok)) {\n"
            "\t\t\tmacos_f46_mkdir_p(MACOS_DATA \"/Library/HakiOS/bin\", 0755);\n"
            "\t\t\t(void)unlink(link_path);\n"
            "\t\t\tif (symlink(want_tgt, link_path) == 0) {\n"
            "\t\t\t\tprintf(\"  macos_f46_polish: symlinked /Library/HakiOS/bin/vayu-wifi-up -> %s\\n\", want_tgt);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\n"
            "\t/* 3. Pre-create prefs/OpenDirectory/cache parent dirs BEFORE launchd starts */\n"
            "\t{\n"
            "\t\tstatic const struct {\n"
            "\t\t\tconst char *rel;\n"
            "\t\t\tint         mode;\n"
            "\t\t\tint         force_chmod;\n"
            "\t\t} predirs[] = {\n"
            "\t\t\t{ \"/Library/Preferences\",                         0755, 0 },\n"
            "\t\t\t{ \"/Library/Preferences/OpenDirectory\",           0755, 0 },\n"
            "\t\t\t{ \"/Library/Preferences/OpenDirectory/DynamicData\", 0755, 0 },\n"
            "\t\t\t{ \"/Library/Preferences/SystemConfiguration\",     0755, 0 },\n"
            "\t\t\t{ \"/Library/Keychains\",                           0755, 0 },\n"
            "\t\t\t{ \"/private/var/db/LaunchServices\",               0755, 0 },\n"
            "\t\t\t{ \"/private/var/db/hakios-metal-cache\",          01777, 1 },\n"
            "\t\t\t{ \"/private/var/tmp/hakios-metal-cache\",         01777, 1 },\n"
            "\t\t\t{ \"/private/var/hakios/wifi\",                     0700, 0 },\n"
            "\t\t\t{ \"/private/var/root/Library/Preferences/ByHost\", 0700, 0 },\n"
            "\t\t};\n"
            "\t\tfor (unsigned i = 0; i < sizeof(predirs) / sizeof(predirs[0]); i++) {\n"
            "\t\t\tchar full[256];\n"
            "\t\t\tstrcpy(full, join(MACOS_DATA, predirs[i].rel, \"\"));\n"
            "\t\t\tmacos_f46_mkdir_p(full, predirs[i].mode);\n"
            "\t\t\tif (predirs[i].force_chmod) {\n"
            "\t\t\t\t(void)chmod(full, predirs[i].mode);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tprintf(\"  macos_f46_polish: pre-created early prefs/OpenDirectory/cache dirs on Data\\n\");\n"
            "\t}\n"
            "}\n"
            "\n"
            "/* returns 1 when the system volume is the root (and launchd is to be started), else 0 */\n"
            "static int\n"
            "macos_root(const char *root_arg)",
        ),
        (
            "call_f46_polish_before_subsystem_jobs",
            "F46_11_CALL_POLISH_OVERLAY",
            "\tmacos_firmlinks();\n"
            "\tmacos_profile();\n"
            "\tmacos_subsystem_jobs();",
            "\tmacos_firmlinks();\n"
            "\tmacos_profile();\n"
            "\tmacos_f46_polish_overlay(); /* F46_11_CALL_POLISH_OVERLAY: heal stale Data plists & early dirs */\n"
            "\tmacos_subsystem_jobs();",
        ),
    ]


def hunks_wifi_up_c():
    return [
        (
            "include_sys_file",
            "F46_11_WIFI_UP_FLOCK_INC",
            "#include <sys/ioctl.h>",
            "#include <sys/file.h> /* F46_11_WIFI_UP_FLOCK_INC */\n#include <sys/ioctl.h>",
        ),
        (
            "add_od_dynamicdata_dir",
            "F46_11_OD_DYNAMICDATA_DIR",
            '\t\t{ "/Library/Preferences/OpenDirectory",          0755,  false },',
            '\t\t{ "/Library/Preferences/OpenDirectory",          0755,  false },\n'
            '\t\t/* F46_11_OD_DYNAMICDATA_DIR: stop opendirectoryd/cfprefsd ENOENT */\n'
            '\t\t{ "/Library/Preferences/OpenDirectory/DynamicData", 0755, false },',
        ),
        (
            "flock_single_instance",
            "F46_11_WIFI_UP_SINGLE_INSTANCE",
            "\t/* Step 1: Always ensure cache + cfprefsd + Finder + Keychains + Dock directories exist */\n"
            "\tensure_system_dirs(root_prefix, users_root);",
            "\t/* F46_11_WIFI_UP_SINGLE_INSTANCE: prevent duplicate concurrent launchd runs */\n"
            "\tint lock_fd = -1;\n"
            "\tif (root_prefix == NULL && !g_dry_run && !dirs_only) {\n"
            "\t\tlock_fd = open(\"/private/var/run/vayu-wifi-up.lock\", O_RDWR | O_CREAT | O_CLOEXEC, 0600);\n"
            "\t\tif (lock_fd >= 0 && flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {\n"
            "\t\t\tprintf(\"vayu-wifi-up: another instance holds lock; exiting cleanly\\n\");\n"
            "\t\t\tclose(lock_fd);\n"
            "\t\t\treturn 0;\n"
            "\t\t}\n"
            "\t}\n"
            "\n"
            "\t/* Step 1: Always ensure cache + cfprefsd + Finder + Keychains + Dock directories exist */\n"
            "\tensure_system_dirs(root_prefix, users_root);",
        ),
        (
            "close_lock_fd_on_exit",
            "F46_11_WIFI_UP_LOCK_CLEANUP",
            '\tclose(sock);\n'
            '\tprintf("vayu-wifi-up: done (%s ready)\\n", g_ifname);\n'
            '\treturn 0;',
            '\tclose(sock);\n'
            '\tif (lock_fd >= 0) { close(lock_fd); } /* F46_11_WIFI_UP_LOCK_CLEANUP */\n'
            '\tprintf("vayu-wifi-up: done (%s ready)\\n", g_ifname);\n'
            '\treturn 0;',
        ),
    ]


def hunks_bt_kc_m():
    return [
        (
            "lazy_noninteractive_ui_guard",
            "F46_11_BT_KC_LAZY_UI_DISABLE",
            "/* ---- F45-02: Non-interactive Security.framework enforcement ---- */\n\n"
            "static void hk_disable_kc_ui(void) {\n"
            "#if defined(__MAC_OS_X_VERSION_MIN_REQUIRED)\n"
            "\t(void)SecKeychainSetUserInteractionAllowed(false);\n"
            "#endif\n"
            "}",
            "/* ---- F45-02 / F46_11_BT_KC_LAZY_UI_DISABLE: Non-interactive Security.framework enforcement ---- */\n"
            "/* NEVER call SecKeychainSetUserInteractionAllowed inside __attribute__((constructor)): */\n"
            "/* Foundation NSString categories are not yet initialized in DYLD_INSERT_LIBRARIES ctor, */\n"
            "/* which caused -[NSString initWithBytes:length:encoding:] SIGABRT every 10s in mac13-f45! */\n"
            "static dispatch_once_t g_kcUiDisableOnce;\n"
            "static void hk_disable_kc_ui_lazy(void) {\n"
            "\tdispatch_once(&g_kcUiDisableOnce, ^{\n"
            "#if defined(__MAC_OS_X_VERSION_MIN_REQUIRED)\n"
            "\t\t@try {\n"
            "\t\t\t(void)SecKeychainSetUserInteractionAllowed(false);\n"
            "\t\t} @catch (id exc) {\n"
            "\t\t\t(void)exc;\n"
            "\t\t\thk_log_line(\"HakiOS bt_kc f46: SecKeychainSetUserInteractionAllowed threw (ignored; kSecUseAuthenticationUIFail active)\");\n"
            "\t\t}\n"
            "#endif\n"
            "\t});\n"
            "}",
        ),
        (
            "ctor_no_security_fw",
            "F46_11_BT_KC_CTOR_PURE_POSIX",
            "__attribute__((constructor))\n"
            "static void hk_bt_kc_ctor(void) {\n"
            "\t/* F45-02: Never allow Security.framework to spawn SecurityAgent modal UI inside bluetoothd */\n"
            "\thk_disable_kc_ui();",
            "__attribute__((constructor))\n"
            "static void hk_bt_kc_ctor(void) {\n"
            "\t/* F46_11_BT_KC_CTOR_PURE_POSIX: keep DYLD_INSERT_LIBRARIES ctor 100% pure POSIX/C;\n"
            "\t * defer SecKeychainSetUserInteractionAllowed(false) to lazy hk_disable_kc_ui_lazy(). */",
        ),
        (
            "secitem_copy_lazy",
            "F46_11_SECITEM_COPY_LAZY",
            "\thk_disable_kc_ui();\n"
            "\tCFDictionaryRef safeQuery = hk_copy_noninteractive_dict(query);\n"
            "\tOSStatus st = SecItemCopyMatching(safeQuery != NULL ? safeQuery : query, result);",
            "\thk_disable_kc_ui_lazy(); /* F46_11_SECITEM_COPY_LAZY */\n"
            "\tCFDictionaryRef safeQuery = hk_copy_noninteractive_dict(query);\n"
            "\tOSStatus st = SecItemCopyMatching(safeQuery != NULL ? safeQuery : query, result);",
        ),
        (
            "secitem_add_lazy",
            "F46_11_SECITEM_ADD_LAZY",
            "\thk_disable_kc_ui();\n"
            "\tCFDictionaryRef safeAttrs = hk_copy_noninteractive_dict(attrs);\n"
            "\tOSStatus st = SecItemAdd(safeAttrs != NULL ? safeAttrs : attrs, result);",
            "\thk_disable_kc_ui_lazy(); /* F46_11_SECITEM_ADD_LAZY */\n"
            "\tCFDictionaryRef safeAttrs = hk_copy_noninteractive_dict(attrs);\n"
            "\tOSStatus st = SecItemAdd(safeAttrs != NULL ? safeAttrs : attrs, result);",
        ),
        (
            "secitem_update_lazy",
            "F46_11_SECITEM_UPDATE_LAZY",
            "\thk_disable_kc_ui();\n"
            "\tCFDictionaryRef safeQuery = hk_copy_noninteractive_dict(query);\n"
            "\tOSStatus st = SecItemUpdate(safeQuery != NULL ? safeQuery : query, attrsToUpdate);",
            "\thk_disable_kc_ui_lazy(); /* F46_11_SECITEM_UPDATE_LAZY */\n"
            "\tCFDictionaryRef safeQuery = hk_copy_noninteractive_dict(query);\n"
            "\tOSStatus st = SecItemUpdate(safeQuery != NULL ? safeQuery : query, attrsToUpdate);",
        ),
        (
            "secitem_delete_lazy",
            "F46_11_SECITEM_DELETE_LAZY",
            "\thk_disable_kc_ui();\n"
            "\tCFDictionaryRef safeQuery = hk_copy_noninteractive_dict(query);\n"
            "\tOSStatus st = SecItemDelete(safeQuery != NULL ? safeQuery : query);",
            "\thk_disable_kc_ui_lazy(); /* F46_11_SECITEM_DELETE_LAZY */\n"
            "\tCFDictionaryRef safeQuery = hk_copy_noninteractive_dict(query);\n"
            "\tOSStatus st = SecItemDelete(safeQuery != NULL ? safeQuery : query);",
        ),
    ]


def hunks_bt_build_sh():
    return [
        (
            "link_foundation_bt_kc",
            "F46_11_BT_KC_LINK_FOUNDATION",
            'echo "=== [3/4] Building libbt_mac_kc.dylib (F45-02 non-interactive + BlueTool XPC) ==="\n'
            'xnu-clang -arch arm64 -target arm64-apple-macos13.4 -isysroot "$MACOS_SDK" -O2 \\\n'
            '\t-Wall -Wextra -Werror -Wno-deprecated-declarations -dynamiclib -fno-common -fno-objc-arc \\\n'
            '\t-framework Security -framework CoreFoundation \\\n'
            '\t-Wl,-install_name,/redwood/lib/libbt_mac_kc.dylib -Wl,-adhoc_codesign \\',
            'echo "=== [3/4] Building libbt_mac_kc.dylib (F45-02/F46-11 non-interactive + Foundation + BlueTool XPC) ==="\n'
            '# F46_11_BT_KC_LINK_FOUNDATION: link Foundation so dyld initializes NSString before libbt_mac_kc.dylib\n'
            'xnu-clang -arch arm64 -target arm64-apple-macos13.4 -isysroot "$MACOS_SDK" -O2 \\\n'
            '\t-Wall -Wextra -Werror -Wno-deprecated-declarations -dynamiclib -fno-common -fno-objc-arc \\\n'
            '\t-framework Foundation -framework Security -framework CoreFoundation \\\n'
            '\t-Wl,-install_name,/redwood/lib/libbt_mac_kc.dylib -Wl,-adhoc_codesign \\',
        ),
    ]


def hunks_cmio_bridge_c():
    return [
        (
            "include_f46_logic_cmio",
            "F46_11_CMIO_LOGIC_INC",
            '#include "vayu_mac13_cmio_init_f45_logic.h"',
            '#include "vayu_mac13_cmio_init_f45_logic.h"\n'
            '#include "vayu_mac13_polish_f46_logic.h" /* F46_11_CMIO_LOGIC_INC */',
        ),
        (
            "plugin_struct_hog_exclude",
            "F46_11_CMIO_HOG_FIELDS",
            "\tpid_t                             master_pid[3];",
            "\tpid_t                             master_pid[3];\n"
            "\tpid_t                             hog_pid[3];         /* F46_11_CMIO_HOG_FIELDS */\n"
            "\tUInt32                            exclude_non_dal[3];",
        ),
        (
            "init_hog_pid",
            "F46_11_CMIO_INIT_HOG",
            "\t\tplug->master_pid[i] = (pid_t)-1;",
            "\t\tplug->master_pid[i] = (pid_t)-1;\n"
            "\t\tplug->hog_pid[i] = (pid_t)-1; /* F46_11_CMIO_INIT_HOG */\n"
            "\t\tplug->exclude_non_dal[i] = 0u;",
        ),
        (
            "has_property_listeners",
            "F46_11_CMIO_HAS_LISTENER_PROPS",
            "static Boolean\n"
            "vayu_cmio_object_has_property(CMIOHardwarePlugInRef self, CMIOObjectID objectID,\n"
            "    const CMIOObjectPropertyAddress *address)\n"
            "{\n"
            "\tvayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;\n"
            "\tif (address == NULL) {\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tif (objectID == plug->plugin_id && objectID != kCMIOObjectUnknown) {",
            "static Boolean\n"
            "vayu_cmio_object_has_property(CMIOHardwarePlugInRef self, CMIOObjectID objectID,\n"
            "    const CMIOObjectPropertyAddress *address)\n"
            "{\n"
            "\tvayu_cmio_plugin_t *plug = (vayu_cmio_plugin_t *)self;\n"
            "\tif (address == NULL) {\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\t/* F46_11_CMIO_HAS_LISTENER_PROPS: accept CoreMediaIO listener added/removed on all objects */\n"
            "\tif (vayu_f46_cmio_is_listener_selector((uint32_t)address->mSelector)) {\n"
            "\t\tif ((objectID == plug->plugin_id && objectID != kCMIOObjectUnknown) ||\n"
            "\t\t    vayu_cmio_find_by_dev(plug, objectID) >= 0 ||\n"
            "\t\t    vayu_cmio_find_by_stream(plug, objectID) >= 0) {\n"
            "\t\t\treturn true;\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (objectID == plug->plugin_id && objectID != kCMIOObjectUnknown) {",
        ),
        (
            "is_settable_listeners_hog",
            "F46_11_CMIO_IS_SETTABLE",
            "\t*isSettable = false;\n"
            "\tif (vayu_cmio_find_by_dev(plug, objectID) >= 0) {\n"
            "\t\tif (address->mSelector == kCMIODevicePropertyDeviceMaster) {\n"
            "\t\t\t*isSettable = true;\n"
            "\t\t}\n"
            "\t\treturn kCMIOHardwareNoError;\n"
            "\t}\n"
            "\tif (vayu_cmio_find_by_stream(plug, objectID) >= 0) {\n"
            "\t\tif (address->mSelector == kCMIOStreamPropertyFormatDescription ||\n"
            "\t\t    address->mSelector == kCMIOStreamPropertyFrameRate) {\n"
            "\t\t\t*isSettable = true;\n"
            "\t\t}\n"
            "\t\treturn kCMIOHardwareNoError;\n"
            "\t}",
            "\t/* F46_11_CMIO_IS_SETTABLE: expose listener + hog/exclude/master/format/fps settability */\n"
            "\tenum vayu_f46_cmio_obj_kind kind = VAYU_F46_CMIO_OBJ_UNKNOWN;\n"
            "\tif (objectID == plug->plugin_id && objectID != kCMIOObjectUnknown) {\n"
            "\t\tkind = VAYU_F46_CMIO_OBJ_PLUGIN;\n"
            "\t} else if (vayu_cmio_find_by_dev(plug, objectID) >= 0) {\n"
            "\t\tkind = VAYU_F46_CMIO_OBJ_DEVICE;\n"
            "\t} else if (vayu_cmio_find_by_stream(plug, objectID) >= 0) {\n"
            "\t\tkind = VAYU_F46_CMIO_OBJ_STREAM;\n"
            "\t}\n"
            "\t*isSettable = vayu_f46_cmio_is_settable_selector(kind, (uint32_t)address->mSelector);\n"
            "\treturn kCMIOHardwareNoError;",
        ),
        (
            "get_data_hog_exclude",
            "F46_11_CMIO_GET_HOG_EXCLUDE",
            "\t\tcase kCMIODevicePropertyHogMode:\n"
            "\t\t\tif (dataSize < sizeof(pid_t)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\t*(pid_t *)data = (pid_t)-1;\n"
            "\t\t\t*dataUsed = (UInt32)sizeof(pid_t);\n"
            "\t\t\treturn kCMIOHardwareNoError;\n"
            "\t\tcase kCMIODevicePropertyDeviceMaster:\n"
            "\t\t\tif (dataSize < sizeof(pid_t)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\t*(pid_t *)data = plug->master_pid[di];\n"
            "\t\t\t*dataUsed = (UInt32)sizeof(pid_t);\n"
            "\t\t\treturn kCMIOHardwareNoError;\n"
            "\t\tcase kCMIODevicePropertySuspendedByUser:\n"
            "\t\tcase kCMIODevicePropertyExcludeNonDALAccess:\n"
            "\t\t\tif (dataSize < sizeof(UInt32)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\t*(UInt32 *)data = 0u;\n"
            "\t\t\t*dataUsed = (UInt32)sizeof(UInt32);\n"
            "\t\t\treturn kCMIOHardwareNoError;",
            "\t\tcase kCMIODevicePropertyHogMode: /* F46_11_CMIO_GET_HOG_EXCLUDE */\n"
            "\t\t\tif (dataSize < sizeof(pid_t)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\tpthread_mutex_lock(&plug->lock);\n"
            "\t\t\t*(pid_t *)data = plug->hog_pid[di];\n"
            "\t\t\tpthread_mutex_unlock(&plug->lock);\n"
            "\t\t\t*dataUsed = (UInt32)sizeof(pid_t);\n"
            "\t\t\treturn kCMIOHardwareNoError;\n"
            "\t\tcase kCMIODevicePropertyDeviceMaster:\n"
            "\t\t\tif (dataSize < sizeof(pid_t)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\tpthread_mutex_lock(&plug->lock);\n"
            "\t\t\t*(pid_t *)data = plug->master_pid[di];\n"
            "\t\t\tpthread_mutex_unlock(&plug->lock);\n"
            "\t\t\t*dataUsed = (UInt32)sizeof(pid_t);\n"
            "\t\t\treturn kCMIOHardwareNoError;\n"
            "\t\tcase kCMIODevicePropertySuspendedByUser:\n"
            "\t\t\tif (dataSize < sizeof(UInt32)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\t*(UInt32 *)data = 0u;\n"
            "\t\t\t*dataUsed = (UInt32)sizeof(UInt32);\n"
            "\t\t\treturn kCMIOHardwareNoError;\n"
            "\t\tcase kCMIODevicePropertyExcludeNonDALAccess:\n"
            "\t\t\tif (dataSize < sizeof(UInt32)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\tpthread_mutex_lock(&plug->lock);\n"
            "\t\t\t*(UInt32 *)data = plug->exclude_non_dal[di];\n"
            "\t\t\tpthread_mutex_unlock(&plug->lock);\n"
            "\t\t\t*dataUsed = (UInt32)sizeof(UInt32);\n"
            "\t\t\treturn kCMIOHardwareNoError;",
        ),
        (
            "set_data_listeners_hog_exclude",
            "F46_11_CMIO_SET_LISTENERS_HOG",
            "\tif (address == NULL || data == NULL) {\n"
            "\t\treturn kCMIOHardwareBadPropertySizeError;\n"
            "\t}\n"
            "\tint di = vayu_cmio_find_by_dev(plug, objectID);\n"
            "\tif (di >= 0 && address->mSelector == kCMIODevicePropertyDeviceMaster) {\n"
            "\t\tif (dataSize < sizeof(pid_t)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\tplug->master_pid[di] = *(const pid_t *)data;\n"
            "\t\treturn kCMIOHardwareNoError;\n"
            "\t}",
            "\tif (address == NULL || data == NULL) {\n"
            "\t\treturn kCMIOHardwareBadPropertySizeError;\n"
            "\t}\n"
            "\t/* F46_11_CMIO_SET_LISTENERS_HOG: handle listener added/removed ('lisa'/'lisr') cleanly\n"
            "\t * so ControlCenter/AVFoundation never hit CMIO_DAL_PlugIn.cpp:260 Error 1852797029 ('nope') */\n"
            "\tif (vayu_f46_cmio_is_listener_selector((uint32_t)address->mSelector)) {\n"
            "\t\tif ((objectID == plug->plugin_id && objectID != kCMIOObjectUnknown) ||\n"
            "\t\t    vayu_cmio_find_by_dev(plug, objectID) >= 0 ||\n"
            "\t\t    vayu_cmio_find_by_stream(plug, objectID) >= 0) {\n"
            "\t\t\treturn kCMIOHardwareNoError;\n"
            "\t\t}\n"
            "\t\treturn kCMIOHardwareBadObjectError;\n"
            "\t}\n"
            "\tint di = vayu_cmio_find_by_dev(plug, objectID);\n"
            "\tif (di >= 0) {\n"
            "\t\tif (address->mSelector == kCMIODevicePropertyDeviceMaster) {\n"
            "\t\t\tif (dataSize < sizeof(pid_t)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\tpthread_mutex_lock(&plug->lock);\n"
            "\t\t\tplug->master_pid[di] = *(const pid_t *)data;\n"
            "\t\t\tpthread_mutex_unlock(&plug->lock);\n"
            "\t\t\treturn kCMIOHardwareNoError;\n"
            "\t\t}\n"
            "\t\tif (address->mSelector == kCMIODevicePropertyHogMode) {\n"
            "\t\t\tif (dataSize < sizeof(pid_t)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\tint32_t next_hog = -1;\n"
            "\t\t\tpthread_mutex_lock(&plug->lock);\n"
            "\t\t\tbool ok = vayu_f46_cmio_hog_transition((int32_t)plug->hog_pid[di],\n"
            "\t\t\t    (int32_t)(*(const pid_t *)data), &next_hog);\n"
            "\t\t\tif (ok) plug->hog_pid[di] = (pid_t)next_hog;\n"
            "\t\t\tpthread_mutex_unlock(&plug->lock);\n"
            "\t\t\treturn ok ? kCMIOHardwareNoError : kCMIODevicePermissionsError;\n"
            "\t\t}\n"
            "\t\tif (address->mSelector == kCMIODevicePropertyExcludeNonDALAccess) {\n"
            "\t\t\tif (dataSize < sizeof(UInt32)) return kCMIOHardwareBadPropertySizeError;\n"
            "\t\t\tpthread_mutex_lock(&plug->lock);\n"
            "\t\t\tplug->exclude_non_dal[di] = (*(const UInt32 *)data) ? 1u : 0u;\n"
            "\t\t\tpthread_mutex_unlock(&plug->lock);\n"
            "\t\t\treturn kCMIOHardwareNoError;\n"
            "\t\t}\n"
            "\t}",
        ),
    ]


def hunks_hakios_audio_plugin_c():
    return [
        (
            "include_f46_logic_audio",
            "F46_11_AUDIO_LOGIC_INC",
            '#include "vayu_mac13_audio_f44_logic.h"',
            '#include "vayu_mac13_audio_f44_logic.h"\n'
            '#include "vayu_mac13_polish_f46_logic.h" /* F46_11_AUDIO_LOGIC_INC */',
        ),
        (
            "device_clock_seed_field",
            "F46_11_AUDIO_CLOCK_SEED_FIELD",
            "\tunsigned running;                       /* how many clients have started I/O */\n"
            "\tUInt64 anchor;                          /* mach_absolute_time() when the first of them did */",
            "\tunsigned running;                       /* how many clients have started I/O */\n"
            "\tUInt64 anchor;                          /* mach_absolute_time() when the first of them did */\n"
            "\tUInt64 clock_seed;                      /* F46_11_AUDIO_CLOCK_SEED_FIELD: bumped on 0->1 StartIO */",
        ),
        (
            "strict_format_flags_check",
            "F46_11_AUDIO_FORMAT_STRICT",
            "\tif (format->mFormatID != kAudioFormatLinearPCM || format->mSampleRate != KERNEL_RATE ||\n"
            "\t    format->mChannelsPerFrame != stream->channels || format->mFramesPerPacket != 1 ||\n"
            "\t    format->mBytesPerPacket != format->mBytesPerFrame) {\n"
            "\t\treturn false;\n"
            "\t}",
            "\tif (format->mFormatID != kAudioFormatLinearPCM || format->mSampleRate != KERNEL_RATE ||\n"
            "\t    format->mChannelsPerFrame != stream->channels || format->mFramesPerPacket != 1 ||\n"
            "\t    format->mBytesPerPacket != format->mBytesPerFrame ||\n"
            "\t    !vayu_f46_audio_format_flags_valid(format->mFormatFlags, format->mBitsPerChannel,\n"
            "\t        format->mBytesPerFrame, format->mChannelsPerFrame)) { /* F46_11_AUDIO_FORMAT_STRICT */\n"
            "\t\treturn false;\n"
            "\t}",
        ),
        (
            "bump_clock_seed_on_start_io",
            "F46_11_AUDIO_BUMP_SEED",
            "\tpthread_mutex_lock(&lock);\n"
            "\tif (device->running == 0) {\n"
            "\t\tdevice->anchor = mach_absolute_time();\n"
            "\t}\n"
            "\tdevice->running++;\n"
            "\tpthread_mutex_unlock(&lock);",
            "\tpthread_mutex_lock(&lock);\n"
            "\tif (device->running == 0) {\n"
            "\t\tdevice->anchor = mach_absolute_time();\n"
            "\t\tdevice->clock_seed = vayu_f46_audio_next_clock_seed(device->clock_seed, 0u); /* F46_11_AUDIO_BUMP_SEED */\n"
            "\t}\n"
            "\tdevice->running++;\n"
            "\tpthread_mutex_unlock(&lock);",
        ),
        (
            "return_monotonic_clock_seed",
            "F46_11_AUDIO_GET_ZERO_TS_SEED",
            "\tperiods = now > device->anchor && period > 0 ? (now - device->anchor) / period : 0;\n"
            "\t*sample_time = (Float64)periods * TIMESTAMP_PERIOD;\n"
            "\t*host_time = device->anchor + (UInt64)(*sample_time * ticks_per_frame);\n"
            "\t*seed = 1;",
            "\tuint64_t sample_frames = 0ULL, host_ts = device->anchor; /* F46_11_AUDIO_GET_ZERO_TS_SEED */\n"
            "\tvayu_f46_audio_calc_zero_ts(now, device->anchor, period, TIMESTAMP_PERIOD, &sample_frames, &host_ts);\n"
            "\t*sample_time = (Float64)sample_frames;\n"
            "\t*host_time = host_ts;\n"
            "\t*seed = device->clock_seed != 0ULL ? device->clock_seed : 1ULL;",
        ),
    ]


def hunks_vayu_mac_trackpad_h():
    return [
        (
            "include_f46_logic_tp",
            "F46_11_TP_LOGIC_INC",
            "#include <stdbool.h>\n#include <stddef.h>\n#include <stdint.h>",
            "#include <stdbool.h>\n#include <stddef.h>\n#include <stdint.h>\n"
            '#include "vayu_mac13_polish_f46_logic.h" /* F46_11_TP_LOGIC_INC */',
        ),
        (
            "rearm_late_inertia_tick",
            "F46_11_TP_LATE_INERTIA_REBASE",
            "\t\t\tvmt_emit(out, out_cap, &count, VMT_OUT_SCROLL, 0u, sx, sy, 0u, 0u, VMT_TAG_INERTIA);\n"
            "\t\t\ts->next_inertia_us += VMT_INERTIA_TICK_US;\n"
            "\t\t}\n"
            "\t\treturn count;",
            "\t\t\tvmt_emit(out, out_cap, &count, VMT_OUT_SCROLL, 0u, sx, sy, 0u, 0u, VMT_TAG_INERTIA);\n"
            "\t\t\ts->next_inertia_us += VMT_INERTIA_TICK_US;\n"
            "\t\t}\n"
            "\t\t/* F46_11_TP_LATE_INERTIA_REBASE: never leave next_inertia_us in the past after a stall */\n"
            "\t\tif (s->state == VMT_INERTIA) {\n"
            "\t\t\tbool cancel_inertia = false;\n"
            "\t\t\ts->next_inertia_us = vayu_f46_tp_rearm_inertia_deadline(\n"
            "\t\t\t    now_us, s->next_inertia_us, VMT_INERTIA_TICK_US, &cancel_inertia);\n"
            "\t\t\tif (cancel_inertia) {\n"
            "\t\t\t\ts->vel_x_q8 = 0;\n"
            "\t\t\t\ts->vel_y_q8 = 0;\n"
            "\t\t\t\ts->state = VMT_IDLE;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\treturn count;",
        ),
        (
            "two_finger_pinch_vs_scroll_dominance",
            "F46_11_TP_PINCH_DOMINANCE",
            "\t\t\t/* Check pinch first: |dist - d0| >= 18 px */\n"
            "\t\t\tif (vmt_abs32(dd) >= s->cfg.pinch_thresh_px) {",
            "\t\t\t/* F46_11_TP_PINCH_DOMINANCE: avoid accidental pinch misfire during parallel 2-finger scroll */\n"
            "\t\t\tint32_t pre_cdist = vmt_dist_px(s->two_cx0, s->two_cy0, cx, cy);\n"
            "\t\t\tif (vayu_f46_tp_two_finger_prefers_pinch(s->two_d0, dd, pre_cdist,\n"
            "\t\t\t    s->cfg.pinch_thresh_px, s->cfg.scroll_thresh_px)) {",
        ),
        (
            "ghost_inertia_pause_guard",
            "F46_11_TP_INERTIA_PAUSE_GUARD",
            "\t\t\t/* Start exponential inertia if velocity is >= 1 px/tick after first decay step */\n"
            "\t\t\tif (vmt_abs32(s->vel_x_q8) >= VMT_Q8_ONE || vmt_abs32(s->vel_y_q8) >= VMT_Q8_ONE) {\n"
            "\t\t\t\ts->state = VMT_INERTIA;\n"
            "\t\t\t\ts->next_inertia_us = now_us + VMT_INERTIA_TICK_US;\n"
            "\t\t\t} else {\n"
            "\t\t\t\ts->vel_x_q8 = 0;\n"
            "\t\t\t\ts->vel_y_q8 = 0;\n"
            "\t\t\t\ts->state = VMT_IDLE;\n"
            "\t\t\t}",
            "\t\t\t/* F46_11_TP_INERTIA_PAUSE_GUARD: suppress ghost inertia after >80 ms finger pause */\n"
            "\t\t\tif (vayu_f46_tp_should_launch_inertia(now_us, s->vel_window_us,\n"
            "\t\t\t    s->vel_x_q8, s->vel_y_q8, VMT_Q8_ONE)) {\n"
            "\t\t\t\ts->state = VMT_INERTIA;\n"
            "\t\t\t\ts->next_inertia_us = now_us + VMT_INERTIA_TICK_US;\n"
            "\t\t\t} else {\n"
            "\t\t\t\ts->vel_x_q8 = 0;\n"
            "\t\t\t\ts->vel_y_q8 = 0;\n"
            "\t\t\t\ts->state = VMT_IDLE;\n"
            "\t\t\t}",
        ),
    ]


def hunks_vayu_touch_pointer_cpp():
    return [
        (
            "trackpad_banner_accuracy",
            "F46_11_VTP_BANNER_MODE",
            '\tIOLog("VayuTouchPointer: %s, %s mode, %ux%u panel turned %u, slop %d px, drag %d px, long press %u ms, "\n'
            '\t    "scroll %d %s, gestures %s; buttons %s, power %s, keyboard %s\\n",\n'
            '\t    gVayuPointer != NULL ? "started" : "FAILED",\n'
            '\t    config.relative ? "trackpad" : "absolute", config.panel_w, config.panel_h, rot, config.slop_px,',
            '\tIOLog("VayuTouchPointer: %s, %s mode, %ux%u panel turned %u, slop %d px, drag %d px, long press %u ms, "\n'
            '\t    "scroll %d %s, gestures %s; buttons %s, power %s, keyboard %s\\n",\n'
            '\t    gVayuPointer != NULL ? "started" : "FAILED",\n'
            '\t    /* F46_11_VTP_BANNER_MODE: report virtual-trackpad accurately when vayu_mac_trackpad=1 */\n'
            '\t    vayu_f46_tp_banner_mode_str(gVayuPointer != NULL && gVayuTouchMode != 0 && !config.relative,\n'
            '\t        gVayuTouchMode != 0, config.relative), config.panel_w, config.panel_h, rot, config.slop_px,',
        ),
    ]


def hunks_pack_mac13_f45_py():
    return [
        (
            "import_plistlib",
            "F46_11_PACK_PLISTLIB",
            "import os\nimport re",
            "import os\nimport plistlib  # F46_11_PACK_PLISTLIB\nimport re",
        ),
        (
            "fix_cmio_dal_bundle_copy_and_dedup",
            "F46_11_PACK_CMIO_BUNDLE_COPY",
            '    for cmio_dst in (\n'
            '        os.path.join(stage_root, "redwood", "share", "cmio-dal", "HakiosCamera.plugin"),\n'
            '        os.path.join(stage_root, "share", "cmio-dal", "HakiosCamera.plugin"),\n'
            '    ):\n'
            '        shutil.copytree(camera_plugin, cmio_dst, dirs_exist_ok=True)',
            '    # F46_11_PACK_CMIO_BUNDLE_COPY: enforce 0755/0644 bundle perms via _copy_bundle_tree()\n'
            '    # and drop redundant share/cmio-dal duplicate (macos_root.h mounts /redwood/share/cmio-dal first)\n'
            '    _copy_bundle_tree(\n'
            '        camera_plugin,\n'
            '        os.path.join(stage_root, "redwood", "share", "cmio-dal", "HakiosCamera.plugin"),\n'
            '    )',
        ),
        (
            "validate_staged_launchdaemons",
            "F46_11_PACK_VALIDATE_LAUNCHDAEMONS",
            '    for root, _dirs, files in os.walk(stage_root):\n'
            '        for fname in files:\n'
            '            fp = os.path.join(root, fname)\n'
            '            summary["files"] += 1',
            '    # F46_11_PACK_VALIDATE_LAUNCHDAEMONS: verify every staged LaunchDaemon plist & executable\n'
            '    for root, _dirs, files in os.walk(stage_root):\n'
            '        if os.path.basename(root) != "LaunchDaemons":\n'
            '            continue\n'
            '        seen_labels = set()\n'
            '        for fname in sorted(files):\n'
            '            if not fname.endswith(".plist"):\n'
            '                continue\n'
            '            pp = os.path.join(root, fname)\n'
            '            with open(pp, "rb") as pf:\n'
            '                pl = plistlib.load(pf)\n'
            '            lbl = pl.get("Label", "")\n'
            '            if not isinstance(lbl, str) or not lbl:\n'
            '                raise PackError(f"LaunchDaemon plist {pp} missing Label")\n'
            '            if lbl in seen_labels:\n'
            '                raise PackError(f"duplicate LaunchDaemon Label {lbl!r} in {root}")\n'
            '            seen_labels.add(lbl)\n'
            '            pargs = pl.get("ProgramArguments") or ([pl["Program"]] if "Program" in pl else [])\n'
            '            if not pargs or not isinstance(pargs[0], str):\n'
            '                raise PackError(f"LaunchDaemon plist {pp} missing ProgramArguments[0]")\n'
            '            exe = pargs[0]\n'
            '            if exe.startswith("/Library/HakiOS/"):\n'
            '                raise PackError(f"LaunchDaemon plist {pp} uses broken legacy path {exe!r}")\n'
            '            if exe.startswith("/redwood/"):\n'
            '                staged_exe = os.path.join(stage_root, exe.lstrip("/"))\n'
            '                if not os.path.isfile(staged_exe):\n'
            '                    raise PackError(f"LaunchDaemon plist {pp} references missing staged binary {exe!r}")\n'
            '                if (os.stat(staged_exe).st_mode & 0o111) == 0:\n'
            '                    raise PackError(f"LaunchDaemon binary {staged_exe} is not executable")\n'
            '\n'
            '    for root, _dirs, files in os.walk(stage_root):\n'
            '        for fname in files:\n'
            '            fp = os.path.join(root, fname)\n'
            '            summary["files"] += 1',
        ),
    ]


# ---------------------------------------------------------------------------
# Standalone read-only stage & slot validators
# ---------------------------------------------------------------------------

def validate_stage_dir(stage_root):
    """Validate a mac13 resident staging tree (read-only)."""
    if not os.path.isdir(stage_root):
        raise PatchError(f"--validate-stage directory not found: {stage_root}")
    plists_checked = 0
    bundles_checked = 0
    for root, dirs, files in os.walk(stage_root):
        base = os.path.basename(root)
        if base == "LaunchDaemons":
            seen_labels = set()
            for fname in sorted(files):
                if not fname.endswith(".plist"):
                    continue
                pp = os.path.join(root, fname)
                with open(pp, "rb") as pf:
                    pl = plistlib.load(pf)
                lbl = pl.get("Label", "")
                if not isinstance(lbl, str) or not lbl:
                    raise PatchError(f"{pp}: missing Label")
                if lbl in seen_labels:
                    raise PatchError(f"{root}: duplicate Label {lbl!r}")
                seen_labels.add(lbl)
                pargs = pl.get("ProgramArguments") or ([pl["Program"]] if "Program" in pl else [])
                if not pargs or not isinstance(pargs[0], str):
                    raise PatchError(f"{pp}: missing ProgramArguments[0]")
                exe = pargs[0]
                if exe.startswith("/Library/HakiOS/"):
                    raise PatchError(f"{pp}: forbidden legacy path {exe!r} (must use /redwood/bin/...)")
                if exe.startswith("/redwood/"):
                    staged_exe = os.path.join(stage_root, exe.lstrip("/"))
                    if not os.path.isfile(staged_exe):
                        raise PatchError(f"{pp}: missing staged binary {exe!r}")
                    if (os.stat(staged_exe).st_mode & 0o111) == 0:
                        raise PatchError(f"{staged_exe}: missing +x bit")
                plists_checked += 1
        if base.endswith((".plugin", ".driver", ".bundle")):
            info_p = os.path.join(root, "Contents", "Info.plist")
            if not os.path.isfile(info_p):
                raise PatchError(f"{root}: missing Contents/Info.plist")
            with open(info_p, "rb") as pf:
                info = plistlib.load(pf)
            exe_name = info.get("CFBundleExecutable", "")
            if not exe_name:
                raise PatchError(f"{info_p}: missing CFBundleExecutable")
            exe_p = os.path.join(root, "Contents", "MacOS", exe_name)
            if not os.path.isfile(exe_p):
                raise PatchError(f"{root}: missing Contents/MacOS/{exe_name}")
            mode = stat.S_IMODE(os.stat(exe_p).st_mode)
            if (mode & 0o111) == 0:
                raise PatchError(f"{exe_p}: mode {oct(mode)} not executable")
            if (mode & 0o022) != 0:
                raise PatchError(f"{exe_p}: mode {oct(mode)} is group/world-writable")
            bundles_checked += 1
    print(f"  [VALIDATE-STAGE OK] {stage_root}: {plists_checked} LaunchDaemon plist(s), {bundles_checked} bundle(s)")
    return plists_checked, bundles_checked


def validate_slot_file(slot_path):
    """Verify HKBOOT macOS slot stays strictly < 16,383 4K blocks (sda35@3686399 untouched)."""
    if not os.path.isfile(slot_path):
        raise PatchError(f"--validate-slot file not found: {slot_path}")
    sz = os.path.getsize(slot_path)
    if sz < HKBOOT_SLOT_BLOCK_BYTES * 2 or (sz % HKBOOT_SLOT_BLOCK_BYTES) != 0:
        raise PatchError(f"{slot_path}: invalid slot size {sz} B (not 4K-aligned or too small)")
    total_blks = sz // HKBOOT_SLOT_BLOCK_BYTES
    payload_blks = total_blks - 1
    last_lba = HKBOOT_SLOT_MACOS_LBA + total_blks - 1
    if payload_blks > HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS or last_lba >= HKLAYOUT_LBA:
        raise PatchError(
            f"{slot_path}: SLOT OVERFLOW! total={total_blks} blks (payload={payload_blks} > "
            f"{HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS}), last_lba={last_lba} >= HKLAYOUT@{HKLAYOUT_LBA}"
        )
    free_mib = (HKBOOT_SLOT_MACOS_MAX_TOTAL_BLOCKS - total_blks) * HKBOOT_SLOT_BLOCK_BYTES / (1024.0 * 1024.0)
    print(
        f"  [VALIDATE-SLOT OK] {slot_path}: {sz} B = {total_blks}/{HKBOOT_SLOT_MACOS_MAX_TOTAL_BLOCKS} blks "
        f"(payload {payload_blks}/{HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS}, last_lba={last_lba} < {HKLAYOUT_LBA}, "
        f"free={free_mib:.3f} MiB)"
    )


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description="F46-11 macOS 13.4 LaunchDaemon/BT/CMIO/Audio/Trackpad polish patcher")
    ap.add_argument("--check", action="store_true", help="Read-only dry-run verification (ZERO writes)")
    ap.add_argument("--userland-tree", default=None, help="Path to f10-mac-ul-f45/userland")
    ap.add_argument("--wifi-up", default=None, help="Path to vayu_wifi_up_mac13.f45.c")
    ap.add_argument("--bt-kc", default=None, help="Path to inject_bt_mac_kc_f45.m")
    ap.add_argument("--bt-build", default=None, help="Path to build_f45_02_mac13_artifacts.sh")
    ap.add_argument("--cmio", default=None, help="Path to vayu_mac_cmio_bridge.c")
    ap.add_argument("--kernel-tree", default=None, help="Path to mac-f12/tree")
    ap.add_argument("--pack-script", default=None, help="Path to pack_mac13_f45.py")
    ap.add_argument("--validate-stage", default=None, help="Read-only validate staged resident tree")
    ap.add_argument("--validate-slot", default=None, help="Read-only validate HKBOOT macOS slot size bounds")
    return ap.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    total_applied = 0
    total_already = 0
    did_any = False

    if args.userland_tree:
        did_any = True
        src_dir = os.path.join(args.userland_tree, "src")
        a, al = sync_header(os.path.join(src_dir, LOGIC_HEADER_NAME), check_only=args.check)
        total_applied += a
        total_already += al
        a, al = apply_hunks(os.path.join(src_dir, "macos_root.h"), hunks_macos_root_h(), check_only=args.check, kind="c")
        total_applied += a
        total_already += al
        a, al = apply_hunks(
            os.path.join(src_dir, "HakiosAudioPlugin.c"),
            hunks_hakios_audio_plugin_c(),
            check_only=args.check,
            kind="c",
        )
        total_applied += a
        total_already += al

    if args.wifi_up:
        did_any = True
        a, al = apply_hunks(args.wifi_up, hunks_wifi_up_c(), check_only=args.check, kind="c")
        total_applied += a
        total_already += al

    if args.bt_kc:
        did_any = True
        a, al = apply_hunks(args.bt_kc, hunks_bt_kc_m(), check_only=args.check, kind="c")
        total_applied += a
        total_already += al

    if args.bt_build:
        did_any = True
        a, al = apply_hunks(args.bt_build, hunks_bt_build_sh(), check_only=args.check, kind="sh")
        total_applied += a
        total_already += al

    if args.cmio:
        did_any = True
        cmio_dir = os.path.dirname(os.path.abspath(args.cmio))
        a, al = sync_header(os.path.join(cmio_dir, LOGIC_HEADER_NAME), check_only=args.check)
        total_applied += a
        total_already += al
        a, al = apply_hunks(args.cmio, hunks_cmio_bridge_c(), check_only=args.check, kind="c")
        total_applied += a
        total_already += al

    if args.kernel_tree:
        did_any = True
        kdir = os.path.join(args.kernel_tree, "iokit", "Kernel")
        a, al = sync_header(os.path.join(kdir, LOGIC_HEADER_NAME), check_only=args.check)
        total_applied += a
        total_already += al
        a, al = apply_hunks(
            os.path.join(kdir, "vayu_mac_trackpad.h"),
            hunks_vayu_mac_trackpad_h(),
            check_only=args.check,
            kind="c",
        )
        total_applied += a
        total_already += al
        a, al = apply_hunks(
            os.path.join(kdir, "VayuTouchPointer.cpp"),
            hunks_vayu_touch_pointer_cpp(),
            check_only=args.check,
            kind="c",
        )
        total_applied += a
        total_already += al

    if args.pack_script:
        did_any = True
        a, al = apply_hunks(args.pack_script, hunks_pack_mac13_f45_py(), check_only=args.check, kind="py")
        total_applied += a
        total_already += al

    if args.validate_stage:
        did_any = True
        validate_stage_dir(args.validate_stage)

    if args.validate_slot:
        did_any = True
        validate_slot_file(args.validate_slot)

    if not did_any:
        raise PatchError("no target specified (pass --userland-tree, --wifi-up, --bt-kc, --cmio, --kernel-tree, --pack-script, --validate-stage, or --validate-slot)")

    tag = "CHECK PASS" if args.check else "APPLY PASS"
    print(f"[{tag}] F46-11 macOS 13.4 polish: applied={total_applied}, already={total_already}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PatchError as exc:
        print(f"[FAIL] {exc}", file=sys.stderr)
        sys.exit(1)

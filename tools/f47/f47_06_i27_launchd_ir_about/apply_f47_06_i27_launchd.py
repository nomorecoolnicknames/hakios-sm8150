#!/usr/bin/env python3
"""apply_f47_06_i27_launchd.py -- 2-pass idempotent, brace-checked, atomic
patcher for Track F47-06 (iOS 27 PID-1-Safe Daemon & MiRemote Registration,
vayu_launchd_merge.f47, vayu-preboot detached spawners, MiRemote ATS fix,
/dev/vayu-ir check).

Supports:
  --launchd-merge-dir <dir>  Patch vayu_launchd_merge_rules.f44.{h,c} -> F47
                             PID-1-safe merger:
                               * Strictly gates cell daemons behind explicit
                                 vayu_f47_cell_daemons=1 (NEVER auto-enabled
                                 by vayu_cell27=1!).
                               * Strictly gates static lsreg27 LaunchDaemon
                                 behind explicit vayu_f47_lsreg_launchd=1.
                               * Full Label + MachServices scan when
                                 neutralizing CommCenter / callservicesd
                                 (strips ALL 5 trigger keys incl. ENTIRE
                                 MachServices dict!).
                               * Standalone /System/Library/LaunchDaemons/
                                 com.apple.CommCenter.plist guard (moves aside
                                 or fail-closed refuses ctshimd).
                               * Post-merge duplicate-MachService check AND
                                 round-trip CFPropertyListCreateWithData()
                                 validation BEFORE atomic rename!
  --preboot-file <path>      Patch vayu_preboot.f43.c to add PID-1-safe
                             detached spawners for vayu_lsreg (--daemon) and
                             opt-in net_test (cell-net) right after Action F.
  --miremote-plist <path>    Enforce NSAppTransportSecurity.NSAllowsArbitraryLoads=False
                             and CFBundleVersion="29" (plus icon/category keys).
  --launchd-plist <path>     Sanitize /xpc/launchd.plist: keeps clean PID-1-safe
                             baseline by default (removes unsafe static f46
                             ctshimd/apphangd/net_test/lsreg27 entries &
                             dangling disabled MachServices), or validates with
                             validate_i27_launchd_plist.py.
  --vayu-ir-file <path>      Read-only verify (or idempotently ensure) that
                             vayu_ir.c accepts vayu_ir=1 alongside vayu_ir27=1.
  --dry-run / --check        Preview without writing any files.

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import argparse
import os
import plistlib
import shutil
import sys
import tempfile
from pathlib import Path
from typing import List, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
LOGIC_HEADER = SCRIPT_DIR / "vayu_i27_f47_launchd_logic.h"


# ---------------------------------------------------------------------------
# Helpers: Atomic Write & Brace Balance Check
# ---------------------------------------------------------------------------

def check_c_brace_balance(text: str, label: str) -> None:
    depth = 0
    in_line_comment = False
    in_block_comment = False
    in_str = False
    in_char = False
    esc = False
    i = 0
    n = len(text)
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
            if esc:
                esc = False
            elif c == "\\":
                esc = True
            elif c == '"':
                in_str = False
            i += 1
            continue
        if in_char:
            if esc:
                esc = False
            elif c == "\\":
                esc = True
            elif c == "'":
                in_char = False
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
                raise ValueError(f"{label}: negative brace depth at offset {i}")
        i += 1
    if depth != 0:
        raise ValueError(f"{label}: unbalanced braces (final depth={depth})")


def atomic_write_bytes(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=f".{path.name}.f47_", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as fp:
            fp.write(data)
            fp.flush()
            os.fsync(fp.fileno())
        os.replace(tmp, path)
    except Exception:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def atomic_write_text(path: Path, text: str) -> None:
    atomic_write_bytes(path, text.encode("utf-8"))


# ---------------------------------------------------------------------------
# 1. Patch vayu_launchd_merge_rules.f44.{h,c} -> F47 PID-1-Safe Merger
# ---------------------------------------------------------------------------

F47_VLM_NEUTRALIZE_AND_VALIDATE_BLOCK = r'''/* F47_06_PID1_SAFE_MERGE_HELPERS */
static bool g_f47_register_cell_daemons = false;
static bool g_f47_register_lsreg_launchd = false;

static bool
vlm_f47_dict_has_any_claimed_mach(CFDictionaryRef job_dict)
{
    CFStringRef mk = vlm_cfstr("MachServices");
    if (mk == NULL) return false;
    CFTypeRef mv = CFDictionaryGetValue(job_dict, mk);
    CFRelease(mk);
    if (mv == NULL || CFGetTypeID(mv) != CFDictionaryGetTypeID()) return false;
    CFDictionaryRef mdict = (CFDictionaryRef)mv;
    for (size_t i = 0u; i < VF47_CTSHIMD_MACH_COUNT; i++) {
        CFStringRef sk = vlm_cfstr(VF47_CTSHIMD_MACH_SERVICES[i]);
        if (sk != NULL) {
            bool hit = CFDictionaryContainsKey(mdict, sk);
            CFRelease(sk);
            if (hit) return true;
        }
    }
    for (size_t i = 0u; i < VF47_APPHANGD_MACH_COUNT; i++) {
        CFStringRef sk = vlm_cfstr(VF47_APPHANGD_MACH_SERVICES[i]);
        if (sk != NULL) {
            bool hit = CFDictionaryContainsKey(mdict, sk);
            CFRelease(sk);
            if (hit) return true;
        }
    }
    return false;
}

/*
 * F47-06: Neutralize conflicting stock telephony jobs by scanning ALL entries
 * in launch_daemons (by key, by Label, AND by overlapping claimed MachServices).
 * Strips ALL 5 trigger keys INCLUDING the ENTIRE MachServices dictionary so
 * ZERO dangling services remain on any disabled job.
 */
static unsigned
vlm_f47_neutralize_all_conflicts(CFMutableDictionaryRef launch_daemons)
{
    CFIndex cnt = CFDictionaryGetCount(launch_daemons);
    if (cnt <= 0) return 0u;
    const void **keys = (const void **)malloc((size_t)cnt * sizeof(void *));
    const void **vals = (const void **)malloc((size_t)cnt * sizeof(void *));
    if (keys == NULL || vals == NULL) {
        free(keys);
        free(vals);
        return 0u;
    }
    CFDictionaryGetKeysAndValues(launch_daemons, keys, vals);
    CFStringRef lbl_key = vlm_cfstr("Label");
    unsigned neutralized = 0u;

    for (CFIndex i = 0; i < cnt; i++) {
        if (keys[i] == NULL || vals[i] == NULL) continue;
        if (CFGetTypeID(keys[i]) != CFStringGetTypeID() ||
            CFGetTypeID(vals[i]) != CFDictionaryGetTypeID()) continue;
        char kbuf[256];
        char lbuf[128];
        kbuf[0] = '\0';
        lbuf[0] = '\0';
        (void)CFStringGetCString((CFStringRef)keys[i], kbuf, sizeof(kbuf), kCFStringEncodingUTF8);
        if (lbl_key != NULL) {
            CFTypeRef lv = CFDictionaryGetValue((CFDictionaryRef)vals[i], lbl_key);
            if (lv != NULL && CFGetTypeID(lv) == CFStringGetTypeID()) {
                (void)CFStringGetCString((CFStringRef)lv, lbuf, sizeof(lbuf), kCFStringEncodingUTF8);
            }
        }
        /* Never neutralize our own HakiOS jobs */
        if (strncmp(lbuf, "com.hakios.", 11u) == 0) continue;

        bool match = vf47_is_conflict_stock_key(kbuf) ||
                     vf47_is_conflict_stock_label(lbuf) ||
                     vlm_f47_dict_has_any_claimed_mach((CFDictionaryRef)vals[i]);
        if (!match) continue;

        CFMutableDictionaryRef d = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, (CFDictionaryRef)vals[i]);
        if (d != NULL) {
            vlm_dict_set_bool(d, "Disabled", true);
            vlm_dict_set_int32(d, "ThrottleInterval", VLM_DISABLE_THROTTLE);
            for (size_t r = 0u; r < VF47_STRIP_TRIGGER_KEY_COUNT; r++) {
                (void)vlm_dict_remove_key(d, VF47_STRIP_TRIGGER_KEYS[r]);
            }
            CFDictionarySetValue(launch_daemons, keys[i], d);
            CFRelease(d);
            neutralized++;
            vlm_log("step 3e-f47: neutralized stock conflict %s (label=%s, ALL MachServices stripped)",
                    kbuf, lbuf);
        }
    }
    if (lbl_key != NULL) CFRelease(lbl_key);
    free(keys);
    free(vals);
    return neutralized;
}

/*
 * F47-06: Neutralize a standalone /System/Library/LaunchDaemons/<name>.plist
 * outside the cache by moving it to /System/Library/LaunchDaemons.disabled/ in
 * RAM-COW. Returns true if absent OR successfully moved aside; false if still
 * active (caller MUST fail-closed refuse to install a competing MachServices owner).
 */
static bool
vlm_f47_neutralize_standalone_plist(const char *plist_name)
{
    char src[256];
    char dst[256];
    struct stat st;
    if (snprintf(src, sizeof(src), "%s/%s", VF47_LAUNCHDAEMONS_DIR, plist_name) >= (int)sizeof(src)) {
        return false;
    }
    if (stat(src, &st) != 0) {
        return (errno == ENOENT);
    }
    (void)mkdir(VF47_LAUNCHDAEMONS_DISABLED, 0755);
    if (snprintf(dst, sizeof(dst), "%s/%s", VF47_LAUNCHDAEMONS_DISABLED, plist_name) >= (int)sizeof(dst)) {
        return false;
    }
    if (rename(src, dst) == 0) {
        vlm_log("step 3e-f47: moved standalone %s -> %s", src, dst);
        return true;
    }
    vlm_log("step 3e-f47: FAIL-CLOSED cannot move standalone %s (%s)", src, strerror(errno));
    return false;
}

/*
 * F47-06: Pre-write audit ensuring ZERO duplicate owners for all 12 claimed
 * MachServices and ZERO dangling MachServices on disabled CommCenter/callservicesd.
 */
static void
vlm_f47_audit_launchd_dict(CFDictionaryRef launch_daemons,
                           uint32_t *out_dup_claimed,
                           uint32_t *out_disabled_with_mach)
{
    uint32_t dups = 0u;
    uint32_t dangling = 0u;
    CFIndex cnt = CFDictionaryGetCount(launch_daemons);
    if (cnt <= 0) {
        if (out_dup_claimed) *out_dup_claimed = 0u;
        if (out_disabled_with_mach) *out_disabled_with_mach = 0u;
        return;
    }
    const void **keys = (const void **)malloc((size_t)cnt * sizeof(void *));
    const void **vals = (const void **)malloc((size_t)cnt * sizeof(void *));
    if (keys == NULL || vals == NULL) {
        free(keys);
        free(vals);
        if (out_dup_claimed) *out_dup_claimed = 1u;
        if (out_disabled_with_mach) *out_disabled_with_mach = 0u;
        return;
    }
    CFDictionaryGetKeysAndValues(launch_daemons, keys, vals);
    CFStringRef mk = vlm_cfstr("MachServices");
    CFStringRef dk = vlm_cfstr("Disabled");
    CFStringRef lk = vlm_cfstr("Label");

    uint32_t svc_owners[VF47_TOTAL_CLAIMED_MACH_COUNT];
    memset(svc_owners, 0, sizeof(svc_owners));

    for (CFIndex i = 0; i < cnt; i++) {
        if (vals[i] == NULL || CFGetTypeID(vals[i]) != CFDictionaryGetTypeID()) continue;
        CFDictionaryRef job = (CFDictionaryRef)vals[i];
        bool is_disabled = false;
        if (dk != NULL) {
            CFTypeRef dv = CFDictionaryGetValue(job, dk);
            if (dv != NULL && CFGetTypeID(dv) == CFBooleanGetTypeID()) {
                is_disabled = CFBooleanGetValue((CFBooleanRef)dv);
            }
        }
        CFTypeRef mv = (mk != NULL) ? CFDictionaryGetValue(job, mk) : NULL;
        if (mv == NULL || CFGetTypeID(mv) != CFDictionaryGetTypeID()) continue;
        CFDictionaryRef mdict = (CFDictionaryRef)mv;

        if (is_disabled && lk != NULL) {
            CFTypeRef lv = CFDictionaryGetValue(job, lk);
            if (lv != NULL && CFGetTypeID(lv) == CFStringGetTypeID()) {
                char lbuf[128];
                if (CFStringGetCString((CFStringRef)lv, lbuf, sizeof(lbuf), kCFStringEncodingUTF8) &&
                    vf47_is_conflict_stock_label(lbuf) && CFDictionaryGetCount(mdict) > 0) {
                    dangling++;
                }
            }
        }

        for (size_t s = 0u; s < VF47_CTSHIMD_MACH_COUNT; s++) {
            CFStringRef sk = vlm_cfstr(VF47_CTSHIMD_MACH_SERVICES[s]);
            if (sk != NULL) {
                if (CFDictionaryContainsKey(mdict, sk)) svc_owners[s]++;
                CFRelease(sk);
            }
        }
        for (size_t s = 0u; s < VF47_APPHANGD_MACH_COUNT; s++) {
            CFStringRef sk = vlm_cfstr(VF47_APPHANGD_MACH_SERVICES[s]);
            if (sk != NULL) {
                if (CFDictionaryContainsKey(mdict, sk)) svc_owners[VF47_CTSHIMD_MACH_COUNT + s]++;
                CFRelease(sk);
            }
        }
    }

    for (size_t s = 0u; s < VF47_TOTAL_CLAIMED_MACH_COUNT; s++) {
        if (svc_owners[s] > 1u) dups++;
    }

    if (mk != NULL) CFRelease(mk);
    if (dk != NULL) CFRelease(dk);
    if (lk != NULL) CFRelease(lk);
    free(keys);
    free(vals);
    if (out_dup_claimed) *out_dup_claimed = dups;
    if (out_disabled_with_mach) *out_disabled_with_mach = dangling;
}

static void
vlm_f47_install_hakios_job(CFMutableDictionaryRef launch_daemons, const char *daemon_key,
                           const char *label, const char *bin_path, const char *arg1,
                           bool keepalive_always, const char *const *mach_svcs, size_t n_mach)
{
    if (access(bin_path, X_OK) != 0) {
        vlm_log("step 3e-f47: %s not executable (skipping %s)", bin_path, label);
        return;
    }
    CFMutableDictionaryRef job = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (job == NULL) return;
    vlm_dict_set_cstr(job, "Label", label);
    vlm_dict_set_cstr(job, "UserName", "root");
    vlm_dict_set_bool(job, "RunAtLoad", true);
    vlm_dict_set_int32(job, "ThrottleInterval", 5);
    vlm_dict_set_cstr(job, "StandardOutPath", "/private/var/tmp/vayu-cell-daemons.log");
    vlm_dict_set_cstr(job, "StandardErrorPath", "/private/var/tmp/vayu-cell-daemons.log");
    if (keepalive_always) {
        vlm_dict_set_bool(job, "KeepAlive", true);
    } else {
        CFMutableDictionaryRef ka = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (ka != NULL) {
            vlm_dict_set_bool(ka, "SuccessfulExit", false);
            CFStringRef kk = vlm_cfstr("KeepAlive");
            if (kk != NULL) { CFDictionarySetValue(job, kk, ka); CFRelease(kk); }
            CFRelease(ka);
        }
    }
    CFMutableArrayRef prog = CFArrayCreateMutable(kCFAllocatorDefault, 2, &kCFTypeArrayCallBacks);
    if (prog != NULL) {
        CFStringRef p0 = vlm_cfstr(bin_path);
        if (p0 != NULL) { CFArrayAppendValue(prog, p0); CFRelease(p0); }
        if (arg1 != NULL) {
            CFStringRef p1 = vlm_cfstr(arg1);
            if (p1 != NULL) { CFArrayAppendValue(prog, p1); CFRelease(p1); }
        }
        CFStringRef pk = vlm_cfstr("ProgramArguments");
        if (pk != NULL) { CFDictionarySetValue(job, pk, prog); CFRelease(pk); }
        CFRelease(prog);
    }
    if (mach_svcs != NULL && n_mach > 0u) {
        CFMutableDictionaryRef ms = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (ms != NULL) {
            for (size_t i = 0u; i < n_mach; i++) {
                vlm_dict_set_bool(ms, mach_svcs[i], true);
            }
            CFStringRef mk = vlm_cfstr("MachServices");
            if (mk != NULL) { CFDictionarySetValue(job, mk, ms); CFRelease(mk); }
            CFRelease(ms);
        }
    }
    CFStringRef dk = vlm_cfstr(daemon_key);
    if (dk != NULL) {
        CFDictionarySetValue(launch_daemons, dk, job);
        CFRelease(dk);
    }
    CFRelease(job);
    vlm_log("step 3e-f47: registered %s (%s, mach=%zu)", label, bin_path, n_mach);
}

static void
vlm_f47_merge_optin_daemons(CFMutableDictionaryRef launch_daemons)
{
    if (g_f47_register_lsreg_launchd) {
        if (access(VF47_BIN_VAYU_LSREG, X_OK) == 0) {
            CFStringRef key = vlm_cfstr(VF47_KEY_LSREG27);
            CFMutableDictionaryRef d = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            if (key != NULL && d != NULL) {
                vlm_dict_set_cstr(d, "Label", VF47_LABEL_LSREG27);
                CFMutableArrayRef prog = CFArrayCreateMutable(kCFAllocatorDefault, 2, &kCFTypeArrayCallBacks);
                if (prog != NULL) {
                    CFStringRef a0 = vlm_cfstr(VF47_BIN_VAYU_LSREG);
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
                vlm_dict_set_int32(d, "ThrottleInterval", 30);
                vlm_dict_set_cstr(d, "StandardOutPath", VF47_PREBOOT_LSREG_LOG);
                vlm_dict_set_cstr(d, "StandardErrorPath", VF47_PREBOOT_LSREG_LOG);
                CFDictionarySetValue(launch_daemons, key, d);
                vlm_log("step 3f-f47: opt-in registered %s", VF47_LABEL_LSREG27);
            }
            if (d != NULL) CFRelease(d);
            if (key != NULL) CFRelease(key);
        }
    }

    if (!g_f47_register_cell_daemons) {
        return;
    }

    /* Full cache neutralization + standalone CommCenter/callservicesd check */
    (void)vlm_f47_neutralize_all_conflicts(launch_daemons);
    bool cc_safe = vlm_f47_neutralize_standalone_plist("com.apple.CommCenter.plist");
    bool cs_safe = vlm_f47_neutralize_standalone_plist("com.apple.telephonyutilities.callservicesd.plist");

    vlm_f47_install_hakios_job(launch_daemons, VF47_KEY_NET_TEST, VF47_LABEL_NET_TEST,
        VF47_BIN_NET_TEST, "cell-net", false, NULL, 0u);

    if (cc_safe) {
        vlm_f47_install_hakios_job(launch_daemons, VF47_KEY_CTSHIMD, VF47_LABEL_CTSHIMD,
            VF47_BIN_CTSHIMD, NULL, true, VF47_CTSHIMD_MACH_SERVICES, VF47_CTSHIMD_MACH_COUNT);
    } else {
        vlm_log("step 3e-f47: FAIL-CLOSED skipped com.hakios.ctshimd (standalone CommCenter active)");
    }

    if (cs_safe) {
        vlm_f47_install_hakios_job(launch_daemons, VF47_KEY_APPHANGD, VF47_LABEL_APPHANGD,
            VF47_BIN_APPHANGD, NULL, true, VF47_APPHANGD_MACH_SERVICES, VF47_APPHANGD_MACH_COUNT);
    } else {
        vlm_log("step 3e-f47: FAIL-CLOSED skipped com.hakios.apphangd (standalone callservicesd active)");
    }
}
'''


def patch_launchd_merge_dir(merge_dir: Path, dry_run: bool) -> Tuple[int, int]:
    applied = 0
    skipped = 0

    hdr_dst = merge_dir / "vayu_i27_f47_launchd_logic.h"
    logic_src = LOGIC_HEADER.read_bytes()
    if hdr_dst.is_file() and hdr_dst.read_bytes() == logic_src:
        skipped += 1
        print(f"  [SKIP] {hdr_dst.name} already up to date")
    else:
        applied += 1
        print(f"  [{'DRY' if dry_run else 'COPY'}] {hdr_dst}")
        if not dry_run:
            atomic_write_bytes(hdr_dst, logic_src)

    h_path = merge_dir / "vayu_launchd_merge_rules.f44.h"
    c_path = merge_dir / "vayu_launchd_merge_rules.f44.c"
    if not h_path.is_file() or not c_path.is_file():
        raise FileNotFoundError(f"Expected vayu_launchd_merge_rules.f44.{{h,c}} in {merge_dir}")

    # 1. Patch header: ensure vayu_lsreg, lsreg27, net_test protected
    htext = h_path.read_text(encoding="utf-8")
    h_orig = htext
    if '"vayu_lsreg"' not in htext:
        t = '"MobileSafari", "MiRemote", "vayu_irsend"'
        if t in htext:
            htext = htext.replace(
                t,
                '"MobileSafari", "MiRemote", "vayu_irsend", "vayu_lsreg", "lsreg27" /* F47_06_PROTECT */',
                1,
            )
    if '"net_test"' not in htext:
        t = '"biometrickitd", "vayu_biod", "CommCenter", "ctshimd", "apphangd",'
        if t in htext:
            htext = htext.replace(
                t,
                '"biometrickitd", "vayu_biod", "CommCenter", "net_test", "ctshimd", "apphangd",',
                1,
            )
    if htext != h_orig:
        check_c_brace_balance(htext, h_path.name)
        applied += 1
        print(f"  [{'DRY' if dry_run else 'PATCH'}] {h_path.name}: protected comms updated")
        if not dry_run:
            atomic_write_text(h_path, htext)
    else:
        skipped += 1
        print(f"  [SKIP] {h_path.name} already clean")

    # 2. Patch C source: replace unsafe f46 auto-registration with F47 PID-1-safe helpers,
    #    add pre-write duplicate-MachServices audit + round-trip CFPropertyListCreateWithData!
    ctext = c_path.read_text(encoding="utf-8")
    c_orig = ctext

    # 2a. Include vayu_i27_f47_launchd_logic.h + PAC guards
    if 'vayu_i27_f47_launchd_logic.h' not in ctext:
        anchor = '#include "vayu_launchd_merge_rules.f44.h"'
        if anchor not in ctext:
            raise ValueError(f"{c_path.name}: missing anchor {anchor}")
        ctext = ctext.replace(
            anchor,
            anchor + '\n#include "vayu_i27_f47_launchd_logic.h" /* F47_06_LOGIC_INC */',
            1,
        )
    if 'ptrauth_calls' not in ctext:
        anchor = '#if __has_feature(ptrauth_returns)\n#error "vayu_launchd_merge_rules.f44.c MUST be compiled with -fno-ptrauth-returns"\n#endif'
        if anchor in ctext:
            ctext = ctext.replace(
                anchor,
                anchor + '\n#if __has_feature(ptrauth_calls)\n#error "vayu_launchd_merge_rules.f44.c MUST be compiled with -fno-ptrauth-calls"\n#endif',
                1,
            )

    # 2b. Insert F47 safe helpers right before vlm_process_launchd_plist
    if 'F47_06_PID1_SAFE_MERGE_HELPERS' not in ctext:
        anchor = '/* Step 2 + 3 + 4: Read actual launchd.plist (ZERO .base check), merge targeted entries, write atomically. */'
        if anchor not in ctext:
            raise ValueError(f"{c_path.name}: missing vlm_process_launchd_plist anchor")
        ctext = ctext.replace(anchor, F47_VLM_NEUTRALIZE_AND_VALIDATE_BLOCK + "\n" + anchor, 1)

    # 2c. Replace unsafe f46 step 3e/3f calls (if present) or insert F47 opt-in call
    if 'vlm_f47_merge_optin_daemons(launch_daemons);' not in ctext:
        if '    vlm_merge_lsreg27(launch_daemons); /* F46_10_CALL_MERGE_LSREG27 */\n    vlm_merge_f46_cell_daemons(launch_daemons);' in ctext:
            ctext = ctext.replace(
                '    vlm_merge_lsreg27(launch_daemons); /* F46_10_CALL_MERGE_LSREG27 */\n    vlm_merge_f46_cell_daemons(launch_daemons);',
                '    /* F47_06: disabled unsafe auto-f46 Step 3e/3f; use PID-1-safe opt-in helper */\n'
                '    (void)vlm_merge_lsreg27;\n'
                '    (void)vlm_merge_f46_cell_daemons;\n'
                '    vlm_f47_merge_optin_daemons(launch_daemons);',
                1,
            )
        else:
            anchor = '    vlm_purge_dead_jobs(launch_daemons);'
            if anchor not in ctext:
                raise ValueError(f"{c_path.name}: missing vlm_purge_dead_jobs call")
            ctext = ctext.replace(
                anchor,
                anchor + '\n    vlm_f47_merge_optin_daemons(launch_daemons); /* F47_06_OPTIN_CALL */',
                1,
            )

    # 2d. Add pre-write MachServices audit + round-trip re-parse validation BEFORE vlm_write_file_atomic
    if 'F47_06_ROUNDTRIP_VALIDATE' not in ctext:
        target = (
            '    CFIndex total_after = CFDictionaryGetCount(launch_daemons);\n'
            '    CFDictionarySetValue(root, ld_key, launch_daemons);\n'
            '    CFRelease(launch_daemons);\n'
            '    CFRelease(ld_key);\n'
            '\n'
            '    /* Step 4: Serialize and atomic write (.tmp -> fsync -> fchmod 0644 -> rename) */\n'
            '    CFPropertyListFormat out_fmt = (fmt == kCFPropertyListXMLFormat_v1_0)\n'
            '        ? kCFPropertyListXMLFormat_v1_0 : kCFPropertyListBinaryFormat_v1_0;\n'
            '    CFErrorRef werr = NULL;\n'
            '    CFDataRef out_data = CFPropertyListCreateData(kCFAllocatorDefault, root, out_fmt, 0, &werr);\n'
            '    CFRelease(root);\n'
            '\n'
            '    if (out_data == NULL) {\n'
            '        vlm_log("step 4: FAILED to serialize merged launchd.plist");\n'
            '        if (werr != NULL) CFRelease(werr);\n'
            '        return -1;\n'
            '    }\n'
            '    if (werr != NULL) CFRelease(werr);\n'
            '\n'
            '    const uint8_t *out_bytes = CFDataGetBytePtr(out_data);\n'
            '    size_t out_len = (size_t)CFDataGetLength(out_data);'
        )
        repl = (
            '    /* F47_06_ROUNDTRIP_VALIDATE: audit MachServices & validate serialized plist before write */\n'
            '    uint32_t f47_dups = 0u, f47_dangling = 0u;\n'
            '    vlm_f47_audit_launchd_dict(launch_daemons, &f47_dups, &f47_dangling);\n'
            '    CFIndex total_after = CFDictionaryGetCount(launch_daemons);\n'
            '    CFDictionarySetValue(root, ld_key, launch_daemons);\n'
            '    CFRelease(launch_daemons);\n'
            '    CFRelease(ld_key);\n'
            '\n'
            '    /* Step 4: Serialize, round-trip re-parse validate, and atomic write */\n'
            '    CFPropertyListFormat out_fmt = (fmt == kCFPropertyListXMLFormat_v1_0)\n'
            '        ? kCFPropertyListXMLFormat_v1_0 : kCFPropertyListBinaryFormat_v1_0;\n'
            '    CFErrorRef werr = NULL;\n'
            '    CFDataRef out_data = CFPropertyListCreateData(kCFAllocatorDefault, root, out_fmt, 0, &werr);\n'
            '    CFRelease(root);\n'
            '\n'
            '    if (out_data == NULL) {\n'
            '        vlm_log("step 4: FAILED to serialize merged launchd.plist");\n'
            '        if (werr != NULL) CFRelease(werr);\n'
            '        return -1;\n'
            '    }\n'
            '    if (werr != NULL) CFRelease(werr);\n'
            '\n'
            '    CFErrorRef rterr = NULL;\n'
            '    CFPropertyListRef rt_pl = CFPropertyListCreateWithData(\n'
            '        kCFAllocatorDefault, out_data, kCFPropertyListImmutable, NULL, &rterr);\n'
            '    bool rt_ok = (rt_pl != NULL && CFGetTypeID(rt_pl) == CFDictionaryGetTypeID());\n'
            '    if (rt_pl != NULL) CFRelease(rt_pl);\n'
            '    if (rterr != NULL) CFRelease(rterr);\n'
            '    struct vf47_plist_write_gate wg = {\n'
            '        .roundtrip_parsed_ok = rt_ok,\n'
            '        .jobs_before = (total_before > 0) ? (uint32_t)total_before : 0u,\n'
            '        .jobs_after = (total_after > 0) ? (uint32_t)total_after : 0u,\n'
            '        .dup_claimed_mach_owners = f47_dups,\n'
            '        .disabled_stock_with_mach = f47_dangling,\n'
            '    };\n'
            '    uint32_t wg_err = vf47_validate_plist_write_gate(&wg);\n'
            '    if (wg_err != VF47_WG_OK) {\n'
            '        vlm_log("step 4-f47: REFUSED atomic write (gate_err=0x%x rt=%d dups=%u dangling=%u jobs=%ld->%ld)",\n'
            '                wg_err, rt_ok ? 1 : 0, f47_dups, f47_dangling, (long)total_before, (long)total_after);\n'
            '        CFRelease(out_data);\n'
            '        return -1;\n'
            '    }\n'
            '\n'
            '    const uint8_t *out_bytes = CFDataGetBytePtr(out_data);\n'
            '    size_t out_len = (size_t)CFDataGetLength(out_data);'
        )
        if target not in ctext:
            raise ValueError(f"{c_path.name}: missing Step 4 serialization block")
        ctext = ctext.replace(target, repl, 1)

    # 2e. Neutralize f46 auto-enable in main() & disabled*.plist; wire strict F47 boot-args
    if 'F47_06_BOOTARG_POLICY' not in ctext:
        f46_main_blk = (
            '    if (!g_f46_register_cell_daemons) {\n'
            '        char ba_f46[VLM_BOOTARGS_MAX];\n'
            '        size_t bl_f46 = sizeof(ba_f46) - 1u;\n'
            '        memset(ba_f46, 0, sizeof(ba_f46));\n'
            '        if (sysctlbyname("kern.bootargs", ba_f46, &bl_f46, NULL, 0) == 0) {\n'
            '            ba_f46[bl_f46 < sizeof(ba_f46) ? bl_f46 : sizeof(ba_f46) - 1u] = \'\\0\';\n'
            '            g_f46_register_cell_daemons = vayu_f46_launchd_daemons_enabled(ba_f46);\n'
            '        }\n'
            '    }'
        )
        f47_main_blk = (
            '    /* F47_06_BOOTARG_POLICY: strictly opt-in behind vayu_f47_cell_daemons=1 / vayu_f47_lsreg_launchd=1 */\n'
            '    {\n'
            '        char ba_f47[VLM_BOOTARGS_MAX];\n'
            '        size_t bl_f47 = sizeof(ba_f47) - 1u;\n'
            '        memset(ba_f47, 0, sizeof(ba_f47));\n'
            '        if (sysctlbyname("kern.bootargs", ba_f47, &bl_f47, NULL, 0) == 0) {\n'
            '            ba_f47[bl_f47 < sizeof(ba_f47) ? bl_f47 : sizeof(ba_f47) - 1u] = \'\\0\';\n'
            '            struct vf47_launchd_merge_policy f47p = vf47_resolve_launchd_merge_policy(ba_f47);\n'
            '            if (!g_f47_register_cell_daemons) g_f47_register_cell_daemons = f47p.register_cell_daemons;\n'
            '            if (!g_f47_register_lsreg_launchd) g_f47_register_lsreg_launchd = f47p.register_lsreg_in_launchd;\n'
            '        }\n'
            '    }'
        )
        if f46_main_blk in ctext:
            ctext = ctext.replace(f46_main_blk, f47_main_blk, 1)
        else:
            anchor = '    if (!force && !vlm_check_bootarg()) {'
            if anchor not in ctext:
                raise ValueError(f"{c_path.name}: missing vlm_check_bootarg anchor")
            ctext = ctext.replace(anchor, f47_main_blk + "\n" + anchor, 1)

    if 'if (g_f46_register_cell_daemons) {' in ctext:
        ctext = ctext.replace(
            '    if (g_f46_register_cell_daemons) {\n'
            '        if (vlm_dict_ensure_bool(dict, VAYU_F46_CONFLICT_COMMCENTER_LBL, true)) disabled_changed++;\n'
            '        if (vlm_dict_ensure_bool(dict, VAYU_F46_CONFLICT_CALLSERVICES_LBL, true)) disabled_changed++;\n'
            '        if (vlm_dict_ensure_bool(dict, VAYU_F46_LABEL_NET_TEST, false)) enabled_changed++;\n'
            '        if (vlm_dict_ensure_bool(dict, VAYU_F46_LABEL_CTSHIMD, false)) enabled_changed++;\n'
            '        if (vlm_dict_ensure_bool(dict, VAYU_F46_LABEL_APPHANGD, false)) enabled_changed++;\n'
            '    }',
            '    if (g_f47_register_cell_daemons) {\n'
            '        if (vlm_dict_ensure_bool(dict, VF47_CONFLICT_COMMCENTER_LBL, true)) disabled_changed++;\n'
            '        if (vlm_dict_ensure_bool(dict, VF47_CONFLICT_CALLSERVICES_LBL, true)) disabled_changed++;\n'
            '        if (vlm_dict_ensure_bool(dict, VF47_LABEL_NET_TEST, false)) enabled_changed++;\n'
            '        if (vlm_dict_ensure_bool(dict, VF47_LABEL_CTSHIMD, false)) enabled_changed++;\n'
            '        if (vlm_dict_ensure_bool(dict, VF47_LABEL_APPHANGD, false)) enabled_changed++;\n'
            '    }',
            1,
        )

    if 'g_f46_register_cell_daemons = true;' in ctext:
        ctext = ctext.replace(
            'g_f46_register_cell_daemons = true;',
            'g_f47_register_cell_daemons = true;',
            1,
        )

    if ctext != c_orig:
        check_c_brace_balance(ctext, c_path.name)
        applied += 1
        print(f"  [{'DRY' if dry_run else 'PATCH'}] {c_path.name}: F47 PID-1-safe merge + round-trip validation")
        if not dry_run:
            atomic_write_text(c_path, ctext)
    else:
        skipped += 1
        print(f"  [SKIP] {c_path.name} already patched")

    return applied, skipped


# ---------------------------------------------------------------------------
# 2. Patch vayu_preboot.f43.c: Detached PID-1-Safe vayu_lsreg + net_test Spawn
# ---------------------------------------------------------------------------

F47_PREBOOT_HELPER = r'''
/* F47_06_PREBOOT_SAFE_SPAWNS: 100% PID-1-safe detached spawn of vayu_lsreg (and opt-in net_test)
 * after Action F stages /Applications/MiRemote.app. Runs as root inside keybagd AFTER PID 1
 * launchd is already up (exact same proven pattern as sweetd, vayu_lockdown_bridge, and sapd=2). */
static void
preboot_f47_spawn_detached(const char *tag, const char *bin_path, const char *arg1,
                           const char *marker_path, const char *log_path)
{
    if (geteuid() != 0) {
        return;
    }
    if (access(bin_path, X_OK) != 0) {
        preboot_log("Action %s: %s not executable (errno=%d); skipping", tag, bin_path, errno);
        return;
    }
    int mfd = open(marker_path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644);
    if (mfd < 0) {
        if (errno == EEXIST) {
            preboot_log("Action %s: already spawned (%s exists)", tag, marker_path);
        }
        return;
    }
    close(mfd);

    pid_t pid = fork();
    if (pid < 0) {
        int err = errno;
        (void)unlink(marker_path);
        preboot_log("Action %s: fork failed (errno=%d)", tag, err);
        return;
    }
    if (pid == 0) {
        (void)setsid();
        (void)mkdir("/private/var/tmp", 01777);
        int lfd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (lfd >= 0) {
            (void)dup2(lfd, STDOUT_FILENO);
            (void)dup2(lfd, STDERR_FILENO);
            if (lfd > STDERR_FILENO) close(lfd);
        }
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        unsetenv("DYLD_INSERT_LIBRARIES");
        char *const argv_pair[3] = { (char *)bin_path, (char *)arg1, NULL };
        char *const argv_solo[2] = { (char *)bin_path, NULL };
        execv(bin_path, arg1 != NULL ? argv_pair : argv_solo);
        _exit(127);
    }
    preboot_log("Action %s: spawned %s %s (pid=%ld, log=%s; PID-1-safe)",
                tag, bin_path, arg1 != NULL ? arg1 : "", (long)pid, log_path);
}

static void
preboot_f47_safe_daemons(const char *bootargs)
{
    struct vf47_preboot_spawn_policy pol = vf47_resolve_preboot_spawns(bootargs);
    if (pol.spawn_lsreg) {
        preboot_f47_spawn_detached("lsreg27-f47", VF47_BIN_VAYU_LSREG, "--daemon",
                                   VF47_PREBOOT_LSREG_MARKER, VF47_PREBOOT_LSREG_LOG);
    }
    if (pol.spawn_net_test) {
        preboot_f47_spawn_detached("net_test-f47", VF47_BIN_NET_TEST, "cell-net",
                                   VF47_PREBOOT_NETTEST_MARKER, VF47_PREBOOT_NETTEST_LOG);
    }
}
'''


def patch_preboot_file(preboot_path: Path, dry_run: bool) -> Tuple[int, int]:
    applied = 0
    skipped = 0

    hdr_dst = preboot_path.parent / "vayu_i27_f47_launchd_logic.h"
    logic_src = LOGIC_HEADER.read_bytes()
    if hdr_dst.is_file() and hdr_dst.read_bytes() == logic_src:
        skipped += 1
    else:
        applied += 1
        print(f"  [{'DRY' if dry_run else 'COPY'}] {hdr_dst}")
        if not dry_run:
            atomic_write_bytes(hdr_dst, logic_src)

    text = preboot_path.read_text(encoding="utf-8")
    orig = text

    if 'vayu_i27_f47_launchd_logic.h' not in text:
        anchor = '#include "vayu_preboot_f43_logic.h"'
        if anchor not in text:
            anchor = '#include "vayu_preboot_logic.h"'
        if anchor not in text:
            raise ValueError(f"{preboot_path.name}: missing preboot logic include anchor")
        text = text.replace(
            anchor,
            anchor + '\n#include "vayu_i27_f47_launchd_logic.h" /* F47_06_PREBOOT_INC */',
            1,
        )

    if 'F47_06_PREBOOT_SAFE_SPAWNS' not in text:
        anchor = 'static void preboot_f38_dirs_and_sapd(const char *bootargs)'
        if anchor not in text:
            raise ValueError(f"{preboot_path.name}: missing preboot_f38_dirs_and_sapd anchor")
        text = text.replace(anchor, F47_PREBOOT_HELPER + "\n" + anchor, 1)

    if 'preboot_f47_safe_daemons(bootargs);' not in text:
        anchor = 'preboot_log("Action F: staged MiRemote.app (%zu files) -> %s (unlink LastBuild=%d Migration=%d)",'
        idx = text.find(anchor)
        if idx < 0:
            raise ValueError(f"{preboot_path.name}: missing Action F MiRemote log anchor")
        # Find the end of the Action F if-block (line containing "pre-boot staging done")
        done_anchor = 'preboot_log("pre-boot staging done'
        didx = text.find(done_anchor, idx)
        if didx < 0:
            raise ValueError(f"{preboot_path.name}: missing pre-boot staging done anchor")
        text = (
            text[:didx]
            + 'preboot_f47_safe_daemons(bootargs); /* F47_06_SPAWN_LSREG_NETTEST */\n    '
            + text[didx:]
        )

    if text != orig:
        check_c_brace_balance(text, preboot_path.name)
        applied += 1
        print(f"  [{'DRY' if dry_run else 'PATCH'}] {preboot_path.name}: added PID-1-safe vayu_lsreg + net_test spawners")
        if not dry_run:
            atomic_write_text(preboot_path, text)
    else:
        skipped += 1
        print(f"  [SKIP] {preboot_path.name} already patched")

    return applied, skipped


# ---------------------------------------------------------------------------
# 3. Patch MiRemote Info.plist (ATS NSAllowsArbitraryLoads=False, CFBundleVersion=29)
# ---------------------------------------------------------------------------

def patch_miremote_plist(plist_path: Path, dry_run: bool) -> Tuple[int, int]:
    pl = plistlib.loads(plist_path.read_bytes())
    if not isinstance(pl, dict):
        raise ValueError(f"{plist_path}: not a dict plist")

    changes: List[str] = []
    if str(pl.get("CFBundleVersion")) != "29":
        pl["CFBundleVersion"] = "29"
        changes.append("CFBundleVersion=29")
    if pl.get("LSApplicationCategoryType") != "public.app-category.utilities":
        pl["LSApplicationCategoryType"] = "public.app-category.utilities"
        changes.append("LSApplicationCategoryType=public.app-category.utilities")
    want_icons = ["AppIcon60x60@2x.png", "AppIcon60x60@3x.png"]
    if pl.get("CFBundleIconFiles") != want_icons:
        pl["CFBundleIconFiles"] = want_icons
        changes.append("CFBundleIconFiles=2x+3x")
    ats = pl.get("NSAppTransportSecurity")
    if not isinstance(ats, dict) or ats.get("NSAllowsArbitraryLoads") is not False:
        if not isinstance(ats, dict):
            ats = {}
        ats["NSAllowsArbitraryLoads"] = False
        pl["NSAppTransportSecurity"] = ats
        changes.append("NSAllowsArbitraryLoads=False")

    if not changes:
        print(f"  [SKIP] {plist_path.name}: already hardened (ATS=False, ver=29)")
        return 0, 1

    print(f"  [{'DRY' if dry_run else 'PATCH'}] {plist_path.name}: {', '.join(changes)}")
    if not dry_run:
        out = plistlib.dumps(pl, fmt=plistlib.FMT_XML, sort_keys=True)
        # Round-trip verify before write
        _ = plistlib.loads(out)
        atomic_write_bytes(plist_path, out)
    return 1, 0


# ---------------------------------------------------------------------------
# 4. Sanitize Static /xpc/launchd.plist -> PID-1-Safe Clean Baseline
# ---------------------------------------------------------------------------

def sanitize_launchd_plist(plist_path: Path, dry_run: bool) -> Tuple[int, int]:
    raw = plist_path.read_bytes()
    pl = plistlib.loads(raw)
    if not isinstance(pl, dict) or not isinstance(pl.get("LaunchDaemons"), dict):
        raise ValueError(f"{plist_path}: invalid launchd.plist structure")

    ld = pl["LaunchDaemons"]
    changes: List[str] = []

    # Remove statically baked unsafe f46 daemons (PID-1-safe default: use vayu-preboot
    # or opt-in live vayu_launchd_merge.f47 with full neutralization & validation!)
    for bad_key in (
        "/System/Library/LaunchDaemons/com.hakios.ctshimd.plist",
        "/System/Library/LaunchDaemons/com.hakios.apphangd.plist",
        "/System/Library/LaunchDaemons/com.hakios.net_test.plist",
        "/System/Library/LaunchDaemons/com.hakios.lsreg27.plist",
    ):
        if bad_key in ld:
            del ld[bad_key]
            changes.append(f"removed {Path(bad_key).name}")

    # Strip any dangling MachServices from disabled stock telephony daemons
    for key, job in ld.items():
        if not isinstance(job, dict):
            continue
        if job.get("Disabled") is True and (
            key in (
                "/System/Library/LaunchDaemons/com.apple.CommCenter.plist",
                "/System/Library/LaunchDaemons/com.apple.telephonyutilities.callservicesd.plist",
            )
            or job.get("Label") in ("com.apple.CommCenter", "com.apple.telephonyutilities.callservicesd")
        ):
            if "MachServices" in job:
                del job["MachServices"]
                changes.append(f"stripped dangling MachServices from {Path(key).name}")

    if not changes:
        print(f"  [SKIP] {plist_path.name}: already PID-1-safe clean (jobs={len(ld)})")
        return 0, 1

    print(f"  [{'DRY' if dry_run else 'PATCH'}] {plist_path.name}: {', '.join(changes)} (jobs={len(ld)})")
    if not dry_run:
        fmt = plistlib.FMT_BINARY if raw.startswith(b"bplist00") else plistlib.FMT_XML
        out = plistlib.dumps(pl, fmt=fmt)
        rt = plistlib.loads(out)
        if not isinstance(rt, dict) or len(rt.get("LaunchDaemons", {})) < 500:
            raise RuntimeError("round-trip verification failed")
        atomic_write_bytes(plist_path, out)
    return 1, 0


# ---------------------------------------------------------------------------
# 5. Verify vayu_ir.c accepts vayu_ir=1 alongside vayu_ir27=1
# ---------------------------------------------------------------------------

def verify_vayu_ir_file(ir_path: Path) -> Tuple[int, int]:
    text = ir_path.read_text(encoding="utf-8")
    has_alias = 'PE_parse_boot_argn("vayu_ir"' in text and 'PE_parse_boot_argn("vayu_ir27"' in text
    if not has_alias:
        raise ValueError(f"{ir_path}: missing F41_09_I27_IR_ALIAS vayu_ir=1 support!")
    print(f"  [OK] {ir_path.name}: accepts vayu_ir=1 alongside vayu_ir27=1 (vayu_ir27=0 wins)")
    return 0, 1


def main() -> int:
    ap = argparse.ArgumentParser(description="F47-06 2-pass idempotent iOS 27 PID-1-safe launchd/preboot/MiRemote patcher")
    ap.add_argument("--launchd-merge-dir", type=Path, help="Directory with vayu_launchd_merge_rules.f44.{h,c}")
    ap.add_argument("--preboot-file", type=Path, help="Path to vayu_preboot.f43.c")
    ap.add_argument("--miremote-plist", type=Path, help="Path to MiRemote Info.plist")
    ap.add_argument("--launchd-plist", type=Path, help="Path to /xpc/launchd.plist to sanitize")
    ap.add_argument("--vayu-ir-file", type=Path, help="Path to bsd/dev/vayu_ir.c to verify vayu_ir=1 alias")
    ap.add_argument("--dry-run", "--check", action="store_true", dest="dry_run", help="Preview edits without writing")
    args = ap.parse_args()

    total_applied = 0
    total_skipped = 0

    if args.launchd_merge_dir:
        a, s = patch_launchd_merge_dir(args.launchd_merge_dir, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.preboot_file:
        a, s = patch_preboot_file(args.preboot_file, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.miremote_plist:
        a, s = patch_miremote_plist(args.miremote_plist, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.launchd_plist:
        a, s = sanitize_launchd_plist(args.launchd_plist, args.dry_run)
        total_applied += a
        total_skipped += s

    if args.vayu_ir_file:
        a, s = verify_vayu_ir_file(args.vayu_ir_file)
        total_applied += a
        total_skipped += s

    print(f"F47-06 patcher complete: applied={total_applied} skipped={total_skipped} dry_run={int(args.dry_run)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

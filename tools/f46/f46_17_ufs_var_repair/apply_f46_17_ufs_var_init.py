#!/usr/bin/env python3
"""
apply_f46_17_ufs_var_init.py -- Brace-checked, 2-pass idempotent opt-in patcher for F46-17:
Hardens iOS 16.5 (`i16-f12`) `/dev/ufs_var` persistence against future Catalog B-tree corruption
and silent RAMFS fallback.

Strictly opt-in behind boot-args (all default 0 = exact legacy behavior):
  - `vayu_var_fsck_r=1` (default 0):
      In `ul/userland/src/var_hfs.h`: uses `vayu_f46_fsck_decide()` state machine so if
      `fsck_hfs -fy /dev/rufs_var` fails with exit 8 (e.g. `Invalid record count (4, 368)`),
      runs ONE bounded Catalog B-tree rebuild (`fsck_hfs -f -r -y /dev/rufs_var`) followed by
      read-only verification (`fsck_hfs -fn /dev/rufs_var`) before mounting RW.
  - `vayu_hfs_clean_unmount=1` (existing boot-arg, default 0):
      1. In `ul/userland/src/init.c`: wires up the already-defined `var_hfs_clean_keep()` (after
         `var_hfs_keep()`) and `var_hfs_clean_shutdown()` (before `reboot(RB_HALT)`), which were
         previously dead code in `var_hfs.h` and never called!
      2. Optional `--kernel-tree` (`bsd/dev/hakios.ufs.c` + `bsd/dev/vayu_usbnet_ecm.c`):
         Adds `kern.hakios.var_unmount` + `kern.hakios.var_unmount_error` sysctl handshake and
         `hakios_var_unmount_on_return()` (bounded 5 s wait) so `5141` `recovery`/`reboot`/`android`
         cleanly unmounts `/private/var` before `sync_internal()` + `loader_live_stop_set()`.
  - Loud RAMFS-fallback warning + `/private/var/.hakios-var-ramfs-fallback` marker file whenever
    `var_hfs=1` fails to mount and falls back to ephemeral RAMFS.

Usage:
  # Read-only anchor verification against live tree (ZERO writes):
  python3 apply_f46_17_ufs_var_init.py --ul-dir /path/to/i16-f12/ul/userland/src \\
      [--kernel-tree /path/to/i16-f12/tree] --check

  # Apply to a staging/build copy (2-pass idempotent):
  python3 apply_f46_17_ufs_var_init.py --ul-dir /path/to/copy/ul/userland/src \\
      [--kernel-tree /path/to/copy/tree]
"""

from __future__ import annotations

import argparse
import pathlib
import shutil
import sys
from typing import Tuple

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
HEADER_NAME = "vayu_ufs_var_f46_logic.h"
MARKER_UL = "/* F46_17_UFS_VAR_HARDENING */"
MARKER_KERN = "/* F46_17_UFS_VAR_UNMOUNT_HANDSHAKE */"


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
    bdepth = 0
    pdepth = 0
    for idx, ch in enumerate(stripped):
        if ch == "{":
            bdepth += 1
        elif ch == "}":
            bdepth -= 1
            if bdepth < 0:
                raise RuntimeError(f"{label}: negative brace depth at stripped offset {idx}")
        elif ch == "(":
            pdepth += 1
        elif ch == ")":
            pdepth -= 1
            if pdepth < 0:
                raise RuntimeError(f"{label}: negative paren depth at stripped offset {idx}")
    if bdepth != 0 or pdepth != 0:
        raise RuntimeError(f"{label}: unbalanced delimiters (braces={bdepth}, parens={pdepth})")


def replace_exact_once(src: str, target: str, replacement: str, label: str) -> str:
    cnt = src.count(target)
    if cnt != 1:
        raise RuntimeError(f"{label}: anchor expected exactly 1 match, found {cnt}")
    return src.replace(target, replacement, 1)


# ---- Patch 1: ul/userland/src/var_hfs.h ----------------------------------------------------

VAR_HFS_INC_ANCHOR = '#include "hfsx_volume.h"'
VAR_HFS_INC_REPLACE = (
    '#include "hfsx_volume.h"\n'
    f'{MARKER_UL}\n'
    '#include "vayu_ufs_var_f46_logic.h"\n'
    '#define VAR_RAMFS_MARKER        "/private/var/.hakios-var-ramfs-fallback"'
)

VAR_HFS_FSCK_ANCHOR = """\tprintf("  %s: fsck_hfs -fy %s (%s)\\n", why, raw, asked ? "var_fsck=1" : "vayu_hfs_clean_unmount=1");
\t{
\t\tchar *argv[] = { (char *)VAR_FSCK, (char *)"-fy", raw, NULL };

\t\tstatus = var_hfs_run(argv);
\t}
\tprintf("  fsck_hfs: %s (%d)\\n", status == 0 ? "the volume is whole, or mended" : "it could not mend it", status);
\treturn status;"""

VAR_HFS_FSCK_REPLACE = """\tprintf("  %s: fsck_hfs -fy %s (%s)\\n", why, raw, asked ? "var_fsck=1" : "vayu_hfs_clean_unmount=1");
\t{
\t\tchar *argv[] = { (char *)VAR_FSCK, (char *)"-fy", raw, NULL };

\t\tstatus = var_hfs_run(argv);
\t}
\tprintf("  fsck_hfs: %s (%d)\\n", status == 0 ? "the volume is whole, or mended" : "it could not mend it", status);
\t{
\t\t/* F46_17_UFS_VAR_HARDENING: opt-in vayu_var_fsck_r=1 (default 0) bounded Catalog B-tree rebuild */
\t\tstatic uint32_t f46_rebuilds_done = 0U;
\t\tconst char *fsck_r_arg = boot_arg("vayu_var_fsck_r");
\t\tbool fsck_r_on = (fsck_r_arg != NULL && strcmp(fsck_r_arg, "1") == 0);
\t\tvayu_f46_fsck_action_t act = vayu_f46_fsck_decide(fsck_r_on, VAYU_FSCK_STAGE_FY, status, f46_rebuilds_done);

\t\tif (act == VAYU_FSCK_ACT_RUN_REBUILD) {
\t\t\tchar *r_argv[] = { (char *)VAR_FSCK, (char *)"-f", (char *)"-r", (char *)"-y", raw, NULL };
\t\t\tint r_status;

\t\t\tf46_rebuilds_done++;
\t\t\tprintf("  vayu_var_fsck_r=1: fsck_hfs -fy returned %d; attempting bounded Catalog B-tree rebuild (-f -r -y %s)\\n",
\t\t\t    status, raw);
\t\t\tr_status = var_hfs_run(r_argv);
\t\t\tprintf("  vayu_var_fsck_r=1: rebuild exited %d\\n", r_status);
\t\t\tact = vayu_f46_fsck_decide(fsck_r_on, VAYU_FSCK_STAGE_REBUILD, r_status, f46_rebuilds_done);
\t\t\tif (act == VAYU_FSCK_ACT_RUN_VERIFY_N) {
\t\t\t\tchar *v_argv[] = { (char *)VAR_FSCK, (char *)"-fn", raw, NULL };
\t\t\t\tint v_status = var_hfs_run(v_argv);

\t\t\t\tprintf("  vayu_var_fsck_r=1: post-rebuild verify (-fn %s) exited %d\\n", raw, v_status);
\t\t\t\tact = vayu_f46_fsck_decide(fsck_r_on, VAYU_FSCK_STAGE_VERIFY_N, v_status, f46_rebuilds_done);
\t\t\t\tstatus = (act == VAYU_FSCK_ACT_MOUNT_RW) ? 0 : (v_status != 0 ? v_status : 8);
\t\t\t} else {
\t\t\t\tstatus = r_status != 0 ? r_status : 8;
\t\t\t}
\t\t}
\t}
\treturn status;"""

VAR_HFS_FALLBACK_ANCHOR = """\t\t\tprintf("  HFS Plus on %s: %s: a memory filesystem instead, for this boot only%s\\n", dev, strerror(error),
\t\t\t    store != NULL && strcmp(store, "1") == 0 ? " (var_store's newest save read into it, and never saved)" : "");
\t\t\treturn var_volume;"""

VAR_HFS_FALLBACK_REPLACE = """\t\t\tprintf("  HFS Plus on %s: %s: a memory filesystem instead, for this boot only%s\\n", dev, strerror(error),
\t\t\t    store != NULL && strcmp(store, "1") == 0 ? " (var_store's newest save read into it, and never saved)" : "");
\t\t\tprintf("  [WARN][F46-17] /private/var FELL BACK TO EPHEMERAL RAMFS -- WRITES WILL NOT PERSIST ACROSS REBOOTS!\\n");
\t\t\treturn var_volume;"""


def patch_var_hfs(src: str, check_only: bool) -> Tuple[str, str]:
    if MARKER_UL in src:
        verify_braces_balanced(src, "var_hfs.h (already patched)")
        return src, "already_patched"
    out = replace_exact_once(src, VAR_HFS_INC_ANCHOR, VAR_HFS_INC_REPLACE, "var_hfs.h include")
    out = replace_exact_once(out, VAR_HFS_FSCK_ANCHOR, VAR_HFS_FSCK_REPLACE, "var_hfs.h fsck")
    out = replace_exact_once(out, VAR_HFS_FALLBACK_ANCHOR, VAR_HFS_FALLBACK_REPLACE, "var_hfs.h fallback")
    verify_braces_balanced(out, "var_hfs.h")
    return (src if check_only else out), ("check_ok" if check_only else "patched")


# ---- Patch 2: ul/userland/src/init.c -------------------------------------------------------

INIT_KEEP_ANCHOR = "\tvar_hfs_keep();"
INIT_KEEP_REPLACE = (
    "\tvar_hfs_keep();\n"
    f"\t{MARKER_UL}\n"
    "\tvar_hfs_clean_keep();\n"
    "\tif (var_hfs_failed) {\n"
    "\t\tvar_write_line(VAR_RAMFS_MARKER, \"ephemeral-ramfs-fallback\", -1);\n"
    "\t}"
)

INIT_HALT_ANCHOR = '\tprintf("\\n=== init: done ===\\n");\n\treboot(RB_HALT);'
INIT_HALT_REPLACE = (
    "\tvar_hfs_clean_shutdown();\n"
    '\tprintf("\\n=== init: done ===\\n");\n'
    "\treboot(RB_HALT);"
)


def patch_init_c(src: str, check_only: bool) -> Tuple[str, str]:
    if MARKER_UL in src:
        verify_braces_balanced(src, "init.c (already patched)")
        return src, "already_patched"
    out = replace_exact_once(src, INIT_KEEP_ANCHOR, INIT_KEEP_REPLACE, "init.c var_hfs_keep")
    out = replace_exact_once(out, INIT_HALT_ANCHOR, INIT_HALT_REPLACE, "init.c RB_HALT")
    verify_braces_balanced(out, "init.c")
    return (src if check_only else out), ("check_ok" if check_only else "patched")


# ---- Patch 3 (Optional --kernel-tree): bsd/dev/hakios.ufs.c & vayu_usbnet_ecm.c -----------

UFS_SYSCTL_ANCHOR = """SYSCTL_PROC(_kern_hakios, OID_AUTO, var_save, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
    ufs_sysctl_var_save, "I", "the data volume's saver: 1 registers, 2 is the kernel asking, 3 is done");"""

UFS_SYSCTL_REPLACE = """SYSCTL_PROC(_kern_hakios, OID_AUTO, var_save, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
    ufs_sysctl_var_save, "I", "the data volume's saver: 1 registers, 2 is the kernel asking, 3 is done");

/* F46_17_UFS_VAR_UNMOUNT_HANDSHAKE */
#include <sys/vayu_ufs_var_f46_logic.h>
static volatile int ufs_var_unmount_state = VAYU_VAR_UNMOUNT_NONE;
static volatile int ufs_var_unmount_err = 0;

static int
ufs_sysctl_var_unmount(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
\tint value = ufs_var_unmount_state, error;

\terror = sysctl_io_number(req, value, sizeof(value), &value, NULL);
\tif (error != 0 || req->newptr == 0) {
\t\treturn error;
\t}
\tif (!vayu_f46_unmount_transition_valid(ufs_var_unmount_state, value)) {
\t\treturn EINVAL;
\t}
\tufs_var_unmount_state = value;
\treturn 0;
}

static int
ufs_sysctl_var_unmount_error(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
\tint value = ufs_var_unmount_err, error;

\terror = sysctl_io_number(req, value, sizeof(value), &value, NULL);
\tif (error != 0 || req->newptr == 0) {
\t\treturn error;
\t}
\tufs_var_unmount_err = value;
\treturn 0;
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, var_unmount, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
    ufs_sysctl_var_unmount, "I", "clean /private/var unmount handshake: 1 reg, 2 ask, 3 done, 4 failed");
SYSCTL_PROC(_kern_hakios, OID_AUTO, var_unmount_error, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
    ufs_sysctl_var_unmount_error, "I", "errno from var_hfs_clean_keep() when var_unmount == 4");

void hakios_var_unmount_on_return(void);

void
hakios_var_unmount_on_return(void)
{
\tuint32_t clean_on = 0;
\tuint32_t waited = 0;

\tif (!PE_parse_boot_argn("vayu_hfs_clean_unmount", &clean_on, sizeof(clean_on)) || clean_on != 1) {
\t\treturn;
\t}
\tif (!ufs_var_on || ufs_var_unmount_state != VAYU_VAR_UNMOUNT_REGISTERED) {
\t\treturn;
\t}
\tprintf("ufs: /dev/ufs_var: vayu_hfs_clean_unmount=1: asking userland cleaner to unmount /private/var\\n");
\tufs_var_unmount_state = VAYU_VAR_UNMOUNT_ASKED;
\twhile (ufs_var_unmount_state == VAYU_VAR_UNMOUNT_ASKED && waited < VAYU_VAR_UNMOUNT_WAIT_MS) {
\t\tIOSleep(50);
\t\twaited += 50;
\t}
\tif (ufs_var_unmount_state == VAYU_VAR_UNMOUNT_DONE) {
\t\tprintf("ufs: /dev/ufs_var: unmounted cleanly in %u ms\\n", waited);
\t} else if (ufs_var_unmount_state == VAYU_VAR_UNMOUNT_FAILED) {
\t\tprintf("ufs: /dev/ufs_var: cleaner unmount failed (errno %d) after %u ms\\n", ufs_var_unmount_err, waited);
\t} else {
\t\tprintf("ufs: /dev/ufs_var: cleaner timed out after %u ms; falling back to sync_internal()\\n", waited);
\t}
}"""

UFS_RETURN_ANCHOR = """\tif (ufs_var_on && ufs_var_writes != 0) {
\t\tprintf("ufs: /dev/ufs_var: the run is ending: what its filesystem has in memory is written out\\n");
\t\tsync_internal();
\t\thakios_ufs_report("after the last sync of /dev/ufs_var");
\t}"""

UFS_RETURN_REPLACE = """\tif (ufs_var_on && ufs_var_writes != 0) {
\t\thakios_var_unmount_on_return();
\t\tprintf("ufs: /dev/ufs_var: the run is ending: what its filesystem has in memory is written out\\n");
\t\tsync_internal();
\t\thakios_ufs_report("after the last sync of /dev/ufs_var");
\t}"""

ECM_STOP_ANCHOR = """\t\tif (end) {
\t\t\t(void)sync_internal();
\t\t\tIOSleep(1000);          /* (the reply on its way out, the flash's last writes done) */
\t\t\tloader_live_stop_set();
\t\t}"""

ECM_STOP_REPLACE = """\t\tif (end) {
\t\t\t/* F46_17_UFS_VAR_UNMOUNT_HANDSHAKE */
\t\t\textern void hakios_var_unmount_on_return(void);
\t\t\thakios_var_unmount_on_return();
\t\t\t(void)sync_internal();
\t\t\tIOSleep(1000);          /* (the reply on its way out, the flash's last writes done) */
\t\t\tloader_live_stop_set();
\t\t}"""


def patch_hakios_ufs_c(src: str, check_only: bool) -> Tuple[str, str]:
    if MARKER_KERN in src:
        verify_braces_balanced(src, "hakios.ufs.c (already patched)")
        return src, "already_patched"
    out = replace_exact_once(src, UFS_SYSCTL_ANCHOR, UFS_SYSCTL_REPLACE, "hakios.ufs.c sysctl")
    out = replace_exact_once(out, UFS_RETURN_ANCHOR, UFS_RETURN_REPLACE, "hakios.ufs.c return")
    verify_braces_balanced(out, "hakios.ufs.c")
    return (src if check_only else out), ("check_ok" if check_only else "patched")


def patch_vayu_usbnet_ecm_c(src: str, check_only: bool) -> Tuple[str, str]:
    if MARKER_KERN in src:
        verify_braces_balanced(src, "vayu_usbnet_ecm.c (already patched)")
        return src, "already_patched"
    out = replace_exact_once(src, ECM_STOP_ANCHOR, ECM_STOP_REPLACE, "vayu_usbnet_ecm.c stop")
    verify_braces_balanced(out, "vayu_usbnet_ecm.c")
    return (src if check_only else out), ("check_ok" if check_only else "patched")


def main() -> int:
    ap = argparse.ArgumentParser(description="F46-17 opt-in /dev/ufs_var init.c & kernel hardening patcher")
    ap.add_argument("--ul-dir", type=pathlib.Path, required=True, help="Path to i16-f12/ul/userland/src")
    ap.add_argument("--kernel-tree", type=pathlib.Path, help="Optional path to i16-f12/tree for kernel clean-unmount handshake")
    ap.add_argument("--check", action="store_true", help="Read-only anchor & balance verification (ZERO writes)")
    args = ap.parse_args()

    src_hdr = SCRIPT_DIR / HEADER_NAME
    if not src_hdr.is_file():
        raise FileNotFoundError(f"Missing logic header: {src_hdr}")

    var_hfs_path = args.ul_dir / "var_hfs.h"
    init_c_path = args.ul_dir / "init.c"
    for p in (var_hfs_path, init_c_path):
        if not p.is_file():
            raise FileNotFoundError(f"Expected file not found: {p}")

    var_hfs_new, st_vh = patch_var_hfs(var_hfs_path.read_text(), args.check)
    init_c_new, st_ic = patch_init_c(init_c_path.read_text(), args.check)

    if not args.check:
        shutil.copy2(src_hdr, args.ul_dir / HEADER_NAME)
        if st_vh == "patched":
            var_hfs_path.write_text(var_hfs_new)
        if st_ic == "patched":
            init_c_path.write_text(init_c_new)
    print(f"[UL] var_hfs.h: {st_vh}, init.c: {st_ic}, header: {HEADER_NAME}")

    if args.kernel_tree:
        ufs_c = args.kernel_tree / "bsd/dev/hakios.ufs.c"
        ecm_c = args.kernel_tree / "bsd/dev/vayu_usbnet_ecm.c"
        for p in (ufs_c, ecm_c):
            if not p.is_file():
                raise FileNotFoundError(f"Expected kernel file not found: {p}")
        ufs_new, st_u = patch_hakios_ufs_c(ufs_c.read_text(), args.check)
        ecm_new, st_e = patch_vayu_usbnet_ecm_c(ecm_c.read_text(), args.check)
        if not args.check:
            shutil.copy2(src_hdr, args.kernel_tree / "bsd/sys" / HEADER_NAME)
            if st_u == "patched":
                ufs_c.write_text(ufs_new)
            if st_e == "patched":
                ecm_c.write_text(ecm_new)
        print(f"[KERN] hakios.ufs.c: {st_u}, vayu_usbnet_ecm.c: {st_e}, header: bsd/sys/{HEADER_NAME}")

    print("F46-17 patcher OK" + (" (READ-ONLY --check)" if args.check else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())

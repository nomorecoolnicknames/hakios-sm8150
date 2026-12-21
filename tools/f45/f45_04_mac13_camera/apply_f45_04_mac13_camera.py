#!/usr/bin/env python3
"""
apply_f45_04_mac13_camera.py -- Brace-checked, 2-pass idempotent patcher for Round F45-04:
  1. Userland `f10-mac/ul/userland/src/macos_root.h` (+ `src/vayu_mac13_cmio_init_f45_logic.h`):
     - Adds opt-in `macos_cmio_dal_plugin()` called from `macos_root()` right after
       `macos_safari_jobs()`, strictly gated by `vayu_f45_cmio_dal_mount_enabled()`
       (`vayu_mac_cmio=1`, or `vayu_mac_f38=1` without `vayu_mac_cmio=0`; default 0 = zero mounts).
     - When enabled:
       (a) Ensures `/Library/CoreMediaIO/Plug-Ins/DAL` exists on `MACOS_DATA` and union-mounts
           `bindfs` (`MNT_RDONLY | MNT_UNION`) from `cmio-dal/` (holding `HakiosCamera.plugin`)
           so macOS 13.4 apps (`Photo Booth`, `FaceTime`, `QuickTime`, `macos_cam_check`) see
           `/Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin` as real in-path vnodes
           (App Sandbox safe, zero symlink escape; falls back to symlink only if legacy
           `/redwood/share/HakiosCamera.plugin` is staged without `cmio-dal/`).
       (b) When `macos_cam_enable` is off, also union-mounts `cmio-assist/LaunchDaemons`
           (`com.apple.cmio.registerassistantservice.plist`) onto `MACOS_DATA/Library/LaunchDaemons`
           so CoreMediaIO initializes cleanly without `connection invalid` and without starting
           `vayucamd`.
  2. Optional packer target (`pack_mac13_f44.py`):
     - Stages `HakiosCamera.plugin` into `redwood/share/cmio-dal/HakiosCamera.plugin/` (for
       native `bindfs` union mount) in addition to `redwood/share/HakiosCamera.plugin/`, and
       stages `com.apple.cmio.registerassistantservice.plist` into
       `redwood/share/macos-jobs/cmio-assist/LaunchDaemons/`.

Usage:
  python3 apply_f45_04_mac13_camera.py --userland-tree /path/to/f10-mac/ul/userland [--check]
  python3 apply_f45_04_mac13_camera.py --macos-root-file /path/to/macos_root.h [--check]
  python3 apply_f45_04_mac13_camera.py --pack-script /path/to/pack_mac13_f44.py [--check]
"""

import argparse
import pathlib
import shutil
import sys

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
C_MARKER = "/* F45_04_MAC13_CMIO_DAL */"
PY_MARKER = "# F45_04_MAC13_CMIO_DAL"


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


def verify_brace_delta(before: str, after: str, label: str) -> None:
    b = strip_c_comments_and_strings(before)
    a = strip_c_comments_and_strings(after)
    for op, cl in [("{", "}"), ("(", ")")]:
        db = b.count(op) - b.count(cl)
        da = a.count(op) - a.count(cl)
        if db != da:
            raise RuntimeError(
                f"[BRACE CHECK FAILED] {label}: delta({op}/{cl}) changed from {db} to {da}"
            )


def replace_once(src: str, target: str, replacement: str, label: str) -> str:
    cnt = src.count(target)
    if cnt != 1:
        raise RuntimeError(f"[ANCHOR ERROR] {label}: expected 1 match, found {cnt}")
    return src.replace(target, replacement, 1)


# ============================================================================
# 1. Patch f10-mac/ul/userland/src/macos_root.h
# ============================================================================

MACOS_ROOT_DEF_TARGET = """/* returns 1 when the system volume is the root (and launchd is to be started), else 0 */
static int
macos_root(const char *root_arg)"""

MACOS_ROOT_DEF_REPL = """/* F45_04_MAC13_CMIO_DAL */
#include "vayu_mac13_cmio_init_f45_logic.h"

static void
macos_cmio_mkdir_p(const char *path)
{
\tchar tmp[256];
\tsize_t len = strlen(path);
\tif (len == 0 || len >= sizeof(tmp)) {
\t\treturn;
\t}
\tmemcpy(tmp, path, len + 1);
\tfor (char *p = tmp + 1; *p != '\\0'; p++) {
\t\tif (*p == '/') {
\t\t\t*p = '\\0';
\t\t\t(void)mkdir(tmp, 0755);
\t\t\t*p = '/';
\t\t}
\t}
\t(void)mkdir(tmp, 0755);
}

/*
 * Opt-in HakiosCamera.plugin CoreMediaIO DAL overlay (vayu_mac_cmio=1, default 0):
 *   1. Union-mounts `cmio-dal/` (holding HakiosCamera.plugin) onto
 *      `/System/Volumes/Data/Library/CoreMediaIO/Plug-Ins/DAL` via `bindfs` (`MNT_RDONLY|MNT_UNION`),
 *      exposing native vnodes under `/Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin` so
 *      CoreMediaIO and sandboxed apps discover it cleanly (falls back to symlink only if legacy
 *      `/redwood/share/HakiosCamera.plugin` is staged without `cmio-dal/`).
 *   2. When `macos_cam_enable` is off, also union-mounts `cmio-assist/LaunchDaemons`
 *      (`com.apple.cmio.registerassistantservice.plist`) onto `MACOS_DATA/Library/LaunchDaemons`
 *      so CoreMediaIO connects to registerassistantservice without starting `vayucamd`.
 */
static void
macos_cmio_dal_plugin(void)
{
\tchar bootargs[4096], src[256], probe[320];
\tsize_t blen = sizeof(bootargs) - 1;
\tstruct stat st;

\tmemset(bootargs, 0, sizeof(bootargs));
\tif (sysctlbyname("kern.bootargs", bootargs, &blen, NULL, 0) != 0) {
\t\treturn;
\t}
\tif (!vayu_f45_cmio_dal_mount_enabled(bootargs)) {
\t\treturn;
\t}

\tconst char *dal_dst = MACOS_DATA "/Library/CoreMediaIO/Plug-Ins/DAL";
\tmacos_cmio_mkdir_p(dal_dst);

\tstatic const struct {
\t\tint         from_img;
\t\tconst char *path;
\t} dal_cands[] = {
\t\t{ 1, "/redwood/share/cmio-dal" },
\t\t{ 1, "/share/cmio-dal" },
\t\t{ 0, MACOS_DATA "/redwood/share/cmio-dal" },
\t};
\tint mounted_dal = 0;
\tfor (unsigned i = 0; i < sizeof(dal_cands) / sizeof(dal_cands[0]); i++) {
\t\tstrcpy(src, dal_cands[i].from_img ? in_image(dal_cands[i].path) : dal_cands[i].path);
\t\tstrcpy(probe, join(src, "/HakiosCamera.plugin/Contents/MacOS/HakiosCamera", ""));
\t\tif (stat(probe, &st) == 0) {
\t\t\tif (mount("bindfs", dal_dst, MNT_RDONLY | MNT_UNION, src) == 0) {
\t\t\t\tprintf("  vayu_mac_cmio: union-mounted HakiosCamera.plugin from %s onto %s\\n",
\t\t\t\t    src, dal_dst);
\t\t\t\tmounted_dal = 1;
\t\t\t\tbreak;
\t\t\t}
\t\t\tprintf("  vayu_mac_cmio: bindfs %s over %s failed: %s\\n",
\t\t\t    src, dal_dst, strerror(errno));
\t\t}
\t}
\tif (!mounted_dal) {
\t\tstrcpy(probe, in_image("/redwood/share/HakiosCamera.plugin/Contents/MacOS/HakiosCamera"));
\t\tif (stat(probe, &st) == 0) {
\t\t\tconst char *link_dst = MACOS_DATA "/Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin";
\t\t\tstruct stat lst;
\t\t\tif (lstat(link_dst, &lst) == 0 && (lst.st_mode & S_IFMT) == S_IFLNK) {
\t\t\t\t(void)unlink(link_dst);
\t\t\t}
\t\t\tif (symlink("/redwood/share/HakiosCamera.plugin", link_dst) == 0) {
\t\t\t\tprintf("  vayu_mac_cmio: symlinked %s -> /redwood/share/HakiosCamera.plugin (fallback; stage cmio-dal/ for bindfs)\\n",
\t\t\t\t    link_dst);
\t\t\t\tmounted_dal = 1;
\t\t\t} else {
\t\t\t\tprintf("  vayu_mac_cmio: symlink %s failed: %s\\n", link_dst, strerror(errno));
\t\t\t}
\t\t} else {
\t\t\tprintf("  vayu_mac_cmio: HakiosCamera.plugin not found in cmio-dal/ or /redwood/share/\\n");
\t\t}
\t}
\tcheck(mounted_dal != 0, "vayu_mac_cmio: HakiosCamera.plugin visible at /Library/CoreMediaIO/Plug-Ins/DAL");

\tif (vayu_f45_cmio_needs_assistant_job(bootargs)) {
\t\tstatic const struct {
\t\t\tint         from_img;
\t\t\tconst char *path;
\t\t} assist_cands[] = {
\t\t\t{ 1, "/redwood/share/macos-jobs/cmio-assist/LaunchDaemons" },
\t\t\t{ 1, "/share/macos-jobs/cmio-assist/LaunchDaemons" },
\t\t\t{ 0, MACOS_DATA "/redwood/share/macos-jobs/cmio-assist/LaunchDaemons" },
\t\t};
\t\tfor (unsigned i = 0; i < sizeof(assist_cands) / sizeof(assist_cands[0]); i++) {
\t\t\tstrcpy(src, assist_cands[i].from_img ? in_image(assist_cands[i].path) : assist_cands[i].path);
\t\t\tstrcpy(probe, join(src, "/com.apple.cmio.registerassistantservice.plist", ""));
\t\t\tif (stat(probe, &st) == 0) {
\t\t\t\tif (mount("bindfs", MACOS_DATA "/Library/LaunchDaemons", MNT_RDONLY | MNT_UNION, src) == 0) {
\t\t\t\t\tprintf("  vayu_mac_cmio: added cmio.registerassistantservice job from %s\\n", src);
\t\t\t\t}
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t}
}

/* returns 1 when the system volume is the root (and launchd is to be started), else 0 */
static int
macos_root(const char *root_arg)"""

MACOS_ROOT_CALL_TARGET = """\tmacos_bt_jobs();
\tmacos_safari_jobs();"""

MACOS_ROOT_CALL_REPL = """\tmacos_bt_jobs();
\tmacos_safari_jobs();
\tmacos_cmio_dal_plugin();"""


def patch_macos_root_h(src: str) -> tuple[str, bool]:
    if C_MARKER in src:
        return src, False
    out = src
    out = replace_once(out, MACOS_ROOT_DEF_TARGET, MACOS_ROOT_DEF_REPL, "macos_root.h cmio_dal_plugin def")
    out = replace_once(out, MACOS_ROOT_CALL_TARGET, MACOS_ROOT_CALL_REPL, "macos_root.h cmio_dal_plugin call")
    verify_brace_delta(src, out, "macos_root.h")
    return out, True


# ============================================================================
# 2. Patch pack_mac13_f44.py (optional)
# ============================================================================

PACK_STAGE_TARGET = """    # 4. HakiosCamera.plugin -> redwood/share/HakiosCamera.plugin/
    _copy_bundle_tree(camera_plugin, os.path.join(stage_root, "redwood", "share", "HakiosCamera.plugin"))"""

PACK_STAGE_REPL = """    # 4. HakiosCamera.plugin -> redwood/share/cmio-dal/HakiosCamera.plugin/ (for init bindfs union mount)
    #    and redwood/share/HakiosCamera.plugin/ (compat) # F45_04_MAC13_CMIO_DAL
    _copy_bundle_tree(camera_plugin, os.path.join(stage_root, "redwood", "share", "cmio-dal", "HakiosCamera.plugin"))
    _copy_bundle_tree(camera_plugin, os.path.join(stage_root, "redwood", "share", "HakiosCamera.plugin"))
    _cmio_assist_plist = os.path.join(os.path.dirname(camera_plugin), "com.apple.cmio.registerassistantservice.plist")
    if os.path.isfile(_cmio_assist_plist):
        _copy_file_mode(
            _cmio_assist_plist,
            os.path.join(stage_root, "redwood", "share", "macos-jobs", "cmio-assist", "LaunchDaemons", "com.apple.cmio.registerassistantservice.plist"),
            0o644,
        )"""


def patch_pack_script(src: str) -> tuple[str, bool]:
    if PY_MARKER in src:
        return src, False
    out = replace_once(src, PACK_STAGE_TARGET, PACK_STAGE_REPL, "pack_mac13_f44.py cmio-dal staging")
    return out, True


def apply_file(path: pathlib.Path, fn, check: bool, label: str) -> bool:
    orig = path.read_text(encoding="utf-8")
    patched, changed = fn(orig)
    patched2, changed2 = fn(patched)
    if changed2 or patched2 != patched:
        raise RuntimeError(f"[IDEMPOTENCY FAILED] {label}: second pass modified output")
    if not changed:
        print(f"[OK] {label}: already patched (idempotent)")
        return False
    if check:
        print(f"[CHECK] {label}: would patch cleanly (+{len(patched) - len(orig)} B, 2-pass verified)")
        return True
    path.write_text(patched, encoding="utf-8")
    print(f"[PATCHED] {label}: +{len(patched) - len(orig)} B (2-pass & brace verified)")
    return True


def sync_asset(src: pathlib.Path, dst: pathlib.Path, check: bool, label: str) -> None:
    if dst.exists() and dst.read_bytes() == src.read_bytes():
        print(f"[OK] {label}: already up to date")
        return
    if check:
        print(f"[CHECK] {label}: would copy {src.name} -> {dst}")
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    print(f"[COPIED] {label}: {src.name} -> {dst}")


def main() -> int:
    ap = argparse.ArgumentParser(description="F45-04 macOS 13.4 CMIO DAL overlay patcher")
    ap.add_argument("--userland-tree", type=pathlib.Path, help="Path to f10-mac/ul/userland")
    ap.add_argument("--macos-root-file", type=pathlib.Path, help="Direct path to src/macos_root.h")
    ap.add_argument("--pack-script", type=pathlib.Path, help="Direct path to pack_mac13_f44.py")
    ap.add_argument("--check", action="store_true", help="Dry-run verification without modifying files")
    args = ap.parse_args()

    if not any([args.userland_tree, args.macos_root_file, args.pack_script]):
        ap.error("Provide at least one target (--userland-tree, --macos-root-file, or --pack-script)")

    logic_h = SCRIPT_DIR / "vayu_mac13_cmio_init_f45_logic.h"

    if args.userland_tree:
        sync_asset(logic_h, args.userland_tree / "src/vayu_mac13_cmio_init_f45_logic.h", args.check, "userland CMIO logic header")
        apply_file(args.userland_tree / "src/macos_root.h", patch_macos_root_h, args.check, "src/macos_root.h")

    if args.macos_root_file:
        sync_asset(logic_h, args.macos_root_file.parent / "vayu_mac13_cmio_init_f45_logic.h", args.check, "sibling CMIO logic header")
        apply_file(args.macos_root_file, patch_macos_root_h, args.check, str(args.macos_root_file))

    if args.pack_script:
        apply_file(args.pack_script, patch_pack_script, args.check, str(args.pack_script))

    return 0


if __name__ == "__main__":
    sys.exit(main())

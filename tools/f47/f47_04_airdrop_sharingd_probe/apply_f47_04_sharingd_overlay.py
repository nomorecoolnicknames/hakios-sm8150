#!/usr/bin/env python3
"""
apply_f47_04_sharingd_overlay.py -- 2-pass idempotent patcher for HakiOS AirDrop
sharingd/rapportd/mDNSResponder idswake MachServices overlay (Track F47-04).

Patches:
  1. Userland C sources (`--src-dir`, e.g. i16-f12/ul/userland/src):
     - Installs `vayu_airdrop_f47_plist_logic.h` beside `vayu_airdrop_plist.h`
     - Updates `vayu_airdrop_plist.h` to include `vayu_airdrop_f47_plist_logic.h`
     - Updates `init.c` (`airdrop_daemons_prepare()`) to ALWAYS run the pure-C11
       F47 runtime sanitizer over `com.apple.sharingd.plist`,
       `com.apple.rapportd.plist`, and `com.apple.mDNSResponder.plist` in the
       overlay directory (after copying `/redwood/etc/airdrop-ld-f38` if present,
       or directly from `/System/Library/LaunchDaemons` if absent). Strictly gated
       behind `vayu_sharingd_fix=1` / `vayu_airdrop_f38=1` (default 0).
  2. Overlay plists (`--overlay-dir` + optional `--launchdaemons-dir`):
     - Updates/generates XML plists in `--overlay-dir` (`etc/airdrop-ld-f38`):
       * `com.apple.sharingd.plist`: ensures ALL 4 F47 idswake MachServices:
           - com.apple.private.alloy.nearby-idswake
           - com.apple.private.alloy.continuity.encryption-idswake
           - com.apple.private.alloy.continuity.tethering-idswake
           - com.apple.private.alloy.sharing.paireddevice-idswake
       * `com.apple.rapportd.plist`: strips all 4 F47 idswake MachServices
           (preserving all other 8 rapportd MachServices).
       * `com.apple.mDNSResponder.plist`: KeepAlive=True, EnablePressuredExit=False,
           ThrottleInterval=2, removes EnableTransactions.
  3. Full LaunchDaemons conflict audit (`--audit-dir` + optional `--overlay-dir`):
     - Scans every `*.plist` in the merged view and asserts zero conflicts and
       4/4 sharingd ownership for all 4 F47 idswake MachServices.

Strictly idempotent: running a second time produces 0 edits and byte-identical files.
"""

from __future__ import annotations

import argparse
import os
import plistlib
import shutil
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
F47_HEADER_NAME = "vayu_airdrop_f47_plist_logic.h"

F47_IDSWAKE_SERVICES = (
    "com.apple.private.alloy.nearby-idswake",
    "com.apple.private.alloy.continuity.encryption-idswake",
    "com.apple.private.alloy.continuity.tethering-idswake",
    "com.apple.private.alloy.sharing.paireddevice-idswake",
)

PLIST_H_MARKER = "/* F47-04: include pure-C11 idswake conflict resolver */"
PLIST_H_ANCHOR = "#endif /* _VAYU_AIRDROP_PLIST_H_ */"
PLIST_H_INSERT = (
    f"{PLIST_H_MARKER}\n"
    f'#include "{F47_HEADER_NAME}"\n\n'
    f"{PLIST_H_ANCHOR}"
)

INIT_C_MARKER = "/* F47-04: runtime sharingd/rapportd/mDNSResponder idswake sanitizer */"

INIT_C_OLD_BLOCK = """\tpatched = airdrop_copy_dir_files(ov_src, overlay, in_buf, sizeof(in_buf), true);
\tif (patched <= 0) {
\t\tpatched = 0;
\t\tssize_t n = read_whole(join(ld_dir, "/com.apple.sharingd.plist", ""), in_buf, sizeof(in_buf) - 1);
\t\tbool chg = false;
\t\tif (n > 0) {
\t\t\tin_buf[n] = 0;
\t\t\tsize_t out_n = vayu_plist_ensure_mach_service(in_buf, (size_t)n,
\t\t\t    "com.apple.private.alloy.nearby-idswake", out_buf, sizeof(out_buf), &chg);
\t\t\tif (out_n > 0 && chg && airdrop_write_file(join(overlay, "/com.apple.sharingd.plist", ""), out_buf, out_n) == 0) {
\t\t\t\tprintf("  sharingd.plist: granted com.apple.private.alloy.nearby-idswake ownership\\n");
\t\t\t\tpatched++;
\t\t\t}
\t\t}
\t}"""

INIT_C_NEW_BLOCK = """\t{
\t\tstatic char tmp_buf[32768];
\t\tstruct vayu_f47_resolve_stats f47_st;
\t\tstatic const char *const f47_idswake_plists[] = {
\t\t\t"/com.apple.sharingd.plist",
\t\t\t"/com.apple.rapportd.plist",
\t\t};
\t\t/* F47-04: runtime sharingd/rapportd/mDNSResponder idswake sanitizer */
\t\tpatched = airdrop_copy_dir_files(ov_src, overlay, in_buf, sizeof(in_buf), true);
\t\tif (patched < 0) {
\t\t\tpatched = 0;
\t\t}
\t\tfor (size_t i = 0; i < sizeof(f47_idswake_plists) / sizeof(f47_idswake_plists[0]); i++) {
\t\t\tconst char *rel = f47_idswake_plists[i];
\t\t\tssize_t n = read_whole(join(overlay, rel, ""), in_buf, sizeof(in_buf) - 1);
\t\t\tif (n <= 0) {
\t\t\t\tcontinue;
\t\t\t}
\t\t\tin_buf[n] = 0;
\t\t\tsize_t out_n = vayu_f47_plist_sanitize_airdrop_daemon(
\t\t\t    in_buf, (size_t)n, out_buf, sizeof(out_buf),
\t\t\t    tmp_buf, sizeof(tmp_buf), &f47_st);
\t\t\tif (out_n > 0 && f47_st.changed &&
\t\t\t    airdrop_write_file(join(overlay, rel, ""), out_buf, out_n) == 0) {
\t\t\t\tprintf("  f47-04 %s: +%u/-%u idswake MachServices\\n",
\t\t\t\t    rel + 1, (unsigned)f47_st.added, (unsigned)f47_st.removed);
\t\t\t\tpatched++;
\t\t\t}
\t\t}
\t\t{
\t\t\tssize_t n = read_whole(join(overlay, "/com.apple.mDNSResponder.plist", ""), in_buf, sizeof(in_buf) - 1);
\t\t\tif (n > 0) {
\t\t\t\tin_buf[n] = 0;
\t\t\t\tsize_t out_n = vayu_f47_plist_sanitize_mdns(
\t\t\t\t    in_buf, (size_t)n, out_buf, sizeof(out_buf),
\t\t\t\t    tmp_buf, sizeof(tmp_buf), &f47_st);
\t\t\t\tif (out_n > 0 && f47_st.changed &&
\t\t\t\t    airdrop_write_file(join(overlay, "/com.apple.mDNSResponder.plist", ""), out_buf, out_n) == 0) {
\t\t\t\t\tprintf("  f47-04 com.apple.mDNSResponder.plist: KeepAlive=true EnablePressuredExit=false\\n");
\t\t\t\t\tpatched++;
\t\t\t\t}
\t\t\t}
\t\t}
\t}"""


def write_if_changed(path: Path, data: bytes, dry_run: bool) -> bool:
    if path.exists() and path.read_bytes() == data:
        print(f"  [SKIP] {path} (already up to date)")
        return False
    if dry_run:
        print(f"  [DRY-RUN] would update {path} ({len(data)} B)")
        return True
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".f47tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)
    print(f"  [PATCH] {path} ({len(data)} B)")
    return True


def patch_src_dir(src_dir: Path, dry_run: bool) -> int:
    changes = 0
    hdr_src = SCRIPT_DIR / F47_HEADER_NAME
    if not hdr_src.is_file():
        raise FileNotFoundError(f"Missing header alongside script: {hdr_src}")

    # 1. Install pure-C11 conflict resolver header
    hdr_dst = src_dir / F47_HEADER_NAME
    if write_if_changed(hdr_dst, hdr_src.read_bytes(), dry_run):
        changes += 1

    # 2. Patch vayu_airdrop_plist.h
    plist_h = src_dir / "vayu_airdrop_plist.h"
    if not plist_h.is_file():
        raise FileNotFoundError(f"Missing {plist_h}")
    text = plist_h.read_text(encoding="utf-8")
    if PLIST_H_MARKER in text:
        print(f"  [SKIP] {plist_h} (already patched)")
    else:
        if PLIST_H_ANCHOR not in text:
            raise RuntimeError(f"Anchor not found in {plist_h}: {PLIST_H_ANCHOR!r}")
        new_text = text.replace(PLIST_H_ANCHOR, PLIST_H_INSERT, 1)
        if write_if_changed(plist_h, new_text.encode("utf-8"), dry_run):
            changes += 1

    # 3. Patch init.c
    init_c = src_dir / "init.c"
    if not init_c.is_file():
        raise FileNotFoundError(f"Missing {init_c}")
    init_text = init_c.read_text(encoding="utf-8")
    if INIT_C_MARKER in init_text:
        print(f"  [SKIP] {init_c} (already patched)")
    else:
        if INIT_C_OLD_BLOCK not in init_text:
            raise RuntimeError(
                f"Expected airdrop_daemons_prepare() block not found in {init_c}"
            )
        new_init = init_text.replace(INIT_C_OLD_BLOCK, INIT_C_NEW_BLOCK, 1)
        if write_if_changed(init_c, new_init.encode("utf-8"), dry_run):
            changes += 1

    return changes


def load_plist_prefer(overlay_dir: Path, ld_dir: Path | None, name: str) -> dict | None:
    for base in (overlay_dir, ld_dir):
        if base is None:
            continue
        p = base / name
        if p.is_file():
            return plistlib.loads(p.read_bytes())
    return None


def patch_overlay_dir(overlay_dir: Path, ld_dir: Path | None, dry_run: bool) -> int:
    changes = 0

    # 1. com.apple.sharingd.plist: grant all 4 F47 idswake MachServices
    sh = load_plist_prefer(overlay_dir, ld_dir, "com.apple.sharingd.plist")
    if sh is not None:
        ms = sh.setdefault("MachServices", {})
        if not isinstance(ms, dict):
            raise RuntimeError("com.apple.sharingd.plist MachServices is not a dict")
        for svc in F47_IDSWAKE_SERVICES:
            if svc not in ms:
                ms[svc] = True
        body = plistlib.dumps(sh, fmt=plistlib.FMT_XML, sort_keys=True)
        if write_if_changed(overlay_dir / "com.apple.sharingd.plist", body, dry_run):
            changes += 1
    else:
        print("  [WARN] com.apple.sharingd.plist not found in overlay or LaunchDaemons")

    # 2. com.apple.rapportd.plist: strip all 4 F47 idswake MachServices
    rp = load_plist_prefer(overlay_dir, ld_dir, "com.apple.rapportd.plist")
    if rp is not None:
        ms = rp.get("MachServices")
        if isinstance(ms, dict):
            for svc in F47_IDSWAKE_SERVICES:
                ms.pop(svc, None)
        body = plistlib.dumps(rp, fmt=plistlib.FMT_XML, sort_keys=True)
        if write_if_changed(overlay_dir / "com.apple.rapportd.plist", body, dry_run):
            changes += 1
    else:
        print("  [WARN] com.apple.rapportd.plist not found in overlay or LaunchDaemons")

    # 3. com.apple.mDNSResponder.plist: KeepAlive=True, EnablePressuredExit=False, ThrottleInterval=2
    md = load_plist_prefer(overlay_dir, ld_dir, "com.apple.mDNSResponder.plist")
    if md is not None:
        md["KeepAlive"] = True
        md["EnablePressuredExit"] = False
        md["ThrottleInterval"] = 2
        md.pop("EnableTransactions", None)
        body = plistlib.dumps(md, fmt=plistlib.FMT_XML, sort_keys=True)
        if write_if_changed(overlay_dir / "com.apple.mDNSResponder.plist", body, dry_run):
            changes += 1
    else:
        print("  [WARN] com.apple.mDNSResponder.plist not found in overlay or LaunchDaemons")

    return changes


def audit_merged_daemons(ld_dir: Path, overlay_dir: Path | None) -> int:
    merged: dict[str, Path] = {}
    for p in sorted(ld_dir.glob("*.plist")):
        merged[p.name] = p
    if overlay_dir is not None and overlay_dir.is_dir():
        for p in sorted(overlay_dir.glob("*.plist")):
            merged[p.name] = p

    owners: dict[str, list[str]] = {svc: [] for svc in F47_IDSWAKE_SERVICES}
    for name, path in sorted(merged.items()):
        try:
            obj = plistlib.loads(path.read_bytes())
        except Exception:
            continue
        ms = obj.get("MachServices")
        if not isinstance(ms, dict):
            continue
        label = str(obj.get("Label", name))
        for svc in F47_IDSWAKE_SERVICES:
            if svc in ms:
                owners[svc].append(f"{label} ({name})")

    errors = 0
    print("=== F47-04 Merged LaunchDaemons idswake Audit ===")
    for svc in F47_IDSWAKE_SERVICES:
        own = owners[svc]
        ok = len(own) == 1 and own[0].startswith("com.apple.sharingd ")
        status = "PASS" if ok else "FAIL"
        print(f"  [{status}] {svc} -> {own}")
        if not ok:
            errors += 1
    return errors


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(
        description="F47-04 2-pass idempotent patcher for sharingd/rapportd idswake overlay."
    )
    ap.add_argument("--src-dir", type=Path, help="Path to userland src/ (vayu_airdrop_plist.h + init.c)")
    ap.add_argument("--overlay-dir", type=Path, help="Path to overlay plist dir (e.g. etc/airdrop-ld-f38)")
    ap.add_argument("--launchdaemons-dir", type=Path, help="Path to base LaunchDaemons dir (read-only source)")
    ap.add_argument("--audit-dir", type=Path, help="Run merged LaunchDaemons idswake conflict audit on this dir")
    ap.add_argument("--dry-run", action="store_true", help="Report changes without writing files")
    args = ap.parse_args(argv)

    if not any((args.src_dir, args.overlay_dir, args.audit_dir)):
        ap.error("Specify at least one of --src-dir, --overlay-dir, or --audit-dir")

    total_changes = 0
    if args.src_dir is not None:
        print(f"=== Patching userland src: {args.src_dir} ===")
        total_changes += patch_src_dir(args.src_dir, args.dry_run)

    if args.overlay_dir is not None:
        print(f"=== Patching overlay plists: {args.overlay_dir} ===")
        total_changes += patch_overlay_dir(args.overlay_dir, args.launchdaemons_dir, args.dry_run)

    audit_errors = 0
    if args.audit_dir is not None:
        audit_errors = audit_merged_daemons(args.audit_dir, args.overlay_dir)

    print(f"F47-04 patcher complete: changes={total_changes} audit_errors={audit_errors}")
    return 1 if audit_errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

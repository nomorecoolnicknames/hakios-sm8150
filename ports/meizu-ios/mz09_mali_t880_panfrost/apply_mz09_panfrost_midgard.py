#!/usr/bin/env python3
"""
apply_mz09_panfrost_midgard.py — Adapts upstream HakiOS Mesa 25.0.7 Darwin
Panfrost patches (panfrost-darwin.patch, air-panfrost.patch) from Bifrost v7
only (Infinix MT6768 Mali-G52) to Midgard v5 (Meizu PRO 7 / MX6 Mali-T880,
GPU_PROD_ID=0x0880, PAN_ARCH=5) or dual v5+v7.

Strictly operates ONLY on the directory passed via --mesa-patches-dir (never
mutates live repo trees unless explicitly targeted). Supports --check,
--dry-run, and --apply.
"""

from __future__ import annotations

import argparse
import difflib
import pathlib
import sys
from typing import Tuple


def format_meson_arch_list(arches: list[str]) -> str:
    return "[" + ", ".join(f"'{a}'" for a in arches) + "]"


def build_pan_screen_dispatch(arches: list[str]) -> str:
    has_v5 = "5" in arches
    has_v7 = "7" in arches
    if has_v5 and has_v7:
        return (
            "+#ifdef __APPLE__\n"
            "+   /* Darwin builds Midgard v5 (Meizu Mali-T880) and Bifrost v7 (Infinix Mali-G52) */\n"
            "+   if (dev->arch == 5)\n"
            "+      panfrost_cmdstream_screen_init_v5(screen);\n"
            "+   else if (dev->arch == 7)\n"
            "+      panfrost_cmdstream_screen_init_v7(screen);\n"
            "+   else {\n"
            "+      panfrost_destroy_screen(&(screen->base));\n"
            "+      return NULL;\n"
            "+   }\n"
            "+#else"
        )
    if has_v5:
        return (
            "+#ifdef __APPLE__\n"
            "+   /* Darwin builds Midgard v5 alone (Meizu PRO 7 / MX6 Mali-T880) */\n"
            "+   if (dev->arch == 5)\n"
            "+      panfrost_cmdstream_screen_init_v5(screen);\n"
            "+   else {\n"
            "+      panfrost_destroy_screen(&(screen->base));\n"
            "+      return NULL;\n"
            "+   }\n"
            "+#else"
        )
    raise ValueError("arches must include '5'")


def transform_panfrost_darwin_patch(src: str, arches: list[str]) -> Tuple[str, list[str]]:
    changes: list[str] = []
    out = src
    meson_list = format_meson_arch_list(arches)

    # 1. src/panfrost/lib/meson.build: include Midgard v5 in libpanfrost_per_arch
    old_lib = (
        "+# Darwin: the Infinix's Mali-G52 is Bifrost v7, and the image the driver travels in is small\n"
        "+foreach ver : host_machine.system() == 'darwin' ? ['7'] : ['4', '5', '6', '7', '9', '10']"
    )
    new_lib = (
        f"+# Darwin: Meizu Mali-T880 is Midgard v5 (0x0880); build {meson_list}\n"
        f"+foreach ver : host_machine.system() == 'darwin' ? {meson_list} : ['4', '5', '6', '7', '9', '10']"
    )
    if old_lib in out:
        out = out.replace(old_lib, new_lib, 1)
        changes.append(f"src/panfrost/lib/meson.build: Darwin arches ['7'] -> {meson_list}")
    elif new_lib in out:
        changes.append("src/panfrost/lib/meson.build: already adapted")
    else:
        raise RuntimeError("Missing expected src/panfrost/lib/meson.build hunk in panfrost-darwin.patch")

    # 2. src/gallium/drivers/panfrost/meson.build: include Midgard v5 in panfrost_versions
    old_gal = (
        "+# Darwin: Bifrost v7 only (the Infinix's Mali-G52), for the size of the image the driver travels in\n"
        "+panfrost_versions = host_machine.system() == 'darwin' ? ['7'] : ['4', '5', '6', '7', '9', '10']"
    )
    new_gal = (
        f"+# Darwin: Midgard v5 (Meizu Mali-T880) enabled in panfrost_versions ({meson_list})\n"
        f"+panfrost_versions = host_machine.system() == 'darwin' ? {meson_list} : ['4', '5', '6', '7', '9', '10']"
    )
    if old_gal in out:
        out = out.replace(old_gal, new_gal, 1)
        changes.append(f"src/gallium/drivers/panfrost/meson.build: panfrost_versions ['7'] -> {meson_list}")
    elif new_gal in out:
        changes.append("src/gallium/drivers/panfrost/meson.build: already adapted")
    else:
        raise RuntimeError("Missing expected src/gallium/drivers/panfrost/meson.build hunk")

    # 3. src/panfrost/lib/pan_shader.c: remove v7-only duplicate-symbol hack now that v5 is built
    old_shader_hunk = (
        "--- a/src/panfrost/lib/pan_shader.c\n"
        "+++ b/src/panfrost/lib/pan_shader.c\n"
        "@@ -85,7 +85,7 @@\n"
        " /* This is only needed on Midgard. It's the same on both v4 and v5, so only\n"
        "  * compile once to avoid the GenXML dependency for calls.\n"
        "  */\n"
        "-#if PAN_ARCH == 5\n"
        "+#if PAN_ARCH == 5 || (defined(__APPLE__) && PAN_ARCH == 7)   /* Darwin builds v7 alone */\n"
        " uint8_t\n"
        " pan_raw_format_mask_midgard(enum pipe_format *formats)\n"
        " {\n"
    )
    if old_shader_hunk in out:
        out = out.replace(old_shader_hunk, "", 1)
        changes.append(
            "src/panfrost/lib/pan_shader.c: removed v7-only pan_raw_format_mask_midgard hack "
            "(prevents duplicate symbol with PAN_ARCH == 5)"
        )
    else:
        changes.append("src/panfrost/lib/pan_shader.c: v7-only hack already removed")

    # 4. src/gallium/drivers/panfrost/pan_screen.c: dispatch dev->arch == 5 -> init_v5
    old_screen = (
        "+#ifdef __APPLE__\n"
        "+   /* Darwin builds Bifrost v7 alone, the Infinix's Mali-G52 */\n"
        "+   if (dev->arch == 7)\n"
        "+      panfrost_cmdstream_screen_init_v7(screen);\n"
        "+   else {\n"
        "+      panfrost_destroy_screen(&(screen->base));\n"
        "+      return NULL;\n"
        "+   }\n"
        "+#else"
    )
    new_screen = build_pan_screen_dispatch(arches)
    # Also update @@ hunk line count if we added 2 lines for dual v5+v7
    old_screen_hdr = "@@ -978,6 +978,15 @@"
    new_screen_hdr = "@@ -978,6 +978,17 @@" if ("7" in arches) else "@@ -978,6 +978,15 @@"

    if old_screen in out:
        out = out.replace(old_screen_hdr, new_screen_hdr, 1)
        out = out.replace(old_screen, new_screen, 1)
        changes.append(
            f"src/gallium/drivers/panfrost/pan_screen.c: enabled panfrost_cmdstream_screen_init_v5 ({meson_list})"
        )
    elif new_screen in out:
        changes.append("src/gallium/drivers/panfrost/pan_screen.c: already adapted")
    else:
        raise RuntimeError("Missing expected src/gallium/drivers/panfrost/pan_screen.c hunk")

    return out, changes


def transform_air_panfrost_patch(src: str) -> Tuple[str, list[str]]:
    changes: list[str] = []
    out = src
    old_hdr = "Build air_run against panfrost: a Metal shader drawn on the Infinix's Mali (Bifrost v7)."
    new_hdr = (
        "Build air_run against panfrost: a Metal shader drawn on Mali "
        "(Meizu PRO 7 / MX6 Midgard v5 Mali-T880 0x0880 & Infinix Bifrost v7)."
    )
    if old_hdr in out:
        out = out.replace(old_hdr, new_hdr, 1)
        changes.append("air-panfrost.patch: updated target description for Midgard v5 + Bifrost v7")
    elif new_hdr in out:
        changes.append("air-panfrost.patch: already adapted")
    else:
        changes.append("air-panfrost.patch: verified libpanfrost_midgard already linked")

    if "libpanfrost_midgard" not in out:
        raise RuntimeError("air-panfrost.patch context does not link libpanfrost_midgard!")
    return out, changes


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        description="Adapt upstream HakiOS Mesa 25.0.7 Darwin Panfrost patches for Midgard v5 (Mali-T880)."
    )
    parser.add_argument(
        "--mesa-patches-dir",
        required=True,
        type=pathlib.Path,
        help="Directory containing panfrost-darwin.patch and air-panfrost.patch",
    )
    parser.add_argument(
        "--arches",
        default="5,7",
        help="Comma-separated Panfrost arch versions to enable on Darwin (default: 5,7; or 5 for Meizu-only)",
    )
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="Verify patches without modifying files")
    mode.add_argument("--dry-run", action="store_true", help="Print unified diff without modifying files")
    mode.add_argument("--apply", action="store_true", help="Apply adaptations in place inside --mesa-patches-dir")

    args = parser.parse_args(argv)
    arches = [a.strip() for a in args.arches.split(",") if a.strip()]
    if "5" not in arches or any(a not in ("5", "7") for a in arches):
        print(f"ERROR: unsupported --arches {args.arches!r} (expected '5' or '5,7')", file=sys.stderr)
        return 2

    pd_path = args.mesa_patches_dir / "panfrost-darwin.patch"
    ap_path = args.mesa_patches_dir / "air-panfrost.patch"
    if not pd_path.is_file() or not ap_path.is_file():
        print(f"ERROR: missing panfrost-darwin.patch or air-panfrost.patch in {args.mesa_patches_dir}", file=sys.stderr)
        return 2

    pd_old = pd_path.read_text(encoding="utf-8")
    ap_old = ap_path.read_text(encoding="utf-8")

    pd_new, pd_changes = transform_panfrost_darwin_patch(pd_old, arches)
    ap_new, ap_changes = transform_air_panfrost_patch(ap_old)

    for msg in pd_changes + ap_changes:
        print(f"[mz09-panfrost] {msg}")

    if args.dry_run:
        for name, old_txt, new_txt in [
            ("panfrost-darwin.patch", pd_old, pd_new),
            ("air-panfrost.patch", ap_old, ap_new),
        ]:
            diff = difflib.unified_diff(
                old_txt.splitlines(keepends=True),
                new_txt.splitlines(keepends=True),
                fromfile=f"orig/{name}",
                tofile=f"mz09/{name}",
            )
            sys.stdout.writelines(diff)
    elif args.apply:
        pd_path.write_text(pd_new, encoding="utf-8")
        ap_path.write_text(ap_new, encoding="utf-8")
        print(f"[mz09-panfrost] applied successfully to {args.mesa_patches_dir}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))

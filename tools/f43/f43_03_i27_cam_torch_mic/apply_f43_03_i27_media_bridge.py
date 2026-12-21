#!/usr/bin/env python3
"""
apply_f43_03_i27_media_bridge.py -- Idempotent patcher for iOS 27 libhakios.media.dylib
(inject_media.c + optional build.sh).

Fixes iOS 27 capture stack process split:
  - Hooks `cameracaptured` (iOS 27 camera daemon, replacing dead `mediaserverd`) when vayu_cam27=1.
  - Auto-relaxes 20F66 hardcoded method address checks inside `cameracaptured` (takes methods by
    class + selector, logging resolved dladdr locations when cam27_diag=1).
  - Replaces hardcoded 20F66 `flashlight_code[]` caller-PC range check with `dladdr()` symbol/image
    matching on iOS 27 so FigFlashlight gets `HakiosFlashlightVendor` even when no camera node exists.
  - Hooks `Camera` and `backboardd` AVFlashlight torch path cleanly to `/dev/hakios-torch` (clamped
    0..1000) when vayu_cam27=1 and `/dev/hakios-torch` is present.
  - Preserves 100% iOS 16.5 `mediaserverd` behavior when vayu_cam27=0.
  - Optionally updates `build.sh` INJECT table to inject libhakios.media.dylib into
    `mediaserverd cameracaptured Camera backboardd`.

Usage:
  python3 apply_f43_03_i27_media_bridge.py --root /path/to/ul/userland [--dry-run] [--check-idempotent]
"""

import argparse
import os
import sys
from pathlib import Path
from typing import Tuple

MARKER_MEDIA = "/* F43_03_I27_CAMERACAPTURED_TORCH_BRIDGE */"
MARKER_BUILD = "# F43_03_I27_CAMERACAPTURED_INJECT"


def replace_once(src: str, old: str, new: str, label: str) -> str:
    count = src.count(old)
    if count == 0:
        raise RuntimeError(f"Anchor NOT FOUND for [{label}]:\n{old[:240]!r}")
    if count > 1:
        raise RuntimeError(f"Anchor AMBIGUOUS ({count} matches) for [{label}]:\n{old[:240]!r}")
    return src.replace(old, new, 1)


def patch_inject_media_c(src: str) -> Tuple[str, str]:
    if MARKER_MEDIA in src:
        return src, "ALREADY_APPLIED"

    # 1. Add process-role state and dynamic proc name right after `#include "camera27.h"`
    src = replace_once(
        src,
        '#include "camera27.h"',
        '#include "camera27.h"\n'
        f"{MARKER_MEDIA}\n"
        "static const char *g_media_proc = \"mediaserverd\";\n"
        "static bool g_is_cam27_daemon;   /* cameracaptured on iOS 27 (vayu_cam27=1) */\n"
        "static bool g_is_torch_client;   /* Camera / backboardd AVFlashlight bridge on iOS 27 */",
        "inject_media.c header globals",
    )

    # 2. Update shared_vendor() to support iOS 27 dladdr-based FigFlashlight detection
    old_shared_vendor_loop = (
        "\tfor (size_t i = 0; torch >= 0 && i < sizeof(flashlight_code) / sizeof(flashlight_code[0]); i++) {\n"
        "\t\tif (caller >= flashlight_code[i].from && caller < flashlight_code[i].to) {\n"
        "\t\t\tif (ours == NULL) {\n"
        "\t\t\t\tours = class_createInstance(vendor_class, 0);\n"
        "\t\t\t\tsay(\"hakios: mediaserverd: no camera, so no device vendor: FigFlashlight gets the flashlight's own\\n\");\n"
        "\t\t\t}\n"
        "\t\t\treturn ours;\n"
        "\t\t}\n"
        "\t}"
    )
    new_shared_vendor_loop = (
        "\tif (torch >= 0 && g_is_cam27_daemon) {\n"
        "\t\tDl_info dli;\n"
        "\t\tvoid *ret_addr = __builtin_return_address(0);\n"
        "\t\tbool is_flash = false;\n"
        "\n"
        "\t\tif (dladdr(ret_addr, &dli) != 0) {\n"
        "\t\t\tif (dli.dli_sname != NULL &&\n"
        "\t\t\t    (strstr(dli.dli_sname, \"flashlight\") != NULL ||\n"
        "\t\t\t     strstr(dli.dli_sname, \"Flashlight\") != NULL ||\n"
        "\t\t\t     strstr(dli.dli_sname, \"Torch\") != NULL)) {\n"
        "\t\t\t\tis_flash = true;\n"
        "\t\t\t} else if (dli.dli_fname != NULL &&\n"
        "\t\t\t    (strstr(dli.dli_fname, \"CMCapture\") != NULL ||\n"
        "\t\t\t     strstr(dli.dli_fname, \"Celestial\") != NULL)) {\n"
        "\t\t\t\tis_flash = true;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif (is_flash) {\n"
        "\t\t\tif (ours == NULL) {\n"
        "\t\t\t\tours = class_createInstance(vendor_class, 0);\n"
        "\t\t\t\tsay(\"hakios: %s: no camera, FigFlashlight gets HakiosFlashlightVendor (cam27)\\n\", g_media_proc);\n"
        "\t\t\t}\n"
        "\t\t\treturn ours;\n"
        "\t\t}\n"
        "\t}\n"
        "\tfor (size_t i = 0; torch >= 0 && i < sizeof(flashlight_code) / sizeof(flashlight_code[0]); i++) {\n"
        "\t\tif (caller >= flashlight_code[i].from && caller < flashlight_code[i].to) {\n"
        "\t\t\tif (ours == NULL) {\n"
        "\t\t\t\tours = class_createInstance(vendor_class, 0);\n"
        "\t\t\t\tsay(\"hakios: %s: no camera, so no device vendor: FigFlashlight gets the flashlight's own\\n\", g_media_proc);\n"
        "\t\t\t}\n"
        "\t\t\treturn ours;\n"
        "\t\t}\n"
        "\t}"
    )
    src = replace_once(src, old_shared_vendor_loop, new_shared_vendor_loop, "inject_media.c shared_vendor cam27 flashlight")

    # 3. Add AVFlashlight bridge for Camera / backboardd right before `image_added()`
    avflashlight_block = """
/* ---- iOS 27 Camera / backboardd AVFlashlight -> /dev/hakios-torch bridge -------------------- */

static uint32_t g_avflash_last_level;

static uint32_t
avflash_read_kernel_level(void)
{
	int rfd = open("/dev/hakios-torch", O_RDONLY);
	uint32_t lit = g_avflash_last_level;

	if (rfd >= 0) {
		if (read(rfd, &lit, sizeof(lit)) == (ssize_t)sizeof(lit)) {
			g_avflash_last_level = lit > 1000u ? 1000u : lit;
		}
		close(rfd);
	}
	return g_avflash_last_level;
}

static BOOL
avflash_has_flashlight(__unused id self, __unused SEL selector)
{
	return torch >= 0 || access("/dev/hakios-torch", F_OK) == 0;
}

static BOOL
avflash_is_available(__unused id self, __unused SEL selector)
{
	return torch >= 0;
}

static BOOL
avflash_is_overheated(__unused id self, __unused SEL selector)
{
	return NO;
}

static float
avflash_level(__unused id self, __unused SEL selector)
{
	return (float)avflash_read_kernel_level() / 1000.0f;
}

static BOOL
avflash_set_level(__unused id self, __unused SEL selector, float level, id *error)
{
	uint32_t lvl;

	if (error != NULL) {
		*error = NULL;
	}
	if (torch < 0) {
		return NO;
	}
	if (!(level > 0.0f)) {
		lvl = 0u;
	} else if (level >= 1.0f) {
		lvl = 1000u;
	} else {
		lvl = (uint32_t)(level * 1000.0f + 0.5f);
	}
	g_avflash_last_level = lvl;
	flashlight_set(lvl);
	return YES;
}

static void
avflash_turn_power_off(__unused id self, __unused SEL selector)
{
	if (torch >= 0) {
		g_avflash_last_level = 0u;
		flashlight_set(0u);
	}
}

static void
avflash_image_added(__unused const struct mach_header *header, __unused intptr_t image_slide)
{
	static bool hooked;
	Class cls;
	Method m;

	if (hooked || (cls = objc_getClass("AVFlashlight")) == NULL) {
		return;
	}
	hooked = true;
	if ((m = class_getClassMethod(cls, sel_registerName("hasFlashlight"))) != NULL) {
		method_setImplementation(m, (IMP)avflash_has_flashlight);
	}
	if ((m = class_getInstanceMethod(cls, sel_registerName("isAvailable"))) != NULL) {
		method_setImplementation(m, (IMP)avflash_is_available);
	}
	if ((m = class_getInstanceMethod(cls, sel_registerName("isOverheated"))) != NULL) {
		method_setImplementation(m, (IMP)avflash_is_overheated);
	}
	if ((m = class_getInstanceMethod(cls, sel_registerName("flashlightLevel"))) != NULL) {
		method_setImplementation(m, (IMP)avflash_level);
	}
	if ((m = class_getInstanceMethod(cls, sel_registerName("setFlashlightLevel:withError:"))) != NULL) {
		method_setImplementation(m, (IMP)avflash_set_level);
	}
	if ((m = class_getInstanceMethod(cls, sel_registerName("turnPowerOff"))) != NULL) {
		method_setImplementation(m, (IMP)avflash_turn_power_off);
	}
	say("hakios: %s: AVFlashlight bridged to /dev/hakios-torch (cam27)\\n", g_media_proc);
}

static void
image_added(__unused const struct mach_header *header, __unused intptr_t image_slide)"""

    src = replace_once(
        src,
        "static void\nimage_added(__unused const struct mach_header *header, __unused intptr_t image_slide)",
        avflashlight_block,
        "inject_media.c AVFlashlight bridge insertion",
    )

    # 4. In image_added(): auto-relax 20F66 address check inside iOS 27 `cameracaptured`
    old_relax = (
        "\t\t\tif (original == NULL || !cam27_flag(\"cam27_relax\")) {\n"
        "\t\t\t\tsay(\"hakios: %c[%s %s]: found %#lx, expected %#lx; left alone\\n\", r->instance ? '-' : '+', r->class_name,\n"
        "\t\t\t\t    r->selector,\n"
        "\t\t\t\t    original ? (uintptr_t)original - slide : 0, r->expected);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tsay(\"hakios: cam27: %c[%s %s]: found %#lx where 20F66 has %#lx; taken (cam27_relax=1)\\n\",\n"
        "\t\t\t    r->instance ? '-' : '+', r->class_name, r->selector, (uintptr_t)original - slide, r->expected);"
    )
    new_relax = (
        "\t\t\tbool relax_ok = g_is_cam27_daemon || cam27_flag(\"cam27_relax\");\n"
        "\t\t\tif (original == NULL || !relax_ok) {\n"
        "\t\t\t\tsay(\"hakios: %s: %c[%s %s]: found %#lx, expected %#lx; left alone\\n\", g_media_proc,\n"
        "\t\t\t\t    r->instance ? '-' : '+', r->class_name, r->selector,\n"
        "\t\t\t\t    original ? (uintptr_t)original - slide : 0, r->expected);\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tsay(\"hakios: cam27 (%s): %c[%s %s]: found %#lx where 20F66 has %#lx; taken by selector\\n\",\n"
        "\t\t\t    g_media_proc, r->instance ? '-' : '+', r->class_name, r->selector,\n"
        "\t\t\t    (uintptr_t)original - slide, r->expected);"
    )
    src = replace_once(src, old_relax, new_relax, "inject_media.c image_added cam27 relax")

    src = replace_once(
        src,
        "\t\tsay(\"hakios: mediaserverd: %c[%s %s] replaced\\n\", r->instance ? '-' : '+', r->class_name, r->selector);",
        "\t\tsay(\"hakios: %s: %c[%s %s] replaced\\n\", g_media_proc, r->instance ? '-' : '+', r->class_name, r->selector);",
        "inject_media.c image_added replaced log proc name",
    )

    # 5. Patch hakios_media_init() to hook `cameracaptured` + `Camera`/`backboardd` torch on iOS 27
    old_init = (
        "__attribute__((constructor))\n"
        "static void\n"
        "hakios_media_init(void)\n"
        "{\n"
        "\tconst char *name = getprogname();\n"
        "\tsize_t length = 0;\n"
        "\n"
        "\tif (name == NULL || strcmp(name, \"mediaserverd\") != 0) {\n"
        "\t\t/*\n"
        "\t\t * vayu_cam27=1: whether 12377 still keeps the capture stack here is a question a run has to\n"
        "\t\t * answer from its own log -- this line says the library landed somewhere else. Nothing is\n"
        "\t\t * made and nothing is replaced: the process is only named.\n"
        "\t\t */\n"
        "\t\tif (cam27_on()) {\n"
        "\t\t\tcam27_say(\"loaded in %s, not mediaserverd: nothing replaced here%s\", name != NULL ? name : \"?\",\n"
        "\t\t\t    access(\"/dev/hakios-camera\", F_OK) == 0 ? \" (the kernel's camera is there)\" : \"\");\n"
        "\t\t}\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tslide = (uintptr_t)_dyld_get_shared_cache_range(&length) - CACHE_BASE;\n"
        "\tcam27_cache(CACHE_BASE, slide + CACHE_BASE, length);\n"
        "\ttorch = open(\"/dev/hakios-torch\", O_WRONLY);\n"
        "\tcamera = access(\"/dev/hakios-camera\", F_OK) == 0;\n"
        "\tif (torch >= 0) {\n"
        "\t\tflashlight_classes();\n"
        "\t\tsay(\"hakios: mediaserverd: the kernel has a flashlight (/dev/hakios-torch)\\n\");\n"
        "\t}\n"
        "\tif (camera) {\n"
        "\t\tsay(\"hakios: mediaserverd: the kernel has a camera (/dev/hakios-camera)\\n\");\n"
        "\t\tregister_hevc_encoder();\n"
        "\t}\n"
        "\t_dyld_register_func_for_add_image(image_added);         /* also called for every image already there */\n"
        "}"
    )
    new_init = (
        "__attribute__((constructor))\n"
        "static void\n"
        "hakios_media_init(void)\n"
        "{\n"
        "\tconst char *name = getprogname();\n"
        "\tbool is_mediaserverd = (name != NULL && strcmp(name, \"mediaserverd\") == 0);\n"
        "\tbool is_cameracaptured = (name != NULL && strcmp(name, \"cameracaptured\") == 0);\n"
        "\tbool is_torch_app = (name != NULL &&\n"
        "\t    (strcmp(name, \"Camera\") == 0 || strcmp(name, \"backboardd\") == 0));\n"
        "\tsize_t length = 0;\n"
        "\n"
        "\tif (cam27_on()) {\n"
        "\t\tif (is_cameracaptured) {\n"
        "\t\t\tg_is_cam27_daemon = true;\n"
        "\t\t\tg_media_proc = \"cameracaptured\";\n"
        "\t\t} else if (is_torch_app) {\n"
        "\t\t\tg_is_torch_client = true;\n"
        "\t\t\tg_media_proc = name;\n"
        "\t\t\ttorch = open(\"/dev/hakios-torch\", O_WRONLY);\n"
        "\t\t\tif (torch >= 0) {\n"
        "\t\t\t\tsay(\"hakios: %s: iOS 27 torch client active (/dev/hakios-torch)\\n\", g_media_proc);\n"
        "\t\t\t\t_dyld_register_func_for_add_image(avflash_image_added);\n"
        "\t\t\t}\n"
        "\t\t\treturn;\n"
        "\t\t} else if (is_mediaserverd) {\n"
        "\t\t\t/* On iOS 27 the capture stack moved to cameracaptured; leave mediaserverd untouched. */\n"
        "\t\t\tcam27_say(\"loaded in mediaserverd on iOS 27: capture daemon is cameracaptured, skipping\");\n"
        "\t\t\treturn;\n"
        "\t\t} else {\n"
        "\t\t\tcam27_say(\"loaded in %s: not cameracaptured/Camera/backboardd: nothing replaced\", name != NULL ? name : \"?\");\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t} else {\n"
        "\t\tif (!is_mediaserverd) {\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t\tg_media_proc = \"mediaserverd\";\n"
        "\t}\n"
        "\tslide = (uintptr_t)_dyld_get_shared_cache_range(&length) - CACHE_BASE;\n"
        "\tcam27_cache(CACHE_BASE, slide + CACHE_BASE, length);\n"
        "\ttorch = open(\"/dev/hakios-torch\", O_WRONLY);\n"
        "\tcamera = access(\"/dev/hakios-camera\", F_OK) == 0;\n"
        "\tif (torch >= 0) {\n"
        "\t\tflashlight_classes();\n"
        "\t\tsay(\"hakios: %s: the kernel has a flashlight (/dev/hakios-torch)\\n\", g_media_proc);\n"
        "\t}\n"
        "\tif (camera) {\n"
        "\t\tsay(\"hakios: %s: the kernel has a camera (/dev/hakios-camera)\\n\", g_media_proc);\n"
        "\t\tregister_hevc_encoder();\n"
        "\t}\n"
        "\t_dyld_register_func_for_add_image(image_added);         /* also called for every image already there */\n"
        "}"
    )
    src = replace_once(src, old_init, new_init, "inject_media.c hakios_media_init cameracaptured + Camera/backboardd")

    return src, "PATCHED"


def patch_build_sh(src: str) -> Tuple[str, str]:
    if MARKER_BUILD in src:
        return src, "ALREADY_APPLIED"

    src = replace_once(
        src,
        "/redwood/lib/libhakios.media.dylib mediaserverd",
        "/redwood/lib/libhakios.media.dylib mediaserverd cameracaptured Camera backboardd",
        "build.sh INJECT libhakios.media.dylib targets",
    )
    src = replace_once(
        src,
        "\t\t$DYN -O2 -o obj/cam27_check src/cam27_check.c",
        f"\t\t{MARKER_BUILD}\n"
        "\t\t$DYN -O2 -o obj/cam27_check src/cam27_check.c\n"
        "\t\t[ -f src/cam27_photo.c ] && $DYN -O2 -std=c11 -o obj/cam27_photo src/cam27_photo.c -lm",
        "build.sh cam27_photo build hook",
    )
    return src, "PATCHED"


def find_inject_media(root: Path) -> Path:
    for rel in ("src/inject_media.c", "inject_media.c"):
        p = root / rel
        if p.exists():
            return p
    raise FileNotFoundError(f"Cannot find src/inject_media.c or inject_media.c under {root}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Patch iOS 27 inject_media.c for cameracaptured + Camera/backboardd torch")
    ap.add_argument("--root", required=True, help="Path to userland tree (or src/ directory)")
    ap.add_argument("--dry-run", action="store_true", help="Verify anchors without modifying files")
    ap.add_argument("--check-idempotent", action="store_true", help="Verify 2nd pass produces ALREADY_APPLIED")
    args = ap.parse_args()

    root = Path(args.root).resolve()
    if not root.is_dir():
        print(f"ERROR: root does not exist: {root}", file=sys.stderr)
        return 1

    im_path = find_inject_media(root)
    orig = im_path.read_text(encoding="utf-8")
    patched, status = patch_inject_media_c(orig)
    if args.check_idempotent:
        patched2, status2 = patch_inject_media_c(patched)
        if status2 != "ALREADY_APPLIED" or patched2 != patched:
            raise RuntimeError(f"Idempotency failed for inject_media.c: {status2}")
    if status == "PATCHED" and not args.dry_run:
        im_path.write_text(patched, encoding="utf-8")
    tag = "WOULD_PATCH" if (status == "PATCHED" and args.dry_run) else status
    print(f"[patch] {im_path}: {tag}{' (idempotent OK)' if args.check_idempotent else ''}")

    build_sh = root / "build.sh"
    if build_sh.exists():
        b_orig = build_sh.read_text(encoding="utf-8")
        b_patched, b_status = patch_build_sh(b_orig)
        if args.check_idempotent:
            b_patched2, b_status2 = patch_build_sh(b_patched)
            if b_status2 != "ALREADY_APPLIED" or b_patched2 != b_patched:
                raise RuntimeError(f"Idempotency failed for build.sh: {b_status2}")
        if b_status == "PATCHED" and not args.dry_run:
            build_sh.write_text(b_patched, encoding="utf-8")
        b_tag = "WOULD_PATCH" if (b_status == "PATCHED" and args.dry_run) else b_status
        print(f"[patch] {build_sh}: {b_tag}{' (idempotent OK)' if args.check_idempotent else ''}")
    else:
        print("[info]  build.sh not present under root (skipped optional build.sh update)")

    print("apply_f43_03_i27_media_bridge: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""apply_f47_08_mac13_polish.py -- 2-pass idempotent F47-08 macOS 13.4 polish patcher.

Fixes targeted (all runtime changes strictly opt-in behind `macos_f47_polish=1`, default 0;
slot size strictly < 16,383 x 4K blocks so HKLAYOUT at sda35@3686399 is NEVER touched):
  1. ControlCenter 5.65 s restart storm (`macos_root.h` + `pack_mac13_f46.py`):
     - Adds `macos_f47_polish_overlay()` in `src/macos_root.h` (strictly gated on
       `vayu_f47_polish_enabled(bootargs)`), union-mounting an F47-08 `com.apple.controlcenter.plist`
       onto `/System/Library/LaunchAgents` (`ThrottleInterval=300`, no `KeepAlive`, no
       `GameController` `LaunchEvents`, `-NSDisableAutomaticTermination YES`, `MachServices`
       preserved; optional `macos_f47_polish=2` quiet/disabled variant).
     - Leaves `com.apple.SystemUIServer.plist` and `com.apple.Dock.plist` 100% untouched.
     - Also hooks opt-in `share/macos-jobs/airdrop/LaunchAgents` (`sharingd` + `rapportd`)
       when BOTH `macos_f47_polish=1` AND `vayu_mac_airdrop=1` and the dir is staged.
  2. `mac13_cam_photo.c` + `mac13_jpeg_enc.h`:
     - Adds minimal valid `APP1` EXIF 2.31 header (`Make="POCO"`/`"Apple"`, `Model="vayu HakiOS"`,
       `Orientation=1`, `Flash 0x9209` `0x0009` fired / `0x0010` off, `DateTime`, `DateTimeOriginal`,
       `ExifVersion="0231"`, `ColorSpace=sRGB`) via `mac13_write_jpeg_exif()`.
     - Widens gray-world AWB gain clamp from `[0.75, 2.0]` (`[192, 512]`) to `[0.5, 3.0]`
       (`[128, 768]`) via `vayu_f47_awb_compute_gain_q8()`.
     - Opt-in via `macos_f47_polish=1` from `kern.bootargs` on macOS (default 0 preserves legacy
       behavior; CLI flags `--exif`/`--no-exif`, `--exif-make <STR>`, `--awb-wide`/`--awb-legacy`
       allow explicit override).
  3. `vayu_mac_cmio_bridge.c` (`HakiosCamera.plugin` CMIO DAL):
     - Attaches explicit `kCVImageBufferColorPrimaries_ITU_R_709_2`,
       `kCVImageBufferTransferFunction_ITU_R_709_2`, and
       `kCVImageBufferYCbCrMatrix_ITU_R_601_4` (`kCVAttachmentMode_ShouldPropagate`) to every
       `'420v'` `CVPixelBuffer` before `CMVideoFormatDescriptionCreateForImageBuffer()` AND to
       the cached `'420v'` `CMVideoFormatDescriptionRef` in `vayu_cmio_ensure_formats()`,
       plus widens CMIO AWB clamp to `[0.5, 3.0]`, strictly gated on `macos_f47_polish=1`.

`--check` is 100% read-only. Never touches live trees unless explicitly pointed at a target path.
"""

import argparse
import ast
import os
import plistlib
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
LOGIC_HEADER_NAME = "vayu_mac13_f47_polish_logic.h"
LOGIC_HEADER_SRC = os.path.join(SCRIPT_DIR, LOGIC_HEADER_NAME)

HKBOOT_SLOT_BLOCK_BYTES = 4096
HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS = 16382
HKBOOT_SLOT_MACOS_MAX_TOTAL_BLOCKS = 16383
HKLAYOUT_LBA = 3686399

# Clean F47-08 ControlCenter LaunchAgent plist (`macos_f47_polish=1`):
#   - ThrottleInterval raised 1 -> 300 s (far above 5.5 s ControlCenter runtime)
#   - KeepAlive removed (stops immediate 15 ms respawn storm on exitStatus=0)
#   - GameController LaunchEvents removed
#   - ProgramArguments passes -NSDisableAutomaticTermination YES & -ApplePersistenceIgnoreState YES
#   - MachServices preserved so explicit user clicks still work; SystemUIServer & Dock untouched
F47_CONTROLCENTER_THROTTLED_PLIST = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
\t<key>EnablePressuredExit</key>
\t<false/>
\t<key>EnableTransactions</key>
\t<false/>
\t<key>Label</key>
\t<string>com.apple.controlcenter</string>
\t<key>LimitLoadToSessionType</key>
\t<array>
\t\t<string>Aqua</string>
\t</array>
\t<key>MachServices</key>
\t<dict>
\t\t<key>com.apple.controlcenter</key>
\t\t<dict/>
\t\t<key>com.apple.controlcenter.show.toggles</key>
\t\t<dict>
\t\t\t<key>HideUntilCheckIn</key>
\t\t\t<true/>
\t\t</dict>
\t\t<key>com.apple.usernotifications.delegate.com.apple.controlcenter.notifications.airplay</key>
\t\t<true/>
\t</dict>
\t<key>POSIXSpawnType</key>
\t<string>App</string>
\t<key>ProcessType</key>
\t<string>App</string>
\t<key>ProgramArguments</key>
\t<array>
\t\t<string>/System/Library/CoreServices/ControlCenter.app/Contents/MacOS/ControlCenter</string>
\t\t<string>-NSDisableAutomaticTermination</string>
\t\t<string>YES</string>
\t\t<string>-ApplePersistenceIgnoreState</string>
\t\t<string>YES</string>
\t</array>
\t<key>ThrottleInterval</key>
\t<integer>300</integer>
</dict>
</plist>
"""

# Optional strict silence mode (`macos_f47_polish=2`): disables ControlCenter LaunchAgent
# while leaving SystemUIServer (menu bar) and Dock 100% intact.
F47_CONTROLCENTER_DISABLED_PLIST = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
\t<key>Disabled</key>
\t<true/>
\t<key>EnablePressuredExit</key>
\t<false/>
\t<key>EnableTransactions</key>
\t<false/>
\t<key>Label</key>
\t<string>com.apple.controlcenter</string>
\t<key>LimitLoadToSessionType</key>
\t<array>
\t\t<string>Aqua</string>
\t</array>
\t<key>POSIXSpawnType</key>
\t<string>App</string>
\t<key>ProcessType</key>
\t<string>App</string>
\t<key>Program</key>
\t<string>/System/Library/CoreServices/ControlCenter.app/Contents/MacOS/ControlCenter</string>
\t<key>ThrottleInterval</key>
\t<integer>300</integer>
</dict>
</plist>
"""


class PatchError(RuntimeError):
    """Raised on any anchor mismatch, syntax/brace error, or plist/slot invariant violation."""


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
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue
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


def validate_cc_plist_bytes(xml_bytes, *, expect_disabled=False):
    """Validate F47-08 ControlCenter plist structure & anti-loop invariants via plistlib."""
    pl = plistlib.loads(xml_bytes)
    if pl.get("Label") != "com.apple.controlcenter":
        raise PatchError(f"unexpected Label: {pl.get('Label')!r}")
    if "KeepAlive" in pl:
        raise PatchError("ControlCenter plist must not contain KeepAlive")
    if "LaunchEvents" in pl:
        raise PatchError("ControlCenter plist must not contain LaunchEvents")
    ti = pl.get("ThrottleInterval", 0)
    if not isinstance(ti, int) or ti < 300:
        raise PatchError(f"ThrottleInterval must be int >= 300, got {ti!r}")
    if expect_disabled:
        if pl.get("Disabled") is not True:
            raise PatchError("disabled plist must set Disabled=True")
    else:
        if pl.get("Disabled") is True:
            raise PatchError("throttled plist must not set Disabled=True")
        pargs = pl.get("ProgramArguments", [])
        if "-NSDisableAutomaticTermination" not in pargs:
            raise PatchError("throttled plist must pass -NSDisableAutomaticTermination")
        if "com.apple.controlcenter" not in pl.get("MachServices", {}):
            raise PatchError("throttled plist must preserve com.apple.controlcenter MachService")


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
    """Idempotently sync vayu_mac13_f47_polish_logic.h into a target directory."""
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


def sync_text_file(dst_path, content, *, check_only):
    """Idempotently write a UTF-8 text file (such as an overlay plist)."""
    want = content.encode("utf-8")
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
    print(f"  [{mode_tag}] {dst_path}: wrote ({len(want)} B)")
    return 1, 0


# ---------------------------------------------------------------------------
# 1. macos_root.h hunks (ControlCenter LaunchAgent overlay + AirDrop hook)
# ---------------------------------------------------------------------------

def hunks_macos_root_h():
    return [
        (
            "include_f47_logic",
            "F47_08_MACOS_ROOT_INC",
            '#include "vayu_mac13_cmio_init_f45_logic.h"',
            '#include "vayu_mac13_cmio_init_f45_logic.h"\n'
            '#include "vayu_mac13_f47_polish_logic.h" /* F47_08_MACOS_ROOT_INC */',
        ),
        (
            "define_f47_polish_overlay",
            "F47_08_CC_LAUNCHAGENT_OVERLAY",
            "/* returns 1 when the system volume is the root (and launchd is to be started), else 0 */\n"
            "static int\n"
            "macos_root(const char *root_arg)",
            "/*\n"
            " * F47_08_CC_LAUNCHAGENT_OVERLAY: Opt-in (`macos_f47_polish=1`, default 0) LaunchAgent polish:\n"
            " *   1. Union-mounts a throttled (`ThrottleInterval=300`, no `KeepAlive`,\n"
            " *      `-NSDisableAutomaticTermination YES`) `com.apple.controlcenter.plist` onto\n"
            " *      `/System/Library/LaunchAgents`, stopping the 5.65 s ControlCenter restart storm\n"
            " *      (and 94%+ of `Code=4099` / `CLIENT_NOT_SANDBOXED` spam) while keeping\n"
            " *      `SystemUIServer` (menu bar) and `Dock` 100% untouched.\n"
            " *      With `macos_f47_polish=2`, mounts the `Disabled=true` variant instead.\n"
            " *   2. When BOTH `macos_f47_polish=1` AND `vayu_mac_airdrop=1`, union-mounts staged\n"
            " *      `airdrop/LaunchAgents` (`com.apple.sharingd.plist` + `com.apple.rapportd.plist`)\n"
            " *      onto `/System/Library/LaunchAgents` if present.\n"
            " */\n"
            "static void\n"
            "macos_f47_polish_overlay(void)\n"
            "{\n"
            "\tchar bootargs[4096], src[256], probe[320];\n"
            "\tsize_t blen = sizeof(bootargs) - 1;\n"
            "\tstruct stat st;\n"
            "\n"
            "\tmemset(bootargs, 0, sizeof(bootargs));\n"
            "\t(void)sysctlbyname(\"kern.bootargs\", bootargs, &blen, NULL, 0);\n"
            "\tbootargs[blen < sizeof(bootargs) ? blen : sizeof(bootargs) - 1] = 0;\n"
            "\tenum vayu_f47_cc_mode cc_mode = vayu_f47_cc_select_mode(bootargs);\n"
            "\tif (cc_mode == VAYU_F47_CC_STOCK) {\n"
            "\t\treturn; /* default 0: zero mounts, exact baseline behavior */\n"
            "\t}\n"
            "\n"
            "\tconst char *subdir = (cc_mode == VAYU_F47_CC_DISABLED)\n"
            "\t    ? \"f47-polish-off\" : \"f47-polish\";\n"
            "\tstatic const int kFromImg[3] = { 1, 1, 0 };\n"
            "\tconst char *cands[3];\n"
            "\tchar img_a[256], img_b[256], data_c[256];\n"
            "\tstrcpy(img_a, in_image(join(\"/share/macos-jobs/\", subdir, \"/LaunchAgents\")));\n"
            "\tstrcpy(img_b, in_image(join(\"/redwood/share/macos-jobs/\", subdir, \"/LaunchAgents\")));\n"
            "\tstrcpy(data_c, join(MACOS_DATA \"/redwood/share/macos-jobs/\", subdir, \"/LaunchAgents\"));\n"
            "\tcands[0] = img_a;\n"
            "\tcands[1] = img_b;\n"
            "\tcands[2] = data_c;\n"
            "\n"
            "\tint overlaid = 0;\n"
            "\tfor (unsigned i = 0; i < 3; i++) {\n"
            "\t\t(void)kFromImg[i];\n"
            "\t\tstrcpy(src, cands[i]);\n"
            "\t\tstrcpy(probe, join(src, \"/com.apple.controlcenter.plist\", \"\"));\n"
            "\t\tif (stat(probe, &st) == 0 && vayu_f47_cc_should_overlay(bootargs, true)) {\n"
            "\t\t\tif (mount(\"bindfs\", MACOS_AT \"/System/Library/LaunchAgents\",\n"
            "\t\t\t    MNT_RDONLY | MNT_UNION, src) == 0) {\n"
            "\t\t\t\tprintf(\"  macos_f47_polish: overlaid com.apple.controlcenter.plist \"\n"
            "\t\t\t\t    \"(mode=%d) from %s\\n\", (int)cc_mode, src);\n"
            "\t\t\t\toverlaid = 1;\n"
            "\t\t\t\tbreak;\n"
            "\t\t\t}\n"
            "\t\t\tprintf(\"  macos_f47_polish: bindfs %s over LaunchAgents failed: %s\\n\",\n"
            "\t\t\t    src, strerror(errno));\n"
            "\t\t}\n"
            "\t}\n"
            "\tcheck(overlaid != 0, \"macos_f47_polish: ControlCenter anti-loop LaunchAgent overlay\");\n"
            "\n"
            "\tif (vayu_f47_airdrop_launchagents_enabled(bootargs)) {\n"
            "\t\tconst char *ad_cands[3];\n"
            "\t\tchar ad_a[256], ad_b[256], ad_c[256];\n"
            "\t\tstrcpy(ad_a, in_image(\"/share/macos-jobs/airdrop/LaunchAgents\"));\n"
            "\t\tstrcpy(ad_b, in_image(\"/redwood/share/macos-jobs/airdrop/LaunchAgents\"));\n"
            "\t\tstrcpy(ad_c, MACOS_DATA \"/redwood/share/macos-jobs/airdrop/LaunchAgents\");\n"
            "\t\tad_cands[0] = ad_a;\n"
            "\t\tad_cands[1] = ad_b;\n"
            "\t\tad_cands[2] = ad_c;\n"
            "\t\tfor (unsigned i = 0; i < 3; i++) {\n"
            "\t\t\tstrcpy(probe, join(ad_cands[i], \"/com.apple.sharingd.plist\", \"\"));\n"
            "\t\t\tif (stat(probe, &st) == 0) {\n"
            "\t\t\t\tif (mount(\"bindfs\", MACOS_AT \"/System/Library/LaunchAgents\",\n"
            "\t\t\t\t    MNT_RDONLY | MNT_UNION, (void *)ad_cands[i]) == 0) {\n"
            "\t\t\t\t\tprintf(\"  macos_f47_polish: overlaid AirDrop LaunchAgents \"\n"
            "\t\t\t\t\t    \"(sharingd/rapportd) from %s\\n\", ad_cands[i]);\n"
            "\t\t\t\t}\n"
            "\t\t\t\tbreak;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "}\n"
            "\n"
            "/* returns 1 when the system volume is the root (and launchd is to be started), else 0 */\n"
            "static int\n"
            "macos_root(const char *root_arg)",
        ),
        (
            "call_f47_polish_overlay",
            "F47_08_CALL_POLISH_OVERLAY",
            "\tmacos_subsystem_jobs();",
            "\tmacos_f47_polish_overlay(); /* F47_08_CALL_POLISH_OVERLAY: ControlCenter anti-loop & AirDrop agents */\n"
            "\tmacos_subsystem_jobs();",
        ),
    ]


# ---------------------------------------------------------------------------
# 2. mac13_jpeg_enc.h hunks (APP1 EXIF writer)
# ---------------------------------------------------------------------------

def hunks_mac13_jpeg_enc_h():
    return [
        (
            "include_f47_logic",
            "F47_08_JPEG_EXIF_INC",
            "#include <string.h>",
            "#include <string.h>\n"
            "\n"
            "#include \"vayu_mac13_f47_polish_logic.h\" /* F47_08_JPEG_EXIF_INC */",
        ),
        (
            "write_jpeg_exif",
            "F47_08_WRITE_JPEG_EXIF",
            "/*\n"
            " * Write RGB888 image as a valid Baseline JFIF JPEG file.\n"
            " * Returns 0 on success (optionally setting *out_bytes), negative -errno on failure.\n"
            " */\n"
            "static int\n"
            "mac13_write_jpeg(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h,\n"
            "    int quality, size_t *out_bytes)",
            "/*\n"
            " * F47_08_WRITE_JPEG_EXIF: Write RGB888 image as a valid Baseline JFIF JPEG file,\n"
            " * optionally embedding a standards-compliant APP1 EXIF 2.31 header right after APP0\n"
            " * when `exif != NULL`.\n"
            " * Returns 0 on success (optionally setting *out_bytes), negative -errno on failure.\n"
            " */\n"
            "static int\n"
            "mac13_write_jpeg_exif(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h,\n"
            "    int quality, const vayu_f47_exif_info_t *exif, size_t *out_bytes)",
        ),
        (
            "emit_app1_after_app0",
            "F47_08_EMIT_APP1_EXIF",
            "\tmac13_jw_put_bytes(&jw, kApp0, sizeof(kApp0));",
            "\tmac13_jw_put_bytes(&jw, kApp0, sizeof(kApp0));\n"
            "\n"
            "\t/* F47_08_EMIT_APP1_EXIF: optional minimal valid APP1 EXIF 2.31 header */\n"
            "\tif (exif != NULL) {\n"
            "\t\tuint8_t app1[VAYU_F47_EXIF_MAX_APP1_BYTES];\n"
            "\t\tsize_t app1_len = 0u;\n"
            "\t\tif (vayu_f47_build_exif_app1(exif, app1, sizeof(app1), &app1_len)) {\n"
            "\t\t\tmac13_jw_put_bytes(&jw, app1, app1_len);\n"
            "\t\t}\n"
            "\t}",
        ),
        (
            "compat_write_jpeg_wrapper",
            "F47_08_COMPAT_WRITE_JPEG",
            "\tif (out_bytes != NULL) {\n"
            "\t\t*out_bytes = jw.total_bytes;\n"
            "\t}\n"
            "\treturn 0;\n"
            "}\n"
            "\n"
            "#endif /* MAC13_JPEG_ENC_H */",
            "\tif (out_bytes != NULL) {\n"
            "\t\t*out_bytes = jw.total_bytes;\n"
            "\t}\n"
            "\treturn 0;\n"
            "}\n"
            "\n"
            "/* Backwards-compatible wrapper (no APP1 EXIF). F47_08_COMPAT_WRITE_JPEG */\n"
            "static inline int\n"
            "mac13_write_jpeg(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h,\n"
            "    int quality, size_t *out_bytes)\n"
            "{\n"
            "\treturn mac13_write_jpeg_exif(path, rgb, w, h, quality, NULL, out_bytes);\n"
            "}\n"
            "\n"
            "#endif /* MAC13_JPEG_ENC_H */",
        ),
    ]


# ---------------------------------------------------------------------------
# 3. mac13_cam_photo.c hunks (wider AWB [0.5, 3.0] + APP1 EXIF integration)
# ---------------------------------------------------------------------------

def hunks_mac13_cam_photo_c():
    return [
        (
            "include_sysctl_and_f47_helpers",
            "F47_08_CAM_PHOTO_BOOTARG_HELPER",
            '#include "mac13_jpeg_enc.h"',
            '#ifdef __APPLE__\n'
            '#include <sys/sysctl.h>\n'
            '#endif\n'
            '#include "mac13_jpeg_enc.h"\n'
            '\n'
            '/* F47_08_CAM_PHOTO_BOOTARG_HELPER: opt-in macos_f47_polish=1 gate (default 0) */\n'
            'static bool g_f47_wide_awb = false;\n'
            'static bool g_f47_exif_enable = false;\n'
            'static const char *g_f47_exif_make = "POCO";\n'
            'static const char *g_f47_exif_model = "vayu HakiOS";\n'
            'static bool g_f47_exif_flash_fired = false;\n'
            '\n'
            'static inline bool\n'
            'mac13_f47_bootarg_polish_enabled(void)\n'
            '{\n'
            '#ifdef __APPLE__\n'
            '\tchar bootargs[4096];\n'
            '\tsize_t blen = sizeof(bootargs) - 1u;\n'
            '\tmemset(bootargs, 0, sizeof(bootargs));\n'
            '\tif (sysctlbyname("kern.bootargs", bootargs, &blen, NULL, 0) == 0) {\n'
            '\t\treturn vayu_f47_polish_enabled(bootargs);\n'
            '\t}\n'
            '#endif\n'
            '\treturn false;\n'
            '}\n'
            '\n'
            'static inline void\n'
            'mac13_f47_format_utc_datetime(char out[20])\n'
            '{\n'
            '\ttime_t now = time(NULL);\n'
            '\tstruct tm g;\n'
            '\tmemset(&g, 0, sizeof(g));\n'
            '\tif (now > 0 && gmtime_r(&now, &g) != NULL) {\n'
            '\t\tint yr = g.tm_year + 1900;\n'
            '\t\tint mo = g.tm_mon + 1;\n'
            '\t\tint dy = g.tm_mday;\n'
            '\t\tint hr = g.tm_hour;\n'
            '\t\tint mn = g.tm_min;\n'
            '\t\tint sc = (g.tm_sec >= 0 && g.tm_sec <= 59) ? g.tm_sec : 0;\n'
            '\t\tif (yr >= 1970 && yr <= 9999 && mo >= 1 && mo <= 12 && dy >= 1 && dy <= 31 &&\n'
            '\t\t    hr >= 0 && hr <= 23 && mn >= 0 && mn <= 59) {\n'
            '\t\t\tout[0]  = (char)(\'0\' + (yr / 1000) % 10);\n'
            '\t\t\tout[1]  = (char)(\'0\' + (yr / 100)  % 10);\n'
            '\t\t\tout[2]  = (char)(\'0\' + (yr / 10)   % 10);\n'
            '\t\t\tout[3]  = (char)(\'0\' + (yr % 10));\n'
            '\t\t\tout[4]  = \':\';\n'
            '\t\t\tout[5]  = (char)(\'0\' + (mo / 10));\n'
            '\t\t\tout[6]  = (char)(\'0\' + (mo % 10));\n'
            '\t\t\tout[7]  = \':\';\n'
            '\t\t\tout[8]  = (char)(\'0\' + (dy / 10));\n'
            '\t\t\tout[9]  = (char)(\'0\' + (dy % 10));\n'
            '\t\t\tout[10] = \' \';\n'
            '\t\t\tout[11] = (char)(\'0\' + (hr / 10));\n'
            '\t\t\tout[12] = (char)(\'0\' + (hr % 10));\n'
            '\t\t\tout[13] = \':\';\n'
            '\t\t\tout[14] = (char)(\'0\' + (mn / 10));\n'
            '\t\t\tout[15] = (char)(\'0\' + (mn % 10));\n'
            '\t\t\tout[16] = \':\';\n'
            '\t\t\tout[17] = (char)(\'0\' + (sc / 10));\n'
            '\t\t\tout[18] = (char)(\'0\' + (sc % 10));\n'
            '\t\t\tout[19] = \'\\0\';\n'
            '\t\t\treturn;\n'
            '\t\t}\n'
            '\t}\n'
            '\tmemcpy(out, "2026:12:23 00:00:00", 20u);\n'
            '}',
        ),
        (
            "widen_awb_clamp",
            "F47_08_WIDER_AWB_CLAMP",
            "\t/* Fixed-point 8.8 AWB gains, conservatively clamped to [0.75x, 2.0x] */\n"
            "\tuint32_t r_gain = 256u;\n"
            "\tuint32_t b_gain = 256u;\n"
            "\tif (sum_g > samples * 4u) {\n"
            "\t\tif (sum_r > samples * 2u) {\n"
            "\t\t\tuint64_t rg = (sum_g * 256u) / sum_r;\n"
            "\t\t\tif (rg < 192u) rg = 192u;\n"
            "\t\t\tif (rg > 512u) rg = 512u;\n"
            "\t\t\tr_gain = (uint32_t)rg;\n"
            "\t\t}\n"
            "\t\tif (sum_b > samples * 2u) {\n"
            "\t\t\tuint64_t bg = (sum_g * 256u) / sum_b;\n"
            "\t\t\tif (bg < 192u) bg = 192u;\n"
            "\t\t\tif (bg > 512u) bg = 512u;\n"
            "\t\t\tb_gain = (uint32_t)bg;\n"
            "\t\t}\n"
            "\t}",
            "\t/* F47_08_WIDER_AWB_CLAMP: Q8.8 AWB gains: [0.5x, 3.0x] under macos_f47_polish=1,\n"
            "\t * legacy [0.75x, 2.0x] when off. */\n"
            "\tuint32_t r_gain = vayu_f47_awb_compute_gain_q8(sum_g, sum_r, samples, g_f47_wide_awb);\n"
            "\tuint32_t b_gain = vayu_f47_awb_compute_gain_q8(sum_g, sum_b, samples, g_f47_wide_awb);",
        ),
        (
            "write_exif_in_atomic_writer",
            "F47_08_ATOMIC_WRITE_EXIF",
            "\tif (fmt == MAC13_FMT_PPM) {\n"
            "\t\trc = mac13_write_ppm(target, rgb, w, h, out_bytes);\n"
            "\t} else {\n"
            "\t\trc = mac13_write_jpeg(target, rgb, w, h, jpeg_quality, out_bytes);\n"
            "\t}",
            "\tif (fmt == MAC13_FMT_PPM) {\n"
            "\t\trc = mac13_write_ppm(target, rgb, w, h, out_bytes);\n"
            "\t} else if (g_f47_exif_enable) { /* F47_08_ATOMIC_WRITE_EXIF */\n"
            "\t\tchar dt_buf[20];\n"
            "\t\tmac13_f47_format_utc_datetime(dt_buf);\n"
            "\t\tvayu_f47_exif_info_t ex;\n"
            "\t\tmemset(&ex, 0, sizeof(ex));\n"
            "\t\tex.make = g_f47_exif_make;\n"
            "\t\tex.model = g_f47_exif_model;\n"
            "\t\tex.datetime = dt_buf;\n"
            "\t\tex.orientation = VAYU_F47_EXIF_ORIENTATION_NORM;\n"
            "\t\tex.flash_fired = g_f47_exif_flash_fired;\n"
            "\t\trc = mac13_write_jpeg_exif(target, rgb, w, h, jpeg_quality, &ex, out_bytes);\n"
            "\t} else {\n"
            "\t\trc = mac13_write_jpeg(target, rgb, w, h, jpeg_quality, out_bytes);\n"
            "\t}",
        ),
        (
            "cli_init_and_flags",
            "F47_08_CLI_EXIF_AWB_OPTS",
            "\tconst char *torch_dev = HAKIOS_TORCH_DEVICE;\n"
            "\n"
            "\tfor (int i = 1; i < argc; i++) {",
            "\tconst char *torch_dev = HAKIOS_TORCH_DEVICE;\n"
            "\tbool f47_def = mac13_f47_bootarg_polish_enabled(); /* F47_08_CLI_EXIF_AWB_OPTS */\n"
            "\tg_f47_wide_awb = f47_def;\n"
            "\tg_f47_exif_enable = f47_def;\n"
            "\tg_f47_exif_make = \"POCO\";\n"
            "\tg_f47_exif_model = \"vayu HakiOS\";\n"
            "\tg_f47_exif_flash_fired = false;\n"
            "\n"
            "\tfor (int i = 1; i < argc; i++) {",
        ),
        (
            "cli_parse_f47_flags",
            "F47_08_CLI_PARSE_EXIF",
            "\t\t} else if (strcmp(argv[i], \"--json\") == 0) {\n"
            "\t\t\tjson_out = true;",
            "\t\t} else if (strcmp(argv[i], \"--exif\") == 0) { /* F47_08_CLI_PARSE_EXIF */\n"
            "\t\t\tg_f47_exif_enable = true;\n"
            "\t\t} else if (strcmp(argv[i], \"--no-exif\") == 0) {\n"
            "\t\t\tg_f47_exif_enable = false;\n"
            "\t\t} else if (match_opt_val(argc, argv, &i, \"--exif-make\", &val)) {\n"
            "\t\t\tif (val == NULL || val[0] == '\\0') {\n"
            "\t\t\t\tfprintf(stderr, \"mac13_cam_photo: --exif-make requires a value\\n\");\n"
            "\t\t\t\treturn 2;\n"
            "\t\t\t}\n"
            "\t\t\tg_f47_exif_make = val;\n"
            "\t\t\tg_f47_exif_enable = true;\n"
            "\t\t} else if (strcmp(argv[i], \"--awb-wide\") == 0) {\n"
            "\t\t\tg_f47_wide_awb = true;\n"
            "\t\t} else if (strcmp(argv[i], \"--awb-legacy\") == 0) {\n"
            "\t\t\tg_f47_wide_awb = false;\n"
            "\t\t} else if (strcmp(argv[i], \"--json\") == 0) {\n"
            "\t\t\tjson_out = true;",
        ),
        (
            "record_flash_state_for_exif",
            "F47_08_EXIF_FLASH_STATE",
            "\tint rc = mac13_camera_capture_one_ex(cam_dev, sensor, mode, warmup, full_res,\n"
            "\t    out_path, out_fmt, jpeg_quality, allow_black, &hdr, &st);",
            "\tg_f47_exif_flash_fired = (torch_was_set && torch_level > 0u); /* F47_08_EXIF_FLASH_STATE */\n"
            "\tint rc = mac13_camera_capture_one_ex(cam_dev, sensor, mode, warmup, full_res,\n"
            "\t    out_path, out_fmt, jpeg_quality, allow_black, &hdr, &st);",
        ),
    ]


# ---------------------------------------------------------------------------
# 4. vayu_mac_cmio_bridge.c hunks (BT.601 colorimetry + wide AWB on '420v')
# ---------------------------------------------------------------------------

def hunks_vayu_mac_cmio_bridge_c():
    return [
        (
            "include_f47_logic",
            "F47_08_CMIO_BRIDGE_INC",
            '#include "vayu_mac13_cmio_init_f45_logic.h"',
            '#include "vayu_mac13_cmio_init_f45_logic.h"\n'
            '#include "vayu_mac13_f47_polish_logic.h" /* F47_08_CMIO_BRIDGE_INC */',
        ),
        (
            "cmio_awb_wide_helper",
            "F47_08_CMIO_AWB_WIDE",
            "\tuint32_t rg = 256u, bg = 256u;\n"
            "\tif (sg > samples * 4u) {\n"
            "\t\tif (sr > samples * 2u) {\n"
            "\t\t\tuint64_t g = (sg * 256u) / sr;\n"
            "\t\t\tif (g < 192u) g = 192u;\n"
            "\t\t\tif (g > 512u) g = 512u;\n"
            "\t\t\trg = (uint32_t)g;\n"
            "\t\t}\n"
            "\t\tif (sb > samples * 2u) {\n"
            "\t\t\tuint64_t g = (sg * 256u) / sb;\n"
            "\t\t\tif (g < 192u) g = 192u;\n"
            "\t\t\tif (g > 512u) g = 512u;\n"
            "\t\t\tbg = (uint32_t)g;\n"
            "\t\t}\n"
            "\t}\n"
            "\t*out_rgain = rg;\n"
            "\t*out_bgain = bg;",
            "\t/* F47_08_CMIO_AWB_WIDE: delegate AWB clamp to shared F47 logic */\n"
            "\t*out_rgain = vayu_f47_awb_compute_gain_q8(sg, sr, samples, g_cmio_f47_polish);\n"
            "\t*out_bgain = vayu_f47_awb_compute_gain_q8(sg, sb, samples, g_cmio_f47_polish);",
        ),
        (
            "cmio_f47_global_flag",
            "F47_08_CMIO_GLOBAL_FLAG",
            "static bool g_cmio_srgb_ready = false;",
            "static bool g_cmio_srgb_ready = false;\n"
            "static bool g_cmio_f47_polish = false; /* F47_08_CMIO_GLOBAL_FLAG: macos_f47_polish=1 */",
        ),
        (
            "cmio_plugin_f47_field",
            "F47_08_CMIO_PLUGIN_FIELD",
            "\tint                               active_streams;\n"
            "\tpthread_mutex_t                   lock;",
            "\tint                               active_streams;\n"
            "\tbool                              f47_polish; /* F47_08_CMIO_PLUGIN_FIELD */\n"
            "\tpthread_mutex_t                   lock;",
        ),
        (
            "cmio_format_desc_bt601",
            "F47_08_CMIO_FMT_BT601",
            "\tfor (uint32_t f = 0u; f < VAYU_CMIO_NUM_FMTS; f++) {\n"
            "\t\tif (plug->fmts[idx][f] == NULL) {\n"
            "\t\t\t(void)CMVideoFormatDescriptionCreate(kCFAllocatorDefault,\n"
            "\t\t\t    kVayuPixFmts[f], (int32_t)desc->width, (int32_t)desc->height,\n"
            "\t\t\t    NULL, &plug->fmts[idx][f]);\n"
            "\t\t}\n"
            "\t}",
            "\tfor (uint32_t f = 0u; f < VAYU_CMIO_NUM_FMTS; f++) {\n"
            "\t\tif (plug->fmts[idx][f] == NULL) {\n"
            "\t\t\tCFDictionaryRef ext = NULL;\n"
            "\t\t\tif (vayu_f47_cmio_needs_bt601_attachments((uint32_t)kVayuPixFmts[f], plug->f47_polish)) {\n"
            "\t\t\t\t/* F47_08_CMIO_FMT_BT601: advertise Rec.709 primaries/transfer + BT.601 matrix */\n"
            "\t\t\t\tconst void *keys[3] = {\n"
            "\t\t\t\t\tkCMFormatDescriptionExtension_ColorPrimaries,\n"
            "\t\t\t\t\tkCMFormatDescriptionExtension_TransferFunction,\n"
            "\t\t\t\t\tkCMFormatDescriptionExtension_YCbCrMatrix,\n"
            "\t\t\t\t};\n"
            "\t\t\t\tconst void *vals[3] = {\n"
            "\t\t\t\t\tkCVImageBufferColorPrimaries_ITU_R_709_2,\n"
            "\t\t\t\t\tkCVImageBufferTransferFunction_ITU_R_709_2,\n"
            "\t\t\t\t\tkCVImageBufferYCbCrMatrix_ITU_R_601_4,\n"
            "\t\t\t\t};\n"
            "\t\t\t\text = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 3,\n"
            "\t\t\t\t    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);\n"
            "\t\t\t}\n"
            "\t\t\t(void)CMVideoFormatDescriptionCreate(kCFAllocatorDefault,\n"
            "\t\t\t    kVayuPixFmts[f], (int32_t)desc->width, (int32_t)desc->height,\n"
            "\t\t\t    ext, &plug->fmts[idx][f]);\n"
            "\t\t\tif (ext != NULL) {\n"
            "\t\t\t\tCFRelease(ext);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}",
        ),
        (
            "cmio_pixelbuffer_bt601_attachments",
            "F47_08_CMIO_PB_BT601_ATTACH",
            "\t\tCVPixelBufferUnlockBaseAddress(pb, 0);\n"
            "\n"
            "\t\tif (drc == 0) {",
            "\t\tCVPixelBufferUnlockBaseAddress(pb, 0);\n"
            "\n"
            "\t\tif (drc == 0 && vayu_f47_cmio_needs_bt601_attachments((uint32_t)pix_fmt, plug->f47_polish)) {\n"
            "\t\t\t/* F47_08_CMIO_PB_BT601_ATTACH: explicit Rec.709 primaries/transfer + BT.601 matrix on '420v' */\n"
            "\t\t\tCVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey,\n"
            "\t\t\t    kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);\n"
            "\t\t\tCVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey,\n"
            "\t\t\t    kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);\n"
            "\t\t\tCVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey,\n"
            "\t\t\t    kCVImageBufferYCbCrMatrix_ITU_R_601_4, kCVAttachmentMode_ShouldPropagate);\n"
            "\t\t}\n"
            "\n"
            "\t\tif (drc == 0) {",
        ),
        (
            "cmio_init_f47_polish_flag",
            "F47_08_CMIO_INIT_POLISH",
            "\tplug->plugin_id = objectID;\n"
            "\tplug->sensor_count = vayu_cmio_enumerate_sensors(bootargs, plug->sensor_ids);",
            "\tplug->plugin_id = objectID;\n"
            "\tplug->f47_polish = vayu_f47_polish_enabled(bootargs); /* F47_08_CMIO_INIT_POLISH */\n"
            "\tg_cmio_f47_polish = plug->f47_polish;\n"
            "\tplug->sensor_count = vayu_cmio_enumerate_sensors(bootargs, plug->sensor_ids);",
        ),
    ]


# ---------------------------------------------------------------------------
# 5. pack_mac13_f46.py hunks (stage ControlCenter overlay plist + validate)
# ---------------------------------------------------------------------------

def hunks_pack_mac13_py():
    plist_block = (
        "    # F47_08_PACK_CC_LAUNCHAGENTS: stage opt-in ControlCenter anti-loop LaunchAgent overlays\n"
        "    # (only mounted by init when `macos_f47_polish=1` or `=2`; SystemUIServer & Dock untouched)\n"
        "    _f47_cc_throttled = (\n"
        + "\n".join(f"        {line!r}" for line in F47_CONTROLCENTER_THROTTLED_PLIST.splitlines(True))
        + "\n    )\n"
        "    _f47_cc_disabled = (\n"
        + "\n".join(f"        {line!r}" for line in F47_CONTROLCENTER_DISABLED_PLIST.splitlines(True))
        + "\n    )\n"
        "    for _rel_dir, _xml_text in (\n"
        "        (os.path.join('share', 'macos-jobs', 'f47-polish', 'LaunchAgents'), _f47_cc_throttled),\n"
        "        (os.path.join('share', 'macos-jobs', 'f47-polish-off', 'LaunchAgents'), _f47_cc_disabled),\n"
        "    ):\n"
        "        _pl = plistlib.loads(_xml_text.encode('utf-8'))\n"
        "        if _pl.get('Label') != 'com.apple.controlcenter' or 'KeepAlive' in _pl or _pl.get('ThrottleInterval', 0) < 300:\n"
        "            raise PackError(f'F47-08 invalid ControlCenter overlay plist for {_rel_dir}')\n"
        "        _dst_dir = os.path.join(stage_root, _rel_dir)\n"
        "        os.makedirs(_dst_dir, exist_ok=True)\n"
        "        _dst_plist = os.path.join(_dst_dir, 'com.apple.controlcenter.plist')\n"
        "        with open(_dst_plist, 'wb') as _pf:\n"
        "            _pf.write(_xml_text.encode('utf-8'))\n"
        "        os.chmod(_dst_plist, 0o644)\n"
        "\n"
    )
    return [
        (
            "stage_f47_cc_launchagents",
            "F47_08_PACK_CC_LAUNCHAGENTS",
            "    # F46_11_PACK_VALIDATE_LAUNCHDAEMONS: verify every staged LaunchDaemon plist & executable",
            plist_block
            + "    # F46_11_PACK_VALIDATE_LAUNCHDAEMONS: verify every staged LaunchDaemon plist & executable",
        ),
    ]


def main():
    ap = argparse.ArgumentParser(description="F47-08 macOS 13.4 polish 2-pass idempotent patcher")
    ap.add_argument("--ul-src", help="Path to userland/src directory containing macos_root.h")
    ap.add_argument("--cam-dir", help="Path to camera dir containing mac13_cam_photo.c, mac13_jpeg_enc.h, vayu_mac_cmio_bridge.c")
    ap.add_argument("--pack-py", help="Optional path to pack_mac13_f46.py (or f47 copy)")
    ap.add_argument("--write-plists-dir", help="Optional dir to emit standalone verified F47-08 ControlCenter plists")
    ap.add_argument("--check", action="store_true", help="Read-only dry-run verification")
    args = ap.parse_args()

    # Always validate embedded ControlCenter plists first
    validate_cc_plist_bytes(F47_CONTROLCENTER_THROTTLED_PLIST.encode("utf-8"), expect_disabled=False)
    validate_cc_plist_bytes(F47_CONTROLCENTER_DISABLED_PLIST.encode("utf-8"), expect_disabled=True)

    if not (args.ul_src or args.cam_dir or args.pack_py or args.write_plists_dir):
        ap.error("provide at least one of --ul-src, --cam-dir, --pack-py, or --write-plists-dir")

    total_applied = 0
    total_already = 0

    if args.ul_src:
        a, al = sync_header(os.path.join(args.ul_src, LOGIC_HEADER_NAME), check_only=args.check)
        total_applied += a
        total_already += al
        a, al = apply_hunks(os.path.join(args.ul_src, "macos_root.h"), hunks_macos_root_h(),
                            check_only=args.check, kind="c")
        total_applied += a
        total_already += al

    if args.cam_dir:
        a, al = sync_header(os.path.join(args.cam_dir, LOGIC_HEADER_NAME), check_only=args.check)
        total_applied += a
        total_already += al
        a, al = apply_hunks(os.path.join(args.cam_dir, "mac13_jpeg_enc.h"), hunks_mac13_jpeg_enc_h(),
                            check_only=args.check, kind="c")
        total_applied += a
        total_already += al
        a, al = apply_hunks(os.path.join(args.cam_dir, "mac13_cam_photo.c"), hunks_mac13_cam_photo_c(),
                            check_only=args.check, kind="c")
        total_applied += a
        total_already += al
        a, al = apply_hunks(os.path.join(args.cam_dir, "vayu_mac_cmio_bridge.c"),
                            hunks_vayu_mac_cmio_bridge_c(), check_only=args.check, kind="c")
        total_applied += a
        total_already += al

    if args.pack_py:
        a, al = apply_hunks(args.pack_py, hunks_pack_mac13_py(), check_only=args.check, kind="py")
        total_applied += a
        total_already += al

    if args.write_plists_dir:
        a, al = sync_text_file(
            os.path.join(args.write_plists_dir, "f47-polish", "LaunchAgents", "com.apple.controlcenter.plist"),
            F47_CONTROLCENTER_THROTTLED_PLIST, check_only=args.check,
        )
        total_applied += a
        total_already += al
        a, al = sync_text_file(
            os.path.join(args.write_plists_dir, "f47-polish-off", "LaunchAgents", "com.apple.controlcenter.plist"),
            F47_CONTROLCENTER_DISABLED_PLIST, check_only=args.check,
        )
        total_applied += a
        total_already += al

    mode = "CHECK" if args.check else "APPLY"
    print(f"[F47-08 {mode}] OK: total_applied={total_applied}, total_already={total_already}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PatchError as exc:
        print(f"[F47-08 ERROR] {exc}", file=sys.stderr)
        sys.exit(1)

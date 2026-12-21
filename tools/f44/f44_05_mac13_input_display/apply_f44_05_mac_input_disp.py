#!/usr/bin/env python3
"""
F44-05 Idempotent 2-Pass Verified + Brace-Checked Patcher for macOS 13.4
Display EDID/ColorSync, HiDPI 2x, WLED Brightness Slider, Touchpad Fixes,
and Hardware Button Chords against `mac-f12/tree`.

Usage:
  python3 apply_f44_05_mac_input_disp.py --root /path/to/xnu_tree [--check]

Strict opt-in guarantees (all new boot-args default 0):
  - macos_display_fix=1   : publishes IODisplay/IOBacklightDisplay with
                            IODisplayEDID, DisplayVendorID/ProductID,
                            DisplayProductName, and WLED brightness slider
  - macos_hidpi=1         : publishes 2x HiDPI mode (540x1200@2x / 1200x540@2x)
                            alongside native 1x (1080x2400) without breaking WS
  - macos_wled_slider=1   : wires setProperties() (brightness, linear-brightness,
                            rawBrightness, commit, IODisplayParameters) ->
                            vayu_wled_set() + readback refresh
  - vayu_mac_trackpad=1   : fixes natural scroll sign, VMT_OUT_ZOOM bridge,
                            initial move delta, applyMode()/toggleMode() sync +
                            safe relative fallback, and loader_log_putc() tee
  - macos_btn_chords=1    : VolUp+VolDown -> LALT+LGUI+F5 (AssistiveControl);
                            Power+VolUp/VolDown -> WLED +/-15% (128..3600)
"""

from __future__ import annotations

import argparse
import pathlib
import shutil
import sys

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
LOGIC_HDR_NAME = "vayu_mac13_input_disp_f44_logic.h"


def check_c_braces(text: str, label: str) -> tuple[int, int]:
    """Lexical C/C++ brace {} and paren () balance check (skips strings/comments)."""
    i = 0
    n = len(text)
    braces = 0
    parens = 0
    in_line_comment = False
    in_block_comment = False
    in_str = False
    in_char = False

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
            if c == "\\" and i + 1 < n:
                i += 2
                continue
            if c == '"':
                in_str = False
            i += 1
            continue
        if in_char:
            if c == "\\" and i + 1 < n:
                i += 2
                continue
            if c == "'":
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
            braces += 1
        elif c == "}":
            braces -= 1
            if braces < 0:
                raise RuntimeError(f"[{label}] negative brace depth at offset {i}")
        elif c == "(":
            parens += 1
        elif c == ")":
            parens -= 1
            if parens < 0:
                raise RuntimeError(f"[{label}] negative paren depth at offset {i}")
        i += 1

    if in_block_comment or in_str or in_char:
        raise RuntimeError(f"[{label}] unterminated comment or literal at EOF")
    if braces != 0 or parens != 0:
        raise RuntimeError(f"[{label}] unbalanced delimiters: braces={braces}, parens={parens}")
    return braces, parens


def patch_once(text: str, marker: str, anchor: str, replacement: str, label: str) -> tuple[str, bool]:
    if marker not in replacement:
        raise RuntimeError(f"[{label}] marker {marker!r} missing from replacement")
    if marker in text:
        return text, False
    if anchor not in text:
        raise RuntimeError(f"[{label}] anchor not found:\n{anchor}")
    count = text.count(anchor)
    if count != 1:
        raise RuntimeError(f"[{label}] anchor matched {count} times (expected 1):\n{anchor}")
    return text.replace(anchor, replacement, 1), True


def patch_file(path: pathlib.Path, ops: list[tuple[str, str, str, str]], check_only: bool) -> bool:
    if not path.is_file():
        raise FileNotFoundError(f"Target file not found: {path}")
    orig = path.read_text(encoding="utf-8")
    check_c_braces(orig, f"{path.name}:pre")
    cur = orig
    changed = False
    for marker, anchor, replacement, label in ops:
        cur, did = patch_once(cur, marker, anchor, replacement, f"{path.name}:{label}")
        if did:
            changed = True
    check_c_braces(cur, f"{path.name}:post")
    if changed and not check_only:
        path.write_text(cur, encoding="utf-8")
    return changed


def sync_file(src: pathlib.Path, dst: pathlib.Path, check_only: bool) -> bool:
    if not src.is_file():
        raise FileNotFoundError(f"Missing source header: {src}")
    check_c_braces(src.read_text(encoding="utf-8"), f"{src.name}:src")
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists() and dst.read_bytes() == src.read_bytes():
        return False
    if not check_only:
        shutil.copy2(src, dst)
    return True


def patch_vayu_wled_h(root: pathlib.Path, check_only: bool) -> bool:
    path = root / "bsd" / "sys" / "vayu_wled.h"
    ops = [
        (
            "F44_05_WLED_SET_DECL",
            "bool vayu_wled_brightness(uint32_t permille);   /* 1..1000 of the modulator's full scale (vayu_wled=2) */",
            "bool vayu_wled_brightness(uint32_t permille);   /* 1..1000 of the modulator's full scale (vayu_wled=2) */\n"
            "bool vayu_wled_set(uint32_t raw_level);         /* F44_05_WLED_SET_DECL: 1..4095 raw 12-bit WLED level (vayu_wled=2) */\n"
            "uint32_t vayu_wled_get(void);                   /* last known 12-bit WLED level */",
            "decl_vayu_wled_set_get",
        ),
    ]
    return patch_file(path, ops, check_only)


def patch_vayu_wled_c(root: pathlib.Path, check_only: bool) -> bool:
    path = root / "bsd" / "dev" / "vayu_wled.c"
    ops = [
        (
            "F44_05_WLED_INC",
            "#include <sys/vayu_wled.h>",
            "#include <sys/vayu_wled.h>\n"
            "#include <sys/vayu_mac13_input_disp_f44_logic.h> /* F44_05_WLED_INC */",
            "include_logic_h",
        ),
        (
            "F44_05_WLED_CUR_LEVEL",
            "static uint32_t max_level = 0xfff;                      /* 12 bits, or 0x7fff with a 15-bit width */",
            "static uint32_t max_level = 0xfff;                      /* 12 bits, or 0x7fff with a 15-bit width */\n"
            "static uint32_t cur_raw_level = VAYU_F44_WLED_DEFAULT_RAW; /* F44_05_WLED_CUR_LEVEL: 12-bit cached level */",
            "add_cur_raw_level",
        ),
        (
            "F44_05_WLED_SET_IMPL",
            "\t\tsaid++;\n"
            "\t}\n"
            "\treturn done;\n"
            "}",
            "\t\tsaid++;\n"
            "\t}\n"
            "\tif (done) {\n"
            "\t\tuint32_t raw12 = (max_level == 0xfff) ? value :\n"
            "\t\t    (uint32_t)(((uint64_t)value * VAYU_F44_WLED_MAX_RAW + (max_level / 2u)) / max_level);\n"
            "\t\tos_atomic_store(&cur_raw_level, raw12, release);\n"
            "\t}\n"
            "\treturn done;\n"
            "}\n\n"
            "/* F44_05_WLED_SET_IMPL: direct 12-bit raw brightness setter + readback for macOS slider & chords */\n"
            "uint32_t\n"
            "vayu_wled_get(void)\n"
            "{\n"
            "\treturn os_atomic_load(&cur_raw_level, acquire);\n"
            "}\n\n"
            "bool\n"
            "vayu_wled_set(uint32_t raw_level)\n"
            "{\n"
            "\tuint32_t clamped = raw_level < 1u ? 1u : (raw_level > VAYU_F44_WLED_MAX_RAW ? VAYU_F44_WLED_MAX_RAW : raw_level);\n"
            "\tuint32_t value = vayu_f44_wled_raw_to_hw(clamped, max_level);\n"
            "\tuint8_t lsb = use_b ? 0x63 : 0x53, sync_bit = use_b ? 0x02 : 0x01;\n"
            "\tbool done;\n\n"
            "\tif (!os_atomic_load(&writes_ok, acquire) || !brightness_ok) {\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tlck_mtx_lock(&wled_lock);\n"
            "\tdone = put(&sink, lsb, (uint8_t)(value & 0xff)) && put(&sink, (uint8_t)(lsb + 1), (uint8_t)(value >> 8)) &&\n"
            "\t    put_bits(&sink, 0x65, 0x03, 0x00, NULL) && put_bits(&sink, 0x65, 0x03, sync_bit, NULL);\n"
            "\tlck_mtx_unlock(&wled_lock);\n"
            "\tif (done) {\n"
            "\t\tos_atomic_store(&cur_raw_level, clamped, release);\n"
            "\t}\n"
            "\t{\n"
            "\t\tstatic unsigned said_raw;\n"
            "\t\tif (!done || said_raw < 20 || said_raw % 25 == 0) {\n"
            "\t\t\tprintf(\"vayu-wled: set raw %u -> hw %u of %u (modulator %c)%s\\n\", clamped, value, max_level,\n"
            "\t\t\t    use_b ? 'B' : 'A', done ? \"\" : \": NOT DONE\");\n"
            "\t\t}\n"
            "\t\tsaid_raw++;\n"
            "\t}\n"
            "\treturn done;\n"
            "}",
            "impl_vayu_wled_set_get",
        ),
        (
            "F44_05_WLED_BOOT_CACHE",
            "\tmax_level = (use_b ? s[0x62] : s[0x52]) & 1 ? 0x7fff : 0xfff;",
            "\tmax_level = (use_b ? s[0x62] : s[0x52]) & 1 ? 0x7fff : 0xfff;\n"
            "\t{\n"
            "\t\t/* F44_05_WLED_BOOT_CACHE: seed cur_raw_level from hardware boot brightness */\n"
            "\t\tuint32_t hw_boot = use_b ? (uint32_t)(s[0x63] | (s[0x64] << 8)) : (uint32_t)(s[0x53] | (s[0x54] << 8));\n"
            "\t\tif (hw_boot != 0u && max_level != 0u) {\n"
            "\t\t\tuint32_t r12 = (max_level == 0xfff) ? hw_boot :\n"
            "\t\t\t    (uint32_t)(((uint64_t)hw_boot * VAYU_F44_WLED_MAX_RAW + (max_level / 2u)) / max_level);\n"
            "\t\t\tif (r12 > VAYU_F44_WLED_MAX_RAW) r12 = VAYU_F44_WLED_MAX_RAW;\n"
            "\t\t\tos_atomic_store(&cur_raw_level, r12, release);\n"
            "\t\t}\n"
            "\t}",
            "seed_boot_raw_level",
        ),
    ]
    return patch_file(path, ops, check_only)


def patch_mini_iomfb_cpp(root: pathlib.Path, check_only: bool) -> bool:
    path = root / "iokit" / "Kernel" / "MiniIOMobileFramebuffer.cpp"
    ops = [
        (
            "F44_05_IOMFB_INC",
            '#include "MiniDrivers.h"',
            '#include "MiniDrivers.h"\n'
            '#include "vayu_mac13_input_disp_f44_logic.h" /* F44_05_IOMFB_INC */',
            "include_logic_h",
        ),
        (
            "F44_05_IOMFB_WLED_EXTERN",
            'extern "C" { bool (*hakios_display_brightness)(uint32_t permille) = NULL; }',
            'extern "C" { bool (*hakios_display_brightness)(uint32_t permille) = NULL; }\n'
            'extern "C" bool vayu_wled_set(uint32_t raw_level); /* F44_05_IOMFB_WLED_EXTERN */\n'
            'extern "C" uint32_t vayu_wled_get(void);',
            "extern_vayu_wled_set",
        ),
        (
            "F44_05_IOMFB_TUNABLES",
            'static TUNABLE(uint32_t, gMacDisplayFix, "macos_display_fix", 0);',
            'static TUNABLE(uint32_t, gMacDisplayFix, "macos_display_fix", 0);\n'
            'static TUNABLE(uint32_t, gMacHiDPI, "macos_hidpi", 0);            /* F44_05_IOMFB_TUNABLES: 2x HiDPI mode (default 0) */\n'
            'static TUNABLE(uint32_t, gMacWledSlider, "macos_wled_slider", 0); /* IODisplayParameters -> vayu_wled_set (default 0) */',
            "add_hidpi_wled_tunables",
        ),
        (
            "F44_05_IOMFB_HELPERS_DECL",
            "static inline bool\n"
            "macosDisplayFix(void)\n"
            "{\n"
            "\treturn hakios_macos_abi != 0 && gMacDisplayFix != 0;\n"
            "}",
            "static inline bool\n"
            "macosDisplayFix(void)\n"
            "{\n"
            "\treturn hakios_macos_abi != 0 && gMacDisplayFix != 0;\n"
            "}\n\n"
            "/* F44_05_IOMFB_HELPERS_DECL */\n"
            "static inline bool\n"
            "macosHiDPI(void)\n"
            "{\n"
            "\treturn vayu_f44_should_publish_hidpi(hakios_macos_abi, gMacHiDPI);\n"
            "}\n\n"
            "static inline bool\n"
            "macosWledSlider(void)\n"
            "{\n"
            "\treturn vayu_f44_should_enable_wled_slider(hakios_macos_abi, gMacDisplayFix, gMacWledSlider);\n"
            "}\n\n"
            "class IOBacklightDisplay : public IODisplay\n"
            "{\n"
            "\tOSDeclareDefaultStructors(IOBacklightDisplay);\n"
            "public:\n"
            "\tvirtual IOReturn setProperties(OSObject * properties) APPLE_KEXT_OVERRIDE;\n"
            "};\n\n"
            "static IOBacklightDisplay * gF44BacklightDisplay;\n"
            "static void f44PublishDisplayParamsOn(IOService * target, uint32_t raw12);\n"
            "static bool f44HandleDisplayBrightnessProp(const char * who, const OSSymbol * key, OSObject * value);",
            "decl_helpers_and_iobacklightdisplay",
        ),
        (
            "F44_05_IOMFB_HIDPI_MODES",
            "\tOSArray * timings = OSArray::withCapacity(1);",
            "\tOSArray * timings = OSArray::withCapacity(2); /* F44_05_IOMFB_HIDPI_MODES */",
            "timings_capacity_2",
        ),
        (
            "F44_05_IOMFB_HIDPI_TIMING2",
            "\ttimings->setObject(timing);\n\n"
            "\tsetProperty(\"TimingElements\", timings);",
            "\ttimings->setObject(timing);\n"
            "\t/* F44_05_IOMFB_HIDPI_TIMING2: opt-in 2x HiDPI mode alongside native 1x */\n"
            "\tOSArray * scaleRes = NULL;\n"
            "\tif (macosHiDPI()) {\n"
            "\t\tstruct vayu_f44_hidpi_mode hm;\n"
            "\t\tif (vayu_f44_compute_hidpi_mode(fWidth, fHeight, fTurned, &hm)) {\n"
            "\t\t\tOSDictionary * timing2 = OSDictionary::withCapacity(10);\n"
            "\t\t\tOSDictionary * h2 = OSDictionary::withCapacity(6);\n"
            "\t\t\tOSDictionary * v2 = OSDictionary::withCapacity(6);\n"
            "\t\t\tif (timing2 != NULL && h2 != NULL && v2 != NULL) {\n"
            "\t\t\t\tuint32_t vtotal2 = (macosDisplayFix() && !fTurned && fWidth == fPanelWidth && fHeight == fPanelHeight && fPanelHeight < kVayuPanelVTotal) ? kVayuPanelVTotal : fHeight;\n"
            "\t\t\t\tsetNumber(h2, \"Active\", hm.logical_w);\n"
            "\t\t\t\tsetNumber(h2, \"Total\", fWidth);\n"
            "\t\t\t\tsetNumber(h2, \"BackingActive\", fWidth);\n"
            "\t\t\t\tsetNumber(h2, \"SyncRate\", rate);\n"
            "\t\t\t\tsetNumber(h2, \"PreciseSyncRate\", rate);\n"
            "\t\t\t\tsetNumber(v2, \"Active\", hm.logical_h);\n"
            "\t\t\t\tsetNumber(v2, \"Total\", vtotal2);\n"
            "\t\t\t\tsetNumber(v2, \"BackingActive\", fHeight);\n"
            "\t\t\t\tsetNumber(v2, \"SyncRate\", rate);\n"
            "\t\t\t\tsetNumber(v2, \"PreciseSyncRate\", rate);\n"
            "\t\t\t\tsetNumber(timing2, \"ID\", VAYU_F44_TIMING_HIDPI_ID);\n"
            "\t\t\t\tsetNumber(timing2, \"Score\", 2);\n"
            "\t\t\t\tsetNumber(timing2, \"PixelScale\", hm.scale);\n"
            "\t\t\t\tsetNumber(timing2, \"Scale\", hm.scale);\n"
            "\t\t\t\tsetNumber(timing2, \"DisplayScale\", hm.scale);\n"
            "\t\t\t\ttiming2->setObject(\"IsVirtual\", kOSBooleanTrue);\n"
            "\t\t\t\ttiming2->setObject(\"IsOverscanned\", kOSBooleanFalse);\n"
            "\t\t\t\ttiming2->setObject(\"HorizontalAttributes\", h2);\n"
            "\t\t\t\ttiming2->setObject(\"VerticalAttributes\", v2);\n"
            "\t\t\t\ttiming2->setObject(\"ColorModes\", colors);\n"
            "\t\t\t\ttimings->setObject(timing2);\n"
            "\t\t\t}\n"
            "\t\t\tOSSafeReleaseNULL(timing2);\n"
            "\t\t\tOSSafeReleaseNULL(h2);\n"
            "\t\t\tOSSafeReleaseNULL(v2);\n"
            "\t\t\tscaleRes = OSArray::withCapacity(3);\n"
            "\t\t\tif (scaleRes != NULL) {\n"
            "\t\t\t\tuint8_t sr[16];\n"
            "\t\t\t\tsize_t len;\n"
            "\t\t\t\tOSData * d;\n"
            "\t\t\t\tlen = vayu_f44_encode_scale_res(sr, hm.logical_w, hm.logical_h, true);\n"
            "\t\t\t\tif (len != 0 && (d = OSData::withBytes(sr, (unsigned int)len)) != NULL) { scaleRes->setObject(d); d->release(); }\n"
            "\t\t\t\tif (hm.rot90_logical_w != hm.logical_w || hm.rot90_logical_h != hm.logical_h) {\n"
            "\t\t\t\t\tlen = vayu_f44_encode_scale_res(sr, hm.rot90_logical_w, hm.rot90_logical_h, true);\n"
            "\t\t\t\t\tif (len != 0 && (d = OSData::withBytes(sr, (unsigned int)len)) != NULL) { scaleRes->setObject(d); d->release(); }\n"
            "\t\t\t\t}\n"
            "\t\t\t\tlen = vayu_f44_encode_scale_res(sr, fWidth, fHeight, false);\n"
            "\t\t\t\tif (len != 0 && (d = OSData::withBytes(sr, (unsigned int)len)) != NULL) { scaleRes->setObject(d); d->release(); }\n"
            "\t\t\t}\n"
            "\t\t\tIOLog(\"MiniIOMobileFramebuffer: macos_hidpi=1: published 1x (%ux%u) + 2x HiDPI (%ux%u@2x / rot %ux%u@2x) modes\\n\",\n"
            "\t\t\t    fWidth, fHeight, hm.logical_w, hm.logical_h, hm.rot90_logical_w, hm.rot90_logical_h);\n"
            "\t\t}\n"
            "\t}\n\n"
            "\tsetProperty(\"TimingElements\", timings);",
            "publish_hidpi_timing2",
        ),
        (
            "F44_05_IOMFB_ATTRS_HIDPI",
            "\t\t\tsetProperty(\"DisplayAttributes\", attrs);\n"
            "\t\t\tattrs->release();\n"
            "\t\t}",
            "\t\t\tif (scaleRes != NULL) { /* F44_05_IOMFB_ATTRS_HIDPI */\n"
            "\t\t\t\tsetNumber(attrs, \"DisplayScaleFactor\", 2);\n"
            "\t\t\t\tattrs->setObject(\"HiDPI\", kOSBooleanTrue);\n"
            "\t\t\t\tattrs->setObject(\"scale-resolutions\", scaleRes);\n"
            "\t\t\t\tsetProperty(\"scale-resolutions\", scaleRes);\n"
            "\t\t\t}\n"
            "\t\t\tsetProperty(\"DisplayAttributes\", attrs);\n"
            "\t\t\tattrs->release();\n"
            "\t\t}",
            "attrs_hidpi_props",
        ),
        (
            "F44_05_IOMFB_RELEASE_SCALERES",
            "\tOSSafeReleaseNULL(timings);\n"
            "\tOSSafeReleaseNULL(colors);",
            "\tOSSafeReleaseNULL(scaleRes); /* F44_05_IOMFB_RELEASE_SCALERES */\n"
            "\tOSSafeReleaseNULL(timings);\n"
            "\tOSSafeReleaseNULL(colors);",
            "release_scale_res",
        ),
        (
            "F44_05_IOMFB_PUBLISH_DISP_FIX1",
            "\t\tif (gMacDisplayFix >= 2) {\n"
            "\t\t\tpublishDisplay();\n"
            "\t\t}",
            "\t\t/* F44_05_IOMFB_PUBLISH_DISP_FIX1: publish IODisplay EDID under macos_display_fix>=1 or macos_wled_slider=1 */\n"
            "\t\tif (vayu_f44_should_publish_display(hakios_macos_abi, gMacDisplayFix, gMacWledSlider)) {\n"
            "\t\t\tpublishDisplay();\n"
            "\t\t}\n"
            "\t\tif (macosWledSlider()) {\n"
            "\t\t\tuint32_t initRaw = vayu_wled_get();\n"
            "\t\t\tif (initRaw == 0u) initRaw = VAYU_F44_WLED_DEFAULT_RAW;\n"
            "\t\t\tsetProperty(\"backlight-control\", kOSBooleanTrue);\n"
            "\t\t\tf44PublishDisplayParamsOn(this, initRaw);\n"
            "\t\t}",
            "publish_display_under_fix1",
        ),
        (
            "F44_05_IOMFB_PUBLISH_DISPLAY_RICH",
            "void\n"
            "IOMobileFramebuffer::publishDisplay(void)\n"
            "{\n"
            "\tIODisplay * display;\n"
            "\tOSData * edid;\n"
            "\tuint8_t e[128];\n\n"
            "\tif (fDisplayChild) {\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tvayuEDID(e, fWidth, fHeight, refreshHz());     /* the display macOS is told of: with macos_panel_native=1 the panel */\n"
            "\tedid = OSData::withBytes(e, sizeof(e));\n"
            "\tdisplay = OSTypeAlloc(IODisplay);\n"
            "\tif (edid != NULL && display != NULL && display->init() && display->attach(this)) {\n"
            "\t\tdisplay->setName(\"display0\");\n"
            "\t\tdisplay->setProperty(\"IODisplayEDID\", edid);\n"
            "\t\tdisplay->setProperty(\"DisplayVendorID\", (unsigned long long) kVayuDisplayVendor, 32);\n"
            "\t\tdisplay->setProperty(\"DisplayProductID\", (unsigned long long) kVayuDisplayProduct, 32);\n"
            "\t\tdisplay->registerService();\n"
            "\t\tfDisplayChild = true;\n"
            "\t\tIOLog(\"MiniIOMobileFramebuffer: macos_display_fix=2: IODisplay display0, vendor %#x product %#x, EDID %ux%u at \"\n"
            "\t\t    \"%u Hz, %u x %u mm (%u x %u cm)\\n\", kVayuDisplayVendor, kVayuDisplayProduct, fWidth, fHeight, refreshHz(),\n"
            "\t\t    kVayuPanelWidthMM, kVayuPanelHeightMM, e[21], e[22]);\n"
            "\t}\n"
            "\tOSSafeReleaseNULL(display);\n"
            "\tOSSafeReleaseNULL(edid);\n"
            "}",
            "void\n"
            "IOMobileFramebuffer::publishDisplay(void)\n"
            "{\n"
            "\t/* F44_05_IOMFB_PUBLISH_DISPLAY_RICH: IOBacklightDisplay (conforms to IODisplay) + ColorSync + WLED */\n"
            "\tIOBacklightDisplay * display;\n"
            "\tOSData * edid;\n"
            "\tuint8_t e[128];\n\n"
            "\tif (fDisplayChild) {\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tvayuEDID(e, fWidth, fHeight, refreshHz());\n"
            "\tedid = OSData::withBytes(e, sizeof(e));\n"
            "\tdisplay = OSTypeAlloc(IOBacklightDisplay);\n"
            "\tif (edid != NULL && display != NULL && display->init() && display->attach(this)) {\n"
            "\t\tdisplay->setName(\"display0\");\n"
            "\t\tdisplay->setProperty(\"IODisplayEDID\", edid);\n"
            "\t\tdisplay->setProperty(\"DisplayVendorID\", (unsigned long long) kVayuDisplayVendor, 32);\n"
            "\t\tdisplay->setProperty(\"DisplayProductID\", (unsigned long long) kVayuDisplayProduct, 32);\n"
            "\t\tdisplay->setProperty(\"IODisplayConnectFlags\", (unsigned long long) VAYU_F44_CONNECT_FLAGS, 32);\n"
            "\t\tdisplay->setProperty(\"DisplayYearManufacture\", 2021ULL, 32);\n"
            "\t\tdisplay->setProperty(\"DisplayWeekManufacture\", 1ULL, 32);\n"
            "\t\tOSDictionary * names = OSDictionary::withCapacity(1);\n"
            "\t\tOSString * enName = OSString::withCString(\"vayu Pocket Display\");\n"
            "\t\tif (names != NULL && enName != NULL) {\n"
            "\t\t\tnames->setObject(\"en_US\", enName);\n"
            "\t\t\tdisplay->setProperty(\"DisplayProductName\", names);\n"
            "\t\t}\n"
            "\t\tOSSafeReleaseNULL(names);\n"
            "\t\tOSSafeReleaseNULL(enName);\n"
            "\t\tif (macosHiDPI()) {\n"
            "\t\t\tstruct vayu_f44_hidpi_mode hm;\n"
            "\t\t\tif (vayu_f44_compute_hidpi_mode(fWidth, fHeight, fTurned, &hm)) {\n"
            "\t\t\t\tOSArray * srArr = OSArray::withCapacity(3);\n"
            "\t\t\t\tif (srArr != NULL) {\n"
            "\t\t\t\t\tuint8_t sr[16];\n"
            "\t\t\t\t\tsize_t len;\n"
            "\t\t\t\t\tOSData * d;\n"
            "\t\t\t\t\tlen = vayu_f44_encode_scale_res(sr, hm.logical_w, hm.logical_h, true);\n"
            "\t\t\t\t\tif (len != 0 && (d = OSData::withBytes(sr, (unsigned int)len)) != NULL) { srArr->setObject(d); d->release(); }\n"
            "\t\t\t\t\tif (hm.rot90_logical_w != hm.logical_w || hm.rot90_logical_h != hm.logical_h) {\n"
            "\t\t\t\t\t\tlen = vayu_f44_encode_scale_res(sr, hm.rot90_logical_w, hm.rot90_logical_h, true);\n"
            "\t\t\t\t\t\tif (len != 0 && (d = OSData::withBytes(sr, (unsigned int)len)) != NULL) { srArr->setObject(d); d->release(); }\n"
            "\t\t\t\t\t}\n"
            "\t\t\t\t\tlen = vayu_f44_encode_scale_res(sr, fWidth, fHeight, false);\n"
            "\t\t\t\t\tif (len != 0 && (d = OSData::withBytes(sr, (unsigned int)len)) != NULL) { srArr->setObject(d); d->release(); }\n"
            "\t\t\t\t\tdisplay->setProperty(\"scale-resolutions\", srArr);\n"
            "\t\t\t\t\tsrArr->release();\n"
            "\t\t\t\t}\n"
            "\t\t\t\tdisplay->setProperty(\"DisplayScaleFactor\", 2ULL, 32);\n"
            "\t\t\t\tdisplay->setProperty(\"HiDPI\", kOSBooleanTrue);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (macosWledSlider()) {\n"
            "\t\t\tuint32_t initRaw = vayu_wled_get();\n"
            "\t\t\tif (initRaw == 0u) initRaw = VAYU_F44_WLED_DEFAULT_RAW;\n"
            "\t\t\tdisplay->setProperty(\"IODisplayHasBacklight\", kOSBooleanTrue);\n"
            "\t\t\tdisplay->setProperty(\"backlight-control\", kOSBooleanTrue);\n"
            "\t\t\tf44PublishDisplayParamsOn(display, initRaw);\n"
            "\t\t\tgF44BacklightDisplay = display;\n"
            "\t\t}\n"
            "\t\tdisplay->registerService();\n"
            "\t\tfDisplayChild = true;\n"
            "\t\tIOLog(\"MiniIOMobileFramebuffer: macos_display_fix=%u: IOBacklightDisplay display0, vendor %#x product %#x, \"\n"
            "\t\t    \"EDID %ux%u at %u Hz, %u x %u mm (%u x %u cm), wled_slider=%u hidpi=%u\\n\",\n"
            "\t\t    gMacDisplayFix, kVayuDisplayVendor, kVayuDisplayProduct, fWidth, fHeight, refreshHz(),\n"
            "\t\t    kVayuPanelWidthMM, kVayuPanelHeightMM, e[21], e[22], macosWledSlider() ? 1u : 0u, macosHiDPI() ? 1u : 0u);\n"
            "\t}\n"
            "\tOSSafeReleaseNULL(display);\n"
            "\tOSSafeReleaseNULL(edid);\n"
            "}",
            "publish_display_rich",
        ),
        (
            "F44_05_IOMFB_SETPROPS_WLED",
            "\t\t} else if (gFBPropsLogged < 200) {\n"
            "\t\t\tgFBPropsLogged++;\n"
            "\t\t\tfbLogProperty(who, key, value);\n"
            "\t\t}\n"
            "\t\tsetProperty(key, value);",
            "\t\t} else {\n"
            "\t\t\tif (gFBPropsLogged < 200) {\n"
            "\t\t\t\tgFBPropsLogged++;\n"
            "\t\t\t\tfbLogProperty(who, key, value);\n"
            "\t\t\t}\n"
            "\t\t\tif (macosWledSlider() && f44HandleDisplayBrightnessProp(who, key, value)) { /* F44_05_IOMFB_SETPROPS_WLED */\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tsetProperty(key, value);",
            "iomfb_setproperties_wled",
        ),
        (
            "F44_05_IOBACKLIGHTDISPLAY_META",
            "OSDefineMetaClassAndStructors(IODisplay, IOService);",
            "OSDefineMetaClassAndStructors(IODisplay, IOService);\n"
            "OSDefineMetaClassAndStructors(IOBacklightDisplay, IODisplay); /* F44_05_IOBACKLIGHTDISPLAY_META */",
            "define_iobacklightdisplay_meta",
        ),
        (
            "F44_05_BL_GLOBALS",
            "static unsigned gBacklightLogged;\n"
            "static int gBacklightOn = -1;",
            "static unsigned gBacklightLogged;\n"
            "static int gBacklightOn = -1;\n"
            "static AppleARMBacklight * gF44AppleBacklight; /* F44_05_BL_GLOBALS */\n"
            "static uint32_t gF44CurrentRaw = VAYU_F44_WLED_DEFAULT_RAW;",
            "add_bl_globals",
        ),
        (
            "F44_05_BL_LINEAR_READBACK",
            "\tif ((d = backlightParameter(0, 4095, (uint32_t)((uint64_t)brightness * 4095 / 65536))) != NULL) {\n"
            "\t\tparams->setObject(\"rawBrightness\", d);\n"
            "\t\td->release();\n"
            "\t}\n"
            "\tif ((d = backlightParameter(0, 500000, (uint32_t)((uint64_t)brightness * 500000 / 65536))) != NULL) {\n"
            "\t\tparams->setObject(\"BrightnessMilliNits\", d);\n"
            "\t\td->release();\n"
            "\t}\n"
            "\tsetProperty(\"IODisplayParameters\", params);\n"
            "\tparams->release();\n"
            "}",
            "\tuint32_t raw12 = (uint32_t)((uint64_t)brightness * VAYU_F44_WLED_MAX_RAW / VAYU_F44_WLED_NORM_MAX);\n"
            "\tif ((d = backlightParameter(0, VAYU_F44_WLED_MAX_RAW, raw12)) != NULL) { /* F44_05_BL_LINEAR_READBACK */\n"
            "\t\tparams->setObject(\"linear-brightness\", d);\n"
            "\t\td->release();\n"
            "\t}\n"
            "\tif ((d = backlightParameter(0, VAYU_F44_WLED_MAX_RAW, raw12)) != NULL) {\n"
            "\t\tparams->setObject(\"rawBrightness\", d);\n"
            "\t\td->release();\n"
            "\t}\n"
            "\tif ((d = backlightParameter(0, VAYU_F44_WLED_MILLINITS_MAX, (uint32_t)((uint64_t)brightness * VAYU_F44_WLED_MILLINITS_MAX / VAYU_F44_WLED_NORM_MAX))) != NULL) {\n"
            "\t\tparams->setObject(\"BrightnessMilliNits\", d);\n"
            "\t\td->release();\n"
            "\t}\n"
            "\tOSDictionary * commit = OSDictionary::withCapacity(1);\n"
            "\tif (commit != NULL) {\n"
            "\t\tsetNumber(commit, \"reg\", 0);\n"
            "\t\tparams->setObject(\"commit\", commit);\n"
            "\t\tcommit->release();\n"
            "\t}\n"
            "\tsetProperty(\"IODisplayParameters\", params);\n"
            "\tparams->release();\n"
            "}\n\n"
            "static void\n"
            "f44PublishDisplayParamsOn(IOService * target, uint32_t raw12)\n"
            "{\n"
            "\tif (target == NULL) {\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (raw12 > VAYU_F44_WLED_MAX_RAW) {\n"
            "\t\traw12 = VAYU_F44_WLED_MAX_RAW;\n"
            "\t}\n"
            "\tuint32_t norm16 = vayu_f44_wled_raw_to_norm16(raw12);\n"
            "\tuint32_t mnits = vayu_f44_wled_raw_to_millinits(raw12);\n"
            "\tOSDictionary * params = OSDictionary::withCapacity(5), * d;\n"
            "\tif (params == NULL) {\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif ((d = backlightParameter(0, VAYU_F44_WLED_NORM_MAX, norm16)) != NULL) {\n"
            "\t\tparams->setObject(\"brightness\", d);\n"
            "\t\td->release();\n"
            "\t}\n"
            "\tif ((d = backlightParameter(0, VAYU_F44_WLED_MAX_RAW, raw12)) != NULL) {\n"
            "\t\tparams->setObject(\"linear-brightness\", d);\n"
            "\t\td->release();\n"
            "\t}\n"
            "\tif ((d = backlightParameter(0, VAYU_F44_WLED_MAX_RAW, raw12)) != NULL) {\n"
            "\t\tparams->setObject(\"rawBrightness\", d);\n"
            "\t\td->release();\n"
            "\t}\n"
            "\tif ((d = backlightParameter(0, VAYU_F44_WLED_MILLINITS_MAX, mnits)) != NULL) {\n"
            "\t\tparams->setObject(\"BrightnessMilliNits\", d);\n"
            "\t\td->release();\n"
            "\t}\n"
            "\tOSDictionary * commit = OSDictionary::withCapacity(1);\n"
            "\tif (commit != NULL) {\n"
            "\t\tsetNumber(commit, \"reg\", 0);\n"
            "\t\tparams->setObject(\"commit\", commit);\n"
            "\t\tcommit->release();\n"
            "\t}\n"
            "\ttarget->setProperty(\"IODisplayParameters\", params);\n"
            "\tparams->release();\n"
            "}\n\n"
            "static void\n"
            "f44RefreshAllBacklightParams(uint32_t raw12)\n"
            "{\n"
            "\tos_atomic_store(&gF44CurrentRaw, raw12, release);\n"
            "\tif (gF44BacklightDisplay != NULL) {\n"
            "\t\tf44PublishDisplayParamsOn(gF44BacklightDisplay, raw12);\n"
            "\t}\n"
            "\tif (gThumbFB != NULL && macosWledSlider()) {\n"
            "\t\tf44PublishDisplayParamsOn(gThumbFB, raw12);\n"
            "\t}\n"
            "\tif (gF44AppleBacklight != NULL) {\n"
            "\t\tf44PublishDisplayParamsOn(gF44AppleBacklight, raw12);\n"
            "\t}\n"
            "}",
            "publish_params_linear_and_refresh",
        ),
        (
            "F44_05_BL_APPLY_BRIDGE",
            "static void\n"
            "backlightApply(const char * who, const char * key, uint64_t value, uint64_t max)\n"
            "{\n"
            "\tbool (*level)(uint32_t) = hakios_display_brightness;\n"
            "\tuint32_t permille = max != 0 ? (uint32_t)(value * 1000 / max) : 0;\n"
            "\tbool on = value != 0;\n\n"
            "\tif (on != (gBacklightOn == 1)) {\n"
            "\t\tbool done = hakios_display_ask(on);\n\n"
            "\t\tIOLog(\"AppleARMBacklight: %s: %s %llu: backlight %s%s\\n\", who, key, value, on ? \"on\" : \"off\",\n"
            "\t\t    hakios_display_power == NULL ? \" (no backlight driver)\" : done ? \"\" : \" (the backlight said no)\");\n"
            "\t\tgBacklightOn = on;\n"
            "\t}\n"
            "\tif (on && max != 0 && level != NULL) {\n"
            "\t\tlevel(permille < 1 ? 1 : permille > 1000 ? 1000 : permille);\n"
            "\t}\n"
            "}",
            "static void\n"
            "backlightApply(const char * who, const char * key, uint64_t value, uint64_t max)\n"
            "{\n"
            "\tbool (*level)(uint32_t) = hakios_display_brightness;\n"
            "\tuint32_t permille = max != 0 ? (uint32_t)(value * 1000 / max) : 0;\n"
            "\tbool on = value != 0;\n\n"
            "\tif (on != (gBacklightOn == 1)) {\n"
            "\t\tbool done = hakios_display_ask(on);\n\n"
            "\t\tIOLog(\"AppleARMBacklight: %s: %s %llu: backlight %s%s\\n\", who, key, value, on ? \"on\" : \"off\",\n"
            "\t\t    hakios_display_power == NULL ? \" (no backlight driver)\" : done ? \"\" : \" (the backlight said no)\");\n"
            "\t\tgBacklightOn = on;\n"
            "\t}\n"
            "\tif (on && max != 0 && level != NULL) {\n"
            "\t\tlevel(permille < 1 ? 1 : permille > 1000 ? 1000 : permille);\n"
            "\t}\n"
            "}\n\n"
            "/* F44_05_BL_APPLY_BRIDGE: unified macOS IODisplayParameters -> vayu_wled_set() + readback refresh */\n"
            "static bool\n"
            "f44ApplyBrightnessKey(const char * who, const char * label, enum vayu_f44_bl_key kind, uint64_t value, uint64_t max)\n"
            "{\n"
            "\tstruct vayu_f44_bl_conversion conv;\n"
            "\tif (!vayu_f44_bl_convert(kind, value, max, &conv) || !conv.valid) {\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tif (!conv.power_on) {\n"
            "\t\tif (gBacklightOn != 0) {\n"
            "\t\t\tbool done = hakios_display_ask(false);\n"
            "\t\t\tIOLog(\"MiniIOMobileFramebuffer: %s: %s 0 -> backlight off%s\\n\", who, label,\n"
            "\t\t\t    hakios_display_power == NULL ? \" (no backlight driver)\" : done ? \"\" : \" (not done)\");\n"
            "\t\t\tgBacklightOn = 0;\n"
            "\t\t}\n"
            "\t\tf44RefreshAllBacklightParams(0u);\n"
            "\t\treturn true;\n"
            "\t}\n"
            "\tif (gBacklightOn != 1) {\n"
            "\t\t(void)hakios_display_ask(true);\n"
            "\t\tgBacklightOn = 1;\n"
            "\t}\n"
            "\tbool ok = vayu_wled_set(conv.raw_12bit);\n"
            "\tif (!ok && hakios_display_brightness != NULL) {\n"
            "\t\tok = hakios_display_brightness(conv.permille);\n"
            "\t}\n"
            "\tf44RefreshAllBacklightParams(conv.raw_12bit);\n"
            "\tIOLog(\"MiniIOMobileFramebuffer: %s: %s=%llu -> WLED raw=%u/4095 norm=%u/65536 (%s)\\n\",\n"
            "\t    who, label, (unsigned long long)value, conv.raw_12bit, conv.norm_16bit, ok ? \"ok\" : \"no-hw\");\n"
            "\treturn true;\n"
            "}\n\n"
            "static bool\n"
            "f44HandleDisplayBrightnessProp(const char * who, const OSSymbol * key, OSObject * value)\n"
            "{\n"
            "\tuint64_t v = 0, max = 0;\n"
            "\tif (key == NULL || value == NULL) {\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tif (key->isEqualTo(\"brightness\") && backlightNumber(value, &v, &max)) {\n"
            "\t\treturn f44ApplyBrightnessKey(who, \"brightness\", VAYU_F44_BL_KEY_BRIGHTNESS, v, max);\n"
            "\t}\n"
            "\tif (key->isEqualTo(\"linear-brightness\") && backlightNumber(value, &v, &max)) {\n"
            "\t\treturn f44ApplyBrightnessKey(who, \"linear-brightness\", VAYU_F44_BL_KEY_LINEAR_BRIGHTNESS, v, max);\n"
            "\t}\n"
            "\tif (key->isEqualTo(\"rawBrightness\") && backlightNumber(value, &v, &max)) {\n"
            "\t\treturn f44ApplyBrightnessKey(who, \"rawBrightness\", VAYU_F44_BL_KEY_RAW_BRIGHTNESS, v, max);\n"
            "\t}\n"
            "\tif (key->isEqualTo(\"commit\")) {\n"
            "\t\tuint32_t cur = os_atomic_load(&gF44CurrentRaw, acquire);\n"
            "\t\tf44RefreshAllBacklightParams(cur);\n"
            "\t\treturn true;\n"
            "\t}\n"
            "\tif (key->isEqualTo(\"IODisplayParameters\")) {\n"
            "\t\tOSDictionary * p2 = OSDynamicCast(OSDictionary, value);\n"
            "\t\tbool handled = false;\n"
            "\t\tif (p2 != NULL) {\n"
            "\t\t\tif (backlightNumber(p2->getObject(\"linear-brightness\"), &v, &max)) {\n"
            "\t\t\t\thandled = f44ApplyBrightnessKey(who, \"IODisplayParameters.linear-brightness\", VAYU_F44_BL_KEY_LINEAR_BRIGHTNESS, v, max);\n"
            "\t\t\t} else if ((max = 0, backlightNumber(p2->getObject(\"brightness\"), &v, &max))) {\n"
            "\t\t\t\thandled = f44ApplyBrightnessKey(who, \"IODisplayParameters.brightness\", VAYU_F44_BL_KEY_BRIGHTNESS, v, max);\n"
            "\t\t\t} else if ((max = 0, backlightNumber(p2->getObject(\"rawBrightness\"), &v, &max))) {\n"
            "\t\t\t\thandled = f44ApplyBrightnessKey(who, \"IODisplayParameters.rawBrightness\", VAYU_F44_BL_KEY_RAW_BRIGHTNESS, v, max);\n"
            "\t\t\t}\n"
            "\t\t\tif (p2->getObject(\"commit\") != NULL) {\n"
            "\t\t\t\tuint32_t cur = os_atomic_load(&gF44CurrentRaw, acquire);\n"
            "\t\t\t\tf44RefreshAllBacklightParams(cur);\n"
            "\t\t\t\thandled = true;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\treturn handled;\n"
            "\t}\n"
            "\treturn false;\n"
            "}\n\n"
            "IOReturn\n"
            "IOBacklightDisplay::setProperties(OSObject * properties)\n"
            "{\n"
            "\tOSDictionary * dict = OSDynamicCast(OSDictionary, properties);\n"
            "\tOSCollectionIterator * keys;\n"
            "\tOSObject * next;\n"
            "\tchar who[32] = \"?\";\n\n"
            "\tif (dict == NULL) {\n"
            "\t\treturn kIOReturnBadArgument;\n"
            "\t}\n"
            "\tkeys = OSCollectionIterator::withCollection(dict);\n"
            "\tif (keys == NULL) {\n"
            "\t\treturn kIOReturnNoMemory;\n"
            "\t}\n"
            "\tproc_selfname(who, sizeof(who));\n"
            "\twhile ((next = keys->getNextObject()) != NULL) {\n"
            "\t\tconst OSSymbol * key = OSDynamicCast(OSSymbol, next);\n"
            "\t\tOSObject * value = key != NULL ? dict->getObject(key) : NULL;\n"
            "\t\tif (key == NULL || value == NULL) {\n"
            "\t\t\tcontinue;\n"
            "\t\t}\n"
            "\t\tif (macosWledSlider() && f44HandleDisplayBrightnessProp(who, key, value)) {\n"
            "\t\t\tcontinue;\n"
            "\t\t}\n"
            "\t\tsetProperty(key, value);\n"
            "\t}\n"
            "\tkeys->release();\n"
            "\treturn kIOReturnSuccess;\n"
            "}",
            "impl_wled_slider_bridge_and_iobacklightdisplay",
        ),
        (
            "F44_05_APPLEBL_SETPROPS",
            "\t\tif (key->isEqualTo(\"DisplayBrightnessFactor\") || key->isEqualTo(\"DisplayBrightnessFactorWithFade\")) {\n"
            "\t\t\tif (backlightNumber(value, &v, NULL)) {\n"
            "\t\t\t\tbacklightApply(who, key->getCStringNoCopy(), v, 0);\n"
            "\t\t\t}\n"
            "\t\t} else if (key->isEqualTo(\"brightness\") && backlightNumber(value, &v, &max)) {",
            "\t\tif (macosWledSlider() && f44HandleDisplayBrightnessProp(who, key, value)) { /* F44_05_APPLEBL_SETPROPS */\n"
            "\t\t\tcontinue;\n"
            "\t\t}\n"
            "\t\tif (key->isEqualTo(\"DisplayBrightnessFactor\") || key->isEqualTo(\"DisplayBrightnessFactorWithFade\")) {\n"
            "\t\t\tif (backlightNumber(value, &v, NULL)) {\n"
            "\t\t\t\tbacklightApply(who, key->getCStringNoCopy(), v, 0);\n"
            "\t\t\t}\n"
            "\t\t} else if (key->isEqualTo(\"brightness\") && backlightNumber(value, &v, &max)) {",
            "apple_backlight_wled_slider_hook",
        ),
        (
            "F44_05_APPLEBL_SAVE_PTR",
            "\t\tbl->publishParameters(32768);\n"
            "\t\tbl->registerService();",
            "\t\tuint32_t initNorm = macosWledSlider() ? vayu_f44_wled_raw_to_norm16(vayu_wled_get()) : 32768u; /* F44_05_APPLEBL_SAVE_PTR */\n"
            "\t\tif (initNorm == 0u) initNorm = 32768u;\n"
            "\t\tbl->publishParameters(initNorm);\n"
            "\t\tgF44AppleBacklight = bl;\n"
            "\t\tbl->registerService();",
            "save_apple_backlight_ptr",
        ),
    ]
    return patch_file(path, ops, check_only)


def patch_vayu_mac_trackpad_h(root: pathlib.Path, check_only: bool) -> bool:
    path = root / "iokit" / "Kernel" / "vayu_mac_trackpad.h"
    ops = [
        (
            "F44_05_TP_SET_MODE",
            "\ts->four_tracking = false;\n"
            "\ts->four_ruined = false;\n"
            "\ts->four_peak = 0u;\n"
            "}",
            "\ts->four_tracking = false;\n"
            "\ts->four_ruined = false;\n"
            "\ts->four_peak = 0u;\n"
            "}\n\n"
            "/* F44_05_TP_SET_MODE: safe runtime toggle for applyMode()/toggleMode() when no fingers are down */\n"
            "static inline bool\n"
            "vmt_set_mode(struct vmt_state *s, bool trackpad_mode)\n"
            "{\n"
            "\tif (s == NULL || !s->cfg.enabled || s->active_count != 0u) {\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tif (s->trackpad_mode == trackpad_mode) {\n"
            "\t\treturn true;\n"
            "\t}\n"
            "\ts->trackpad_mode = trackpad_mode;\n"
            "\tvmt_reset_gesture_state(s);\n"
            "\treturn true;\n"
            "}",
            "add_vmt_set_mode",
        ),
        (
            "F44_05_TP_INIT_DELTA",
            "\t\t\tif (dist >= s->cfg.tap_slop_px) {\n"
            "\t\t\t\ts->state = VMT_ONE_MOVE;\n"
            "\t\t\t\ts->four_ruined = true;\n"
            "\t\t\t\tuint64_t dt = now_us > prev_us ? (now_us - prev_us) : 0ULL;\n"
            "\t\t\t\tvmt_emit_rel_accel(s, px - prev_x, py - prev_y, dt, 0u, VMT_TAG_MOVE, out, out_cap, &count);\n"
            "\t\t\t}",
            "\t\t\tif (dist >= s->cfg.tap_slop_px) {\n"
            "\t\t\t\t/* F44_05_TP_INIT_DELTA: preserve initial displacement from start_x/start_y */\n"
            "\t\t\t\ts->state = VMT_ONE_MOVE;\n"
            "\t\t\t\ts->four_ruined = true;\n"
            "\t\t\t\tuint64_t dt = now_us > f->down_us ? (now_us - f->down_us) : 0ULL;\n"
            "\t\t\t\tvmt_emit_rel_accel(s, px - f->start_x, py - f->start_y, dt, 0u, VMT_TAG_MOVE, out, out_cap, &count);\n"
            "\t\t\t}",
            "preserve_initial_move_delta",
        ),
        (
            "F44_05_TP_DRAG_INIT_DELTA",
            "\t\t\tif (dist >= 4) {\n"
            "\t\t\t\t/* Moved during double-tap-and-hold -> engage drag lock immediately */\n"
            "\t\t\t\ts->state = VMT_DRAG;\n"
            "\t\t\t\ts->held_buttons = 1u;\n"
            "\t\t\t\ts->has_last_tap = false;\n"
            "\t\t\t\ts->four_ruined = true;\n"
            "\t\t\t\tuint64_t dt = now_us > prev_us ? (now_us - prev_us) : 0ULL;\n"
            "\t\t\t\tvmt_emit(out, out_cap, &count, VMT_OUT_REL, 1u, 0, 0, 0u, 0u, VMT_TAG_DRAG);\n"
            "\t\t\t\tvmt_emit_rel_accel(s, px - prev_x, py - prev_y, dt, 1u, VMT_TAG_DRAG, out, out_cap, &count);\n"
            "\t\t\t}",
            "\t\t\tif (dist >= 4) {\n"
            "\t\t\t\t/* F44_05_TP_DRAG_INIT_DELTA: preserve initial drag displacement from start_x/start_y */\n"
            "\t\t\t\ts->state = VMT_DRAG;\n"
            "\t\t\t\ts->held_buttons = 1u;\n"
            "\t\t\t\ts->has_last_tap = false;\n"
            "\t\t\t\ts->four_ruined = true;\n"
            "\t\t\t\tuint64_t dt = now_us > f->down_us ? (now_us - f->down_us) : 0ULL;\n"
            "\t\t\t\tvmt_emit(out, out_cap, &count, VMT_OUT_REL, 1u, 0, 0, 0u, 0u, VMT_TAG_DRAG);\n"
            "\t\t\t\tvmt_emit_rel_accel(s, px - f->start_x, py - f->start_y, dt, 1u, VMT_TAG_DRAG, out, out_cap, &count);\n"
            "\t\t\t}",
            "preserve_initial_drag_delta",
        ),
        (
            "F44_05_TP_SCROLL_SIGN_PENDING",
            "\t\t\tif (cdist >= s->cfg.scroll_thresh_px) {\n"
            "\t\t\t\ts->state = VMT_SCROLL;\n"
            "\t\t\t\ts->four_ruined = true;\n"
            "\t\t\t\tint32_t sign = s->cfg.natural_scroll ? 1 : -1;",
            "\t\t\tif (cdist >= s->cfg.scroll_thresh_px) {\n"
            "\t\t\t\ts->state = VMT_SCROLL;\n"
            "\t\t\t\ts->four_ruined = true;\n"
            "\t\t\t\tint32_t sign = s->cfg.natural_scroll ? -1 : 1; /* F44_05_TP_SCROLL_SIGN_PENDING */",
            "fix_scroll_sign_pending",
        ),
        (
            "F44_05_TP_SCROLL_SIGN_ACTIVE",
            "\t\t\tint32_t cx = (a->x + b->x) / 2;\n"
            "\t\t\tint32_t cy = (a->y + b->y) / 2;\n"
            "\t\t\tint32_t sign = s->cfg.natural_scroll ? 1 : -1;",
            "\t\t\tint32_t cx = (a->x + b->x) / 2;\n"
            "\t\t\tint32_t cy = (a->y + b->y) / 2;\n"
            "\t\t\tint32_t sign = s->cfg.natural_scroll ? -1 : 1; /* F44_05_TP_SCROLL_SIGN_ACTIVE */",
            "fix_scroll_sign_active",
        ),
    ]
    return patch_file(path, ops, check_only)


def patch_vayu_touch_pointer_cpp(root: pathlib.Path, check_only: bool) -> bool:
    path = root / "iokit" / "Kernel" / "VayuTouchPointer.cpp"
    ops = [
        (
            "F44_05_VTP_INC_TPLOG",
            "#include <sys/sysctl.h>\n\n"
            '#include "hid/IOHIDEventService.h"',
            "#include <sys/systm.h> /* F44_05_VTP_INC_TPLOG */\n"
            "#include <sys/sysctl.h>\n\n"
            '#include "hid/IOHIDEventService.h"',
            "include_systm",
        ),
        (
            "F44_05_VTP_LOGIC_AND_TPLOG",
            '#include "vayu_mac_trackpad.h" /* N08_MAC13_TRACKPAD */\n'
            '#include "MiniDrivers.h"',
            '#include "vayu_mac_trackpad.h" /* N08_MAC13_TRACKPAD */\n'
            '#include "vayu_mac13_input_disp_f44_logic.h" /* F44_05_VTP_LOGIC_AND_TPLOG */\n'
            '#include "MiniDrivers.h"\n\n'
            'extern "C" void loader_log_putc(char c);\n'
            'static void tpLog(const char * format, ...) __printflike(1, 2);\n\n'
            'static void\n'
            'tpLog(const char * format, ...)\n'
            '{\n'
            '\tchar line[512];\n'
            '\tva_list list;\n\n'
            '\tva_start(list, format);\n'
            '\tvsnprintf(line, sizeof(line), format, list);\n'
            '\tva_end(list);\n'
            '\tfor (const char * c = line; *c != 0; c++) {\n'
            '\t\tloader_log_putc(*c);\n'
            '\t}\n'
            '\t(IOLog)("%s", line);\n'
            '}\n'
            '#define IOLog(...) tpLog(__VA_ARGS__)',
            "add_tplog_loader_tee",
        ),
        (
            "F44_05_VTP_BTN_CHORDS_FLAG",
            "static bool gVayuTouchUx;       /* macos_touch_ux=1: the comfortable pointer (and the volume chord) */",
            "static bool gVayuTouchUx;       /* macos_touch_ux=1: the comfortable pointer (and the volume chord) */\n"
            "static bool gVayuBtnChords;     /* F44_05_VTP_BTN_CHORDS_FLAG: macos_btn_chords=1 owned by hakios.buttons.c */",
            "add_btn_chords_flag",
        ),
        (
            "F44_05_VTP_CANCEL_HOLD_DECL",
            "\tbool configure(void);\n"
            "\tvoid key(uint32_t button, bool down, uint64_t stamp);",
            "\tbool configure(void);\n"
            "\tvoid key(uint32_t button, bool down, uint64_t stamp);\n"
            "\tvoid cancelHold(void); /* F44_05_VTP_CANCEL_HOLD_DECL */",
            "decl_cancel_hold",
        ),
        (
            "F44_05_VTP_CFG_TP_SAFE_FALLBACK",
            "\tvmt_init(&fTrackpad, cfg);\n"
            "\tif (fLock != NULL) {\n"
            "\t\tIOLockUnlock(fLock);\n"
            "\t}",
            "\tvmt_init(&fTrackpad, cfg);\n"
            "\tif (cfg != NULL && cfg->enabled) { /* F44_05_VTP_CFG_TP_SAFE_FALLBACK */\n"
            "\t\t/* Keep relative fallback active so 4-finger tap never drops into broken absolute mode */\n"
            "\t\tfGesture.cfg.relative = vayu_f44_trackpad_fallback_relative(true, fGesture.cfg.relative);\n"
            "\t}\n"
            "\tif (fLock != NULL) {\n"
            "\t\tIOLockUnlock(fLock);\n"
            "\t}",
            "configure_trackpad_safe_fallback",
        ),
        (
            "F44_05_VTP_DELIVER_TP",
            "\t\tcase VMT_OUT_REL:\n"
            "\t\t\tevent = IOHIDEvent::relativePointerEvent(stamp, o->a, o->b, 0, o->buttons, fRelButtons);\n"
            "\t\t\tif (event != NULL) {\n"
            "\t\t\t\tfRelButtons = o->buttons;\n"
            "\t\t\t}\n"
            "\t\t\tbreak;\n"
            "\t\tcase VMT_OUT_SCROLL: /* F41_08_MAC13_TP_DELIVER: propagate pixel-units flag matching deliver() */\n"
            "\t\t\tevent = IOHIDEvent::scrollEvent(stamp, o->a, o->b, 0,\n"
            "\t\t\t    gVayuScrollPx ? kIOHIDEventOptionIsPixelUnits : 0);\n"
            "\t\t\tbreak;\n"
            "\t\tcase VMT_OUT_ZOOM:\n"
            "\t\t\t/* Optional magnification bridge; key-combo mode emits VMT_OUT_KEY_COMBO directly */\n"
            "\t\t\tif (gVayuHIDLog) {\n"
            "\t\t\t\tIOLog(\"VayuTouchPointer: trackpad zoom delta=%d q8=%d\\n\", o->a, o->b);\n"
            "\t\t\t}\n"
            "\t\t\tbreak;\n"
            "\t\tcase VMT_OUT_KEY_COMBO:\n"
            "\t\t\t/* Real runtime gVayuKeyboard != NULL check (weak symbol check is always true in same TU) */\n"
            "\t\t\t(void)vmt_dispatch_key_combo(gVayuKeyboard != NULL, vayu_trackpad_hid_key_cb, NULL,\n"
            "\t\t\t    o->mod_usage, o->key_usage);\n"
            "\t\t\tbreak;\n"
            "\t\tcase VMT_OUT_MODE_TOGGLE:\n"
            "\t\t\tsetProperty(\"VayuMode\", o->a ? \"trackpad\" : (fGesture.cfg.relative ? \"trackpad\" : \"absolute\"));\n"
            "\t\t\tif (o->a == 0) {\n"
            "\t\t\t\tstruct vtg_config saved_cfg = fGesture.cfg;\n"
            "\t\t\t\tvtg_init(&fGesture, &saved_cfg);\n"
            "\t\t\t}\n"
            "\t\t\tIOLog(\"VayuTouchPointer: 4-finger tap -> %s mode\\n\", o->a ? \"trackpad\" : \"direct\");\n"
            "\t\t\tbreak;",
            "\t\tcase VMT_OUT_REL: /* F44_05_VTP_DELIVER_TP */\n"
            "\t\t\tevent = IOHIDEvent::relativePointerEvent(stamp, o->a, o->b, 0, o->buttons, fRelButtons);\n"
            "\t\t\tif (event != NULL) {\n"
            "\t\t\t\tfRelButtons = o->buttons;\n"
            "\t\t\t\tgVayuReports[VTG_REL]++;\n"
            "\t\t\t}\n"
            "\t\t\tbreak;\n"
            "\t\tcase VMT_OUT_SCROLL:\n"
            "\t\t\tevent = IOHIDEvent::scrollEvent(stamp, o->a, o->b, 0,\n"
            "\t\t\t    gVayuScrollPx ? kIOHIDEventOptionIsPixelUnits : 0);\n"
            "\t\t\tif (event != NULL) {\n"
            "\t\t\t\tgVayuReports[VTG_SCROLL]++;\n"
            "\t\t\t}\n"
            "\t\t\tbreak;\n"
            "\t\tcase VMT_OUT_ZOOM: {\n"
            "\t\t\t/* Wire VMT_OUT_ZOOM: Cmd+/Cmd- under pinch_key_mode=1, else native zoomEvent */\n"
            "\t\t\tbool batch_has_pinch_key = false;\n"
            "\t\t\tfor (int j = 0; j < count; j++) {\n"
            "\t\t\t\tif (out[j].kind == VMT_OUT_KEY_COMBO && out[j].tag == VMT_TAG_PINCH) {\n"
            "\t\t\t\t\tbatch_has_pinch_key = true;\n"
            "\t\t\t\t\tbreak;\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t\tif (fTrackpad.cfg.pinch_key_mode) {\n"
            "\t\t\t\tuint16_t zmod = 0, zkey = 0;\n"
            "\t\t\t\tif (!batch_has_pinch_key &&\n"
            "\t\t\t\t    vayu_f44_zoom_to_key_combo(o->a, fTrackpad.cfg.pinch_thresh_px, &zmod, &zkey)) {\n"
            "\t\t\t\t\tif (vmt_dispatch_key_combo(gVayuKeyboard != NULL, vayu_trackpad_hid_key_cb, NULL, zmod, zkey)) {\n"
            "\t\t\t\t\t\tgVayuKeys += 2;\n"
            "\t\t\t\t\t}\n"
            "\t\t\t\t}\n"
            "\t\t\t} else {\n"
            "\t\t\t\tIOFixed zfix = (IOFixed)vayu_f44_zoom_q8_to_fixed16(o->b);\n"
            "\t\t\t\tif (zfix != 0) {\n"
            "\t\t\t\t\tevent = IOHIDEvent::zoomEvent(stamp, 0, 0, zfix, 0);\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t\tif (gVayuHIDLog) {\n"
            "\t\t\t\tIOLog(\"VayuTouchPointer: trackpad zoom delta=%d q8=%d pinch_keys=%u\\n\",\n"
            "\t\t\t\t    o->a, o->b, fTrackpad.cfg.pinch_key_mode ? 1u : 0u);\n"
            "\t\t\t}\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t\tcase VMT_OUT_KEY_COMBO:\n"
            "\t\t\tif (vmt_dispatch_key_combo(gVayuKeyboard != NULL, vayu_trackpad_hid_key_cb, NULL,\n"
            "\t\t\t    o->mod_usage, o->key_usage)) {\n"
            "\t\t\t\tgVayuKeys += 2;\n"
            "\t\t\t}\n"
            "\t\t\tbreak;\n"
            "\t\tcase VMT_OUT_MODE_TOGGLE:\n"
            "\t\t\tgVayuTouchMode = gVayuTouchModeSet = (o->a != 0) ? 1 : 0;\n"
            "\t\t\tif (o->a == 0) {\n"
            "\t\t\t\tstruct vtg_config saved_cfg = fGesture.cfg;\n"
            "\t\t\t\tsaved_cfg.relative = vayu_f44_trackpad_fallback_relative(fTrackpad.cfg.enabled, saved_cfg.relative);\n"
            "\t\t\t\tvtg_init(&fGesture, &saved_cfg);\n"
            "\t\t\t}\n"
            "\t\t\tsetProperty(\"VayuMode\", o->a ? \"trackpad\" : (fGesture.cfg.relative ? \"trackpad-basic\" : \"absolute\"));\n"
            "\t\t\tIOLog(\"VayuTouchPointer: 4-finger tap -> %s mode (clients=%u)\\n\",\n"
            "\t\t\t    o->a ? \"trackpad\" : (fGesture.cfg.relative ? \"trackpad-basic\" : \"absolute\"), clientCount());\n"
            "\t\t\tbreak;",
            "deliver_trackpad_zoom_mode_telemetry",
        ),
        (
            "F44_05_VTP_POST_APPLYMODE",
            "\tIOLockLock(fLock);\n"
            "\tif (fTrackpad.cfg.enabled) { /* N08_MAC13_TRACKPAD */\n"
            "\t\tbool was_tp = vmt_is_trackpad_mode(&fTrackpad);\n"
            "\t\tstruct vmt_out tp_out[VMT_OUT_MAX];\n"
            "\t\tint tp_n = vmt_touch(&fTrackpad, type, finger, x, y, abs_to_us(stamp), tp_out, VMT_OUT_MAX);\n"
            "\t\tif (tp_n > 0) {\n"
            "\t\t\tdeliverTrackpad(tp_out, tp_n, stamp);\n"
            "\t\t}\n"
            "\t\tif (was_tp || vmt_is_trackpad_mode(&fTrackpad)) {\n"
            "\t\t\trearm();\n"
            "\t\t\tIOLockUnlock(fLock);\n"
            "\t\t\treturn;\n"
            "\t\t}\n"
            "\t}\n"
            "\tapplyMode(); /* F41_08_MAC13_TP_APPLYMODE: restore kern.macos_touch_mode & volume-chord */",
            "\tIOLockLock(fLock);\n"
            "\tapplyMode(); /* F44_05_VTP_POST_APPLYMODE: apply kern.macos_touch_mode before trackpad dispatch */\n"
            "\tif (fTrackpad.cfg.enabled) { /* N08_MAC13_TRACKPAD */\n"
            "\t\tbool was_tp = vmt_is_trackpad_mode(&fTrackpad);\n"
            "\t\tstruct vmt_out tp_out[VMT_OUT_MAX];\n"
            "\t\tint tp_n = vmt_touch(&fTrackpad, type, finger, x, y, abs_to_us(stamp), tp_out, VMT_OUT_MAX);\n"
            "\t\tif (tp_n > 0) {\n"
            "\t\t\tdeliverTrackpad(tp_out, tp_n, stamp);\n"
            "\t\t}\n"
            "\t\tif (was_tp || vmt_is_trackpad_mode(&fTrackpad)) {\n"
            "\t\t\trearm();\n"
            "\t\t\tIOLockUnlock(fLock);\n"
            "\t\t\treturn;\n"
            "\t\t}\n"
            "\t}",
            "post_applymode_before_trackpad",
        ),
        (
            "F44_05_VTP_APPLY_TOGGLE_MODE",
            "void\n"
            "VayuTouchPointer::applyMode(void)\n"
            "{\n"
            "\tbool want = gVayuTouchMode != 0;\n\n"
            "\tif (!gVayuTouchUx) {\n"
            "\t\tgVayuTouchMode = gVayuTouchModeSet;     /* (macos_touch_ux=1 only: macos_hid_rel is fixed at start) */\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif ((fGesture.cfg.relative ? 1 : 0) == (want ? 1 : 0)) {\n"
            "\t\tgVayuTouchModeSet = want;\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (!vtg_set_mode(&fGesture, want)) {\n"
            "\t\tgVayuTouchMode = gVayuTouchModeSet;     /* (a finger is down: the machine keeps the mode it has) */\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tgVayuTouchModeSet = want;\n"
            "\tsetProperty(\"VayuMode\", want ? \"trackpad\" : \"absolute\");\n"
            "\tIOLog(\"VayuTouchPointer: %s mode, applied at the next sample (kern.macos_touch_mode or the volume chord)\\n\",\n"
            "\t    want ? \"trackpad\" : \"absolute\");\n"
            "}\n\n"
            "/* The chord's and the sysctl's switch, from outside a sample: false while a finger is down. */\n"
            "bool\n"
            "VayuTouchPointer::toggleMode(void)\n"
            "{\n"
            "\tbool ok;\n\n"
            "\tif (!gVayuTouchUx || fLock == NULL) {\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tIOLockLock(fLock);\n"
            "\tok = vtg_set_mode(&fGesture, !fGesture.cfg.relative);\n"
            "\tif (ok) {\n"
            "\t\tgVayuTouchMode = fGesture.cfg.relative ? 1 : 0;\n"
            "\t\tgVayuTouchModeSet = gVayuTouchMode;\n"
            "\t\tsetProperty(\"VayuMode\", fGesture.cfg.relative ? \"trackpad\" : \"absolute\");\n"
            "\t\tIOLog(\"VayuTouchPointer: %s mode (macos_touch_ux=1: the volume chord)\\n\",\n"
            "\t\t    fGesture.cfg.relative ? \"trackpad\" : \"absolute\");\n"
            "\t} else {\n"
            "\t\tIOLog(\"VayuTouchPointer: the mode is not switched while a finger is down\\n\");\n"
            "\t}\n"
            "\tIOLockUnlock(fLock);\n"
            "\treturn ok;\n"
            "}",
            "void\n"
            "VayuTouchPointer::applyMode(void)\n"
            "{\n"
            "\t/* F44_05_VTP_APPLY_TOGGLE_MODE: keep fTrackpad.trackpad_mode & safe relative fallback in sync */\n"
            "\tbool want = gVayuTouchMode != 0;\n\n"
            "\tif (fTrackpad.cfg.enabled) {\n"
            "\t\tbool cur = vmt_is_trackpad_mode(&fTrackpad);\n"
            "\t\tif (!gVayuTouchUx) {\n"
            "\t\t\tgVayuTouchMode = cur ? 1 : 0;\n"
            "\t\t\tgVayuTouchModeSet = gVayuTouchMode;\n"
            "\t\t\treturn;\n"
            "\t\t}\n"
            "\t\tif (cur == want) {\n"
            "\t\t\tgVayuTouchModeSet = want ? 1 : 0;\n"
            "\t\t\treturn;\n"
            "\t\t}\n"
            "\t\tif (!vmt_set_mode(&fTrackpad, want)) {\n"
            "\t\t\tgVayuTouchMode = gVayuTouchModeSet;\n"
            "\t\t\treturn;\n"
            "\t\t}\n"
            "\t\tif (!want) {\n"
            "\t\t\t(void)vtg_set_mode(&fGesture, vayu_f44_trackpad_fallback_relative(true, fGesture.cfg.relative));\n"
            "\t\t}\n"
            "\t\tgVayuTouchModeSet = want ? 1 : 0;\n"
            "\t\tsetProperty(\"VayuMode\", want ? \"trackpad\" : \"trackpad-basic\");\n"
            "\t\tIOLog(\"VayuTouchPointer: %s mode, applied at the next sample (fTrackpad synced)\\n\",\n"
            "\t\t    want ? \"trackpad\" : \"trackpad-basic\");\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (!gVayuTouchUx) {\n"
            "\t\tgVayuTouchMode = gVayuTouchModeSet;\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif ((fGesture.cfg.relative ? 1 : 0) == (want ? 1 : 0)) {\n"
            "\t\tgVayuTouchModeSet = want;\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (!vtg_set_mode(&fGesture, want)) {\n"
            "\t\tgVayuTouchMode = gVayuTouchModeSet;\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tgVayuTouchModeSet = want;\n"
            "\tsetProperty(\"VayuMode\", want ? \"trackpad\" : \"absolute\");\n"
            "\tIOLog(\"VayuTouchPointer: %s mode, applied at the next sample (kern.macos_touch_mode or the volume chord)\\n\",\n"
            "\t    want ? \"trackpad\" : \"absolute\");\n"
            "}\n\n"
            "/* The chord's and the sysctl's switch, from outside a sample: false while a finger is down. */\n"
            "bool\n"
            "VayuTouchPointer::toggleMode(void)\n"
            "{\n"
            "\tbool ok;\n\n"
            "\tif (!gVayuTouchUx || fLock == NULL) {\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tIOLockLock(fLock);\n"
            "\tif (fTrackpad.cfg.enabled) {\n"
            "\t\tbool want = !vmt_is_trackpad_mode(&fTrackpad);\n"
            "\t\tok = vmt_set_mode(&fTrackpad, want);\n"
            "\t\tif (ok) {\n"
            "\t\t\tif (!want) {\n"
            "\t\t\t\t(void)vtg_set_mode(&fGesture, vayu_f44_trackpad_fallback_relative(true, fGesture.cfg.relative));\n"
            "\t\t\t}\n"
            "\t\t\tgVayuTouchMode = want ? 1 : 0;\n"
            "\t\t\tgVayuTouchModeSet = gVayuTouchMode;\n"
            "\t\t\tsetProperty(\"VayuMode\", want ? \"trackpad\" : \"trackpad-basic\");\n"
            "\t\t\tIOLog(\"VayuTouchPointer: %s mode (fTrackpad synced)\\n\", want ? \"trackpad\" : \"trackpad-basic\");\n"
            "\t\t} else {\n"
            "\t\t\tIOLog(\"VayuTouchPointer: the mode is not switched while a finger is down\\n\");\n"
            "\t\t}\n"
            "\t\tIOLockUnlock(fLock);\n"
            "\t\treturn ok;\n"
            "\t}\n"
            "\tok = vtg_set_mode(&fGesture, !fGesture.cfg.relative);\n"
            "\tif (ok) {\n"
            "\t\tgVayuTouchMode = fGesture.cfg.relative ? 1 : 0;\n"
            "\t\tgVayuTouchModeSet = gVayuTouchMode;\n"
            "\t\tsetProperty(\"VayuMode\", fGesture.cfg.relative ? \"trackpad\" : \"absolute\");\n"
            "\t\tIOLog(\"VayuTouchPointer: %s mode (macos_touch_ux=1: the volume chord)\\n\",\n"
            "\t\t    fGesture.cfg.relative ? \"trackpad\" : \"absolute\");\n"
            "\t} else {\n"
            "\t\tIOLog(\"VayuTouchPointer: the mode is not switched while a finger is down\\n\");\n"
            "\t}\n"
            "\tIOLockUnlock(fLock);\n"
            "\treturn ok;\n"
            "}",
            "fix_apply_and_toggle_mode",
        ),
        (
            "F44_05_VTP_CANCEL_HOLD_IMPL",
            "void\n"
            "VayuHIDButtons::key(uint32_t button, bool down, uint64_t stamp)\n"
            "{\n"
            "\tUInt32 usage;\n\n"
            "\tif (gVayuTouchUx && (button == HAKIOS_BUTTON_VOLUME_UP || button == HAKIOS_BUTTON_VOLUME_DOWN) &&\n"
            "\t    vayuChord(button, down, stamp)) {\n"
            "\t\treturn;                 /* (the chord's own keys are not macOS's) */\n"
            "\t}",
            "/* F44_05_VTP_CANCEL_HOLD_IMPL: cancel power hold/sleep when Power+Vol chord fires in hakios.buttons.c */\n"
            "void\n"
            "VayuHIDButtons::cancelHold(void)\n"
            "{\n"
            "\tif (fLock == NULL || fHold == NULL) {\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tIOLockLock(fLock);\n"
            "\tif (fDown) {\n"
            "\t\tfLong = true;\n"
            "\t\tthread_call_cancel(fHold);\n"
            "\t}\n"
            "\tIOLockUnlock(fLock);\n"
            "}\n\n"
            "extern \"C\" void\n"
            "vayu_hid_cancel_power_hold(void)\n"
            "{\n"
            "\tif (gVayuButtons != NULL) {\n"
            "\t\tgVayuButtons->cancelHold();\n"
            "\t}\n"
            "}\n\n"
            "void\n"
            "VayuHIDButtons::key(uint32_t button, bool down, uint64_t stamp)\n"
            "{\n"
            "\tUInt32 usage;\n\n"
            "\tif (gVayuTouchUx && !gVayuBtnChords && (button == HAKIOS_BUTTON_VOLUME_UP || button == HAKIOS_BUTTON_VOLUME_DOWN) &&\n"
            "\t    vayuChord(button, down, stamp)) {\n"
            "\t\treturn;                 /* (the chord's own keys are not macOS's) */\n"
            "\t}",
            "impl_cancel_hold_and_chord_guard",
        ),
        (
            "F44_05_VTP_START_SYNC",
            "\t\t\tpointer->configureTrackpad(&tp_cfg);\n"
            "\t\t\tIOLog(\"VayuTouchPointer: virtual trackpad ON (natural=%u pinch_keys=%u)\\n\", tp_nat != 0, tp_pkeys != 0);",
            "\t\t\tpointer->configureTrackpad(&tp_cfg);\n"
            "\t\t\tgVayuTouchMode = gVayuTouchModeSet = 1; /* F44_05_VTP_START_SYNC */\n"
            "\t\t\tIOLog(\"VayuTouchPointer: virtual trackpad ON (natural=%u pinch_keys=%u rot=%u)\\n\",\n"
            "\t\t\t    tp_nat != 0, tp_pkeys != 0, rot);",
            "start_sync_touch_mode",
        ),
        (
            "F44_05_VTP_PARSE_CHORDS",
            "\tPE_parse_boot_argn(\"macos_touch_ux\", &touch_ux, sizeof(touch_ux));\n"
            "\tgVayuTouchUx = touch_ux != 0;",
            "\tPE_parse_boot_argn(\"macos_touch_ux\", &touch_ux, sizeof(touch_ux));\n"
            "\tgVayuTouchUx = touch_ux != 0;\n"
            "\t{\n"
            "\t\tuint32_t btn_chords = 0; /* F44_05_VTP_PARSE_CHORDS */\n"
            "\t\tPE_parse_boot_argn(\"macos_btn_chords\", &btn_chords, sizeof(btn_chords));\n"
            "\t\tgVayuBtnChords = btn_chords != 0;\n"
            "\t}",
            "parse_btn_chords_bootarg",
        ),
    ]
    return patch_file(path, ops, check_only)


def patch_hakios_buttons_c(root: pathlib.Path, check_only: bool) -> bool:
    path = root / "bsd" / "dev" / "hakios.buttons.c"
    ops = [
        (
            "F44_05_BTN_INC",
            "#include <sys/hakios.input.h>\n"
            "#include <sys/systm.h>",
            "#include <sys/hakios.input.h>\n"
            "#include <sys/systm.h>\n"
            "#include <sys/vayu_wled.h> /* F44_05_BTN_INC */\n"
            "#include <sys/vayu_mac13_input_disp_f44_logic.h>",
            "include_wled_and_logic",
        ),
        (
            "F44_05_BTN_CHORD_STATE",
            "extern bool (*hakios_display_power)(bool on);  /* MiniIOMobileFramebuffer.cpp: the backlight, if a driver has one */",
            "extern bool (*hakios_display_power)(bool on);  /* MiniIOMobileFramebuffer.cpp: the backlight, if a driver has one */\n"
            "extern void vayu_hid_cancel_power_hold(void) __attribute__((weak)); /* F44_05_BTN_CHORD_STATE */\n"
            "static struct vayu_f44_btn_chord gMacBtnChords;\n"
            "static bool gMacPwrBtnActive;\n\n"
            "static bool\n"
            "buttons_send_hid_key(void *ctx, uint32_t usage, bool down)\n"
            "{\n"
            "\t(void)ctx;\n"
            "\treturn vayu_hid_key(usage, down);\n"
            "}",
            "add_chord_state_and_bridge",
        ),
        (
            "F44_05_BTN_CHORD_LOOK",
            "\tif (pressed && b == &power) {\n"
            "\t\tbool (*display_power)(bool) = os_atomic_load(&hakios_display_power, acquire);\n\n"
            "\t\tif (display_power != NULL) {\n"
            "\t\t\tdisplay_power(true);\n"
            "\t\t}\n"
            "\t}\n"
            "\thakios_touch_post(pressed ? HAKIOS_BUTTON_DOWN : HAKIOS_BUTTON_UP, b->record, 0, 0);",
            "\tif (pressed && b == &power && !gMacPwrBtnActive) { /* F44_05_BTN_CHORD_LOOK */\n"
            "\t\tbool (*display_power)(bool) = os_atomic_load(&hakios_display_power, acquire);\n\n"
            "\t\tif (display_power != NULL) {\n"
            "\t\t\tdisplay_power(true);\n"
            "\t\t}\n"
            "\t}\n"
            "\tstruct vayu_f44_chord_result cres;\n"
            "\tvayu_f44_btn_chord_feed(&gMacBtnChords, b->record, pressed, &cres);\n"
            "\tif (cres.cancel_power_hold && vayu_hid_cancel_power_hold != NULL) {\n"
            "\t\tvayu_hid_cancel_power_hold();\n"
            "\t}\n"
            "\tif (cres.action == VAYU_F44_CHORD_ACCESSIBILITY_KBD) {\n"
            "\t\tbool ok = vayu_f44_dispatch_accessibility_kbd(buttons_send_hid_key, NULL);\n"
            "\t\tprintf(\"buttons: chord VolUp+VolDown -> AssistiveControl (LALT+LGUI+F5) %s\\n\",\n"
            "\t\t    ok ? \"sent\" : \"no keyboard\");\n"
            "\t} else if (cres.action == VAYU_F44_CHORD_WLED_UP || cres.action == VAYU_F44_CHORD_WLED_DOWN) {\n"
            "\t\tint32_t dir = (cres.action == VAYU_F44_CHORD_WLED_UP) ? 1 : -1;\n"
            "\t\tuint32_t cur = vayu_wled_get();\n"
            "\t\tuint32_t next = vayu_f44_wled_chord_step(cur, dir);\n"
            "\t\tbool ok = vayu_wled_set(next);\n"
            "\t\tprintf(\"buttons: chord Power+%s -> WLED %u -> %u (128..3600) %s\\n\",\n"
            "\t\t    dir > 0 ? \"VolUp\" : \"VolDown\", cur, next, ok ? \"ok\" : \"skipped\");\n"
            "\t}\n"
            "\tif (cres.forward_to_hid) {\n"
            "\t\thakios_touch_post(pressed ? HAKIOS_BUTTON_DOWN : HAKIOS_BUTTON_UP, b->record, 0, 0);\n"
            "\t}",
            "wire_chords_in_button_look",
        ),
        (
            "F44_05_BTN_CHORD_INIT",
            "\tif (kernel_thread_start(buttons_thread, (void *)(uintptr_t)steps, &thread) == KERN_SUCCESS) {",
            "\t{\n"
            "\t\t/* F44_05_BTN_CHORD_INIT: opt-in macos_btn_chords=1 (default 0) */\n"
            "\t\tuint32_t chords = 0, pwr_btn = 0;\n"
            "\t\tPE_parse_boot_argn(\"macos_btn_chords\", &chords, sizeof(chords));\n"
            "\t\tPE_parse_boot_argn(\"macos_pwr_btn\", &pwr_btn, sizeof(pwr_btn));\n"
            "\t\tgMacPwrBtnActive = (pwr_btn != 0);\n"
            "\t\tvayu_f44_btn_chord_init(&gMacBtnChords, chords != 0);\n"
            "\t\tif (chords != 0) {\n"
            "\t\t\tprintf(\"buttons: macos_btn_chords=1: VolUp+VolDown=AssistiveControl (LALT+LGUI+F5), \"\n"
            "\t\t\t    \"Power+VolUp/Down=WLED +-15%% (128..3600)\\n\");\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (kernel_thread_start(buttons_thread, (void *)(uintptr_t)steps, &thread) == KERN_SUCCESS) {",
            "init_chords_bootarg",
        ),
    ]
    return patch_file(path, ops, check_only)


def apply_all(root: pathlib.Path, check_only: bool) -> list[str]:
    changed: list[str] = []
    hdr_src = SCRIPT_DIR / LOGIC_HDR_NAME

    for dst in (
        root / "iokit" / "Kernel" / LOGIC_HDR_NAME,
        root / "bsd" / "sys" / LOGIC_HDR_NAME,
    ):
        if sync_file(hdr_src, dst, check_only):
            changed.append(str(dst))

    for fn, rel in (
        (patch_vayu_wled_h, "bsd/sys/vayu_wled.h"),
        (patch_vayu_wled_c, "bsd/dev/vayu_wled.c"),
        (patch_mini_iomfb_cpp, "iokit/Kernel/MiniIOMobileFramebuffer.cpp"),
        (patch_vayu_mac_trackpad_h, "iokit/Kernel/vayu_mac_trackpad.h"),
        (patch_vayu_touch_pointer_cpp, "iokit/Kernel/VayuTouchPointer.cpp"),
        (patch_hakios_buttons_c, "bsd/dev/hakios.buttons.c"),
    ):
        if fn(root, check_only):
            changed.append(str(root / rel))

    return changed


def main() -> int:
    parser = argparse.ArgumentParser(description="Apply F44-05 macOS 13.4 input/display/WLED/chords patches")
    parser.add_argument("--root", required=True, help="Path to XNU tree root (e.g. mac-f12/tree)")
    parser.add_argument("--check", action="store_true", help="Dry-run: verify anchors and braces without writing")
    args = parser.parse_args()

    root = pathlib.Path(args.root).resolve()
    changed = apply_all(root, check_only=args.check)
    mode = "CHECK" if args.check else "APPLY"
    print(f"[F44-05 {mode}] root={root} changed={len(changed)}")
    for item in changed:
        print(f"  - {item}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

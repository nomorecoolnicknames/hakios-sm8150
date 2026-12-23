#!/usr/bin/env python3
"""
apply_f46_09_i16_camera_05x.py: 2-pass idempotent, brace-checked patcher for F46-09
(iOS 16.5 Camera.app [0.5x | 1x] DualWide Zoom Pill & Physical Sensor-Switching Fix).

Targets (in --src-dir, e.g. i16-f12/ul/userland/src):
  1. vayu_cam_05x_f46_logic.h  (copied alongside inject_app.c / camera_device.c / inject_media.c)
  2. inject_app.c:
       - Seatbelt EPERM-safe boot-arg resolution (8192 B kern.bootargs + opt-in-safe
         CMCapture.framework/D22/AVCaptureSession.plist DualWide marker fallback)
       - AVGestalt extra float keys (AVGQAggregateDevicePhotoZoomFactor=10.0,
         AVGQAggregateDeviceVideoZoomFactor=6.0)
       - Real iOS 16.5 (20F66) CAMCaptureCapabilities selectors + +[CAMCaptureCapabilities capabilities]
         metaclass singleton ivar patch hook (fixes prewarmed singleton & missing 4/5-arg selectors)
       - Real iOS 16.5 +[CAMZoomControlUtilities shouldApplyContinuousZoomForMode:...] emitting
         exact 3-point DualWide arrays ({1.0,2.0,10.0}/{0.5,1.0,5.0} Photo; {1.0,2.0,6.0}/{0.5,1.0,3.0} Video)
       - Real iOS 16.5 CAMZoomControl hooks:
           -configureForContinuousZoomWithZoomFactor:zoomPoints:animated: (BOOL)
           -_configureForControlMode:zoomFactor:zoomPoints:zoomFactors:displayZoomFactors:zoomButtonContentType:compactPlatterLayout:animated:
           -configureForToggleOnlyWithZoomFactor:displayZoomFactor:
         guaranteeing controlMode=0 (Continuous, platter ON), 3 zoomPoints -> 2 pills [0.5 | 1x],
         launch logical zoom 2.0 -> 1x Wide (IMX582), NEVER touching Front camera
       - Viewfinder zoom delegate hooks using vayu_f46_map_display_zoom / vayu_f46_map_logical_zoom
         (< 1.95 -> OV8856 (3), >= 1.95 -> IMX582 (1))
  3. camera_device.c:
       - Unifies DualWide ZoomFactor -> physical sensor switching threshold (< 1.95 -> OV8856 (3),
         >= 1.95 -> IMX582 (1)) under vayu_cam_05x_f46 / vayu_cam_05x_f42
       - Resets vayu_desired_sensor = 1 (IMX582 1x Wide) when entering a fresh DualWide session
         in device_request_streams so Camera.app never launches stuck on 0.5x
  4. inject_media.c:
       - Adds DisplayVideoZoomFactorMultiplier = @(0.5) on built-in_video:6 in vayu_f42_patch_fcs_attrs

Usage:
  python3 apply_f46_09_i16_camera_05x.py --src-dir /path/to/userland/src --dry-run
  python3 apply_f46_09_i16_camera_05x.py --src-dir /path/to/userland/src --apply
  python3 apply_f46_09_i16_camera_05x.py --src-dir /path/to/userland/src --check
"""
import argparse
import hashlib
import os
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
HEADER_NAME = "vayu_cam_05x_f46_logic.h"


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
        # Line comment
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            while i < n and src[i] != "\n":
                i += 1
            continue
        # Block comment
        if c == "/" and i + 1 < n and src[i + 1] == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                if src[i] == "\n":
                    line += 1
                i += 1
            i += 2
            continue
        # String literal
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
        # Char literal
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


def apply_hunk(text: str, marker: str, anchor: str, replacement: str, label: str, exact_replace: bool = True):
    """Idempotent single-anchor hunk application. Returns (new_text, status)."""
    if marker in text:
        return text, "ALREADY"
    count = text.count(anchor)
    if count != 1:
        raise RuntimeError(f"Hunk '{label}': expected anchor count 1, found {count}")
    if exact_replace:
        new_text = text.replace(anchor, replacement, 1)
    else:
        new_text = text.replace(anchor, anchor + replacement, 1)
    if marker not in new_text:
        raise RuntimeError(f"Hunk '{label}': marker '{marker}' missing after replacement")
    return new_text, "APPLIED"


# ---- Patch definitions for inject_app.c ----------------------------------------------------

INJECT_APP_HUNKS = [
    # 1. Header include
    (
        "inject_app:header",
        "f46_09_inject_app_hdr",
        '#include "cam_flash_f43_logic.h" /* f43_01_inject_app_hdr */\n',
        '#include "cam_flash_f43_logic.h" /* f43_01_inject_app_hdr */\n'
        '#include <errno.h>\n'
        '#include "vayu_cam_05x_f46_logic.h" /* f46_09_inject_app_hdr */\n',
    ),
    # 2. Extra AVGestalt float symbol state + f46 gate
    (
        "inject_app:avgq_state",
        "f46_09_avgq_state",
        'static bool vayu_f43_cam_flash_enabled;\n',
        'static bool vayu_f43_cam_flash_enabled;\n'
        'static bool vayu_f46_enabled; /* f46_09_avgq_state */\n'
        'static CFStringRef vayu_f46_avgq_photo_z_sym;\n'
        'static CFStringRef vayu_f46_avgq_video_z_sym;\n',
    ),
    # 3. AVGestalt float matcher: add AVGQAggregateDevicePhotoZoomFactor (10.0) & VideoZoomFactor (6.0)
    (
        "inject_app:avgq_float_match",
        "f46_09_avgq_float_match",
        '\tif (vayu_f42_avgq_syms[3] != NULL &&\n'
        '\t    (key == vayu_f42_avgq_syms[3] || CFEqual(key, vayu_f42_avgq_syms[3]))) {\n'
        '\t\t*out_val = (float)VAYU_F42_SWITCHOVER_ZOOM;\n'
        '\t\treturn true;\n'
        '\t}\n'
        '\tchar cbuf[160];\n'
        '\tif (CFGetTypeID(key) == CFStringGetTypeID() &&\n'
        '\t    CFStringGetCString(key, cbuf, sizeof(cbuf), kCFStringEncodingUTF8)) {\n'
        '\t\treturn vayu_f42_avgq_match_float_cstr(cbuf, out_val, NULL);\n'
        '\t}\n',
        '\tif (vayu_f42_avgq_syms[3] != NULL &&\n'
        '\t    (key == vayu_f42_avgq_syms[3] || CFEqual(key, vayu_f42_avgq_syms[3]))) {\n'
        '\t\t*out_val = (float)VAYU_F46_SWITCHOVER_ZOOM;\n'
        '\t\treturn true;\n'
        '\t}\n'
        '\tif (vayu_f46_enabled) { /* f46_09_avgq_float_match */\n'
        '\t\tif (vayu_f46_avgq_photo_z_sym != NULL &&\n'
        '\t\t    (key == vayu_f46_avgq_photo_z_sym || CFEqual(key, vayu_f46_avgq_photo_z_sym))) {\n'
        '\t\t\t*out_val = (float)VAYU_F46_MAX_ZOOM_PHOTO;\n'
        '\t\t\treturn true;\n'
        '\t\t}\n'
        '\t\tif (vayu_f46_avgq_video_z_sym != NULL &&\n'
        '\t\t    (key == vayu_f46_avgq_video_z_sym || CFEqual(key, vayu_f46_avgq_video_z_sym))) {\n'
        '\t\t\t*out_val = (float)VAYU_F46_MAX_ZOOM_VIDEO;\n'
        '\t\t\treturn true;\n'
        '\t\t}\n'
        '\t}\n'
        '\tchar cbuf[160];\n'
        '\tif (CFGetTypeID(key) == CFStringGetTypeID() &&\n'
        '\t    CFStringGetCString(key, cbuf, sizeof(cbuf), kCFStringEncodingUTF8)) {\n'
        '\t\tif (vayu_f46_enabled && vayu_f46_avgq_match_float(cbuf, out_val)) {\n'
        '\t\t\treturn true;\n'
        '\t\t}\n'
        '\t\treturn vayu_f42_avgq_match_float_cstr(cbuf, out_val, NULL);\n'
        '\t}\n',
    ),
    # 4. AVGestalt dlsym extra float keys
    (
        "inject_app:avgq_dlsym",
        "f46_09_avgq_dlsym",
        '\t{ /* f43_01_avgq_flash_sym */\n'
        '\t\tCFStringRef *fsp = (CFStringRef *)dlsym(RTLD_DEFAULT, "AVGQHasFlashlight");\n'
        '\t\tif (fsp != NULL && *fsp != NULL) {\n'
        '\t\t\tvayu_f43_avgq_has_flash_sym = *fsp;\n'
        '\t\t\tvayu_f42_logf("vayu_cam_05x_f43: AVGQ sym AVGQHasFlashlight -> %p\\n", (const void *)*fsp);\n'
        '\t\t}\n'
        '\t}\n',
        '\t{ /* f43_01_avgq_flash_sym */\n'
        '\t\tCFStringRef *fsp = (CFStringRef *)dlsym(RTLD_DEFAULT, "AVGQHasFlashlight");\n'
        '\t\tif (fsp != NULL && *fsp != NULL) {\n'
        '\t\t\tvayu_f43_avgq_has_flash_sym = *fsp;\n'
        '\t\t\tvayu_f42_logf("vayu_cam_05x_f43: AVGQ sym AVGQHasFlashlight -> %p\\n", (const void *)*fsp);\n'
        '\t\t}\n'
        '\t}\n'
        '\t{ /* f46_09_avgq_dlsym */\n'
        '\t\tCFStringRef *pzp = (CFStringRef *)dlsym(RTLD_DEFAULT, "AVGQAggregateDevicePhotoZoomFactor");\n'
        '\t\tCFStringRef *vzp = (CFStringRef *)dlsym(RTLD_DEFAULT, "AVGQAggregateDeviceVideoZoomFactor");\n'
        '\t\tif (pzp != NULL && *pzp != NULL) {\n'
        '\t\t\tvayu_f46_avgq_photo_z_sym = *pzp;\n'
        '\t\t\tvayu_f42_logf("vayu_cam_05x_f46: AVGQ sym AVGQAggregateDevicePhotoZoomFactor -> %p\\n", (const void *)*pzp);\n'
        '\t\t}\n'
        '\t\tif (vzp != NULL && *vzp != NULL) {\n'
        '\t\t\tvayu_f46_avgq_video_z_sym = *vzp;\n'
        '\t\t\tvayu_f42_logf("vayu_cam_05x_f46: AVGQ sym AVGQAggregateDeviceVideoZoomFactor -> %p\\n", (const void *)*vzp);\n'
        '\t\t}\n'
        '\t}\n',
    ),
    # 5. Real iOS 16.5 CAMCaptureCapabilities helpers + metaclass hook helper
    (
        "inject_app:cap_f46_helpers",
        "f46_09_cap_helpers",
        'static unsigned\nvayu_f41_install_cam_05x_hooks(Class cc)\n',
        '/* f46_09_cap_helpers: real iOS 16.5 (20F66) CAMCaptureCapabilities selectors & class-method hook */\n'
        'static IMP vayu_f46_orig_cap_shared;\n'
        'static IMP vayu_f46_orig_cap_vcfg_supported;\n'
        '\n'
        'static unsigned\n'
        'vayu_f46_hook_cls_sel_save(Class cc, const char *sel_name, char expect0, char expect1, IMP imp, IMP *orig_out)\n'
        '{\n'
        '\tMethod m = class_getClassMethod(cc, sel_registerName(sel_name));\n'
        '\tconst char *enc;\n'
        '\tif (m == NULL) {\n'
        '\t\tvayu_f42_cap_missed++;\n'
        '\t\tvayu_f42_logf("vayu_cam_05x_f46: cap MISS +%s (not found)\\n", sel_name);\n'
        '\t\treturn 0;\n'
        '\t}\n'
        '\tenc = method_getTypeEncoding(m);\n'
        '\tif (enc == NULL || (enc[0] != expect0 && enc[0] != expect1)) {\n'
        '\t\tvayu_f42_cap_skipped++;\n'
        '\t\tvayu_f42_logf("vayu_cam_05x_f46: cap SKIP +%s (enc=%s want=%c/%c)\\n",\n'
        '\t\t    sel_name, enc ? enc : "null", expect0, expect1);\n'
        '\t\treturn 0;\n'
        '\t}\n'
        '\tIMP prev = method_setImplementation(m, imp);\n'
        '\tif (orig_out != NULL && *orig_out == NULL) {\n'
        '\t\t*orig_out = prev;\n'
        '\t}\n'
        '\tvayu_f42_logf("vayu_cam_05x_f46: cap HIT  +%s (%s)\\n", sel_name, enc);\n'
        '\treturn 1;\n'
        '}\n'
        '\n'
        'static id\n'
        'vayu_f46_hook_cap_shared(id self, SEL _cmd)\n'
        '{\n'
        '\tid cap = vayu_f46_orig_cap_shared != NULL ?\n'
        '\t    ((id (*)(id, SEL))vayu_f46_orig_cap_shared)(self, _cmd) : NULL;\n'
        '\tif (cap != NULL && vayu_f46_enabled) {\n'
        '\t\tvayu_f41_patch_cap_ivars(cap);\n'
        '\t}\n'
        '\treturn cap;\n'
        '}\n'
        '\n'
        'static BOOL\n'
        'vayu_f46_imp_cam_supported_dev(id _s, SEL _c, long dev)\n'
        '{\n'
        '\t(void)_s; (void)_c;\n'
        '\treturn vayu_f46_is_camera_supported_for_device(dev) ? YES : NO;\n'
        '}\n'
        '\n'
        'static BOOL\n'
        'vayu_f46_imp_zoom_allowed_4(id _s, SEL _c, long mode, long dev, long vcfg, long stab)\n'
        '{\n'
        '\t(void)_s; (void)_c; (void)vcfg; (void)stab;\n'
        '\treturn vayu_f46_is_zoom_allowed(mode, dev) ? YES : NO;\n'
        '}\n'
        '\n'
        'static double\n'
        'vayu_f46_imp_max_zoom_3(id _s, SEL _c, long mode, long dev, long vcfg)\n'
        '{\n'
        '\t(void)_s; (void)_c; (void)vcfg;\n'
        '\treturn vayu_f46_max_zoom_for_mode_device(mode, dev);\n'
        '}\n'
        '\n'
        'static double\n'
        'vayu_f46_imp_max_zoom_4(id _s, SEL _c, long mode, long dev, long vcfg, long stab)\n'
        '{\n'
        '\t(void)_s; (void)_c; (void)vcfg; (void)stab;\n'
        '\treturn vayu_f46_max_zoom_for_mode_device(mode, dev);\n'
        '}\n'
        '\n'
        'static double\n'
        'vayu_f46_imp_max_zoom_5(id _s, SEL _c, long mode, long dev, long vcfg, long stab, BOOL resolve)\n'
        '{\n'
        '\t(void)_s; (void)_c; (void)vcfg; (void)stab; (void)resolve;\n'
        '\treturn vayu_f46_max_zoom_for_mode_device(mode, dev);\n'
        '}\n'
        '\n'
        'static double\n'
        'vayu_f46_imp_def_zoom_graph(id _s, SEL _c, id gcfg, long orient, BOOL *forced)\n'
        '{\n'
        '\t(void)_s; (void)_c; (void)orient;\n'
        '\tlong mode = VAYU_F46_UI_MODE_PHOTO, dev = VAYU_F46_UI_DEV_BACK_WIDEDUAL;\n'
        '\tif (gcfg != NULL) {\n'
        '\t\tSEL ms = sel_registerName("mode");\n'
        '\t\tSEL ds = sel_registerName("device");\n'
        '\t\tif (((BOOL (*)(id, SEL, SEL))objc_msgSend)(gcfg, sel_registerName("respondsToSelector:"), ms)) {\n'
        '\t\t\tmode = ((long (*)(id, SEL))objc_msgSend)(gcfg, ms);\n'
        '\t\t}\n'
        '\t\tif (((BOOL (*)(id, SEL, SEL))objc_msgSend)(gcfg, sel_registerName("respondsToSelector:"), ds)) {\n'
        '\t\t\tdev = ((long (*)(id, SEL))objc_msgSend)(gcfg, ds);\n'
        '\t\t}\n'
        '\t}\n'
        '\tif (forced != NULL) *forced = NO;\n'
        '\treturn vayu_f46_default_zoom_for_mode_device(mode, dev);\n'
        '}\n'
        '\n'
        'static double\n'
        'vayu_f46_imp_def_zoom_priv(id _s, SEL _c, long mode, long dev, long vcfg, long orient, long stab, long enc, BOOL *forced)\n'
        '{\n'
        '\t(void)_s; (void)_c; (void)vcfg; (void)orient; (void)stab; (void)enc;\n'
        '\tif (forced != NULL) *forced = NO;\n'
        '\treturn vayu_f46_default_zoom_for_mode_device(mode, dev);\n'
        '}\n'
        '\n'
        'static BOOL\n'
        'vayu_f46_imp_video_cfg_supported(id self, SEL _cmd, long vcfg, long mode, long dev)\n'
        '{\n'
        '\tlong qdev = (dev == VAYU_F46_UI_DEV_BACK_WIDEDUAL || dev == VAYU_F46_UI_DEV_BACK_SUPERWIDE) ?\n'
        '\t    VAYU_F46_UI_DEV_BACK_WIDE : dev;\n'
        '\tif (vayu_f46_orig_cap_vcfg_supported != NULL) {\n'
        '\t\treturn ((BOOL (*)(id, SEL, long, long, long))vayu_f46_orig_cap_vcfg_supported)(self, _cmd, vcfg, mode, qdev);\n'
        '\t}\n'
        '\treturn YES;\n'
        '}\n'
        '\n'
        'static unsigned\nvayu_f41_install_cam_05x_hooks(Class cc)\n',
    ),
    # 6. Install real iOS 16.5 CAMCaptureCapabilities selectors in vayu_f41_install_cam_05x_hooks
    (
        "inject_app:cap_f46_install",
        "f46_09_cap_install",
        '\tvayu_f42_logf("vayu_cam_05x_f42: CAMCaptureCapabilities summary hooked=%u missed=%u skipped=%u\\n",\n'
        '\t    hooked, vayu_f42_cap_missed, vayu_f42_cap_skipped);\n',
        '\tif (vayu_f46_enabled) { /* f46_09_cap_install */\n'
        '\t\thooked += vayu_f46_hook_cls_sel_save(cc, "capabilities", \'@\', \'@\',\n'
        '\t\t    (IMP)vayu_f46_hook_cap_shared, &vayu_f46_orig_cap_shared);\n'
        '\t\thooked += vayu_f41_hook_sel(cc, "isCameraSupportedForDevice:", \'B\', \'c\', (IMP)vayu_f46_imp_cam_supported_dev);\n'
        '\t\thooked += vayu_f41_hook_sel(cc, "isZoomAllowedForMode:device:videoConfiguration:videoStabilizationStrength:", \'B\', \'c\', (IMP)vayu_f46_imp_zoom_allowed_4);\n'
        '\t\thooked += vayu_f41_hook_sel(cc, "maximumZoomFactorForMode:device:videoConfiguration:", \'d\', \'d\', (IMP)vayu_f46_imp_max_zoom_3);\n'
        '\t\thooked += vayu_f41_hook_sel(cc, "maximumZoomFactorForMode:device:videoConfiguration:videoStabilizationStrength:", \'d\', \'d\', (IMP)vayu_f46_imp_max_zoom_4);\n'
        '\t\thooked += vayu_f41_hook_sel(cc, "maximumZoomFactorForMode:device:videoConfiguration:videoStabilizationStrength:shouldResolveDevice:", \'d\', \'d\', (IMP)vayu_f46_imp_max_zoom_5);\n'
        '\t\thooked += vayu_f41_hook_sel(cc, "defaultZoomFactorForGraphConfiguration:captureOrientation:overrodeWithForcedZoomValue:", \'d\', \'d\', (IMP)vayu_f46_imp_def_zoom_graph);\n'
        '\t\thooked += vayu_f41_hook_sel(cc, "_defaultZoomFactorForMode:device:videoConfiguration:captureOrientation:videoStabilizationStrength:videoEncodingBehavior:overrodeWithForcedZoomValue:", \'d\', \'d\', (IMP)vayu_f46_imp_def_zoom_priv);\n'
        '\t\thooked += vayu_f41_hook_sel_save(cc, "isSupportedVideoConfiguration:forMode:device:", \'B\', \'c\',\n'
        '\t\t    (IMP)vayu_f46_imp_video_cfg_supported, &vayu_f46_orig_cap_vcfg_supported);\n'
        '\t}\n'
        '\tvayu_f42_logf("vayu_cam_05x_f42: CAMCaptureCapabilities summary hooked=%u missed=%u skipped=%u\\n",\n'
        '\t    hooked, vayu_f42_cap_missed, vayu_f42_cap_skipped);\n',
    ),
    # 7. Real iOS 16.5 CAMZoomControlUtilities + CAMZoomControl 3-point DualWide hooks + F46 sensor mapping
    (
        "inject_app:zoom_ctrl_f46",
        "f46_09_zoom_ctrl_hooks",
        'static void\nvayu_f42_hook_vf_sel_btn(id self, SEL _cmd, id zc, unsigned long idx, double disp_z)\n'
        '{\n'
        '\tfloat dig = 1.0f;\n'
        '\tuint32_t sensor = vayu_f42_sensor_for_display_zoom(disp_z, &dig);\n'
        '\tvayu_f42_logf("vayu_cam_05x_f42: zoomControl didChangeSelectedButtonIndex=%lu disp=%.2f -> sensor %u (dig=%.2f)\\n",\n'
        '\t    idx, disp_z, sensor, (double)dig);\n'
        '\tvayu_f42_write_lens_ipc(sensor, dig);\n'
        '\tif (vayu_f42_orig_vf_sel_btn != NULL) {\n'
        '\t\t((void (*)(id, SEL, id, unsigned long, double))vayu_f42_orig_vf_sel_btn)(self, _cmd, zc, idx, disp_z);\n'
        '\t}\n'
        '}\n'
        '\n'
        'static void\nvayu_f42_hook_vf_chg_zoom(id self, SEL _cmd, id zc, double zoom_f, long itype)\n'
        '{\n'
        '\tstatic uint32_t last_sensor = 0;\n'
        '\tdouble disp_z = zoom_f * VAYU_F42_DISPLAY_MULTIPLIER;\n'
        '\tif (zc != NULL && ((BOOL (*)(id, SEL, SEL))objc_msgSend)(zc, sel_registerName("respondsToSelector:"),\n'
        '\t    sel_registerName("displayZoomFactor"))) {\n'
        '\t\tdouble dz = ((double (*)(id, SEL))objc_msgSend)(zc, sel_registerName("displayZoomFactor"));\n'
        '\t\tif (isfinite(dz) && dz > 0.1) disp_z = dz;\n'
        '\t}\n'
        '\tfloat dig = 1.0f;\n'
        '\tuint32_t sensor = vayu_f42_sensor_for_display_zoom(disp_z, &dig);\n'
        '\tif (sensor != last_sensor) {\n'
        '\t\tlast_sensor = sensor;\n'
        '\t\tvayu_f42_logf("vayu_cam_05x_f42: zoomControl didChangeZoomFactor=%.2f (disp=%.2f itype=%ld) -> sensor %u (dig=%.2f)\\n",\n'
        '\t\t    zoom_f, disp_z, itype, sensor, (double)dig);\n'
        '\t}\n'
        '\tvayu_f42_write_lens_ipc(sensor, dig);\n'
        '\tif (vayu_f42_orig_vf_chg_zoom != NULL) {\n'
        '\t\t((void (*)(id, SEL, id, double, long))vayu_f42_orig_vf_chg_zoom)(self, _cmd, zc, zoom_f, itype);\n'
        '\t}\n'
        '}\n',
        '/* f46_09_zoom_ctrl_hooks: real iOS 16.5 (20F66) 3-point DualWide CAMZoomControlUtilities & CAMZoomControl hooks */\n'
        'static IMP vayu_f46_orig_zcu_should_cont;\n'
        'static IMP vayu_f46_orig_zc_cfg_cont;\n'
        'static IMP vayu_f46_orig_zc_cfg_internal;\n'
        'static IMP vayu_f46_orig_zc_cfg_toggle2;\n'
        '\n'
        'static id\n'
        'vayu_f46_make_nsnum_array(const double *vals, unsigned count)\n'
        '{\n'
        '\tClass nsnum = objc_getClass("NSNumber");\n'
        '\tClass nsarr = objc_getClass("NSArray");\n'
        '\tif (nsnum == Nil || nsarr == Nil || vals == NULL || count == 0u || count > 4u) return NULL;\n'
        '\tid objs[4];\n'
        '\tSEL nsel = sel_registerName("numberWithDouble:");\n'
        '\tfor (unsigned i = 0; i < count; i++) {\n'
        '\t\tobjs[i] = ((id (*)(id, SEL, double))objc_msgSend)((id)nsnum, nsel, vals[i]);\n'
        '\t\tif (objs[i] == NULL) return NULL;\n'
        '\t}\n'
        '\treturn ((id (*)(id, SEL, const id *, unsigned long))objc_msgSend)(\n'
        '\t    (id)nsarr, sel_registerName("arrayWithObjects:count:"), objs, (unsigned long)count);\n'
        '}\n'
        '\n'
        'static id\n'
        'vayu_f46_make_zoom_points(const struct vayu_f46_platter_plan *plan, id *zf_out, id *dzf_out)\n'
        '{\n'
        '\tif (plan == NULL || plan->point_count != 3u) return NULL;\n'
        '\tid zf = vayu_f46_make_nsnum_array(plan->zoom_factors, 3u);\n'
        '\tid dzf = vayu_f46_make_nsnum_array(plan->display_factors, 3u);\n'
        '\tif (zf_out != NULL) *zf_out = zf;\n'
        '\tif (dzf_out != NULL) *dzf_out = dzf;\n'
        '\tClass zpc = objc_getClass("CAMZoomPoint");\n'
        '\tif (zpc == Nil || zf == NULL || dzf == NULL) return NULL;\n'
        '\tSEL psel = sel_registerName("zoomPointsWithFactors:displayZoomFactors:");\n'
        '\tif (!((BOOL (*)(id, SEL, SEL))objc_msgSend)((id)zpc, sel_registerName("respondsToSelector:"), psel)) {\n'
        '\t\treturn NULL;\n'
        '\t}\n'
        '\treturn ((id (*)(id, SEL, id, id))objc_msgSend)((id)zpc, psel, zf, dzf);\n'
        '}\n'
        '\n'
        'static BOOL\n'
        'vayu_f46_hook_zcu_should_cont(id self, SEL _cmd, long mode, long device, long vcfg, long stab,\n'
        '    id *zoom_factors_out, id *display_zoom_factors_out)\n'
        '{\n'
        '\tstatic unsigned logged;\n'
        '\tstruct vayu_f46_platter_plan plan;\n'
        '\tif (vayu_f46_enabled && vayu_f46_build_platter_plan(mode, device, &plan)) {\n'
        '\t\tid zf = vayu_f46_make_nsnum_array(plan.zoom_factors, plan.point_count);\n'
        '\t\tid dzf = vayu_f46_make_nsnum_array(plan.display_factors, plan.point_count);\n'
        '\t\tif (zf != NULL && dzf != NULL) {\n'
        '\t\t\tif (zoom_factors_out != NULL) *zoom_factors_out = zf;\n'
        '\t\t\tif (display_zoom_factors_out != NULL) *display_zoom_factors_out = dzf;\n'
        '\t\t\tif (logged < 8u) {\n'
        '\t\t\t\tlogged++;\n'
        '\t\t\t\tvayu_f42_logf("vayu_cam_05x_f46: shouldApplyContinuousZoom(mode=%ld dev=%ld) -> YES 3pt [%.1f,%.1f,%.1f]/[%.1f,%.1f,%.1f]\\n",\n'
        '\t\t\t\t    mode, device, plan.zoom_factors[0], plan.zoom_factors[1], plan.zoom_factors[2],\n'
        '\t\t\t\t    plan.display_factors[0], plan.display_factors[1], plan.display_factors[2]);\n'
        '\t\t\t}\n'
        '\t\t\treturn YES;\n'
        '\t\t}\n'
        '\t}\n'
        '\tif (vayu_f46_orig_zcu_should_cont != NULL) {\n'
        '\t\treturn ((BOOL (*)(id, SEL, long, long, long, long, id *, id *))vayu_f46_orig_zcu_should_cont)(\n'
        '\t\t    self, _cmd, mode, device, vcfg, stab, zoom_factors_out, display_zoom_factors_out);\n'
        '\t}\n'
        '\treturn NO;\n'
        '}\n'
        '\n'
        'static void\n'
        'vayu_f46_inspect_zoom_points(id zpts, unsigned *cnt_out, double *d0_out, double *d1_out, double *zmax_out)\n'
        '{\n'
        '\tunsigned cnt = 0u;\n'
        '\tdouble d0 = 1.0, d1 = 1.0, zmax = 10.0;\n'
        '\tif (zpts != NULL) {\n'
        '\t\tunsigned long n = ((unsigned long (*)(id, SEL))objc_msgSend)(zpts, sel_registerName("count"));\n'
        '\t\tcnt = (n > 16UL) ? 16u : (unsigned)n;\n'
        '\t\tSEL dsel = sel_registerName("displayZoomFactor");\n'
        '\t\tSEL zsel = sel_registerName("zoomFactor");\n'
        '\t\tSEL rsel = sel_registerName("respondsToSelector:");\n'
        '\t\tif (cnt > 0u) {\n'
        '\t\t\tid p0 = ((id (*)(id, SEL, unsigned long))objc_msgSend)(zpts, sel_registerName("objectAtIndex:"), 0UL);\n'
        '\t\t\tif (p0 != NULL && ((BOOL (*)(id, SEL, SEL))objc_msgSend)(p0, rsel, dsel)) {\n'
        '\t\t\t\td0 = ((double (*)(id, SEL))objc_msgSend)(p0, dsel);\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\tif (cnt > 1u) {\n'
        '\t\t\tid p1 = ((id (*)(id, SEL, unsigned long))objc_msgSend)(zpts, sel_registerName("objectAtIndex:"), 1UL);\n'
        '\t\t\tif (p1 != NULL && ((BOOL (*)(id, SEL, SEL))objc_msgSend)(p1, rsel, dsel)) {\n'
        '\t\t\t\td1 = ((double (*)(id, SEL))objc_msgSend)(p1, dsel);\n'
        '\t\t\t}\n'
        '\t\t\tid pl = ((id (*)(id, SEL, unsigned long))objc_msgSend)(zpts, sel_registerName("objectAtIndex:"), (unsigned long)(cnt - 1u));\n'
        '\t\t\tif (pl != NULL && ((BOOL (*)(id, SEL, SEL))objc_msgSend)(pl, rsel, zsel)) {\n'
        '\t\t\t\tzmax = ((double (*)(id, SEL))objc_msgSend)(pl, zsel);\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n'
        '\t*cnt_out = cnt; *d0_out = d0; *d1_out = d1; *zmax_out = zmax;\n'
        '}\n'
        '\n'
        'static BOOL\n'
        'vayu_f46_hook_zc_cfg_cont(id self, SEL _cmd, double zoom_f, id zoom_pts, BOOL anim)\n'
        '{\n'
        '\tstatic unsigned logged;\n'
        '\tbool is_front = vayu_f42_zoom_ctrl_is_front(self);\n'
        '\tunsigned cnt = 0u;\n'
        '\tdouble d0 = 1.0, d1 = 1.0, zmax = 10.0;\n'
        '\tvayu_f46_inspect_zoom_points(zoom_pts, &cnt, &d0, &d1, &zmax);\n'
        '\tstruct vayu_f46_platter_plan plan;\n'
        '\tdouble fixed_z = zoom_f;\n'
        '\tif (vayu_f46_enabled && vayu_f46_should_promote_zoom_points(is_front, cnt, d0, d1, zmax, zoom_f, &plan, &fixed_z)) {\n'
        '\t\tid new_pts = vayu_f46_make_zoom_points(&plan, NULL, NULL);\n'
        '\t\tif (new_pts != NULL) {\n'
        '\t\t\tif (logged < 8u) {\n'
        '\t\t\t\tlogged++;\n'
        '\t\t\t\tvayu_f42_logf("vayu_cam_05x_f46: configureForContinuousZoom promoted cnt=%u d0=%.2f d1=%.2f z=%.2f -> 3pt [0.5|1x] z=%.2f\\n",\n'
        '\t\t\t\t    cnt, d0, d1, zoom_f, fixed_z);\n'
        '\t\t\t}\n'
        '\t\t\tzoom_pts = new_pts;\n'
        '\t\t\tzoom_f = fixed_z;\n'
        '\t\t}\n'
        '\t}\n'
        '\tif (vayu_f46_orig_zc_cfg_cont != NULL) {\n'
        '\t\treturn ((BOOL (*)(id, SEL, double, id, BOOL))vayu_f46_orig_zc_cfg_cont)(self, _cmd, zoom_f, zoom_pts, anim);\n'
        '\t}\n'
        '\treturn NO;\n'
        '}\n'
        '\n'
        'static void\n'
        'vayu_f46_hook_zc_cfg_internal(id self, SEL _cmd, long mode, double zoom_f, id zoom_pts,\n'
        '    id zoom_factors, id display_zoom_factors, long content_type, BOOL compact_platter, BOOL anim)\n'
        '{\n'
        '\tstatic unsigned logged;\n'
        '\tbool is_front = vayu_f42_zoom_ctrl_is_front(self);\n'
        '\tunsigned cnt = 0u;\n'
        '\tdouble d0 = 1.0, d1 = 1.0, zmax = 10.0;\n'
        '\tif (display_zoom_factors != NULL) {\n'
        '\t\tunsigned long n = ((unsigned long (*)(id, SEL))objc_msgSend)(display_zoom_factors, sel_registerName("count"));\n'
        '\t\tcnt = (n > 16UL) ? 16u : (unsigned)n;\n'
        '\t\tif (cnt > 0u) {\n'
        '\t\t\tid o0 = ((id (*)(id, SEL, unsigned long))objc_msgSend)(display_zoom_factors, sel_registerName("objectAtIndex:"), 0UL);\n'
        '\t\t\tif (o0 != NULL) d0 = ((double (*)(id, SEL))objc_msgSend)(o0, sel_registerName("doubleValue"));\n'
        '\t\t}\n'
        '\t\tif (cnt > 1u) {\n'
        '\t\t\tid o1 = ((id (*)(id, SEL, unsigned long))objc_msgSend)(display_zoom_factors, sel_registerName("objectAtIndex:"), 1UL);\n'
        '\t\t\tif (o1 != NULL) d1 = ((double (*)(id, SEL))objc_msgSend)(o1, sel_registerName("doubleValue"));\n'
        '\t\t}\n'
        '\t}\n'
        '\tif (zoom_factors != NULL) {\n'
        '\t\tunsigned long zn = ((unsigned long (*)(id, SEL))objc_msgSend)(zoom_factors, sel_registerName("count"));\n'
        '\t\tif (zn > 0UL) {\n'
        '\t\t\tid ol = ((id (*)(id, SEL, unsigned long))objc_msgSend)(zoom_factors, sel_registerName("objectAtIndex:"), zn - 1UL);\n'
        '\t\t\tif (ol != NULL) zmax = ((double (*)(id, SEL))objc_msgSend)(ol, sel_registerName("doubleValue"));\n'
        '\t\t}\n'
        '\t}\n'
        '\tstruct vayu_f46_platter_plan plan;\n'
        '\tdouble fixed_z = zoom_f;\n'
        '\tif (vayu_f46_enabled && (mode != VAYU_F46_ZC_MODE_CONTINUOUS ||\n'
        '\t    vayu_f46_should_promote_zoom_points(is_front, cnt, d0, d1, zmax, zoom_f, &plan, &fixed_z))) {\n'
        '\t\tif (!is_front && vayu_f46_should_promote_zoom_points(false, cnt, d0, d1, zmax, zoom_f, &plan, &fixed_z)) {\n'
        '\t\t\tid new_zf = NULL, new_dzf = NULL;\n'
        '\t\t\tid new_pts = vayu_f46_make_zoom_points(&plan, &new_zf, &new_dzf);\n'
        '\t\t\tif (new_pts != NULL && new_zf != NULL && new_dzf != NULL) {\n'
        '\t\t\t\tif (logged < 8u) {\n'
        '\t\t\t\t\tlogged++;\n'
        '\t\t\t\t\tvayu_f42_logf("vayu_cam_05x_f46: _configureForControlMode(%ld->0) cnt=%u d0=%.2f d1=%.2f z=%.2f->%.2f [0.5|1x]\\n",\n'
        '\t\t\t\t\t    mode, cnt, d0, d1, zoom_f, fixed_z);\n'
        '\t\t\t\t}\n'
        '\t\t\t\tmode = VAYU_F46_ZC_MODE_CONTINUOUS;\n'
        '\t\t\t\tzoom_f = fixed_z;\n'
        '\t\t\t\tzoom_pts = new_pts;\n'
        '\t\t\t\tzoom_factors = new_zf;\n'
        '\t\t\t\tdisplay_zoom_factors = new_dzf;\n'
        '\t\t\t}\n'
        '\t\t} else if (!is_front && mode != VAYU_F46_ZC_MODE_CONTINUOUS && cnt == 3u) {\n'
        '\t\t\tmode = VAYU_F46_ZC_MODE_CONTINUOUS;\n'
        '\t\t}\n'
        '\t}\n'
        '\tif (vayu_f46_orig_zc_cfg_internal != NULL) {\n'
        '\t\t((void (*)(id, SEL, long, double, id, id, id, long, BOOL, BOOL))vayu_f46_orig_zc_cfg_internal)(\n'
        '\t\t    self, _cmd, mode, zoom_f, zoom_pts, zoom_factors, display_zoom_factors, content_type, compact_platter, anim);\n'
        '\t}\n'
        '}\n'
        '\n'
        'static void\n'
        'vayu_f46_hook_zc_cfg_toggle2(id self, SEL _cmd, double zoom_f, double disp_f)\n'
        '{\n'
        '\tbool is_front = vayu_f42_zoom_ctrl_is_front(self);\n'
        '\tif (vayu_f46_enabled && !is_front && vayu_f46_orig_zc_cfg_cont != NULL) {\n'
        '\t\tstruct vayu_f46_platter_plan plan;\n'
        '\t\tif (vayu_f46_build_platter_plan(VAYU_F46_UI_MODE_PHOTO, VAYU_F46_UI_DEV_BACK_WIDEDUAL, &plan)) {\n'
        '\t\t\tid new_pts = vayu_f46_make_zoom_points(&plan, NULL, NULL);\n'
        '\t\t\tif (new_pts != NULL) {\n'
        '\t\t\t\tvayu_f42_logf("vayu_cam_05x_f46: configureForToggleOnly(%.2f/%.2f) promoted -> 3pt DualWide [0.5|1x]\\n", zoom_f, disp_f);\n'
        '\t\t\t\t(void)((BOOL (*)(id, SEL, double, id, BOOL))vayu_f46_orig_zc_cfg_cont)(\n'
        '\t\t\t\t    self, sel_registerName("configureForContinuousZoomWithZoomFactor:zoomPoints:animated:"),\n'
        '\t\t\t\t    plan.initial_zoom, new_pts, NO);\n'
        '\t\t\t\treturn;\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t}\n'
        '\tif (vayu_f46_orig_zc_cfg_toggle2 != NULL) {\n'
        '\t\t((void (*)(id, SEL, double, double))vayu_f46_orig_zc_cfg_toggle2)(self, _cmd, zoom_f, disp_f);\n'
        '\t}\n'
        '}\n'
        '\n'
        'static void\n'
        'vayu_f42_hook_vf_sel_btn(id self, SEL _cmd, id zc, unsigned long idx, double disp_z)\n'
        '{\n'
        '\tstruct vayu_f46_sensor_switch sw = vayu_f46_map_display_zoom(disp_z, VAYU_F46_MAX_ZOOM_PHOTO);\n'
        '\tvayu_f42_logf("vayu_cam_05x_f46: zoomControl didChangeSelectedButtonIndex=%lu disp=%.2f -> sensor %u (role=%u dig=%.2f)\\n",\n'
        '\t    idx, disp_z, sw.hw_sensor_id, sw.role_index, (double)sw.digital_zoom);\n'
        '\tvayu_f42_write_lens_ipc(sw.hw_sensor_id, sw.digital_zoom);\n'
        '\tif (vayu_f42_orig_vf_sel_btn != NULL) {\n'
        '\t\t((void (*)(id, SEL, id, unsigned long, double))vayu_f42_orig_vf_sel_btn)(self, _cmd, zc, idx, disp_z);\n'
        '\t}\n'
        '}\n'
        '\n'
        'static void\n'
        'vayu_f42_hook_vf_chg_zoom(id self, SEL _cmd, id zc, double zoom_f, long itype)\n'
        '{\n'
        '\tstatic uint32_t last_sensor = 0;\n'
        '\tstruct vayu_f46_sensor_switch sw;\n'
        '\tif (zc != NULL && ((BOOL (*)(id, SEL, SEL))objc_msgSend)(zc, sel_registerName("respondsToSelector:"),\n'
        '\t    sel_registerName("displayZoomFactor"))) {\n'
        '\t\tdouble dz = ((double (*)(id, SEL))objc_msgSend)(zc, sel_registerName("displayZoomFactor"));\n'
        '\t\tsw = (isfinite(dz) && dz > 0.1) ? vayu_f46_map_display_zoom(dz, VAYU_F46_MAX_ZOOM_PHOTO) :\n'
        '\t\t    vayu_f46_map_logical_zoom(zoom_f, VAYU_F46_MAX_ZOOM_PHOTO);\n'
        '\t} else {\n'
        '\t\tsw = vayu_f46_map_logical_zoom(zoom_f, VAYU_F46_MAX_ZOOM_PHOTO);\n'
        '\t}\n'
        '\tif (sw.hw_sensor_id != last_sensor) {\n'
        '\t\tlast_sensor = sw.hw_sensor_id;\n'
        '\t\tvayu_f42_logf("vayu_cam_05x_f46: zoomControl didChangeZoomFactor=%.2f (disp=%.2f itype=%ld) -> sensor %u (role=%u dig=%.2f)\\n",\n'
        '\t\t    zoom_f, sw.display_zoom, itype, sw.hw_sensor_id, sw.role_index, (double)sw.digital_zoom);\n'
        '\t}\n'
        '\tvayu_f42_write_lens_ipc(sw.hw_sensor_id, sw.digital_zoom);\n'
        '\tif (vayu_f42_orig_vf_chg_zoom != NULL) {\n'
        '\t\t((void (*)(id, SEL, id, double, long))vayu_f42_orig_vf_chg_zoom)(self, _cmd, zc, zoom_f, itype);\n'
        '\t}\n'
        '}\n',
    ),
    # 8. Install real iOS 16.5 CAMZoomControlUtilities & CAMZoomControl hooks inside vayu_f42_install_zoom_ctrl_hooks
    (
        "inject_app:zoom_ctrl_install",
        "f46_09_zoom_ctrl_install",
        '\tif (zc != Nil) {\n'
        '\t\thooked += vayu_f41_hook_sel_save(zc,\n'
        '\t\t    "configureForDualDeviceWithZoomFactor:minimumZoomFactor:displayMinimumZoomFactor:"\n'
        '\t\t    "maximumZoomFactor:displayMaximumZoomFactor:dualCameraSwitchOverZoomFactor:displayDualCameraSwitchOverZoomFactor:",\n'
        '\t\t    \'v\', \'v\', (IMP)vayu_f42_hook_zc_cfg_dual, &vayu_f42_orig_zc_cfg_dual);\n'
        '\t\thooked += vayu_f41_hook_sel_save(zc,\n'
        '\t\t    "configureForToggleOnlyWithZoomFactor:displayZoomFactor:minimumZoomFactor:"\n'
        '\t\t    "displayMinimumZoomFactor:maximumZoomFactor:displayMaximumZoomFactor:",\n'
        '\t\t    \'v\', \'v\', (IMP)vayu_f42_hook_zc_cfg_toggle, &vayu_f42_orig_zc_cfg_toggle);\n'
        '\t\thooked += vayu_f41_hook_sel_save(zc,\n'
        '\t\t    "_setZoomFactors:displayZoomFactors:zoomFactor:animated:",\n'
        '\t\t    \'v\', \'v\', (IMP)vayu_f42_hook_zc_set_factors, &vayu_f42_orig_zc_set_factors);\n',
        '\tClass zcu = objc_getClass("CAMZoomControlUtilities"); /* f46_09_zoom_ctrl_install */\n'
        '\tif (zcu != Nil && vayu_f46_enabled) {\n'
        '\t\thooked += vayu_f46_hook_cls_sel_save(zcu,\n'
        '\t\t    "shouldApplyContinuousZoomForMode:device:videoConfiguration:videoStabilizationStrength:zoomFactors:displayZoomFactors:",\n'
        '\t\t    \'B\', \'c\', (IMP)vayu_f46_hook_zcu_should_cont, &vayu_f46_orig_zcu_should_cont);\n'
        '\t}\n'
        '\tif (zc != Nil) {\n'
        '\t\tif (vayu_f46_enabled) {\n'
        '\t\t\thooked += vayu_f41_hook_sel_save(zc,\n'
        '\t\t\t    "configureForContinuousZoomWithZoomFactor:zoomPoints:animated:",\n'
        '\t\t\t    \'B\', \'c\', (IMP)vayu_f46_hook_zc_cfg_cont, &vayu_f46_orig_zc_cfg_cont);\n'
        '\t\t\thooked += vayu_f41_hook_sel_save(zc,\n'
        '\t\t\t    "_configureForControlMode:zoomFactor:zoomPoints:zoomFactors:displayZoomFactors:zoomButtonContentType:compactPlatterLayout:animated:",\n'
        '\t\t\t    \'v\', \'v\', (IMP)vayu_f46_hook_zc_cfg_internal, &vayu_f46_orig_zc_cfg_internal);\n'
        '\t\t\thooked += vayu_f41_hook_sel_save(zc,\n'
        '\t\t\t    "configureForToggleOnlyWithZoomFactor:displayZoomFactor:",\n'
        '\t\t\t    \'v\', \'v\', (IMP)vayu_f46_hook_zc_cfg_toggle2, &vayu_f46_orig_zc_cfg_toggle2);\n'
        '\t\t}\n'
        '\t\thooked += vayu_f41_hook_sel_save(zc,\n'
        '\t\t    "configureForDualDeviceWithZoomFactor:minimumZoomFactor:displayMinimumZoomFactor:"\n'
        '\t\t    "maximumZoomFactor:displayMaximumZoomFactor:dualCameraSwitchOverZoomFactor:displayDualCameraSwitchOverZoomFactor:",\n'
        '\t\t    \'v\', \'v\', (IMP)vayu_f42_hook_zc_cfg_dual, &vayu_f42_orig_zc_cfg_dual);\n'
        '\t\thooked += vayu_f41_hook_sel_save(zc,\n'
        '\t\t    "configureForToggleOnlyWithZoomFactor:displayZoomFactor:minimumZoomFactor:"\n'
        '\t\t    "displayMinimumZoomFactor:maximumZoomFactor:displayMaximumZoomFactor:",\n'
        '\t\t    \'v\', \'v\', (IMP)vayu_f42_hook_zc_cfg_toggle, &vayu_f42_orig_zc_cfg_toggle);\n'
        '\t\thooked += vayu_f41_hook_sel_save(zc,\n'
        '\t\t    "_setZoomFactors:displayZoomFactors:zoomFactor:animated:",\n'
        '\t\t    \'v\', \'v\', (IMP)vayu_f42_hook_zc_set_factors, &vayu_f42_orig_zc_set_factors);\n',
    ),
    # 9. Seatbelt EPERM-safe boot-arg resolution in hakios_app_init for Camera.app
    (
        "inject_app:camera_init_eperm",
        "f46_09_camera_init_eperm",
        '\tif (strcmp(name, "Camera") == 0) {\n'
        '\t\tchar ba[4096];\n'
        '\t\tsize_t bsz = sizeof(ba) - 1;\n'
        '\t\tstruct vayu_cam_05x_f41_cfg f41c;\n'
        '\t\tmemset(ba, 0, sizeof(ba));\n'
        '\t\tmemset(&f41c, 0, sizeof(f41c));\n'
        '\t\tif (sysctlbyname("kern.bootargs", ba, &bsz, NULL, 0) == 0) {\n'
        '\t\t\tvayu_cam_05x_f41_cfg_parse(ba, &f41c);\n'
        '\t\t}\n'
        '\t\tstruct vayu_cam_05x_f42_cfg f42c; /* f42_02_cam_init_hook */\n'
        '\t\tvayu_cam_05x_f42_cfg_parse(ba, &f42c);\n'
        '\t\tstruct vayu_cam_f43_cfg f43c; /* f43_01_cam_init_gate */\n'
        '\t\tvayu_cam_f43_cfg_parse(ba, &f43c);\n'
        '\t\tvayu_f43_f42_enabled = f42c.umbrella_f42;\n'
        '\t\tvayu_f43_zoomctl_gate = (f43c.zoom_ctrl_hook || f42c.umbrella_f42);\n'
        '\t\tvayu_f43_avgq_05x_enabled = f42c.avgq_hook && vayu_f43_should_install_05x_hooks(f41c.ui_platter_hook, f42c.umbrella_f42, f41c.cam_05x);\n'
        '\t\tvayu_f43_cam_flash_enabled = f43c.cam_flash;\n',
        '\tif (strcmp(name, "Camera") == 0) { /* f46_09_camera_init_eperm */\n'
        '\t\tchar ba[8192];\n'
        '\t\tsize_t bsz = sizeof(ba) - 1;\n'
        '\t\tstruct vayu_cam_05x_f41_cfg f41c;\n'
        '\t\tstruct vayu_cam_05x_f42_cfg f42c;\n'
        '\t\tstruct vayu_cam_f43_cfg f43c;\n'
        '\t\tstruct vayu_cam_05x_f46_cfg f46c;\n'
        '\t\tmemset(ba, 0, sizeof(ba));\n'
        '\t\tmemset(&f41c, 0, sizeof(f41c));\n'
        '\t\tmemset(&f42c, 0, sizeof(f42c));\n'
        '\t\tmemset(&f43c, 0, sizeof(f43c));\n'
        '\t\tmemset(&f46c, 0, sizeof(f46c));\n'
        '\t\terrno = 0;\n'
        '\t\tint sysctl_rc = sysctlbyname("kern.bootargs", ba, &bsz, NULL, 0);\n'
        '\t\tint sysctl_err = errno;\n'
        '\t\tuint8_t *pbuf = NULL;\n'
        '\t\tsize_t plen = 0u;\n'
        '\t\tbool sysctl_eperm = (sysctl_rc != 0 || ba[0] == \'\\0\');\n'
        '\t\tif (!sysctl_eperm) {\n'
        '\t\t\tba[bsz < sizeof(ba) ? bsz : sizeof(ba) - 1] = \'\\0\';\n'
        '\t\t\tvayu_cam_05x_f41_cfg_parse(ba, &f41c);\n'
        '\t\t\tvayu_cam_05x_f42_cfg_parse(ba, &f42c);\n'
        '\t\t\tvayu_cam_f43_cfg_parse(ba, &f43c);\n'
        '\t\t} else {\n'
        '\t\t\tint pfd = open(VAYU_F46_CMCAPTURE_D22_PLIST, O_RDONLY);\n'
        '\t\t\tif (pfd >= 0) {\n'
        '\t\t\t\tpbuf = (uint8_t *)malloc(131072u);\n'
        '\t\t\t\tif (pbuf != NULL) {\n'
        '\t\t\t\t\tssize_t nr;\n'
        '\t\t\t\t\twhile (plen < 131072u && (nr = read(pfd, pbuf + plen, 131072u - plen)) > 0) {\n'
        '\t\t\t\t\t\tplen += (size_t)nr;\n'
        '\t\t\t\t\t}\n'
        '\t\t\t\t}\n'
        '\t\t\t\tclose(pfd);\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\tvayu_cam_05x_f46_cfg_resolve(sysctl_eperm ? NULL : ba, sysctl_eperm, pbuf, plen, &f46c);\n'
        '\t\tif (pbuf != NULL) free(pbuf);\n'
        '\t\tif (f46c.from_eperm_plist) {\n'
        '\t\t\tf41c.cam_05x = true;\n'
        '\t\t\tf41c.ui_platter_hook = true;\n'
        '\t\t\tf42c.umbrella_f42 = true;\n'
        '\t\t\tf42c.avgq_hook = true;\n'
        '\t\t\tf42c.avdev_hook = true;\n'
        '\t\t\tf42c.zoom_ctrl_hook = true;\n'
        '\t\t\tf43c.zoom_ctrl_hook = true;\n'
        '\t\t\tf43c.cam_flash = (access("/dev/hakios-torch", F_OK) == 0);\n'
        '\t\t}\n'
        '\t\tvayu_f46_enabled = f46c.enabled;\n'
        '\t\tvayu_f43_f42_enabled = f42c.umbrella_f42 || f46c.enabled;\n'
        '\t\tvayu_f43_zoomctl_gate = (f43c.zoom_ctrl_hook || f42c.umbrella_f42 || f46c.enabled);\n'
        '\t\tvayu_f43_avgq_05x_enabled = (f42c.avgq_hook || f46c.enabled) && vayu_f43_should_install_05x_hooks(f41c.ui_platter_hook, f42c.umbrella_f42 || f46c.enabled, f41c.cam_05x);\n'
        '\t\tvayu_f43_cam_flash_enabled = f43c.cam_flash;\n'
        '\t\tvayu_f42_logf("vayu_cam_05x_f46: Camera init enabled=%d eperm_plist=%d sysctl_rc=%d errno=%d plist_len=%zu\\n",\n'
        '\t\t    f46c.enabled ? 1 : 0, f46c.from_eperm_plist ? 1 : 0, sysctl_rc, sysctl_err, plen);\n',
    ),
]


# ---- Patch definitions for camera_device.c -------------------------------------------------

CAMERA_DEVICE_HUNKS = [
    # 1. Header include
    (
        "camera_device:header",
        "f46_09_camdev_hdr",
        '#include "cam_flash_f43_logic.h" /* f43_01_camdev_hdr */\n',
        '#include "cam_flash_f43_logic.h" /* f43_01_camdev_hdr */\n'
        '#include "vayu_cam_05x_f46_logic.h" /* f46_09_camdev_hdr */\n',
    ),
    # 2. Unify ZoomFactor -> physical sensor threshold (< 1.95 -> OV8856 (3), >= 1.95 -> IMX582 (1))
    (
        "camera_device:zoom_switch_195",
        "f46_09_zoom_switch_195",
        '\tif (boot_arg("vayu_cam_05x=1") && vayu_dualwide_session && vayu_05x_f40_harden_on() &&\n'
        '\t    key_is(key, "ZoomFactor") && value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {\n',
        '\tif (boot_arg("vayu_cam_05x=1") && vayu_dualwide_session &&\n'
        '\t    (boot_arg("vayu_cam_05x_f46=1") || boot_arg("vayu_cam_05x_f42=1")) &&\n'
        '\t    !boot_arg("vayu_cam_05x_f46=0") &&\n'
        '\t    key_is(key, "ZoomFactor") && value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) { /* f46_09_zoom_switch_195 */\n'
        '\t\tCFNumberGetValue((CFNumberRef)value, kCFNumberFloatType, &z);\n'
        '\t\tstruct vayu_f46_sensor_switch sw = vayu_f46_map_logical_zoom((double)z, VAYU_F46_MAX_ZOOM_PHOTO);\n'
        '\t\tbool rear_run = false;\n'
        '\t\tint prev_sensor;\n'
        '\t\tCMBaseObjectRef target_obj = NULL, old_obj = NULL;\n'
        '\t\tpthread_mutex_lock(&switch_lock);\n'
        '\t\trear_run = vayu_rear_running_locked();\n'
        '\t\tprev_sensor = vayu_desired_sensor;\n'
        '\t\tvayu_desired_sensor = (int)sw.hw_sensor_id;\n'
        '\t\tvayu_05x_f40.dualwide_session = vayu_dualwide_session;\n'
        '\t\tvayu_05x_f40.desired_sensor = (int)sw.hw_sensor_id;\n'
        '\t\tvayu_f41_dw.dualwide_session = vayu_dualwide_session;\n'
        '\t\tvayu_f41_dw.active_sensor = (int)sw.hw_sensor_id;\n'
        '\t\ttarget_obj = vayu_find_stream_locked((int)sw.hw_sensor_id);\n'
        '\t\told_obj = vayu_find_stream_locked(sw.hw_sensor_id == VAYU_F46_HW_IMX582 ? (int)VAYU_F46_HW_OV8856 : (int)VAYU_F46_HW_IMX582);\n'
        '\t\tpthread_mutex_unlock(&switch_lock);\n'
        '\t\tif (prev_sensor != (int)sw.hw_sensor_id) {\n'
        '\t\t\tsay("vayu_cam_05x_f46: DualWide ZoomFactor %.3f (disp %.2fx) -> sensor %u (role=%u dig=%.2fx rear=%d)",\n'
        '\t\t\t    z, sw.display_zoom, sw.hw_sensor_id, sw.role_index, (double)sw.digital_zoom, rear_run ? 1 : 0);\n'
        '\t\t\tvayu_select_sensor((int)sw.hw_sensor_id, rear_run);\n'
        '\t\t\tif (old_obj != NULL && old_obj != target_obj) {\n'
        '\t\t\t\t(void)vayu_apply_zoom_to_stream(old_obj, 1.0f);\n'
        '\t\t\t}\n'
        '\t\t}\n'
        '\t\treturn vayu_apply_zoom_to_stream(target_obj != NULL ? target_obj : o, sw.digital_zoom);\n'
        '\t}\n'
        '\tif (boot_arg("vayu_cam_05x=1") && vayu_dualwide_session && vayu_05x_f40_harden_on() &&\n'
        '\t    key_is(key, "ZoomFactor") && value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {\n',
    ),
    # 3. Fallback legacy ZoomFactor threshold 1.5 -> 1.95
    (
        "camera_device:legacy_threshold_195",
        "f46_09_legacy_thresh",
        '\t\t\tint target = z < 1.5f ? 3 : 1;\n',
        '\t\t\tint target = (int)vayu_f46_map_logical_zoom((double)z, VAYU_F46_MAX_ZOOM_PHOTO).hw_sensor_id; /* f46_09_legacy_thresh */\n',
    ),
    # 4. Launch DualWide session always on 1x Wide (IMX582, sensor 1), never stuck on 0.5x
    (
        "camera_device:reqstreams_launch_1x",
        "f46_09_launch_1x",
        '\t\tif (boot_arg("vayu_cam_05x=1")) {\n'
        '\t\t\tvayu_dualwide_session = (has_s1 && has_s3);\n'
        '\t\t\tif (vayu_dualwide_session) {\n'
        '\t\t\t\tif (vayu_desired_sensor != 1 && vayu_desired_sensor != 3) vayu_desired_sensor = 1;\n',
        '\t\tif (boot_arg("vayu_cam_05x=1")) { /* f46_09_launch_1x */\n'
        '\t\t\tbool was_dw = vayu_dualwide_session;\n'
        '\t\t\tvayu_dualwide_session = (has_s1 && has_s3);\n'
        '\t\t\tif (vayu_dualwide_session) {\n'
        '\t\t\t\tif (!was_dw || (vayu_desired_sensor != (int)VAYU_F46_HW_IMX582 && vayu_desired_sensor != (int)VAYU_F46_HW_OV8856)) {\n'
        '\t\t\t\t\tvayu_desired_sensor = (int)vayu_f46_launch_default().hw_sensor_id;\n'
        '\t\t\t\t}\n',
    ),
]


# ---- Patch definitions for inject_media.c --------------------------------------------------

INJECT_MEDIA_HUNKS = [
    # 1. Header include
    (
        "inject_media:header",
        "f46_09_inject_media_hdr",
        '#include "cam_flash_f43_logic.h" /* f43_01_inject_media_hdr */\n',
        '#include "cam_flash_f43_logic.h" /* f43_01_inject_media_hdr */\n'
        '#include "vayu_cam_05x_f46_logic.h" /* f46_09_inject_media_hdr */\n',
    ),
    # 2. Add DisplayVideoZoomFactorMultiplier = @(0.5) on built-in_video:6 in vayu_f42_patch_fcs_attrs
    (
        "inject_media:fcs_disp_mult",
        "f46_09_fcs_disp_mult",
        '\tif (nuw != NULL) CFRelease(nuw);\n'
        '\tif (nw != NULL) CFRelease(nw);\n'
        '}\n',
        '\tif (nuw != NULL) CFRelease(nuw);\n'
        '\tif (nw != NULL) CFRelease(nw);\n'
        '\t{ /* f46_09_fcs_disp_mult */\n'
        '\t\tdouble dm = VAYU_F46_DISPLAY_MULTIPLIER;\n'
        '\t\tCFNumberRef ndm = CFNumberCreate(NULL, kCFNumberDoubleType, &dm);\n'
        '\t\tif (ndm != NULL) {\n'
        '\t\t\tCFDictionarySetValue(attrs, CFSTR("DisplayVideoZoomFactorMultiplier"), ndm);\n'
        '\t\t\tCFRelease(ndm);\n'
        '\t\t}\n'
        '\t}\n'
        '}\n',
    ),
]


def process_file(path: str, hunks, mode: str) -> bool:
    """Apply or check all hunks on one file. Returns True if all hunks are present (check) or applied cleanly."""
    if not os.path.isfile(path):
        raise RuntimeError(f"Target file not found: {path}")
    with open(path, "r", encoding="utf-8") as fp:
        orig = fp.read()

    if mode == "check":
        missing = [label for (label, marker, _, _) in hunks if marker not in orig]
        check_c_balance(orig, os.path.basename(path))
        if missing:
            print(f"[CHECK FAIL] {os.path.basename(path)}: missing hunks: {', '.join(missing)}")
            return False
        print(f"[CHECK OK]   {os.path.basename(path)}: {len(hunks)}/{len(hunks)} hunks present, C balance OK")
        return True

    cur = orig
    applied = 0
    already = 0
    for label, marker, anchor, repl in hunks:
        cur, st = apply_hunk(cur, marker, anchor, repl, label)
        if st == "APPLIED":
            applied += 1
        else:
            already += 1

    check_c_balance(cur, os.path.basename(path))
    changed = (cur != orig)
    if mode == "apply" and changed:
        with open(path, "w", encoding="utf-8") as fp:
            fp.write(cur)
    tag = "DRY-RUN" if mode == "dry-run" else "APPLY"
    print(f"[{tag}] {os.path.basename(path)}: applied={applied} already={already} changed={changed} sha256={sha256_bytes(cur.encode('utf-8'))[:12]}")
    return True


def main() -> int:
    ap = argparse.ArgumentParser(description="F46-09 iOS 16.5 Camera.app [0.5x | 1x] DualWide patcher")
    ap.add_argument("--src-dir", required=True, help="Path to userland/src directory")
    grp = ap.add_mutually_exclusive_group(required=True)
    grp.add_argument("--dry-run", action="store_true", help="Verify anchors & C balance without modifying files")
    grp.add_argument("--apply", action="store_true", help="Apply patches idempotently and copy logic header")
    grp.add_argument("--check", action="store_true", help="Verify all patches and logic header are installed")
    args = ap.parse_args()

    mode = "check" if args.check else ("dry-run" if args.dry_run else "apply")
    src_hdr = os.path.join(SCRIPT_DIR, HEADER_NAME)
    dst_hdr = os.path.join(args.src_dir, HEADER_NAME)

    if not os.path.isfile(src_hdr):
        print(f"ERROR: Logic header missing at {src_hdr}", file=sys.stderr)
        return 1

    with open(src_hdr, "rb") as fp:
        hdr_bytes = fp.read()
    check_c_balance(hdr_bytes.decode("utf-8"), HEADER_NAME)

    ok = True
    if mode == "check":
        if not os.path.isfile(dst_hdr):
            print(f"[CHECK FAIL] {HEADER_NAME}: not installed in {args.src_dir}")
            ok = False
        else:
            with open(dst_hdr, "rb") as fp:
                dst_bytes = fp.read()
            if dst_bytes != hdr_bytes:
                print(f"[CHECK FAIL] {HEADER_NAME}: content mismatch with canonical header")
                ok = False
            else:
                print(f"[CHECK OK]   {HEADER_NAME}: sha256={sha256_bytes(dst_bytes)[:12]} balance OK")
    elif mode == "apply":
        need_write = True
        if os.path.isfile(dst_hdr):
            with open(dst_hdr, "rb") as fp:
                need_write = (fp.read() != hdr_bytes)
        if need_write:
            with open(dst_hdr, "wb") as fp:
                fp.write(hdr_bytes)
        print(f"[APPLY] {HEADER_NAME}: changed={need_write} sha256={sha256_bytes(hdr_bytes)[:12]}")
    else:
        print(f"[DRY-RUN] {HEADER_NAME}: verified balance sha256={sha256_bytes(hdr_bytes)[:12]}")

    targets = [
        (os.path.join(args.src_dir, "inject_app.c"), INJECT_APP_HUNKS),
        (os.path.join(args.src_dir, "camera_device.c"), CAMERA_DEVICE_HUNKS),
        (os.path.join(args.src_dir, "inject_media.c"), INJECT_MEDIA_HUNKS),
    ]
    for path, hunks in targets:
        if not process_file(path, hunks, mode):
            ok = False

    if not ok:
        return 1
    print(f"F46-09 patcher ({mode}): ALL OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

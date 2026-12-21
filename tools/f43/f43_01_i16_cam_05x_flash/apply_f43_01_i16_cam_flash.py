#!/usr/bin/env python3
"""
apply_f43_01_i16_cam_flash.py — Idempotent patcher for HakiOS F43-01 (iOS 16.5 Camera + PM8150L Flash/Torch).

Fixes all 4 remaining iOS 16.5 Camera + PM8150L Flash/Torch bugs on POCO X3 Pro (vayu, SM8150):
  1. Camera.app [0.5x | 1x] DualWide pill & rogue "2x" elimination (inject_app.c, cam_05x_f42_logic.h)
  2. Native PM8150L Flash/Torch wiring + AVFlashlight hasFlashlight == YES (camera_device.c, inject_media.c, inject_app.c, init.c)
  3. AE dark-frame collapse fix: want = (double)fast instead of 4 (camera_isp.c)
  4. Real optical flash photo capture + NV12->RGB24 PPM dump in vayu_cam_check.m

Modes:
  --dry-run   Verify every anchor & lexical C brace balance without writing files.
  --check     Check whether all F43-01 patches are already applied (exit 0 if fully applied, 1 otherwise).
  --apply     Apply all F43-01 patches idempotently (safe to run multiple times).
"""
import argparse
import hashlib
import os
import sys
from pathlib import Path

DEFAULT_SRC_DIR = "/mnt/rb3/hakios-spill/i16-f12/ul/userland/src"
HEADER_NAME = "cam_flash_f43_logic.h"


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def check_c_brace_balance(text: str, filename: str) -> None:
    """Lexical C/ObjC brace, paren, and bracket balance check (skips strings, chars, comments)."""
    depth_brace = 0
    depth_paren = 0
    depth_brack = 0
    i = 0
    n = len(text)
    line = 1
    while i < n:
        c = text[i]
        if c == "\n":
            line += 1
            i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    line += 1
                i += 1
            i += 2
        elif c == '"' or c == "'":
            quote = c
            i += 1
            while i < n:
                if text[i] == "\\" and i + 1 < n:
                    if text[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if text[i] == "\n":
                    line += 1
                if text[i] == quote:
                    i += 1
                    break
                i += 1
        else:
            if c == "{":
                depth_brace += 1
            elif c == "}":
                depth_brace -= 1
            elif c == "(":
                depth_paren += 1
            elif c == ")":
                depth_paren -= 1
            elif c == "[":
                depth_brack += 1
            elif c == "]":
                depth_brack -= 1
            if depth_brace < 0 or depth_paren < 0 or depth_brack < 0:
                raise RuntimeError(
                    f"{filename}:{line}: negative delimiter depth "
                    f"(brace={depth_brace} paren={depth_paren} brack={depth_brack})"
                )
            i += 1
    if depth_brace != 0 or depth_paren != 0 or depth_brack != 0:
        raise RuntimeError(
            f"{filename}: unbalanced delimiters at EOF "
            f"(brace={depth_brace} paren={depth_paren} brack={depth_brack})"
        )


def replace_unique(text: str, marker: str, old: str, new: str, label: str) -> tuple[str, bool]:
    if marker in text:
        return text, False
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"[{label}] anchor count={count} (expected 1)")
    return text.replace(old, new, 1), True


# ============================================================================================
# 1. cam_05x_f42_logic.h
# ============================================================================================
def patch_cam_05x_f42_logic_h(text: str) -> tuple[str, bool]:
    changed = False
    old_def_zoom = """static inline double
vayu_f42_cap_default_zoom_for_mode_device(long mode, long device)
{
\tif (vayu_f42_is_back_dualwide_ui_device(device) && vayu_f42_is_back_dualwide_ui_mode(mode)) {
\t\treturn VAYU_F42_SWITCHOVER_ZOOM; /* 2.0 device zoom -> 1.0x display zoom */
\t}
\treturn 1.0;
}"""
    new_def_zoom = """static inline double
vayu_f42_cap_default_zoom_for_mode_device(long mode, long device, bool dualwide_mult_active) /* f43_01_def_zoom_gate */
{
\tif (dualwide_mult_active &&
\t    vayu_f42_is_back_dualwide_ui_device(device) &&
\t    vayu_f42_is_back_dualwide_ui_mode(mode)) {
\t\treturn VAYU_F42_SWITCHOVER_ZOOM; /* 2.0 device zoom -> 1.0x display zoom */
\t}
\treturn 1.0;
}"""
    text, c = replace_unique(text, "f43_01_def_zoom_gate", old_def_zoom, new_def_zoom, "cam_05x_f42_logic.h:def_zoom")
    changed |= c
    return text, changed


# ============================================================================================
# 2. inject_app.c
# ============================================================================================
def patch_inject_app_c(text: str) -> tuple[str, bool]:
    changed = False

    # 2a. Include cam_flash_f43_logic.h
    old_hdr = '#include "cam_05x_f42_logic.h" /* f42_02_inject_app_hdr */'
    new_hdr = (
        '#include "cam_05x_f42_logic.h" /* f42_02_inject_app_hdr */\n'
        '#include "cam_flash_f43_logic.h" /* f43_01_inject_app_hdr */'
    )
    text, c = replace_unique(text, "f43_01_inject_app_hdr", old_hdr, new_hdr, "inject_app.c:hdr")
    changed |= c

    # 2b. State flags + AVGQHasFlashlight matching in AVGestalt hook
    old_avgq_state = """static CFStringRef vayu_f42_avgq_syms[4];
static unsigned vayu_f42_avgq_logged_mask;"""
    new_avgq_state = """static CFStringRef vayu_f42_avgq_syms[4];
static CFStringRef vayu_f43_avgq_has_flash_sym; /* f43_01_app_state */
static bool vayu_f42_dualwide_mult_active;
static bool vayu_f43_f42_enabled;
static bool vayu_f43_zoomctl_gate;
static bool vayu_f43_avgq_05x_enabled;
static bool vayu_f43_cam_flash_enabled;
static unsigned vayu_f42_avgq_logged_mask;"""
    text, c = replace_unique(text, "f43_01_app_state", old_avgq_state, new_avgq_state, "inject_app.c:state")
    changed |= c

    old_avgq_match = """\tfor (unsigned i = 0; i < 3u; i++) {
\t\tif (vayu_f42_avgq_syms[i] != NULL &&
\t\t    (key == vayu_f42_avgq_syms[i] || CFEqual(key, vayu_f42_avgq_syms[i]))) {
\t\t\t*out_val = vals[i];
\t\t\t*out_name = names[i];
\t\t\t*out_bit = i;
\t\t\treturn true;
\t\t}
\t}
\tchar cbuf[160];
\tif (CFGetTypeID(key) == CFStringGetTypeID() &&
\t    CFStringGetCString(key, cbuf, sizeof(cbuf), kCFStringEncodingUTF8)) {
\t\tenum vayu_f42_avgq_id aid = VAYU_F42_AVGQ_NONE;
\t\tif (vayu_f42_avgq_match_bool_cstr(cbuf, out_val, &aid)) {
\t\t\tunsigned idx = (aid >= 1 && aid <= 3) ? (unsigned)(aid - 1) : 0u;
\t\t\t*out_name = names[idx];
\t\t\t*out_bit = idx;
\t\t\treturn true;
\t\t}
\t}
\treturn false;"""
    new_avgq_match = """\tif (vayu_f43_avgq_05x_enabled) { /* f43_01_avgq_flash */
\t\tfor (unsigned i = 0; i < 3u; i++) {
\t\t\tif (vayu_f42_avgq_syms[i] != NULL &&
\t\t\t    (key == vayu_f42_avgq_syms[i] || CFEqual(key, vayu_f42_avgq_syms[i]))) {
\t\t\t\t*out_val = vals[i];
\t\t\t\t*out_name = names[i];
\t\t\t\t*out_bit = i;
\t\t\t\treturn true;
\t\t\t}
\t\t}
\t}
\tif (vayu_f43_cam_flash_enabled && vayu_f43_avgq_has_flash_sym != NULL &&
\t    (key == vayu_f43_avgq_has_flash_sym || CFEqual(key, vayu_f43_avgq_has_flash_sym))) {
\t\t*out_val = (access("/dev/hakios-torch", F_OK) == 0);
\t\t*out_name = "AVGQHasFlashlight";
\t\t*out_bit = 5u;
\t\treturn true;
\t}
\tchar cbuf[160];
\tif (CFGetTypeID(key) == CFStringGetTypeID() &&
\t    CFStringGetCString(key, cbuf, sizeof(cbuf), kCFStringEncodingUTF8)) {
\t\tenum vayu_f42_avgq_id aid = VAYU_F42_AVGQ_NONE;
\t\tif (vayu_f43_avgq_05x_enabled && vayu_f42_avgq_match_bool_cstr(cbuf, out_val, &aid)) {
\t\t\tunsigned idx = (aid >= 1 && aid <= 3) ? (unsigned)(aid - 1) : 0u;
\t\t\t*out_name = names[idx];
\t\t\t*out_bit = idx;
\t\t\treturn true;
\t\t}
\t\tif (vayu_f43_cam_flash_enabled &&
\t\t    vayu_f43_avgq_match_flash_bool_cstr(cbuf, access("/dev/hakios-torch", F_OK) == 0, out_val)) {
\t\t\t*out_name = "AVGQHasFlashlight";
\t\t\t*out_bit = 5u;
\t\t\treturn true;
\t\t}
\t}
\treturn false;"""
    text, c = replace_unique(text, "f43_01_avgq_flash", old_avgq_match, new_avgq_match, "inject_app.c:avgq_flash")
    changed |= c

    old_avgq_flt = """static bool
vayu_f42_match_avgq_float_cf(CFStringRef key, float *out_val)
{
\tif (key == NULL) return false;"""
    new_avgq_flt = """static bool
vayu_f42_match_avgq_float_cf(CFStringRef key, float *out_val)
{
\tif (!vayu_f43_avgq_05x_enabled || key == NULL) return false; /* f43_01_avgq_flt_gate */"""
    text, c = replace_unique(text, "f43_01_avgq_flt_gate", old_avgq_flt, new_avgq_flt, "inject_app.c:avgq_flt_gate")
    changed |= c

    old_avgq_sym_end = """\tvoid *fn_bool = dlsym(RTLD_DEFAULT, "AVGestaltGetBoolAnswer");"""
    new_avgq_sym_end = """\t{ /* f43_01_avgq_flash_sym */
\t\tCFStringRef *fsp = (CFStringRef *)dlsym(RTLD_DEFAULT, "AVGQHasFlashlight");
\t\tif (fsp != NULL && *fsp != NULL) {
\t\t\tvayu_f43_avgq_has_flash_sym = *fsp;
\t\t\tvayu_f42_logf("vayu_cam_05x_f43: AVGQ sym AVGQHasFlashlight -> %p\\n", (const void *)*fsp);
\t\t}
\t}
\tvoid *fn_bool = dlsym(RTLD_DEFAULT, "AVGestaltGetBoolAnswer");"""
    text, c = replace_unique(text, "f43_01_avgq_flash_sym", old_avgq_sym_end, new_avgq_sym_end, "inject_app.c:avgq_sym")
    changed |= c

    # 2c. Gate defaultZoomFactor=2.0 strictly on vayu_f42_dualwide_mult_active
    old_def_imp = """static double
vayu_f42_imp_def_zoom_d(id self, SEL _cmd, long mode, long device, long vcfg, long orient)
{
\tstatic unsigned logged;
\tdouble orig = vayu_f42_orig_cap_def_zoom != NULL ?
\t    ((double (*)(id, SEL, long, long, long, long))vayu_f42_orig_cap_def_zoom)(self, _cmd, mode, device, vcfg, orient) : 1.0;
\tdouble want = vayu_f42_cap_default_zoom_for_mode_device(mode, device);
\tdouble res = (want > 1.5 && orig <= 1.05) ? want : orig;
\tif (logged < 6u) {
\t\tlogged++;
\t\tvayu_f42_logf("vayu_cam_05x_f42: defaultZoomFactor(mode=%ld dev=%ld) orig=%.2f -> %.2f\\n",
\t\t    mode, device, orig, res);
\t}
\treturn res;
}"""
    new_def_imp = """static double
vayu_f42_imp_def_zoom_d(id self, SEL _cmd, long mode, long device, long vcfg, long orient) /* f43_01_def_zoom_imp */
{
\tstatic unsigned logged;
\tdouble orig = vayu_f42_orig_cap_def_zoom != NULL ?
\t    ((double (*)(id, SEL, long, long, long, long))vayu_f42_orig_cap_def_zoom)(self, _cmd, mode, device, vcfg, orient) : 1.0;
\tdouble want = vayu_f42_cap_default_zoom_for_mode_device(mode, device, vayu_f42_dualwide_mult_active);
\tdouble res = vayu_f43_resolve_default_zoom(mode, device, vayu_f42_dualwide_mult_active, orig);
\tif (want > 1.5 && res < 1.5) res = want;
\tif (logged < 8u) {
\t\tlogged++;
\t\tvayu_f42_logf("vayu_cam_05x_f43: defaultZoomFactor(mode=%ld dev=%ld mult_active=%d) orig=%.2f -> %.2f\\n",
\t\t    mode, device, vayu_f42_dualwide_mult_active ? 1 : 0, orig, res);
\t}
\treturn res;
}"""
    text, c = replace_unique(text, "f43_01_def_zoom_imp", old_def_imp, new_def_imp, "inject_app.c:def_zoom_imp")
    changed |= c

    # 2d. D22 DualWide/DualCamera back device matching + vayu_f42_dualwide_mult_active tracking
    old_avdev_block = """\tpos = ((long (*)(id, SEL))objc_msgSend)(dev, sel_registerName("position"));
\tif (uid_out) *uid_out = uid;
\tif (dtype_out) *dtype_out = dtype;
\tif (pos_out) *pos_out = pos;
\treturn vayu_f42_is_dualwide_avdevice(uid, dtype, pos);
}"""
    new_avdev_block = """\tpos = ((long (*)(id, SEL))objc_msgSend)(dev, sel_registerName("position"));
\tif (uid_out) *uid_out = uid;
\tif (dtype_out) *dtype_out = dtype;
\tif (pos_out) *pos_out = pos;
\treturn vayu_f43_is_dualwide_back_avdevice(uid, dtype, pos, vayu_f43_f42_enabled); /* f43_01_avdev_d22 */
}"""
    text, c = replace_unique(text, "f43_01_avdev_d22", old_avdev_block, new_avdev_block, "inject_app.c:avdev_d22")
    changed |= c

    old_disp_mult = """static double
vayu_f42_hook_avdev_disp_mult(id self, SEL _cmd)
{
\tstatic unsigned logged;
\tdouble orig = vayu_f42_orig_avdev_disp_mult != NULL ?
\t    ((double (*)(id, SEL))vayu_f42_orig_avdev_disp_mult)(self, _cmd) : 1.0;
\tconst char *uid = NULL;
\tif (vayu_f42_avdev_is_dualwide(self, &uid, NULL, NULL) && orig > 0.75) {
\t\tif (logged++ < 4u) {
\t\t\tvayu_f42_logf("vayu_cam_05x_f42: AVCaptureFigVideoDevice(%s) dispMult %.2f -> 0.50\\n",
\t\t\t    uid ? uid : "?", orig);
\t\t}
\t\treturn VAYU_F42_DISPLAY_MULTIPLIER;
\t}
\treturn orig;
}"""
    new_disp_mult = """static double
vayu_f42_hook_avdev_disp_mult(id self, SEL _cmd) /* f43_01_disp_mult_track */
{
\tstatic unsigned logged;
\tdouble orig = vayu_f42_orig_avdev_disp_mult != NULL ?
\t    ((double (*)(id, SEL))vayu_f42_orig_avdev_disp_mult)(self, _cmd) : 1.0;
\tconst char *uid = NULL, *dtype = NULL;
\tlong pos = VAYU_F43_AVPOS_UNSPECIFIED;
\t(void)vayu_f42_avdev_is_dualwide(self, &uid, &dtype, &pos);
\tbool mult_active = vayu_f42_dualwide_mult_active;
\tbool overridden = false;
\tdouble res = vayu_f43_resolve_disp_mult(uid, dtype, pos, vayu_f43_f42_enabled,
\t    orig, &mult_active, &overridden);
\tvayu_f42_dualwide_mult_active = mult_active;
\tif (logged < 8u) {
\t\tlogged++;
\t\tvayu_f42_logf("vayu_cam_05x_f43: AVCaptureFigVideoDevice(%s type=%s pos=%ld) dispMult %.2f -> %.2f (active=%d ovr=%d)\\n",
\t\t    uid ? uid : "?", dtype ? dtype : "?", pos, orig, res,
\t\t    vayu_f42_dualwide_mult_active ? 1 : 0, overridden ? 1 : 0);
\t}
\treturn res;
}"""
    text, c = replace_unique(text, "f43_01_disp_mult_track", old_disp_mult, new_disp_mult, "inject_app.c:disp_mult")
    changed |= c

    # 2e. Clean 2-stop {1.0, 2.0} / {0.5, 1.0} pill promotion + orig args logging
    old_set_factors = """static void
vayu_f42_hook_zc_set_factors(id self, SEL _cmd, id zf, id dzf, double cur_z, BOOL anim)
{
\tstatic unsigned logged;
\tbool is_front = vayu_f42_zoom_ctrl_is_front(self);
\tunsigned long cnt = zf != NULL ?
\t    ((unsigned long (*)(id, SEL))objc_msgSend)(zf, sel_registerName("count")) : 0UL;
\tdouble first_disp = 1.0;
\tif (dzf != NULL && ((unsigned long (*)(id, SEL))objc_msgSend)(dzf, sel_registerName("count")) > 0UL) {
\t\tid o0 = ((id (*)(id, SEL, unsigned long))objc_msgSend)(dzf, sel_registerName("objectAtIndex:"), 0UL);
\t\tif (o0 != NULL) {
\t\t\tfirst_disp = ((double (*)(id, SEL))objc_msgSend)(o0, sel_registerName("doubleValue"));
\t\t}
\t}
\tif (!is_front && (cnt < 2UL || first_disp > 0.75)) {
\t\tid nz[3] = { vayu_f42_nsnum_double(1.0), vayu_f42_nsnum_double(2.0), vayu_f42_nsnum_double(10.0) };
\t\tid nd[3] = { vayu_f42_nsnum_double(0.5), vayu_f42_nsnum_double(1.0), vayu_f42_nsnum_double(5.0) };
\t\tid nzf = vayu_f42_nsarray_objs(nz, 3UL);
\t\tid ndzf = vayu_f42_nsarray_objs(nd, 3UL);
\t\tif (nzf != NULL && ndzf != NULL) {
\t\t\tzf = nzf;
\t\t\tdzf = ndzf;
\t\t\tif (cur_z <= 1.05) cur_z = 2.0;
\t\t\tif (logged++ < 8u) {
\t\t\t\tvayu_f42_logf("vayu_cam_05x_f42: CAMZoomControl _setZoomFactors promoted cnt=%lu d0=%.2f -> [0.5x|1x|5x] z=%.2f\\n",
\t\t\t\t    cnt, first_disp, cur_z);
\t\t\t}
\t\t}
\t}
\tif (vayu_f42_orig_zc_set_factors != NULL) {
\t\t((void (*)(id, SEL, id, id, double, BOOL))vayu_f42_orig_zc_set_factors)(self, _cmd, zf, dzf, cur_z, anim);
\t}
}"""
    new_set_factors = """static void
vayu_f42_hook_zc_set_factors(id self, SEL _cmd, id zf, id dzf, double cur_z, BOOL anim) /* f43_01_zc_2stop */
{
\tstatic unsigned logged;
\tbool is_front = vayu_f42_zoom_ctrl_is_front(self);
\tunsigned long cnt = zf != NULL ?
\t    ((unsigned long (*)(id, SEL))objc_msgSend)(zf, sel_registerName("count")) : 0UL;
\tdouble first_dev = 1.0, first_disp = 1.0;
\tif (zf != NULL && cnt > 0UL) {
\t\tid z0 = ((id (*)(id, SEL, unsigned long))objc_msgSend)(zf, sel_registerName("objectAtIndex:"), 0UL);
\t\tif (z0 != NULL) {
\t\t\tfirst_dev = ((double (*)(id, SEL))objc_msgSend)(z0, sel_registerName("doubleValue"));
\t\t}
\t}
\tif (dzf != NULL && ((unsigned long (*)(id, SEL))objc_msgSend)(dzf, sel_registerName("count")) > 0UL) {
\t\tid o0 = ((id (*)(id, SEL, unsigned long))objc_msgSend)(dzf, sel_registerName("objectAtIndex:"), 0UL);
\t\tif (o0 != NULL) {
\t\t\tfirst_disp = ((double (*)(id, SEL))objc_msgSend)(o0, sel_registerName("doubleValue"));
\t\t}
\t}
\tstruct vayu_f43_pill_stops pill;
\tdouble orig_cur_z = cur_z;
\tbool do_prom = vayu_f43_promote_pill_2stop(vayu_f43_zoomctl_gate, is_front, cnt, first_disp, cur_z, &pill);
\tif (do_prom) {
\t\tid nz[2] = { vayu_f42_nsnum_double(pill.dev_z[0]), vayu_f42_nsnum_double(pill.dev_z[1]) };
\t\tid nd[2] = { vayu_f42_nsnum_double(pill.disp_z[0]), vayu_f42_nsnum_double(pill.disp_z[1]) };
\t\tid nzf = (nz[0] != NULL && nz[1] != NULL) ? vayu_f42_nsarray_objs(nz, 2UL) : NULL;
\t\tid ndzf = (nd[0] != NULL && nd[1] != NULL) ? vayu_f42_nsarray_objs(nd, 2UL) : NULL;
\t\tif (nzf != NULL && ndzf != NULL) {
\t\t\tzf = nzf;
\t\t\tdzf = ndzf;
\t\t\tcur_z = pill.cur_z;
\t\t} else {
\t\t\tdo_prom = false;
\t\t}
\t}
\tif (logged < 12u) {
\t\tlogged++;
\t\tvayu_f42_logf("vayu_cam_05x_f43: _setZoomFactors cap %s orig(cnt=%lu z0=%.2f d0=%.2f cur=%.2f front=%d gate=%d) -> %s z=%.2f\\n",
\t\t    do_prom ? "HIT" : "MISS", cnt, first_dev, first_disp, orig_cur_z,
\t\t    is_front ? 1 : 0, vayu_f43_zoomctl_gate ? 1 : 0,
\t\t    do_prom ? "{1.0,2.0}/{0.5,1.0} [0.5x|1x]" : "orig", cur_z);
\t}
\tif (vayu_f42_orig_zc_set_factors != NULL) {
\t\t((void (*)(id, SEL, id, id, double, BOOL))vayu_f42_orig_zc_set_factors)(self, _cmd, zf, dzf, cur_z, anim);
\t}
}"""
    text, c = replace_unique(text, "f43_01_zc_2stop", old_set_factors, new_set_factors, "inject_app.c:zc_set_factors")
    changed |= c

    # 2f. Add AVFlashlight + CAMCaptureCapabilities flash hooks helper
    old_zc_install_end = """\tvayu_f42_logf("vayu_cam_05x_f42: CAMZoomControl/Viewfinder hooks=%u\\n", hooked);
}"""
    new_zc_install_end = """\tvayu_f42_logf("vayu_cam_05x_f42: CAMZoomControl/Viewfinder hooks=%u\\n", hooked);
}

static BOOL
vayu_f43_imp_avflashlight_has(id _s, SEL _c) /* f43_01_app_flash_hooks */
{
\t(void)_s; (void)_c;
\treturn access("/dev/hakios-torch", F_OK) == 0 ? YES : NO;
}

static void
vayu_f43_install_flash_hooks(void)
{
\tbool has_torch = (access("/dev/hakios-torch", F_OK) == 0);
\tunsigned hooked = 0;
\t(void)dlopen("/System/Library/PrivateFrameworks/AVFCapture.framework/AVFCapture", RTLD_LAZY | RTLD_GLOBAL);
\t(void)dlopen("/System/Library/PrivateFrameworks/CameraUI.framework/CameraUI", RTLD_LAZY | RTLD_GLOBAL);
\tif (!has_torch) {
\t\tvayu_f42_logf("vayu_cam_flash_f43: /dev/hakios-torch absent, skipping flash UI hooks\\n");
\t\treturn;
\t}
\tClass flc = objc_getClass("AVFlashlight");
\tif (flc != Nil) {
\t\tMethod m = class_getClassMethod(flc, sel_registerName("hasFlashlight"));
\t\tif (m != NULL) {
\t\t\tmethod_setImplementation(m, (IMP)vayu_f43_imp_avflashlight_has);
\t\t\thooked++;
\t\t}
\t}
\tClass cc = objc_getClass("CAMCaptureCapabilities");
\tif (cc != Nil) {
\t\tstatic const char *const yes_flash_sels[] = {
\t\t\t"isBackFlashSupported", "backFlashSupported",
\t\t\t"isBackTorchSupported", "backTorchSupported",
\t\t\tNULL
\t\t};
\t\tstatic const char *const pos_flash_sels[] = {
\t\t\t"isFlashSupportedForDevicePosition:",
\t\t\t"isTorchSupportedForDevicePosition:",
\t\t\tNULL
\t\t};
\t\tfor (int i = 0; yes_flash_sels[i] != NULL; i++) {
\t\t\thooked += vayu_f41_hook_sel(cc, yes_flash_sels[i], 'B', 'c', (IMP)vayu_f41_imp_yes);
\t\t}
\t\tfor (int i = 0; pos_flash_sels[i] != NULL; i++) {
\t\t\thooked += vayu_f41_hook_sel(cc, pos_flash_sels[i], 'B', 'c', (IMP)vayu_f41_imp_back_pos);
\t\t}
\t}
\tvayu_f42_logf("vayu_cam_flash_f43: Camera.app flash/torch hooks=%u (torch=present)\\n", hooked);
}"""
    text, c = replace_unique(text, "f43_01_app_flash_hooks", old_zc_install_end, new_zc_install_end, "inject_app.c:flash_hooks")
    changed |= c

    # 2g. Umbrella gate fix at inject_app.c:2762
    old_gate = """\t\tstruct vayu_cam_05x_f42_cfg f42c; /* f42_02_cam_init_hook */
\t\tvayu_cam_05x_f42_cfg_parse(ba, &f42c);
\t\tif (f41c.ui_platter_hook && f41c.cam_05x) { /* f41_02_cam_platter_hook */
\t\t\tif (f42c.avgq_hook) {
\t\t\t\tvayu_f42_install_avgestalt_hooks();
\t\t\t}
\t\t\t(void)dlopen("/System/Library/PrivateFrameworks/CameraUI.framework/CameraUI", RTLD_LAZY | RTLD_GLOBAL);
\t\t\tClass cc = objc_getClass("CAMCaptureCapabilities");
\t\t\tif (cc != Nil) {
\t\t\t\tunsigned hooked = vayu_f41_install_cam_05x_hooks(cc);
\t\t\t\tchar fb[192];
\t\t\t\tint fn = snprintf(fb, sizeof(fb), "vayu_cam_05x_f42: hooked %u CAMCaptureCapabilities methods + initWithHostProcess: ivars (platter=1 dial=1 avgq=%d)\\n", hooked, f42c.avgq_hook ? 1 : 0);
\t\t\t\tif (fn > 0) say(fb, (size_t)fn);
\t\t\t}
\t\t\tif (f42c.avdev_hook) {
\t\t\t\tvayu_f42_install_avdev_hooks();
\t\t\t}
\t\t\tif (f42c.zoom_ctrl_hook) {
\t\t\t\tvayu_f42_install_zoom_ctrl_hooks();
\t\t\t}
\t\t} else if (f41c.cam_05x) {"""
    new_gate = """\t\tstruct vayu_cam_05x_f42_cfg f42c; /* f42_02_cam_init_hook */
\t\tvayu_cam_05x_f42_cfg_parse(ba, &f42c);
\t\tstruct vayu_cam_f43_cfg f43c; /* f43_01_cam_init_gate */
\t\tvayu_cam_f43_cfg_parse(ba, &f43c);
\t\tvayu_f43_f42_enabled = f42c.umbrella_f42;
\t\tvayu_f43_zoomctl_gate = (f43c.zoom_ctrl_hook || f42c.umbrella_f42);
\t\tvayu_f43_avgq_05x_enabled = f42c.avgq_hook && vayu_f43_should_install_05x_hooks(f41c.ui_platter_hook, f42c.umbrella_f42, f41c.cam_05x);
\t\tvayu_f43_cam_flash_enabled = f43c.cam_flash;
\t\tif (vayu_f43_should_install_05x_hooks(f41c.ui_platter_hook, f42c.umbrella_f42, f41c.cam_05x)) { /* f41_02_cam_platter_hook */
\t\t\tif (f42c.avgq_hook || f43c.cam_flash) {
\t\t\t\tvayu_f42_install_avgestalt_hooks();
\t\t\t}
\t\t\t(void)dlopen("/System/Library/PrivateFrameworks/CameraUI.framework/CameraUI", RTLD_LAZY | RTLD_GLOBAL);
\t\t\tClass cc = objc_getClass("CAMCaptureCapabilities");
\t\t\tif (cc != Nil) {
\t\t\t\tunsigned hooked = vayu_f41_install_cam_05x_hooks(cc);
\t\t\t\tchar fb[224];
\t\t\t\tint fn = snprintf(fb, sizeof(fb), "vayu_cam_05x_f43: hooked %u CAMCaptureCapabilities methods + initWithHostProcess: ivars (platter=%d f42=%d avgq=%d flash=%d)\\n",
\t\t\t\t    hooked, f41c.ui_platter_hook ? 1 : 0, f42c.umbrella_f42 ? 1 : 0, f42c.avgq_hook ? 1 : 0, f43c.cam_flash ? 1 : 0);
\t\t\t\tif (fn > 0) say(fb, (size_t)fn);
\t\t\t}
\t\t\tif (f42c.avdev_hook) {
\t\t\t\tvayu_f42_install_avdev_hooks();
\t\t\t}
\t\t\tif (f42c.zoom_ctrl_hook || f43c.zoom_ctrl_hook) {
\t\t\t\tvayu_f42_install_zoom_ctrl_hooks();
\t\t\t}
\t\t\tif (f43c.cam_flash) {
\t\t\t\tvayu_f43_install_flash_hooks();
\t\t\t}
\t\t} else if (f43c.cam_flash) {
\t\t\tvayu_f42_install_avgestalt_hooks();
\t\t\tvayu_f43_install_flash_hooks();
\t\t}
\t\tif (!vayu_f43_should_install_05x_hooks(f41c.ui_platter_hook, f42c.umbrella_f42, f41c.cam_05x) && f41c.cam_05x) {"""
    text, c = replace_unique(text, "f43_01_cam_init_gate", old_gate, new_gate, "inject_app.c:init_gate")
    changed |= c

    return text, changed


# ============================================================================================
# 3. camera_device.c
# ============================================================================================
def patch_camera_device_c(text: str) -> tuple[str, bool]:
    changed = False

    # 3a. Include cam_flash_f43_logic.h
    old_hdr = '#include "hakios.torch.h"'
    new_hdr = '#include "hakios.torch.h"\n#include "cam_flash_f43_logic.h" /* f43_01_camdev_hdr */'
    text, c = replace_unique(text, "f43_01_camdev_hdr", old_hdr, new_hdr, "camera_device.c:hdr")
    changed |= c

    # 3b. Expose FlashAvailable & TorchAvailable in stream_props[]
    old_props = '{ "ExposureBias", "Number", "ReadWrite" }, { "DeviceOrientation", "Number", "ReadWrite" }, { "FlashMode", "Number", "ReadWrite" },'
    new_props = (
        '{ "ExposureBias", "Number", "ReadWrite" }, { "DeviceOrientation", "Number", "ReadWrite" }, { "FlashMode", "Number", "ReadWrite" },\n'
        '\t{ "FlashAvailable", "Boolean", "ReadOnly" }, { "TorchAvailable", "Boolean", "ReadOnly" }, /* f43_01_flash_props */'
    )
    text, c = replace_unique(text, "f43_01_flash_props", old_props, new_props, "camera_device.c:stream_props")
    changed |= c

    # 3c. Add flash fields to struct stream
    old_stream_end = """\tbool            torch_sync;     /* vayu_cam_torch_sync=1: the movie's light, through HAKIOS_TORCH_SYNC */
\tuint32_t        torch_level;    /* TorchLevel as thousandths of Android's current (torch_sync) */
\tuint64_t        torch_refreshed; /* ms, the last hold asked of the flashlight for (torch_sync) */
};"""
    new_stream_end = """\tbool            torch_sync;     /* vayu_cam_torch_sync=1: the movie's light, through HAKIOS_TORCH_SYNC */
\tuint32_t        torch_level;    /* TorchLevel as thousandths of Android's current (torch_sync) */
\tuint64_t        torch_refreshed; /* ms, the last hold asked of the flashlight for (torch_sync) */
\tbool            cam_flash;      /* f43_01_stream_flash: vayu_cam_flash=1 (default 0) */
\tint             flash_mode;     /* 0=Off, 1=On, 2=Auto */
\tbool            flash_active;   /* true while PM8150L still flash LED is pulsed ON */
\tuint64_t        flash_off_at;   /* ms deadline to force flash OFF */
\tdouble          last_green_mean; /* latest st.mean[1] for Auto flash (< 35.0) */
};"""
    text, c = replace_unique(text, "f43_01_stream_flash", old_stream_end, new_stream_end, "camera_device.c:struct_stream")
    changed |= c

    # 3d. stream_copy_property: TorchLevel, FlashMode, FlashAvailable, TorchAvailable
    old_copy_torch = """\t} else if (key_is(key, "TorchLevel") || key_is(key, "ExposureBias")) {
\t\tvalue = number_f(0);"""
    new_copy_torch = """\t} else if (key_is(key, "TorchLevel")) { /* f43_01_copy_torch */
\t\tvalue = number_f(s->cam_flash ? (double)s->torch_level / 1000.0 : 0.0);
\t} else if (key_is(key, "ExposureBias")) {
\t\tvalue = number_f(0);"""
    text, c = replace_unique(text, "f43_01_copy_torch", old_copy_torch, new_copy_torch, "camera_device.c:copy_torch")
    changed |= c

    old_copy_flash = """\t} else if (key_is(key, "ColorSpace") || key_is(key, "DeviceOrientation") || key_is(key, "FlashMode")) {
\t\tvalue = number_i(0);"""
    new_copy_flash = """\t} else if (key_is(key, "FlashMode")) { /* f43_01_copy_flash_mode */
\t\tint fm = 0;
\t\tpthread_mutex_lock(&s->lock);
\t\tfm = s->cam_flash ? s->flash_mode : 0;
\t\tpthread_mutex_unlock(&s->lock);
\t\tvalue = number_i(fm);
\t} else if (key_is(key, "FlashAvailable") || key_is(key, "TorchAvailable")) {
\t\tbool avail = s->cam_flash && s->camera != NULL &&
\t\t    vayu_f43_is_rear_sensor(s->camera->sensor) &&
\t\t    access(HAKIOS_TORCH_DEVICE, F_OK) == 0;
\t\tvalue = CFRetain(avail ? kCFBooleanTrue : kCFBooleanFalse);
\t} else if (key_is(key, "ColorSpace") || key_is(key, "DeviceOrientation")) {
\t\tvalue = number_i(0);"""
    text, c = replace_unique(text, "f43_01_copy_flash_mode", old_copy_flash, new_copy_flash, "camera_device.c:copy_flash")
    changed |= c

    # 3e. Forward-declare torch_flash_set right beside torch_set / movie_light
    old_fwd = """static void torch_set(struct stream *s, CFTypeRef value);
static void movie_light(struct stream *s, uint64_t stamp);"""
    new_fwd = """static void torch_set(struct stream *s, CFTypeRef value);
static void movie_light(struct stream *s, uint64_t stamp);
static bool torch_flash_set(struct stream *s, uint32_t permille, uint32_t hold_ms); /* f43_01_flash_fwd */"""
    text, c = replace_unique(text, "f43_01_flash_fwd", old_fwd, new_fwd, "camera_device.c:flash_fwd")
    changed |= c

    # 3f. StillImageCaptureNow flash pulse + FlashMode setter in stream_set_property
    old_still_now = """\t\t{ /* f41_02_still_route */
\t\t\tstruct stream *dst = vayu_f41_route_still_stream(s);
\t\t\tpthread_mutex_lock(&dst->lock);
\t\t\tdst->stills_wanted++;
\t\t\tdst->stills_asked_at = now_ms();
\t\t\tdst->af_check = true;
\t\t\tpthread_mutex_unlock(&dst->lock);
\t\t}"""
    new_still_now = """\t\t{ /* f41_02_still_route + f43_01_still_flash */
\t\t\tstruct stream *dst = vayu_f41_route_still_stream(s);
\t\t\tint fm = 0;
\t\t\tdouble lgm = 100.0;
\t\t\tbool flash_en = false;
\t\t\tpthread_mutex_lock(&dst->lock);
\t\t\tflash_en = dst->cam_flash || s->cam_flash;
\t\t\tfm = dst->flash_mode != 0 ? dst->flash_mode : s->flash_mode;
\t\t\tlgm = dst->last_green_mean;
\t\t\tpthread_mutex_unlock(&dst->lock);
\t\t\tif (flash_en && fm == 0 && value != NULL && CFGetTypeID(value) == CFDictionaryGetTypeID()) {
\t\t\t\tdouble dfm = dict_number((CFDictionaryRef)value, "FlashMode", 0.0);
\t\t\t\tfm = vayu_f43_clamp_flash_mode((int)dfm);
\t\t\t}
\t\t\tbool fire_flash = (dst->camera != NULL) &&
\t\t\t    vayu_f43_should_fire_flash(flash_en, dst->camera->sensor, fm, lgm);
\t\t\tbool lit = false;
\t\t\tif (fire_flash) {
\t\t\t\tlit = torch_flash_set(dst, VAYU_F43_FLASH_PERMILLE_DEFAULT, VAYU_F43_FLASH_HOLD_CAP_MS);
\t\t\t}
\t\t\tpthread_mutex_lock(&dst->lock);
\t\t\tif (lit) {
\t\t\t\tdst->flash_active = true;
\t\t\t\tdst->flash_off_at = now_ms() + VAYU_F43_FLASH_HOLD_CAP_MS;
\t\t\t}
\t\t\tdst->stills_wanted++;
\t\t\tdst->stills_asked_at = now_ms();
\t\t\tdst->af_check = true;
\t\t\tpthread_mutex_unlock(&dst->lock);
\t\t}"""
    text, c = replace_unique(text, "f43_01_still_flash", old_still_now, new_still_now, "camera_device.c:still_flash")
    changed |= c

    old_torch_prop = """\tif (key_is(key, "TorchLevel")) {
\t\ttorch_set(s, value);
\t\treturn 0;
\t}"""
    new_torch_prop = """\tif (key_is(key, "TorchLevel")) {
\t\ttorch_set(s, value);
\t\treturn 0;
\t}
\tif (key_is(key, "FlashMode")) { /* f43_01_set_flash_mode */
\t\tif (s->cam_flash) {
\t\t\tint64_t raw_fm = 0;
\t\t\tif (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
\t\t\t\tCFNumberGetValue(value, kCFNumberSInt64Type, &raw_fm);
\t\t\t}
\t\t\tint clamped = vayu_f43_clamp_flash_mode((int)raw_fm);
\t\t\tpthread_mutex_lock(&s->lock);
\t\t\ts->flash_mode = clamped;
\t\t\tpthread_mutex_unlock(&s->lock);
\t\t\tsay("vayu_cam_flash: stream FlashMode=%d (sensor %u)", clamped,
\t\t\t    s->camera != NULL ? s->camera->sensor : 0u);
\t\t}
\t\treturn 0;
\t}"""
    text, c = replace_unique(text, "f43_01_set_flash_mode", old_torch_prop, new_torch_prop, "camera_device.c:set_flash_mode")
    changed |= c

    # 3g. Implement torch_flash_set() right after movie_light()
    old_movie_end = """\tif (stamp == 0) {
\t\tsay("the movie's light: %u of 1000%s", sync.level, sync.level != 0 ? ", held while the frames go on" : ", off");
\t}
}"""
    new_movie_end = """\tif (stamp == 0) {
\t\tsay("the movie's light: %u of 1000%s", sync.level, sync.level != 0 ? ", held while the frames go on" : ", off");
\t}
}

static pthread_mutex_t vayu_f43_torch_io_lock = PTHREAD_MUTEX_INITIALIZER; /* f43_01_torch_flash_set */

/*
 * Safe PM8150L still-flash helper (vayu_cam_flash=1):
 *   - Opens /dev/hakios-torch O_RDWR
 *   - Enforces hardware safety cap hold_ms <= 500 ms and permille <= 1000
 *   - Uses HAKIOS_TORCH_SYNC ioctl; falls back to write(uint32_t) ONLY on errno == ENOTTY
 */
static bool
torch_flash_set(struct stream *s, uint32_t permille, uint32_t hold_ms)
{
\tuint32_t lvl = vayu_f43_clamp_flash_permille(permille);
\tuint32_t hms = lvl != 0u ? vayu_f43_clamp_flash_hold_ms(hold_ms) : 0u;
\tstruct hakios_torch_sync sync = {
\t\t.level = lvl,
\t\t.hold_ms = hms,
\t\t.stamp = 0,
\t};
\tbool ok = false;

\tif (s == NULL) {
\t\treturn false;
\t}
\tpthread_mutex_lock(&vayu_f43_torch_io_lock);
\tif (s->torch < 0) {
\t\ts->torch = open(HAKIOS_TORCH_DEVICE, O_RDWR);
\t}
\tif (s->torch >= 0) {
\t\tif (ioctl(s->torch, HAKIOS_TORCH_SYNC, &sync) == 0) {
\t\t\tok = true;
\t\t} else if (errno == ENOTTY) {
\t\t\tok = (write(s->torch, &lvl, sizeof(lvl)) == (ssize_t)sizeof(lvl));
\t\t}
\t}
\tpthread_mutex_unlock(&vayu_f43_torch_io_lock);
\tif (!ok) {
\t\tsay("vayu_cam_flash: pulse %u permille (%u ms) NOT TAKEN (%s)", lvl, hms, strerror(errno));
\t} else {
\t\tsay("vayu_cam_flash: pulse %u permille (hold %u ms)", lvl, hms);
\t}
\treturn ok;
}"""
    text, c = replace_unique(text, "f43_01_torch_flash_set", old_movie_end, new_movie_end, "camera_device.c:torch_flash_set")
    changed |= c

    # 3h. Parse vayu_cam_flash=1 in load_fast() and stream_create()
    old_load_fast_end = """\ts->torch_refreshed = 0;"""
    new_load_fast_end = """\ts->torch_refreshed = 0;
\t{ /* f43_01_load_fast_flash */
\t\tstruct vayu_cam_f43_cfg f43c;
\t\tvayu_cam_f43_cfg_parse(arguments, &f43c);
\t\ts->cam_flash = f43c.cam_flash;
\t}"""
    text, c = replace_unique(text, "f43_01_load_fast_flash", old_load_fast_end, new_load_fast_end, "camera_device.c:load_fast")
    changed |= c

    old_stream_init = """\ts->pieces = 8;
\ts->torch = -1;"""
    new_stream_init = """\ts->pieces = 8;
\ts->torch = -1;
\ts->last_green_mean = 100.0; /* f43_01_stream_create_flash */
\t{
\t\tchar f43_ba[4096] = "";
\t\tsize_t f43_sz = sizeof(f43_ba) - 1;
\t\tstruct vayu_cam_f43_cfg f43c;
\t\tmemset(&f43c, 0, sizeof(f43c));
\t\tif (sysctlbyname("kern.bootargs", f43_ba, &f43_sz, NULL, 0) == 0) {
\t\t\tvayu_cam_f43_cfg_parse(f43_ba, &f43c);
\t\t}
\t\ts->cam_flash = f43c.cam_flash;
\t}"""
    text, c = replace_unique(text, "f43_01_stream_create_flash", old_stream_init, new_stream_init, "camera_device.c:stream_create")
    changed |= c

    # 3i. Update worker(): store last_green_mean + flash OFF after still dispatch or deadline expiry + isp_mode_changed(&isp)
    old_measure = """\t\tisp_measure(&isp, f, raw, &st);"""
    new_measure = """\t\tisp_measure(&isp, f, raw, &st);
\t\ts->last_green_mean = st.mean[1]; /* f43_01_worker_green_mean */"""
    text, c = replace_unique(text, "f43_01_worker_green_mean", old_measure, new_measure, "camera_device.c:worker_green")
    changed |= c

    old_still_dispatch = """\t\t\t\tif (still && !f41_due && (s->hdr || (s->merge && (!s->pro_isp || isp.pro_gain >= 2.5f))) && stills_frame) {
\t\t\t\t\thdr_add(s, out, &isp, f, raw, metadata, pts, &bracket, &st, lux, cct);
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t}
\t\t\tdeliver(s, out, &isp, f, raw, metadata, pts, &st, lux, cct);
\t\t\tif (still) {
\t\t\t\ts->stills_wanted--;
\t\t\t\tsay("the photograph is given (%llu so far, %ux%u of the %s mode)", (unsigned long long)++s->stills_given,
\t\t\t\t    f->width, f->height, stills_frame ? "full stills" : "usual");
\t\t\t}
\t\t}
\t\tpthread_mutex_unlock(&s->lock);"""
    new_still_dispatch = """\t\t\t\tif (still && !f41_due && (s->hdr || (s->merge && (!s->pro_isp || isp.pro_gain >= 2.5f))) && stills_frame) {
\t\t\t\t\thdr_add(s, out, &isp, f, raw, metadata, pts, &bracket, &st, lux, cct);
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t}
\t\t\tdeliver(s, out, &isp, f, raw, metadata, pts, &st, lux, cct);
\t\t\tif (still) {
\t\t\t\ts->stills_wanted--;
\t\t\t\tsay("the photograph is given (%llu so far, %ux%u of the %s mode)", (unsigned long long)++s->stills_given,
\t\t\t\t    f->width, f->height, stills_frame ? "full stills" : "usual");
\t\t\t}
\t\t}
\t\tbool f43_flash_off_now = false; /* f43_01_worker_flash_off */
\t\tif (s->flash_active && (s->stills_wanted == 0 ||
\t\t    vayu_f43_flash_deadline_expired(s->flash_active, now_ms(), s->flash_off_at))) {
\t\t\ts->flash_active = false;
\t\t\ts->flash_off_at = 0;
\t\t\tf43_flash_off_now = true;
\t\t}
\t\tpthread_mutex_unlock(&s->lock);
\t\tif (f43_flash_off_now) {
\t\t\t(void)torch_flash_set(s, 0, 0);
\t\t\tisp_mode_changed(&isp);
\t\t}"""
    text, c = replace_unique(text, "f43_01_worker_flash_off", old_still_dispatch, new_still_dispatch, "camera_device.c:worker_flash_off")
    changed |= c

    # 3j. Turn off flash on worker exit + unconditional torch OFF + close in stream_stop_locked()
    old_worker_exit = """\tfree(buffer);
\tclose(device);
\tsay("the frames stopped (%llu)", s->frames);"""
    new_worker_exit = """\tif (s->flash_active) { /* f43_01_worker_exit_flash_off */
\t\t(void)torch_flash_set(s, 0, 0);
\t\ts->flash_active = false;
\t\ts->flash_off_at = 0;
\t}
\tfree(buffer);
\tclose(device);
\tsay("the frames stopped (%llu)", s->frames);"""
    text, c = replace_unique(text, "f43_01_worker_exit_flash_off", old_worker_exit, new_worker_exit, "camera_device.c:worker_exit_flash")
    changed |= c

    old_stop = """\tif (s->torch_sync && s->recording) {
\t\ts->recording = false;
\t\tmovie_light(s, 0);
\t}
\treturn 0;"""
    new_stop = """\tif (vayu_f43_stream_stop_needs_torch_off(s->torch_level, s->flash_active)) { /* f43_01_stop_torch_off */
\t\ts->recording = false;
\t\t(void)torch_flash_set(s, 0, 0);
\t\ts->torch_level = 0;
\t\ts->flash_active = false;
\t\ts->flash_off_at = 0;
\t}
\tpthread_mutex_lock(&vayu_f43_torch_io_lock);
\tif (s->torch >= 0) {
\t\tclose(s->torch);
\t\ts->torch = -1;
\t}
\tpthread_mutex_unlock(&vayu_f43_torch_io_lock);
\treturn 0;"""
    text, c = replace_unique(text, "f43_01_stop_torch_off", old_stop, new_stop, "camera_device.c:stream_stop_locked")
    changed |= c

    return text, changed


# ============================================================================================
# 4. inject_media.c
# ============================================================================================
def patch_inject_media_c(text: str) -> tuple[str, bool]:
    changed = False

    # 4a. Include cam_flash_f43_logic.h
    old_hdr = '#include "cam_05x_f42_logic.h" /* f42_02_inject_media_hdr */'
    new_hdr = (
        '#include "cam_05x_f42_logic.h" /* f42_02_inject_media_hdr */\n'
        '#include "cam_flash_f43_logic.h" /* f43_01_inject_media_hdr */'
    )
    text, c = replace_unique(text, "f43_01_inject_media_hdr", old_hdr, new_hdr, "inject_media.c:hdr")
    changed |= c

    # 4b. Lazy-open /dev/hakios-torch in shared_vendor() if node appeared after mediaserverd start
    old_shared_vendor = """\tfor (size_t i = 0; torch >= 0 && i < sizeof(flashlight_code) / sizeof(flashlight_code[0]); i++) {"""
    new_shared_vendor = """\tif (torch < 0 && access("/dev/hakios-torch", F_OK) == 0) { /* f43_01_lazy_torch_open */
\t\ttorch = open("/dev/hakios-torch", O_RDWR);
\t\tif (torch >= 0 && vendor_class == Nil) {
\t\t\tflashlight_classes();
\t\t\tsay("hakios: mediaserverd: lazy-opened /dev/hakios-torch for FigFlashlight\\n");
\t\t}
\t}
\tfor (size_t i = 0; torch >= 0 && i < sizeof(flashlight_code) / sizeof(flashlight_code[0]); i++) {"""
    text, c = replace_unique(text, "f43_01_lazy_torch_open", old_shared_vendor, new_shared_vendor, "inject_media.c:lazy_torch")
    changed |= c

    # 4c. Extend FigCaptureSourceBackings sourceInfoDictionaries for FlashAvailable/TorchAvailable + AVFlashlight hook
    old_fcs_state = """/* f42_02_fcs_source_info_hook */
static bool vayu_f42_fcs_fix;
static IMP original_fcs_source_info_dicts;"""
    new_fcs_state = """/* f42_02_fcs_source_info_hook + f43_01_media_flash */
static bool vayu_f42_fcs_fix;
static bool vayu_f43_cam_flash;
static IMP original_fcs_source_info_dicts;
static IMP original_avflashlight_has;

static BOOL
vayu_f43_avflashlight_has(id self, SEL selector)
{
\tif (access("/dev/hakios-torch", F_OK) == 0) {
\t\treturn YES;
\t}
\treturn original_avflashlight_has != NULL ?
\t    ((BOOL (*)(id, SEL))original_avflashlight_has)(self, selector) : NO;
}

static void
vayu_f43_patch_fcs_flash_attrs(CFMutableDictionaryRef attrs)
{
\tCFDictionarySetValue(attrs, CFSTR("FlashAvailable"), kCFBooleanTrue);
\tCFDictionarySetValue(attrs, CFSTR("TorchAvailable"), kCFBooleanTrue);
\tCFDictionarySetValue(attrs, CFSTR("HasFlash"), kCFBooleanTrue);
\tCFDictionarySetValue(attrs, CFSTR("HasTorch"), kCFBooleanTrue);
}"""
    text, c = replace_unique(text, "f43_01_media_flash", old_fcs_state, new_fcs_state, "inject_media.c:fcs_state")
    changed |= c

    old_fcs_body = """static id
vayu_f42_fcs_source_info_dicts(id self, SEL selector)
{
\tstatic bool logged_once;
\tid orig = original_fcs_source_info_dicts != NULL ?
\t    ((id (*)(id, SEL))original_fcs_source_info_dicts)(self, selector) : nil;
\tif (!vayu_f42_fcs_fix || orig == nil || CFGetTypeID((CFTypeRef)orig) != CFArrayGetTypeID()) {
\t\treturn orig;
\t}
\tCFArrayRef arr = (CFArrayRef)orig;
\tCFIndex cnt = CFArrayGetCount(arr);
\tCFMutableArrayRef out = CFArrayCreateMutableCopy(NULL, cnt, arr);
\tif (out == NULL) return orig;
\tunsigned patched = 0;

\tfor (CFIndex i = 0; i < cnt; i++) {
\t\tCFTypeRef item = CFArrayGetValueAtIndex(arr, i);
\t\tif (item == NULL || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
\t\tCFDictionaryRef d = (CFDictionaryRef)item;
\t\tCFTypeRef sub = CFDictionaryGetValue(d, CFSTR("Attributes"));
\t\tCFDictionaryRef ad = (sub != NULL && CFGetTypeID(sub) == CFDictionaryGetTypeID()) ?
\t\t    (CFDictionaryRef)sub : d;
\t\tCFTypeRef uid_ref = CFDictionaryGetValue(d, CFSTR("UniqueID"));
\t\tif (uid_ref == NULL) uid_ref = CFDictionaryGetValue(ad, CFSTR("UniqueID"));
\t\tCFTypeRef dt_ref = CFDictionaryGetValue(ad, CFSTR("DeviceType"));
\t\tif (dt_ref == NULL) dt_ref = CFDictionaryGetValue(d, CFSTR("DeviceType"));
\t\tchar ubuf[128] = "";
\t\tint dt_val = -1;
\t\tif (uid_ref != NULL && CFGetTypeID(uid_ref) == CFStringGetTypeID()) {
\t\t\t(void)CFStringGetCString((CFStringRef)uid_ref, ubuf, sizeof(ubuf), kCFStringEncodingUTF8);
\t\t}
\t\tif (dt_ref != NULL && CFGetTypeID(dt_ref) == CFNumberGetTypeID()) {
\t\t\t(void)CFNumberGetValue((CFNumberRef)dt_ref, kCFNumberIntType, &dt_val);
\t\t}
\t\tif (!logged_once && (ubuf[0] != '\\0' || dt_val >= 0)) {
\t\t\tsay("hakios: mediaserverd: f42 sourceInfo[%ld]: uid=%s devType=%d\\n",
\t\t\t    (long)i, ubuf[0] ? ubuf : "?", dt_val);
\t\t}
\t\tif (vayu_f42_is_dualwide_fcs_dict(ubuf, dt_val)) {
\t\t\tCFMutableDictionaryRef dm = CFDictionaryCreateMutableCopy(NULL, 0, d);
\t\t\tif (dm != NULL) {
\t\t\t\tif (ad != d) {
\t\t\t\t\tCFMutableDictionaryRef am = CFDictionaryCreateMutableCopy(NULL, 0, ad);
\t\t\t\t\tif (am != NULL) {
\t\t\t\t\t\tvayu_f42_patch_fcs_attrs(am);
\t\t\t\t\t\tCFDictionarySetValue(dm, CFSTR("Attributes"), am);
\t\t\t\t\t\tCFRelease(am);
\t\t\t\t\t}
\t\t\t\t} else {
\t\t\t\t\tvayu_f42_patch_fcs_attrs(dm);
\t\t\t\t}
\t\t\t\tCFArraySetValueAtIndex(out, i, dm);
\t\t\t\tCFRelease(dm);
\t\t\t\tpatched++;
\t\t\t}
\t\t}
\t}
\tif (!logged_once) {
\t\tlogged_once = true;
\t\tsay("hakios: mediaserverd: f42 patched %u/%ld DualWide FigCaptureSourceBackings entries (BravoSwitchOver=@[@2], DeviceType=8)\\n",
\t\t    patched, (long)cnt);
\t}
\tif (patched == 0) {
\t\tCFRelease(out);
\t\treturn orig;
\t}
\treturn ((id (*)(id, SEL))objc_msgSend)((id)out, sel_registerName("autorelease"));
}"""
    new_fcs_body = """static id
vayu_f42_fcs_source_info_dicts(id self, SEL selector) /* f43_01_fcs_flash_body */
{
\tstatic bool logged_once;
\tid orig = original_fcs_source_info_dicts != NULL ?
\t    ((id (*)(id, SEL))original_fcs_source_info_dicts)(self, selector) : nil;
\tbool want_flash = vayu_f43_cam_flash && (access("/dev/hakios-torch", F_OK) == 0);
\tif ((!vayu_f42_fcs_fix && !want_flash) || orig == nil || CFGetTypeID((CFTypeRef)orig) != CFArrayGetTypeID()) {
\t\treturn orig;
\t}
\tCFArrayRef arr = (CFArrayRef)orig;
\tCFIndex cnt = CFArrayGetCount(arr);
\tCFMutableArrayRef out = CFArrayCreateMutableCopy(NULL, cnt, arr);
\tif (out == NULL) return orig;
\tunsigned patched = 0, flash_patched = 0;

\tfor (CFIndex i = 0; i < cnt; i++) {
\t\tCFTypeRef item = CFArrayGetValueAtIndex(arr, i);
\t\tif (item == NULL || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
\t\tCFDictionaryRef d = (CFDictionaryRef)item;
\t\tCFTypeRef sub = CFDictionaryGetValue(d, CFSTR("Attributes"));
\t\tCFDictionaryRef ad = (sub != NULL && CFGetTypeID(sub) == CFDictionaryGetTypeID()) ?
\t\t    (CFDictionaryRef)sub : d;
\t\tCFTypeRef uid_ref = CFDictionaryGetValue(d, CFSTR("UniqueID"));
\t\tif (uid_ref == NULL) uid_ref = CFDictionaryGetValue(ad, CFSTR("UniqueID"));
\t\tCFTypeRef dt_ref = CFDictionaryGetValue(ad, CFSTR("DeviceType"));
\t\tif (dt_ref == NULL) dt_ref = CFDictionaryGetValue(d, CFSTR("DeviceType"));
\t\tCFTypeRef pos_ref = CFDictionaryGetValue(ad, CFSTR("Position"));
\t\tif (pos_ref == NULL) pos_ref = CFDictionaryGetValue(d, CFSTR("Position"));
\t\tchar ubuf[128] = "";
\t\tint dt_val = -1, pos_val = 0;
\t\tif (uid_ref != NULL && CFGetTypeID(uid_ref) == CFStringGetTypeID()) {
\t\t\t(void)CFStringGetCString((CFStringRef)uid_ref, ubuf, sizeof(ubuf), kCFStringEncodingUTF8);
\t\t}
\t\tif (dt_ref != NULL && CFGetTypeID(dt_ref) == CFNumberGetTypeID()) {
\t\t\t(void)CFNumberGetValue((CFNumberRef)dt_ref, kCFNumberIntType, &dt_val);
\t\t}
\t\tif (pos_ref != NULL && CFGetTypeID(pos_ref) == CFNumberGetTypeID()) {
\t\t\t(void)CFNumberGetValue((CFNumberRef)pos_ref, kCFNumberIntType, &pos_val);
\t\t}
\t\tif (!logged_once && (ubuf[0] != '\\0' || dt_val >= 0)) {
\t\t\tsay("hakios: mediaserverd: f43 sourceInfo[%ld]: uid=%s devType=%d pos=%d\\n",
\t\t\t    (long)i, ubuf[0] ? ubuf : "?", dt_val, pos_val);
\t\t}
\t\tbool do_dw = vayu_f42_fcs_fix && vayu_f42_is_dualwide_fcs_dict(ubuf, dt_val);
\t\tbool do_fl = want_flash && vayu_f43_is_rear_fcs_source(ubuf, pos_val);
\t\tif (do_dw || do_fl) {
\t\t\tCFMutableDictionaryRef dm = CFDictionaryCreateMutableCopy(NULL, 0, d);
\t\t\tif (dm != NULL) {
\t\t\t\tif (ad != d) {
\t\t\t\t\tCFMutableDictionaryRef am = CFDictionaryCreateMutableCopy(NULL, 0, ad);
\t\t\t\t\tif (am != NULL) {
\t\t\t\t\t\tif (do_dw) vayu_f42_patch_fcs_attrs(am);
\t\t\t\t\t\tif (do_fl) vayu_f43_patch_fcs_flash_attrs(am);
\t\t\t\t\t\tCFDictionarySetValue(dm, CFSTR("Attributes"), am);
\t\t\t\t\t\tCFRelease(am);
\t\t\t\t\t}
\t\t\t\t} else {
\t\t\t\t\tif (do_dw) vayu_f42_patch_fcs_attrs(dm);
\t\t\t\t\tif (do_fl) vayu_f43_patch_fcs_flash_attrs(dm);
\t\t\t\t}
\t\t\t\tCFArraySetValueAtIndex(out, i, dm);
\t\t\t\tCFRelease(dm);
\t\t\t\tif (do_dw) patched++;
\t\t\t\tif (do_fl) flash_patched++;
\t\t\t}
\t\t}
\t}
\tif (!logged_once) {
\t\tlogged_once = true;
\t\tsay("hakios: mediaserverd: f43 patched FigCaptureSourceBackings dualwide=%u flash=%u of %ld\\n",
\t\t    patched, flash_patched, (long)cnt);
\t}
\tif (patched == 0 && flash_patched == 0) {
\t\tCFRelease(out);
\t\treturn orig;
\t}
\treturn ((id (*)(id, SEL))objc_msgSend)((id)out, sel_registerName("autorelease"));
}"""
    text, c = replace_unique(text, "f43_01_fcs_flash_body", old_fcs_body, new_fcs_body, "inject_media.c:fcs_body")
    changed |= c

    # 4d. Register +[AVFlashlight hasFlashlight] in replacements[]
    old_repl = """\t/* f42_02_fcs_repl */
\t{ "FigCaptureSourceBackings", "sourceInfoDictionaries", 0, (IMP)vayu_f42_fcs_source_info_dicts,
\t  &original_fcs_source_info_dicts, true, false, false, false },"""
    new_repl = """\t/* f42_02_fcs_repl + f43_01_avfl_repl */
\t{ "FigCaptureSourceBackings", "sourceInfoDictionaries", 0, (IMP)vayu_f42_fcs_source_info_dicts,
\t  &original_fcs_source_info_dicts, true, false, false, false },
\t{ "AVFlashlight", "hasFlashlight", 0, (IMP)vayu_f43_avflashlight_has,
\t  &original_avflashlight_has, false, false, false, false },"""
    text, c = replace_unique(text, "f43_01_avfl_repl", old_repl, new_repl, "inject_media.c:avfl_repl")
    changed |= c

    # 4e. Parse vayu_cam_flash=1 in hakios_media_init()
    old_media_boot = """\t\t{ /* f42_02_media_bootargs */
\t\t\tstruct vayu_cam_05x_f42_cfg f42m;
\t\t\tvayu_cam_05x_f42_cfg_parse(arguments, &f42m);
\t\t\tvayu_f42_fcs_fix = f42m.fcs_attr_fix;
\t\t\tif (vayu_f42_fcs_fix) {
\t\t\t\tsay("hakios: mediaserverd: f42 DualWide FigCaptureSource attributes active (BravoSwitchOver=@[@2], DeviceType=8)\\n");
\t\t\t}
\t\t}"""
    new_media_boot = """\t\t{ /* f42_02_media_bootargs + f43_01_media_bootargs */
\t\t\tstruct vayu_cam_05x_f42_cfg f42m;
\t\t\tstruct vayu_cam_f43_cfg f43m;
\t\t\tvayu_cam_05x_f42_cfg_parse(arguments, &f42m);
\t\t\tvayu_cam_f43_cfg_parse(arguments, &f43m);
\t\t\tvayu_f42_fcs_fix = f42m.fcs_attr_fix;
\t\t\tvayu_f43_cam_flash = f43m.cam_flash;
\t\t\tif (vayu_f42_fcs_fix) {
\t\t\t\tsay("hakios: mediaserverd: f42 DualWide FigCaptureSource attributes active (BravoSwitchOver=@[@2], DeviceType=8)\\n");
\t\t\t}
\t\t\tif (vayu_f43_cam_flash) {
\t\t\t\tsay("hakios: mediaserverd: f43 native PM8150L Flash/Torch attributes active (vayu_cam_flash=1)\\n");
\t\t\t}
\t\t}"""
    text, c = replace_unique(text, "f43_01_media_bootargs", old_media_boot, new_media_boot, "inject_media.c:media_boot")
    changed |= c

    return text, changed


# ============================================================================================
# 5. camera_isp.c (Bug 3: AE dark-frame collapse fix)
# ============================================================================================
def patch_camera_isp_c(text: str) -> tuple[str, bool]:
    changed = False
    old_ae = """\tisp->mode_jump = false;
\tif (!(want > 0)) {
\t\twant = 4;                       /* (a black frame: the shortest exposure) */
\t} else if (want > 4e9) {"""
    new_ae = """\tisp->mode_jump = false;
\tif (!isfinite(want) || want <= 0) { /* f43_01_ae_dark_fix */
\t\twant = (double)fast;            /* keep full frame-rate exposure on dark/NaN frames */
\t} else if (want > 4e9) {"""
    text, c = replace_unique(text, "f43_01_ae_dark_fix", old_ae, new_ae, "camera_isp.c:ae_dark_fix")
    changed |= c
    return text, changed


# ============================================================================================
# 6. vayu_cam_check.m (Bug 4: Real Optical Flash Photo Capture + RGB PPM Dump)
# ============================================================================================
def patch_vayu_cam_check_m(text: str) -> tuple[str, bool]:
    changed = False

    # 6a. Includes + signal-safe torch helper
    old_inc = """#include <mach/mach_time.h>
#include <unistd.h>
#include "camera_isp.h" """.rstrip()
    new_inc = """#include <mach/mach_time.h>
#include <signal.h>
#include <unistd.h>
#include "camera_isp.h"
#include "hakios.torch.h" /* f43_01_cam_check_hdr */
#include "cam_flash_f43_logic.h"

static volatile sig_atomic_t vayu_f43_torch_fd = -1;

static void
vayu_f43_torch_off_raw(void)
{
\tint fd = (int)vayu_f43_torch_fd;
\tif (fd >= 0) {
\t\tvayu_f43_torch_fd = -1;
\t\tstruct hakios_torch_sync off = { .level = 0u, .hold_ms = 0u, .stamp = 0ULL };
\t\tuint32_t zero = 0u;
\t\tif (ioctl(fd, HAKIOS_TORCH_SYNC, &off) != 0) {
\t\t\t(void)write(fd, &zero, sizeof(zero));
\t\t}
\t\tclose(fd);
\t}
}

static void
vayu_f43_torch_atexit(void)
{
\tvayu_f43_torch_off_raw();
}

static void
vayu_f43_torch_sig_handler(int sig)
{
\tvayu_f43_torch_off_raw();
\tsignal(sig, SIG_DFL);
\traise(sig);
}

static bool
vayu_f43_torch_open_guarded(void)
{
\tstatic bool handlers_installed;
\tif (!handlers_installed) {
\t\tstruct sigaction sa;
\t\tmemset(&sa, 0, sizeof(sa));
\t\tsa.sa_handler = vayu_f43_torch_sig_handler;
\t\tsigemptyset(&sa.sa_mask);
\t\tsigaction(SIGINT, &sa, NULL);
\t\tsigaction(SIGTERM, &sa, NULL);
\t\tatexit(vayu_f43_torch_atexit);
\t\thandlers_installed = true;
\t}
\tif (vayu_f43_torch_fd < 0) {
\t\tint fd = open(HAKIOS_TORCH_DEVICE, O_RDWR);
\t\tif (fd < 0) {
\t\t\tprintf("vayu_cam_check: cannot open %s: %s\\n", HAKIOS_TORCH_DEVICE, strerror(errno));
\t\t\treturn false;
\t\t}
\t\tvayu_f43_torch_fd = fd;
\t}
\treturn true;
}

static bool
vayu_f43_torch_pulse(uint32_t permille, uint32_t hold_ms)
{
\tint fd = (int)vayu_f43_torch_fd;
\tuint32_t lvl = vayu_f43_clamp_flash_permille(permille);
\tstruct hakios_torch_sync sync = {
\t\t.level = lvl,
\t\t.hold_ms = lvl != 0u ? hold_ms : 0u,
\t\t.stamp = 0ULL,
\t};
\tif (fd < 0) {
\t\treturn false;
\t}
\tif (ioctl(fd, HAKIOS_TORCH_SYNC, &sync) == 0) {
\t\tprintf("vayu_cam_check: torch HAKIOS_TORCH_SYNC level=%u hold_ms=%u OK\\n", lvl, sync.hold_ms);
\t\treturn true;
\t}
\tif (errno == ENOTTY) {
\t\tif (write(fd, &lvl, sizeof(lvl)) == (ssize_t)sizeof(lvl)) {
\t\t\tprintf("vayu_cam_check: torch write(%u) fallback OK (ENOTTY)\\n", lvl);
\t\t\treturn true;
\t\t}
\t}
\tprintf("vayu_cam_check: torch level=%u FAILED (%s)\\n", lvl, strerror(errno));
\treturn false;
}"""
    text, c = replace_unique(text, "f43_01_cam_check_hdr", old_inc, new_inc, "vayu_cam_check.m:hdr")
    changed |= c

    # 6b. Upgrade run_phase() to support PPM dump + green_mean_out + fix nread typo
    old_run_sig = """static bool
run_phase(int device, unsigned sensor, unsigned mode, bool stills, uint32_t frames, bool hdr_on, bool beauty,
    bool vayu)
{
\tstruct hakios_camera_frame head, *f;
\tstruct isp isp;
\tstruct phase_stats st;
\tuint8_t *buffer = NULL, *picture = NULL, *uv = NULL;
\tsize_t bytes = 0, pic_bytes = 0;
\tuint64_t started;
\tbool ok = true;
\tssize_t r;"""
    new_run_sig = """static bool
run_phase(int device, unsigned sensor, unsigned mode, bool stills, uint32_t frames, bool hdr_on, bool beauty,
    bool vayu, const char *ppm_path, double *green_mean_out) /* f43_01_run_phase_ppm */
{
\tstruct hakios_camera_frame head, *f;
\tstruct isp isp;
\tstruct phase_stats st;
\tuint8_t *buffer = NULL, *picture = NULL, *uv = NULL;
\tsize_t bytes = 0, pic_bytes = 0;
\tuint32_t last_pic_w = 0, last_pic_h = 0;
\tuint64_t started;
\tbool ok = true;
\tssize_t r;"""
    text, c = replace_unique(text, "f43_01_run_phase_ppm", old_run_sig, new_run_sig, "vayu_cam_check.m:run_sig")
    changed |= c

    old_nread_bug = """\t\tif (read == 0) {
\t\t\tisp_hdr_stack_free(stack);
\t\t\tbreak;
\t\t}"""
    new_nread_bug = """\t\tif (nread == 0) { /* f43_01_nread_fix */
\t\t\tisp_hdr_stack_free(stack);
\t\t\tbreak;
\t\t}"""
    text, c = replace_unique(text, "f43_01_nread_fix", old_nread_bug, new_nread_bug, "vayu_cam_check.m:nread_fix")
    changed |= c

    old_pic_print = """\t\t\t\tprintf("vayu_cam_check: frame %llu of %u: R %.1f G %.1f B %.1f above black %u, 1 %% above "
\t\t\t\t    "%.0f; sharpness %.4f (green %.0f); the %ux%u picture: mean %.1f, brightest %u; "
\t\t\t\t    "exposure %.2f ms, gain %.2fx%s\\n", f->sequence, frames, s.mean[0], s.mean[1], s.mean[2],
\t\t\t\t    f->black, s.bright, sharp, level, w, h, picture_mean, picture_bright,
\t\t\t\t    f->exposure_lines * (double)f->line_ns / 1e6, (double)f->gain / f->gain_unity,
\t\t\t\t    read > 1 ? " (a bracket's reference)" : "");"""
    new_pic_print = """\t\t\t\tlast_pic_w = w; /* f43_01_save_last_dims */
\t\t\t\tlast_pic_h = h;
\t\t\t\tprintf("vayu_cam_check: frame %llu of %u: R %.1f G %.1f B %.1f above black %u, 1 %% above "
\t\t\t\t    "%.0f; sharpness %.4f (green %.0f); the %ux%u picture: mean %.1f, brightest %u; "
\t\t\t\t    "exposure %.2f ms, gain %.2fx%s\\n", f->sequence, frames, s.mean[0], s.mean[1], s.mean[2],
\t\t\t\t    f->black, s.bright, sharp, level, w, h, picture_mean, picture_bright,
\t\t\t\t    f->exposure_lines * (double)f->line_ns / 1e6, (double)f->gain / f->gain_unity,
\t\t\t\t    nread > 1 ? " (a bracket's reference)" : "");"""
    text, c = replace_unique(text, "f43_01_save_last_dims", old_pic_print, new_pic_print, "vayu_cam_check.m:pic_print")
    changed |= c

    old_done_free = """\tfree(buffer);
\tfree(picture);
\tfree(uv);
\treturn ok;"""
    new_done_free = """\tif (green_mean_out != NULL) { /* f43_01_dump_ppm */
\t\t*green_mean_out = st.frames != 0 ? (st.mean[1] / st.frames) : 0.0;
\t}
\tif (ppm_path != NULL && picture != NULL && uv != NULL && last_pic_w > 0u && last_pic_h > 0u) {
\t\tsize_t wrote = vayu_f43_write_nv12_ppm(ppm_path, picture, last_pic_w, uv, last_pic_w, last_pic_w, last_pic_h);
\t\tif (wrote > 0u) {
\t\t\tprintf("vayu_cam_check: saved RGB PPM %s (%ux%u, %zu bytes)\\n", ppm_path, last_pic_w, last_pic_h, wrote);
\t\t} else {
\t\t\tprintf("vayu_cam_check: FAILED to save RGB PPM %s\\n", ppm_path);
\t\t}
\t}
\tfree(buffer);
\tfree(picture);
\tfree(uv);
\treturn ok;"""
    text, c = replace_unique(text, "f43_01_dump_ppm", old_done_free, new_done_free, "vayu_cam_check.m:dump_ppm")
    changed |= c

    # 6c. Upgrade main() for `flash` / `-f` and `save` / `-s` phases + optical delta + PPM paths
    old_main = """int
main(int argc, char **argv)
{
\tchar arguments[4096];
\tuint32_t frames;
\tbool vayu_uw, af2, hdr_on, beauty, focus, vayu, wide0 = true, wide1 = true, front = true, uw = false;
\tconst char *phases = "all";
\tint device, failures = 0;

\tread_boot_args(arguments, sizeof(arguments));
\tvayu = strstr(arguments, "vayu_camera=") != NULL;
\tframes = boot_arg_num(arguments, "vayu_cam_check_frames=", 12);
\tif (argc > 1) {
\t\tframes = (uint32_t)strtoul(argv[1], NULL, 10);
\t}
\tif (argc > 2) {
\t\tphases = argv[2];
\t}
\tif (frames == 0 || frames > 240) {
\t\tprintf("vayu_cam_check: %u frames is not 1..240\\n", frames);
\t\treturn 2;
\t}
\tvayu_uw = boot_arg_num(arguments, "vayu_cam_uw=", 0) != 0;
\taf2 = boot_arg_num(arguments, "vayu_cam_af2=", 0) != 0;
\thdr_on = boot_arg_num(arguments, "cam_hdr=", 0) != 0;
\tbeauty = boot_arg_num(arguments, "cam_beauty=", 0) != 0;
\tfocus = boot_arg_num(arguments, "vayu_cam_check_focus=", 0) != 0;
\tif (strcmp(phases, "wide0") == 0) {
\t\twide1 = front = false;
\t} else if (strcmp(phases, "wide1") == 0) {
\t\twide0 = front = false;
\t} else if (strcmp(phases, "front") == 0) {
\t\twide0 = wide1 = false;
\t} else if (strcmp(phases, "uw") == 0) {
\t\twide0 = wide1 = front = false;
\t\tuw = vayu_uw;
\t} else if (strcmp(phases, "all") != 0) {
\t\tprintf("vayu_cam_check: %s is not wide0, wide1, front, uw or all\\n", phases);
\t\treturn 2;
\t} else {
\t\tuw = vayu_uw;
\t}
\tif (!uw && strcmp(phases, "uw") == 0) {
\t\tprintf("vayu_cam_check: the ultrawide camera is the kernel's vayu_cam_uw=1: no phase for it\\n");
\t\treturn 2;
\t}
\tprintf("vayu_cam_check: %u frame(s) a phase; the kernel's boot arguments: vayu_camera=%s, vayu_cam_uw=%u, "
\t    "vayu_cam_af2=%u, cam_beauty=%u, cam_hdr=%u, vayu_cam_check_focus=%u\\n", frames, vayu ? "set" : "not set",
\t    vayu_uw, af2, beauty, hdr_on, focus);
\tdevice = open(HAKIOS_CAMERA_DEVICE, O_RDWR);
\tif (device < 0) {
\t\tperror("vayu_cam_check: " HAKIOS_CAMERA_DEVICE);
\t\treturn 1;
\t}
\tif (wide0 && !run_phase(device, 1, 0, false, frames, false, beauty, vayu)) {
\t\tfailures++;
\t}
\tif (wide1 && !run_phase(device, 1, 1, true, frames, hdr_on, beauty, vayu)) {
\t\tfailures++;
\t}
\tif (wide1 && focus) {
\t\tif (af2) {
\t\t\tprintf("vayu_cam_check: vayu_cam_af2=1: the kernel sweeps the lens itself; its \\"af2: sample\\" "
\t\t\t    "lines are the curve, and the lens is left to it\\n");
\t\t} else if (!focus_sweep(device, frames)) {
\t\t\tfailures++;
\t\t}
\t}
\tif (front && !run_phase(device, 2, 0, false, frames, false, beauty, vayu)) {
\t\tfailures++;
\t}
\tif (uw && !run_phase(device, 3, 0, false, frames, false, beauty, vayu)) {
\t\tfailures++;
\t}
\tclose(device);
\tprintf("vayu_cam_check: %s (%d phase(s) failed)\\n",
\t    failures == 0 ? "every phase gave its frames" : "a phase did not give its frames", failures);
\treturn failures == 0 ? 0 : 1;
}"""
    new_main = """int
main(int argc, char **argv) /* f43_01_cam_check_flash_main */
{
\tchar arguments[4096];
\tuint32_t frames;
\tbool vayu_uw, af2, hdr_on, beauty, focus, vayu, wide0 = true, wide1 = true, front = true, uw = false;
\tbool flash_mode = false, save_ppm = false;
\tconst char *phases = "all";
\tint device, failures = 0;

\tread_boot_args(arguments, sizeof(arguments));
\tvayu = strstr(arguments, "vayu_camera=") != NULL;
\tframes = boot_arg_num(arguments, "vayu_cam_check_frames=", 12);
\tfor (int i = 1; i < argc; i++) {
\t\tif (strcmp(argv[i], "-f") == 0 || strcmp(argv[i], "flash") == 0) {
\t\t\tflash_mode = true;
\t\t\tsave_ppm = true;
\t\t\tphases = "flash";
\t\t} else if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "save") == 0) {
\t\t\tsave_ppm = true;
\t\t} else if (argv[i][0] >= '0' && argv[i][0] <= '9') {
\t\t\tframes = (uint32_t)strtoul(argv[i], NULL, 10);
\t\t} else {
\t\t\tphases = argv[i];
\t\t}
\t}
\tif (frames == 0 || frames > 240) {
\t\tprintf("vayu_cam_check: %u frames is not 1..240\\n", frames);
\t\treturn 2;
\t}
\tvayu_uw = boot_arg_num(arguments, "vayu_cam_uw=", 0) != 0 || boot_arg_num(arguments, "vayu_cam_05x=", 0) != 0;
\taf2 = boot_arg_num(arguments, "vayu_cam_af2=", 0) != 0;
\thdr_on = boot_arg_num(arguments, "cam_hdr=", 0) != 0;
\tbeauty = boot_arg_num(arguments, "cam_beauty=", 0) != 0;
\tfocus = boot_arg_num(arguments, "vayu_cam_check_focus=", 0) != 0;
\tif (strcmp(phases, "wide0") == 0) {
\t\twide1 = front = false;
\t} else if (strcmp(phases, "wide1") == 0) {
\t\twide0 = front = false;
\t} else if (strcmp(phases, "front") == 0) {
\t\twide0 = wide1 = false;
\t} else if (strcmp(phases, "uw") == 0) {
\t\twide0 = wide1 = front = false;
\t\tuw = vayu_uw;
\t} else if (strcmp(phases, "flash") == 0) {
\t\tflash_mode = true;
\t\tsave_ppm = true;
\t\tuw = vayu_uw;
\t} else if (strcmp(phases, "all") != 0) {
\t\tprintf("vayu_cam_check: %s is not wide0, wide1, front, uw, flash, save or all\\n", phases);
\t\treturn 2;
\t} else {
\t\tuw = vayu_uw;
\t}
\tif (!uw && strcmp(phases, "uw") == 0) {
\t\tprintf("vayu_cam_check: the ultrawide camera is the kernel's vayu_cam_uw=1: no phase for it\\n");
\t\treturn 2;
\t}
\tprintf("vayu_cam_check: %u frame(s) a phase (flash=%u save_ppm=%u); the kernel's boot arguments: vayu_camera=%s, vayu_cam_uw=%u, "
\t    "vayu_cam_af2=%u, cam_beauty=%u, cam_hdr=%u, vayu_cam_check_focus=%u\\n", frames,
\t    flash_mode ? 1u : 0u, save_ppm ? 1u : 0u, vayu ? "set" : "not set",
\t    vayu_uw, af2, beauty, hdr_on, focus);
\tdevice = open(HAKIOS_CAMERA_DEVICE, O_RDWR);
\tif (device < 0) {
\t\tperror("vayu_cam_check: " HAKIOS_CAMERA_DEVICE);
\t\treturn 1;
\t}
\tif (flash_mode) {
\t\tdouble dark_g = 0.0, lit_wide0_g = 0.0, lit_wide1_g = 0.0, lit_uw_g = 0.0, front_g = 0.0;
\t\tbool torch_ok = vayu_f43_torch_open_guarded();
\t\tprintf("vayu_cam_check: [flash] measuring dark baseline on wide0 (torch OFF)...\\n");
\t\t(void)run_phase(device, 1, 0, false, frames < 3u ? frames : 3u, false, beauty, vayu,
\t\t    "/private/var/tmp/vayu_cam_dark_baseline.ppm", &dark_g);
\t\tprintf("vayu_cam_check: [flash] dark baseline G=%.1f\\n", dark_g);
\t\tif (torch_ok) {
\t\t\t(void)vayu_f43_torch_pulse(VAYU_F43_CHECK_TORCH_PERMILLE, VAYU_F43_CHECK_TORCH_HOLD_MS);
\t\t\tusleep(80000);
\t\t}
\t\tif (!run_phase(device, 1, 0, false, frames, false, beauty, vayu,
\t\t    "/private/var/tmp/vayu_cam_wide0.ppm", &lit_wide0_g)) {
\t\t\tfailures++;
\t\t}
\t\tif (torch_ok) {
\t\t\t(void)vayu_f43_torch_pulse(VAYU_F43_CHECK_TORCH_PERMILLE, VAYU_F43_CHECK_TORCH_HOLD_MS);
\t\t}
\t\tif (!run_phase(device, 1, 1, true, frames, hdr_on, beauty, vayu,
\t\t    "/private/var/tmp/vayu_cam_wide1.ppm", &lit_wide1_g)) {
\t\t\tfailures++;
\t\t}
\t\tif (uw) {
\t\t\tif (torch_ok) {
\t\t\t\t(void)vayu_f43_torch_pulse(VAYU_F43_CHECK_TORCH_PERMILLE, VAYU_F43_CHECK_TORCH_HOLD_MS);
\t\t\t}
\t\t\tif (!run_phase(device, 3, 0, false, frames, false, beauty, vayu,
\t\t\t    "/private/var/tmp/vayu_cam_uw.ppm", &lit_uw_g)) {
\t\t\t\tfailures++;
\t\t\t}
\t\t}
\t\t/* Unconditionally turn torch OFF before front sensor capture */
\t\tvayu_f43_torch_off_raw();
\t\tprintf("vayu_cam_check: [flash] torch OFF; optical G delta: dark=%.1f -> wide0=%.1f (dG=%+.1f) wide1=%.1f uw=%.1f\\n",
\t\t    dark_g, lit_wide0_g, lit_wide0_g - dark_g, lit_wide1_g, lit_uw_g);
\t\tif (!run_phase(device, 2, 0, false, frames, false, beauty, vayu,
\t\t    "/private/var/tmp/vayu_cam_front.ppm", &front_g)) {
\t\t\tfailures++;
\t\t}
\t\tprintf("vayu_cam_check: [flash] front (torch OFF) G=%.1f\\n", front_g);
\t} else {
\t\tif (wide0 && !run_phase(device, 1, 0, false, frames, false, beauty, vayu,
\t\t    save_ppm ? "/private/var/tmp/vayu_cam_wide0.ppm" : NULL, NULL)) {
\t\t\tfailures++;
\t\t}
\t\tif (wide1 && !run_phase(device, 1, 1, true, frames, hdr_on, beauty, vayu,
\t\t    save_ppm ? "/private/var/tmp/vayu_cam_wide1.ppm" : NULL, NULL)) {
\t\t\tfailures++;
\t\t}
\t\tif (wide1 && focus) {
\t\t\tif (af2) {
\t\t\t\tprintf("vayu_cam_check: vayu_cam_af2=1: the kernel sweeps the lens itself; its \\"af2: sample\\" "
\t\t\t\t    "lines are the curve, and the lens is left to it\\n");
\t\t\t} else if (!focus_sweep(device, frames)) {
\t\t\t\tfailures++;
\t\t\t}
\t\t}
\t\tif (front && !run_phase(device, 2, 0, false, frames, false, beauty, vayu,
\t\t    save_ppm ? "/private/var/tmp/vayu_cam_front.ppm" : NULL, NULL)) {
\t\t\tfailures++;
\t\t}
\t\tif (uw && !run_phase(device, 3, 0, false, frames, false, beauty, vayu,
\t\t    save_ppm ? "/private/var/tmp/vayu_cam_uw.ppm" : NULL, NULL)) {
\t\t\tfailures++;
\t\t}
\t}
\tclose(device);
\tprintf("vayu_cam_check: %s (%d phase(s) failed)\\n",
\t    failures == 0 ? "every phase gave its frames" : "a phase did not give its frames", failures);
\treturn failures == 0 ? 0 : 1;
}"""
    text, c = replace_unique(text, "f43_01_cam_check_flash_main", old_main, new_main, "vayu_cam_check.m:main")
    changed |= c

    return text, changed


# ============================================================================================
# 7. init.c (MobileGestalt camera-flash for native AVFlashlight +hasFlashlight system-wide)
# ============================================================================================
def patch_init_c(text: str) -> tuple[str, bool]:
    changed = False
    old_mg = """\t\t\tif (bio_mg != 0) {
\t\t\t\tfor (unsigned i = 0; i < sizeof(bio_keys) / sizeof(bio_keys[0]); i++) {
\t\t\t\t\tchar *const a[] = { "/redwood/bin/mgtool", "setbool", (char *)bio_keys[i][0], (char *)bio_keys[i][1], NULL };
\t\t\t\t\tchar *const e[] = { "PATH=/usr/bin:/bin", NULL };
\t\t\t\t\t{
\t\t\t\t\t\tpid_t mp = fork();
\t\t\t\t\t\tif (mp == 0) { execve(a[0], a, e); _exit(127); }
\t\t\t\t\t\tif (mp > 0) { int mst2 = 0; (void)wait4(mp, &mst2, 0, NULL); }
\t\t\t\t\t}
\t\t\t\t}
\t\t\t}
\t\t}
\t}"""
    new_mg = """\t\t\tif (bio_mg != 0) {
\t\t\t\tfor (unsigned i = 0; i < sizeof(bio_keys) / sizeof(bio_keys[0]); i++) {
\t\t\t\t\tchar *const a[] = { "/redwood/bin/mgtool", "setbool", (char *)bio_keys[i][0], (char *)bio_keys[i][1], NULL };
\t\t\t\t\tchar *const e[] = { "PATH=/usr/bin:/bin", NULL };
\t\t\t\t\t{
\t\t\t\t\t\tpid_t mp = fork();
\t\t\t\t\t\tif (mp == 0) { execve(a[0], a, e); _exit(127); }
\t\t\t\t\t\tif (mp > 0) { int mst2 = 0; (void)wait4(mp, &mst2, 0, NULL); }
\t\t\t\t\t}
\t\t\t\t}
\t\t\t}
\t\t}
\t}
\t/* f43_01_init_flash_mg: native MobileGestalt camera-flash BEFORE launchd when vayu_cam_flash=1 && /dev/hakios-torch */
\t{
\t\tint cam_flash_mg = boot_number("vayu_cam_flash", 0);
\t\tstruct stat fst, mst;
\t\tif (cam_flash_mg != 0 && stat("/dev/hakios-torch", &fst) == 0 && stat("/redwood/bin/mgtool", &mst) == 0) {
\t\t\tstatic const char *const flash_keys[][2] = {
\t\t\t\t{ "camera-flash", "true" },
\t\t\t\t{ "FlashlightCapability", "true" },
\t\t\t};
\t\t\tprintf("\\n-- MobileGestalt flashlight capability (vayu_cam_flash=1, /dev/hakios-torch present) --\\n");
\t\t\tfor (unsigned i = 0; i < sizeof(flash_keys) / sizeof(flash_keys[0]); i++) {
\t\t\t\tchar *const a[] = { "/redwood/bin/mgtool", "setbool", (char *)flash_keys[i][0], (char *)flash_keys[i][1], NULL };
\t\t\t\tchar *const e[] = { "PATH=/usr/bin:/bin", NULL };
\t\t\t\tpid_t mp = fork();
\t\t\t\tif (mp == 0) { execve(a[0], a, e); _exit(127); }
\t\t\t\tif (mp > 0) { int mst2 = 0; (void)wait4(mp, &mst2, 0, NULL); }
\t\t\t}
\t\t}
\t}"""
    text, c = replace_unique(text, "f43_01_init_flash_mg", old_mg, new_mg, "init.c:flash_mg")
    changed |= c
    return text, changed


PATCHES = [
    ("cam_05x_f42_logic.h", patch_cam_05x_f42_logic_h, True),
    ("inject_app.c", patch_inject_app_c, True),
    ("camera_device.c", patch_camera_device_c, True),
    ("inject_media.c", patch_inject_media_c, True),
    ("camera_isp.c", patch_camera_isp_c, True),
    ("vayu_cam_check.m", patch_vayu_cam_check_m, True),
    ("init.c", patch_init_c, False),
]


def main() -> int:
    ap = argparse.ArgumentParser(description="F43-01 iOS 16.5 Camera 0.5x + PM8150L Flash/Torch patcher")
    ap.add_argument("--src-dir", default=DEFAULT_SRC_DIR, help="Path to userland/src directory")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--dry-run", action="store_true", help="Verify anchors and brace balance without writing")
    mode.add_argument("--check", action="store_true", help="Exit 0 iff all patches are already applied")
    mode.add_argument("--apply", action="store_true", help="Apply patches idempotently")
    args = ap.parse_args()

    src_dir = Path(args.src_dir)
    if not src_dir.is_dir():
        print(f"ERROR: src-dir does not exist: {src_dir}", file=sys.stderr)
        return 2

    script_dir = Path(__file__).resolve().parent
    header_src = script_dir / HEADER_NAME
    if not header_src.is_file():
        print(f"ERROR: missing {header_src}", file=sys.stderr)
        return 2
    header_bytes = header_src.read_bytes()
    header_dst = src_dir / HEADER_NAME

    pending = 0
    header_changed = (not header_dst.is_file()) or (sha256_bytes(header_dst.read_bytes()) != sha256_bytes(header_bytes))
    check_c_brace_balance(header_bytes.decode("utf-8"), HEADER_NAME)

    if args.dry_run:
        print(f"[DRY-RUN] {HEADER_NAME}: changed={header_changed} (brace check OK)")
    elif args.check:
        print(f"[CHECK]   {HEADER_NAME}: applied={not header_changed}")
        if header_changed:
            pending += 1
    elif args.apply:
        if header_changed:
            header_dst.write_bytes(header_bytes)
        print(f"[APPLIED] {HEADER_NAME}: changed={header_changed}")

    for fname, fn, required in PATCHES:
        fpath = src_dir / fname
        if not fpath.is_file():
            if required:
                print(f"ERROR: required file missing: {fpath}", file=sys.stderr)
                return 2
            print(f"[SKIP]    {fname}: not present in {src_dir}")
            continue
        orig = fpath.read_text(encoding="utf-8")
        patched, changed = fn(orig)
        check_c_brace_balance(patched, fname)
        if args.dry_run:
            print(f"[DRY-RUN] {fname}: changed={changed} (brace check OK)")
        elif args.check:
            print(f"[CHECK]   {fname}: applied={not changed}")
            if changed:
                pending += 1
        elif args.apply:
            if changed:
                fpath.write_text(patched, encoding="utf-8")
            print(f"[APPLIED] {fname}: changed={changed} (brace check OK)")

    if args.check:
        if pending == 0:
            print("F43-01 CHECK: ALL APPLIED")
            return 0
        print(f"F43-01 CHECK: {pending} file(s) NOT applied")
        return 1

    print("F43-01 DONE: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

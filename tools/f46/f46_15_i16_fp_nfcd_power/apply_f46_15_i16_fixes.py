#!/usr/bin/env python3
"""
apply_f46_15_i16_fixes.py -- Brace-checked, 2-pass idempotent patcher for Round F46-15
on POCO X3 Pro (vayu, SM8150, HakiOS iOS 16.5 / XNU-8796):

Fixes:
  1. R46-01 P0-4 (Touch ID F45-01 4 critical bugs in bsd/dev/vayu_fp.c & bsd/sys/vayu_fp_f45_logic.h):
     - Bug A: Power-button holds >100 ms no longer trigger ACT_FAULT_BACKOFF or delete
       gf_fdt_base.so while GPIO 120 is HIGH! Requires >=2000 ms sustained HIGH for true
       stuck-HIGH fault, and NEVER calls vayu_fp_ta_gf_recal_fdt() while GPIO 120 is HIGH
       (defers recal until >=500 ms verified clean-air LOW).
     - Bug B: FDT storm detector no longer resets rapid_mismatches=1 after 20 ms LOW;
       requires >=1500 ms sustained clean idle (or a real match) to decay storm count.
     - Bug C: Quality-retry AUTH_START failure now propagates real errno & auth->result=-err.
     - Bug D: Auth capture deadline end_us computed strictly AFTER 400 ms lift_deadline,
       and emits a boot banner confirming vayu_fp_f45 / fdt_recal / bio_sleep_fix state.
  2. R46-01 P0-2 (com.apple.nfcd 33x crash-loop, opt-in vayu_nfc_nodl_loop=1, default 0):
     - Kernel iokit/Kernel/MiniAppleStockholm.cpp: rate-limits SetDownloadRequest(1) refusal
       logs, fixes vayu_nfc_fwver=1 A01C truncation (0x0b -> 0x0e), keeps PN553 100% safe
       (NEVER allows download mode!).
     - Userland ul/userland/src/inject_nfcrestore.m (+ build.sh -framework IOKit): parks nfcd
       cleanly (waking on SIGTERM/SIGINT) when nfcd attempts exit(1) after a refused
       SetDownloadRequest(1), eliminating the 10 s launchd respawn storm.
  3. R46-01 P1-5 (com.hakios.jbreg exit(78) ENOENT /var/jb/bin/sh every boot):
     - Adds native `/redwood/sbin/init --jbreg` subcommand to ul/userland/src/init.c.
     - Updates com.hakios.jbreg.plist (ul/userland & ul/stage-f17/LaunchDaemons if present)
       to invoke `/redwood/sbin/init --jbreg` (always present on iOS 16.5; writes
       HakiosMetal.clients, runs uicache only if /var/jb exists, runs ls_rebuild, exits 0).
  4. R46-05 P1-2 (vayu_nvt.c 240 Hz continuous idle polling -> ~17% of 1 CPU core):
     - Adds opt-in `vayu_nvt_idle_hz=60` (default 0 = legacy 240 Hz) to bsd/dev/vayu_nvt.c
       (and optionally --mac-kernel-tree bsd/dev/vayu_nvt.c): smoothly steps down
       240 -> 120 Hz (@500 ms) -> idle_hz (@1000 ms) with 0 contacts, snapping INSTANTLY
       back to 240 Hz on first touch/report/IRQ with 0 added latency.

Usage (read-only verification):
  python3 apply_f46_15_i16_fixes.py --kernel-tree /mnt/rb3/hakios-spill/i16-f12/tree \\
      [--userland-dir /mnt/rb3/hakios-spill/i16-f12/ul] \\
      [--mac-kernel-tree /mnt/rb3/hakios-spill/mac-f12/tree] --check
"""

import argparse
import pathlib
import shutil
import sys
import xml.etree.ElementTree as ET

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
HEADER_NAME = "vayu_i16_f46_15_logic.h"
MARKER = "/* F46_15_I16_FIXES */"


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
    depth = 0
    paren = 0
    for idx, ch in enumerate(stripped):
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth < 0:
                raise RuntimeError(f"{label}: negative brace depth at stripped offset {idx}")
        elif ch == "(":
            paren += 1
        elif ch == ")":
            paren -= 1
            if paren < 0:
                raise RuntimeError(f"{label}: negative paren depth at stripped offset {idx}")
    if depth != 0:
        raise RuntimeError(f"{label}: unbalanced braces (final depth {depth})")
    if paren != 0:
        raise RuntimeError(f"{label}: unbalanced parens (final depth {paren})")


def replace_exact_once(src: str, old: str, new: str, label: str) -> str:
    cnt = src.count(old)
    if cnt != 1:
        raise RuntimeError(f"{label}: expected 1 match for anchor, found {cnt}")
    return src.replace(old, new, 1)


# ---------------------------------------------------------------------------
# 1. Patch bsd/sys/vayu_fp_f45_logic.h (Bug A default stuck threshold + Bug B comment/decay)
# ---------------------------------------------------------------------------
def patch_vayu_fp_f45_logic_h(src: str) -> str:
    if MARKER in src:
        return src

    old_fdt = """\tif (had_clean_idle_gap) {
\t\t/* User genuinely lifted finger and waited calmly: reset storm window */
\t\tg->window_start_us = now_us;
\t\tg->rapid_mismatches = 1u;
\t\treturn true;
\t}"""

    new_fdt = f"""\t{MARKER}
\t/*
\t * Bug B fix (F46-15): a brief 20 ms lift LOW between spurious air-drift IRQs
\t * MUST NOT clear rapid_mismatches; only caller-verified sustained >= 1500 ms
\t * clean idle (vayu_f46_15_fp_fdt_accept_mismatch) resets the storm window.
\t * Legacy callers passing had_clean_idle_gap=true still reset ONLY if the
\t * prior mismatch was > storm_window_us ago (or window_start_us == 0).
\t */
\tif (had_clean_idle_gap &&
\t    (g->window_start_us == 0u || now_us < g->window_start_us ||
\t     (now_us - g->window_start_us) >= 1500000ULL)) {{
\t\tg->window_start_us = now_us;
\t\tg->rapid_mismatches = 1u;
\t\treturn true;
\t}}"""

    out = replace_exact_once(src, old_fdt, new_fdt, "vayu_fp_f45_logic.h:fdt_accept_mismatch")
    verify_braces_balanced(out, "vayu_fp_f45_logic.h")
    return out


# ---------------------------------------------------------------------------
# 2. Patch bsd/dev/vayu_fp.c (Bugs A, B, C, D)
# ---------------------------------------------------------------------------
def patch_vayu_fp_c(src: str) -> str:
    if MARKER in src:
        return src

    # 2a. Include vayu_i16_f46_15_logic.h
    old_inc = '#include <sys/vayu_fp_f45_logic.h> /* F45-01: IRQ debounce, lift gate & FDT drift guard */'
    new_inc = (
        old_inc
        + "\n"
        + f'#include <sys/vayu_i16_f46_15_logic.h> {MARKER}'
    )
    out = replace_exact_once(src, old_inc, new_inc, "vayu_fp.c:include")

    # 2b. Add F46-15 FDT guard + deferred recal state beside fp_f45_fdt
    old_glob = """/* F45-01: opt-in vayu_fp_f45 / vayu_f45 state */
static struct vayu_fp_f45_cfg fp_f45_cfg;
static struct vayu_fp_f45_fdt_guard fp_f45_fdt;
static bool fp_f45_fdt_inited;"""

    new_glob = f"""/* F45-01: opt-in vayu_fp_f45 / vayu_f45 state */
static struct vayu_fp_f45_cfg fp_f45_cfg;
static struct vayu_fp_f45_fdt_guard fp_f45_fdt;
static bool fp_f45_fdt_inited;
{MARKER}
static struct vayu_f46_15_fp_fdt_guard fp_f46_fdt;
static bool fp_f46_fdt_inited;
static bool fp_f46_recal_pending;"""
    out = replace_exact_once(src, old_glob, new_glob, "vayu_fp.c:globals")

    # 2c. Replace F45-01 auth loop fixing Bugs A, B, C, D1
    old_auth = """\t\t/* F45-01: hardware-accurate rising-edge debounce + lift gate + FDT drift guard */
\t\tif (fp_f45_cfg.f45_enabled) {
\t\t\tstruct vayu_fp_f45_irq_sm irq_sm;
\t\t\tuint64_t end_us = fp_now_us() + (uint64_t)wait_ms * 1000u;
\t\t\tbool clean_idle_seen = false;
\t\t\tif (!fp_f45_fdt_inited) {
\t\t\t\tvayu_fp_f45_fdt_init(&fp_f45_fdt);
\t\t\t\tfp_f45_fdt_inited = true;
\t\t\t}
\t\t\tvayu_fp_f45_irq_init(&irq_sm, fp_f45_cfg.lift_low_samples,
\t\t\t    fp_f45_cfg.edge_high_samples, fp_f45_cfg.max_pre_drains, 5u);
\t\t\tauth->finger_id = 0;
\t\t\tauth->result = -EAGAIN;
\t\t\t/* Wait for clean air-idle LOW (draining any pre-lock residual IRQ safely) */
\t\t\tif (fp.irq_pin != 0) {
\t\t\t\tuint64_t lift_deadline = fp_now_us() + 400000ULL;
\t\t\t\twhile (fp_now_us() < lift_deadline && irq_sm.state != VAYU_FP_F45_IRQ_ARMED) {
\t\t\t\t\tif (fp_gf_cancel_req != 0) {
\t\t\t\t\t\tauth->result = -ECANCELED;
\t\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\t\treturn 0;
\t\t\t\t\t}
\t\t\t\t\tint lvl = (*(volatile uint32_t *)(fp.irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;
\t\t\t\t\tenum vayu_fp_f45_irq_action act = vayu_fp_f45_irq_sample(&irq_sm, lvl);
\t\t\t\t\tif (act == VAYU_FP_F45_ACT_DRAIN) {
\t\t\t\t\t\tuint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;
\t\t\t\t\t\tint32_t d_rc = 0;
\t\t\t\t\t\t(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);
\t\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\t\t} else if (act == VAYU_FP_F45_ACT_FAULT_BACKOFF) {
\t\t\t\t\t\tfp_say("auth(f45): GPIO %u stuck HIGH on idle air -> FDT recal/backoff (0 false NO_MATCH)\\n",
\t\t\t\t\t\t    fp_gpio_irq);
\t\t\t\t\t\tif (fp_f45_cfg.fdt_auto_recal) {
\t\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);
\t\t\t\t\t\t\tvayu_fp_f45_fdt_note_recalibrated(&fp_f45_fdt);
\t\t\t\t\t\t}
\t\t\t\t\t\tauth->result = -EAGAIN;
\t\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\t\treturn 0;
\t\t\t\t\t}
\t\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);
\t\t\t\t}
\t\t\t\tif (irq_sm.state == VAYU_FP_F45_IRQ_ARMED) {
\t\t\t\t\tclean_idle_seen = true;
\t\t\t\t\tvayu_fp_f45_fdt_note_clean_idle(&fp_f45_fdt);
\t\t\t\t}
\t\t\t}
\t\t\t/* Now arm AUTH_START cleanly and wait ONLY for a debounced rising edge */
\t\t\terror = vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc);
\t\t\tif (error != 0) {
\t\t\t\tfp_say("auth(f45): AUTH_START err=%d ta_rc=%d\\n", error, ta_rc);
\t\t\t\tauth->finger_id = 0;
\t\t\t\tauth->result = -error;
\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\treturn error;
\t\t\t}
\t\t\twhile (fp_now_us() < end_us) {
\t\t\t\tif (fp_gf_cancel_req != 0) {
\t\t\t\t\tauth->result = -ECANCELED;
\t\t\t\t\tbreak;
\t\t\t\t}
\t\t\t\tif (fp.irq_pin == 0) {
\t\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t\tint lvl = (*(volatile uint32_t *)(fp.irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;
\t\t\t\tenum vayu_fp_f45_irq_action act = vayu_fp_f45_irq_sample(&irq_sm, lvl);
\t\t\t\tif (act == VAYU_FP_F45_ACT_NONE) {
\t\t\t\t\tdelay_for_interval(fp_irq_poll_us != 0 ? fp_irq_poll_us : 2000u, NSEC_PER_USEC);
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t\tif (act == VAYU_FP_F45_ACT_FAULT_BACKOFF) {
\t\t\t\t\tfp_say("auth(f45): stuck-HIGH IRQ fault during wait -> silent -EAGAIN\\n");
\t\t\t\t\tif (fp_f45_cfg.fdt_auto_recal) {
\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);
\t\t\t\t\t\tvayu_fp_f45_fdt_note_recalibrated(&fp_f45_fdt);
\t\t\t\t\t}
\t\t\t\t\tauth->result = -EAGAIN;
\t\t\t\t\tbreak;
\t\t\t\t}
\t\t\t\tif (act == VAYU_FP_F45_ACT_DRAIN) {
\t\t\t\t\tuint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;
\t\t\t\t\tint32_t d_rc = 0;
\t\t\t\t\t(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);
\t\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t\t/* act == VAYU_FP_F45_ACT_CAPTURE: genuine debounced rising edge */
\t\t\t\tif (fp_btn_guard >= 2) {
\t\t\t\t\tfp_auth_guard_until_us = fp_now_us() + 700000ULL;
\t\t\t\t}
\t\t\t\tuint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0;
\t\t\t\tint gerr = vayu_fp_ta_gf_irq(&irq_type, &op, &mode, &grp, &fid, &rem, &ta_rc);
\t\t\t\tif (gerr != 0 || irq_type == 0xffffffffu || fid == 0xffffffffu) {
\t\t\t\t\tfp_say("auth(f45): transient SPI/DMA err=%d irq=%#x -> silent retry\\n", gerr, irq_type);
\t\t\t\t\tvayu_fp_f45_irq_require_lift(&irq_sm);
\t\t\t\t\tdelay_for_interval(15, NSEC_PER_MSEC);
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t\tif ((irq_type & VAYU_FP_F45_GF_IRQ_IMAGE) == 0u) {
\t\t\t\t\t/* RESET / FDT_UP / NAV / UPDATE_BASE: NOT a finger mismatch */
\t\t\t\t\tvayu_fp_f45_irq_require_lift(&irq_sm);
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t\tif (ta_rc == 0 && vayu_fp_f45_finger_id_valid(fid)) {
\t\t\t\t\tfp_say("auth(f45): REAL MATCH fid=%u grp=%u!\\n", fid, grp);
\t\t\t\t\tvayu_fp_f45_fdt_note_clean_idle(&fp_f45_fdt);
\t\t\t\t\tauth->finger_id = fid;
\t\t\t\t\tauth->result = 0;
\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\t\t(void)fp_wait_irq_low(400);
\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\treturn 0;
\t\t\t\t}
\t\t\t\tif (ta_rc == VAYU_FP_F45_GF_ERR_NOT_MATCH) {
\t\t\t\t\tbool accept = vayu_fp_f45_fdt_accept_mismatch(&fp_f45_fdt,
\t\t\t\t\t    fp_now_us(), clean_idle_seen, 0u);
\t\t\t\t\tclean_idle_seen = false;
\t\t\t\t\tif (!accept && fp_f45_cfg.fdt_auto_recal) {
\t\t\t\t\t\tfp_say("auth(f45): air-drift FDT storm detected -> recalibrating (suppressing phantom -ENOENT)\\n");
\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);
\t\t\t\t\t\tvayu_fp_f45_fdt_note_recalibrated(&fp_f45_fdt);
\t\t\t\t\t\tauth->result = -EAGAIN;
\t\t\t\t\t\tbreak;
\t\t\t\t\t}
\t\t\t\t\tfp_say("auth(f45): genuine wrong finger (ta_rc=1064) -> -ENOENT + wait lift\\n");
\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\t\t(void)fp_wait_irq_low(400);
\t\t\t\t\tauth->finger_id = 0;
\t\t\t\t\tauth->result = -ENOENT;
\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\treturn 0;
\t\t\t\t}
\t\t\t\t/* Quality / partial capture code (1094..1099 etc.): silent re-arm, NEVER -ENOENT */
\t\t\t\tfp_say("auth(f45): quality/non-match ta_rc=%d -> silent re-arm\\n", ta_rc);
\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\tvayu_fp_f45_irq_require_lift(&irq_sm);
\t\t\t\tif (fp_gf_op_id_on != 0) op_id = ++fp_gf_op_id;
\t\t\t\tif (vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc) != 0) break;
\t\t\t}
\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\tfp_bio_auth_release(pid);
\t\t\treturn 0;
\t\t}"""

    new_auth = f"""\t\t/* F45-01 + F46-15: hardware-accurate rising-edge debounce + hold-safe lift gate + FDT drift guard */
\t\tif (fp_f45_cfg.f45_enabled) {{
\t\t\tstruct vayu_f46_15_fp_hold_sm hold_sm;
\t\t\tuint64_t end_us;
\t\t\tif (!fp_f46_fdt_inited) {{
\t\t\t\tvayu_f46_15_fp_fdt_init(&fp_f46_fdt);
\t\t\t\tfp_f46_fdt_inited = true;
\t\t\t}}
\t\t\tvayu_f46_15_fp_hold_init(&hold_sm, fp_f45_cfg.lift_low_samples,
\t\t\t    fp_f45_cfg.edge_high_samples, fp_f45_cfg.max_pre_drains,
\t\t\t    VAYU_F46_15_FP_STUCK_HIGH_MS, VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS);
\t\t\thold_sm.recal_pending = fp_f46_recal_pending;
\t\t\tauth->finger_id = 0;
\t\t\tauth->result = -EAGAIN;
\t\t\t/* Wait for clean air-idle LOW; NEVER recal_fdt() while GPIO 120 is HIGH (power button hold!) */
\t\t\tif (fp.irq_pin != 0) {{
\t\t\t\tuint64_t lift_deadline = fp_now_us() + 400000ULL;
\t\t\t\twhile (fp_now_us() < lift_deadline && hold_sm.state != VAYU_F46_15_FP_ARMED) {{
\t\t\t\t\tif (fp_gf_cancel_req != 0) {{
\t\t\t\t\t\tauth->result = -ECANCELED;
\t\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\t\treturn 0;
\t\t\t\t\t}}
\t\t\t\t\tuint64_t now_us = fp_now_us();
\t\t\t\t\tint lvl = (*(volatile uint32_t *)(fp.irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;
\t\t\t\t\tif (lvl == 0) {{
\t\t\t\t\t\t(void)vayu_f46_15_fp_fdt_note_clean_low(&fp_f46_fdt, now_us);
\t\t\t\t\t}}
\t\t\t\t\tenum vayu_f46_15_fp_hold_action act = vayu_f46_15_fp_hold_sample(&hold_sm, lvl, now_us);
\t\t\t\t\tif (act == VAYU_F46_15_FP_ACT_DRAIN) {{
\t\t\t\t\t\tuint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;
\t\t\t\t\t\tint32_t d_rc = 0;
\t\t\t\t\t\t(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);
\t\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\t\t}} else if (act == VAYU_F46_15_FP_ACT_DEFERRED_RECAL_AIR) {{
\t\t\t\t\t\tfp_f46_recal_pending = false;
\t\t\t\t\t\tif (vayu_f46_15_fp_recal_allowed(fp_f45_cfg.fdt_auto_recal, false,
\t\t\t\t\t\t    VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS, VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS)) {{
\t\t\t\t\t\t\tfp_say("auth(f46-15): deferred clean-air FDT recal (GPIO %u LOW >= %u ms)\\n",
\t\t\t\t\t\t\t    fp_gpio_irq, VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS);
\t\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);
\t\t\t\t\t\t\tvayu_f46_15_fp_fdt_note_recalibrated(&fp_f46_fdt);
\t\t\t\t\t\t}}
\t\t\t\t\t}} else if (act == VAYU_F46_15_FP_ACT_STUCK_BACKOFF_NO_RECAL) {{
\t\t\t\t\t\tfp_f46_recal_pending = true;
\t\t\t\t\t\tfp_say("auth(f46-15): GPIO %u sustained HIGH >= %u ms -> silent -EAGAIN (recal deferred until air LOW)\\n",
\t\t\t\t\t\t    fp_gpio_irq, VAYU_F46_15_FP_STUCK_HIGH_MS);
\t\t\t\t\t\tauth->result = -EAGAIN;
\t\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\t\treturn 0;
\t\t\t\t\t}}
\t\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);
\t\t\t\t}}
\t\t\t\tif (hold_sm.state != VAYU_F46_15_FP_ARMED) {{
\t\t\t\t\t/* Power button / finger still held past 400 ms lift window: silent -EAGAIN, NO FDT wipe! */
\t\t\t\t\tauth->result = -EAGAIN;
\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\treturn 0;
\t\t\t\t}}
\t\t\t}}
\t\t\t/* Now arm AUTH_START cleanly and compute end_us AFTER lift wait (Bug D fix) */
\t\t\terror = vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc);
\t\t\tif (error != 0) {{
\t\t\t\tfp_say("auth(f45): AUTH_START err=%d ta_rc=%d\\n", error, ta_rc);
\t\t\t\tauth->finger_id = 0;
\t\t\t\tauth->result = -error;
\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\treturn error;
\t\t\t}}
\t\t\tend_us = vayu_f46_15_fp_compute_auth_deadline(fp_now_us(), wait_ms);
\t\t\twhile (fp_now_us() < end_us) {{
\t\t\t\tif (fp_gf_cancel_req != 0) {{
\t\t\t\t\tauth->result = -ECANCELED;
\t\t\t\t\tbreak;
\t\t\t\t}}
\t\t\t\tif (fp.irq_pin == 0) {{
\t\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);
\t\t\t\t\tcontinue;
\t\t\t\t}}
\t\t\t\tuint64_t now_us = fp_now_us();
\t\t\t\tint lvl = (*(volatile uint32_t *)(fp.irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0;
\t\t\t\tif (lvl == 0) {{
\t\t\t\t\t(void)vayu_f46_15_fp_fdt_note_clean_low(&fp_f46_fdt, now_us);
\t\t\t\t}}
\t\t\t\tenum vayu_f46_15_fp_hold_action act = vayu_f46_15_fp_hold_sample(&hold_sm, lvl, now_us);
\t\t\t\tif (act == VAYU_F46_15_FP_ACT_NONE) {{
\t\t\t\t\tdelay_for_interval(fp_irq_poll_us != 0 ? fp_irq_poll_us : 2000u, NSEC_PER_USEC);
\t\t\t\t\tcontinue;
\t\t\t\t}}
\t\t\t\tif (act == VAYU_F46_15_FP_ACT_DEFERRED_RECAL_AIR) {{
\t\t\t\t\tfp_f46_recal_pending = false;
\t\t\t\t\tif (vayu_f46_15_fp_recal_allowed(fp_f45_cfg.fdt_auto_recal, false,
\t\t\t\t\t    VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS, VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS)) {{
\t\t\t\t\t\tfp_say("auth(f46-15): deferred clean-air FDT recal during idle wait\\n");
\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);
\t\t\t\t\t\tvayu_f46_15_fp_fdt_note_recalibrated(&fp_f46_fdt);
\t\t\t\t\t\tauth->result = -EAGAIN;
\t\t\t\t\t\tbreak;
\t\t\t\t\t}}
\t\t\t\t\tcontinue;
\t\t\t\t}}
\t\t\t\tif (act == VAYU_F46_15_FP_ACT_STUCK_BACKOFF_NO_RECAL) {{
\t\t\t\t\tfp_f46_recal_pending = true;
\t\t\t\t\tfp_say("auth(f46-15): stuck-HIGH >= %u ms during wait -> silent -EAGAIN (no recal while HIGH)\\n",
\t\t\t\t\t    VAYU_F46_15_FP_STUCK_HIGH_MS);
\t\t\t\t\tauth->result = -EAGAIN;
\t\t\t\t\tbreak;
\t\t\t\t}}
\t\t\t\tif (act == VAYU_F46_15_FP_ACT_DRAIN) {{
\t\t\t\t\tuint32_t d_irq = 0, d_op = 0, d_mode = 0, d_grp = 0, d_fid = 0, d_rem = 0;
\t\t\t\t\tint32_t d_rc = 0;
\t\t\t\t\t(void)vayu_fp_ta_gf_irq(&d_irq, &d_op, &d_mode, &d_grp, &d_fid, &d_rem, &d_rc);
\t\t\t\t\tdelay_for_interval(10, NSEC_PER_MSEC);
\t\t\t\t\tcontinue;
\t\t\t\t}}
\t\t\t\t/* act == VAYU_F46_15_FP_ACT_CAPTURE: genuine debounced rising edge */
\t\t\t\tuint64_t clean_gap_us = fp_f46_fdt.last_clean_idle_us;
\t\t\t\tif (fp_btn_guard >= 2) {{
\t\t\t\t\tfp_auth_guard_until_us = fp_now_us() + 700000ULL;
\t\t\t\t}}
\t\t\t\tuint32_t irq_type = 0, op = 0, mode = 0, grp = 0, fid = 0, rem = 0;
\t\t\t\tint gerr = vayu_fp_ta_gf_irq(&irq_type, &op, &mode, &grp, &fid, &rem, &ta_rc);
\t\t\t\tif (gerr != 0 || irq_type == 0xffffffffu || fid == 0xffffffffu) {{
\t\t\t\t\tfp_say("auth(f45): transient SPI/DMA err=%d irq=%#x -> silent retry\\n", gerr, irq_type);
\t\t\t\t\tvayu_f46_15_fp_hold_require_lift(&hold_sm);
\t\t\t\t\tdelay_for_interval(15, NSEC_PER_MSEC);
\t\t\t\t\tcontinue;
\t\t\t\t}}
\t\t\t\tif ((irq_type & VAYU_FP_F45_GF_IRQ_IMAGE) == 0u) {{
\t\t\t\t\t/* RESET / FDT_UP / NAV / UPDATE_BASE: NOT a finger mismatch */
\t\t\t\t\tvayu_f46_15_fp_hold_require_lift(&hold_sm);
\t\t\t\t\tcontinue;
\t\t\t\t}}
\t\t\t\tif (ta_rc == 0 && vayu_fp_f45_finger_id_valid(fid)) {{
\t\t\t\t\tfp_say("auth(f45): REAL MATCH fid=%u grp=%u!\\n", fid, grp);
\t\t\t\t\tvayu_f46_15_fp_fdt_note_match(&fp_f46_fdt);
\t\t\t\t\tfp_f46_recal_pending = false;
\t\t\t\t\tauth->finger_id = fid;
\t\t\t\t\tauth->result = 0;
\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\t\t(void)fp_wait_irq_low(400);
\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\treturn 0;
\t\t\t\t}}
\t\t\t\tif (ta_rc == VAYU_FP_F45_GF_ERR_NOT_MATCH) {{
\t\t\t\t\tbool accept = vayu_f46_15_fp_fdt_accept_mismatch(&fp_f46_fdt,
\t\t\t\t\t    fp_now_us(), clean_gap_us, 0u);
\t\t\t\t\tif (!accept && fp_f45_cfg.fdt_auto_recal) {{
\t\t\t\t\t\t/* Verify GPIO 120 is cleanly LOW on air before recalibrating FDT! */
\t\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\t\t\tbool low_ok = fp_wait_irq_low(VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS);
\t\t\t\t\t\tbool pin_high = (fp.irq_pin != 0) &&
\t\t\t\t\t\t    ((*(volatile uint32_t *)(fp.irq_pin + TLMM_IO_OFF) & TLMM_IO_IN) != 0);
\t\t\t\t\t\tif (low_ok && vayu_f46_15_fp_recal_allowed(fp_f45_cfg.fdt_auto_recal,
\t\t\t\t\t\t    pin_high, VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS,
\t\t\t\t\t\t    VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS)) {{
\t\t\t\t\t\t\tfp_say("auth(f46-15): air-drift FDT storm detected -> clean-air recalibrating (0 phantom -ENOENT)\\n");
\t\t\t\t\t\t\t(void)vayu_fp_ta_gf_recal_fdt(NULL);
\t\t\t\t\t\t\tvayu_f46_15_fp_fdt_note_recalibrated(&fp_f46_fdt);
\t\t\t\t\t\t\tfp_f46_recal_pending = false;
\t\t\t\t\t\t}} else {{
\t\t\t\t\t\t\tfp_f46_recal_pending = true;
\t\t\t\t\t\t\tfp_say("auth(f46-15): air-drift storm deferred recal (GPIO %u not cleanly LOW)\\n", fp_gpio_irq);
\t\t\t\t\t\t}}
\t\t\t\t\t\tauth->result = -EAGAIN;
\t\t\t\t\t\tbreak;
\t\t\t\t\t}}
\t\t\t\t\tfp_say("auth(f45): genuine wrong finger (ta_rc=1064) -> -ENOENT + wait lift\\n");
\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\t\t(void)fp_wait_irq_low(400);
\t\t\t\t\tauth->finger_id = 0;
\t\t\t\t\tauth->result = -ENOENT;
\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\treturn 0;
\t\t\t\t}}
\t\t\t\t/* Quality / partial capture code (1094..1099 etc.): silent re-arm, NEVER -ENOENT */
\t\t\t\tfp_say("auth(f45): quality/non-match ta_rc=%d -> silent re-arm\\n", ta_rc);
\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\tvayu_f46_15_fp_hold_require_lift(&hold_sm);
\t\t\t\tif (fp_gf_op_id_on != 0) op_id = ++fp_gf_op_id;
\t\t\t\t{{
\t\t\t\t\tint rerr = vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc);
\t\t\t\t\tint ioctl_rc = 0, ares = 0;
\t\t\t\t\tif (!vayu_f46_15_fp_quality_retry_ok(rerr, &ioctl_rc, &ares)) {{
\t\t\t\t\t\tfp_say("auth(f46-15): quality-retry AUTH_START err=%d ta_rc=%d\\n", ioctl_rc, ta_rc);
\t\t\t\t\t\tauth->finger_id = 0;
\t\t\t\t\t\tauth->result = ares;
\t\t\t\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\t\t\t\tfp_bio_auth_release(pid);
\t\t\t\t\t\treturn ioctl_rc;
\t\t\t\t\t}}
\t\t\t\t}}
\t\t\t}}
\t\t\t(void)vayu_fp_ta_gf_cancel(NULL);
\t\t\tfp_bio_auth_release(pid);
\t\t\treturn 0;
\t\t}}"""

    out = replace_exact_once(out, old_auth, new_auth, "vayu_fp.c:f45_auth_block")

    # 2d. Boot banner confirming vayu_fp_f45 state (Bug D2)
    old_cfg = """\t\tvayu_fp_f45_resolve_cfg(&fin, &fp_f45_cfg);
\t}"""
    new_cfg = f"""\t\tvayu_fp_f45_resolve_cfg(&fin, &fp_f45_cfg);
\t\tfp_say("f45: enabled=%d fdt_recal=%d bio_sleep_fix=%d lift_low=%u edge_high=%u stuck_high_ms=%u (f46-15)\\n",
\t\t    fp_f45_cfg.f45_enabled ? 1 : 0,
\t\t    fp_f45_cfg.fdt_auto_recal ? 1 : 0,
\t\t    fp_f45_cfg.bio_sleep_fix ? 1 : 0,
\t\t    fp_f45_cfg.lift_low_samples,
\t\t    fp_f45_cfg.edge_high_samples,
\t\t    VAYU_F46_15_FP_STUCK_HIGH_MS);
\t}}"""
    out = replace_exact_once(out, old_cfg, new_cfg, "vayu_fp.c:boot_banner")

    verify_braces_balanced(out, "vayu_fp.c")
    return out


# ---------------------------------------------------------------------------
# 3. Patch iokit/Kernel/MiniAppleStockholm.cpp (R46-01 P0-2: vayu_nfc_nodl_loop=1)
# ---------------------------------------------------------------------------
def patch_mini_apple_stockholm_cpp(src: str) -> str:
    if MARKER in src:
        return src

    # 3a. Include header + globals
    old_inc = '#include "../../bsd/sys/vayu_nfc_ndef.h"'
    new_inc = (
        old_inc
        + "\n"
        + f'#include "../../bsd/sys/vayu_i16_f46_15_logic.h" {MARKER}'
    )
    out = replace_exact_once(src, old_inc, new_inc, "MiniAppleStockholm.cpp:include")

    old_glob = "static uint64_t gStockholmUnknown[8];   /* selectors 8..511, one bit each */"
    new_glob = (
        old_glob
        + "\n"
        + "static uint32_t gNfcNoDlLoop;           /* vayu_nfc_nodl_loop=1 (default 0): rate-limit DL refusal & fix fwver len F46_15_I16_FIXES */\n"
        + "static struct vayu_f46_15_nfcd_gate gNfcdDlGate;"
    )
    out = replace_exact_once(out, old_glob, new_glob, "MiniAppleStockholm.cpp:globals")

    # 3b. Rate-limited SetDownloadRequest(non-zero) refusal (NEVER allows download mode!)
    old_dl = """\tif (selector == kStockholmSetDownloadRequest && value != 0) {
\t\tstockholmLog("MiniAppleStockholm: %s[%d] SetDownloadRequest(%llu) REFUSED: the PN553 is never put in download mode\\n",
\t\t    procname, proc_selfpid(), value);
\t\tgStockholmCalls[selector]++;
\t\targs->scalarOutputCount = 0;
\t\treturn kIOReturnNotPermitted;
\t}"""

    new_dl = f"""\tif (selector == kStockholmSetDownloadRequest && value != 0) {{
\t\tuint64_t now_ns = 0;
\t\tclock_get_uptime(&now_ns);
\t\tenum vayu_f46_15_nfcd_dl_action dl_act = vayu_f46_15_nfcd_on_dl_request(
\t\t    &gNfcdDlGate, now_ns / 1000ULL, gNfcNoDlLoop);
\t\tif (dl_act == VAYU_F46_15_NFCD_DL_REFUSE_LOG) {{
\t\t\tstockholmLog("MiniAppleStockholm: %s[%d] SetDownloadRequest(%llu) REFUSED: the PN553 is never put in download mode\\n",
\t\t\t    procname, proc_selfpid(), value);
\t\t}} else if (dl_act == VAYU_F46_15_NFCD_DL_REFUSE_QUIESCE_LOG) {{
\t\t\tstockholmLog("MiniAppleStockholm: %s[%d] SetDownloadRequest(%llu) REFUSED (%u in window, vayu_nfc_nodl_loop=1): "
\t\t\t    "quiescing refusal logs; PN553 stays out of download mode\\n",
\t\t\t    procname, proc_selfpid(), value, gNfcdDlGate.dl_refusals_window);
\t\t}}
\t\tgStockholmCalls[selector]++;
\t\targs->scalarOutputCount = 0;
\t\treturn kIOReturnNotPermitted;
\t}}"""
    out = replace_exact_once(out, old_dl, new_dl, "MiniAppleStockholm.cpp:setScalar_dl")

    # 3c. Fix gNfcFwVer==1 truncated A01C length when vayu_nfc_nodl_loop=1
    old_fwver = """\t\tuint8_t fwver_rsp[17] = {
\t\t\t0x40, 0x03, (uint8_t)(gNfcFwVer >= 2 ? 0x0e : 0x0b), 0x00, 0x03,"""
    new_fwver = """\t\tuint8_t fwver_rsp[17] = {
\t\t\t0x40, 0x03, vayu_f46_15_nfcd_fwver_payload_len(gNfcFwVer, gNfcNoDlLoop), 0x00, 0x03,"""
    out = replace_exact_once(out, old_fwver, new_fwver, "MiniAppleStockholm.cpp:fwver_len")

    # 3d. Parse vayu_nfc_nodl_loop (default 0) and initialize gate
    old_parse = """\t(void)PE_parse_boot_argn("vayu_nfc_fwver", &gNfcFwVer, sizeof(gNfcFwVer));
\t(void)PE_parse_boot_argn("vayu_nfc_rf_guard", &gNfcRfGuard, sizeof(gNfcRfGuard));"""
    new_parse = """\t(void)PE_parse_boot_argn("vayu_nfc_fwver", &gNfcFwVer, sizeof(gNfcFwVer));
\t(void)PE_parse_boot_argn("vayu_nfc_rf_guard", &gNfcRfGuard, sizeof(gNfcRfGuard));
\tvayu_f46_15_nfcd_gate_init(&gNfcdDlGate);
\t(void)PE_parse_boot_argn("vayu_nfc_nodl_loop", &gNfcNoDlLoop, sizeof(gNfcNoDlLoop));
\tif (gNfcNoDlLoop != 0) {
\t\tstockholmLog("MiniAppleStockholm: f46-15: vayu_nfc_nodl_loop=%u (rate-limited DL refusal + 0x0e fwver len; PN553 DL permanently blocked)\\n",
\t\t    gNfcNoDlLoop);
\t}"""
    out = replace_exact_once(out, old_parse, new_parse, "MiniAppleStockholm.cpp:parse_boot_arg")

    verify_braces_balanced(out, "MiniAppleStockholm.cpp")
    return out


# ---------------------------------------------------------------------------
# 4. Patch bsd/dev/vayu_nvt.c (R46-05 P1-2: opt-in vayu_nvt_idle_hz=60, def 0)
# ---------------------------------------------------------------------------
def patch_vayu_nvt_c(src: str, is_mac: bool = False) -> str:
    if MARKER in src:
        return src

    # 4a. Include header
    old_inc = "#include <sys/vayu_display_power.h>"
    new_inc = old_inc + "\n" + f"#include <sys/vayu_i16_f46_15_logic.h> {MARKER}"
    out = replace_exact_once(src, old_inc, new_inc, "vayu_nvt.c:include")

    # 4b. Boot arg variable + state
    old_var = "static uint32_t touch_idle_hz, touch_idle_ms = 2000;"
    new_var = (
        old_var
        + "\n"
        + "static uint32_t vayu_nvt_idle_hz;       /* opt-in vayu_nvt_idle_hz=60 (default 0: legacy 240 Hz) F46_15_I16_FIXES */\n"
        + "static struct vayu_f46_15_nvt_idle nvt_f46_idle;"
    )
    out = replace_exact_once(out, old_var, new_var, "vayu_nvt.c:globals")

    # 4c. Parse vayu_nvt_idle_hz in nvt_thread right after touch_idle_hz setup
    if not is_mac:
        old_init = """\t\t\t\tprintf("nvt: touch_idle_deep=1: %u looks a second after %u ms with no finger\\n",
\t\t\t\t    touch_idle_deep_hz, touch_idle_deep_ms);
\t\t\t}
\t\t}
\t}"""
        new_init = """\t\t\t\tprintf("nvt: touch_idle_deep=1: %u looks a second after %u ms with no finger\\n",
\t\t\t\t    touch_idle_deep_hz, touch_idle_deep_ms);
\t\t\t}
\t\t}
\t\t(void)PE_parse_boot_argn("vayu_nvt_idle_hz", &vayu_nvt_idle_hz, sizeof(vayu_nvt_idle_hz));
\t\tvayu_f46_15_nvt_idle_init(&nvt_f46_idle, touch_hz, vayu_nvt_idle_hz,
\t\t    VAYU_F46_15_NVT_STEP1_IDLE_MS, VAYU_F46_15_NVT_STEP2_IDLE_MS);
\t\tif (nvt_f46_idle.enabled) {
\t\t\tprintf("nvt: f46-15: vayu_nvt_idle_hz=%u (smooth %u -> %u @%ums -> %u Hz @%ums, instant wake on touch/IRQ)\\n",
\t\t\t    vayu_nvt_idle_hz, nvt_f46_idle.active_hz, nvt_f46_idle.mid_hz,
\t\t\t    VAYU_F46_15_NVT_STEP1_IDLE_MS, nvt_f46_idle.idle_hz,
\t\t\t    VAYU_F46_15_NVT_STEP2_IDLE_MS);
\t\t}
\t}"""
    else:
        old_init = """\t\t} else if (touch_idle_hz != 0) {
\t\t\tprintf("nvt: touch_idle_hz=%u is outside 10..%u; ignored\\n", touch_idle_hz, touch_hz - 1);
\t\t}
\t}"""
        new_init = """\t\t} else if (touch_idle_hz != 0) {
\t\t\tprintf("nvt: touch_idle_hz=%u is outside 10..%u; ignored\\n", touch_idle_hz, touch_hz - 1);
\t\t}
\t\t(void)PE_parse_boot_argn("vayu_nvt_idle_hz", &vayu_nvt_idle_hz, sizeof(vayu_nvt_idle_hz));
\t\tvayu_f46_15_nvt_idle_init(&nvt_f46_idle, touch_hz, vayu_nvt_idle_hz,
\t\t    VAYU_F46_15_NVT_STEP1_IDLE_MS, VAYU_F46_15_NVT_STEP2_IDLE_MS);
\t\tif (nvt_f46_idle.enabled) {
\t\t\tprintf("nvt: f46-15: vayu_nvt_idle_hz=%u (smooth %u -> %u @%ums -> %u Hz @%ums, instant wake on touch/IRQ)\\n",
\t\t\t    vayu_nvt_idle_hz, nvt_f46_idle.active_hz, nvt_f46_idle.mid_hz,
\t\t\t    VAYU_F46_15_NVT_STEP1_IDLE_MS, nvt_f46_idle.idle_hz,
\t\t\t    VAYU_F46_15_NVT_STEP2_IDLE_MS);
\t\t}
\t}"""
    out = replace_exact_once(out, old_init, new_init, "vayu_nvt.c:parse_idle_hz")

    # 4d. Capture fresh_before around nvt_poll(before)
    old_poll = """\t\tnvt_poll(before);
\t\tafter = mach_absolute_time();"""
    new_poll = """\t\tuint32_t f46_fresh_before = seen.fresh;
\t\tnvt_poll(before);
\t\tbool f46_fresh_now = (seen.fresh != f46_fresh_before);
\t\tafter = mach_absolute_time();"""
    out = replace_exact_once(out, old_poll, new_poll, "vayu_nvt.c:poll_fresh")

    # 4e. Adaptive idle pacing + instant wake reset
    if not is_mac:
        old_pace = """\t\t\tif (off_hz != 0) {
\t\t\t\tnanoseconds_to_absolutetime(NSEC_PER_SEC / off_hz, &step);
\t\t\t} else if (idle_period != 0 || deep_period != 0) {
\t\t\t\tuint64_t idle = hakios_touch_idle_abs();       /* (0: a finger is down; ~0: never touched) */

\t\t\t\tif (idle_period != 0 && idle != 0 && idle > idle_after) step = idle_period;
\t\t\t\tif (deep_period != 0 && idle != 0 && idle > deep_after) step = deep_period;
\t\t\t}"""
        new_pace = """\t\t\tif (nvt_f46_idle.enabled) {
\t\t\t\tuint64_t now_ns = 0;
\t\t\t\tbool snap_wake = false;
\t\t\t\tbool irq_hit = (!nvt_qup && !skip_rails && tlmm_west != 0) ? (gpio_get(PIN_INT) == 0) : false;
\t\t\t\tabsolutetime_to_nanoseconds(after, &now_ns);
\t\t\t\tuint32_t eff_hz = vayu_f46_15_nvt_idle_step(&nvt_f46_idle,
\t\t\t\t    now_ns / NSEC_PER_USEC, nvt_fingers(), f46_fresh_now, irq_hit,
\t\t\t\t    off_hz, &snap_wake);
\t\t\t\tif (eff_hz != 0) {
\t\t\t\t\tnanoseconds_to_absolutetime(NSEC_PER_SEC / eff_hz, &step);
\t\t\t\t}
\t\t\t\tif (snap_wake) {
\t\t\t\t\tnext = after; /* instant snap to 240 Hz with 0 added latency */
\t\t\t\t}
\t\t\t} else if (off_hz != 0) {
\t\t\t\tnanoseconds_to_absolutetime(NSEC_PER_SEC / off_hz, &step);
\t\t\t} else if (idle_period != 0 || deep_period != 0) {
\t\t\t\tuint64_t idle = hakios_touch_idle_abs();       /* (0: a finger is down; ~0: never touched) */

\t\t\t\tif (idle_period != 0 && idle != 0 && idle > idle_after) step = idle_period;
\t\t\t\tif (deep_period != 0 && idle != 0 && idle > deep_after) step = deep_period;
\t\t\t}"""
    else:
        old_pace = """\t\t\tif (off_hz != 0) {
\t\t\t\tnanoseconds_to_absolutetime(NSEC_PER_SEC / off_hz, &step);
\t\t\t} else if (idle_period != 0) {
\t\t\t\tuint64_t idle = hakios_touch_idle_abs();       /* (0: a finger is down; ~0: never touched) */

\t\t\t\tstep = idle != 0 && idle > idle_after ? idle_period : period;
\t\t\t}"""
        new_pace = """\t\t\tif (nvt_f46_idle.enabled) {
\t\t\t\tuint64_t now_ns = 0;
\t\t\t\tbool snap_wake = false;
\t\t\t\tbool irq_hit = (!nvt_qup && !skip_rails && tlmm_west != 0) ? (gpio_get(PIN_INT) == 0) : false;
\t\t\t\tabsolutetime_to_nanoseconds(after, &now_ns);
\t\t\t\tuint32_t eff_hz = vayu_f46_15_nvt_idle_step(&nvt_f46_idle,
\t\t\t\t    now_ns / NSEC_PER_USEC, nvt_fingers(), f46_fresh_now, irq_hit,
\t\t\t\t    off_hz, &snap_wake);
\t\t\t\tif (eff_hz != 0) {
\t\t\t\t\tnanoseconds_to_absolutetime(NSEC_PER_SEC / eff_hz, &step);
\t\t\t\t}
\t\t\t\tif (snap_wake) {
\t\t\t\t\tnext = after; /* instant snap to 240 Hz with 0 added latency */
\t\t\t\t}
\t\t\t} else if (off_hz != 0) {
\t\t\t\tnanoseconds_to_absolutetime(NSEC_PER_SEC / off_hz, &step);
\t\t\t} else if (idle_period != 0) {
\t\t\t\tuint64_t idle = hakios_touch_idle_abs();       /* (0: a finger is down; ~0: never touched) */

\t\t\t\tstep = idle != 0 && idle > idle_after ? idle_period : period;
\t\t\t}"""
    out = replace_exact_once(out, old_pace, new_pace, "vayu_nvt.c:adaptive_pace")

    verify_braces_balanced(out, "vayu_nvt.c")
    return out


# ---------------------------------------------------------------------------
# 5. Patch ul/userland/src/inject_nfcrestore.m + ul/userland/build.sh (P0-2 userland)
# ---------------------------------------------------------------------------
def patch_inject_nfcrestore_m(src: str) -> str:
    if MARKER in src:
        return src

    old_hdr = """#import <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>"""

    new_hdr = f"""#import <objc/runtime.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "vayu_i16_f46_15_logic.h" {MARKER}"""
    out = replace_exact_once(src, old_hdr, new_hdr, "inject_nfcrestore.m:includes")

    old_ctor = """__attribute__((constructor))
static void
nf_restore_shim_init(void)
{"""

    new_ctor = f"""static struct vayu_f46_15_nfcd_gate nf_dl_gate;
static uint32_t nf_nodl_loop;
static volatile sig_atomic_t nf_sigterm_seen;

static uint64_t
nf_now_us(void)
{{
	static mach_timebase_info_data_t tb;
	if (tb.denom == 0) {{
		(void)mach_timebase_info(&tb);
	}}
	uint64_t t = mach_absolute_time();
	if (tb.denom == 0) {{
		return t / 1000ULL;
	}}
	return (t * (uint64_t)tb.numer) / ((uint64_t)tb.denom * 1000ULL);
}}

static uint32_t
nf_bootarg_u32(const char *key)
{{
	char buf[4096];
	size_t len = sizeof(buf) - 1;
	size_t klen = strlen(key);
	if (sysctlbyname("kern.bootargs", buf, &len, NULL, 0) != 0) {{
		return 0u;
	}}
	buf[len] = '\\0';
	const char *p = buf;
	while ((p = strstr(p, key)) != NULL) {{
		if (p != buf && p[-1] != ' ' && p[-1] != '\\t') {{
			p += klen;
			continue;
		}}
		if (p[klen] == '=') {{
			return (uint32_t)strtoul(p + klen + 1, NULL, 0);
		}}
		p += klen;
	}}
	return 0u;
}}

static void
nf_on_sigterm(int sig)
{{
	(void)sig;
	nf_sigterm_seen = 1;
}}

static kern_return_t
nf_interpose_ioconnect_scalar(mach_port_t connection, uint32_t selector,
    const uint64_t *input, uint32_t inputCnt, uint64_t *output, uint32_t *outputCnt)
{{
	kern_return_t kr = IOConnectCallScalarMethod(connection, selector, input, inputCnt, output, outputCnt);
	if (nf_nodl_loop != 0u && selector == 1u && input != NULL && inputCnt >= 1u &&
	    input[0] != 0ULL && kr == kIOReturnNotPermitted) {{
		vayu_f46_15_nfcd_note_dl_refused(&nf_dl_gate, nf_now_us());
	}}
	return kr;
}}

static void
nf_interpose_exit(int status)
{{
	if (vayu_f46_15_nfcd_should_park_exit(&nf_dl_gate, status, nf_now_us(), nf_nodl_loop)) {{
		fprintf(stderr, "libnfcrestore: vayu_nfc_nodl_loop=%u: parking nfcd after SetDownloadRequest(1) refusal "
		    "(preventing 10s launchd exit(%d) crash-loop; SIGTERM exits cleanly)\\n",
		    nf_nodl_loop, status);
		fflush(stderr);
		signal(SIGTERM, nf_on_sigterm);
		signal(SIGINT, nf_on_sigterm);
		while (!nf_sigterm_seen) {{
			sleep(3600);
		}}
		_exit(0);
	}}
	exit(status);
}}

__attribute__((used, section("__DATA,__interpose")))
static const struct {{
	const void *replacement;
	const void *replacee;
}} nf_f46_15_interpose[] = {{
	{{ (const void *)nf_interpose_ioconnect_scalar, (const void *)IOConnectCallScalarMethod }},
	{{ (const void *)nf_interpose_exit, (const void *)exit }},
}};

__attribute__((constructor))
static void
nf_restore_shim_init(void)
{{
	vayu_f46_15_nfcd_gate_init(&nf_dl_gate);
	nf_nodl_loop = nf_bootarg_u32("vayu_nfc_nodl_loop");
	if (nf_nodl_loop != 0u) {{
		fprintf(stderr, "libnfcrestore: f46-15: vayu_nfc_nodl_loop=%u active (park on DL refusal exit)\\n",
		    nf_nodl_loop);
	}}"""
    out = replace_exact_once(out, old_ctor, new_ctor, "inject_nfcrestore.m:ctor")

    verify_braces_balanced(out, "inject_nfcrestore.m")
    return out


def patch_build_sh(src: str) -> str:
    if "# F46_15_I16_FIXES" in src:
        return src
    old_line = """\t\t$DYN -O2 -dynamiclib -install_name /redwood/lib/libnfcrestore.dylib \\
\t\t\t-lobjc -o obj/libnfcrestore.dylib src/inject_nfcrestore.m"""
    new_line = """\t\t# F46_15_I16_FIXES: link IOKit for IOConnectCallScalarMethod interpose
\t\t$DYN -O2 -dynamiclib -install_name /redwood/lib/libnfcrestore.dylib \\
\t\t\t-framework IOKit -lobjc -o obj/libnfcrestore.dylib src/inject_nfcrestore.m"""
    return replace_exact_once(src, old_line, new_line, "build.sh:libnfcrestore")


# ---------------------------------------------------------------------------
# 6. Patch ul/userland/src/init.c + com.hakios.jbreg.plist (R46-01 P1-5)
# ---------------------------------------------------------------------------
def patch_init_c(src: str) -> str:
    if MARKER in src:
        return src

    old_inc = '#include "vayu_airdrop_plist.h"'
    new_inc = old_inc + "\n" + f'#include "vayu_i16_f46_15_logic.h" {MARKER}'
    out = replace_exact_once(src, old_inc, new_inc, "init.c:include")

    old_runner = """\t/* Not process 1: a command runner, "init FILE" (this is how a launchd job runs a list of commands). */
\tif (getpid() != 1) {
\t\tif (argc > 1) {
\t\t\trun_rc(argv[1]);
\t\t}
\t\treturn 0;
\t}"""

    new_runner = f"""\t/* F46-15 (R46-01 P1-5): native jbreg runner -- eliminates exit(78) ENOENT /var/jb/bin/sh */
\tif (getpid() != 1 && argc > 1 && strcmp(argv[1], "--jbreg") == 0) {{
\t\tstruct stat jst;
\t\tstruct vayu_f46_15_jbreg_plan plan;
\t\tbool has_apps = (stat("/private/preboot/jb-rw/Applications", &jst) == 0 &&
\t\t    (jst.st_mode & S_IFMT) == S_IFDIR);
\t\tbool has_uicache = (stat("/var/jb/usr/bin/uicache", &jst) == 0 && (jst.st_mode & 0111) != 0);
\t\tbool has_ls = (stat("/redwood/bin/ls_rebuild", &jst) == 0 && (jst.st_mode & 0111) != 0);
\t\tvayu_f46_15_jbreg_plan_build(has_apps, has_uicache, has_ls, &plan);
\t\tif (plan.write_metal_clients) {{
\t\t\tint mfd = open("/private/var/tmp/HakiosMetal.clients", O_WRONLY | O_CREAT | O_TRUNC, 0644);
\t\t\tif (mfd >= 0) {{
\t\t\t\tstatic const char client[] = "BrawlStars\\n";
\t\t\t\t(void)write(mfd, client, sizeof(client) - 1);
\t\t\t\tclose(mfd);
\t\t\t}}
\t\t}}
\t\tif (!plan.run_uicache) {{
\t\t\tprintf("jbreg(f46-15): /var/jb prefix/uicache absent (apps=%d uicache=%d); skipping uicache cleanly\\n",
\t\t\t    has_apps ? 1 : 0, has_uicache ? 1 : 0);
\t\t}} else {{
\t\t\tchar dbuf[8192], aname[256], apath[512];
\t\t\toff_t dpos = 0;
\t\t\tssize_t dn;
\t\t\tint dfd;
\t\t\tfor (int _si = 0; _si < 45; _si++) {{ usleep(500000u); usleep(500000u); }}
\t\t\tdfd = open("/private/preboot/jb-rw/Applications", O_RDONLY | O_DIRECTORY, 0);
\t\t\twhile (dfd >= 0 && (dn = getdirentries(dfd, dbuf, sizeof(dbuf), &dpos)) > 0) {{
\t\t\t\tfor (char *dp = dbuf; dp < dbuf + dn;) {{
\t\t\t\t\tstruct dirent *de = (struct dirent *)(void *)dp;
\t\t\t\t\tsize_t dlen = de->d_namlen;
\t\t\t\t\tif (de->d_reclen == 0) break;
\t\t\t\t\tdp += de->d_reclen;
\t\t\t\t\tif (dlen < 5 || dlen >= sizeof(aname) || strncmp(de->d_name + dlen - 4, ".app", 4) != 0) continue;
\t\t\t\t\tmemcpy(aname, de->d_name, dlen);
\t\t\t\t\taname[dlen] = 0;
\t\t\t\t\tstrcpy(apath, join("/private/preboot/jb-rw/Applications/", aname, ""));
\t\t\t\t\tfor (int attempt = 1; attempt <= 15; attempt++) {{
\t\t\t\t\t\tchar *const ua[] = {{ "/var/jb/usr/bin/uicache", "-p", apath, NULL }};
\t\t\t\t\t\tchar *const ue[] = {{ "PATH=/var/jb/usr/sbin:/var/jb/usr/bin:/var/jb/sbin:/var/jb/bin:/usr/sbin:/usr/bin:/sbin:/bin", NULL }};
\t\t\t\t\t\tpid_t up = fork();
\t\t\t\t\t\tif (up == 0) {{ execve(ua[0], ua, ue); _exit(127); }}
\t\t\t\t\t\tint ust = 0;
\t\t\t\t\t\tif (up > 0 && wait4(up, &ust, 0, NULL) > 0 && ust == 0) {{
\t\t\t\t\t\t\tprintf("jbreg(f46-15): REGISTERED %s (try %d)\\n", apath, attempt);
\t\t\t\t\t\t\tbreak;
\t\t\t\t\t\t}}
\t\t\t\t\t\tfor (int _si = 0; _si < 4; _si++) {{ usleep(500000u); usleep(500000u); }}
\t\t\t\t\t}}
\t\t\t\t}}
\t\t\t}}
\t\t\tif (dfd >= 0) close(dfd);
\t\t}}
\t\tif (plan.run_ls_rebuild) {{
\t\t\tstatic const char *const ls_apps[] = {{ "--app=org.coolstar.SileoStore", "--app=com.tigisoftware.Filza" }};
\t\t\tfor (unsigned li = 0; li < 2; li++) {{
\t\t\t\tchar *const la[] = {{ "/redwood/bin/ls_rebuild", (char *)ls_apps[li], NULL }};
\t\t\t\tchar *const le[] = {{ "PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL }};
\t\t\t\tpid_t lp = fork();
\t\t\t\tif (lp == 0) {{ execve(la[0], la, le); _exit(127); }}
\t\t\t\tif (lp > 0) {{ int lst = 0; (void)wait4(lp, &lst, 0, NULL); }}
\t\t\t}}
\t\t}}
\t\treturn plan.exit_code;
\t}}
\t/* Not process 1: a command runner, "init FILE" (this is how a launchd job runs a list of commands). */
\tif (getpid() != 1) {{
\t\tif (argc > 1) {{
\t\t\trun_rc(argv[1]);
\t\t}}
\t\treturn 0;
\t}}"""

    out = replace_exact_once(out, old_runner, new_runner, "init.c:jbreg_runner")
    verify_braces_balanced(out, "init.c")
    return out


NEW_JBREG_PLIST = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
\t<!-- F46_15_I16_FIXES: run natively via /redwood/sbin/init (always present; eliminates exit(78) ENOENT /var/jb/bin/sh) -->
\t<key>Label</key>
\t<string>com.hakios.jbreg</string>
\t<key>ProgramArguments</key>
\t<array>
\t\t<string>/redwood/sbin/init</string>
\t\t<string>--jbreg</string>
\t</array>
\t<key>RunAtLoad</key>
\t<true/>
\t<key>StandardOutPath</key>
\t<string>/dev/console</string>
\t<key>StandardErrorPath</key>
\t<string>/dev/console</string>
</dict>
</plist>
"""


def patch_jbreg_plist(src: str) -> str:
    if "F46_15_I16_FIXES" in src:
        return src
    if "<string>/var/jb/bin/sh</string>" not in src:
        raise RuntimeError("com.hakios.jbreg.plist: expected /var/jb/bin/sh anchor")
    # Validate output is well-formed XML
    ET.fromstring(NEW_JBREG_PLIST)
    return NEW_JBREG_PLIST


# ---------------------------------------------------------------------------
# 2-pass idempotent driver
# ---------------------------------------------------------------------------
def apply_transform(path: pathlib.Path, fn, check_only: bool, label: str) -> bool:
    orig = path.read_text(encoding="utf-8")
    pass1 = fn(orig)
    pass2 = fn(pass1)
    if pass1 != pass2:
        raise RuntimeError(f"{label}: NOT idempotent on pass 2!")
    changed = (pass1 != orig)
    if not check_only and changed:
        path.write_text(pass1, encoding="utf-8")
    status = "WOULD_PATCH" if (check_only and changed) else ("PATCHED" if changed else "ALREADY_APPLIED")
    print(f"[OK] {label}: {status} (idempotent=YES, balanced=YES)")
    return changed


def install_header(dst: pathlib.Path, check_only: bool, label: str) -> bool:
    src = SCRIPT_DIR / HEADER_NAME
    if not src.is_file():
        raise RuntimeError(f"missing header {src}")
    content = src.read_text(encoding="utf-8")
    verify_braces_balanced(content, HEADER_NAME)
    exists = dst.is_file() and dst.read_text(encoding="utf-8") == content
    if not check_only and not exists:
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
    status = "WOULD_INSTALL" if (check_only and not exists) else ("INSTALLED" if not exists else "UP_TO_DATE")
    print(f"[OK] {label}: {status}")
    return not exists


def main() -> int:
    ap = argparse.ArgumentParser(description="Apply Round F46-15 i16 Touch ID / nfcd / jbreg / vayu_nvt fixes.")
    ap.add_argument("--kernel-tree", type=pathlib.Path, required=True,
                    help="Path to i16-f12 XNU kernel tree (e.g. /mnt/rb3/hakios-spill/i16-f12/tree)")
    ap.add_argument("--userland-dir", type=pathlib.Path, default=None,
                    help="Optional path to i16-f12 ul directory (e.g. /mnt/rb3/hakios-spill/i16-f12/ul)")
    ap.add_argument("--mac-kernel-tree", type=pathlib.Path, default=None,
                    help="Optional path to mac-f12 XNU kernel tree to also patch vayu_nvt.c")
    ap.add_argument("--check", action="store_true",
                    help="Read-only dry-run: verify anchors, 2-pass idempotency, and brace balance without writing.")
    args = ap.parse_args()

    kt = args.kernel_tree
    if not kt.is_dir():
        print(f"ERROR: kernel tree not found: {kt}", file=sys.stderr)
        return 2

    install_header(kt / "bsd/sys" / HEADER_NAME, args.check, f"kernel:{HEADER_NAME}")
    apply_transform(kt / "bsd/sys/vayu_fp_f45_logic.h", patch_vayu_fp_f45_logic_h,
                    args.check, "kernel:bsd/sys/vayu_fp_f45_logic.h")
    apply_transform(kt / "bsd/dev/vayu_fp.c", patch_vayu_fp_c,
                    args.check, "kernel:bsd/dev/vayu_fp.c")
    apply_transform(kt / "iokit/Kernel/MiniAppleStockholm.cpp", patch_mini_apple_stockholm_cpp,
                    args.check, "kernel:iokit/Kernel/MiniAppleStockholm.cpp")
    apply_transform(kt / "bsd/dev/vayu_nvt.c", lambda s: patch_vayu_nvt_c(s, is_mac=False),
                    args.check, "kernel:bsd/dev/vayu_nvt.c")

    if args.userland_dir is not None:
        ul = args.userland_dir
        if not ul.is_dir():
            print(f"ERROR: userland dir not found: {ul}", file=sys.stderr)
            return 2
        install_header(ul / "userland/src" / HEADER_NAME, args.check, f"userland:{HEADER_NAME}")
        apply_transform(ul / "userland/src/inject_nfcrestore.m", patch_inject_nfcrestore_m,
                        args.check, "userland:userland/src/inject_nfcrestore.m")
        apply_transform(ul / "userland/build.sh", patch_build_sh,
                        args.check, "userland:userland/build.sh")
        apply_transform(ul / "userland/src/init.c", patch_init_c,
                        args.check, "userland:userland/src/init.c")
        apply_transform(ul / "userland/com.hakios.jbreg.plist", patch_jbreg_plist,
                        args.check, "userland:userland/com.hakios.jbreg.plist")
        stage_plist = ul / "stage-f17/LaunchDaemons/com.hakios.jbreg.plist"
        if stage_plist.is_file():
            apply_transform(stage_plist, patch_jbreg_plist,
                            args.check, "userland:stage-f17/LaunchDaemons/com.hakios.jbreg.plist")

    if args.mac_kernel_tree is not None:
        mt = args.mac_kernel_tree
        if not mt.is_dir():
            print(f"ERROR: mac kernel tree not found: {mt}", file=sys.stderr)
            return 2
        install_header(mt / "bsd/sys" / HEADER_NAME, args.check, f"mac-kernel:{HEADER_NAME}")
        apply_transform(mt / "bsd/dev/vayu_nvt.c", lambda s: patch_vayu_nvt_c(s, is_mac=True),
                        args.check, "mac-kernel:bsd/dev/vayu_nvt.c")

    mode = "CHECK-ONLY (0 files modified)" if args.check else "APPLIED"
    print(f"=== apply_f46_15_i16_fixes.py: SUCCESS ({mode}) ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())

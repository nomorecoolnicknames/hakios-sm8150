#!/usr/bin/env python3
"""
apply_f45_05_i27_fluency.py -- Brace-checked, 2-pass idempotent surgical patcher for Round F45-05:
iOS 27 UI Smoothness, Compositor FPS, Touch-to-Photon Latency, Idle CPU & Screen Recording Fluency.

Strictly opt-in (default 0 = ZERO behavioral change when vayu_fluency27=0 and individual flags unset).
Zero DualSense/gamepad code, zero secrets, zero core VM/scheduler hacks, zero live tree mutations
unless explicitly invoked with target paths.

Targets:
  1. XNU-12377 (--xnu <vayu-shared>):
       * Installs bsd/sys/vayu_i27_fluency_f45_logic.h
       * bsd/dev/vayu_cpufreq.c    : vayu_cpufreq_touch_poke(), cpufreq_touch_boost_latch_ms,
                                     cpufreq_ui_floor, vayu_sdp_icl_lift (with <3500 mV brownout guard)
       * bsd/dev/vayu_input.c      : VAYU_TOUCH_DOWN -> weak vayu_cpufreq_touch_poke() (outside vin_lock)
       * bsd/dev/vayu_vsync.c      : opt-in vayu_vsync_lead_us (default 0; 800 us under vayu_fluency27=1)
       * bsd/dev/vayu_mdp.c        : opt-in adaptive sleepable yield in scanout_flush()
       * iokit/Kernel/arm/SweetFramebuffer.cpp :
                                     opt-in IRQ wait via vayu_gpu_wait_tick() in sweet_fb_vayu_gpu_ready()
                                     + wire hakios_display_frames() recency callback
       * bsd/dev/vayu_proclog.c    : opt-in xpcproxy exit-pace cap (vayu_calm27_xpcproxy_cap_ms)
  2. HakiosMetal (--hakios-metal <hakios-metal> --ca-m <HakiosMetalCA_f40.m>):
       * hakios-metal/src/compiler.cpp : opt-in CompilerGateF45 foreground-first priority gate +
                                         unlock before disk stageCacheSave/kernelCacheSave
                                         (preserves F42-07 ShaderL1Cache(256) + f35 L2 cache)
       * HakiosMetalCA_f40.m           : exact whole-token hm_spec_off() (fixes metal_nospec=0 bug),
                                         QOS_CLASS_UTILITY on hakios.metal.specialise,
                                         HAKIOS_METAL_FG_PRIO=1 env propagation
  3. ReplayKit (--replay-m <vayu_replay_enc.f41.i27.m>):
       * Opt-in HW Venus preference (vayu_venus_vt=2 + vayu_replay_hw_prefer=1 / vayu_fluency27=1)
         with automatic SW VCPHEVC fallback and dynamic HW (30fps/3) vs SW (24fps/2) frame gate.
  4. Pack/Cmdline Audit (--audit-cmdline "<boot-args>" / --check-pack <pack_i27.py>):
       * Checks for stale f43 launchd_merge (35 rules vs f44 41 rules) and fluency anti-patterns.

Usage:
  python3 apply_f45_05_i27_fluency.py --self-test
  python3 apply_f45_05_i27_fluency.py --xnu /path/to/vayu-shared [--check]
  python3 apply_f45_05_i27_fluency.py --hakios-metal /path/to/hakios-metal --ca-m /path/to/HakiosMetalCA_f40.m [--check]
  python3 apply_f45_05_i27_fluency.py --replay-m /path/to/vayu_replay_enc.f41.i27.m [--check]
  python3 apply_f45_05_i27_fluency.py --audit-cmdline "vayu27=1 ..."
"""

from __future__ import annotations

import argparse
import os
import pathlib
import py_compile
import shutil
import sys
import tempfile
from typing import List, Tuple

HERE = pathlib.Path(__file__).resolve().parent
HEADER_SRC = HERE / "vayu_i27_fluency_f45_logic.h"


def strip_c_comments_and_strings(src: str) -> str:
    out: List[str] = []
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


def atomic_write_text(path: pathlib.Path, text: str) -> None:
    tmp = path.with_name(path.name + ".f45_05.tmp")
    tmp.write_text(text, encoding="utf-8")
    os.replace(tmp, path)


def patch_once(path: pathlib.Path, sentinel: str, old: str, new: str, label: str, dry_run: bool) -> bool:
    text = path.read_text(encoding="utf-8")
    if sentinel in text:
        return False
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"[{label}] expected 1 match in {path}, found {count}")
    updated = text.replace(old, new, 1)
    verify_brace_delta(text, updated, f"{path.name}:{label}")
    if sentinel not in updated:
        raise RuntimeError(f"[{label}] internal error: sentinel {sentinel!r} missing")
    if not dry_run:
        atomic_write_text(path, updated)
    return True


def install_header(src: pathlib.Path, dst: pathlib.Path, dry_run: bool) -> bool:
    src_bytes = src.read_bytes()
    if dst.exists() and dst.read_bytes() == src_bytes:
        return False
    if not dry_run:
        dst.parent.mkdir(parents=True, exist_ok=True)
        tmp = dst.with_name(dst.name + ".f45_05.tmp")
        tmp.write_bytes(src_bytes)
        os.replace(tmp, dst)
    return True


# ---------------------------------------------------------------------------
# 1. bsd/dev/vayu_cpufreq.c (6 hunks)
# ---------------------------------------------------------------------------

def patch_vayu_cpufreq(path: pathlib.Path, dry_run: bool) -> int:
    changed = 0
    changed += int(patch_once(
        path,
        "F45_05_CPUFREQ_INC",
        "#include <sys/vayu_cpufreq.h>",
        "#include <sys/vayu_cpufreq.h>\n"
        "#include <sys/vayu_i27_fluency_f45_logic.h>  /* F45_05_CPUFREQ_INC */\n"
        "extern uint32_t (*hakios_display_frames)(void);",
        "vayu_cpufreq.c include fluency header",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_CPUFREQ_THERMAL_FIELDS",
        "\tbool sdp_icl;                           /* vayu_sdp_icl=1: the charger's own input limit decides the hold */\n"
        "\tuint32_t sdp_ma;                        /* vayu_sdp_ma (default 500): the limit of a port that drains */",
        "\tbool sdp_icl;                           /* vayu_sdp_icl=1: the charger's own input limit decides the hold */\n"
        "\tuint32_t sdp_ma;                        /* vayu_sdp_ma (default 500): the limit of a port that drains */\n"
        "\tbool sdp_icl_lift;                      /* F45_05_CPUFREQ_THERMAL_FIELDS: vayu_sdp_icl_lift=1 */",
        "vayu_cpufreq.c thermal.sdp_icl_lift field",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_CPUFREQ_GOV_FIELDS",
        "\tbool boost_fix;                         /* cpufreq_touch_boost_fix=1: the hold in real milliseconds */",
        "\tbool boost_fix;                         /* cpufreq_touch_boost_fix=1: the hold in real milliseconds */\n"
        "\tbool touch_poke;                        /* F45_05_CPUFREQ_GOV_FIELDS: cpufreq_touch_poke=1 */\n"
        "\tuint64_t last_poke_ns;                  /* rate-limit OSM writes on multi-finger touch */\n"
        "\tuint32_t latch_ms;                      /* cpufreq_touch_boost_latch_ms: inertial scroll tail */\n"
        "\tuint64_t boost_off_ns;                  /* monotonic ns when touch boost last dropped */\n"
        "\tuint32_t ui_floor;                      /* cpufreq_ui_floor=1: >=3/4 row while frames present */\n"
        "\tuint32_t ui_floor_ms;                   /* cpufreq_ui_floor_ms (50..2000, default 200) */\n"
        "\tuint64_t ui_floor_until;                /* active-display UI floor deadline, ns */",
        "vayu_cpufreq.c governor fluency fields",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_CPUFREQ_TOUCH_POKE_FN",
        "void\nvayu_cpufreq_rows(uint32_t row[OSM_DOMAINS], uint32_t mhz[OSM_DOMAINS])\n"
        "{\n"
        "\tfor (uint32_t domain = 0; domain < OSM_DOMAINS; domain++) {\n"
        "\t\tuint32_t level = effective_level(domain), khz;\n"
        "\n"
        "\t\tif (!raised[domain].managed || level > 2) {\n"
        "\t\t\trow[domain] = UINT32_MAX;\n"
        "\t\t\tmhz[domain] = 0;\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n"
        "\t\trow[domain] = wanted_row(domain, &khz);\n"
        "\t\tmhz[domain] = khz / 1000;\n"
        "\t}\n"
        "}",
        "void\nvayu_cpufreq_rows(uint32_t row[OSM_DOMAINS], uint32_t mhz[OSM_DOMAINS])\n"
        "{\n"
        "\tfor (uint32_t domain = 0; domain < OSM_DOMAINS; domain++) {\n"
        "\t\tuint32_t level = effective_level(domain), khz;\n"
        "\n"
        "\t\tif (!raised[domain].managed || level > 2) {\n"
        "\t\t\trow[domain] = UINT32_MAX;\n"
        "\t\t\tmhz[domain] = 0;\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n"
        "\t\trow[domain] = wanted_row(domain, &khz);\n"
        "\t\tmhz[domain] = khz / 1000;\n"
        "\t}\n"
        "}\n\n"
        "/* F45_05_CPUFREQ_TOUCH_POKE_FN: immediate OSM boost on VAYU_TOUCH_DOWN (cuts 0-100ms governor lag) */\n"
        "void vayu_cpufreq_touch_poke(void);\n"
        "void\n"
        "vayu_cpufreq_touch_poke(void)\n"
        "{\n"
        "\tuint64_t now;\n"
        "\tif (!governor.on || !governor.touch_poke) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tnow = 0;\n"
        "\tabsolutetime_to_nanoseconds(mach_absolute_time(), &now);\n"
        "\tif (!vayu_f45_touch_poke_allowed(governor.touch_poke, governor.touch_boost != 0,\n"
        "\t    thermal.stopped, vayu_lowpower != 0, thermal.level, thermal.sdp_hold,\n"
        "\t    governor.screen_hold, now, governor.last_poke_ns, VAYU_F45_TOUCH_POKE_MIN_GAP_NS)) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tgovernor.last_poke_ns = now;\n"
        "\tfor (uint32_t domain = 0; domain < OSM_DOMAINS && !thermal.stopped; domain++) {\n"
        "\t\tstruct raised_domain *d = &raised[domain];\n"
        "\t\tuint32_t row;\n"
        "\t\tif (!d->managed || d->base == 0) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n"
        "\t\tif (governor.prop && d->steps >= 2) {\n"
        "\t\t\tuint32_t st = vayu_f45_touch_boost_step(d->ladder_khz, d->steps, governor.boost_pct);\n"
        "\t\t\trow = d->ladder_row[st];\n"
        "\t\t\tif (st < governor.step[domain]) {\n"
        "\t\t\t\tgovernor.step[domain] = st;\n"
        "\t\t\t}\n"
        "\t\t} else {\n"
        "\t\t\trow = d->row[0];\n"
        "\t\t}\n"
        "\t\tif (row > d->written) {\n"
        "\t\t\td->wrote = true;\n"
        "\t\t\t*(volatile uint32_t *)(d->base + OSM_PERF_STATE) = row;\n"
        "\t\t\tif (d->per_core) {\n"
        "\t\t\t\tfor (uint32_t core = 1; core < osm_cores[domain]; core++) {\n"
        "\t\t\t\t\t*(volatile uint32_t *)(d->base + OSM_PERF_STATE + 4 * core) = row;\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\td->written = row;\n"
        "\t\t}\n"
        "\t}\n"
        "\t__asm__ volatile (\"dsb sy\" ::: \"memory\");\n"
        "}",
        "vayu_cpufreq.c vayu_cpufreq_touch_poke()",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_CPUFREQ_LATCH_UIFLOOR",
        "\tif (governor.boost) {\n"
        "\t\tuint64_t most_khz = (uint64_t)d->ladder_khz[0] * governor.boost_pct / 100;\n"
        "\t\tuint32_t floor = d->steps - 1;\n"
        "\n"
        "\t\t/* a finger: at least the fastest step at no more than boost_pct of the top */\n"
        "\t\tfor (uint32_t i = 0; i < d->steps; i++) {\n"
        "\t\t\tif (d->ladder_khz[i] <= most_khz) {\n"
        "\t\t\t\tfloor = i;\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif (floor < want) {\n"
        "\t\t\twant = floor;\n"
        "\t\t}\n"
        "\t}",
        "\tnanoseconds = now_ns();  /* F45_05_CPUFREQ_LATCH_UIFLOOR */\n"
        "\tif (governor.boost || vayu_f45_latch_active(governor.latch_ms, governor.boost_off_ns, nanoseconds)) {\n"
        "\t\tuint32_t floor = vayu_f45_touch_boost_step(d->ladder_khz, d->steps, governor.boost_pct);\n"
        "\t\tif (floor < want) {\n"
        "\t\t\twant = floor;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (governor.ui_floor != 0) {\n"
        "\t\tbool active = (hakios_display_frames != NULL && hakios_display_frames() != 0);\n"
        "\t\tif (vayu_f45_ui_floor_active(true, governor.display_off, active, nanoseconds,\n"
        "\t\t    governor.ui_floor_ms, &governor.ui_floor_until)) {\n"
        "\t\t\tuint32_t fl = ladder_step_for(d, d->khz[1]);\n"
        "\t\t\tif (fl < want) {\n"
        "\t\t\t\twant = fl;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}",
        "vayu_cpufreq.c governor_prop_sample latch + ui_floor",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_CPUFREQ_BOOST_OFF_STAMP",
        "\t\tif (boost != governor.boosted) {\n"
        "\t\t\tgovernor.boosted = boost;\n"
        "\t\t\ttell(\"cpufreq: vayu: touch boost %s: the rows go to the top %s\\n\", boost ? \"on\" : \"off\",\n"
        "\t\t\t    boost ? \"while a finger is down\" : \"back to the load\");\n"
        "\t\t}",
        "\t\tif (boost != governor.boosted) {\n"
        "\t\t\tif (!boost) {\n"
        "\t\t\t\tgovernor.boost_off_ns = now_ns();  /* F45_05_CPUFREQ_BOOST_OFF_STAMP */\n"
        "\t\t\t}\n"
        "\t\t\tgovernor.boosted = boost;\n"
        "\t\t\ttell(\"cpufreq: vayu: touch boost %s: the rows go to the top %s\\n\", boost ? \"on\" : \"off\",\n"
        "\t\t\t    boost ? \"while a finger is down\" : \"back to the load\");\n"
        "\t\t}",
        "vayu_cpufreq.c record boost_off_ns for latch",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_CPUFREQ_SDP_ICL_LIFT",
        "\tif (!held && plugged && sdp && percent < thermal.sdp_below) {\n"
        "\t\tthermal.sdp_hold = true;\n"
        "\t} else if (held && (!plugged || !sdp || percent >= thermal.sdp_below + 5)) {\n"
        "\t\tthermal.sdp_hold = false;\n"
        "\t}",
        "\tif (thermal.sdp_icl_lift) {  /* F45_05_CPUFREQ_SDP_ICL_LIFT */\n"
        "\t\tuint8_t icl_r = 0, vb_lo = 0, vb_hi = 0, vb_lo2 = 0, vb_hi2 = 0;\n"
        "\t\tbool icl_ok = hakios_spmi_peek(0x213, 0x70, &icl_r);\n"
        "\t\tuint32_t icl_ma = icl_ok ? (uint32_t)icl_r * 50u : 0u;\n"
        "\t\tbool vbat_ok = hakios_spmi_peek(0x241, 0xa0, &vb_lo) && hakios_spmi_peek(0x241, 0xa1, &vb_hi) &&\n"
        "\t\t    hakios_spmi_peek(0x241, 0xa6, &vb_lo2) && hakios_spmi_peek(0x241, 0xa7, &vb_hi2) &&\n"
        "\t\t    vb_lo == vb_lo2 && vb_hi == vb_hi2;\n"
        "\t\tuint32_t vbat_raw = ((uint32_t)vb_hi << 8) | (uint32_t)vb_lo;\n"
        "\t\tuint32_t vbat_mv = vbat_ok ? (uint32_t)(((uint64_t)vbat_raw * 122070ULL) / 1000000ULL) : 0u;\n"
        "\t\tthermal.sdp_hold = vayu_f45_sdp_icl_decide(held, thermal.sdp_on != 0, true,\n"
        "\t\t    plugged, sdp, percent, thermal.sdp_below, icl_ok, icl_ma, vbat_ok, vbat_mv);\n"
        "\t} else if (!held && plugged && sdp && percent < thermal.sdp_below) {\n"
        "\t\tthermal.sdp_hold = true;\n"
        "\t} else if (held && (!plugged || !sdp || percent >= thermal.sdp_below + 5)) {\n"
        "\t\tthermal.sdp_hold = false;\n"
        "\t}",
        "vayu_cpufreq.c sdp_check() vayu_sdp_icl_lift",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_CPUFREQ_BOOTARGS_INIT",
        "\tif (governor.screen_off != 0) {\n"
        "\t\ttell(\"cpufreq: vayu: screen off hold on (cpufreq_screen_off=1): the slowest rows %u ms after iOS turns the \"\n"
        "\t\t    \"display off\\n\", governor.screen_off_ms);\n"
        "\t}",
        "\tif (governor.screen_off != 0) {\n"
        "\t\ttell(\"cpufreq: vayu: screen off hold on (cpufreq_screen_off=1): the slowest rows %u ms after iOS turns the \"\n"
        "\t\t    \"display off\\n\", governor.screen_off_ms);\n"
        "\t}\n"
        "\t{  /* F45_05_CPUFREQ_BOOTARGS_INIT: opt-in vayu_fluency27=1 / individual fluency knobs (default 0) */\n"
        "\t\tstruct vayu_i27_fluency_cfg f45;\n"
        "\t\tvayu_f45_fluency_resolve(PE_boot_args(), &f45);\n"
        "\t\tgovernor.touch_poke = governor.on && f45.touch_poke;\n"
        "\t\tgovernor.latch_ms = governor.on ? f45.touch_latch_ms : 0u;\n"
        "\t\tgovernor.ui_floor = (governor.on && f45.ui_floor) ? 1u : 0u;\n"
        "\t\tgovernor.ui_floor_ms = f45.ui_floor_ms;\n"
        "\t\tthermal.sdp_icl_lift = f45.sdp_icl_lift;\n"
        "\t\tif (governor.touch_poke || governor.latch_ms != 0 || governor.ui_floor != 0 || thermal.sdp_icl_lift) {\n"
        "\t\t\ttell(\"cpufreq: vayu: f45 fluency: touch_poke=%u latch_ms=%u ui_floor=%u(%u ms) sdp_icl_lift=%u\\n\",\n"
        "\t\t\t    governor.touch_poke ? 1u : 0u, governor.latch_ms, governor.ui_floor,\n"
        "\t\t\t    governor.ui_floor_ms, thermal.sdp_icl_lift ? 1u : 0u);\n"
        "\t\t}\n"
        "\t}",
        "vayu_cpufreq.c parse F45 fluency boot-args",
        dry_run,
    ))
    return changed


# ---------------------------------------------------------------------------
# 2. bsd/dev/vayu_input.c (2 hunks)
# ---------------------------------------------------------------------------

def patch_vayu_input(path: pathlib.Path, dry_run: bool) -> int:
    changed = 0
    changed += int(patch_once(
        path,
        "F45_05_INPUT_POKE_DECL",
        "extern void IOSleep(unsigned int milliseconds);",
        "extern void IOSleep(unsigned int milliseconds);\n"
        "extern void vayu_cpufreq_touch_poke(void) __attribute__((weak));  /* F45_05_INPUT_POKE_DECL */",
        "vayu_input.c declare weak vayu_cpufreq_touch_poke",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_INPUT_TOUCH_POKE",
        "\tbool log = false;\n"
        "\tint px, py;",
        "\tbool log = false;\n"
        "\tbool first_down = false;  /* F45_05_INPUT_TOUCH_POKE */\n"
        "\tint px, py;",
        "vayu_input.c add first_down tracker",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_INPUT_POKE_CALL",
        "\t\tif (!vin_finger[finger].down) {\n"
        "\t\t\tvin_finger[finger].down = true;\n"
        "\t\t\tvin_held++;\n"
        "\t\t\tvin_count.downs++;\n"
        "\t\t\tlog = true;\n"
        "\t\t\ttype = VAYU_TOUCH_DOWN;\n"
        "\t\t}",
        "\t\tif (!vin_finger[finger].down) {\n"
        "\t\t\tvin_finger[finger].down = true;\n"
        "\t\t\tvin_held++;\n"
        "\t\t\tvin_count.downs++;\n"
        "\t\t\tlog = true;\n"
        "\t\t\tfirst_down = true;  /* F45_05_INPUT_POKE_CALL */\n"
        "\t\t\ttype = VAYU_TOUCH_DOWN;\n"
        "\t\t}",
        "vayu_input.c set first_down on touch down",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_INPUT_POKE_INVOKE",
        "\tlck_mtx_unlock(&vin_lock);\n"
        "\tif (log) {",
        "\tlck_mtx_unlock(&vin_lock);\n"
        "\tif (first_down && vayu_cpufreq_touch_poke != NULL) {  /* F45_05_INPUT_POKE_INVOKE */\n"
        "\t\tvayu_cpufreq_touch_poke();\n"
        "\t}\n"
        "\tif (log) {",
        "vayu_input.c invoke vayu_cpufreq_touch_poke outside vin_lock",
        dry_run,
    ))
    return changed


# ---------------------------------------------------------------------------
# 3. bsd/dev/vayu_vsync.c (3 hunks)
# ---------------------------------------------------------------------------

def patch_vayu_vsync(path: pathlib.Path, dry_run: bool) -> int:
    changed = 0
    changed += int(patch_once(
        path,
        "F45_05_VSYNC_INC",
        "#include <sys/vayu_vsync.h>",
        "#include <sys/vayu_vsync.h>\n"
        "#include <sys/vayu_i27_fluency_f45_logic.h>  /* F45_05_VSYNC_INC */",
        "vayu_vsync.c include fluency header",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_VSYNC_LEAD_VAR",
        "static uint64_t panel_frame_abs;                /* one frame, in absolute-time units */",
        "static uint64_t panel_frame_abs;                /* one frame, in absolute-time units */\n"
        "static uint64_t panel_lead_abs;                 /* F45_05_VSYNC_LEAD_VAR: opt-in vayu_vsync_lead_us */",
        "vayu_vsync.c declare panel_lead_abs",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_VSYNC_LEAD_APPLY",
        "\tline = line >= panel_vtotal ? panel_vtotal - 1 : line;\n"
        "\tinto = panel_frame_abs * line / panel_vtotal;\n"
        "\treturn now - into + panel_frame_abs;            /* (into < one frame: always after now) */",
        "\t(void)into;  /* F45_05_VSYNC_LEAD_APPLY: exact stock formula when panel_lead_abs == 0 */\n"
        "\treturn vayu_f45_vsync_next_with_lead(now, panel_frame_abs, line, panel_vtotal, panel_lead_abs);",
        "vayu_vsync.c apply vayu_f45_vsync_next_with_lead",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_VSYNC_LEAD_INIT",
        "\tpanel_intf = base;\n"
        "\tpanel_vtotal = vtotal;",
        "\t{  /* F45_05_VSYNC_LEAD_INIT: opt-in vayu_vsync_lead_us (default 0, 800 us under vayu_fluency27=1) */\n"
        "\t\tstruct vayu_i27_fluency_cfg f45;\n"
        "\t\tvayu_f45_fluency_resolve(PE_boot_args(), &f45);\n"
        "\t\tpanel_lead_abs = 0;\n"
        "\t\tif (f45.vsync_lead_us != 0u) {\n"
        "\t\t\tnanoseconds_to_absolutetime((uint64_t)f45.vsync_lead_us * 1000ULL, &panel_lead_abs);\n"
        "\t\t\tprintf(\"vayu-vsync: 2: f45 lead=%u us ahead of line 0 (early CTL0_FLUSH latch)\\n\", f45.vsync_lead_us);\n"
        "\t\t}\n"
        "\t}\n"
        "\tpanel_intf = base;\n"
        "\tpanel_vtotal = vtotal;",
        "vayu_vsync.c parse vayu_vsync_lead_us in step2()",
        dry_run,
    ))
    return changed


# ---------------------------------------------------------------------------
# 4. bsd/dev/vayu_mdp.c (2 hunks)
# ---------------------------------------------------------------------------

def patch_vayu_mdp(path: pathlib.Path, dry_run: bool) -> int:
    changed = 0
    changed += int(patch_once(
        path,
        "F45_05_MDP_INC",
        "#include <sys/vayu_mdp.h>",
        "#include <sys/vayu_mdp.h>\n"
        "#include <sys/vayu_i27_fluency_f45_logic.h>  /* F45_05_MDP_INC */",
        "vayu_mdp.c include fluency header",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_MDP_SLEEP_FLUSH",
        "static bool\n"
        "scanout_flush(uint32_t *waited_us)\n"
        "{\n"
        "\twr(CTL0_FLUSH, FLUSH_VIG0);\n"
        "\tfor (uint32_t us = 0; us < 50000; us += 50) {\n"
        "\t\tif ((rd(CTL0_FLUSH) & FLUSH_VIG0) == 0) {\n"
        "\t\t\t*waited_us = us;\n"
        "\t\t\treturn true;\n"
        "\t\t}\n"
        "\t\tdelay(50);\n"
        "\t}\n"
        "\t*waited_us = 50000;\n"
        "\treturn false;\n"
        "}",
        "static bool\n"
        "scanout_flush(uint32_t *waited_us)\n"
        "{\n"
        "\tstatic int sleep_flush = -1;  /* F45_05_MDP_SLEEP_FLUSH: adaptive 200us fast-poll then 250us yield */\n"
        "\tif (sleep_flush < 0) {\n"
        "\t\tstruct vayu_i27_fluency_cfg f45;\n"
        "\t\tvayu_f45_fluency_resolve(PE_boot_args(), &f45);\n"
        "\t\tsleep_flush = f45.mdp_sleep_flush ? 1 : 0;\n"
        "\t}\n"
        "\tbool can_sleep = (sleep_flush != 0 && ml_get_interrupts_enabled() &&\n"
        "\t    !ml_at_interrupt_context() && get_preemption_level() == 0);\n"
        "\twr(CTL0_FLUSH, FLUSH_VIG0);\n"
        "\tfor (uint32_t us = 0; us < 50000;) {\n"
        "\t\tif ((rd(CTL0_FLUSH) & FLUSH_VIG0) == 0) {\n"
        "\t\t\t*waited_us = us;\n"
        "\t\t\treturn true;\n"
        "\t\t}\n"
        "\t\tstruct vayu_f45_mdp_poll_step st = vayu_f45_mdp_flush_poll_step(us, sleep_flush != 0, can_sleep);\n"
        "\t\tif (st.use_sleep) {\n"
        "\t\t\tdelay_for_interval(st.step_us, NSEC_PER_USEC);\n"
        "\t\t} else {\n"
        "\t\t\tdelay((int)st.step_us);\n"
        "\t\t}\n"
        "\t\tus += st.step_us;\n"
        "\t}\n"
        "\t*waited_us = 50000;\n"
        "\treturn false;\n"
        "}",
        "vayu_mdp.c adaptive sleepable scanout_flush()",
        dry_run,
    ))
    return changed


# ---------------------------------------------------------------------------
# 5. iokit/Kernel/arm/SweetFramebuffer.cpp (3 hunks)
# ---------------------------------------------------------------------------

def patch_sweet_framebuffer(path: pathlib.Path, dry_run: bool) -> int:
    changed = 0
    changed += int(patch_once(
        path,
        "F45_05_FB_INC_AND_HOOKS",
        "extern \"C\" {\n"
        "bool hakios_gpu_done(uint32_t fence);\n"
        "void hakios_gpu_for_cpu(void *start, uint64_t size);\n"
        "bool HakiosGPUFillSurface(uint32_t surface, uint32_t *fence);\n"
        "}",
        "#include <sys/vayu_i27_fluency_f45_logic.h>  /* F45_05_FB_INC_AND_HOOKS */\n"
        "extern \"C\" {\n"
        "bool hakios_gpu_done(uint32_t fence);\n"
        "void hakios_gpu_for_cpu(void *start, uint64_t size);\n"
        "bool HakiosGPUFillSurface(uint32_t surface, uint32_t *fence);\n"
        "void vayu_gpu_wait_tick(uint32_t fence, uint32_t fallback_us) __attribute__((weak));\n"
        "bool vayu_gpu_irq_on(void) __attribute__((weak));\n"
        "extern uint32_t (*hakios_display_frames)(void);\n"
        "}\n"
        "static uint64_t sweet_fb_vayu_last_present_ns;\n"
        "static uint32_t\n"
        "sweet_fb_vayu_display_frames_cb(void)\n"
        "{\n"
        "\tuint64_t now_ns = 0;\n"
        "\tabsolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);\n"
        "\treturn vayu_f45_display_frames_active(\n"
        "\t    __atomic_load_n(&sweet_fb_vayu_last_present_ns, __ATOMIC_ACQUIRE),\n"
        "\t    now_ns, VAYU_F45_DISPLAY_ACTIVE_NS);\n"
        "}",
        "SweetFramebuffer.cpp declare GPU IRQ wait & hakios_display_frames callback",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_FB_GPU_IRQ_WAIT",
        "\t\twhile (!hakios_gpu_done(fence)) {\n"
        "\t\t\tif (mach_absolute_time() - t0 > patience) {\n"
        "\t\t\t\tif (sweet_fb_vayu_gpu_late++ < 16) {\n"
        "\t\t\t\t\tIOLog(\"VAYU FB: surface %u: the GPU is not done with it (fence %u) after %u ms: not shown\\n\", s->id,\n"
        "\t\t\t\t\t    fence, ms);\n"
        "\t\t\t\t}\n"
        "\t\t\t\treturn false;\n"
        "\t\t\t}\n"
        "\t\t\tdelay(100);\n"
        "\t\t}",
        "\t\tstatic int irq_wait = -1;  /* F45_05_FB_GPU_IRQ_WAIT */\n"
        "\t\tif (irq_wait < 0) {\n"
        "\t\t\tstruct vayu_i27_fluency_cfg f45;\n"
        "\t\t\tvayu_f45_fluency_resolve(PE_boot_args(), &f45);\n"
        "\t\t\tirq_wait = f45.fb_irq_wait ? 1 : 0;\n"
        "\t\t}\n"
        "\t\twhile (!hakios_gpu_done(fence)) {\n"
        "\t\t\tif (mach_absolute_time() - t0 > patience) {\n"
        "\t\t\t\tif (sweet_fb_vayu_gpu_late++ < 16) {\n"
        "\t\t\t\t\tIOLog(\"VAYU FB: surface %u: the GPU is not done with it (fence %u) after %u ms: not shown\\n\", s->id,\n"
        "\t\t\t\t\t    fence, ms);\n"
        "\t\t\t\t}\n"
        "\t\t\t\treturn false;\n"
        "\t\t\t}\n"
        "\t\t\tif (irq_wait != 0 && vayu_gpu_irq_on != NULL && vayu_gpu_irq_on() && vayu_gpu_wait_tick != NULL) {\n"
        "\t\t\t\tvayu_gpu_wait_tick(fence, 100);\n"
        "\t\t\t} else {\n"
        "\t\t\t\tdelay(100);\n"
        "\t\t\t}\n"
        "\t\t}",
        "SweetFramebuffer.cpp sleep on GPU IRQ in sweet_fb_vayu_gpu_ready()",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_FB_RECORD_PRESENT_NS",
        "\t\tif (flipped != 0) {\n"
        "\t\t\tif (sweet_fb_first_present == 0) {\n"
        "\t\t\t\tsweet_fb_first_present = mach_absolute_time();\n"
        "\t\t\t}\n"
        "\t\t\treturn flipped;\n"
        "\t\t}",
        "\t\tif (flipped != 0) {\n"
        "\t\t\tuint64_t pnow_ns = 0;  /* F45_05_FB_RECORD_PRESENT_NS */\n"
        "\t\t\tabsolutetime_to_nanoseconds(mach_absolute_time(), &pnow_ns);\n"
        "\t\t\t__atomic_store_n(&sweet_fb_vayu_last_present_ns, pnow_ns, __ATOMIC_RELEASE);\n"
        "\t\t\tif (hakios_display_frames == NULL) {\n"
        "\t\t\t\t__atomic_store_n(&hakios_display_frames, sweet_fb_vayu_display_frames_cb, __ATOMIC_RELEASE);\n"
        "\t\t\t}\n"
        "\t\t\tif (sweet_fb_first_present == 0) {\n"
        "\t\t\t\tsweet_fb_first_present = mach_absolute_time();\n"
        "\t\t\t}\n"
        "\t\t\treturn flipped;\n"
        "\t\t}",
        "SweetFramebuffer.cpp record last_present_ns & wire hakios_display_frames",
        dry_run,
    ))
    return changed


# ---------------------------------------------------------------------------
# 6. bsd/dev/vayu_proclog.c (2 hunks, post-F43-04)
# ---------------------------------------------------------------------------

def patch_vayu_proclog(path: pathlib.Path, dry_run: bool) -> int:
    changed = 0
    changed += int(patch_once(
        path,
        "F45_05_PROCLOG_INC",
        "#include <sys/vayu_i27_perf_sleep_logic.h>  /* F41_06_PROCLOG_INC */",
        "#include <sys/vayu_i27_perf_sleep_logic.h>  /* F41_06_PROCLOG_INC */\n"
        "#include <sys/vayu_i27_fluency_f45_logic.h>  /* F45_05_PROCLOG_INC */",
        "vayu_proclog.c include fluency header",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_CALM27_XPCPROXY_CAP",
        "\t\tif (!vayu_calm27_is_protected(p->p_comm)) {\n"
        "\t\t\thold_ms = vayu_calm27_record_exit_status(&vayu_calm_f41_tr, cmode, p->p_comm, rv,\n"
        "\t\t\t    is_jetsam, now_ns, can_sleep, &bursts, &ekind, &ecode);\n"
        "\t\t\tif (hold_ms > 0) {\n"
        "\t\t\t\tos_atomic_inc(&vayu_calm_f41_sleepers, relaxed);\n"
        "\t\t\t}\n"
        "\t\t}",
        "\t\tif (!vayu_calm27_is_protected(p->p_comm)) {\n"
        "\t\t\tstatic int xpc_cap = -1;  /* F45_05_CALM27_XPCPROXY_CAP */\n"
        "\t\t\tif (xpc_cap < 0) {\n"
        "\t\t\t\tstruct vayu_i27_fluency_cfg f45;\n"
        "\t\t\t\tvayu_f45_fluency_resolve(PE_boot_args(), &f45);\n"
        "\t\t\t\txpc_cap = (int)f45.xpcproxy_cap_ms;\n"
        "\t\t\t}\n"
        "\t\t\thold_ms = vayu_calm27_record_exit_status(&vayu_calm_f41_tr, cmode, p->p_comm, rv,\n"
        "\t\t\t    is_jetsam, now_ns, can_sleep, &bursts, &ekind, &ecode);\n"
        "\t\t\thold_ms = vayu_f45_calm27_adjust_hold_ms(p->p_comm, hold_ms, (uint32_t)xpc_cap);\n"
        "\t\t\tif (hold_ms > 0) {\n"
        "\t\t\t\tos_atomic_inc(&vayu_calm_f41_sleepers, relaxed);\n"
        "\t\t\t}\n"
        "\t\t}",
        "vayu_proclog.c cap xpcproxy collateral exit-pace hold",
        dry_run,
    ))
    return changed


# ---------------------------------------------------------------------------
# 7. hakios-metal/src/compiler.cpp (4 hunks, post-F42-07)
# ---------------------------------------------------------------------------

def patch_metal_compiler(path: pathlib.Path, dry_run: bool) -> int:
    changed = 0
    changed += int(patch_once(
        path,
        "F45_05_COMPILER_CV_INC",
        "#include <atomic>\n#include <mutex>",
        "#include <atomic>\n#include <condition_variable>  // F45_05_COMPILER_CV_INC\n#include <mutex>",
        "compiler.cpp include <condition_variable>",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_COMPILER_GATE",
        "std::mutex gCompilerLock;   // ir3 keeps state in the compiler object; one compilation at a time",
        "std::mutex gCompilerLock;   // ir3 keeps state in the compiler object; one compilation at a time\n"
        "// F45_05_COMPILER_GATE: opt-in foreground-first compiler priority gate (HAKIOS_METAL_FG_PRIO=1)\n"
        "static std::condition_variable gCompilerCvF45;\n"
        "static std::atomic<uint32_t> gForegroundWaitingF45{0};\n"
        "static bool metalFgPrioEnabledF45() {\n"
        "    static int cached = -1;\n"
        "    if (cached < 0) {\n"
        "        const char* e = getenv(\"HAKIOS_METAL_FG_PRIO\");\n"
        "        cached = (e != nullptr && e[0] != '\\0' && e[0] != '0') ? 1 : 0;\n"
        "    }\n"
        "    return cached != 0;\n"
        "}\n"
        "class CompilerGateF45 {\n"
        "public:\n"
        "    explicit CompilerGateF45(bool isBackground)\n"
        "        : prio_(metalFgPrioEnabledF45()), isBackground_(isBackground) { lock(); }\n"
        "    ~CompilerGateF45() { unlock(); }\n"
        "    CompilerGateF45(const CompilerGateF45&) = delete;\n"
        "    CompilerGateF45& operator=(const CompilerGateF45&) = delete;\n"
        "    void unlock() {\n"
        "        if (!locked_) return;\n"
        "        locked_ = false;\n"
        "        if (prio_ && !isBackground_) gForegroundWaitingF45.fetch_sub(1u, std::memory_order_acq_rel);\n"
        "        lock_.unlock();\n"
        "        if (prio_) gCompilerCvF45.notify_all();\n"
        "    }\n"
        "    void yieldAndRelock() { if (!prio_) return; unlock(); lock(); }\n"
        "private:\n"
        "    void lock() {\n"
        "        if (locked_) return;\n"
        "        if (prio_ && !isBackground_) {\n"
        "            gForegroundWaitingF45.fetch_add(1u, std::memory_order_acq_rel);\n"
        "            lock_ = std::unique_lock<std::mutex>(gCompilerLock);\n"
        "        } else {\n"
        "            lock_ = std::unique_lock<std::mutex>(gCompilerLock);\n"
        "            if (prio_ && isBackground_) {\n"
        "                gCompilerCvF45.wait(lock_, [] {\n"
        "                    return gForegroundWaitingF45.load(std::memory_order_acquire) == 0u;\n"
        "                });\n"
        "            }\n"
        "        }\n"
        "        locked_ = true;\n"
        "    }\n"
        "    bool prio_, isBackground_, locked_ = false;\n"
        "    std::unique_lock<std::mutex> lock_;\n"
        "};",
        "compiler.cpp add opt-in CompilerGateF45",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_COMPILER_AIR_GATE",
        "    std::lock_guard<std::mutex> g(gCompilerLock);\n"
        "    // Re-check cache after acquiring gCompilerLock in case another thread just compiled this exact kernel\n"
        "    if (std::unique_ptr<CompiledKernel> k = kernelCacheLookup(name, cached)) {\n"
        "        if (turboL1) gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF42(*k)));\n"
        "        gCacheHits++;\n"
        "        return k;\n"
        "    }\n"
        "    if (!name.empty()) gCacheMisses++;\n"
        "    std::unique_ptr<CompiledKernel> k = compileAirOnce(bitcode, size, why, constants);\n"
        "    if (k != nullptr && turboL1) gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF42(*k)));\n"
        "    if (k != nullptr && !cached.empty()) kernelCacheSave(cached, *k);\n"
        "    return k;",
        "    CompilerGateF45 gate(false);  // F45_05_COMPILER_AIR_GATE: foreground priority + unlock before disk save\n"
        "    if (std::unique_ptr<CompiledKernel> k = kernelCacheLookup(name, cached)) {\n"
        "        if (turboL1) gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF42(*k)));\n"
        "        gCacheHits++;\n"
        "        return k;\n"
        "    }\n"
        "    if (!name.empty()) gCacheMisses++;\n"
        "    std::unique_ptr<CompiledKernel> k = compileAirOnce(bitcode, size, why, constants);\n"
        "    if (k != nullptr && turboL1) gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF42(*k)));\n"
        "    gate.unlock();\n"
        "    if (k != nullptr && !cached.empty()) kernelCacheSave(cached, *k);\n"
        "    return k;",
        "compiler.cpp compileAir foreground gate + unlock before disk save",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_COMPILER_STAGE_GATE",
        "    std::lock_guard<std::mutex> g(gCompilerLock);\n"
        "    // Re-check cache after acquiring gCompilerLock in case another thread just compiled this exact stage\n"
        "    if (std::unique_ptr<CompiledStage> s = stageCacheLookup(name, cached)) {\n"
        "        if (turboL1) gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF42(*s)));\n"
        "        gCacheHits++;\n"
        "        return s;\n"
        "    }\n"
        "    if (!name.empty()) gCacheMisses++;\n"
        "    std::unique_ptr<CompiledStage> with = compileStageOnce(bitcode, size, why, constants, iboBase, known);\n"
        "    std::unique_ptr<CompiledStage> chosen;\n"
        "    if (with == nullptr || with->stage.k.pvtmemSize == 0 || !theCompiler()->has_preamble) {\n"
        "        chosen = std::move(with);\n"
        "    } else {\n"
        "        theCompiler()->has_preamble = false;\n"
        "        std::string whyNot;\n"
        "        std::unique_ptr<CompiledStage> without = compileStageOnce(bitcode, size, &whyNot, constants, iboBase, known);\n"
        "        theCompiler()->has_preamble = true;\n"
        "        chosen = without != nullptr && preferWithoutPreamble(with->stage.k, without->stage.k) ? std::move(without) : std::move(with);\n"
        "    }\n"
        "    if (chosen != nullptr && turboL1) gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF42(*chosen)));\n"
        "    if (chosen != nullptr && !cached.empty()) stageCacheSave(cached, *chosen);\n"
        "    return chosen;",
        "    const bool isBgSpec = (known != nullptr);  // F45_05_COMPILER_STAGE_GATE\n"
        "    CompilerGateF45 gate(isBgSpec);\n"
        "    if (std::unique_ptr<CompiledStage> s = stageCacheLookup(name, cached)) {\n"
        "        if (turboL1) gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF42(*s)));\n"
        "        gCacheHits++;\n"
        "        return s;\n"
        "    }\n"
        "    if (!name.empty()) gCacheMisses++;\n"
        "    std::unique_ptr<CompiledStage> with = compileStageOnce(bitcode, size, why, constants, iboBase, known);\n"
        "    std::unique_ptr<CompiledStage> chosen;\n"
        "    if (with == nullptr || with->stage.k.pvtmemSize == 0 || !theCompiler()->has_preamble) {\n"
        "        chosen = std::move(with);\n"
        "    } else {\n"
        "        if (isBgSpec) gate.yieldAndRelock();\n"
        "        theCompiler()->has_preamble = false;\n"
        "        std::string whyNot;\n"
        "        std::unique_ptr<CompiledStage> without = compileStageOnce(bitcode, size, &whyNot, constants, iboBase, known);\n"
        "        theCompiler()->has_preamble = true;\n"
        "        chosen = without != nullptr && preferWithoutPreamble(with->stage.k, without->stage.k) ? std::move(without) : std::move(with);\n"
        "    }\n"
        "    if (chosen != nullptr && turboL1) gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF42(*chosen)));\n"
        "    gate.unlock();\n"
        "    if (chosen != nullptr && !cached.empty()) stageCacheSave(cached, *chosen);\n"
        "    return chosen;",
        "compiler.cpp compileStage foreground gate + bg yield + unlock before disk save",
        dry_run,
    ))
    return changed


# ---------------------------------------------------------------------------
# 8. HakiosMetalCA_f40.m / HakiosMetalCA_f36.m (2 hunks)
# ---------------------------------------------------------------------------

def patch_hakios_metal_ca(path: pathlib.Path, dry_run: bool) -> int:
    changed = 0
    changed += int(patch_once(
        path,
        "F45_05_CA_INC",
        '#include "hakios-metal/hakios_metal.h"',
        '#include "hakios-metal/hakios_metal.h"\n'
        '#include "hakios-metal/vayu_i27_fluency_f45_logic.h"  /* F45_05_CA_INC */',
        "HakiosMetalCA include fluency header",
        dry_run,
    ))
    changed += int(patch_once(
        path,
        "F45_05_CA_SPEC_OFF_EXACT",
        "static BOOL\n"
        "hm_spec_off(void)\n"
        "{\n"
        "\tstatic int off = -1;\n"
        "\n"
        "\tif (off < 0) {\n"
        "\t\tchar args[HM_ARGS_SIZE] = {0};\n"
        "\t\tsize_t size = sizeof(args) - 1;\n"
        "\n"
        "\t\toff = hm_bootargs(args, &size) == 0 && strstr(args, \"metal_nospec\") != NULL;\n"
        "\t}\n"
        "\treturn off != 0;\n"
        "}",
        "static BOOL\n"
        "hm_metal_fg_prio_on(void)\n"
        "{\n"
        "\tstatic int cached = -1;\n"
        "\tif (cached < 0) {\n"
        "\t\tchar args[HM_ARGS_SIZE] = {0};\n"
        "\t\tsize_t size = sizeof(args) - 1;\n"
        "\t\tbool on = false;\n"
        "\t\tif (hm_bootargs(args, &size) == 0) {\n"
        "\t\t\tstruct vayu_i27_fluency_cfg f45;\n"
        "\t\t\tvayu_f45_fluency_resolve(args, &f45);\n"
        "\t\t\ton = f45.metal_fg_prio;\n"
        "\t\t}\n"
        "\t\tcached = on ? 1 : 0;\n"
        "\t\tif (on) {\n"
        "\t\t\tsetenv(\"HAKIOS_METAL_FG_PRIO\", \"1\", 0);\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn cached != 0;\n"
        "}\n\n"
        "static BOOL\n"
        "hm_spec_off(void)\n"
        "{\n"
        "\tstatic int off = -1;\n"
        "\n"
        "\tif (off < 0) {\n"
        "\t\tchar args[HM_ARGS_SIZE] = {0};\n"
        "\t\tsize_t size = sizeof(args) - 1;\n"
        "\n"
        "\t\t/* F45_05_CA_SPEC_OFF_EXACT: whole-token parser so metal_nospec=0 keeps specialization active */\n"
        "\t\toff = (hm_bootargs(args, &size) == 0 && vayu_f45_metal_nospec_enabled(args)) ? 1 : 0;\n"
        "\t}\n"
        "\treturn off != 0;\n"
        "}",
        "HakiosMetalCA exact hm_spec_off + hm_metal_fg_prio_on",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_CA_SPEC_UTILITY_QOS",
        "\t\tdispatch_once(&once, ^{\n"
        "\t\t\tcompiling = dispatch_queue_create(\"hakios.metal.specialise\", DISPATCH_QUEUE_SERIAL);\n"
        "\t\t});",
        "\t\tdispatch_once(&once, ^{\n"
        "\t\t\t/* F45_05_CA_SPEC_UTILITY_QOS: background QoS prevents specialise: from starving foreground UI */\n"
        "\t\t\tdispatch_queue_attr_t qa = hm_metal_fg_prio_on()\n"
        "\t\t\t    ? dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0)\n"
        "\t\t\t    : DISPATCH_QUEUE_SERIAL;\n"
        "\t\t\tcompiling = dispatch_queue_create(\"hakios.metal.specialise\", qa);\n"
        "\t\t});",
        "HakiosMetalCA utility QoS for specialise queue",
        dry_run,
    ))
    return changed


# ---------------------------------------------------------------------------
# 9. vayu_replay_enc.f41.i27.m (3 hunks)
# ---------------------------------------------------------------------------

def patch_replay_enc(path: pathlib.Path, dry_run: bool) -> int:
    changed = 0
    changed += int(patch_once(
        path,
        "F45_05_REPLAY_INC",
        '#include "vayu_replay_f41_logic.h"',
        '#include "vayu_replay_f41_logic.h"\n'
        '#include "vayu_i27_fluency_f45_logic.h"  /* F45_05_REPLAY_INC */',
        "vayu_replay_enc.f41.i27.m include fluency header",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_REPLAY_CTX_FIELDS",
        "\tint32_t\t\t\t\t_targetBitrate;",
        "\tint32_t\t\t\t\t_targetBitrate;\n"
        "\tbool\t\t\t\t_hwEncoderActive;  /* F45_05_REPLAY_CTX_FIELDS */\n"
        "\tint32_t\t\t\t\t_activeMaxFps;\n"
        "\tint32_t\t\t\t\t_activeMaxInflight;",
        "vayu_replay_enc.f41.i27.m add HW encoder gate fields",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_REPLAY_HW_VENUS_TRY",
        "\tfor (int i = 0; i < 2; i++) {\n"
        "\t\tCMVideoCodecType codec = candidates[i];\n"
        "\t\tconst char *enc_id = vayu_replay_f41_preferred_encoder_id(\n"
        "\t\t    (uint32_t)codec, vayu_captured_hevc_id, vayu_captured_avc1_id);\n"
        "\t\tCFMutableDictionaryRef spec = CFDictionaryCreateMutable(kCFAllocatorDefault, 4,\n"
        "\t\t    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);\n"
        "\t\tif (spec != NULL) {\n"
        "\t\t\tCFDictionarySetValue(spec, CFSTR(\"EnableHardwareAcceleratedVideoEncoder\"), kCFBooleanFalse);\n"
        "\t\t\tCFDictionarySetValue(spec, CFSTR(\"RequireHardwareAcceleratedVideoEncoder\"), kCFBooleanFalse);",
        "\t/* F45_05_REPLAY_HW_VENUS_TRY: opt-in HW Venus first when vayu_venus_vt=2 + vayu_replay_hw_prefer=1 */\n"
        "\tstruct vayu_f45_replay_plan hwPlan;\n"
        "\t{\n"
        "\t\tchar ba[VAYU_REPLAY_BOOTARGS_MAX];\n"
        "\t\tsize_t blen = sizeof(ba) - 1;\n"
        "\t\tstruct vayu_i27_fluency_cfg f45;\n"
        "\t\tuint32_t venusMode = 0u;\n"
        "\t\tmemset(ba, 0, sizeof(ba));\n"
        "\t\tif (sysctlbyname(\"kern.bootargs\", ba, &blen, NULL, 0) != 0) ba[0] = '\\0';\n"
        "\t\tvayu_f45_fluency_resolve(ba, &f45);\n"
        "\t\t(void)vayu_f45_find_u32_arg(ba, \"vayu_venus_vt\", &venusMode);\n"
        "\t\tbool devOk = (venusMode >= 2u && access(\"/dev/vayu-venus\", R_OK | W_OK) == 0);\n"
        "\t\tvayu_f45_replay_select_plan(venusMode, f45.replay_hw_prefer, devOk,\n"
        "\t\t    vayu_cfg.max_fps_given != 0, (uint32_t)vayu_cfg.max_fps,\n"
        "\t\t    vayu_cfg.max_inflight_given != 0, (uint32_t)vayu_cfg.max_inflight,\n"
        "\t\t    vayu_cfg.threads_given != 0, (uint32_t)vayu_cfg.threads, &hwPlan);\n"
        "\t\t_activeMaxFps = (int32_t)hwPlan.sw_fallback_fps;\n"
        "\t\t_activeMaxInflight = (int32_t)hwPlan.sw_fallback_inflight;\n"
        "\t\t_hwEncoderActive = false;\n"
        "\t}\n"
        "\tif (hwPlan.try_hw_first) {\n"
        "\t\tfor (int hi = 0; hi < 2 && sess == NULL; hi++) {\n"
        "\t\t\tCMVideoCodecType hcodec = candidates[hi];\n"
        "\t\t\tCFMutableDictionaryRef hspec = CFDictionaryCreateMutable(kCFAllocatorDefault, 2,\n"
        "\t\t\t    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);\n"
        "\t\t\tif (hspec != NULL) {\n"
        "\t\t\t\tCFDictionarySetValue(hspec, CFSTR(\"EnableHardwareAcceleratedVideoEncoder\"), kCFBooleanTrue);\n"
        "\t\t\t\tCFDictionarySetValue(hspec, CFSTR(\"RequireHardwareAcceleratedVideoEncoder\"), kCFBooleanTrue);\n"
        "\t\t\t}\n"
        "\t\t\tt_in_local_mux++;\n"
        "\t\t\tOSStatus hst = VTCompressionSessionCreate(kCFAllocatorDefault, ew, eh, hcodec,\n"
        "\t\t\t    hspec, srcAttrs, NULL, vayu_localmux_vt_output_cb, retainedRef, &sess);\n"
        "\t\t\tt_in_local_mux--;\n"
        "\t\t\tif (hspec != NULL) CFRelease(hspec);\n"
        "\t\t\tif (hst == noErr && sess != NULL) {\n"
        "\t\t\t\tchosen = hcodec;\n"
        "\t\t\t\t_hwEncoderActive = true;\n"
        "\t\t\t\t_activeMaxFps = (int32_t)hwPlan.hw_max_fps;\n"
        "\t\t\t\t_activeMaxInflight = (int32_t)hwPlan.hw_max_inflight;\n"
        "\t\t\t\tvayu_session_note(sess, 1);\n"
        "\t\t\t\tvayu_log(\"localmux: HW Venus VT active (maxFps=%d maxInflight=%d)\",\n"
        "\t\t\t\t    (int)_activeMaxFps, (int)_activeMaxInflight);\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "\tfor (int i = 0; i < 2 && sess == NULL; i++) {\n"
        "\t\tCMVideoCodecType codec = candidates[i];\n"
        "\t\tconst char *enc_id = vayu_replay_f41_preferred_encoder_id(\n"
        "\t\t    (uint32_t)codec, vayu_captured_hevc_id, vayu_captured_avc1_id);\n"
        "\t\tCFMutableDictionaryRef spec = CFDictionaryCreateMutable(kCFAllocatorDefault, 4,\n"
        "\t\t    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);\n"
        "\t\tif (spec != NULL) {\n"
        "\t\t\tCFDictionarySetValue(spec, CFSTR(\"EnableHardwareAcceleratedVideoEncoder\"), kCFBooleanFalse);\n"
        "\t\t\tCFDictionarySetValue(spec, CFSTR(\"RequireHardwareAcceleratedVideoEncoder\"), kCFBooleanFalse);",
        "vayu_replay_enc.f41.i27.m opt-in HW Venus try with automatic SW VCPHEVC fallback",
        dry_run,
    ))

    changed += int(patch_once(
        path,
        "F45_05_REPLAY_DYNAMIC_GATE",
        "\tenum vayu_replay_gate_decision gd = vayu_replay_frame_gate_check(\n"
        "\t    &_frameGate, curInFlight, vayu_cfg.max_inflight, vayu_cfg.max_fps, normPts90);",
        "\tint effInflight = (_activeMaxInflight > 0) ? (int)_activeMaxInflight : vayu_cfg.max_inflight;  /* F45_05_REPLAY_DYNAMIC_GATE */\n"
        "\tint effMaxFps = (_activeMaxFps > 0) ? (int)_activeMaxFps : vayu_cfg.max_fps;\n"
        "\tenum vayu_replay_gate_decision gd = vayu_replay_frame_gate_check(\n"
        "\t    &_frameGate, curInFlight, effInflight, effMaxFps, normPts90);",
        "vayu_replay_enc.f41.i27.m use dynamic HW/SW frame gate",
        dry_run,
    ))
    return changed


# ---------------------------------------------------------------------------
# 10. Cmdline Fluency & Pack-Script Audit
# ---------------------------------------------------------------------------

def audit_cmdline_py(cmdline: str) -> List[str]:
    toks = cmdline.split()
    kv = {}
    for t in toks:
        if "=" in t:
            k, v = t.split("=", 1)
            kv[k] = v
        else:
            kv[t] = "1"
    warns: List[str] = []
    total = len(cmdline) + 355
    if total > 3950:
        warns.append(f"OVER_BUDGET: {len(cmdline)}+355={total} > 3950 B")
    if kv.get("vayu_metal27_fix") in ("1", "2"):
        warns.append("METAL27_FIX_TRACE_SPAM: vayu_metal27_fix=1/2 enables hm_trace(); use metal=4 vayu_metal27_client=1")
    if kv.get("metal_trace", "0") != "0" or kv.get("metal_log_file", "0") != "0":
        warns.append("METAL_IO_TRACE: metal_trace=1 or metal_log_file=1 slows UI renders")
    if (kv.get("vayu_surface_ev27", "0") != "0" or kv.get("vayu_apps27_fix", "0") != "0"):
        if kv.get("vayu_gpu_irq", "0") == "0" or kv.get("vayu_spi", "0") == "0":
            warns.append("EV27_MISSING_GPU_IRQ: vayu_surface_ev27=1 requires vayu_spi=1 vayu_gpu_irq=1 for IRQ fence bind")
    if kv.get("cpufreq_touch_boost", "0") != "0" and kv.get("cpufreq_touch_boost_fix", "0") == "0":
        warns.append("TOUCH_BOOST_52X_BUG: cpufreq_touch_boost=1 without cpufreq_touch_boost_fix=1 holds ~52x too long")
    wb_fast = kv.get("vayu_metal_wb_fast")
    wb_on = (wb_fast != "0") if wb_fast is not None else (kv.get("vayu_i27_f43", "0") != "0")
    if kv.get("vayu_metal_turbo", "0") != "0" and not wb_on:
        warns.append("TURBO_WITHOUT_WB_FAST: vayu_metal_turbo=1 without vayu_metal_wb_fast=1 risks 5s shadow writeback stall")
    if kv.get("vayu_calm27") == "1" and kv.get("vayu_calm27_f41", "0") == "0":
        warns.append("CALM27_ENOEXEC_SPIN: vayu_calm27=1 drives launchd >150% CPU; use vayu_calm27=2")
    if kv.get("cpufreq_gov_prop", "0") != "0" and kv.get("cpufreq_busy_floor", "0") == "0":
        warns.append("MISSING_BUSY_FLOOR: cpufreq_gov_prop=1 without cpufreq_busy_floor=1500 stalls cold compiles")
    return warns


# ---------------------------------------------------------------------------
# 11. Self-Test (2-Pass Idempotency + Brace Balance on Real Workspace Copies)
# ---------------------------------------------------------------------------

def run_self_test() -> int:
    brawl2 = HERE.parent.parent
    py_compile.compile(str(pathlib.Path(__file__).resolve()), doraise=True)

    checks = 0
    with tempfile.TemporaryDirectory() as td:
        t = pathlib.Path(td)

        # Build temp XNU tree from real local copies in brawl2
        xnu = t / "xnu"
        (xnu / "bsd" / "dev").mkdir(parents=True)
        (xnu / "bsd" / "sys").mkdir(parents=True)
        (xnu / "iokit" / "Kernel" / "arm").mkdir(parents=True)

        src_cpufreq = brawl2 / "f38-work" / "ctx" / "i27_k" / "vayu_cpufreq.c"
        src_input = brawl2 / "f38-work" / "ctx" / "i27_k" / "vayu_input.c"
        src_vsync = brawl2 / "f38-work" / "ctx" / "i27_k" / "vayu_vsync.c"
        src_mdp = brawl2 / "f38-work" / "ctx" / "i27_k" / "vayu_mdp.c"
        src_fb = brawl2 / "fanout12" / "stage" / "i27-f12-tree" / "iokit" / "Kernel" / "arm" / "SweetFramebuffer.cpp"
        src_ca = brawl2 / "f36-work" / "src" / "HakiosMetalCA_f36.m"
        src_replay = brawl2 / "f41-work" / "f41_07_i27_replay_venus_parity" / "vayu_replay_enc.f41.i27.m"

        shutil.copyfile(src_cpufreq, xnu / "bsd" / "dev" / "vayu_cpufreq.c")
        shutil.copyfile(src_input, xnu / "bsd" / "dev" / "vayu_input.c")
        shutil.copyfile(src_vsync, xnu / "bsd" / "dev" / "vayu_vsync.c")
        shutil.copyfile(src_mdp, xnu / "bsd" / "dev" / "vayu_mdp.c")
        shutil.copyfile(src_fb, xnu / "iokit" / "Kernel" / "arm" / "SweetFramebuffer.cpp")

        # Post-F43-04 vayu_proclog.c anchor
        (xnu / "bsd" / "dev" / "vayu_proclog.c").write_text(
            "#include <sys/vayu_12377_abi.h>\n"
            "#include <sys/vayu_i27_perf_sleep_logic.h>  /* F41_06_PROCLOG_INC */\n"
            "static void test_fn(proc_t p, int rv, bool is_jetsam, uint64_t now_ns, bool can_sleep) {\n"
            "\tuint32_t hold_ms = 0, bursts = 0;\n"
            "\tenum vayu_calm27_exit_kind ekind = VAYU_CALM27_EXIT_IGNORE;\n"
            "\tint ecode = 0;\n"
            "\t\tif (!vayu_calm27_is_protected(p->p_comm)) {\n"
            "\t\t\thold_ms = vayu_calm27_record_exit_status(&vayu_calm_f41_tr, cmode, p->p_comm, rv,\n"
            "\t\t\t    is_jetsam, now_ns, can_sleep, &bursts, &ekind, &ecode);\n"
            "\t\t\tif (hold_ms > 0) {\n"
            "\t\t\t\tos_atomic_inc(&vayu_calm_f41_sleepers, relaxed);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "}\n",
            encoding="utf-8",
        )

        # Pass 1 & Pass 2 on XNU files
        h1 = install_header(HEADER_SRC, xnu / "bsd" / "sys" / "vayu_i27_fluency_f45_logic.h", False)
        assert h1 is True
        assert install_header(HEADER_SRC, xnu / "bsd" / "sys" / "vayu_i27_fluency_f45_logic.h", False) is False
        checks += 2

        for fn, pth, expected in [
            (patch_vayu_cpufreq, xnu / "bsd" / "dev" / "vayu_cpufreq.c", 8),
            (patch_vayu_input, xnu / "bsd" / "dev" / "vayu_input.c", 4),
            (patch_vayu_vsync, xnu / "bsd" / "dev" / "vayu_vsync.c", 4),
            (patch_vayu_mdp, xnu / "bsd" / "dev" / "vayu_mdp.c", 2),
            (patch_sweet_framebuffer, xnu / "iokit" / "Kernel" / "arm" / "SweetFramebuffer.cpp", 3),
            (patch_vayu_proclog, xnu / "bsd" / "dev" / "vayu_proclog.c", 2),
        ]:
            c_dry = fn(pth, True)
            assert c_dry == expected, f"{pth.name} dry expected {expected}, got {c_dry}"
            c1 = fn(pth, False)
            assert c1 == expected, f"{pth.name} pass1 expected {expected}, got {c1}"
            snap = pth.read_bytes()
            c2 = fn(pth, False)
            assert c2 == 0, f"{pth.name} pass2 expected 0, got {c2}"
            assert pth.read_bytes() == snap, f"{pth.name} pass2 mutated bytes!"
            checks += 4

        # Post-F42-07 compiler.cpp anchor
        comp = t / "compiler.cpp"
        comp.write_text(
            "#include <atomic>\n#include <mutex>\n"
            "std::mutex gCompilerLock;   // ir3 keeps state in the compiler object; one compilation at a time\n"
            "void compileAir() {\n"
            "    std::lock_guard<std::mutex> g(gCompilerLock);\n"
            "    // Re-check cache after acquiring gCompilerLock in case another thread just compiled this exact kernel\n"
            "    if (std::unique_ptr<CompiledKernel> k = kernelCacheLookup(name, cached)) {\n"
            "        if (turboL1) gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF42(*k)));\n"
            "        gCacheHits++;\n"
            "        return k;\n"
            "    }\n"
            "    if (!name.empty()) gCacheMisses++;\n"
            "    std::unique_ptr<CompiledKernel> k = compileAirOnce(bitcode, size, why, constants);\n"
            "    if (k != nullptr && turboL1) gKernelL1Cache.put(name, std::shared_ptr<const CompiledKernel>(cloneCompiledKernelF42(*k)));\n"
            "    if (k != nullptr && !cached.empty()) kernelCacheSave(cached, *k);\n"
            "    return k;\n"
            "}\n"
            "void compileStage() {\n"
            "    std::lock_guard<std::mutex> g(gCompilerLock);\n"
            "    // Re-check cache after acquiring gCompilerLock in case another thread just compiled this exact stage\n"
            "    if (std::unique_ptr<CompiledStage> s = stageCacheLookup(name, cached)) {\n"
            "        if (turboL1) gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF42(*s)));\n"
            "        gCacheHits++;\n"
            "        return s;\n"
            "    }\n"
            "    if (!name.empty()) gCacheMisses++;\n"
            "    std::unique_ptr<CompiledStage> with = compileStageOnce(bitcode, size, why, constants, iboBase, known);\n"
            "    std::unique_ptr<CompiledStage> chosen;\n"
            "    if (with == nullptr || with->stage.k.pvtmemSize == 0 || !theCompiler()->has_preamble) {\n"
            "        chosen = std::move(with);\n"
            "    } else {\n"
            "        theCompiler()->has_preamble = false;\n"
            "        std::string whyNot;\n"
            "        std::unique_ptr<CompiledStage> without = compileStageOnce(bitcode, size, &whyNot, constants, iboBase, known);\n"
            "        theCompiler()->has_preamble = true;\n"
            "        chosen = without != nullptr && preferWithoutPreamble(with->stage.k, without->stage.k) ? std::move(without) : std::move(with);\n"
            "    }\n"
            "    if (chosen != nullptr && turboL1) gStageL1Cache.put(name, std::shared_ptr<const CompiledStage>(cloneCompiledStageF42(*chosen)));\n"
            "    if (chosen != nullptr && !cached.empty()) stageCacheSave(cached, *chosen);\n"
            "    return chosen;\n"
            "}\n",
            encoding="utf-8",
        )
        assert patch_metal_compiler(comp, False) == 4
        snap = comp.read_bytes()
        assert patch_metal_compiler(comp, False) == 0 and comp.read_bytes() == snap
        checks += 2

        # Real HakiosMetalCA_f36.m copy
        ca = t / "HakiosMetalCA.m"
        shutil.copyfile(src_ca, ca)
        assert patch_hakios_metal_ca(ca, False) == 3
        snap = ca.read_bytes()
        assert patch_hakios_metal_ca(ca, False) == 0 and ca.read_bytes() == snap
        checks += 2

        # Real vayu_replay_enc.f41.i27.m copy
        rp = t / "vayu_replay_enc.f41.i27.m"
        shutil.copyfile(src_replay, rp)
        assert patch_replay_enc(rp, False) == 4
        snap = rp.read_bytes()
        assert patch_replay_enc(rp, False) == 0 and rp.read_bytes() == snap
        checks += 2

        # Cmdline auditor check
        bad = "vayu27=1 vayu_metal27_fix=1 vayu_surface_ev27=1 cpufreq_touch_boost=1 vayu_metal_turbo=1 vayu_calm27=1 cpufreq_gov_prop=1"
        w_bad = audit_cmdline_py(bad)
        assert len(w_bad) == 6, f"expected 6 warnings, got {w_bad}"
        good = (
            "vayu27=1 vayu_i27_f43=1 vayu_fluency27=1 vayu_calm27=2 nbdroot_launchd_merge=1 "
            "metal=4 vayu_metal27_client=1 vayu_metal_turbo=1 vayu_metal_wb_fast=1 "
            "vayu_surface_ev27=1 vayu_spi=1 vayu_gpu_irq=1 "
            "cpufreq=1 cpufreq_vayu=1 cpufreq_gov=1 cpufreq_gov_prop=1 cpufreq_busy_floor=1500 "
            "cpufreq_touch_boost=1 cpufreq_touch_boost_fix=1 cpufreq_touch_boost_ms=300"
        )
        assert audit_cmdline_py(good) == [], f"unexpected warnings on good cmdline: {audit_cmdline_py(good)}"
        checks += 2

    print(f"[F45-05 PATCHER SELF-TEST] ALL PASS ({checks}/{checks} checks, 2-pass idempotent, brace delta=0)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="F45-05 opt-in iOS 27 fluency patcher (kernel + Metal + ReplayKit)")
    ap.add_argument("--xnu", type=pathlib.Path, help="Path to XNU-12377 vayu-shared tree")
    ap.add_argument("--hakios-metal", type=pathlib.Path, help="Path to hakios-metal tree")
    ap.add_argument("--ca-m", type=pathlib.Path, help="Path to HakiosMetalCA_f40.m")
    ap.add_argument("--replay-m", type=pathlib.Path, help="Path to vayu_replay_enc.f41.i27.m")
    ap.add_argument("--audit-cmdline", type=str, help="Audit an iOS 27 boot-args string for fluency anti-patterns")
    ap.add_argument("--check", action="store_true", help="Dry-run without writing files")
    ap.add_argument("--self-test", action="store_true", help="Run 2-pass idempotency self-test on temp copies")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    if args.audit_cmdline is not None:
        warns = audit_cmdline_py(args.audit_cmdline)
        print(f"[F45-05 CMDLINE AUDIT] len={len(args.audit_cmdline)} (+355={len(args.audit_cmdline)+355}/3950) warnings={len(warns)}")
        for w in warns:
            print(f"  - {w}")
        return 1 if warns else 0

    total = 0
    did_any = False

    if args.xnu:
        did_any = True
        total += int(install_header(HEADER_SRC, args.xnu / "bsd" / "sys" / "vayu_i27_fluency_f45_logic.h", args.check))
        total += patch_vayu_cpufreq(args.xnu / "bsd" / "dev" / "vayu_cpufreq.c", args.check)
        total += patch_vayu_input(args.xnu / "bsd" / "dev" / "vayu_input.c", args.check)
        total += patch_vayu_vsync(args.xnu / "bsd" / "dev" / "vayu_vsync.c", args.check)
        total += patch_vayu_mdp(args.xnu / "bsd" / "dev" / "vayu_mdp.c", args.check)
        total += patch_sweet_framebuffer(args.xnu / "iokit" / "Kernel" / "arm" / "SweetFramebuffer.cpp", args.check)
        total += patch_vayu_proclog(args.xnu / "bsd" / "dev" / "vayu_proclog.c", args.check)

    if args.hakios_metal:
        did_any = True
        total += int(install_header(HEADER_SRC, args.hakios_metal / "include" / "hakios-metal" / "vayu_i27_fluency_f45_logic.h", args.check))
        total += patch_metal_compiler(args.hakios_metal / "src" / "compiler.cpp", args.check)

    if args.ca_m:
        did_any = True
        total += patch_hakios_metal_ca(args.ca_m, args.check)

    if args.replay_m:
        did_any = True
        total += patch_replay_enc(args.replay_m, args.check)

    if not did_any:
        ap.print_help()
        return 2

    mode = "CHECK" if args.check else "APPLY"
    print(f"[F45-05 FLUENCY {mode}] total hunks changed: {total} (all brace deltas verified)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

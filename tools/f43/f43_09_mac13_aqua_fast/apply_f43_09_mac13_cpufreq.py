#!/usr/bin/env python3
"""
apply_f43_09_mac13_cpufreq.py -- Brace-checked, 2-pass idempotent kernel patcher for
build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/dev/vayu_cpufreq.c (Round F43-09).

Adds opt-in boot-arg `cpufreq_busy_floor` (MHz, default 0 = disabled, e.g. cpufreq_busy_floor=1500):
  1. Struct governor: adds `uint32_t busy_floor_khz;`
  2. governor_prop_sample(): when `governor.busy_floor_khz != 0 && most >= GOVERNOR_BUSY_TOP` (50%),
     clamps `want = min(want, ladder_step_for(d, governor.busy_floor_khz))` EVEN WHEN
     `hakios_display_frames() == 0` (fixes cold WindowServer shader compile stalling at idle clocks!).
     SM8150 OSM ladder direction verified: d->ladder_khz[0] is FASTEST, d->ladder_khz[d->steps-1] is
     SLOWEST, so smaller step index = higher frequency, and `if (bf < want) { want = bf; }` clamps UP
     in frequency (never down!). Thermal throttle / SDP hold / screen-off hold remain enforced by
     wanted_row() comparing d->ladder_khz[step] < d->khz[effective_level(domain)].
  3. governor_power_init(): parses `cpufreq_busy_floor` (MHz, default 0), clamps non-zero values to
     [300, 3000] MHz -> busy_floor_khz, and logs a boot line when enabled.

Usage:
  python3 apply_f43_09_mac13_cpufreq.py --tree /path/to/mac-f12/tree [--check]
  python3 apply_f43_09_mac13_cpufreq.py --file /path/to/vayu_cpufreq.c [--check]
"""

import argparse
import pathlib
import sys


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


def assert_present(text: str, needle: str, label: str, path: pathlib.Path) -> None:
    if needle not in text:
        raise RuntimeError(f"[INVARIANT MISSING] {label}: expected {needle!r} in {path}")


def patch_vayu_cpufreq(path: pathlib.Path, dry_run: bool) -> int:
    if not path.exists():
        raise RuntimeError(f"missing target file: {path}")

    orig = path.read_text(encoding="utf-8")

    # Verify SM8150 OSM descending ladder direction invariants BEFORE patching:
    # 1) build_ladder() sorts ladder_khz[] strictly descending (fastest at index 0)
    # 2) ladder_step_for() walks i = 1..steps-1 while d->ladder_khz[i] >= khz
    # 3) existing floor clamps use `if (fl < want) { want = fl; }` (smaller step == faster)
    assert_present(orig, "for (at = 0; at < n && d->ladder_khz[at] > r.khz; at++)",
                   "build_ladder descending sort", path)
    assert_present(orig, "for (uint32_t i = 1; i < d->steps && d->ladder_khz[i] >= khz; i++)",
                   "ladder_step_for descending scan", path)
    assert_present(orig, "if (fl < want) {\n\t\t\t\twant = fl;\n\t\t\t}",
                   "ui_floor ascending-freq clamp direction", path)
    assert_present(orig, "#define GOVERNOR_BUSY_TOP       50",
                   "GOVERNOR_BUSY_TOP == 50", path)

    text = orig
    changed = 0

    hunks = [
        (
            "F43_09_CPUFREQ_BUSY_FLOOR_FIELD",
            "\tuint32_t ui_pressure_ms;                /* cpufreq_ui_pressure_ms: late-frame compositor floor duration */\n"
            "\tuint64_t pressure_until;                /* ns until the compositor floor expires */\n"
            "} governor;",
            "\tuint32_t ui_pressure_ms;                /* cpufreq_ui_pressure_ms: late-frame compositor floor duration */\n"
            "\tuint64_t pressure_until;                /* ns until the compositor floor expires */\n"
            "\tuint32_t busy_floor_khz;                /* F43_09_CPUFREQ_BUSY_FLOOR_FIELD: cpufreq_busy_floor (MHz->kHz, default 0) */\n"
            "} governor;",
            "governor struct busy_floor_khz field",
        ),
        (
            "F43_09_CPUFREQ_BUSY_FLOOR_CLAMP",
            "\tif (ui_floor != 0 && !governor.display_off) {\n"
            "\t\tbool active = (hakios_display_frames != NULL && hakios_display_frames() != 0);\n"
            "\t\tif (active) {\n"
            "\t\t\tui_floor_until = nanoseconds + (uint64_t)ui_floor_ms * NSEC_PER_MSEC;\n"
            "\t\t}\n"
            "\t\tif (active || (ui_floor_until != 0 && nanoseconds < ui_floor_until)) {\n"
            "\t\t\tuint32_t fl = ladder_step_for(d, d->khz[1]);\n"
            "\t\t\tif (fl < want) {\n"
            "\t\t\t\twant = fl;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}",
            "\tif (ui_floor != 0 && !governor.display_off) {\n"
            "\t\tbool active = (hakios_display_frames != NULL && hakios_display_frames() != 0);\n"
            "\t\tif (active) {\n"
            "\t\t\tui_floor_until = nanoseconds + (uint64_t)ui_floor_ms * NSEC_PER_MSEC;\n"
            "\t\t}\n"
            "\t\tif (active || (ui_floor_until != 0 && nanoseconds < ui_floor_until)) {\n"
            "\t\t\tuint32_t fl = ladder_step_for(d, d->khz[1]);\n"
            "\t\t\tif (fl < want) {\n"
            "\t\t\t\twant = fl;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\t/* F43_09_CPUFREQ_BUSY_FLOOR_CLAMP: opt-in busy-core floor (default 0) independent of hakios_display_frames() */\n"
            "\tif (governor.busy_floor_khz != 0 && most >= GOVERNOR_BUSY_TOP) {\n"
            "\t\tuint32_t bf = ladder_step_for(d, governor.busy_floor_khz);\n"
            "\t\tif (bf < want) {\n"
            "\t\t\twant = bf;\n"
            "\t\t}\n"
            "\t}",
            "governor_prop_sample busy_floor clamp",
        ),
        (
            "F43_09_CPUFREQ_BUSY_FLOOR_PARSE",
            "\tuint32_t pressure = 0, idle_tick = 0, uf = 0, uf_ms = 200;\n",
            "\tuint32_t pressure = 0, idle_tick = 0, uf = 0, uf_ms = 200, busy_floor_mhz = 0; /* F43_09_CPUFREQ_BUSY_FLOOR_PARSE */\n",
            "governor_power_init busy_floor_mhz local",
        ),
        (
            "F43_09_CPUFREQ_BUSY_FLOOR_BOOTARG",
            "\tPE_parse_boot_argn(\"cpufreq_ui_floor\", &uf, sizeof(uf));\n"
            "\tPE_parse_boot_argn(\"cpufreq_ui_floor_ms\", &uf_ms, sizeof(uf_ms));",
            "\tPE_parse_boot_argn(\"cpufreq_ui_floor\", &uf, sizeof(uf));\n"
            "\tPE_parse_boot_argn(\"cpufreq_ui_floor_ms\", &uf_ms, sizeof(uf_ms));\n"
            "\tPE_parse_boot_argn(\"cpufreq_busy_floor\", &busy_floor_mhz, sizeof(busy_floor_mhz)); /* F43_09_CPUFREQ_BUSY_FLOOR_BOOTARG */",
            "governor_power_init PE_parse_boot_argn cpufreq_busy_floor",
        ),
        (
            "F43_09_CPUFREQ_BUSY_FLOOR_ASSIGN",
            "\tui_floor = uf != 0 ? 1 : 0;\n"
            "\tui_floor_ms = uf_ms < 50 ? 50 : uf_ms > 2000 ? 2000 : uf_ms;",
            "\tui_floor = uf != 0 ? 1 : 0;\n"
            "\tui_floor_ms = uf_ms < 50 ? 50 : uf_ms > 2000 ? 2000 : uf_ms;\n"
            "\t/* F43_09_CPUFREQ_BUSY_FLOOR_ASSIGN: 0 = off (default); non-zero clamped to [300..3000] MHz */\n"
            "\tif (busy_floor_mhz != 0) {\n"
            "\t\tuint32_t clamped_mhz = busy_floor_mhz < 300 ? 300 : busy_floor_mhz > 3000 ? 3000 : busy_floor_mhz;\n"
            "\t\tgovernor.busy_floor_khz = clamped_mhz * 1000u;\n"
            "\t} else {\n"
            "\t\tgovernor.busy_floor_khz = 0;\n"
            "\t}",
            "governor_power_init busy_floor_khz assignment",
        ),
        (
            "F43_09_CPUFREQ_BUSY_FLOOR_LOG",
            "\tif (ui_floor != 0) {\n"
            "\t\ttell(\"cpufreq: vayu: compositor floor on (cpufreq_ui_floor=1): not below the ~3/4 row while a frame is \"\n"
            "\t\t    \"shown, and %u ms after\\n\", ui_floor_ms);\n"
            "\t}",
            "\tif (ui_floor != 0) {\n"
            "\t\ttell(\"cpufreq: vayu: compositor floor on (cpufreq_ui_floor=1): not below the ~3/4 row while a frame is \"\n"
            "\t\t    \"shown, and %u ms after\\n\", ui_floor_ms);\n"
            "\t}\n"
            "\t/* F43_09_CPUFREQ_BUSY_FLOOR_LOG */\n"
            "\tif (governor.busy_floor_khz != 0) {\n"
            "\t\ttell(\"cpufreq: vayu: busy floor on (cpufreq_busy_floor=%u): >= %u MHz when busiest core >= %u%% \"\n"
            "\t\t    \"(even before first display frame)\\n\", governor.busy_floor_khz / 1000,\n"
            "\t\t    governor.busy_floor_khz / 1000, GOVERNOR_BUSY_TOP);\n"
            "\t}",
            "governor_power_init busy_floor boot log",
        ),
    ]

    for sentinel, old, new, label in hunks:
        if sentinel in text:
            continue
        count = text.count(old)
        if count != 1:
            raise RuntimeError(f"[{label}] expected 1 match in {path}, found {count}")
        updated = text.replace(old, new, 1)
        verify_brace_delta(text, updated, f"{path.name}:{label}")
        text = updated
        changed += 1

    verify_brace_delta(orig, text, f"{path.name}:total")
    if not dry_run and changed > 0:
        path.write_text(text, encoding="utf-8")
    return changed


def main() -> int:
    ap = argparse.ArgumentParser(description="Idempotent F43-09 macOS 13.4 vayu_cpufreq busy_floor patcher")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--tree", type=pathlib.Path, help="Path to mac-f12 XNU kernel tree")
    g.add_argument("--file", type=pathlib.Path, help="Direct path to bsd/dev/vayu_cpufreq.c")
    ap.add_argument("--check", action="store_true", help="Dry-run verification without writing")
    args = ap.parse_args()

    target = args.file if args.file else (args.tree / "bsd" / "dev" / "vayu_cpufreq.c")
    changed = patch_vayu_cpufreq(target, args.check)
    mode = "CHECK" if args.check else "APPLY"
    print(f"[F43-09 CPUFREQ {mode}] {target}: hunks changed = {changed} (OSM ladder direction & brace deltas verified)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

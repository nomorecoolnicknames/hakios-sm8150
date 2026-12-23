#!/usr/bin/env python3
"""
apply_f46_07_mac13_wallpaper.py -- 2-pass idempotent, brace-checked patcher for Task F46-07
(macOS 13.4 Black Wallpaper & Metal VTMTSComputeFunction 202 > 64 Fix).

Root Cause Fixed:
  In f10-mac-ul-f45/userland/src/HakiosMetalCA.m, T5+T6 consumers checked
  getenv("HAKIOS_METAL_CC") and render.cpp checked getenv("HAKIOS_METAL_RT_BARRIER"),
  but -[HakiosMetalDevice initWithAcceleratorPort:] NEVER parsed metal_cc= or
  metal_rt_barrier= from kern.bootargs or called setenv(). As a result:
    - HAKIOS_METAL_CC was always NULL despite metal_cc=255 in boot-args
    - hm_full_function_constants() returned NO -> hm_constants_capacity() capped at 64
    - VTMTSComputeFunction (202 declared FCs) was truncated to 64 -> compiled with 53
      resources and wrote all zeros to Dock's wallpaper IOSurface (black desktop!)
    - WindowServer missed kCcScratchSsa (0x04) and metal_rt_barrier=1.

Hunks applied to UL_ROOT/userland/src/HakiosMetalCA.m (7 marker-guarded hunks):
  1. F46_07_METAL_BOOTARGS_HELPER: thread-safe dispatch_once whole-token last-wins
     metal_cc= & metal_rt_barrier= parser + setenv/unsetenv + hm_rt_barrier() + counter
  2. F46_07_ARGBUF_ENSURE_CC: call hm_f46_init_metal_bootargs_once() before getenv in
     hm_function_argument_encoder()
  3. F46_07_INIT_FORWARD_METAL_CC: call hm_f46_init_metal_bootargs_once() in
     -[HakiosMetalDevice initWithAcceleratorPort:] right after F44_03_BOOTARG_FB_FETCH_NULL
  4. F46_07_LEGACY_FC_TRUNC_HINT: diagnostic hint if legacy 64-entry path truncates >64 FCs
  5. F46_07_FULL_FC_ENSURE_CC: call hm_f46_init_metal_bootargs_once() before getenv in
     hm_full_function_constants()
  6. F46_07_RENDER_SNAP_NULL_GUARD: defensive NULL guard before memcmp in render snapshot check
  7. F46_07_RT_BARRIER_FPS_AND_ENC: restore metal_rt_barrier FPS line + render barrier counter

Usage:
  python3 apply_f46_07_mac13_wallpaper.py --ul-root /path/to/scratch/f10-mac-ul-f45 --check
  python3 apply_f46_07_mac13_wallpaper.py --ul-root /path/to/scratch/f10-mac-ul-f45 --apply
"""
import argparse
import os
import sys
from pathlib import Path


def check_c_braces(src: str, filename: str) -> None:
    """Verify balanced {}, (), [] outside C/ObjC strings, chars, and comments."""
    stack = []
    pairs = {"}": "{", ")": "(", "]": "["}
    i = 0
    n = len(src)
    line = 1
    while i < n:
        ch = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if ch == "\n":
            line += 1
            i += 1
        elif ch == "/" and nxt == "/":
            i += 2
            while i < n and src[i] != "\n":
                i += 1
        elif ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                if src[i] == "\n":
                    line += 1
                i += 1
            i += 2
        elif ch in ('"', "'"):
            q = ch
            i += 1
            while i < n and src[i] != q:
                if src[i] == "\\" and i + 1 < n:
                    if src[i + 1] == "\n":
                        line += 1
                    i += 2
                else:
                    if src[i] == "\n":
                        line += 1
                    i += 1
            i += 1
        elif ch in "{([":
            stack.append((ch, line))
            i += 1
        elif ch in "})]":
            if not stack or stack[-1][0] != pairs[ch]:
                top = stack[-1] if stack else ("<empty>", 0)
                raise ValueError(
                    f"{filename}:{line}: unmatched '{ch}' (top of stack: {top[0]} at line {top[1]})"
                )
            stack.pop()
            i += 1
        else:
            i += 1
    if stack:
        top = stack[-1]
        raise ValueError(f"{filename}: unclosed '{top[0]}' opened at line {top[1]}")


# ---------------------------------------------------------------------------
# Marker-guarded hunks for userland/src/HakiosMetalCA.m
# ---------------------------------------------------------------------------

HUNK_1_MARKER = "F46_07_METAL_BOOTARGS_HELPER"
HUNK_1_OLD = """\treturn 0;
}
static int hm_print_fd = -1;    /* where hm_print writes: stderr, the console, or (metal_m2v=1) a copy of stderr kept aside */"""

HUNK_1_NEW = """\treturn 0;
}

/* F46_07_METAL_BOOTARGS_HELPER: whole-token last-wins forwarding of metal_cc= and metal_rt_barrier=
 * from kern.bootargs (+ /private/var/tmp/HakiosMetal.args) into HAKIOS_METAL_CC and
 * HAKIOS_METAL_RT_BARRIER before any compiler/FC query runs. Default-0 opt-in safe. */
static _Atomic unsigned long long hm_render_barrier_calls;
static int hm_f46_rt_barrier_cached = 0;

static void hm_print(const char *fmt, ...);

static BOOL
hm_f46_parse_u32_token(const char *s, size_t len, uint32_t *out)
{
\tuint32_t base = 10u;
\tsize_t i = 0;
\tuint64_t acc = 0;

\tif (s == NULL || out == NULL || len == 0) return NO;
\tif (len >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
\t\tbase = 16u;
\t\ti = 2;
\t\tif (i == len) return NO;
\t}
\tfor (; i < len; i++) {
\t\tunsigned char ch = (unsigned char)s[i];
\t\tuint32_t d = 0;
\t\tif (ch >= '0' && ch <= '9') d = (uint32_t)(ch - '0');
\t\telse if (base == 16u && ch >= 'a' && ch <= 'f') d = 10u + (uint32_t)(ch - 'a');
\t\telse if (base == 16u && ch >= 'A' && ch <= 'F') d = 10u + (uint32_t)(ch - 'A');
\t\telse return NO;
\t\tif (d >= base) return NO;
\t\tacc = acc * base + d;
\t\tif (acc > 0xFFFFFFFFull) return NO;
\t}
\t*out = (uint32_t)acc;
\treturn YES;
}

static void
hm_f46_format_cc_bits(uint32_t cc, char *buf, size_t room)
{
\tstatic const struct { uint32_t bit; const char *name; } kBits[] = {
\t\t{ 1u << 0, "null_sample" },
\t\t{ 1u << 1, "dead_scratch" },
\t\t{ 1u << 2, "scratch_ssa" },
\t\t{ 1u << 3, "full_fc_1024" },
\t\t{ 1u << 4, "scratch_objects" },
\t\t{ 1u << 5, "compute_wave128" },
\t\t{ 1u << 6, "resource_constants" },
\t\t{ 1u << 7, "fc_defined_cast" },
\t};
\tsize_t n = 0;
\tBOOL first = YES;
\tif (room == 0) return;
\tbuf[0] = '\\0';
\tfor (size_t i = 0; i < sizeof(kBits) / sizeof(kBits[0]); i++) {
\t\tif ((cc & kBits[i].bit) == 0u) continue;
\t\tint w = snprintf(buf + n, room - n, "%s%s", first ? "" : ",", kBits[i].name);
\t\tif (w < 0) break;
\t\tn += (size_t)w < (room - n) ? (size_t)w : (room - n - 1u);
\t\tfirst = NO;
\t}
\tif (first) snprintf(buf, room, "none");
}

static void
hm_f46_init_metal_bootargs_once(void)
{
\tstatic dispatch_once_t once;
\tdispatch_once(&once, ^{
\t\tchar args[HM_ARGS_SIZE] = "";
\t\tsize_t size = sizeof(args) - 1;
\t\tBOOL has_cc = NO, has_rt = NO, rt_on = NO;
\t\tuint32_t cc_val = 0;

\t\tif (hm_bootargs(args, &size) == 0) {
\t\t\tconst char *p = args;
\t\t\twhile (*p != '\\0') {
\t\t\t\twhile (*p == ' ' || *p == '\\t' || *p == '\\n' || *p == '\\r') p++;
\t\t\t\tif (*p == '\\0') break;
\t\t\t\tconst char *s = p;
\t\t\t\twhile (*p != '\\0' && *p != ' ' && *p != '\\t' && *p != '\\n' && *p != '\\r') p++;
\t\t\t\tconst size_t len = (size_t)(p - s);
\t\t\t\tif (len > 9 && memcmp(s, "metal_cc=", 9) == 0) {
\t\t\t\t\tuint32_t v = 0;
\t\t\t\t\tif (hm_f46_parse_u32_token(s + 9, len - 9, &v)) {
\t\t\t\t\t\thas_cc = YES;
\t\t\t\t\t\tcc_val = v;
\t\t\t\t\t}
\t\t\t\t} else if (len == 16 && memcmp(s, "metal_rt_barrier", 16) == 0) {
\t\t\t\t\thas_rt = YES;
\t\t\t\t\trt_on = YES;
\t\t\t\t} else if (len > 17 && memcmp(s, "metal_rt_barrier=", 17) == 0) {
\t\t\t\t\tuint32_t v = 0;
\t\t\t\t\tif (hm_f46_parse_u32_token(s + 17, len - 17, &v) && (v == 0u || v == 1u)) {
\t\t\t\t\t\thas_rt = YES;
\t\t\t\t\t\trt_on = (v != 0u);
\t\t\t\t\t}
\t\t\t\t}
\t\t\t}
\t\t}
\t\tif (has_cc) {
\t\t\tif (cc_val != 0u) {
\t\t\t\tchar val[24], bits[160];
\t\t\t\tsnprintf(val, sizeof(val), "%u", cc_val);
\t\t\t\tsetenv("HAKIOS_METAL_CC", val, 1);
\t\t\t\thm_f46_format_cc_bits(cc_val, bits, sizeof(bits));
\t\t\t\thm_print("metal_cc=%u (0x%x): the compiler's switches [%s]\\n", cc_val, cc_val, bits);
\t\t\t} else {
\t\t\t\tunsetenv("HAKIOS_METAL_CC");
\t\t\t}
\t\t}
\t\tif (has_rt) {
\t\t\tif (rt_on) {
\t\t\t\tsetenv("HAKIOS_METAL_RT_BARRIER", "1", 1);
\t\t\t\thm_f46_rt_barrier_cached = 1;
\t\t\t\thm_print("metal_rt_barrier=1: draws sampling their own target get the sysmem feedback barrier\\n");
\t\t\t} else {
\t\t\t\tunsetenv("HAKIOS_METAL_RT_BARRIER");
\t\t\t\thm_f46_rt_barrier_cached = 0;
\t\t\t}
\t\t} else {
\t\t\tconst char *env_rt = getenv("HAKIOS_METAL_RT_BARRIER");
\t\t\thm_f46_rt_barrier_cached = (env_rt != NULL && strcmp(env_rt, "1") == 0) ? 1 : 0;
\t\t}
\t});
}

static BOOL
hm_rt_barrier(void)
{
\thm_f46_init_metal_bootargs_once();
\treturn hm_f46_rt_barrier_cached != 0;
}

static int hm_print_fd = -1;    /* where hm_print writes: stderr, the console, or (metal_m2v=1) a copy of stderr kept aside */"""

HUNK_2_MARKER = "F46_07_ARGBUF_ENSURE_CC"
HUNK_2_OLD = """\tunsigned constantCount = 0;
\tNSMutableData *constantStorage = nil;
\tconst char *cc = getenv("HAKIOS_METAL_CC");"""

HUNK_2_NEW = """\tunsigned constantCount = 0;
\tNSMutableData *constantStorage = nil;
\t/* F46_07_ARGBUF_ENSURE_CC: ensure metal_cc= is forwarded before querying HAKIOS_METAL_CC */
\thm_f46_init_metal_bootargs_once();
\tconst char *cc = getenv("HAKIOS_METAL_CC");"""

HUNK_3_MARKER = "F46_07_INIT_FORWARD_METAL_CC"
HUNK_3_OLD = """\t\tif (fbNullMode != 0) {
\t\t\tchar buf[16];
\t\t\tsnprintf(buf, sizeof(buf), "%u", fbNullMode);
\t\t\tsetenv("HAKIOS_METAL_FB_FETCH_NULL", buf, 0);
\t\t\thm_print("fb-fetch null fallback: active (mode=%u; [[color(1+)]] -> 1x1 zero nullTexture)\\n", fbNullMode);
\t\t}
\t}
\thm_ensure_spi([self class]);"""

HUNK_3_NEW = """\t\tif (fbNullMode != 0) {
\t\t\tchar buf[16];
\t\t\tsnprintf(buf, sizeof(buf), "%u", fbNullMode);
\t\t\tsetenv("HAKIOS_METAL_FB_FETCH_NULL", buf, 0);
\t\t\thm_print("fb-fetch null fallback: active (mode=%u; [[color(1+)]] -> 1x1 zero nullTexture)\\n", fbNullMode);
\t\t}
\t}
\t/* F46_07_INIT_FORWARD_METAL_CC: forward metal_cc= and metal_rt_barrier= before first compile/GPU open */
\thm_f46_init_metal_bootargs_once();
\thm_ensure_spi([self class]);"""

HUNK_4_MARKER = "F46_07_LEGACY_FC_TRUNC_HINT"
HUNK_4_OLD = """\tHM_ONCE("function constants: %s declares %lu and was given %u of them (the first function seen with constants)\\n",
\t\t[[function name] UTF8String], (unsigned long)[declared count], n);
\treturn n;
}"""

HUNK_4_NEW = """\tHM_ONCE("function constants: %s declares %lu and was given %u of them (the first function seen with constants)\\n",
\t\t[[function name] UTF8String], (unsigned long)[declared count], n);
\t/* F46_07_LEGACY_FC_TRUNC_HINT: warn once if legacy 64-entry cap truncated a >64 FC shader (e.g. VTMTS 202) */
\tif ([declared count] > max && n == max) {
\t\tHM_ONCE("function constants: WARNING %s truncated at legacy cap %u (< %lu declared); set metal_cc with bit 0x08 (e.g. metal_cc=220 or 255)\\n",
\t\t\t[[function name] UTF8String], max, (unsigned long)[declared count]);
\t}
\treturn n;
}"""

HUNK_5_MARKER = "F46_07_FULL_FC_ENSURE_CC"
HUNK_5_OLD = """static BOOL
hm_full_function_constants(void)
{
\tconst char *cc = getenv("HAKIOS_METAL_CC");
\treturn cc != NULL && (strtoul(cc, NULL, 0) & 8) != 0;
}"""

HUNK_5_NEW = """static BOOL
hm_full_function_constants(void)
{
\t/* F46_07_FULL_FC_ENSURE_CC: ensure metal_cc= boot-arg is forwarded before checking bit 3 (0x08) */
\thm_f46_init_metal_bootargs_once();
\tconst char *cc = getenv("HAKIOS_METAL_CC");
\treturn cc != NULL && (strtoul(cc, NULL, 0) & 8) != 0;
}"""

HUNK_6_MARKER = "F46_07_RENDER_SNAP_NULL_GUARD"
HUNK_6_OLD = """\t\t\tif (nowCount != count || (count != 0 && memcmp(now, fc, sizeof(now[0]) * count) != 0)) {"""

HUNK_6_NEW = """\t\t\t/* F46_07_RENDER_SNAP_NULL_GUARD: guard NULL pointers before memcmp on snapshot mismatch check */
\t\t\tif (nowCount != count || (count != 0 && (now == NULL || fc == NULL || memcmp(now, fc, sizeof(now[0]) * count) != 0))) {"""

HUNK_7A_MARKER = "F46_07_RT_BARRIER_FPS_LINE"
HUNK_7A_OLD = """\t\tif (hm_fps.gmemWhy[0] != 0) {
\t\t\thm_print("fps: ... a pass left in sysmem: %s\\n", hm_fps.gmemWhy);
\t\t\thm_fps.gmemWhy[0] = 0;
\t\t}
\t\tmemset(hm_fps.slowest, 0, sizeof(hm_fps.slowest));"""

HUNK_7A_NEW = """\t\tif (hm_fps.gmemWhy[0] != 0) {
\t\t\thm_print("fps: ... a pass left in sysmem: %s\\n", hm_fps.gmemWhy);
\t\t\thm_fps.gmemWhy[0] = 0;
\t\t}
\t\t/* F46_07_RT_BARRIER_FPS_LINE: report metal_rt_barrier draw count when enabled */
\t\tif (hm_rt_barrier()) {
\t\t\thm_print("fps: ... metal_rt_barrier: %llu draws sampling their own target given the feedback barrier, %llu memoryBarrier "
\t\t\t\t "calls on render encoders (both since the start)\\n", hakios_metal_rt_barriers(), (unsigned long long)hm_render_barrier_calls);
\t\t}
\t\tmemset(hm_fps.slowest, 0, sizeof(hm_fps.slowest));"""

HUNK_7B_MARKER = "F46_07_RT_BARRIER_ENC_COUNT"
HUNK_7B_OLD = """- (void)memoryBarrierWithScope:(MTLBarrierScope)scope afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before
{
\t(void)scope; (void)after; (void)before;
}
- (void)memoryBarrierWithResources:(const id *)resources count:(NSUInteger)count afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before
{
\t(void)resources; (void)count; (void)after; (void)before;
}"""

HUNK_7B_NEW = """- (void)memoryBarrierWithScope:(MTLBarrierScope)scope afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before
{
\t/* F46_07_RT_BARRIER_ENC_COUNT */
\t(void)scope; (void)after; (void)before;
\thm_render_barrier_calls++;
}
- (void)memoryBarrierWithResources:(const id *)resources count:(NSUInteger)count afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before
{
\t(void)resources; (void)count; (void)after; (void)before;
\thm_render_barrier_calls++;
}"""

HUNKS = [
    (HUNK_1_MARKER, HUNK_1_OLD, HUNK_1_NEW),
    (HUNK_2_MARKER, HUNK_2_OLD, HUNK_2_NEW),
    (HUNK_3_MARKER, HUNK_3_OLD, HUNK_3_NEW),
    (HUNK_4_MARKER, HUNK_4_OLD, HUNK_4_NEW),
    (HUNK_5_MARKER, HUNK_5_OLD, HUNK_5_NEW),
    (HUNK_6_MARKER, HUNK_6_OLD, HUNK_6_NEW),
    (HUNK_7A_MARKER, HUNK_7A_OLD, HUNK_7A_NEW),
    (HUNK_7B_MARKER, HUNK_7B_OLD, HUNK_7B_NEW),
]

PREREQ_MARKERS = [
    ("hakios-metal/src/compiler.cpp", [
        "kCcScratchSsa",
        "kCcScratchObjects",
        "kCcComputeDouble",
        "kCcResourceConstants",
        "kCcFcDefinedCast",
        "F43_09_METAL_CACHE_ATOMIC_IO",
        "F44_03_LOWER_FB_READ_DCE",
    ]),
    ("hakios-metal/src/render.cpp", [
        "F44_03_FB_FETCH_NULL_POLICY",
        "HAKIOS_METAL_RT_BARRIER",
    ]),
    ("tools/mesa/air/air_to_nir.c", [
        "resource_constants",
        "fc_defined_cast",
        "scratch_objects",
    ]),
    ("userland/src/HakiosMetalCA.m", [
        "F44_03_BOOTARG_FB_FETCH_NULL",
        "F44_03_SPEC_GLOBAL_CACHE",
        "F45_02_RENDER_PIPELINE_FULL_FC",
        "hm_full_constants",
        "hm_constants_capacity",
    ]),
]


def verify_prereqs(ul_root: Path) -> None:
    missing = []
    for rel, markers in PREREQ_MARKERS:
        fp = ul_root / rel
        if not fp.is_file():
            missing.append(f"missing file: {fp}")
            continue
        text = fp.read_text(encoding="utf-8", errors="replace")
        for m in markers:
            if m not in text:
                missing.append(f"{rel}: missing prerequisite marker '{m}'")
    if missing:
        raise RuntimeError("Prerequisite check failed:\n  " + "\n  ".join(missing))


def apply_hunks(target_file: Path, do_apply: bool) -> tuple[int, int]:
    orig = target_file.read_text(encoding="utf-8")
    check_c_braces(orig, str(target_file) + " (pre)")

    cur = orig
    pending = 0
    already = 0
    for marker, old, new in HUNKS:
        assert marker in new, f"internal error: marker {marker} not in replacement"
        if marker in cur:
            already += 1
            continue
        cnt = cur.count(old)
        if cnt != 1:
            raise RuntimeError(
                f"{target_file}: hunk {marker} expected 1 anchor match, found {cnt}"
            )
        cur = cur.replace(old, new, 1)
        pending += 1

    check_c_braces(cur, str(target_file) + " (post)")

    if do_apply and pending > 0:
        tmp = target_file.with_suffix(target_file.suffix + ".f46_07.tmp")
        tmp.write_text(cur, encoding="utf-8")
        os.replace(tmp, target_file)

    return pending, already


def main() -> int:
    ap = argparse.ArgumentParser(description="F46-07 macOS 13.4 Black Wallpaper / Metal metal_cc Patcher")
    ap.add_argument("--ul-root", required=True, help="Path to scratch f10-mac-ul-f45 userland root")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="Check hunks + prerequisites without writing")
    mode.add_argument("--apply", action="store_true", help="Apply hunks idempotently with brace validation")
    ap.add_argument("--skip-prereqs", action="store_true", help="Skip prerequisite marker verification")
    args = ap.parse_args()

    ul_root = Path(args.ul_root).resolve()
    ca_m = ul_root / "userland" / "src" / "HakiosMetalCA.m"
    if not ca_m.is_file():
        print(f"ERROR: not found: {ca_m}", file=sys.stderr)
        return 2

    if not args.skip_prereqs:
        verify_prereqs(ul_root)
        print("[OK] Prerequisite markers verified (F43-09 + F44-03 + F45-02 T5+T6 present)")

    pending, already = apply_hunks(ca_m, do_apply=args.apply)
    if args.check:
        print(f"[CHECK] {ca_m.name}: pending={pending}, already={already}, total={len(HUNKS)}, braces=OK")
    else:
        print(f"[APPLY] {ca_m.name}: applied={pending}, already={already}, total={len(HUNKS)}, braces=OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

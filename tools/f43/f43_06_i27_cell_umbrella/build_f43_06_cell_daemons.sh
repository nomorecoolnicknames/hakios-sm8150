#!/usr/bin/env bash
# build_f43_06_cell_daemons.sh — Build arm64e iOS 27 cellular daemons
# (`ctshimd.f43.i27` and `apphangd.f43.i27`) on macbuild from the f42-03-patched
# `i16-f12/ul/userland/src/{ctshimd.m,apphangd.m}` sources with:
#   1. iOS 27 XNU 12377 ABI headers (`vayu-shared/bsd/sys/{vayu_sms.h,vayu_voice.h}`),
#      matching `VAYU_VOICE_RECORD_VERSION == 1` and `VAYU_SMS_VERSION == 2` ioctl structs.
#   2. iPhoneOS 27 SDK `<xpc/xpc.h>` compatibility guard + `__asm` direct links to
#      `_xpc_connection_create_mach_service` / `_xpc_connection_get_pid` in SDK `libSystem.tbd`
#      (which re-exports `/usr/lib/system/libxpc.dylib` for `arm64e`; no custom `libxpc.tbd`).
#   3. `#ifdef VAYU_SMS_F_PORT_ADDRESSING` / `#ifdef VAYU_SMS_F_WAP_PUSH` guards for
#      i27 `vayu_sms.h` v2 compatibility.
#   4. `vayu_i27_f43=1` & `vayu_cell27_data=1` umbrella awareness in `ctshimd.m`
#      (`g_hotspot_fix`, `vayu_voice_f41`) and `apphangd.m` (`apphang_voice_f41_enabled`,
#      `apphang_calls_fix_enabled`), with explicit `=0` ALWAYS overriding.
#   5. `-arch arm64e -fno-ptrauth-returns -Wl,-adhoc_codesign` (+ optional `ldid -S`).
#
# Never edits live source trees in place: copies sources into a clean staging dir,
# applies the i27 SDK/umbrella shims there, builds, verifies Mach-O arm64e + libs,
# and writes outputs to OUT_DIR.
#
# Usage (on macbuild):
#   SRC_DIR=/path/to/i16-ul-src \
#   VAYU_SHARED=~/hakios-build/vayu-shared \
#   OUT_DIR=~/hakios-build/f43-work/out \
#   ./build_f43_06_cell_daemons.sh
#
# Or pull sources directly from build via SSH:
#   PULL_FROM_BUILD=1 VAYU_SHARED=~/hakios-build/vayu-shared \
#   OUT_DIR=~/hakios-build/f43-work/out ./build_f43_06_cell_daemons.sh
set -euo pipefail

VAYU_SHARED="${VAYU_SHARED:-$HOME/hakios-build/vayu-shared}"
SRC_DIR="${SRC_DIR:-}"
OUT_DIR="${OUT_DIR:-$PWD/out_f43_06}"
MIN_IOS="${MIN_IOS:-16.0}"
PULL_FROM_BUILD="${PULL_FROM_BUILD:-0}"
BUILD_HOST="${BUILD_HOST:-build}"
BUILD_UL_SRC="${BUILD_UL_SRC:-/mnt/rb3/hakios-spill/i16-f12/ul/userland/src}"

SDK="${SDK:-$(xcrun --sdk iphoneos --show-sdk-path)}"
CLANG="${CLANG:-$(xcrun --sdk iphoneos -f clang)}"

if [[ ! -d "$SDK" ]]; then
    echo "ERROR: iPhoneOS SDK not found at: $SDK" >&2
    exit 1
fi
if [[ ! -f "$VAYU_SHARED/bsd/sys/vayu_voice.h" || ! -f "$VAYU_SHARED/bsd/sys/vayu_sms.h" ]]; then
    echo "ERROR: i27 kernel ABI headers not found under VAYU_SHARED=$VAYU_SHARED/bsd/sys/" >&2
    exit 1
fi

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/f43_06_cell_daemons.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

if [[ "$PULL_FROM_BUILD" == "1" ]]; then
    echo "[f43-06] Pulling ctshimd.m + apphangd.m + logic headers from ${BUILD_HOST}:${BUILD_UL_SRC} ..."
    ssh "$BUILD_HOST" "tar -cf - -C '$BUILD_UL_SRC' ctshimd.m apphangd.m vayu_street_net_power_logic.h vayu_f42_03_logic.h" \
        | tar -xf - -C "$STAGE"
else
    if [[ -z "$SRC_DIR" || ! -f "$SRC_DIR/ctshimd.m" || ! -f "$SRC_DIR/apphangd.m" ]]; then
        echo "ERROR: set SRC_DIR=/path/to/src (containing ctshimd.m, apphangd.m, vayu_street_net_power_logic.h, vayu_f42_03_logic.h) or PULL_FROM_BUILD=1" >&2
        exit 1
    fi
    cp "$SRC_DIR/ctshimd.m" \
       "$SRC_DIR/apphangd.m" \
       "$SRC_DIR/vayu_street_net_power_logic.h" \
       "$SRC_DIR/vayu_f42_03_logic.h" \
       "$STAGE/"
fi

# CRITICAL: Use iOS 27 XNU 12377 kernel headers for /dev/vayu-voice (v1) and /dev/vayu-sms (v2)
# so ioctl numbers and struct layouts match vayu-shared/bsd/dev/{vayu_voice.c,vayu_sms.c} exactly!
cp "$VAYU_SHARED/bsd/sys/vayu_voice.h" "$STAGE/vayu_voice.h"
cp "$VAYU_SHARED/bsd/sys/vayu_sms.h" "$STAGE/vayu_sms.h"

python3 - "$STAGE/ctshimd.m" "$STAGE/apphangd.m" <<'PYEOF'
import sys
from pathlib import Path

ct_path = Path(sys.argv[1])
ah_path = Path(sys.argv[2])

# --- 1. Stage ctshimd.m for iPhoneOS 27 SDK + i27 vayu_sms.h v2 + F43-06 umbrellas ---
ct = ct_path.read_text(encoding="utf-8")

xpc_start = "typedef void *xpc_object_t;"
xpc_end = "extern char *xpc_copy_description(xpc_object_t object);"
assert ct.count(xpc_start) == 1, "ctshimd.m: xpc_start anchor mismatch"
assert ct.count(xpc_end) == 1, "ctshimd.m: xpc_end anchor mismatch"
xpc_guard = """#if __has_include(<xpc/xpc.h>)
#include <xpc/xpc.h>
/* iPhoneOS 27 SDK marks these API_UNAVAILABLE(ios) in headers while exporting them in libSystem.tbd -> libxpc.dylib */
extern xpc_connection_t vayu_i27_xpc_connection_create_mach_service(const char *name, dispatch_queue_t queue, uint64_t flags) __asm("_xpc_connection_create_mach_service");
extern pid_t vayu_i27_xpc_connection_get_pid(xpc_connection_t connection) __asm("_xpc_connection_get_pid");
#define xpc_connection_create_mach_service vayu_i27_xpc_connection_create_mach_service
#define xpc_connection_get_pid vayu_i27_xpc_connection_get_pid
#else
"""
ct = ct.replace(xpc_start, xpc_guard + xpc_start, 1)
ct = ct.replace(xpc_end, xpc_end + "\n#endif", 1)

# Guard i16 v4 WAP-push fields when compiling against i27 vayu_sms.h v2
lines = ct.splitlines(True)
out_lines = []
i = 0
guarded_port = 0
guarded_wap = 0
while i < len(lines):
    if "VAYU_SMS_F_PORT_ADDRESSING" in lines[i]:
        out_lines.append("#ifdef VAYU_SMS_F_PORT_ADDRESSING\n")
        out_lines.append(lines[i])
        out_lines.append('#else\n\t\t    "",\n#endif\n')
        guarded_port += 1
        i += 1
    elif "if ((get.message.flags & VAYU_SMS_F_WAP_PUSH) != 0) {" in lines[i]:
        out_lines.append("#ifdef VAYU_SMS_F_WAP_PUSH\n")
        depth = 0
        while i < len(lines):
            depth += lines[i].count("{") - lines[i].count("}")
            out_lines.append(lines[i])
            i += 1
            if depth == 0:
                break
        out_lines.append("#endif\n")
        guarded_wap += 1
    else:
        out_lines.append(lines[i])
        i += 1
assert guarded_port == 1 and guarded_wap == 1, f"WAP guard mismatch: port={guarded_port} wap={guarded_wap}"
ct = "".join(out_lines)

# Honor vayu_i27_f43=1 & vayu_cell27_data=1 in ctshimd.m (explicit =0 overrides)
old_hs = (
    '\t\tint f41 = ct_boot_flag_int("vayu_f41_conn");\n'
    '\t\tint hs_arg = ct_boot_flag_int("vayu_hotspot");\n'
    '\t\tint hf = ct_boot_arg_int("vayu_hotspot_fix");\n'
    '\t\tg_hotspot_fix = (hf >= 0) ? (hf != 0) : ((f38 != 0 || f39 != 0 || f41 != 0 || hs_arg != 0) ? 1 : 0);\n'
)
new_hs = (
    '\t\tint f41 = ct_boot_flag_int("vayu_f41_conn");\n'
    '\t\tint i27_f43 = ct_boot_flag_int("vayu_i27_f43");\n'
    '\t\tint c27_data = (ct_boot_flag_int("vayu_cell27") != 0 && ct_boot_flag_int("vayu_cell27_data") != 0) ? 1 : 0;\n'
    '\t\tint hs_arg = ct_boot_flag_int("vayu_hotspot");\n'
    '\t\tint hf = ct_boot_arg_int("vayu_hotspot_fix");\n'
    '\t\tg_hotspot_fix = (hf >= 0) ? (hf != 0) : ((f38 != 0 || f39 != 0 || f41 != 0 || i27_f43 != 0 || c27_data != 0 || hs_arg != 0) ? 1 : 0);\n'
)
assert ct.count(old_hs) == 1, "ctshimd.m: hotspot_fix anchor mismatch"
ct = ct.replace(old_hs, new_hs, 1)

old_vf41 = '\tif (value != nil && bootarg_eq_one("vayu_voice_f41")) {'
new_vf41 = (
    '\tif (value != nil && (bootarg_eq_one("vayu_voice_f41") ||\n'
    '\t    (bootarg_eq_one("vayu_i27_f43") && ct_boot_arg_int("vayu_voice_f41") != 0))) {'
)
assert ct.count(old_vf41) == 1, "ctshimd.m: vayu_voice_f41 anchor mismatch"
ct = ct.replace(old_vf41, new_vf41, 1)
ct_path.write_text(ct, encoding="utf-8")

# --- 2. Stage apphangd.m for F43-06 umbrella awareness (explicit =0 overrides) ---
ah = ah_path.read_text(encoding="utf-8")
old_ah_cf = (
    '\t\t\t    strstr(args, "vayu_f38=1") != NULL ||\n'
    '\t\t\t    strstr(args, "vayu_voice_f41=1") != NULL) {'
)
new_ah_cf = (
    '\t\t\t    strstr(args, "vayu_f38=1") != NULL ||\n'
    '\t\t\t    strstr(args, "vayu_voice_f41=1") != NULL ||\n'
    '\t\t\t    (strstr(args, "vayu_i27_f43=1") != NULL && strstr(args, "vayu_voice_f41=0") == NULL)) {'
)
assert ah.count(old_ah_cf) == 1, "apphangd.m: calls_fix anchor mismatch"
ah = ah.replace(old_ah_cf, new_ah_cf, 1)

old_ah_vf = '\t\t\tcached = (strstr(args, "vayu_voice_f41=1") != NULL && strstr(args, "vayu_voice_f41=0") == NULL) ? 1 : 0;'
new_ah_vf = (
    '\t\t\tcached = ((strstr(args, "vayu_voice_f41=1") != NULL || strstr(args, "vayu_i27_f43=1") != NULL) &&\n'
    '\t\t\t    strstr(args, "vayu_voice_f41=0") == NULL) ? 1 : 0;'
)
assert ah.count(old_ah_vf) == 1, "apphangd.m: voice_f41 anchor mismatch"
ah = ah.replace(old_ah_vf, new_ah_vf, 1)
ah_path.write_text(ah, encoding="utf-8")
print("[f43-06] Staged ctshimd.m and apphangd.m with i27 SDK/ABI + F43-06 umbrella shims.")
PYEOF

mkdir -p "$OUT_DIR"

COMMON_FLAGS=(
    -arch arm64e
    -fno-ptrauth-returns
    -isysroot "$SDK"
    "-miphoneos-version-min=${MIN_IOS}"
    -O2
    -fno-objc-arc
    "-I${STAGE}"
    -framework Foundation
    -framework CoreFoundation
    -lobjc
    -Wl,-adhoc_codesign
)

echo "[f43-06] Building ctshimd.f43.i27 (arm64e, -fno-ptrauth-returns, SDK=$(basename "$SDK")) ..."
"$CLANG" "${COMMON_FLAGS[@]}" -o "$OUT_DIR/ctshimd.f43.i27" "$STAGE/ctshimd.m"

echo "[f43-06] Building apphangd.f43.i27 (arm64e, -fno-ptrauth-returns, SDK=$(basename "$SDK")) ..."
"$CLANG" "${COMMON_FLAGS[@]}" -o "$OUT_DIR/apphangd.f43.i27" "$STAGE/apphangd.m"

if command -v ldid >/dev/null 2>&1; then
    ldid -S "$OUT_DIR/ctshimd.f43.i27"
    ldid -S "$OUT_DIR/apphangd.f43.i27"
fi

echo "[f43-06] Verifying arm64e Mach-O headers & linked libraries:"
file "$OUT_DIR/ctshimd.f43.i27" "$OUT_DIR/apphangd.f43.i27"
otool -L "$OUT_DIR/ctshimd.f43.i27" "$OUT_DIR/apphangd.f43.i27"
echo "[f43-06] DONE: $OUT_DIR/ctshimd.f43.i27 and $OUT_DIR/apphangd.f43.i27"

#!/usr/bin/env bash
# build_f45_07_i27.sh -- macbuild arm64e (-fno-ptrauth-returns, pac_ret=0) build script
# for Round F45-07 end-to-end SM8150 Venus Hardware VideoToolbox & vayu_screenrec:
#   1. venus_vt_ctl.f45              (live /dev/vayu-venus ES + MP4 smoke test CLI)
#   2. libhakios-venus-vt.f45.dylib  (opt-in vayu_venus_vt=2 VTCompressionSession bridge)
#   3. vayu_screenrec.f45            (VTCompressionSession HW/SW + ReplayKit CLI with `vthw`)
#
# Enforces ZERO PAC-return instructions (pacibsp|paciasp|pacib|pacia|retab|retaa == 0)
# via `otool -tV` on every single built arm64e binary!
#
# SPDX-License-Identifier: MIT
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VENUS_SRC="${VENUS_SRC:-$HOME/hakios-build/f40-work/n03_venus_hw_vt}"
MP4_HDR="${MP4_HDR:-$HOME/hakios-build/f40-work/n01_i27_replay_mux/vayu_mp4_mux.h}"
F44_09_DIR="${F44_09_DIR:-$HOME/hakios-build/f44-work/f44_09_i27_vt_and_calm}"
SCREENREC_DIR="${SCREENREC_DIR:-$HOME/hakios-build/f38-work/ctx/i27_ul/f32}"
OUT_DIR="${OUT_DIR:-$HOME/hakios-build/f45-work/out}"
STAGE_DIR=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --venus-src)     VENUS_SRC="$2"; shift 2 ;;
        --mp4-hdr)       MP4_HDR="$2"; shift 2 ;;
        --f44-09-dir)    F44_09_DIR="$2"; shift 2 ;;
        --screenrec-dir) SCREENREC_DIR="$2"; shift 2 ;;
        --out-dir)       OUT_DIR="$2"; shift 2 ;;
        --stage-dir)     STAGE_DIR="$2"; shift 2 ;;
        -h|--help)       sed -n '2,12p' "$0"; exit 0 ;;
        *)               echo "ERROR: unknown argument: $1" >&2; exit 2 ;;
    esac
done

SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
CLANG="$(xcrun --sdk iphoneos --find clang)"
mkdir -p "$OUT_DIR"

if [[ -z "$STAGE_DIR" ]]; then
    STAGE_DIR="$(mktemp -d "${TMPDIR:-/tmp}/f45_07_stage.XXXXXX")"
    trap 'rm -rf "$STAGE_DIR"' EXIT
else
    mkdir -p "$STAGE_DIR"
fi

verify_zero_pac_ret() {
    local bin="$1"
    local name
    name="$(basename "$bin")"
    if ! file "$bin" | grep -q "arm64e"; then
        echo "ERROR: $name is NOT arm64e: $(file "$bin")" >&2
        exit 1
    fi
    local pac_cnt
    pac_cnt="$(otool -tV "$bin" | grep -E '\b(pacibsp|paciasp|pacib|pacia|retab|retaa)\b' | wc -l | tr -d ' ')"
    echo "[verify] $name: arch=arm64e pac_ret=${pac_cnt}"
    if [[ "$pac_cnt" != "0" ]]; then
        echo "ERROR: $name contains ${pac_cnt} PAC-return instructions (MUST be 0)!" >&2
        otool -tV "$bin" | grep -E '\b(pacibsp|paciasp|pacib|pacia|retab|retaa)\b' | head -n 20 >&2
        exit 1
    fi
}

echo "[f45-07] SDK=$SDK"
echo "[f45-07] OUT_DIR=$OUT_DIR"

# Stage non-destructive copies of all sources & headers
cp "$VENUS_SRC/vayu_venus_ioctl.h"         "$STAGE_DIR/vayu_venus_ioctl.h"
cp "$VENUS_SRC/venus_vt_conv.h"            "$STAGE_DIR/venus_vt_conv.h"
cp "$VENUS_SRC/venus_vt_conv.c"            "$STAGE_DIR/venus_vt_conv.c"
cp "$VENUS_SRC/venus_vt_ctl.c"             "$STAGE_DIR/venus_vt_ctl.c"
cp "$VENUS_SRC/libhakios_venus_vt.m"       "$STAGE_DIR/libhakios_venus_vt.m"
cp "$MP4_HDR"                              "$STAGE_DIR/vayu_mp4_mux.h"
cp "$F44_09_DIR/vayu_venus_vt_f44_logic.h" "$STAGE_DIR/vayu_venus_vt_f44_logic.h"
cp "$SCRIPT_DIR/vayu_venus_vt_e2e.h"       "$STAGE_DIR/vayu_venus_vt_e2e.h"
cp "$SCREENREC_DIR/vayu_screenrec.m"       "$STAGE_DIR/vayu_screenrec.m"
cp "$SCREENREC_DIR/vayu_screenrec.entitlements" "$STAGE_DIR/vayu_screenrec.entitlements"

# Apply F44-09 bridge patch first, then F45-07 end-to-end fixes
python3 "$F44_09_DIR/apply_f44_09_i27_vt_and_calm.py" --venus-vt "$STAGE_DIR/libhakios_venus_vt.m"
python3 "$SCRIPT_DIR/apply_f45_07_venus_vt_e2e.py" \
    --ioctl-h "$STAGE_DIR/vayu_venus_ioctl.h" \
    --venus-vt-ctl "$STAGE_DIR/venus_vt_ctl.c" \
    --venus-vt-m "$STAGE_DIR/libhakios_venus_vt.m" \
    --screenrec-m "$STAGE_DIR/vayu_screenrec.m"

# 1. venus_vt_ctl.f45
CTL_BIN="$OUT_DIR/venus_vt_ctl.f45"
echo "[f45-07] Building $CTL_BIN (arm64e -fno-ptrauth-returns)..."
"$CLANG" \
    -arch arm64e -fno-ptrauth-returns -std=c11 -O2 -Wall -Wextra -Werror \
    -miphoneos-version-min=16.5 -isysroot "$SDK" \
    -I "$STAGE_DIR" \
    "$STAGE_DIR/venus_vt_ctl.c" "$STAGE_DIR/venus_vt_conv.c" \
    -o "$CTL_BIN"
codesign -f -s - "$CTL_BIN"
verify_zero_pac_ret "$CTL_BIN"

# 2. libhakios-venus-vt.f45.dylib
VT_DYLIB="$OUT_DIR/libhakios-venus-vt.f45.dylib"
echo "[f45-07] Building $VT_DYLIB (arm64e -fno-ptrauth-returns)..."
"$CLANG" \
    -arch arm64e -fno-ptrauth-returns -O2 -Wall -Wextra -Werror \
    -miphoneos-version-min=16.5 -isysroot "$SDK" \
    -dynamiclib -install_name /private/bootstrap/lib/libhakios-venus-vt.dylib \
    -I "$STAGE_DIR" \
    -framework Foundation -framework CoreFoundation -framework CoreMedia \
    -framework CoreVideo -framework IOSurface -framework VideoToolbox \
    "$STAGE_DIR/libhakios_venus_vt.m" "$STAGE_DIR/venus_vt_conv.c" \
    -o "$VT_DYLIB"
codesign -f -s - "$VT_DYLIB"
verify_zero_pac_ret "$VT_DYLIB"

# 3. vayu_screenrec.f45
SR_BIN="$OUT_DIR/vayu_screenrec.f45"
echo "[f45-07] Building $SR_BIN (arm64e -fno-ptrauth-returns)..."
"$CLANG" \
    -arch arm64e -fno-ptrauth-returns -fobjc-arc -O2 -Wall -Wextra -Werror \
    -miphoneos-version-min=16.5 -isysroot "$SDK" \
    -framework Foundation -framework AVFoundation \
    -framework CoreMedia -framework CoreVideo -framework VideoToolbox \
    "$STAGE_DIR/vayu_screenrec.m" \
    -o "$SR_BIN"
codesign -f -s - --entitlements "$STAGE_DIR/vayu_screenrec.entitlements" "$SR_BIN"
verify_zero_pac_ret "$SR_BIN"

echo "[f45-07] BUILD OK: venus_vt_ctl.f45 + libhakios-venus-vt.f45.dylib + vayu_screenrec.f45 (all arm64e, pac_ret=0)"

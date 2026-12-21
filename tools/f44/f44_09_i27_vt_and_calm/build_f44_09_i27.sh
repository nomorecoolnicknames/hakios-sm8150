#!/usr/bin/env bash
# build_f44_09_i27.sh -- macbuild arm64e (-fno-ptrauth-returns, pac_ret=0) build script for
# Round F44-09:
#   1. libhakios-venus-vt.f44.dylib (SM8150 Venus VideoToolbox HW encoder bridge, R44-02 Gaps #1 & #6)
#   2. vayu_launchd_merge.f44       (standalone iOS 27 pre-PID-1 launchd merger, 41 CPU-hog rules)
#
# Enforces ZERO PAC-return instructions (pacibsp/paciasp/retab/retaa == 0) via otool -tV
# on every produced arm64e Mach-O binary!
#
# Usage (on macbuild):
#   bash build_f44_09_i27.sh \
#       [--venus-src ~/hakios-build/f41-work/n03_venus_hw_vt] \
#       [--f44-dir   ~/hakios-build/f44-work/f44_09_i27_vt_and_calm] \
#       [--out-dir   ~/hakios-build/f44-work/out]
#
# SPDX-License-Identifier: MIT
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VENUS_SRC="${VENUS_SRC:-$HOME/hakios-build/f41-work/n03_venus_hw_vt}"
F44_DIR="${F44_DIR:-$SCRIPT_DIR}"
OUT_DIR="${OUT_DIR:-$HOME/hakios-build/f44-work/out}"
STAGE_DIR=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --venus-src) VENUS_SRC="$2"; shift 2 ;;
        --f44-dir)   F44_DIR="$2"; shift 2 ;;
        --out-dir)   OUT_DIR="$2"; shift 2 ;;
        --stage-dir) STAGE_DIR="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,18p' "$0"
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
CLANG="$(xcrun --sdk iphoneos --find clang)"
mkdir -p "$OUT_DIR"

if [[ -z "$STAGE_DIR" ]]; then
    STAGE_DIR="$(mktemp -d "${TMPDIR:-/tmp}/f44_09_stage.XXXXXX")"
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

echo "[f44-09] SDK=$SDK"
echo "[f44-09] VENUS_SRC=$VENUS_SRC"
echo "[f44-09] F44_DIR=$F44_DIR"
echo "[f44-09] OUT_DIR=$OUT_DIR"

# ---------------------------------------------------------------------------
# 1. Stage & patch libhakios_venus_vt.m (non-destructive copy in STAGE_DIR)
# ---------------------------------------------------------------------------
cp "$VENUS_SRC/libhakios_venus_vt.m" "$STAGE_DIR/libhakios_venus_vt.m"
cp "$VENUS_SRC/venus_vt_conv.c"      "$STAGE_DIR/venus_vt_conv.c"
cp "$VENUS_SRC/venus_vt_conv.h"      "$STAGE_DIR/venus_vt_conv.h"
cp "$VENUS_SRC/vayu_venus_ioctl.h"   "$STAGE_DIR/vayu_venus_ioctl.h"
cp "$F44_DIR/vayu_venus_vt_f44_logic.h" "$STAGE_DIR/vayu_venus_vt_f44_logic.h"

python3 "$F44_DIR/apply_f44_09_i27_vt_and_calm.py" --venus-vt "$STAGE_DIR/libhakios_venus_vt.m"

VT_DYLIB="$OUT_DIR/libhakios-venus-vt.f44.dylib"
echo "[f44-09] Building $VT_DYLIB (arm64e -fno-ptrauth-returns)..."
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

# ---------------------------------------------------------------------------
# 2. Standalone arm64e -fno-ptrauth-returns compile for vayu_launchd_merge.f44
# ---------------------------------------------------------------------------
MERGE_BIN="$OUT_DIR/vayu_launchd_merge.f44"
echo "[f44-09] Building $MERGE_BIN (arm64e -fno-ptrauth-returns)..."
"$CLANG" \
    -arch arm64e -fno-ptrauth-returns -O2 -Wall -Wextra -Werror \
    -miphoneos-version-min=16.0 -isysroot "$SDK" \
    -I "$F44_DIR" \
    -framework CoreFoundation \
    "$F44_DIR/vayu_launchd_merge_rules.f44.c" \
    -o "$MERGE_BIN"
codesign -f -s - "$MERGE_BIN"
verify_zero_pac_ret "$MERGE_BIN"

echo "[f44-09] BUILD OK: $VT_DYLIB + $MERGE_BIN (both arm64e, pac_ret=0)"

#!/usr/bin/env bash
# build_p7_05_ios.sh
#
# Reproducible ARMv8.0-A clean iOS 16.5 cross-compile, Mach-O instruction audit,
# plist validation, and host GCC+Clang ASan+UBSan verification for P7-05
# (Meizu PRO 7 Rear 1.91" AMOLED RM67162 native iOS 16.5 daemon & injector).
#
# Safety:
#   - NEVER mutates any live tree on build or n8n.
#   - Runs all compilation/testing inside mktemp -d /mnt/rb3/hakios-spill/p7_05.XXXXXX
#     with automatic cleanup trap.
#   - Strictly verifies 0 LSE, 0 PAN, 0 PAC, 0 FP16, 0 DotProd, 0 RCPC ARMv8.0-A traps
#     using build_meizu_ios16_rootfs.py (--strict-hints --objdump).

set -euo pipefail

SRC_DIR="${1:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
AUDITOR="${2:-/home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/build_meizu_ios16_rootfs.py}"
XNU_ENV="${XNU_ENV:-/mnt/forge/vlad/hakios/legacy/xnu-env.sh}"
SPILL_BASE="${SPILL_BASE:-/mnt/rb3/hakios-spill}"

if [ ! -d "$SPILL_BASE" ]; then
    SPILL_BASE="/tmp"
fi

TD="$(mktemp -d "${SPILL_BASE}/p7_05.XXXXXX")"
trap 'rm -rf "$TD"' EXIT

echo "=== [1/5] Workspace: $TD (sources: $SRC_DIR) ==="
mkdir -p "$TD/stage/bin" "$TD/stage/lib" "$TD/host"

echo "=== [2/5] Validate com.meizu.reard.plist via plistlib ==="
python3 - "$SRC_DIR/com.meizu.reard.plist" <<'PY'
import plistlib, sys
p = sys.argv[1]
with open(p, "rb") as f:
    d = plistlib.load(f)
assert d["Label"] == "com.meizu.reard", f"bad label: {d.get('Label')}"
assert d["ProgramArguments"] == ["/redwood/bin/meizu_rear_iosd"], f"bad argv: {d.get('ProgramArguments')}"
assert d["RunAtLoad"] is True
assert d["KeepAlive"] == {"SuccessfulExit": False}
assert "DYLD_INSERT_LIBRARIES" not in str(d), "forbidden DYLD_INSERT_LIBRARIES in plist!"
print(f"PLIST OK: {p} (Label={d['Label']}, ProgramArguments={d['ProgramArguments']})")
PY

echo "=== [3/5] Cross-compile iOS 16.5 arm64 (strict ARMv8.0-A: -mcpu=apple-a7 -mno-outline-atomics) ==="
if [ ! -f "$XNU_ENV" ]; then
    echo "ERROR: xnu-env.sh not found at $XNU_ENV" >&2
    exit 1
fi
# shellcheck source=/dev/null
source "$XNU_ENV"
IOS_SDK="${THEOS:-$HOME/theos}/sdks/iPhoneOS16.5.sdk"
if [ ! -d "$IOS_SDK" ]; then
    echo "ERROR: iPhoneOS16.5.sdk not found at $IOS_SDK" >&2
    exit 1
fi

ARMV80_FLAGS=(
    -arch arm64
    -isysroot "$IOS_SDK"
    -mcpu=apple-a7
    -mno-outline-atomics
    -O2
    -Wall -Wextra
    -Wl,-adhoc_codesign
)

xnu-clang "${ARMV80_FLAGS[@]}" \
    -I"$SRC_DIR" \
    -o "$TD/stage/bin/meizu_rear_iosd" \
    "$SRC_DIR/meizu_rear_iosd.c"

xnu-clang "${ARMV80_FLAGS[@]}" \
    -I"$SRC_DIR" \
    -fobjc-arc \
    -dynamiclib \
    -install_name /redwood/lib/libmeizu_rear_inject.dylib \
    -framework Foundation \
    -framework CoreFoundation \
    -lobjc \
    -o "$TD/stage/lib/libmeizu_rear_inject.dylib" \
    "$SRC_DIR/libmeizu_rear_inject.m"

ls -la "$TD/stage/bin/meizu_rear_iosd" "$TD/stage/lib/libmeizu_rear_inject.dylib"
file "$TD/stage/bin/meizu_rear_iosd" "$TD/stage/lib/libmeizu_rear_inject.dylib"
otool -hv "$TD/stage/bin/meizu_rear_iosd" "$TD/stage/lib/libmeizu_rear_inject.dylib"
otool -L "$TD/stage/bin/meizu_rear_iosd" "$TD/stage/lib/libmeizu_rear_inject.dylib"

echo "=== [4/5] ARMv8.0-A Mach-O Instruction Audit (build_meizu_ios16_rootfs.py) ==="
python3 "$AUDITOR" \
    --target pro7s \
    --scan-dir "$TD/stage" \
    --strict-hints \
    --objdump \
    --json-report "$TD/audit.json"

cat "$TD/audit.json"

echo "=== [5/5] Host C11 ASan+UBSan Test Suite & Daemon Dry-Run (GCC + Clang) ==="
ARCH="$(uname -m)"
for CC_BIN in gcc clang; do
    echo "--- Host build & test with $CC_BIN (ASan+UBSan, setarch $ARCH -R) ---"
    "$CC_BIN" -std=c11 -O2 -g \
        -Wall -Wextra -Werror -Wpedantic \
        -fsanitize=address,undefined -fno-omit-frame-pointer \
        -I"$SRC_DIR" \
        -o "$TD/host/test_p7_05_${CC_BIN}" \
        "$SRC_DIR/test_p7_05_rear_ui.c"
    setarch "$ARCH" -R "$TD/host/test_p7_05_${CC_BIN}"

    "$CC_BIN" -std=c11 -O2 -g \
        -Wall -Wextra -Werror -Wpedantic \
        -fsanitize=address,undefined -fno-omit-frame-pointer \
        -I"$SRC_DIR" \
        -o "$TD/host/meizu_rear_iosd_${CC_BIN}" \
        "$SRC_DIR/meizu_rear_iosd.c"
    for MODE in 0 1 2 3 4; do
        setarch "$ARCH" -R "$TD/host/meizu_rear_iosd_${CC_BIN}" \
            --dry-run --frames 50 --mode "$MODE" \
            --dump-ppm "$TD/host/mode_${MODE}_${CC_BIN}.ppm"
    done
done

echo "=== ALL P7-05 CHECKS PASSED ==="

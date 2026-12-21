#!/usr/bin/env bash
# build_f46_02_i27_net_call.sh — Build & verify SM8150-safe arm64e iOS 27 binaries:
#   - net_test.f46.i27           (/private/bootstrap/bin/net_test)
#   - ctshimd.f46.i27            (/private/bootstrap/bin/ctshimd)
#   - apphangd.f46.i27           (/private/bootstrap/bin/apphangd)
#   - vayu_launchd_merge.f46.i27 (/private/bootstrap/bin/vayu_launchd_merge) [optional if MERGE_DIR set]
#
# Strict SM8150 arm64e constraints (no ARMv8.3 PAC hardware on Kryo 485):
#   - Compiled with -arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics
#   - Automated otool -tV audit enforces BOTH:
#       pac_ret  == 0 (pacibsp|paciasp|retab|retaa)
#       pac_call == 0 (pacia|pacib|pacda|pacdb|paciza|pacizb|autia|autib|autda|autdb|blraa|blrab|braa|brab|blraaz|blrabz|braaz|brabz)
#   - Uses iOS 27 XNU-12377 ABI headers (vayu-shared/bsd/sys/{vayu_voice.h,vayu_sms.h})
#   - Never edits live source trees: stages everything in mktemp -d with trap cleanup.
#   - Validates all 3 LaunchDaemon plists via Python plistlib.
#
# Usage on macbuild:
#   SRC_DIR=/path/to/i16-ul-src VAYU_SHARED=~/hakios-build/vayu-shared \
#   OUT_DIR=/tmp/out_f46_02 ./build_f46_02_i27_net_call.sh
#
# Or pull sources read-only from build over SSH:
#   PULL_FROM_BUILD=1 VAYU_SHARED=~/hakios-build/vayu-shared \
#   OUT_DIR=/tmp/out_f46_02 ./build_f46_02_i27_net_call.sh
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VAYU_SHARED="${VAYU_SHARED:-$HOME/hakios-build/vayu-shared}"
SRC_DIR="${SRC_DIR:-}"
MERGE_DIR="${MERGE_DIR:-}"
OUT_DIR="${OUT_DIR:-$PWD/out_f46_02}"
MIN_IOS="${MIN_IOS:-16.0}"
PULL_FROM_BUILD="${PULL_FROM_BUILD:-0}"
BUILD_HOST="${BUILD_HOST:-build}"
BUILD_UL_SRC="${BUILD_UL_SRC:-/mnt/rb3/hakios-spill/i16-f12/ul/userland/src}"
DRY_RUN=0

if [[ "${1:-}" == "--dry-run" ]]; then
    DRY_RUN=1
fi

SDK="${SDK:-$(xcrun --sdk iphoneos --show-sdk-path 2>/dev/null || echo /Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS27.2.sdk)}"
CLANG="${CLANG:-$(xcrun --sdk iphoneos -f clang 2>/dev/null || echo /usr/bin/clang)}"

COMMON_ARM64E_FLAGS=(
    -arch arm64e
    -fno-ptrauth-returns
    -fno-ptrauth-calls
    -fno-ptrauth-intrinsics
    -isysroot "$SDK"
    "-miphoneos-version-min=${MIN_IOS}"
    -O2
    -Wl,-adhoc_codesign
)

verify_arm64e_zero_pac() {
    local bin="$1"
    local archs pac_ret pac_call
    archs="$(lipo -archs "$bin")"
    if [[ "$archs" != *"arm64e"* ]]; then
        echo "FAIL: $bin archs='$archs' (expected arm64e)" >&2
        exit 1
    fi
    pac_ret="$({ otool -tV "$bin" | grep -E '\b(pacibsp|paciasp|retab|retaa)\b' || true; } | wc -l | tr -d ' ')"
    pac_call="$({ otool -tV "$bin" | grep -E '\b(pacia|pacib|pacda|pacdb|paciza|pacizb|autia|autib|autda|autdb|blraa|blrab|braa|brab|blraaz|blrabz|braaz|brabz)\b' || true; } | wc -l | tr -d ' ')"
    echo "  [VERIFY] $(basename "$bin"): archs=$archs pac_ret=$pac_ret pac_call=$pac_call size=$(stat -f%z "$bin" 2>/dev/null || stat -c%s "$bin") B"
    if [[ "$pac_ret" != "0" || "$pac_call" != "0" ]]; then
        echo "FAIL: $bin contains PAC instructions (pac_ret=$pac_ret pac_call=$pac_call)!" >&2
        otool -tV "$bin" | grep -E '\b(pac|aut|retab|retaa|blra|bra[ab])\w*\b' | head -n 20 >&2
        exit 1
    fi
}

sign_adhoc() {
    local bin="$1"
    if command -v codesign >/dev/null 2>&1; then
        codesign -f -s - "$bin" >/dev/null 2>&1 || true
    fi
    if command -v ldid >/dev/null 2>&1; then
        ldid -S "$bin"
    fi
}

if [[ "$DRY_RUN" == "1" ]]; then
    echo "[DRY-RUN] SDK=$SDK"
    echo "[DRY-RUN] CLANG=$CLANG"
    echo "[DRY-RUN] VAYU_SHARED=$VAYU_SHARED"
    echo "[DRY-RUN] OUT_DIR=$OUT_DIR"
    echo "[DRY-RUN] FLAGS=${COMMON_ARM64E_FLAGS[*]}"
    python3 "$SCRIPT_DIR/apply_f46_02_i27_net_call.py" --validate-plists
    exit 0
fi

if [[ ! -d "$SDK" ]]; then
    echo "ERROR: iPhoneOS SDK not found at: $SDK" >&2
    exit 1
fi
if [[ ! -f "$VAYU_SHARED/bsd/sys/vayu_voice.h" || ! -f "$VAYU_SHARED/bsd/sys/vayu_sms.h" ]]; then
    echo "ERROR: i27 kernel ABI headers not found under VAYU_SHARED=$VAYU_SHARED/bsd/sys/" >&2
    exit 1
fi

python3 "$SCRIPT_DIR/apply_f46_02_i27_net_call.py" --validate-plists

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/f46_02_i27_net_call.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

if [[ "$PULL_FROM_BUILD" == "1" ]]; then
    echo "[f46-02] Pulling ctshimd.m + apphangd.m + logic headers from ${BUILD_HOST}:${BUILD_UL_SRC} ..."
    ssh "$BUILD_HOST" "tar -cf - -C '$BUILD_UL_SRC' ctshimd.m apphangd.m vayu_street_net_power_logic.h vayu_f42_03_logic.h vayu_i16_outdoor_f45_logic.h" \
        | tar -xf - -C "$STAGE"
else
    if [[ -z "$SRC_DIR" || ! -f "$SRC_DIR/ctshimd.m" || ! -f "$SRC_DIR/apphangd.m" ]]; then
        echo "ERROR: set SRC_DIR=/path/to/src (ctshimd.m, apphangd.m, logic headers) or PULL_FROM_BUILD=1" >&2
        exit 1
    fi
    cp "$SRC_DIR/ctshimd.m" \
       "$SRC_DIR/apphangd.m" \
       "$SRC_DIR/vayu_street_net_power_logic.h" \
       "$SRC_DIR/vayu_f42_03_logic.h" \
       "$STAGE/"
    if [[ -f "$SRC_DIR/vayu_i16_outdoor_f45_logic.h" ]]; then
        cp "$SRC_DIR/vayu_i16_outdoor_f45_logic.h" "$STAGE/"
    fi
fi

# Stage portable net_test_i27.m + F46-02 logic header + iOS 27 XNU-12377 ABI headers
cp "$SCRIPT_DIR/net_test_i27.m" "$STAGE/net_test_i27.m"
cp "$SCRIPT_DIR/vayu_i27_net_call_f46_logic.h" "$STAGE/vayu_i27_net_call_f46_logic.h"
cp "$VAYU_SHARED/bsd/sys/vayu_voice.h" "$STAGE/vayu_voice.h"
cp "$VAYU_SHARED/bsd/sys/vayu_sms.h" "$STAGE/vayu_sms.h"

# Patch staged ctshimd.m and apphangd.m (never mutating live trees)
python3 "$SCRIPT_DIR/apply_f46_02_i27_net_call.py" --stage-userland "$STAGE"

mkdir -p "$OUT_DIR"

echo "[f46-02] Building net_test.f46.i27 (arm64e, -fno-ptrauth-returns -fno-ptrauth-calls, ARC) ..."
"$CLANG" "${COMMON_ARM64E_FLAGS[@]}" \
    -fobjc-arc \
    "-I${STAGE}" \
    -framework Foundation \
    -framework CoreFoundation \
    -framework SystemConfiguration \
    -lobjc \
    -o "$OUT_DIR/net_test.f46.i27" \
    "$STAGE/net_test_i27.m"
sign_adhoc "$OUT_DIR/net_test.f46.i27"

echo "[f46-02] Building ctshimd.f46.i27 (arm64e, -fno-ptrauth-returns -fno-ptrauth-calls, MRC) ..."
"$CLANG" "${COMMON_ARM64E_FLAGS[@]}" \
    -fno-objc-arc \
    "-I${STAGE}" \
    -framework Foundation \
    -framework CoreFoundation \
    -lobjc \
    -o "$OUT_DIR/ctshimd.f46.i27" \
    "$STAGE/ctshimd.m"
sign_adhoc "$OUT_DIR/ctshimd.f46.i27"

echo "[f46-02] Building apphangd.f46.i27 (arm64e, -fno-ptrauth-returns -fno-ptrauth-calls, MRC) ..."
"$CLANG" "${COMMON_ARM64E_FLAGS[@]}" \
    -fno-objc-arc \
    "-I${STAGE}" \
    -framework Foundation \
    -framework CoreFoundation \
    -lobjc \
    -o "$OUT_DIR/apphangd.f46.i27" \
    "$STAGE/apphangd.m"
sign_adhoc "$OUT_DIR/apphangd.f46.i27"

verify_arm64e_zero_pac "$OUT_DIR/net_test.f46.i27"
verify_arm64e_zero_pac "$OUT_DIR/ctshimd.f46.i27"
verify_arm64e_zero_pac "$OUT_DIR/apphangd.f46.i27"

if [[ -n "$MERGE_DIR" && -f "$MERGE_DIR/vayu_launchd_merge_rules.f44.c" ]]; then
    mkdir -p "$STAGE/merge"
    cp "$MERGE_DIR/vayu_launchd_merge_rules.f44.h" "$MERGE_DIR/vayu_launchd_merge_rules.f44.c" "$STAGE/merge/"
    python3 "$SCRIPT_DIR/apply_f46_02_i27_net_call.py" --launchd-merge-dir "$STAGE/merge"
    echo "[f46-02] Building vayu_launchd_merge.f46.i27 (arm64e, -fno-ptrauth-returns -fno-ptrauth-calls) ..."
    "$CLANG" "${COMMON_ARM64E_FLAGS[@]}" \
        -Wall -Wextra -Werror \
        "-I${STAGE}/merge" \
        -framework CoreFoundation \
        -o "$OUT_DIR/vayu_launchd_merge.f46.i27" \
        "$STAGE/merge/vayu_launchd_merge_rules.f44.c"
    sign_adhoc "$OUT_DIR/vayu_launchd_merge.f46.i27"
    verify_arm64e_zero_pac "$OUT_DIR/vayu_launchd_merge.f46.i27"
fi

# Copy validated LaunchDaemon plists alongside built binaries
cp "$SCRIPT_DIR/com.hakios.net_test.plist" \
   "$SCRIPT_DIR/com.hakios.ctshimd.plist" \
   "$SCRIPT_DIR/com.hakios.apphangd.plist" \
   "$OUT_DIR/"

echo "[f46-02] Linked libraries:"
otool -L "$OUT_DIR/net_test.f46.i27" "$OUT_DIR/ctshimd.f46.i27" "$OUT_DIR/apphangd.f46.i27"
echo "[f46-02] DONE: all iOS 27 arm64e binaries built with pac_ret=0, pac_call=0."

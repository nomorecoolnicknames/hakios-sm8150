#!/usr/bin/env bash
# rebuild_i27_pac0_all.sh -- Systemic zero-PAC (pac_ret=0, pac_call=0) arm64e rebuild
# for ALL iOS 27 userland binaries on macbuild (Track F46-13 / R46-02 P0-2 & P1-4).
#
# Rebuilds EVERY target in an isolated scratch directory (ZERO mutations to live trees!)
# with:
#   -arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics
#
# Targets built & verified (9 Mach-O arm64e binaries):
#   1. libhakios.bio.f46.i27.dylib  (F46-03 Touch ID inject, now pac_call=0 too!)
#   2. vayu_biod.f46.i27            (F46-03 Touch ID daemon + entitlements)
#   3. passcoded.f46.i27            (F46-03 Passcode daemon + entitlements)
#   4. libvayu-preboot.f46.dylib    (F43-05 preboot + accurate Action A Metal banner)
#   5. libhakios-venus-vt.f46.dylib (F44-09 + F45-07 Venus VideoToolbox bridge)
#   6. venus_vt_ctl.f46.i27         (F45-07 Venus VT CLI)
#   7. vayu_screenrec.f46.i27       (F45-07 ReplayKit/VTHW CLI + entitlements)
#   8. cam27_photo.f46.i27          (F43-03 Flash-Photo & Torch CLI)
#   9. vayu_irsend.f46.i27          (MiRemote IR blaster CLI)
#
# Strict Gate on EVERY output:
#   - lipo -archs contains arm64e
#   - otool -tV pac_ret == 0 (pacibsp|paciasp|pacib|pacia|pacibz|paciaz|autibsp|autiasp|autib|autia|retab|retaa)
#   - otool -tV pac_call == 0 (blraa|blrab|blraaz|blrabz|braa|brab|braaz|brabz|pacda|pacdb|pacdza|pacdzb|autda|autdb|autdza|autdzb|pacga|xpaci|xpacd|ldraa|ldrab|eretaa|eretab)
#   - codesign --verify --strict PASS (+ entitlement check where required)
#
# Usage (on macbuild):
#   bash rebuild_i27_pac0_all.sh --out-dir /tmp/f46_13_out --f46-03-dir /tmp/f46_03
#   bash rebuild_i27_pac0_all.sh --dry-run
set -euo pipefail

DRY_RUN=0
OUT_DIR=""
KEEP_OUT=1

# Source roots (read-only! Never modified in place)
HAKIOS_BUILD="${HAKIOS_BUILD:-$HOME/hakios-build}"
F46_03_DIR="${F46_03_DIR:-$HAKIOS_BUILD/f46-work/f46_03_i27_touchid_full}"
BIO_SRC_DIR="${BIO_SRC_DIR:-$HAKIOS_BUILD/f43-work/i16-src}"
PREBOOT_DIR="${PREBOOT_DIR:-$HAKIOS_BUILD/f43-work/f43_05_i27_ruca_sapd_miremote}"
PREBOOT_INC="${PREBOOT_INC:-$HAKIOS_BUILD/preboot_f36}"
BT39_INC="${BT39_INC:-$HAKIOS_BUILD/f39-work/m05_i27_about_bt}"
F45_07_DIR="${F45_07_DIR:-$HAKIOS_BUILD/f45-work/f45_07_venus_vt_e2e}"
VENUS_SRC="${VENUS_SRC:-$HAKIOS_BUILD/f45-07-src/f40-work/n03_venus_hw_vt}"
MP4_HDR="${MP4_HDR:-$HAKIOS_BUILD/f45-07-src/f40-work/n01_i27_replay_mux/vayu_mp4_mux.h}"
F44_09_DIR="${F44_09_DIR:-$HAKIOS_BUILD/f45-07-src/f44-work/f44_09_i27_vt_and_calm}"
SCREENREC_DIR="${SCREENREC_DIR:-$HAKIOS_BUILD/f45-07-src/f38-work/ctx/i27_ul/f32}"
CAM27_DIR="${CAM27_DIR:-$HAKIOS_BUILD/f43-work/f43_03_i27_cam_torch_mic}"
MIREMOTE_DIR="${MIREMOTE_DIR:-$HAKIOS_BUILD/miremote}"
MIN_IOS="${MIN_IOS:-16.5}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --out-dir)      OUT_DIR="$2"; shift 2 ;;
        --f46-03-dir)   F46_03_DIR="$2"; shift 2 ;;
        --bio-src-dir)  BIO_SRC_DIR="$2"; shift 2 ;;
        --min-ios)      MIN_IOS="$2"; shift 2 ;;
        --dry-run)      DRY_RUN=1; shift ;;
        --ephemeral)    KEEP_OUT=0; shift ;;
        -h|--help)      sed -n '2,32p' "$0"; exit 0 ;;
        *)              echo "ERROR: unknown arg: $1" >&2; exit 2 ;;
    esac
done

PAC_RET_RE='\b(pacibsp|paciasp|pacib|pacia|pacibz|paciaz|pacib1716|pacia1716|autibsp|autiasp|autib|autia|autibz|autiaz|autib1716|autia1716|retab|retaa)\b'
PAC_CALL_RE='\b(blraa|blrab|blraaz|blrabz|braa|brab|braaz|brabz|pacda|pacdb|pacdza|pacdzb|autda|autdb|autdza|autdzb|pacga|xpaci|xpacd|xpaclri|ldraa|ldrab|eretaa|eretab)\b'

if [[ "$DRY_RUN" == "1" ]]; then
    echo "[DRY-RUN] Flags: -arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics -miphoneos-version-min=${MIN_IOS}"
    echo "[DRY-RUN] Targets (9): libhakios.bio.f46.i27.dylib, vayu_biod.f46.i27, passcoded.f46.i27, libvayu-preboot.f46.dylib, libhakios-venus-vt.f46.dylib, venus_vt_ctl.f46.i27, vayu_screenrec.f46.i27, cam27_photo.f46.i27, vayu_irsend.f46.i27"
    echo "[DRY-RUN] Gate: arch=arm64e, pac_ret=0, pac_call=0, codesign --verify --strict"
    exit 0
fi

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "ERROR: rebuild_i27_pac0_all.sh must run on macbuild (Darwin / Xcode iPhoneOS SDK)." >&2
    exit 1
fi

SDK="${SDK:-$(xcrun --sdk iphoneos --show-sdk-path)}"
CLANG="${CLANG:-$(xcrun --sdk iphoneos --find clang)}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/f46_13_pac0_work.XXXXXX")"
if [[ -z "$OUT_DIR" ]]; then
    OUT_DIR="$WORK/out"
    KEEP_OUT=0
else
    mkdir -p "$OUT_DIR"
fi
mkdir -p "$OUT_DIR"

cleanup() {
    rm -rf "$WORK"
    if [[ "$KEEP_OUT" == "0" && -d "$OUT_DIR" ]]; then
        rm -rf "$OUT_DIR"
    fi
}
trap cleanup EXIT

PAC0_FLAGS=(
    -arch arm64e
    -fno-ptrauth-returns
    -fno-ptrauth-calls
    -fno-ptrauth-intrinsics
    "-miphoneos-version-min=${MIN_IOS}"
    -isysroot "${SDK}"
    -O2
)

RESULTS_LOG="$WORK/results.tsv"
: > "$RESULTS_LOG"

verify_pac0_strict() {
    local bin="$1"
    local require_bio_ent="${2:-0}"
    local name
    name="$(basename "$bin")"

    local archs
    archs="$(lipo -archs "$bin")"
    if [[ "$archs" != *"arm64e"* ]]; then
        echo "FAIL: $name archs='$archs' (expected arm64e)" >&2
        exit 1
    fi

    local disasm="$WORK/${name}.disasm"
    otool -tV "$bin" > "$disasm"

    local pac_ret pac_call
    pac_ret="$(grep -cE "$PAC_RET_RE" "$disasm" || true)"
    pac_call="$(grep -cE "$PAC_CALL_RE" "$disasm" || true)"

    codesign --verify --strict "$bin"

    if [[ "$require_bio_ent" == "1" ]]; then
        local ent_dump
        ent_dump="$(codesign -d --entitlements :- "$bin" 2>/dev/null)"
        for key in \
            AppleBiometricServicesUserClient \
            com.apple.keystore.sik.access \
            com.apple.private.applemesa.allow \
            com.apple.private.MobileKeyBag.unlock; do
            if ! grep -q "$key" <<<"$ent_dump"; then
                echo "FAIL: $name missing entitlement $key" >&2
                exit 1
            fi
        done
    fi

    local sz sha
    sz="$(stat -f%z "$bin")"
    sha="$(shasum -a 256 "$bin" | awk '{print substr($1,1,16)}')"
    printf "%s\t%s\t%s\t%s\t%s\t%s\n" "$name" "$archs" "$pac_ret" "$pac_call" "$sz" "$sha" >> "$RESULTS_LOG"

    if [[ "$pac_ret" != "0" || "$pac_call" != "0" ]]; then
        echo "FAIL: $name has pac_ret=$pac_ret pac_call=$pac_call (MUST BE 0/0!)" >&2
        grep -E "$PAC_RET_RE|$PAC_CALL_RE" "$disasm" | head -n 30 >&2
        exit 1
    fi
    echo "  [PASS] $name (arch=$archs, pac_ret=0, pac_call=0, codesign=OK, ${sz} B, sha256=${sha})"
}

echo "=== Track F46-13 Systemic Zero-PAC arm64e Rebuild (pac_ret=0, pac_call=0) ==="
echo "  SDK:   $SDK"
echo "  CLANG: $CLANG"
echo "  WORK:  $WORK"
echo "  OUT:   $OUT_DIR"

# =============================================================================
# 1-3. F46-03 Touch ID suite: libhakios.bio.f46.i27.dylib, vayu_biod.f46.i27, passcoded.f46.i27
# =============================================================================
echo ""
echo "[1-3/9] Building F46-03 Touch ID userland suite (with -fno-ptrauth-calls -fno-ptrauth-intrinsics)..."
BIO_STAGE="$WORK/bio_stage"
mkdir -p "$BIO_STAGE"
for f in vayu_biod.c inject_bio.c passcoded.m hakios_bio.h vayu_fp.h; do
    cp -f "$BIO_SRC_DIR/$f" "$BIO_STAGE/$f"
done
python3 "$F46_03_DIR/apply_f46_03_i27_touchid.py" --apply --patch-userland-dir "$BIO_STAGE" >/dev/null
python3 "$F46_03_DIR/apply_f46_03_i27_touchid.py" --verify-applied --patch-userland-dir "$BIO_STAGE" >/dev/null

BIO_ENT="$F46_03_DIR/vayu_biod_i27_entitlements.plist"

"$CLANG" "${PAC0_FLAGS[@]}" \
    -Wall -Wno-deprecated-declarations -Wno-availability \
    -fblocks -dynamiclib \
    -install_name /private/bootstrap/lib/libhakios.bio.f46.i27.dylib \
    -I"$BIO_STAGE" \
    -framework CoreFoundation -framework IOKit -lobjc -lMobileGestalt \
    -o "$OUT_DIR/libhakios.bio.f46.i27.dylib" \
    "$BIO_STAGE/inject_bio.c"
codesign -f -s - "$OUT_DIR/libhakios.bio.f46.i27.dylib"
verify_pac0_strict "$OUT_DIR/libhakios.bio.f46.i27.dylib" 0

"$CLANG" "${PAC0_FLAGS[@]}" \
    -Wall -Wno-deprecated-declarations -Wno-availability \
    -fblocks -DHAKIOS_BIO_NO_INJECT -x objective-c -fno-objc-arc \
    -I"$BIO_STAGE" \
    -framework Foundation -framework IOKit -lobjc \
    -o "$OUT_DIR/vayu_biod.f46.i27" \
    "$BIO_STAGE/vayu_biod.c" "$BIO_STAGE/inject_bio.c"
codesign -f -s - --entitlements "$BIO_ENT" "$OUT_DIR/vayu_biod.f46.i27"
verify_pac0_strict "$OUT_DIR/vayu_biod.f46.i27" 1

"$CLANG" "${PAC0_FLAGS[@]}" \
    -Wall -Wno-deprecated-declarations -Wno-availability \
    -fobjc-arc \
    -I"$BIO_STAGE" \
    -framework Foundation -framework IOKit -lobjc \
    -o "$OUT_DIR/passcoded.f46.i27" \
    "$BIO_STAGE/passcoded.m"
codesign -f -s - --entitlements "$BIO_ENT" "$OUT_DIR/passcoded.f46.i27"
verify_pac0_strict "$OUT_DIR/passcoded.f46.i27" 1

# =============================================================================
# 4. libvayu-preboot.f46.dylib (fixes pac_call=19 -> 0 AND misleading "HakiosMetal.f33" log)
# =============================================================================
echo ""
echo "[4/9] Building libvayu-preboot.f46.dylib..."
PREBOOT_STAGE="$WORK/preboot_stage"
mkdir -p "$PREBOOT_STAGE"
cp -f "$PREBOOT_DIR/vayu_preboot.f43.c" "$PREBOOT_STAGE/vayu_preboot.f46.c"
python3 - "$PREBOOT_STAGE/vayu_preboot.f46.c" <<'PY'
import sys
p = sys.argv[1]
s = open(p, "r", encoding="utf-8").read()
old = 'Action A: installed HakiosMetal.f33 -> '
new = 'Action A: installed HakiosMetal (staged) -> '
assert old in s, "Action A banner anchor missing"
s = s.replace(old, new)
open(p, "w", encoding="utf-8").write(s)
PY

"$CLANG" "${PAC0_FLAGS[@]}" \
    -Wall -Wextra \
    -dynamiclib \
    -Wl,-install_name,/private/bootstrap/lib/libvayu-preboot.dylib \
    -I"$PREBOOT_DIR" -I"$PREBOOT_INC" -I"$BT39_INC" \
    "$PREBOOT_STAGE/vayu_preboot.f46.c" \
    -lz \
    -o "$OUT_DIR/libvayu-preboot.f46.dylib"
codesign -f -s - "$OUT_DIR/libvayu-preboot.f46.dylib"
verify_pac0_strict "$OUT_DIR/libvayu-preboot.f46.dylib" 0

# =============================================================================
# 5-7. Venus VT + ScreenRec suite: libhakios-venus-vt.f46.dylib, venus_vt_ctl.f46.i27, vayu_screenrec.f46.i27
# =============================================================================
echo ""
echo "[5-7/9] Building Venus VideoToolbox & vayu_screenrec suite..."
VENUS_STAGE="$WORK/venus_stage"
mkdir -p "$VENUS_STAGE"
cp "$VENUS_SRC/vayu_venus_ioctl.h"         "$VENUS_STAGE/vayu_venus_ioctl.h"
cp "$VENUS_SRC/venus_vt_conv.h"            "$VENUS_STAGE/venus_vt_conv.h"
cp "$VENUS_SRC/venus_vt_conv.c"            "$VENUS_STAGE/venus_vt_conv.c"
cp "$VENUS_SRC/venus_vt_ctl.c"             "$VENUS_STAGE/venus_vt_ctl.c"
sed "s|IOSurface/IOSurface.h|IOSurface/IOSurfaceRef.h|g" "$VENUS_SRC/libhakios_venus_vt.m" > "$VENUS_STAGE/libhakios_venus_vt.m"
cp "$MP4_HDR"                              "$VENUS_STAGE/vayu_mp4_mux.h"
cp "$F44_09_DIR/vayu_venus_vt_f44_logic.h" "$VENUS_STAGE/vayu_venus_vt_f44_logic.h"
cp "$F45_07_DIR/vayu_venus_vt_e2e.h"       "$VENUS_STAGE/vayu_venus_vt_e2e.h"
cp "$SCREENREC_DIR/vayu_screenrec.m"       "$VENUS_STAGE/vayu_screenrec.m"
cp "$SCREENREC_DIR/vayu_screenrec.entitlements" "$VENUS_STAGE/vayu_screenrec.entitlements"

python3 "$F44_09_DIR/apply_f44_09_i27_vt_and_calm.py" --venus-vt "$VENUS_STAGE/libhakios_venus_vt.m" >/dev/null
python3 "$F45_07_DIR/apply_f45_07_venus_vt_e2e.py" \
    --ioctl-h "$VENUS_STAGE/vayu_venus_ioctl.h" \
    --venus-vt-ctl "$VENUS_STAGE/venus_vt_ctl.c" \
    --venus-vt-m "$VENUS_STAGE/libhakios_venus_vt.m" \
    --screenrec-m "$VENUS_STAGE/vayu_screenrec.m" >/dev/null

"$CLANG" "${PAC0_FLAGS[@]}" \
    -Wall -Wextra -Werror \
    -DkIOReturnSuccess=0 -dynamiclib \
    -install_name /private/bootstrap/lib/libhakios-venus-vt.dylib \
    -I"$VENUS_STAGE" \
    -framework Foundation -framework CoreFoundation -framework CoreMedia \
    -framework CoreVideo -framework IOSurface -framework VideoToolbox \
    "$VENUS_STAGE/libhakios_venus_vt.m" "$VENUS_STAGE/venus_vt_conv.c" \
    -o "$OUT_DIR/libhakios-venus-vt.f46.dylib"
codesign -f -s - "$OUT_DIR/libhakios-venus-vt.f46.dylib"
verify_pac0_strict "$OUT_DIR/libhakios-venus-vt.f46.dylib" 0

"$CLANG" "${PAC0_FLAGS[@]}" \
    -std=c11 -Wall -Wextra -Werror \
    -I"$VENUS_STAGE" \
    "$VENUS_STAGE/venus_vt_ctl.c" "$VENUS_STAGE/venus_vt_conv.c" \
    -o "$OUT_DIR/venus_vt_ctl.f46.i27"
codesign -f -s - "$OUT_DIR/venus_vt_ctl.f46.i27"
verify_pac0_strict "$OUT_DIR/venus_vt_ctl.f46.i27" 0

"$CLANG" "${PAC0_FLAGS[@]}" \
    -fobjc-arc -Wall -Wextra -Werror \
    -framework Foundation -framework AVFoundation \
    -framework CoreMedia -framework CoreVideo -framework VideoToolbox \
    "$VENUS_STAGE/vayu_screenrec.m" \
    -o "$OUT_DIR/vayu_screenrec.f46.i27"
codesign -f -s - --entitlements "$VENUS_STAGE/vayu_screenrec.entitlements" "$OUT_DIR/vayu_screenrec.f46.i27"
verify_pac0_strict "$OUT_DIR/vayu_screenrec.f46.i27" 0

# =============================================================================
# 8. cam27_photo.f46.i27
# =============================================================================
echo ""
echo "[8/9] Building cam27_photo.f46.i27..."
"$CLANG" "${PAC0_FLAGS[@]}" \
    -std=c11 -Wall -Wextra -Werror \
    -I"$CAM27_DIR" \
    "$CAM27_DIR/cam27_photo.c" -lm \
    -o "$OUT_DIR/cam27_photo.f46.i27"
codesign -f -s - "$OUT_DIR/cam27_photo.f46.i27"
verify_pac0_strict "$OUT_DIR/cam27_photo.f46.i27" 0

# =============================================================================
# 9. vayu_irsend.f46.i27
# =============================================================================
echo ""
echo "[9/9] Building vayu_irsend.f46.i27..."
"$CLANG" "${PAC0_FLAGS[@]}" \
    -std=c11 -Wall -Wextra \
    -I"$MIREMOTE_DIR" \
    "$MIREMOTE_DIR/vayu_irsend.c" \
    "$MIREMOTE_DIR/vayu_ir_proto.c" \
    "$MIREMOTE_DIR/vayu_ir_db.c" \
    -o "$OUT_DIR/vayu_irsend.f46.i27"
codesign -f -s - "$OUT_DIR/vayu_irsend.f46.i27"
verify_pac0_strict "$OUT_DIR/vayu_irsend.f46.i27" 0

echo ""
echo "=== VERIFIED ZERO-PAC SUMMARY TABLE (9/9 PASS) ==="
printf "%-32s %-8s %7s %8s %10s %s\n" "Binary" "Arch" "pac_ret" "pac_call" "Size(B)" "SHA256(16)"
printf "%-32s %-8s %7s %8s %10s %s\n" "--------------------------------" "--------" "-------" "--------" "----------" "----------------"
while IFS=$'\t' read -r name arch pr pc sz sha; do
    printf "%-32s %-8s %7s %8s %10s %s\n" "$name" "$arch" "$pr" "$pc" "$sz" "$sha"
done < "$RESULTS_LOG"
echo "ALL 9 i27 arm64e binaries built & verified: pac_ret=0, pac_call=0, codesign=OK."

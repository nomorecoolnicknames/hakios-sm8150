#!/usr/bin/env bash
# build_i27_media_bridge.sh -- Build arm64e iOS 27 libhakios.media.dylib + cam27_photo on macbuild.
#
# Usage (on macbuild):
#   bash build_i27_media_bridge.sh /path/to/ul/userland/src /path/to/out_dir
#
# Notes:
#   - Compiles with -arch arm64e -fno-ptrauth-returns -O2 against iPhoneOS SDK.
#   - Expects inject_media.c to have been patched via apply_f43_03_i27_media_bridge.py.
#   - Places cam27_photo and libhakios.media.dylib in out_dir, ad-hoc signed if codesign/ldid is present.
set -euo pipefail

SRC_DIR="${1:-.}"
OUT_DIR="${2:-./out_arm64e}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

SDK="${IOS_SDK:-$(xcrun --sdk iphoneos --show-sdk-path)}"
CC="${IOS_CLANG:-$(xcrun --sdk iphoneos --find clang)}"
FLAGS="-arch arm64e -fno-ptrauth-returns -isysroot ${SDK} -miphoneos-version-min=16.0 -O2"

mkdir -p "${OUT_DIR}"

echo "[f43-03] Building cam27_photo (arm64e, -fno-ptrauth-returns)..."
"${CC}" ${FLAGS} -std=c11 -Wall -Wextra -Werror \
    -I"${SCRIPT_DIR}" \
    -o "${OUT_DIR}/cam27_photo" \
    "${SCRIPT_DIR}/cam27_photo.c" -lm

if [ -f "${SRC_DIR}/inject_media.c" ] && [ -f "${SRC_DIR}/camera_device.c" ] && \
   [ -f "${SRC_DIR}/camera_isp.c" ] && [ -f "${SRC_DIR}/camera27.c" ]; then
    echo "[f43-03] Building libhakios.media.dylib (arm64e, -fno-ptrauth-returns)..."
    "${CC}" ${FLAGS} -dynamiclib \
        -install_name /redwood/lib/libhakios.media.dylib \
        -framework CoreFoundation \
        -framework CoreMedia \
        -framework CoreVideo \
        -framework IOSurface \
        -lobjc \
        -o "${OUT_DIR}/libhakios.media.dylib" \
        "${SRC_DIR}/inject_media.c" \
        "${SRC_DIR}/camera_device.c" \
        "${SRC_DIR}/camera_isp.c" \
        "${SRC_DIR}/camera27.c"
else
    echo "[f43-03] Skipping libhakios.media.dylib: camera sources not found in ${SRC_DIR}"
fi

if command -v codesign >/dev/null 2>&1; then
    codesign -s - --force "${OUT_DIR}/cam27_photo"
    [ -f "${OUT_DIR}/libhakios.media.dylib" ] && codesign -s - --force "${OUT_DIR}/libhakios.media.dylib"
elif command -v ldid >/dev/null 2>&1; then
    ldid -S "${OUT_DIR}/cam27_photo"
    [ -f "${OUT_DIR}/libhakios.media.dylib" ] && ldid -S "${OUT_DIR}/libhakios.media.dylib"
fi

echo "[f43-03] Built artifacts in ${OUT_DIR}:"
ls -lh "${OUT_DIR}"

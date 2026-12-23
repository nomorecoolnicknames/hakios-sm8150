#!/usr/bin/env bash
# build_f46_09_i16_cam.sh: Scratch verification build for F46-09 iOS 16.5 Camera.app
# [0.5x | 1x] DualWide Zoom Pill & Physical Sensor-Switching Fix.
#
# Runs completely in an isolated temporary scratch directory (zero mutations to live trees!):
#   1. Copies live read-only i16-f12/ul/userland/src into a temporary scratch dir
#   2. Runs apply_f46_09_i16_camera_05x.py --dry-run, Pass 1 --apply, --check, and Pass 2 --apply
#      (asserting 0-byte SHA-256 diff on Pass 2 for strict 2-pass idempotency)
#   3. Compiles BOTH libhakios.app.dylib and libhakios.media.dylib for arm64 iOS 16.5
#      using xnu-clang + iPhoneOS16.5.sdk + -Wl,-adhoc_codesign (zero errors)
#   4. Verifies 16K page-aligned CS_ADHOC code signature via pack_ios_userland.macho_check()
#   5. Runs host GCC + Clang freestanding + ASan/UBSan test_f46_09.c (standalone + co-included)
#   6. Cleans up all temporary scratch files automatically via trap
#
# Run directly on `build` OR from vlad-work (auto-dispatches over SSH to `build` if xnu-clang
# is not local).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LIVE_SRC="${LIVE_SRC:-/mnt/rb3/hakios-spill/i16-f12/ul/userland/src}"
XNU_ENV="${XNU_ENV:-/mnt/rb3/hakios-spill/i16-f12/ul/xnu-env.sh}"
IOS_SDK="${IOS_SDK:-/mnt/forge/vlad/hakios/theos/sdks/iPhoneOS16.5.sdk}"
PACK_PY_DIR="${PACK_PY_DIR:-/mnt/rb3/hakios-spill}"

if [ ! -d "$LIVE_SRC" ]; then
	echo "[f46-09] Live i16 tree not local; streaming bundle to build:/tmp scratch..."
	tar -czf - -C "$SCRIPT_DIR" \
	    vayu_cam_05x_f46_logic.h \
	    apply_f46_09_i16_camera_05x.py \
	    build_f46_09_i16_cam.sh \
	    test_f46_09.c | \
	ssh -o BatchMode=yes build \
	    'set -euo pipefail; RDIR="$(mktemp -d /tmp/f46_09_remote_XXXXXX)"; trap "rm -rf \"$RDIR\"" EXIT; tar -xzf - -C "$RDIR"; bash "$RDIR/build_f46_09_i16_cam.sh"'
	exit 0
fi

SCRATCH="$(mktemp -d /tmp/f46_09_build_XXXXXX)"
trap 'rm -rf "$SCRATCH"' EXIT

echo "=== [1/6] Staging read-only copy of live i16-f12 userland/src ==="
cp -a "$LIVE_SRC" "$SCRATCH/src"
mkdir -p "$SCRATCH/obj"

echo "=== [2/6] Patcher --dry-run, Pass 1 --apply, --check, Pass 2 idempotency ==="
python3 "$SCRIPT_DIR/apply_f46_09_i16_camera_05x.py" --src-dir "$SCRATCH/src" --dry-run
python3 "$SCRIPT_DIR/apply_f46_09_i16_camera_05x.py" --src-dir "$SCRATCH/src" --apply
python3 "$SCRIPT_DIR/apply_f46_09_i16_camera_05x.py" --src-dir "$SCRATCH/src" --check

HASH1="$(sha256sum "$SCRATCH/src/vayu_cam_05x_f46_logic.h" "$SCRATCH/src/inject_app.c" "$SCRATCH/src/camera_device.c" "$SCRATCH/src/inject_media.c")"
python3 "$SCRIPT_DIR/apply_f46_09_i16_camera_05x.py" --src-dir "$SCRATCH/src" --apply
HASH2="$(sha256sum "$SCRATCH/src/vayu_cam_05x_f46_logic.h" "$SCRATCH/src/inject_app.c" "$SCRATCH/src/camera_device.c" "$SCRATCH/src/inject_media.c")"
if [ "$HASH1" != "$HASH2" ]; then
	echo "ERROR: Pass 2 modified files (not idempotent)!" >&2
	exit 1
fi
echo "Pass 2 idempotency: VERIFIED (0 byte diff across all 4 files)"

echo "=== [3/6] Compiling arm64 iOS 16.5 dylibs (xnu-clang + iPhoneOS16.5.sdk) ==="
# shellcheck source=/dev/null
source "$XNU_ENV"
export PATH="/mnt/rb3/hakios-spill/f11-xnudeps/host/bin:$PATH"
DYN="xnu-clang -arch arm64 -isysroot $IOS_SDK -O2 -Wl,-adhoc_codesign"

$DYN -dynamiclib -install_name /redwood/lib/libhakios.app.dylib -lobjc \
    -framework CoreFoundation -framework Foundation \
    -o "$SCRATCH/obj/libhakios.app.dylib" \
    "$SCRATCH/src/inject_app.c" "$SCRATCH/src/cellcap.m"

$DYN -dynamiclib -install_name /redwood/lib/libhakios.media.dylib \
    -Wno-implicit-function-declaration \
    -framework CoreFoundation -framework CoreMedia \
    -framework CoreVideo -framework IOSurface -lobjc \
    -o "$SCRATCH/obj/libhakios.media.dylib" \
    "$SCRATCH/src/inject_media.c" "$SCRATCH/src/camera_device.c" "$SCRATCH/src/camera_isp.c" \
    "$SCRATCH/src/camera_isp_gcam.c" "$SCRATCH/src/camera_hdrplus.c" \
    "$SCRATCH/src/camera_portrait.c" "$SCRATCH/src/camera_style.c"

ls -lh "$SCRATCH/obj/libhakios.app.dylib" "$SCRATCH/obj/libhakios.media.dylib"

echo "=== [4/6] Verifying Mach-O arm64 + 16K CS_ADHOC signature ==="
python3 - "$PACK_PY_DIR" "$SCRATCH/obj/libhakios.app.dylib" "$SCRATCH/obj/libhakios.media.dylib" <<'PY'
import os, sys
sys.path.insert(0, sys.argv[1])
import pack_ios_userland as piu
for path in sys.argv[2:]:
    name = os.path.basename(path)
    with open(path, "rb") as fp:
        data = fp.read()
    rows, info = piu.macho_check(data, name, require_signature=True)
    fails = [r for r in rows if r[0] == "FAIL"]
    for st, lbl, det in rows:
        print(f"  [{st}] {name}: {lbl} -- {det}")
    if fails:
        sys.exit(f"macho_check FAILED for {name}: {fails}")
PY

echo "=== [5/6] Verifying F46-09 symbols present in compiled dylibs ==="
for dylib in "$SCRATCH/obj/libhakios.app.dylib" "$SCRATCH/obj/libhakios.media.dylib"; do
	echo "--- $(basename "$dylib") ---"
	strings "$dylib" | grep -E "vayu_cam_05x_f46|shouldApplyContinuousZoomForMode|configureForContinuousZoomWithZoomFactor|DisplayVideoZoomFactorMultiplier" | head -n 20
done

echo "=== [6/6] Host C11 freestanding + GCC/Clang ASan+UBSan verification ==="
printf '#include "vayu_cam_05x_f46_logic.h"\nint vayu_fs_probe(void) { return (int)vayu_f46_launch_default().hw_sensor_id; }\n' > "$SCRATCH/fs_probe.c"
gcc   -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wshadow -Wconversion -I"$SCRATCH/src" -fsyntax-only "$SCRATCH/fs_probe.c"
clang -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wshadow -Wconversion -I"$SCRATCH/src" -fsyntax-only "$SCRATCH/fs_probe.c"
echo "Freestanding C11 (GCC + Clang): PASS"

gcc   -std=c11 -O2 -g -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -I"$SCRATCH/src" "$SCRIPT_DIR/test_f46_09.c" -o "$SCRATCH/test_gcc"
"$SCRATCH/test_gcc"
clang -std=c11 -O2 -g -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -I"$SCRATCH/src" "$SCRIPT_DIR/test_f46_09.c" -o "$SCRATCH/test_clang"
setarch "$(uname -m)" -R "$SCRATCH/test_clang"

gcc   -std=c11 -O2 -g -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -DVAYU_TEST_COINCS -I"$SCRATCH/src" "$SCRIPT_DIR/test_f46_09.c" -o "$SCRATCH/test_gcc_co"
"$SCRATCH/test_gcc_co"
clang -std=c11 -O2 -g -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -DVAYU_TEST_COINCS -I"$SCRATCH/src" "$SCRIPT_DIR/test_f46_09.c" -o "$SCRATCH/test_clang_co"
setarch "$(uname -m)" -R "$SCRATCH/test_clang_co"

echo "=== F46-09 ALL BUILD, SIGNING & TEST CHECKS PASSED ==="

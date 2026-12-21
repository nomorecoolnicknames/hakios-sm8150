#!/usr/bin/env bash
# build_f45_02_mac13_artifacts.sh -- Non-destructive build helper for Task F45-02 artifacts on `build` VM
#
# Builds into OUT_DIR (without mutating live trees unless explicitly pointed there):
#   1. T5+T6 macOS arm64 libair.a (from patched tools/mesa/air/*.c)
#   2. Patched HakiosMetal.bundle (F43-09 cache + F44-03 fb_fetch_null/spec_cache + F45-02 T5+T6 wallpaper)
#   3. libbt_mac_kc.dylib (from inject_bt_mac_kc_f45.m: non-interactive SecItem* + BlueTool XPC + /dev/cu.bluetooth)
#   4. vayu-wifi-up (from patched vayu_wifi_up_mac13.c: Dock dir + opt-in native System.keychain init)
#
# Usage:
#   UL_ROOT=/path/to/patched/f10-mac-ul \
#   F45_DIR=/path/to/f45_02_mac13_aqua_polish \
#   WIFI_UP_C=/path/to/patched/vayu_wifi_up_mac13.c \
#   WIFI_UP_INC=/path/to/f44_07_mac13_net_sweetd \
#   OUT_DIR=/tmp/f45_02_out \
#   [MACOS_CACHE_BUILD=e3c879ece65d8b89f3a3623e] \
#   bash build_f45_02_mac13_artifacts.sh
set -euo pipefail

UL_ROOT="${UL_ROOT:?set UL_ROOT to patched f10-mac-ul directory}"
F45_DIR="${F45_DIR:?set F45_DIR to f45_02_mac13_aqua_polish directory}"
OUT_DIR="${OUT_DIR:?set OUT_DIR to output directory}"
MACOS_SDK="${MACOS_SDK:-/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk}"
MESA_MACOS_BUILD="${MESA_MACOS_BUILD:-$UL_ROOT/xnu-deps/build/mesa-metal-macos/build-softpipe-freedreno}"

if [ ! -d "$MESA_MACOS_BUILD" ]; then
	MESA_MACOS_BUILD="/mnt/forge/vlad/hakios/w0/b-m/repo/xnu-deps/build/mesa-metal-macos/build-softpipe-freedreno"
fi

export PATH="/mnt/forge/vlad/hakios/env/bin:/mnt/forge/vlad/hakios/env/llvm18:$PATH"
if [ -f "$UL_ROOT/xnu-env.sh" ]; then
	# shellcheck disable=SC1090
	source "$UL_ROOT/xnu-env.sh"
fi

mkdir -p "$OUT_DIR/air_obj"

echo "=== [1/4] Building T5+T6 macOS arm64 libair.a ==="
python3 - "$UL_ROOT/tools/mesa/air" "$MESA_MACOS_BUILD" "$OUT_DIR/air_obj" "$OUT_DIR/libair.a" <<'PY'
import shlex, subprocess, sys
from pathlib import Path

air_src = Path(sys.argv[1]).resolve()
mesa_build = Path(sys.argv[2]).resolve()
obj_dir = Path(sys.argv[3]).resolve()
out_lib = Path(sys.argv[4]).resolve()

objects = []
for name in ("air_bitcode", "air_layout", "air_metallib", "air_module",
             "air_print", "air_stitch", "air_to_nir", "air_intrinsics"):
    target = f"src/compiler/air/libair.a.p/{name}.c.o"
    cmd = subprocess.check_output(
        ["ninja", "-C", str(mesa_build), "-t", "commands", target], text=True
    ).splitlines()[-1]
    argv = shlex.split(cmd)
    obj = obj_dir / f"{name}.c.o"
    argv[argv.index("-o") + 1] = str(obj)
    if "-MF" in argv:
        argv[argv.index("-MF") + 1] = str(obj) + ".d"
    argv[-1] = str(air_src / f"{name}.c")
    ins_idx = 2 if Path(argv[0]).name == "ccache" else 1
    argv.insert(ins_idx, f"-I{air_src}")
    print(f"  CC {name}.c", flush=True)
    subprocess.run(argv, cwd=mesa_build, check=True)
    objects.append(str(obj))

subprocess.run(["llvm-ar", "--format=darwin", "rcs", str(out_lib), *objects], check=True)
print(f"  AR {out_lib} ({out_lib.stat().st_size} bytes)", flush=True)
PY

echo "=== [2/4] Building HakiosMetal.bundle (T5+T6 + F43-09 + F44-03) ==="
make -C "$UL_ROOT/hakios-metal" -j8 MESA=1 \
	HAKIOS="$UL_ROOT" \
	MACOS_SDK="$MACOS_SDK" \
	MACOS_AIRLIB="$(readlink -f "$OUT_DIR/libair.a")" \
	${MACOS_CACHE_BUILD:+MACOS_CACHE_BUILD="$MACOS_CACHE_BUILD"} \
	out/macos/libhakios-metal.a

METAL_LIBS=("$UL_ROOT/hakios-metal/out/macos/libhakios-metal.a" "$(readlink -f "$OUT_DIR/libair.a")")
for a in src/freedreno/ir3/libfreedreno_ir3.a src/freedreno/isa/libir3encode.a \
    src/freedreno/isa/libir3decode.a src/compiler/isaspec/libisaspec.a src/compiler/nir/libnir.a \
    src/compiler/libcompiler.a src/freedreno/fdl/libfreedreno_layout.a \
    src/freedreno/common/libfreedreno_common.a src/util/libmesa_util.a src/util/libmesa_util_sse41.a \
    src/util/blake3/libblake3.a src/c11/impl/libmesa_util_c11.a; do
	METAL_LIBS+=("$MESA_MACOS_BUILD/$a")
done

mkdir -p "$OUT_DIR/HakiosMetal.bundle/Contents/MacOS"
xnu-clang -arch arm64 -target arm64-apple-macos13.4 -isysroot "$MACOS_SDK" -O1 \
	-bundle -fno-objc-arc -DHM_MACOS=1 -Wno-deprecated-declarations \
	-DHAKIOS_METAL_GPU -I"$UL_ROOT/hakios-metal/include" \
	-framework Foundation -framework Metal -framework IOKit -framework IOSurface -lobjc -lc++ \
	-o "$OUT_DIR/HakiosMetal.bundle/Contents/MacOS/HakiosMetal" \
	"$UL_ROOT/userland/src/HakiosMetalCA.m" "${METAL_LIBS[@]}" -lz -lm \
	-Wl,-U,_native_bridge_metal_open -Wl,-U,_native_bridge_metal_first_problem \
	-Wl,-U,_native_bridge_metal_status -Wl,-U,_native_bridge_metal_formats \
	-Wl,-U,_native_bridge_metal_variant_hook -Wl,-adhoc_codesign
cp "$UL_ROOT/userland/src/HakiosMetal-macos.plist" "$OUT_DIR/HakiosMetal.bundle/Contents/Info.plist"
echo "  LINKED $OUT_DIR/HakiosMetal.bundle/Contents/MacOS/HakiosMetal"

echo "=== [3/4] Building libbt_mac_kc.dylib (F45-02 non-interactive + BlueTool XPC) ==="
xnu-clang -arch arm64 -target arm64-apple-macos13.4 -isysroot "$MACOS_SDK" -O2 \
	-Wall -Wextra -Werror -Wno-deprecated-declarations -dynamiclib -fno-common -fno-objc-arc \
	-framework Security -framework CoreFoundation \
	-Wl,-install_name,/redwood/lib/libbt_mac_kc.dylib -Wl,-adhoc_codesign \
	-o "$OUT_DIR/libbt_mac_kc.dylib" "$F45_DIR/inject_bt_mac_kc_f45.m"
echo "  LINKED $OUT_DIR/libbt_mac_kc.dylib"

if [ -n "${WIFI_UP_C:-}" ] && [ -f "$WIFI_UP_C" ]; then
	echo "=== [4/4] Building vayu-wifi-up (F45-02 Dock dir + native System.keychain init) ==="
	WIFI_INC_FLAG=""
	if [ -n "${WIFI_UP_INC:-}" ]; then
		WIFI_INC_FLAG="-I$WIFI_UP_INC"
	fi
	xnu-clang -arch arm64 -target arm64-apple-macos13.4 -isysroot "$MACOS_SDK" -O2 \
		-std=c11 -Wall -Wextra -Werror $WIFI_INC_FLAG -Wl,-adhoc_codesign \
		-o "$OUT_DIR/vayu-wifi-up" "$WIFI_UP_C"
	echo "  LINKED $OUT_DIR/vayu-wifi-up"
else
	echo "=== [4/4] Skipping vayu-wifi-up (WIFI_UP_C not provided) ==="
fi

echo "=== F45-02 build complete ==="
ls -lh "$OUT_DIR/libair.a" "$OUT_DIR/HakiosMetal.bundle/Contents/MacOS/HakiosMetal" "$OUT_DIR/libbt_mac_kc.dylib"

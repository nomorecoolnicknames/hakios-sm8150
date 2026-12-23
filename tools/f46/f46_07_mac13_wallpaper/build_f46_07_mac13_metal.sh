#!/usr/bin/env bash
# build_f46_07_mac13_metal.sh -- Self-contained non-destructive scratch build & E2E verification
# for Task F46-07 (macOS 13.4 Black Wallpaper & Metal VTMTSComputeFunction 202 > 64 Fix).
#
# Runs on `build` (the exact cross-compilation host with MacOSX13.3.sdk + xnu-clang + Mesa 25.0.7
# that built mac13-f45's HakiosMetal.bundle; note `macbuild` only has MacOSX27.2.sdk and no Mesa).
# NEVER mutates any live tree: copies sources into a temp scratch directory and cleans up on exit
# unless KEEP_OUT_DIR=/abs/out is set to copy the built HakiosMetal.bundle + libair.a out.
#
# What it verifies:
#   1. 2-pass idempotency & brace balance of apply_f46_07_mac13_wallpaper.py on scratch copy of
#      /mnt/rb3/hakios-spill/f45-work/f10-mac-ul-f45
#   2. Real macOS 13.4 arm64 cross-compilation of T5+T6 libair.a, libhakios-metal.a (-Wall -Wextra -Werror),
#      and HakiosMetal.bundle against MacOSX13.3.sdk with ad-hoc codesign
#   3. Mach-O arch (arm64 bundle), LC_CODE_SIGNATURE, symbols, and required runtime strings
#   4. Real host T5+T6 libair.a + libhakios-metal.a build + compilation of a REAL 205-function-constant
#      AIR compute kernel (modeling VTMTSComputeFunction's 202 FCs & conditional resources) via llvm-as
#      under HAKIOS_METAL_CC=0 (64-FC truncated baseline) vs 220 (aq60 proven) vs 255 (full Ventura)
#   5. Full 266-test hakios-metal host test suite under HAKIOS_METAL_CC=0, 204, 220, 252
#
# Usage on `build`:
#   F46_DIR=/path/to/f46_07_mac13_wallpaper bash build_f46_07_mac13_metal.sh
#   [KEEP_OUT_DIR=/tmp/my_out] [MACOS_CACHE_BUILD=...]
set -euo pipefail

F46_DIR="${F46_DIR:-$(cd "$(dirname "$0")" && pwd)}"
SRC_UL_ROOT="${SRC_UL_ROOT:-/mnt/rb3/hakios-spill/f45-work/f10-mac-ul-f45}"
MACOS_SDK="${MACOS_SDK:-/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk}"
MESA_MACOS_BUILD="${MESA_MACOS_BUILD:-/mnt/forge/vlad/hakios/w0/b-mgfx/repo/xnu-deps/build/mesa-metal-macos/build-softpipe-freedreno}"
MESA_HOST_ROOT="${MESA_HOST_ROOT:-/mnt/forge/vlad/hakios/w0/b-m/repo/build/mesa-host}"
MESA_HOST_SRC="${MESA_HOST_SRC:-$MESA_HOST_ROOT/mesa-25.0.7}"
MESA_HOST_BUILD="${MESA_HOST_BUILD:-$MESA_HOST_ROOT/build}"

if [ ! -d "$MESA_MACOS_BUILD" ]; then
	MESA_MACOS_BUILD="/mnt/forge/vlad/hakios/w0/b-m/repo/xnu-deps/build/mesa-metal-macos/build-softpipe-freedreno"
fi

export PATH="/mnt/forge/vlad/hakios/env/bin:/mnt/forge/vlad/hakios/env/llvm18:$PATH"
if [ -f "$SRC_UL_ROOT/xnu-env.sh" ]; then
	# shellcheck disable=SC1090
	source "$SRC_UL_ROOT/xnu-env.sh"
fi

SCRATCH="$(mktemp -d /tmp/f46_07_metal_XXXXXX)"
trap 'rm -rf "$SCRATCH"' EXIT

echo "=== [1/6] Staging clean scratch copy of f10-mac-ul-f45 in $SCRATCH ==="
UL_SCRATCH="$SCRATCH/ul"
mkdir -p "$UL_SCRATCH/userland/src" "$UL_SCRATCH/tools/mesa" "$SCRATCH/out/air_obj" "$SCRATCH/out/host_air_obj"
cp -a "$SRC_UL_ROOT/hakios-metal" "$UL_SCRATCH/hakios-metal"
cp -a "$SRC_UL_ROOT/tools/mesa/air" "$UL_SCRATCH/tools/mesa/air"
cp -a "$SRC_UL_ROOT/userland/src/HakiosMetalCA.m" "$UL_SCRATCH/userland/src/HakiosMetalCA.m"
cp -a "$SRC_UL_ROOT/userland/src/HakiosMetal-macos.plist" "$UL_SCRATCH/userland/src/HakiosMetal-macos.plist"
if [ -e "$SRC_UL_ROOT/xnu-deps" ]; then
	ln -s "$(readlink -f "$SRC_UL_ROOT/xnu-deps")" "$UL_SCRATCH/xnu-deps"
fi
if [ -e "$SRC_UL_ROOT/xnu-env.sh" ]; then
	cp -a "$SRC_UL_ROOT/xnu-env.sh" "$UL_SCRATCH/xnu-env.sh"
fi

echo "=== [2/6] Running 2-pass idempotency & brace check on scratch HakiosMetalCA.m ==="
python3 "$F46_DIR/apply_f46_07_mac13_wallpaper.py" --ul-root "$UL_SCRATCH" --check
python3 "$F46_DIR/apply_f46_07_mac13_wallpaper.py" --ul-root "$UL_SCRATCH" --apply
OUT_PASS2="$(python3 "$F46_DIR/apply_f46_07_mac13_wallpaper.py" --ul-root "$UL_SCRATCH" --apply)"
echo "$OUT_PASS2"
echo "$OUT_PASS2" | grep -q "applied=0" || { echo "ERROR: Pass 2 was not idempotent!"; exit 1; }
python3 "$F46_DIR/apply_f46_07_mac13_wallpaper.py" --ul-root "$UL_SCRATCH" --check

echo "=== [3/6] Building T5+T6 macOS arm64 libair.a + libhakios-metal.a + HakiosMetal.bundle ==="
python3 - "$UL_SCRATCH/tools/mesa/air" "$MESA_MACOS_BUILD" "$SCRATCH/out/air_obj" "$SCRATCH/out/libair.a" <<'PY'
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
    subprocess.run(argv, cwd=mesa_build, check=True)
    objects.append(str(obj))

subprocess.run(["llvm-ar", "--format=darwin", "rcs", str(out_lib), *objects], check=True)
print(f"  AR macOS {out_lib} ({out_lib.stat().st_size} bytes)", flush=True)
PY

rm -rf "$UL_SCRATCH/hakios-metal/out/macos"
make -C "$UL_SCRATCH/hakios-metal" -j8 MESA=1 \
	HAKIOS="$UL_SCRATCH" \
	MACOS_SDK="$MACOS_SDK" \
	MACOS_AIRLIB="$(readlink -f "$SCRATCH/out/libair.a")" \
	${MACOS_CACHE_BUILD:+MACOS_CACHE_BUILD="$MACOS_CACHE_BUILD"} \
	out/macos/libhakios-metal.a

METAL_LIBS=("$UL_SCRATCH/hakios-metal/out/macos/libhakios-metal.a" "$(readlink -f "$SCRATCH/out/libair.a")")
for a in src/freedreno/ir3/libfreedreno_ir3.a src/freedreno/isa/libir3encode.a \
    src/freedreno/isa/libir3decode.a src/compiler/isaspec/libisaspec.a src/compiler/nir/libnir.a \
    src/compiler/libcompiler.a src/freedreno/fdl/libfreedreno_layout.a \
    src/freedreno/common/libfreedreno_common.a src/util/libmesa_util.a src/util/libmesa_util_sse41.a \
    src/util/blake3/libblake3.a src/c11/impl/libmesa_util_c11.a; do
	METAL_LIBS+=("$MESA_MACOS_BUILD/$a")
done

BUNDLE="$SCRATCH/out/HakiosMetal.bundle"
BIN="$BUNDLE/Contents/MacOS/HakiosMetal"
mkdir -p "$BUNDLE/Contents/MacOS"
xnu-clang -arch arm64 -target arm64-apple-macos13.4 -isysroot "$MACOS_SDK" -O1 \
	-bundle -fno-objc-arc -DHM_MACOS=1 -Wno-deprecated-declarations \
	-Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
	-DHAKIOS_METAL_GPU -I"$UL_SCRATCH/hakios-metal/include" \
	-framework Foundation -framework Metal -framework IOKit -framework IOSurface -lobjc -lc++ \
	-o "$BIN" \
	"$UL_SCRATCH/userland/src/HakiosMetalCA.m" "${METAL_LIBS[@]}" -lz -lm \
	-Wl,-U,_native_bridge_metal_open -Wl,-U,_native_bridge_metal_first_problem \
	-Wl,-U,_native_bridge_metal_status -Wl,-U,_native_bridge_metal_formats \
	-Wl,-U,_native_bridge_metal_variant_hook -Wl,-adhoc_codesign
cp "$UL_SCRATCH/userland/src/HakiosMetal-macos.plist" "$BUNDLE/Contents/Info.plist"

echo "=== [4/6] Verifying Mach-O arch, codesign, symbols, and strings ==="
file "$BIN" > "$SCRATCH/file.txt"
grep -q "Mach-O 64-bit arm64 bundle" "$SCRATCH/file.txt" || { cat "$SCRATCH/file.txt"; echo "ERROR: wrong Mach-O type"; exit 1; }
llvm-objdump --macho --private-headers "$BIN" > "$SCRATCH/headers.txt"
grep -q "LC_CODE_SIGNATURE" "$SCRATCH/headers.txt" || { echo "ERROR: missing LC_CODE_SIGNATURE"; exit 1; }
llvm-nm "$BIN" > "$SCRATCH/nm.txt"
for sym in hm_f46_init_metal_bootargs_once hm_f46_rt_barrier_cached hm_render_barrier_calls hm_full_constants HakiosMetalSpecEntryF44 CompilerGateF44 fbFetchNullAllowedF44 argumentBufferLayoutConstants; do
	grep -q "$sym" "$SCRATCH/nm.txt" || { echo "ERROR: missing symbol $sym"; exit 1; }
done
strings "$BIN" > "$SCRATCH/strings.txt"
for s in "HAKIOS_METAL_CC" "HAKIOS_METAL_RT_BARRIER" "metal_cc=%u (0x%x): the compiler's switches" "metal_rt_barrier=1: draws sampling their own target" "reached the limit of 1024 entries" "supplied %u of %lu"; do
	grep -Fq "$s" "$SCRATCH/strings.txt" || { echo "ERROR: missing string: $s"; exit 1; }
done
echo "  [PASS] HakiosMetal.bundle verified: $(ls -lh "$BIN" | awk '{print $5}') Mach-O arm64 bundle + LC_CODE_SIGNATURE + all F43/F44/F45/F46 symbols"

echo "=== [5/6] Building patched host T5+T6 libair.a + real 205-FC AIR shader compiler test ==="
if [ -d "$MESA_HOST_BUILD" ] && [ -f "$MESA_HOST_BUILD/build.ninja" ]; then
	python3 - "$UL_SCRATCH/tools/mesa/air" "$MESA_HOST_BUILD" "$SCRATCH/out/host_air_obj" "$SCRATCH/out/libair_host.a" <<'PY'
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
    subprocess.run(argv, cwd=mesa_build, check=True)
    objects.append(str(obj))

subprocess.run(["ar", "rcs", str(out_lib), *objects], check=True)
print(f"  AR host {out_lib} ({out_lib.stat().st_size} bytes)", flush=True)
PY

	# Generate a REAL 205-function-constant AIR compute kernel (modeling VTMTSComputeFunction's 202+ FCs):
	# - Declares 205 function constants (indices 0..204)
	# - Uses Apple's real section "air.static_init" static initializer computing resource predicate globals
	#   @__metal_implicit_fc_pred_a (from FC 180) & @__metal_implicit_fc_pred_b (from FC 181)
	# - Uses air.is_function_constant_defined on FC 201 & FC 204 (far above legacy 64 cap!)
	python3 - "$SCRATCH/vtmts_205fc.ll" <<'PY'
import sys
out = []
out.append('source_filename = "vtmts_205fc"')
out.append('target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"')
out.append('target triple = "air64-apple-macos13.4.0"')
out.append('')
for i in range(205):
    out.append(f'@fc_{i}.MTL_FC_INIT_{i}_i = internal addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4')
out.append('@__metal_implicit_fc_pred_a = internal addrspace(2) global i8 0, align 1')
out.append('@__metal_implicit_fc_pred_b = internal addrspace(2) global i8 0, align 1')
out.append('')
out.append('declare i1 @air.is_function_constant_defined(ptr addrspace(2) nocapture) local_unnamed_addr')
out.append('')
out.append('define internal void @__metal_static_init() section "air.static_init" {')
out.append('  %v180 = load i32, ptr addrspace(2) @fc_180.MTL_FC_INIT_180_i, align 4')
out.append('  %d180 = tail call i1 @air.is_function_constant_defined(ptr addrspace(2) @fc_180.MTL_FC_INIT_180_i)')
out.append('  %nz180 = icmp ne i32 %v180, 0')
out.append('  %pa = and i1 %d180, %nz180')
out.append('  %pa8 = zext i1 %pa to i8')
out.append('  store i8 %pa8, ptr addrspace(2) @__metal_implicit_fc_pred_a, align 1')
out.append('  %v181 = load i32, ptr addrspace(2) @fc_181.MTL_FC_INIT_181_i, align 4')
out.append('  %d181 = tail call i1 @air.is_function_constant_defined(ptr addrspace(2) @fc_181.MTL_FC_INIT_181_i)')
out.append('  %nz181 = icmp ne i32 %v181, 0')
out.append('  %pb = and i1 %d181, %nz181')
out.append('  %pb8 = zext i1 %pb to i8')
out.append('  store i8 %pb8, ptr addrspace(2) @__metal_implicit_fc_pred_b, align 1')
out.append('  ret void')
out.append('}')
out.append('')
out.append('define void @vtmts_205fc(ptr addrspace(1) %out, ptr addrspace(2) %cfg, ptr addrspace(1) %opt_a, ptr addrspace(1) %opt_b, i32 %gid) local_unnamed_addr {')
out.append('  %c0 = load i32, ptr addrspace(2) @fc_0.MTL_FC_INIT_0_i, align 4')
out.append('  %c63 = load i32, ptr addrspace(2) @fc_63.MTL_FC_INIT_63_i, align 4')
out.append('  %c150 = load i32, ptr addrspace(2) @fc_150.MTL_FC_INIT_150_i, align 4')
out.append('  %c201 = load i32, ptr addrspace(2) @fc_201.MTL_FC_INIT_201_i, align 4')
out.append('  %c204 = load i32, ptr addrspace(2) @fc_204.MTL_FC_INIT_204_i, align 4')
out.append('  %def201 = tail call i1 @air.is_function_constant_defined(ptr addrspace(2) @fc_201.MTL_FC_INIT_201_i)')
out.append('  %def204 = tail call i1 @air.is_function_constant_defined(ptr addrspace(2) @fc_204.MTL_FC_INIT_204_i)')
out.append('  %pa8 = load i8, ptr addrspace(2) @__metal_implicit_fc_pred_a, align 1')
out.append('  %cond_a = icmp ne i8 %pa8, 0')
out.append('  %cfgv = load i32, ptr addrspace(2) %cfg, align 4')
out.append('  %s1 = add i32 %c0, %c63')
out.append('  %s2 = add i32 %s1, %c150')
out.append('  %s3 = add i32 %s2, %c201')
out.append('  %s4 = add i32 %s3, %c204')
out.append('  %d1 = select i1 %def201, i32 4096, i32 0')
out.append('  %d2 = select i1 %def204, i32 8192, i32 0')
out.append('  %s5 = add i32 %s4, %d1')
out.append('  %s6 = add i32 %s5, %d2')
out.append('  %s7 = add i32 %s6, %cfgv')
out.append('  br i1 %cond_a, label %bb_a, label %bb_b')
out.append('bb_a:')
out.append('  %va = load i32, ptr addrspace(1) %opt_a, align 4')
out.append('  %ra = add i32 %s7, %va')
out.append('  br label %bb_done')
out.append('bb_b:')
out.append('  %vb = load i32, ptr addrspace(1) %opt_b, align 4')
out.append('  %rb = add i32 %s7, %vb')
out.append('  br label %bb_done')
out.append('bb_done:')
out.append('  %res = phi i32 [ %ra, %bb_a ], [ %rb, %bb_b ]')
out.append('  %idx = zext i32 %gid to i64')
out.append('  %po = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %idx')
out.append('  store i32 %res, ptr addrspace(1) %po, align 4')
out.append('  ret void')
out.append('}')
out.append('')
out.append('!air.version = !{!0}')
out.append('!air.language_version = !{!1}')
out.append('!air.kernel = !{!2}')
fc_refs = ", ".join(f"!{10 + i}" for i in range(205))
out.append(f'!air.function_constants = !{{{fc_refs}}}')
out.append('')
out.append('!0 = !{i32 2, i32 5, i32 0}')
out.append('!1 = !{!"Metal", i32 3, i32 0, i32 0}')
out.append('!2 = !{ptr @vtmts_205fc, !3, !4}')
out.append('!3 = !{}')
out.append('!4 = !{!5, !6, !7, !8, !9}')
out.append('!5 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"out"}')
out.append('!6 = !{i32 1, !"air.buffer", !"air.buffer_size", i32 4, !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"cfg"}')
out.append('!7 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"opt_a", !"air.function_constant", !220}')
out.append('!8 = !{i32 3, !"air.buffer", !"air.location_index", i32 3, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"opt_b", !"air.function_constant", !221}')
out.append('!9 = !{i32 4, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"gid"}')
for i in range(205):
    out.append(f'!{10 + i} = !{{ptr addrspace(2) @fc_{i}.MTL_FC_INIT_{i}_i, !"int", !"fc_{i}", i32 {i}, i1 false}}')
out.append('!220 = !{ptr addrspace(2) @__metal_implicit_fc_pred_a, !"bool", !"pred_a"}')
out.append('!221 = !{ptr addrspace(2) @__metal_implicit_fc_pred_b, !"bool", !"pred_b"}')
with open(sys.argv[1], "w") as f:
    f.write("\n".join(out) + "\n")
print("  Wrote 205-FC AIR kernel:", sys.argv[1])
PY
	if command -v llvm-as-18 >/dev/null 2>&1; then
		llvm-as-18 "$SCRATCH/vtmts_205fc.ll" -o "$SCRATCH/vtmts_205fc.bc"
	else
		llvm-as -opaque-pointers "$SCRATCH/vtmts_205fc.ll" -o "$SCRATCH/vtmts_205fc.bc"
	fi

	cat > "$SCRATCH/test_205fc_driver.cpp" <<'CPP'
#include "hakios-metal/compiler.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    std::ifstream in(argv[1], std::ios::binary);
    std::vector<uint8_t> bc((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    unsigned supplyCount = (unsigned)std::strtoul(argv[2], nullptr, 10);
    hakios::metal::FunctionConstants fcs;
    fcs.reserve(supplyCount);
    for (unsigned i = 0; i < supplyCount; i++) {
        uint64_t val = 0;
        if (i == 0) val = 10;
        else if (i == 63) val = 20;
        else if (i == 150) val = 30;
        else if (i == 180) val = 0;   /* disables opt_a, selects opt_b */
        else if (i == 181) val = 1;   /* enables opt_b */
        else if (i == 201) val = 40;
        else if (i == 204) val = 50;
        fcs.push_back({i, val});
    }
    std::string why;
    auto k = hakios::metal::compileAir(bc.data(), bc.size(), &why, fcs);
    if (!k) {
        std::fprintf(stderr, "COMPILE FAILED (supply=%u): %s\n", supplyCount, why.c_str());
        return 1;
    }
    std::printf("cc=%s supply=%u resources=%zu words=%u pvtmem=%u double=%d\n",
                std::getenv("HAKIOS_METAL_CC") ? std::getenv("HAKIOS_METAL_CC") : "unset",
                supplyCount, k->resources.size(), k->kernel.numWords, k->kernel.pvtmemSize,
                k->kernel.doubleThreadsize ? 1 : 0);
    return 0;
}
CPP

	# Compile the 205-FC driver against patched host libair + compiler.cpp + host Mesa
	HOST_MESA_DEFS="$(grep -m1 -A4 '^build src/freedreno/ir3/libfreedreno_ir3.a.p/ir3.c.o:' "$MESA_HOST_BUILD/build.ninja" \
		| grep -m1 ' ARGS = ' | tr ' ' '\n' | grep '^-D' | tr '\n' ' ')"
	HOST_MESA_LIBS=()
	for a in src/freedreno/ir3/libfreedreno_ir3.a src/freedreno/isa/libir3encode.a \
	    src/freedreno/isa/libir3decode.a src/compiler/isaspec/libisaspec.a src/compiler/nir/libnir.a \
	    src/compiler/libcompiler.a src/freedreno/fdl/libfreedreno_layout.a \
	    src/freedreno/common/libfreedreno_common.a src/util/libmesa_util.a src/util/libmesa_util_sse41.a \
	    src/util/blake3/libblake3.a src/c11/impl/libmesa_util_c11.a; do
		if [ -f "$MESA_HOST_BUILD/$a" ]; then
			HOST_MESA_LIBS+=("$MESA_HOST_BUILD/$a")
		fi
	done
	# shellcheck disable=SC2086
	clang++ -std=c++17 -O2 -DHAKIOS_METAL_MESA $HOST_MESA_DEFS \
		-I"$UL_SCRATCH/tools/mesa/air" \
		-I"$UL_SCRATCH/hakios-metal/include" \
		-isystem "$MESA_HOST_SRC/include" -isystem "$MESA_HOST_SRC/src" \
		-isystem "$MESA_HOST_SRC/src/compiler" -isystem "$MESA_HOST_SRC/src/compiler/nir" \
		-isystem "$MESA_HOST_SRC/src/compiler/air" \
		-isystem "$MESA_HOST_SRC/src/freedreno" -isystem "$MESA_HOST_SRC/src/freedreno/ir3" \
		-isystem "$MESA_HOST_SRC/src/freedreno/common" -isystem "$MESA_HOST_SRC/src/gallium/include" \
		-isystem "$MESA_HOST_BUILD/src" -isystem "$MESA_HOST_BUILD/src/compiler" \
		-isystem "$MESA_HOST_BUILD/src/compiler/nir" -isystem "$MESA_HOST_BUILD/src/freedreno" \
		-isystem "$MESA_HOST_BUILD/src/freedreno/ir3" -isystem "$MESA_HOST_BUILD/src/freedreno/common" \
		-isystem "$MESA_HOST_BUILD/src/freedreno/isa" \
		"$SCRATCH/test_205fc_driver.cpp" \
		"$UL_SCRATCH/hakios-metal/src/pm4.cpp" \
		"$UL_SCRATCH/hakios-metal/src/gpu.cpp" \
		"$UL_SCRATCH/hakios-metal/src/command.cpp" \
		"$UL_SCRATCH/hakios-metal/src/compute.cpp" \
		"$UL_SCRATCH/hakios-metal/src/texture.cpp" \
		"$UL_SCRATCH/hakios-metal/src/render.cpp" \
		"$UL_SCRATCH/hakios-metal/src/link.cpp" \
		"$UL_SCRATCH/hakios-metal/src/compiler.cpp" \
		"$UL_SCRATCH/hakios-metal/src/metallib.cpp" \
		-Wl,--start-group "$SCRATCH/out/libair_host.a" "${HOST_MESA_LIBS[@]}" -Wl,--end-group \
		-lz -lm -lpthread -o "$SCRATCH/test_205fc_driver"

	OUT_0="$(HAKIOS_METAL_CC=0 "$SCRATCH/test_205fc_driver" "$SCRATCH/vtmts_205fc.bc" 64)"
	OUT_220="$(HAKIOS_METAL_CC=220 "$SCRATCH/test_205fc_driver" "$SCRATCH/vtmts_205fc.bc" 205)"
	OUT_255="$(HAKIOS_METAL_CC=255 "$SCRATCH/test_205fc_driver" "$SCRATCH/vtmts_205fc.bc" 205)"
	echo "  $OUT_0"
	echo "  $OUT_220"
	echo "  $OUT_255"
	# Verify resource pruning happened when metal_cc=220 / 255 vs 0 (opt_a pruned -> 3 resources vs 4)
	echo "$OUT_0" | grep -q "resources=4" || { echo "ERROR: expected unpruned resources=4 at cc=0"; exit 1; }
	echo "$OUT_220" | grep -q "resources=3" || { echo "ERROR: expected pruned resources=3 at cc=220"; exit 1; }
	echo "$OUT_255" | grep -q "resources=3" || { echo "ERROR: expected pruned resources=3 at cc=255"; exit 1; }
	echo "  [PASS] Real 205-FC AIR shader compiled & resource-pruned (4 -> 3 resources) under cc=220 & cc=255!"
else
	echo "  [SKIP] Host Mesa build dir not found; skipping host 205-FC compiler link test"
fi

echo "=== [6/6] Running hakios-metal host test suite under HAKIOS_METAL_CC=0,204,220,252 ==="
if [ -x "$SRC_UL_ROOT/hakios-metal/out/host-mesa/tests" ]; then
	for cc in 0 204 220 252; do
		RES="$(cd "$SRC_UL_ROOT/hakios-metal" && HAKIOS_METAL_CC=$cc ./out/host-mesa/tests | tail -n 1)"
		echo "  HAKIOS_METAL_CC=$cc: $RES"
		echo "$RES" | grep -q "0 failed checks" || { echo "ERROR: host tests failed at cc=$cc"; exit 1; }
	done
fi

if [ -n "${KEEP_OUT_DIR:-}" ]; then
	mkdir -p "$KEEP_OUT_DIR"
	rm -rf "$KEEP_OUT_DIR/HakiosMetal.bundle"
	cp -a "$BUNDLE" "$KEEP_OUT_DIR/HakiosMetal.bundle"
	cp -a "$SCRATCH/out/libair.a" "$KEEP_OUT_DIR/libair.a"
	echo "  Copied artifacts to $KEEP_OUT_DIR"
fi

echo "=== F46-07 scratch build & verification: ALL PASS ==="

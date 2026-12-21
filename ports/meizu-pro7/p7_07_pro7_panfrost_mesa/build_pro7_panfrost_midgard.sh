#!/usr/bin/env bash
# build_pro7_panfrost_midgard.sh — Repeatable, zero-mutation Mesa 25.0.7
# Panfrost Midgard v5 (Mali-T880 MP2, GPU_PROD_ID=0x0880, PAN_ARCH=5) +
# redwood_drm + air_metal + air_run Darwin arm64-apple-ios16.5 (ARMv8.0-A)
# cross-build & binary instruction audit on the `build` VM.
#
# STRICT GUARANTEES:
# - NEVER mutates live Mesa trees, i16-f12, or any repo on `build` or locally.
# - Runs ALL extraction, patching, compilation, and auditing inside an ephemeral
#   `mktemp -d /mnt/rb3/hakios-spill/p7_07.XXXXXX` cleaned up by `trap EXIT`.
# - Fails immediately if ANY compiled Midgard/Panfrost/AIR object or final
#   binary contains ANY trapping ARMv8.1+ (LSE/PAN/PAC/DotProd/FP16/RCPC/SB)
#   instruction for Cortex-A53 (ARMv8.0-A).
#
# Usage:
#   ./build_pro7_panfrost_midgard.sh [--arches 5|5,7]

set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
HK="${HK:-$HOME/.claude/skills/hakios/hk}"
UPSTREAM_REPO="${UPSTREAM_REPO:-/home/vlad/brawl2/wt-upstream-main}"
UPSTREAM_REF="${UPSTREAM_REF:-remotes/upstream/mtk}"
MZ09_PATCHER="${MZ09_PATCHER:-/home/vlad/brawl2/meizu-ios-work/mz09_mali_t880_panfrost/apply_mz09_panfrost_midgard.py}"
ARMV80_AUDITOR="${ARMV80_AUDITOR:-/home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/build_meizu_ios16_rootfs.py}"
PRO7_PATCH="$SCRIPT_DIR/pro7_panfrost_midgard_v5.patch"

PANFROST_ARCHES="5"

while [ $# -gt 0 ]; do
  case "$1" in
    --arches)
      PANFROST_ARCHES="$2"; shift 2 ;;
    -h|--help)
      sed -n '2,20p' "$0"; exit 0 ;;
    *)
      echo "ERROR: unknown argument: $1" >&2; exit 2 ;;
  esac
done

case "$PANFROST_ARCHES" in
  5|5,7) ;;
  *) echo "ERROR: --arches must be '5' or '5,7' (got '$PANFROST_ARCHES')" >&2; exit 2 ;;
esac

for f in "$HK" "$MZ09_PATCHER" "$ARMV80_AUDITOR" "$PRO7_PATCH"; do
  [ -r "$f" ] || { echo "ERROR: required file missing: $f" >&2; exit 1; }
done

echo "[p7_07] Packing upstream tools/mesa ($UPSTREAM_REF) + MZ09/PRO7 patches + ARMv8.0-A auditor..."
(
  STG=$(mktemp -d)
  trap 'rm -rf "$STG"' EXIT
  git -C "$UPSTREAM_REPO" archive "$UPSTREAM_REF" tools/mesa | tar -x -C "$STG"
  cp "$MZ09_PATCHER" "$STG/apply_mz09_panfrost_midgard.py"
  cp "$ARMV80_AUDITOR" "$STG/build_meizu_ios16_rootfs.py"
  cp "$PRO7_PATCH" "$STG/pro7_panfrost_midgard_v5.patch"

  cat > "$STG/run_remote.sh" <<'REMOTE_EOF'
#!/usr/bin/env bash
set -euo pipefail

TD=$1
PANFROST_ARCHES=$2

MESA_TAR=/mnt/rb3/hakios-spill/f11-xnudeps/build/mesa/mesa-25.0.7.tar.xz
MESA_SHA256=592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6
SDK=/mnt/forge/vlad/hakios/theos/sdks/iPhoneOS16.5.sdk
CC=/mnt/rb3/hakios-spill/f11-xnudeps/host/bin/xnu-clang
CXX=/mnt/rb3/hakios-spill/f11-xnudeps/host/bin/xnu-clang++
export PATH="/mnt/rb3/hakios-spill/f11-xnudeps/build/mesa/venv/bin:/mnt/rb3/hakios-spill/f11-xnudeps/host/bin:/mnt/forge/vlad/hakios/env/llvm18:/mnt/forge/vlad/hakios/env/bin:$PATH"

echo "=== [1/7] Ephemeral build dir: $TD (PANFROST_ARCHES=$PANFROST_ARCHES) ==="
printf '%s  %s\n' "$MESA_SHA256" "$MESA_TAR" | sha256sum -c --quiet
echo "  Verified pristine mesa-25.0.7.tar.xz SHA-256."

echo "=== [2/7] Adapt upstream patches via MZ09 (--arches $PANFROST_ARCHES) ==="
python3 "$TD/apply_mz09_panfrost_midgard.py" \
  --mesa-patches-dir "$TD/tools/mesa" \
  --arches "$PANFROST_ARCHES" \
  --apply

echo "=== [3/7] Extract Mesa 25.0.7 & apply upstream + PRO 7 Midgard v5 patches ==="
tar -xJf "$MESA_TAR" -C "$TD"
for p in "$TD"/tools/mesa/*.patch; do
  echo "  applying $(basename "$p")"
  patch --no-backup-if-mismatch -d "$TD/mesa-25.0.7" -p1 < "$p"
done
echo "  applying pro7_panfrost_midgard_v5.patch"
patch --no-backup-if-mismatch -d "$TD/mesa-25.0.7" -p1 < "$TD/pro7_panfrost_midgard_v5.patch"
cp -r "$TD/tools/mesa/redwood-drm" "$TD/mesa-25.0.7/src/redwood-drm"
cp -r "$TD/tools/mesa/air" "$TD/mesa-25.0.7/src/compiler/air"

echo "=== [4/7] Configure Meson (Darwin arm64-apple-ios16.5, strict ARMv8.0-A) ==="
cat > "$TD/cross.ini" <<INI
[binaries]
c = ['$CC', '-arch', 'arm64', '-march=armv8-a', '-mno-outline-atomics', '-isysroot', '$SDK']
cpp = ['$CXX', '-arch', 'arm64', '-march=armv8-a', '-mno-outline-atomics', '-isysroot', '$SDK', '-fuse-cxa-atexit']
objc = ['$CC', '-arch', 'arm64', '-march=armv8-a', '-mno-outline-atomics', '-isysroot', '$SDK']
ar = 'llvm-ar'
ranlib = 'llvm-ranlib'
strip = 'llvm-strip'
pkg-config = 'false'

[host_machine]
system = 'darwin'
subsystem = 'ios'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'

[properties]
needs_exe_wrapper = true
INI

meson setup "$TD/build" "$TD/mesa-25.0.7" \
  --cross-file "$TD/cross.ini" --wrap-mode=nofallback \
  --prefix=/redwood --libdir=lib --buildtype=release -Doptimization=s -Db_ndebug=true \
  -Dplatforms= -Dgallium-drivers=softpipe,panfrost -Dfreedreno-kmds=msm -Dvulkan-drivers= \
  -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dosmesa=true -Dllvm=disabled \
  -Dshared-glapi=enabled -Dgles1=disabled -Dgles2=enabled -Dopengl=true \
  -Dzstd=disabled -Dxmlconfig=disabled -Dexpat=disabled -Dshader-cache=disabled \
  -Dvalgrind=disabled -Dlibunwind=disabled -Dglvnd=disabled -Dvideo-codecs= -Dtools= \
  -Dgallium-vdpau=disabled -Dgallium-va=disabled -Dgallium-xa=disabled \
  -Dlmsensors=disabled -Dbuild-tests=false 2>&1 | tail -n 35

echo "=== [5/7] Ninja cross-build (libOSMesa.8.dylib + air_run) ==="
ninja -C "$TD/build" -j"$(nproc)" 2>&1 | tail -n 45
ninja -C "$TD/build" -j"$(nproc)" src/gallium/drivers/panfrost/air_run 2>&1 | tail -n 20

echo "=== [6/7] Artifact sizes & symbol verification ==="
mkdir -p "$TD/out"
llvm-strip -x -o "$TD/out/libOSMesa.8.dylib" "$TD/build/src/gallium/targets/osmesa/libOSMesa.8.dylib"
install_name_tool -id /redwood/lib/libOSMesa.8.dylib "$TD/out/libOSMesa.8.dylib"
llvm-strip -x -o "$TD/out/air_run" "$TD/build/src/gallium/drivers/panfrost/air_run"
nm -gU "$TD/out/libOSMesa.8.dylib" | awk '$3 ~ /^_gl/ { print substr($3, 2) }' > "$TD/out/exported-gl.txt"

for f in \
  "$TD/build/src/panfrost/midgard/libpanfrost_midgard.a" \
  "$TD/build/src/panfrost/lib/libpan-arch-v5.a" \
  "$TD/build/src/panfrost/lib/libpanfrost_lib.a" \
  "$TD/build/src/panfrost/lib/kmod/libpankmod_lib.a" \
  "$TD/build/src/gallium/drivers/panfrost/libpanfrost-v5.a" \
  "$TD/build/src/gallium/drivers/panfrost/libpanfrost.a" \
  "$TD/build/src/compiler/air/libair.a" \
  "$TD/build/src/gallium/targets/osmesa/libOSMesa.8.dylib" \
  "$TD/out/libOSMesa.8.dylib" \
  "$TD/out/air_run"; do
  [ -f "$f" ] && printf '  %-58s %10d bytes\n' "${f#$TD/}" "$(wc -c < "$f")"
done
printf '  %-58s %10d bytes\n' 'out/libOSMesa.8.dylib (gzip -9)' "$(gzip -9 -c "$TD/out/libOSMesa.8.dylib" | wc -c)"
printf '  %-58s %10d bytes\n' 'out/air_run (gzip -9)' "$(gzip -9 -c "$TD/out/air_run" | wc -c)"
echo "  Exported gl* functions: $(wc -l < "$TD/out/exported-gl.txt")"
echo "  Exported rwa_* functions: $(nm -gU "$TD/out/libOSMesa.8.dylib" | grep -c ' T _rwa_')"
echo "  Midgard v5 & redwood_drm symbols check:"
nm "$TD/build/src/gallium/drivers/panfrost/libpanfrost-v5.a" | grep -E ' T _panfrost_cmdstream_screen_init_v5'
nm "$TD/build/src/panfrost/midgard/libpanfrost_midgard.a" | grep -E ' T _midgard_(compile_shader_nir|preprocess_nir)'
nm "$TD/build/src/panfrost/lib/kmod/libpankmod_lib.a" | grep -E ' T _(drmIoctl|drmOpenWithType|redwood_drm_map|redwood_drm_surface)'
if [ "$PANFROST_ARCHES" = "5" ]; then
  if nm "$TD/build/src/gallium/targets/osmesa/libOSMesa.8.dylib" | grep -q 'panfrost_cmdstream_screen_init_v7'; then
    echo "ERROR: v7 init unexpectedly linked into v5-only libOSMesa!" >&2
    exit 1
  else
    echo "  Confirmed: v7 screen init dead-stripped; only Midgard v5 active."
  fi
fi

echo "=== [7/7] ARMv8.0-A Mach-O instruction audit (Cortex-A53 safety) ==="
mkdir -p "$TD/audit_bin" "$TD/audit_objs"
cp "$TD/out/libOSMesa.8.dylib" "$TD/out/air_run" "$TD/audit_bin/"
for a in \
  "$TD/build/src/panfrost/midgard/libpanfrost_midgard.a" \
  "$TD/build/src/panfrost/lib/libpan-arch-v5.a" \
  "$TD/build/src/panfrost/lib/libpanfrost_lib.a" \
  "$TD/build/src/panfrost/lib/kmod/libpankmod_lib.a" \
  "$TD/build/src/gallium/drivers/panfrost/libpanfrost-v5.a" \
  "$TD/build/src/gallium/drivers/panfrost/libpanfrost.a" \
  "$TD/build/src/compiler/air/libair.a"; do
  bn=$(basename "$a" .a)
  mkdir -p "$TD/audit_objs/$bn"
  (cd "$TD/audit_objs/$bn" && llvm-ar x "$a")
done

python3 "$TD/build_meizu_ios16_rootfs.py" --target pro7s --scan-dir "$TD/audit_bin" --objdump --json-report "$TD/bin_audit.json"
python3 "$TD/build_meizu_ios16_rootfs.py" --target pro7s --scan-dir "$TD/audit_objs" --json-report "$TD/objs_audit.json" > "$TD/objs_audit.txt"
python3 - "$TD/bin_audit.json" "$TD/objs_audit.json" <<'PY'
import json, sys
for label, p in [('LINKED_BINARIES', sys.argv[1]), ('ARCHIVE_OBJECTS', sys.argv[2])]:
    d = json.load(open(p))
    exec_b = sum(b['exec_bytes'] for b in d['binaries'])
    print(f"{label}: count={len(d['binaries'])} exec_bytes={exec_b} traps={d['trap_count']} hints={d['hint_count']} ok={d['ok']}")
    assert d['ok'] and d['trap_count'] == 0, f"ARMv8.0-A audit failed for {label}"
PY

TRAP_RE='^\s*[0-9a-f]+:.*\b(cas[al]?[bh]?|casp[al]?|ldadd[al]?[bh]?|ldclr[al]?[bh]?|ldeor[al]?[bh]?|ldset[al]?[bh]?|ldsmax[al]?[bh]?|ldsmin[al]?[bh]?|ldumax[al]?[bh]?|ldumin[al]?[bh]?|swp[al]?[bh]?|stadd[l]?[bh]?|stclr[l]?[bh]?|steor[l]?[bh]?|stset[l]?[bh]?|retaa|retab|eretaa|eretab|braa|brab|blraa|blrab|ldraa|ldrab|pacia|pacib|pacda|pacdb|pacga|autia|autib|autda|autdb|xpaci|xpacd|sdot|udot|fjcvtzs|ldapr[bh]?|frint32[zx]|frint64[zx])\b'
for b in "$TD/audit_bin/libOSMesa.8.dylib" "$TD/audit_bin/air_run"; do
  hits=$(llvm-objdump -d "$b" | grep -cE "$TRAP_RE" || true)
  echo "  llvm-objdump trap mnemonic scan ($(basename "$b")): $hits matches"
  [ "$hits" -eq 0 ] || { echo "ERROR: trapping mnemonics found in $b" >&2; exit 1; }
done
echo "=== SUCCESS: Midgard v5 Darwin ARMv8.0-A build & 0-trap audit verified ==="
REMOTE_EOF
  chmod +x "$STG/run_remote.sh"
  tar -czf - -C "$STG" .
) | "$HK" sh "set -euo pipefail; TD=\$(mktemp -d /mnt/rb3/hakios-spill/p7_07.XXXXXX); trap 'rm -rf \"\$TD\"' EXIT; tar -xzf - -C \"\$TD\" && bash \"\$TD/run_remote.sh\" \"\$TD\" $(printf %q "$PANFROST_ARCHES")"

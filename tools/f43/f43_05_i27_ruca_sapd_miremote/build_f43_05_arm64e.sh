#!/usr/bin/env bash
# build_f43_05_arm64e.sh -- Self-contained macbuild arm64e (pac_ret=0) builder for Round f43 (F43-05).
#
# Builds & verifies 4 fresh iOS 27 arm64e (-fno-ptrauth-returns, pac_ret=0, ad-hoc signed) artifacts
# in an isolated scratch directory WITHOUT editing live source trees:
#   1. libvayu-preboot.f43.dylib      (from vayu_preboot.f43.c + vayu_exec_inject_merge.f43.h + vayu_preboot_f43_logic.h)
#   2. libhakios.ruca.f43.i27.dylib   (from patched i16-f42 inject_ruca.c + vayu_ruca_policy.h + ruca_root_der.h)
#   3. ruca_selftest.f43.i27          (from patched ruca_selftest.c)
#   4. MiRemote.f43.i27.vmc.gz        (fresh arm64e MiRemote.f41 + f41_09 fixes, signed with entitlements,
#                                      flat VMC1 archive mapping _CodeSignature/CodeResources -> _CodeResources)
#
# Usage (on macbuild):
#   bash build_f43_05_arm64e.sh \
#       [--ruca-src /path/to/ruca/src] \
#       [--miremote-src ~/hakios-build/miremote] \
#       [--preboot-inc ~/hakios-build/preboot_f36] \
#       [--bt39-inc ~/hakios-build/f39-work/m05_i27_about_bt] \
#       [--out ~/hakios-build/f43-work/out]
#
# If --ruca-src is omitted and local staging is absent, the script prints the exact scp command
# from `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/{inject_ruca.c,ruca_selftest.c,vayu_ruca_policy.h,ruca_root_der.h}`
# (or fetches automatically when FETCH_FROM_BUILD=1 is set).
#
# STRICT SECURITY CONTRACT:
#   - MinCifry RUCA is strictly domain-scoped (vayu_ruca_scoped=2, fail-strict Mode 2 on EPERM).
#   - NEVER touches .mobileconfig, TrustStore.sqlite3, /trustd/, or /Keychains/.
#   - NEVER edits ~/hakios-build/miremote or live trees in place (copies into mktemp scratch dir).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

RUCA_SRC="${RUCA_SRC:-}"
MIREMOTE_SRC="${MIREMOTE_SRC:-$HOME/hakios-build/miremote}"
PREBOOT_INC="${PREBOOT_INC:-$HOME/hakios-build/preboot_f36}"
BT39_INC="${BT39_INC:-$HOME/hakios-build/f39-work/m05_i27_about_bt}"
F41_09_MIREMOTE_PATCH="${F41_09_MIREMOTE_PATCH:-$HOME/hakios-build/f41-work/f41_09_airdrop_hotspot_nfc_ir/apply_f41_09_miremote.py}"
OUT_DIR="${OUT_DIR:-$HOME/hakios-build/f43-work/out}"
MIN_IOS="${MIN_IOS:-16.5}"
FETCH_FROM_BUILD="${FETCH_FROM_BUILD:-0}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --ruca-src)      RUCA_SRC="$2"; shift 2 ;;
        --miremote-src)  MIREMOTE_SRC="$2"; shift 2 ;;
        --preboot-inc)   PREBOOT_INC="$2"; shift 2 ;;
        --bt39-inc)      BT39_INC="$2"; shift 2 ;;
        --out)           OUT_DIR="$2"; shift 2 ;;
        --min-ios)       MIN_IOS="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,28p' "$0"
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "ERROR: build_f43_05_arm64e.sh must be run on macbuild (Darwin / Xcode iPhoneOS SDK)." >&2
    exit 1
fi

CLANG="$(xcrun --sdk iphoneos --find clang)"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
ARCH_FLAGS=(-arch arm64e -fno-ptrauth-returns "-miphoneos-version-min=${MIN_IOS}" -isysroot "$SDK")

echo "=== F43-05 arm64e (pac_ret=0) build ==="
echo "  clang:    $CLANG"
echo "  sdk:      $SDK"
echo "  out_dir:  $OUT_DIR"

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/f43_05_build.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

verify_arm64e_pac0() {
    local bin="$1"
    local label="$2"
    local hdr
    hdr="$(otool -hv "$bin")"
    if ! grep -q "ARM64" <<<"$hdr" || ! grep -qE "[[:space:]]E[[:space:]]" <<<"$hdr"; then
        echo "ERROR: $label ($bin) is NOT arm64e!" >&2
        echo "$hdr" >&2
        exit 1
    fi
    local pac_ret
    pac_ret="$(otool -tv "$bin" | grep -cE '\b(pacibsp|autibsp|retab|pacib|autib)\b' || true)"
    if [[ "$pac_ret" != "0" ]]; then
        echo "ERROR: $label ($bin) has pac_ret=$pac_ret (expected 0!)" >&2
        exit 1
    fi
    codesign --verify --strict "$bin"
    local sz
    sz="$(stat -f%z "$bin")"
    echo "  [VERIFIED] $label: arm64e, pac_ret=0, codesign=OK, size=${sz} B"
}

# ---------------------------------------------------------------------------
# 1. Build libvayu-preboot.f43.dylib
# ---------------------------------------------------------------------------
echo ""
echo "[1/4] Building libvayu-preboot.f43.dylib..."
for req in \
    "$SCRIPT_DIR/vayu_preboot.f43.c" \
    "$SCRIPT_DIR/vayu_exec_inject_merge.f43.h" \
    "$SCRIPT_DIR/vayu_preboot_f43_logic.h" \
    "$PREBOOT_INC/vayu_preboot_logic.h" \
    "$PREBOOT_INC/vayu_poster27.h" \
    "$BT39_INC/vayu_bt27_f39_logic.h"; do
    if [[ ! -f "$req" ]]; then
        echo "ERROR: missing required preboot file: $req" >&2
        exit 1
    fi
done

"$CLANG" "${ARCH_FLAGS[@]}" \
    -O2 -Wall -Wextra \
    -dynamiclib \
    -Wl,-install_name,/private/bootstrap/lib/libvayu-preboot.dylib \
    -I"$SCRIPT_DIR" -I"$PREBOOT_INC" -I"$BT39_INC" \
    "$SCRIPT_DIR/vayu_preboot.f43.c" \
    -lz \
    -o "$OUT_DIR/libvayu-preboot.f43.dylib"

codesign -f -s - "$OUT_DIR/libvayu-preboot.f43.dylib"
verify_arm64e_pac0 "$OUT_DIR/libvayu-preboot.f43.dylib" "libvayu-preboot.f43.dylib"

# ---------------------------------------------------------------------------
# 2 & 3. Stage, patch (scratch copy only!), and build RUCA dylib + selftest
# ---------------------------------------------------------------------------
echo ""
echo "[2/4] Staging & patching RUCA sources (i16-f42 + F43-05 i27 compat)..."
mkdir -p "$WORK/ruca"

if [[ -z "$RUCA_SRC" ]]; then
    for cand in \
        "$HOME/hakios-build/f43-work/ruca-src" \
        "$HOME/hakios-build/ruca-src" \
        "$SCRIPT_DIR/ruca-src"; do
        if [[ -f "$cand/inject_ruca.c" && -f "$cand/ruca_selftest.c" && -f "$cand/vayu_ruca_policy.h" && -f "$cand/ruca_root_der.h" ]]; then
            RUCA_SRC="$cand"
            break
        fi
    done
fi

if [[ -z "$RUCA_SRC" && "$FETCH_FROM_BUILD" == "1" ]]; then
    echo "  Fetching RUCA sources from build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/..."
    scp -q \
        "build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/inject_ruca.c" \
        "build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/ruca_selftest.c" \
        "build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/vayu_ruca_policy.h" \
        "build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/ruca_root_der.h" \
        "$WORK/ruca/"
else
    if [[ -z "$RUCA_SRC" ]]; then
        echo "ERROR: RUCA sources not found. Stage them or pass --ruca-src DIR (or FETCH_FROM_BUILD=1):" >&2
        echo "  scp build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/{inject_ruca.c,ruca_selftest.c,vayu_ruca_policy.h,ruca_root_der.h} ~/hakios-build/f43-work/ruca-src/" >&2
        exit 1
    fi
    for f in inject_ruca.c ruca_selftest.c vayu_ruca_policy.h ruca_root_der.h; do
        if [[ ! -f "$RUCA_SRC/$f" ]]; then
            echo "ERROR: missing $RUCA_SRC/$f" >&2
            exit 1
        fi
        cp "$RUCA_SRC/$f" "$WORK/ruca/$f"
    done
fi

python3 "$SCRIPT_DIR/apply_f43_05_ruca_i27_compat.py" \
    --inject-ruca "$WORK/ruca/inject_ruca.c" \
    --selftest "$WORK/ruca/ruca_selftest.c"

# Double-check strict EPERM->Mode2 & dual root paths in patched source
grep -q "F42_09_RUCA_EPERM_STRICT" "$WORK/ruca/inject_ruca.c"
grep -q "VAYU_RUCA_MODE_STRICT_RU" "$WORK/ruca/inject_ruca.c"
grep -q "/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der" "$WORK/ruca/inject_ruca.c"
grep -q "/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der" "$WORK/ruca/inject_ruca.c"
grep -q "kRucaEmbeddedRootDer" "$WORK/ruca/inject_ruca.c"

echo "  Compiling libhakios.ruca.f43.i27.dylib..."
"$CLANG" "${ARCH_FLAGS[@]}" \
    -O2 -Wall -Wextra -Wno-deprecated-declarations \
    -dynamiclib \
    -Wl,-install_name,/private/bootstrap/lib/libhakios.ruca.dylib \
    -I"$WORK/ruca" \
    "$WORK/ruca/inject_ruca.c" \
    -framework CoreFoundation -framework Security \
    -o "$OUT_DIR/libhakios.ruca.f43.i27.dylib"

codesign -f -s - "$OUT_DIR/libhakios.ruca.f43.i27.dylib"
verify_arm64e_pac0 "$OUT_DIR/libhakios.ruca.f43.i27.dylib" "libhakios.ruca.f43.i27.dylib"
if ! otool -l "$OUT_DIR/libhakios.ruca.f43.i27.dylib" | grep -q "__interpose"; then
    echo "ERROR: libhakios.ruca.f43.i27.dylib missing __DATA,__interpose section!" >&2
    exit 1
fi
echo "  [VERIFIED] libhakios.ruca.f43.i27.dylib: __DATA,__interpose section present"

echo ""
echo "[3/4] Compiling ruca_selftest.f43.i27..."
"$CLANG" "${ARCH_FLAGS[@]}" \
    -O2 -Wall -Wextra -Wno-deprecated-declarations \
    -I"$WORK/ruca" \
    "$WORK/ruca/ruca_selftest.c" \
    -framework CoreFoundation -framework Security \
    -o "$OUT_DIR/ruca_selftest.f43.i27"

codesign -f -s - "$OUT_DIR/ruca_selftest.f43.i27"
verify_arm64e_pac0 "$OUT_DIR/ruca_selftest.f43.i27" "ruca_selftest.f43.i27"

# ---------------------------------------------------------------------------
# 4. Build fresh arm64e MiRemote.f41 -> MiRemote.f43.i27.vmc.gz
# ---------------------------------------------------------------------------
echo ""
echo "[4/4] Building fresh arm64e MiRemote.f43.i27 + flat VMC1 archive..."
mkdir -p "$WORK/miremote" "$WORK/MiRemote.app"

for f in \
    MiRemoteApp.m MiRemoteOnlineCustom.m MiRemoteOnlineCustom.h \
    vayu_ir_db.c vayu_ir_db.h vayu_ir_proto.c vayu_ir_proto.h \
    Info.plist PkgInfo entitlements.plist; do
    if [[ ! -f "$MIREMOTE_SRC/$f" ]]; then
        echo "ERROR: missing $MIREMOTE_SRC/$f" >&2
        exit 1
    fi
    cp "$MIREMOTE_SRC/$f" "$WORK/miremote/$f"
done

# Ensure f41_09 fixes are applied on scratch copy (idempotent if already present)
if [[ -f "$F41_09_MIREMOTE_PATCH" ]]; then
    python3 "$F41_09_MIREMOTE_PATCH" --dir "$WORK/miremote"
fi
for marker in \
    F41_09_IRDB_FALLBACK_URL \
    F41_09_CUSTOM_BTN_VALIDATE \
    F41_09_CATALOG_JSDELIVR_FALLBACK \
    F41_09_IR_DOWNLOAD_LATIN1_HTTP \
    F41_09_IR_PATH_ENCODE; do
    if ! grep -q "$marker" "$WORK/miremote/MiRemoteOnlineCustom.m"; then
        echo "ERROR: MiRemoteOnlineCustom.m missing f41_09 fix marker: $marker" >&2
        exit 1
    fi
done
if ! grep -q "F41_09_IR_NECEXT_16BIT" "$WORK/miremote/vayu_ir_proto.c"; then
    echo "ERROR: vayu_ir_proto.c missing f41_09 fix marker: F41_09_IR_NECEXT_16BIT" >&2
    exit 1
fi

"$CLANG" "${ARCH_FLAGS[@]}" \
    -fobjc-arc -O2 -Wall -Wextra -Wno-deprecated-declarations \
    -I"$WORK/miremote" \
    "$WORK/miremote/MiRemoteApp.m" \
    "$WORK/miremote/MiRemoteOnlineCustom.m" \
    "$WORK/miremote/vayu_ir_db.c" \
    "$WORK/miremote/vayu_ir_proto.c" \
    -framework UIKit -framework Foundation -framework CoreGraphics -framework QuartzCore -framework CoreFoundation \
    -o "$WORK/MiRemote.app/MiRemote"

chmod 0755 "$WORK/MiRemote.app/MiRemote"
cp "$WORK/miremote/Info.plist" "$WORK/MiRemote.app/Info.plist"
cp "$WORK/miremote/PkgInfo" "$WORK/MiRemote.app/PkgInfo"

# Copy icons from existing MiRemote.i27.app or generate via make_icons.py
for icon in AppIcon60x60@2x.png AppIcon60x60@3x.png; do
    if [[ -f "$MIREMOTE_SRC/out/MiRemote.i27.app/$icon" ]]; then
        cp "$MIREMOTE_SRC/out/MiRemote.i27.app/$icon" "$WORK/MiRemote.app/$icon"
    elif [[ -f "$PREBOOT_INC/MiRemote.i27.app/$icon" ]]; then
        cp "$PREBOOT_INC/MiRemote.i27.app/$icon" "$WORK/MiRemote.app/$icon"
    fi
done
if [[ ! -f "$WORK/MiRemote.app/AppIcon60x60@2x.png" || ! -f "$WORK/MiRemote.app/AppIcon60x60@3x.png" ]]; then
    if [[ -f "$MIREMOTE_SRC/make_icons.py" ]]; then
        python3 "$MIREMOTE_SRC/make_icons.py" "$WORK/MiRemote.app"
    else
        echo "ERROR: AppIcon60x60@{2x,3x}.png not found and make_icons.py missing" >&2
        exit 1
    fi
fi

# Sign the entire .app bundle with entitlements so _CodeSignature/CodeResources matches fresh arm64e MiRemote
codesign -f -s - --entitlements "$WORK/miremote/entitlements.plist" "$WORK/MiRemote.app"
codesign --verify --deep --strict "$WORK/MiRemote.app"
verify_arm64e_pac0 "$WORK/MiRemote.app/MiRemote" "MiRemote.app/MiRemote"

cp "$WORK/MiRemote.app/MiRemote" "$OUT_DIR/MiRemote.f43.i27"

# Pack flat VMC1 gzip archive matching vayu_preboot_logic.h:
#   "VMC1" + u32 LE count + repeated (u16 LE name_len + u32 LE data_len + name + data)
#   mapping _CodeSignature/CodeResources -> _CodeResources
python3 - "$WORK/MiRemote.app" "$OUT_DIR/MiRemote.f43.i27.vmc.gz" <<'PYEOF'
import gzip
import struct
import sys
from pathlib import Path

app_dir = Path(sys.argv[1])
out_gz = Path(sys.argv[2])

entries: list[tuple[str, bytes]] = []
for p in sorted(app_dir.iterdir(), key=lambda x: x.name):
    if p.name.startswith("."):
        continue
    if p.is_file():
        entries.append((p.name, p.read_bytes()))

code_res = app_dir / "_CodeSignature" / "CodeResources"
if not code_res.is_file():
    raise SystemExit("ERROR: missing _CodeSignature/CodeResources after codesign")
entries.append(("_CodeResources", code_res.read_bytes()))

# Keep deterministic alphabetical order
entries.sort(key=lambda kv: kv[0])

chunks = [b"VMC1", struct.pack("<I", len(entries))]
for name, data in entries:
    nb = name.encode("utf-8")
    if len(nb) == 0 or len(nb) > 128 or "/" in name or "\\" in name or ".." in name:
        raise SystemExit(f"ERROR: unsafe VMC1 entry name: {name!r}")
    chunks.append(struct.pack("<HI", len(nb), len(data)))
    chunks.append(nb)
    chunks.append(data)
raw = b"".join(chunks)

with open(out_gz, "wb") as fh:
    with gzip.GzipFile(filename="", mode="wb", fileobj=fh, mtime=0) as gz:
        gz.write(raw)

# Round-trip verify VMC1 stream
dec = gzip.decompress(out_gz.read_bytes())
assert dec[:4] == b"VMC1", "bad VMC1 magic"
cnt = struct.unpack_from("<I", dec, 4)[0]
assert cnt == len(entries), f"count mismatch {cnt} != {len(entries)}"
off = 8
seen_names = []
for _ in range(cnt):
    nlen, dlen = struct.unpack_from("<HI", dec, off)
    off += 6
    nm = dec[off:off + nlen].decode("utf-8")
    off += nlen
    off += dlen
    seen_names.append((nm, dlen))
assert off == len(dec), f"trailing bytes: {off} != {len(dec)}"
assert any(nm == "MiRemote" for nm, _ in seen_names)
assert any(nm == "_CodeResources" for nm, _ in seen_names)
print(f"  [VERIFIED] {out_gz.name}: VMC1 entries={cnt}, raw={len(dec)} B, gz={out_gz.stat().st_size} B")
for nm, dlen in seen_names:
    print(f"             - {nm} ({dlen} B)")
PYEOF

echo ""
echo "=== F43-05 arm64e build COMPLETE ==="
ls -lh \
    "$OUT_DIR/libvayu-preboot.f43.dylib" \
    "$OUT_DIR/libhakios.ruca.f43.i27.dylib" \
    "$OUT_DIR/ruca_selftest.f43.i27" \
    "$OUT_DIR/MiRemote.f43.i27" \
    "$OUT_DIR/MiRemote.f43.i27.vmc.gz"

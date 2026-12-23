#!/usr/bin/env bash
# build_f46_10_i27_miremote.sh -- Self-contained macbuild Xcode 27.2 arm64e (pac_ret=0, pac_call=0)
# builder & verifier for Round f46 (Track F46-10):
#   1. MiRemote.f46.i27 + MiRemote.f46.i27.vmc.gz (full MiRemote.app with verified Info.plist,
#      120x120 @2x & 180x180 @3x PNG icons, entitlements, codesign --verify --deep --strict,
#      arm64e pac_ret=0 pac_call=0, flat VMC1+gz round-trip verified)
#   2. vayu_lsreg.f46.i27 (entitled LaunchServices uid-501 registration daemon/CLI,
#      arm64e pac_ret=0 pac_call=0, codesign --verify --strict)
#   3. libprefs27.f46.dylib (optional/default when --prefs27-src found: F46-10 Settings -> General ->
#      About polish + vayu_cell27=1 SEID/Postponement fix, arm64e pac_ret=0 pac_call=0, codesign OK)
#
# Runs completely in an isolated mktemp scratch directory (ZERO mutations to live trees!).
#
# Usage (on macbuild):
#   bash build_f46_10_i27_miremote.sh \
#       [--miremote-src ~/hakios-build/miremote] \
#       [--prefs27-src ~/hakios-build/f42-work/f42_05_i27_about_bulletproof] \
#       [--f41-patch ~/hakios-build/f41-work/f41_09_airdrop_hotspot_nfc_ir/apply_f41_09_miremote.py] \
#       [--out ~/hakios-build/f46-work/out]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

MIREMOTE_SRC="${MIREMOTE_SRC:-$HOME/hakios-build/miremote}"
PREFS27_SRC="${PREFS27_SRC:-$HOME/hakios-build/f42-work/f42_05_i27_about_bulletproof}"
F41_PATCH="${F41_PATCH:-$HOME/hakios-build/f41-work/f41_09_airdrop_hotspot_nfc_ir/apply_f41_09_miremote.py}"
OUT_DIR="${OUT_DIR:-$HOME/hakios-build/f46-work/out}"
MIN_IOS="${MIN_IOS:-16.5}"
SKIP_PREFS27="${SKIP_PREFS27:-0}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --miremote-src) MIREMOTE_SRC="$2"; shift 2 ;;
        --prefs27-src)  PREFS27_SRC="$2"; shift 2 ;;
        --f41-patch)    F41_PATCH="$2"; shift 2 ;;
        --out)          OUT_DIR="$2"; shift 2 ;;
        --min-ios)      MIN_IOS="$2"; shift 2 ;;
        --skip-prefs27) SKIP_PREFS27="1"; shift ;;
        -h|--help)
            sed -n '2,22p' "$0"
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "ERROR: build_f46_10_i27_miremote.sh must run on macbuild (Darwin / Xcode iPhoneOS SDK)." >&2
    exit 1
fi

CLANG="$(xcrun --sdk iphoneos --find clang)"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
SDK_VER="$(xcrun --sdk iphoneos --show-sdk-version)"
ARCH_FLAGS=(
    -arch arm64e
    -fno-ptrauth-returns
    -fno-ptrauth-calls
    -fno-ptrauth-intrinsics
    "-miphoneos-version-min=${MIN_IOS}"
    -isysroot "$SDK"
)

echo "=== F46-10 iOS 27 arm64e (pac_ret=0, pac_call=0) build ==="
echo "  clang:        $CLANG"
echo "  sdk:          $SDK ($SDK_VER)"
echo "  miremote_src: $MIREMOTE_SRC"
echo "  prefs27_src:  $PREFS27_SRC"
echo "  out_dir:      $OUT_DIR"

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/f46_10_build.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

verify_arm64e_pac_zero() {
    local bin="$1"
    local label="$2"
    local hdr
    hdr="$(otool -hv "$bin")"
    if ! grep -q "ARM64" <<<"$hdr" || ! grep -qE "[[:space:]]E[[:space:]]" <<<"$hdr"; then
        echo "ERROR: $label ($bin) is NOT arm64e!" >&2
        echo "$hdr" >&2
        exit 1
    fi
    local disasm pac_ret pac_call
    disasm="$(otool -tV "$bin")"
    pac_ret="$(grep -cE '\b(pacibsp|paciasp|autibsp|autiasp|retab|retaa)\b' <<<"$disasm" || true)"
    pac_call="$(grep -cE '\b(blraa|blrab|blraaz|blrabz|braa|brab|braaz|brabz|paciza|pacizb|pacia|pacib|pacda|pacdb|pacdza|pacdzb|autiza|autizb|autia|autib|autda|autdb|autdza|autdzb|xpaci|xpacd|xpaclri)\b' <<<"$disasm" || true)"
    if [[ "$pac_ret" != "0" || "$pac_call" != "0" ]]; then
        echo "ERROR: $label ($bin) failed strict PAC=0 check: pac_ret=$pac_ret pac_call=$pac_call" >&2
        grep -E '\b(pac|aut|retaa|retab|braa|brab|blraa|blrab|xpac)' <<<"$disasm" | head -n 20 >&2
        exit 1
    fi
    codesign --verify --strict "$bin"
    local sz
    sz="$(stat -f%z "$bin")"
    echo "  [VERIFIED] $label: arm64e, pac_ret=0, pac_call=0, codesign=OK, size=${sz} B"
}

# Validate shipped plists first
python3 "$SCRIPT_DIR/apply_f46_10_i27_miremote_settings.py" --validate-plists

# ---------------------------------------------------------------------------
# 1. Build MiRemote.f46.i27 + MiRemote.f46.i27.vmc.gz (scratch copy only!)
# ---------------------------------------------------------------------------
echo ""
echo "[1/3] Building MiRemote.f46.i27 + MiRemote.f46.i27.vmc.gz..."
mkdir -p "$WORK/miremote" "$WORK/MiRemote.app"

for f in \
    MiRemoteApp.m MiRemoteOnlineCustom.m MiRemoteOnlineCustom.h \
    vayu_ir_db.c vayu_ir_db.h vayu_ir_proto.c vayu_ir_proto.h \
    Info.plist PkgInfo entitlements.plist; do
    if [[ ! -f "$MIREMOTE_SRC/$f" ]]; then
        echo "ERROR: missing required MiRemote source: $MIREMOTE_SRC/$f" >&2
        exit 1
    fi
    cp "$MIREMOTE_SRC/$f" "$WORK/miremote/$f"
done

# Ensure F41-09 IR/catalog fixes on scratch copy (idempotent)
if [[ -f "$F41_PATCH" ]]; then
    python3 "$F41_PATCH" --dir "$WORK/miremote"
fi

# Apply F46-10 Info.plist updates (2-pass idempotent verify)
python3 "$SCRIPT_DIR/apply_f46_10_i27_miremote_settings.py" --miremote-plist "$WORK/miremote/Info.plist"
python3 "$SCRIPT_DIR/apply_f46_10_i27_miremote_settings.py" --miremote-plist "$WORK/miremote/Info.plist" --check
plutil -lint "$WORK/miremote/Info.plist"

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

for icon in AppIcon60x60@2x.png AppIcon60x60@3x.png; do
    if [[ -f "$MIREMOTE_SRC/out/MiRemote.i27.app/$icon" ]]; then
        cp "$MIREMOTE_SRC/out/MiRemote.i27.app/$icon" "$WORK/MiRemote.app/$icon"
    elif [[ -f "$HOME/hakios-build/preboot_f36/MiRemote.i27.app/$icon" ]]; then
        cp "$HOME/hakios-build/preboot_f36/MiRemote.i27.app/$icon" "$WORK/MiRemote.app/$icon"
    fi
done
if [[ ! -f "$WORK/MiRemote.app/AppIcon60x60@2x.png" || ! -f "$WORK/MiRemote.app/AppIcon60x60@3x.png" ]]; then
    if [[ -f "$MIREMOTE_SRC/make_icons.py" ]]; then
        python3 "$MIREMOTE_SRC/make_icons.py" "$WORK/MiRemote.app"
    else
        echo "ERROR: AppIcon60x60@{2x,3x}.png missing and make_icons.py not found" >&2
        exit 1
    fi
fi

# Verify PNG signatures & exact 120x120 (@2x) and 180x180 (@3x) dimensions + Info.plist keys
python3 - "$WORK/MiRemote.app" <<'PYEOF'
import plistlib, struct, sys
from pathlib import Path

app = Path(sys.argv[1])
pl = plistlib.loads((app / "Info.plist").read_bytes())
assert pl["CFBundleIdentifier"] == "com.hakios.miremote"
assert pl["CFBundleExecutable"] == "MiRemote"
assert pl["CFBundlePackageType"] == "APPL"
assert pl["LSRequiresIPhoneOS"] is True
assert pl["LSApplicationCategoryType"] == "public.app-category.utilities"
assert "AppIcon60x60@2x.png" in pl["CFBundleIconFiles"]
assert "AppIcon60x60@3x.png" in pl["CFBundleIconFiles"]
assert pl["CFBundleIcons"]["CFBundlePrimaryIcon"]["CFBundleIconFiles"] == ["AppIcon60x60"]

for fname, want_px in [("AppIcon60x60@2x.png", 120), ("AppIcon60x60@3x.png", 180)]:
    b = (app / fname).read_bytes()
    assert b[:8] == b"\x89PNG\r\n\x1a\n", f"{fname}: bad PNG magic"
    assert b[12:16] == b"IHDR", f"{fname}: missing IHDR"
    w, h = struct.unpack_from(">II", b, 16)
    assert w == want_px and h == want_px, f"{fname}: got {w}x{h}, expected {want_px}x{want_px}"
    print(f"  [ICON OK] {fname}: {w}x{h} PNG ({len(b)} B)")
print("  [PLIST OK] MiRemote.app/Info.plist keys verified (com.hakios.miremote, utilities, 2x+3x icons)")
PYEOF

codesign -f -s - --entitlements "$WORK/miremote/entitlements.plist" "$WORK/MiRemote.app"
codesign --verify --deep --strict "$WORK/MiRemote.app"
verify_arm64e_pac_zero "$WORK/MiRemote.app/MiRemote" "MiRemote.app/MiRemote"

cp "$WORK/MiRemote.app/MiRemote" "$OUT_DIR/MiRemote.f46.i27"
cp "$WORK/MiRemote.app/Info.plist" "$OUT_DIR/MiRemote.f46.Info.plist"

# Pack flat VMC1 gzip archive matching vayu_preboot_logic.h
python3 - "$WORK/MiRemote.app" "$OUT_DIR/MiRemote.f46.i27.vmc.gz" <<'PYEOF'
import gzip, struct, sys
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

# Round-trip verify VMC1 archive
dec = gzip.decompress(out_gz.read_bytes())
assert dec[:4] == b"VMC1"
cnt = struct.unpack_from("<I", dec, 4)[0]
assert cnt == len(entries)
off = 8
seen = []
for _ in range(cnt):
    nlen, dlen = struct.unpack_from("<HI", dec, off)
    off += 6
    nm = dec[off:off + nlen].decode("utf-8")
    off += nlen + dlen
    seen.append((nm, dlen))
assert off == len(dec)
print(f"  [VERIFIED] {out_gz.name}: VMC1 entries={cnt}, raw={len(dec)} B, gz={out_gz.stat().st_size} B")
for nm, dlen in seen:
    print(f"             - {nm} ({dlen} B)")
PYEOF

# ---------------------------------------------------------------------------
# 2. Build vayu_lsreg.f46.i27 (LaunchServices uid-501 helper, arm64e PAC=0)
# ---------------------------------------------------------------------------
echo ""
echo "[2/3] Building vayu_lsreg.f46.i27..."
"$CLANG" "${ARCH_FLAGS[@]}" \
    -fobjc-arc -O2 -Wall -Wextra -Werror \
    -I"$SCRIPT_DIR" \
    "$SCRIPT_DIR/vayu_lsreg_f46.m" \
    -framework Foundation -framework CoreFoundation \
    -o "$OUT_DIR/vayu_lsreg.f46.i27"

chmod 0755 "$OUT_DIR/vayu_lsreg.f46.i27"
codesign -f -s - --identifier com.hakios.lsreg27 \
    --entitlements "$SCRIPT_DIR/vayu_lsreg_f46_entitlements.plist" \
    "$OUT_DIR/vayu_lsreg.f46.i27"
verify_arm64e_pac_zero "$OUT_DIR/vayu_lsreg.f46.i27" "vayu_lsreg.f46.i27"
codesign -d --entitlements :- "$OUT_DIR/vayu_lsreg.f46.i27" 2>/dev/null | grep -q "com.apple.lsapplicationworkspace.rebuildappdatabases"
echo "  [VERIFIED] vayu_lsreg.f46.i27 entitlements embedded"
cp "$SCRIPT_DIR/com.hakios.lsreg27.plist" "$OUT_DIR/com.hakios.lsreg27.plist"

# ---------------------------------------------------------------------------
# 3. Build libprefs27.f46.dylib (Settings -> General -> About F46-10 fix)
# ---------------------------------------------------------------------------
echo ""
if [[ "$SKIP_PREFS27" == "1" ]]; then
    echo "[3/3] Skipping libprefs27.f46.dylib (--skip-prefs27)"
elif [[ -f "$PREFS27_SRC/vayu_libprefs27.f42.m" && -f "$PREFS27_SRC/vayu_f42_05_logic.h" && -f "$PREFS27_SRC/vayu_mg27_prologue.h" ]]; then
    echo "[3/3] Building libprefs27.f46.dylib (Settings -> General -> About F46-10 polish)..."
    mkdir -p "$WORK/prefs27"
    cp "$PREFS27_SRC/vayu_libprefs27.f42.m" "$WORK/prefs27/"
    cp "$PREFS27_SRC/vayu_f42_05_logic.h" "$WORK/prefs27/"
    cp "$PREFS27_SRC/vayu_mg27_prologue.h" "$WORK/prefs27/"

    python3 "$SCRIPT_DIR/apply_f46_10_i27_miremote_settings.py" --prefs27-dir "$WORK/prefs27"
    # Pass 2 idempotency check
    python3 "$SCRIPT_DIR/apply_f46_10_i27_miremote_settings.py" --prefs27-dir "$WORK/prefs27" --check

    "$CLANG" "${ARCH_FLAGS[@]}" \
        -dynamiclib -fobjc-arc -O2 -Wall -Wextra -Werror \
        -Wl,-install_name,/private/bootstrap/lib/libprefs27.dylib \
        -Wl,-undefined,dynamic_lookup \
        -framework Foundation -framework CoreFoundation \
        -I"$WORK/prefs27" \
        "$WORK/prefs27/vayu_libprefs27.f42.m" \
        -o "$OUT_DIR/libprefs27.f46.dylib"

    chmod 0755 "$OUT_DIR/libprefs27.f46.dylib"
    codesign -f -s - --identifier com.hakios.prefs27 "$OUT_DIR/libprefs27.f46.dylib"
    verify_arm64e_pac_zero "$OUT_DIR/libprefs27.f46.dylib" "libprefs27.f46.dylib"
else
    echo "[3/3] WARNING: prefs27 source not found at $PREFS27_SRC; skipping libprefs27.f46.dylib"
fi

echo ""
echo "=== F46-10 build complete (all artifacts arm64e pac_ret=0 pac_call=0) ==="
ls -lh "$OUT_DIR"

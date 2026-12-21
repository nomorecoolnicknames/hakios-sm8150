#!/usr/bin/env bash
# build_f46_01_ruca_i27.sh -- Self-contained macbuild arm64e (pac_ret=0, pac_text=0) builder for Track F46-01.
#
# Builds & verifies fresh iOS 27 arm64e (-fno-ptrauth-returns -fno-ptrauth-calls, pac_ret=0,
# pac_text=0, ad-hoc signed) RUCA artifacts in an isolated mktemp scratch directory WITHOUT editing
# live source trees:
#   1. libhakios.ruca.f46.i27.dylib   (from patched inject_ruca.c + vayu_ruca_policy.h +
#                                      vayu_ruca_f46_logic.h + ruca_root_der.h + ruca_sub_der.h)
#   2. ruca_selftest.f46.i27          (from patched ruca_selftest.c)
#
# Optional `--host-smoke` also compiles scratch macOS host binaries and runs live 10/10 PASS
# verification for BOTH Layer 1 (native fresh SecTrust) and Layer 3 (in-process X.509 +
# Apple CoreCrypto SecKeyVerifySignature fallback) against the real qr.nspk.ru cert chain.
#
# Usage (on macbuild):
#   bash build_f46_01_ruca_i27.sh \
#       [--ruca-src ~/hakios-build/f43-work/ruca-src] \
#       [--out ~/hakios-build/f46-work/out] \
#       [--host-smoke]
#
# STRICT SECURITY CONTRACT:
#   - MinCifry RUCA is strictly domain-scoped (vayu_ruca_scoped=2, fail-strict Mode 2 on EPERM).
#   - NEVER trusts google.com, telegram.org, apple.com, evilnspk.ru, qr.nspk.ru.evil.com, or non-RU domains.
#   - NEVER touches .mobileconfig, TrustStore.sqlite3, /trustd/, or /Keychains/.
#   - NEVER edits live source trees in place (copies into mktemp scratch dir).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

RUCA_SRC="${RUCA_SRC:-}"
OUT_DIR="${OUT_DIR:-$HOME/hakios-build/f46-work/out}"
MIN_IOS="${MIN_IOS:-16.5}"
HOST_SMOKE=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --ruca-src)    RUCA_SRC="$2"; shift 2 ;;
        --out)         OUT_DIR="$2"; shift 2 ;;
        --min-ios)     MIN_IOS="$2"; shift 2 ;;
        --host-smoke)  HOST_SMOKE=1; shift ;;
        -h|--help)
            sed -n '2,25p' "$0"
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "ERROR: build_f46_01_ruca_i27.sh must be run on macbuild (Darwin / Xcode iPhoneOS SDK)." >&2
    exit 1
fi

CLANG="$(xcrun --sdk iphoneos --find clang)"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
ARCH_FLAGS=(-arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls "-miphoneos-version-min=${MIN_IOS}" -isysroot "$SDK")

echo "=== F46-01 arm64e (-fno-ptrauth-returns -fno-ptrauth-calls, pac_ret=0) RUCA build ==="
echo "  clang:    $CLANG"
echo "  sdk:      $SDK"
echo "  out_dir:  $OUT_DIR"

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/f46_01_ruca_build.XXXXXX")"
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
    local pac_ret pac_text
    pac_ret="$(otool -tv "$bin" | grep -cE '\b(pacibsp|autibsp|retab|pacib|autib)\b' || true)"
    if [[ "$pac_ret" != "0" ]]; then
        echo "ERROR: $label ($bin) has pac_ret=$pac_ret (expected 0!)" >&2
        exit 1
    fi
    pac_text="$(otool -tv "$bin" | grep -cE '\b(pac|aut|blra|braa|brab|retaa|retab|xpac)' || true)"
    if [[ "$pac_text" != "0" ]]; then
        echo "ERROR: $label ($bin) has pac_text=$pac_text PAC/ptrauth instructions in __text (expected 0!)" >&2
        exit 1
    fi
    codesign --verify --strict "$bin"
    local sz
    sz="$(stat -f%z "$bin")"
    echo "  [VERIFIED] $label: arm64e, pac_ret=0, pac_text=0, codesign=OK, size=${sz} B"
}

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

if [[ -z "$RUCA_SRC" ]]; then
    echo "ERROR: RUCA sources not found. Pass --ruca-src DIR (e.g. ~/hakios-build/f43-work/ruca-src)" >&2
    exit 1
fi

for f in inject_ruca.c ruca_selftest.c vayu_ruca_policy.h ruca_root_der.h; do
    if [[ ! -f "$RUCA_SRC/$f" ]]; then
        echo "ERROR: missing $RUCA_SRC/$f" >&2
        exit 1
    fi
    cp "$RUCA_SRC/$f" "$WORK/ruca/$f"
done

for f in vayu_ruca_f46_logic.h ruca_sub_der.h; do
    if [[ ! -f "$SCRIPT_DIR/$f" ]]; then
        echo "ERROR: missing $SCRIPT_DIR/$f" >&2
        exit 1
    fi
    cp "$SCRIPT_DIR/$f" "$WORK/ruca/$f"
done

echo ""
echo "[1/3] Patching scratch copies with apply_f46_01_ruca_fix.py (2-pass idempotent)..."
python3 "$SCRIPT_DIR/apply_f46_01_ruca_fix.py" \
    --inject-ruca "$WORK/ruca/inject_ruca.c" \
    --selftest "$WORK/ruca/ruca_selftest.c"

# Second pass MUST be a strict 0-edit no-op
python3 "$SCRIPT_DIR/apply_f46_01_ruca_fix.py" \
    --check \
    --inject-ruca "$WORK/ruca/inject_ruca.c" \
    --selftest "$WORK/ruca/ruca_selftest.c" | grep -q "0 edit(s)"

# Security marker & forbidden-string audit
grep -q "F42_09_RUCA_EPERM_STRICT" "$WORK/ruca/inject_ruca.c"
grep -q "VAYU_RUCA_MODE_STRICT_RU" "$WORK/ruca/inject_ruca.c"
grep -q "F46_01_RUCA_I27_EVAL_FIX" "$WORK/ruca/inject_ruca.c"
grep -q "vayu_ruca_verify_chain_f46" "$WORK/ruca/inject_ruca.c"
grep -q "SecKeyVerifySignature" "$WORK/ruca/inject_ruca.c"
for bad in ".mobileconfig" "TrustStore.sqlite3" "/trustd/" "/Keychains/"; do
    if grep -q "$bad" "$WORK/ruca/inject_ruca.c"; then
        echo "ERROR: forbidden global trust reference '$bad' found!" >&2
        exit 1
    fi
done

echo ""
echo "[2/3] Compiling libhakios.ruca.f46.i27.dylib..."
"$CLANG" "${ARCH_FLAGS[@]}" \
    -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
    -dynamiclib \
    -Wl,-install_name,/private/bootstrap/lib/libhakios.ruca.dylib \
    -I"$WORK/ruca" \
    "$WORK/ruca/inject_ruca.c" \
    -framework CoreFoundation -framework Security \
    -o "$OUT_DIR/libhakios.ruca.f46.i27.dylib"

codesign -f -s - "$OUT_DIR/libhakios.ruca.f46.i27.dylib"
verify_arm64e_pac0 "$OUT_DIR/libhakios.ruca.f46.i27.dylib" "libhakios.ruca.f46.i27.dylib"
if ! otool -l "$OUT_DIR/libhakios.ruca.f46.i27.dylib" | grep -q "__interpose"; then
    echo "ERROR: libhakios.ruca.f46.i27.dylib missing __DATA,__interpose section!" >&2
    exit 1
fi
echo "  [VERIFIED] libhakios.ruca.f46.i27.dylib: __DATA,__interpose section present"

echo ""
echo "[3/3] Compiling ruca_selftest.f46.i27..."
"$CLANG" "${ARCH_FLAGS[@]}" \
    -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
    -I"$WORK/ruca" \
    "$WORK/ruca/ruca_selftest.c" \
    -framework CoreFoundation -framework Security \
    -o "$OUT_DIR/ruca_selftest.f46.i27"

codesign -f -s - "$OUT_DIR/ruca_selftest.f46.i27"
verify_arm64e_pac0 "$OUT_DIR/ruca_selftest.f46.i27" "ruca_selftest.f46.i27"

if [[ "$HOST_SMOKE" == "1" ]]; then
    echo ""
    echo "[HOST-SMOKE] Running live macOS 27 Layer-1 + Layer-3 DYLD_INSERT_LIBRARIES verification..."
    mkdir -p "$WORK/smoke"
    cp "$WORK/ruca/"*.h "$WORK/smoke/"
    cp "$WORK/ruca/inject_ruca.c" "$WORK/smoke/inject_ruca_host.c"
    cp "$WORK/ruca/ruca_selftest.c" "$WORK/smoke/ruca_selftest_host.c"

    # Extract test leaf & sub DER from headers (100% offline, deterministic!)
    python3 - "$SCRIPT_DIR/f46_test_nspk_leaf_der.h" "$SCRIPT_DIR/ruca_sub_der.h" "$WORK/smoke" <<'PYEOF'
import re, sys
from pathlib import Path
def dump_hdr(hdr_path, out_path):
    txt = Path(hdr_path).read_text()
    body = txt.split("{", 1)[1].rsplit("}", 1)[0]
    vals = [int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", body)]
    Path(out_path).write_bytes(bytes(vals))
dump_hdr(sys.argv[1], f"{sys.argv[3]}/nspk_1.der")
dump_hdr(sys.argv[2], f"{sys.argv[3]}/nspk_2.der")
PYEOF

    python3 - "$WORK/smoke/inject_ruca_host.c" "$WORK/smoke/ruca_selftest_host.c" "$WORK/smoke" <<'PYEOF'
import sys
from pathlib import Path
inj = Path(sys.argv[1]).read_text()
inj = inj.replace('g_ruca_enabled = (int)bootarg_mode("vayu_ruca_scoped");', 'g_ruca_enabled = 2;')
inj = inj.replace('static uint32_t\nbootarg_mode(', '__attribute__((unused)) static uint32_t\nbootarg_mode(')
Path(sys.argv[1]).write_text(inj)

st = Path(sys.argv[2]).read_text()
st = st.replace("/private/bootstrap/etc/certs/ru-selftest/nspk_1.der", f"{sys.argv[3]}/nspk_1.der")
st = st.replace("/private/bootstrap/etc/certs/ru-selftest/nspk_2.der", f"{sys.argv[3]}/nspk_2.der")
Path(sys.argv[2]).write_text(st)
PYEOF

    clang -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -DF46_ALLOW_TEST_FORCE_LAYER3 \
        -dynamiclib -I"$WORK/smoke" "$WORK/smoke/inject_ruca_host.c" \
        -framework CoreFoundation -framework Security -o "$WORK/smoke/libruca_host.dylib"
    clang -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
        -I"$WORK/smoke" "$WORK/smoke/ruca_selftest_host.c" \
        -framework CoreFoundation -framework Security -o "$WORK/smoke/ruca_selftest_host"

    echo "  --- Smoke 1: Layer 1 (native fresh SecTrust, offline) ---"
    DYLD_INSERT_LIBRARIES="$WORK/smoke/libruca_host.dylib" "$WORK/smoke/ruca_selftest_host"
    echo "  --- Smoke 2: Layer 3 (in-process X.509 + SecKeyVerifySignature fallback) ---"
    F46_FORCE_LAYER3_TEST=1 DYLD_INSERT_LIBRARIES="$WORK/smoke/libruca_host.dylib" "$WORK/smoke/ruca_selftest_host"
fi

echo ""
echo "=== F46-01 arm64e RUCA build COMPLETE ==="
ls -lh "$OUT_DIR/libhakios.ruca.f46.i27.dylib" "$OUT_DIR/ruca_selftest.f46.i27"

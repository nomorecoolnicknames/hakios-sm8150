#!/usr/bin/env bash
# build_f46_16_ruca_all.sh -- Self-contained macbuild builder for Track F46-16
# (Hardened RUCA v3 for BOTH iOS 27 arm64e pac=0 AND iOS 16.5 arm64 16K CS_ADHOC).
#
# Builds & verifies fresh artifacts in an isolated mktemp scratch directory WITHOUT
# mutating any live source trees:
#   1. libhakios.ruca.f46.i27.dylib  (arm64e, -fno-ptrauth-returns/calls/intrinsics,
#                                     pac_ret=0, pac_text=0, 16K CS_ADHOC, __DATA,__interpose)
#   2. ruca_selftest.f46.i27         (arm64e, pac_ret=0, pac_text=0, 16K CS_ADHOC)
#   3. libhakios.ruca.f46.i16.dylib  (arm64, minos=16.5, 16K CS_ADHOC,
#                                     install_name=/redwood/lib/libhakios.ruca.dylib, __DATA,__interpose)
#   4. ruca_selftest.f46.i16         (arm64, minos=16.5, 16K CS_ADHOC)
#
# Optional --host-smoke compiles scratch macOS host binaries and runs live verification:
#   - Smoke 1: Layer 1 (native fresh SecTrustRef, offline) -> 10/10 PASS
#   - Smoke 2: Layer 3 (in-process X.509 + Apple CoreCrypto SecKeyVerifySignature) -> 10/10 PASS
#   - Smoke 3: Live Revoked (-67820), TrustSettingDeny (-67654), kSecTrustResultDeny (3),
#              and OCSPBadResponse (-67630) rejection tests for BOTH Pass-1 and Layer-1 -> ALL PASS!
#
# Usage (on macbuild):
#   bash build_f46_16_ruca_all.sh \
#       [--ruca-src ~/hakios-build/f43-work/ruca-src] \
#       [--out ~/hakios-build/f46-work/f46_16_out] \
#       [--host-smoke]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

RUCA_SRC="${RUCA_SRC:-}"
OUT_DIR="${OUT_DIR:-$HOME/hakios-build/f46-work/f46_16_out}"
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
    echo "ERROR: build_f46_16_ruca_all.sh must be run on macbuild (Darwin / Xcode iPhoneOS SDK)." >&2
    exit 1
fi

CLANG="$(xcrun --sdk iphoneos --find clang)"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
I27_FLAGS=(-arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics "-miphoneos-version-min=${MIN_IOS}" -isysroot "$SDK")
I16_FLAGS=(-arch arm64 "-miphoneos-version-min=${MIN_IOS}" -isysroot "$SDK")

echo "=== F46-16 Hardened RUCA v3 Build (iOS 27 arm64e pac=0 + iOS 16.5 arm64 16K CS_ADHOC) ==="
echo "  clang:   $CLANG"
echo "  sdk:     $SDK"
echo "  out_dir: $OUT_DIR"

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/f46_16_ruca_build.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

verify_macho() {
    local bin="$1"
    local label="$2"
    local expect_arch="$3"
    local expect_install_name="${4:-}"

    local hdr
    hdr="$(otool -hv "$bin")"
    if [[ "$expect_arch" == "arm64e" ]]; then
        if ! grep -q "ARM64" <<<"$hdr" || ! grep -qE "[[:space:]]E[[:space:]]" <<<"$hdr"; then
            echo "ERROR: $label ($bin) is NOT arm64e!" >&2
            echo "$hdr" >&2
            exit 1
        fi
    else
        if ! grep -q "ARM64" <<<"$hdr" || ! grep -qE "[[:space:]]ALL[[:space:]]" <<<"$hdr"; then
            echo "ERROR: $label ($bin) is NOT arm64 (ALL)!" >&2
            echo "$hdr" >&2
            exit 1
        fi
    fi

    local pac_ret pac_text
    pac_ret="$(otool -tv "$bin" | grep -cE '\b(pacibsp|autibsp|retab|pacib|autib)\b' || true)"
    if [[ "$pac_ret" != "0" ]]; then
        echo "ERROR: $label ($bin) has pac_ret=$pac_ret (expected 0!)" >&2
        exit 1
    fi
    pac_text="$(otool -tv "$bin" | grep -cE '\b(pac|aut|blra|braa|brab|retaa|retab|xpac)' || true)"
    if [[ "$pac_text" != "0" ]]; then
        echo "ERROR: $label ($bin) has pac_text=$pac_text PAC instructions in __text (expected 0!)" >&2
        exit 1
    fi

    codesign --verify --strict "$bin"

    # Verify 16K CS_ADHOC CodeDirectory (flags=0x2, pageSize=1<<14=16384) and optional install_name
    python3 - "$bin" "$expect_install_name" <<'PYEOF'
import struct, sys
p, exp_id = sys.argv[1], sys.argv[2]
d = open(p, "rb").read()
magic, cputype, cpusub, ft, ncmds, sizeofcmds, flags, res = struct.unpack_from("<IIIIIIII", d, 0)
off = 32
found_cs = False
found_id = None
found_interpose = False
for _ in range(ncmds):
    cmd, cmdsize = struct.unpack_from("<II", d, off)
    if cmd == 0x0d:  # LC_ID_DYLIB
        noff = struct.unpack_from("<I", d, off + 8)[0]
        found_id = d[off + noff : off + cmdsize].split(b"\x00", 1)[0].decode()
    elif cmd == 0x19:  # LC_SEGMENT_64
        nsects = struct.unpack_from("<I", d, off + 64)[0]
        soff = off + 72
        for _s in range(nsects):
            sname = d[soff : soff + 16].split(b"\x00", 1)[0].decode(errors="ignore")
            if sname == "__interpose":
                found_interpose = True
            soff += 80
    elif cmd == 0x1d:  # LC_CODE_SIGNATURE
        doff, dsize = struct.unpack_from("<II", d, off + 8)
        sb_magic, sb_len, sb_cnt = struct.unpack_from(">III", d, doff)
        for i in range(sb_cnt):
            stype, soff = struct.unpack_from(">II", d, doff + 12 + i * 8)
            if stype == 0:
                cmagic, clen, cver, cflags, h_off, id_off, nspec, ncode, cl, hsize, htype, plat2, psize = struct.unpack_from(
                    ">IIIIIIIIIbbbb", d, doff + soff
                )
                if (1 << psize) != 16384 or (cflags & 0x2) == 0:
                    raise SystemExit(f"ERROR: {p} CodeDir not 16K CS_ADHOC (flags={hex(cflags)}, page={1<<psize})")
                found_cs = True
    off += cmdsize
if not found_cs:
    raise SystemExit(f"ERROR: {p} missing LC_CODE_SIGNATURE CodeDirectory")
if exp_id:
    if found_id != exp_id:
        raise SystemExit(f"ERROR: {p} install_name={found_id!r} != {exp_id!r}")
    if not found_interpose:
        raise SystemExit(f"ERROR: {p} missing __DATA,__interpose section")
PYEOF

    local sz sha
    sz="$(stat -f%z "$bin")"
    sha="$(shasum -a 256 "$bin" | awk '{print substr($1,1,16)}')"
    echo "  [VERIFIED] $label: arch=$expect_arch, pac_ret=0, pac_text=0, 16K CS_ADHOC=OK, codesign=OK, size=${sz} B, sha256=${sha}..."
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
echo "[1/5] Patching scratch copies with apply_f46_16_ruca_hardening.py (2-pass idempotent)..."
python3 "$SCRIPT_DIR/apply_f46_16_ruca_hardening.py" \
    --inject-ruca "$WORK/ruca/inject_ruca.c" \
    --selftest "$WORK/ruca/ruca_selftest.c"

# Second pass MUST be a strict 0-edit no-op
python3 "$SCRIPT_DIR/apply_f46_16_ruca_hardening.py" \
    --check \
    --inject-ruca "$WORK/ruca/inject_ruca.c" \
    --selftest "$WORK/ruca/ruca_selftest.c" | grep -q "0 edit(s)"

# Security marker & forbidden-string audit
for req in \
    "F42_09_RUCA_EPERM_STRICT" \
    "VAYU_RUCA_MODE_STRICT_RU" \
    "F46_16_SECBASE_STATIC_ASSERTS" \
    "F46_16_RUCA_LOAD_ANCHORS" \
    "F46_16_RUCA_HARDENED_V3" \
    "O_RDONLY | O_CLOEXEC" \
    "ruca_read_full_exact" \
    "vayu_ruca_f46_pass1_allows_retry" \
    "vayu_ruca_f46_should_run_inproc_fallback" \
    "SecKeyVerifySignature"; do
    grep -q "$req" "$WORK/ruca/inject_ruca.c"
done
for bad in ".mobileconfig" "TrustStore.sqlite3" "/trustd/" "/Keychains/"; do
    if grep -q "$bad" "$WORK/ruca/inject_ruca.c"; then
        echo "ERROR: forbidden global trust reference '$bad' found!" >&2
        exit 1
    fi
done

echo ""
echo "[2/5] Compiling iOS 27 arm64e libhakios.ruca.f46.i27.dylib..."
"$CLANG" "${I27_FLAGS[@]}" \
    -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
    -dynamiclib \
    -Wl,-install_name,/private/bootstrap/lib/libhakios.ruca.dylib \
    -I"$WORK/ruca" \
    "$WORK/ruca/inject_ruca.c" \
    -framework CoreFoundation -framework Security \
    -o "$OUT_DIR/libhakios.ruca.f46.i27.dylib"

codesign -f -s - "$OUT_DIR/libhakios.ruca.f46.i27.dylib"
verify_macho "$OUT_DIR/libhakios.ruca.f46.i27.dylib" "libhakios.ruca.f46.i27.dylib" "arm64e" "/private/bootstrap/lib/libhakios.ruca.dylib"

echo ""
echo "[3/5] Compiling iOS 27 arm64e ruca_selftest.f46.i27..."
"$CLANG" "${I27_FLAGS[@]}" \
    -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
    -I"$WORK/ruca" \
    "$WORK/ruca/ruca_selftest.c" \
    -framework CoreFoundation -framework Security \
    -o "$OUT_DIR/ruca_selftest.f46.i27"

codesign -f -s - "$OUT_DIR/ruca_selftest.f46.i27"
verify_macho "$OUT_DIR/ruca_selftest.f46.i27" "ruca_selftest.f46.i27" "arm64e"

echo ""
echo "[4/5] Compiling iOS 16.5 arm64 (16K CS_ADHOC) libhakios.ruca.f46.i16.dylib..."
"$CLANG" "${I16_FLAGS[@]}" \
    -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
    -dynamiclib \
    -Wl,-install_name,/redwood/lib/libhakios.ruca.dylib \
    -I"$WORK/ruca" \
    "$WORK/ruca/inject_ruca.c" \
    -framework CoreFoundation -framework Security \
    -o "$OUT_DIR/libhakios.ruca.f46.i16.dylib"

codesign -f -s - "$OUT_DIR/libhakios.ruca.f46.i16.dylib"
verify_macho "$OUT_DIR/libhakios.ruca.f46.i16.dylib" "libhakios.ruca.f46.i16.dylib" "arm64" "/redwood/lib/libhakios.ruca.dylib"

echo ""
echo "[5/5] Compiling iOS 16.5 arm64 (16K CS_ADHOC) ruca_selftest.f46.i16..."
"$CLANG" "${I16_FLAGS[@]}" \
    -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
    -I"$WORK/ruca" \
    "$WORK/ruca/ruca_selftest.c" \
    -framework CoreFoundation -framework Security \
    -o "$OUT_DIR/ruca_selftest.f46.i16"

codesign -f -s - "$OUT_DIR/ruca_selftest.f46.i16"
verify_macho "$OUT_DIR/ruca_selftest.f46.i16" "ruca_selftest.f46.i16" "arm64"

if [[ "$HOST_SMOKE" == "1" ]]; then
    echo ""
    echo "[HOST-SMOKE] Running live macOS 27 Layer-1 + Layer-3 + Revoked/Deny DYLD_INSERT_LIBRARIES suite..."
    mkdir -p "$WORK/smoke"
    cp "$WORK/ruca/"*.h "$WORK/smoke/"
    cp "$WORK/ruca/inject_ruca.c" "$WORK/smoke/inject_ruca_host.c"
    cp "$WORK/ruca/ruca_selftest.c" "$WORK/smoke/ruca_selftest_host.c"

    # Extract test leaf & sub DER from headers (100% offline, deterministic)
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

    echo "  --- Smoke 1: Layer 1 (native fresh SecTrustRef, offline) ---"
    DYLD_INSERT_LIBRARIES="$WORK/smoke/libruca_host.dylib" "$WORK/smoke/ruca_selftest_host"

    echo "  --- Smoke 2: Layer 3 (in-process X.509 + SecKeyVerifySignature fallback) ---"
    F46_FORCE_LAYER3_TEST=1 DYLD_INSERT_LIBRARIES="$WORK/smoke/libruca_host.dylib" "$WORK/smoke/ruca_selftest_host"

    echo "  --- Smoke 3: Live Revoked (-67820) & Explicit Deny (-67654 / kSecTrustResultDeny) Rejection Tests ---"
    # Build tiny 1-shot qr.nspk.ru verifier that expects REJECT (0) when revoked/denied
    cat > "$WORK/smoke/ruca_revoke_smoke.c" <<'CEOF'
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static SecCertificateRef load_der(const char *p) {
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return NULL; }
    uint8_t *b = malloc((size_t)st.st_size);
    if (!b || read(fd, b, (size_t)st.st_size) != st.st_size) { free(b); close(fd); return NULL; }
    close(fd);
    CFDataRef d = CFDataCreate(kCFAllocatorDefault, b, (CFIndex)st.st_size);
    free(b);
    SecCertificateRef c = SecCertificateCreateWithData(kCFAllocatorDefault, d);
    CFRelease(d);
    return c;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    SecCertificateRef leaf = load_der(argv[1]);
    SecCertificateRef sub  = load_der(argv[2]);
    if (!leaf || !sub) return 2;
    const void *arr[2] = { leaf, sub };
    CFArrayRef chain = CFArrayCreate(kCFAllocatorDefault, arr, 2, &kCFTypeArrayCallBacks);
    SecPolicyRef pol = SecPolicyCreateSSL(true, CFSTR("qr.nspk.ru"));
    SecTrustRef trust = NULL;
    if (SecTrustCreateWithCertificates(chain, pol, &trust) != errSecSuccess || !trust) return 2;
    CFDateRef vdate = CFDateCreate(kCFAllocatorDefault, 819072000.0);
    if (vdate) { SecTrustSetVerifyDate(trust, vdate); CFRelease(vdate); }
    CFErrorRef err = NULL;
    bool ok = SecTrustEvaluateWithError(trust, &err);
    if (err) CFRelease(err);
    CFRelease(trust);
    CFRelease(pol);
    CFRelease(chain);
    CFRelease(leaf);
    CFRelease(sub);
    printf("qr.nspk.ru_eval=%d\n", ok ? 1 : 0);
    return ok ? 1 : 0; /* expect REJECT (0) -> exit 0 */
}
CEOF
    clang -O2 -Wall -Wextra -Werror "$WORK/smoke/ruca_revoke_smoke.c" \
        -framework CoreFoundation -framework Security -o "$WORK/smoke/ruca_revoke_smoke"

    run_rej_case() {
        local label="$1"
        shift
        local out
        if out="$(env "$@" DYLD_INSERT_LIBRARIES="$WORK/smoke/libruca_host.dylib" \
            "$WORK/smoke/ruca_revoke_smoke" "$WORK/smoke/nspk_1.der" "$WORK/smoke/nspk_2.der" 2>&1)"; then
            echo "    [PASS] $label -> REJECTED (got=0)"
        else
            echo "    [FAIL] $label -> UNEXPECTED ALLOW! output: $out" >&2
            exit 1
        fi
    }

    run_rej_case "Pass-1 errSecCertificateRevoked (-67820) blocks Layer 1+3" \
        F46_TEST_SIMULATE_PASS1_ERR=-67820
    run_rej_case "Pass-1 errSecCertificateRevoked (-67820) blocks forced Layer 3" \
        F46_FORCE_LAYER3_TEST=1 F46_TEST_SIMULATE_PASS1_ERR=-67820
    run_rej_case "Pass-1 errSecTrustSettingDeny (-67654) blocks Layer 1+3" \
        F46_TEST_SIMULATE_PASS1_ERR=-67654
    run_rej_case "Pass-1 errSecTrustSettingDeny (-67654) blocks forced Layer 3" \
        F46_FORCE_LAYER3_TEST=1 F46_TEST_SIMULATE_PASS1_ERR=-67654
    run_rej_case "Pass-1 kSecTrustResultDeny (3) blocks Layer 1+3" \
        F46_TEST_SIMULATE_PASS1_TR=3
    run_rej_case "Pass-1 kSecTrustResultDeny (3) blocks forced Layer 3" \
        F46_FORCE_LAYER3_TEST=1 F46_TEST_SIMULATE_PASS1_TR=3
    run_rej_case "Pass-1 errSecOCSPBadResponse (-67630) blocks forced Layer 3" \
        F46_FORCE_LAYER3_TEST=1 F46_TEST_SIMULATE_PASS1_ERR=-67630
    run_rej_case "Layer-1 errSecCertificateRevoked (-67820) blocks forced Layer 3" \
        F46_FORCE_LAYER3_TEST=1 F46_TEST_SIMULATE_RETRY_ERR=-67820
    run_rej_case "Layer-1 errSecTrustSettingDeny (-67654) blocks forced Layer 3" \
        F46_FORCE_LAYER3_TEST=1 F46_TEST_SIMULATE_RETRY_ERR=-67654
    run_rej_case "Layer-1 kSecTrustResultDeny (3) blocks forced Layer 3" \
        F46_FORCE_LAYER3_TEST=1 F46_TEST_SIMULATE_RETRY_TR=3
    echo "  RUCA_REVOKE_DENY_SMOKE: 10/10 PASS"
fi

echo ""
echo "=== F46-16 Hardened RUCA v3 Build COMPLETE ==="
ls -lh "$OUT_DIR"/libhakios.ruca.f46.i27.dylib "$OUT_DIR"/ruca_selftest.f46.i27 \
       "$OUT_DIR"/libhakios.ruca.f46.i16.dylib "$OUT_DIR"/ruca_selftest.f46.i16

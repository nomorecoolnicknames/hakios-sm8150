#!/usr/bin/env bash
# build_f47_04_probe.sh -- Cross-OS build + strict Mach-O/PAC=0 gate for vayu_airdrop_probe
# (Track F47-04: iOS 16.5 arm64, iOS 27 arm64e pac=0, macOS 13.3 arm64).
#
# Usage:
#   bash build_f47_04_probe.sh --target i16   --out-dir /tmp/probe_out
#   bash build_f47_04_probe.sh --target mac13 --out-dir /tmp/probe_out
#   bash build_f47_04_probe.sh --target i27   --out-dir /tmp/probe_out   # on macbuild (Darwin)
#   bash build_f47_04_probe.sh --target all   --out-dir /tmp/probe_out   # builds targets supported on host
#
# Strict Gate on EVERY binary:
#   - Mach-O architecture exact match (arm64 for i16/mac13, arm64e for i27)
#   - LC_BUILD_VERSION platform exact match (IOS for i16/i27, MACOS for mac13)
#   - LC_CODE_SIGNATURE present (ad-hoc signed)
#   - Linked dylibs restricted strictly to libSystem.B.dylib + CoreFoundation.framework
#   - llvm-objdump -d: pac_ret == 0 AND pac_call == 0
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="${SRC:-$SCRIPT_DIR/vayu_airdrop_probe.c}"
TARGET="all"
OUT_DIR=""

I16_SDK="${I16_SDK:-${HOME}/theos/sdks/iPhoneOS16.5.sdk}"
MAC13_SDK="${MAC13_SDK:-/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk}"
I16_LD64="${I16_LD64:-/mnt/forge/vlad/hakios/legacy/xnu-deps/host/bin/ld64}"
MAC13_LD64="${MAC13_LD64:-/mnt/rb3/hakios-spill/f10-mac/ul/xnu-deps/host/bin/ld64}"
MIN_IOS="${MIN_IOS:-16.5}"
MIN_MACOS="${MIN_MACOS:-13.3}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --target)   TARGET="$2"; shift 2 ;;
        --out-dir)  OUT_DIR="$2"; shift 2 ;;
        --src)      SRC="$2"; shift 2 ;;
        -h|--help)  sed -n '2,18p' "$0"; exit 0 ;;
        *)          echo "ERROR: unknown argument: $1" >&2; exit 2 ;;
    esac
done

if [[ ! -f "$SRC" ]]; then
    echo "ERROR: source not found: $SRC" >&2
    exit 1
fi

HOST_OS="$(uname -s)"
CLEAN_TMP=0
if [[ -z "$OUT_DIR" ]]; then
    OUT_DIR="$(mktemp -d "${TMPDIR:-/tmp}/f47_04_probe_build.XXXXXX")"
    CLEAN_TMP=1
else
    mkdir -p "$OUT_DIR"
fi
cleanup() {
    if [[ "$CLEAN_TMP" == "1" ]]; then
        rm -rf "$OUT_DIR"
    fi
}
trap cleanup EXIT

find_objdump() {
    if [[ "$HOST_OS" == "Darwin" ]]; then
        xcrun --find llvm-objdump
    else
        command -v llvm-objdump
    fi
}
OBJDUMP="${OBJDUMP:-$(find_objdump)}"

PAC_RET_RE='\b(pacibsp|paciasp|pacib|pacia|pacibz|paciaz|pacib1716|pacia1716|autibsp|autiasp|autib|autia|autibz|autiaz|autib1716|autia1716|retab|retaa)\b'
PAC_CALL_RE='\b(blraa|blrab|blraaz|blrabz|braa|brab|braaz|brabz|pacda|pacdb|pacdza|pacdzb|autda|autdb|autdza|autdzb|pacga|xpaci|xpacd|xpaclri|ldraa|ldrab|eretaa|eretab)\b'

verify_binary() {
    local bin="$1"
    local expect_arch="$2"
    local expect_plat="$3"

    echo "--- Verifying $bin (expect arch=$expect_arch platform=$expect_plat) ---"
    local hdrs
    hdrs="$("$OBJDUMP" --macho --private-headers "$bin")"

    if [[ "$expect_arch" == "arm64e" ]]; then
        echo "$hdrs" | grep -q -E "ARM64[[:space:]]+E\b|ARM64.*ARM64E|subtype.*0x80000002|cpusubtype.*2" || {
            echo "FAIL: $bin is not arm64e" >&2
            echo "$hdrs" | head -n 15 >&2
            return 1
        }
    else
        echo "$hdrs" | grep -q -E "ARM64[[:space:]]+ALL\b|cputype.*16777228" || {
            echo "FAIL: $bin is not arm64" >&2
            echo "$hdrs" | head -n 15 >&2
            return 1
        }
        if echo "$hdrs" | grep -q -E "ARM64[[:space:]]+E\b|ARM64E"; then
            echo "FAIL: $bin unexpectedly has ARM64E subtype" >&2
            return 1
        fi
    fi

    echo "$hdrs" | grep -q -i -E "platform[[:space:]]+${expect_plat}\b|platform[[:space:]]+$( [[ "$expect_plat" == "MACOS" ]] && echo 1 || echo 2 )\b" || {
        echo "FAIL: $bin does not match expected platform $expect_plat" >&2
        echo "$hdrs" | grep -A 6 "LC_BUILD_VERSION" >&2 || true
        return 1
    }

    echo "$hdrs" | grep -q "LC_CODE_SIGNATURE" || {
        echo "FAIL: $bin missing LC_CODE_SIGNATURE" >&2
        return 1
    }

    local dylibs
    dylibs="$("$OBJDUMP" --macho --dylibs-used "$bin" | tail -n +2)"
    local bad_dylibs
    bad_dylibs="$(echo "$dylibs" | grep -v -E 'libSystem\.B\.dylib|CoreFoundation\.framework|^[[:space:]]*$' || true)"
    if [[ -n "$bad_dylibs" ]]; then
        echo "FAIL: $bin links unexpected dylibs:" >&2
        echo "$bad_dylibs" >&2
        return 1
    fi

    local disasm
    disasm="$("$OBJDUMP" --macho -d --section=__TEXT,__text "$bin")"
    local pac_ret pac_call
    pac_ret="$(echo "$disasm" | grep -E -c "$PAC_RET_RE" || true)"
    pac_call="$(echo "$disasm" | grep -E -c "$PAC_CALL_RE" || true)"
    local stub_pac="0"
    if [[ "$expect_arch" != "arm64e" ]]; then
        stub_pac="$("$OBJDUMP" --macho -d "$bin" | grep -E -c "$PAC_RET_RE|$PAC_CALL_RE" || true)"
    fi
    echo "  size=$(stat -c%s "$bin" 2>/dev/null || stat -f%z "$bin") B  text_pac_ret=${pac_ret}  text_pac_call=${pac_call}"
    if [[ "$pac_ret" != "0" || "$pac_call" != "0" ]]; then
        echo "FAIL: $bin __TEXT,__text contains PAC instructions (pac_ret=$pac_ret pac_call=$pac_call)" >&2
        return 1
    fi
    if [[ "$expect_arch" != "arm64e" && "$stub_pac" != "0" ]]; then
        echo "FAIL: non-arm64e binary $bin contains PAC instructions ($stub_pac)" >&2
        return 1
    fi
    if [[ "$HOST_OS" == "Darwin" ]]; then
        codesign --verify --strict "$bin"
        local otool_dis o_ret o_call
        otool_dis="$(otool -tV "$bin")"
        o_ret="$(echo "$otool_dis" | grep -E -c "$PAC_RET_RE" || true)"
        o_call="$(echo "$otool_dis" | grep -E -c "$PAC_CALL_RE" || true)"
        if [[ "$o_ret" != "0" || "$o_call" != "0" ]]; then
            echo "FAIL: otool -tV detected PAC instructions (ret=$o_ret call=$o_call)" >&2
            return 1
        fi
        echo "  codesign=PASS  otool_pac_ret=0  otool_pac_call=0"
    fi
    echo "  PASS: $bin"
}

build_i16() {
    local out="$OUT_DIR/vayu_airdrop_probe.i16"
    echo "=== Building i16 (arm64) -> $out ==="
    if [[ "$HOST_OS" == "Darwin" ]]; then
        local sdk clang_bin
        sdk="$(xcrun --sdk iphoneos --show-sdk-path)"
        clang_bin="$(xcrun --sdk iphoneos --find clang)"
        "$clang_bin" -arch arm64 -miphoneos-version-min="$MIN_IOS" -isysroot "$sdk" \
            -std=c11 -O2 -Wall -Wextra -Werror \
            -framework CoreFoundation -o "$out" "$SRC"
        codesign --force --sign - "$out"
    else
        [[ -d "$I16_SDK" ]] || { echo "ERROR: I16_SDK missing: $I16_SDK" >&2; return 1; }
        [[ -x "$I16_LD64" ]] || { echo "ERROR: I16_LD64 missing: $I16_LD64" >&2; return 1; }
        clang -target "arm64-apple-ios${MIN_IOS}" --ld-path="$I16_LD64" \
            -arch arm64 -isysroot "$I16_SDK" \
            -std=c11 -O2 -Wall -Wextra -Werror \
            -Wl,-adhoc_codesign -framework CoreFoundation -o "$out" "$SRC"
    fi
    verify_binary "$out" "arm64" "IOS"
}

build_mac13() {
    local out="$OUT_DIR/vayu_airdrop_probe.mac13"
    echo "=== Building mac13 (arm64) -> $out ==="
    if [[ "$HOST_OS" == "Darwin" ]]; then
        local sdk clang_bin
        sdk="$(xcrun --sdk macosx --show-sdk-path)"
        clang_bin="$(xcrun --sdk macosx --find clang)"
        "$clang_bin" -arch arm64 -mmacosx-version-min="$MIN_MACOS" -isysroot "$sdk" \
            -std=c11 -O2 -Wall -Wextra -Werror \
            -framework CoreFoundation -o "$out" "$SRC"
        codesign --force --sign - "$out"
    else
        [[ -d "$MAC13_SDK" ]] || { echo "ERROR: MAC13_SDK missing: $MAC13_SDK" >&2; return 1; }
        [[ -x "$MAC13_LD64" ]] || { echo "ERROR: MAC13_LD64 missing: $MAC13_LD64" >&2; return 1; }
        clang -target "arm64-apple-macos${MIN_MACOS}" --ld-path="$MAC13_LD64" \
            -arch arm64 -isysroot "$MAC13_SDK" \
            -std=c11 -O2 -Wall -Wextra -Werror \
            -Wl,-adhoc_codesign -framework CoreFoundation -o "$out" "$SRC"
    fi
    verify_binary "$out" "arm64" "MACOS"
}

build_i27() {
    local out="$OUT_DIR/vayu_airdrop_probe.i27"
    echo "=== Building i27 (arm64e pac_ret=0 pac_call=0) -> $out ==="
    if [[ "$HOST_OS" != "Darwin" ]]; then
        echo "ERROR: i27 arm64e target requires macbuild (Darwin Xcode SDK)" >&2
        return 1
    fi
    local sdk clang_bin
    sdk="$(xcrun --sdk iphoneos --show-sdk-path)"
    clang_bin="$(xcrun --sdk iphoneos --find clang)"
    "$clang_bin" -arch arm64e \
        -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics \
        -miphoneos-version-min="$MIN_IOS" -isysroot "$sdk" \
        -std=c11 -O2 -Wall -Wextra -Werror \
        -framework CoreFoundation -o "$out" "$SRC"
    codesign --force --sign - "$out"
    verify_binary "$out" "arm64e" "IOS"
}

case "$TARGET" in
    i16)   build_i16 ;;
    mac13) build_mac13 ;;
    i27)   build_i27 ;;
    all)
        if [[ "$HOST_OS" == "Darwin" ]]; then
            build_i27
            build_i16
            build_mac13
        else
            build_i16
            build_mac13
        fi
        ;;
    *)
        echo "ERROR: unknown target '$TARGET' (expected i16|i27|mac13|all)" >&2
        exit 2
        ;;
esac

echo "=== ALL REQUESTED F47-04 PROBE BUILDS VERIFIED ==="

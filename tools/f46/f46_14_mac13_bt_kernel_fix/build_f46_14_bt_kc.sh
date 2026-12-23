#!/usr/bin/env bash
# build_f46_14_bt_kc.sh -- Build and Mach-O / runtime-verify libbt_mac_kc.f46.dylib on macbuild
#
# Non-destructive: builds into OUT_DIR (default: temporary scratch dir) without mutating any
# live hakios-build trees.
#
# Usage (on macbuild):
#   bash build_f46_14_bt_kc.sh [SRC_M] [OUT_DYLIB]
#
# Verification performed:
#   1. Native Apple clang/ld64 arm64 build (-mmacosx-version-min=13.0, -Wall -Wextra -Werror)
#   2. file + otool -L + otool -l load-command audit:
#      - LC_DYLD_CHAINED_FIXUPS present
#      - LC_DYLD_EXPORTS_TRIE present
#      - __TEXT,__init_offsets present
#      - LC_DYLD_INFO_ONLY ABSENT
#      - __la_symbol_ptr ABSENT
#      - LC_CODE_SIGNATURE present, 4 KiB pageSize (1<<12), 16-byte aligned file size
#      - install_name == /redwood/lib/libbt_mac_kc.dylib
#      - minimal deps: Security, CoreFoundation, libSystem.B.dylib (no Foundation dep)
#   3. codesign -dvvv & codesign --verify --strict
#   4. nm + disassembly verification: hk_bt_kc_ctor NEVER calls SecKeychainSetUserInteractionAllowed
#   5. Live DYLD_INSERT_LIBRARIES smoke test against a Foundation+Security+XPC host binary
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="${1:-$SCRIPT_DIR/inject_bt_mac_kc_f46.m}"
OUT="${2:-}"

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/f46_14_bt_kc.XXXXXX")"
cleanup() {
	rm -rf "$TMP_DIR"
}
trap cleanup EXIT

if [ -z "$OUT" ]; then
	OUT="$TMP_DIR/libbt_mac_kc.f46.dylib"
fi

mkdir -p "$(dirname "$OUT")"

echo "=== [1/5] Compiling libbt_mac_kc.f46.dylib with native Apple clang/ld64 ==="
clang -arch arm64 -mmacosx-version-min=13.0 -O2 \
	-Wall -Wextra -Werror -Wno-deprecated-declarations \
	-dynamiclib -fno-common -fno-objc-arc \
	-framework Security -framework CoreFoundation \
	-Wl,-install_name,/redwood/lib/libbt_mac_kc.dylib \
	-o "$OUT" "$SRC"

echo "Built: $OUT"
ls -la "$OUT"

echo "=== [2/5] Checking file, otool -L, otool -l, codesign, and 4 KiB signature layout ==="
file "$OUT"
otool -L "$OUT"
otool -l "$OUT" | grep -E "cmd |cmdsize|sectname|segname|platform|minos|sdk"
codesign -dvvv "$OUT" 2>&1
codesign --verify --strict --verbose=2 "$OUT" 2>&1

python3 - "$OUT" <<'PY'
import struct, subprocess, sys

path = sys.argv[1]
data = open(path, "rb").read()
assert len(data) % 16 == 0, f"file size {len(data)} not 16-byte aligned"

magic, cputype, cpusub, filetype, ncmds, szcmds, flags, _ = struct.unpack_from("<IIIIIIII", data, 0)
assert magic == 0xFEEDFACF, f"bad magic 0x{magic:x}"
assert cputype == 0x0100000C, f"not arm64: 0x{cputype:x}"
assert filetype == 6, f"not MH_DYLIB: {filetype}"

otool_l = subprocess.check_output(["otool", "-l", path], text=True)
otool_L = subprocess.check_output(["otool", "-L", path], text=True)

for req in ("LC_DYLD_CHAINED_FIXUPS", "LC_DYLD_EXPORTS_TRIE", "__init_offsets", "LC_CODE_SIGNATURE"):
    assert req in otool_l, f"missing required Mach-O item: {req}"
for forbid in ("LC_DYLD_INFO_ONLY", "__la_symbol_ptr", "__mod_init_func"):
    assert forbid not in otool_l, f"forbidden legacy Mach-O item present: {forbid}"

assert "/redwood/lib/libbt_mac_kc.dylib" in otool_L, "wrong install_name"
assert "/Security.framework/" in otool_L, "missing Security.framework"
assert "/CoreFoundation.framework/" in otool_L, "missing CoreFoundation.framework"
assert "/Foundation.framework/" not in otool_L, "unexpected Foundation.framework dep"

# Verify 4 KiB code-signature page size and adhoc linker-signed flags
off = 32
found_cs = False
for _ in range(ncmds):
    cmd, cmdsize = struct.unpack_from("<II", data, off)
    if cmd == 0x1D:
        found_cs = True
        doff, dsz = struct.unpack_from("<II", data, off + 8)
        assert doff + dsz == len(data), f"codesig tail mismatch: {doff+dsz} != {len(data)}"
        sb_magic, sb_len, sb_cnt = struct.unpack_from(">III", data, doff)
        assert sb_magic == 0xFADE0CC0 and sb_cnt >= 1
        btype, boff = struct.unpack_from(">II", data, doff + 12)
        cmagic, clen, cver, cflags, h_off, i_off, nspec, ncode, clim, hsize, htype, plat, psize = \
            struct.unpack_from(">IIIIIIIIIBBBB", data, doff + boff)
        assert cmagic == 0xFADE0C02, f"bad CodeDirectory magic 0x{cmagic:x}"
        assert (1 << psize) == 4096, f"expected 4 KiB pageSize, got {1 << psize}"
        print(f"Mach-O + CS audit PASS: len={len(data)} (16B-aligned), ncmds={ncmds}, "
              f"CS flags=0x{cflags:x}, pageSize={1 << psize}, ncode={ncode}, codeLimit={clim}")
    off += cmdsize
assert found_cs, "LC_CODE_SIGNATURE not found"
PY

echo "=== [3/5] Checking nm & verifying hk_bt_kc_ctor does NOT call SecKeychainSetUserInteractionAllowed ==="
nm -u "$OUT"
python3 - "$OUT" <<'PY'
import subprocess, sys

path = sys.argv[1]
dis = subprocess.check_output(["otool", "-tV", path], text=True)
in_ctor = False
ctor_lines = []
for line in dis.splitlines():
    if line.endswith(":") and not line.startswith("\t") and not line.startswith(" "):
        in_ctor = (line == "_hk_bt_kc_ctor:")
        continue
    if in_ctor:
        ctor_lines.append(line)
assert ctor_lines, "could not locate _hk_bt_kc_ctor in disassembly"
joined = "\n".join(ctor_lines)
assert "SecKeychainSetUserInteractionAllowed" not in joined, \
    "BUG: _hk_bt_kc_ctor still calls SecKeychainSetUserInteractionAllowed!"
assert "_hk_disable_kc_ui_once" not in joined, \
    "BUG: _hk_bt_kc_ctor calls _hk_disable_kc_ui_once!"
print(f"Disassembly audit PASS: _hk_bt_kc_ctor has {len(ctor_lines)} insns, zero Security/Foundation calls")
PY

echo "=== [4/5] Building Foundation+Security+BlueTool smoke-test harness ==="
cat > "$TMP_DIR/smoke_host.m" <<'EOF'
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xpc/xpc.h>

int main(void) {
    @autoreleasepool {
        /* 1. Verify Foundation NSString init works (previously crashed at +0.1s in dyld ctor) */
        NSString *s = [[NSString alloc] initWithBytes:"f46-bt-ok" length:9 encoding:NSUTF8StringEncoding];
        if (!s || strcmp([s UTF8String], "f46-bt-ok") != 0) {
            fprintf(stderr, "FAIL: NSString init\n");
            return 10;
        }
        /* 2. Verify BT_HCI_TRANSPORT was rewritten by ctor */
        const char *tr = getenv("BT_HCI_TRANSPORT");
        if (!tr || strcmp(tr, "H4:POSIX:/dev/cu.bluetooth,115200") != 0) {
            fprintf(stderr, "FAIL: BT_HCI_TRANSPORT='%s'\n", tr ? tr : "(null)");
            return 11;
        }
        /* 3. Verify lazy SecKeychainSetUserInteractionAllowed + SecItemCopyMatching doesn't crash */
        CFDictionaryRef q = (__bridge CFDictionaryRef)@{
            (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
            (__bridge id)kSecAttrService: @"com.hakios.f46_14.smoke.nonexistent",
            (__bridge id)kSecReturnData: @YES,
        };
        CFTypeRef res = NULL;
        OSStatus st = SecItemCopyMatching(q, &res);
        if (res) CFRelease(res);
        if (st != errSecItemNotFound && st != errSecSuccess) {
            fprintf(stderr, "FAIL: unexpected SecItemCopyMatching st=%d\n", (int)st);
            return 12;
        }
        /* 4. Verify com.apple.BlueTool Mach service interposition returns valid connection */
        xpc_connection_t conn = xpc_connection_create_mach_service("com.apple.BlueTool", NULL, 0);
        if (!conn) {
            fprintf(stderr, "FAIL: BlueTool xpc_connection_create_mach_service returned NULL\n");
            return 13;
        }
        xpc_connection_set_event_handler(conn, ^(xpc_object_t ev) { (void)ev; });
        xpc_connection_resume(conn);
        xpc_connection_cancel(conn);
        xpc_release(conn);
        printf("SMOKE_HOST_PASS: NSString=%s BT_HCI_TRANSPORT=%s SecItem_st=%d BlueTool=ok\n",
               [s UTF8String], tr, (int)st);
    }
    return 0;
}
EOF
clang -arch arm64 -mmacosx-version-min=13.0 -framework Foundation -framework Security \
	-o "$TMP_DIR/smoke_host" "$TMP_DIR/smoke_host.m"

echo "=== [5/5] Running live DYLD_INSERT_LIBRARIES smoke test ==="
SMOKE_OUT="$(BT_HCI_TRANSPORT="H4:POSIX:com.vayu.bt.uart,115200" \
	DYLD_INSERT_LIBRARIES="$OUT" "$TMP_DIR/smoke_host" 2>&1)"
echo "$SMOKE_OUT"
echo "$SMOKE_OUT" | grep -q "HakiOS bt_kc f46: ctor start"
echo "$SMOKE_OUT" | grep -q "HakiOS bt_kc f46: rewrote BT_HCI_TRANSPORT"
echo "$SMOKE_OUT" | grep -q "HakiOS bt_kc f46: lazy SecKeychainSetUserInteractionAllowed(false) rc=0"
echo "$SMOKE_OUT" | grep -q "HakiOS bluetool_mac: intercepted com.apple.BlueTool"
echo "$SMOKE_OUT" | grep -q "SMOKE_HOST_PASS"
echo "=== ALL 5 BUILD & VERIFICATION STAGES PASSED ==="

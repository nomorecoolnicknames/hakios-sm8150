#!/usr/bin/env bash
# build_f47_07_i27_cam05x.sh: Ephemeral /tmp mac-host arm64e (pac_ret=0, pac_call=0) builder
# & verifier for Track F47-07 (iOS 27 Camera.app [0.5x | 1x] DualWide Zoom Pill + vayu-preboot).
#
# HARD SAFETY:
#   - 100% read-only against live ~/hakios-build trees (all edits/builds run inside mktemp /tmp dir).
#   - Cleans up all ephemeral /tmp directories automatically on EXIT!
#   - Enforces strict arm64e + pac_ret=0 + pac_call=0 + Apple codesign -f -s - (flags=0x2, SHA-256,
#     16K pages) on EVERY produced Mach-O binary!
#
# Usage:
#   - On mac-host (Darwin): bash build_f47_07_i27_cam05x.sh [--keep-out /tmp/dir]
#   - On Linux (dev-host): auto-streams bundle to mac-host:/tmp scratch via SSH and cleans up!
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MIN_IOS="${MIN_IOS:-16.5}"
OUT_DIR="${OUT_DIR:-}"

while [[ $# -gt 0 ]]; do
	case "$1" in
		--out)     OUT_DIR="$2"; shift 2 ;;
		--min-ios) MIN_IOS="$2"; shift 2 ;;
		-h|--help) sed -n '2,14p' "$0"; exit 0 ;;
		*) echo "ERROR: unknown arg: $1" >&2; exit 2 ;;
	esac
done

if [[ "$(uname -s)" != "Darwin" ]]; then
	echo "[f47-07] Non-Darwin host detected; streaming bundle to mac-host ephemeral /tmp scratch..."
	tar -czf - -C "$SCRIPT_DIR" \
	    vayu_cam27_05x_f47_logic.h \
	    vayu_libcam05x_i27_f47.m \
	    apply_f47_07_i27_cam05x.py \
	    build_f47_07_i27_cam05x.sh \
	    test_f47_07.c | \
	ssh -o BatchMode=yes "${MAC_HOST:?set MAC_HOST to the ssh name of a Mac with Xcode}" \
	    'set -euo pipefail; RDIR="$(mktemp -d /tmp/f47_07_mac_XXXXXX)"; trap "rm -rf \"$RDIR\"" EXIT; tar -xzf - -C "$RDIR"; bash "$RDIR/build_f47_07_i27_cam05x.sh"'
	exit 0
fi

CLANG="$(xcrun --sdk iphoneos --find clang)"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
SDK_VER="$(xcrun --sdk iphoneos --show-sdk-version)"
HAKIOS_BUILD="${HAKIOS_BUILD:-$HOME/hakios-build}"
PREBOOT_DIR="${PREBOOT_DIR:-$HAKIOS_BUILD/f43-work/f43_05_i27_ruca_miremote}"
PREBOOT_INC="${PREBOOT_INC:-$HAKIOS_BUILD/preboot_f36}"
BT39_INC="${BT39_INC:-$HAKIOS_BUILD/f39-work/m05_i27_about_bt}"

PAC0_FLAGS=(
	-arch arm64e
	-fno-ptrauth-returns
	-fno-ptrauth-calls
	-fno-ptrauth-intrinsics
	"-miphoneos-version-min=${MIN_IOS}"
	-isysroot "$SDK"
)

PAC_RET_RE='\b(pacibsp|paciasp|pacib|pacia|pacibz|paciaz|pacib1716|pacia1716|autibsp|autiasp|autib|autia|autibz|autiaz|autib1716|autia1716|retab|retaa)\b'
PAC_CALL_RE='\b(blraa|blrab|blraaz|blrabz|braa|brab|braaz|brabz|pacda|pacdb|pacdza|pacdzb|autda|autdb|autdza|autdzb|pacga|xpaci|xpacd|xpaclri|ldraa|ldrab|eretaa|eretab)\b'

WORK="$(mktemp -d /tmp/f47_07_build_XXXXXX)"
trap 'rm -rf "$WORK"' EXIT

if [[ -n "$OUT_DIR" ]]; then
	mkdir -p "$OUT_DIR"
	DEST="$OUT_DIR"
else
	DEST="$WORK/out"
	mkdir -p "$DEST"
fi

verify_arm64e_pac0_signed() {
	local bin="$1"
	local label="$2"
	local hdr disasm pac_ret pac_call cs_info sz

	hdr="$(otool -hv "$bin")"
	if ! grep -q "ARM64" <<<"$hdr" || ! grep -qE '[[:space:]]E[[:space:]]' <<<"$hdr"; then
		echo "ERROR: $label is NOT arm64e!" >&2
		echo "$hdr" >&2
		exit 1
	fi

	disasm="$(otool -tV "$bin")"
	pac_ret="$(grep -cE "$PAC_RET_RE" <<<"$disasm" || true)"
	pac_call="$(grep -cE "$PAC_CALL_RE" <<<"$disasm" || true)"
	if [[ "$pac_ret" != "0" || "$pac_call" != "0" ]]; then
		echo "ERROR: $label failed PAC=0 gate: pac_ret=$pac_ret pac_call=$pac_call" >&2
		grep -E "$PAC_RET_RE|$PAC_CALL_RE" <<<"$disasm" | head -n 20 >&2
		exit 1
	fi

	codesign --verify --strict "$bin"
	cs_info="$(codesign -dvvv "$bin" 2>&1)"
	if ! grep -q "flags=0x2(adhoc)" <<<"$cs_info"; then
		echo "ERROR: $label missing flags=0x2(adhoc)!" >&2
		echo "$cs_info" >&2
		exit 1
	fi
	if ! grep -q "Hash type=sha256" <<<"$cs_info"; then
		echo "ERROR: $label missing SHA-256 CodeDirectory!" >&2
		echo "$cs_info" >&2
		exit 1
	fi
	python3 - "$bin" "$label" <<'PY'
import struct, sys
path, label = sys.argv[1], sys.argv[2]
data = open(path, "rb").read()
magic = struct.unpack_from("<I", data, 0)[0]
assert magic == 0xFEEDFACF, f"{label}: not 64-bit Mach-O"
ncmds = struct.unpack_from("<I", data, 16)[0]
off = 32
cs_off = cs_sz = 0
for _ in range(ncmds):
    cmd, cmdsize = struct.unpack_from("<II", data, off)
    if cmd == 0x1D:  # LC_CODE_SIGNATURE
        cs_off, cs_sz = struct.unpack_from("<II", data, off + 8)
        break
    off += cmdsize
assert cs_off and cs_sz, f"{label}: missing LC_CODE_SIGNATURE"
sb = data[cs_off:cs_off + cs_sz]
smagic, slen, scount = struct.unpack_from(">III", sb, 0)
assert smagic == 0xFADE0CC0, f"{label}: bad SuperBlob magic"
cd_off = None
for i in range(scount):
    btype, boff = struct.unpack_from(">II", sb, 12 + i * 8)
    if btype == 0:  # CSSLOT_CODEDIRECTORY
        cd_off = boff
        break
assert cd_off is not None, f"{label}: missing CodeDirectory"
cd_magic, cd_len, cd_ver, cd_flags = struct.unpack_from(">IIII", sb, cd_off)
hash_size, hash_type, platform, page_shift = struct.unpack_from(">BBBB", sb, cd_off + 36)
page_sz = 1 << page_shift
assert cd_magic == 0xFADE0C02, f"{label}: bad CodeDirectory magic"
assert cd_flags == 0x2, f"{label}: expected flags=0x2, got {cd_flags:#x}"
assert hash_type == 2 and hash_size == 32, f"{label}: expected SHA-256 (type=2, sz=32), got ({hash_type}, {hash_size})"
assert page_sz == 16384, f"{label}: expected 16K page size, got {page_sz}"
PY

	sz="$(stat -f%z "$bin")"
	echo "  [VERIFIED] $label: arm64e, pac_ret=0, pac_call=0, codesign=OK (flags=0x2, sha256, 16K), size=${sz} B"
}

echo "=== F47-07 iOS 27 arm64e (pac_ret=0, pac_call=0) Build & Verification ==="
echo "  clang: $CLANG"
echo "  sdk:   $SDK ($SDK_VER)"
echo "  work:  $WORK (ephemeral, auto-cleaned on exit)"

echo ""
echo "=== [1/4] Building libvayu-cam05x-i27.f47.dylib (arm64e pac_ret=0 pac_call=0) ==="
"$CLANG" "${PAC0_FLAGS[@]}" \
	-dynamiclib -fobjc-arc -O2 \
	-Wall -Wextra -Werror \
	-Wl,-install_name,/private/bootstrap/lib/libvayu-cam05x-i27.dylib \
	-framework Foundation -framework CoreFoundation \
	-I"$SCRIPT_DIR" \
	"$SCRIPT_DIR/vayu_libcam05x_i27_f47.m" \
	-o "$DEST/libvayu-cam05x-i27.f47.dylib"

chmod 0755 "$DEST/libvayu-cam05x-i27.f47.dylib"
codesign -f -s - --identifier com.hakios.cam05x.i27 "$DEST/libvayu-cam05x-i27.f47.dylib"
verify_arm64e_pac0_signed "$DEST/libvayu-cam05x-i27.f47.dylib" "libvayu-cam05x-i27.f47.dylib"

echo "  [SYMBOLS] Key iOS 27 24A446 selectors present in libvayu-cam05x-i27.f47.dylib:"
strings "$DEST/libvayu-cam05x-i27.f47.dylib" | grep -E \
	"frontRearSimultaneousVideoEnabled|createButtonForMaxZoomFactor|customLensGroup|FigCaptureSourceBackingsProvider|DisplayVideoZoomFactorMultiplier|VayuCam27DualWideEnabled" | head -n 12

echo ""
echo "=== [2/4] Testing 2-pass idempotent patcher on ephemeral /tmp copy of vayu_preboot ==="
if [[ -f "$PREBOOT_DIR/vayu_preboot.f43.c" && -f "$PREBOOT_DIR/vayu_exec_inject_merge.f43.h" ]]; then
	mkdir -p "$WORK/preboot"
	cp "$PREBOOT_DIR/vayu_preboot.f43.c" "$WORK/preboot/"
	cp "$PREBOOT_DIR/vayu_exec_inject_merge.f43.h" "$WORK/preboot/"
	cp "$PREBOOT_DIR/vayu_preboot_f43_logic.h" "$WORK/preboot/"

	python3 "$SCRIPT_DIR/apply_f47_07_i27_cam05x.py" --preboot-dir "$WORK/preboot" --dry-run
	python3 "$SCRIPT_DIR/apply_f47_07_i27_cam05x.py" --preboot-dir "$WORK/preboot" --apply
	python3 "$SCRIPT_DIR/apply_f47_07_i27_cam05x.py" --preboot-dir "$WORK/preboot" --check

	H1="$(shasum -a 256 "$WORK/preboot/vayu_cam27_05x_f47_logic.h" "$WORK/preboot/vayu_exec_inject_merge.f43.h" "$WORK/preboot/vayu_preboot.f43.c")"
	python3 "$SCRIPT_DIR/apply_f47_07_i27_cam05x.py" --preboot-dir "$WORK/preboot" --apply
	H2="$(shasum -a 256 "$WORK/preboot/vayu_cam27_05x_f47_logic.h" "$WORK/preboot/vayu_exec_inject_merge.f43.h" "$WORK/preboot/vayu_preboot.f43.c")"
	if [[ "$H1" != "$H2" ]]; then
		echo "ERROR: Pass 2 modified files (not idempotent)!" >&2
		exit 1
	fi
	echo "  [PASS] 2-pass idempotency verified (0 byte diff across all 3 preboot files)"

	echo ""
	echo "=== [3/4] Compiling patched libvayu-preboot.f47.dylib (arm64e pac_ret=0 pac_call=0) ==="
	"$CLANG" "${PAC0_FLAGS[@]}" \
		-dynamiclib -O2 -Wall -Wextra \
		-Wl,-install_name,/private/bootstrap/lib/libvayu-preboot.dylib \
		-I"$WORK/preboot" -I"$PREBOOT_INC" -I"$BT39_INC" \
		"$WORK/preboot/vayu_preboot.f43.c" \
		-lz \
		-o "$DEST/libvayu-preboot.f47.dylib"

	chmod 0755 "$DEST/libvayu-preboot.f47.dylib"
	codesign -f -s - --identifier com.hakios.preboot.i27 "$DEST/libvayu-preboot.f47.dylib"
	verify_arm64e_pac0_signed "$DEST/libvayu-preboot.f47.dylib" "libvayu-preboot.f47.dylib"
else
	echo "  [WARN] Live preboot dir not found at $PREBOOT_DIR; skipping preboot build"
fi

echo ""
echo "=== [4/4] Darwin freestanding C11 syntax check ==="
printf '#include "vayu_cam27_05x_f47_logic.h"\nint vayu_c27_fs_probe(void) { return (int)vayu_cam27_05x_launch_default().hw_sensor_id; }\n' > "$WORK/fs_probe.c"
"$CLANG" "${PAC0_FLAGS[@]}" -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wshadow -Wconversion -I"$SCRIPT_DIR" -fsyntax-only "$WORK/fs_probe.c"
echo "  [PASS] Freestanding C11 (Xcode arm64e clang): PASS"

echo ""
echo "=== F47-07 MAC HOST VERIFICATION COMPLETE (ephemeral /tmp will be cleaned on exit) ==="

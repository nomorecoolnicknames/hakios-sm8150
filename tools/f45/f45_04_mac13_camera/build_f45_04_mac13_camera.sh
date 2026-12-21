#!/usr/bin/env bash
# build_f45_04_mac13_camera.sh -- Build & verify macOS 13.4 arm64 F45-04 camera stack:
#   1. `out/mac13_cam_photo`      (arm64 macOS 13.4 flash-photo CLI writing real JFIF JPEGs / PPMs)
#   2. `out/HakiosCamera.plugin`  (arm64 macOS 13.4 CoreMediaIO DAL bundle linked against REAL MacOSX13.3.sdk!)
#   3. `out/com.apple.cmio.registerassistantservice.plist` (validated CMIO assistant LaunchDaemon plist)
#   4. `--host-test`              (C11 ASan+UBSan host unit tests + Python JFIF/PIL JPEG decode verification)
#
# Usage:
#   ./build_f45_04_mac13_camera.sh [all|--host-test|--macos]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${OUT_DIR:-$SCRIPT_DIR/out}"
MODE="${1:-all}"

PLUGIN_DIR="$OUT_DIR/HakiosCamera.plugin"
PLUGIN_BIN="$PLUGIN_DIR/Contents/MacOS/HakiosCamera"
CLI_BIN="$OUT_DIR/mac13_cam_photo"
ASSIST_PLIST="$OUT_DIR/com.apple.cmio.registerassistantservice.plist"

write_info_plist() {
	mkdir -p "$PLUGIN_DIR/Contents/MacOS"
	cat > "$PLUGIN_DIR/Contents/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleDevelopmentRegion</key>
	<string>English</string>
	<key>CFBundleExecutable</key>
	<string>HakiosCamera</string>
	<key>CFBundleIdentifier</key>
	<string>com.hakios.vayu.HakiosCamera</string>
	<key>CFBundleInfoDictionaryVersion</key>
	<string>6.0</string>
	<key>CFBundleName</key>
	<string>HakiosCamera</string>
	<key>CFBundlePackageType</key>
	<string>BNDL</string>
	<key>CFBundleSignature</key>
	<string>????</string>
	<key>CFBundleShortVersionString</key>
	<string>1.45.0</string>
	<key>CFBundleVersion</key>
	<string>45</string>
	<key>CFBundleSupportedPlatforms</key>
	<array>
		<string>MacOSX</string>
	</array>
	<key>LSMinimumSystemVersion</key>
	<string>13.4</string>
	<key>CFPlugInFactories</key>
	<dict>
		<key>7E8B4310-5641-5955-434D-494F48414B49</key>
		<string>HakiosCameraCMIOFactory</string>
	</dict>
	<key>CFPlugInTypes</key>
	<dict>
		<key>30010C1C-93BF-11D8-8B5B-000A95AF9C6A</key>
		<array>
			<string>7E8B4310-5641-5955-434D-494F48414B49</string>
		</array>
	</dict>
</dict>
</plist>
EOF
	cp "$SCRIPT_DIR/com.apple.cmio.registerassistantservice.plist" "$ASSIST_PLIST"
	python3 -I - "$PLUGIN_DIR/Contents/Info.plist" "$ASSIST_PLIST" <<'PY'
import plistlib, sys
p = plistlib.load(open(sys.argv[1], "rb"))
assert p["CFBundleExecutable"] == "HakiosCamera"
assert p["CFBundlePackageType"] == "BNDL"
assert p["LSMinimumSystemVersion"] == "13.4"
assert p["CFPlugInFactories"] == {"7E8B4310-5641-5955-434D-494F48414B49": "HakiosCameraCMIOFactory"}
assert p["CFPlugInTypes"] == {"30010C1C-93BF-11D8-8B5B-000A95AF9C6A": ["7E8B4310-5641-5955-434D-494F48414B49"]}
a = plistlib.load(open(sys.argv[2], "rb"))
assert a["Label"] == "com.apple.cmio.registerassistantservice"
assert "com.apple.cmio.registerassistantservice" in (a.get("MachServices") or {})
assert "com.apple.cmio.registerassistantservice.system-extensions" in (a.get("MachServices") or {})
print("[f45-04] plistlib validation OK (Info.plist + registerassistantservice.plist)")
PY
}

run_host_tests() {
	mkdir -p "$OUT_DIR"
	local cc="${HOST_CC:-}"
	if [ -z "$cc" ]; then
		if command -v clang >/dev/null 2>&1; then
			cc="clang"
		elif command -v gcc >/dev/null 2>&1; then
			cc="gcc"
		else
			echo "ERROR: no host C compiler (clang/gcc) found" >&2
			exit 1
		fi
	fi
	echo "[f45-04] Building standalone CLI host sanity binary with $cc ..."
	"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		-I"$SCRIPT_DIR" \
		-o "$OUT_DIR/mac13_cam_photo_host" \
		"$SCRIPT_DIR/mac13_cam_photo.c"
	"$OUT_DIR/mac13_cam_photo_host" --help >/dev/null 2>&1

	echo "[f45-04] Building host ASan+UBSan C11 test suite with $cc ..."
	"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		-I"$SCRIPT_DIR" \
		-o "$OUT_DIR/test_f45_04" \
		"$SCRIPT_DIR/test_f45_04.c"
	echo "[f45-04] Running $OUT_DIR/test_f45_04 ..."
	"$OUT_DIR/test_f45_04" "$OUT_DIR/sample_f45_04.jpg"

	echo "[f45-04] Verifying generated JPEG with Python (structural + PIL decode if available) ..."
	python3 -I - "$OUT_DIR/sample_f45_04.jpg" <<'PY'
import struct, sys
path = sys.argv[1]
data = open(path, "rb").read()
assert len(data) > 200, f"JPEG too small: {len(data)}"
assert data[:4] == b"\xff\xd8\xff\xe0", f"Bad SOI/APP0: {data[:4]!r}"
assert data[6:11] == b"JFIF\x00", f"Missing JFIF marker: {data[6:11]!r}"
assert data[-2:] == b"\xff\xd9", f"Bad EOI: {data[-2:]!r}"
# Walk markers to verify SOF0 dimensions
pos = 2
sof_dims = None
while pos < len(data) - 1:
    assert data[pos] == 0xFF, f"Expected 0xFF at {pos}, got {data[pos]:#x}"
    m = data[pos + 1]
    pos += 2
    if m == 0xDA: # SOS
        break
    ln = struct.unpack(">H", data[pos:pos + 2])[0]
    if m == 0xC0:
        prec, h, w, nc = struct.unpack(">BHHB", data[pos + 2:pos + 8])
        sof_dims = (w, h, prec, nc)
    pos += ln
assert sof_dims == (32, 16, 8, 3), f"Unexpected SOF0: {sof_dims}"
try:
    from PIL import Image
    im = Image.open(path)
    im.load()
    assert im.size == (32, 16) and im.mode == "RGB", f"PIL mismatch: {im.size} {im.mode}"
    px = im.getpixel((4, 4))
    assert px[0] > 180 and px[1] < 40 and px[2] < 40, f"Expected red quad, got {px}"
    px2 = im.getpixel((24, 4))
    assert px2[0] < 40 and px2[1] < 40 and px2[2] > 180, f"Expected blue quad, got {px2}"
    print(f"[f45-04] PIL JPEG decode VERIFIED: {im.size} {im.mode}, red={px}, blue={px2}, bytes={len(data)}")
except ImportError:
    print(f"[f45-04] Structural JFIF JPEG VERIFIED (PIL absent): SOF0={sof_dims}, bytes={len(data)}")
PY
}

build_macos_arm64() {
	mkdir -p "$OUT_DIR"
	write_info_plist

	local cc=""
	local sdk="${MACOS_SDK:-}"
	local ldid_bin="${LDID:-}"
	local objdump_bin=""
	local sign_flag=()

	if [ "$(uname -s)" = "Darwin" ]; then
		cc="${MACOS_CC:-clang}"
		if [ -z "$sdk" ]; then
			sdk="$(xcrun --sdk macosx --show-sdk-path)"
		fi
		objdump_bin="otool"
	else
		# Linux build VM: prefer real xnu-clang + MacOSX13.3.sdk (NEVER iPhoneOS stub SDK!)
		if [ -f "/mnt/rb3/hakios-spill/f10-mac/ul/xnu-env.sh" ]; then
			# shellcheck disable=SC1091
			source /mnt/rb3/hakios-spill/f10-mac/ul/xnu-env.sh
		fi
		if [ -n "${MACOS_CC:-}" ]; then
			cc="$MACOS_CC"
		elif command -v xnu-clang >/dev/null 2>&1; then
			cc="$(command -v xnu-clang)"
			sign_flag=(-Wl,-adhoc_codesign)
		elif [ -x "/mnt/forge/vlad/hakios/theos/toolchain/linux/iphone/bin/clang" ]; then
			cc="/mnt/forge/vlad/hakios/theos/toolchain/linux/iphone/bin/clang"
		else
			echo "ERROR: Darwin cross-compiler not found (set MACOS_CC)" >&2
			exit 1
		fi
		if [ -z "$sdk" ]; then
			for cand in \
				"/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk" \
				"/mnt/forge/vlad/hakios/theos/sdks/MacOSX13.3.sdk"; do
				if [ -d "$cand/System/Library/Frameworks/CoreMediaIO.framework" ]; then
					sdk="$cand"
					break
				fi
			done
		fi
		if [ -z "$sdk" ] || [ ! -d "$sdk/System/Library/Frameworks/CoreMediaIO.framework" ]; then
			echo "ERROR: Real MacOSX13.x SDK with CoreMediaIO.framework is required (set MACOS_SDK)!" >&2
			echo "       Refusing to fall back to iPhoneOS SDK (produces broken macOS dylib paths)." >&2
			exit 1
		fi
		if [ -z "$ldid_bin" ] && [ -x "/mnt/forge/vlad/hakios/theos/toolchain/linux/iphone/bin/ldid" ]; then
			ldid_bin="/mnt/forge/vlad/hakios/theos/toolchain/linux/iphone/bin/ldid"
		fi
		if command -v llvm-objdump >/dev/null 2>&1; then
			objdump_bin="llvm-objdump"
		fi
	fi

	echo "[f45-04] Using CC=$cc SDK=$sdk"
	echo "[f45-04] Building mac13_cam_photo (arm64-apple-macos13.4) ..."
	"$cc" -std=c11 -O2 -Wall -Wextra -Werror \
		-arch arm64 -target arm64-apple-macos13.4 -isysroot "$sdk" \
		-I"$SCRIPT_DIR" "${sign_flag[@]}" \
		-o "$CLI_BIN" \
		"$SCRIPT_DIR/mac13_cam_photo.c"

	echo "[f45-04] Building HakiosCamera.plugin (arm64-apple-macos13.4 MH_BUNDLE + real CoreMediaIO.framework) ..."
	"$cc" -std=c11 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
		-arch arm64 -target arm64-apple-macos13.4 -isysroot "$sdk" \
		-bundle -I"$SCRIPT_DIR" "${sign_flag[@]}" \
		-framework CoreFoundation -framework CoreMedia -framework CoreMediaIO -framework CoreVideo \
		-o "$PLUGIN_BIN" \
		"$SCRIPT_DIR/vayu_mac_cmio_bridge.c"

	if [ "$(uname -s)" = "Darwin" ]; then
		codesign --force --sign - "$CLI_BIN"
		codesign --force --sign - "$PLUGIN_DIR"
	elif [ ${#sign_flag[@]} -eq 0 ] && [ -n "$ldid_bin" ]; then
		"$ldid_bin" -S "$CLI_BIN"
		"$ldid_bin" -S "$PLUGIN_BIN"
	fi

	chmod 0755 "$CLI_BIN" "$PLUGIN_BIN"
	chmod 0644 "$PLUGIN_DIR/Contents/Info.plist" "$ASSIST_PLIST"

	echo "[f45-04] Verifying Mach-O platform, code signature, CoreMediaIO link, and factory export ..."
	if [ "$objdump_bin" = "llvm-objdump" ]; then
		for b in "$CLI_BIN" "$PLUGIN_BIN"; do
			local hdr
			hdr="$(llvm-objdump --macho --private-headers "$b")"
			echo "$hdr" | grep -qi "platform macos" || { echo "FAIL: $b missing platform macos" >&2; exit 1; }
			echo "$hdr" | grep -q "minos 13.4" || { echo "FAIL: $b missing minos 13.4" >&2; exit 1; }
			echo "$hdr" | grep -q "LC_CODE_SIGNATURE" || { echo "FAIL: $b missing LC_CODE_SIGNATURE" >&2; exit 1; }
		done
		local dylibs exports
		dylibs="$(llvm-objdump --macho --dylibs-used "$PLUGIN_BIN")"
		echo "$dylibs" | grep -q "CoreMediaIO.framework/Versions/A/CoreMediaIO" || {
			echo "FAIL: HakiosCamera missing macOS CoreMediaIO.framework/Versions/A/CoreMediaIO link!" >&2
			echo "$dylibs" >&2
			exit 1
		}
		echo "$dylibs" | grep -q "CoreFoundation.framework/Versions/A/CoreFoundation" || {
			echo "FAIL: HakiosCamera missing macOS Versions/A/CoreFoundation link!" >&2
			exit 1
		}
		exports="$(llvm-objdump --macho --exports-trie "$PLUGIN_BIN")"
		echo "$exports" | grep -q "_HakiosCameraCMIOFactory" || {
			echo "FAIL: HakiosCamera missing _HakiosCameraCMIOFactory export!" >&2
			exit 1
		}
		echo "[f45-04] Mach-O verification PASS: macos 13.4 + LC_CODE_SIGNATURE + CoreMediaIO.framework/Versions/A + _HakiosCameraCMIOFactory"
	fi

	ls -lh "$CLI_BIN" "$PLUGIN_BIN" "$PLUGIN_DIR/Contents/Info.plist" "$ASSIST_PLIST"
}

case "$MODE" in
	host-test|--host-test)
		run_host_tests
		;;
	macos|--macos)
		build_macos_arm64
		;;
	all)
		run_host_tests
		build_macos_arm64
		;;
	*)
		echo "Usage: $0 [all|--host-test|--macos]" >&2
		exit 2
		;;
esac

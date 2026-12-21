#!/usr/bin/env bash
# build_f43_10_mac_cmio.sh -- Build script for macOS 13.4 arm64:
#   1. `mac13_cam_photo` (arm64 macOS 13.4 flash-photo CLI tool for /dev/hakios-torch + /dev/hakios-camera)
#   2. `HakiosCamera.plugin` (CoreMediaIO DAL bundle wrapping vayu_mac_cmio_bridge.c)
#   3. Optional `--host-test` to compile and run C11 ASan+UBSan unit tests (`test_f43_10.c`).
#
# Supports:
#   - Native macOS host (Xcode / CLT with MacOSX SDK)
#   - Linux `build` VM cross-compile using Theos Darwin toolchain + ldid
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${OUT_DIR:-$SCRIPT_DIR/out}"
MODE="${1:-all}"

PLUGIN_DIR="$OUT_DIR/HakiosCamera.plugin"
PLUGIN_BIN="$PLUGIN_DIR/Contents/MacOS/HakiosCamera"
CLI_BIN="$OUT_DIR/mac13_cam_photo"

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
	<key>CFBundleShortVersionString</key>
	<string>1.43.0</string>
	<key>CFBundleVersion</key>
	<string>43</string>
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
	echo "[f43-10] Building host ASan+UBSan C11 tests with $cc ..."
	"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		-I"$SCRIPT_DIR" \
		-o "$OUT_DIR/test_f43_10" \
		"$SCRIPT_DIR/test_f43_10.c"
	echo "[f43-10] Running $OUT_DIR/test_f43_10 ..."
	"$OUT_DIR/test_f43_10"
}

build_macos_arm64() {
	mkdir -p "$OUT_DIR"
	write_info_plist

	local cc=""
	local sdk="${MACOS_SDK:-}"
	local ldid_bin="${LDID:-}"
	local extra_ld=()
	local cmio_flags=()
	local cmio_libs=()

	if [ "$(uname -s)" = "Darwin" ]; then
		cc="${MACOS_CC:-clang}"
		if [ -z "$sdk" ]; then
			sdk="$(xcrun --sdk macosx --show-sdk-path)"
		fi
		cmio_libs=(-framework CoreFoundation -framework CoreMedia -framework CoreMediaIO -framework CoreVideo)
	else
		# Linux build VM (Theos Darwin arm64 cross-toolchain)
		local theos_bin="/mnt/forge/vlad/hakios/theos/toolchain/linux/iphone/bin"
		if [ -n "${MACOS_CC:-}" ]; then
			cc="$MACOS_CC"
		elif [ -x "$theos_bin/clang" ]; then
			cc="$theos_bin/clang"
		else
			echo "ERROR: Darwin cross-compiler not found at $theos_bin/clang (set MACOS_CC)" >&2
			exit 1
		fi
		if [ -z "$ldid_bin" ] && [ -x "$theos_bin/ldid" ]; then
			ldid_bin="$theos_bin/ldid"
		fi
		if [ -z "$sdk" ]; then
			if [ -d "/mnt/forge/vlad/hakios/theos/sdks/MacOSX13.3.sdk" ]; then
				sdk="/mnt/forge/vlad/hakios/theos/sdks/MacOSX13.3.sdk"
			elif [ -d "/mnt/forge/vlad/hakios/theos/sdks/iPhoneOS16.5.sdk" ]; then
				sdk="/mnt/forge/vlad/hakios/theos/sdks/iPhoneOS16.5.sdk"
			else
				echo "ERROR: No Apple userland SDK found (set MACOS_SDK)" >&2
				exit 1
			fi
		fi
		# Force macOS 13.4 LC_BUILD_VERSION platform tag even when sysroot is iPhoneOS16.5.sdk
		extra_ld=(-Wl,-platform_version,macos,13.4,13.3)
		if [[ "$sdk" == *iPhoneOS* ]]; then
			extra_ld+=(-Wno-incompatible-sysroot)
		fi
		if [ -d "$sdk/System/Library/Frameworks/CoreMediaIO.framework" ]; then
			cmio_libs=(-framework CoreFoundation -framework CoreMedia -framework CoreMediaIO -framework CoreVideo)
		else
			# Sysroot lacks CoreMediaIO.framework headers/tbd: compile against exact ABI stub + dynamic_lookup
			cmio_flags=(-DVAYU_CMIO_STUB_SDK)
			cmio_libs=(-framework CoreFoundation -framework CoreMedia -framework CoreVideo -Wl,-undefined,dynamic_lookup)
		fi
	fi

	echo "[f43-10] Building mac13_cam_photo (arm64-apple-macos13.4) ..."
	"$cc" -std=c11 -O2 -Wall -Wextra -Werror \
		-target arm64-apple-macos13.4 -isysroot "$sdk" \
		"${extra_ld[@]}" \
		-o "$CLI_BIN" \
		"$SCRIPT_DIR/mac13_cam_photo.c"

	echo "[f43-10] Building HakiosCamera.plugin (arm64-apple-macos13.4 MH_BUNDLE) ..."
	"$cc" -std=c11 -O2 -Wall -Wextra -Werror \
		-target arm64-apple-macos13.4 -isysroot "$sdk" \
		-bundle "${cmio_flags[@]}" "${extra_ld[@]}" \
		"${cmio_libs[@]}" \
		-o "$PLUGIN_BIN" \
		"$SCRIPT_DIR/vayu_mac_cmio_bridge.c"

	if [ "$(uname -s)" = "Darwin" ]; then
		codesign --force --sign - "$CLI_BIN"
		codesign --force --sign - "$PLUGIN_DIR"
	elif [ -n "$ldid_bin" ]; then
		"$ldid_bin" -S "$CLI_BIN"
		"$ldid_bin" -S "$PLUGIN_BIN"
	fi

	echo "[f43-10] Built artifacts:"
	ls -lh "$CLI_BIN" "$PLUGIN_BIN" "$PLUGIN_DIR/Contents/Info.plist"
	if command -v file >/dev/null 2>&1; then
		file "$CLI_BIN" "$PLUGIN_BIN"
	fi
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

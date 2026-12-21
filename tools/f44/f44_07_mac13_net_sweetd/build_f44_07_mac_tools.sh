#!/usr/bin/env bash
# build_f44_07_mac_tools.sh -- Compile & verify macOS 13.4 arm64 `sweetd` + `vayu-wifi-up`
# plus C11 ASan+UBSan host test suite (`test_f44_07.c`) and plist validation.
#
# ZERO secrets: NEVER embeds Wi-Fi passphrases, PMKs, or sweetd tokens.
# At image-pack time, stage an existing token file (mode 0600) into resident's
# `/redwood/etc/sweetd.token` via SWEETD_TOKEN_FILE=/path/to/sweetd.token.
#
# Usage:
#   ./build_f44_07_mac_tools.sh [all|--macos|--host-test|--plists]
#
# Optional env vars:
#   USERLAND_DIR=/mnt/rb3/hakios-spill/f10-mac/ul/userland
#   MACOS_SDK=/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk
#   OUT_DIR=./out
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
USERLAND_DIR="${USERLAND_DIR:-/mnt/rb3/hakios-spill/f10-mac/ul/userland}"
OUT_DIR="${OUT_DIR:-$SCRIPT_DIR/out}"
MODE="${1:-all}"

validate_plists() {
	echo "[f44-07] Validating LaunchDaemon plists..."
	python3 -I - "$SCRIPT_DIR/com.hakios.sweetd.macos.plist" "$SCRIPT_DIR/com.hakios.wifi-native.macos.plist" <<'PY'
import plistlib, sys

sweetd_p, wifi_p = sys.argv[1], sys.argv[2]
sp = plistlib.load(open(sweetd_p, "rb"))
assert sp.get("Label") == "com.hakios.sweetd", f"bad sweetd label: {sp.get('Label')}"
assert sp.get("ProgramArguments") == ["/redwood/bin/sweetd"], f"bad sweetd ProgramArguments: {sp.get('ProgramArguments')}"
assert sp.get("RunAtLoad") is True
assert (sp.get("KeepAlive") or {}).get("SuccessfulExit") is False
assert sp.get("LimitLoadToSessionType") == "System"

wp = plistlib.load(open(wifi_p, "rb"))
assert wp.get("Label") == "com.hakios.wifi-native", f"bad wifi label: {wp.get('Label')}"
assert wp.get("ProgramArguments") == ["/redwood/bin/vayu-wifi-up"], f"bad wifi ProgramArguments: {wp.get('ProgramArguments')}"
assert wp.get("RunAtLoad") is True
assert (wp.get("KeepAlive") or {}).get("SuccessfulExit") is False
assert wp.get("LimitLoadToSessionType") == "System"
print("[f44-07] Both plists valid (com.hakios.sweetd, com.hakios.wifi-native)")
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
	echo "[f44-07] Building host ASan+UBSan C11 test suite with $cc ..."
	"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		-I"$SCRIPT_DIR" \
		-o "$OUT_DIR/test_f44_07" \
		"$SCRIPT_DIR/test_f44_07.c"
	echo "[f44-07] Running $OUT_DIR/test_f44_07 ..."
	"$OUT_DIR/test_f44_07"
}

build_macos_arm64() {
	mkdir -p "$OUT_DIR/redwood/bin" \
		"$OUT_DIR/redwood/share/macos-jobs/sweetd/LaunchDaemons" \
		"$OUT_DIR/redwood/share/macos-jobs/wifi-up/LaunchDaemons"

	local cc=""
	local sdk="${MACOS_SDK:-}"
	local extra_ld=(-Wl,-adhoc_codesign)
	local sweetd_src="${SWEETD_SRC:-$USERLAND_DIR/src/sweetd.c}"

	if [ ! -f "$sweetd_src" ]; then
		echo "ERROR: sweetd.c not found at $sweetd_src (set SWEETD_SRC or USERLAND_DIR)" >&2
		exit 1
	fi

	if [ "$(uname -s)" = "Darwin" ]; then
		cc="${MACOS_CC:-clang}"
		if [ -z "$sdk" ]; then
			sdk="$(xcrun --sdk macosx --show-sdk-path)"
		fi
	else
		local xnu_env="$USERLAND_DIR/../xnu-env.sh"
		if [ -f "$xnu_env" ]; then
			# shellcheck disable=SC1090
			source "$xnu_env"
		fi
		if [ -n "${MACOS_CC:-}" ]; then
			cc="$MACOS_CC"
		elif command -v xnu-clang >/dev/null 2>&1; then
			cc="$(command -v xnu-clang)"
		elif [ -x "/mnt/forge/vlad/hakios/theos/toolchain/linux/iphone/bin/clang" ]; then
			cc="/mnt/forge/vlad/hakios/theos/toolchain/linux/iphone/bin/clang"
			extra_ld=(-Wl,-platform_version,macos,13.4,13.3)
		else
			echo "ERROR: no Darwin cross-compiler found (set MACOS_CC)" >&2
			exit 1
		fi
		if [ -z "$sdk" ]; then
			if [ -d "/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk" ]; then
				sdk="/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk"
			elif [ -d "/mnt/forge/vlad/hakios/theos/sdks/MacOSX13.3.sdk" ]; then
				sdk="/mnt/forge/vlad/hakios/theos/sdks/MacOSX13.3.sdk"
			else
				echo "ERROR: MacOSX13.3.sdk not found (set MACOS_SDK)" >&2
				exit 1
			fi
		fi
	fi

	echo "[f44-07] Compiler: $cc"
	echo "[f44-07] SDK:      $sdk"

	echo "[f44-07] Compiling sweetd (arm64-apple-macos13.4) ..."
	"$cc" -arch arm64 -target arm64-apple-macos13.4 -isysroot "$sdk" \
		-O1 -Wall -Wextra -Wno-unused-parameter \
		"${extra_ld[@]}" \
		-o "$OUT_DIR/redwood/bin/sweetd" \
		"$sweetd_src"

	echo "[f44-07] Compiling vayu-wifi-up (arm64-apple-macos13.4) ..."
	"$cc" -std=c11 -arch arm64 -target arm64-apple-macos13.4 -isysroot "$sdk" \
		-O1 -Wall -Wextra -Werror \
		-I"$SCRIPT_DIR" \
		"${extra_ld[@]}" \
		-o "$OUT_DIR/redwood/bin/vayu-wifi-up" \
		"$SCRIPT_DIR/vayu_wifi_up_mac13.c"

	if [ "$(uname -s)" != "Darwin" ] && command -v ldid >/dev/null 2>&1; then
		if ! llvm-objdump --macho --private-headers "$OUT_DIR/redwood/bin/sweetd" | grep -q LC_CODE_SIGNATURE; then
			ldid -S "$OUT_DIR/redwood/bin/sweetd"
			ldid -S "$OUT_DIR/redwood/bin/vayu-wifi-up"
		fi
	fi

	for bin in "$OUT_DIR/redwood/bin/sweetd" "$OUT_DIR/redwood/bin/vayu-wifi-up"; do
		v="$(llvm-objdump --macho --private-headers "$bin" | grep -A4 LC_BUILD_VERSION | tr -s ' \n' ' ')"
		case "$v" in
			*" platform 1 "*|*" platform macos "*) ;;
			*) echo "ERROR: $bin is not platform macos: $v" >&2; exit 1 ;;
		esac
		case "$v" in
			*" minos 13.4 "*) ;;
			*) echo "ERROR: $bin is not minos 13.4: $v" >&2; exit 1 ;;
		esac
		llvm-objdump --macho --private-headers "$bin" | grep -q LC_CODE_SIGNATURE || {
			echo "ERROR: $bin missing LC_CODE_SIGNATURE" >&2; exit 1
		}
		chmod 0755 "$bin"
	done

	install -m 0644 "$SCRIPT_DIR/com.hakios.sweetd.macos.plist" \
		"$OUT_DIR/redwood/share/macos-jobs/sweetd/LaunchDaemons/com.hakios.sweetd.plist"
	install -m 0644 "$SCRIPT_DIR/com.hakios.wifi-native.macos.plist" \
		"$OUT_DIR/redwood/share/macos-jobs/wifi-up/LaunchDaemons/com.hakios.wifi-native.plist"

	echo "[f44-07] Built & verified macOS 13.4 arm64 artifacts in $OUT_DIR/redwood:"
	ls -lh "$OUT_DIR/redwood/bin/sweetd" "$OUT_DIR/redwood/bin/vayu-wifi-up" \
		"$OUT_DIR/redwood/share/macos-jobs/sweetd/LaunchDaemons/com.hakios.sweetd.plist" \
		"$OUT_DIR/redwood/share/macos-jobs/wifi-up/LaunchDaemons/com.hakios.wifi-native.plist"
	echo "[f44-07] NOTE (zero-secret): at image-pack time, copy existing sweetd.token (0600) to"
	echo "         resident:/redwood/etc/sweetd.token (matching gunwest SWEETD_TOKEN) and add sweetd=1."
}

case "$MODE" in
	--plists|plists)
		validate_plists
		;;
	--host-test|host-test)
		validate_plists
		run_host_tests
		;;
	--macos|macos)
		validate_plists
		build_macos_arm64
		;;
	all)
		validate_plists
		run_host_tests
		build_macos_arm64
		;;
	*)
		echo "Usage: $0 [all|--macos|--host-test|--plists]" >&2
		exit 2
		;;
esac

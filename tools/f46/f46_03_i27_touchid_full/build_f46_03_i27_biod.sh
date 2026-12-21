#!/usr/bin/env bash
# build_f46_03_i27_biod.sh -- Build & ad-hoc sign iOS 27 (24A446) arm64e Touch ID userland
# binaries on macbuild for Track F46-03:
#   - vayu_biod.f46.i27              (/private/bootstrap/bin/vayu_biod.f46.i27)
#   - libhakios.bio.f46.i27.dylib    (/private/bootstrap/lib/libhakios.bio.f46.i27.dylib)
#   - passcoded.f46.i27              (/private/bootstrap/bin/passcoded.f46.i27)
#
# Strict SM8150 arm64e rules:
#   - Compiled with `-arch arm64e -fno-ptrauth-returns` (ZERO pacibsp/paciasp/retab/retaa: pac_ret=0!).
#   - Signed ad-hoc with `vayu_biod_i27_entitlements.plist` (AppleBiometricServicesUserClient,
#     com.apple.keystore.sik.access, com.apple.private.applemesa.allow,
#     com.apple.private.MobileKeyBag.unlock).
#   - NEVER edits live trees: stages copies into $STAGE_DIR first, then patches them with
#     `apply_f46_03_i27_touchid.py --apply --patch-userland-dir $STAGE_DIR` (which also
#     syncs `vayu_fp_f46_logic.h`).
#   - Verifies every output binary via `lipo -archs`, `otool -tV` (pac_ret=0), and `codesign`.
#
# Usage (on macbuild):
#   SRC_DIR=~/hakios-build/f43-work/i16-src OUT_DIR=~/hakios-build/f46-work/out_bio \
#     ./build_f46_03_i27_biod.sh
#   ./build_f46_03_i27_biod.sh --dry-run

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DRY_RUN=0
if [[ "${1:-}" == "--dry-run" ]]; then
    DRY_RUN=1
fi

SDK="${SDK:-$(xcrun --sdk iphoneos --show-sdk-path 2>/dev/null || echo /Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS27.2.sdk)}"
CC="${CC:-$(xcrun --sdk iphoneos --find clang 2>/dev/null || echo /usr/bin/clang)}"
CODESIGN_BIN="${CODESIGN_BIN:-/usr/bin/codesign}"
LDID_BIN="${LDID_BIN:-/opt/homebrew/bin/ldid}"
ENTITLEMENTS="${ENTITLEMENTS:-${SCRIPT_DIR}/vayu_biod_i27_entitlements.plist}"
PATCHER="${PATCHER:-${SCRIPT_DIR}/apply_f46_03_i27_touchid.py}"

SRC_DIR="${SRC_DIR:-${SCRIPT_DIR}/src_stage}"
OUT_DIR="${OUT_DIR:-${SCRIPT_DIR}/out_arm64e}"
STAGE_DIR="${STAGE_DIR:-${OUT_DIR}/stage_src}"
MIN_IOS="${MIN_IOS:-16.0}"

COMMON_FLAGS=(
    -arch arm64e
    -fno-ptrauth-returns
    -miphoneos-version-min="${MIN_IOS}"
    -isysroot "${SDK}"
    -O2
    -Wall
    -Wno-deprecated-declarations
    -Wno-availability
)

REQUIRED_FILES=(
    vayu_biod.c
    inject_bio.c
    passcoded.m
    hakios_bio.h
    vayu_fp.h
)

sign_with_entitlements() {
    local target="$1"
    local ent="$2"
    if [[ -x "${CODESIGN_BIN}" ]]; then
        "${CODESIGN_BIN}" -f -s - --entitlements "${ent}" "${target}"
    elif [[ -x "${LDID_BIN}" ]]; then
        "${LDID_BIN}" -S"${ent}" "${target}"
    else
        echo "ERROR: neither codesign nor ldid found to sign ${target}" >&2
        exit 1
    fi
}

sign_adhoc() {
    local target="$1"
    if [[ -x "${CODESIGN_BIN}" ]]; then
        "${CODESIGN_BIN}" -f -s - "${target}"
    elif [[ -x "${LDID_BIN}" ]]; then
        "${LDID_BIN}" -S "${target}"
    else
        echo "ERROR: neither codesign nor ldid found to sign ${target}" >&2
        exit 1
    fi
}

verify_macho_arm64e_nopac() {
    local target="$1"
    local require_ent="$2"

    echo "==> Verifying ${target}"
    local archs
    archs="$(lipo -archs "${target}")"
    if [[ "${archs}" != *"arm64e"* ]]; then
        echo "FAIL: ${target} archs='${archs}' (expected arm64e)" >&2
        exit 1
    fi

    # Verify ZERO return-PAC instructions (pac_ret=0: no pacibsp / paciasp / retab / retaa)
    local pac_hits
    pac_hits="$(otool -tV "${target}" | grep -E '\b(pacibsp|paciasp|retab|retaa)\b' | wc -l | tr -d ' ')"
    if [[ "${pac_hits}" != "0" ]]; then
        echo "FAIL: ${target} contains ${pac_hits} return-PAC instruction(s)! Expected pac_ret=0." >&2
        exit 1
    fi

    if [[ "${require_ent}" == "1" ]]; then
        local ent_dump
        ent_dump="$("${CODESIGN_BIN}" -d --entitlements :- "${target}" 2>/dev/null || "${LDID_BIN}" -e "${target}" 2>/dev/null)"
        for key in \
            AppleBiometricServicesUserClient \
            com.apple.keystore.sik.access \
            com.apple.private.applemesa.allow \
            com.apple.private.MobileKeyBag.unlock; do
            if ! printf '%s\n' "${ent_dump}" | grep -q "${key}"; then
                echo "FAIL: ${target} missing entitlement ${key}" >&2
                exit 1
            fi
        done
    fi
    echo "PASS: ${target} (archs=${archs}, pac_ret=0, entitlements=${require_ent})"
}

emit_i27_launchd_plists() {
    cat > "${OUT_DIR}/com.hakios.vayu-biod.f46.i27.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>com.hakios.vayu-biod</string>
	<key>ProgramArguments</key>
	<array>
		<string>/private/bootstrap/bin/vayu_biod.f46.i27</string>
	</array>
	<key>MachServices</key>
	<dict>
		<key>com.apple.biometrickitd</key>
		<true/>
	</dict>
	<key>LimitLoadToSessionType</key>
	<string>System</string>
	<key>UserName</key>
	<string>root</string>
	<key>RunAtLoad</key>
	<true/>
	<key>KeepAlive</key>
	<dict>
		<key>SuccessfulExit</key>
		<false/>
	</dict>
	<key>ThrottleInterval</key>
	<integer>10</integer>
	<key>StandardOutPath</key>
	<string>/dev/console</string>
	<key>StandardErrorPath</key>
	<string>/dev/console</string>
	<key>AbandonProcessGroup</key>
	<true/>
</dict>
</plist>
EOF

    cat > "${OUT_DIR}/com.hakios.passcoded.f46.i27.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>com.hakios.passcoded</string>
	<key>ProgramArguments</key>
	<array>
		<string>/private/bootstrap/bin/passcoded.f46.i27</string>
	</array>
	<key>MachServices</key>
	<dict>
		<key>com.apple.mobile.keybagd.xpc</key>
		<true/>
	</dict>
	<key>RunAtLoad</key>
	<true/>
	<key>KeepAlive</key>
	<true/>
	<key>UserName</key>
	<string>root</string>
	<key>StandardOutPath</key>
	<string>/dev/console</string>
	<key>StandardErrorPath</key>
	<string>/dev/console</string>
</dict>
</plist>
EOF
}

if [[ "${DRY_RUN}" == "1" ]]; then
    echo "[DRY-RUN] SDK=${SDK}"
    echo "[DRY-RUN] CC=${CC}"
    echo "[DRY-RUN] SRC_DIR=${SRC_DIR}"
    echo "[DRY-RUN] OUT_DIR=${OUT_DIR}"
    echo "[DRY-RUN] ENTITLEMENTS=${ENTITLEMENTS}"
    echo "[DRY-RUN] Would stage: ${REQUIRED_FILES[*]}"
    echo "[DRY-RUN] Would patch staged copies via: python3 ${PATCHER} --apply --patch-userland-dir ${STAGE_DIR}"
    echo "[DRY-RUN] 1) ${CC} ${COMMON_FLAGS[*]} -fblocks -dynamiclib -install_name /private/bootstrap/lib/libhakios.bio.f46.i27.dylib -I${STAGE_DIR} -framework CoreFoundation -framework IOKit -lobjc -lMobileGestalt -o ${OUT_DIR}/libhakios.bio.f46.i27.dylib ${STAGE_DIR}/inject_bio.c"
    echo "[DRY-RUN] 2) ${CC} ${COMMON_FLAGS[*]} -fblocks -DHAKIOS_BIO_NO_INJECT -x objective-c -fno-objc-arc -I${STAGE_DIR} -framework Foundation -framework IOKit -lobjc -o ${OUT_DIR}/vayu_biod.f46.i27 ${STAGE_DIR}/vayu_biod.c ${STAGE_DIR}/inject_bio.c"
    echo "[DRY-RUN] 3) ${CC} ${COMMON_FLAGS[*]} -fobjc-arc -I${STAGE_DIR} -framework Foundation -framework IOKit -lobjc -o ${OUT_DIR}/passcoded.f46.i27 ${STAGE_DIR}/passcoded.m"
    echo "[DRY-RUN] 4) Ad-hoc sign libhakios.bio.f46.i27.dylib; sign vayu_biod.f46.i27 & passcoded.f46.i27 with ${ENTITLEMENTS}; verify arm64e + pac_ret=0"
    exit 0
fi

if [[ ! -d "${SDK}" ]]; then
    echo "ERROR: iPhoneOS SDK not found at ${SDK}" >&2
    exit 1
fi
if [[ ! -f "${ENTITLEMENTS}" ]]; then
    echo "ERROR: entitlements plist not found at ${ENTITLEMENTS}" >&2
    exit 1
fi
for f in "${REQUIRED_FILES[@]}"; do
    if [[ ! -f "${SRC_DIR}/${f}" ]]; then
        echo "ERROR: missing required source ${SRC_DIR}/${f}" >&2
        echo "Hint: stage from macbuild:~/hakios-build/f43-work/i16-src/{vayu_biod.c,inject_bio.c,passcoded.m,hakios_bio.h,vayu_fp.h}" >&2
        exit 1
    fi
done

mkdir -p "${OUT_DIR}" "${STAGE_DIR}"
for f in "${REQUIRED_FILES[@]}"; do
    cp -f "${SRC_DIR}/${f}" "${STAGE_DIR}/${f}"
done

python3 "${PATCHER}" --apply --patch-userland-dir "${STAGE_DIR}"
python3 "${PATCHER}" --verify-applied --patch-userland-dir "${STAGE_DIR}"

echo "==> Building libhakios.bio.f46.i27.dylib (arm64e, -fno-ptrauth-returns, pac_ret=0)"
"${CC}" "${COMMON_FLAGS[@]}" \
    -fblocks -dynamiclib \
    -install_name /private/bootstrap/lib/libhakios.bio.f46.i27.dylib \
    -I"${STAGE_DIR}" \
    -framework CoreFoundation -framework IOKit -lobjc -lMobileGestalt \
    -o "${OUT_DIR}/libhakios.bio.f46.i27.dylib" \
    "${STAGE_DIR}/inject_bio.c"
sign_adhoc "${OUT_DIR}/libhakios.bio.f46.i27.dylib"

echo "==> Building vayu_biod.f46.i27 (arm64e, -fno-ptrauth-returns, pac_ret=0)"
"${CC}" "${COMMON_FLAGS[@]}" \
    -fblocks -DHAKIOS_BIO_NO_INJECT -x objective-c -fno-objc-arc \
    -I"${STAGE_DIR}" \
    -framework Foundation -framework IOKit -lobjc \
    -o "${OUT_DIR}/vayu_biod.f46.i27" \
    "${STAGE_DIR}/vayu_biod.c" "${STAGE_DIR}/inject_bio.c"
sign_with_entitlements "${OUT_DIR}/vayu_biod.f46.i27" "${ENTITLEMENTS}"

echo "==> Building passcoded.f46.i27 (arm64e, -fno-ptrauth-returns, pac_ret=0)"
"${CC}" "${COMMON_FLAGS[@]}" \
    -fobjc-arc \
    -I"${STAGE_DIR}" \
    -framework Foundation -framework IOKit -lobjc \
    -o "${OUT_DIR}/passcoded.f46.i27" \
    "${STAGE_DIR}/passcoded.m"
sign_with_entitlements "${OUT_DIR}/passcoded.f46.i27" "${ENTITLEMENTS}"

emit_i27_launchd_plists

verify_macho_arm64e_nopac "${OUT_DIR}/libhakios.bio.f46.i27.dylib" 0
verify_macho_arm64e_nopac "${OUT_DIR}/vayu_biod.f46.i27" 1
verify_macho_arm64e_nopac "${OUT_DIR}/passcoded.f46.i27" 1

ls -la "${OUT_DIR}"
echo "ALL F46-03 iOS 27 arm64e Touch ID userland artifacts built and verified (pac_ret=0)."

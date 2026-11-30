#!/bin/bash
# Pull the phone's firmware through su, for Android builds that restrict /vendor to root. Same directory and
# same files as pull-firmware.sh (firmware/vayu/, never committed); the files are staged under /data/local/tmp
# by a shell running as root, pulled from there, and the staging directory is removed again.
#
# usage: ./pull-firmware-root.sh
set -euo pipefail

HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
FW=$HERE/firmware/vayu
STAGE_HOST=$(mktemp -d "$HERE/.firmware-root.XXXXXX")
STAGE_PHONE=/data/local/tmp/hakios-fw
trap 'rm -rf "$STAGE_HOST"; adb shell "su -c '\''rm -rf $STAGE_PHONE'\''" >/dev/null 2>&1 || true' EXIT

adb get-state >/dev/null || { echo "pull-firmware-root.sh: no phone on adb (in Android, USB debugging on)" >&2; exit 1; }
# $STAGE_PHONE is this shell's; the rest is the phone's own shell and is quoted to reach it unexpanded
adb shell "su -c '
	rm -rf $STAGE_PHONE; mkdir -p $STAGE_PHONE
	cp /vendor/firmware/a630_sqe.fw /vendor/firmware/a640_gmu.bin /vendor/firmware/a640_zap.mdt $STAGE_PHONE/ 2>/dev/null
	cp /vendor/firmware/a640_zap.b0[0-2] $STAGE_PHONE/ 2>/dev/null
	cp /vendor/firmware/j20s_novatek_ts_fw0[12].bin $STAGE_PHONE/ 2>/dev/null
	for n in adsp modem slpi_vy; do
		cp /vendor/firmware_mnt/image/\$n.mdt /vendor/firmware_mnt/image/\$n.b[0-9][0-9] $STAGE_PHONE/ 2>/dev/null
	done
	for pat in wlanmdsp.mbn bdwlan.bin crbtfw*.tlv crnv*.bin; do
		p=\$(find /vendor -name \"\$pat\" 2>/dev/null | head -1)
		[ -n \"\$p\" ] && cp \"\$p\" $STAGE_PHONE/ 2>/dev/null
	done
	chmod -R a+rX $STAGE_PHONE'" >/dev/null

adb pull "$STAGE_PHONE" "$STAGE_HOST/hakios-fw" >/dev/null
mkdir -p "$FW"
# flat: the image's fw/ is one directory and the drivers read "/fw/<file>"
find "$STAGE_HOST/hakios-fw" -maxdepth 1 -type f -exec mv -f {} "$FW/" \;
echo "pull-firmware-root.sh: $FW: $(find "$FW" -maxdepth 1 -type f ! -name README.md | wc -l | tr -d ' ') files"

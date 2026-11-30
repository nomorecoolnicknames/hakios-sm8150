#!/bin/bash
# Pull the phone's own firmware out of its Android into firmware/vayu/ (never committed: it is the vendor's,
# .gitignore). The phone is in Android, on adb. scripts/link-firmware.sh links the directory into a kernel
# checkout's fw-vayu/, which userland/build.sh (DEVICE=vayu) copies flat into the image's fw/, where the
# vayu_* drivers look for it.
#
# usage: ./pull-firmware.sh
#
# Where Android keeps a file and what it is for is said beside each line: the paths are those of the stock
# vayu ROM, and they are the first thing to check when a file is not found. A file that is not there is told
# and skipped, not fatal. When Android refuses the reads (some ROMs restrict /vendor to root) use
# pull-firmware-root.sh, which stages them under su.
set -uo pipefail

HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
FW=$HERE/firmware/vayu
pulled=0
missing=()

pull() { # SOURCE...
	local f
	for f in "$@"; do
		if adb pull "$f" "$FW/" >/dev/null 2>&1; then
			pulled=$((pulled + 1))
		else
			missing+=("$f")
		fi
	done
}

find_pull() { # NAME: wherever the phone keeps it under /vendor
	local p
	p=$(adb shell "find /vendor -name '$1' 2>/dev/null | head -1" | tr -d '\r')
	if [ -n "$p" ] && adb pull "$p" "$FW/" >/dev/null 2>&1; then
		pulled=$((pulled + 1))
	else
		missing+=("$1 (not under /vendor)")
	fi
}

mkdir -p "$FW"
adb get-state >/dev/null || { echo "pull-firmware.sh: no phone on adb (in Android, USB debugging on)" >&2; exit 1; }

# GPU: the GMU image, the command processor's and the signed zap shader (vayu_adreno.c, "gpu=1 vayu_gpu=1")
pull /vendor/firmware/a630_sqe.fw /vendor/firmware/a640_gmu.bin /vendor/firmware/a640_zap.mdt \
	$(for i in 00 01 02; do echo /vendor/firmware/a640_zap.b$i; done)
# touch: the Novatek NT36675 is flashless, XNU downloads its firmware at every start (vayu_nvt.c)
pull /vendor/firmware/j20s_novatek_ts_fw01.bin /vendor/firmware/j20s_novatek_ts_fw02.bin
# the DSPs started by vayu_pas.c: audio, modem, sensors (slpi_vy)
for n in adsp modem slpi_vy; do
	pull /vendor/firmware_mnt/image/$n.mdt $(for i in $(seq -w 0 40); do echo /vendor/firmware_mnt/image/$n.b$i; done)
done
# Wi-Fi runs on the modem's DSP: the image the modem asks for over TFTP, and the board data (vayu_wifi.c)
find_pull wlanmdsp.mbn
find_pull bdwlan.bin
# Bluetooth controller firmware (vayu_bt.c)
find_pull 'crbtfw*.tlv'
find_pull 'crnv*.bin'

echo "pull-firmware.sh: $FW: $pulled pulled, $(find "$FW" -maxdepth 1 -type f ! -name README.md | wc -l | tr -d ' ') files there now"
if [ ${#missing[@]} -gt 0 ]; then
	echo "pull-firmware.sh: ${#missing[@]} of the files are not on the phone: $(printf '%s ' "${missing[@]:0:6}")"
	[ ${#missing[@]} -gt 6 ] && echo "pull-firmware.sh: ... and $(( ${#missing[@]} - 6 )) more"
	[ "$pulled" -eq 0 ] && echo "pull-firmware.sh: nothing was readable: pull-firmware-root.sh does the same through su" >&2
fi
echo "pull-firmware.sh: the camera tables (fw/camera-*.tab) are made from the sensor modules by tools/camtab.py"

#!/bin/bash
# Links this phone's firmware into a kernel checkout, so that a build finds it and nothing is copied twice:
#
#   <kernel>/fw-vayu/          firmware/vayu/ here, which userland/build.sh (DEVICE=vayu) copies flat into the
#                              image's fw/, where the vayu_* drivers read it as /fw/<file>;
#   <kernel>/firmware/vayu/    the same, where the modern tree keeps a phone's own files
#                              (firmware/README.md there).
#
# usage: scripts/link-firmware.sh /path/to/kernel-checkout
#
# Both are links: pull-firmware.sh fills firmware/vayu/ here once, and every checkout and every run reads that.
set -euo pipefail

HERE=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)
DEVICE_FW=$HERE/firmware/vayu
KERNEL=${1:-}
[ -n "$KERNEL" ] || { echo "usage: $0 /path/to/kernel-checkout" >&2; exit 2; }
KERNEL=$(cd "$KERNEL" && pwd)

link() { # SOURCE TARGET
	local source=$1 target=$2
	if [ -L "$target" ]; then
		ln -sfn "$source" "$target"
	elif [ -e "$target" ]; then
		echo "link-firmware.sh: refusing to replace $target (not a link)" >&2
		exit 1
	else
		ln -s "$source" "$target"
	fi
}

mkdir -p "$DEVICE_FW" "$KERNEL/userland" "$KERNEL/firmware"
link "$DEVICE_FW" "$KERNEL/fw-vayu"
link "$DEVICE_FW" "$KERNEL/firmware/vayu"
echo "link-firmware.sh: $KERNEL/fw-vayu and $KERNEL/firmware/vayu -> $DEVICE_FW ($(find "$DEVICE_FW" -maxdepth 1 -type f | wc -l | tr -d ' ') files)"
[ -n "$(ls -A "$DEVICE_FW")" ] || echo "link-firmware.sh: firmware/vayu/ is empty: ./pull-firmware.sh first"

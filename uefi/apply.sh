#!/bin/bash
# The vayu platform on HakiOS's UEFI: the kernel's own uefi/apply.sh, which puts the changes every port needs
# (mu-silicium.patch: the shim copies the payload behind the UEFI image to PAYLOAD_BASE, and the boot manager
# starts the loader instead of a menu; XnuLoader.[ch]) and this phone's platform into a clone of Mu-Silicium.
# The platform is the files/ directory beside this script: Mu-Silicium's own vayuPkg and vayu.toml. The
# phone's device tree is not among them: it is not in git, and uefi/build.sh keeps it in firmware/vayu/uefi/.
#
# usage: uefi/apply.sh            the platform applied to a clone
#        uefi/apply.sh --hook     the kernel's uefi/ directory (mu-silicium.patch and its files/), for build.sh
# env:   HAKIOS_KERNEL=/path/to/kernel-checkout   (default: the repository's parent, then its grandparent)
#
# Documentation/porting.md, step 2, is where the modern kernel keeps it: arch/arm64/boot/uefi/apply.sh. A
# checkout of the older layout has base/uefi/apply.sh, or uefi/apply.sh at its top.
set -euo pipefail

HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
mode=${1:-apply}
[ "$mode" = apply ] || [ "$mode" = --hook ] || { echo "usage: $0 [--hook]" >&2; exit 2; }

hook=
for k in "${HAKIOS_KERNEL:-}" "$HERE/../.." "$HERE/../../.." "$HERE/../../hackios-xnu-kernel-vayu" "$HERE/../../hakios-xnu-kernel"; do
	[ -n "$k" ] || continue
	for p in arch/arm64/boot/uefi base/uefi uefi devices/poco-x3-pro/uefi devices/poco-x5-pro/uefi; do
		[ -f "$k/$p/apply.sh" ] && [ -f "$k/$p/mu-silicium.patch" ] || continue
		c=$(cd "$k/$p" && pwd)
		[ "$c" = "$HERE" ] && continue          # this directory: ours, not the kernel's
		hook=$c
		break 2
	done
done
[ -n "$hook" ] || {
	echo "uefi/apply.sh: no uefi/apply.sh in a kernel checkout (arch/arm64/boot/uefi/, base/uefi/, uefi/)" >&2
	echo "uefi/apply.sh: point HAKIOS_KERNEL at one" >&2
	exit 1
}

[ "$mode" = --hook ] && { echo "$hook"; exit 0; }
echo "uefi/apply.sh: $hook" >&2
# the phone's name, as the kernel's script takes it (the SM7325 package's uefi/apply.sh calls it the same way)
exec "$hook/apply.sh" vayu

#!/bin/bash
# Pull the phone's own device tree over adb, and turn it into what a kernel checkout needs of it:
#
#   - phone.dtb, here (never committed, .gitignore): the tree the phone describes itself with. The port is
#     held against it -- dtc -I dtb -O dts phone.dtb > phone.dts, then, in a checkout of the modern kernel,
#     tools/boards.py compare vayu --dts phone.dts;
#   - soc.args, here (in git): the soc_* boot arguments the modem and the IPA drivers take, printed from that
#     tree by the kernel's tools/soc-args.py. The modern kernel has no soc-args.py: there these addresses are
#     keys of the package's soc.dtsi and boards.py validates them, so soc.args is left as it is.
#
# usage: ./pull-soc.sh
# env:   HAKIOS_KERNEL=/path/to/kernel-checkout   (default: this repository's parent, then its grandparent)
#
# Needs the phone in Android with adb. /sys/firmware/fdt is readable by everybody on most ROMs; where only root
# can read it, the tree is copied under su to a staging file the shell can read, pulled from there, and the
# staging file is removed again. Nothing but those two files is written.
set -e -o pipefail

here=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# a checkout of the kernel this repository is a package of, wherever it was put
kernel=
for c in "${HAKIOS_KERNEL:-}" "$here/.." "$here/../.."; do
	[ -n "$c" ] || continue
	c=$(cd "$c" 2>/dev/null && pwd) || continue
	if [ -f "$c/tools/soc-args.py" ] || [ -f "$c/tools/boards.py" ]; then kernel=$c; break; fi
done
[ -z "$kernel" ] || [ ! -d "$kernel/tools/macos-bin/platform-tools" ] || PATH=$kernel/tools/macos-bin/platform-tools:$PATH

adb get-state >/dev/null || { echo "pull-soc.sh: no phone on adb (in Android, USB debugging on)" >&2; exit 1; }
if ! adb pull /sys/firmware/fdt "$tmp/fdt" >/dev/null 2>&1; then
	stage=/data/local/tmp/hakios-fdt
	adb shell "su -c 'cat /sys/firmware/fdt > $stage && chmod 644 $stage'" >/dev/null 2>&1 || true
	got=0; adb pull "$stage" "$tmp/fdt" >/dev/null 2>&1 || got=1
	adb shell "su -c 'rm -f $stage'" >/dev/null 2>&1 || true
	[ "$got" -eq 0 ] || { echo "pull-soc.sh: cannot read /sys/firmware/fdt over adb, with or without su" >&2; exit 1; }
fi
mv -f "$tmp/fdt" "$here/phone.dtb"
echo "pull-soc.sh: $here/phone.dtb: $(stat -c %s "$here/phone.dtb") bytes of the phone's own tree"

if [ -n "$kernel" ] && [ -f "$kernel/tools/soc-args.py" ]; then
	# made aside and moved over, so that a failure leaves the soc.args that was there
	python3 "$kernel/tools/soc-args.py" "$here/phone.dtb" > "$tmp/soc.args"
	mv -f "$tmp/soc.args" "$here/soc.args"
	cat "$here/soc.args"
	echo "pull-soc.sh: wrote $here/soc.args (tools/soc-args.py of $kernel)"
else
	echo "pull-soc.sh: no tools/soc-args.py in a kernel checkout: soc.args left as it is"
fi

if [ -n "$kernel" ] && [ -f "$kernel/tools/boards.py" ]; then
	echo "pull-soc.sh: the tree kept here is what tools/boards.py compares the package with:"
	echo "  dtc -I dtb -O dts $here/phone.dtb > $here/phone.dts"
	echo "  cd $kernel && tools/boards.py compare vayu --dts $here/phone.dts"
fi

#!/bin/bash
# Build the patched Mu-Silicium UEFI for the POCO X3 Pro (vayu): Mu-Silicium's own vayuPkg with the changes
# every HakiOS UEFI port carries, put in by uefi/apply.sh from the kernel checkout, and leave what the boot
# image is made of in firmware/vayu/uefi/, which is not in git.
#
# usage: uefi/build.sh
# env:   HAKIOS_KERNEL=/path/to/kernel-checkout   the kernel's uefi/: mu-silicium.patch, XnuLoader.[ch]
#        MU=/path/to/Mu-Silicium   (default: beside this repository, then at the top of the kernel checkout)
#        VENV=/path/to/venv        (same)
#
# Idempotent: re-running keeps the clone, skips a patch that is already applied and reuses the venv. It writes
# nothing outside Mu-Silicium/, the venv and firmware/vayu/, and it flashes nothing.
set -euo pipefail

HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
OUT=$ROOT/firmware/vayu/uefi
BASE=$(cat "$HERE/BASE")
HOOK=${HOOK:-$("$HERE/apply.sh" --hook)}  # the kernel's uefi/, wherever that checkout is

# Mu-Silicium and the venv: beside this repository, or at the top of the kernel checkout this is a package of
for c in "$ROOT/../Mu-Silicium" "$ROOT/../../Mu-Silicium"; do [ -d "$c/.git" ] && MU_DEFAULT=$c && break; done
MU=${MU:-${MU_DEFAULT:-$ROOT/../Mu-Silicium}}
for c in "$ROOT/../venv" "$ROOT/../../venv"; do [ -x "$c/bin/python" ] && VENV_DEFAULT=$c && break; done
VENV=${VENV:-${VENV_DEFAULT:-$ROOT/../venv}}

if [ ! -d "$MU/.git" ]; then
	echo "build.sh: cloning Mu-Silicium at $BASE"
	mkdir -p "$(dirname "$MU")"
	git init -q "$MU"
	git -C "$MU" remote add origin https://github.com/Project-Silicium/Mu-Silicium.git
	git -C "$MU" fetch --depth 1 origin "$BASE"
	git -C "$MU" checkout -q FETCH_HEAD
fi

cd "$MU"
# top-level submodules only; stuart --update brings what the build needs
git submodule update --init --depth 1
# Mu_Basecore's own submodules, one level (MdePkg.dec / SecurityPkg.dec name include paths inside them:
# mipisyst, libfdt, brotli, libspdm, ...); their nested OpenSSL/test trees are still left out
git -C Mu_Basecore submodule update --init --depth 1

# Mu-Silicium's RequiredSubmodule second argument is "recursive", not "required": keep the test-only
# OpenSSL/SPDM trees out of the update
if git apply --reverse --check "$HERE/no-recursive-submodules.patch" >/dev/null 2>&1; then
	echo "build.sh: no-recursion patch already applied"
else
	echo "build.sh: applying no-recursion patch"
	git apply --whitespace=nowarn "$HERE/no-recursive-submodules.patch"
fi

# mu_nasm comes through NuGet, which needs Mono; without Mono use the system nasm (the kernel's uefi/README.md)
if ! command -v mono >/dev/null 2>&1; then
	command -v nasm >/dev/null || { echo "build.sh: install nasm (or Mono)" >&2; exit 1; }
	D=Mu_Basecore/BaseTools/Bin/mu_nasm_extdep
	mkdir -p "$D/Linux-x86-64"
	echo 'version: 20016.1.1' > "$D/extdep_state.yaml"
	ln -sf "$(command -v nasm)" "$(command -v ndisasm)" "$D/Linux-x86-64/"
fi

# the changes every port carries: mu-silicium.patch and XnuLoader.[ch], from the kernel's uefi/
if git apply --reverse --check "$HOOK/mu-silicium.patch" >/dev/null 2>&1; then
	echo "build.sh: XNUP patch already applied"
else
	echo "build.sh: applying XNUP patch"
	git apply --whitespace=nowarn "$HOOK/mu-silicium.patch"
fi
DEST=Silicon/Silicium/SiliciumPkg/Library/BootManagerLib
mkdir -p "$DEST"
cp "$HOOK/files/$DEST/XnuLoader.c" "$HOOK/files/$DEST/XnuLoader.h" "$DEST/"

if [ ! -x "$VENV/bin/python" ]; then
	echo "build.sh: creating $VENV"
	python3 -m venv "$VENV"
	"$VENV/bin/pip" install -q --upgrade pip
fi
"$VENV/bin/pip" install -q -r pip-requirements.txt

echo "build.sh: building vayuPkg"
source "$VENV/bin/activate"
python3 build_uefi.py -d vayu -r RELEASE

FD="$MU/Build/vayuPkg/RELEASE_CLANGPDB/FV/SILICIUM_UEFI.fd"
[ -f "$FD" ] || { echo "build.sh: no $FD" >&2; exit 1; }
# the phone's files, where nothing of git reads them: firmware/vayu/README.md says who does
mkdir -p "$OUT"
cp -f "$FD" "$OUT/SILICIUM_UEFI.fd"
if [ -f "$MU/Resources/DTBs/vayu.dtb" ]; then
	cp -f "$MU/Resources/DTBs/vayu.dtb" "$OUT/device-tree.dtb"
else
	echo "build.sh: no Resources/DTBs/vayu.dtb in the clone: firmware/vayu/uefi/device-tree.dtb left as it was" >&2
fi

for f in SILICIUM_UEFI.fd device-tree.dtb; do
	[ -f "$OUT/$f" ] && echo "build.sh: $OUT/$f ($(stat -c %s "$OUT/$f") bytes) sha256 $(sha256sum "$OUT/$f" | cut -d' ' -f1)"
done
# the shim is not this build's: mkxnuimg.py makes it from Mu-Silicium/BootShim with FD_BASE, FD_SIZE
# (boot.conf) and PAYLOAD_BASE, so it belongs to the image, not to firmware/
echo "build.sh: BootShim.bin is made by mkxnuimg.py at image time; nothing else is written"

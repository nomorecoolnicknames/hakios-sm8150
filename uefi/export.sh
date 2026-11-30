#!/bin/bash
# Save the vayu platform out of a Mu-Silicium clone into files/ here (uefi/export.sh runs this; the common
# changes are the kernel's uefi/, not this). Text only: the phone's device tree goes to firmware/vayu/uefi/,
# which is not in git (firmware/vayu/README.md).
#
# usage: uefi/export.sh
# env:   MU=/path/to/Mu-Silicium   (default: beside this repository, then at the top of the kernel checkout)
set -euo pipefail

cd "$(dirname "$(readlink -f "$0")")"
ROOT=$(cd .. && pwd)
for c in "$ROOT/../Mu-Silicium" "$ROOT/../../Mu-Silicium"; do [ -d "$c" ] && MU_DEFAULT=$c && break; done
MU=${MU:-${MU_DEFAULT:-$ROOT/../Mu-Silicium}}
OUT=$ROOT/firmware/vayu/uefi
[ -d "$MU/Platforms/Xiaomi/vayuPkg" ] || { echo "export.sh: no $MU/Platforms/Xiaomi/vayuPkg" >&2; exit 1; }

rm -rf files
mkdir -p files/Resources/Configs files/Platforms/Xiaomi "$OUT"
cp -r "$MU/Platforms/Xiaomi/vayuPkg" files/Platforms/Xiaomi/
cp "$MU/Resources/Configs/vayu.toml" files/Resources/Configs/
cp "$MU/Resources/DTBs/vayu.dtb" "$OUT/device-tree.dtb"
find files -name __pycache__ -prune -exec rm -rf {} +
echo "export.sh: files/: $(find files -type f | wc -l | tr -d ' ') files; $OUT/device-tree.dtb, not in git"

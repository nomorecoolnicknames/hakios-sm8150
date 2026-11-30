# firmware/vayu/

What belongs to this phone and is never published: the vendor's files and the UEFI built for it, kept here
by name for the tools that look for them. Git ignores everything in this directory but this file
(the repository's `.gitignore`), and nothing in a clone has any of it.

```
firmware/vayu/
  uefi/SILICIUM_UEFI.fd     the phone's UEFI, built for it (uefi/build.sh; Mu-Silicium
                            Build/vayuPkg/RELEASE_CLANGPDB/FV/)
  uefi/device-tree.dtb      the phone's device tree, as its UEFI port has it (Mu-Silicium
                            Resources/DTBs/vayu.dtb; uefi/build.sh and uefi/export.sh write it here, never into
                            files/, which is in git)
  uefi/BootShim.bin         the shim that starts the UEFI, when Mu-Silicium's BootShim was built for these
                            addresses; mkxnuimg.py otherwise makes it at image time from FD_BASE and FD_SIZE
                            in boot.conf, which is why it is the one file here that may be absent
  *.bin, *.mdt, *.fw, ...   the firmware of the parts, pulled off the phone's own Android by pull-firmware.sh
```

| Who reads it | What |
| --- | --- |
| `uefi/verify-bootimg.py`, `uefi/build.sh` | `uefi/`: the UEFI, the tree and the shim the boot image is made of |
| `scripts/link-firmware.sh` | everything: linked into a kernel checkout's `fw-vayu/`, which `userland/build.sh` copies flat into the image's `fw/` |
| the kernel's drivers at run time | `/fw/<file>` inside the image: the GPU's (`vayu_adreno.c`), the DSPs' (`vayu_pas.c`), Wi-Fi (`vayu_wifi.c`), Bluetooth (`vayu_bt.c`), the touch controller's (`vayu_nvt.c`) |

The device tree that a build reads for its addresses is not here either: `pull-soc.sh` leaves the phone's own
tree in `phone.dtb` at the top of the repository (ignored), and the addresses taken from it are in `soc.args`.

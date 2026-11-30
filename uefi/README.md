# UEFI for vayu

Mu-Silicium has its own port for this phone (`Platforms/Xiaomi/vayuPkg`); HakiOS uses it as it is. What
HakiOS adds is the change every port needs, kept once in the kernel's `uefi/`
(`arch/arm64/boot/uefi/`: `Documentation/porting.md`, step 2):

- `mu-silicium.patch`: `BootShim/BootShim.S` copies the "XNUP" container behind the UEFI image to
  `PAYLOAD_BASE` (0xF0000000), and `BootManagerLib` starts `XnuLoader` instead of the boot menu;
- `files/Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/XnuLoader.[ch]`: the loader's entry point.

Here, the phone's own platform is `files/`: Mu-Silicium's `vayuPkg` and its `vayu.toml`, both written by
`export.sh` and both text. The phone's device tree is **not** here: it is not in git, and `build.sh` writes it
to `firmware/vayu/uefi/device-tree.dtb`, where the tools that make a boot image find it
([firmware/vayu/README.md](../firmware/vayu/README.md)).

| File | What |
|---|---|
| `apply.sh` | the platform on a clone: the kernel's `uefi/apply.sh` with `vayu` (`HAKIOS_KERNEL=` says which checkout) |
| `build.sh` | the clone, the patches, the build; leaves the UEFI and the tree in `firmware/vayu/uefi/` |
| `export.sh` | saves `vayuPkg` and `vayu.toml` from a clone into `files/`, the tree into `firmware/vayu/uefi/` |
| `BASE` | the Mu-Silicium commit the port is made on (the same as the POCO X5 Pro's) |
| `no-recursive-submodules.patch` | Mu-Silicium's `RequiredSubmodule` second argument is `recursive`, not `required`; for vayu it is set to `False` for `Mu_Basecore` and the OpenSSL tree, so `stuart --update` does not fetch OpenSSL's test-only trees, which the build does not need |
| `verify-bootimg.py` | checks an image before it is booted: the Android header, that the decompressed kernel is `BootShim + SILICIUM_UEFI.fd + XNUP payload`, the payload's `platform=vayu` entry and the appended device tree |

## Build

Packages as in Mu-Silicium's `setup_env.sh`. From the top of this repository:

```sh
uefi/build.sh                     # -> Mu-Silicium/Build/vayuPkg/RELEASE_CLANGPDB/FV/,
                                  #    firmware/vayu/uefi/{SILICIUM_UEFI.fd,device-tree.dtb}
export DEVICE=vayu
./xl enter                       # makes the boot image (mkxnuimg.py) and boots it with fastboot
```

`build.sh` writes nothing outside `Mu-Silicium/`, the venv and `firmware/vayu/`, and flashes nothing. It is
idempotent: run it again and it keeps the clone and skips a patch that is already applied.

Verify an image the same way, without booting it (both paths are the defaults):

```sh
uefi/verify-bootimg.py xnu-usb.img --platform vayu
```

The output is reproducible: the loader is linked with `/Brepro` and `mkxnuimg.py` writes the gzip header with
`mtime=0`, so two builds from the same inputs give the same bytes.

## Addresses

| Item | Value | Source |
|---|---|---|
| UEFI image base | `0x9FC00000` | Mu-Silicium `Resources/Configs/vayu.toml` and `vayuPkg` (`boot.conf` `FD_BASE`) |
| UEFI image size | `0x300000` | `vayu.toml` (`uefi_fd.size`) (`boot.conf` `FD_SIZE`) |
| Payload base | `0xF0000000` | `conventions.h` in the kernel's `arch/arm64/boot/src/` (`PAYLOAD_BASE`, 64 MB); free RAM above the UEFI memory map |
| Framebuffer | `0x9C000000` | the loader's own log on the phone: `display 1080 x 2400 at 9c000000` |

In a checkout of the modern kernel these three are keys of the board file rather than `boot.conf`: `uefi { fd-base; fd-size; }` and `loader { fb-base; }` of `board.dts`, and `mkboot.py` reads them from there. `boot.conf` at the top of this repository is what `mkxnuimg.py` and `xl` read today, and it says the same numbers.

`mkxnuimg.py` builds the boot shim from `Mu-Silicium/BootShim` with these addresses. The prebuilt
`BootShim.bin` of the POCO X5 Pro is for its own addresses and is not used for this phone.

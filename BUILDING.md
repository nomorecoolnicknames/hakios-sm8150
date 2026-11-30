# Building this phone

This repository describes one phone for the HakiOS kernel: `board.dts` (what the phone has and where), `soc.dtsi`
(where its chip's blocks are), and `README.md` (what works on it, and how that was seen). The kernel, the loader and
every driver are in the kernel's repository; nothing of them is copied here. Every file and directory of a
repository like this one, who writes it and whether it is committed: the kernel's
[Documentation/porting.md](https://github.com/oosexgang/hakios-xnu-kernel/blob/HEAD/Documentation/porting.md), "Or keep
it in a repository of your own".

In a checkout of the kernel's repository:

```sh
make phone FROM=URL-OF-THIS-REPOSITORY DEVICE=vayu   # this package brought in, the kernel and the loader built, one image
make image DEVICE=vayu DEFCONFIG=phone_look          # again, for another kind of run
make publish DEVICE=vayu REPO=PATH-OF-A-CHECKOUT-OF-THIS-REPOSITORY   # the image into images/ here
```

`FROM=` also takes the directory of a checkout of this repository, for work that is not pushed yet. The image is
`build/images/vayu/` of the kernel's checkout; it has a `boot.img` for `fastboot boot` when the phone's UEFI build is
in `firmware/vayu/uefi/` there and `board.dts` has a `uefi { }` section
([Documentation/porting.md](https://github.com/oosexgang/hakios-xnu-kernel/blob/HEAD/Documentation/porting.md), step 2).
That directory holds `SILICIUM_UEFI.fd`, `BootShim.bin` and `device-tree.dtb`, which are the vendor's and yours: they
are never committed here either (`.gitignore`).

To run it from the phone's RAM (nothing is written to its storage) with the kernel's `./bench`:

```sh
BENCH_BOARD=vayu make ready      # what the runs need, all here? before the phone is connected
BENCH_BOARD=vayu make day        # the runs in order; their logs and a summary in logs/day-TIME/
```

`tools/device.py add --from URL#v1` takes this repository at a tag or a commit, `tools/device.py update vayu` takes it
again as it is now; `tools/boards.py check` says what is not right in it yet and `tools/boards.py status vayu` what the
phone can turn on next. Both are checked here on every push (`.github/workflows/check.yml`), without a phone.

## The phone's own files

These are this repository's, not the kernel's, and each is run by hand:

| File | What it does |
| --- | --- |
| `pull-firmware.sh` | takes the phone's vendor firmware off it, over `adb`, into `firmware/vayu/<category>/` (never committed) |
| `pull-firmware-root.sh` | the same through `su`, where Android refuses a plain `adb pull` |
| `pull-soc.sh` | reads the phone's own device tree over `adb` and writes `soc.args` through the kernel's `tools/soc-args.py` |
| `uefi/` | Mu-Silicium's `vayuPkg` platform with this port's XNU hook, and the script that builds it ([README](uefi/README.md)) |
| `tools/` | the camera's sensor tables (`camtab.py`) and a preview of the partition plan (`gpt-plan.py`; it writes nothing to a phone) |
| `userland/` | the phone's own user-space programs, built from the port's tree |

## What is not here, and never is

- Apple's files: no IPSW, no system image, no identity made from one. An image published in `images/` carries none;
  whoever boots it gives it their own (`tools/image.py personalize` in the kernel's checkout).
- The phone's device tree as Android has it, and its firmware files: they are the vendor's.
- The UEFI build (`firmware/vayu/uefi/`) unless you may publish its vendor's drivers: then
  `tools/image.py publish --with-uefi` puts `boot.img` beside the payload.

`.gitignore` keeps the usual ones out, and `tools/device.py add` leaves the same files where they are when it brings
the package in from a directory; the check in `.github/workflows/` holds every push to the kernel's checks of a
package.

## The lines this phone runs today

`board.dts` and `soc.dtsi` describe the phone for the kernel's current tree, and nothing of that tree has been started
on this phone yet. What runs on it now is built from the port's own repository
([hackios-xnu-kernel-vayu](https://github.com/nomorecoolnicknames/hackios-xnu-kernel-vayu)): three lines, iOS 16.5,
macOS 13.4 and iOS 27, whose state is in [README.md](README.md). Their boot arguments and images are there too.

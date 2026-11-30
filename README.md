# POCO X3 Pro (`vayu`, Qualcomm SM8150)

| | |
| --- | --- |
| Device | Xiaomi POCO X3 Pro (`vayu`; the bootloader answers `vayu` to `fastboot getvar product`) |
| SoC | Qualcomm SM8150-AC, "Snapdragon 860" (`msmnile`); `soc.dtsi` |
| State | Three Darwin lines run on this phone: iOS 16.5 and macOS 13.4 from RAM, iOS 27 with its root read off the phone's own storage and copied on write into RAM. The last runs were on 30 November 2026, and iOS 27's was 22 minutes with no panic. Nothing of the kernel's current tree has been started on it yet, so `board.dts` and `soc.dtsi` describe the hardware and list only what the phone's own drivers have already driven. |

This repository is the phone: `board.dts` (what it has and where), `soc.dtsi` (where its chip's blocks are), and what
belongs to it alone — its UEFI platform, its firmware and partition scripts, its user-space programs. The kernel, the
loader and the drivers are in the kernel's repository; how a build takes this package in is [BUILDING.md](BUILDING.md).

## What is here

| File | What |
| --- | --- |
| `board.dts` | the phone for the kernel's current tree: its features, keys, partition, loader, UEFI, boot arguments, and the numbers of the parts no section of that tree covers yet |
| `soc.dtsi` | the chip: the machine the loader describes, clock controllers, display, pins, PMIC arbiter, SMMU, the way to the other processors, RPMh, temperature, the OSM's frequency groups |
| `BUILDING.md` | how a kernel checkout builds an image for this phone, and what this repository never holds |
| `pull-firmware.sh`, `pull-firmware-root.sh` | the phone's vendor firmware, off the phone into `firmware/vayu/` (never committed) |
| `pull-soc.sh`, `soc.args` | the phone's own device tree turned into the `soc_*` boot arguments the port's modem and IPA code reads |
| `uefi/` | Mu-Silicium's `vayuPkg` with the port's XNU hook, and the script that builds it ([README](uefi/README.md)) |
| `tools/` | `camtab.py` (the camera's sensor tables), `gpt-plan.py` (a preview of the partition plan; it writes nothing to a phone) |
| `userland/` | this phone's user-space programs (audio and camera plugins, the media importer, the IR test) |

## State

What was seen on the phone and when. "Compiles" and "passes the host tests" are not in this table: every line below
was a run on the phone, from RAM unless it says otherwise.

### iOS 16.5 (XNU 8796, the iOS 16.5 line)

Last runs: 30 November 2026, 12:07–12:38 UTC (battery 85 %).

| What | Is |
| --- | --- |
| Boot to the home screen, frames on the panel | works |
| Touch (Novatek NT36675 on QUP SPI), buttons, haptics, torch | works |
| Sound from the speaker (TAS2562/TAS2564 through the ADSP) | works; the 3.5 mm jack stays silent |
| Wi-Fi (WCN3990 on the modem's DSP) | works: passive scan, a network joined, HTTP 200 |
| Cellular | registration and a data session (IPv4 `/30` on `pdp_ip0`) |
| USB networking | works (`en2`: DHCP, HTTP 200) |
| Bluetooth | the controller and inquiry work; pairing fails, iOS never sends `0x042c` |
| Mobile data | **does not work**: uplink packets go out, nothing comes back (IPA counters 0) |
| SMS, calls | not confirmed |
| Cameras | last seen on 19 November (main camera stills, ~7.6 fps video); not run since |
| App Store, `mobileactivationd` | hangs; 40 SIGTRAPs in `mobileactivationd`, an HFSX volume reported inconsistent |
| Long runs | frames stall with less than 50 % charge (SDP hold) |

### macOS 13.4 (Darwin 22.5, `22F66`, the macOS 13.4 line)

Last runs: 30 November 2026, 10:47–12:06 UTC (battery 89→85 %).

| What | Is |
| --- | --- |
| WindowServer, wallpaper and the translucent Dock | works, one launch and no panic |
| Cursor under the finger, rotation, the volume keys' HUD | works |
| System Settings, Firefox 115 with real pages | works |
| The GPU | **not used yet**: a software Metal front end draws; the Adreno 640 and the MDP have not been exercised from this line |
| Firefox's own process | SIGILL on `EOR3` unless the build carries `vayu_emu84=1` |
| Sound | both amplifiers are on, but CoreAudio does not list the phone's speaker; what comes out is quiet and mono |
| Wi-Fi, cameras | not run on this line |

### iOS 27 (XNU 12377, the iOS 27 line)

Last run: 30 November 2026, 10:23–10:46 UTC: 22 minutes, `rc=0`, **no panic**, 25 928 log lines.

| What | Is |
| --- | --- |
| Boot from the phone's own storage | works: `ufsroot0 is ios27, 24576 MB, RAM-COW`, HFS mounted read-write, `switch_root 0` |
| Home screen, Control Center, Settings, Mail, Files, Messages | they open; 306–330 presents per 5 s |
| Touch (through the eyes' TCP port) | works |
| Several cores | works with `vayu_sched_scan_fix=1`; before the fix, nine runs of the same images panicked with interrupts held disabled for 625 µs or more (the scan in `sched_clutch_thread_update_scan`, 619 µs) |
| `backboardd` | SIGABRT in `push_surface` after a failed 638-page contiguous allocation; the cause is not proved |
| Photos, Music | crash |
| Widgets | white; a 1058/1080 band |
| Idle sleep | does not come back |
| Cameras, Bluetooth, Wi-Fi, sound | no run of this line has been made with them |

### The phone's storage

| What | Is |
| --- | --- |
| `boot` | the iOS 16.5 line's RAM-disk image (25 November). Android no longer boots from it; Android is started from a RAM image when it is needed |
| Unit 0's table | rewritten on 25 November: `userdata` shortened, `darwin` (entry 33, 24 GiB) untouched, `ios27` (entry 34, 24 GiB) added |
| `darwin` | the port's own partition, where the kernel may write: root, oscryptex and appcryptex were written and read back on 18 November, and `var_store` keeps `/private/var` in its slots. `board.dts` `storage { }` has its GPT entry |
| Standalone boot from `boot` | worked on 18 November (root from `darwin`, both cryptexes from storage, the command port answering after 81 s); later RAM images have since used `boot` |
| The bootloader, `modemst`, `fsg`, `persist`, PMIC | never written by this port |

## Boot arguments

The machine's own, in `board.dts` `boot { }`: `bootcpu=7 cpus=8` (the kernel starts on the last core, all eight),
`fb_threads=6` (six processors copy frames to the panel) and `vtimer_intid=19` — this chip wires the arch timer's
virtual interrupt to INTID 19, and with the kernel's default (27, the POCO X5 Pro's and QEMU's) no timer interrupt
arrives and the kernel stops at its first wait. `pexpert/arm64/VAYU.h` of the port's tree has the arithmetic.

The three lines add their own, one switch for each driver, all off unless given: `touchscreen=1 nvt_qup=1`,
`gpu=1 vayu_gpu=1 vayu_keep=1`, `cpufreq=1 cpufreq_vayu=1`, `buttons=1`, `ufs=2 root_apfs=ufs_darwin ufs_write=1
var_store=1`, `vayu_cmd_db=0x85f20000`, `battery=1`, `vayu_wled=2`, `vayu_cell=…` (its bring-up is a step at a time:
`vayu_cell_online=1`, `vayu_cell_provision=1`, `vayu_cell_register=1`, `vayu_cell_data=1`), `vayu_audio=…`,
`vayu_camera=…`, `vayu_bt=…`, `vayu_wifi=…`, `vayu_nfc=…`, `vayu_ir=…`, and `vayu_sched_scan_fix=1` for iOS 27's
interrupt scan. The head of each `vayu_*` file in the port's tree lists the rest. Anything that writes to a pin
controller outside what the loader prepared is behind an explicit opt-in (`..._xnu_tlmm=1`).

A run is stopped by the loader's timer (`loader_return_after=…`), not by a watchdog: **this phone's SMC watchdog is
not available**, so a hung run needs a power cycle. Do not start one unattended.

## Where the values come from

| Section of the two files | From |
| --- | --- |
| `board.dts` `buttons { }` | the phone's keys driver: the PM8150's power-on block and its GPIO6, both on SPMI slave 0 |
| `board.dts` `storage { }` | the phone's own partition table, as the port's loader checks it before any write (`darwin_vayu`) |
| `board.dts` `loader { }`, `uefi { }` | the port's loader (`platform_vayu`) and [uefi/README.md](uefi/README.md): the framebuffer the firmware reports at `0x9C000000`, the UEFI image at `0x9FC00000` |
| `board.dts` `boot { }` | the runs above, and the timer line in `pexpert/arm64/VAYU.h` |
| `board.dts` `backlight { }`, the foot of the file | the phone's driver of each part; the parts with no section yet are there with their numbers |
| `soc.dtsi` `platform { }`, `spmi { }`, `ipc { }`, `rpmh { }`, `thermal { }`, `cpufreq { }` | the loader's `platform_vayu` and the phone's drivers (`vayu_pas.c`, `vayu_rpmh.c`, `vayu_cpufreq.c`, `vayu_wled.c`) |
| `soc.dtsi` `clocks { }`, `display { }`, `pins { }`, `smmu { }` | the SoC's nodes in the phone's Android device tree, and the phone's drivers for the pins, the streams and the MDP's interface |

The phone's Android device tree itself is never committed, and neither is any firmware: `pull-firmware.sh` and
`pull-soc.sh` take what is needed off the phone into a directory `git` ignores.

## What a boot needs besides this package

The kernel and the loader (the kernel's repository), the UEFI build for this phone in `firmware/vayu/uefi/`
([uefi/README.md](uefi/README.md)), the vendor firmware off the same phone (`pull-firmware.sh`), and Darwin's own
files, which come from an IPSW of yours. None of the last two is published here.

## Notes

- Reading is free and writing is not: the kernel writes only inside `darwin`, and only past block 2097152
  (`write-first`); everything below it is the build's. The loader checks the partition's name, both GUIDs, its bounds
  and the block size before it allows a write at all.
- The current tree's board-table build has not run here. `tools/boards.py status vayu` in a kernel checkout says what
  each of its features still needs: a part whose section asks for a chip this phone does not have (the Adreno 640
  against `gpu-a660`, the Novatek controller against the Goodix and FocalTech drivers, the TAS2562/TAS2564 amplifiers,
  the WCN3990, the PM8150B's haptics, the WCD934x) gets none until its own driver exists.
- The lines that run today are older than the phone's own drivers' newest work: a change is tried on the phone first,
  from RAM, one variable at a time, and only then believed.

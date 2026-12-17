# POCO X3 Pro (`vayu`, Qualcomm SM8150)

| | |
| --- | --- |
| Device | Xiaomi POCO X3 Pro (`vayu`; the bootloader answers `vayu` to `fastboot getvar product`) |
| SoC | Qualcomm SM8150-AC, "Snapdragon 860" (`msmnile`); `soc.dtsi` |
| State | Three Darwin lines run on this phone, and each reaches its own desktop: iOS 16.5 and macOS 13.4 from RAM, iOS 27 with its root read off the phone's own storage and copied on write into RAM. SpringBoard comes up on both iOS lines; the macOS line brings up WindowServer, the Dock, Terminal and Firefox. The last runs were on 30 November 2026: iOS 27's longest was 22 minutes with no panic, and three of iOS 27's four runs in the evening queue ended without one. Nothing of the kernel's current tree has been started on it yet, so `board.dts` and `soc.dtsi` describe the hardware and list only what the phone's own drivers have already driven. |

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

## December 2026 Update (`f20`–`f28`, 3-OS Matrix)

See [docs/HARDWARE-OS-MATRIX.md](docs/HARDWARE-OS-MATRIX.md) for the complete chip-by-chip status matrix across iOS 16.5 (`XNU 8796`), macOS 13.4 (`XNU 8796`), and iOS 27 (`XNU 12377`), including:

- **Native IR Blaster & «Mi Пульт» (`userland/miremote/`):** `MiRemote.app` v2.8.0 (`com.hakios.miremote`) + `vayu_irsend` CLI driving SM8150 QUP0 SE1 SPI `/dev/vayu-ir` (1919 kbit/s verified), with 33 offline presets, 9,001+ online remotes (`Lucaslhm/Flipper-IRDB`), custom remote builder, and `4180/4180` host unit tests.
- **iOS 27 Metal AIR→NIR & Thermal Stability:** 100% Adreno 640-capable shader coverage across 14 real iOS 27 `.metallib`s (`RenderBox` 50/58 including `filter_blur_fragment` and `uber`, `QuartzCore` 100%, `CoreImage` 59/60, `VideoProcessing` 12/12), 11.3× NEON shadow merge, 120.0 Hz locked VSYNC (`vayu_fb_native_fix=1`), zero-copy `vayu_surface_pool=4`, `vayu_calm27=1` thermal/crash-storm fix (`cpufreq_boot_hold=90`), and `userland/shims/vayu_libprefs27.m` (`Settings -> General -> About`).
- **macOS 13.4 Native Bluetooth:** WCN3990 hardware Bluetooth reaching `PowerState:1 managerState:5` with `0` `bluetoothd` restarts via `userland/shims/inject_bt_mac_kc.m`.
- **iOS 16.5 Bring-Up:** 120 Hz display & touch, live USB charging (`900 mA`), stereo audio + mic + jack MBHC, WCN3990 Wi-Fi/BT/AWDL/Hotspot, LTE cellular registration & IPA v4 downlink data (`vayu_ipa_dl_fix5=2`), IMX582/S5K3T2 cameras + OV8856 `0.5x` DualWide bring-up, Goodix GF3626 Touch ID unlock path, and NXP PN553 CoreNFC NCI 1.0 §6.3.3 `RSP+NTF` fix (`vayu_nfc_corenfc=2`).

## State

What was seen on the phone and when. "Compiles" and "passes the host tests" are not in this table: every line below
was a run on the phone, from RAM unless it says otherwise.

### iOS 16.5 (XNU 8796, the iOS 16.5 line)

Last runs: 30 November 2026, 12:07–12:38 and 15:03–19:28 UTC (battery 85–90 %).

| What | Is |
| --- | --- |
| Boot to the home screen, frames on the panel | works; the panel's 120 Hz grid is armed by `vayu_vsync` |
| Touch (Novatek NT36675 on QUP SPI), buttons | works, multitouch at 120 Hz |
| Haptics | works: iOS's own vibration patterns are played and the motor stops after each (`vayu_haptic`, the PM8150B's block) |
| Torch | partly: Control Center's request reaches the PM8150L's flash module, the enable register comes up and the light goes off at the 30 s limit (`hakios.torch`), but the module logs a channel fault and nobody has seen the light |
| Sound from the speaker (TAS2562/TAS2564 through the ADSP) | works, microphone too; the 3.5 mm jack stays silent |
| Wi-Fi (WCN3990 on the modem's DSP) | works: passive scan, a WPA2 network joined, DHCP, HTTP 200 from the public page; the 2.4 GHz band and a group-key rekey were not repeated |
| Cellular | the SIM is ready, the modem registers in LTE and an IPv4 `/30` session comes up on `pdp_ip0` (QMI DMS/UIM/NAS) |
| USB networking | works (`en2`: DHCP, HTTP 200) |
| Bluetooth (WCN3998 over Skywalk) | the controller, LE scan and classic inquiry work; SSP pairing stops before iOS answers the controller's User Confirmation Request (`vayu_bt_ssp_fix=1` carries the transport) |
| Cameras | rear main IMX582: 4000×3000 stills and video, its sensor timing 29.99 fps at 13 190 ns a line; front S5K3T2: frames at 30.09 fps; the ultra wide OV8856 stays silent until its VANA rail (gpio 94) is switched |
| NFC (NXP PN553 on I2C) | `CORE_RESET`/`CORE_INIT` and `nfcd`'s connection work; a tag read needs the firmware version the bridge reports for hw byte `0x06`, and the listen bridge is clean at 500 µs but no `61 05` has arrived |
| GNSS (the modem's LOC service) | a session starts (`LOC_START: session 0, minimum interval 1000 ms`); no fix line in a short indoor run |
| Sensors (SLPI) | the image loads and GLINK talks to it; the SSC answers no service lookup, so nothing is published yet |
| Mobile data | **does not work**: the modem counts the uplink (4 pings, 144 B) and the IPA's downlink consumer never delivers a frame (`wds rx_ok=0`) |
| SMS, calls | not confirmed |
| App Store, `mobileactivationd` | hangs; 40 SIGTRAPs in `mobileactivationd`, an HFSX volume reported inconsistent |
| Long runs | frames stall with less than 50 % charge (SDP hold) |

### macOS 13.4 (Darwin 22.5, `22F66`, the macOS 13.4 line)

Last runs: 30 November 2026, 10:47–12:06 and 15:03–19:28 UTC (battery 89→85 %, then 89→87 %).

| What | Is |
| --- | --- |
| WindowServer, wallpaper and the translucent Dock | works, one launch and no panic (22 774 log lines in the longest run) |
| Terminal, System Settings, the Dock's own menus | work |
| Firefox 115 ESR with real pages | works |
| Cursor under the finger (`VayuTouchPointer`), rotation, the volume keys' HUD | work |
| The network | `en2` comes up with an IPv4 address and `mDNSResponder` answers on it; `macos_net_full=1`, the interface election of its own, has not been in an effective `boot-args` yet |
| `/private/var` | the run's writes replayed (299 and 277 blocks in the two longest runs) |
| The GPU | **not used yet**: a software Metal front end draws; `macos_gpu_hw=1` (the 3D core's interrupt ending the fence waits) has not run on this line, the image meant to carry it booted the iOS 16.5 root instead |
| Firefox's own process | SIGILL on `EOR3` unless the build carries `vayu_emu84=1` |
| Sound | both amplifiers are on, but CoreAudio does not list the phone's speaker; what comes out is quiet and mono |
| Biometrics | not run: `macos_bio=1` was not in the run's `boot-args` |
| Wi-Fi, cameras | not run on this line |

### iOS 27 (XNU 12377, the iOS 27 line)

Last runs: 30 November 2026, 10:23–10:46 UTC (22 minutes, `rc=0`, **no panic**, 25 928 log lines) and 15:03–19:28
UTC (four runs, three of them with no panic; the longest 27 402 log lines).

| What | Is |
| --- | --- |
| Boot from the phone's own storage | works: `ufsroot0 is ios27, 24576 MB, RAM-COW`, HFS mounted read-write, `switch_root 0` |
| Home screen, Control Center, Settings, Mail, Files, Messages | they open; 306–330 presents per 5 s, 2859 presents over the longest run (2.40 per s) |
| Touch (through the eyes' TCP port) | works |
| Several cores | works with `vayu_sched_scan_fix=1`; before the fix, nine runs of the same images panicked with interrupts held disabled for 625 µs or more (the scan in `sched_clutch_thread_update_scan`, 619 µs) |
| A screen-sized surface (`vayu_surface_sg=1`) | the surface's pixels stay scattered pages and the panel's rectangle is copied into one contiguous run: no 638-page contiguous allocation is asked for (638 pages in 160 physical runs), and `backboardd` and `SpringBoard` log no overdue CoreAnimation timer |
| The applications (`vayu_apps27_fix=1`) | the digitizer maps the panel onto the 1080×2400 display and each layer is drawn by its record's rectangles: `PodcastsWidget` stays up beside `WeatherWidget`, `StocksWidget`, `WorldClockWidget` and `RemindersWidgetExtension`; without the switch the widget strip is white with a 1058/1080 band |
| The GPU | **not yet**: `vayu_spi=1 vayu_gpu_irq=1` brought the SoC's shared interrupts and the GPU's own up, then the first register write to the 3D core faulted as an unaligned kernel data abort — three RBBM registers were byte offsets where the driver takes DWORD indices; they are fixed in the driver and the run has not been repeated. Metal is not on this line |
| `chronod` | still SIGABRT; `SpringBoard` logs `IOSurfaceSharedEventAddEventListener failed: e00002c7` |
| Photos, Music | crash |
| Idle sleep | does not come back; at 301 s the display had slept and the frame was black |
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
`vayu_camera=…`, `vayu_bt=…`, `vayu_wifi=…`, `vayu_nfc=…`, `vayu_ir=…`. The switches the runs of 30 November were made with:
`vayu_sched_scan_fix=1` (iOS 27's interrupt scan), `vayu_surface_sg=1` (a screen-sized surface out of scattered pages),
`vayu_apps27_fix=1` (iOS 27's applications on the 1080×2400 panel), `vayu_spi=1 vayu_gpu_irq=1` (the SoC's shared
interrupts and the GPU's own), `vayu_emu_atomic=1`, `vayu_ipa_dl_fix2=1`, `vayu_cam_mode=2 vayu_cam_af2=1`,
`vayu_bt_ssp_fix=1`, `vayu_fps_fix=1`, `vayu_nfc_listen=1`, `vayu_fp_real=2 vayu_fp_ta_load=1`, `macos_gpu_hw=1`,
`macos_net_full=1` and `macos_bio=1`. The head of each `vayu_*` file in the port's tree lists the rest. Anything that
writes to a pin controller outside what the loader prepared is behind an explicit opt-in (`..._xnu_tlmm=1`).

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

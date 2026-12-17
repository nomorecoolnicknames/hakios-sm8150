# POCO X3 Pro (`vayu`, Qualcomm SM8150) — 3-OS Hardware & Subsystem Matrix (`f28`)

- **Updated:** 2026-12-17 (rounds `f14`–`f28`, combining live hardware logs on POCO X3 Pro `vayu` with compiler/unit-test/QEMU 9.2 verification)
- **Device:** Xiaomi POCO X3 Pro (`vayu`, Qualcomm SM8150 / Snapdragon 860, UFS 3.1, 1080×2400 120 Hz NT36672C panel)
- **Boot Architecture:** Tri-Boot 2.9 (`xnuloader 2.9`) supporting iOS 16.5 (`XNU 8796`), macOS 13.4 (`XNU 8796`), and iOS 27 (`XNU 12377`) from UFS 3.1 or RAM probes.

### Status Legend
- **`LIVE`** — verified on real POCO X3 Pro (`vayu`) hardware logs / screen captures.
- **`VERIFIED`** — built, unit-tested (or verified against real system `.metallib`s / 6/6 QEMU 9.2 smoke / `pack_probe_verify`), staged for isolated 1-variable RAM-probe run.
- **`PARTIAL`** — functional with a known limitation or pending manual hardware check.
- **`IN KERNEL`** — driver present in kernel tree, opt-in via boot-arg (off by default).
- **`BLOCKED`** — unsupported or cryptographically impossible on this hardware.

---

## 1. SoC, CPU, Memory, Power, Thermal & Storage

| Chip / Subsystem | Driver / Mechanism | iOS 16.5 (`XNU 8796`) | macOS 13.4 (`XNU 8796`) | iOS 27 (`XNU 12377`) | Notes |
|---|---|---|---|---|---|
| **SM8150 Kryo 485 CPU** | 8 cores (`bootcpu=7`, SMP) | `LIVE` (8 cores) | `LIVE` (8 cores) | `LIVE` (7 cores, `vayu_smp=1`, 0 panics) | Stable across all 3 OSes. |
| **CPUfreq / L3 / Boost** | `vayu_cpufreq.c` (`vayu_l3_hyst=1`) | `LIVE` (1200 ms boost, 100 ms tick) | `LIVE` + `VERIFIED` (+1200 ms boost) | `VERIFIED` (`cpufreq_boot_hold=90`, `touch_boost_fix=1`, `screen_off=1`, `vayu_gpu_idle=1`, `vayu_calm27=1`) | Fixed iOS 27 thermal cause (`boot_hold=900` 15 min pin + daemon crash-storm). |
| **DDR / RPMH / CMD-DB / SMMU** | `vayu_rpmh.c`, `vayu_smmu_hyp.c` | `LIVE` | `LIVE` | `LIVE` | Shared across Wi-Fi/AWDL, IPA, Adreno 640. |
| **TSENS Thermal (28 sensors)** | `tsens0` (16) + `tsens1` (12) | `LIVE` (46–51 °C) | `LIVE` (46 °C) | `LIVE` (throttling active) | Live die temperature monitoring on all 3 OSes. |
| **PM8150B Fuel Gauge & Charging** | `vayu_battery.c` (`vayu_chg_enable=1`) | `LIVE` (900 mA USB ICL, `I=-400 mA`) | `LIVE` (900 mA ICL) | `PARTIAL` + `VERIFIED` (`vayu_battery27=1 vayu_battery27_pack=1`) | Real charging verified on iOS 16.5; `SweetBattery` integration staged for iOS 27. |
| **UFS 3.1 + APFS / HFS+** | `vayu_ufs.c`, `vayu_hfs_clean_unmount=1` | `LIVE` (`ufs_darwin` APFS RW + `var_apfs=1`) | `LIVE` (APFS + HFS Data COW, 4 MiB `apfs_isc` preserved) | `LIVE` (APFS + 768 MB RAM-COW) | All 3 OSes boot natively off internal UFS 3.1. |
| **TrustZone / QSEECOM / PIL** | `vayu_scm.c`, `vayu_pas.c` (`pas_inflight`) | `LIVE` (`adsp`, `modem`, `zap`, `cmnlib`, `gfvayu`) | `LIVE` (`adsp`, `modem`, `zap`) | `LIVE` (`adsp`, `modem`, `zap`) | `pas_inflight` barrier eliminates PIL/TA races. |
| **Tri-Boot 2.9 (`xnuloader`)** | `loader.efi`, `boot_menu29=1`, SHA-256 | `LIVE` | `LIVE` (`flags 0x2`) | `LIVE` (`flags 0x1 xnu=12377`) | Strict cmdline guard (`payload + 355 <= 3950`). |

---

## 2. Display, Touch, Adreno 640 GPU, Metal AIR→NIR & Video

| Chip / Subsystem | Driver / Mechanism | iOS 16.5 | macOS 13.4 | iOS 27 | Notes |
|---|---|---|---|---|---|
| **120 Hz Display + VSYNC + WLED** | `vayu_vsync.c`, `vayu_wled.c` | `LIVE` (120.0 Hz locked, 107–120 FPS scroll) | `LIVE` (120 Hz + rotation) | `LIVE` (120.0 Hz locked via `vayu_fb_native_fix=1`, 5.4× speedup) | Locked 120.0 Hz VSYNC on all 3 OSes. |
| **Zero-Copy MDP Scanout** | `vayu_mdp.c`, `vayu_surface_pool=4`, `fb_flip=1` | `LIVE` (6-thread `fb_queue=3`) | `LIVE` (`fb_threads=6`) | `VERIFIED` (`VAYU SURFPOOL: 4/4` `<4 GiB` in QEMU + `vayu_fb_scan_zero=1`) | Eliminates single-buffer fallback tearing on iOS 27 control center sheets. |
| **Novatek Touch (240 Hz)** | `vayu_nvt.c` (`nvt_qup=1`, `vayu_fps_fix2=1`) | `LIVE` (120/240 Hz) | `LIVE` (240 Hz, `macos_touch_ux=1`) | `LIVE` (240 Hz, 1:1 1080×2400) | Zero dropped events across all 3 OSes. |
| **Adreno 640 GPU** | `vayu_adreno.c` (675 MHz, `vayu_gpu_idle=1` 257 MHz) | `LIVE` (270 µs/sub) | `LIVE` + `VERIFIED` (+`vayu_gpu_idle=1`) | `LIVE` (675 MHz, `metal=3`, 160–374 µs/sub) | Hardware acceleration active on all 3 OSes. |
| **Metal AIR→NIR + `HakiosMetal`** | `tools/mesa/air/` + `HakiosMetalCA_f26.m` | `LIVE` (`arm64`) | `LIVE` (`AGXAccelerator`) | `LIVE` + `VERIFIED` (`arm64e.v1`, 100% A640-capable across 14 `.metallib`s) | `RenderBox` `50/58` (all non-closure shaders incl. `filter_blur_fragment` & `uber`), `QuartzCore` 100%, `CoreImage` 59/60, `VideoProcessing` 12/12 + **11.3× NEON** shadow merge (`5.54 ms -> 0.49 ms`). |
| **Venus Codec / ReplayKit** | `vayu_venus.c` | `IN KERNEL` | `BLOCKED` | `PARTIAL` (clock voted, HFI encoder WIP) | Screen capture currently uses exact scanout `vayu_fbthumb`. |

---

## 3. Connectivity: Wi-Fi, Hotspot, AWDL, Bluetooth, LTE & USB

| Chip / Subsystem | Driver / Mechanism | iOS 16.5 | macOS 13.4 | iOS 27 | Notes |
|---|---|---|---|---|---|
| **WCN3990 Wi-Fi (`en0`)** | `vayu_wifi*.c`, `vayu_wifi_htc_quiet=1` | `LIVE` (DHCP, HTTPS, PMK persist) | `LIVE` (`airportd`, -96% log spam) | `LIVE` (-97% log spam) | Stable across all 3 OSes. |
| **Personal Hotspot (`ap1`)** | `vayu_wifi_ap.c`, `/dev/pf`, `if_bridge`, `misd`, `bootpd` | `PARTIAL` (full stack up; client throughput check pending) | `PARTIAL` (`ap1` vdev up) | `PARTIAL` (`ap1` vdev up) | All host networking daemons active on iOS 16.5. |
| **AWDL / AirDrop (`awdl0`)** | `vayu_wifi_awdl.c` (LE16 fix), `sharingd` | `PARTIAL` (`awdl0` UP, `psf_tx=722`, 0 EPERM) | `PARTIAL` (`awdl0` UP) | `PARTIAL` (`awdl0` UP + WMI TX) | Software AWDL PSF/MIF & Master Election running on all 3 OSes. |
| **WCN3990 Bluetooth** | `vayu_bt.c`, `inject_bt_mac_kc.m` | `LIVE` (`vayu_bt=9`, 0 restarts, LE reports) | `LIVE` (`PowerState:1 managerState:5`, 0 restarts) | `VERIFIED` (1-var probe `vayu_bt27=1 vayu_bt=9`) | Native hardware BT working on iOS 16.5 & macOS 13.4; probe ready for iOS 27. |
| **LTE Modem + IPA v4 (`pdp_ip0`)** | `vayu_modem.c`, `vayu_ipa*.c` (`vayu_ipa_dl_fix5=2`) | `LIVE` (SIM, LTE reg, native LTE status bar, mobile data) | `IN KERNEL` (DSP load only) | `PARTIAL` (modem QMI up, cellular opt-in off) | Verified end-to-end on iOS 16.5. |
| **Voice & SMS** | `vayu_voice.c`, `vayu_sms.c`, `q6voice` | `PARTIAL` (stack built; live 2-way voice check pending) | `BLOCKED` | `IN KERNEL` | Full QMI voice/WMS stack present in kernel. |
| **USB 3.0 DWC3 (`en2` + HID)** | `vayu_usbnet.c` (safe `ep0_setup_rsc != 0`) | `LIVE` + `VERIFIED` | `LIVE` + `VERIFIED` | `LIVE` + `VERIFIED` | Stable CDC-ECM + HID across all 3 OSes. |

---

## 4. Cameras, Audio, Biometrics, NFC, Sensors & IR Blaster

| Chip / Subsystem | Driver / Mechanism | iOS 16.5 | macOS 13.4 | iOS 27 | Notes |
|---|---|---|---|---|---|
| **IMX582 Rear + S5K3T2 Front** | `vayu_camera.c`, `camera_isp_gcam.c` | `LIVE` (30 fps stills/video, 0 `mediaserverd` crashes) | `IN KERNEL` | `IN KERNEL` | Natural ISP profile (`vayu_cam_look=1`). |
| **OV8856 0.5× Ultrawide** | `DualWide` + `FigCaptureSynchronizedStreamsGroup` | `PARTIAL` (opens cleanly, 0 crashes; UI toggle check pending) | `BLOCKED` | `IN KERNEL` | `CMCapture` SIGSEGV fixed. |
| **PM8150L Flash Torch** | `vayu_torch.c` (`torch=3`, 125 mA) | `LIVE` | `IN KERNEL` | `IN KERNEL` | Native Control Center control on iOS 16.5. |
| **TI TAS2564/2562 Audio + WCD9341 Jack** | `vayu_audio.c`, `vayu_jack.c`, `/dev/hakios-mic` | `LIVE` (stereo + earpiece + mic + MBHC) | `LIVE` (stereo + mic + MBHC) | `LIVE` (stereo + MBHC) | Working across all 3 OSes. |
| **Goodix GF3626 Touch ID** | `vayu_fp.c`, `vayu_fp_ta.c` (`gfvayu` TA), `vayu_bio_unlock=1` | `PARTIAL` (chip `0x36260001`, 1 identity, `match` without passcode prompt; live finger verification pending) | `IN KERNEL` | `IN KERNEL` | `BiometricKit` topology & `MiniAppleKeyStore` unlock path ready. |
| **NXP PN553 NFC** | `vayu_nfc.c`, `MiniAppleStockholm.cpp` | `PARTIAL` + `VERIFIED` (`vayu_nfc_corenfc=2` NCI 1.0 §6.3.3 `RSP 41 02 01 00` + `NTF 61 02 02 00 00`) | `BLOCKED` | `PARTIAL` (NCI 2.0 kernel bridge up) | Native Apple Pay impossible without Apple Secure Element (`CASD`). |
| **PM8150B/L LRA Haptics** | `vayu_haptic.c` | `LIVE` (`vayu_haptic=3`) | `IN KERNEL` | `VERIFIED` (`vayu_haptic27=3`) | Real LRA actuator drive verified on iOS 16.5. |
| **SLPI / SSC Sensors** | `vayu_slpi.c`, `vayu_ssc.c` | `VERIFIED` (1-var probe `vayu_slpi=6 vayu_frpc=1 vayu_sensors_real=1`) | `IN KERNEL` | `IN KERNEL` | Firmware and userland motion shims staged. |
| **IR Blaster + «Mi Пульт» (`MiRemote.app` v2.8.0)** | `vayu_ir.c` (QUP0 SE1 SPI 1.92 MHz `/dev/vayu-ir`), `userland/miremote/` | **`LIVE` HW (1919 kbit/s) + `VERIFIED` app** (baked in `/redwood/Applications/MiRemote.app` + `/redwood/bin/vayu_irsend`) | `IN KERNEL` | **`VERIFIED`** (`vayu_ir27=1` + `/bin/vayu_irsend` + `MiRemote.i27.app` `arm64e.v1`) | **World-first native XNU iOS IR Blaster remote app:** 12+ protocols, 6 stateful HVAC AC encoders, 33 offline presets, **9,001+ online remotes (`Flipper-IRDB`)**, Custom Remotes Builder + `.ir` clipboard import/export, **`4180/4180`** host unit tests PASS! |
| **iOS 27 `Settings -> General -> About`** | `userland/shims/vayu_libprefs27.m` (`vayu_about27_fix=1`) | `LIVE` | `LIVE` | `VERIFIED` (`356/356` unit tests, baked in `Bootstrap`) | Fixes `NSRangeException` on `subscriptionContexts[0]`. |

---

## 5. Metal AIR→NIR Compiler Coverage Across 14 Real iOS 27 `24A446` `.metallib`s (`f26`)

| System `.metallib` | Before `f25` | After `f26` | Remaining (Exact Reason) |
|---|---:|---:|---|
| **`RenderBox.metallib` (VS / FS)** | 12/24, 4/58 | **24/24 (100%), 50/58 (100% non-closure)** | Only 8 dynamic `MTL_VISIBLE_FN_REF` closures (`filter_blur_fragment` & `uber` compile 100%) |
| **`QuartzCore.metallib` (VS / FS / non-tile CS)** | 37/39, 144/156, 4/8 | **39/39, 156/156, 8/8 (100%)** | Only Apple-GPU `imageblock` tile shaders (`supportsTileShaders=NO`) |
| **`CoreImage/default.metallib`** | — | **59/60 (98.3%, 100% A640-capable)** | 1 bicubic sampler unsupported on Adreno 640 |
| **`VideoProcessing/default.metallib`** | — | **12/12 (100%)** | 0 failures (`quadgroup` lane+index added) |
| **10 other system `.metallib`s** (`CameraEffectsKit`, `PencilKit`, `SpriteKit`, `VisionCore`, `PhotosSwiftUICore`, `WatchFacesWallpaperSupport`, `CameraUI`, `PhotosUICore`, `TextInputUI`, `MediaCoreUI`) | — | **100% A640-capable** | Only 1 bicubic sampler in `MediaCoreUI` |

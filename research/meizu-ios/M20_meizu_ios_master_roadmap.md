# M20 — Master Architecture, Code-Reuse Audit & Phased Bringup Roadmap for iOS on Meizu

> **Scope:** Read-only code-reuse audit of the existing HakiOS `vayu` (`SM8150`) codebase (`build:/mnt/rb3/hakios-spill/i16-f12/tree/`, `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/`, `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/src/`, `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/`, and local `/home/vlad/brawl2/`) + architectural bringup plan across **Meizu MX6 (`MT6797`)**, **Meizu PRO 7 Standard (`MT6757CD`)**, **Meizu PRO 7 Plus (`MT6799`)**, and **Meizu 16th (`m1882`, `SDM845`)**.  
> **Rules respected:** Read-only audit, zero Codex, zero DualSense, zero secrets.  
> **Date:** 2026-12-21.

---

## Executive Summary

1. **You already own ~75–85% of the entire iOS-on-ARM64 operating system.**  
   Out of our custom codebase on `build`, **~105,000 LOC of iOS userland** (`i16-f12/ul/userland/src/`), **~68,000 LOC of macOS userland** (`f10-mac/ul/userland/src/`), **~16,300 LOC of `iokit/Kernel` Apple-service shims**, **~2,100 LOC of generic `GICv3`/`PSCI` SMP**, and the entire **XNU-8796 `mach.development.bcm2837` kernel core** are already built and verified on real hardware (`f43`). With `OSMesa` software GL (`GL=1`), **SpringBoard boots on Day 1 with zero GPU driver**.
2. **Codebase Reuse Split (Quantified from live non-backup files in `i16-f12/tree/`):**
   - **SoC-specific kernel drivers (`bsd/dev/vayu_*` + most `bsd/dev/hakios.*`):**
     - `bsd/dev/vayu_*`: **77 live files, 130,959 LOC** (Qualcomm SM8150 / WCN3990 / QMI / IPA / Goodix TA / Adreno 640 / Venus / QUP SPI / DWC3)
     - `bsd/dev/hakios.*`: **38 live files, 57,789 LOC** (~5,720 LOC generic FS/image/virtio; ~52,069 LOC QCOM/device drivers)
     - `hakios-metal` (`f10-mac/ul/hakios-metal`): **16,313 LOC** (~7,980 LOC generic frontend/AIR/plugin; ~8,330 LOC Adreno FD6xx backend)
   - **SoC-independent reusable stack (ready on Day 1 for ANY ARM64 Meizu):**
     - XNU-8796 core + APFS + HFS+ + `Mini*` IOKit services + `i16`/`mac` userland daemons/injectors/ISP/audio/lockdown/RUCA/biometric/App Store shims.
     - **Reuse vs `vayu`:**
       - **Meizu 16th (`m1882`, `SDM845`)**: **~85–90%** reuse (same Qualcomm architecture: `UFSHCI`, `DWC3`, `GICv3`, `PSCI`, `Adreno 630` = FD6xx, `WCN3990`, `QMI`/`IPA`/`ADSP`/`MPSS`/`RPMh`/`SPMI`!).
       - **Meizu MX6 (`MT6797`) / PRO 7 Standard (`MT6757CD`)**: **~50–55% total stack reuse** (**~95% userland reuse**, **~80% IOKit/XNU core reuse**, **~0–5% SoC driver reuse** — except `GICv3` + `PSCI` on `MT6797`!).
       - **Meizu PRO 7 Plus (`MT6799`)**: **~45% total stack reuse**, **0% viable GPU path** (PowerVR 7XTP-MT4 — closed Imagination architecture, no Panfrost, no Mesa driver!).
3. **One-line Recommendation:**
   - **Fastest path to a daily-driver iPhone-like Meizu:** **Meizu 16th (`m1882`, `SDM845`)** — 1–2 weeks to first SpringBoard, 4–8 weeks to strong daily driver, **AND** `edk2-porting/edk2-sdm845` already supports `--device m1882`.
   - **Best MediaTek "clean-room showcase" (and easiest MTK GPU):** **Meizu MX6 (`MT6797`, Helio X20, Mali-T880 MP4)** — upstream Linux `mt6797.dtsi` **already exists** (verified: `arm,gic-v3` + `arm,psci-0.2` + `mt6797-sysirq` + UART/I2C/WDT/pinctrl/clocks!), eMMC 5.1 (`MSDC0`), Midgard Mali-T880 (**Panfrost** GLES 3.1!).
   - **Coolest unique hardware (if Vlad wants the rear 1.9" AMOLED gimmick):** **Meizu PRO 7 Standard (`MT6757CD`, Helio P25, Mali-T880 MP2)** — same Panfrost + eMMC 5.1 + CS43130 DAC benefits as MX6, **plus** the 240×536 rear AMOLED, but weaker upstream DTS (`mt6757` is community-only) and slower CPU (A53-only octa-core).
   - **AVOID:** **Meizu PRO 7 Plus (`MT6799`, Helio X30, PowerVR 7XTP-MT4)** — no mainline Linux DTS, PowerVR GPU kill-switch, unverified UFS base/crypto, SLA/DA lock.

> [!IMPORTANT]
> **Meizu Bootloader Caveat (Applies to ALL 4 Devices!):**  
> Unlike Xiaomi (`vayu`), Meizu ships **strictly locked bootloaders** with no official `fastboot oem unlock`. Before buying or starting any port, verify the exact unit's unlock path:
> - **MX6 (`MT6797`) / PRO 7 Std (`MT6757CD`)**: BROM exploit (`mtkclient` / kamakiri) can dump/write partitions and bypass `seccfg`, though Meizu `lk` often needs a patched/engineering `lk` image to boot unsigned kernels cleanly.
> - **PRO 7 Plus (`MT6799`)**: Newer SLA/DA auth makes BROM harder and riskier.
> - **Meizu 16th (`m1882`, `SDM845`)**: EDL (`9008`) exists and `edk2-sdm845` supports `m1882`, **but** unlocking still requires either an already-unlocked unit or EDL/service-tool unlock.

---

## 1. Exact Audit: What We ALREADY Have (100% SoC-Independent Reusable Stack)

All counts below are **live, non-backup files** (`*.bak*`/`*.orig` excluded) measured directly on `build` and locally.

### 1A. Kernel Core, Generic ARM64 & IOKit Shims (`build:/mnt/rb3/hakios-spill/i16-f12/tree/`)

| Component | Exact Path(s) | Live LOC | Reuse Status | Notes |
|---|---|---:|---|---|
| **XNU-8796 Core** (`mach.development.bcm2837`) | `osfmk/`, `bsd/`, `libkern/`, `pexpert/`, `pexpert/pexpert/arm64/BCM2837.h` (80) | Stock XNU + patches | **100%** | ARMv8.2 PAN, Mach/BSD VM, dyld shared cache, `iOS 16.5` + `iOS 27` + `macOS 13.4` ABI |
| **GICv3 Interrupt Controller** | `osfmk/arm64/gic_v3_irq.c` | 787 | **100% on `SDM845` & `MT6797`** | Group 1 IRQ via `ICC_*_EL1` (`GICD`/`GICR`); needs `mtk_sysirq` polarity helper (~100 LOC) on MTK, or GICv2 shim (~350 LOC) if a target uses `GIC-400` |
| **PSCI SMP Bringup & Teardown** | `osfmk/arm64/psci_smp.c` + `.h` | 1,335 | **100% on `SDM845` & `MT6797`** | `CPU_ON`/`CPU_OFF` via SMC/HVC, cache clean/inval for secondary boot; verified in `_mt6797.dtsi` (`arm,psci-0.2`, `method = "smc"`) |
| **APFS / Sparse / FAT / Image / Guard / LX** | `bsd/dev/hakios.{apfs_check,fat,sparse,image,guard,lx}.c` | 4,053 | **100%** | Mounts iOS root from RAM disk or any `bdev` driver (`mtk_msdc`, `mtk_ufs`, `sdm845_ufs`) |
| **RAM-COW & Root Matcher** | `vayu_ufs_ramcow.h` (190), `vayu_ufs_root.h` (46) | 236 | **100%** | Bus-agnostic volatile overlay over read-only root partition (`ufsroot=`) |
| **VirtIO Test Drivers (QEMU)** | `bsd/dev/hakios.virtio_{blk,input,net,sound}.c` | 1,667 | **100%** | Used for pre-hardware QEMU validation |
| **`MiniIOMobileFramebuffer`** | `iokit/Kernel/MiniIOMobileFramebuffer.cpp` | 3,263 | **100%** (needs simple FB PA + size) | Serves `IOMobileFramebuffer` / CoreAnimation swaps into any linear framebuffer |
| **`MiniIOSurface`** | `iokit/Kernel/MiniIOSurface.cpp` + `.h` | 2,292 | **100%** | Wired cross-process IOSurface IPC + `vayu_surface_sg=1` scatter-gather support |
| **`MiniAppleKeyStore`** | `iokit/Kernel/MiniAppleKeyStore.cpp` | 1,577 | **100%** | Software keybag + PBKDF2-HMAC-SHA256 passcode verifier (`SweetKeyStore` on iOS 27) |
| **`MiniAppleBiometric`** | `iokit/Kernel/MiniAppleBiometric.cpp` | 782 | **100%** | `AppleBiometricServices` IOKit front-end (connects to any FP driver behind `/dev/vayu-fp`) |
| **`MiniAppleStockholm`** | `iokit/Kernel/MiniAppleStockholm.cpp` | 3,215 | **100%** | NFC `nfcd` IOKit bridge (optional if target has no NFC or different chip) |
| **`MiniIONetworkStack`** | `iokit/Kernel/MiniIONetworkStack.cpp` | 114 | **100%** | Generic network glue |
| **`vayu_eyes` Frame/Input Daemon** | `f10-mac/tree/bsd/dev/vayu_eyes.c` | 846 | **100%** | Live screen/input TCP control (`ping`, `info`, `tap`, `swipe`, `home`, `button`) |
| **`vayu_net_privacy` / `vayu_ctl`** | `bsd/dev/vayu_net_privacy.c` (80), `vayu_ctl.c` (655) | 735 | **~95%** | Control ioctls / privacy gates |
| **USB Upper Protocol Stack** | `bsd/dev/vayu_usbnet_{ecm,mtp,mux,carplay}.c` | 5,175 | **~90%** | CDC-ECM (`en2`, `10.11.0.2/24`), TCP `5140` (log), `5141` (cmd), `5144` (fbstream), `05ac:12a8` usbmux/AFC — **only** the controller bottom half (`DWC3` vs `MUSB`/`MTU3`) changes! |
| **Battery / Thermal / GPU / WLAN IOKit Shims** | `iokit/Kernel/hakios.{battery,thermal,gpu,wlan}.cpp`, `vayu_gpu_fair.h`, `VayuBaseband.cpp`, `vayu.bt.dt.cpp` | 4,620 | **~85%** | Abstract IOKit classes above SoC-specific kernel backends |

### 1B. Userland Stack (`build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/` + local)

Of **131 files (105,335 LOC)** in `i16-f12/ul/userland/src/`, keyword scanning shows **only 34 files** contain any Qualcomm/sensor keyword (`adreno`, `qcom`, `sm8150`, `wcn3990`, `qmi`, `pm8150`, etc.), and even in those files most references are minor labels or sensor-tuning constants.

| Component | Exact File(s) | LOC | Reuse | What It Gives Us on Day 1 |
|---|---|---:|---|---|
| **PID 1 Init & Volume Mounts** | `init.c` (`i16`: 4,021 / `mac`: 1,857), `stage0.c` (35), `var_store.c` (1,511), `var_hfs.h` (902), `hfsx_volume.h` (329) | 6,798 | **100%** | Boots full iOS/macOS userland, mounts `/private/var`, binds `/redwood` |
| **Remote Test/Debug Bench** | `sweetd.c` (527), `fbshot.c` (412), `oslogfwd.m` (2,198), `tunnel.c` (662), `usbctld.c` (498), `minish.c` (859) | 5,156 | **100%** | TCP `5143` command runner, PNG screenshots, live `oslog` forwarding, USB mode ctl |
| **Apple Lockdown + AFC v1 Bridge** | Local `f42-work/f42_01_afc_readdir/vayu_lockdown_bridge.f42.c` (1,160) + `vayu_lockdown_f39_logic.h` (1,087) | 2,247 | **100%** | Genuine `127.0.0.1:62078` Lockdown + `CFA6LPAA` AFC v1 (`READ_DIR`, `/DCIM/100APPLE`, `05ac:12a8` USB host compatibility) |
| **Strict Domain-Scoped RUCA v2** | `inject_ruca.c` (451), `ruca_root_der.h` (96), `vayu_ruca_policy.h` (435), `ruca_selftest.c` (195) | 1,177 | **100%** | `libhakios.ruca.dylib`: pins Russian Trusted Root CA strictly per-TLD (`.ru`, `.su`, `.рф`, etc.) without polluting global TrustStore |
| **System Dylib Injectors** | `inject.c` (1,670), `inject_sb.c` (2,095), `inject_media.c` (1,934), `inject_app.c` (3,042), `inject_tweaks.c` (273), `inject_bt.c` (652), `inject_loc.c` (190), `inject_nfcrestore.m` (148) | 10,004 | **100%** | `backboardd`, `SpringBoard`, `mediaserverd`, `Sileo`/`Safari`/`Photos`/`Music`/`Files`, `bluetoothd`, `locationd`, `nfcd` fixes |
| **Software GL (`GL=1`) Day-1 Boot** | `gl_osmesa.c` (115), `eagl.c` (4,477) | 4,592 | **100%** | Boots full SpringBoard + UIKit via `OSMesa` **without ANY GPU driver**! |
| **NEON Software Camera ISP + HDR+ + Portrait** | `camera_isp.c` (4,545), `camera_isp.h` (499), `camera_isp_gcam.c` (1,802), `camera_hdrplus.c` (1,669), `camera_hdrplus.h` (222), `camera_portrait.c` (643), `camera_portrait.h` (61), `camera_style.c` (900), `camera_style.h` (269) | 10,610 | **~95%** | Pure ARM64 NEON Bayer→NV12 demosaic, AE/AWB, bilateral denoise, HDR+ merge, portrait bokeh! Only `camera_device.c` (4,776) & `camera_isp_pro.h` (1,110) need sensor-specific tuning (`IMX386` / `IMX380`) |
| **CoreAudio HAL Plugin (`HakiosAudio`)** | `audio_plugin.c` (1,486) / `f10-mac` `HakiosAudioPlugin.c` (1,855) | 1,486 | **100%** | Presents `"Speaker"`, mic, routes over `/dev/hakios-audio` & `/dev/hakios-mic` — works on ANY kernel PCM driver! |
| **Biometrics & Passcode Stack** | `vayu_biod.c` (3,112), `passcoded.m` (477), `inject_bio.c` (1,260), `f10-mac` `biometrickitd.m` (1,506) | 4,849 | **~95%** | `com.apple.biometrickitd` + `com.apple.mobile.keybagd.xpc` + lock/unlock flow; only needs sensor backend behind `/dev/vayu-fp` |
| **App Store / Apple ID / `sapd` / Activation** | `sapd` (`ul/stage/bin/sapd`, `ul/sapd-pkg/hakios/`, `inject.sapd.conf`), `inject_store.c` (1,853), `inject_fairplay.c` (1,556), `act_check.c` (448) | 3,857+ | **100%** | FairPlay/App Store/Apple ID/`mobileactivationd` fixes already solved |
| **Telephony / Hang Prevention Shims** | `ctshimd.m` (4,542), `apphangd.m` (2,781), `sms.c` (1,015), `vayu_smsd.m` (257), `vayu_voice_ctl.m` (486) | 9,081 | **~95%** | Prevents `MobilePhone`/`MobileSMS` hangs via native `TelephonyUtilities` XPC factories; works on top of AT+CCMNI or QMI |
| **`HakiosMetal` Frontend (Partial Reuse)** | `HakiosMetalCA.m` (9,298), `hakios-metal/{plugin,src/{c_api,command,compute,fake_gpu,link,metallib}}.cpp` (~7,980) | ~17,278 | **~60–75%** | AIR loader, `MTLDevice`/`MTLCommandBuffer`/IOSurface plumbing reusable; **only** `compiler.cpp` (2,271), `render.cpp` (3,404), `texture.cpp` (1,335), `pm4.cpp` (86) are Adreno FD6xx-specific |

### 1C. What Is SoC-Specific on `vayu` (Must Be Rewritten for MediaTek, Mostly Reused for `SDM845`)

Live `bsd/dev/vayu_*` (**77 files, 130,959 LOC**) + SoC `bsd/dev/hakios.*` (**~52,069 LOC**):

| Subsystem | Live `vayu` / `hakios` Files | Live LOC | On **Meizu 16th (`SDM845`)** | On **MediaTek (`MT6797`/`MT6757CD`)** |
|---|---|---:|---|---|
| **Bootloader (`xnuloader`)** | `smoke/xnuloader/` (UEFI PE/COFF) | 6,667 | **~90% reuse** (`edk2-sdm845` `--device m1882`) | **0%** — need bare-metal `xnuloader-mtk` |
| **USB Controller** | `vayu_usbnet.c` (DWC3 core) | 1,321 | **~90% reuse** (same DWC3 @ `0x0a600000`!) | **0%** — need `MUSB` or `MTU3` gadget bottom-half |
| **Storage** | `hakios.ufs.c` + `hakios.ufshc.{c,h}` | 5,022 | **~85% reuse** (same `UFSHCI` @ `0x01d84000`) | **0%** — need `mtk_msdc.c` (eMMC 5.1) or `mtk_ufs.c` |
| **Display / Backlight / VSYNC** | `vayu_{mdp,panel,vsync,wled,display_power}.c` | 2,379 | **~80% reuse** (same DPU/MDP + EDK2 FB) | **0%** — need `mtk_fb.c` (`DISP_OVL0`/`RDMA0` + PWM) |
| **Touch / SPI / Buttons** | `vayu_{nvt,qup_spi}.c`, `hakios.{goodix,focaltech_fw.h,input,buttons}.c` | 15,379 | **~50% reuse** (QUP/GENI + new panel touch IC) | **0%** — need `mt65xx_i2c` + Goodix/Synaptics + `mBack` |
| **CPUFreq / PMIC / Battery** | `vayu_cpufreq.c`, `hakios.{battery,cpufreq}.c` | 4,277 | **~75% reuse** (RPMh/OSM + SPMI PMIC) | **0%** — need `PWRAP`/`MT6351` + `mtk_wdt` |
| **Audio / Haptic** | `vayu_{audio,jack,haptic}.c`, `hakios.{adsp,audio,sound,speaker,mic,haptic}.c` | 22,183 | **~75% reuse** (ADSP + WCD9341 + CS35L41) | **Simpler!** No ADSP FW — direct `mtk_afe` + `CS43130`/SmartPA |
| **GPU (`Adreno` vs `Mali`)** | `vayu_adreno.c`, `hakios.adreno.c`, `hakios-metal` FD6xx | 16,340 | **~90% reuse** (Adreno 630 = FD6xx sibling to A640!) | **0%** — need `mtk_mali_panfrost` + Mesa Panfrost Midgard (**NO PowerVR!**) |
| **Wi-Fi (`WCN3990` vs `MT6631`)** | `vayu_wifi*.c` (17 files), `hakios.{wifi,apple80211,wlfw,sta}.c` | 29,491 | **~95% reuse** (literally same `WCN3990`!) | **0%** — `mtk_connsys` (`MT6631` WMT) — **hardest MTK piece** |
| **Bluetooth** | `vayu_bt.c` | 8,198 | **~90% reuse** (same `WCN3990` BT HCI) | **0%** — shares `MT6631` WMT/STP mux |
| **Cellular / Modem / IPA** | `vayu_{cell,ipa,qmux,modem,sms,voice,rmtfs,pas,scm}*`, `hakios.{mpss,qmi,ipa,nas,cell}.c` | 42,549 | **~85% reuse** (MPSS PIL + QMI + IPA) | **0%** — need `mtk_ccci` (`AT`+`CCMNI`) |
| **Camera / Torch / Video** | `vayu_camera.c`, `hakios.{camera,torch}.c`, `vayu_venus.c` | 16,990 | **~60% reuse** (CAMSS/IFE + Venus + new `IMX380`/`IMX350`) | **0%** — need `mtk_seninf_camsv` (`IMX386`) |
| **Fingerprint / NFC / IR / GNSS / SLPI** | `vayu_{fp,fp_ta,nfc,ir,gnss,slpi,ssc,fastrpc}.c` | 22,094 | **~50% reuse** (new optical FP; SLPI/GNSS reuse) | **0%** — optional late-stage drivers |

> **Note:** On `vayu`, `bsd/dev/hakios.net.c` (488 LOC) is generic net plumbing. The sum of `bsd/dev/hakios.*` rows above has minor filename overlap with `virtio_{net,sound,input}` in naive grep, so exact live totals are **38 files / 57,789 LOC** for `hakios.*` and **77 files / 130,959 LOC** for `vayu_*`.

---

## 2. Exact New Kernel Drivers Needed for a MediaTek Meizu (`MX6 MT6797` or `PRO 7 Standard MT6757CD`)

Because MediaTek Little Kernel (`LK`) **exits** (no resident UEFI `BootServices`/`UFSDxe`/`DWC3`), XNU runs bare-metal on EL1/EL2 directly from an ARM64 Linux `Image` header payload packaged in `boot.img`.

| # | Driver / Module | Est. LOC | Complexity | Upstream Reference | Notes & Target Differences |
|---:|---|---:|---|---|---|
| **1** | **`xnuloader-mtk`** (bare-metal ARM64 Linux `Image` stub) | **700–1,200** | Medium (1–2 wks) | `smoke/xnuloader/loader.c` (6,035 LOC stripped of UEFI) + Linux `arch/arm64/kernel/head.S` | Loaded by MTK LK at `0x40080000` (or `0x40000000` DDR base); parses appended DTB/ramdisk + `fb` cmdline (`lcm=`/`ramconsole`); builds Apple DT (`adt`); drops EL2→EL1 if needed; jumps to XNU `_start` with `boot_args`. No UEFI dependency! |
| **2** | **`mtk_wdt` + `mtk_uart` + `GICv2/v3` + `intpol` + `13 MHz` timer + `PSCI` SMP** | **450–900** | Low–Medium (3–7 days) | `_mt6797.dtsi` (`wdt@10007000`, `uart0@11002000`, `gic@19000000`, `sysirq@10220620`) + `osfmk/arm64/{gic_v3_irq,psci_smp}.c` | **Huge `MT6797` win:** `MT6797` uses **`arm,gic-v3`** + **`arm,psci-0.2` (`smc`)** + **`arm,armv8-timer`**! Keep `gic_v3_irq.c` + `psci_smp.c` almost untouched, add `mtk_wdt` disable/kick (~100 LOC), `mtk_uart` 8250-like polled `pe_serial.c` (~150 LOC), `mtk_sysirq` polarity router (~120 LOC). Verify `MT6757CD` GIC version (`gic-v3` vs `gic-400` → +350 LOC if GICv2). Verify `CNTFRQ_EL0` (`13 MHz` crystal on MTK vs `19.2 MHz` on QCOM!). |
| **3** | **`mtk_fb`** (`DISP_OVL0`/`RDMA0` handoff + VSYNC + optional rear AMOLED) | **500–900** *(+600–1,200 rear AMOLED)* | Low for Day-1 FB (2–4 days); Medium for VSYNC/IRQ | Linux `drivers/gpu/drm/mediatek/mtk_disp_{ovl,rdma}.c` + `MiniIOMobileFramebuffer.cpp` | **Day 1:** grab LK's already-configured `DISP_OVL0`/`RDMA0` framebuffer PA + stride (1080×1920), hand straight to `MiniIOMobileFramebuffer` — **instant UI!** **Stage 2:** attach `RDMA0` frame-done IRQ for real 60 Hz VSYNC + double-buffer `OVL0` address flip + PWM/LCM backlight. **PRO 7 optional:** secondary DSI/SPI pipeline for rear 1.9" 240×536 AMOLED (proprietary COF IC, undocumented — reverse from Flyme `mtk_disp` binary/source!). |
| **4** | **`mtk_usbnet`** (`MUSB` / `MTU3` gadget bottom-half) | **1,200–2,000** | Medium–High (1.5–2.5 wks) | Linux `drivers/usb/musb/mediatek.c` (MX6/MT6797/MT6757) or `drivers/usb/mtu3/` (MT6799) + `vayu_usbnet_ecm.c` | Replace `vayu_usbnet.c` (1,321 LOC DWC3) with **polled `MUSB` (Mentor HDRC) gadget** for MX6/PRO 7 Std (or `MTU3` for PRO 7 Plus). Reuse **all 5,175 LOC** of `vayu_usbnet_{ecm,mtp,mux,carplay}.c` → instant `en2` (`10.11.0.2/24`), TCP `5140`/`5141`/`5143`, and `05ac:12a8` Lockdown/AFC! |
| **5** | **`mtk_msdc`** (eMMC 5.1) *or* **`mtk_ufs`** (PRO 7 Plus) | **600–900** (`MSDC` PIO+DMA) / **900–1,400** (`mtk_ufs`) | Low–Med (`MSDC`) / High (`mtk_ufs`) | See [M07_mtk_storage_msdc_ufs.md](file:///home/vlad/brawl2/meizu-ios-research/M07_mtk_storage_msdc_ufs.md); Linux `mtk-sd.c` / U-Boot `mtk-sd.c` | **`MX6`/`PRO 7 Std` (`MSDC0` @ `0x11230000`):** LK already initialized eMMC 5.1 — PIO-only `CMD17/18/24/25` is **~350–500 LOC (2–4 days)** + ~200 LOC in-kernel GPT parser; GPD/BD DMA adds ~300 LOC. **`PRO 7 Plus` (`MT6799` UFS 2.1):** reuse `hakios.ufshc.c` (1,776 LOC) transfer queue, but unverified MMIO/IRQ + `MTK_SIP_UFS_CONTROL` SMCs/crypto/MPHY state make bringup risky. |
| **6** | **`mt65xx_i2c` + Touch + `mBack` + Backlight + `PWRAP`/`MT6351`** | **1,400–2,300** | Medium (1.5–3 wks) | Linux `i2c-mt65xx.c`, `mtk-pmic-wrap.c`, `mt6351` fuel-gauge/RTC, `eint` | Polled `mt65xx_i2c` (~300 LOC), touch IC driver (MX6/PRO 7 Goodix/Synaptics over I2C, ~400 LOC), `mBack` capacitive touch/click Home button via GPIO/EINT (~200 LOC), LCD/AMOLED backlight (~150 LOC), `PWRAP` + `MT6351` PMIC for battery gauge, power key, clean reboot/poweroff (~550–1,000 LOC). |
| **7** | **`mtk_afe` + `CS43130` / SmartPA Audio** | **1,200–2,000** | Medium (1.5–2.5 wks) | Linux `sound/soc/mediatek/mt6797/` + `cs43130.c` | **Major simplification over Qualcomm:** **ZERO ADSP firmware / PIL / APR / GLINK!** Just configure `MTK_AFE` DL1/UL1 DMA ring registers over MMIO + I2S clocks + I2C init for `CS43130` HiFi DAC (PRO 7) / SmartPA speaker amp, register `/dev/hakios-audio` & `/dev/hakios-mic` → `HakiosAudio` CoreAudio HAL plugin works immediately! |
| **8** | **`mtk_mali_panfrost` + Mesa Panfrost Midgard in `HakiosMetal`** | **3,500–6,000** (kernel + Mesa glue) | High (4–8 wks) | Linux `drivers/gpu/drm/panfrost/` + Mesa `panfrost` Midgard (GLES 3.1 on Mali-T880!) | **WORKS ONLY on Mali-T880 (`MX6` MP4 & `PRO 7 Std` MP2)!** PowerVR 7XTP (`PRO 7 Plus`) is **impossible** via Panfrost — no open Midgard/Rogue path exists. Start Day 1 with **`OSMesa` (`GL=1`)**; add `mtk_mali_panfrost` (Job Manager + MMU + power domain via `scpsys@10006000` MFG) + Mesa Panfrost Midgard later for 60 fps UI + Metal-over-Panfrost. |
| **9** | **`mtk_connsys` (`MT6631` WMT Wi-Fi/BT) + `mtk_ccci` (Modem) + `mtk_seninf_camsv` (`IMX386`)** | **12,000–25,000+** | **Very High (3–6+ months)** | Vendor kernel `wmt`/`mt6631`, `ccci`/`ccmni`, `imgsensor`/`seninf`/`camsv` | **`mtk_connsys` (`MT6631` WMT)** is **the hardest MediaTek subsystem**: proprietary STP/WMT/HIF-SDIO/EMI shared-memory protocol + closed firmware patches + calibration NVRAM (zero mainline driver). **`mtk_ccci`** (MD1 boot + CCIF/CLDMA + `AT` + `CCMNI` IPv4) is manageable but complex (~3–5k LOC). **`mtk_seninf_camsv`** (`IMX386` raw Bayer into DRAM → feeds our **existing NEON `camera_isp.c`**!) is actually doable (~2–3k LOC) once clocks/I2C/CSI-2 work! |

**Total Estimated New Kernel/Glue LOC to Reach Each Milestone on MediaTek (`MX6`/`PRO 7 Std`):**
- **Day-1 SpringBoard (`GL=1`, `FB` handoff, RAM disk, `UART`/`WDT`/`GIC`/`PSCI`/`USB ECM`):** **~2,900–5,000 LOC**
- **Usable Touch Phone (`+ MSDC eMMC + I2C + Touch + mBack + PWRAP/MT6351 + AFE Audio`):** **~6,100–10,200 LOC**
- **Hardware-Accelerated GPU (`+ mtk_mali_panfrost + Mesa Panfrost Midgard`):** **~9,600–16,200 LOC**
- **Full Daily Driver (`+ MT6631 Wi-Fi/BT + CCCI Cellular + IMX386 Camera`):** **~22,000–41,000+ LOC**

---

## 3. Side-by-Side Comparison Matrix (Honest Scores 1–10)

> **Time estimates assume** one experienced engineer/orchestrator reusing our existing HakiOS `vayu` stack (`f43`), **assuming the bootloader is already unlocked** (bootloader exploit time is extra risk, flagged below!).

| Dimension | **Meizu MX6** (`MT6797`, Helio X20) | **Meizu PRO 7 Standard** (`MT6757CD`, Helio P25) | **Meizu PRO 7 Plus** (`MT6799`, Helio X30) | **Meizu 16th** (`m1882`, `SDM845`) |
|---|---|---|---|---|
| **SoC / CPU** | `MT6797` (2×A72 + 4×A53 + 4×A53) | `MT6757CD` (8×A53 @ 2.6 GHz) | `MT6799` (2×A73 + 4×A53 + 4×A35) | `SDM845` (4×A75 + 4×A55 @ 2.8 GHz) |
| **GPU** | **Mali-T880 MP4** (Midgard → **Panfrost!**) | **Mali-T880 MP2** (Midgard → **Panfrost!**) | **PowerVR 7XTP-MT4** (**DEAD END!**) | **Adreno 630** (FD6xx → **~90% reuse!**) |
| **Display(s)** | 5.5" 1080×1920 IPS | 5.2" 1080×1920 AMOLED + **1.9" 240×536 rear AMOLED** | 5.7" 1440×2560 AMOLED + **1.9" rear AMOLED** | 6.0" 1080×2160 notchless AMOLED |
| **Storage** | eMMC 5.1 (`MSDC0` — easy PIO!) | eMMC 5.1 (`MSDC0` — easy PIO!) | UFS 2.1 (MTK — unverified base/crypto) | UFS 2.1 (`0x1d84000` — **reuses `hakios.ufshc.c`!**) |
| **USB Controller** | `MUSB` (Mentor HDRC) | `MUSB` (Mentor HDRC) | `MTU3` (USB 3.0) | `DWC3` (**reuses `vayu_usbnet.c`!**) |
| **Wi-Fi / BT** | `MT6631` / MTK CONNSYS (hardest!) | `MT6631` CONNSYS (hardest!) | `MT6631` CONNSYS (hardest!) | **`WCN3990`** (**~95% reuse from `vayu`!**) |
| **Audio** | `MTK_AFE` (no ADSP!) | `MTK_AFE` + **`CS43130` HiFi DAC** (no ADSP!) | `MTK_AFE` + **`CS43130` HiFi DAC** | `WCD9341` + `CS35L41` + ADSP (~75% reuse) |
| **Main Camera** | `IMX386` (12 MP) | Dual `IMX386` (12 MP) | Dual `IMX386` (12 MP) | `IMX380` + `IMX350` (OIS) |
| **Upstream Linux / UEFI** | **7/10** (`mt6797.dtsi` upstream! GICv3/PSCI/UART/I2C/WDT/clk/pinctrl) | **4/10** (community-only `mt6757`, weaker DTS) | **1/10** (legacy 4.4 vendor BSP only) | **9/10** (`sdm845-mainline` + **`edk2-sdm845` `--device m1882`**!) |
| **Bootloader Unlock Risk** | **5/10** (`mtkclient` BROM, needs patched `lk`) | **5/10** (`mtkclient` BROM, needs patched `lk`/exploit) | **3/10** (SLA/DA auth, hard brick risk) | **5/10** (locked stock; EDL/service unlock + `edk2-sdm845`) |
| **Code Reuse from `vayu`** | **5.5/10** (~55% total: ~95% UL, ~0–5% SoC) | **5/10** (~50% total: ~95% UL, ~0–5% SoC) | **4.5/10** (~45% total; **GPU 0/10**) | **9/10** (**~85–90% total reuse!**) |
| **GPU Acceleration Path** | **7/10** (Mali-T880 MP4, Panfrost GLES 3.1) | **6/10** (Mali-T880 MP2, weaker 2-core perf) | **1/10** (**PowerVR = NO open driver**) | **9/10** (Adreno 630 = FD6xx sibling to A640) |
| **Wi-Fi / Modem Feasibility** | **2/10** (`MT6631` WMT + `CCCI` reverse-eng) | **2/10** (`MT6631` WMT + `CCCI` reverse-eng) | **2/10** (`MT6631` WMT + `CCCI` reverse-eng) | **8.5/10** (`WCN3990` + `MPSS`/`QMI`/`IPA` done) |
| **Audio Simplicity** | **8/10** (no ADSP FW!) | **8.5/10** (no ADSP + `CS43130`!) | **7.5/10** (no ADSP, sparse `mt6799` docs) | **7.5/10** (ADSP reuse, needs `WCD9341`/`CS35L41`) |
| **Cool Factor / Uniqueness** | **6/10** (first MTK iOS port!) | **9.5/10** (iOS + **rear 1.9" AMOLED** + HiFi DAC!) | **6/10** (rear AMOLED wasted on slow SW GL) | **8/10** (notchless AMOLED, daily-driver iOS!) |
| **Time to First SpringBoard (`GL=1`)** | **4–6 weeks** | **5–7 weeks** | **6–9 weeks** (unverified UFS) | **1–2 weeks** |
| **Time to Touch + Storage + Audio** | **8–12 weeks** | **10–14 weeks** *(+3–6 wks rear AMOLED)* | **14–20 weeks** | **3–5 weeks** |
| **Time to Daily Driver** *(GPU + Wi-Fi + Modem + Cam)* | **6–12+ months** *(Wi-Fi/modem bottleneck)* | **7–14+ months** *(Wi-Fi/modem bottleneck)* | **Not realistic** *(no GPU driver)* | **6–12 weeks** *(realistic!)* |
| **Overall Verdict Score** | **6.5 / 10** *(Best MTK choice)* | **6.0 / 10** *(Best novelty/fun MTK)* | **2.5 / 10** *(**DO NOT PICK**)* | **9.0 / 10** *(**Best overall**)* |

> [!WARNING]
> **PowerVR Warning — Meizu PRO 7 Plus (`MT6799`, Helio X30):**  
> Do **NOT** pick the PRO 7 Plus (or the `MT6799` High Edition of PRO 7!). Its **PowerVR 7XTP-MT4** GPU is closed-source Imagination Rogue architecture with **no Panfrost support**, no mature open-source Mesa Vulkan/GLES driver for this generation, and **no official mainline Linux DTS**. You would be stuck on software `OSMesa` forever — negating the 1440×2560 AMOLED display and Helio X30 silicon. Double-check the exact SKU (`M792H`/`M792Q` = `MT6757CD` Mali-T880 vs `M793H`/`M793Q`/`M1793` = `MT6799` PowerVR) before purchasing!

---

## 4. Executive Recommendation: Which Meizu Should Vlad Pick?

- **If the goal is a genuinely usable, fast, daily-driver iOS Meizu (Wi-Fi, BT, LTE, Adreno GPU, Camera, AMOLED):**  
  **Pick Meizu 16th (`m1882`, `SDM845`).** You reuse **85–90%** of `vayu` (`edk2-sdm845` already lists `m1882`!), boot SpringBoard in **1–2 weeks**, and hit daily-driver parity (Adreno 630, WCN3990 Wi-Fi/BT, UFS 2.1, DWC3 USB, QMI/IPA LTE) months faster than any MediaTek port. *(One known difference: optical in-display fingerprint replaces Goodix capacitive, and audio uses `WCD9341` + `CS35L41` instead of `TAS2562`.)*
- **If the goal is specifically proving HakiOS works on MediaTek (non-Qualcomm) silicon — AND having a real open-source GPU path:**  
  **Pick Meizu MX6 (`MT6797`, Helio X20, Mali-T880 MP4).** Upstream Linux already gives you `mt6797.dtsi` (verified `gic-v3`, `psci-0.2`, `sysirq`, `uart`, `i2c`, `wdt`, `scpsys`, `pinctrl`), eMMC 5.1 PIO is tiny, and Mali-T880 MP4 is twice as strong as PRO 7's MP2 under Panfrost.
- **If the goal is maximum viral/hobbyist cool factor (dual-screen iOS with rear 1.9" AMOLED widget/notification display + `CS43130` HiFi DAC):**  
  **Pick Meizu PRO 7 Standard (`MT6757CD`, Helio P25, Mali-T880 MP2)** — **NOT** the Plus! Treat Wi-Fi (`MT6631`) and the rear AMOLED as stretch milestones after core iOS works over USB/eMMC/Touch/Audio.

---

## 5. Concrete Milestone 1–6 Bringup Roadmap

### Path A — MediaTek Track (`MX6 MT6797` or `PRO 7 Standard MT6757CD`)

| Milestone | Deliverable | Exit Criteria (Verifiable) | Est. Duration | New Code |
|---|---|---|---|---|
| **M1 — Unlock, Dump & Bare-Metal Hello** | Full BROM/`mtkclient` backup (`preloader`, `lk`, `seccfg`, `boot`, `nvram`, `persist`, live DTB & scatter/GPT); `xnuloader-mtk` + `mtk_wdt` + `mtk_uart` | Serial/ramconsole prints `xnuloader-mtk` banner → XNU `_start` → `PE_init_platform` with **0 WDT resets** | 1–2 weeks *(+ unlock risk)* | ~950–1,600 LOC |
| **M2 — Day-1 SpringBoard (`GL=1` + SMP + FB)** | `GICv3`+`mtk_sysirq` (`intpol`), `13 MHz` timer verify, `PSCI` SMP (all cores), `mtk_fb` simple FB handoff from LK, RAM-disk rootfs | `OSMesa` (`GL=1`) renders **iOS 16.5 SpringBoard** on the real LCD/AMOLED; `fbshot` / `vayu_eyes` confirmed via `ramconsole`/log | 2–4 weeks | ~800–1,500 LOC |
| **M3 — USB Network & Host Bench Parity** | `mtk_usbnet` (`MUSB` polled gadget) wired into existing `vayu_usbnet_{ecm,mtp,mux}.c` | Linux host sees `en2` (`10.11.0.2/24`) + `05ac:12a8`; TCP `5140` log, `5141` cmd, `5143` `sweetd`, `5144` fbstream, Lockdown/AFC `READ_DIR /` live | 1.5–2.5 weeks | ~1,200–2,000 LOC |
| **M4 — Persistent Storage + Touch + Power + Audio** | `mtk_msdc` (PIO→DMA + GPT parser) + `var_store` + `mt65xx_i2c` + Touch + `mBack` Home + Backlight + `PWRAP`/`MT6351` battery/reboot + `mtk_afe` (`CS43130`/SmartPA) | Multi-touch SpringBoard, working Home button, persistent `/private/var`, real battery %, clean reboot, stereo sound via `HakiosAudio`! *(Optional PRO 7 side-quest: rear 1.9" AMOLED reverse-eng)* | 4–6 weeks | ~3,200–5,200 LOC |
| **M5 — Hardware GPU (`Panfrost` Midgard)** | `mtk_mali_panfrost` (`scpsys` MFG domain + Job Manager + MMU + IRQ) + Mesa Panfrost Midgard backend wired into `HakiosMetal` frontend | 60 fps hardware-composited SpringBoard, Safari/Apps render via Mali-T880 (**MX6 MP4 / PRO 7 Std MP2**) | 4–8 weeks | ~3,500–6,000 LOC |
| **M6 — Connectivity & Camera (Long Tail)** | (a) `mtk_seninf_camsv` (`IMX386` → existing NEON `camera_isp.c` + HDR+); (b) `mtk_ccci` (`AT`+`CCMNI` cellular); (c) `mtk_connsys` (`MT6631` WMT Wi-Fi/BT — **highest risk!**) | Camera.app captures real Bayer photos, cellular data/SMS/voice via `ctshimd`/`apphangd`, Wi-Fi/BT join | 3–6+ months | ~12,000–25,000+ LOC |

### Path B — Qualcomm Fast Track (`Meizu 16th m1882`, `SDM845`)

| Milestone | Deliverable | Exit Criteria | Est. Duration | Reuse / Delta |
|---|---|---|---|---|
| **M1 — EDL/Unlock + `edk2-sdm845` Boot** | Full EDL backup; build `edk2-sdm845 --device m1882`; boot existing `xnuloader.efi` + XNU-8796 | UEFI framebuffer + `GICv3` + `PSCI` + `DWC3` `en2` (`5140`/`5141`/`5143`/`05ac:12a8`) live | 3–7 days *(+ unlock)* | ~90% reuse from `vayu` |
| **M2 — Day-1 SpringBoard (`GL=1`) + UFS** | Adapt `UFSHCI` (`0x01d84000`, `GIC_SPI 265`) + `SDM845` memory map + `m1882` panel FB | iOS 16.5 SpringBoard + persistent `/private/var` on UFS 2.1 | 1–2 weeks | ~85% reuse |
| **M3 — Touch + Buttons + Battery + Audio** | Port `m1882` touch IC + `PM8998`/PMIC + `ADSP`/`WCD9341`/`CS35L41` | Touch, Home/gestures, charging readout, dual stereo speakers + mic | 2–3 weeks | ~70% reuse |
| **M4 — Adreno 630 + `WCN3990` Wi-Fi/BT** | Add `0x06030001` (A630) chip constants to `vayu_adreno.c`/`hakios-metal`; port `WCN3990` boarddata/cal | 60+ fps GPU UI + WPA2 Wi-Fi + BT LE/Classic | 2–4 weeks | **~90–95% reuse!** |
| **M5 — Cellular (`MPSS`/`QMI`/`IPA`) & Camera** | `m1882` modem PIL/rmtfs + `IMX380`/`IMX350` sensor tables into `camera_isp.c` | LTE data (`pdp_ip0`), calls/SMS, sharp rear photos via existing NEON ISP | 3–6 weeks | ~70–85% reuse |
| **M6 — Polish (`iOS 27` + `macOS 13.4` Tri-Boot + RUCA/App Store)** | Turn on existing `inject_ruca.c`, `sapd`, `vayu_lockdown_bridge`, `i27`/`mac13` ABIs | Full parity with `vayu` `f43`! | 1–2 weeks | **100% reuse!** |

---

## 6. Key Pre-Purchase Verification Checklist (Before Buying Any Target)

1. **Exact model & SoC sticker/ROM check:** Confirm PRO 7 is `M792H`/`M792Q` (`MT6757CD`, Mali-T880), **NOT** `M793H`/`M793Q`/`M1793` (`MT6799`, PowerVR). Confirm Meizu 16th is `M1882` (`SDM845`).
2. **Bootloader unlock verification:** Confirm a working, reversible backup/unlock method (`mtkclient` BROM dump on `MX6`/`PRO 7 Std`, or EDL/unlock state on `16th`) **and** pull full stock `boot.img`, `dtb`, `scatter`/`rawprogram*.xml` BEFORE touching a single byte of flash.
3. **Exact DTB hardware IDs to read from the real unit first:** GIC version & bases (`MT6757CD` especially), `MSDC0`/`UFSHCI` base/IRQ, touch controller I2C address & IC, `CS43130`/SmartPA I2C addresses, battery fuel-gauge IC, and (for PRO 7) rear AMOLED interface/controller IC.

---

## References (Verified Sources in This Audit)

- Build VM kernel tree: `build:/mnt/rb3/hakios-spill/i16-f12/tree/` (`bsd/dev/vayu_*`: 77 live files / 130,959 LOC; `bsd/dev/hakios.*`: 38 live files / 57,789 LOC; `iokit/Kernel/{Mini*,Vayu*,hakios*,vayu*}`: 15 live files / 16,311 LOC; `osfmk/arm64/{gic_v3_irq.c,psci_smp.c,psci_smp.h}`: 2,122 LOC; `pexpert/pexpert/arm64/BCM2837.h`: 80 LOC)
- Build VM userland: `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/` (131 files / 105,335 LOC; 34 files with any SoC keyword hits) & `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/src/` (103 files / 68,354 LOC; 16 files with hits)
- Build VM Metal stack: `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/` (16,313 LOC) & `build:/mnt/rb3/hakios-spill/i16-f12/smoke/xnuloader/` (6,667 LOC) & `build:/mnt/rb3/hakios-spill/f10-mac/tree/bsd/dev/vayu_eyes.c` (846 LOC)
- Local verified files: [vayu_lockdown_bridge.f42.c](file:///home/vlad/brawl2/f42-work/f42_01_afc_readdir/vayu_lockdown_bridge.f42.c), [hakios-sm8150/device.conf](file:///home/vlad/brawl2/hakios-sm8150/device.conf), [ref-hakios-sm7325/device.conf](file:///home/vlad/brawl2/ref-hakios-sm7325/device.conf), [M07_mtk_storage_msdc_ufs.md](file:///home/vlad/brawl2/meizu-ios-research/M07_mtk_storage_msdc_ufs.md), [_mt6797.dtsi](file:///home/vlad/brawl2/meizu-ios-research/_mt6797.dtsi)
- External upstream references confirmed via web search: `edk2-porting/edk2-sdm845` (`--device m1882`), mainline Linux `mt6797.dtsi` (verified GICv3/PSCI/sysirq/UART/I2C/WDT/scpsys), Mesa Panfrost Midgard (`Mali-T880` GLES 3.1), `mtkclient` BROM unlock caveats for Meizu `lk`.

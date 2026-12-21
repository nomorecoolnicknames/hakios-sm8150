# M19 — GitHub Vacuum: Meizu 16th (`m1882`, Qualcomm SDM845) + Existing HakiOS SDM845 & `edk2-sdm845` Ports

**Date:** 2026-12-21  
**Role:** Read-only research (`M19`). Zero Codex, zero DualSense, zero secrets.  
**Context:** While researching MediaTek **Meizu PRO 7** and **MX6**, `gunwest` also shows **`Bus 001 Device 111: ID 2a45:0c01 Meizu Corp. 16th`** plugged in directly. `2a45` is Meizu's USB Vendor ID (`0c01` = composite MTP/ADB debugging state). Unlike PRO 7 and MX6, **Meizu 16th (`m1882`) is a Qualcomm Snapdragon 845 (`SDM845`) flagship** — the exact same SoC generation immediately preceding our working **POCO X3 Pro (`vayu`, `SM8150`)**.

---

## Executive Summary

1. **Upstream `oosexgang/hakios-xnu-kernel` (`build:/mnt/rb3/hakios-spill/upstream-oosexgang/hakios-xnu-kernel`, commit `e72c3ed`):**
   - Contains **no** in-tree `sdm845` device package under `arch/arm64/boot/dts/` (only `_template`, `qemu-virt`, and `redmi-note-10-je` / SM4350).
   - **However**, its common driver layer explicitly targets **"every Snapdragon since the SDM845"** (`Documentation/chipsets.md`, `Documentation/kconfig.md`, `Documentation/drivers.md`, `drivers/board/cpufreq_hw.h` with `HAKIOS_CPUFREQ_OSM = 1` for SDM845–SM8250).
   - It also ships `arch/arm64/tools/pacstrip.c` + `arch/arm64/kernel/a64emu.c` so **`arm64e` userland (iOS 26/27 / Darwin 26/27)** runs on **non-PAC ARMv8.2-A cores** — verified on `renoir` (SM7350) and our `vayu` (SM8150).
2. **Existing community HakiOS / XNU ports on SDM845 ARE real and working:**
   - **OnePlus 6T (`fajita`):** `kiwiiiii-eth/hakios-xnu-kernel` (`fajita` branch, found in local `forks-scan/forks.tsv`) + `kiwiiiii-eth/hakios-fajita` + `oosexgang/hakios-xnu-kernel` **PR #37** + `MineJPGcraft/fajita-hakios`. Reported working: **Adreno 630 GPU, WCN3990 Wi-Fi, SDM845 modem/LTE, RMI4 touch, PMI8998 charging/flash/haptics** on iOS 16.5!
   - **POCO F1 (`beryllium`):** `ry-diffusion/Bergamota` (iOS 18 / iOS 26 experimental, `Heartwood` XNU + `Renegade` PAC-stripper + `Chlorophyll` Metal-to-freedreno on **Adreno 630**) and `LakoMoor/ios-beryllium` (iOS 16).
   - **Xiaomi Mi 8 (`dipper`):** `manysuq/hakios-xnu-kernel-dipper`.
   - **Xiaomi Mi MIX 2S (`polaris`):** `luuu20309` community fork (touch + framebuffer bring-up).
3. **Meizu 16th (`m1882`) already has `edk2-sdm845` (Renegade Project) UEFI support + community Android/mainline repos:**
   - **YES in `edk2-porting/edk2-sdm845` / `edk2-porting/edk2-msm`:** `bash build.sh --device m1882` (sibling `m1892` = Meizu 16th Plus also supported).
   - **NO official kernel source on `github.com/meizuosc`:** Only unanswered GPL request issues (`#36`, `#42`). Community repos exist instead (`MeizuCustoms/android_kernel_meizu_sdm845`, `MoKee/android_device_meizu_m1882`, `rtx4d/android_device_meizu_m1882`, `aiden09/android_device_meizu_m1882`, `thune-xiaobai/android_device_meizu_16th`).
   - **Mainline Linux (`sdm845-mainline`):** `AirSupplyNoobMaster233/meizu-m1892-mainline-linux` (sibling `m1892`), plus `SOFEF00M` AMOLED panel driver in `gitlab.com/sdm845-mainline/linux`. Early `m1882` postmarketOS boots via `simple-framebuffer`.
4. **THE #1 CRITICAL GATE: Bootloader Unlock on Vlad's `m1882`:**
   - Meizu 16th ships with a **tightly locked bootloader** and a **dummy OEM Unlocking toggle** in Developer Options.
   - Standard `fastboot flashing unlock` fails unless previously unlocked.
   - Unlike Xiaomi (`vayu`) or older MediaTek (`mtkclient`/`kamakiri`), **there is NO universally verified free, auth-free public firehose loader** in `bkerler/edl` for all Meizu 16th firmwares. Historical unlocks relied on (a) paid `_req.dat`/`_res.dat` signed fastboot token services, (b) `EDL 9008` (`MSM_ID 0x0008b0e1`, UFS) with leaked/patched firehose + `frp` partition hex patch (`0x7fff0` → `0x01`, per `sukanka/MEIZU16S_unlock_tutorial`, archived 2022), or (c) commercial repair boxes (UFI, FDTool, TFT Unlock Tool) — sometimes requiring back-cover teardown to short EDL test points.
   - **Action needed before ANY porting work:** Check whether Vlad's plugged-in `m1882` is **already unlocked** (not probed during this read-only research). If already unlocked, **Meizu 16th crushes both PRO 7 and MX6 by an order of magnitude** for HakiOS.
5. **Hardware reuse from `vayu` (`SM8150`) is ~75–85% (slightly lower than 85–90% once real SDM845 register/driver deltas are counted — full honest breakdown below).**

---

## 1. HakiOS & XNU SDM845 Ecosystem (Local + Upstream + GitHub)

### 1.1 Upstream `oosexgang/hakios-xnu-kernel` (`build:/mnt/rb3/hakios-spill/upstream-oosexgang/hakios-xnu-kernel`)

Inspected read-only at commit `e72c3ed` (`Documentation/drivers.md: the system's sleep and XTRA`, 2026-12-08):

- **Device packages present under `arch/arm64/boot/dts/`:**
  - `_template/`
  - `qemu-virt/`
  - `redmi-note-10-je/` (SM4350)
  - *(No `sdm845` / `beryllium` / `enchilada` / `fajita` / `polaris` / `dipper` / `star2qlte` / `m1882` DTS directory in tree.)*
- **Explicit SDM845 support in common drivers:**
  - `Documentation/chipsets.md:4,22`: *"written once for every Qualcomm chip since the SDM845"* — `cpufreq { }` explicitly handles **OSM firmware (SDM845, SM8150, SM8250, SC7180, SM6350, SM7225)** and EPSS (SM8350+).
  - `drivers/board/board.h:94`: `HAKIOS_CPUFREQ_OSM = 1 /* "osm": the OSM's firmware of the SDM845 to the SM8250 */`.
  - `drivers/board/cpufreq.c:3,9`, `drivers/board/cpufreq_hw.h:2,7`, `workbench/thermal_driver_test.c:288`: unit-tested OSM layout.
  - `Documentation/kconfig.md:30`, `Documentation/drivers.md:72`, `CHANGELOG.md:65-66`.
- **`arm64e` / non-PAC execution path (`pacstrip` + `a64emu.c`):**
  - `arch/arm64/tools/pacstrip.c`: rewrites PAC instructions in Mach-O binaries and `dyld_shared_cache_arm64e` to plain equivalents (`RETAB→RET`, `BLRAA→BLR`, `PACIA/AUTIA→NOP`, `PACGA→EOR`) and recomputes code signature page hashes.
  - `arch/arm64/kernel/a64emu.c`: EL0 undefined-instruction trap emulator for runtime/missed `arm64e` instructions that ARMv8.2 cores lack:
    - `RETAA/RETAB`, `BRAA*`, `BLRAA*`, `PAC*/AUT*/XPACI/XPACD`, `PACGA`, `LDRAA/LDRAB`
    - `LDAPUR/LDAPURS/STLUR` (**RCPC2** — ARMv8.4)
    - `FJCVTZS` (**JSCVT** — ARMv8.3)
    - `SB` (Speculation Barrier — ARMv8.5)
  - Note: **Local `ref-upstream/oosex-kernel/Documentation/darwin26-boot.md:19`** confirms Darwin 26.6.2 (`arm64e`) booting on `renoir` (non-PAC ARMv8.2), and our own `vayu` (`SM8150`, non-PAC ARMv8.2) boots **iOS 16.5 + iOS 27 + macOS 13.4** (`STATE.md`).
- **Metal / `ir3` references to Adreno 630:**
  - `components/metal/docs/air.md:2207`: explicitly notes `a630` disassembly timings from `ir3_compiler` (same **A6xx** family as `vayu`'s Adreno 640).

### 1.2 Community SDM845 HakiOS / XNU Ports on GitHub

| Device | Codename | Repository / Source | Key Findings |
|---|---|---|---|
| **OnePlus 6T** | `fajita` | `kiwiiiii-eth/hakios-xnu-kernel` (`fajita` branch) — confirmed in local `forks-scan/forks.tsv` + `kiwiiiii-eth/hakios-fajita` | **Adreno 630, SDM845 modem/LTE, WCN3990 Wi-Fi (`ath10k`/LinuxKPI), RMI4 touch, PMI8998 charging/flash/haptics** on iOS 16.5 ("OPiOS"). |
| **OnePlus 6T** | `fajita` | `oosexgang/hakios-xnu-kernel` **PR #37** + `MineJPGcraft/fajita-hakios` (`research-community.md:140`) | Critical SDM845 gotchas: **`soc_vtimer=19` (PPI 19, not 27)**, **`ufs_shared_pa=` required for UFS start**, `var_store=1` periodic save; CommCenter loops without `AppleBasebandPCI`/etc. |
| **OnePlus 6T** | `fajita` | `miguelgargs/hackios-xnu-kernel` (`forks-scan/forks.tsv`) | Early fork targeting `fajita`. |
| **POCO F1** | `beryllium` | `ry-diffusion/Bergamota` (forks: `salad-rice-tables/Bergamota`) | Experimental **iOS 18 / iOS 26** on SDM845: `Heartwood` (XNU), `Enxerto` (bootloader), `Renegade` (arm64e PAC-stripper), **`Chlorophyll` (Metal-to-freedreno on Adreno 630)**. |
| **POCO F1** | `beryllium` | `LakoMoor/ios-beryllium` | Early iOS 16 bring-up on `beryllium`. |
| **Xiaomi Mi 8** | `dipper` | `manysuq/hakios-xnu-kernel-dipper` (`research-community.md:143`) | SDM845 kernel/loader port for `dipper`. |
| **Mi MIX 2S** | `polaris` | `luuu20309` forks | Experimental XNU bring-up, touch & framebuffer on `polaris`. |

**Why this matters:** Every hard SDM845-specific delta vs SM8150 (`soc_vtimer=19`, `Adreno 630`, `SDM845` modem/RPMh, `PMI8998`, `WCN3990`, `ufs_shared_pa`) has **already been solved publicly** on `fajita` / `beryllium`!

---

## 2. Meizu 16th (`m1882`) Open-Source & Firmware Ecosystem

| Area | Status | Repositories / Details |
|---|---|---|
| **Official Meizu kernel (`github.com/meizuosc`)** | ❌ **Missing** | No kernel source repo for `m1882`/`16th`/`sdm845` under `meizuosc`. Only GPL request issues (`meizuosc/meizuosc.github.io` #36, #42). |
| **Community SDM845 kernel** | ✅ Exists | `MeizuCustoms` org (`android_kernel_meizu_sdm845`) — community kernel + common vendor blobs for `m1882`/`m1892`. |
| **Custom ROM device trees** | ✅ Exists | `MoKee/android_device_meizu_m1882`, `rtx4d/android_device_meizu_m1882` (AOSPA), `thune-xiaobai/android_device_meizu_16th`, sibling `xingrz/android_device_meizu_m1892` (16th Plus). |
| **TWRP / OrangeFox tree** | ✅ Exists | `aiden09/android_device_meizu_m1882`. |
| **UEFI (`edk2-sdm845` / Renegade Project)** | ✅ **Supported** | `edk2-porting/edk2-sdm845` (and successor `edk2-porting/edk2-msm`): explicit `m1882` & `m1892` targets (`bash build.sh --device m1882`, test via `fastboot boot boot_m1882.img`). GOP framebuffer, UFS storage, USB, PMIC buttons (`m1892` commit). Some drivers/configs shared with `m1892`. |
| **Mainline Linux / postmarketOS** | ⚠️ Early / Experimental | `AirSupplyNoobMaster233/meizu-m1892-mainline-linux` (16th Plus), `gitlab.com/sdm845-mainline/linux` (contains **`SOFEF00M` AMOLED panel driver** for Meizu 16th family). `meizu-m1882` early pMOS boots via `simple-framebuffer` + USB network. |
| **Bootloader Unlock** | 🔴 **HIGH RISK / GATE** | Locked out-of-the-box; dummy OEM Unlock toggle in Settings. `fastboot flashing unlock` fails (`command not support` / `flashing is not allowed in locked state`). |
| **EDL 9008 / Firehose** | 🔴 **Auth / Scarcity** | `MSM_ID: 0x0008b0e1` (SDM845, UFS). Enter via `Vol+ + Vol-` + USB or back-cover hardware test points. **No universally verified free, auth-free loader in `bkerler/edl`** for patched firmwares. Historical unlocks: paid `_req.dat`/`_res.dat` token services, `sukanka/MEIZU16S_unlock_tutorial` (archived Sep 2022; `frp` byte `1` at offset `0x7fff0`), or commercial boxes (UFI, FDTool, TFT Unlock Tool). |

> **Honest Warning:** Improper EDL firehose flashing or `frp`/`private` hex-patching on Meizu SDM845 carries real hard-brick risk (requiring authorized service recovery). Verify current bootloader lock state first before touching any partitions!

---

## 3. Meizu 16th (`m1882`) Hardware vs POCO X3 Pro (`vayu`, `SM8150`)

> **Important factual correction on `arm64e`:** The task prompt states *"Kryo 385 ARMv8.2-A -> supports BOTH iOS 16.5 AND iOS 27 `arm64e` + macOS 13.4"*. To be strictly accurate: **neither** Kryo 385 (`Cortex-A75`/`A55`, SDM845) **nor** Kryo 485 (`Cortex-A76`/`A55`, SM8150) has **hardware PAC (`ARMv8.3-A`)**. Both are **ARMv8.2-A** (LSE + FP16, no hardware PAC/RCPC2/JSCVT/SB). Both run `iOS 27` `arm64e` **only via `pacstrip` + `a64emu.c`** — which is already proven in HakiOS upstream and on `vayu`.

| Subsystem | Meizu 16th (`m1882`, SDM845) | POCO X3 Pro (`vayu`, SM8150) | Reuse / Delta vs `vayu` |
|---|---|---|---|
| **CPU / ISA** | Kryo 385 (4×A75 + 4×A55), **ARMv8.2-A** (no PAC) | Kryo 485 (1+3×A76 + 4×A55), **ARMv8.2-A** (no PAC) | **~95% reuse.** Same `pacstrip` + `a64emu.c` path for iOS 16.5 / iOS 27 `arm64e` / macOS 13.4. **Delta:** `cpufreq` OSM is **2 clusters (4+4)** vs SM8150 **3 clusters (4+3+1)**; `vtimer` **PPI 19** (not 27, per `fajita` PR #37). |
| **RAM** | **6 GB or 8 GB LPDDR4X** | 6 GB or 8 GB LPDDR4X | **Identical class.** *(6 GB is tighter for iOS 27/macOS 13.4; 8 GB is comfortable.)* |
| **GPU** | **Adreno 630** (`A6xx`, Freedreno/`ir3`) | **Adreno 640** (`A6xx`, Freedreno/`ir3`) | **~90% reuse.** Same A6xx family + `HakiosMetal` / Mesa `ir3` (`air.md` already tracks `a630`). Needs A630 chip ID/GMU/FW (`a630_sqe.fw`/`a630_gmu.bin`) and clocks; `fajita` + `Bergamota` already run A630. |
| **Wi-Fi / BT** | **Qualcomm WCN3990** (802.11ac 2×2, BT 5.0) | **Qualcomm WCN3990** | **~95–100% chip reuse.** Same `hakios.wlfw.c`/`lx.c`/`bt.c` stack (check board-specific `bdwlan` BDF calibration, SMMU stream ID, and QUP SE UART index for BT). |
| **Storage** | **UFS 2.1** (`64/128 GB`, no microSD) | UFS 3.1 (`128/256 GB` + microSD) | **~95% reuse.** Same UFSHCI driver (`hakios.ufshc.c` / `vayu_ufs.c`). Note `ufs_shared_pa=` gotcha from `fajita` PR #37. |
| **USB** | **DWC3, USB Type-C (USB 2.0)** | DWC3, USB Type-C (USB 2.0) | **~95% reuse.** Same `DWC3` + `05ac:12a8` / `vayu_usbnet_mux.c` stack (check PHY init offsets for SDM845 QUSB2/SNPS). |
| **IPC / RPMh / SMMU** | RPMh + `cmd_db` + `SMEM` + **APCS IPC (`qcom,sdm845-apcs-hmss-global`)** + SMMU | RPMh + `cmd_db` + `SMEM` + **IPCC (`0x00408000`)** + SMMU | **~75% reuse.** **Real SoC delta:** SDM845 uses **APCS IPC mailbox**, NOT SM8150's IPCC block! Register bases, SMMU stream IDs, and TLMM tile layout differ. |
| **Cellular / Modem / IPA** | SDM845 MPSS/ADSP/QRTR/QMI + **IPA 3.5.1** | SM8150 MPSS/ADSP/QRTR/QMI + **IPA 4.1** | **~75–80% reuse (logic).** QMI/GLINK/QRTR/MPSS reuse is high, and **`fajita` already works on SDM845 LTE** — but **IPA 3.5.1 != IPA 4.1** register/endpoint/command layouts! |
| **PMIC / Charging / Buttons** | **PM845 + PMI8998 + PM8005**, 3010 mAh | PM8150 + PM8150B + PM8150L, 5160 mAh | **~60% reuse.** Different PMIC register map (but `fajita` already has **PMI8998** charging/flash/haptics drivers!). |
| **Display Panel** | **6.0" Samsung Super AMOLED** (`1080×2160`, **`SOFEF00M`**, no notch) | 6.67" IPS LCD (`1080×2400`, NT36672C, punch-hole) | **~50% reuse (GOP/MDP pipe only).** Completely different panel/DCS/brightness (AMOLED DCS dimming vs WLED backlight). Bonus: notchless symmetric bezel, `SOFEF00M` driver exists in `sdm845-mainline`. |
| **Touch Controller** | Integrated AMOLED touch IC (vendor varies / verify from live DT on unlocked unit) | Novatek NT36672C / FocalTech | **New driver or adaptation.** Needs exact I2C/SPI IC ID from live device DT (or `MoKee`/`rtx4d` kernel config). |
| **Audio** | **WCD9341** Aqstic codec + **Cirrus Logic CS35L41** stereo amps + **3.5mm jack** | WCD937x/Aqstic + smart amp + 3.5mm jack | **~70% reuse.** Same ADSP/APR/SLIMbus architecture; `CS35L41` needs smart-amp init (or fallback to `WCD9341` headphones/earpiece first). |
| **Haptics** | **AW8697** linear haptic motor (*mEngine*) | Linear motor | **Low reuse.** Separate I2C driver if wanted (non-blocking for bring-up). |
| **Camera** | Rear **Sony IMX380 (12 MP, OIS) + IMX350 (20 MP)**; Front 20 MP (`S5K3T1`/`IMX376`) | Rear IMX582 + OV8856 + macro + depth; Front S5K3T2 | **~60–70% reuse (framework).** Same CSIPHY/IFE/CCI architecture, completely different sensor register tables/tuning/OIS (`IMX380`/`IMX350` vs `IMX582`). |
| **Fingerprint** | **Optical in-display FOD (Synaptics)** | Side capacitive (Goodix) | **0% reuse.** Optical in-display FOD requires AMOLED HBM illumination + Synaptics TEE protocol — hard/low priority. |
| **NFC** | **None** (domestic CN Meizu 16th has no NFC) | Yes | N/A — absent in hardware. |

**Honest overall code reuse estimate from `vayu` (`SM8150`) + `fajita` (`SDM845`):**  
- Core kernel + `arm64e`/Darwin 27 userland + `HakiosMetal` + `WCN3990` + `UFSHCI` + `DWC3 USB`: **~85–90% reuse**.  
- Whole-device port (including PMIC `PMI8998`, `APCS IPC`, `IPA 3.5.1`, `SOFEF00M` AMOLED, touch IC, `CS35L41`, `IMX380`/`IMX350`, optical FOD): **~75–85% reuse** (substantially higher if borrowing SDM845 deltas directly from `kiwiiiii-eth/hakios-xnu-kernel` `fajita` branch + `Bergamota`).

---

## 4. Honest Side-by-Side Verdict: Meizu 16th vs MX6 vs PRO 7

| Criterion | **Meizu 16th (`m1882`)** | **Meizu MX6 (`m685`)** | **Meizu PRO 7 / Plus** |
|---|---|---|---|
| **SoC** | **Qualcomm Snapdragon 845 (`SDM845`)** | MediaTek Helio X20 (`MT6797`) | MediaTek Helio P25 (`MT6757CD`) / Helio X30 (`MT6799`) |
| **CPU ISA** | **ARMv8.2-A** (LSE + FP16; no HW PAC) | ARMv8.0-A (no LSE, no FP16, no PAC) | ARMv8.0-A (no LSE, no FP16, no PAC) |
| **iOS 16.5 feasible?** | **YES** (proven on SDM845 `fajita`/`beryllium`) | Extremely hard / unported | Extremely hard / unported |
| **iOS 27 `arm64e` + macOS 13.4?** | **YES** (via `pacstrip` + `a64emu.c`, same as `vayu`; prefer 8 GB RAM) | **Practically NO** (ARMv8.0-A, RAM/GPU gaps) | **Practically NO** (ARMv8.0-A, RAM/GPU gaps) |
| **GPU & Metal path** | **Adreno 630** (`A6xx`, Mesa `ir3` / `HakiosMetal` / `Chlorophyll` **already work**) | **Mali-T880 MP4** (no `ir3`, no HakiOS Metal) | **Mali-T880 MP2** (P25) / **PowerVR 7XTP-MT4** (X30 — **worst-case closed GPU**) |
| **Existing HakiOS/XNU port for SoC?** | **YES** (`fajita`, `beryllium`/`Bergamota`, `dipper`, `polaris`) | **NO** (`oosexgang/xnu-kernel-mtk-helio` only targets MT6768 Helio G85 / Mali-G52) | **NO** (same — zero MT6757CD/MT6799 XNU ports) |
| **Existing UEFI (`edk2`)?** | **YES** (`edk2-porting/edk2-sdm845` `--device m1882`) | **NO** | **NO** |
| **Official Meizu kernel source?** | ❌ No (`meizuosc` issues #36/#42 unanswered), but `MeizuCustoms` exists | ✅ `meizuosc/m685` (old 3.18 Android 6/7 tree) | ⚠️ Limited/outdated MTK BSPs |
| **Bootloader unlock difficulty** | 🔴 **Hard if still locked** (no universal free auth-free EDL loader; test-point / paid token / FRP patch risk) | 🟡 Easier via **`mtkclient` / `kamakiri`** BROM exploit (old MT6797) | 🟡/🔴 Varies (P25 BROM exploit possible; X30 much rarer/harder) |
| **Reuse from Vlad's `vayu` repo** | **~75–85%** (85–90% core SoC/Wi-Fi/BT/GPU/UFS/USB) | **<10%** (different vendor, arch, GPU, modem, storage) | **<10%** (different vendor, arch, GPU, modem, storage) |
| **Cool factor / quirk** | Clean notchless Samsung AMOLED, dual speakers, `3.5mm`, already plugged into `gunwest` | Historic deca-core MTK | Rear secondary AMOLED display (would require custom driver) |

### Final Recommendation

1. **If Vlad's Meizu 16th (`m1882`) bootloader is ALREADY unlocked (or he has a working unlock/firehose):**
   - **Pick Meizu 16th by a landslide.** It is in a completely different league from MX6 and PRO 7: proven SDM845 HakiOS ports (`fajita`, `Bergamota`), existing `edk2-sdm845` (`m1882`), **Adreno 630** (`ir3` / `HakiosMetal`), **identical WCN3990** Wi-Fi/BT, **UFS 2.1**, **DWC3 USB**, **ARMv8.2-A** supporting **iOS 16.5 + iOS 27 `arm64e` + macOS 13.4** via `pacstrip` + `a64emu.c`, and **~75–85% code reuse** from `vayu`.
   - **Fastest theoretical path on `m1882` (if unlocked):**
     1. Read live Android DT (`/sys/firmware/devicetree`) & firmware blobs (especially exact touch IC, panel variant, `bdwlan`, `a630_sqe/gmu`, `mpss/adsp`).
     2. Test `edk2-sdm845` `--device m1882` RAM boot (`fastboot boot`) — never flash first.
     3. Assemble `meizu-16th` DTS from `vayu` + `fajita` (`soc_vtimer=19`, `ufs_shared_pa=`, 2-cluster OSM, `APCS IPC`, `Adreno 630`, `PMI8998`).
2. **If Vlad's Meizu 16th bootloader is LOCKED and cannot be unlocked safely without paid auth / risky test-point EDL:**
   - Then `m1882` is blocked at the bootloader gate (just do not blindly flash/patch `frp` via unverified loaders).
   - Between **MX6** and **PRO 7**: MX6 (`MT6797`) has slightly better unlockability (`kamakiri`/`mtkclient`) and an official GPL repo (`meizuosc/m685`), while PRO 7 (`MT6757CD` P25 / `MT6799` X30) has the rear screen gimmick — **but neither is a realistic target for modern iOS / Metal / HakiOS** compared to any unlocked SDM845+ Qualcomm phone (including `m1882` if unlocked).

---

## References (Verified Sources)

- Local:
  - `/home/vlad/brawl2/STATE.md` (`vayu` iOS 16.5 / iOS 27 / macOS 13.4 status)
  - `/home/vlad/brawl2/research-community.md` (lines 130–185: `fajita` PR #37, `dipper`, IPA 4.1 vs 4.11)
  - `/home/vlad/brawl2/forks-scan/forks.tsv` (`kiwiiiii-eth/hakios-xnu-kernel` `fajita` branch, `miguelgargs/hackios-xnu-kernel`)
  - `/home/vlad/brawl2/hakios-sm8150/soc.dtsi`, `device.conf`, `/home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/`
  - `/home/vlad/brawl2/ref-upstream/oosex-kernel/Documentation/darwin26-boot.md`, `glossary.md`, `chipsets.md`, `drivers.md`, `kconfig.md`
- Build VM (`build:/mnt/rb3/hakios-spill/upstream-oosexgang/hakios-xnu-kernel`, commit `e72c3ed`):
  - `arch/arm64/kernel/a64emu.c`, `arch/arm64/tools/pacstrip.c`
  - `drivers/board/board.h`, `drivers/board/cpufreq.c`, `drivers/board/cpufreq_hw.h`
  - `components/metal/docs/air.md:2207`
- GitHub / GitLab / Web:
  - `https://github.com/oosexgang/hakios-xnu-kernel` (and PR #37 `fajita`)
  - `https://github.com/oosexgang/xnu-kernel-mtk-helio` (MT6768 Helio G85 only)
  - `https://github.com/kiwiiiii-eth/hakios-fajita`
  - `https://github.com/MineJPGcraft/fajita-hakios`
  - `https://github.com/ry-diffusion/Bergamota`
  - `https://github.com/LakoMoor/ios-beryllium`
  - `https://github.com/manysuq/hakios-xnu-kernel-dipper`
  - `https://github.com/edk2-porting/edk2-sdm845` & `https://github.com/edk2-porting/edk2-msm` (`m1882` / `m1892`)
  - `https://github.com/MeizuCustoms` (`android_kernel_meizu_sdm845`)
  - `https://github.com/MoKee/android_device_meizu_m1882`
  - `https://github.com/rtx4d/android_device_meizu_m1882`
  - `https://github.com/aiden09/android_device_meizu_m1882`
  - `https://github.com/thune-xiaobai/android_device_meizu_16th`
  - `https://github.com/AirSupplyNoobMaster233/meizu-m1892-mainline-linux`
  - `https://gitlab.com/sdm845-mainline/linux` (`SOFEF00M` AMOLED panel driver)
  - `https://github.com/sukanka/MEIZU16S_unlock_tutorial` (archived 2022)
  - `https://github.com/bkerler/edl` & `https://github.com/bkerler/mtkclient`
  - `https://github.com/meizuosc/meizuosc.github.io` (issues #36, #42) & `https://github.com/meizuosc/m685`

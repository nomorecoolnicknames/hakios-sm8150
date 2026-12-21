# Meizu 16th (`M1882`, Qualcomm `SDM845`) — Unlock Decision & `vayu` (`SM8150`) Delta Blueprint

**Date:** 2026-12-21  
**Task:** MZ12 Part 2 (Read-only engineering blueprint; zero touches to physical M1882 hardware)  
**Sources:** `n8n:~/m1882/{CURRENT_BLOCKERS.md,docs/TARGET_M1882.md,docs/FINAL_PLAN.md,docs/ABL_UNLOCK_RE.md,docs/HITENTRY_MEASUREMENT.md,docs/SDM845_UNLOCK_ANALYSIS.md}` (read-only), `/home/vlad/brawl2/meizu-ios-research/M19_github_meizu16th_sdm845_hakios.md`, `/home/vlad/brawl2/hakios-sm8150/{soc.dtsi,board.dts,device.conf,uefi/README.md}`, `/home/vlad/brawl2/hackios-xnu-kernel-vayu/drivers/`.  
*(Zero real serial numbers, PSNs, chip serials, IMEIs, or auth tokens are reproduced here.)*

---

## Executive Verdict

- **If unlocked, Meizu 16th (`M1882`, `SDM845`) is in a completely different league from PRO 7 (`MT6757CD`/`MT6799`) and MX6 (`MT6797`):**
  - **ARMv8.2-A Kryo 385** (4×A75 + 4×A55, 6/8 GB LPDDR4X) — runs **iOS 16.5 + iOS 27 `arm64e` + macOS 13.4** using the **exact same `pacstrip` + `a64emu.c` stack** as `vayu` (`SM8150`). *(Correction: neither Kryo 385 nor Kryo 485 has hardware PAC; both are ARMv8.2-A.)*
  - **Adreno 630 (`0x06030001`, A6xx)** — direct Mesa/Freedreno `ir3` + `HakiosMetal`/`Chlorophyll` match, with working public HakiOS SDM845 ports (`kiwiiiii-eth/hakios-xnu-kernel` `fajita`, `oosexgang` PR #37, `ry-diffusion/Bergamota`).
  - **WCN3990 Wi-Fi/BT, UFSHCI (`0x01d84000`), DWC3 USB (`0x0a600000`), `edk2-sdm845 --device m1882`** already exist.
  - **Core SoC/userland/GPU/Wi-Fi/USB/UFS reuse vs `vayu` `f45`: ~85–90%.** Whole-device port reuse (including `APCS IPC`, `PMI8998`, `IPA 3.5.1`, `SOFEF00M` AMOLED, `CS35L41`, `IMX380`/`IMX350`, touch IC, optical FOD): **~75–85%**.
- **The ONLY hard gate blocking everything today is the locked bootloader.**

---

## 1. Bootloader Lock Status (`n8n:~/m1882/` Verified Facts)

### 1.1 Measured Hardware / Firmware State (NO Free Permanent Unlock)
- **State:** `ro.boot.flash.locked=1`, AVB `GREEN`, QFPROM secure boot **ENABLED** (`hw_id 0008b0e101380000`, `OEM_PK_HASH 315cbf03ebef8a25…`).
- **Retail ABL (`abl.elf` → `LinuxLoader.pe`, 364,544 B = `0x59000`):**
  - `FUN_0002c81c` (unlock handler) checks two gates (`docs/ABL_UNLOCK_RE.md`):
    1. **Gate 1 (`frp[size-1] & 1`, `DAT_00056e58`):** Standard Android OEM unlocking bit — already `1` on this unit (`sys.oem_unlock_allowed=1`).
    2. **Gate 2 (`FUN_00039f94()`):** The on-screen confirm menu is a **compiled-out stub** in both Dec-2018 launch and Nov-2021 Flyme 9 builds → always fails with `"Command not support: the display is not enabled"`.
  - Flipping `devinfo`/`frp`/`persist`/`misc` **does not unlock** (ABL writes `DeviceInfo+0x0D/0x0E` but never reads them; unlock authority is an **RSA-2048 token** re-verified on read).
- **XBL security stack:** `xbl.elf` code (`SecurityDxe`, `SecRSADxe`, `ASN1X509Dxe`, `HashDxe`) is **byte-identical** between Dec-2018 and Nov-2021 Flyme 9 builds — zero security patching, only a UFS firmware updater in ABL.
- **EDL 9008 / Free Meizu-Signed Firehose (Tested on Hardware):**
  - `osint/firehose/prog_firehose_ddr.elf` (`pk_hash 315cbf03ebef8a25…`, matching the unit's fused key) **IS accepted by Boot ROM** (`sahara - Loader successfully uploaded`).
  - It announces **NO VIP marker**, reports `Secure boot: on`, `Lock state: locked`, UFS/WDC storage, and 14 functions (`program`/`read`/`erase`).
  - **CRITICAL WALL:** On `<configure>`, the programmer immediately demands Meizu EDL authentication (`INFO: authentication begin` → `INFO: Authenticate failed!` + `NAK`, even after removing `MaxDigestTableSizeInBytes`).
  - **Consequence:** While locked, **EDL gives NO free read backup and NO free unbrick path.** Downgrading Android is a one-way door without a prior backup.

### 1.2 `CVE-2021-1931` (`j4nn/xperable` `target-m1882.c`) vs Paid Unlock (~$14.50)

#### Exact Technical Constraint of `CVE-2021-1931` on `M1882`
- **Bug is present in both 2018 and 2021 retail ABL builds** (`docs/ABL_FASTBOOT_BOUND_AUDIT.md`):
  - RX/TX fastboot buffers allocated as **`0x100000` (1 MiB)** at `0x26e04` / `0x26e1c` (2021; `0x26528` in 2018), pointer `DAT_00056db8`.
  - Per-reply arming calls `QueueTransfer(1, FUN_00027338(), rxbuf)`, where `FUN_00027338()` returns **`0x20000000` (512 MiB)** during command phase with **no clamp** to `0x100000`.
- **Measured hardware wall (`m1882_size = 0x1ff000`):**
  - Sony `p118` uses a ~4–15 MiB payload.
  - Meizu `M1882`'s ABL **dies when the payload reaches `RXBUF + 0x200000` (2 MiB)**.
  - Therefore `m1882_size` is hard-capped at **`0x1ff000`** (just under 2 MiB — covering `[0x100000, 0x1ff000)` past `RXBUF`).
- **Two-stage feasibility gate:**
  - The 8-byte unlock-reader patch (`0x203d0`: `mov w0,#1; ret` = `52800020 d65f03c0`, relocation-free page `0x20000`, fingerprint-guarded against `0x203d0` and `0x27338`) **only works if in-RAM `LinuxLoader` (`SizeOfImage = 0x59000`) begins inside `[RXBUF+0x100000, RXBUF+0x1ff000)`**.
  - If `LinuxLoader` sits at `>= RXBUF+0x200000`, contiguous DMA cannot reach it without first crashing ABL.
  - Current status (`docs/HITENTRY_MEASUREMENT.md` §21): RAM-only `retagret` entry probe is built and hash-verified (`slots 0x1ff000..0x1ffff8 -> body 0x100000`, `b`-slots, rewrites `RXBUF+0` to `getvar:product`, clean return). It still does **NOT** give a permanent unlock — only tethered in-RAM execution per boot.

#### Honest Comparison for Vlad

| Option | Cost | Permanent? | Unlocks EDL / Full Backup? | Data Wipe? | Risk & Reliability | Verdict for HakiOS |
|---|---|---|---|---|---|---|
| **Paid third-party token service** (RSA-2048 `_req.dat` → `_res.dat`) | **~$14.50** (one-time) | **YES** (re-verified locally once written; backup `private`!) | **YES** (unlocked unit skips 9008 auth → free full backup + unbrick!) | **YES** (factory wipe) | Trusting third-party service; some reports note 16th token availability varies / may take ~6 h | **BEST option by far for HakiOS** — removes brick risk, enables full tri-boot (`iOS 16.5` + `iOS 27` + `macOS 13.4`) and fast `fastboot boot` iteration |
| **`CVE-2021-1931` (`xperable -T m1882`)** | **$0** | **NO** (tethered per-boot RAM exploit) | Only *if* payload hits `LinuxLoader` AND you chain flash-write while running | No (unless flashing) | **Uncertain feasibility** (`0x1ff000` ceiling may be too short); high time cost; RAM-only while probing, risky if writing flash without EDL net | Good **free research probe** (`retagret`, RAM-only), **poor daily driver** for HakiOS kernel development |
| **Downgrade Flyme → root (`P2`)** | $0 | **NO** (root only, still locked bootloader) | No | Yes | **HIGH brick risk** (one-way door without EDL backup!) | **Do NOT run** before having backup/unlock |

> **Recommendation to Vlad:** Do one clean RAM-only `retagret` check if you want closure on `CVE-2021-1931` for free — otherwise pay the **~$14.50** one-time unlock (only after confirming current service availability for `M1882`). Once unlocked, immediately capture a full GPT + firmware dump (`xbl`, `abl`, `tz`, `private`, `devinfo`, `frp`, `persist`, `modem`, `dsp`, `boot`, `vendor`) over EDL/ADB before testing `edk2-sdm845`.

---

## 2. File-by-File Delta: `vayu` (`SM8150`) `f45` → `M1882` (`SDM845`)

> **Important correction:** `hackios-xnu-kernel-vayu/drivers/` carries an upstream SM7325/A6xx lineage (`hakios.adreno.c:56` shows `0x06030500`, `hakios.goodix.c` already has FocalTech `fts_*` routines). On our live `vayu` `f45` tree, `vayu_adreno.c` drives Adreno 640 (`SM8150`) and `vayu_nvt.c` drives Novatek NT36675. Every delta below notes the exact file in `hakios-sm8150/` and `hackios-xnu-kernel-vayu/drivers/` plus what to borrow from `kiwiiiii-eth/hakios-xnu-kernel` (`fajita` branch) and `oosexgang` PR #37.

### 2.1 Bootloader & Platform Bring-up

| Component | `vayu` (`SM8150`) File / Value | `M1882` (`SDM845`) Target / Delta | Reuse / Effort |
|---|---|---|---|
| **UEFI (`edk2`)** | `hakios-sm8150/uefi/` (`Mu-Silicium`, `vayuPkg`, `FD_BASE=0x9FC00000`, `FD_SIZE=0x300000`, `FB_BASE=0x9C000000`, `PAYLOAD_BASE=0xF0000000`) | **`edk2-porting/edk2-sdm845` (`bash build.sh --device m1882`)** (or `edk2-msm`). Verify live `m1882.dsc`/`.fdf` `FD_BASE`, `FD_SIZE`, GOP `FB_BASE`, and `PAYLOAD_BASE` before patching `BootShim.S` + `XnuLoader.[ch]`. RAM-boot first: `fastboot boot boot_m1882.img`. | **~85% reuse** (1–2 days; target already exists in `edk2-sdm845`) |
| **Board Config** | `hakios-sm8150/boot.conf`, `device.conf`, `board.dts` | New `hakios-sdm845/{boot.conf,device.conf,board.dts}` (`PLATFORM=m1882`, `UEFI_TARGET=m1882`, `1080×2160` display, `cpus=8`, `bootcpu=7`). | **~90% reuse** |
| **SoC DTSI** | `hakios-sm8150/soc.dtsi` (`sm8150`, `gic-dist=0x17A00000`, `gic-redist=0x17A60000`, `ipcc=0x00408000`, `tlmm=0x03100000`) | New `soc.dtsi` (`sdm845`): confirm exact `gic-dist`/`gic-redist`, **TLMM tile layout** (SDM845 has North/South/East tiles, different base), `cmd_db`/`smem` reserved addresses from live `M1882` DT. | **~75% reuse** (verify from live `/sys/firmware/devicetree`) |
| **Timer / `vtimer`** | `hakios-sm8150/board.dts:69` (`vtimer_intid=19`), `pexpert/arm64/VAYU.h` | **`soc_vtimer=19`** (PPI 19, NOT 27 — confirmed by `fajita` PR #37!). | **~100% reuse** |
| **CPU / `cpufreq` / `arm64e`** | `drivers/power/hakios.cpufreq.c` (`block="osm"`, **3 clusters: 4+3+1** at `0x18323000/5800/7800`) + `pacstrip` + `a64emu.c` | Same OSM firmware (`HAKIOS_CPUFREQ_OSM = 1`), **delta = 2 clusters (4×A55 + 4×A75)** instead of 3! Verify SDM845 OSM domain bases from live DT. Same `pacstrip` + `a64emu.c` for `iOS 27` `arm64e` + `macOS 13.4`! | **~95% reuse** |
| **IPC / Mailbox** | `soc.dtsi:69` (`IPCC = 0x00408000`) + `vayu_pas.c` / `aoss=0x0C300000` | **REAL SoC DELTA:** SDM845 uses **`APCS IPC`** (`qcom,sdm845-apcs-hmss-global`), **NOT** SM8150's `IPCC` block! Update mailbox doorbell regs, SMMU stream IDs, and `tcsr_mutex`. Borrow directly from `fajita` branch. | **~65–75% reuse** |

### 2.2 Storage, USB, GPU, Wireless

| Component | `vayu` (`SM8150`) File / Value | `M1882` (`SDM845`) Target / Delta | Reuse / Effort |
|---|---|---|---|
| **Storage (`UFSHCI`)** | `drivers/storage/hakios.ufshc.c:76` (`UFSHC_PHYS = 0x01d84000`), `hakios.ufs.c`, `vayu_ufs_ramcow.h` | **Same controller base `0x01d84000`!** UFS 2.1 (64/128 GB, no microSD). **Gotcha (per `fajita` PR #37):** pass explicit **`ufs_shared_pa=`** for UFS start and enable `var_store=1` periodic save. Update GPT partition GUID/LBAs (`darwin` partition) in `board.dts`. | **~95% reuse** |
| **USB (`DWC3`)** | `DWC3` (`0x0a600000` peripheral mode, `vayu_usbnet_mux.c`, `05ac:12a8` + `sweetd`) | **Same controller base `0x0a600000` (USB 2.0 Type-C)!** Check SDM845 QUSB2/SNPS PHY init offsets & clocks (usually preserved by UEFI handoff on day 1). | **~95% reuse** |
| **GPU (`Adreno 630`)** | `drivers/gpu/hakios.adreno.c` (ref `0x06030500` in upstream; `vayu` uses Adreno 640 `0x06040001`, `gmem=1 MiB`, `pdc=0x0b290000`, `qfprom=0x00780000`) | **Adreno 630 (`qcom,chipid = 0x06030001`)**! Same **A6xx** family + Mesa/Freedreno `ir3` + `HakiosMetal` (`air.md` already models `a630`). Swap `GPU_CHIP_ID` / `GMU_CHIP`, load `M1882`'s `a630_sqe.fw` + `a630_gmu.bin` + `a630_zap.mbn`, update speed bin/OPP table & GPUCC/PDC/SMMU regs. Reference `fajita` + `ry-diffusion/Bergamota` (`Chlorophyll`). | **~90% reuse** (1–2 weeks for full GPU/Metal bring-up) |
| **Wi-Fi (`WCN3990`)** | `drivers/wifi/hakios.{wifi,wlfw,lx,sta,apple80211}.c` (`wifi-stream = <0x640 0x1>`, `vayu_wifi.c`) | **Exact same Wi-Fi chip: `WCN3990`!** Swap board-specific `bdwlan` BDF calibration file from `M1882` `/vendor/firmware`, verify SMMU stream ID and MPSS PIL base/size. | **~95% reuse** |
| **Bluetooth (`WCN3990`)** | `drivers/bluetooth/hakios.bt.c` (`vayu_bt.c`, QUPv3 wrapper 2 SE3 `0xc8c000`, GPIO 43–46, `WCN3998` UART HCI) | **`WCN3990` BT 5.0 UART HCI.** Same protocol/driver; update QUP SE UART base, GPIOs, and RPMh LDO rail names/voltages from `M1882` DT (`cherokee` BT firmware). | **~90% reuse** |
| **Cellular / Modem** | `drivers/modem/hakios.{cell,mpss,qmi,nas,ipa}.c` (**IPA 4.1**) | QMI/GLINK/QRTR/MPSS reuse is high (`fajita` already has SDM845 LTE working!), **BUT `IPA 3.5.1 != IPA 4.1`** register/endpoint/command layout! Port `hakios.ipa.c` table from `fajita` / mainline `ipa-3.5.1`. | **~75–80% logic reuse** |

### 2.3 PMIC, Display, Touch, Audio, Camera, Misc

| Component | `vayu` (`SM8150`) File / Value | `M1882` (`SDM845`) Target / Delta | Reuse / Effort |
|---|---|---|---|
| **PMIC / Charging / Buttons / Haptics** | `drivers/power/hakios.{pmic,battery,battguard}.c`, `drivers/input/hakios.buttons.c`, `drivers/haptic/hakios.haptic.c` (`PM8150/B/L`) | **`PM845 + PMI8998 + PM8005`**, 3010 mAh battery. Borrow `PMI8998` charging/flash/buttons from `fajita`. Linear motor (*mEngine*) is **`AW8697`** (separate I2C driver, optional). | **~60% reuse** (borrow `fajita` PMI8998) |
| **Display Panel** | `vayu_mdp.c`, `vayu_vsync.c`, `vayu_wled.c` (`1080×2400` IPS LCD `NT36672C`, WLED backlight) | **6.0" Samsung Super AMOLED `1080×2160` (`SOFEF00M`, notchless)**. Day 1: UEFI GOP linear framebuffer + software dimming works immediately! Native panel/brightness needs MIPI DCS commands (`sdm845-mainline/linux` has `SOFEF00M`). | **Day 1: 100%** (GOP FB); **Native: ~50%** |
| **Touch Controller** | `vayu_nvt.c` (`NT36675` on QUP SPI) / `drivers/input/hakios.goodix.c` *(already contains FocalTech `fts_write`/`fts_read_bootid`!)* | **`fts` (FocalTech)** / integrated AMOLED touch IC — **verify exact IC ID & bus (I2C vs SPI) from live `M1882` DT** (`MoKee`/`rtx4d` trees). Reuse `hakios.goodix.c`'s existing `fts_*` routines + update QUP SE base/IRQ/reset GPIOs! | **~60–80% reuse** (if FocalTech `fts`) |
| **Audio** | `drivers/audio/hakios.{adsp,audio,mic,sound,speaker,guard}.c` (`WCD934x` SLIMbus + TI `TAS2562`/`TAS2564`) | **`WCD9341` (`WCD934x` Aqstic)** + **Cirrus Logic `CS35L41`** stereo smart amps + 3.5mm jack. ADSP/APR/SLIMbus reused; **new smart-amp init needed for `CS35L41`** (earpiece/headphone fallback first). | **~70% reuse** |
| **Camera** | `drivers/camera/hakios.{camera,torch}.c` (`IMX582` + `OV8856` + `S5K3T2`) | **Sony `IMX380` (12 MP, OIS) + `IMX350` (20 MP)**; Front 20 MP (`S5K3T1`/`IMX376`). Framework reused, **new sensor register tables/tuning/OIS** required. | **~60–70% framework reuse** |
| **Fingerprint / NFC** | Goodix capacitive / NXP `PN553` | Optical in-display FOD (Synaptics, AMOLED HBM + TEE) — **0% reuse, defer**. **NFC: absent** on domestic CN `M1882`. | N/A / defer |

---

## 3. Day-1 Tri-Boot Potential (`iOS 16.5` + `iOS 27` + `macOS 13.4`)

| OS Target | `M1882` (`SDM845`) Feasibility | Key Prerequisite | Notes |
|---|---|---|---|
| **iOS 16.5 (`arm64`)** | **HIGH (proven on `fajita` / `beryllium`)** | Unlocked BL + `edk2-sdm845` + `soc_vtimer=19` + `ufs_shared_pa=` | Works cleanly even with Day-1 GOP FB + `GL=1` OSMesa before native Adreno 630 bring-up! |
| **iOS 27 (`arm64e`)** | **HIGH (same `pacstrip` + `a64emu.c` as `vayu`)** | Unlocked BL + UFS `darwin` partition (`ufsroot=`) + `pacstrip` | **6 GB RAM** is tight for `iOS 27` (prefer 8 GB variant if applicable); verify `M1882` RAM size first. Same `vayu_surface_sg=1` & `vayu_sched_scan_fix=1` flags apply. |
| **macOS 13.4 (`arm64`)** | **MEDIUM-HIGH (same path as `vayu` `f45`)** | Same as iOS 16.5/27 + Metal software/Adreno 630 front-end + USB HID/touch | `1080×2160` notchless AMOLED looks great for Aqua; full HW acceleration awaits Adreno 630 `HakiosMetal` tuning. |

**Clean Bring-up Sequence (ONLY after bootloader is unlocked + full backup saved):**
1. Save full GPT + firmware dump (`xbl`, `abl`, `tz`, `private`, `devinfo`, `frp`, `persist`, `modem`, `dsp`, `boot`, `vendor`, `/sys/firmware/devicetree`).
2. Confirm RAM size (6 GB vs 8 GB), exact touch IC (`fts` model + bus), panel revision (`SOFEF00M`), and `bdwlan` filename.
3. Build `edk2-sdm845 --device m1882` and **RAM-boot only** (`fastboot boot boot_m1882.img`).
4. Boot **iOS 16.5** first via `soc_vtimer=19 ufs_shared_pa=...` + GOP FB (`1080×2160`) + `DWC3` USB `sweetd` + `GL=1` OSMesa.
5. Bring up `APCS IPC` + `WCN3990` Wi-Fi/BT + `fts` touch + `Adreno 630` (`0x06030001`).
6. Clone `vayu` tri-boot UFS layout (`iOS 16.5` + `iOS 27` + `macOS 13.4`) with `pacstrip` + `a64emu.c`.

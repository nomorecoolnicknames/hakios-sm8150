# M01 — Vlad's Meizu Fleet Hardware, Attached-USB & Bootloader Audit

**Date:** 2026-12-21  
**Mode:** Strictly read-only (no edits to `phone-host`, `lab-host`, `build`, or phones; no reboots/flashes; `<serial>` `vayu` untouched).  
**Secrets hygiene:** No IMEI/MEID/PSN/ICCID/IMSI/Wi-Fi credentials recorded.

---

## 1. Critical Audit Discoveries (USB on `phone-host`)

| USB Path | `vid:pid` | USB `mfg` / `prod` | Serial | ADB / Fastboot State | True Hardware Identity |
|---|---|---|---|---|---|
| `1-3` | `18d1:d001` | `Xiaomi` / `M2102J20SG` | `<serial>` | `recovery` (`omni_vayu`) | POCO X3 Pro (`vayu`, SM8150) — **UNTOUCHED per rules** |
| `1-7` | `2a45:0c01` | `Meizu` / `16th` | `<serial>` | `device` (`meizu_16th_CN`) | **Real Meizu 16th (`M1882`, SDM845 v2.1 MTP)** — Flyme 9.21.11.18 beta (A10), kernel `4.9.65-perf+`, **BL LOCKED** |
| `1-8` | `18d1:4ee7` | `Ctyon` / `CT07` | `0123456789ABCDEF` | `device` (`lineage_ct07`) | **NOT a Meizu PRO 7!** Actually **Ctyon CT07** (`MT6737`, 2 cores online, 438 MB RAM, 4 GB eMMC, 240×320, 32-bit `armeabi-v7a`) |
| `1-9.4` | `18d1:0c01` | `MEIZU` / `PRO 7` | `<serial>` | **Absent from `adb` & `fastboot`** | **Real Meizu PRO 7 Standard (`M1792L` / `pro7s`, MT6757CD)** on USB hub `1-9` — currently unconfigured (`bConfigurationValue` and `bNumInterfaces` empty, `bNumConfigurations=1`, `authorized=1`, `speed=480`) |

**Why this matters:**
- Earlier assumptions mapping `0123456789ABCDEF` → `PRO 7` were wrong: `0123456789ABCDEF` is a **Ctyon CT07** mini-phone running LineageOS 20.0 (`3.18.140+` built 2026-12-21), `ro.board.platform=mt6737t`, `Hardware: MT6737`, `MemTotal: 438096 kB`, eMMC `NJS00M` (`7634944` sectors ≈ 3.64 GiB), `240x320` LCD, no sensors.
- Vlad's **actual Meizu PRO 7 (`<serial>`)** is plugged in via hub `1-9.4` (`18d1:0c01`, `MEIZU PRO 7`), but has no active USB configuration/interfaces exposed right now (so neither `adb` nor `fastboot` sees it).
- No `/dev/ttyUSB*` or `/dev/ttyACM*` (no BROM/Preloader/serial) ports are active on `phone-host`.

---

## 2. Live Read-Only Telemetry (Attached Meizu / Misidentified Units)

### 2.1 Meizu 16th (`<serial>` — `M1882`, `meizu_16th_CN`)
- **Identity:** `ro.product.model=16th`, `ro.product.device=16th`, `ro.product.name=meizu_16th_CN`, `ro.meizu.build.branch=M1882_QOF8_vendor`, `ro.board.platform=sdm845`, `ro.hardware=qcom`.
- **SoC verification:** DT model `Qualcomm Technologies, Inc. SDM845 v2.1 MTP`, compatible `qcom,sdm845-mtp` / `qcom,sdm845`, `soc_id=321`, `revision=2.1`, `machine=SDM845`, `hw_platform=MTP`. CPU: 4× `0x51/0x803` (Kryo 385 Silver) + 4× `0x51/0x802` (Kryo 385 Gold).
  - *Prop anomaly noted:* `ro.meizu.hardware.soc=SM8250` on Flyme 9.21.11.18 beta — this is misleading Flyme metadata, NOT SM8250 silicon.
- **OS / Kernel:** Android 10 (SDK 29), `Flyme 9.21.11.18 beta`, `Linux 4.9.65-perf+ aarch64` (built 2021-11-13), `ro.vendor.build.fingerprint` Android 8.1.0 (`OPM1.171019.026`).
- **RAM / Storage:** `MemTotal: 5797688 kB` (~6 GB LPDDR4X); UFS 2.1 controller `1d84000.ufshc`, WDC `SDINDDH4-64G` (`rev 1308`, `123043840` sectors ≈ 58.67 GiB usable, LUNs `sda`–`sdf`).
- **Display / Touch / Biometrics / Audio / Peripherals:**
  - `1080×2160` @ 60 Hz (`402 dpi`, `wm density 480`), Samsung Super AMOLED (`card0-DSI-1`).
  - Input devices: `fts` (touch IC — STMicroelectronics FTS / FocalTech driver name), `ndt` (pressure/force/mEngine? NDTech), `STM VL53L0 proximity sensor`, `qpnp_pon`, `gpio-keys`, `sdm845-tavil-snd-card`.
  - Audio kernel modules: `snd_soc_sdm845`, `snd_soc_wcd934x` (Tavil), `snd_soc_cs35l41` / `cs35l41_spi` (Cirrus Logic smart amp).
  - Fingerprint: optical in-display, `vendor.meizu.fp_vendor=synaptics` (height `190`), `fps_hal` running.
  - Camera: 5 camera IDs reported (1 front, 4 back logical/physical entries); baseband `MPSS.AT.4.0.c2-00888-SDM845_GEN_PACK-1.238945.1`.
  - USB controller: `a600000.dwc3`, serial console `ttyMSM0`.
- **Bootloader & EDL Safety (VERIFIED from live props + `lab-host` `~/m1882/CURRENT_BLOCKERS.md`):**
  - `ro.boot.verifiedbootstate=green`, `ro.boot.vbmeta.device_state=locked`, `ro.boot.veritymode=enforcing`, `ro.meizu.bl_unlock=0` → **LOCKED**.
  - **EDL (`9008`) IS NOT FREE on locked M1882:** Tested on hardware in Sept 2026 (`~/m1882/CURRENT_BLOCKERS.md`). Meizu-signed `prog_firehose_ddr.elf` (`pk_hash 315cbf03ebef8a25…`) uploads cleanly via Sahara, reports `Secure boot: on`, `Lock state: locked`, UFS/WDC, but `<configure>` fails with `INFO: authentication begin` → `INFO: Authenticate failed!` (`NAK`) without a server-signed 256-byte Meizu EDL auth `sig`.
  - **Implication:** **No free EDL backup and no free unbrick path while locked.** `xbl.elf` code is byte-identical between Dec 2018 launch and Nov 2021 Flyme 9; `~/m1882/docs/TARGET_M1882.md` tracks an experimental `xperable` (`CVE-2021-1931`) port (not yet run on hardware, capped at `0x1ff000` RX payload vs `0x200000` hang). Paid official unlock service was noted (~$14.50) in July 2026 notes.

### 2.2 Ctyon CT07 (`0123456789ABCDEF` — misidentified as `PRO 7`)
- `ro.product.manufacturer=Ctyon`, `ro.product.model=CT07`, `ro.product.device=ct07`, `ro.board.platform=mt6737t`, `ro.hardware=mt6735`, `Hardware: MT6737`.
- DT: `MT6737`, compatible `mediatek,MT6735`.
- CPU: Cortex-A53 rev 3 (`0x41/0xd03`), `present=0-3`, `online=0-1` (2 cores online), `armeabi-v7a` 32-bit userspace on `3.18.140+ armv8l`.
- RAM/Storage: `MemTotal: 438096 kB` (~512 MB tier), eMMC `NJS00M` (`0x15`, `7634944` sectors ≈ 3.64 GiB), `boot_devices=11230000.msdc0`.
- Display: `240×320`, `120 dpi`; no sensors (`devInitCheck: -19`).
- Connectivity: `persist.mtk.wcn.combo.chipid=0x0321` (MT6735 CONSYS), `wlan0`, `ccmni0..7`.
- Boot state: `ro.boot.selinux=permissive`, `ro.boot.bootreason=wdt_by_pass_pwk`, LineageOS `20.0-20261220-UNOFFICIAL-ct07` (Android 13).
- **Verdict:** **Out of scope** (not Meizu; only 512 MB RAM / 32-bit / 240×320).

---

## 3. Detailed Specs of Primary Port Candidates (Local Dumps + Web Specs)

### 3.1 Meizu PRO 7 Standard (`pro7s` / `M1792L`, `M792H/Q/M/C`) — **OWNED & ALREADY UNLOCKED**
*(Primary sources: `lab-host:/srv/forge/android/pro7s-stock-dump-20261130/`, `los20/device/meizu/pro7s/{README.md,BoardConfig.mk}`, `meizu-fleet/tools/a15-pro7s-dts/README.md`, plus web specs.)*
- **SoC / CPU:** MediaTek Helio P25 (**MT6757CD** / `mt6757`, 16 nm), 8× ARM Cortex-A53 (4× 2.5/2.6 GHz + 4× 1.6 GHz), ARMv8.0-A (no `FEAT_LSE`).
- **GPU:** ARM Mali-T880 MP2 (up to ~1000 MHz; stock kernel driver `r12p1`).
- **RAM / Storage:** 4 GB LPDDR4X (`3857980 kB` meminfo); 64 GB **eMMC 5.1** (`61071360 × 512 B` GPT; live dump says ~32 GB? Wait — `61071360 × 512 = 31.27 GB` — **Vlad's unit may be 32 GB or GPT dump notes need checking**, web lists 64 GB retail; `ro.mtk_emmc_support=1`, no microSD).
- **Displays:** Primary **5.2" Super AMOLED** `1080×1920` (FHD, 60 Hz, LK `mblock-4` VRAM `0xbe3a0000`, `0x1be0000` B); Rear subdisplay **1.9" AMOLED** `240×536`.
- **Touch ICs (FACT from live dump):** STMicroelectronics **FTS** main touch on I2C `4-0049` (`input4 main_touch`); **FocalTech** rear subdisplay touch on I2C `4-0038` (`input5 sub_touch`).
- **Wi-Fi / BT / Connectivity:** Integrated MT6757 CONSYS (`CONFIG_MTK_COMBO_CHIP_CONSYS_6757=y`, `WIFI/BT/GPS=y`), 802.11 a/b/g/n dual-band, BT 4.2, **SSUSB/MTU3 + T-PHY V1** (`0x11270000`/`0x11280000`/`0x11290000`, GICv3 SPI 72 — NOT legacy MUSB), USB-C 3.1.
- **Modem:** Integrated MediaTek WorldMode LTE Cat. 6/7 (`md1img`/`md1dsp`/`md1arm7`/`md3img` present in dump).
- **Audio:** **Cirrus Logic CS43130** Hi-Fi DAC (`2-0030`, probed live), **NXP TFA98xx** (`TFA9891/TFA9911`, `2-0034`) smart amp, `ro.hardware.hifi.support=true`.
- **PMIC / Battery / Haptics:** **MT6355** primary PMIC on PWRAP (`0x1000d000`, SPI 163 — *NOT* MT6351!), MT6370/RT5081 sub-PMIC, BQ27532 fuel gauge, DRV2604 haptics.
- **Cameras:** Dual rear **12 MP Sony IMX386** (RGB + Mono; `MAIN2` on I2C0 `0x10`), front **16 MP Samsung S5K3P8SP** (`0x2d` / 8-bit `0x5a`).
- **Fingerprint:** Front-mounted mBack/mTouch **Goodix** (`SPI0`, `fingerprint.default.so`, `goodixfingerprintd`).
- **Bootloader & Recovery Safety (FACT from dump):** **`unlocked: yes`**, **`secure: no`**, **`ro.boot.verifiedbootstate=orange`**. Full partition backups already exist in `/srv/forge/android/pro7s-stock-dump-20261130/partitions/` (`boot.img`, `recovery.img`, `lk.img`, `lk2.img`, `preloader_boot0.img`, `seccfg.img`, `tee1/2.img`, `md1*.img`, `SHA256SUMS`). Plus **MediaTek BROM** hardware recovery.
- **Kernels in fleet:** Stock Flyme 6.1.3.2G (**Linux 4.4**), `ReMeizu/android_kernel_meizu_pro7s` (`pro7s_defconfig`, 16/16 I2C bound, Binder v8, bpffs), plus **Linux 6.18 mainline DTS skeleton** (`tools/a15-pro7s-dts/`, host-compiles with 0 warnings, not yet booted).

### 3.2 Meizu PRO 7 High / PRO 7 Plus (`M792` High / `M793H/Q`, `m1793`) — *REFERENCE ONLY (NOT found in Vlad's `lab-host` fleet)*
- **SoC / CPU:** MediaTek Helio X30 (**MT6799**, 10 nm TSMC), deca-core tri-cluster: 2× Cortex-A73 @ 2.6 GHz + 4× Cortex-A53 @ 2.2 GHz + 4× Cortex-A35 @ 1.9 GHz.
- **GPU:** **PowerVR 7XTP-MT4** (quad-core @ 800 MHz — *not Mali!* Major mainline Linux/iOS GPU disadvantage).
- **RAM / Storage:** 6 GB LPDDR4X (Plus) or 4–6 GB (High); 64/128 GB **UFS 2.1**.
- **Displays:** Plus: 5.7" QHD (`1440×2560`) Super AMOLED + 1.9" rear AMOLED (`240×536`); High: 5.2" FHD (`1080×1920`).
- **Touch / Connectivity / Modem / Cameras / FP:** Dual 12 MP IMX386 (RGB + Mono), 16 MP front, Wi-Fi 802.11 a/b/g/n/ac dual-band, BT 4.2, integrated WorldMode LTE Cat. 10 modem, MTK combo connectivity IC, Goodix-family front mTouch FP.
- **Bootloader / BROM:** Factory locked; MediaTek MT6799 BROM mode exists (SP Flash Tool / VCOM, less community exploitation than MT6757/MT6797).
- **Fleet status:** **NOT in Vlad's fleet repos** (explicitly warned against confusing with `pro7s`!).

### 3.3 Meizu MX6 (`m95` / `M685`) — **OWNED, FLEET'S MOST MATURE UNIT**
*(Primary sources: `lab-host:/srv/forge/android/meizu-fleet/A13_FLEET_READINESS_20260916.md`, `remeizu-thorium-worktrees/mx6-a13-ota-boot-write-oct09/{BoardConfig.mk,device.mk}`, plus web specs.)*
- **SoC / CPU:** MediaTek Helio X20 (**MT6797**, 20 nm TSMC), deca-core tri-cluster: 2× Cortex-A72 @ 2.3 GHz + 4× Cortex-A53 @ 1.9–2.0 GHz + 4× Cortex-A53 @ 1.4 GHz (ARMv8.0-A).
- **GPU:** ARM Mali-T880 MP4 @ 780 MHz.
- **RAM / Storage:** 4 GB LPDDR3 (dual-channel); 32 GB **eMMC 5.1** (`system` resized to 4 GiB via `sgdisk`, `/vendor` on `custom` p3 512 MiB).
- **Display / Touch:** 5.5" FHD (`1080×1920`) Sharp IPS LCD TDDI (In-Cell); mainline DTS notes **FT8716** panel pending.
- **Wi-Fi / BT:** **MT6631** combo IC (confirmed in `device.mk` — `mt6631` firmware blobs; gen3 driver rejects `SIOCSIFHWADDR`), 802.11 a/b/g/n/ac dual-band, BT 4.1 BLE, USB-C 2.0.
- **Modem:** Integrated MediaTek WorldMode LTE Cat. 6 modem.
- **Cameras / FP:** 12 MP Sony IMX386 rear, 5 MP front; front mTouch 2.1 capacitive FP (Goodix family).
- **PMIC:** MT6351 (confirmed in 6.18 DTS).
- **Bootloader / BROM:** **Unlocked** (runs custom TWRP `20260725f-flyme8k`, LineageOS 16/18.1/20 with custom `/vendor` VNDK 30 & eBPF-backported 3.18.22 kernel — **11/12 KPI on A9, 10.5/12 on A13**); **MT6797 BROM + `mtkclient`** recovery works (`seccfg` unlock supported).
- **Mainline 6.18:** Compilable DTB (9,633 B: pwrap + MT6351 + eMMC + SSUSB `mtu3`/`xhci`/`tphy`); display WIP branch `codex/mt6797-display-20261030`.
- **Serial (from fleet docs):** `<serial>` (not currently plugged into `phone-host`).

### 3.4 Meizu 16th (`m1882` / `M882Q`) — **OWNED, ATTACHED TO `phone-host`, BL LOCKED**
- **SoC / CPU:** Qualcomm Snapdragon 845 (**SDM845 v2.1**, 10 nm), 4× Kryo 385 Gold @ 2.8 GHz + 4× Kryo 385 Silver @ 1.7 GHz (`0x51/0x802` + `0x803`).
- **GPU:** Qualcomm Adreno 630 @ 710 MHz.
- **RAM / Storage:** 6 GB LPDDR4X (`5797688 kB` live); 64 GB **UFS 2.1** (WDC `SDINDDH4-64G`).
- **Display / Touch:** 6.0" Samsung Super AMOLED (`1080×2160`, 60 Hz); touch IC **`fts`** (live `/proc/bus/input/devices`).
- **Wi-Fi / BT / Modem:** Qualcomm **WCN3990** (802.11ac 2×2 MIMO, BT 5.0), integrated **Snapdragon X20 LTE** Cat. 16 modem (`MPSS.AT.4.0.c2-00888-SDM845`).
- **Audio / Cameras / FP:** WCD934x (Tavil) + **CS35L41** SPI smart amp; dual rear 12 MP IMX380 (OIS) + 20 MP IMX350, front 20 MP; **Synaptics** optical in-display FP (`vendor.meizu.fp_vendor=synaptics`, Clear ID FS9500-series).
- **Bootloader / EDL Safety:** **LOCKED** (`green`, `vbmeta.device_state=locked`, `ro.meizu.bl_unlock=0`). **EDL `9008` requires Meizu server-signed auth `sig`** (no free EDL backup/unbrick while locked). Cannot be used as an experimental XNU/iOS boot target until unlocked!

---

## 4. Master Hardware Table — ALL Vlad's Meizu Fleet Devices & Candidates

*(Compiled from live `phone-host` USB/ADB + `lab-host:/srv/forge/android/meizu-fleet/`, `~/remeizu-thorium/`, `~/m1882/`, `~/m5c-flash-kit/`.)*

| Device / Codename | Model IDs | SoC / Platform | CPU / Arch | GPU | RAM / Storage | Display (Main / Sub) | Kernel Lines | 6.18 DTS | BL / Recovery | Bench / Fleet Tier |
|---|---|---|---|---|---|---|---|---|---|---|
| **Meizu PRO 7 Std (`pro7s`)** | `M1792L` (`M792*`) | **MT6757CD** (Helio P25) | 8× A53 (arm64 v8.0) | Mali-T880 MP2 | 4 GB / eMMC (32/64 GB*) | 5.2" 1080×1920 AMOLED + 1.9" 240×536 | 4.4 (stock/LOS20) | **Yes** (skeleton, 0 warn) | **UNLOCKED**, TWRP + dump + BROM | **Attached `phone-host` `1-9.4`** (`<serial>`, USB uncfg) |
| **Meizu PRO 7 High/Plus** *(ref only)* | `M792` High / `M793H/Q` | **MT6799** (Helio X30) | 2×A73+4×A53+4×A35 | PowerVR 7XTP-MT4 | 4–6 GB / UFS 2.1 | 5.2" FHD / 5.7" QHD + 1.9" | — | No | Locked / BROM | **NOT owned** (reference only) |
| **Meizu 16th (`16th`)** | `M1882` / `M882Q` | **SDM845 v2.1** (`sdm845`) | 4×K385G+4×K385S | Adreno 630 | 6 GB / 64 GB UFS 2.1 | 6.0" 1080×2160 AMOLED | 4.9.65 (stock) | — | **LOCKED**, EDL auth-gated | **Attached `phone-host` `1-7`** (`<serial>`) |
| **Meizu MX6 (`m95`)** | `M685` | **MT6797** (Helio X20) | 2×A72+4×A53+4×A53 | Mali-T880 MP4 | 4 GB / 32 GB eMMC 5.1 | 5.5" 1080×1920 IPS | 3.18.22+BPF | **Yes** (9.6 KB) | **Unlocked**, TWRP + BROM | **T1** (most mature: A9 11/12, A13 10.5/12) |
| **Meizu M5c (`m5c`)** | `M710H` | **MT6737M** (`mt6737m`) | 4× A53 (arm64) | Mali-T720 MP2 | 2 GB / 16 GB eMMC | 5.0" 720×1280 IPS | **4.9.188** (native BPF) | **Yes** (12.9 KB) | **Unlocked**, OrangeFox + BROM | **T1** (A13 8/12, OHOS active) |
| **Meizu M3 Note CN (`m681`)** | `M681` | **MT6755** (Helio P10) | 8× A53 (arm64) | Mali-T860 MP2 | 2–3 GB / eMMC | 5.5" 1080×1920 IPS | 3.18 / 4.4.15 | **Yes** (18.8 KB, full) | Unlocked, TWRP + BROM | **T1** (A9 6.5/12, A13 3/12) |
| **Meizu M3 Note Intl (`l681`)** | `L681` | **MT6755** (Helio P10) | 8× A53 (arm64) | Mali-T860 MP2 | 2–3 GB / eMMC | 5.5" 1080×1920 IPS | 3.10 / 3.18 / 4.4 | **Yes** (18.8 KB, full) | Unlocked, OrangeFox + BROM | **T1** (A9 7.5/12) |
| **Meizu U10 (`u10`)** | `U680H` | **MT6750** (`mt6750`) | 8× A53 (arm64) | Mali-T860 MP2 | 2–3 GB / eMMC | 5.0" 720×1280 IPS | 3.18 | **Yes** (5.1 KB) | BROM | **T1** (A9 2/12) |
| **Meizu U20 (`u20`)** | `U685H` | **MT6755** (Helio P10) | 8× A53 (arm64) | Mali-T860 MP2 | 2–3 GB / eMMC | 5.5" 1080×1920 IPS | 3.18 | No | BROM | **T2** (tree only) |
| **Meizu M6 (`meizu_m6`)** | `M711` | **MT6750V/DN** (`mt6750`) | 8× A53 (arm64) | Mali-T860 MP2 | 2–3 GB / eMMC | 5.2" 720×1280 IPS | 3.18.140 | **Yes** (5.5 KB) | BROM | **T2** (no live capture here) |
| **Meizu M6T (`M6T`)** | `M811H` | **MT6750** (`mt6750`) | 8× A53 (arm64) | Mali-T860 MP2 | 3–4 GB / eMMC | 5.7" 720×1440 IPS | 3.18.140 | **Yes** (5.5 KB) | BROM | **T2** (no hardware on bench) |
| **Meizu M5s (`m5s`)** | `M612` | **MT6753** (`mt6753`) | 8× A53 (arm64) | Mali-T720 MP3 | 3 GB / eMMC (`system` 1.79 GB) | 5.2" 720×1280 IPS | 3.18 / 4.9 built | **Yes** (13.2 KB) | BROM | **T2** (unbooted 4.9) |
| **Meizu M2 Note (`m2note`)** | `M571` | **MT6753** (`mt6753`) | 8× A53 (arm64) | Mali-T720 MP3 | 2 GB / eMMC (`system` 1.61 GB) | 5.5" 1080×1920 IPS | 3.18.19 | **Yes** (13.1 KB) | BROM | **T2** (offline since July) |
| **Meizu M3s (`m3s`)** | `M612` (alias) | **MT6750** (`mt6750`) | 8× A53 (arm64) | Mali-T860 MP2 | 2–3 GB / eMMC | 5.0" 720×1280 IPS | 3.18 | **Yes** (5.3 KB) | BROM | **T2** (tree only) |
| **Meizu M5 (`m5`)** | `M611` | **MT6750** (`mt6750`) | 8× A53 (arm64) | Mali-T860 MP2 | 2–3 GB / eMMC | 5.2" 720×1280 IPS | 3.18 | No | BROM | Thin stub |
| **Meizu M5 Note (`m5note`)** | `M621C/H` | **MT6755** (Helio P10) | 8× A53 (arm64) | Mali-T860 MP2 | 3–4 GB / eMMC | 5.5" 1080×1920 IPS | 3.18 | No | BROM | Thin stub |
| **Meizu M1 Note (`m1note`)** | `M463C/U` | **MT6752** (`mt6752`) | 8× A53 (arm64) | Mali-T760 MP2 | 2 GB / eMMC | 5.5" 1080×1920 Sharp | — | No | BROM | README stub (separate SoC) |
| **Meizu M6 Note (`m1721`)** | `M1721` | **MSM8953** (SD 625) | 8× A53 (arm64) | Adreno 506 | 3–4 GB / eMMC | 5.5" 1080×1920 IPS | — | No | EDL (Qcom) | Separate Sailfish (`m1721-sfos`) |

*\*PRO 7 Standard note:* `los20/device/meizu/pro7s/README.md` records GPT size `61071360 × 512 B` (~31.27 GB, 32 GB variant) — re-verify live once USB `1-9.4` re-enumerates.

---

## 5. XNU / HakiOS Candidate Ranking (Hardware & Safety Lens)

1. **#1 Safe Immediate Target — Meizu PRO 7 Standard (`pro7s`, `M1792L`, MT6757CD):**
   - Already **unlocked** (`orange`), **full partition backup on `lab-host`**, **BROM recovery**, **4 GB RAM**, **1080×1920 AMOLED**, **Linux 6.18 DTS already compiled (0 warnings)**, **currently plugged into `phone-host` (`1-9.4`, needs physical/USB re-enumeration to show adb/fastboot)**.
   - Caveat: **Mali-T880 MP2** (no Metal/Adreno, CPU framebuffer or Panfrost-class porting needed) and **ARMv8.0-A** (no LSE/PAC/BTI).
2. **#2 Strong MediaTek Alternative — Meizu MX6 (`m95`, MT6797 Helio X20):**
   - **Unlocked**, TWRP + **BROM + `mtkclient`**, **4 GB RAM**, Cortex-A72 big cores (much faster than A53!), Mali-T880 MP4, **most mature fleet bring-up** (A9 11/12, A13 10.5/12), **6.18 DTS compiles**. Not currently plugged into `phone-host`.
3. **#3 Best Long-Term SoC — Meizu 16th (`m1882`, SDM845):**
   - By far the best hardware for HakiOS/XNU (SDM845, Kryo 385, Adreno 630, 6 GB RAM, UFS 2.1, plugged into `phone-host` and alive on ADB).
   - **BLOCKER:** **Bootloader is LOCKED and EDL is auth-gated (no free unbrick/backup!).** Unusable for bare-metal XNU/HakiOS experiments unless unlocked first (official paid unlock or `CVE-2021-1931` research).
4. **Disqualified:** `Ctyon CT07` (`0123456789ABCDEF`) — NOT Meizu, 512 MB RAM, 32-bit, 240×320. `PRO 7 Plus` (MT6799) — not owned, PowerVR GPU.

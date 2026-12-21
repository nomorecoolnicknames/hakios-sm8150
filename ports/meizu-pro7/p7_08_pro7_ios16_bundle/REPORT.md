# Task P7-08 Engineering Report — Meizu PRO 7 (`MT6757CD`) Complete iOS 16.5 Daily-Driver Userland Bundle, A53-Calm `launchd` Profile & Packager

**Date:** 2026-12-21  
**Target:** Meizu PRO 7 Standard (`pro7s` / `M1792L`, `MT6757CD` Helio P25, 8× Cortex-A53 ARMv8.0-A, 4 GB LPDDR4X, `1080×1920` primary Samsung Command-Mode AMOLED `4352`-byte stride + `240×536` rear `RM67162` AMOLED, `32 MiB` `boot` partition)  
**Safety & Hygiene:** Zero live trees mutated on `build`/`n8n`; all VM dry-run packing executed inside ephemeral `mktemp -d /mnt/rb3/hakios-spill/p7_08.XXXXXX` (`trap "rm -rf $TD" EXIT`); zero phones touched; zero secrets; zero forbidden peripheral code; zero `._*` AppleDouble files.

---

## 1. Deliverables Inventory

All files reside strictly under `/home/vlad/brawl2/meizu-pro7-work/p7_08_pro7_ios16_bundle/`:

| File | Description | Verification |
|---|---|---|
| [pro7_launchd_calm.json](file:///home/vlad/brawl2/meizu-pro7-work/p7_08_pro7_ios16_bundle/pro7_launchd_calm.json) | A53-optimized iOS 16.5 `launchd` calm profile: **49** disabled background CPU hogs, **67** explicitly protected daily-driver services, **16** forced-enabled `undisable_labels`, **7** LaunchDaemon descriptors, `kern.exec_inject` rules, and strict Russian-only `vayu_ruca_scoped=2` CA policy | Schema & strict disjointness validated (`0` overlaps) |
| [pro7_profile.json](file:///home/vlad/brawl2/meizu-pro7-work/p7_08_pro7_ios16_bundle/pro7_profile.json) | Complete PRO 7 hardware, display (`1080×1920`, `4352 B` stride, `fbscale=2 fbfit=3` fast 1:1 option), 4 GB Jetsam, `osmesa_ext=1` eMMC `xnusys` split, and **5 staged one-variable-per-run boot-arg presets** | All hardware & preset invariants verified |
| [pack_pro7_ios16_bundle.py](file:///home/vlad/brawl2/meizu-pro7-work/p7_08_pro7_ios16_bundle/pack_pro7_ios16_bundle.py) | Reproducible pure-stdlib Python 3 bundle packager: collects real `i16` Mach-O binaries, runs MZ12's ARMv8.0-A instruction scanner (hard fail on any trap > 0), runs strict hygiene gate, validates plists via `plistlib`, emits `pro7_boot_presets.txt` & `pro7_emmc_xnusys_manifest.json`, packs `pro7_root.apfs` via `mkapfs.py`, and hard-fails on `> 32 MiB` (`33,554,432 B`) `boot.img` overflow | Verified locally + live ephemeral dry-run on `build` VM |
| [test_p7_08_bundle.py](file:///home/vlad/brawl2/meizu-pro7-work/p7_08_pro7_ios16_bundle/test_p7_08_bundle.py) | Automated unit & E2E test suite covering LSE/PAN/PAC negative rejection, safe HINT handling, hygiene rejection (forbidden peripheral, secrets, `._*`, `DYLD_INSERT_LIBRARIES`), `> 32 MiB` overflow rejection, `plistlib` validation, local APFS `NXSB` round-trip, and live `build` VM `f45-work/i16-ul-stage` dry-run pack | **`8/8 PASS`** on `build` VM (15.70 s); **`7/7 PASS` + 1 VM-only skip** locally (2.75 s) |
| [REPORT.md](file:///home/vlad/brawl2/meizu-pro7-work/p7_08_pro7_ios16_bundle/REPORT.md) | This engineering report with exact measured byte sizes, 32-binary ARMv8.0-A audit table, and 5-stage `32 MiB` `boot.img` budget breakdown | Complete |

---

## 2. A53-Calm `launchd` Profile & Daily-Driver Protection Summary

Adapted from proven `vayu` `f44-09` rules ([vayu_launchd_merge_rules.f44.h](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/vayu_launchd_merge_rules.f44.h)) and upstream `remotes/upstream/mtk` findings (`docs/x6826b-emmc.md` runs 324–330) specifically for **8× Cortex-A53 (`4×1.638 GHz + 4×2.340 GHz`) + 4 GB LPDDR4X**:

- **Disabled Background CPU Hogs (49 daemons, all 5 respawn triggers stripped — `KeepAlive`, `MachServices`, `RunAtLoad`, `LaunchEvents`, `EnableTransactions`, `ThrottleInterval=300`):**
  - *Indexing / Spotlight:* `fileindexerd`, `corespotlightd`, `searchd`, `spotlightknowledged`, `linkd`
  - *ML / Photo / Media Analysis (no ANE):* `photoanalysisd`, `mediaanalysisd`, `aned`, `intelligenceplatformd`, `modelmanagerd`
  - *Cloud / Diagnostics / Crash Loopers:* `cloudd`, `icloudmailagent`, `parsec-fbf`, `osanalyticshelper`, `osanalyticshelper.agent`, `awdd`, `symptomsd`, `ReportCrash`, `ReportCrash.Root`, `ReportCrashService`
  - *Siri / Proactive / Duet / Biome / Tips / Trial:* `assistantd`, `siriknowledged`, `suggestd`, `proactived`, `proactiveeventtrackerd`, `triald`, `tipsd`, `duetexpertd`, `coreduetd`, `biomed` *(distinct from Touch ID `biometrickitd`)*, `biomeagent`, `routined`
  - *Fitness / Watch / HomeKit / OTA / Unused Accessories:* `fitcored`, `nanoregistryd`, `nanoprefsyncd`, `pairedsyncd`, `homed`, `audioaccessoryd`, `terminusd`, `aonsensed`, `deviceaccessd`, `IOMFB_FDR_Loader`, `prngseedd`, `axassetsd`, `mobile.softwareupdated`, `softwareupdateservicesd`, `OTATaskingAgent`, `OTACrashCopier`, `watchdogd`
- **Explicitly Protected & Kept Alive (67 daemons + 16 forced `<false/>` in `disabled.plist` & `disabled.501.plist`):**
  - Core UI & Media: `SpringBoard`, `backboardd`, `mediaserverd`, **`mediaremoted`** *(critical: upstream `x6826b-emmc.md` proved missing `mediaremoted` causes 220% idle SpringBoard XPC spin; enabling it drops idle CPU from 400% → 10%)*, `PosterBoard`, `PaperBoard`
  - Connectivity, AirDrop, Hotspot, USB: `bluetoothd`, `wifid`, `configd`, `mDNSResponder` / `mDNSResponder.reloaded`, `sharingd`, `rapportd`, `bootpd`, `MobileInternetSharing`, `lockdownd`, `afcd`, `usbmuxd`
  - Apple ID, App Store, FairPlay, Activation: `sapd` (`sapd.real`), `akd`, `fairplayd` (`fairplayd.H2`), `mobileactivationd`, `appstored`, `itunesstored`, `amsaccountsd`, `storekitd`, `securityd`, `keybagd`, `trustd`
  - HakiOS / PRO 7 Daemons & Optional Apps: `sweetd`, `vayu_lockdown_bridge`, `ctshimd`, `apphangd`, `net_test`, `vayu_biod`, `passcoded`, `meizu_rear_iosd` *(opt-in via `meizu_rear_amoled=1`)*, `MiRemote` *(optional)*
  - **Strict Russian-Only CA (`libhakios.ruca.dylib`):** Enforced at **`vayu_ruca_scoped=2`** (strict Russian banking/gov/NSPK/Mir domain allowlist ONLY, SHA-256 pinned `d26d2d0231b7c39f92cc738512ba54103519e4405d68b5bd703e9788ca8ecf31`, Apple TrustStore evaluated first, NEVER installed globally).
  - **Zero `DYLD_INSERT_LIBRARIES`:** All injection routes strictly through `/redwood/etc/inject.conf` → `sysctl kern.exec_inject`.

---

## 3. Exact Measured `pro7_root.apfs` Byte Sizes (Real `build` VM Dry-Run Packs)

Measured live on `build` (`remeizu-build-base`) inside an ephemeral `/mnt/rb3/hakios-spill/p7_08.XXXXXX` directory using `mkapfs.py -z` against real compiled `i16` binaries and real `mach.development.meizu_armv80`:

| Bundle Pack Variant | Staged Source Tree(s) | Mach-O Binaries Audited | ARMv8.1+ Traps | Safe HINT NOPs | `pro7_root.apfs` Raw | `pro7_root.apfs` `gzip -9` | `pro7_root.apfs` SHA-256 |
|---|---|---:|---:|---:|---:|---:|---|
| **Minimal `f45` Delta Pack** | `f45-work/i16-ul-stage` (3 bins) + eMMC `libOSMesa` & `HakiosMetal` | **5** | **0** | **0** | `4,194,304 B` (`4.00 MiB`) | **`119,596 B`** (`0.11 MiB`) | `dd8d373408ab6a6e...` |
| **Full Daily-Driver `i16` Overlay (`osmesa_ext=1`)** | `f43-work/i16-ul-stage` + `f45-work/i16-ul-stage` + `vayu-dev/obj/{sweetd,libhakios.gl.dylib}` (30 files) + eMMC `libOSMesa` & `HakiosMetal` | **32** | **0** | **9** (`XPACLRI`) | `4,194,304 B` (`4.00 MiB`) | **`1,101,582 B`** (`1.05 MiB`) | `c539992693b848b3...` |
| **Full Daily-Driver (`--embed-osmesa` comparison)** | Same 30 files + `libOSMesa.8.dylib` counted in `boot.img` | **32** | **0** | **9** (`XPACLRI`) | `4,194,304 B` (`4.00 MiB`) | `1,101,501 B` (+ `3,714,031 B` OSMesa) | — |

**eMMC `xnusys` Split (`osmesa_ext=1` → `/usr/lib/redwood/`):**
- `libOSMesa.8.dylib`: `14,838,744 B` raw (`14.15 MiB`) / **`3,714,031 B` `gzip -9` (`3.54 MiB`)** offloaded to `/usr/lib/redwood/libOSMesa.8.dylib` (symlinked at boot by `/redwood/etc/rc.pro7`).
- `HakiosMetal`: `8,701,904 B` raw (`8.30 MiB`) / **`1,636,376 B` `gzip -9` (`1.56 MiB`)** offloaded to `/usr/lib/redwood/HakiosMetal`.
- **Total `boot.img` compressed space saved by `osmesa_ext=1` split:** **`5,350,407 B` (`5.10 MiB`)**.

---

## 4. Per-Binary ARMv8.0-A ISA Audit Table (All 32 Real Compiled Mach-O Binaries)

Audited by `pack_pro7_ios16_bundle.py` invoking MZ12's `build_meizu_ios16_rootfs.py` ARMv8.0-A scanner (`FEAT_LSE`, `FEAT_PAN`, trapping `FEAT_PAuth`, `FEAT_FP16`, `FEAT_DotProd`, `FEAT_RCPC`, `FEAT_JSCVT`, `FEAT_SB`, `FEAT_FRINTTS`):

| # | Binary / Library Path | Arch | File Size (B) | `__TEXT` Exec (B) | Trapping v8.1+ | Safe HINT NOPs | Verdict |
|---:|---|---|---:|---:|---:|---:|---|
| 1 | `sbin/init` | `arm64` | 121,704 | 66,068 | 0 | 0 | **PASS** |
| 2 | `bin/apphangd` (`f45`) | `arm64` | 130,112 | 44,432 | 0 | 0 | **PASS** |
| 3 | `bin/camera_avtest` | `arm64` | 68,416 | 2,288 | 0 | 0 | **PASS** |
| 4 | `bin/ctshimd` | `arm64` | 151,508 | 52,124 | 0 | 0 | **PASS** |
| 5 | `bin/net_test` (`f45`) | `arm64` | 108,160 | 35,280 | 0 | 0 | **PASS** |
| 6 | `bin/passcoded` | `arm64` | 74,662 | 6,884 | 0 | 0 | **PASS** |
| 7 | `bin/sweetd` | `arm64` | 69,504 | 5,340 | 0 | 0 | **PASS** |
| 8 | `bin/vayu_biod` (`f45`) | `arm64` | 131,594 | 41,436 | 0 | 0 | **PASS** |
| 9 | `bin/vayu_cam_check` | `arm64` | 246,091 | 170,596 | 0 | 0 | **PASS** |
| 10 | `bin/vayu_carplay_bridge` | `arm64` | 85,776 | 16,968 | 0 | 0 | **PASS** |
| 11 | `bin/vayu_lockdown_bridge` | `arm64` | 86,417 | 23,008 | 0 | 0 | **PASS** |
| 12 | `bin/vayu_sapd_wrap` | `arm64` | 67,872 | 5,600 | 0 | 0 | **PASS** |
| 13 | `bin/venus_vt_ctl` | `arm64` | 67,984 | 5,896 | 0 | 0 | **PASS** |
| 14 | `Applications/MiRemote.app/MiRemote` | `arm64` | 253,168 | 92,400 | 0 | 0 | **PASS** |
| 15 | `lib/libhakios-activation.dylib` | `arm64` | 89,040 | 6,464 | 0 | 0 | **PASS** |
| 16 | `lib/libhakios-appleid.dylib` | `arm64` | 91,376 | 9,940 | 0 | 0 | **PASS** |
| 17 | `lib/libhakios-fairplay.dylib` | `arm64` | 91,584 | 16,268 | 0 | 0 | **PASS** |
| 18 | `lib/libhakios-mescal-full.dylib` | `arm64` | 129,136 | 44,104 | 0 | 0 | **PASS** |
| 19 | `lib/libhakios-mescal-weather.dylib` | `arm64` | 70,272 | 4,132 | 0 | 0 | **PASS** |
| 20 | `lib/libhakios-replay.dylib` | `arm64` | 185,312 | 71,620 | 0 | 0 | **PASS** |
| 21 | `lib/libhakios-store.dylib` | `arm64` | 90,640 | 18,468 | 0 | 0 | **PASS** |
| 22 | `lib/libhakios.app.dylib` | `arm64` | 169,360 | 78,244 | 0 | 0 | **PASS** |
| 23 | `lib/libhakios.bio.dylib` | `arm64` | 91,104 | 13,900 | 0 | 0 | **PASS** |
| 24 | `lib/libhakios.dylib` | `arm64` | 96,048 | 23,084 | 0 | **3** (`XPACLRI`) | **PASS** |
| 25 | `lib/libhakios.fairplay.dylib` | `arm64` | 91,584 | 16,268 | 0 | 0 | **PASS** |
| 26 | `lib/libhakios.gl.dylib` | `arm64` | 559,592 | 391,356 | 0 | **5** (`XPACLRI`) | **PASS** |
| 27 | `lib/libhakios.media.dylib` | `arm64` | 364,146 | 248,532 | 0 | **1** (`XPACLRI`) | **PASS** |
| 28 | `lib/libhakios.ruca.dylib` | `arm64` | 71,233 | 6,868 | 0 | 0 | **PASS** |
| 29 | `lib/libhakios.sb.dylib` | `arm64` | 134,480 | 42,080 | 0 | 0 | **PASS** |
| 30 | `lib/libhakios.store.dylib` | `arm64` | 90,640 | 18,468 | 0 | 0 | **PASS** |
| 31 | `emmc_xnusys/libOSMesa.8.dylib` | `arm64` | 14,838,744 | 8,042,956 | 0 | 0 | **PASS** |
| 32 | `emmc_xnusys/HakiosMetal` | `arm64` | 8,701,904 | 2,652,716 | 0 | 0 | **PASS** |
| **Total** | **32 Mach-O binaries** | `arm64` | **27,619,163** | **12,273,788** | **0** | **9** (`0xD50320FF` NOP) | **ALL PASS** |

*(Per ARM DDI 0487, `XPACLRI` `0xD50320FF` lies in architectural `HINT` space `hint #7` and executes as a `NOP` on ARMv8.0-A Cortex-A53 — zero `SIGILL` risk.)*

---

## 5. Exact `32 MiB` (`33,554,432 B`) PRO 7 `boot.img` Budget Across All 5 Bring-Up Stages

**Fixed PRO 7 `boot` partition baseline (measured from real artifacts):**
- Partition cap: **`33,554,432 B`** (`32.00 MiB`)
- `pro7s` stock Android `Image` + ramdisk: **`10,532,864 B`** (`10.04 MiB`, `n8n` stock dump)
- `meizu_mtkloader_TARGET_MEIZU_PRO7.bin`: **`25,400 B`** (`0.02 MiB`, `build:/mnt/rb3/hakios-spill/meizu-artifacts/`)
- PRO 7 stock DTB (`pro7s-stock-boot-dtb`): **`114,094 B`** (`0.11 MiB`, MZ03 verified)
- AOSP v0 + `XNUP` header/alignment overhead: **`262,144 B`** (`0.25 MiB`)
- Real `mach.development.meizu_armv80` (`19,077,688 B` raw) `gzip -9`: **`7,449,576 B`** (`7.10 MiB`)
- **Fixed subtotal (without ramdisk):** **`18,384,078 B`** (`17.53 MiB`) → **`15,170,354 B` (`14.47 MiB`)** remaining for `root.apfs`!

| Bring-Up Stage | Variable Added (One-Var-Per-Run) | Ramdisk (`gzip -9`) | `osmesa_ext=1` | Total `boot.img` (B / MiB) | Margin vs `32.00 MiB` | Utilization | Fits? |
|---|---|---:|---|---:|---:|---:|---|
| **`stage1_hello`** | Bare-metal XNU ARMv8.0-A + `hello` (all HW writes `=0`) | `678 B` (`hello`) | Yes | **18,384,756 B** (`17.53 MiB`) | **+15,169,676 B** (`+14.47 MiB`) | `54.79%` | **YES** |
| **`stage2_usb_emmc`** | `emmc_root=1 meizu_emmc_ro=1 meizu_emmc_cow_mb=64 meizu_usb=1` | `1,101,582 B` (`pro7_root.apfs`) | Yes | **19,485,660 B** (`18.58 MiB`) | **+14,068,772 B** (`+13.42 MiB`) | `58.07%` | **YES** |
| **`stage3_osmesa_sb`** | `meizu_fb=1 meizu_fb_flip=1 fb_w=1080 fb_h=1920 fbscale=2 fbfit=3 gl=1 osmesa_ext=1 vayu_ruca_scoped=2` | `1,101,582 B` (`pro7_root.apfs`) | Yes | **19,485,660 B** (`18.58 MiB`) | **+14,068,772 B** (`+13.42 MiB`) | `58.07%` | **YES** |
| **`stage4_mali_panfrost`** | `meizu_mali=1 meizu_mali_sync=1 gpu=1 metal=1 camtl=1 rwm_async=0 rwm_finish=1` | `1,101,582 B` (`pro7_root.apfs`) | Yes | **19,485,660 B** (`18.58 MiB`) | **+14,068,772 B** (`+13.42 MiB`) | `58.07%` | **YES** |
| **`stage5_full_daily`** | `meizu_touch=1 meizu_keys=1 meizu_batt=1 meizu_backlight=1 meizu_audio=1 meizu_hifi_dac=1 meizu_connsys_bt=2 meizu_connsys_wifi=2 meizu_rear_amoled=1` (`meizu_cam=0 meizu_ccci=0`) | `1,101,582 B` (`pro7_root.apfs`) | Yes | **19,485,660 B** (`18.58 MiB`) | **+14,068,772 B** (`+13.42 MiB`) | `58.07%` | **YES** |
| *Comparison (`--embed-osmesa`)* | Full daily-driver with `libOSMesa.8.dylib` (`3,714,031 B`) inside `boot.img` | `1,101,501 B` + `3,714,031 B` | No | **23,199,610 B** (`22.12 MiB`) | **+10,354,822 B** (`+9.88 MiB`) | `69.14%` | **YES** *(3.54 MiB tighter)* |

*(Note: With the minimal `f45-work/i16-ul-stage` bundle alone, stages 2–5 total `18,503,674 B` (`17.65 MiB`, `55.15%`, margin `+15,050,758 B` / `+14.35 MiB`).)*

---

## 6. Automated Test & Hygiene Verification Results

1. **Local Host Verification (`python3 test_p7_08_bundle.py`):**
   - `7/7` local tests **PASS** (`1` VM-only real-stage test auto-skipped locally) in `2.75 s`.
2. **`build` VM Ephemeral Verification (`mktemp -d /mnt/rb3/hakios-spill/p7_08.XXXXXX`, auto-cleaned via `trap`):**
   - `test_p7_08_bundle.py`: **`8/8 PASS` in `15.701 s`** (including `test_real_vm_f45_stage_dry_run_pack` packing real `/mnt/rb3/hakios-spill/f45-work/i16-ul-stage` and validating APFS `NXSB` container magic).
   - Negative gates verified:
     - `FEAT_LSE` (`LDADD`, `CAS`), `FEAT_PAN` (`MSR PAN, #1`), trapping `FEAT_PAuth` (`RETAA`) → **hard fail (`rc=1`, no APFS emitted)**.
     - Safe `XPACLRI` HINT NOP → **pass by default**, **hard fail (`rc=1`) under `--strict-hints`**.
     - Forbidden peripheral string, Wi-Fi passphrase, Apple GS token, RSA private key, `._*` AppleDouble file, and `DYLD_INSERT_LIBRARIES` LaunchDaemon plist → **all hard fail (`rc=1`)**.
     - `> 32 MiB` (`33,554,432 B`) boot partition overflow (18 MiB incompressible blob) → **hard fail (`rc=1`, overflowing APFS deleted)**.
   - Real `f45` dry-run pack + Full 32-binary daily-driver dry-run pack: **0 traps, 0 hygiene violations, valid APFS `NXSB`, comfortably fits inside PRO 7 `32 MiB` `boot` partition with `+13.42 MiB` headroom**.

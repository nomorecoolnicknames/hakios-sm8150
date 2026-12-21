# M17 — GitHub Vacuum: Meizu PRO 7 (`M792H` / `M792Q` / `M793H` / `PRO7S` / `PRO7H`) Kernel Sources, Mainline Patches, TWRP & BROM Unlock

> **Scope:** Public code artifacts, kernel sources, mainline Linux / postmarketOS / bootloader patches, TWRP / custom ROMs, partition/unlock methods, and BROM unbrick safety for **Meizu PRO 7 Standard (`MT6757CD` / Helio P25)** and **Meizu PRO 7 High / Plus (`MT6799` / Helio X30)**.  
> **Research mode:** Read-only web sweep (GitHub, GitLab, postmarketOS, lore/patchwork, XDA, 4PDA, `dumps.tadiphone.dev`). No Codex, no DualSense, no secrets.

---

## Executive Summary

1. **Official Meizu PRO 7 kernel source does NOT exist.** Meizu's official GitHub org (`meizuosc`) never published kernel repositories for PRO 7 or PRO 7 Plus (`M792*`, `M793*`, `M1792`, `M1793`), nor for `MT6757` / `MT6799`.
2. **Sharp asymmetry between the two SoCs — `MT6757` wins decisively:**
   - **PRO 7 Standard (`MT6757CD` / Helio P25):** Has multiple public Linux 4.4 ALPS/OEM kernel trees (best: `mediatek-android-development/android_kernel_mediatek_mt6757CD-4.4` and `SonyMTKDev/android_kernel_sony_mt6757`), **active mainline Linux 6.18 / postmarketOS support** (`bengris32` / `sony-redwood`, with working DRM display, GPU acceleration, touchscreen, USB networking, internal storage), ARM **Mali-T880** GPU, eMMC storage, and a **community-proven `mtkclient` bootloader unlock + dump/restore flow** documented on 4PDA (`preloader_mz6757_66_92l_n.bin`).
   - **PRO 7 High / Plus (`MT6799` / Helio X30):** Has **zero** public kernel source trees, **zero** mainline Linux / postmarketOS / `lore.kernel.org` / U-Boot / EDK2 patches, closed **PowerVR GT7400** (Series 7XTP) GPU, UFS storage quirks, stricter SLA/DA reports (`STATUS_BROM_CMD_FAIL` on 4PDA), and an **unconfirmed `pl_payload_addr`** in `mtkclient`. Its one notable public artifact is a firmware dump at `https://dumps.tadiphone.dev/dumps/meizu/pro7plus`.
3. **Device-specific drivers missing everywhere:** No public source exists for Meizu's **1.9" rear AMOLED secondary touchscreen** (240×536, separate FPC). By contrast:
   - **Audio DAC (`cs43130`)** has a full **mainline Linux driver** (`sound/soc/codecs/cs43130.c`).
   - **Camera (`imx386`)** driver exists in **Meizu's own MX6 kernel** (`meizuosc/m685`, MT6797).
4. **Software unbrick safety via BROM:**
   - **Broken `boot.img` / `recovery.img` / `lk.img`:** Yes — BROM is immutable mask ROM in silicon. On **MT6757**, `mtkclient` (`hwcode 0x551`, `mt6757_payload.bin`) can back up and restore full flash from software.
   - **Critical caveat:** Do **not** overwrite `preloader`, `proinfo`, `nvram`, `nvdata`, or `seccfg` without a verified raw dump first; corrupting `preloader` can force opening the chassis for a hardware `KCOL0`→GND BROM test point. **MT6799** (`hwcode 0x562`, `mt6799_payload.bin`) carries higher soft/hard-brick risk with OSS tools alone.

---

## 1. Model Numbers, Codenames & Hardware Matrix

Cataloged across `KHwang9883/MobileModels`, 4PDA, XDA, and Geekbench:

| Marketing Name | Codename / Internal ID | Model SKUs | SoC | GPU | Stock Kernel | Notes |
|---|---|---|---|---|---|---|
| **Meizu PRO 7 Standard** | `PRO7S` / `PRO 7-S` / `M1792` / `M1792L` | `M792H` (Global), `M792Q` / `M792Q-L` (China Open), `M792M-L` (CMCC), `M792C` / `M792C-L` (CT) | **MT6757CD** (Helio P25) | ARM Mali-T880 MP2 | Linux **4.4** (~`4.4.15`, Android 7.0 Flyme) | 4/64 GB; preloader seen on 4PDA: `preloader_mz6757_66_92l_n.bin` |
| **Meizu PRO 7 High** | `PRO7H` / `PRO 7-H` / `M1792` | `M792Q` (some 128 GB CN listings — **verify SoC on unit!**) | **MT6799** (Helio X30) | PowerVR GT7400 (Series 7XTP) | Linux **4.4** (~`4.4.15`, Android 7.0/7.1 Flyme) | 4/128 GB; always verify `hwcode` (`0x551` vs `0x562`) on physical device before flashing |
| **Meizu PRO 7 Plus** | `M1793` / `pro7plus` | `M793Q` (China Open), `M793H` (Global) | **MT6799** (Helio X30) | PowerVR GT7400 (Series 7XTP) | Linux **4.4** (~`4.4.15`) | 5.7" QHD AMOLED + same 1.9" rear AMOLED; dump at `dumps.tadiphone.dev/dumps/meizu/pro7plus` |

> **Warning on `M792Q`:** Both P25 (64 GB) and X30 (128 GB) editions are referenced under `M792Q` in forum posts/listings. Never trust the model label alone — check `ro.board.platform` or BROM `hwcode` (`0x551` = MT6757 vs `0x562` = MT6799).

---

## 2. Official Meizu & Community Kernel Sources

### 2.1 Official Meizu (`github.com/meizuosc`)

- **PRO 7 / PRO 7 Plus (`M792*` / `M793*` / `MT6757` / `MT6799`):** **NONE published.** GPL requests on GitHub for later Meizu models remained unfulfilled.
- **Closest official Meizu MediaTek repos (reference value only):**
  - `https://github.com/meizuosc/m685` — **Meizu MX6** (MT6797 / Helio X20). **Valuable** because it includes the **Sony IMX386** camera sensor driver (`drivers/misc/mediatek/imgsensor`), plus Meizu's conventions for `goodix`/`fpc`, `mali`, `msdc`, and `mt_usb`.
  - `https://github.com/meizuosc/m681` — **Meizu M3 Note** (MT6755). Reference for Meizu MTK board/audio/button conventions.

### 2.2 Community & Other-OEM `MT6757` (Helio P20 / P25) Kernel Trees

All public MT6757 Android kernels found are **Linux 4.4** ALPS-based trees (no 3.18 MT6757 PRO 7 tree found; note `SonyMTKDev/android_kernel_sony_pine` is 3.18 but for MT6737T Xperia L1):

1. **`https://github.com/mediatek-android-development/android_kernel_mediatek_mt6757CD-4.4`** — ALPS **Linux 4.4** specifically targeting **`mt6757CD` (Helio P25)**, the exact SoC family in PRO 7 Standard.
2. **`https://github.com/SonyMTKDev/android_kernel_sony_mt6757`** — Best-maintained vendor-derived MT6757 Linux 4.4 tree (Sony Xperia XA1 `hinoki`, XA1 Ultra `redwood`, XA1 Plus `teak`). Paired with **`https://github.com/SonyMTKDev/android_device_sony_mt6757-common`**.
3. **`https://github.com/LCM-MTK/android_kernel_mediatek_mt6757`** — Generic MediaTek ALPS MT6757 kernel tree.
4. **`https://github.com/NotKit/kernel-4.4-alps`** — Linux 4.4 ALPS MT6757 tree.
5. **`https://github.com/hyperion70/tk6757_66_n1`** — MT6757 Linux 4.4 device/kernel tree (Santin N1 / Malata M3 Plus).
6. **Related MT6757 device/dump trees (DTS/config reference):**
   - `https://github.com/mediatek-android-development/android_device_doogee_mix` (Doogee Mix, Helio P25)
   - `https://github.com/testandroidtests/doogee_mix_dump` (`full_hct6757_66_n` dump)
   - `https://github.com/DroidDumps/oukitel_wp5000_dump` (Oukitel WP5000, MT6757)
   - `https://github.com/N00bTree/android_device_oukitel_mix2` (Oukitel MIX2, Helio P25)
   - `https://github.com/Kejlo523/android_hinoki_manifest` (Sony XA1 LineageOS bring-up manifest)

### 2.3 `MT6799` (Helio X30) Kernel Sources

- **Public `MT6799` kernel trees on GitHub / GitLab / Gitee:** **NONE found.**
- Commercial MT6799 adoption was tiny (Meizu PRO 7 High/Plus; Vernee Apollo 2 largely canceled/vaporware; niche prototypes). No OEM released a usable BSP tree.
- Only tangential references exist:
  - `https://github.com/gemian/gemini-linux-kernel-3.18` — MediaTek `DrvGen.py` chip config scripts mention `MT6799`, though the tree itself is MT6797 (Gemini PDA).
  - Generic compatibility snippets (`i2c-mtk.c`, CPU topology parsing, `mtk-su`).

### 2.4 Driver Completeness Matrix (PRO 7 Hardware)

| Subsystem / Driver | `MT6757` Trees (4.4 ALPS / Sony) | `MT6799` Trees | Mainline / Other Public Source | Status for PRO 7 |
|---|---|---|---|---|
| **Board DTS (Meizu PRO 7)** | Generic/other-OEM DTS only | None | None | **Must extract DTB from stock `boot.img` / dump** |
| **USB (`mt_usb` / `usb20` / `mtu3`)** | Yes (`drivers/misc/mediatek/usb20` etc.) | None | PostmarketOS MT6757 USB networking works | Available for MT6757; missing for MT6799 |
| **Storage (`msdc` eMMC / UFS)** | Yes (`drivers/misc/mediatek/mmc-host` / `msdc`) | None | PostmarketOS MT6757 internal storage works | Available for MT6757; UFS missing for MT6799 |
| **Primary LCM / Display (`dispsys`)** | Framework present; **Meizu AMOLED panel init missing** | None | Mainline `mtk-mmsys` on MT6757 | Panel init sequence must come from stock DTB/LK/kernel |
| **Rear 1.9" AMOLED sub-screen (240×536)** | **NO** | **NO** | **NO** | **Closed/proprietary** (separate FPC + touch); RE from stock binary |
| **Audio DAC (`cs43130`)** | Not standard in generic/Sony MT6757 trees | None | **YES:** `https://github.com/torvalds/linux/blob/master/sound/soc/codecs/cs43130.c` (`CONFIG_SND_SOC_CS43130`) | Clean mainline I2C ASoC driver available |
| **Camera (`imx386`)** | Not guaranteed in Sony/generic trees | None | **YES:** `https://github.com/meizuosc/m685` (MX6, MT6797) | Reference driver available from Meizu's own MX6 source |
| **GPU (`mali` / `pvrsrvkm`)** | **Mali-T880** present in 4.4 trees | **NO** (`pvrsrvkm` PowerVR GT7400 DDK is closed) | PostmarketOS `sony-redwood` reports working GPU accel (Panfrost) | Huge win for MT6757; major blocker for MT6799 |
| **Fingerprint / mTouch (`goodix` / `fpc`)** | Generic refs only | None | `meizuosc/m685` has `goodix`/`fpc` | Exact PRO 7 sensor IC unconfirmed publicly; check stock dump |
| **PMIC (`mt6355` on P25)** | Yes | None | **Active work** by `bengris32` on `gitlab.postmarketos.org` | Note P20 vs P25 PMIC config differences |

> **Note on exact branches/completeness:** Web indexing did not expose full directory listings or exact branch names for `mediatek-android-development/android_kernel_mediatek_mt6757CD-4.4`, `LCM-MTK/android_kernel_mediatek_mt6757`, `NotKit/kernel-4.4-alps`, or `hyperion70/tk6757_66_n1`. Before building, inspect those repos directly via `git ls-remote` / clone **on the build VM** (not locally) to confirm branch names and exact `drivers/misc/mediatek/` contents.

---

## 3. Mainline Linux, postmarketOS, U-Boot, LK & EDK2 Patches

### 3.1 `MT6757` (Helio P20 / P25) Mainline & postmarketOS — **Active!**

- **Project:** **Helio P20 and P25 Mainline** (`gitlab.postmarketos.org`, led by **`bengris32`**).
- **Kernel package:** `linux-postmarketos-mediatek-mt6757` (targeting modern mainline, **Linux 6.18+** in pmaports/Nura docs).
- **Subsystems implemented / in progress:**
  - `mt6355` PMIC regulator driver (SPI via `pmic-wrapper`) — key bridge between Helio P20 and P25 (`MT6757CD`) hardware.
  - `mtk-mmsys` clocks/resets, `mt6757-pericfg`, `mt6757-topckgen`.
  - Display (DRM), touchscreen, USB networking, internal storage, GPU acceleration.
- **Reference device:** **`sony-redwood`** (Sony Xperia XA1 Ultra, MT6757) — listed as **testing** in postmarketOS wiki:
  - **Working:** USB networking, internal storage, touchscreen, DRM display, GPU acceleration (boots Phosh).
  - **Broken / untested:** Audio, Wi-Fi, Bluetooth, modem/mobile data, camera.
- **Important distinction:** `sony-redwood` is **Helio P20**; **PRO 7 Standard** is **Helio P25 (`MT6757CD`)** — same SoC family, but requires checking PMIC (`mt6355`) and clock/voltage/pinmux diffs.

### 3.2 `MT6799` (Helio X30) Mainline & postmarketOS — **Dead**

- **Zero** patches or discussions found on `lore.kernel.org`, `patchwork.kernel.org`, or `gitlab.postmarketos.org`.
- Only appears in generic MediaTek compatibility lists (e.g., postmarketOS SP Flash Tool chipset table).

### 3.3 U-Boot, EDK2, coreboot, LK / `kaeru`

- **U-Boot:** **NO** upstream or public board port for `mt6757` or `mt6799` (MediaTek U-Boot efforts focus on MT798x routers and newer chips like MT6789/G99).
- **EDK2 / `lk2nd` / coreboot:** **NO** public target for `mt6757` or `mt6799` (`lk2nd` / `edk2-msm` are Qualcomm-focused).
- **Practical LK patcher (`kaeru`):**
  - **`https://github.com/R0rt1z2/kaeru`** — ARMv7 payload injection framework for MediaTek **Little Kernel (`lk.img`)**.
  - **Proven on MT6757:** `bengris32` specifically used `mtkclient` + **`kaeru`** on `sony-redwood` (MT6757) to patch LK, gain arbitrary code execution in bootloader stage, add custom fastboot commands, bypass/spoof lock state, and remove unlocked warning screens.
  - **Relevance to HakiOS:** Far more realistic path than writing U-Boot/EDK2 from scratch — patch stock `lk.img` (or chainload a payload via LK/boot.img) once unlocked!

---

## 4. Custom ROMs, TWRP, Dumps & Forum Resources

### 4.1 Firmware Dump (High Value!)
- **`https://dumps.tadiphone.dev/dumps/meizu/pro7plus`** — Extracted Meizu PRO 7 Plus firmware dump on AndroidDumps/tadiphone. Even if targeting PRO 7 Standard, useful for inspecting Flyme binaries, partition naming, rear AMOLED HAL/services, audio routing, and `build.prop`! *(No `dumps.tadiphone.dev/dumps/meizu/pro7` hit was indexed; check the parent `/dumps/meizu` directory directly.)*

### 4.2 Custom ROMs / TWRP (No Public Device Trees on GitHub!)
- **GitHub search result:** **NO** `android_device_meizu_pro7*`, `android_kernel_meizu_pro7*`, or `meizu_M792*` repos found on GitHub or GitLab. (Hits for `PRO7S`/`PRO7H` are only ExoPlayer/Media3/ijkplayer blacklists and device databases.)
- **XDA Forums (`https://xdaforums.com/c/meizu-pro-7.6881/`):**
  - `[Unlock Bl] [TWRP] Guide To Unlock Bootloader Of Meizu Pro 7 (p25)` (credited to *Diablosss* / *adityadhage* / *xiomi_fan*)
  - `[TWRP] Meizu Pro 7 Series (p25 and x30)` — compiled TWRP builds (note: unlocked BL + AVB/vbmeta handling required to avoid bootloop)
  - `[ROM][7.0] Pure AOSP for Meizu Pro 7 (p25)` (by *adityadhage*) — the only notable custom ROM (Android 7.0 Nougat, Helio P25 only; no LineageOS tree published)
- **4PDA Forums:**
  - *Meizu PRO 7 - Прошивки* — **best operational source** for `mtkclient` unlock command, `preloader_mz6757_66_92l_n.bin`, region `A`↔`G` pitfalls, TWRP quirks (`updater-script` IMEI/region checks, `tool-root_unlock-Testing-Pro7.zip`), and SP Flash Tool errors.

---

## 5. Partition Layout, Bootloader Unlock & BROM Unbrick Safety

### 5.1 Partition Layout (Scatter Architecture)

- **Standard (`MT6757`):** Uses `MT6757_Android_scatter.txt` (eMMC: `EMMC_BOOT_1` for `preloader`, `EMMC_USER` for main GPT).
- **High / Plus (`MT6799`):** Uses `MT6799_Android_scatter.txt` — **completely incompatible** start addresses/lengths with MT6757!
- **Key partitions present on MT6757/MT6799 scatter layouts:**
  - Early boot & security: `preloader`, `proinfo`, `nvram`, `nvdata`, `seccfg` (bootloader lock flag), `tee1` / `tee2` (TrustZone / TEE)
  - Bootloaders & kernels: `lk`, `lk2` (Little Kernel primary + backup slot), `boot`, `recovery`
  - OS: `system`, `vendor` (where applicable), `cache`, `userdata`
- **Rule:** Never trust a generic scatter file from the internet — always dump the live GPT first with `python mtk.py printgpt` on the actual phone.

### 5.2 Exact `bkerler/mtkclient` Support (`brom_config.py` & `MTK-bypass`)

Confirmed directly from `https://github.com/bkerler/mtkclient/blob/main/mtkclient/config/brom_config.py` and `https://github.com/MTK-bypass/exploits_collection`:

| Parameter | **MT6757 / MT6757D** (Helio P20/P25) | **MT6799** (Helio X30/X35) |
|---|---|---|
| **`hwcode` (dict key)** | **`0x551`** *(see note below on `0x688`)* | **`0x562`** |
| **`dacode`** | `0x6757` | `0x6799` |
| **`damode`** | `DAmodes.XFLASH` | `DAmodes.XFLASH` |
| **`loader` payload** | `mt6757_payload.bin` | `mt6799_payload.bin` |
| **`var1`** | `0xA` | `0xA` (confirmed) |
| **`watchdog`** | `0x10007000` | `0x10211000` |
| **`uart`** | `0x11002000` | `0x11020000` |
| **`brom_payload_addr`** | `0x100A00` | `0x100A00` |
| **`da_payload_addr`** | `0x201000` | `0x201000` |
| **`pl_payload_addr`** | `0x40200000` | `0x40200000` (**unconfirmed!**) |
| **`sej_base`** | `0x1000A000` | `0x1000A000` |
| **`cqdma_base`** | `0x10212C00` | `0x11B30000` |
| **`ap_dma_mem`** | `0x110001A0` | `0x110001A0` |
| **`gcpu_base` / `dxcc_base`** | `gcpu_base = 0x10210000` (commented) | `gcpu_base = 0x10210000`, `dxcc_base = 0x11B20000` |
| **In `MTK-bypass/exploits_collection`?** | **Yes** (`0x551`, `mt6757_payload.bin`) | **Yes** (`0x562`, `mt6799_payload.bin`) |

> **Discrepancy flagged:** `brom_config.py` also contains a `0x688` entry (`watchdog=0x10211000`, `dxcc_base=0x11240000`, `send_ptr=(0x102874, 0xd860)`), which one search snippet conflated with MT6757/MT6757D. However, **`0x551` is consistently matched to MT6757 across both `mtkclient` and `MTK-bypass/exploits_collection`**. Verify the actual `hwcode` printed by `mtkclient` when plugging in the physical phone!

### 5.3 Bootloader Unlock Methods

- **Official fastboot unlock (`fastboot oem unlock` / `fastboot flashing unlock`):** **Does NOT work** on Meizu PRO 7.
- **PRO 7 Standard (`MT6757`) — Proven Community Method (4PDA):**
  ```bash
  python mtk.py da seccfg unlock --preloader "path/to/preloader_mz6757_66_92l_n.bin" --noreconnect
  ```
  Then boot Fastboot (Vol Down + Power) and force reboot → **Orange State** warning confirms unlocked bootloader.
- **PRO 7 High / Plus (`MT6799`) — Unproven / Higher Friction:**
  - `mt6799_payload.bin` exists in `mtkclient` / `MTK-bypass`, **but** 4PDA users report Meizu SLA/DAA protection causing `STATUS_BROM_CMD_FAIL` with SP Flash Tool, `pl_payload_addr` is unconfirmed in `mtkclient`, and commercial repair tools (MRT, UFI, Chimera, Cheetah, TFT MTK) dominate X30 servicing guides.
  - Also note known `mtkclient` `seccfg` / UFS pitfalls in GitHub issues (e.g., `lock_state=4` vs `3`, `hwcrypto_sej` Python type edge cases, UFS LU GPT `Size: 0x0`).

### 5.4 Can We Unbrick 100% From Software via BROM?

**Short answer: YES for `boot` / `recovery` / `system` / `lk` bricks on MT6757 (with full prior backup). Qualified YES/CAUTION on MT6799.**

- **MediaTek uses BROM (NOT Qualcomm EDL/9008).** BROM is read-only mask ROM inside the SoC die — breaking `boot.img`, `recovery.img`, `system`, or even `lk.img` **cannot** destroy BROM.
- **Recovery flow (MT6757):**
  1. Before changing **anything**, dump full flash and critical partitions (`mtk rf full_dump.bin`, plus per-partition backups of `preloader`, `proinfo`, `nvram`, `nvdata`, `seccfg`, `lk`, `lk2`, `boot`, `recovery`, `tee1`, `tee2`).
  2. If `boot.img` is broken → power off, hold volume key combo (entering BROM/preloader mode over USB), restore with `python mtk.py w boot boot_backup.img --preloader preloader_mz6757_66_92l_n.bin`.
- **What CAN still force a hardware teardown (test point)?**
  - **Corrupting/erasing `preloader`:** May prevent key-combo BROM entry, requiring opening the phone and shorting the **BROM test point (`KCOL0` → GND)** while plugging USB (documented in Chimera/CM2/UFI hardware libraries — no public open photo verified here).
  - **Cross-region `A` ↔ `G` flashing** or `anti-rollback` mismatch (`Red State. Your device has failed verification...`).
  - **MT6799 risk:** Higher chance of hitting SLA/DA rejection (`STATUS_BROM_CMD_FAIL`) or UFS partition-mapping bugs in `mtkclient`, potentially needing a paid auth/service tool if software bypass stalls.

---

## 6. Master Repository Index & Quality Ratings

Rating scale for **HakiOS / XNU / low-level PRO 7 bring-up** (`★★★★★` = essential / gold standard, `★☆☆☆☆` = minimal / tangential):

| Repository / Resource | Exact URL | SoC / Scope | Type | Rating | Notes |
|---|---|---|---|---|---|
| **`bkerler/mtkclient`** | https://github.com/bkerler/mtkclient | MT6757 (`0x551`) & MT6799 (`0x562`) | BROM/DA dump, flash, `seccfg` unlock | ★★★★★ | Essential unbrick + backup + unlock tool; check `hwcode` live |
| **`MTK-bypass/exploits_collection`** | https://github.com/MTK-bypass/exploits_collection | MT6757 & MT6799 | BROM SLA/DAA bypass payloads | ★★★★☆ | Contains `mt6757_payload.bin`, `mt6799_payload.bin`, `default_config.json5` |
| **`R0rt1z2/kaeru`** | https://github.com/R0rt1z2/kaeru | MediaTek ARMv7 LK | Bootloader (`lk.img`) patcher | ★★★★★ | Proven on MT6757 (`sony-redwood`); ideal hook for custom boot/payloads |
| **Helio P20/P25 Mainline (pmOS)** | https://gitlab.postmarketos.org *(search `bengris32` / `linux-postmarketos-mediatek-mt6757`)* | MT6757 (Helio P20/P25) | Mainline Linux 6.18 + PMIC `mt6355` + `mmsys` | ★★★★★ | Best reference for modern clocks/PMIC/DRM/register maps on MT6757 |
| **`mediatek-android-development/android_kernel_mediatek_mt6757CD-4.4`** | https://github.com/mediatek-android-development/android_kernel_mediatek_mt6757CD-4.4 | MT6757CD (Helio P25) | ALPS Linux 4.4 kernel | ★★★★☆ | Exact SoC variant as PRO 7 Standard; verify branch/completeness on VM |
| **`SonyMTKDev/android_kernel_sony_mt6757`** | https://github.com/SonyMTKDev/android_kernel_sony_mt6757 | MT6757 (Xperia XA1 family) | OEM-derived Linux 4.4 kernel | ★★★★☆ | Cleanest MT6757 4.4 reference tree |
| **`SonyMTKDev/android_device_sony_mt6757-common`** | https://github.com/SonyMTKDev/android_device_sony_mt6757-common | MT6757 | Android common device tree | ★★★☆☆ | Good reference for MT6757 init/HAL/board configs |
| **`meizuosc/m685`** | https://github.com/meizuosc/m685 | MT6797 (Meizu MX6) | Official Meizu Linux kernel | ★★★★☆ | Contains **Sony `imx386`** driver + Meizu MTK conventions |
| **`torvalds/linux` (`cs43130.c`)** | https://github.com/torvalds/linux/blob/master/sound/soc/codecs/cs43130.c | Cirrus Logic CS43130 | Mainline ASoC I2C codec driver | ★★★★☆ | Direct reference for PRO 7 HiFi DAC |
| **AndroidDumps `meizu/pro7plus`** | https://dumps.tadiphone.dev/dumps/meizu/pro7plus | PRO 7 Plus (`M1793` / MT6799) | Stock firmware dump | ★★★★☆ | Best source to inspect Flyme blobs, props, rear AMOLED service/HAL |
| **`LCM-MTK/android_kernel_mediatek_mt6757`** | https://github.com/LCM-MTK/android_kernel_mediatek_mt6757 | MT6757 | ALPS kernel tree | ★★★☆☆ | Secondary MT6757 driver reference; verify contents on VM |
| **`NotKit/kernel-4.4-alps`** | https://github.com/NotKit/kernel-4.4-alps | MT6757 | Linux 4.4 ALPS kernel | ★★★☆☆ | Secondary MT6757 reference |
| **`hyperion70/tk6757_66_n1`** | https://github.com/hyperion70/tk6757_66_n1 | MT6757 | Linux 4.4 device/kernel tree | ★★★☆☆ | Alternate MT6757 board config reference |
| **`meizuosc/m681`** | https://github.com/meizuosc/m681 | MT6755 (Meizu M3 Note) | Official Meizu Linux kernel | ★★☆☆☆ | Older Meizu MTK reference only |
| **`mediatek-android-development/android_device_doogee_mix`** | https://github.com/mediatek-android-development/android_device_doogee_mix | MT6757 (Doogee Mix) | Android device tree | ★★☆☆☆ | Generic P25 reference |
| **`testandroidtests/doogee_mix_dump`** | https://github.com/testandroidtests/doogee_mix_dump | MT6757 (`hct6757_66_n`) | Firmware dump | ★★☆☆☆ | Generic P25 partition/blob reference |
| **`DroidDumps/oukitel_wp5000_dump`** | https://github.com/DroidDumps/oukitel_wp5000_dump | MT6757 | Firmware dump | ★★☆☆☆ | Generic MT6757 reference |
| **`N00bTree/android_device_oukitel_mix2`** | https://github.com/N00bTree/android_device_oukitel_mix2 | MT6757 (Oukitel MIX2) | TWRP/device tree | ★★☆☆☆ | Generic P25 TWRP reference |
| **`Kejlo523/android_hinoki_manifest`** | https://github.com/Kejlo523/android_hinoki_manifest | MT6757 (Sony XA1) | LineageOS manifest | ★★☆☆☆ | Shows XA1 custom ROM dependency layout |
| **`KHwang9883/MobileModels`** | https://github.com/KHwang9883/MobileModels | All Meizu SKUs | Model SKU database | ★★★☆☆ | Confirms `M792H`/`M792Q`/`M792C`/`M792M`/`M793H`/`M793Q` |
| **`gemian/gemini-linux-kernel-3.18`** | https://github.com/gemian/gemini-linux-kernel-3.18 | MT6797 (mentions MT6799 in `DrvGen.py`) | Linux 3.18 kernel | ★☆☆☆☆ | Only incidental `MT6799` config script mention |
| **XDA PRO 7 Forum** | https://xdaforums.com/c/meizu-pro-7.6881/ | PRO 7 P25 / X30 | Unlock/TWRP/Pure AOSP threads | ★★★☆☆ | Key English community archive |
| **4PDA `Meizu PRO 7 - Прошивки`** | *(search `site:4pda.to Meizu PRO 7 Прошивки`)* | PRO 7 P25 / X30 | Unlock cmd, preloader, unbrick | ★★★★☆ | Best real-world `mtkclient` unlock command & brick reports |

---

## 7. Actionable Verdict for HakiOS / XNU Bring-Up

1. **Pick `PRO 7 Standard` (`M792H` / `MT6757CD` / Helio P25), NOT `MT6799`:** Every single open-source signal favors MT6757 — real 4.4 trees, active mainline Linux 6.18 (`bengris32`), Mali-T880 (vs closed PowerVR GT7400), eMMC (vs UFS), proven `mtkclient` unlock (`preloader_mz6757_66_92l_n.bin`), and `kaeru` LK patching.
2. **Immediate next steps (if acquiring/testing a PRO 7 Standard):**
   - Confirm `hwcode` (`0x551`) via `mtkclient` before touching any partition.
   - Take a complete raw backup (`preloader`, `EMMC_BOOT_1`, `proinfo`, `nvram`, `nvdata`, `seccfg`, `lk`, `lk2`, `boot`, `recovery`, `tee1`, `tee2`, GPT).
   - Extract DTB & kernel symbols from the dumped `boot.img` to identify the exact **primary AMOLED panel IC**, **rear 1.9" AMOLED IC/bus**, and **mTouch fingerprint IC**.
   - Clone `mediatek-android-development/android_kernel_mediatek_mt6757CD-4.4`, `SonyMTKDev/android_kernel_sony_mt6757`, and `meizuosc/m685` **on the build VM** (never locally) to verify driver completeness for `mt_usb`, `msdc`, `imx386`, and `mt6355`.

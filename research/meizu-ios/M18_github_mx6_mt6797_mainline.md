# M18 — GitHub, Mainline Linux (`mt6797`), EDK2/U-Boot & `lab-host` `remeizu*` Audit (MX6 / M5c / U10 / U20 / PRO 6 / PRO 7)

Date: 2026-12-21  
Scope: Read-only audit of upstream `torvalds/linux` master & Linux `6.18.54` (`/srv/forge/android/linux-remeizu`), GitHub (`ReMeizu`, `meizuosc`, community MT6797/MT6757/MT6799 repos), postmarketOS / U-Boot / EDK2 / `mtkclient`, and Vlad's `lab-host` repositories (`/work/lab/remeizu*`, `/srv/forge/android/meizu-fleet`, `/srv/forge/android/meizu_mx6_m95`).

> **Note on verification methodology:** Initial web search snippets falsely claimed `mt6797.dtsi` is absent from upstream Linux. All mainline findings below were verified directly against `api.github.com/repos/torvalds/linux`, `raw.githubusercontent.com/torvalds/linux/master`, and `git grep -l -i` inside `/srv/forge/android/linux-remeizu` (Linux `6.18.54`). All secrets and device serial numbers are intentionally omitted.

---

## 1. Mainline Linux Upstream Verification: `mt6797` vs `mt6757` vs `mt6799`

### 1.1 `arch/arm64/boot/dts/mediatek/` (verified on `torvalds/linux` master & Linux `6.18.54`)

Upstream `mt67xx` DTS files present:
- `mt6755.dtsi`, `mt6755-evb.dts`
- `mt6779.dtsi`, `mt6779-evb.dts`
- `mt6795.dtsi`, `mt6795-evb.dts`, `mt6795-sony-xperia-m5.dts`
- **`mt6797.dtsi`** (473 lines), **`mt6797-evb.dts`** (31 lines), **`mt6797-x20-dev.dts`** (85 lines)
- **`mt6757*`**: **NONE (0 files)**
- **`mt6799*`**: **NONE (0 files)**

### 1.2 Complete Mainline `mt6797` File Inventory (`git grep -l -i mt6797` on Linux `6.18.54`)

| Subsystem | Upstream Files | Exact Compatible Strings / Notes |
| --- | --- | --- |
| **DTS** | `arch/arm64/boot/dts/mediatek/{Makefile,mt6797.dtsi,mt6797-evb.dts,mt6797-x20-dev.dts}` | `mediatek,mt6797`, `mediatek,mt6797-evb`, `archermind,mt6797-x20-dev` |
| **Clocks** | `drivers/clk/mediatek/clk-mt6797.c` (713L), `clk-mt6797-mm.c` (105L), `clk-mt6797-img.c` (55L), `clk-mt6797-vdec.c` (66L), `clk-mt6797-venc.c` (57L), `include/dt-bindings/clock/mt6797-clk.h` | `mediatek,mt6797-topckgen`, `mediatek,mt6797-infracfg`, `mediatek,mt6797-apmixedsys`, `mediatek,mt6797-imgsys`, `mediatek,mt6797-vdecsys`, `mediatek,mt6797-vencsys` |
| **MMSYS** | `drivers/soc/mediatek/mtk-mmsys.c` (498L) | `mediatek,mt6797-mmsys` -> `.clk_driver = "clk-mt6797-mm"` |
| **Pinctrl** | `drivers/pinctrl/mediatek/pinctrl-mt6797.c` (81L), `pinctrl-mtk-mt6797.h` (2429L), `include/dt-bindings/pinctrl/mt6797-pinfunc.h` | `mediatek,mt6797-pinctrl` (262 pins: GPIO 0..261, `mode@0x300`, `dir@0x0`, `di@0x200`, `do@0x100`, stride `0x10`) |
| **Power Domains (SCPSYS)** | `drivers/pmdomain/mediatek/mtk-scpsys.c` (1152L), `include/dt-bindings/power/mt6797-power.h` | `mediatek,mt6797-scpsys`; `SPM_PWR_STATUS_MT6797 = 0x0180`, `SPM_PWR_STATUS_2ND_MT6797 = 0x0184`. Implements 7 domains in `scp_domain_data_mt6797[]` (`VDEC`, `VENC`, `ISP`, `MM`, `AUDIO`, `MFG_ASYNC`, `MJC`); binding header defines IDs `0..11` (also `MFG`, `MFG_CORE0..3`, which need patching for Panfrost GPU power-up). |
| **PMIC Wrapper** | `drivers/soc/mediatek/mtk-pmic-wrap.c` (2617L) | `mediatek,mt6797-pwrap` (`PWRAP_MT6797`, `mt6797_regs[]`) + slave `mediatek,mt6351` (`PMIC_MT6351`, `mt6351_regs[]`) |
| **Audio (ALSA ASoC)** | `sound/soc/mediatek/mt6797/{mt6797-afe-pcm.c,mt6797-afe-clk.{c,h},mt6797-afe-common.h,mt6797-dai-adda.c,mt6797-dai-hostless.c,mt6797-dai-pcm.c,mt6797-interconnection.h,mt6797-mt6351.c,mt6797-reg.h}` | `mediatek,mt6797-audio`, `mediatek,mt6797-mt6351-sound` (MT6351 codec machine driver) |
| **DT Bindings Docs** | `mediatek,{mmsys,apmixedsys,infracfg,syscon,topckgen,pwrap,uart,mtk-wdt}.yaml`, `arm/mediatek.yaml`, `i2c-mt65xx.yaml`, `mt6577-sysirq.yaml`, `mt6779-pinctrl.yaml`, `scpsys.txt`, `mt6797-afe-pcm.txt`, `mt6797-mt6351.txt` | Upstream schema bindings exist for core blocks |

**Important accuracy check on drivers WITHOUT dedicated `mt6797` entries in upstream `torvalds/linux` master:**
- `drivers/mmc/host/mtk-sd.c`: **NO** `mediatek,mt6797-mmc` yet (closest is `mediatek,mt6795-mmc`). Vlad's `lab-host` MX6 wave patch adds an explicit MT6797 variant (`12-bit CKDIV` / `PAD_TUNE0`).
- `drivers/watchdog/mtk_wdt.c`: **NO** `mt6797_data` / `mt6797-wdt` entry — uses generic fallback `mediatek,mt6589-wdt` in `mt6797.dtsi` (whereas `mt6795-wdt` exists).
- `drivers/gpu/drm/mediatek/mtk_drm_drv.c`: **NO** `mt6797` compatible strings (only `mt2701/2712/7623/8167/8173/8183/8186/8188/8192/8195/8365`). Out-of-tree MT6797 DRM/DSI patches live in `ixoo/gemini-pda-mainline`, `miromraz/gemini-pda-linux`, and `TechGigant/linux-nikel`.
- `drivers/gpu/drm/panfrost/`: No SoC-specific `mt6797` string required in `panfrost_drv.c`; Mali-T880 works via generic Midgard/Panfrost once `MFG` / `MFG_CORE0..3` power domains and clocks are wired (demonstrated working in `miromraz/gemini-pda-linux` and `TechGigant/nikel`).
- `drivers/tty/serial/8250/8250_mtk.c`, `drivers/i2c/busses/i2c-mt65xx.c`, `drivers/irqchip/irq-mtk-sysirq.c`, `drivers/iio/adc/mt6577_auxadc.c`: **NO** `mt6797`-specific code; rely on `mediatek,mt6577-*` fallbacks.
- `drivers/mfd/mt6397-core.c`, `drivers/rtc/rtc-mt6397.c`, `drivers/input/keyboard/mtk-pmic-keys.c`: **NO** `mt6351`/`mt6797` matches yet in upstream (Vlad's `lab-host` MX6 wave tracks adding MT6351 support).
- `drivers/dma/mediatek/mtk-uart-apdma.c`, `drivers/iommu/mtk_iommu.c`, `drivers/nvmem/mtk-efuse.c`, `drivers/usb/mtu3/mtu3_core.c`, `drivers/usb/musb/mediatek.c`, `drivers/spi/spi-mt65xx.c`, `drivers/pwm/pwm-mediatek.c`, `drivers/thermal/mediatek/auxadc_thermal.c`: **NO** `mt6797` hits.
- **`mt6757` and `mt6799` in upstream Linux `6.18.54`**: **`git grep -l -i mt6757` = 0 files; `git grep -l -i mt6799` = 0 files** across `arch/arm64/boot/dts/mediatek/`, `drivers/`, `sound/`, `include/dt-bindings/`, and `Documentation/devicetree/bindings/`.

### 1.3 Exact Upstream `mt6797.dtsi` Register Map (verified verbatim)

| Node | Compatible | Base Address(es) | Size | IRQ / Notes |
| --- | --- | --- | --- | --- |
| CPUs | `arm,cortex-a53` (×8: `0x000..0x003`, `0x100..0x103`), `arm,cortex-a72` (×2: `0x200..0x201`) | — | — | `psci-0.2` via `smc`; 26 MHz fixed osc |
| `timer` | `arm,armv8-timer` | — | — | PPI 13, 14, 11, 10 (level low) |
| `topckgen` | `mediatek,mt6797-topckgen` | `0x10000000` | `0x1000` | `#clock-cells = <1>` |
| `infrasys` | `mediatek,mt6797-infracfg`, `syscon` | `0x10001000` | `0x1000` | `#clock-cells = <1>` |
| `pio` | `mediatek,mt6797-pinctrl` | `0x10005000` (`gpio`), `0x10002000` (`iocfgl`), `0x10002400` (`iocfgb`), `0x10002800` (`iocfgr`), `0x10002C00` (`iocfgt`) | `0x1000`, `0x400`×4 | EVB UART0: GPIO234/235; X20-dev UART1: GPIO232/233. Note MX6 uses UART GPIO97/98! |
| `scpsys` | `mediatek,mt6797-scpsys` | `0x10006000` | `0x1000` | `SPM_PWR_STATUS` `0x180`, `2ND` `0x184` |
| `watchdog` | `mediatek,mt6797-wdt`, `mediatek,mt6589-wdt` | `0x10007000` | `0x100` | Matches `mtkclient` WDT |
| `apmixedsys` | `mediatek,mt6797-apmixedsys` | `0x1000c000` | `0x1000` | `#clock-cells = <1>` |
| `sysirq` | `mediatek,mt6797-sysirq`, `mediatek,mt6577-sysirq` | `0x10220620` (`0x20`), `0x10220690` (`0x10`) | — | Note upstream DTS node name typo `@10200620` vs `reg` `0x10220620` |
| `uart0..3` | `mediatek,mt6797-uart`, `mediatek,mt6577-uart` | `0x11002000`, `0x11003000`, `0x11004000`, `0x11005000` | `0x400` ea | GIC SPI `91, 92, 93, 94` |
| `i2c0,1,8,9,6,7,4,2,3,5` | `mediatek,mt6797-i2c`, `mediatek,mt6577-i2c` | `0x11007000` (`i2c0`, DMA `0x11000100`, SPI 84), `0x11008000` (`i2c1`, DMA `0x11000180`, SPI 85), `0x11009000` (`i2c8`, DMA `0x11000200`, SPI 86), `0x1100d000` (`i2c9`, DMA `0x11000280`, SPI 87), `0x1100e000` (`i2c6`, DMA `0x11000500`, SPI 88), `0x11010000` (`i2c7`, DMA `0x11000580`, SPI 89), `0x11011000` (`i2c4`, DMA `0x11000300`, SPI 90), `0x11013000` (`i2c2`, DMA `0x11000400`, SPI 95), `0x11014000` (`i2c3`, DMA `0x11000480`, SPI 96), `0x1101c000` (`i2c5`, DMA `0x11000380`, SPI 83) | `0x1000` / `0x80` | `clock-div = <10>` |
| `mmsys` | `mediatek,mt6797-mmsys`, `syscon` | `0x14000000` | `0x1000` | `#clock-cells = <1>` |
| `imgsys` | `mediatek,mt6797-imgsys`, `syscon` | `0x15000000` | `0x1000` | `#clock-cells = <1>` |
| `vdecsys` | `mediatek,mt6797-vdecsys`, `syscon` | `0x16000000` | `0x10000` | `#clock-cells = <1>` |
| `vencsys` | `mediatek,mt6797-vencsys`, `syscon` | `0x17000000` | `0x1000` | `#clock-cells = <1>` |
| `gic` | `arm,gic-v3` | `0x19000000` (`GICD`, `0x10000`), `0x19200000` (`GICR`, `0x200000`), `0x10240000` (`GICC`, `0x2000`) | — | PPI 9 (level high) |
| DRAM (EVB / X20-dev) | — | `0x40000000` | `0x1e800000` (EVB) / `0x80000000` (X20-dev) | — |
| MSDC0 (from MX6 stock, not yet in upstream DTS) | `mtk-msdc.0` | `0x11230000` | — | Verified in `DEVICE_FACTS.md` |

---

## 2. GitHub Repository Sweep

### 2.1 Meizu MX6 (`m95` / `m685`, `MT6797`)

| Repo | Status / Activity | What It Has |
| --- | --- | --- |
| `meizuosc/m685` | Official Meizu (★16, 2016-08) | Official Linux 3.18 kernel source (`mx6_defconfig`) |
| `ReMeizu/android_device_meizu_m95` | Vlad's org (2026-12-12) | LineageOS 20.0 device tree for MX6 (`m95`/`m685`, 3.18 `m95_defconfig`, SELinux enforcing; display/touch/LTE/VoLTE/Wi-Fi/sensors working) |
| `ReMeizu/android_vendor_meizu_m95` | Vlad's org (2026-12-12) | Proprietary vendor blobs & firmware for MX6 |
| `ReMeizu/android_kernel_meizu_m95` | Vlad's org (2026-10-17) | Linux 3.18 kernel for MX6 |
| `ReMeizu/android_hardware_ril` | Vlad's org (2026-12-12) | LOS 20 RIL with legacy MTK support for MX6 |
| `ReMeizu/android_device_meizu_a15` | Vlad's org (2026-12-20) | Experimental LOS 22.2 profiles for 10 Meizu boards incl. `m95/` (`common/platforms/mt6797.mk`, prebuilt 6.18) |
| `momo54181/android_device_meizu_MX6` | Community (2025-07-14) | TWRP device tree for Meizu MX6 |
| `transaero21/recovery_device_meizu_M95` | Community (2020-09-04) | TWRP/recovery device tree for Meizu MX6 (`M95`) |
| `8osm/android_kernel_xiaomi_nikel` | Community (2021-01-31) | Experimental nikel kernel ported from Meizu MX6 (marked not working) |
| `tierensiji/helio-x20-interactive-sched-2.5` | Community (2022-12-28) | Helio X20 scheduler tuning (MX6, PRO 6, Redmi Note 4) |

*(No upstream `LineageOS` official MX6 tree or `postmarketOS` `pmaports` entry exists.)*

### 2.2 Other MediaTek & Exynos Meizu Phones

- **Meizu M5c (`MT6737M`)**: `ReMeizu/android_device_meizu_m5c` (2026-12-20), `ReMeizu/android_kernel_meizu_m5c` (**Linux 4.9**, 2026-12-09), `ReMeizu/android_vendor_meizu_m5c` (2026-11-28), `XRedCubeX/android_kernel_meizu_m5c-old` (3.18.19), `XRedCubeX/twrp_meizu_m5c`, `Dekompilyator/twrp_meizu_m5c`, `Dekompilyator/android_device_meizu_m5c` (LOS 14.1).
- **Meizu U10 (`MT6750`) / U20 (`MT6755`)**: ZERO public GitHub repos from third parties (`meizu u10` search returned 0; `meizuosc` never published U10/U20/M5c/PRO 6/PRO 7). Covered inside Vlad's `ReMeizu/android_device_meizu_a15` (`u10/`), `ReMeizu/remeizu-releases` (`u20-lineage-16.0-20261005`), and locally on `lab-host` (see §3).
- **Meizu M3X (`m3x` / `M682Q`, `MT6757`)**: `waitlex/m3x-rom` (2026-12-21) — LineageOS 17.1 bring-up using Xperia XA1 `mt6757-common` fork + extracted blobs (unbuilt/unbooted).
- **Meizu PRO 6 / PRO 6s (`MT6797T`)**: ZERO public kernel/TWRP/LineageOS repos on GitHub (only `cpuinfo` logs and `PutinVladimir/ChangeIdMeizu`).
- **Meizu PRO 6 Plus (`m96`, Exynos 8890)**: ZERO public kernel/TWRP/LineageOS/postmarketOS repos on GitHub (all Exynos 8890 community repos target Samsung `universal8890`/`herolte`/`hero2lte`).
- **Meizu PRO 7 Standard (`M1792L`, `MT6757CD`)**: `ReMeizu/remeizu-releases` tag `pro7s-lineage-20.0-20261219` (published firmware); no public mainline `mt6757` repos beyond Vlad's local `lab-host` K6.18 patchset.
- **Meizu M3 Note / M6 / M6T / M5s / M2 Note (`meizuosc` + `ReMeizu`)**: `meizuosc/{m571,m681,m681-intl,mx5,m75,m576,m462,m463,m35x,mblu2,m9,m03x,m040}`, `ReMeizu/{android_device_meizu_m681,l681,m3note,m6,m6t,m5s,m2note}`, `ReMeizu/android_kernel_meizu_{l681,m6,m5s,mt6755}`, `ReMeizu/linux-remeizu` (Linux 6.18).
- **Note (Qcom bonus in `ReMeizu` & GitHub)**: `ReMeizu/meizu-m1721-pmaports` (M6 Note MSM8953), `524854300/UniXNU-16T` (Meizu 16T `m928q` SM8150 XNU/iOS bringup, pushed 2026-12-21!).

### 2.3 Active Community `MT6797` Mainline, Bootloader, TF-A, U-Boot & EDK2 Ecosystem

This ecosystem is **DRAMATICALLY** further ahead for `MT6797` than for `MT6757` or `MT6799`:

| Repo | Updated | What It Demonstrates |
| --- | --- | --- |
| `ixoo/gemini-pda-mainline` (★12) | 2026-12-20 | Upstream-first mainline Linux enablement for Gemini PDA (`MT6797`/`MT6797X`) |
| `miromraz/gemini-pda-linux` | 2026-12-20 | Running **`7.1.3-mt6797-next75`** Debian: **Display + touch + Panfrost OpenGL ES + 10 CPUs + eMMC HS200 + USB NCM + charging + suspend-to-idle + sensors + H.264 decode** working (BLE/Wi-Fi partial; cameras/cellular/GPS unavailable) |
| `miromraz/u-boot` (★1) | 2026-12-19 | U-Boot port for Planet Gemini PDA (`MT6797`, cross-compiled candidate) |
| `ixoo/gemini-pda-arch` / `ixoo/gemini-pda-qemu` | 2026-12-21 / 12-17 | Arch Linux ARM builder + QEMU machine for Gemini PDA (`MT6797`) |
| `TechGigant/linux-nikel` + `TechGigant/nikel` | 2026-12-06 / 12-08 | **Mainline Linux `v7.4-rc5`** running **LineageOS 24.0 (Android 17)** on Redmi Note 4 MTK (`nikel`, `MT6797`): Display, **Panfrost OpenGL ES**, touch, Wi-Fi, BT, cameras, audio, sensors, charging, suspend all working! (cellular/GPS/FP/video codecs unsupported) |
| `nickfox-taterli/mt6797-tf-a` | 2026-11-03 | X20 96Board Trusted Firmware-A (TF-A) |
| `nickfox-taterli/mt6797-u-boot` | 2026-11-03 | Mainline U-Boot port to MT6797 |
| `nickfox-taterli/mt6797-linux-6.18.51` | 2026-11-03 | MT6797 Linux `6.18.51` porting kernel |
| `nickfox-taterli/mt6797-lk` / `mt6797-preloader` | 2026-10-30 | Official X20 96Board LK & Preloader sources |
| `qwqqq6/leeco-x620-linux` | 2026-10-17 | Alpine Linux + Phosh on LeEco X620 (`MT6797`, vendor 3.18 kernel) |
| `cooollawf/mt6797_mainline` (★1) | 2025-03-03 | Early MT6797 mainline tree |
| `littlekernel/lk` | upstream | `platform/mediatek/mt6797/uart.c` present |
| `linux-mediatek/edk2-mtk` / `edk2-porting` | community | Focuses on newer MT6765/MT6785/MT6789; **no dedicated MT6797/MT6757/MT6799 EDK2 UEFI port** found |
| `lk2nd` | Qualcomm-only | Not applicable to MediaTek (MTK uses LK / Kaeru-patched LK / U-Boot) |
| `postmarketOS/pmaports` | upstream | No maintained MT6797/MT6757/MT6799 `pmaports` package; postmarketOS wiki notes MT6797 BROM dumping & `mtkclient` support |

### 2.4 `bkerler/mtkclient` BROM Support (verified in `/work/lab/mtkclient/mtkclient/config/brom_config.py`)

All three SoCs have confirmed `XFLASH` DA mode configs and 600–612B payload binaries in `mtkclient/payloads/`:

| SoC | `hwcode` / `dacode` | `watchdog` | `uart` | `brom_payload_addr` | `da_payload_addr` | `efuse_addr` | Payload |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **MT6797** (Helio X20/X23/X25/X27) | `0x279` / `0x6797` | `0x10007000` | `0x11002000` | `0x100A00` | `0x201000` | `0x10206000` | `mt6797_payload.bin` (600B) |
| **MT6757/D** (Helio P20/P25) | `0x551` / `0x6757` | `0x10007000` | `0x11002000` | `0x100A00` | `0x201000` | `0x10206000` | `mt6757_payload.bin` (600B) |
| **MT6799** (Helio X30/X35) | *(line <1640)* / `0x6799` | `0x10211000` | `0x11020000` | `0x100A00` | `0x201000` | `0x11F10000` | `mt6799_payload.bin` (612B) |

*(MT6737 & MT6755 also have `mt6737_payload.bin` and `mt6755_payload.bin`.)*

---

## 3. Vlad's `lab-host` Existing Assets (`remeizu*` & `/srv/forge/android/meizu-fleet`)

`lab-host` already hosts massive prior engineering work across ALL these devices:

- **`/work/lab/remeizu-thorium`** (+ 6 worktrees: `board-handoff`, `m3note-profiles`, `m3note-rom`, `ota-identifiers`, `u10-u20-native-hal`, `mx6-a13-ota-boot-write-oct09`):
  - Device trees under `device/meizu/{l681,m1note,m3note,m3s,m5,m5note,m681,m6t,meizu_m6,mt6755-common,u10,u20}`.
  - `planning/fleet.json` defines 6 families all targeting `ReMeizu/linux-remeizu@remeizu-6.18` (`v6.18.54`): `mt6750-mt6755`, `mt6735-mt6737`, `mt6753`, `mt6752`, `mt6797`, `msm8953`.
  - **WMT work (M3 Note / U10 / U20):** `remeizu-thorium-m3note-rom` commit `7169579` ("M681 WMT starts once after NVRAM, Wi-Fi HAL waits for CONSYS"). `designs/U10_WIFI_WMT_20261010.md` root-caused U10 `6620_launcher` failing on `/dev/stpwmt` (`EACCES`, missing `ueventd.mt6755.rc` rules). Plus `forge-work/u10-u20-wmt-config-native-oct09` & `u10-wmt-lifetime-oct09`.
- **`/srv/forge/android/linux-remeizu`** (Linux `6.18.54` + MT6735/MT6755 pinctrl commits) + isolated wave worktrees:
  - **`linux-remeizu-mx6-20261008`** (`mainline/device-wave-20261008/mx6/`): MX6 DTS (`UART` on GPIO97/98, eMMC GPIO114..125), `mtk-sd.c` MT6797 variant, MT6797 AFE wiring, `mt6351` audit, `mt6797-eint` & pad audits, `mt6797-reset.patch`, `mx6-mainline-6.18-oct08.bundle`.
  - **`linux-remeizu-m5c-oct08`** (`mainline/device-wave-20261008/m5c/`): `mt6737m.dtsi`, exact MT6735/M PWRAP + MT6328 tables, regulator & MMC host patches (`1ebc6f2ed`).
  - **`linux-remeizu-u10-oct08`** (`mainline/device-wave-20261008/u10/`): U10/MT6750 DTS + EINT limits fix (160 EINTs, 16 debounce counters) + watchdog/cpuxgpt audit (`da2c3cce7`).
- **`/srv/forge/android/meizu-fleet/designs/` (Dec 20, 2026!)**:
  - **`A15_CONNSYS_PM_DOMAIN_FIX.md`**: Patch 0001 adds `MT6755_POWER_DOMAIN_CONN` (ID 3) and **`MT6797_POWER_DOMAIN_CONN` (ID 12)** + `TOPRGU` reset bit 12; Patch 0002 fixes `connsys_hw.c` register windows/PM/EMI remap for **MT6735, MT6755, and MT6797**!
  - **`PRO7S_K618_UNIFIED_KERNEL_BUILD.md`** (`+ PRO7S_K618_{PINCTRL_SCPSYS_CLK,PMIC_MT6355_RT5081,DISPLAY_SUBDISP_TOUCH,AUDIO_HIFI_SMARTPA,CONNSYS_MODEM_USB_MSDC,DUALCAM_V4L2}.md`): **43-patch stacked offline Linux `6.18.54` kernel build** for **Meizu PRO 7 Standard (`M1792L` / `MT6757CD`)** — compiles cleanly (`mt6757cd-meizu-pro7s-full.dtb`, 14 subsystems, `100/100` config `=y`, `12.26 MiB` `Image.gz-dtb`), **`hardware_tested: false`**. Includes `meizu-pro7s-lk` `simpledrm` hook, Samsung D53G + RM67162 sub-display, MT6355/RT5081, CS43130/TFA9891, CONNSYS/ECCCI/MSDC0/SSUSB, IMX386 dual-cam.
- **`/srv/forge/android/meizu_mx6_m95/`**: Complete MX6 ground-truth folder (`DEVICE_FACTS.md` confirming **Kaeru**-patched LK bootloader accepting unsigned `boot`/`recovery` images, plain `ANDROID!` boot header v0, no MTK 512B header, base `0x40078000`, `mmcblk0` only, no `vendor` partition, plus `A11_BRINGUP_STATE.md`, `BPF_BACKPORT_3.18.md`, `FLYME13_KERNEL_PLAN.md`).
- **`/work/lab/m5c-flash-kit/`**: M5c BROM flashing kit (`mtkclient` `w boot`/`w recovery`, notes fastboot doesn't write and preloader handshake fails — BROM `0e8d:0003` required).
- **`/work/lab/remeizu-unlocker/`**: Unlocker scripts (`gui_unlocker.py`, `unlock.{sh,cmd}`).

---

## 4. Comparison: `MX6 (MT6797)` vs `PRO 7 Standard (MT6757CD)` vs `PRO 7 Plus (MT6799)` (Open-Source Documentation & Mainline Quality)

| Criterion | **Meizu MX6 (`m95`/`m685`, `MT6797`)** | **PRO 7 Standard (`M1792L`, `MT6757CD`)** | **PRO 7 Plus (`MT6799`)** |
| --- | --- | --- | --- |
| **Upstream Linux mainline (`torvalds/linux` / `6.18.54`)** | **YES — BEST.** `mt6797.dtsi` + 2 board DTS, `clk-mt6797*.c`, `pinctrl-mt6797.c`, `mtk-scpsys.c`, `mtk-pmic-wrap.c` (`+mt6351`), `mtk-mmsys.c`, full `sound/soc/mediatek/mt6797/` ALSA ASoC | **NONE** (0 files in upstream Linux) | **NONE** (0 files in upstream Linux) |
| **Active 3rd-party mainline Linux ports** | **YES — Multiple live ports on Linux 7.1–7.4:** Gemini PDA (`ixoo`, `miromraz`), Redmi Note 4 `nikel` (`TechGigant/linux-nikel` v7.4-rc5 + Android 17), X20 96Board (`nickfox-taterli` 6.18.51) | **None** (community only has 4.4 vendor trees like `LCM-MTK` & unbuilt `waitlex/m3x-rom` LOS 17.1) | **None** |
| **GPU open-source driver** | **Mali-T880 — Panfrost working in mainline** on MT6797 (Gemini PDA & `nikel`) | Mali-T880 MP2 — Panfrost quirk only in Vlad's offline K6.18 patch (`hardware_tested: false`) | **PowerVR GT7400 Plus** — no mainline open-source driver |
| **Open-source bootloader / TF-A / U-Boot** | **Best:** `nickfox-taterli/mt6797-{tf-a,u-boot,lk,preloader}`, `miromraz/u-boot`, `littlekernel/lk` `mt6797/uart.c`, **Kaeru** LK patch verified on MX6 | Stock LK only (no TF-A/U-Boot port) | Stock LK only |
| **EDK2 UEFI** | None | None | None |
| **`mtkclient` BROM support** | Yes (`0x279`, `mt6797_payload.bin`) | Yes (`0x551`, `mt6757_payload.bin`) | Yes (`0x6799`, `mt6799_payload.bin`) |
| **Official Meizu kernel source** | **Yes** (`meizuosc/m685`, 3.18) + `ReMeizu/android_{device,vendor,kernel}_meizu_m95` | No official `meizuosc` repo (Vlad has local LOS20 kernel & `pro7s` captures on `lab-host`) | No official `meizuosc` repo |
| **Vlad's own `lab-host` K6.18 work** | MX6 wave DTS/MMC/AFE/EINT/reset/MT6351 + `MT6797_POWER_DOMAIN_CONN` CONNSYS patches (unbooted) | **Biggest local offline patchset:** 43-patch stacked K6.18.54 build (`14` subsystems, compiles cleanly, **`hardware_tested: false`**) | None |
| **Overall Open-Source / Mainline Winner** | **#1 by a landslide** (upstream mainline + live Panfrost/display/CPU ports + TF-A/U-Boot + official kernel + Kaeru LK) | **#2** (zero upstream, but Vlad already built a comprehensive offline 43-patch K6.18 stack + Mali-T880) | **#3 (Dead last)** (zero upstream, zero community, PowerVR GPU) |

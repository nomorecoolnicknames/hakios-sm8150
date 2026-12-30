# M13 — MediaTek Connsys / WMT / MT6631 / MT6632 Wi-Fi, Bluetooth, GPS & FM Research

**Scope:** Read-only research for Meizu **MX6 (`MT6797`)**, **PRO 7 Standard (`pro7s`, `M1792`, `MT6757CD`)**, and **PRO 7 Plus (`pro7p`, `M1793`, `MT6799`)**.
**Sources:** Vlad's real stock dumps, kernel trees, and `remeizu-thorium` worktrees on `lab-host` (read-only), local `brawl2` WCN3990 sources & fork survey, plus web/GitHub/postmarketOS documentation. Zero secrets included.

---

## Executive Summary

1. **The three Meizu MTK devices do NOT share the same Wi-Fi/RF combo hardware or WLAN driver generation.** Verified directly from `lab-host` stock dumps & kernel trees:
   - **MX6 (`MT6797`)**: integrated `CONSYS_6797` + external RF die **`MT6631`** + **`wlan/gen3`** (`ahb_sdioLike`).
   - **PRO 7 Standard (`pro7s`, `MT6757CD`)**: integrated `CONSYS_6757` + RF die **`MT6625L` (`MT6625_FM`)** + **`wlan/gen2`** (`hif/ahb`) + **`WIFI_RAM_CODE_6755`** (NOT `MT6631`, NOT `MT6632`, and NOT `MT6371P` which parts sites mislabel as a Wi-Fi IC).
   - **PRO 7 Plus (`pro7p`, `M1793`, `MT6799`)**: schematic reference cites discrete combo chip **`MT6632`** (NOT integrated `CONSYS`), alongside `MT6335`/`MT6337` PMICs and `MT6179` cellular RF (unverified on a live dump).
2. **Mainline Linux & HakiOS status:** There is **no** mainline Linux driver (`mt76`/`btmtk`/`btmtkuart` do not support `MT6631`, `MT6632`, `CONSYS_6797`, or `CONSYS_6757`), and **no** existing XNU/HakiOS driver for MediaTek Connsys WMT/Wi-Fi. The closest community work (`evilMyQueen/linux-mt6765` + SilexOS patches) forward-ports MediaTek's monolithic vendor CONNAC1/`gen4m` Linux driver, not a clean-room spec.
3. **Bluetooth is much easier than Wi-Fi:** On `CONSYS_6797` and `CONSYS_6757`, `/dev/stpbt` carries **standard Bluetooth HCI H4 packets** (`0x01`/`0x02`/`0x03`/`0x04`) verbatim over MediaTek's **STP** multiplexer on top of the internal **BTIF** serial/APDMA bus. Getting BT alone working on XNU is feasible (~2.5–4.5k LOC).
4. **GPS is blocked on closed-source userspace:** The kernel driver (`stp_chrdev_gps`, 2,180 LOC) is a thin raw pipe over STP `GPS_TASK_INDX`; all GNSS decoding/PVT/NMEA lives in proprietary Android daemon `mnld`.
5. **Compared to Qualcomm WCN3990 (`vayu_wifi*.c` + `vayu_bt.c` = 20,626 LOC, already working on SM8150 & directly reusable on SDM845 Meizu 16th):** Porting Connsys Wi-Fi + BT to XNU is a **greenfield ~10–20k LOC** effort across **three divergent hardware stacks** with zero upstream reference, vs **near-zero** new driver work for WCN3990 on Meizu 16th.

---

## 1. Exact Connsys / Combo Chip Matrix

| Device | SoC | Digital / MCU Block | RF / Combo IC | WLAN Driver | HIF Bus | Key Firmware Files | Verification |
|---|---|---|---|---|---|---|---|
| **Meizu MX6** (`m95` / `m685`) | **MT6797** (Helio X20) | Integrated `CONSYS_6797` | **`MT6631`** (A-die; `tx_support = 0` on FM) | **`wlan/gen3`** (167,448 LOC) | `ahb_sdioLike` (MMIO SDIO-like + GDMA/PDMA) | `WIFI_RAM_CODE_6797`, `ROMv2_lm_patch_*`, `WMT_SOC.cfg`, `mt6631_fm_v1_patch.bin`, `mt6631_fm_v1_coeff.bin` | **FACT** — `lab-host:/srv/forge/android/meizu_mx6_m95/{COMPONENT_STATUS.md,GRAND_PLAN_2026-09-11.md,HANDOFF_NEXT_REVIEW.md}` + `pro7s` `wlan/Makefile` |
| **Meizu PRO 7 Standard** (`pro7s` / `M1792`) | **MT6757CD** (Helio P25) | Integrated `CONSYS_6757` (`mediatek,mt6757-consys`) | **`MT6625L`** (`CONFIG_MTK_FM_CHIP="MT6625_FM"`, `aDieChipid == 0x6625`) | **`wlan/gen2`** (163,045 LOC) | `hif/ahb` | `WIFI_RAM_CODE_6755` (420 KB), `ROMv2_lm_patch_1_0_hdr.bin` (167 KB), `ROMv2_lm_patch_1_1_hdr.bin` (298 KB), `WMT_SOC.cfg` (80 B) | **FACT** — `lab-host:/srv/forge/android/pro7s-stock-dump-20261130/` & `pro7s-kernel-4.4-base/` |
| **Meizu PRO 7 Plus** (`pro7p` / `M1793`) | **MT6799** (Helio X30) | External discrete IC (not `wmt_ic_soc`) | **`MT6632`** (802.11ac Wave 2, BT, GPS, FM) | `wmt_ic_6632` + vendor WLAN (`gen3`/`gen4` class) | SDIO (Wi-Fi) + UART/BTIF (STP) | `MT6632` RAM code & ROM patch | **SCHEMATIC-CITED / UNVERIFIED ON DUMP** — `eletronicabr.com` `1793.pdf` listing; no `pro7p` dump on `lab-host` |

> **Misidentification warning:** Several repair/parts websites label `MT6371P` as the Meizu PRO 7 Wi-Fi chip. `MT6371P` is a **sub-PMIC / charger / backlight / LED driver**, not a wireless chip.

### Verified PRO 7 Standard (`pro7s`, `MT6757CD`) Hardware Map
Extracted from `lab-host:/srv/forge/android/pro7s-stock-dump-20261130/stock-boot-dtb.dts` and `system/vendor/firmware/WMT_SOC.cfg`:

- **`consys-reserve-memory`**: `compatible = "mediatek,consys-reserve-memory"`, `no-map`, **2 MiB (`0x200000`)**, aligned `0x200000`, `alloc-ranges = <0x40000000 .. 0xc0000000>`.
- **`consys@18070000`**: `compatible = "mediatek,mt6757-consys"`, regions:
  - `0x18070000` (size `0x200`) — CONSYS MCU / TOP
  - `0x10007000` (size `0x100`) — TOPRGU
  - `0x10000000` (size `0x2000`) — TOPCKGEN
  - `0x10006000` (size `0x1000`) — SPM
  - IRQs: `0x10a` (266) and `0x10c` (268), level-low (`0x08`); clock `"conn"`.
- **`wifi@180f0000`**: `compatible = "mediatek,wifi"`, `reg = <0x180f0000 0x5c>`, IRQ `0x10b` (267) level-low (`0x08`), clock `"wifi-dma"`.
- **`btif@1100c000`**: IRQ `0x70`, clocks `"btifc"`, `"apdmac"`; **`btif_tx@11000980`** (IRQ `0x60`), **`btif_rx@11000a00`** (IRQ `0x7c`).
- **PMIC regulator**: `ldo_vcn33_wifi` (on `MT6355` PMIC).
- **`WMT_SOC.cfg`** (80 bytes verbatim):
  ```ini
  coex_wmt_ant_mode=1
  wmt_gps_lna_pin=0
  wmt_gps_lna_enable=0
  co_clock_flag=1
  ```
- **`wlan/Makefile` routing** (`pro7s-kernel-4.4-base/drivers/misc/mediatek/connectivity/wlan/Makefile`):
  - `MT6630` → `gen3/`
  - `CONSYS_6797` → `gen3/` (`-D MT6797 -D CFG_SPM_WORKAROUND_FOR_HOTSPOT=0`)
  - Any other `CONSYS_%` (including `CONSYS_6757`) → **`gen2/`**
- **`pro7s` defconfig** (`tk6757_66_n1_defconfig`): `CONFIG_MTK_BTIF=y`, `CONFIG_MTK_COMBO=y`, `CONFIG_MTK_COMBO_CHIP_CONSYS_6757=y`, `CONFIG_MTK_COMBO_BT=y`, `CONFIG_MTK_COMBO_GPS=y`, `CONFIG_MTK_COMBO_WIFI=y`, `CONFIG_MTK_FM_CHIP="MT6625_FM"`.
  *(Note: `stock-boot-Image` still contains strings from `wmt_ic_6630.c` / `wmt_ic_6632.c` because `common_main` builds them all alongside `wmt_ic_soc.c`.)*

---

## 2. Existing Work: Vlad's `lab-host` `remeizu-thorium`, Mainline Linux, postmarketOS & HakiOS Forks

### A. Vlad's `lab-host` `remeizu-thorium` & MX6 Work (Android/Linux BSP Integration Only)
- **`/work/lab/remeizu-thorium-worktrees/u10-u20-wmt-config-native-oct09`**: commit `5be0fd1` (`"Install board WMT configuration at the kernel firmware path"`) adds `WMT_SOC.cfg` installation rule in `device/meizu/mt6755-common/connectivity/connectivity.mk`.
- **`/work/lab/remeizu-thorium-worktrees/u10-wmt-lifetime-oct09`**: modified `drivers/misc/mediatek/connectivity/common/common_main/core/wmt_lib.c` (56 KB; worktree `.git` points to a removed mirror, so commit history is unavailable).
- **Other related worktrees**: `u10-u20-connectivity-oct04`, `u10-u20-connectivity-registration-oct04`, `u10-u20-bt-service-loader-oct04`, `u10-u20-bt-native-address-oct04`, `u10-u20-wifi-power-state-oct05`, `mediatek-a11-wifi-offload-oct09`.
- **MX6 Android bring-up lessons (`lab-host:/srv/forge/android/meizu_mx6_m95/`)**:
  - `wmt_loader` requires SELinux permissions to trigger enumeration and create `/dev/wmtdetect`, `/dev/stpwmt` (190,0), `/dev/stpbt` (192,0), `/dev/stpgps` (191,0).
  - `stp_chrdev_bt.c` lacks `.write_iter` (plain `.write` only).
  - Chip ID mismatch trap (`HANDOFF_NEXT_REVIEW.md:3612-3627`): if `wmt_loader` reports `0x6755`, the driver requests `WIFI_RAM_CODE_6755` instead of `WIFI_RAM_CODE_6797`.
  - None of the `remeizu-thorium` patches are standalone/clean-room drivers — they configure and patch MediaTek's vendor Android kernel stack.

### B. Mainline Linux (`torvalds/linux`)
- **`mt76`**: Supports PCIe/USB/SDIO routers & PC NICs (`MT7610/12/15/63`, `MT7921/22/25/96`, `MT7981/86`). **No support** for `MT6631`, `MT6632`, `CONSYS_6797`, or `CONSYS_6757`.
- **`btmtk` / `btmtkuart`**: **No support** for `CONSYS` BTIF/STP (`MT6631`/`MT6625L`/`MT6797`/`MT6757`).
- **`mediatek,consys` DT bindings**: Power/reset bindings exist only for router SoCs (`MT7986`/`MT7981`), not mobile `conn_soc` WMT/Wi-Fi.

### C. postmarketOS & Out-of-Tree Community Ports
- **`linux-postmarketos-mediatek-mt6757`** (`bengris32`, Linux 6.18, target `sony-redwood`): Brings up `MT6355` PMIC, `mtk-mmsys`, display, Mali-T880, touch. **Wi-Fi, Bluetooth, GPS, audio, and modem remain broken/unimplemented.**
- **`MT6797` in postmarketOS** (`xiaomi-nikel`, `planet-geminipda`, `lenovo-manning`): Early/archived; no mainline connectivity.
- **`MT6799` in postmarketOS**: Practically no mainline bring-up.
- **`evilMyQueen/linux-mt6765`** (MT6765 / Redmi 9A `dandelion`, Linux 6.x/7.1) + SilexOS patch series (`0001-feat-wifi-mt6765-connac1-gen4m-linux-...patch.gz`, `0002-feat-hw-connsys-bt-gps-...patch`): Forward-ports MediaTek's vendor **CONNAC1/WMT/BTIF/gen4m** stack to modern Linux. Still a massive vendor Linux driver (and newer `connac1`/`gen4m` architecture than MX6 `gen3` / PRO 7S `gen2`).

### D. HakiOS Forks (`reports/H-forks-survey.md`)
- `KittenPro/mtk-ufs20` (MT6768 + rosemary BT/connsys): Mentions only Bluetooth userspace tweaks (`BlueTool` inside `bluetoothd`, HCI edits). **No XNU Connsys WMT / `gen2` / `gen3` Wi-Fi driver exists in any surveyed HakiOS fork.**

---

## 3. How Connsys MCU Boots & Communicates

### Step 1 — Reserved EMI & Power Sequence (`mtk_wcn_consys_hw.c`)
1. Reserve 2 MiB `no-map` physical RAM (`gConEmiPhyBase`, `gConEmiSize`) and configure EMI MPU protection.
2. Enable PMIC rails (`VCN18`, `VCN28`, `VCN33_WIFI`) and `"conn"` clock.
3. Toggle SPM `CONSYS_TOP1_PWR_CTRL_OFFSET` (`CONSYS_SPM_PWR_ON_BIT`, `CONSYS_SPM_PWR_ON_S_BIT`, clear `CONSYS_CLK_CTRL_BIT`, clear `CONSYS_SPM_PWR_ISO_S_BIT`, assert `CONSYS_SPM_PWR_RST_BIT`).
4. Clear `TOPAXI_PROT_EN_OFFSET` bus protection mask and poll `TOPAXI_PROT_STA1_OFFSET` until released.
5. Read CONSYS `hw_ver` / `fw_ver` (`0x6757`/`0x6755`/`0x6797`) and A-die chip ID (`0x6625` → `MT6625L` vs `MT6625`, or `0x6631` on MX6).

### Step 2 — BTIF + STP Multiplexer (`stp_core.c`)
- **Physical transport**:
  - On integrated `CONSYS_6757` / `CONSYS_6797`: internal **BTIF** (`0x1100c000`) + APDMA TX/RX (`0x11000980`/`0x11000a00`) — NOT an external UART.
  - On discrete `MT6632` (`pro7p`): external UART/BTIF + SDIO.
- **STP frame format** (`stp_core.c:1070-1152, 1706`):
  - Start byte: `0x80 | (txseq << 3) | txack` (checked via `(*p_data & 0x80) == 0x80`, resyncs on mismatch).
  - Multiplexes 4 logical channels via task index:
    - `WMT_TASK_INDX` — power/sleep/awake (`{0x01,0x03,0x01,0x00,0x01}` / `{0x01,0x03,0x01,0x00,0x02}`), chip ID query, ROM patch download, `FUNC_ON/OFF`.
    - `BT_TASK_INDX` — Bluetooth HCI.
    - `GPS_TASK_INDX` — GPS/GNSS raw stream.
    - `FM_TASK_INDX` — FM radio control.
  - Header length + NAK bit (`0x80` on byte 1 when NAK) + CRC/checksum trailer.
- **Firmware/patch load over STP**:
  - Download `ROMv2_lm_patch_1_{0,1}_hdr.bin` via WMT commands.
  - Apply `WMT_SOC.cfg` settings (`coex_wmt_ant_mode`, `wmt_gps_lna_pin/enable`, `co_clock_flag`).
  - Issue `WMT_FUNC_ON` for BT, GPS, FM, or Wi-Fi.

### Step 3 — Wi-Fi Host Interface (`gen2` `hif/ahb` & `gen3` `hif/ahb_sdioLike`)
- Both integrated chips expose an **MMIO register aperture at `wifi@180f0000` (`0x5c` bytes, IRQ `0x10b` level-low, clock `"wifi-dma"`)** with **SDIO-like registers** (`MCR_WCIR`, `MCR_WHISR`, `MCR_WRDR0`/`MCR_WRDR1`) driven by **APDMA/GDMA** (`ahb.c:339-841`, 8-byte alignment required for DMA byte-mode RX).
- After WMT powers on Wi-Fi, the host downloads **`WIFI_RAM_CODE_6797`** or **`WIFI_RAM_CODE_6755`** into the Wi-Fi MCU (`wlanImageSectionConfig` / `FW_DOWNLOAD` commands), then runs a FullMAC protocol exchanging MTK NIC CMD/EVENT messages and data packets over the TX/RX FIFOs.
- **Linux vendor codebase size** (measured on `lab-host:/srv/forge/android/pro7s-kernel-4.4-base/drivers/misc/mediatek/`):
  - `connectivity/` total: **531 `.c/.h` files**
  - `wlan/gen3`: **167,448 LOC**
  - `wlan/gen2`: **163,045 LOC**
  - `common/common_main`: **51,242 LOC** (`conn_soc`: **31,744 LOC**)
  - `btif`: **8,739 LOC**
  - `gps`: **2,180 LOC**

---

## 4. Bluetooth & GPS Specifics

### Bluetooth (`/dev/stpbt`, major 192) — **Standard HCI H4 over STP**
Verified directly in `pro7s-kernel-4.4-base/.../common_main/linux/stp_chrdev_bt.c`:
- Line 94: `static UINT8 HCI_EVT_HW_ERROR[] = {0x04, 0x10, 0x01, 0x00};`
- Line 204: `mtk_wcn_stp_send_data(o_buf, count, BT_TASK_INDX);`
- Line 273: `mtk_wcn_stp_receive_data(i_buf, count, BT_TASK_INDX);`
- **No proprietary BT protocol translation** above STP — standard H4 HCI frames (Cmd `0x01`, ACL `0x02`, SCO `0x03`, Event `0x04`) pass straight through. Once Connsys power-on + BTIF/APDMA + minimal STP + WMT `ROMv2` patch loader + `WMT_FUNC_ON(BT)` are ported to XNU, Bluetooth attaches cleanly to HakiOS's existing HCI/BlueTool/`bluetoothd` path.

### GPS (`/dev/stpgps`, major 191) — **Thin Pipe, Closed-Source `mnld`**
- Kernel driver (`stp_chrdev_gps`, 2,180 LOC) simply forwards bytes between `/dev/stpgps` and STP `GPS_TASK_INDX`.
- All positioning logic, ephemeris/SUPL/A-GPS, PVT solving, and NMEA generation live in the proprietary Android daemon **`mnld`** (`mtk_mnld`) and `gps.mt6757.so` / `gps.mt6797.so`.
- Native iOS `locationd` cannot use `/dev/stpgps` directly without either reverse-engineering the raw STP-GPS binary protocol or running a Linux-ABI wrapper for `mnld`.

---

## 5. Complexity Comparison: MediaTek Connsys vs Qualcomm WCN3990 (`vayu`)

| Dimension | Qualcomm **WCN3990** (`vayu` / Meizu 16th SDM845) | MediaTek **Connsys** (`MX6` / `PRO 7S` / `PRO 7 Plus`) |
|---|---|---|
| **Existing XNU code** | **20,626 LOC already written & working** (`wt-vayu-dev`: `vayu_wifi*.c/.h` = 15,124 LOC, `vayu_bt.c/.h` = 5,502 LOC) | **0 LOC** (no fork has it) |
| **Upstream Linux docs/code** | Clean mainline `ath10k_snoc`, `hci_qca`, `q6v5_mss`, `qrtr`, `glink`, `smp2p` | **None** (`mt76`/`btmtk` don't support it; only 200k+ LOC vendor code) |
| **Hardware fragmentation** | Single unified WCN3990 architecture across SM8150 & SDM845 | **3 distinct variants**: `CONSYS_6797`+`MT6631`+`gen3`, `CONSYS_6757`+`MT6625L`+`gen2`, discrete `MT6632`+SDIO |
| **Bluetooth effort (XNU)** | Reuse `vayu_bt.c` (UART HCI) | **Moderate** (~2.5–4.5k LOC: BTIF+APDMA + STP + WMT `ROMv2` loader + `FUNC_ON(BT)`) |
| **Wi-Fi effort (XNU)** | Reuse `vayu_wifi*.c` (CE + HTC + WMI + RSN) | **High** (~8–15k LOC greenfield: `hif/ahb` or `ahb_sdioLike` + GDMA + `WIFI_RAM_CODE` + MTK NIC CMD/EVT + TX/RX + RSN/Apple80211) |
| **GPS effort (XNU)** | Separate QMI LOC path | **Blocked** on proprietary userspace `mnld` |
| **Overall verdict** | **Dramatically easier (~0 effort on Meizu 16th)** | **3–5× higher greenfield cost than building WCN3990 from scratch; BT-only is the only realistic early milestone** |

---

## Key Open Questions / Next Steps (if MTK target is chosen)
1. **Verify `PRO 7 Plus (M1793, MT6799)` live dump:** Confirm whether `MT6632` is indeed on `M1793` and inspect its exact `WMT_SOC.cfg`, SDIO host, and `WIFI_RAM_CODE_6632` / `rom_patch` files.
2. **Staged bring-up order on MX6 or PRO 7S:** Start with **BT-only** (CONSYS power-on → BTIF/APDMA → minimal STP → `ROMv2` patch → `WMT_FUNC_ON(BT)` → HCI H4), which validates the entire WMT/STP foundation before investing in the 8–15k LOC `gen2`/`gen3` Wi-Fi port.
3. **Avoid duplicate work across `gen2` vs `gen3`:** Choose one primary MTK target first (`MX6` `MT6797`/`gen3` already has working LOS20 + deeper bring-up notes on `lab-host` than `PRO 7S`).

# Task P7-02 — Meizu PRO 7 (`MT6757CD`) Native `MT6625L` (`CONSYS_6757` `wlan/gen2`) Wi-Fi Driver for XNU-8796

## 1. Deliverables

All deliverables live exclusively inside `/home/vlad/brawl2/meizu-pro7-work/p7_02_pro7_wifi_mt6625l/`:

- [`mtk_pro7_wifi_logic.h`](file:///home/vlad/brawl2/meizu-pro7-work/p7_02_pro7_wifi_mt6625l/mtk_pro7_wifi_logic.h) — Pure freestanding C11 (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`) `MT6625L` (`CONSYS_6757` `wlan/gen2`) driver logic, register map, CONSYS power-on/EMI remap, WMT `FUNC_CTRL(WIFI=3)`, Driver-Own/FW-Own state machine, `TC0..TC5` credit accounting, INIT FW download framing, all 7 runtime `WIFI_CMD_T` builders, `HIF_TX_HEADER_T` builder, `MCR_WRPLR` / `HIF_RX_HEADER_T` / `WIFI_EVENT_T` / 802.11 Beacon+ProbeResp demux, and Apple80211 / `en0` / `vayu_wifi_rsn` bridge.
- [`mtk_pro7_wifi.c`](file:///home/vlad/brawl2/meizu-pro7-work/p7_02_pro7_wifi_mt6625l/mtk_pro7_wifi.c) — XNU-8796 `bsd/dev/` kernel module with strict opt-in boot-args (`meizu_wifi=0|1`, default `0`; `meizu_wifi_step=0..12`, default `0`), read-only runtime firmware loader (`/private/var/meizu-fw/WIFI_RAM_CODE_6757`), `sysctl kern.meizu.wifi`, and `en0` / `vayu_wifi_rsn` bridge entry points.
- [`test_p7_02_wifi.c`](file:///home/vlad/brawl2/meizu-pro7-work/p7_02_pro7_wifi_mt6625l/test_p7_02_wifi.c) — Host C11 ASan+UBSan verification suite with full simulated `MT6625L` AHB HIF register bank + TX0/TX1/RX0/RX1 FIFOs + `CONSYS_6757` SPM/TOPCKGEN/RGU/MCU register model.
- [`REPORT.md`](file:///home/vlad/brawl2/meizu-pro7-work/p7_02_pro7_wifi_mt6625l/REPORT.md) — Hardware citations, critical `wlan/gen2` vs `wlan/gen3` findings, bring-up ladder, and verification results.

---

## 2. Verified Hardware & Source Citations (`pro7s-stock-boot-dtb.dts` & `pro7s-kernel-lts44`)

### 2.1 Critical `wlan/gen2` (`MT6625L`) Findings vs `wlan/gen3` (`MT6630`/`MT6631`)

Direct inspection of `pro7s-stock-boot-dtb.dts` and `pro7s-kernel-lts44/drivers/misc/mediatek/connectivity/wlan/gen2/` caught **three critical hardware deltas** that would silently break a gen3-assumed driver on PRO 7:

1. **Compact `wlan/gen2` AHB HIF Register Map (`0x0000..0x0058`, DTB size `0x5C`)**:
   - `pro7s-stock-boot-dtb.dts:3799-3804` (`wifi@180f0000`): `reg = <0x00 0x180f0000 0x00 0x5c>; interrupts = <0x00 0x10b 0x08>;`
   - `wlan/gen2/os/linux/hif/ahb/include/hif.h:173-174`: `HIF_DRV_BASE = 0x180F0000`, `HIF_DRV_LENGTH = 0x005c`.
   - `wlan/gen2/include/nic/mtreg.h:65-126`: `MCR_WASR = 0x0018`, `MCR_WSICR = 0x001C`, `MCR_WTSR0 = 0x0020`, `MCR_WTSR1 = 0x0024`, `MCR_WTDR0 = 0x0028`, `MCR_WTDR1 = 0x002C`, `MCR_WRDR0 = 0x0030`, `MCR_WRDR1 = 0x0034`, `MCR_H2DSM0R = 0x0038`, `MCR_H2DSM1R = 0x003C`, `MCR_D2HRM0R = 0x0040`, `MCR_D2HRM1R = 0x0044`, `MCR_D2HRM2R = 0x0048`, `MCR_WRPLR = 0x0050`, `MCR_HSTCR = 0x0058`.
   - By contrast, the wider offsets (`WASR=0x20`, `WTSR0=0x28`, `WTDR1=0x34`, `WRDR0=0x38`, `H2DSM0R=0x70`, `WRPLR=0x90`) belong to `wlan/gen3` and lie **outside** PRO 7's `0x5C` window.
2. **AP PDMA Base under `CONFIG_OF` (`0x11000080`, NOT `0x11000180`)**:
   - `wlan/gen2/os/linux/hif/ahb/include/hif_pdma.h:45-51`: `#ifdef CONFIG_OF -> AP_DMA_HIF_BASE 0x11000080` (`AP_DMA_HIF_0_LENGTH = 0x80`), whereas legacy non-OF MT6572/82/92 used `0x11000180` (which on MT6757 is I2C1 DMA at `pro7s-stock-boot-dtb.dts:2759`).
3. **8-Byte `wlan/gen2` `WIFI_CMD_T` Header (`0x50` vs gen3 `ucPktTypeID=0xA0`)**:
   - `wlan/gen2/include/nic_cmd_event.h:326-336` & `wlan/gen2/nic/nic_tx.c:1367-1374`: `WIFI_CMD_T` is 8 bytes: `u2TxByteCount_UserPriority` (`uint16_t`), `ucEtherTypeOffset` (`0`), `ucResource_PktType_CSflags = (TC4_INDEX << 2) | (HIF_TX_PKT_TYPE_CMD << 6) = (4 << 2) | (1 << 6) = 0x50`, `ucCID`, `ucSetQuery` (`1`=Set, `0`=Query), `ucSeqNum`, `aucReserved2`. (`ucPktTypeID = 0xA0` is the 16-byte `wlan/gen3`/`gen4m` header format.)

### 2.2 Exact Source Citations Table

| Subsystem / Mechanism | Exact `pro7s-kernel-lts44` / DTB Citation | Verified Constant / Behavior |
| --- | --- | --- |
| `consys@18070000` MMIO & IRQs | `pro7s-stock-boot-dtb.dts:3783-3797` | MCU `0x18070000/0x200`, RGU `0x10007000/0x100`, TOPCKGEN `0x10000000/0x2000`, SPM `0x10006000/0x1000`, IRQs `0x10A`, `0x10C` |
| `consys-reserve-memory` | `pro7s-stock-boot-dtb.dts:364-372` | `2 MB` (`0x200000`), alignment `0x200000`; top `512 KB` for Wi-Fi (`ahb_pdma.c:193-197`) |
| `wifi@180f0000` MMIO & IRQ | `pro7s-stock-boot-dtb.dts:3799-3804`, `hif.h:173-174` | `HIF_DRV_BASE = 0x180F0000`, `HIF_DRV_LENGTH = 0x5C`, GIC SPI `0x10B` (267) |
| `CONSYS_6757` SPM power-on & CHIP_ID | `common/common_main/mt6757/include/mtk_wcn_consys_hw.h:42-174`, `mtk_wcn_consys_hw.c:457-562` | RGU `+0x18` bit 12 + key `0x88`, SPM `+0x32C` (`PWR_ON`->`ACK`, `PWR_ON_S`, `CLK_DIS=0`->`ACK_S`, `ISO=0`, `PWR_RST=1`), `TOPAXI_PROT_EN` `+0x1220` bits 13..14, `MCU_CHIP_ID` `+0x08 == 0x0551`, `ACR` `+0x110` bit 18 |
| `CONSYS_6757` EMI remap | `common/common_main/mt6757/mtk_wcn_consys_hw.c:1226-1236` | `TOPCKGEN+0x1380 |= ((gConEmiPhyBase >> 21) & 0x0FFF) | 0x1000` |
| WMT Wi-Fi function index | `wlan/gen2/os/linux/include/gl_typedef.h:117` | `WMTDRV_TYPE_WIFI = 3` (`01 06 02 00 03 01\|00`, skipping unsolicited `0x16`) |
| AHB HIF MCR registers & bits | `wlan/gen2/include/nic/mtreg.h:65-254` | `WCIR 0x00`, `WHLPCR 0x04`, `WHCR 0x0C`, `WHISR 0x10`, `WHIER 0x14`, `WASR 0x18`, `WSICR 0x1C`, `WTSR0/1 0x20/0x24`, `WTDR0/1 0x28/0x2C`, `WRDR0/1 0x30/0x34`, `H2DSM0R 0x38`, `D2HRM0R..2R 0x40..0x48`, `WRPLR 0x50`, `HSTCR 0x58` |
| Driver-Own / FW-Own polarity | `wlan/gen2/nic/nic_pwr_mgt.c:67-215`, `mtreg.h:169-174` | Write `BIT(9)` (`WHLPCR_FW_OWN_REQ_CLR`) -> poll `BIT(8)` (`WHLPCR_IS_DRIVER_OWN`) == `1`; write `BIT(8)` (`WHLPCR_FW_OWN_REQ_SET`) -> read `BIT(8)` == `0`; capture `MCR_D2HRM2R` (`0x48`) on timeout |
| AP PDMA registers & 64-bit addr | `wlan/gen2/os/linux/hif/ahb/include/hif_pdma.h:45-110`, `mt6757/ahb_pdma.c:173-360` | `AP_DMA_HIF_BASE = 0x11000080` (`CONFIG_OF`), burst `4_4`, `SRC_ADDR2`/`DST_ADDR2` for >32-bit DRAM |
| INIT FW download & CRC32 | `wlan/gen2/include/nic_init_cmd_event.h:39-120`, `include/config.h:548-553`, `common/wlan_lib.c:1990-2080, 2405-2413` | `CFG_FW_LOAD_ADDRESS = 0x00060000`, `CMD_PKT_SIZE_FOR_IMAGE = 2048`, `INIT_CMD_ID_DOWNLOAD_BUF=1`, `INIT_CMD_ID_WIFI_START=2`, IEEE 802.3 `wlanCRC32`, `TC0` (`NIC_TX_INIT_BUFF_COUNT_TC0 = 8`) |
| MT6757 `TC0..TC5` credits | `wlan/gen2/Makefile:90-91`, `include/nic/nic_tx.h:67-126`, `nic/nic_tx.c:310-353, 471-495` | `CFG_SRAM_SIZE_OPTION = 2` -> `TC0=1, TC1=48, TC2=1, TC3=1, TC4=4, TC5=1`; `TC4` -> `MCR_WTDR1`, `TC0..3,5` -> `MCR_WTDR0`; `WTSR0` bytes `[0..3]=TC0..3`, `WTSR1` bytes `[0..1]=TC4..5` |
| `WIFI_CMD_T` / `WIFI_EVENT_T` | `wlan/gen2/include/nic_cmd_event.h:50-250, 326-348, 408-421, 520-545, 626-637, 816-856, 999-1055` | `CMD_ID_SCAN_REQ_V2 (0x04)`, `NIC_POWER_CTRL (0x05)`, `POWER_SAVE_MODE (0x06)`, `ADD_REMOVE_KEY (0x08)`, `SET_BSS_INFO (0x16)`, `SCAN_CANCEL (0x1F)`, `GET_NIC_CAPABILITY (0x80)`; `EVENT_ID_NIC_CAPABILITY (0x02)`, `CONNECTION_STATUS (0x03)`, `SCAN_DONE (0x15)` |
| WPA2 Cipher Suites | `wlan/gen2/include/mgmt/privacy.h:47-55` | `CIPHER_SUITE_TKIP = 2`, `CIPHER_SUITE_CCMP = 4` (16B key material) |
| `HIF_TX_HEADER_T` / `HIF_RX_HEADER_T` & `WRPLR` | `wlan/gen2/include/nic/hif_tx.h:98-164`, `hif_rx.h:29-171`, `nic/nic_rx.c:2044-2098`, `include/nic/hal.h:238-250` | 16B TX hdr + DW align + 4B zero terminator; `WRPLR` low 16b = RX0 len, high 16b = RX1 len, read `ALIGN_4(len) + 4` bytes; 12B RX hdr (8B for `HIF_RX_PKT_TYPE_EVENT`) |

---

## 3. Incremental Hardware Bring-Up Ladder (`meizu_wifi_step=0..12`)

Every hardware write is gated behind explicit `meizu_wifi=1` (default `0`: zero MMIO reads, zero MMIO writes, MMIO windows not even mapped).

| `meizu_wifi_step` | Stage | Hardware Action & Success Criterion |
| --- | --- | --- |
| `0` (default) | Inert | Zero MMIO reads/writes; `sysctl kern.meizu.wifi` reports `enabled=0`. |
| `1` | RO Probe | Read-only snapshot of `CONSYS_CHIP_ID (0x18070008)`, `MCR_WCIR (0x180F0000)`, `MCR_WHLPCR (0x180F0004)`. |
| `2` | CONSYS Power-On | RGU reset assert -> SPM `CONN_PWR_CON` (`0x1000632C`) + ACK polls -> clear `TOPAXI_PROT` -> verify `CONSYS_CHIP_ID == 0x0551` -> set `ACR_MBIST`. |
| `3` | EMI Remap | Validate 2 MB alignment of `consys-reserve-memory` and program `TOPCKGEN+0x1380 = ((phys >> 21) & 0x0FFF) | 0x1000`. |
| `4` | WMT Wi-Fi ON | Send WMT `FUNC_CTRL(WMTDRV_TYPE_WIFI=3, ON)` over BTIF/STP, skipping unsolicited `0x16` events. |
| `5` | Driver-Own + WCIR | Write `WHLPCR_FW_OWN_REQ_CLR` (bit 9) -> bounded poll `WHLPCR_IS_DRIVER_OWN` (bit 8); verify `WCIR` chip ID (`0x6757`/`0x6625`/`0x6628`). |
| `6` | FW Download | Open `/private/var/meizu-fw/WIFI_RAM_CODE_6757` read-only via XNU VFS, stream `INIT_CMD_ID_DOWNLOAD_BUF` (2048B chunks, CRC32, `0x00060000`, `TC0=8`) to `MCR_WTDR0`. |
| `7` | FW Start | Send `INIT_CMD_ID_WIFI_START` (`override=1, addr=0x00060000`), bounded poll `WCIR_WLAN_READY` (bit 21). |
| `8` | HIF Init | Switch TC credits to `SRAM_SIZE_OPTION=2` (`1,48,1,1,4,1`), enable `MCR_WHIER = WHIER_DEFAULT`. |
| `9` | NIC Capability | Send `CMD_ID_GET_NIC_CAPABILITY (0x80)` on `TC4`/`MCR_WTDR1`, parse `EVENT_ID_NIC_CAPABILITY (0x02)`. |
| `10` | Active Scan | Send `CMD_ID_SCAN_REQ_V2 (0x04)`, collect 802.11 Beacons/ProbeResps (`RCPI -> RSSI dBm`, SNR over `-95 dBm`, WPA2 RSN IE) until `EVENT_ID_SCAN_DONE (0x15)`. |
| `11` | `en0` / Apple80211 Bridge | Expose scan cache & radio ops to `hakios.apple80211.c` / `en0` (`IO80211Interface` / `redwood_net`). |
| `12` | Join + WPA2 Data Path | `CMD_ID_SET_BSS_INFO (0x16)` -> route `0x888E` EAPOL frames to `vayu_wifi_rsn` -> install CCMP PTK/GTK via `CMD_ID_ADD_REMOVE_KEY (0x08)` -> full 802.3 TX/RX data path. |

---

## 4. Verification Results

All builds and tests ran cleanly in isolated `mktemp -d /mnt/rb3/hakios-spill/p7_02.XXXXXX` sandboxes (`trap "rm -rf $TD" EXIT`) with zero mutations to any live tree on `build` or `n8n`, zero phone access, zero secrets, and zero firmware blobs:

| Check | Toolchain & Flags | Result |
| --- | --- | --- |
| Host Unit Suite (GCC + ASan/UBSan) | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch $(uname -m) -R`) | **137 passed, 0 failed** (0 ASan/UBSan findings) |
| Host Unit Suite (Clang + ASan/UBSan) | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch $(uname -m) -R`) | **137 passed, 0 failed** (0 ASan/UBSan findings) |
| Real XNU-8796 ARM64 Kernel Compile | `xnu-clang` + XNU-8796 `bsd/DEVELOPMENT/.CFLAGS` (`+pan` stripped) + `-mcpu=cortex-a53 -Wall -Wextra -Werror` | **PASS** — `mtk_pro7_wifi.o` (`116,064` bytes, `Mach-O 64-bit arm64 object`, 0 warnings, 0 errors) |
| ARMv8.0-A Cortex-A53 ISA Audit | `llvm-objdump -d mtk_pro7_wifi.o` | **PASS** — `3,022` instructions, **`0` PAN** instructions, **`0` LSE** atomics |

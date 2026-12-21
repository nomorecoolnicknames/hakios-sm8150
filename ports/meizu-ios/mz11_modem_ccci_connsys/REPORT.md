# Task MZ11 — MediaTek Modem (ECCCI / CLDMA) & CONNSYS (BTIF / STP / WMT / BT HCI-H4 / Wi-Fi) Architecture Report

## 1. Deliverables Summary

All deliverables live exclusively in `/home/vlad/brawl2/meizu-ios-work/mz11_modem_ccci_connsys/`:

| File | Purpose |
| --- | --- |
| [mtk_meizu_ccci_logic.h](file:///home/vlad/brawl2/meizu-ios-work/mz11_modem_ccci_connsys/mtk_meizu_ccci_logic.h) | Pure freestanding C11 ECCCI/CLDMA logic: PRO 7 (`MT6757`) & MX6 (`MT6797`) register maps, 16-byte `struct ccci_header`, 16-byte `cldma_tgpd`/`cldma_rgpd` with 36-bit DMA addresses & 8-bit checksum, circular GPD TX/RX rings, MD1 HS1/HS2 + `MD_EX` exception trap, `ccci_fsd` read-only NVRAM RPC jailed to `/private/var/meizu-nvram/`, AT command queue (`/dev/vayu-at`), and CCMNI1 raw IPv4/IPv6 encapsulation (`pdp_ip0`). |
| [mtk_meizu_connsys_btif_logic.h](file:///home/vlad/brawl2/meizu-ios-work/mz11_modem_ccci_connsys/mtk_meizu_connsys_btif_logic.h) | Pure freestanding C11 CONNSYS/BTIF/STP/WMT/BT-H4 logic adapted from upstream HakiOS `redwood_connsys.c` + `redwood_mtkbt_skel.c`: BTIF (`0x1100C000`) & APDMA VFF wrap-bit (`0x10000`) ring, STP framer & streaming byte-by-byte deframer (both real MediaTek ARC-16 `0xA001` and CCITT-16 `0x1021`), WMT core FSM (`HWVER`, `PATCH_DL`, `STP_CONF`, `FUNC_CTRL` + unsolicited `0x16` skip, `THERM`), HCI-H4 stream reassembler & 6-command probe, and Wi-Fi HIF/EMI delta profiles. |
| [mtk_meizu_ccci.c](file:///home/vlad/brawl2/meizu-ios-work/mz11_modem_ccci_connsys/mtk_meizu_ccci.c) | XNU-8796 `bsd/dev/` kernel module exposing `/dev/vayu-at` (`ctshimd`/`apphangd`), `pdp_ip0` (`IFT_CELLULAR`, `DLT_RAW`), and read-only `/private/var/meizu-nvram/` VFS helper, strictly gated by `meizu_ccci=0|1|2` (default `0`). |
| [mtk_meizu_btif_connsys.c](file:///home/vlad/brawl2/meizu-ios-work/mz11_modem_ccci_connsys/mtk_meizu_btif_connsys.c) | XNU-8796 `bsd/dev/` kernel module exposing `com.apple.uart.sk.bluetooth` kernel control, `/dev/btwake`, `/dev/btreset`, `/dev/btpoweroff`, BTIF/STP/WMT transport, and opt-in Wi-Fi AHB HIF (`0x180F0000`) probe/driver-own, strictly gated by `meizu_connsys_bt=0|1|2` and `meizu_connsys_wifi=0|1|2` (default `0`). |
| [test_mz11_modem_connsys.c](file:///home/vlad/brawl2/meizu-ios-work/mz11_modem_ccci_connsys/test_mz11_modem_connsys.c) | Host C11 ASan+UBSan test suite (`376` assertions) verified under GCC and Clang (`-std=c11 -Wall -Wextra -Werror -Wpedantic`). |

---

## 2. Boot-Arg Hardware Safety Matrix (Default `0`)

Every MMIO write is strictly gated behind explicit opt-in boot-args:

| Boot-arg | Default | `0` (Inert) | `1` (Read-Only Probe) | `2` (Opt-In Active) |
| --- | --- | --- | --- | --- |
| `meizu_ccci` | `0` | Zero MMIO reads/writes, zero nodes | Read-only CLDMA status snapshot + dry-run `/dev/vayu-at` loopback; **zero HW writes** | Programs CLDMA L2 masks & checksum enable, MD1 handshake, attaches `pdp_ip0` (`IFT_CELLULAR`) |
| `meizu_connsys_bt` | `0` | Zero MMIO reads/writes, zero nodes | Read-only `BTIF_LSR` status probe; **zero HW writes** | Active BTIF init, WMT `HWVER` + `FUNC_CTRL(BT, ON)`, registers `com.apple.uart.sk.bluetooth` & `/dev/bt{wake,reset,poweroff}` |
| `meizu_connsys_wifi` | `0` | Zero MMIO reads/writes | Read-only AHB HIF `MCR_WCIR` (`0x180F0000+0x00`) probe; **zero HW writes** | Sends WMT `FUNC_CTRL(WIFI, ON)` + writes `MCR_WHLPCR` Driver Own (`1 << 9`) |
| `meizu_soc` | `6757` | Selects PRO 7 (`6757`) or MX6 (`6797`) physical register map | Same | Same |

---

## 3. Verified Stock DTB & `n8n` Vendor Kernel Citations

### 3.1 Modem ECCCI / CLDMA (`PRO 7 MT6757` vs `MX6 MT6797`)

| Property | PRO 7 / PRO 7S (`MT6757`, `pro7s`) | MX6 (`MT6797`, `m685`) | Source Citation (`file:line`) |
| --- | --- | --- | --- |
| `CLDMA_AP_AO_BASE` / `MD_AO` | `0x10014000` / `0x10015000` | `0x10014000` / `0x10015000` | `pro7s-stock-boot-dtb.dts:2157-2159`, `mx6-stock-boot-dtb.dts:2427-2429`, `eccci/mt6757/cldma_platform.c:143-148` |
| `CLDMA_AP_PDN_BASE` / `MD_PDN` | `0x1021B000` / `0x1021C000` | `0x10219000` / `0x1021A000` | `pro7s-stock-boot-dtb.dts:2159`, `mx6-stock-boot-dtb.dts:2429` |
| `AP_CCIF_BASE` / `MD_CCIF` | `0x10209000` / `0x1020A000` | `0x10209000` / `0x1020A000` | `pro7s-stock-boot-dtb.dts:2159`, `mx6-stock-boot-dtb.dts:2429` |
| IRQs (`CLDMA` / `AP_CCIF` / `MD_WDT`) | `0xFB` / `0x8B` / `0xFC` | `0x109` / `0x93` / `0x10A` | `pro7s-stock-boot-dtb.dts:2160`, `mx6-stock-boot-dtb.dts:2430` |
| `CLDMA_AP_UL_START_ADDR_0` | `0x0004` (`+4*n`) | `0x0004` (`+4*n`) | `pro7s/eccci/mt6757/cldma_reg.h:116`, `mx6/eccci/mt6797/cldma_reg.h:108` |
| `CLDMA_AP_SO_START_ADDR_0` (AO) | **`0x0478`** (`+4*n`) | **`0x0A78`** (`+4*n`) | `pro7s/eccci/mt6757/cldma_reg.h:54`, `mx6/eccci/mt6797/cldma_reg.h:51` |
| `CLDMA_AP_SO_START_CMD` (PDN) | **`0x05BC`** | **`0x03BC`** | `pro7s/eccci/mt6757/cldma_reg.h:226`, `mx6/eccci/mt6797/cldma_reg.h:216` |
| `CLDMA_AP_L2TISAR0` / `L2TIMR0` | **`0x0810`** / **`0x0818`** | **`0x0410`** / **`0x0418`** | `pro7s/eccci/mt6757/cldma_reg.h:233-235`, `mx6/eccci/mt6797/cldma_reg.h:221-223` |
| `CLDMA_AP_L2RISAR0` / `L2RIMR0` | **`0x0850`** / **`0x0858`** | **`0x0450`** / **`0x0C58`** | `pro7s/eccci/mt6757/cldma_reg.h:101,249`, `mx6/eccci/mt6797/cldma_reg.h:93,237` |
| `struct ccci_header` (16B) | `u32 data[2]; u16 channel; u16 seq:15,assert:1; u32 reserved;` | Identical | `pro7s/drivers/misc/mediatek/include/mt-plat/mtk_ccci_common.h:78-88` |
| `struct cldma_tgpd` / `rgpd` (16B) | `gpd_flags` (`HWO=0x01, BDP=0x02, IOC=0x80`), 8-bit `gpd_checksum`, 36-bit `debug_id` | Identical | `pro7s/eccci/modem_cldma.h:258-285`, `pro7s/eccci/modem_cldma.c:385-393,949-967` |
| ECCCI Channel IDs (`CCCI_CH`) | `CONTROL=0/1`, `UART2=10/12` (Q1 `ttyC0`), `FS=14/15` (Q1 `ccci_fs`), `CCMNI1=20/22` (Q3 `ccmni0`) | Identical | `pro7s/eccci/ccci_core.h:568-591`, `pro7s/eccci/port_cfg.c:21,45-46`, `mx6/include/mt-plat/mt_ccci_common.h:521-541` |
| MD1 Control Handshake & Trap | `MD_INIT_START_BOOT=0x0`, `MD_INIT_CHK_ID=0x5555FFFF`, `MD_EX=0x4` (`0x45584350`), `MD_EX_REC_OK=0x6` (`0x45524543`) | Identical | `pro7s/eccci/ccci_core.h:787-799`, `pro7s/eccci/port_ctlmsg.c:26-106` |

> **Important Silicon Finding (CCCI Channel IDs):** Older MT65xx dual-CCCI docs used `FS=8/9`, `UART2=16/17`, `CCMNI1=40/41`, whereas BOTH real Meizu vendor kernels (`pro7s/eccci/ccci_core.h:568-591` and `mx6/include/mt-plat/mt_ccci_common.h:521-541`) use the ECCCI enum values `CONTROL=0/1`, `UART2=10/12`, `FS=14/15`, `CCMNI1=20/22`. `mtk_meizu_ccci_logic.h` defaults to the real MT6757/MT6797 ECCCI values while also recognizing legacy aliases in the demuxer.

---

### 3.2 CONNSYS / BTIF / STP / WMT (`PRO 7` vs `MX6` vs Upstream `MT6768` `redwood_connsys.c`)

| Property | Upstream HakiOS `MT6768` (`redwood_connsys.c`) | PRO 7 (`MT6757` + `MT6625L`) | MX6 (`MT6797` + `MT6631`) | Citations |
| --- | --- | --- | --- | --- |
| CONNSYS MCU base | `0x18002000` (`MCU_TOP_MISC_OFF 0x180B1000`) | **`0x18070000`** (`CHIP_ID +0x08`) | **`0x18070000`** (`CHIP_ID +0x08`) | `redwood_connsys.c:45-58`, `pro7s-dtb:3783-3788`, `mx6-dtb:4129-4132`, `mt6757/mtk_wcn_consys_hw.h:56`, `mt6797/mtk_wcn_consys_hw.h:69` |
| `consys-reserve-memory` | `4 MB` (`0x400000`) | **`2 MB`** (`0x200000`) | **`2 MB`** (`0x200000`) | `pro7s-dtb:364-372`, `mx6-dtb:366-372` |
| EMI Remap Offset (`TOPCKGEN 0x10000000`) | `0x1380` (`infracfg+0x380`) | **`0x1380`** | **`0x1340`** | `mt6757/mtk_wcn_consys_hw.h:47`, `mt6797/mtk_wcn_consys_hw.h:60` |
| `BTIF` base & IRQ | `0x1100C000` | `0x1100C000` (IRQ `0x70`) | `0x1100C000` (IRQ `0x82`) | `pro7s-dtb:2825-2833`, `mx6-dtb:3139-3145`, `btif_priv.h:32-45` |
| `BTIF_TX` / `BTIF_RX` APDMA bases | `0x11000B80` / `0x11000C00` | **`0x11000980`** (IRQ `0x60`) / **`0x11000A00`** (IRQ `0x7C`) | **`0x11000A00`** (IRQ `0x74`) / **`0x11000A80`** (IRQ `0x75`) | `redwood_connsys.c:434`, `pro7s-dtb:2646-2660`, `mx6-dtb:2906-2916`, `btif_dma_priv.h:64-135` |
| STP Wire Header & CRC16 | 4-byte header (`0x80|(seq<<3)|ack`, `(type<<4)|(len>>8)`, `len&0xFF`, sum), 2-byte LE **CRC-16/ARC (`0xA001`, init `0`)** | Identical (`osal_crc16` in `osal.c:303-314`) | Identical | `redwood_connsys.c:776-808`, `pro7s/connectivity/common/common_main/core/stp_core.c:461-470`, `linux/osal.c:303-314`, `include/stp_exp.h:45-52` |
| WMT Commands | `PATCH_DL(0x01)`, `STP_CONF(0x04)`, `FUNC_CTRL(0x06)`, `RESET(0x07)`, `REG_RW/HWVER(0x08)`, `THERM(0x11)`; skip unsolicited `0x16` | Identical wire opcodes; per-chip ROM/RAM patch & A-die script | Identical wire opcodes; per-chip MT6631 script | `pro7s/connectivity/.../core/wmt_core.c:161-250`, `redwood_connsys.c:1950-2030`, `docs/bluetooth-mtk-porting.md` |

> **Important Silicon Finding (STP CRC16 Polynomial):** MediaTek's real `stp_core.c` / `osal_crc16()` (`pro7s/connectivity/common/common_main/linux/osal.c:303-314`) and upstream HakiOS `redwood_connsys.c:776-786` compute the 16-bit trailer using Linux's `crc16()` (CRC-16/ARC, reflected `0xA001`, initial value `0x0000`, `"123456789" -> 0xBB3D`). `mtk_meizu_connsys_btif_logic.h` defaults to `MTK_STP_CRC_MTK_ARC` for real hardware compatibility and also provides `MTK_STP_CRC_CCITT` (`0x1021`, init `0xFFFF`, `"123456789" -> 0x29B1`), with both modes exhaustively verified in the test suite.

---

## 4. Upstream `redwood_connsys.c` / `redwood_mtkwifi.c` / `redwood_mtkbt_skel.c` Reuse & Wi-Fi Architectural Delta

### 4.1 What Reuses Directly (>85% Reuse)
1. **iOS 16.5 `bluetoothd` integration (`redwood_mtkbt_skel.c` + `redwood_btsk.c` + `RedwoodBluetooth.cpp`)**: 100% reusable verbatim. Both PRO 7 and MX6 expose `com.apple.uart.sk.bluetooth` + `/dev/btwake`, `/dev/btreset`, `/dev/btpoweroff`, run the exact 6-command HCI probe (`0x0C03`, `0x1001`, `0x1009`, `0x1003`, `0x1005`, `0x2002`), and tunnel raw HCI-H4 over STP channel `0` (`BT_TASK_INDX`).
2. **BTIF + APDMA VFF + STP + WMT protocol engine (`redwood_connsys.c` steps 6–11)**: ~90% reusable. Only the physical base addresses (`btif_tx`/`btif_rx` APDMA bases, `consys@18070000`, `EMI_MAPPING` offset `0x1380` vs `0x1340`), PMIC regulator sequence (`VCN18`, `VCN28`, `VCN33_BT`, `VCN33_WIFI`), and per-SoC WMT calibration script differ.

### 4.2 Wi-Fi HIF/EMI Architectural Delta Table (Major Gap vs `redwood_mtkwifi.c`!)

| Dimension | Upstream HakiOS `MT6768` (`redwood_mtkwifi.c`) | Meizu PRO 7 (`MT6757` + `MT6625L`) | Meizu MX6 (`MT6797` + `MT6631`) |
| --- | --- | --- | --- |
| MediaTek WLAN driver generation | **`wlan/gen4m`** (CONNAC) | **`wlan/gen2`** | **`wlan/gen3`** |
| HIF Architecture | **AXI WPDMA** descriptor rings (`WPDMA_TX_RING 0x4300`, `RX_RING 0x4400`, `CONN_HIF_ON_LPCTL 0x7000`) | **AHB HIF** (`HIF_DRV_BASE = 0x180F0000`, `MCR_WCIR 0x00`, `MCR_WHLPCR 0x04`, `MCR_WTDR1 0x34`, `MCR_WRDR0/1 0x50/0x54`) | **AHB SDIO-like HIF** (`HIF_DRV_BASE = 0x180F0000`, `MCR_WCIR 0x00`, `MCR_WHLPCR 0x04`, `MCR_WTDR1 0x34`, `MCR_WRDR0/1 0x50/0x54`) |
| Host DMA Engine | Dedicated CONNAC WPDMA in `0x18004000`, 1 MB AP DRAM DMA pool | AP PDMA channel (`AP_DMA_HIF_BASE = 0x11000180`, `gen2/os/linux/hif/ahb/mt6757/ahb_pdma.c`) | AP PDMA channel (`AP_DMA_HIF_BASE = 0x11000180`, `gen3/os/linux/hif/ahb_sdioLike/ahb_pdma.c`) |
| Firmware Download Path | 5-region `WIFI_RAM_CODE_soc1_0_1a_1.bin` via WPDMA TX Ring 3 + EMI copy | `WIFI_RAM_CODE_6757` pushed in chunks through `MCR_WTDR1` (`0x180F0034`) via AP PDMA after `MCR_WHLPCR` Driver Own | `WIFI_RAM_CODE_6797` pushed in chunks through `MCR_WTDR1` (`0x180F0034`) via AP PDMA after `MCR_WHLPCR` Driver Own |
| Direct Reuse of `redwood_mtkwifi.c` | Reference implementation | **0% for WPDMA transport**; ~70% reusable for upper IEEE 802.11 / `en0` / `redwood_sta.c` / `redwood_wpa.c` glue | **0% for WPDMA transport**; ~70% reusable for upper IEEE 802.11 / `en0` / `redwood_sta.c` / `redwood_wpa.c` glue |

**Key Engineering Takeaway:** `redwood_mtkwifi.c`'s CONNAC WPDMA engine (`0x18004300`/`0x18004400`) **cannot** be reused on either PRO 7 (`gen2`) or MX6 (`gen3`), because both phones use the pre-CONNAC `0x180F0000` AHB SDIO-like HIF + `0x11000180` AP PDMA transport (`gen2/os/linux/hif/ahb/include/hif.h:173`, `gen3/os/linux/hif/ahb_sdioLike/include/hif.h:205`, `mt6630_reg.h:83-113`). However, both PRO 7 and MX6 share the **same** `0x180F0000` MCR register model (`MCR_WCIR`/`WHLPCR`/`WHCR`/`WHISR`/`WTDR1`/`WRDR0`/`WRDR1`), meaning a single AHB HIF transport layer in XNU serves BOTH Meizu devices while reusing `redwood_net.c` / `redwood_sta.c` / `redwood_wpa.c` above it!

---

## 5. Verification Results

All builds and tests were executed cleanly with zero mutations to any live tree on `build` or `n8n`:

| Check | Toolchain & Flags | Result |
| --- | --- | --- |
| Host Unit Tests (GCC) | `gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O1 -g` | **376 passed, 0 failed** (0 ASan/UBSan findings) |
| Host Unit Tests (Clang) | `clang -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O1 -g` | **376 passed, 0 failed** (0 ASan/UBSan findings) |
| Freestanding AArch64 `-DKERNEL` headers | `aarch64-linux-gnu-gcc -std=c11 -DKERNEL -Wall -Wextra -Werror -Wpedantic -O2 -c` | **PASS** (0 warnings, `ARM aarch64` ELF relocatable) |
| XNU-8796 AArch64 Mach-O kernel build | `xnu-clang` + strict `/usr/bin/clang -target arm64-apple-ios16.5 -DKERNEL -Wall -Wextra -Werror` against real XNU-8796 headers on `build` | **PASS** (`mtk_meizu_ccci.o` 11,792B & `mtk_meizu_btif_connsys.o` 9,984B Mach-O 64-bit arm64 objects, 0 warnings, 0 errors) |

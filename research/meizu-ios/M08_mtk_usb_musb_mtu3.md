# M08 — MediaTek USB Gadget (`MUSB` vs `MTU3`/`SSUSB`) & Qualcomm `DWC3` for `usbnet` (`CDC-ECM`) and `05ac:12a8` USBMux

**Date:** 2026-12-21  
**Role:** M08 Researcher (read-only research)  
**Scope:** Meizu MX6 (`MT6797`), Meizu PRO 7 Standard (`MT6757CD`), Meizu PRO 7 Plus (`MT6799`), Meizu 16th (`SDM845`), compared against existing POCO X3 Pro (`vayu`, `SM8150`) DWC3 stack in `/home/vlad/brawl2`.

---

## Executive Summary

1. **Meizu 16th (`SDM845`) is a near-zero-effort port** of our existing `vayu_usbnet.c` + `vayu_usbnet_ecm.c` + `vayu_usbnet_mux.c` stack. It uses the exact same Synopsys `DWC3` core (`0x0a600000`), `QSCRATCH` glue (`0x0a6f8800` = `0x0a600000 + 0xf8800`), primary HS PHY (`0x088e2000`), and `apps_smmu` base (`0x15000000`). Only `GCC` CBCR offsets and the USB SMMU Stream ID (`SID`) differ from `SM8150` and must be checked against the Meizu 16th DTB before enabling writes.
2. **Meizu MX6 (`MT6797`) and Meizu PRO 7 Standard (`MT6757CD`) share ONE tiny driver: MediaTek `MUSB` (Mentor HDRC + `musb_mtk` glue), USB 2.0 over Type-C.**
   - A bare-metal **PIO (FIFO-polled)** `mtk_musb_udc.c` takes only **~420–550 LOC** — *smaller* than `vayu_usbnet.c` (992 LOC) because PIO needs **no DMA rings, no uncached `VM_WIMG_WCOMB` mapping, no cache clean/invalidate, and no IOMMU/SMMU setup**.
3. **Meizu PRO 7 Plus (`MT6799`) uses MediaTek `MTU3` / `SSUSB` (USB 3.1 Gen 1 over Type-C).**
   - A bare-metal **PIO** `mtk_mtu3_udc.c` takes **~550–750 LOC** (running in HS USB 2.0 mode first to avoid SuperSpeed LTSSM/Type-C lane-mux bring-up; +~150–250 LOC later if SS 5 Gbps is ever wanted).
4. **Both CDC-ECM (`en2`, TCP `5140`/`5141`/`5143`) and native Apple USBMux (`05ac:12a8`, Interface 2 `ff/fe/02`) ride cleanly on top of all three controllers.**
   - Only ~77 lines in `vayu_usbnet_ecm.c` (1,223 LOC) and ~40 lines in `vayu_usbnet_mux.c` (692 LOC) touch DWC3 TRBs/DEPCMDs directly. Factoring a ~6-to-8 function UDC shim lets us reuse **~1,800+ LOC** of descriptors, EP0 state machine, `en2` ifnet, DHCP/static IP, and `usbmuxd` loopback TCP unchanged.
5. **Best bring-up order for USB debug visibility:**  
   `Meizu 16th (SDM845 DWC3, ~50–120 LOC delta)` → `MX6 / PRO 7 Std (MTK MUSB PIO, ~420–550 LOC shared)` → `PRO 7 Plus (MTK MTU3 PIO, ~550–750 LOC)`.

---

## 1. Per-Device Controller & PHY Matrix

| Device | SoC | Connector / Link Spec | USB Device Controller IP | Mainline Linux Driver | LK / Bootloader Driver | PHY IP | Typical MAC Base | Typical PHY / Glue Base | Confidence |
|---|---|---|---|---|---|---|---|---|---|
| **POCO X3 Pro (`vayu`)** *(baseline)* | Qualcomm `SM8150` | Type-C, USB 3.x | Synopsys `DWC3` | `drivers/usb/dwc3/dwc3-msm.c` (vendor) | UEFI `dwc3-msm` | Synopsys femto HS + QMP SS | `0x0a600000` (`DWC3_SIZE=0x100000`) | `QSCRATCH 0x0a6f8800`, `HS PHY 0x088e2000`, `SMMU 0x15000000` (SID `0x140`) | **Verified in repo** (`vayu_usbnet.c:83-90`) |
| **Meizu 16th** | Qualcomm `SDM845` | Type-C, USB 3.1 Gen 1 | Synopsys `DWC3` | `drivers/usb/dwc3/dwc3-qcom.c` | ABL / UEFI `dwc3` | `qcom,sdm845-qusb2-phy` + `qcom,sdm845-qmp-usb3-dp-phy` | `0x0a600000` (`reg <0 0xa600000 0 0xcd00>`) | `QSCRATCH 0x0a6f8800`, `HS PHY 0x088e2000`, `QMP 0x088e9000`, `SMMU 0x15000000` | **High** (public `sdm845.dtsi`); *GCC offsets & SMMU SID must be verified* |
| **Meizu MX6** | MediaTek `MT6797` (Helio X20) | Type-C, **USB 2.0** (480 Mbps) | **MUSB** (Mentor HDRC + MTK wrapper) | `drivers/usb/musb/mediatek.c` (downstream `drivers/misc/mediatek/usb20/`) | `lk/platform/mt6797/mt_usb.c` | MediaTek USB20 / T-PHY | `0x11200000` *(typical MT67xx — **MUST verify**)* | `0x11210000` *(typical MT67xx — **MUST verify**)* | **Controller: High; exact MMIO: Verify on stock DTB/LK** |
| **Meizu PRO 7 Standard** | MediaTek `MT6757CD` (Helio P25) | Type-C, **USB 2.0** (480 Mbps)¹ | **MUSB** (Mentor HDRC + MTK wrapper) | `drivers/usb/musb/mediatek.c` (downstream `drivers/misc/mediatek/usb20/`) | `lk/platform/mt6757/mt_usb.c` | MediaTek USB20 / T-PHY | `0x11200000` *(typical MT67xx — **MUST verify**)* | `0x11210000` *(typical MT67xx — **MUST verify**)* | **Controller: High; exact MMIO: Verify on stock DTB/LK** |
| **Meizu PRO 7 Plus** | MediaTek `MT6799` (Helio X30) | Type-C, **USB 3.1 Gen 1** (5 Gbps) | **MTU3 / SSUSB** (MTK USB3 DRD + xHCI companion) | `drivers/usb/mtu3/mtu3_gadget.c` | `lk/platform/mt6799/mt_usb.c` | MediaTek U3/U2 T-PHY (`phy-mtk-tphy`) | **Two known MTK families — MUST verify:**<br>• Family A (MT8183/MT8365/MT8195/MT8696): xHCI `0x11200000`, MTU3 MAC `0x11201000`, IPPC `0x11203e00`<br>• Family B (MT8173/MT2712): xHCI `0x11270000`, MTU3 MAC `0x11271000`, IPPC `0x11280700` | Family A: `0x11210000` (T-PHY); Family B: `0x11290000` (U3PHY) | **Controller: High; exact MMIO: Verify on stock DTB/LK** |

> ¹ **Note on aggregator specs:** Several spec database sites erroneously label Meizu PRO 7 Standard as "USB 3.1" because of its physical Type-C connector. Hardware specs and MT6757 (Helio P25) platform capabilities confirm **USB 2.0** signaling only; PRO 7 **Plus** (`MT6799`, Helio X30) is the variant with **USB 3.1 Gen 1** SuperSpeed hardware.

> **Verification Gap (explicit):** Exact verbatim `mt6797.dtsi`, `mt6757.dtsi`, `mt6799.dtsi`, and `platform/mt679{7,9}/mt_usb.c` / `platform/mt6757/mt_usb.c` files were not indexed verbatim in public web search. Before writing **any** MMIO register on MX6, PRO 7 Standard, or PRO 7 Plus, dump the device's stock `dtb` / `lk.img` (or OEM kernel `.dtsi`) and run a **read-only probe** (analogous to `vayu_usbnet=1`). Never assume clocks/PMIC rails are safe to write without a boot-arg.

---

## 2. Audit of Existing `vayu` USB Stack (Measured LOC & Coupling)

Measured directly in `/home/vlad/brawl2`:

| File | LOC | Role | DWC3-Specific Coupling |
|---|---:|---|---|
| [vayu_usbnet.c](file:///home/vlad/brawl2/rb-k33/tree/bsd/dev/vayu_usbnet.c) | 992 | DWC3 registers, GCC/PHY/SMMU read-only `look()`, DMA area (`0x22000`, `VM_WIMG_WCOMB`), `ep_cmd*`, `ep_config`, `setup_arm`, `event_loop` (1 ms active / 5 ms idle polling), `quiesce()` | **100% DWC3/SM8150** |
| [vayu_usbnet.h](file:///home/vlad/brawl2/rb-k33/tree/bsd/sys/vayu_usbnet.h) | 163 | Register offsets (`DCFG`, `DALEPENA`), TRB/DEPCMD/DEPEVT bits, DMA offsets, phys EP numbers, shared prototypes | **~85% DWC3** (macros + TRB struct) |
| [vayu_usbnet_ecm.c](file:///home/vlad/brawl2/rb-k33/tree/bsd/dev/vayu_usbnet_ecm.c) | 1,223 | Descriptors (L70–154), EP0 state machine (L155–479), data EPs (L480–855), `en2` ifnet (L856–1018), static IP `10.11.0.2/24` (L1019–1094), callbacks (L1095–1223) | **77 touchpoint lines** referencing `USB_EP_*` / `USB_DMA_*` / `vayu_usbnet_ep_*` / `vayu_usbnet_trb*` / `USB_DEPCMD*` / `USB_DEPEVT*` |
| [vayu_usbnet_mux.c](file:///home/vlad/brawl2/f39-work/m01_usb_mux/vayu_usbnet_mux.c) | 692 | Apple VID `0x05ac` / PID `0x12a8` override, `bRequest=0x52` vendor req, Interface 2 `ff/fe/02`, non-blocking loopback TCP multiplexer for `usbmuxd` | **40 touchpoint lines** (mostly L392–530, `~138 LOC` EP3 TRB ring engine) |
| [vayu_usbnet_mux.h](file:///home/vlad/brawl2/f39-work/m01_usb_mux/vayu_usbnet_mux.h) | 58 | USBMux interface header | Minimal (clean) |
| [vayu_usbnet_carplay.c](file:///home/vlad/brawl2/f40-work/n07_carplay/vayu_usbnet_carplay.c) + `.h` | 183 | Optional CarPlay extension (142 + 41 LOC) | Separate opt-in |
| **Total (ECM + USBMux)** | **3,128** | Full `en2` (`5140`/`5141`/`5143`) + `05ac:12a8` | **~1,800+ LOC reusable** |

### Why `5140`/`5141`/`5143` + `05ac:12a8` Work Automatically Over Any UDC Backend

- **TCP `5140` / `5141` / `5143`** are XNU network sockets bound to `en2` (`10.11.0.2/24` over CDC-ECM Interfaces 0+1). Replacing DWC3 with MUSB/MTU3 keeps `en2` completely unchanged.
- **USBMux (`05ac:12a8`)** runs over **Interface 2 (`ff/fe/02`, EP3 OUT/IN)** plus Apple VID/PID/serial descriptors and vendor `bRequest=0x52` on EP0. Replacing the EP3 TRB ring with MUSB/MTU3 FIFO transfers keeps the entire `usbmuxd` loopback TCP mux intact.

### Required Endpoint Budget (All Devices)

| Logical Function | EP # & Dir | Transfer Type | HS MaxPacket | SS MaxPacket | Notes |
|---|---|---|---:|---:|---|
| Control | **EP0 OUT/IN** | Control | 64 B | 512 B | Enumeration + CDC + Apple `0x52` |
| CDC-ECM Notify | **EP1 IN** | Interrupt | 16 B | 16 B | Link up/speed notification |
| CDC-ECM RX | **EP2 OUT** | Bulk | 512 B | 1024 B | Host → phone Ethernet frames (≤ 2048 B) |
| CDC-ECM TX | **EP2 IN** | Bulk | 512 B | 1024 B | Phone → host Ethernet frames (≤ 2048 B) |
| USBMux RX | **EP3 OUT** | Bulk | 512 B | 1024 B | `05ac:12a8` Interface 2 (opt-in) |
| USBMux TX | **EP3 IN** | Bulk | 512 B | 1024 B | `05ac:12a8` Interface 2 (opt-in) |

Every target controller easily satisfies **EP0 + 3 TX + 2 RX** (MUSB typically exposes ≥ 8 TX / 8 RX EPs; MTU3 ≥ 8–16 TX / 8–16 RX; DWC3 16–32 physical EPs).

---

## 3. Why Bare-Metal MediaTek LK-Style PIO Is Ideal for HakiOS Bring-Up

MediaTek's Little Kernel (`lk`) fastboot (`mt_usb.c` / `mt_usbd.c`) is famously tiny (~500 LOC core) and **already leaves the hardware ready**:
- PMIC `vusb33` / core rails **ON**
- USB bus/reference clocks **ungated**
- USB20/T-PHY analog tuning **applied** and out of reset
- Type-C CC/orientation mux routed for **device (UFP) mode**

By running **polled PIO mode** (just like `vayu_usbnet.c` polls `GEVNTCOUNT(0)` with no IRQ line attached):
- **Zero DMA descriptor rings** (no GPD/BD/QMU rings needed for Phase 1!)
- **Zero uncached DMA arena / `VM_WIMG_WCOMB` / cache coherency bugs**
- **Zero IOMMU / SMMU stream ID configuration**
- **Cost of PIO for a 1500 B Ethernet frame:** ~375 × 32-bit MMIO FIFO ops (~5–20 MB/s achievable on USB 2.0 HS — massive overkill for debug logs, SSH, `5140`/`5141`/`5143`, and `usbmuxd`).
- **Phase 2 (optional):** MediaTek **QMU (Queue Management Unit)** DMA can be bolted on later (~250–350 LOC) if bulk throughput ever bottlenecks.

> **Safety rule:** Mirror `vayu_usbnet.c`'s handover & boot-arg discipline. Add a read-only `mtk_usbnet=1` dump first, put active takeover behind `mtk_usbnet=2/3` + `usb_handover=1`, and **do not perform PMIC/PHY-analog/clock resets** when LK has already initialized the link.

---

## 4. Register Maps & Minimal EP0/EP1/EP2/EP3 Setup

### 4A. MediaTek `MUSB` (Mentor HDRC + `musb_mtk` glue) — **MX6 (`MT6797`) & PRO 7 Std (`MT6757CD`)**

*Standard Mentor HDRC offsets relative to `MUSB_BASE` (typically `0x11200000`; **verify on device DTB/LK**):*

| Offset | Name | Width | Purpose |
|---:|---|---:|---|
| `0x00` | `MUSB_FADDR` | 8b | USB device address (0–127) |
| `0x01` | `MUSB_POWER` | 8b | `SOFTCONN` (pull-up D+), `HSENAB`, `HSMODE`, `SUSPENDM`, `RESET` |
| `0x02` | `MUSB_INTRTX` | 16b | TX EP interrupt status (bit 0 = EP0, bit *n* = EP*n* IN) |
| `0x04` | `MUSB_INTRRX` | 16b | RX EP interrupt status (bit *n* = EP*n* OUT) |
| `0x06` | `MUSB_INTRTXE` | 16b | TX EP interrupt enable (we leave IRQ masked at GIC and poll status) |
| `0x08` | `MUSB_INTRRXE` | 16b | RX EP interrupt enable |
| `0x0A` | `MUSB_INTRUSB` | 8b | Common bus interrupts (`RESET`, `DISCON`, `SUSPEND`, `RESUME`) |
| `0x0B` | `MUSB_INTRUSBE` | 8b | Common bus interrupt enable |
| `0x0E` | `MUSB_INDEX` | 8b | Selects endpoint bank for indexed CSR/FIFO-config registers below |
| `0x10` | `MUSB_TXMAXP` | 16b | Indexed TX max packet size (EP*n*, *n* ≥ 1) |
| `0x12` | `MUSB_CSR0` / `MUSB_TXCSR` | 16b | Indexed EP0 CSR (when `INDEX=0`): `RXPKTRDY`, `TXPKTRDY`, `SENTSTALL`, `DATAEND`, `SETUPEND`, `SERVICED_RXPKTRDY`, `SERVICED_SETUPEND`, `SENDSTALL`. Indexed TX CSR (when `INDEX≥1`): `TXPKTRDY`, `FIFO_NOT_EMPTY`, `FLUSHFIFO`, `SENDSTALL`, `SENTSTALL`, `CLRDATATOG`, `MODE` |
| `0x14` | `MUSB_RXMAXP` | 16b | Indexed RX max packet size (EP*n*, *n* ≥ 1) |
| `0x16` | `MUSB_RXCSR` | 16b | Indexed RX CSR: `RXPKTRDY`, `FIFOFULL`, `FLUSHFIFO`, `SENDSTALL`, `SENTSTALL`, `CLRDATATOG` |
| `0x18` | `MUSB_COUNT0` / `MUSB_RXCOUNT` | 16b | Bytes waiting in EP0/EP*n* RX FIFO |
| `0x20 + 4*ep` | `MUSB_FIFO_OFFSET(ep)` | 8/16/32b | Direct CPU PIO data port for EP0..EP*n* (`ep=0` → `0x20`, `ep=1` → `0x24`, `ep=2` → `0x28`, `ep=3` → `0x2C`) |
| `0x62` | `MUSB_TXFIFOSZ` | 8b | Indexed TX FIFO size encoding (`2^(sz+3)` bytes; bit 4 = double-buffer) |
| `0x63` | `MUSB_RXFIFOSZ` | 8b | Indexed RX FIFO size encoding |
| `0x64` | `MUSB_TXFIFOADD` | 16b | Indexed TX FIFO RAM offset in 8-byte units |
| `0x66` | `MUSB_RXFIFOADD` | 16b | Indexed RX FIFO RAM offset in 8-byte units |
| `0x80` / `0x84` | `RXTOG` / `TXTOG` | 16b/32b | **MediaTek extension:** RX/TX data-toggle control |
| `0xA0` | `USB_L1INTS` | 32b | **MediaTek L1 Interrupt Status:** `TX (BIT0)`, `RX (BIT1)`, `USBCOM (BIT2)`, `DMA (BIT3)` |
| `0xA4` | `USB_L1INTM` | 32b | **MediaTek L1 Interrupt Mask** |

*(Note: verify exact `MUSB_INDEX` vs flat `0x100 + 0x10*ep` offset convention, `RXTOG`/`TXTOG`, and W1C vs read-to-clear behavior of `INTRTX`/`INTRRX`/`INTRUSB` against `lk/platform/mt6797/mt_usb.c` and mainline `drivers/usb/musb/musb_regs.h` + `mediatek.c` during implementation.)*

**Minimal FIFO RAM Allocation (Single-Buffered, 2,176 B total — fits in 4 KB SRAM; double-buffered = 4,224 B):**
- EP0 (fixed 64 B): offset `0x00` (0 B)
- EP1 IN (Interrupt, 64 B): `TXFIFOSZ = 3` (64 B), `TXFIFOADD = 8` (64 B)
- EP2 OUT (Bulk, 512 B): `RXFIFOSZ = 6` (512 B), `RXFIFOADD = 16` (128 B)
- EP2 IN (Bulk, 512 B): `TXFIFOSZ = 6` (512 B), `TXFIFOADD = 80` (640 B)
- EP3 OUT (Bulk USBMux, 512 B): `RXFIFOSZ = 6` (512 B), `RXFIFOADD = 144` (1152 B)
- EP3 IN (Bulk USBMux, 512 B): `TXFIFOSZ = 6` (512 B), `TXFIFOADD = 208` (1664 B)
- *(End offset = 2,176 B; with double-buffering `TXFIFOSZ/RXFIFOSZ |= 0x10` on EP2/EP3, total = 4,224 B — fits easily in typical 8 KB MTK MUSB FIFO RAM.)*

**Minimal MUSB Setup & Polling Sequence:**
1. **Inherit from LK:** Drop `MUSB_POWER_SOFTCONN` briefly (re-enumerate cleanly), clear `MUSB_FADDR = 0`, mask GIC IRQ (polled). Do **not** power-cycle PHY.
2. **Enable HS:** Set `MUSB_POWER_HSENAB | MUSB_POWER_SOFTCONN`.
3. **On `RESET` (`MUSB_INTRUSB`):** Set `MUSB_FADDR = 0`, flush EPs, reset EP0 state machine.
4. **On `EP0` (`MUSB_INTRTX` bit 0):**
   - Read `MUSB_CSR0` + `MUSB_COUNT0`.
   - On 8-byte SETUP: read 8 bytes from `FIFO(0)`, set `SERVICED_RXPKTRDY` (+ `DATAEND` if zero-data-stage).
   - **Critical MUSB quirk:** For `SET_ADDRESS(addr)`, **save `pending_addr = addr` and write `MUSB_FADDR` only *after* the ZLP status stage completes** (do NOT write it immediately on SETUP receipt, unlike DWC3's deferred `DCFG.DEVADDR`).
   - On `SET_CONFIGURATION(1)`: program `TXMAXP/RXMAXP`, `TXFIFOSZ/RXFIFOSZ`, `TXFIFOADD/RXFIFOADD`, `CLRDATATOG`, `FLUSHFIFO` for EP1 IN, EP2 OUT/IN, (and EP3 OUT/IN if `usb_mux=1`).
5. **Bulk RX (EP2/EP3 OUT):** Poll `INTRRX` (or `RXCSR & RXPKTRDY`); read `RXCOUNT` bytes from `FIFO(ep)` in 32b/16b/8b chunks; assemble Ethernet frame (MTU ≤ 1514 B across 512 B packets until short packet or ZLP); clear `RXPKTRDY`.
6. **Bulk TX (EP2/EP3 IN):** Wait until `!(TXCSR & TXPKTRDY)`; write ≤ 512 B to `FIFO(ep)`; set `TXPKTRDY`; repeat and send ZLP if `total_len % 512 == 0`.
7. **Quiesce:** Clear `MUSB_POWER_SOFTCONN` (no sleep, no printf).

---

### 4B. MediaTek `MTU3` / `SSUSB` (`mtu3_hw_regs.h`) — **PRO 7 Plus (`MT6799`)**

*Relative register offsets from mainline Linux `drivers/usb/mtu3/mtu3_hw_regs.h` (verify exact `MAC_BASE` and `IPPC_BASE` on PRO 7 Plus DTB/LK — Family A `0x11201000`/`0x11203e00` vs Family B `0x11271000`/`0x11280700`):*

**IPPC Block (`IPPC_BASE`):**

| Offset | Name | Purpose |
|---:|---|---|
| `0x0000` | `SSUSB_IP_PW_CTRL0` | Global IP SW reset (`SSUSB_IP_SW_RST`, bit 0) |
| `0x0008` | `SSUSB_IP_PW_CTRL2` | Device power-down (`SSUSB_IP_DEV_PDN`) |
| `0x0030` | `SSUSB_U3_CTRL_0P` | USB3 port 0: `PORT_DIS`, `PORT_PDN`, `PORT_HOST_SEL`, `PORT_DUAL_MODE` |
| *(after U3)* | `SSUSB_U2_CTRL_0P` | USB2 port 0: disconnect, `PORT_PDN`, OTG/dual-mode |

**Device Block (`MAC_BASE + SSUSB_DEV_BASE`, `SSUSB_DEV_BASE = 0x0000`):**

| Offset | Name | Purpose |
|---:|---|---|
| `0x0000` | `U3D_LV1ISR` | Top-level device interrupt status (EP, DMA/QMU, MAC/Link) |
| *(0x0080 area)* | `U3D_EPISR` | Per-endpoint interrupt status (W1C) |
| `0x0084` | `U3D_EPIER` | Per-endpoint interrupt enable |
| `0x0100` | `U3D_EP0CSR` | EP0 control/status (`EP0_SETUPPKTRDY`, `EP0_DATAEND`, `EP0_SENDSTALL`, etc.) |
| `0x0110 + 0x10*(ep-1)` | `U3D_TXnCSR0` | TX EP*n* max packet size (`TX_TXMAXPKTSZ`), `TX_DMAREQEN` (leave 0 for PIO!), `TX_FIFOFULL` |
| `0x0114 + 0x10*(ep-1)` | `U3D_TXnCSR1` | TX EP*n* burst/mult/maxpkg attributes (SS/HS) |
| `0x0118 + 0x10*(ep-1)` | `U3D_TXnCSR2` | TX EP*n* FIFO size (`TX_FIFOSZ`), `TX_SENDSTALL`, `TX_TXPKTRDY` |
| `0x0150 + 0x10*(ep-1)` | `U3D_RXnCSR0` | RX EP*n* max packet size, `RX_DMAREQEN` (0 for PIO), etc. |
| `0x0154 + 0x10*(ep-1)` | `U3D_RXnCSR1` | RX EP*n* burst/mult attributes |
| `0x0158 + 0x10*(ep-1)` | `U3D_RXnCSR2` | RX EP*n* FIFO size (`RX_FIFOSZ`), `RX_RXPKTRDY` |
| `0x0300 + 0x10*ep` | `U3D_FIFOn` | Direct CPU PIO FIFO port for EP0..EP*n* |

**EPCTL CSR Block (`MAC_BASE + SSUSB_EPCTL_CSR_BASE`, `SSUSB_EPCTL_CSR_BASE = 0x0800`):**

| Offset | Name | Purpose |
|---:|---|---|
| `0x0800` | `U3D_DEVICE_CONF` | Device config: `DEV_ADDR` (assigned during enumeration), speed |
| `0x0854` | `U3D_DEV_LINK_INTR` | Link status interrupt (`SSUSB_DEV_SPEED_CHG_INTR`, reset, suspend) |

*(Note: verify exact `U3D_TXnCSR2` / `U3D_RXnCSR2` bit positions and `U3D_EPISR` / `U3D_RXCOUNT` / `U3D_FIFO_START_ADDR` register offsets verbatim against mainline `drivers/usb/mtu3/mtu3_hw_regs.h` when writing code.)*

**Bring-Up Strategy for MTU3 (Keep It Dead Simple):**
1. **Force USB 2.0 HS first** (set `SSUSB_U3_PORT_DIS` / disable `U3D_USB3_CONFIG.USB3_EN` after LK handoff): eliminates SuperSpeed LTSSM, 5 Gbps PHY training, and Type-C lane-flip complexity.
2. **Use PIO mode** (`TX_DMAREQEN=0`, `RX_DMAREQEN=0`): read/write `U3D_FIFOn` directly, identical mental model to MUSB!
3. **Configure EP1 IN (16B/64B intr), EP2 OUT/IN (512B bulk), EP3 OUT/IN (512B bulk)** using `TXnCSR0..2` / `RXnCSR0..2` and dynamic FIFO addressing.
4. **Poll `U3D_LV1ISR` → `U3D_DEV_LINK_INTR` / `U3D_EPISR`** in the same 1 ms / 5 ms thread loop as `vayu_usbnet.c`.
5. **Phase 2 (optional):** Enable SuperSpeed (`USB3_EN`, 1024 B bulk) and/or QMU DMA (GPD/BD rings) if ever desired.

---

### 4C. Qualcomm `DWC3` (`SDM845` vs `SM8150`) — **Meizu 16th (`SDM845`)**

| Block | `vayu` (`SM8150`) — in `vayu_usbnet.c` | Meizu 16th (`SDM845`) — `sdm845.dtsi` | Reuse Status |
|---|---|---|---|
| DWC3 Core | `0x0a600000`, `0x100000` | `0x0a600000`, `0xcd00` (mapped inside `0x100000`) | **EXACT MATCH** |
| QSCRATCH Glue | `0x0a600000 + 0xf8800 = 0x0a6f8800` | `0x0a6f8800`, `0x400` | **EXACT MATCH** |
| Primary HS PHY | `0x088e2000`, `0x1000` | `0x088e2000` (`qcom,sdm845-qusb2-phy`) | **EXACT MATCH** (read-only base) |
| Primary SS QMP PHY | *(unused by HS ECM)* | `0x088e9000` (`qcom,sdm845-qmp-usb3-dp-phy`) | Not touched for HS |
| Apps SMMU | `0x15000000`, `0x100000` | `0x15000000` (`iommu@15000000`) | **EXACT BASE** |
| USB SMMU SID | `0x140` (`sm8150-usb.dtsi:24`) | **Verify** in Meizu 16th `sdm845.dtsi` (also check `sCR0.USFCFG`!) | ~1 line config |
| GCC Base & CBCRs | `0x00100000`; `USB30_PRIM_BCR=0xf000` | `0x00100000`; `GCC_USB30_PRIM_BCR` (**verify CBCR offsets** in `gcc-sdm845.c`) | Read-only `look()` only |
| Handover | UEFI `xnuloader` `usb_take`/`usb_given` | Depends on Meizu 16th loader (ABL/UEFI/hyp) | **Verify handover** |

Because `vayu_usbnet.c` relies on the loader's already-initialized clocks and PHY and only writes DWC3 core + event buffer registers (`DEVTEN`, `DCTL`, `DCFG`, `GEVNT*`, `DALEPENA`, `DEP*`), **virtually the entire 3,128 LOC stack runs verbatim on Meizu 16th!**

---

## 5. Clean Shared UDC Interface (Eliminates Duplication)

To avoid copying 1,900+ LOC of ECM + USBMux three times, extract an ~8-function backend vtable (replace the 77 DWC3 lines in `vayu_usbnet_ecm.c` and 40 lines in `vayu_usbnet_mux.c`):

```c
struct hakios_udc_ops {
    bool (*take)(void);                                  /* handover + soft-init */
    void (*quiesce)(void);                               /* stop pull-up, no sleep/printf */
    void (*set_addr)(uint8_t addr, bool after_status);   /* DWC3: immediate; MUSB: after ZLP */
    void (*ep0_tx)(const void *buf, uint32_t len, bool zlp);
    void (*ep0_rx)(void *buf, uint32_t len);
    void (*ep0_stall)(void);
    int  (*ep_config)(uint8_t ep_addr, uint8_t type, uint16_t maxpkt);
    void (*ep_stall)(uint8_t ep_addr, bool stall);
    int  (*ep_tx)(uint8_t ep_addr, const void *buf, uint32_t len, bool zlp);
    int  (*ep_rx_poll)(uint8_t ep_addr, void *buf, uint32_t cap); /* returns bytes read or 0 */
    void (*poll_events)(void);                           /* dispatches reset/connect/disconnect/ep0/bulk */
};
```

*(Optionally preserve DWC3's direct async TRB ring as the `dwc3` backend for peak throughput on `vayu`/Meizu 16th while MUSB/MTU3 use synchronous PIO via `ep_tx`/`ep_rx_poll`.)*

---

## 6. Exact LOC Estimate Comparison

| Target / Component | Controller | New Controller Code | Glue / Refactor Delta | Total New LOC | Effort & Risk |
|---|---|---:|---:|---:|---|
| **POCO X3 Pro (`vayu`, SM8150)** *(done)* | DWC3 (TRB DMA) | 0 (existing 992) | — | **0** | Baseline (working) |
| **Meizu 16th (`SDM845`)** | DWC3 (TRB DMA) | 0 (reuses `vayu_usbnet.c`) | **~50–120** (GCC probe table, SID, loader handover) | **~50–120** | **Trivial / Lowest risk** (1st choice) |
| **Shared UDC shim refactor** *(one-time)* | — | — | **~150–220** (touching 77 + 40 lines in ECM + MUX) | **~150–220** | Unlocks all MTK boards cleanly |
| **Meizu MX6 (`MT6797`)** | MUSB (PIO FIFO) | **~420–550** (`mtk_musb_udc.c`) | ~30–50 (SoC base/DT config) | **~450–600** | **Small / Clean** (no DMA/IOMMU!) |
| **Meizu PRO 7 Std (`MT6757CD`)** | MUSB (PIO FIFO) | **0** (shares `mtk_musb_udc.c`!) | **~30–50** (SoC base/DT config) | **~30–50** | **Free after MX6!** |
| **Meizu PRO 7 Plus (`MT6799`)** | MTU3/SSUSB (PIO HS) | **~550–750** (`mtk_mtu3_udc.c`) | ~30–50 (SoC base/DT config) | **~580–800** | **Medium** (HS first; +150–250 for SS, +250–350 for QMU DMA) |

### Recommended Next Steps (Once Target Hardware Is Selected)
1. **Meizu 16th:** Dump `sdm845` DTB / verify USB SMMU SID + `GCC_USB30_PRIM_*` offsets → run read-only `vayu_usbnet=1` → test `vayu_usbnet=3` + `vayu_usb_mux=1`.
2. **MX6 / PRO 7 Standard:** Extract `mt_usb.c` base addresses + `MUSB` register stride (`INDEX` vs flat) + `USB_L1INTS`/`RXTOG` from stock `dtb` & `lk.img` → write read-only probe → implement `mtk_musb_udc.c` PIO (~450 LOC).
3. **PRO 7 Plus:** Extract `ssusb`/`mtu3` `mac`/`ippc`/`phy` base addresses from stock `dtb` & `lk.img` (confirm Family A `0x11201000` vs Family B `0x11271000`) → write read-only probe → implement `mtk_mtu3_udc.c` HS PIO (~600 LOC), copying exact CSR bitfields verbatim from mainline `drivers/usb/mtu3/mtu3_hw_regs.h`.

---

## 7. Key References & Source Files
- Local repo:
  - `/home/vlad/brawl2/rb-k33/tree/bsd/dev/vayu_usbnet.c` (992 LOC)
  - `/home/vlad/brawl2/rb-k33/tree/bsd/dev/vayu_usbnet_ecm.c` (1,223 LOC)
  - `/home/vlad/brawl2/rb-k33/tree/bsd/sys/vayu_usbnet.h` (163 LOC)
  - `/home/vlad/brawl2/f39-work/m01_usb_mux/vayu_usbnet_mux.c` (692 LOC) & `.h` (58 LOC)
- Linux mainline / LK references:
  - `drivers/usb/musb/mediatek.c`, `drivers/usb/musb/musb_regs.h` (MUSB offsets + `USB_L1INTS` `0x00a0`, `USB_L1INTM` `0x00a4`, `RXTOG`/`TXTOG` `0x0080`/`0x0084`, `TXFIFOSZ`/`RXFIFOSZ` `0x62`/`0x63`, `TXFIFOADD`/`RXFIFOADD` `0x64`/`0x66`)
  - `drivers/usb/mtu3/mtu3_hw_regs.h`, `drivers/usb/mtu3/mtu3_gadget.c` (`SSUSB_DEV_BASE=0x0000`, `SSUSB_EPCTL_CSR_BASE=0x0800`, `U3D_LV1ISR`, `U3D_EP0CSR=0x0100`, `U3D_TX1CSR0=0x0110`, `U3D_RX1CSR0=0x0150`, `U3D_FIFO0=0x0300`, `U3D_DEVICE_CONF=0x0800`, `U3D_DEV_LINK_INTR=0x0854`, `SSUSB_IP_PW_CTRL0=0x0000`, `SSUSB_IP_PW_CTRL2=0x0008`, `SSUSB_U3_CTRL_0P=0x0030`)
  - `arch/arm64/boot/dts/qcom/sdm845.dtsi` (`usb_1: usb@a6f8800`, `dwc3@a600000`, `phy@88e2000`, `phy@88e9000`, `iommu@15000000`, `GCC_USB30_PRIM_BCR`)
  - MediaTek LK bootloader fastboot pattern (`mt_usb.c` / `mt_usbd.c`: `mt_udc_irq`, `udc_request_queue`, `mt_read_fifo`, `mt_write_fifo`)

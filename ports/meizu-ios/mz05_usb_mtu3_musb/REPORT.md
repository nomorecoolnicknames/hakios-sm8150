# MZ05 Report — MediaTek Polled-PIO USB Device Controller Bottom-Half (`MTU3` & `MUSB`) + Zero-Duplication `vayu_usbnet_{ecm,mux}` Bridge

**Date:** 2026-12-21  
**Workspace:** `/work/port/meizu-ios-work/mz05_usb_mtu3_musb/`  
**Scope:** Polled-PIO UDC bottom-half drivers (`mtk_mtu3.c`, `mtk_musb.c`, `mtk_usbnet_bridge.c`, `mtk_usb_udc_logic.h`) plugging directly into HakiOS `vayu_usbnet_ecm.c` (`en2` `10.11.0.2/24`, TCP `5140`/`5141`/`5143`) and `vayu_usbnet_mux.c` (`05ac:12a8` Apple USBMux/Lockdown/AFC Interface 2).

---

## 1. Critical Hardware Truth Discovery (Stock DTBs & Vendor Kernels)

Direct inspection of the real stock DTBs and real `lab-host` vendor kernel trees overturned two earlier assumptions from web-only research (`M08_mtk_usb_musb_mtu3.md`):

1. **BOTH Meizu PRO 7 Standard (`MT6757CD`) AND Meizu MX6 (`MT6797`) use MediaTek `SSUSB / MTU3 (MU3D)` at `0x11270000` as their active primary USB device controller!**
   - **PRO 7 (`MT6757CD`):**
     - Stock DTB (`pro7s-stock-boot-dtb.dts:3283-3298` & `pro7s-a15-mt6757.dtsi:675-720`):
       - `usb3@11270000` (`compatible = "mediatek,usb3"`):
         - `ssusb_base` = **`0x11270000`** (size `0x10000`; xHCI `+0x0000`, `SSUSB_DEV_BASE` `+0x1000` = `0x11271000`, `EPCTL_CSR` `+0x1800`, `USB3_MAC_CSR` `+0x2400`, `USB2_CSR` `+0x3400`).
         - `ssusb_sif` = **`0x11280000`** (size `0x10000`; `IPPC` at `+0x700` = `0x11280700`).
         - `ssusb_sif2` = **`0x11290000`** (size `0x10000`; T-PHY V1: `SPLLC +0x000`, `U2PHY_COM +0x800`, `U3PHYD +0x900`).
         - Device IRQ: **GIC SPI 72** (`0x48`, GICv3 ID 104, `IRQ_TYPE_LEVEL_LOW`); xHCI IRQ: SPI 73 / 123 (`0x49`/`0x7b`).
       - Vendor defconfig (`pro7s-kernel-lts44/arch/arm64/configs/pro7s_defconfig:279`): **`CONFIG_USB_MU3D_DRV=y`** (no `usb20` driver even built; `usb0@11200000` in stock DTB is unpopulated legacy MUSB).
   - **MX6 (`MT6797`):**
     - Stock DTB (`mx6-stock-boot-dtb.dts:3602-3665`):
       - `usb3@11270000` (`compatible = "mediatek,usb3"`, `status = "okay"`):
         - `ssusb_base` = **`0x11270000`**, `ssusb_sif` = **`0x11280000`** (`IPPC +0x700`), `ssusb_sif2` = **`0x11290000`** (T-PHY).
         - Device IRQ: **GIC SPI 127** (`0x7f`, `IRQ_TYPE_LEVEL_LOW`); xHCI IRQ: SPI 126 (`0x7e`).
       - Vendor defconfig (`meizu_mx6_m95/kernel/m685/arch/arm64/configs/mx6_defconfig:1177,1186,2772`): **`CONFIG_USB_MU3D_DRV=y`**, `# CONFIG_USB_MTK_HDRC is not set`, `# CONFIG_USB_MUSB_HDRC is not set`.
       - Secondary `icusb@11200000` (`musbfsh_base` `0x11200000`, `musbfsh_sif` `0x11210000`, SPI 73 `0x49`) + full `drivers/misc/mediatek/usb20/` MUSB Mentor HDRC driver in the MX6 tree.
   - **Register-header parity (`diff` on `lab-host`):** `ssusb_dev_c_header.h`, `ssusb_epctl_csr_c_header.h`, `ssusb_usb2_csr_c_header.h` are **byte-for-byte identical** between `pro7s-kernel-lts44` and `meizu_mx6_m95`, and `mu3d_hal_hw.h` has identical sub-block offsets!

2. **Critical MTU3 register offset correction vs `M08`:**
   - In real MediaTek `MU3D` silicon (`ssusb_dev_c_header.h:97-100`), **`U3D_RX1CSR0` is at `SSUSB_DEV_BASE + 0x0210`** (stride `0x10`, with `RX_COUNT` in `U3D_RXnCSR3` at `+0x021C` bits `[26:16]`), **NOT** `+0x0150` (which is `U3D_TX5CSR0`!).

---

## 2. Verified Register Map Summary

### 2A. MediaTek `MTU3 / SSUSB (MU3D)` — Verified Against `pro7s-kernel-lts44` & `meizu_mx6_m95` `mu3d/hal/`

| Region / Base | Register | Offset | Verified Bits / Semantics |
|---|---|---:|---|
| `ssusb_sif` (`0x11280000`) | `U3D_SSUSB_IP_PW_CTRL0/2` | `0x700` / `0x708` | `SSUSB_IP_SW_RST` (bit 0), `SSUSB_IP_DEV_PDN` (bit 0) |
| `ssusb_sif` | `U3D_SSUSB_IP_PW_STS1/2` | `0x710` / `0x714` | `SYS125_RST_B` (bit 10), `DEV_RST_B` (24), `DEV_BMU_RST_B` (25), `U2_MAC_SYS_RST_B` (STS2 bit 0) |
| `ssusb_sif` | `U3D_SSUSB_U3_CTRL_0P` | `0x730` | `PORT_DIS` (0), `PORT_PDN` (1), `PORT_HOST_SEL` (2) — kept disabled/PDN for Day-1 HS |
| `ssusb_sif` | `U3D_SSUSB_U2_CTRL_0P` | `0x750` | `PORT_DIS` (0), `PORT_PDN` (1), `PORT_HOST_SEL` (2), `PORT_U2_CG_EN` (3) — cleared for Device mode |
| `ssusb_sif` | `U3D_SSUSB_DEV_RST_CTRL` | `0x798` | `SSUSB_DEV_SW_RST` (bit 0) |
| `ssusb_sif` | `U3D_SSUSB_HW_ID` | `0x7A0` | Read-only IP revision ID |
| `ssusb_base` (`0x11270000`) | `U3D_LV1ISR / IER / IESR / IECR` | `0x1000..0x100C` | `BMU` (0), `QMU` (1), `MAC3` (2), `DMA` (3), `MAC2` (4), `EP_CTRL` (5) |
| `ssusb_base` | `U3D_RISC_SIZE` | `0x1050` | `0`=1B, `1`=2B, `2`=4B — set around 2B/1B PIO FIFO tail writes, restored to 4B |
| `ssusb_base` | `U3D_EPISR / IER / IESR / IECR` | `0x1080..0x108C` | W1C: bit 0=`EP0`, bits `[15:1]`=`TX1..15`, bit 16=`SETUPEND`, bits `[31:17]`=`RX1..15` |
| `ssusb_base` | `U3D_EP0CSR` / `U3D_RXCOUNT0` | `0x1100` / `0x1108` | `MAXPKTSZ0[9:0]`, `RXPKTRDY(16,W1C)`, `SETUPPKTRDY(17,W1C)`, `TXPKTRDY(18)`, `DATAEND(19)`, `DPHTX(20)`, `SENTSTALL(22,W1C)`, `SENDSTALL(25)`, `DMAREQEN(28)=0` |
| `ssusb_base` | `U3D_TXnCSR0..2` (`n=1..15`) | `0x1110 + 0x10*(n-1)` | `CSR0`: `MAXPKTSZ[10:0]`, `TXPKTRDY(16)`, `SENDSTALL(21)`, `SENTSTALL(22,W1C)`, `DMAREQEN(29)=0`; `CSR1`: `TYPE[5:4]`; `CSR2`: `FIFOADDR[12:0]` (16B units), `FIFOSEGSIZE[19:16]`, `BINTERVAL[31:24]` |
| `ssusb_base` | `U3D_RXnCSR0..3` (`n=1..15`) | `0x1210 + 0x10*(n-1)` | `CSR0`: `MAXPKTSZ[10:0]`, `RXPKTRDY(16,W1C)`, `SENDSTALL(21)`, `SENTSTALL(22,W1C)`, `DMAREQEN(29)=0`; `CSR3`: `EP_RX_COUNT[26:16]` |
| `ssusb_base` | `U3D_FIFOn` (`n=0..15`) | `0x1300 + 0x10*n` | Direct CPU PIO FIFO port (ZERO QMU/GPD DMA) |
| `ssusb_base` | `U3D_DEVICE_CONF` / `U3D_EP_RST` | `0x1800` / `0x1804` | `DEV_ADDR[30:24]` (masked before OR!), `DEV_SPEED[2:0]`; `EP0_RST(0)`, `EP_OUT_RST[15:1]`, `EP_IN_RST[31:17]` |
| `ssusb_base` | `U3D_DEV_LINK_INTR_EN / INTR` | `0x1850` / `0x1854` | W1C `SPEED_CHG_INTR` (bit 0) |
| `ssusb_base` | `U3D_POWER_MANAGEMENT` | `0x3404` | `SUSPENDM_EN(0)`, `HS_MODE(4)`, `HS_ENABLE(5)`, `SOFT_CONN(6)` |
| `ssusb_base` | `U3D_COMMON_USB_INTR_EN / INTR` | `0x3418` / `0x341C` | W1C: `SUSPEND(0)`, `RESUME(1)`, `RESET(2)`, `CONN(4)`, `DISCONN(5)` |

### 2B. MediaTek `MUSB (Mentor HDRC)` — Verified Against `meizu_mx6_m95` `drivers/misc/mediatek/usb20/mtk_musb_reg.h`

| Base | Register | Offset | Verified Bits / Semantics |
|---|---|---:|---|
| `0x11200000` | `MUSB_FADDR` / `MUSB_POWER` | `0x00` / `0x01` | `FADDR[6:0]` (**written ONLY after EP0 status stage ZLP completes!**); `SOFTCONN(6)`, `HSENAB(5)`, `HSMODE(4)`, `ENSUSPEND(0)` |
| `0x11200000` | `MUSB_INTRTX / RX / USB` | `0x02` / `0x04` / `0x0A` | **MediaTek W1C** interrupt status registers (`INTRTXE/RXE/USBE` at `0x06`/`0x08`/`0x0B`) |
| `0x11200000` | `MUSB_INDEX` | `0x0E` | Endpoint bank selector for `0x10..0x1F` and `0x62..0x66` |
| `0x11200000` | `TXMAXP / CSR0 / TXCSR / RXMAXP / RXCSR / RXCOUNT` | `0x10..0x18` | Indexed CSRs; `DMAENAB=0`; WZC masks preserved (`CSR0_P_WZC`, `TXCSR_P_WZC`, `RXCSR_P_WZC`) |
| `0x11200000` | `MUSB_FIFO(ep)` | `0x20 + 4*ep` | Direct 32/16/8-bit CPU PIO FIFO port |
| `0x11200000` | `TXFIFOSZ / RXFIFOSZ / TXFIFOADD / RXFIFOADD` | `0x62` / `0x63` / `0x64` / `0x66` | Unified FIFO SRAM starting at byte 64 (8-byte units in `*FIFOADD`, `2^(sz+3)` in `*FIFOSZ`) |
| `0x11200000` | `MUSB_SWRST` | `0x74` | `SWRST` (bit 1) |
| `0x11200000` | `MUSB_RXTOG / TXTOG` | `0x80` / `0x84` | MediaTek data-toggle reset registers (`RXTOGEN` `0x82`, `TXTOGEN` `0x86`) |
| `0x11200000` | `USB_L1INTS / L1INTM / L1INTP` | `0xA0` / `0xA4` / `0xA8` | MediaTek Level-1 interrupt status/mask (`TX` bit 0, `RX` bit 1, `USBCOM` bit 2) |

---

## 3. Boot-Arg Safety Gating

Every MMIO write passes through `mtk_udc_wr{32,16,8}()` in `mtk_usb_udc_logic.h`, which blocks writes unless `udc->hw_write_armed && udc->mode != MTK_USB_MODE_OFF && !udc->readonly_probe`:

- `meizu_usb=0` *(default)* — Disabled; **0 MMIO writes**.
- `meizu_usb=1` — **PRO 7 (`MT6757CD`)** `MTU3/SSUSB` (`0x11270000` / `0x11280000` / `0x11290000`, SPI 72).
- `meizu_usb=2` — **MX6 (`MT6797`)** `MTU3/SSUSB` (`0x11270000` / `0x11280000` / `0x11290000`, SPI 127); add `meizu_usb_musb=1` to select `MUSB` (`0x11200000` / `0x11210000`, SPI 73).
- `meizu_usb_readonly=1` — Safe read-only probe (`HW_ID` / `CAP_EPINFO` / `HWVERS`), **0 MMIO writes**.

---

## 4. Zero-Duplication Glue Diff Needed in `bsd/dev/vayu_usbnet.c`

Because `vayu_usbnet_ecm.c` and `vayu_usbnet_mux.c` communicate with the bottom-half exclusively via the ~11 exported helpers in `bsd/sys/vayu_usbnet.h` (`vayu_usbnet_{rd,wr,ep_config,ep_cmd_rsc,dma_va,dma_pa,clean,inval,trb,setup_arm,setup_done,quiesce,init}`), **ZERO lines of `vayu_usbnet_ecm.c` or `vayu_usbnet_mux.c` need to be modified or duplicated**. Only this ~35-line dispatch shim is needed in `bsd/dev/vayu_usbnet.c` (plus adding `mtk_mtu3.c`, `mtk_musb.c`, `mtk_usbnet_bridge.c` to `bsd/conf/files`):

```diff
--- a/bsd/dev/vayu_usbnet.c
+++ b/bsd/dev/vayu_usbnet.c
@@ -42,6 +42,20 @@
 #include <sys/vayu_usbnet_mux.h> /* M01_USB_MUX */
 #include <vm/vm_kern.h>
 
+/* MZ05: MediaTek Polled-PIO UDC bridge (mtk_usbnet_bridge.c), gated by meizu_usb=1|2 */
+extern bool        mtk_usbnet_is_active(void);
+extern bool        mtk_usbnet_init(void);
+extern void        mtk_usbnet_quiesce(void);
+extern uint32_t    mtk_usbnet_rd(vm_offset_t offset);
+extern void        mtk_usbnet_wr(vm_offset_t offset, uint32_t value);
+extern int         mtk_usbnet_ep_config(unsigned int phys, uint32_t type, uint32_t maxpkt,
+                       uint32_t fifo, uint32_t binterval, bool xip, uint32_t action);
+extern int         mtk_usbnet_ep_cmd_rsc(unsigned int phys, uint32_t cmd, uint32_t p0,
+                       uint32_t p1, uint32_t p2, uint32_t *rsc);
+extern vm_offset_t mtk_usbnet_dma_va(vm_offset_t offset);
+extern uint64_t    mtk_usbnet_dma_pa(vm_offset_t offset);
+extern void        mtk_usbnet_trb(vm_offset_t trb, uint64_t buf_pa, uint32_t size, uint32_t ctrl);
+extern void        mtk_usbnet_setup_arm(void);
+extern void        mtk_usbnet_setup_done(void);
+extern uint64_t    mtk_usbnet_events(void);
+
 /* In each exported vayu_usbnet_*() helper, early-dispatch when mtk_usbnet_is_active(): */
 uint32_t vayu_usbnet_rd(vm_offset_t offset) {
+	if (mtk_usbnet_is_active()) return mtk_usbnet_rd(offset);
 	return rd(dwc3, offset);
 }
 void vayu_usbnet_wr(vm_offset_t offset, uint32_t value) {
+	if (mtk_usbnet_is_active()) { mtk_usbnet_wr(offset, value); return; }
 	wr(dwc3, offset, value);
 }
 /* Same one-line guard in: vayu_usbnet_ep_config, vayu_usbnet_ep_cmd_rsc,
  * vayu_usbnet_dma_va, vayu_usbnet_dma_pa, vayu_usbnet_trb,
  * vayu_usbnet_setup_arm, vayu_usbnet_setup_done, vayu_usbnet_events,
  * and in vayu_usbnet_clean/inval (no-op for CPU RAM PIO arena). */
 void vayu_usbnet_quiesce(void) {
+	if (mtk_usbnet_is_active()) { mtk_usbnet_quiesce(); return; }
 	...
 }
 void vayu_usbnet_init(void) {
+	if (mtk_usbnet_init()) { return; } /* active when meizu_usb=1|2 */
 	...
 }
```

---

## 5. Verification & Compiler Matrix Results

All deliverables compiled cleanly with **0 warnings / 0 errors** and passed **7/7 test suites** under both GCC and Clang with AddressSanitizer + UndefinedBehaviorSanitizer enabled, plus freestanding AArch64 and `-DKERNEL` AArch64 XNU-8796 cross-compilation on `build` VM:

| Target / Toolchain | Flags | Result |
|---|---|---|
| Host GCC (`x86_64`) | `-std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` | **7/7 PASS (0 failed)** |
| Host Clang (`x86_64`) | `-std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` | **7/7 PASS (0 failed)** |
| AArch64 Freestanding | `aarch64-linux-gnu-gcc -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -ffreestanding` | **PASS (0 warnings)** |
| AArch64 `-DKERNEL` (XNU-8796) | `aarch64-linux-gnu-gcc -std=c11 -O2 -DKERNEL -Wall -Wextra -Werror -ffreestanding` | **PASS (0 warnings)** (`mtk_mtu3.o`: 13.3 KB `.text`, `mtk_musb.o`: 11.9 KB `.text`, `mtk_usbnet_bridge.o`: 7.6 KB `.text`) |

### Test Coverage (`test_mz05_usb.c`)
1. `test_bootarg_safety_gate` — `meizu_usb=0` and `meizu_usb_readonly=1` strictly produce **0 MMIO writes** while still reading `HW_ID`/`CAP_EPINFO`/`HWVERS`.
2. `test_mtu3_full_lifecycle` — PRO 7 `MTU3` init (U3 disabled, U2 device mode), soft-connect, `05ac:12a8` Device Descriptor, `SET_ADDRESS` post-status-stage timing + re-address masking, 64B split 103B composite Config Descriptor & 82B UDID string, `SET_CONFIGURATION(1)`, `SET_INTERFACE(1,1)` / `GET_INTERFACE`, Apple `bRequest=0x52`, CDC-ECM 1514B (512+512+490) TX/RX, 1024B (512+512+ZLP) TX/RX, concurrent EP1 Notify + EP2 ECM + EP3 `05ac:12a8` USBMux interleaved TX/RX, EP STALL/CLEAR_FEATURE + EP0 STALL recovery + bus reset re-enumeration + `DMAREQEN==0` & `U3D_RISC_SIZE` invariant verification.
3. `test_musb_full_lifecycle` — Identical full lifecycle on MediaTek `MUSB` (Mentor HDRC), additionally asserting strict **MUSB `FADDR` post-status-stage timing** (must stay `0` during status ZLP, switch to `7` only after `DATAEND` clears), **zero unified FIFO RAM overlap** across EP0..EP3, and `DMAENAB==0`.
4. `test_bridge_mtu3` & `test_bridge_musb` — End-to-end `mtk_usbnet_bridge.c` verification exercising the exact `vayu_usbnet_{ecm,mux}.c` TRB ring protocol (`USB_DCFG`, `USB_DALEPENA`, `STARTTRANSFER`/`UPDATETRANSFER`, `USB_TRBCTL_LINK` wraparound over 10 frames of mixed 1514B & 1024B+ZLP on a 4-slot ring, plus simultaneous EP3 USBMux TRB ring) on both `MTU3` and `MUSB`.
5. `test_edge_cases_mx6_mtu3` & `test_edge_cases_musb` — MX6 default `MTU3` binding (`meizu_usb=2`), odd PIO FIFO tail sizes (`1, 2, 3, 5, 7, 17, 511, 512+ZLP, 513` bytes exercising every `RISC_SIZE` 4B/2B/1B transition), exact 64B EP0 descriptor + trailing ZLP (`wLength=128`), and suspend/resume/disconnect polling.

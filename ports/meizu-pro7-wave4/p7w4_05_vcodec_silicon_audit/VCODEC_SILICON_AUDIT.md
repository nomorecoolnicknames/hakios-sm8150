# Meizu PRO 7 (`MT6757CD` / `pro7s` / `M1792L`) Hardware Video Codec (`VDEC` / `VENC` / `JPGENC` / `JPGDEC` / `SMI_LARB1/3` / `M4U`) Silicon Ground-Truth Audit

**Audit ID:** `P7W4-05`  
**SoC / Board:** MediaTek Helio P25 (`MT6757CD`, codename **Olympus** / `SMI_OLY` / `MMDVFS_O1`, chip rev `S01`), Meizu PRO 7 Standard (`pro7s` / `M1792L`, 4 GiB RAM)  
**Verification Standard:** 100% silicon-verified directly from the stock PRO 7S DTB, vendor Linux 4.4 kernel source tree (`pro7s-kernel-lts44`), and live stock PRO 7S captures (`/proc/interrupts`, `ramoops`). Zero guessed addresses, zero `UNVERIFIED` constants.  
**Companion Header:** [mtk_pro7_vcodec_hw_defs.h](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_05_vcodec_silicon_audit/mtk_pro7_vcodec_hw_defs.h)  
**Verification Test:** [test_p7w4_05_vcodec_defs.c](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_05_vcodec_silicon_audit/test_p7w4_05_vcodec_defs.c)

---

## 1. Critical Architectural Verdict: Register-Driven AP-Side `val_drv` (NOT VPU/SCP Firmware-Driven!)

**Architectural Truth:** On `MT6757CD` ("Olympus"), both `VDEC` and `VENC` are **100% AP-side MMIO register-driven hardware engines** controlled via MediaTek's `val_drv` character device (`/dev/Vcodec`, major `160`, `drivers/misc/mediatek/videocodec/mt6757/videocodec_kernel_driver.c`).

- **There is NO Video Processing Unit (VPU) or SCP/VCP video firmware coprocessor.** Unlike later/Chromebook MediaTek SoCs (`MT8173`, `MT8183`, `MT8192`) that delegate codec register programming to a dedicated VPU/SCP microcontroller via IPI/RPMSG, `MT6757CD` has **zero codec firmware blobs** loaded by the kernel.
- **How stock Linux drives the hardware:**
  1. `vcodec_probe()` registers `/dev/Vcodec`, claims `VDEC_IRQ_ID` (GICv3 INTID `251`) and `VENC_IRQ_ID` (GICv3 INTID `247`) as `IRQF_TRIGGER_LOW` (initially masked), and grabs the 8 clocks (`MT_SCP_SYS_DIS`, `MT_CG_DISP0_SMI_COMMON`, `MT_SCP_SYS_VDE`, `MT_CG_VDEC0_VDEC`, `MT_CG_VDEC1_LARB`, `MT_SCP_SYS_VEN`, `MT_CG_VENC_VENC`, `MT_CG_VENC_LARB`).
  2. `vcodec_mmap()` (`videocodec_kernel_driver.c:2250-2297`) directly maps the physical MMIO regions (`VDEC_BASE_PHY = 0x16000000` length `0x29000`, `VENC_BASE = 0x17002000` length `0x1000`, `INFO_BASE = 0x10000000` length `0x1000`) as non-cached device memory (`remap_pfn_range` + `pgprot_noncached`) straight into userspace (`libvcodecdrv.so`).
  3. Userspace calls `VCODEC_LOCKHW` → kernel powers on `SYS_DIS` + `SMI_COMMON` + `SYS_VDE` (or `SYS_VEN`) + GCON CGs and unmasks the IRQ → userspace writes VDEC/VENC hardware registers directly via MMIO → userspace blocks in `VCODEC_WAITISR` → kernel ISR (`dec_isr()` / `enc_isr()`) validates status, clears the hardware interrupt, and signals the waiter → userspace calls `VCODEC_UNLOCKHW` → kernel masks IRQ and powers down the domain.
- **Implication for XNU / HakiOS:**
  - **Huge win:** No proprietary VPU/SCP firmware binary or RPMSG/IPI mailbox is required to bring up power domains, clocks, SMI/LARB DMA, interrupt routing, or hardware JPEG/H.264/HEVC register programming.
  - **Honest scope note on VDEC internal sub-blocks:** Because the stock Linux kernel delegates VDEC sub-block register programming to userspace over the `0x16000000..0x16028FFF` (`0x29000`-byte) mmap window, the kernel source explicitly names only `VDEC_MISC` (`0x16020000`, `+0x0000`) and `VDEC_VLD` (`0x16021000`, `+0x1000`) (`videocodec_kernel_driver.c:213-214, 2513-2514`). The remaining sub-blocks listed in `hal_api.h:73-91` (`VDEC_VLD_TOP`, `VDEC_MC`, `VDEC_AVC_VLD`, `VDEC_AVC_MV`, `VDEC_HEVC_VLD`, `VDEC_HEVC_MV`, `VDEC_PP`, `VDEC_VP8_VLD`, `VDEC_VP6_VLD`) live within the remaining `0x16022000..0x16028FFF` (`0x7000`-byte) span of `VDEC_SYS` (cf. the sibling MediaTek VDEC family map in `mt8183.dtsi:2189-2201`, which places `MISC=+0x0000`, `VLD=+0x1000`, `TOP=+0x1800`, `MC=+0x2000`, `AVCVLD=+0x3000`, `AVCMV=+0x4000`, `PP=+0x5000`, `VP8=+0x6800`, `VP6=+0x7000`, `VP9=+0x8400` — cited strictly as a cross-reference and intentionally NOT hardcoded as MT6757 macros in `mtk_pro7_vcodec_hw_defs.h`).

---

## 2. Verified Physical MMIO Map & GICv3 Interrupt Table

### 2.1 Physical MMIO Windows

| Hardware Block | Physical Base | DTB Size | Active / Notes | Primary Source (`file:line`) |
|---|---|---|---|---|
| `TOPCKGEN` | `0x10000000` | `0x1000` | `mm_sel`, `vdec_sel`, `venc_sel` | `pro7s-stock-boot-dtb.dts:2288`, `clk-mt6757.c:556-566` |
| `INFRACFG_AO` | `0x10001000` | `0x1000` | `INFRA_TOPAXI_PROTECTEN` (`0x220`) | `pro7s-stock-boot-dtb.dts:775`, `clk-mt6757-pg.c:149-151` |
| `SCPSYS / SPM` | `0x10006000` | `0x1000` | `VDE_PWR_CON` (`0x300`), `VEN_PWR_CON` (`0x304`), `DIS_PWR_CON` (`0x30C`) | `pro7s-stock-boot-dtb.dts:775`, `clk-mt6757-pg.c:128-137` |
| `APMIXEDSYS` | `0x1000C000` | `0x1000` | `MAINPLL` (`0x220`), `UNIVPLL` (`0x230`), `VENCPLL` (`0x260`) | `clk-mt6757.c:1219-1226` |
| `M4U` | `0x10205000` | `0x1000` | Multimedia IOMMU (`4G DRAM Mode = 0` live-verified) | `pro7s-stock-boot-dtb.dts:2203-2206`, `k2-console-ramoops.txt` |
| `GCE / CMDQ` | `0x10212000` | `0x1000` | Hardware events `venc_done=0x121`, `jpgenc_done=0x123` | `pro7s-stock-boot-dtb.dts:2276-2471` |
| `MMSYS_CONFIG` | `0x14000000` | `0x1000` | `MMSYS_CG_CON0/SET0/CLR0` bit `0` = `SMI_COMMON` | `pro7s-stock-boot-dtb.dts:2281`, `clk-mt6757.c:1273` |
| `SMI_COMMON` | `0x14028000` | `0x1000` | L1 arbiter (`0x100..0x118`), `BUS_SEL` (`0x220`), `DCM` (`0x300`) | `pro7s-stock-boot-dtb.dts:3625-3627`, `smi_configuration.c:1945-1953` |
| **`VDEC_GCON`** | **`0x16000000`** | `0x10000` | `VDEC_CKEN` (`0x0/0x4`), `LARB1_CKEN` (`0x8/0xC`) — **INVERSE CG** | `pro7s-stock-boot-dtb.dts:3725-3727`, `clk-mt6757.c:1133-1148` |
| **`SMI_LARB1`** | **`0x16010000`** | `0x10000` | VDEC LARB (7 ports `0..6`), `NON_SEC_CON` `0x380..0x398` | `pro7s-stock-boot-dtb.dts:3735-3737`, `m4u_platform.h:37-43` |
| **`VDEC_SYS`** | **`0x16020000`** | `0x10000` | `vdec_full_top`; active mmap `0x9000` (`MISC=0x16020000`, `VLD=0x16021000`) | `pro7s-stock-boot-dtb.dts:3741-3743`, `videocodec_kernel_driver.c:181-182, 2513-2514` |
| **`VENC_GCON`** | **`0x17000000`** | `0x1000` | `CG_STA` (`0x0`), `CG_SET` (`0x4`), `CG_CLR` (`0x8`) — **INVERSE CG** | `pro7s-stock-boot-dtb.dts:3747-3749`, `clk-mt6757.c:1150-1166` |
| **`SMI_LARB3`** | **`0x17001000`** | `0x1000` | VENC/JPG LARB (13 ports `0..12`), `NON_SEC_CON` `0x380..0x3B0` | `pro7s-stock-boot-dtb.dts:3755-3757`, `m4u_platform.h:64-76` |
| **`VENC_SYS`** | **`0x17002000`** | `0x1000` | H.264 encoder core (`IRQ_STATUS=0x5C`, `IRQ_ACK=0x60`) | `pro7s-stock-boot-dtb.dts:3761-3763`, `videocodec_kernel_driver.c:177-178, 2503-2504` |
| **`JPGENC`** | **`0x17003000`** | `0x1000` | Hardware JPEG encoder (`RSTB=0x100`, `CTRL=0x104`, `INT=0x11C`) | `pro7s-stock-boot-dtb.dts:3767-3769`, `jpeg_drv_reg.h:38-74` |
| **`JPGDEC`** | **`0x17004000`** | `0x1000` | Hardware JPEG decoder (`RESET=0x90`, `TRIG=0x240`, `INT=0x274`) | `pro7s-stock-boot-dtb.dts:3775-3777`, `jpeg_drv_reg.h:180-218` |

### 2.2 GICv3 SPI Interrupts (All `IRQ_TYPE_LEVEL_LOW` = `0x08`)

| Device | DTB SPI (Hex) | DTB SPI (Dec) | GICv3 INTID (`SPI + 32`) | Live Silicon Proof (`pro7s-stock-20261130/interrupts.txt`) |
|---|---:|---:|---:|---|
| `M4U` | `0x93` | `147` | **`179`** | `57: 0 0 GICv3 179 Level m4u` |
| **`VENC`** | `0xD7` | `215` | **`247`** | `146: 0 0 GICv3 247 Level Vcodec` |
| `SMI_LARB3` | `0xD8` | `216` | **`248`** | `mt6757.dtsi:3197`, `pro7s-stock-boot-dtb.dts:3758` |
| **`JPGENC`** | `0xD9` | `217` | **`249`** | `mt6757.dtsi:3209`, `pro7s-stock-boot-dtb.dts:3770` |
| `JPGDEC` | `0xDA` | `218` | **`250`** | `mt6757.dtsi:3226`, `pro7s-stock-boot-dtb.dts:3778` |
| **`VDEC`** | `0xDB` | `219` | **`251`** | `144: 0 0 GICv3 251 Level Vcodec` |
| `SMI_LARB1` | `0xDC` | `220` | **`252`** | `mt6757.dtsi:3179`, `pro7s-stock-boot-dtb.dts:3738` |

---

## 3. Zero-Bus-Hang Power-On & Power-Off Sequences (`SYS_VDE` & `SYS_VEN`)

Accessing `0x1600xxxx..0x1602xxxx` or `0x1700xxxx` while the domain is powered down, while `SYS_DIS`/`SMI_COMMON` is gated, or while `hf_fmm_ck` (`mm_sel`) is gated **causes an immediate AXI bus hang (SError / WDT reset)**.

### 3.1 Critical Hardware Gotchas Verified in Silicon Source

1. **`hf_fmm_ck` (`mm_sel`) MUST be ungated before toggling `VDE`/`VEN` SRAM PDN!** Both `spm_mtcmos_ctrl_vde()` (`clk-mt6757-pg.c:983,1026`) and `spm_mtcmos_ctrl_ven()` (`clk-mt6757-pg.c:1048,1091`) explicitly warn: `/* Need hf_fmm_ck for SRAM PDN delay IP. */` Without `mm_sel` running, the `SRAM_PDN_ACK` poll spins forever.
2. **`SYS_DIS` + `MMSYS_SMI_COMMON` are mandatory parent dependencies:** Neither `SYS_VDE` nor `SYS_VEN` has its own `INFRA_TOPAXI_PROTECTEN` bits (`bus_prot_mask = 0`). Both attach to DRAM through `SMI_COMMON` (`0x14028000`) inside `SYS_DIS` (`DIS_PROT_BIT_MASK = BIT(1) | BIT(2)`). Both `vdec_power_on()` (`videocodec_kernel_driver.c:458-487`) and `venc_power_on()` (`videocodec_kernel_driver.c:536-565`) ALWAYS power `SYS_DIS` and ungate `MMSYS_SMI_COMMON` (`0x14000108` write `BIT(0)`) first.
3. **`VDEC_GCON` & `VENC_GCON` clock gates have INVERTED polarity (`CLK_GATE_INVERSE`):**
   - Unlike `INFRACFG_AO` and `MMSYS_CONFIG` (where `0 = ON`, `CLR` enables), **`VDEC_GCON` and `VENC_GCON` use `1 = ON`, `0 = GATED`!**
   - Write `1` to `*_SET` (`VDEC_GCON + 0x0 / 0x8`, `VENC_GCON + 0x4`) to **ENABLE (ungate)** clocks.
   - Write `1` to `*_CLR` (`VDEC_GCON + 0x4 / 0xC`, `VENC_GCON + 0x8`) to **DISABLE (gate)** clocks.
4. **`SYS_VEN` has 4 SRAM banks cleared ONE-BY-ONE on power-on:** Unlike `SYS_VDE` (single bank bit 8 / ack bit 12), `SYS_VEN` clears bits `8`, `9`, `10`, `11` sequentially in `VEN_PWR_CON (0x0304)`, waiting for ACK bits `12`, `13`, `14`, `15` after each individual bank to prevent inrush voltage droop (`clk-mt6757-pg.c:1087-1115`). On power-off, all 4 bits (`0xF << 8`) are asserted together and all 4 ACKs (`0xF << 12`) are polled together (`clk-mt6757-pg.c:1045-1050`).
5. **`SMI_LARB3` requires BOTH `VENC_GCON` bit 0 (`LARB3`) AND bit 4 (`VENC`) enabled** before accessing `0x17001000` (`m4u_hw.c:950-958`, `pro7s-stock-boot-dtb.dts:2209`).

### 3.2 Exact `SYS_VDE` Power-On Sequence (`VDEC`)

1. Ensure `TOPCKGEN` `mm_sel` (`CLK_CFG_0[31] = 0`, valid parent e.g. `syspll1_d2` 273 MHz or `vencpll_ck`) and `vdec_sel` (`CLK_CFG_1[15] = 0`, parent e.g. `syspll1_d2` 273 MHz or `vencpll_ck` 315/400 MHz) are ungated and updated via `CLK_CFG_UPDATE` bits 3 & 5.
2. Power on `SYS_DIS` (`SPM + 0x30C`, release `TOPAXI_PROT` bits 1..2 if `SYS_DIS` was off) and ungate `MMSYS_SMI_COMMON` (`0x14000108 = BIT(0)`).
3. Write `SPM + 0x0000 = 0x0B160001` (`POWERON_CONFIG_EN`).
4. In `VDE_PWR_CON (0x10006300)`:
   - Set `PWR_ON` (`BIT(2)`), then set `PWR_ON_2ND` (`BIT(3)`).
   - Poll `PWR_STATUS (0x180)` & `PWR_STATUS_2ND (0x184)` until `BIT(7) == 1` in both.
   - Clear `PWR_CLK_DIS` (`BIT(4)`), clear `PWR_ISO` (`BIT(1)`), set `PWR_RST_B` (`BIT(0)`).
   - Clear `VDE_SRAM_PDN` (`BIT(8)`) and poll until `VDE_SRAM_PDN_ACK` (`BIT(12)`) == `0`.
5. Ungate `VDEC_GCON` (INVERSE polarity!):
   - Write `0x16000000 = BIT(0)` (`VDEC_CKEN_SET`).
   - Write `0x16000008 = BIT(0)` (`LARB1_CKEN_SET`).
6. **Re-program `SMI_LARB1` (`0x16010000`) ports `0..6` `NON_SEC_CON` (`0x380..0x398`)** (for PA-direct bypass write `0x0` or `0x2`; HW reset default is `0x1` = M4U enabled!).

**`SYS_VDE` Power-Off (strict reverse):** Quiesce VDEC & LARB1 DMA → mask GIC INTID `251` → write `0x1600000C = BIT(0)` (`LARB1_CKEN_CLR`) → write `0x16000004 = BIT(0)` (`VDEC_CKEN_CLR`) → `VDE_PWR_CON`: set `BIT(8)` & poll `BIT(12)==1` → set `PWR_ISO`, set `PWR_CLK_DIS`, clear `PWR_RST_B`, clear `PWR_ON`, clear `PWR_ON_2ND` → poll `PWR_STATUS` & `PWR_STATUS_2ND` `BIT(7)==0` → release refcount on `MMSYS_SMI_COMMON` / `SYS_DIS`.

### 3.3 Exact `SYS_VEN` Power-On Sequence (`VENC` / `JPGENC` / `JPGDEC`)

1. Ensure `TOPCKGEN` `mm_sel` (`CLK_CFG_0[31] = 0`) and `venc_sel` (`CLK_CFG_1[23] = 0`, mux=`0` -> `mm_sel`, `CLK_CFG_UPDATE` bit 6) are active.
2. Ensure `SYS_DIS` is powered on and `MMSYS_SMI_COMMON` (`0x14000108 = BIT(0)`) is ungated.
3. Write `SPM + 0x0000 = 0x0B160001`.
4. In `VEN_PWR_CON (0x10006304)`:
   - Set `PWR_ON` (`BIT(2)`), then `PWR_ON_2ND` (`BIT(3)`).
   - Poll `PWR_STATUS (0x180)` & `PWR_STATUS_2ND (0x184)` until `BIT(21) == 1` in both.
   - Clear `PWR_CLK_DIS` (`BIT(4)`), clear `PWR_ISO` (`BIT(1)`), set `PWR_RST_B` (`BIT(0)`).
   - Clear SRAM PDN banks **sequentially**:
     - Clear `BIT(8)` → poll `BIT(12) == 0`
     - Clear `BIT(9)` → poll `BIT(13) == 0`
     - Clear `BIT(10)` → poll `BIT(14) == 0`
     - Clear `BIT(11)` → poll `BIT(15) == 0`
5. Ungate `VENC_GCON` (INVERSE polarity!):
   - For `VENC`: write `0x17000004 = BIT(4) | BIT(0)` (`VENC_GCON_SET1_VENC | VENC_GCON_SET0_LARB`).
   - For `JPGENC`: write `0x17000004 = BIT(8) | BIT(0)` (plus `BIT(4)` if touching LARB3 via M4U helper).
   - For `JPGDEC`: write `0x17000004 = BIT(12) | BIT(0)`.
6. **Re-program `SMI_LARB3` (`0x17001000`) ports `0..12` `NON_SEC_CON` (`0x380..0x3B0`)** (write `0x0` or `0x2` for PA-direct bypass; HW reset default is `0x1`!).

**`SYS_VEN` Power-Off (strict reverse):** Quiesce VENC/JPG & LARB3 DMA → mask GIC INTID (`247`/`249`/`250`) → write `0x17000008 = <gated bits>` (`VENC_GCON_CG_CLR`) → `VEN_PWR_CON`: set `0xF << 8` & poll `(val & (0xF << 12)) == (0xF << 12)` → set `PWR_ISO`, set `PWR_CLK_DIS`, clear `PWR_RST_B`, clear `PWR_ON`, clear `PWR_ON_2ND` → poll `PWR_STATUS` & `PWR_STATUS_2ND` `BIT(21)==0` → release refcount on `MMSYS_SMI_COMMON` / `SYS_DIS`.

---

## 4. Clock Tree & Parent Frequencies (`TOPCKGEN` + `APMIXEDSYS` + `MMDVFS_O1`)

From `clk-mt6757.c:255-339, 519-566`, `mtk_freqhopping.c:99-102`, and `mmdvfs_mgr_v2.c:1547-1578`:
- `MAINPLL` = `1092 MHz` (`MAINPLL_DEF_FREQ = 1092000 kHz`), `UNIVPLL` = `2496 MHz` (`univpll_ck = 1248 MHz`, `univ_192m_ck = univpll/13 = 192 MHz`).
- `VENCPLL` (`APMIXED + 0x260`, 14 fractional PCW bits on 26 MHz reference):
  - Default boot VCO: `1518.002 MHz` (`VENCPLL_DEF_FREQ`, `~380 MHz` at `/4`).
  - `MMDVFS_O1` (`MT6757`) DFS hopping DDS steps:
    - **MEDIUM (`0x183B13`):** `26 × (0x183B13 / 16384) = 2520.00 MHz` VCO → **`315 MHz`** (`/8`).
    - **HIGH (`0x1EC4EC`):** `26 × (0x1EC4EC / 16384) = 3200.00 MHz` VCO → **`400 MHz`** (`/8`).

| Mux | Register / Bits | Gate / Update | Parent Indices & Verified Frequencies |
|---|---|---|---|
| `mm_sel` | `CLK_CFG_0 (0x40)` `[26:24]` | bit `31` / `UPD[3]` | `0`: 26M, `1`: `syspll2_d2` (182M), `2`: `vencpll_ck` (315/380/400M), `3`: `syspll1_d2` (273M), `4`: `univpll1_d2` (312M), `5`: `syspll_d3` (364M), `6`: `syspll_d2` (546M) |
| `vdec_sel` | `CLK_CFG_1 (0x50)` `[10:8]` | bit `15` / `UPD[5]` | `0`: 26M, `1`: `vencpll_ck` (315/380/400M), `2`: `syspll2_d2` (182M), `3`: `syspll1_d2` (273M), `4`: `syspll1_d4` (136.5M), `5`: `univpll_d3` (416M), `6`: `syspll_d5` (218.4M) |
| `venc_sel` | `CLK_CFG_1 (0x50)` `[19:16]` | bit `23` / `UPD[6]` | `0`: `mm_sel` (sole CCF parent in `clk-mt6757.c:519-521`) |

---

## 5. Supported Codecs, Resolutions, Pixel Formats, & DMA (`M4U` vs PA-Direct Bypass)

### 5.1 Hardware Codecs & Resolutions (Verified from `videocodec_kernel_driver.c` & `mmdvfs_mgr_v2.c`)

- **VDEC Hardware (`VAL_DRIVER_TYPE_*` accepted by `vcodec_lockhw` at `videocodec_kernel_driver.c:835-841`):**
  - **H.264 / AVC** (`VAL_DRIVER_TYPE_H264_DEC`), **H.265 / HEVC** (`VAL_DRIVER_TYPE_HEVC_DEC`), **VP8** (`VAL_DRIVER_TYPE_VP8_DEC`), **MPEG-4 / H.263** (`VAL_DRIVER_TYPE_MP4_DEC`), **MPEG-1/2** (`VAL_DRIVER_TYPE_MP1_MP2_DEC`), **VC-1 / VC-1 Adv** (`VAL_DRIVER_TYPE_VC1_DEC`, `VAL_DRIVER_TYPE_VC1_ADV_DEC`).
  - Note: `VAL_DRIVER_TYPE_VP9_DEC` is defined in `val_types_public.h:166`, but is **NOT** routed through `vcodec_lockhw()` on MT6757 (VP9 decode on Helio P25 is software/hybrid, whereas H.264 & HEVC are full hardware).
  - Max resolution: `VDEC_DRV_RESOLUTION_SUPPORT_2160P` (`3840×2160` / **4K30** and **1080p60**; `vdec_drv_if_public.h:267-268`, `val_types_public.h:503`, `mmdvfs_mgr_v2.c:63-64`).
- **VENC Hardware (`videocodec_kernel_driver.c:693-724, 947-949`):**
  - **H.264 / AVC hardwire** (`VAL_DRIVER_TYPE_H264_ENC`) — full hardware ISR handling (`SPS/PPS/FRM/DRAM/PAUSE/SWITCH` at `0x1700205C/0x60`).
  - `VAL_DRIVER_TYPE_HEVC_ENC` is routed through the lock path, while `enc_isr()` logs only a stub for HEVC (H.264 is the primary hardwired encoder; `MMDVFS_O1` `get_venc_step()` at `mmdvfs_mgr_v2.c:599-620` switches to HIGH voltage at `>= 4096×1716` for **4K30** recording, and runs LOW_LOW/LOW for **1080p30/60**).
- **JPEG Hardware (`0x17003000` `JPGENC` & `0x17004000` `JPGDEC`):** Independent hardware engines sharing `SYS_VEN` and `SMI_LARB3` (ports 5..8), directly register-programmed in `jpeg_drv_enc.c` and `jpeg_drv_dec.c`.

### 5.2 Pixel Formats (`vdec_drv_if_public.h:362-368`, `venc_drv_if_public.h:56-72`, `jpeg_drv_common.h:36-41`)

- **VDEC Output:**
  - `VDEC_DRV_PIXEL_FORMAT_YUV_420_PLANER_MTK` — MediaTek native **MT21** (`16×32` block-tiled NV12-like Y/UV layout; hardware default for H.264/HEVC MC/PP; normally converted to linear/RGB by MDP or GPU shader).
  - `VDEC_DRV_PIXEL_FORMAT_YUV_420_PLANER_UFO` — MediaTek **UFO** (lossless/lightweight compressed block-tiled YUV with length tables, used for 4K bandwidth savings).
  - `VDEC_DRV_PIXEL_FORMAT_YUV_420_PLANER` (linear 4:2:0) and `VDEC_DRV_PIXEL_FORMAT_YUV_YV12` (linear YV12, via PP/raster output where supported).
- **VENC Input:** Linear YUV420 (`NV12`, `NV21`, `YV12`, `I420`) and YUV422 (`YUYV`/`UYVY`) — `VENC` consumes standard linear buffers directly!
- **JPGENC Input:** `YUYV` (`0`), `YVYU` (`1`), `NV12` (`2`), `NV21` (`3`) in `JPGENC_CTRL[4:3]` (`jpeg_drv_common.h:88-91`).

### 5.3 DMA Model: `M4U` vs Non-Secure Physical-Address Direct Bypass

- **Live Silicon DRAM Mode:** `pro7s-stock-20261130/k2-console-ramoops.txt` proves `[M4U] 4G DRAM Mode is: 0`. Standard 32-bit physical addresses below `4 GiB` (`< 0x100000000ULL`) map 1:1 on the SMI AXI bus without 33-bit LPAE extensions.
- **Per-Port M4U Switch (`SMI_LARB_NON_SEC_CONx(port) = 0x380 + (port << 2)`):**
  - Bit `0` (`MMU_EN`): **`0` = PA-direct physical bypass** (contiguous PA directly to DRAM), **`1` = M4U virtual MVA translation**.
  - Bit `1` (`CMD_GROUPING_EN`): `1` enables SMI command grouping (`smi_common.c:2549-2554`).
  - **CRITICAL HARDWARE TRAP:** On `MT6757` (`SMI_OLY`), **`MMU_EN` resets to `1` (virtual MVA mode)** whenever `SYS_VDE` or `SYS_VEN` powers on (`smi_common.c:2550-2553`). For Day-1 XNU bring-up without a full M4U page-table driver, XNU MUST clear bit `0` (`0x0` or `0x2`) on:
    - `SMI_LARB1` (`0x16010000`) ports `0..6` (`0x380, 0x384, 0x388, 0x38C, 0x390, 0x394, 0x398`) after every `SYS_VDE` power-on.
    - `SMI_LARB3` (`0x17001000`) ports `0..12` (`0x380..0x3B0`) after every `SYS_VEN` power-on.
  - Also program `SMI_COMMON` (`0x14028000`) basic settings (`0x100 = 0xB`, `0x220 = 0x1454`, `L1ARB1 = 0x111B`, `L1ARB3 = 0x117A`/`0x1180`) if bootloader left defaults unconfigured.

---

## 6. Exact `file:line` Citations Table

| Topic | Source File | Lines | Verified Fact |
|---|---|---|---|
| VDEC/LARB1/VENC/LARB3/JPG DTB bases & IRQs | `/home/vlad/brawl2/meizu-ios-research/pro7s-stock-boot-dtb.dts` | `2203-2210, 3625-3630, 3725-3781` | Exact physical bases, sizes, clock bindings, SPI numbers (`0x93`, `0xD7`..`0xDC`) |
| Symbolic DTB nodes & GIC_SPI flags | `n8n:/srv/forge/android/pro7s-kernel-lts44/arch/arm64/boot/dts/mediatek/mt6757.dtsi` | `3146-3238` | `GIC_SPI 215..220`, `IRQ_TYPE_LEVEL_LOW`, `vdec_full_top` |
| Live silicon INTIDs | `n8n:/srv/forge/android/meizu-fleet/captures/pro7s-stock-20261130/interrupts.txt` | lines `57, 144, 146` | `GICv3 179 m4u`, `GICv3 251 Vcodec` (VDEC), `GICv3 247 Vcodec` (VENC) |
| Live silicon 4G DRAM Mode | `n8n:/srv/forge/android/meizu-fleet/captures/pro7s-stock-20261130/k2-console-ramoops.txt` | `0.198623s` | `[M4U] 4G DRAM Mode is: 0`, `ProtectPA = 0xff12de00` |
| AP-side `val_drv` architecture, mmap, ISRs | `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/videocodec/mt6757/videocodec_kernel_driver.c` | `176-226, 440-596, 598-749, 835-1199, 2250-2297, 2359-2526` | `VENC_BASE=0x17002000`, `VDEC_BASE_PHY=0x16000000`, `VDEC_REGION=0x29000`, `VDEC_MISC=+0`, `VDEC_VLD=+0x1000`, `dec_isr` (`GCON&0x10`, `MISC+0xA4`), `enc_isr` (`0x5C/0x60`), power sequences |
| `TOPCKGEN` muxes, PLLs, GCON INVERSE CGs | `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757.c` | `255-339, 519-568, 1133-1166, 1219-1228, 1277-1318, 1779-1848` | `mm_sel`, `vdec_sel`, `venc_sel`, `VDEC_GCON` (`0x0/0x4/0x8/0xC`), `VENC_GCON` (`0x0/0x4/0x8`, `0x1111`), `CLK_GATE_INVERSE` |
| `SCPSYS` MTCMOS `SYS_VDE`, `SYS_VEN`, `SYS_DIS` | `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757-pg.c` | `128-151, 213-263, 728-811, 970-1119` | `VDE_PWR_CON=0x300` (`STA=BIT7`, 1 SRAM bank), `VEN_PWR_CON=0x304` (`STA=BIT21`, 4 sequential SRAM banks), `hf_fmm_ck` requirement |
| `SMI_LARB1/3` ports & `NON_SEC_CON` bypass | `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_reg.h`, `m4u_port.h`, `m4u_platform.h`, `m4u_hw.c` | `m4u_reg.h:335-341`, `m4u_platform.h:37-76`, `m4u_hw.c:913-959, 1409-1425, 2340-2428` | `0x380+(port<<2)` bit 0 `MMU_EN`, 7 LARB1 ports, 13 LARB3 ports, LARB3 dual-clock (`SET0_LARB` + `SET1_VENC`) |
| `SMI_OLY` defaults & HW reset `MMU_EN=1` trap | `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_configuration.c`, `smi_common.c` | `smi_configuration.c:1927-2326`, `smi_common.c:2526-2561` | `SMI_COMMON` `0x100=0xB`, `0x220=0x1454`, `L1ARB1/3`, OSTDL tables, `NON_SEC_CON` HW default `1` (VA) + bit 1 cmd grouping |
| `JPGENC` & `JPGDEC` registers & ISRs | `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/jpeg/v2/jpeg_drv_reg.h`, `jpeg_drv_enc.c`, `jpeg_drv_dec.c` | `jpeg_drv_reg.h:38-91, 180-292`, `jpeg_drv_enc.c:20-65, 140-211`, `jpeg_drv_dec.c:42-60` | `JPGENC` (`0x100/0x104/0x11C/0x314`), `JPGDEC` (`0x90/0x240/0x274/0x31C`) |
| PLL nominal rates & `MMDVFS_O1` DFS steps | `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/freqhopping/mt6757/mtk_freqhopping.c`, `mmdvfs_mgr_v2.c` | `mtk_freqhopping.c:99-102`, `mmdvfs_mgr_v2.c:599-620, 1547-1578` | `MAINPLL=1092M`, `VENCPLL_DEF=1518M`, O1 DDS `0x1EC4EC` (400M) / `0x183B13` (315M), 4K threshold `4096×1716` |

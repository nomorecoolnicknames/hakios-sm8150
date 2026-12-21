# M16 — MediaTek Cameras (`IMX386` Dual-Cam on PRO 7 & MX6 + `SENINF`/`CAMSV` Raw Bayer DMA) & Flash LED

**Scope:** Read-only hardware & driver feasibility study for porting camera capture and flashlight/torch onto HakiOS's existing `/dev/hakios-camera` (`hakios.camera.h`), `camera_isp.c` (CPU NEON software ISP), and `/dev/hakios-torch` ABI across **Meizu MX6 (`m685`, MT6797)**, **Meizu PRO 7 / PRO 7 Plus (`m1792`/`m1793`, MT6757CD/MT6799)**, and **Meizu 16th (`m1882`, SDM845)**.

---

## Executive Summary

1. **Yes — `SENINF -> CAMSV` is the exact MediaTek analogue to Qualcomm's `CSIPHY -> CSID -> IFE RDI0` path used in `vayu_camera.c`.** It completely bypasses the closed-source ISP (Pass-1/DIP) and dumps pure RAW10 frames directly to DRAM via `IMGO` DMA, feeding straight into HakiOS's existing `/dev/hakios-camera` (`RWFRAME1`) and `camera_isp.c`.
2. **A minimal XNU `SENINF + CAMSV` driver is structurally smaller and cleaner than `vayu_camera.c`.** There is no TZ/PAS firmware, no RPMh TCS/cmd-db voting, and MediaTek's `M4U` (IOMMU) can be bypassed per-port via `SMI` **Physical Address (PA) mode** (or given a trivial 1:1 flat table), avoiding complex SMMU SID/CB programming.
3. **Best first target for MediaTek camera bring-up: Meizu MX6 (`m685`, MT6797).** Unlike PRO 7 and 16th, Meizu published official kernel sources on GitHub (`meizuosc/m685`), the MT6797 `seninf_top` register base (`0x1a040000`) is publicly documented in the 96Boards Helio X20 Functional Specification, and MX6 uses a simple discrete **TI LM3644** dual-LED flash driver (`0x63`, 3 I2C writes).
4. **Meizu PRO 7 / PRO 7 Plus has a standout feature — dual Sony `IMX386` (RGB + true Monochrome)** — which maps cleanly onto `HAKIOS_CAMERA_SENSOR`, with one small `camera_isp.c` tweak needed for true monochrome readout (skip demosaic/AWB/CCM). Official Meizu kernel sources were **not** published for `m1792`/`m1793`, so exact sensor power rails, I2C strap addresses, and `CAMSV` base/packing bits must be read from the phone's live DTB/HAL.
5. **Meizu 16th (`m1882`, SDM845)** uses Qualcomm Spectra 280 (`camss`), making it a direct architectural cousin of `vayu_camera.c` (SM8150 Spectra 380 / `qcom,vfe175`) rather than MediaTek `SENINF`/`CAMSV`.

---

## 1. Camera Sensors Matrix

| Device (Codename / SoC) | Position | Sensor Model | Res / Format | Lens / Pixel | I2C (7-bit) & Chip ID | Bayer / CFA | Kernel Source Availability |
|---|---|---|---|---|---|---|---|
| **Meizu MX6** (`m685`, MT6797) | Rear Main | **Sony `IMX386`** | 12 MP (`4032×3016`) | f/2.0, 1.25 µm, 1/2.9" | `0x34` typical (strap-dep.); ID `0x0386` @ `0x0016` *(FACT: typical module/MTK `kd_imgsensor.h`)* | `RGGB` | **Official:** `github.com/meizuosc/m685` *(FACT)* |
| **Meizu MX6** (`m685`, MT6797) | Front | **OmniVision `OV5695`** | 5 MP (`2592×1944`) | f/2.0 | `0x36` (8-bit `0x6C/0x6D`); ID @ `0x300A/0x300B` *(FACT: standard OV5695)* | `BGGR` (typical) | **Official:** `github.com/meizuosc/m685` *(FACT)* |
| **Meizu PRO 7 / Plus** (`m1792` MT6757CD / `m1793` MT6799) | Rear Main | **Sony `IMX386` (RGB)** | 12 MP (`4032×3016`) | f/2.0, 1.25 µm, 1/2.9" | `0x34` typical (verify on DT); ID `0x0386` | `RGGB` | No official `meizuosc` kernel *(FACT)*; pull DT/HAL from device |
| **Meizu PRO 7 / Plus** (`m1792` / `m1793`) | Rear Aux | **Sony `IMX386` (Mono)** | 12 MP (`4032×3016`) | f/2.0, 1.25 µm, 1/2.9" | Verify strapped addr (often `0x20`/`0x1A`/`0x34` on separate I2C bus); ID `0x0386` | **Monochrome** (no CFA) | Same silicon, no Bayer filter *(FACT: DXOMark / teardowns)* |
| **Meizu PRO 7 / Plus** (`m1792` / `m1793`) | Front | **Samsung `S5K3P8`** *(early firmware/leaks; verify vs `OV16880` on live DT)* | 16 MP (`4640×3488`) | f/2.0, 4-in-1 binning | `0x10` or `0x2D` (strap-dep.) | Bayer / Tetracell-capable | Verify in live `/vendor` `imgsensor` list *(UNVERIFIED on HW)* |
| **Meizu 16th** (`m1882`, SDM845) | Rear Main | **Sony `IMX380`** | 12 MP (~`4000×3000`, 4:3) | f/1.8, 1.55 µm, 1/2.3", 4-axis OIS | `0x1A` typical (Sony CCI baseline) | RGB Bayer | Community DTs (`MoKee/android_device_meizu_m1882`, `rtx4d/...`); no complete official `meizuosc` SDM845 tree |
| **Meizu 16th** (`m1882`, SDM845) | Rear Tele | **Sony `IMX350`** | 20 MP (`5184×3880`) | f/2.6, 3× lossless zoom / depth | `0x1A` typical (verify CCI bus/addr) | RGB Bayer | Same community DTs |
| **Meizu 16th** (`m1882`, SDM845) | Front | **Sony `IMX376`** | 20 MP (`5184×3880`) | f/2.0 | `0x1A` typical (verify CCI bus/addr) | RGB Bayer (Quad-Bayer/RMA capable) | Same community DTs |

> [!NOTE]
> **IMX386 RGB + Monochrome (PRO 7):** Both rear cameras share the Sony IMX386 Exmor RS silicon (`SENSOR_DRVNAME_IMX386_MIPI_RAW "imx386mipiraw"`, `IMX386_SENSOR_ID 0x0386`). The monochrome unit omits the Bayer CFA entirely, yielding higher SNR/contrast in low light and pure luminance for bokeh/depth fusion.
> - **I2C Note:** Sensor slave addresses are strap-pin configurable on Sony/Samsung modules — always confirm the exact 7-bit address and bus index from the device's live DT or `kd_imgsensor` probe log (or run an ACK scan after powering rails + MCLK + reset, as HakiOS already did for vayu in `2026-10-24-vayu-camera.md`).

> [!IMPORTANT]
> **PRO 7 Front Sensor Uncertainty:** Mainstream firmware leaks and hardware specs point to **Samsung `S5K3P8`** (16 MP, f/2.0, 4-in-1 binning) rather than `OV16880`. Treat as `INFERENCE` until confirmed from a live `PRO 7` vendor/kernel image (`CUSTOM_KERNEL_SUB_IMGSENSOR`).

---

## 2. Feasibility of Minimal XNU `SENINF -> CAMSV` RAW10 Capture Driver

### 2.1 Existing HakiOS Contract (Zero Userland Rewrite Needed)

From [`hakios.camera.h`](file:///home/vlad/brawl2/rb-k33/repo/userland/src/hakios.camera.h) and [`camera_isp.h`](file:///home/vlad/brawl2/rb-k33/repo/userland/src/camera_isp.h):
- **Device:** `/dev/hakios-camera` (`open` powers up & starts streaming, `close` powers down).
- **Frame header (`struct hakios_camera_frame`, magic `"RWFRAME1"`):**
  - `width`, `height`, `stride`, `format = 1` (MIPI RAW10: 4 pixels in 5 bytes), `bayer` (`0=RGGB, 1=GRBG, 2=GBRG, 3=BGGR`), `black`, `sequence`, `time` (`mach_absolute_time()`), `exposure_lines`, `line_ns`, `gain`, `gain_unity`, `gain_max`, `frame_lines`, `frame_lines_min/max`, `margin`, `sensor` (`0..3`), `mode` (`0=preview, 1=full still`), `focus` (`HAKIOS_CAMERA_NO_FOCUS` if fixed).
- **Commands (`struct hakios_camera_command`):** `EXPOSURE=1`, `KEEP=2`, `SENSOR=3`, `FOCUS=4`.
- **Software ISP:** `camera_isp.c` already performs NEON half-res preview debayer, full-res bilinear still demosaic, AE, AWB, LSC (17×13 grid), 3×3 CCM, gamma/roll-off, NR, sharpening, local contrast, vibrance, and NV12/BGRA output.

### 2.2 Pipeline Comparison: Qualcomm `vayu_camera.c` vs MediaTek `SENINF -> CAMSV`

| Layer | Qualcomm SM8150 (`vayu_camera.c`) | MediaTek MT6797 / MT6757 / MT6799 | Complexity Delta |
|---|---|---|---|
| **Power & Clocks** | RPMh TCS/cmd-db regulator votes + `cam_cc` PLL/RCG/CBCR + `titan_top` GDSC | `mtcmos` ISP power domain + `imgsys`/`cam` CG clock gates + `mclk` (TGPLL/UNIVPLL) | **Simpler on MTK** (direct MMIO, no RPMh IPC) |
| **Sensor Control** | CCI0/CCI1 I2C masters + TLMM pins | Standard MTK I2C controller + GPIO/PMIC LDOs | **Simpler on MTK** (normal I2C driver, no CCI command queue) |
| **MIPI CSI-2 RX** | `CSIPHY` + `CSID` (IPP/RDI0 routing) | **`SENINF`** (`seninf_top`, CSI-2 D-PHY RX, `settle_delay_ck`, `SENINF_TOP_MUX_CTRL`) | **Comparable / Simpler** |
| **Raw DMA Engine** | `IFE-lite0` RDI0 + Bus WM0 | **`CAMSV`** (`TG` grab window + `FMT_SEL` + `IMGO` DMA + `FBC`) | **Simpler on MTK** (literally ~15–20 registers to dump raw frames) |
| **IOMMU / DRAM** | ARM SMMU (`SID 0x840..0xe60`, page tables) | **`M4U` via `SMI` local arbiter (`larb`)** — supports **bypass / PA mode** directly to physical RAM! | **Much simpler** if SMI PA mode is used |
| **Firmware** | None for RDI0 (ICP A5 skipped) | **None** | Tied (zero firmware blobs!) |
| **Sensor Reg Table** | Qualcomm `.bin` (`com.qti.sensormodule`) | Standard open C register tables (`imx386_mipi_raw` / `ov5695_mipi_raw` in MTK BSP) | **Easier on MTK** (plain C arrays, no binary parser) |

### 2.3 Public Register Architecture & Mainline Linux Reference

1. **Mainline Linux ISP 3.0 Reference (`drivers/media/platform/mediatek/isp/`):**
   - Patch series **"Add Mediatek ISP3.0"** (iterated through **v8**, Julien Stephan / BayLibre, based on Louis Kuo's RFC + Phi-bang Nguyen / Moudy Ho; targeting **MT8365 / Genio 350**).
   - Deliberately splits into just two tiny functional blocks:
     - **`SENINF`** (`mtk_seninf.c`, `mtk_seninf_reg.h`): physical MIPI CSI-2 lane config, clock dividers, `settle_delay_ck`, `hs_trail_parameter`, `SENINF_TOP_MUX_CTRL` (or `SENINF_TOP_CAM_MUX_CTRL`) routing CSI inputs to `CAMSV`.
     - **`CAMSV`** (`mtk_camsv.c`): bypasses the full ISP and streams raw Bayer/YUV directly from `SENINF` to DRAM via `IMGO` DMA.
   - **Minimal `CAMSV` register sequence (from mainline `mtk-camsv`):**
     1. `CAMSV_TG_SEN_MODE` — CMOS input format & sync mode.
     2. `CAMSV_TG_SEN_GRAB_PXL` / `CAMSV_TG_SEN_GRAB_LIN` — active pixel/line grab window (`(w * w_factor) << 16`).
     3. `CAMSV_TG_PATH_CFG` — path config (e.g., disable YUV unsigned→signed conversion for RAW).
     4. `CAMSV_FMT_SEL` — raw bit depth / packing (RAW8/RAW10/RAW12).
     5. `CAMSV_IMGO_XSIZE` / `CAMSV_IMGO_STRIDE` / `CAMSV_IMGO_BASE_ADDR` — DMA line width, byte pitch, DRAM buffer PA/MVA.
     6. `CAMSV_IMGO_FBC` — frame-based control (ring/single buffer counter).
     7. `CAMSV_MODULE_EN` (`IMGO_EN`) + `CAMSV_DMA_EN` + `CAMSV_SW_CTL` — start/reset pipeline.
   - **MT6797 `seninf_top` Base Addresses (FACT — 96Boards Helio X20 Functional Specification):**
     - `seninf_top`: **`0x1a040000`**
     - `seninf1`: `0x1a040200` (TG `0x1a040300`, MUX `0x1a040800`, CSI-2 `0x1a040a00`)
     - `seninf2`: `0x1a041200` (TG `0x1a041300`, MUX `0x1a041800`, CSI-2 `0x1a041a00`)
     - `seninf3`: `0x1a042200` (TG `0x1a042300`, MUX `0x1a042800`, CSI-2 `0x1a042a00`)
     - `seninf4`: `0x1a043200` (TG `0x1a043300`, MUX `0x1a043800`, CSI-2 `0x1a043a00`)
     - `seninf5`: `0x1a044200` (TG `0x1a044600`)
   - *Note:* Exact `CAMSV` instance base offsets (and `SENINF` deltas) on **MT6797** (ISP 3.x), **MT6757** (ISP 4.0), and **MT6799** (ISP 4.x/5.0) must be verified from the respective Android kernel BSP `camera_isp` / DT headers (`meizuosc/m685` for MT6797; vendor DT/disassembly for MT6757/MT6799). Do **not** blindly assume MT8365 byte offsets match MT6757/MT6799 identically.

### 2.4 Three Critical Gotchas to Verify Early

1. **M4U / SMI Physical Address (PA) Mode:**
   - By default, `CAMSV_IMGO` feeds through a camera `larb` (`SMI`) into `M4U` expecting an MVA.
   - For the minimal XNU driver, flip the `CAMSV_IMGO` port in the camera `SMI larb` register to **bypass / PA mode** (direct DRAM physical address) — or allocate one tiny 1:1 flat M4U page table covering the DMA ring buffers. Remember to flush/invalidate CPU D-cache before reading frames in `read()`.
2. **RAW10 Packing Format (`format = 1`):**
   - HakiOS's `camera_isp.c` expects **MIPI RAW10** (`4 pixels packed into 5 bytes`, where byte 4 holds the 2 LSBs of each pixel).
   - MediaTek `CAMSV_IMGO` supports both **MIPI-packed RAW10** and **unpacked 16-bit (10-in-16)** (or MTK's own `PAK` formats depending on `FMT_SEL` / `IMGO_CON`). Selecting MIPI-packed RAW10 gives **zero conversion overhead**; if a given MTK generation only outputs unpacked 16-bit or a different packed layout, either add a tiny NEON repack loop or a `format` enum value in `hakios.camera.h`.
3. **Monochrome Sensor (`IMX386` Mono on PRO 7):**
   - `hakios_camera_frame` currently encodes `bayer = 0..3` (RGGB/GRBG/GBRG/BGGR). Adding `bayer = 4` (or a mono flag in `reserved[0]`) lets `camera_isp.c` skip Bayer demosaic, AWB, and CCM, emitting razor-sharp pure Y with neutral U=V=128 — ~30 lines of code!

### 2.5 Effort Estimate (Cleanroom XNU Port)

- **Kernel driver (`mtk_camera.c`):** ~600–900 LOC total for MT6797/MT6757:
  - Power domain + clock gate + MCLK helper (~120 LOC)
  - I2C sensor probe + init/exposure/gain/frame_lines tables (`imx386_mipi_raw`, `ov5695_mipi_raw`) (~200 LOC + reg arrays)
  - `SENINF` CSI-2 RX + mux setup (~150 LOC)
  - `CAMSV` TG + `IMGO` DMA ring (2–3 contiguous buffers, polling first then IRQ) + SMI PA mode (~200 LOC)
  - `/dev/hakios-camera` glue (`RWFRAME1`, `EXPOSURE`, `SENSOR`) (~150 LOC)
- **Risk level:** **Low-Medium** on **MX6 (MT6797)** (full kernel source available in `meizuosc/m685`), **Medium** on **PRO 7 / PRO 7 Plus** (need live DT + vendor `libcam`/`camera_isp` offset check because no official `meizuosc` kernel source exists).

---

## 3. Flash LED Driver ICs (for `/dev/hakios-torch`)

HakiOS's existing [`/dev/hakios-torch`](file:///home/vlad/brawl2/rb-k33/repo/userland/src/torch_test.c) ABI is ultra-minimal: `read()` returns a `uint32_t` (0..1000 thousandths of Android's torch current), `write()` sets it — directly backing `AVFlashlight` / Control Center.

| Device | Flash LED Driver IC | Bus / 7-bit Addr | Torch Control Registers & Sequence | Complexity vs SM8150 PM8150L |
|---|---|---|---|---|
| **Meizu MX6** (`m685`) | **TI `LM3644`** *(FACT: confirmed by iFixit teardown)* | I2C, **`0x63`** (W `0xC6` / R `0xC7`) | **3 I2C writes:**<br>• `0x05` LED1 torch brightness (`bit7=1` mirrors to LED2; `I ≈ code×1.4 mA + 0.977 mA`)<br>• `0x06` LED2 torch brightness (if `0x05` bit7=0)<br>• `0x01` Enable: `0x0A` = Torch mode (`[3:2]=10`) + LED1&LED2 on (`[1:0]=11`); `0x00` = Standby | **Trivial** (~40 LOC; far simpler than SPMI `qpnp-flash-v2`!) |
| **Meizu PRO 7 / Plus** (`m1792`/`m1793`) | **Richtek `RT5081`** sub-PMIC integrated dual FLED *(FACT: RT5081 confirmed on PRO 7 std teardowns; architecturally shared with **MT6370**)* — *also probe discrete `LM3644` @ `0x63` on live board* | I2C (`MT6370`/`RT5081` sub-PMIC; check exact bus/addr e.g. `0x34`/`0x64` page on live DT) | Mainline ref: `drivers/leds/flash/leds-mt6370-flash.c`<br>• Torch: 25–400 mA in 12.5 mA steps (Flash up to 1.5 A/ch)<br>• `0x173` (`STRBTO`) strobe timeout<br>• `0x174 + 4*id` (`FLEDISTRB`) flash current<br>• `0x175 + 4*id` (`FLEDITOR`: ch0=`0x175`, ch1=`0x179`) torch current<br>• `0x17E` (`FLEDEN`) enable bits | **Very low** (~60–80 LOC I2C reg writes) |
| **Meizu 16th** (`m1882`) | Multi-LED **6-LED ring flash** (PMIC pair **`PM845 + PMI8998`**; verify whether driven by PMI8998 QPNP flash or discrete I2C driver) | SPMI or I2C (verify on live DT) | If PMI8998: reuse HakiOS's `redwood_torch.c` (`qpnp-flash-v2` style SPMI driver) | Low (check DT first) |

> [!TIP]
> On **MX6** (`LM3644` @ `0x63`), keeping torch current capped conservatively (e.g., 100–125 mA total, matching `vayu`'s 125 mA safety cap) corresponds to `code ≈ 0x24..0x2C` per LED with `0x05` bit 7 = `0` for dual-tone tuning.

---

## 4. Recommended Bring-Up Order

1. **Step 0 (Read-only survey on target HW):** Dump live DTB/DTS (`imgsensor`, `seninf`, `camsv`, `flashlight`, `smi/m4u`, I2C bus numbers) and pull `/vendor` sensor metadata / flash IC binding.
2. **Step 1 (`/dev/hakios-torch` first — 1 hour win):** Bring up `LM3644` (`0x63`) on MX6 (or `RT5081`/`MT6370` FLED on PRO 7) with read-back check and 125 mA cap; wire into existing `/dev/hakios-torch`.
3. **Step 2 (I2C sensor probe):** Power `IMX386` rails + MCLK + reset, confirm `0x0386` at register `0x0016` (and `OV5695` / `S5K3P8` on front; 2nd `IMX386` mono on PRO 7).
4. **Step 3 (`SENINF -> CAMSV` single RAW10 frame):** Configure `SMI` PA bypass (or 1:1 M4U), `SENINF` mux + CSI-2 RX, `CAMSV` TG + `IMGO` DMA; dump 1 raw frame and verify Bayer/RAW10 packing with existing `tools/camraw.py`.
5. **Step 4 (`/dev/hakios-camera` + `camera_isp.c`):** Stream `RWFRAME1` frames into existing `camera_isp.c` NEON pipeline; add `bayer = 4` (monochrome bypass) as a tiny optional patch for PRO 7's second `IMX386`.

# M09 — MediaTek Display (`DISP_OVL`/`RDMA`/`DSI`) & Meizu PRO 7 Secondary Rear AMOLED ("Fenêtre" / "Tudou")

> **Scope & Epistemic Note:** Read-only research report. Meizu largely stopped publishing official kernel sources on [`meizuosc`](https://github.com/meizuosc) after the PRO 5 / MX4 era, so **no public Meizu PRO 7 (`M1792`/`M1793`) or Meizu MX6 kernel source tree exists on GitHub**. Accordingly, every register offset, SoC address, and panel detail below is marked either **verified** (from mainline Linux DRM, 96Boards MT6797 Functional Spec, panel/driver datasheets, Zephyr bindings, or MT6757 boot logs) or **unverified — confirm via live FDT/LK dump on device**.

---

## 1. Display Matrix (Target Devices)

| Device | Model Code | SoC | Primary Panel | Secondary Rear Panel |
|---|---|---|---|---|
| **Meizu MX6** | `MX6` | MT6797 (Helio X20) | 5.5" `1080×1920` **Sharp Full In-cell TDDI LCD** (single-chip touch + display driver; exact IC TBD from `lcmname`) | None |
| **Meizu PRO 7 (Standard)** | `M1792` / `M1792L` | MT6757 (Helio P25) | 5.2" `1080×1920` **Samsung Super AMOLED** | 1.91" `240×536` **EDO `E1918AM3.A` (`ED191AM8M`) AMOLED**, Raydium **`RM67162`** |
| **Meizu PRO 7 (High)** | `M1792H` | MT6799 (Helio X30) | 5.2" `1080×1920` **Samsung Super AMOLED** | 1.91" `240×536` **EDO `E1918AM3.A` (`ED191AM8M`) AMOLED**, Raydium **`RM67162`** |
| **Meizu PRO 7 Plus** | `M1793` | MT6799 (Helio X30) | 5.7" `1440×2560` **Samsung Super AMOLED** (WQHD) | 1.91" `240×536` **EDO `E1918AM3.A` (`ED191AM8M`) AMOLED**, Raydium **`RM67162`** |

*SoC display controller ceilings:*
- **MT6757 (Helio P25):** Consumer spec advertises up to `1920×1080` primary display, Mali-T880 MP2 GPU.
- **MT6799 (Helio X30):** Consumer spec advertises up to `2560×1600` (WQHD) primary display, PowerVR Series7XT Plus (GT7400Plus / 7XTP-MT4) GPU.
- **MT6797 (Helio X20):** Supports `1080×1920` and higher, Mali-T880 MP4 GPU.

---

## 2. Primary Display: MediaTek `LK` Handoff & Zero-Reinit Scanout

### 2.1 How MediaTek Little Kernel (`LK`) Hands Off the Live Framebuffer

Unlike ARM32 legacy `ATAG_VIDEOLFB` (`0x54410008`), 64-bit MediaTek `LK` (`platform/<soc>/primary_display.c`, `mt_disp_drv.c`) initializes the Display Data Path (`DISP_OVL0 -> ... -> DISP_RDMA0 -> DSI0`), allocates `g_fb_base` in DRAM (carved out via `mblock`), draws the boot logo, and **dynamically patches the Flattened Device Tree (FDT)** before jumping to the kernel.

**Verified DT handoff properties** (parsed by downstream `mtkfb` / `primary_display.c`):

| Property | Meaning |
|---|---|
| `atag,videolfb-fb_base_h` | Upper 32 bits of physical framebuffer base (`fb_pa_base`) |
| `atag,videolfb-fb_base_l` | Lower 32 bits of physical framebuffer base |
| `atag,videolfb-vramSize` | Reserved VRAM size in bytes (covers double/triple buffers) |
| `atag,videolfb-islcmfound` | Whether LK probed the panel |
| `atag,videolfb-fps` | Panel refresh rate (usually `6000` = 60.00 Hz, i.e., `×100` fixed point) |
| `atag,videolfb-lcmname` | Exact panel driver string (tells us the Sharp/Samsung IC immediately!) |
| `MTK_FB_ALIGNMENT` | **32 pixels** horizontal stride alignment (`ALIGN_TO(width, 32)`) |

> **Actionable check:** On `1080×1920` with `MTK_FB_ALIGNMENT = 32`, `ALIGN_TO(1080, 32) = 1088` pixels (`1088 × 4 = 4352` bytes/line), **not** `4320`! Always read the live `DISP_REG_OVL_PITCH(0)` register and FDT instead of assuming `width × 4`. (`1440` is already divisible by 32: `1440 × 4 = 5760` bytes/line.)

### 2.2 Hardware Pipeline & Physical Base Addresses

Standard MediaTek DDP primary pipeline:
```text
DRAM (phys FB) -> DISP_OVL0 -> [COLOR/CCORR/AAL/GAMMA/DITHER] -> DISP_RDMA0 -> DSI0 -> Panel
                      ^                                                |
                      |----------- DISP_MUTEX0 (SOF/EOF latch) --------+
```

**MMSYS register window:** starts at **`0x14000000`** across MT6797 / MT6757 / MT6799 (verified).

| Block | MT6797 (Helio X20) | MT6757 (Helio P25) | MT6799 (Helio X30) | Status |
|---|---|---|---|---|
| `MMSYS_CONFIG` | `0x14000000` | `0x14000000` | `0x14000000` | **Verified** |
| `MDP_RDMA0` | `0x14001000` | TBD (live DT) | TBD (live DT) | MT6797 **verified** (96Boards spec) |
| `DISP_OVL0` | **`0x1400b000`** | **`0x14007000`** | TBD (live DT) | MT6797 (96Boards spec) & MT6757 (`ddp_drv` dmesg) **verified** |
| `DISP_RDMA0` | TBD (live DT) | TBD (live DT) | TBD (live DT) | Must read from live FDT `/soc` |
| `DISP_MUTEX` | TBD (`0x14014000–0x1401b000` range) | TBD (live DT) | TBD (live DT) | Must read from live FDT `/soc` |
| `DSI0` / `DSI1` | TBD (live DT) | TBD (live DT) | TBD (live DT) | Must read from live FDT `/soc` |
| GIC SPI IRQs | TBD (live DT) | TBD (live DT) | TBD (live DT) | Must read from live FDT `interrupts` |

> **Note:** On MT6797, `ddp_reg.h` exists publicly inside community mainline experiments such as `ixoo/gemini-pda-mainline` (`drivers/misc/mediatek/video/mt6797/dispsys/ddp_reg.h`). On MT6757/MT6799, we must dump the device's own `dtb` from `boot.img` / `/sys/firmware/fdt`.

### 2.3 Verified Register Maps (Upstream Linux DRM)

#### `DISP_OVL` (`drivers/gpu/drm/mediatek/mtk_disp_ovl.c`)

| Register | Offset | Notes |
|---|---|---|
| `DISP_REG_OVL_EN` | `0x000c` | Overlay engine enable |
| `DISP_REG_OVL_TRIG` | `0x0010` | Manual trigger |
| `DISP_REG_OVL_ROI_SIZE` | `0x0020` | Output ROI (`height << 16 \| width`) |
| `DISP_REG_OVL_SRC_CON` | `0x002c` | Layer enable bitmask (bit `n` = layer `n`) |
| `DISP_REG_OVL_CON(n)` | `0x0030 + 0x20 * n` | Color format (`CLRFMT`), alpha, **`OVL_CON_BYTE_SWAP = BIT(24)`** |
| `DISP_REG_OVL_SRC_SIZE(n)` | `0x0038 + 0x20 * n` | Layer source size (`height << 16 \| width`) |
| `DISP_REG_OVL_OFFSET(n)` | `0x003c + 0x20 * n` | Layer destination/offset (`y << 16 \| x`) |
| `DISP_REG_OVL_PITCH(n)` | `0x0044 + 0x20 * n` | Line stride in bytes (LSB 16 bits) |
| `DISP_REG_OVL_RDMA0_CTRL` | `0x00c0` | Internal RDMA0 control for layer 0 |
| **`DISP_REG_OVL_ADDR(n)`** | **`0x0f40 + 0x20 * n`** (MT8173+ convention) | **32-bit physical buffer address** (confirm `0x0f40` vs legacy `0x0040` on live dump!) |

> **Per-layer stride is `0x20`.** On MT8173 and later MediaTek platforms, layer 0 buffer address moved to `0x0f40` (`DISP_REG_OVL_ADDR_MT8173`). Always verify on first read-only dump that `*(OVL0 + 0x0f40)` equals `atag,videolfb-fb_base_l` before ever writing it!

#### `DISP_RDMA` (`drivers/gpu/drm/mediatek/mtk_disp_rdma.c`)

| Register | Offset | Notes |
|---|---|---|
| `DISP_REG_RDMA_INT_ENABLE` | `0x0000` | Enable IRQ bits; **`RDMA_FRAME_END_INT = BIT(2)`** (EOF / VSYNC) |
| `DISP_REG_RDMA_INT_STATUS` | `0x0004` | Read pending, write `0` to clear/acknowledge |
| `DISP_REG_RDMA_GLOBAL_CON` | `0x0010` | Engine enable (`RDMA_ENGINE_EN`), memory vs direct-link mode (`RDMA_MODE_MEMORY`) |
| `DISP_REG_RDMA_SIZE_CON_0` | `0x0014` | Line width |
| `DISP_REG_RDMA_SIZE_CON_1` | `0x0018` | Frame height |
| `DISP_REG_RDMA_MEM_CON` | `0x0024` | Input format (used only in memory mode; direct-link comes from OVL) |
| `DISP_REG_RDMA_MEM_START_ADDR` | `0x0f00` | Memory-mode start address (unused when fed directly by `OVL0`) |

#### `DISP_MUTEX` (`drivers/soc/mediatek/mtk-mutex.c`)

| Register | Offset | Notes |
|---|---|---|
| `DISP_REG_MUTEX_EN(n)` | `0x20 + 0x20 * n` | Writing `1` requests hardware shadow-register latch / release (clears on SOF) |
| `DISP_REG_MUTEX_SOF(n)` / `MOD(n)` | `0x2c` / `0x30` (stride `0x20`, **order varies by SoC generation**) | Module mask & start-of-frame trigger (`MUTEX_SOF_SINGLE_MODE = 0`, `MUTEX_SOF_DSI0`, etc.) |

### 2.4 Can XNU `MiniIOMobileFramebuffer` Scan Out Immediately with Zero DSI Re-Init?

**Yes — direct analog of [`vayu_mdp.c`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_mdp.c)!**

Compare the two architectures side by side:

| Role | SM8150 (`vayu_mdp.c`, verified working) | MediaTek `MT6797`/`MT6757`/`MT6799` |
|---|---|---|
| Live boot scanout pipe | `SSPP VIG0` (`+0x4000`) | `DISP_OVL0` (layer 0) |
| Buffer physical address reg | `VIG0_SRC0_ADDR` (`+0x14`, 32-bit `< 4 GB`) | `DISP_REG_OVL_ADDR(0)` (`+0x0f40`, 32-bit `< 4 GB`) |
| Stride register | `VIG0_SRC_YSTRIDE0` (`+0x24`, bits `15:0`) | `DISP_REG_OVL_PITCH(0)` (`+0x0044`, bits `15:0`) |
| Atomic commit / flush | `CTL0_FLUSH` (`+0x18`), write `BIT(0)`, poll until cleared | `DISP_MUTEX` hold/write/release (or shadow write synced to `SOF`/EOF; confirm `MUTEX_EN` semantics on live hardware) |
| VSYNC / frame-done IRQ | `INTF1` frame count (`+0x6a800 + 0xac`) / `vayu_vsync.c` | `DISP_RDMA0` `INT_ENABLE`/`INT_STATUS` bit `2` (`RDMA_FRAME_END_INT`) at 60 Hz |
| IOMMU / SMMU bypass | UEFI leaves `VIG0` in direct PA mode (no SMMU) | LK leaves `OVL0` in direct PA mode (**do not enable M4U**!) |
| Safe `< 4 GB` pool | `fb_spare_pa` carved out below 4 GB | Same requirement: reserve contiguous `< 4 GB` DRAM pool (since `OVL_ADDR` is 32-bit) |
| Restore on exit | `vayu_mdp_quiesce()` restores `FB_PHYS`, stride, `SRC_XY`, flushes | Same: restore `atag,videolfb-fb_base_l`, original `PITCH(0)`, `OFFSET(0)` |

**Four MediaTek-specific gotchas to check on the first read-only probe (`mtk_mdp=1`):**
1. **32-bit physical address & M4U:** Verify `OVL0_L0_ADDR` matches `atag,videolfb-fb_base_l` and that the M4U translation bit is `0`. Keep the XNU scanout pool below `4 GB` (no SMMU/M4U setup needed).
2. **Command Mode vs Video Mode (CRITICAL on AMOLED!):**
   - Sharp TDDI LCD on MX6 is very likely **Video Mode** (continuous refresh; swapping `OVL0_L0_ADDR` updates on the very next VSYNC automatically).
   - Samsung Super AMOLED on PRO 7 / PRO 7 Plus **may be Command Mode** (internal GRAM) or Video Mode. If Command Mode, `DISP_MUTEX` single-mode trigger + `DSI0` frame-start write is required to push each new frame — verify `DSI_MODE_CTRL` and `atag,videolfb-lcmname` on boot!
3. **Pixel byte order:** `MiniIOMobileFramebuffer` / iOS typically outputs `BGRA8888`/`ARGB8888`. Check live `OVL0_L0_CON` (`0x0030`) `CLRFMT` + `OVL_CON_BYTE_SWAP` (`BIT(24)`) to avoid red/blue swap.
4. **Stride alignment:** Honor `MTK_FB_ALIGNMENT = 32` px (`1088×4 = 4352` on `1080p`), or verify `OVL0_L0_PITCH` accepts arbitrary 64-byte-aligned scanout surface strides cleanly.

---

## 3. Meizu PRO 7 Secondary Rear 1.91" AMOLED ("Fenêtre" / Internal "Tudou")

### 3.1 Verified Panel & Driver IC Specifications

The rear display on both **Meizu PRO 7** and **Meizu PRO 7 Plus** is an off-the-shelf miniature AMOLED module that later became famous in the maker ecosystem (reused on boards like LilyGO T-Display-S3 AMOLED & Waveshare ESP32-S3 AMOLED):

| Property | Specification | Source Status |
|---|---|---|
| **Manufacturer** | **Everdisplay Optronics (EDO)** | Verified |
| **Part Numbers** | **`E1918AM3.A`** / **`E1918AM3-A`** / **`ED191AM8M`** / `EDO191-240536` | Verified |
| **Driver IC** | **Raydium `RM67162`** (single-chip AMOLED controller with internal GRAM) | Verified |
| **Size / Active Area** | 1.91" diagonal (`19.80 mm × 44.22 mm` active; `22.40 mm × 51.32 mm` outline) | Verified |
| **Resolution** | **`240 × 536`** pixels (9:20 aspect ratio, ~307 PPI) | Verified |
| **Pixel Layout / Depth** | Real RGB vertical stripe, 16.7M colors (8-bit/ch, RGB888; also supports RGB565) | Verified |
| **Brightness / Contrast** | ~350–385 cd/m² typ., 10,000:1 contrast ratio, 60 Hz | Verified |
| **Internal GRAM** | Built-in frame memory (controller supports up to 480×480 native / windowed `240×536`) | Verified |
| **Partial Update & TE** | Supports selective/partial GRAM window updates + **TE (Tearing Effect)** sync pin | Verified |
| **Native Interfaces** | **1-lane MIPI DSI** (panel FPC) and QSPI/SPI (controller-supported; used on MCUs) | Verified |
| **Connector** | **40-pin FPC** | Verified |
| **Touch Construction** | **On-cell capacitive touch** integrated into the panel assembly | Verified |

> **Public open-source reference:** Zephyr RTOS already includes bindings and init sequences for **`raydium,rm67162`** paired with **`e1918am3.a`** (`240×536`). That gives us a clean, open-source reference for RM67162 command sets, gamma/init sequences, partial-window writes, and brightness control if we ever need to cold-init or power-cycle the rear panel!

### 3.2 How Is It Wired on the Meizu PRO 7 PCB?

| Subsystem | Known / Likely Wiring | Verification Status |
|---|---|---|
| **Rear Display Data Bus** | **1-lane MIPI DSI** (`E1918AM3.A` FPC native mode) — most likely wired to **`DSI1`** (MediaTek `mtk_dsi` supports `DSI0` + `DSI1` instances), **OR** QSPI/SPI if MT6757 lacks an independent `DSI1` | **Unverified without live PRO 7 DTB / PCB trace!** (Check whether `MT6757` DTB defines `dsi1@140xxxxx` or a `spi@*` / bridge node for `rm67162`!) |
| **Rear Display Init/Control** | MIPI DCS LP/HS commands (if `DSI1`) or SPI/QSPI commands (if SPI-wired) | **Unverified without live DTB** |
| **Rear Touch Controller IC** | Integrated **on-cell** touch on the 40-pin/composite rear FPC over **I²C** (+ IRQ + reset GPIO). *(Note: maker variants of `E1918AM3.A` commonly pair with Hynitron `CST816S` or FocalTech `FT3168`/`FT3267` over I²C, but Meizu's exact OEM touch IC — e.g., Goodix/FocalTech/Synaptics/Hynitron — is **NOT publicly documented**.)* | **Unverified without live PRO 7 DTB `/i2c@*` or firmware dump** |
| **Wake Gestures (Stock Flyme)** | Double-tap to wake on rear TP IRQ + flip-over via accelerometer/proximity; panel stays off when unused | Verified (functional behavior) |

> **Critical architectural question to answer first on real PRO 7 hardware:**
> Check the live DTB and `/proc/cmdline` for `dsi1`, `sub_lcm`, `sub_fb`, `rm67162`, or `spi` binding.
> - If wired to **`DSI1`** → we get a true second MediaTek display pipeline (`OVL1`/`RDMA1`/`DSI1`), capable of full 60 Hz hardware scanout (and live camera preview DMA straight to rear!).
> - If wired to **`SPI` / `QSPI`** → **even simpler** in XNU! We only need a tiny SPI TX driver pushing dirty RGB565/RGB888 rectangles (`240×536×2 = 257 KB` full frame!) straight into RM67162's internal GRAM — **zero** MMSYS/DDP complexity needed!

### 3.3 Why the Rear AMOLED Is Awesome for iOS on Meizu PRO 7

Because the `RM67162` has **internal GRAM** and **partial-window update** support, and the panel is **true-black AMOLED** at only `240×536` (`128,640` pixels — **16× fewer pixels** than the `1080p` front screen and **28.6× fewer** than the `1440p` Plus screen!):
- Full RGB565 frame = **257 KB** (RGB888 = **386 KB**).
- Partial clock/status update = a few kilobytes; negligible CPU/bus cost.
- Once lit, the screen holds its image in internal GRAM with zero continuous DRAM DMA required (in command/SPI mode)!

**Realistic iOS feature roadmap for the rear screen (in order of complexity):**
1. **Stage 1 — Kernel debug console / Boot status strip:** Show kernel panic/boot milestones, battery %, and USB status right on the back glass during bring-up!
2. **Stage 2 — Always-On Clock / StandBy & Notification Ticker:** Render a crisp true-black digital clock, date, battery, and incoming notification banner (or a miniature **Live Activity / Dynamic Island** pill — `240×536` is naturally shaped like a vertical island strip!). Wake on rear double-tap / flip / power button.
3. **Stage 3 — Now Playing / Music Mode:** Mirrors album art + track controls when playing audio (homage to Meizu's hardware Music Mode).
4. **Stage 4 — Rear Dual-Camera Selfie Viewfinder:** Downscale/crop the rear camera preview frame (or ISP preview stream) into `240×536` and push to the rear AMOLED, with single-tap shutter on the rear touch IC.
5. **Stage 5 — Second Display Surface (optional):** Expose a lightweight userland daemon/framebuffer ioctl first; only consider a second `IOMobileFramebuffer` instance once primary `IOMFB` is rock-solid (iOS SpringBoard expects specific external display semantics for AirPlay/CarPlay rather than a `240×536` portrait rear panel).

---

## 4. Recommended Bring-Up Sequence (Zero Risk First)

1. **Extract stock `boot.img` / DTB & LK from target device** (no flashing!):
   - Capture `atag,videolfb-*` properties and `/soc` addresses for `ovl0`, `rdma0`, `dsi0`, `dsi1`, `mutex`, `spi*`, `i2c*`, and GIC SPI IRQs.
   - Check `atag,videolfb-lcmname` to confirm exact primary panel IC (Sharp TDDI on MX6, Samsung Super AMOLED on PRO 7/Plus) and rear panel (`rm67162` / `dsi1` / `spi` + rear touch IC compatible string).
2. **Read-only XNU probe (`mtk_mdp=1`):**
   - Map `DISP_OVL0`, `DISP_RDMA0`, `DISP_MUTEX`, `DSI0` (and `DSI1` if present).
   - Verify `OVL0_L0_ADDR == fb_base_l`, `OVL0_L0_PITCH`, `OVL0_L0_CON` (byte order), `RDMA0` mode, `DSI0` video vs command mode, and M4U bypass.
   - Write nothing; log to loader log + serial.
3. **Single-variable flip test (`mtk_mdp=2`):**
   - Reserve a contiguous `< 4 GB` frame buffer, copy boot FB + optional marker square, swap `OVL0_L0_ADDR` (+ latch via `DISP_MUTEX` if needed), verify `RDMA_FRAME_END_INT` / frame counter advances, restore boot FB after 10 s and in quiesce handler.
4. **Zero-copy `MiniIOMobileFramebuffer` hook (`fb_zero=1`):**
   - Wire `mtk_mdp_scanout(phys, stride, x, y)` and 60 Hz `RDMA0` EOF VSYNC IRQ.
5. **Rear AMOLED probe (PRO 7 / PRO 7 Plus only, behind `mtk_subdisp=1`):**
   - Probe whichever bus Step 1 reveals (`DSI1` vs `SPI`/`QSPI`), read `RM67162` ID registers (non-destructive), then test a solid-color / clock fill using Zephyr's `raydium,rm67162` + `e1918am3.a` reference init sequence if LK doesn't leave the rear panel powered on.
   - Separately probe the rear I²C touch controller behind `mtk_subtp=1`.

---

## 5. Sources & References

- Local reference: [`vayu_mdp.h`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_mdp.h), [`vayu_mdp.c`](file:///home/vlad/brawl2/f38-work/ctx/i16_k/vayu_mdp.c) (SM8150 zero-copy scanout pattern)
- Linux mainline DRM: `drivers/gpu/drm/mediatek/mtk_disp_ovl.c`, `mtk_disp_rdma.c`, `drivers/soc/mediatek/mtk-mutex.c`
- MediaTek MT6797 Functional Specification (96Boards): `MMSYS_CONFIG` `0x14000000`, `MDP_RDMA0` `0x14001000`, `DISP_OVL0` `0x1400b000`
- Community MT6797 kernel reference: `ixoo/gemini-pda-mainline` (`drivers/misc/mediatek/video/mt6797/dispsys/ddp_reg.h`)
- MT6757 `ddp_drv` boot logs confirming `ovl0` `reg_pa=0x14007000`
- Everdisplay Optronics (EDO) `E1918AM3.A` / `ED191AM8M` 1.91" `240×536` AMOLED specs & Panox Display / OLED-Info listings
- Zephyr RTOS `raydium,rm67162` binding & `e1918am3.a` panel driver documentation
- Meizu official / GSMArena / teardown coverage confirming PRO 7 (`M1792`, MT6757/MT6799, 5.2" 1080p Super AMOLED), PRO 7 Plus (`M1793`, MT6799, 5.7" 1440p Super AMOLED), MX6 (MT6797, 5.5" 1080p Sharp TDDI LCD), and Meizu's `meizuosc` GitHub scope

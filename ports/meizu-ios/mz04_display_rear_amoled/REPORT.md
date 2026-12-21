# MZ04 Engineering Report — MediaTek Primary Display & Meizu PRO 7 Rear 1.91" AMOLED (`RM67162`) XNU-8796 Driver

## 1. Verified Hardware Truth (Stock DTBs & Vendor Kernels)

Every physical address, IRQ, register offset, bitfield, and MIPI DCS sequence in `mtk_meizu_display_logic.h` was extracted directly from the real stock DTBs and vendor kernels on `n8n` (read-only inspection).

### 1.1 SoC & Display Register Map Comparison (`MT6757CD` PRO 7 vs `MT6797` MX6)

| Block | Meizu PRO 7 (`MT6757CD`, `pro7s`) | Meizu MX6 (`MT6797`, `m685`) | Source Citation |
|---|---|---|---|
| Bootloader LCM (`atag,videolfb-lcmname`) | `"d53g_fhd_dsi_cmd_sec rm67162_hvga_vdo_m1791"` | `"ft8716_fhd_vdo_sharp"` | `pro7s-stock-boot-dtb.dts:18`, `mx6-stock-boot-dtb.dts:18` |
| VRAM carveout (`atag,videolfb-vramSize`) | `0x17bb000` (24.88 MB), `fps = 6000` | `0x17bb000` (24.88 MB), `fps = 6000` | `pro7s-stock-boot-dtb.dts:16-17`, `mx6-stock-boot-dtb.dts:16-17` |
| `MMSYS_CONFIG` | `0x14000000` (SPI `0xd5`) | `0x14000000` (SPI `0xe8`) | `pro7s-stock-boot-dtb.dts:3352`, `mx6-stock-boot-dtb.dts:3718` |
| `DISP_OVL0` / `DISP_OVL1` | `0x1400b000` (SPI `0xbc`) / `0x1400c000` (SPI `0xbd`) | `0x1400b000` (SPI `0xd5`) / `0x1400c000` (SPI `0xd6`) | `pro7s-stock-boot-dtb.dts:3455-3465`, `mx6-stock-boot-dtb.dts:3821-3831` |
| `DISP_OVL0_2L` / `DISP_OVL1_2L` | `0x1400d000` (SPI `0xbe`) / `0x1400e000` (SPI `0xbf`) | `0x1400d000` (SPI `0xd7`) / `0x1400e000` (SPI `0xd8`) | `pro7s-stock-boot-dtb.dts:3467-3477`, `mx6-stock-boot-dtb.dts:3833-3843` |
| `DISP_RDMA0` / `DISP_RDMA1` | `0x1400f000` (SPI `0xc0`) / `0x14010000` (SPI `0xc1`) | `0x1400f000` (SPI `0xd9`) / `0x14010000` (SPI `0xda`) | `pro7s-stock-boot-dtb.dts:3479-3489`, `mx6-stock-boot-dtb.dts:3845-3855` |
| `DSI0` | **`0x14022000`** (SPI `0xd2`) | **`0x1401c000`** (SPI `0xe5`) | `pro7s-stock-boot-dtb.dts:3578`, `mx6-stock-boot-dtb.dts:3922` |
| `DSI1` | **`0x14023000`** (SPI `0xd3`) — **Rear RM67162 AMOLED** | **`0x1401d000`** (SPI `0xe6`) | `pro7s-stock-boot-dtb.dts:3584`, `mx6-stock-boot-dtb.dts:3928` |
| `MM_MUTEX` | **`0x14025000`** (SPI `0xb1`) | **`0x1401f000`** (SPI `0xca`) | `pro7s-stock-boot-dtb.dts:3596`, `mx6-stock-boot-dtb.dts:3940` |
| `DISP_PWM` | `0x1100e000` | **`0x1100f000`** | `pro7s-stock-boot-dtb.dts:2841`, `mx6-stock-boot-dtb.dts:3181` |
| Primary DSI Mode | **Command Mode (`CMD_MODE = 0`)**, 4-lane, 465 MHz PLL | **Burst Video Mode (`BURST_VDO_MODE = 3`)**, 4-lane, 430 MHz PLL | `d53g_fhd_dsi_cmd_sec.c:348,353,373`, `ft8716_fhd_vdo_sharp.c:302,309,338` |
| Primary Backlight | MIPI DCS `0x51` (`led@6`, `led_mode=4` `CUST_LCM`) | `DISP_PWM` (`CON_1[28:16]` + `COMMIT` 1→0) / `LM3697` I2C | `pro7s-stock-boot-dtb.dts:5010`, `d53g_fhd_dsi_cmd_sec.c:279-293`, `ddp_pwm.c:395-403` |
| TE Pin | `dsi_te` EINT `0x2c` (44) rising (`okay`); `dsi_te_1` (`disabled`) | `dsi_te` EINT (`okay`) | `pro7s-stock-boot-dtb.dts:4232-4243`, `mx6-stock-boot-dtb.dts:4578` |

### 1.2 Critical Hardware Discoveries from Vendor Kernels

1. **Swapped `DISP_MUTEX` `SOF` vs `MOD` Offsets Between MT6757 and MT6797**:
   - **MT6757 (PRO 7)** (`pro7s-kernel-lts44/drivers/misc/mediatek/video/mt6757/dispsys/ddp_reg.h:1789-1862`):
     `MUTEXn_EN = +0x20`, `MUTEXn_GET = +0x24`, `MUTEXn_RST = +0x28`, **`MUTEXn_SOF = +0x2C`**, **`MUTEXn_MOD0 = +0x30`**, **`MUTEXn_MOD1 = +0x34`**.
     Module bits (`ddp_path.c:279-319`): `MOD0`: `RDMA0=bit0`, `RDMA1=bit1`, `OVL0=bit13`, `OVL1=bit14`, `OVL0_2L=bit15`, `OVL1_2L=bit16`; `MOD1`: `PWM0=bit0`, `DSI0=bit1`, `DSI1=bit2`.
   - **MT6797 (MX6)** (`meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/video/mt6797/dispsys/ddp_reg.h:1977-2006`):
     `MUTEXn_EN = +0x20`, `MUTEXn_RST = +0x28`, **`MUTEXn_MOD = +0x2C`**, **`MUTEXn_SOF = +0x30`** (single 32-bit `MOD`: `OVL0=bit10`, `OVL1=bit11`, `OVL0_2L=bit12`, `RDMA0=bit13`, `RDMA1=bit14`, `OVL1_2L=bit15`, `PWM0=bit26` in `ddp_path.c:250-298`).
   - Hardcoding MT6757 offsets on MX6 (or vice versa) would corrupt `MUTEX_SOF` and hang scanout. `mtk_meizu_display_logic.h` parameterizes both via `mtk_soc_disp_profile_t.mutex_v2_split_mod`.

2. **Why Upstream HakiOS `MiniIOMobileFramebuffer.cpp` Freezes on PRO 7 Command-Mode AMOLED**:
   - Upstream `MiniIOMobileFramebuffer.cpp:483-522,1428` (`remotes/upstream/mtk`) assumes Video Mode (`OVL0` continuously streaming to `DSI0`), so it only writes `OVL0 + 0xF40` (`OVL_L0_ADDR`) and executes `dsb`.
   - On Meizu PRO 7 (`d53g_fhd_dsi_cmd_sec`, `CMD_MODE`), updating `OVL_L0_ADDR` alone **never refreshes the panel**. Every frame requires:
     1. Polling `DSI_INTSTA` (`+0x00C`) bit 31 (`0x80000000` `BUSY`) until `0` (`ddp_dsi.c:824-862`).
     2. Enabling external TE sync (`DSI_TXRX_CTRL` `+0x018`, `EXT_TE_EN` bit 9, `ddp_dsi.c:3823-3852`).
     3. Writing `0x002C3909` (or `0x002C3929` with TE bit 5) — Type-1 HS `FB_WRITE` + `Data_ID=0x39` + `0x2C` `WRITE_MEMORY_START` — into `DSI_CMDQ_DATA[0]` (`+0x200`) and `1` into `DSI_CMDQ_SIZE` (`+0x060`) (`ddp_dsi.c:4118-4120`).
     4. Releasing `MUTEX0_GET` (`0`) and setting `MUTEX0_EN = 1` (`ddp_manager.c:1246-1255`).
     5. Pulsing `DSI_START` (`+0x000`) `0 → 1` (`ddp_dsi.c:2136-2137`).

3. **OVL0 Per-Pixel Alpha Hazard & 32-Pixel Stride Alignment**:
   - `DISP_REG_OVL_L0_CON` (`+0x030`, `ddp_reg_ovl.h:109-121`) bit 8 (`L_CON_FLD_AEN`) enables per-pixel alpha blending. Because XNU/CoreAnimation writes `BGRX8888` with alpha byte `0x00`, leaving `AEN=1` causes OVL0 to blend pixels against `OVL_ROI_BGCLR` (`0xFF000000`), resulting in a black screen. `mtk_ovl_clear_layer_alpha()` clears bit 8 and sets constant alpha `0xFF` while preserving `CFMT`/`CLRFMT_MAN`/`BTSW`.
   - 32-pixel stride alignment for 1080p 32bpp is `ALIGN_UP(1080, 32) * 4 = 1088 * 4 = 4352` bytes (`8,355,840` B per frame; two frames = `16,711,680` B < `0x17BB000` = `24,883,200` B stock VRAM).

4. **`RDMA0` 60 Hz VSYNC IRQ W0C Semantics**:
   - `DISP_REG_RDMA_INT_STATUS` (`+0x004`, `ddp_reg.h:1898,1973-1979`) uses **Write-0-to-Clear**: `ddp_irq.c:378` clears asserted bits by writing `~reg_val`. Bit 2 (`FRAME_END`) signals 60 Hz VSYNC completion; bit 3 (`EOF_ABNORMAL`) and bit 4 (`FIFO_UNDERFLOW`) track pipeline faults.

5. **Primary Panel `d53g_fhd_dsi_cmd_sec` MIPI DCS Controls**:
   - Source: `pro7s-kernel-lts44/drivers/misc/mediatek/lcm/d53g_fhd_dsi_cmd_sec/d53g_fhd_dsi_cmd_sec.c:106-293,495-547`
   - Brightness: DCS `0x51` (1 param `0..255`, Short Packet `0x15` via `DSI0` CMDQ: word `(level << 24) | 0x00511500`).
   - High Brightness Mode (HBM): DCS `0x53` (`0xE0` on, `0x20` off).
   - Color LUT: DCS `0x57` (`0x40` off, `0x4C` sRGB, `0x44` AdobeRGB, `0xA4` Adaptive/DCI-P3).

---

## 2. Reverse-Engineered PRO 7 Rear 1.91" AMOLED (`RM67162` on `DSI1`)

Source: `pro7s-kernel-lts44/drivers/misc/mediatek/lcm/rm67162_hvga_vdo_m1791/rm67162_hvga_vdo_m1791.c` (reversed from stock Flyme 4.4.15 kernel image, `rm67162_hvga_vdo_m1791_lcm_drv @ 0xffffffc00127d180`) and `pro7s-kernel-lts44/drivers/misc/mediatek/ext_disp/mt6757/subdisp_fb.c` & `external_display.c`.

- **Geometry & Interface**: `240 × 536` portrait AMOLED (`20 × 42 mm`, `320 dpi`), **`CMD_MODE`** (despite `"vdo"` in driver name, `rm67162_hvga_vdo_m1791.c:228-231`), **2-lane MIPI DSI on `DSI1` (`0x14023000`)**, `200 MHz` PLL (`HS_TRAIL=7`, `CLK_TRAIL=6`, `DA_HS_EXIT=20`).
- **DDP Pipeline**: `OVL1 (0x1400c000)` → `RDMA1 (0x14010000)` → `DSI1 (0x14023000)` synchronized by **`MUTEX1`** (`MOD0 = OVL1(bit14) | RDMA1(bit1)`, `MOD1 = DSI1(bit2)`, `SOF = SINGLE(0)`, `EOF = DSI1(2)`).
- **Exact 19-Entry Init Table** (`rm67162_hvga_vdo_m1791.c:137-160`, stock VA `0xffffffc00127cac0`):
  - Vendor page registers (`0xFE` selector, `cmd >= 0xB0` → Generic Short2 `0x23`): `FE=04 → 6A=00`; `FE=05 → 05=00`; `FE=07 → 07=4F`; `FE=01 → 2A=02, 2B=73`; `FE=0A → 29=10`; `FE=00` (user page).
  - User DCS (`cmd < 0xB0` → DCS Short0/1 `0x05`/`0x15`): `0x35 0x00` (TE on), `0x51 0x00` (brightness 0), `0x53 0x20` (BCTRL on), `0x11` (Sleep Out), delay `121 ms`, `0x29` (Display On).
- **Exact 5-Entry Suspend Table** (`rm67162_hvga_vdo_m1791.c:163-171`, stock VA `0xffffffc00127d018`):
  - `0xFE 0x00`, `0x28` (Display Off), `0x10` (Sleep In), delay `121 ms`.
- **Brightness**: MIPI DCS `0x51` clamped to `[10, 255]` (`rm67162_hvga_vdo_m1791.c:79-81,269-286`), or `0` when blanked/suspended.
- **Window Update & Frame Trigger** (`rm67162_hvga_vdo_m1791.c:390-421`):
  - `0x2A` CASET (`0..239`, Long Packet `0x00053902`), `0x2B` RASET (`0..535`, Long Packet `0x00053902`), `0x2C` RAMWR (`0x002C3909`), `MUTEX1_EN=1`, `DSI1_START 0→1`.
- **TE Note**: Stock `pro7s-stock-boot-dtb.dts:4240-4243` has `dsi_te_1` disabled, so `meizu_rear_te` defaults to `0` (`0x002C3909`) unless explicitly opted in.
- **PMIC Safety**: Stock `lcm_init` programs PMIC `0x1A5C`/`0x1732`/`0x1730` + reset pin on M1792L (`hw_version=20`). Because LK already powers on the rear display rail, `mtk_pro7_rear_amoled.c` **never touches PMIC or reset GPIOs** and gates all `OVL1/RDMA1/MUTEX1/DSI1` MMIO behind `meizu_rear_amoled=1` (default `0`).

---

## 3. Deliverables & Architecture

All files reside strictly under `/home/vlad/brawl2/meizu-ios-work/mz04_display_rear_amoled/`:

1. **`mtk_meizu_display_logic.h`** — Pure freestanding C11 header (`-DKERNEL -ffreestanding` + host `-Wpedantic -Werror`):
   - Verified `MT6757` (PRO 7) & `MT6797` (MX6) register maps, bitfields, SoC profiles, and MMIO ops abstraction.
   - `OVL0/1` alpha clear, 32-px stride helper (`4352` B), `OVL_L0_ADDR` flip, split/unified `DISP_MUTEX` commit, bit-exact `DSI_set_cmdq_V2` packet encoder, Command-Mode `DSI_START` + TE flush, `RDMA` W0C VSYNC IRQ handler, DCS `0x51` / `DISP_PWM` backlight, and exact `RM67162` tables.
   - Built-in `240×536` Rear AMOLED graphics engine: RGB565/BGRA8888 blitter with clipping & 0°/90°/180°/270° rotation, integer BT.601 `NV12 → RGB565` mirrored selfie camera viewfinder blit, compact 5×7 scalable bitmap font, iOS StandBy big clock + battery pill + Dynamic Island notification widget, deterministic 16-step burn-in pixel-shift orbit (`±4 px X, ±6 px Y`), APL luminance limiter, and idle dim/sleep state machine.
2. **`mtk_meizu_fb.c`** — XNU-8796 `bsd/dev/` primary display driver exporting `mtk_meizu_fb_init()`, `mtk_meizu_fb_present()`, `mtk_meizu_fb_vsync_irq()`, `mtk_meizu_fb_set_backlight()`, `mtk_meizu_fb_set_hbm()`, and `mtk_meizu_fb_set_lut()` for `MiniIOMobileFramebuffer.cpp`. Strictly gated by `meizu_fb=1|2`, `meizu_fb_flip=1`, `meizu_backlight=1` (all default `0`).
3. **`mtk_pro7_rear_amoled.c`** — XNU-8796 `bsd/dev/` character device driver (`/dev/meizu-rear-fb`, mode `0666`) with static 4 KiB-aligned double-buffered `240×536` RGB565 framebuffers, AArch64 `dc cvac + dsb sy` cache maintenance, raw `write()` present, and 6 ioctls (`INFO`, `BLIT_RGB565`, `BLIT_BGRA8888`, `SET_BRIGHTNESS`, `SET_POWER`, `DRAW_STANDBY`), strictly gated by `meizu_rear_amoled=1` (default `0`).
4. **`meizu_rear_standby_daemon.c`** — Zero-allocation iOS/POSIX userland StandBy/Dynamic Island/Selfie daemon writing to `/dev/meizu-rear-fb` with burn-in pixel-shift, APL throttling, and automatic 15 s dim / 45 s sleep.
5. **`test_mz04_display.c`** — Host C11 ASan+UBSan verification suite (149 assertions) covering all register maps, sequences, packet encodings, graphics/StandBy/selfie/burn-in logic, and zero-MMIO boot-arg safety gates.

---

## 4. Build & Test Verification Results (on `remeizu-build-base`)

- **GCC C11 ASan+UBSan** (`-std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`): **149 passed, 0 failed**.
- **Clang C11 ASan+UBSan** (`-std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`): **149 passed, 0 failed**.
- **Userland Daemon (`meizu_rear_standby_daemon.c`)** GCC & Clang ASan+UBSan + dry-run smoke across StandBy Clock (50 frames exercising dim & sleep transitions), Notification Pill, and Selfie NV12 viewfinder (`240×536` PPM dump): **PASS, 0 warnings/errors**.
- **AArch64 Freestanding Kernel Cross-Compile** (`aarch64-linux-gnu-gcc -std=c11 -O2 -DKERNEL -DMZ04_XNU_SHIM -ffreestanding -Wall -Wextra -Werror -Wpedantic -c`): **PASS** for both `mtk_meizu_fb.c` and `mtk_pro7_rear_amoled.c` (ELF 64-bit LSB relocatable, ARM aarch64).

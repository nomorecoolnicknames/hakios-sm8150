# MZ10 — MediaTek Camera (`SENINF` + `CAMSV` + `IMX386` / `S5K3P8SP` / `OV5695`) & Flash (`RT5081` / `LM3644`) Engineering Report

## 1. Architecture Overview

Adapted directly from upstream HakiOS MediaTek camera bring-up (`remotes/upstream/mtk:xnu/files/bsd/dev/redwood_mtkcam.c` & `redwood_mtkcam_skel.c`, `docs/camera-mtk-porting.md`, `docs/camera-x6826b.md`) and wired to the existing HakiOS `/dev/hakios-camera` (`bsd/sys/hakios.camera.h`, `RWFRAME1` MIPI RAW10) and `/dev/hakios-torch` (`bsd/sys/hakios.torch.h`) binary ABIs so it feeds the existing NEON `camera_isp.c` + HDR+ pipeline directly.

All deliverables live exclusively in `/work/port/meizu-ios-work/mz10_camera_seninf_imx386/`:
- `mtk_meizu_cam_logic.h` — Pure freestanding C11 core (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`): MMIO maps, `SMI_LARB2` PA-mode (bypass M4U), `SENINF`, `CAMSV` RAW10 DMA & ring buffer, `struct mtk_cam_ops` board isolation for PRO 7 & MX6, `IMX386`/`S5K3P8SP`/`OV5695` register helpers, bit-exact MIPI RAW10 ↔ 16-bit Bayer unpacker/packer, `RT5081`/`LM3644` flash control, and mandatory `<= 3000 ms` safety watchdog.
- `mtk_meizu_camera.c` — XNU-8796 `bsd/dev/` kernel module exposing `/dev/hakios-camera` (`open`/`close`/`read`/`write`/`ioctl(HAKIOS_CAMERA_SWITCH)`).
- `mtk_meizu_torch.c` — XNU-8796 `bsd/dev/` kernel module exposing `/dev/hakios-torch` (`open`/`close`/`read`/`write`/`ioctl(HAKIOS_TORCH_SYNC)`) with a 20 Hz watchdog thread enforcing hard `<= 3000 ms` auto-OFF.
- `test_mz10_camera.c` — Host C11 ASan+UBSan verification suite (1,722 assertions).

### Mandatory Opt-In & Safety Gating
| Boot-Arg | Default | Effect |
|---|---|---|
| `meizu_cam=0\|1\|2` | `0` (OFF) | `0`: zero MMIO/GPIO/I2C, no `/dev/hakios-camera` node. `1`: Meizu PRO 7 (`MT6757CD`). `2`: Meizu MX6 (`MT6797`). |
| `meizu_cam_buf=<PA>` | `0` | Opt-in contiguous physical DMA ring pool (`3 × (24 MiB image + 1 MiB header)`). |
| `meizu_torch=0\|1` | `0` (OFF) | `0`: zero I2C/GPIO writes, no `/dev/hakios-torch` node. `1`: enables `/dev/hakios-torch` (`RT5081` on PRO 7 / `LM3644` on MX6) with hard `<= 3000 ms` auto-OFF ceiling (`<= 2000 ms` for `HAKIOS_TORCH_SYNC`). |

---

## 2. Verified Hardware Register & Driver Citations (`lab-host` + Stock DTBs)

### 2.1 CAMSYS / SENINF / CAMSV / SMI Physical Bases

| Block | PRO 7 (`MT6757CD`) PA | PRO 7 Source Citation | MX6 (`MT6797`) PA | MX6 Source Citation |
|---|---|---|---|---|
| `camsys_config` | `0x1A000000` (4 KB) | `pro7s-stock-boot-dtb.dts:3808-3814` | `0x1A000000` (4 KB) | `mx6-stock-boot-dtb.dts:4160-4166` |
| `smi_larb2` | `0x1A001000` (IRQ `0xe9`) | `pro7s-stock-boot-dtb.dts:3816-3820` | `0x1A001000` (4 KB) | `mx6-stock-boot-dtb.dts:4168-4172` |
| `smi_common` | `0x14028000` (4 KB) | `pro7s-stock-boot-dtb.dts:3625-3627` | `0x14022000` (4 KB) | `mx6-stock-boot-dtb.dts:3958-3960` |
| `seninf` | `0x1A040000..0x1A041000` (`seiinfa..b`) | `pro7s-stock-boot-dtb.dts:3916-3925` | `0x1A040000..0x1A047000` (`seninf0..7`) | `mx6-stock-boot-dtb.dts:4237-4307` |
| `camsv[0..5]` | `0x1A050000..0x1A055000` (`camsva..f`, IRQs `0xe4,0xe3,0xe6,0xe5,0xe8,0xe7`) | `pro7s-stock-boot-dtb.dts:3926-3955` | `0x1A050000..0x1A055000` (`camsv00..21`, IRQs `0xfc..0x101`) | `mx6-stock-boot-dtb.dts:4310-4342` |

### 2.2 `SMI_LARB2` PA-Mode (Bypass M4U!) — Critical SoC Divergence

| SoC | Register Offset | Bit / Mask | Exact `lab-host` Citation |
|---|---|---|---|
| **PRO 7 (`MT6757CD`)** | `SMI_LARB_NON_SEC_CONx(port) = 0x380 + (port << 2)` | Bit `0` (`F_SMI_NON_SEC_MMU_EN(0)`) = `0` for PA pass-through | `pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_reg.h:335-336`, `m4u_hw.c:1416` |
| **MX6 (`MT6797`)** | `SMI_LARB_MMU_EN = 0xFC0` (single 32-bit bitmask) | `F_SMI_MMU_EN(port, 0)` (clear bit `port`) for PA pass-through | `meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/m4u/mt6797/m4u_reg.h:340-341`, `m4u_hw.c:1407-1408` |

### 2.3 `SENINF` & `CAMSV` Register Map Citations

- **`SENINF`** (relative to `0x1A040000`, verified in `pro7s-kernel-lts44/drivers/misc/mediatek/cameraisp/src/mt6757/camera_isp.c:2134-2195` and `meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/cameraisp/src/mt6797/camera_isp.c:2028-2090`):
  - `SENINF_TOP_CTRL` `+0x0000`, `SENINF_TOP_MUX_CTRL` `+0x0008`, `SENINF1_CTRL` `+0x0100`, `SENINF1_MUX_CTRL` `+0x0120`, `SENINF1_MUX_SIZE` `+0x012C`, `SENINF_TG1_PH_CNT` `+0x0200`, `MIPI_RX_CON00..50` `+0x0300..0x0350`, `SENINF1_CSI2_CTRL` `+0x0360`, `SENINF1_CSI2_LNMUX` `+0x0388`.
- **`CAMSV`** (relative to `0x1A050000 + 0x1000 * idx`, verified in `mt6757/camera_isp.c:3181-3281` and `mt6797/camera_isp.c:2990-3087`):
  - `CAMSV_MODULE_EN` `+0x0010` (`IMGO_EN = 0x10`), `CAMSV_FMT_SEL` `+0x0014`, `CAMSV_INT_EN` `+0x0018`, `CAMSV_INT_STATUS` `+0x001C`, `CAMSV_SW_CTL` `+0x0020` (reset handshake: write `0x1`, poll `== 0x3`, clear `0x0` at `mt6757/camera_isp.c:4860-4864` & `mt6797/camera_isp.c:4328-4332`), `CAMSV_IMGO_FBC` `+0x002C` (bit 0 = enqueue pulse), `CAMSV_PAK` `+0x004C` (bit 0 = RAW10 pack).
  - `CAMSV_FBC_IMGO_CTL1..CUR_ADDR` `+0x0110..0x011C`.
  - `CAMSV_IMGO_BASE_ADDR` `+0x0220`, `OFST_ADDR` `+0x0228`, `XSIZE` `+0x0230`, `YSIZE` `+0x0234`, `STRIDE` `+0x0238`, `CON/CON2/CON3/CROP` `+0x023C..0x0248`, `DMA_ERR_CTRL` `+0x0440`, `IMGO_ERR_STAT` `+0x0444`.
  - `CAMSV_TG_SEN_MODE` `+0x0500`, `TG_VF_CON` `+0x0504`, `TG_SEN_GRAB_PXL` `+0x0508`, `TG_SEN_GRAB_LIN` `+0x050C`, `TG_TIME_STAMP` `+0x0570`, `TG_FRMSIZE_ST_R` `+0x057C`.
  - **Frame Header Base Divergence**: `MT6757CD` uses `+0x0E04` (`mt6757/camera_isp.c:3260`); `MT6797` uses `+0x0C04` (`mt6797/camera_isp.c:3062`).
  - **`CAMSV_INT_STATUS` Bits** (`mt6757/camera_isp.c:252-265` & `mt6797/camera_isp.c:226-239`): `SV_VS1_ST = 1<<0`, `SV_TG_ERR = 1<<4`, `SV_TG_GBERR = 1<<5`, `SV_SOF_INT_ST = 1<<7`, `SV_HW_PASS1_DON_ST = 1<<10`, `SV_IMGO_ERR = 1<<16`, `SV_IMGO_OVERRUN = 1<<17`, `SV_SW_PASS1_DON_ST = 1<<20`.

### 2.4 Verified Image Sensors & Power/GPIO Sequences

| Board | Role (HAKIOS ID) | Sensor | I2C Bus / 7-bit (8-bit WR) | Chip ID (Reg) | Bayer / Format | Preview (Mode 0) | Full (Mode 1) | Lanes | Exact `lab-host` Citations |
|---|---|---|---|---|---|---|---|---|---|
| **PRO 7** | Wide (`1`) | **Sony IMX386** (Primax, `mid=0x3`) | Bus 4 / `0x1A` (`0x34`) | `0x0386` (`0x0016/17`) | **RGGB** (`0`, `RAW_R`) | `2016×1508` (`pclk=253.32M`, `ll=4296`, `fl=1964`) | `4032×3016` (`pclk=400M`, `ll=4296`, `fl=3102`) | 4 | `pro7s_camera_re.md:19-46`, `mt6757/imx386_mipi_raw/imx386mipi_sensor.c:80-104,250-253,1190,2453` |
| **PRO 7** | Front (`2`) | **Samsung S5K3P8SP** (Ofilm, `mid=0x5`) | Bus 0 / `0x2D` (`0x5A`) | `0x3108` (`0x0000/01`) | **GBRG** (`2`, `RAW_4CELL_Gb`) | `2304×1728` (`pclk=560M`, `ll=5120`, `fl=3643`) | `4608×3456` (`pclk=560M`, `ll=5120`, `fl=3643`) | 4 | `pro7s_camera_re.md:21-37`, `mt6757/s5k3p8sp_mipi_raw/s5k3p8spmipiraw_Sensor.c:58-82,169-174,415-465,1131` |
| **PRO 7** | Mono (`3`) | **Sony IMX386 Mono** (Primax, `mid=0x3`) | Bus 0 / `0x10` (`0x20`) | `0x0386` (`0x0016/17`, alias `0x0387`) | **MONO** (`RAW_MONO`) | `2016×1508` (`pclk=253.32M`, `ll=4296`, `fl=1964`) | `4032×3016` (`pclk=400M`, `ll=4296`, `fl=3102`) | 4 | `pro7s_camera_re.md:20,48-55`, `mt6757/imx386_mipi_mono/imx386mipimono_sensor.c:54-78,225-228` |
| **MX6** | Wide (`1`) | **Sony IMX386** | `0x10` (`0x20`) | `0x0386` (`0x0016/17`) | **RGGB** (`0`, `RAW_R`) | `2016×1508` (`pclk=233.3M`, `ll=4296`, `fl=1780`) | `4032×3016` (`pclk=400M`, `ll=4296`, `fl=3102`) | 4 | `mt6797/imx386_mipi_raw/imx386mipi_sensor.c:76-196` |
| **MX6** | Front (`2`) | **OmniVision OV5695** | `0x36` (`0x6C`) | `0x5695` (`0x300B/0C`) | **BGGR** (`3`, `RAW_B`) | `1296×972` (`pclk=45M`, `ll=672`, `fl=2232`) | `2592×1944` (`pclk=45M`, `ll=740`, `fl=2024`) | 2 | `mt6797/ov5695_mipi_raw/ov5695mipi_Sensor.c:54-147,359-409,927` |

- **PRO 7 Power/Pin Sequence** (`pro7s-kernel-lts44/drivers/misc/mediatek/imgsensor/src/mt6757/camera_hw/kd_camera_hw.c:129-185,570-695,881-905`, `twl80125.h:26-44`, `pro7s-stock-boot-dtb.dts:1585-1695,3884-3915`):
  - External LDO `TWL80125` on I2C bus 3 @ `0x50`, master enable `GPIO87` (`0x57`), enable reg `0x0B`: Wide AVDD=`0x40`, DVDD=`0x02`, AF=`0x20`; Shared DOVDD=`0x10`; Mono AVDD=`0x08`, DVDD=`0x01`, AF=`0x04`.
  - MIPI CSI-2 mux switch `GPIO85` (`0x55`): **LOW** selects Front `S5K3P8SP`, **HIGH** selects Rear Mono `IMX386` (Wide RGB `IMX386` has dedicated CSI port).
  - Reset GPIOs: `CAM0_RST = GPIO110` (`0x6e`), `CAM2_RST = GPIO111` (`0x6f`), `CAM1_RST = GPIO118` (`0x76`).
- **MX6 Power/Pin Sequence** (`meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/imgsensor/src/mt6797/camera_hw/kd_camera_hw.c:230,340-460`, `mx6-stock-boot-dtb.dts:4242-4266`):
  - Rear `IMX386`: GPIO-controlled `cam_ldo_vcama` (AVDD 2.8 V), PMIC `VCAMD` (1.2 V), `VCAMIO` (1.8 V), `VCAMAF`, `cam0_rst`.

### 2.5 Verified Flash Controllers

- **PRO 7 — Richtek `RT5081` / `MT6370` PMU FLED**:
  - I2C bus 5 (`i2c@11011000`, `id=5`, `reg=0x1100F000`), 7-bit addr `0x34` (`pro7s-stock-boot-dtb.dts:2875-2922`).
  - DTB limits (`pro7s-stock-boot-dtb.dts:4870-4880`): FLED1 `torch_cur = 300 mA` (`0x493e0`), `strobe_cur = 1200 mA` (`0x124f80`), `strobe_timeout = 2400 ms`; FLED2 `torch_cur = 200 mA` (`0x30d40`), `strobe_cur = 1000 mA` (`0xf4240`), `strobe_timeout = 1200 ms`.
  - Registers (`pro7s-kernel-lts44/drivers/misc/mediatek/pmic/rt5081/inc/rt5081_pmu.h:133-144`, `rt5081_pmu_fled.h:19-41`, `rt5081_pmu_fled.c:199-330`): `FLEDSTRBCTRL=0x73` (`(ms-64)/32`, max 74 = 2432 ms), `FLED1STRBCTRL=0x74` / `FLED2STRBCTRL2=0x78` (`(uA-100000)/12500`, max 112), `FLED1TORCTRL=0x75` / `FLED2TORCTRL=0x79` (`(uA-25000)/12500`, max 30), `FLEDEN=0x7E` (bit3 `TORCH_EN`, bit2 `STROBE_EN`, bit1 `CS1`, bit0 `CS2`).
- **MX6 — TI `LM3644`**:
  - I2C bus 0 (`i2c@11007000`, `strobe_main@63`), 7-bit addr `0x63` (`mx6-stock-boot-dtb.dts:2996-3019`), HWEN `GPIO194` (`0xc2`, `mx6-stock-boot-dtb.dts:1782-1801`).
  - Registers (`meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/flashlight/src/mt6797/constant_flashlight/leds_strobe.c:76-116,550-720`): `REG_ENABLE=0x01`, `REG_FLASH_LED1/2_BR=0x03/0x04`, `REG_TORCH_LED1/2_BR=0x05/0x06` (**must clear bit 7 on LED1 BR for independent LED2 control**, `leds_strobe.c:585-588`), `REG_FLASH_TOUT=0x08` (init `0x0F`), `REG_FLAG0/1=0x0A/0x0B`.
  - Verified 6-step torch table (`leds_strobe.c:111`): `{0x10, 0x20, 0x31, 0x42, 0x52, 0x63}` → `23..140 mA`. Verified 39-step flash table (`leds_strobe.c:115`): `0x01..0x54` → `23..996 mA`.

---

## 3. `camera_isp.c` Tuning Table for Sony `IMX386` (PRO 7 & MX6)

Matches HakiOS `ul/userland/src/camera_isp.c` & `camera_isp_pro.h` (`struct hakios_camera_frame` + linear-sRGB mired-interpolated CCMs + AWB locus + LSC):

| Parameter | Value / Table | Notes |
|---|---|---|
| **Format & Packing** | `format = 1` (MIPI RAW10, 4 px / 5 B) | Exact match to `camera_isp.c:386-389,1802`: `(g[i]<<2)\|((g[4]>>(i*2))&3)` |
| **Bayer CFA Order** | `bayer = 0` (**RGGB**) | Verified from `SENSOR_OUTPUT_FORMAT_RAW_R` (`imx386mipi_sensor.c:250`) |
| **Black Level / White** | `black = 64` (10-bit), `WHITE = 959` | Matches `camera_isp.c:69` (`1023 - 64`) |
| **Preview Mode (0)** | `2016×1508`, stride `2528` B, `line_ns = 16959` (PRO 7) / `18414` (MX6) | 2×2 binned 30 fps low-latency viewfinder |
| **Still Mode (1)** | `4032×3016`, stride `5040` B, `line_ns = 10740` | Full 12 MP 1.25 µm Exmor RS (`margin = 10`, `min_shutter = 2`) |
| **Analog Gain Range** | `gain_unity = 64` (1×), `gain_max = 1024` (16×) | SMIA `reg = 512 - 32768/gain_q6` (`0..480`) |
| **CCM — D65 (6500 K)** | `[ 1.62, -0.52, -0.10; -0.18, 1.44, -0.26; -0.04, -0.46, 1.50 ]` | Row-sum = `1.00`; tuned for Sony 1.25 µm RGGB CFA |
| **CCM — TL84 (4000 K)** | `[ 1.54, -0.44, -0.10; -0.20, 1.48, -0.28; -0.05, -0.50, 1.55 ]` | Row-sum = `1.00`; neutral indoor fluorescent |
| **CCM — Illum A (2850 K)** | `[ 1.46, -0.34, -0.12; -0.24, 1.52, -0.28; -0.06, -0.62, 1.68 ]` | Row-sum = `1.00`; damped off-diagonals above 4× ISO via `isp_lsc_and_ccm_high_iso()` |
| **AWB Reference Locus (`R/G, B/G, CCT`)** | `(0.48, 0.72, 6500K)`, `(0.62, 0.56, 4000K)`, `(0.84, 0.36, 2850K)` | Feeds `on_reference_line()` in `camera_isp.c:845` |
| **LSC Corner Profile (17×13)** | Center `1.00`, corner falloff `~1.75×` (R/G/B radial `r²`), high-ISO corner damp `>= 4×` | Refinable on-device via `isp_lsc_from_flat()` |
| **Dual-Cam Mono Luma (PRO 7)** | Sensor ID `3`, `reserved[1] = 1`, `4032×3016` / `2016×1508` RAW10 | 3× higher photon efficiency (no CFA); aligns cleanly with `isp_raw_burst_merge()` for HDR+ luma denoising & stereo depth |

---

## 4. Verification Summary

All builds and tests were executed cleanly with zero errors and zero warnings (no live phone touched, no live kernel tree mutated):

| Verification Step | Toolchain / Target | Result |
|---|---|---|
| Host ASan + UBSan suite (`test_mz10_camera.c`) | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -fsanitize=address,undefined` | **1,722 passed, 0 failed** |
| Host ASan + UBSan suite (`test_mz10_camera.c`) | `clang 14 -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -fsanitize=address,undefined` (`setarch -R`) | **1,722 passed, 0 failed** |
| Freestanding `-DKERNEL` header (`mtk_meizu_cam_logic.h`) | `gcc`, `clang`, and `aarch64-linux-gnu-gcc` (`-std=c11 -DKERNEL -ffreestanding -Wpedantic -Werror`) | **PASS (0 warnings)** |
| Real XNU-8796 ARM64 kernel compile (`mtk_meizu_camera.c`) | `build` VM `xnu-clang` + real `bsd/DEVELOPMENT/.CFLAGS` + `-Wall -Wextra -Werror` | **PASS** — Mach-O 64-bit `arm64` object (`81,064` bytes) |
| Real XNU-8796 ARM64 kernel compile (`mtk_meizu_torch.c`) | `build` VM `xnu-clang` + real `bsd/DEVELOPMENT/.CFLAGS` + `-Wall -Wextra -Werror` | **PASS** — Mach-O 64-bit `arm64` object (`30,568` bytes) |

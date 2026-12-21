# MZ07 Engineering Report — MediaTek `mt65xx_i2c`, Multi-Touch, Physical `mBack` (0 TEE), `DRV2604` Haptics & `PWRAP WACS2` (`MT6355`/`MT6351` + `BQ27532`/`BQ25892`)

Scope: **Meizu PRO 7 Standard (`pro7s` / `MT6757CD` + `MT6355`)** and **Meizu MX6 (`m685` / `MT6797` + `MT6351`)** on HakiOS / XNU-8796 (`bsd/dev/`).

---

## 1. Deliverables Summary

All files live exclusively under `/home/vlad/brawl2/meizu-ios-work/mz07_i2c_touch_mback_pwrap/`:

| File | Role |
|---|---|
| `mtk_meizu_i2c_pwrap_logic.h` | Pure freestanding C11 (`-DKERNEL` + host `-Wpedantic -Werror`) hardware logic: `mt65xx_i2c` PIO master, safe `PWRAP WACS2` master, `ST FTS` / `FocalTech` / `FT8716` / `Synaptics F12` touch parsers, `mBack` + keys debounce, `DRV2604`/`DRV2605` haptics, `BQ27532`/`BQ25892`/PMIC `AUXADC` battery decoders. |
| `mtk_meizu_i2c.c` | XNU-8796 `bsd/dev/` polled-PIO MediaTek I2C bus driver (`lck_mtx_t` per bus) + opt-in `DRV2604`/`DRV2605` haptic click (`meizu_haptic=1`). |
| `mtk_meizu_touch.c` | XNU-8796 `bsd/dev/` multi-touch polling driver (`meizu_touch=0|1|2`), posting main touches to `hakios_touch_post()` and PRO 7S rear `240×536` touches + double-tap wake to `/dev/meizu-rear-touch`. |
| `mtk_meizu_pwrap_batt.c` | XNU-8796 `bsd/dev/` shared `meizu_pwrap_lock()` (`LCK_MTX_DECLARE`) + read-only-by-default `PWRAP WACS2` + `mBack` physical Home (`HAKIOS_BUTTON_HOME`, 0 TEE) / Power / Volume keys (`meizu_keys=0|1|2`) + battery monitor (`meizu_batt=0|1|2`) feeding `redwood_battery_report()`. |
| `test_mz07_i2c_touch_pwrap.c` | Host C11 ASan+UBSan verification suite (11 test suites, 494 assertions) + GCC/Clang/AArch64 `-DKERNEL` build verification. |

---

## 2. Critical Hardware Findings & Traps Caught from Real Stock DTBs & `n8n` Vendor Kernels

1. **PRO 7S uses `MT6355` (NOT `MT6351`)**:
   - `pro7s_defconfig:181,183` sets `CONFIG_MTK_PMIC_NEW_ARCH=y` and `CONFIG_MTK_PMIC_CHIP_MT6355=y`; `pro7s-stock-boot-dtb.dts:2113-2120` enables `mt6355` with `status = "okay"`.
   - `MT6355` PMIC register offsets differ completely from `MT6351` (`TOPSTATUS` `0x0216` vs `0x0220`, `CHR_CON0` `0x2200` vs `0x0F78`, `AUXADC_ADC0` `0x3200` vs `0x0E00`, `AUXADC_RQST0` `0x32A0` vs `0x0E96`).
2. **BOTH `MT6757CD` AND `MT6797` use classic V1 `PWRAP WACS2` offsets (`0x98..0xA8`), NOT `MT6768`'s `0xC20..0xC28`**:
   - Using upstream `mtkpwrap.h` (`0xC20`/`0xC24`/`0xC28`) on PRO 7S or MX6 would miss WACS2 completely. Verified `WACS2_EN=0x98`, `INIT_DONE2=0x9C`, `WACS2_CMD=0xA0`, `WACS2_RDATA=0xA4`, `WACS2_VLDCLR=0xA8` in both `mt6757/pwrap_hal_v1.h` and `mt6797/pwrap_hal.h`.
3. **PRO 7S DTB I2C3/I2C5 Base Address Swap Trap**:
   - In `pro7s-stock-boot-dtb.dts:2846-2863`, the node named `i2c@1100f000` actually declares `id = <0x03>` and **`reg = <0x00 0x11011000 ...>`** (holding `bq27532@55`), while `i2c@11011000` (`L2879-2885`) declares `id = <0x05>` and `reg = <0x00 0x1100f000 ...>`. Mapping by node name instead of `reg` would target the wrong I2C controller!
4. **`mBack` Physical Home Button Requires ZERO Goodix TEE (`HAKIOS_BUTTON_HOME = 4`)**:
   - Both stock DTBs (`pro7s-stock-boot-dtb.dts:2135-2136`, `mx6-stock-boot-dtb.dts:2269-2270`) wire the mechanical `mBack` dome directly to PMIC `HOMEKEY` (`mediatek,kpd-sw-rstkey = <0x66>` = `KEY_HOME`, `mediatek,kpd-hw-rstkey = <0x11>`), directly readable via `TOPSTATUS` bit 2 (`HOMEKEY_DEB`, active-low) over read-only `PWRAP WACS2`.
   - Keypad matrix bit order (`mediatek,kpd-hw-init-map = <0x72 0x73 ...>`): `KP_MEM1` bit 0 = `VOL_DOWN` (`0x72`), bit 1 = `VOL_UP` (`0x73`) — opposite of upstream `redwood_mtkkeys.c` (Infinix X6826B).
5. **Rear `FocalTech` `sub_fts` Frame Format**:
   - `meizu_sub_fts.c:254-263` contains a speculative `INFERENCE` parser (`id = p[0] >> 4` from reg `0x00`). Real FocalTech hardware (verified in `Mz_ft8716/focaltech_core.h:109-120` & `focaltech_core.c:487-573`) puts `TD_STATUS` at reg `0x02` (`buf[0] & 0x0F` when read from `0x02`), event code in `p[0][7:6]` + `X[11:8]` in `p[0][3:0]`, and finger ID in **`p[2][7:4]`** + `Y[11:8]` in `p[2][3:0]`.

---

## 3. Verified Register Citations (`n8n` Vendor Kernels & Stock DTBs)

### 3.1 `mt65xx_i2c` Polled-PIO Master
- **PRO 7S (`MT6757CD`)**:
  - `pro7s-kernel-lts44/drivers/i2c/busses/i2c-mtk.h:40-83` — `I2C_HS_NACKERR (1<<2)`, `I2C_ACKERR (1<<1)`, `I2C_TRANSAC_COMP (1<<0)`, `I2C_CONTROL_RS (1<<1)`, `I2C_CONTROL_DIR_CHANGE (1<<4)`, `I2C_CONTROL_ACKERR_DET_EN (1<<5)`, `I2C_CONTROL_CLK_EXT_EN (1<<3)`.
  - `pro7s-kernel-lts44/drivers/i2c/busses/i2c-mtk.h:144-169` — V1 register offsets: `DATA_PORT=0x00`, `SLAVE_ADDR=0x04`, `INTR_MASK=0x08`, `INTR_STAT=0x0C`, `CONTROL=0x10`, `TRANSFER_LEN=0x14`, `TRANSAC_LEN=0x18`, `DELAY_LEN=0x1C`, `TIMING=0x20`, `START=0x24`, `EXT_CONF=0x28`, `FIFO_STAT=0x30`, `FIFO_THRESH=0x34`, `FIFO_ADDR_CLR=0x38`, `IO_CONFIG=0x40`, `HS=0x48`, `SOFTRESET=0x50`, `DCM_EN=0x54`, `DEBUGSTAT=0x64`, `TRANSFER_LEN_AUX=0x6C`, `CLOCK_DIV=0x70`.
  - `pro7s-kernel-lts44/drivers/i2c/busses/i2c-mtk.c:707-815, 1292-1301` — `I2C_MASTER_WRRD` sequence (`RS | DIR_CHANGE`, `TRANSFER_LEN_AUX`, `TRANSAC_LEN=2`, PIO FIFO writes to `DATA_PORT`), `mt6757_compat.ext_time_config = 0x201`.
  - `pro7s-stock-boot-dtb.dts:2708-2754` (I2C0 `0x11007000`: `motor@5a`), `2846-2864` (I2C3 `reg=0x11011000`: `bq27532@55`), `3124-3195` (I2C4 `0x11017000`: `fts_touch@49`, `sub_touch@38`).
- **MX6 (`MT6797`)**:
  - `meizu_mx6_m95/kernel/m685/drivers/i2c/busses/i2c-mtk.h:140-164` — identical V1 register offsets (`0x00..0x6C`, no `CLOCK_DIV` at `0x70`).
  - `mx6-stock-boot-dtb.dts:2996-3037` (I2C0 `0x11007000`: `bq2589x_main@6b`, `bq27532@55`), `3222-3240` (I2C4 `0x11011000`: `cap_touch@20`), `3400-3425` (I2C5 `0x1101C000`: `bq2589x_sub@6b`, `motor@5a`).

### 3.2 `PWRAP WACS2` & `MT6355` / `MT6351` PMIC Registers
- **PRO 7S (`MT6757CD` + `MT6355`)**:
  - `pro7s-stock-boot-dtb.dts:2103-2120` — `pwrap@1000d000`, `reg = <0x1000d000 0x1000>`, child `mt6355` (`status = "okay"`).
  - `pro7s-kernel-lts44/drivers/misc/mediatek/pmic_wrap/mt6757/pwrap_hal_v1.h:356-360` & `pwrap_hal.h:94-97, 233-237` — `WACS2_EN=0x98`, `INIT_DONE2=0x9C`, `WACS2_CMD=0xA0`, `WACS2_RDATA=0xA4`, `WACS2_VLDCLR=0xA8`; FSM `IDLE=0`, `WFVLDCLR=6`.
  - `pro7s-kernel-lts44/drivers/misc/mediatek/include/mt-plat/mt6757/include/mach/mt6355_hw.h`:
    - `MT6355_HWCID = 0x0000` (`L19`)
    - `MT6355_TOPSTATUS = 0x0216` (`L32`), `PMIC_PWRKEY_DEB` shift `1` (`L2032-2034`), `PMIC_HOMEKEY_DEB` shift `2` (`L2035-2037`)
    - `MT6355_CHR_CON0 = 0x2200` (`L1388`), `PMIC_RGS_CHRDET` shift `5` (`L13915-13917`)
    - `MT6355_FGADC_CON0 = 0x3000` (`L1481`)
    - `MT6355_AUXADC_ADC0 = 0x3200` (`L1549`, `OUT` mask `0x7FFF`, `RDY` bit 15, `L15049-15054`), `MT6355_AUXADC_RQST0 = 0x32A0` (`L1629`, bit 0, `L15586-15588`).
- **MX6 (`MT6797` + `MT6351`)**:
  - `mx6-stock-boot-dtb.dts:2238-2246` — `pwrap@1000d000`, child `mt6351-pmic`.
  - `meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/pmic_wrap/mt6797/pwrap_hal.h:76-79, 215-219` — `WACS2_EN=0x98`, `INIT_DONE2=0x9C`, `WACS2_CMD=0xA0`, `WACS2_RDATA=0xA4`, `WACS2_VLDCLR=0xA8`.
  - `meizu_mx6_m95/kernel/m685/drivers/misc/mediatek/include/mt-plat/mt6797/include/mach/upmu_hw.h`:
    - `MT6351_HWCID = 0x0200` (`L46`), `MT6351_SWCID = 0x0202` (`L47`)
    - `MT6351_TOPSTATUS = 0x0220` (`L62`), `PWRKEY_DEB` shift `1` (`L1830-1832`), `HOMEKEY_DEB` shift `2` (`L1833-1835`)
    - `MT6351_FGADC_CON0 = 0x0CA4` (`L721`)
    - `MT6351_AUXADC_ADC0 = 0x0E00` (`L793`, `L9567-9572`), `MT6351_AUXADC_RQST0 = 0x0E96` (`L868`, `L10062-10064`)
    - `MT6351_CHR_CON0 = 0x0F78` (`L981`), `RGS_CHRDET` shift `5` (`L11148-11150`).

### 3.3 Multi-Touch Controllers
- **PRO 7S Main (`ST FTS` @ I2C4 `0x49`, `1080×1920`)**:
  - `pro7s-stock-boot-dtb.dts:3149-3161` (`st,fts`, IRQ GPIO6, RST GPIO84).
  - `pro7s-kernel-lts44/drivers/input/touchscreen/meizu_stm_fts/meizu_stm_fts.c:44-104, 241-256, 302-419` — chip ID `0x3980` (`cmd {0xB6, 0x00, 0x07}`, `rx[1..2]`), `0x85` READ_ONE_EVENT (8B, `data[7] & 0x1F` remaining), `0x86` READ_ALL_EVENT, event IDs `0x03` ENTER / `0x04` LEAVE / `0x05` MOTION, bit packing `id=e[1]&0xF`, `x=(e[2]<<4)|(e[4]>>4)`, `y=(e[3]<<4)|(e[4]&0xF)`.
- **PRO 7S Rear (`FocalTech sub_fts` @ I2C4 `0x38`, `240×536`)**:
  - `pro7s-stock-boot-dtb.dts:3169-3192` (`focaltech,sub_fts`, `display-coords <0 0 0xf0 0x218>`, IRQ GPIO9, RST GPIO107).
  - `pro7s-kernel-lts44/drivers/input/touchscreen/meizu_sub_fts/meizu_sub_fts.c:54-114, 299-401` — `0xA3` chip ID, `0xD0` gesture mode, `0xD3` gesture header (`0x24` double-tap wake, `0x20..0x23` swipes).
- **MX6 (`FocalTech FT8716` @ I2C4 `0x38` & `Synaptics DSX` @ I2C4 `0x20`, `1080×1920`)**:
  - `meizu_mx6_m95/kernel/m685/drivers/input/touchscreen/mediatek/Mz_ft8716/focaltech_core.h:105-155` & `focaltech_core.c:487-590, 1094-1096` (`addr=0x38`, `TD_STATUS` byte 2, 6-byte points at `3 + 6*i`).
  - `meizu_mx6_m95/kernel/m685/drivers/input/touchscreen/synaptics_dsx/synaptics_dsx_core.c:510-523, 1201-1235` (F12 8-byte `synaptics_rmi4_f12_finger_data`: `object_type_and_status`, `x_lsb/msb`, `y_lsb/msb`, `z`, `wx`, `wy`).

### 3.4 `mBack`, Keypad (`0x10010000`) & `DRV2604`/`DRV2605` Haptics (`0x5A`)
- `pro7s-kernel-lts44/drivers/input/keyboard/mediatek/mt6757/hal_kpd.h:20-29` — `KP_STA=0x00`, `KP_MEM1=0x04..KP_MEM5=0x14`, `KP_DEBOUNCE=0x18`, `KP_EN=0x24`.
- `pro7s-stock-boot-dtb.dts:2128-2145` & `mx6-stock-boot-dtb.dts:2262-2279` — `keypad@10010000`, `kpd-sw-pwrkey=0x74`, `kpd-sw-rstkey=0x66` (`KEY_HOME`), `kpd-hw-rstkey=0x11`, `kpd-hw-init-map = <0x72 0x73 ...>`.
- `pro7s-kernel-lts44/drivers/input/misc/drv260x.c:33-123, 299-310, 465-487` — `DRV2604` (`id=0x60`) / `DRV2605` (`id=0x80`) @ `0x5A`, exact Meizu LRA0825 tuning (`0x16=0x16`, `0x17=0x23`, `0x18=0x88`, `0x19=0xAB`, `0x1A=0xB6`, `0x1B=0x93`, `0x1C=0xF5`, `0x1D=0x80`, `0x1E=0x30`, RTP mode `0x05`, no auto-cal).

### 3.5 Battery (`BQ27532` @ `0x55`, `BQ25892` @ `0x6B`)
- `pro7s-kernel-lts44/drivers/power/bq27532_battery.c:53-91, 309-408` — 16-bit LE SMBus commands `0x06` temp (0.1 K), `0x08` voltage (mV), `0x0A` flags, `0x10` rem cap (mAh), `0x12` full cap (mAh), `0x14` avg current (signed mA), `0x1E` cycles, `0x20` SOC (0..100%, 0->1% clamp when VBAT > 3.3V), `0x22` inst current.
- `meizu_mx6_m95/kernel/m685/include/linux/power/bq2589x_reg.h:220-319` & `bq2589x_charger.c:232-247, 746-778` — `REG_0B` (`VBUS_STAT[7:5]`, `CHRG_STAT[4:3]`, `PG_STAT[2]`), `REG_0E` (`BATV`, 2304 mV base + 20 mV LSB), `REG_11` (`VBUSV`, 2600 mV base + 100 mV LSB, `VBUS_GD` bit 7), `REG_12` (`ICHGR`, 50 mA LSB).

---

## 4. PMIC Safety Architecture

1. **Strict Read-Only Default**: `pwrap_dev.allow_write` defaults to `false` (`meizu_pwrap_write=0`). Any `mz07_pwrap_write()` returns `MZ07_ERR_PERM (-1)` without writing `WACS2_CMD` and increments `write_denied_count`.
2. **Allowlisted Writes Only**: Even with `meizu_pwrap_write=1`, `mz07_pwrap_reg_write_allowed()` ONLY permits `pmic->auxadc_rqst0` (`MT6355 0x32A0` / `MT6351 0x0E96`). Every PMIC buck/LDO/voltage/regulator register write is unconditionally rejected (`MZ07_ERR_PERM`).
3. **Shared Serialization**: Every PWRAP access acquires/releases static `meizu_pwrap_lock()` / `meizu_pwrap_unlock()` (`LCK_MTX_DECLARE`), matching `remotes/upstream/mtk:docs/mtk-porting.md`.
4. **Boot-Arg Isolation**: `meizu_touch=0`, `meizu_keys=0`, `meizu_batt=0`, `meizu_haptic=0`, `meizu_pwrap_write=0` — nothing touches hardware unless explicitly enabled.

---

## 5. Verification Results (Build VM `remeizu-build-base`)

| Check | Toolchain & Flags | Result |
|---|---|---|
| Host test suite (GCC) | `gcc 11.4.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` | **PASS — 11/11 tests, 494 assertions** |
| Host test suite (Clang) | `clang 14.0.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` | **PASS — 11/11 tests, 494 assertions** |
| Freestanding header (`-DKERNEL`) | `aarch64-linux-gnu-gcc 11.4.0 -DKERNEL -ffreestanding -std=c11 -Wall -Wextra -Wpedantic -Werror` | **PASS — 0 warnings** |
| XNU kernel modules (Clang `-DKERNEL`) | `clang 14.0.0 -DKERNEL -std=c11 -Wall -Wextra -Werror -O2 -c` (`i2c`, `touch`, `pwrap_batt`) | **PASS — 3/3 modules, 0 warnings** |
| XNU kernel modules (AArch64 `-DKERNEL`) | `aarch64-linux-gnu-gcc 11.4.0 -DKERNEL -std=c11 -Wall -Wextra -Werror -O2 -c` | **PASS — 3/3 modules (`7177` + `6988` + `6102` bytes `.text`)** |

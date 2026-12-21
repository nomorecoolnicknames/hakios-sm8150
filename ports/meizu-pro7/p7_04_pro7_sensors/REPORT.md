# P7-04 Engineering Report — Meizu PRO 7 (`M1792L`) Physical Sensors Driver & Face-Down Rear-AMOLED Auto-Wake Trigger

Scope: **Meizu PRO 7 Standard (`pro7s` / `M1792L`, MediaTek `MT6757CD` / Helio P25)** on HakiOS / XNU-8796 (`bsd/dev/`).

---

## 1. Deliverables Summary

All files live exclusively under `/home/vlad/brawl2/meizu-pro7-work/p7_04_pro7_sensors/`:

| File | Role |
|---|---|
| `mtk_pro7_sensors_logic.h` | Pure freestanding C11 (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`) sensor hub logic: MT6757 `mt65xx_i2c` V1 polled-PIO engine, verified drivers for `ICM-20608-D` (+ `LSM6DS3` fallback), `BH1745NUC`, `STK3311-SR` (+ `APDS-9922` fallback), `MMC3530X` (+ `AK09911C` fallback), `BU52013HFV` Hall GPIO switch, stock DTS axis-remapping to iOS CoreMotion frame, portrait/landscape orientation filter, Smart Flip-to-Rear-AMOLED state machine (`meizu_flip_detector_t`), and `/dev/meizu-sensors` ring-buffer/ioctl ABI. |
| `mtk_pro7_sensors.c` | XNU-8796 `bsd/dev/` kernel driver gated behind `meizu_sensors=0\|1` (default `0`, zero I2C/GPIO bus writes), `meizu_flip_wake=0\|1` (default `0`), `meizu_sensors_hz=50`, exposing `/dev/meizu-sensors`, `/dev/hakios-sensors` (`read`, `ioctl`, `select`/`poll`), and `sysctl kern.meizu.sensors`. |
| `test_p7_04_sensors.c` | Host C11 ASan+UBSan test suite (10 test suites, 290 assertions) with simulated MT6757 PIO controller & full I2C1/I2C2/GPIO sensor banks. |
| `REPORT.md` | Verified hardware inventory (`file:line` citations), silicon traps/bugs caught, and build/test verification counts. |

---

## 2. Silicon-Verified Physical Sensor Inventory on Vlad's Meizu PRO 7 (`M1792L`)

Cross-verified across the stock DTB (`pro7s-stock-boot-dtb.dts`), vendor kernel (`n8n:/srv/forge/android/pro7s-kernel-lts44/`), and live silicon boot/runtime dumps (`n8n:/srv/forge/android/meizu-fleet/captures/pro7s-stock-20261130/twrp-dmesg.txt` & `designs/pro7s-re/VENDOR_CAMERA_SENSORS_RE.md`):

### 2.1 Primary Soldered Silicon (Confirmed Live on `M1792L`)

| Sensor Function | Verified IC Model | Bus & Physical MMIO Base | 7-bit Addr / Pin | `WHO_AM_I` / ID Reg -> Silicon Value | EINT / IRQ | Primary Citations (`file:line`) |
|---|---|---|---|---|---|---|
| **6-Axis IMU (Accel + Gyro)** | **InvenSense ICM-20608-D** | **I2C2** (`0x11015000`, `id=2`, 200 kHz, open-drain, SPI 271) | `0x68` | `0x75` -> **`0xAE`** | EINT **1** (rising edge) | `pro7s-stock-boot-dtb.dts:3023-3036, 3080-3105`; `pro7s_defconfig:556-557`; `icm20608d.h:15-46`; `twrp-dmesg.txt:3129-3156` (`inv_mpu: whoami= ae`, `inv-mpu-iio-i2c 2-0068`) |
| **Ambient Light Sensor (RGB+Clear)** | **ROHM BH1745NUC** | **I2C1** (`0x11014000`, `id=1`, 400 kHz, open-drain, SPI 270) | `0x38` | `0x92` (`MANUF_ID`) -> **`0xE0`**, `0x40[5:0]` (`PART_ID`) -> **`0x0B`** | Polled | `pro7s_defconfig:555`; `pro7s.dts:631-636`; `bh1745.h:22-48`; `bh1745.c:130-284`; `twrp-dmesg.txt:1271-1273` (`bh1745_probe id(0xe0)`, `i2c-1/1-0038`) |
| **Proximity (+ Fallback ALS)** | **Sensortek STK3311-SR** | **I2C1** (`0x11014000`, `id=1`, 400 kHz, open-drain) | `0x48` | `0x3E` (`PDT_ID`) -> **`0x15`** (`RID 0x3F = 0xCA`, family `0x10..0x3F`) | EINT **3** (falling edge, GPIO 3, IRQ 675) | `pro7s-stock-boot-dtb.dts:2949-2960, 2984-3002`; `pro7s_defconfig:240`; `stk3x1x.h:23-140`; `twrp-dmesg.txt:1264-1269` (`PID=0x15, RID=0xca`) |
| **3-Axis Magnetometer** | **MEMSIC MMC3530X** | **I2C1** (`0x11014000`, `id=1`, 400 kHz, open-drain) | `0x30` | `0x20` (`PRODUCT_ID`) -> **`0x09`** | Polled | `pro7s-stock-boot-dtb.dts:3004-3008`; `pro7s_defconfig:558`; `mmc3530x.h:15-26`; `mmc3530x.c:106-248`; `twrp-dmesg.txt:3160-3161` (`mmc3530, addr:0x30, device id: 0x09`) |
| **Hall Magnetic Cover Switch** | **ROHM BU52013HFV** (`meizu, hall`) | **GPIO MMIO** (`0x10005000`, `DIN0` @ `+0x0200`, read-only) | GPIO **13** (bit 13, active-low) | N/A (GPIO input: `0 = CLOSED`, `1 = OPEN`) | EINT **13** (`0x0D`, level-low, debounce 32 ms / `0x7D00` us, IRQ 685) | `pro7s-stock-boot-dtb.dts:4955-4965`; `pro7s_defconfig:249`; `mtk_gpio_base.h:48`; `gpio_cfg.h:3016,3214`; `twrp-dmesg.txt:1107` (`hall_irq=685`) |

### 2.2 Second-Source DTS Candidates (Graceful Fallback Supported)

| Sensor Function | DTS Second-Source IC | Bus & Addr | `WHO_AM_I` / ID Reg -> Expected | Citations (`file:line`) |
|---|---|---|---|---|
| 6-Axis IMU | ST LSM6DS3 | I2C2 (`0x11015000`) @ `0x6A` | `0x0F` -> `0x69` (or `0x6A`) | `pro7s-stock-boot-dtb.dts:3071-3078, 5056-5064, 5090-5098`; `lsm6ds3-acc.h:23,45` (`direction = 7`) |
| ALS/Proximity | Broadcom APDS-9922 | I2C1 (`0x11014000`) @ `0x53` | `0x06` -> `0xB3` (`(id & 0xF0) == 0xB0`) | `pro7s-stock-boot-dtb.dts:2974-2982` |
| Magnetometer | AKM AK09911C | I2C1 (`0x11014000`) @ `0x0C` | `0x00`/`0x01` -> `0x48`/`0x05` | `pro7s-stock-boot-dtb.dts:3010-3014, 5082-5088`; `akm09911.h:40-41,74-75` (`direction = 7`) |

---

## 3. Critical Hardware Traps & Bugs Caught

1. **`MZ07` I2C3/I2C5 DTB Base-Address Swap Audit**:
   - In `pro7s-stock-boot-dtb.dts:2846-2885`, `i2c@1100f000` actually has `id = <3>, reg = <0x11011000>` and `i2c@11011000` has `id = <5>, reg = <0x1100f000>`.
   - Verified `I2C1` (`i2c@11014000`, `id = 1`, `reg = 0x11014000`, DMA `0x11000380`) and `I2C2` (`i2c@11015000`, `id = 2`, `reg = 0x11015000`, DMA `0x11000400`) are **NOT** swapped (`pro7s-stock-boot-dtb.dts:2949-2954, 3023-3028`).
2. **ICM-20608-D Endianness Bug in `pro7s-kernel-lts44`**:
   - `pro7s-kernel-lts44/drivers/misc/mediatek/accelerometer/icm20608d/icm20608d.c:167` and `icm20608d_gyro.c:127` decode `ACCEL_XOUT_H..ZOUT_L` (`0x3B..0x40`) and `GYRO_XOUT_H..ZOUT_L` (`0x43..0x48`) as little-endian `(raw[2*i+1] << 8) | raw[2*i]`.
   - Real InvenSense ICM-20608-D silicon outputs **big-endian** (`HIGH` byte at `0x3B`/`0x43`, `LOW` byte at `0x3C`/`0x44`). `mtk_pro7_sensors_logic.h` decodes big-endian properly (`pro7_be16_to_s16`) and applies the exact stock DTS axis remap (`axis_map={1,0,2}, negate={1,0,0}` => `board_x = -raw_y, board_y = +raw_x, board_z = +raw_z`, determinant `+1`).
3. **ROHM BH1745NUC `RGBC_EN` Bit Preservation**:
   - Reg `0x42` (`MODE_CONTROL2`) bit 4 (`0x10`) enables RGBC ADC conversions (`RGBC_EN`), bit 7 (`0x80`) is `VALID`, and bits `[1:0]` select gain (`1x`/`2x`/`16x`). Both init (`0x12`) and stock auto-ranging (`16x <-> 2x` at `21000`/`15999` lux) preserve `RGBC_EN`.
4. **MEMSIC MMC3530X Z-Axis Trim Base**:
   - `pro7s-kernel-lts44/drivers/misc/mediatek/magnetometer/mmc3530x/mmc3530x.c:146-163` omitted the `1000` base on `gain[2]` (collapsing Z sensitivity near zero). `pro7_mmc3530x_decode_trim()` restores the proper 1000-based MEMSIC OTP trim (`1000 + tz * 13.5`) alongside the exact 9-step SET/RESET coil sequence (`0x07` `0x80/0x40/0x00/0x80/0x20/0x00`, `0x08=0x00`, `0x07=0x01`), 45° bridge transform (`w0-32768`, `w1-w2`, `-(w1+w2-65536)`), and `MMC3530Sensor` Y-axis alignment (`VENDOR_CAMERA_SENSORS_RE.md §3.4`).
5. **Strict Boot-Arg Hardware Safety Gate**:
   - `meizu_sensors=0` (default) prevents ALL `ml_io_map()` calls and ALL I2C/GPIO writes (`PRO7_SENS_ERR_PERM`), while `meizu_flip_wake=0` (default) keeps automatic rear AMOLED wake callbacks opt-in.

---

## 4. Smart Flip-to-Rear-AMOLED State Machine (`meizu_flip_detector_t`)

Fuses ICM-20608-D accel (`az <= -7.8 m/s^2` enter, `-5.5 m/s^2` hysteresis exit, `450 ms` stability debounce), gyro angular turnover impulse (`|wx|`/`|wy| >= 1.2 rad/s` + stationary settle check `||a|-g| <= 2.2 m/s^2` & `|w| <= 1.2 rad/s`), STK3311-SR front proximity (`near` desk confirmation + `576..592` deadband hysteresis), BH1745NUC ALS, and BU52013HFV Hall cover state:

- **`MEIZU_FLIP_FACE_DOWN`**: Emitted on intentional turnover + `450 ms` stationary face-down settle (auto-wake Rear 1.91" AMOLED `RM67162`, dim Front AMOLED).
- **`MEIZU_FLIP_FACE_UP`**: Emitted on flip back face-up/upright (`250 ms` debounce), suppressed while `rear_camera_active=true` (matching Flyme `DeviceControlService.isUsingSubdisplayCamera()`).
- **Pocket & Jitter Rejection**: Covered + dark + vertical/moving states are classified as `MEIZU_FLIP_STATE_POCKET` with zero rear wakes; sub-450 ms dips and bumps reset debounce and increment `jitter_reject_count`.
- **Voice Call Ear Proximity**: When `voice_call_active=true`, emits `MEIZU_FLIP_EAR_NEAR` (`120 ms` debounce) / `MEIZU_FLIP_EAR_FAR` (`200 ms` debounce) and suppresses rear-screen wake.
- **Hall Cover Switch**: `hall_closed=true` suppresses rear AMOLED wake and emits `MEIZU_FLIP_COVER_CLOSED` / `MEIZU_FLIP_COVER_OPEN`.

---

## 5. Verification Results (Build VM `remeizu-build-base`, Isolated `mktemp` Dir)

| Check | Toolchain & Flags | Result |
|---|---|---|
| Host test suite (GCC) | `gcc 11.4.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch x86_64 -R`) | **PASS — 10/10 tests, 290/290 assertions, 0 failed** |
| Host test suite (Clang) | `clang 14.0.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch x86_64 -R`) | **PASS — 10/10 tests, 290/290 assertions, 0 failed** |
| Freestanding header (`-DKERNEL`) | `clang 14.0.0` + `aarch64-linux-gnu-gcc 11.4.0` (`-DKERNEL -ffreestanding -std=c11 -Wall -Wextra -Wpedantic -Werror`) | **PASS — 0 warnings** |
| Real XNU-8796 ARM64 Mach-O compile | `xnu-clang -DKERNEL -mcpu=cortex-a53 -mno-outline-atomics` (full XNU-8796 BSD `.CFLAGS` + `EXPORT_HDRS`) | **PASS — `Mach-O 64-bit arm64 object` (`151,608` B, `__TEXT,__text` `0x4420` B, `__BOOTDATA,__init_entry_set` `0x30` B)** |
| ARMv8.0-A ISA safety audit | `llvm-objdump -d mtk_pro7_sensors.o` (`4,398` disassembly lines) | **PASS — `0` PAN instructions, `0` LSE instructions** |

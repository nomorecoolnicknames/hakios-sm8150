# P7W3-09 Engineering Report — Meizu PRO 7 On-Device 25-Subsystem Diagnostics, Interactive Hardware Test & Telemetry CLI (`pro7_diag_ctl`)

## 1. Overview & Architecture

`pro7_diag_ctl` (`/redwood/bin/pro7_diag_ctl`) is a single, fast, native iOS 16.5 **ARMv8.0-A** on-device diagnostic and interactive hardware test utility for **Meizu PRO 7 Standard** (`M1792L`, `MT6757CD` / Helio P25, 8× Cortex-A53, Mali-T880 MP2 `0x0880`, RM67162 `240×536` Rear AMOLED). Over USB (`10.11.0.2:5143` `sweetd` or SSH), it probes all **25** PRO 7 kernel, IOKit, Mesa, RUCA, and iOS 16.5 daemon subsystems safely and emits either an ANSI/plain human dashboard or strict RFC 8259 `--json` for bench automation.

### Key Safety & Hygiene Invariants
- **Read-only status & audits:** `status`, `--test-mali`, `--test-ruca`, and `--audit-launchd` perform zero hardware writes.
- **Graceful opt-off:** Every interactive hardware test (`--test-rear`, `--test-sensors`, `--test-audio`, `--test-torch`) reports `OPT-OFF` and exits `0` if its `/dev/*` node is not enabled by boot-args.
- **Hard-capped bounded test signals:**
  - **Audio tone (`--test-audio`):** Pure integer Q15 440 Hz sine PCM (zero floating-point / zero `libm`), 48 kHz stereo S16_LE, 5 ms fade-in/out, hard-capped to **`<= 250 ms`** (`12,000` frames = `48,000 B`) and **`<= -18 dBFS`** (peak `<= 4130 / 32767`).
  - **Rear AMOLED card (`--test-rear`):** `240×536` RGB565 (`257,280 B`) 8-bar 75% EBU vertical color bars (`30 px` each, AMOLED burn-in safe APL `~96/255 < 140`) via `MEIZU_REAR_IOC_BLIT_RGB565` (`0x80185202`).
  - **Torch pulse (`--test-torch`):** Hard-capped to **`<= 300 ms`** and safe diagnostic level **`<= 250 / 1000`**, unconditionally writing `0` (OFF) before closing `/dev/hakios-torch`.
- **Zero private framework linkage:** Probes `RedwoodMali` IOKit (`GET_PARAM` selector `0x44`, `GPU_PROD_ID == 0x0880`) via `dlopen("/System/Library/Frameworks/IOKit.framework/IOKit")` and `/redwood/lib/libOSMesa.8.dylib` (`rwa_finish`, `glGetString`) via `dlopen`/`dlsym`. The binary links **only** `/usr/lib/libSystem.B.dylib`.

---

## 2. Deliverables (`/home/vlad/brawl2/meizu-pro7-wave3/p7w3_09_pro7_diag_ctl/`)

| File | Description |
|---|---|
| [`pro7_diag_ctl_logic.h`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_09_pro7_diag_ctl/pro7_diag_ctl_logic.h) | Pure freestanding C11 logic (zero libc / zero libm / zero heap): parses all `kern.meizu.*` sysctls (`pro7_status`, `clks_status`, `cpu_ll_mhz`, `cpu_l_mhz`, `cci_mhz`, `mali_mhz`, `temp_mc`, `gpu_temp_mc`, `thermal_level`, `vproc_mv`, `mali`, `mali_id`, `emmc`, `wifi`, `sensors`, `mback`, `audio_route`, `fb_stats`) + `kern.bootargs` (`vayu_ruca_scoped=2`), evaluates all 25 PRO 7 subsystems (`PASS` / `OPT-OFF` / `WARN` / `FAIL`), formats strict RFC 8259 JSON & ANSI/plain tables, embeds the 49 disabled A53 hogs + 67 protected daemons calm catalog, and provides bounded PCM tone, 8-bar Rear AMOLED RGB565 card, and `<= 300 ms` torch pulse planners. |
| [`pro7_diag_ctl.c`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_09_pro7_diag_ctl/pro7_diag_ctl.c) | Native iOS 16.5 ARMv8.0-A executable (`/redwood/bin/pro7_diag_ctl`) implementing live Darwin `sysctlbyname` / `KERN_PROC_ALL` probes, `dlopen` IOKit `RedwoodMali` + `libOSMesa.8.dylib` probes, interactive hardware tests, RUCA & launchd audits, and host/device `--dry-run`. |
| [`test_p7w3_09_diag_ctl.c`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_09_pro7_diag_ctl/test_p7w3_09_diag_ctl.c) | Host C11 ASan+UBSan unit test suite (**259 assertions**). |
| [`REPORT.md`](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_09_pro7_diag_ctl/REPORT.md) | This engineering report, CLI reference, example outputs, and Mach-O verification proof. |

---

## 3. CLI Reference

```text
Usage: pro7_diag_ctl [status] [options]

Modes:
  status                Probe all 25 PRO 7 subsystems & print dashboard (default)
  --test-rear           Draw 8-bar 240x536 RGB565 card on /dev/meizu-rear-fb
  --test-sensors        Read 5 samples from /dev/meizu-sensors (MEIZU_SENSOR_IOC_GET_SNAPSHOT)
  --test-mali           Verify RedwoodMali IOKit GET_PARAM (0x0880) + libOSMesa.8.dylib
  --test-audio          Play bounded 250ms 440Hz -18dBFS tone to /dev/hakios-audio
  --test-torch          Pulse /dev/hakios-torch (hard-capped <= 300ms, forced OFF)
  --test-ruca           Audit vayu_ruca_scoped=2 + libhakios.ruca.dylib + scoped inject.conf
  --audit-launchd       Audit 49 disabled A53 hogs, 67 protected daemons, and mediaremoted invariant

Options:
  --json                Emit strict RFC 8259 JSON output
  --no-color            Disable ANSI escape codes in table output
  --dry-run             Complete self-test with synthetic telemetry (zero hardware dependency)
  --ms N                Requested torch pulse duration in ms (hard-clamped <= 300)
  --level N             Requested torch level 0..1000 (hard-clamped <= 250)
  --version             Print tool & schema version
  -h, --help            Print help
```

**Exit codes:** `0` on `PASS` / `OPT-OFF` / `WARN`; `1` on `FAIL`; `2` on invalid CLI arguments.

---

## 4. Example Verified Output (`--dry-run`)

### 4.1 Human Table (`pro7_diag_ctl --dry-run --no-color`)

```text
=== Meizu PRO 7 Diagnostics (pro7_diag_ctl v1.0.0) ===
Target : Meizu PRO 7 Standard (M1792L) | MT6757CD (Helio P25, 8x Cortex-A53, ARMv8.0-A)
Summary: PASS=22 OPT-OFF=3 WARN=0 FAIL=0 | OVERALL=PASS
-----------------------------------------------------------------------------------------------
SUBSYSTEM                      VERDICT  DETAILS
-----------------------------------------------------------------------------------------------
MT6757CD Core/SYSIRQ/WDT       PASS     board=pro7 mask=0x1f47ff
Clocks & Pinmux                PASS     ready=1 clks_ok=14 pins_ok=18 err=0
Primary 1080x1920 AMOLED       PASS     w=1080 h=1920 stride=4352 flips=3600 vsync=60 bl=180 err=0
Rear 1.91" RM67162 AMOLED      PASS     /dev/meizu-rear-fb + meizu_rear_iosd online (240x536)
USB MTU3/MUSB Gadget           PASS     usb=1 active (10.11.0.2 sweetd online)
MSDC0 eMMC Storage             PASS     meizu-emmc: part=userdata mode=ro+ramcow xfer=dma rd=1420(68MB) wr=0(0MB) cow_dirty=12 err=0 retry=0
MT65xx I2C Buses 0..5          PASS     i2c=1 (I2C1 0x11014000 / I2C2 0x11015000)
Front+Rear FocalTech Touch     PASS     /dev/hakios-touch + /dev/meizu-rear-touch
PMIC Power/Vol/Home Keys       PASS     keys=1 active
PWRAP MT6355 + BQ27532         PASS     batt=1 telemetry active
MTK AFE + CS43130 DAC          PASS     route=hp_cs43130 dac=1 rate=48000 fmt=s16le err=0
Mali-T880 MP2 (0x0880)         PASS     stage=6 id=0x0880 clk=900MHz IOKit=OK
Mesa libOSMesa.8.dylib         PASS     dlopen OK (rwa_finish + glGetString resolved)
SENINF/IMX386 Dual Camera      OPT-OFF  meizu_cam=0
RT5081 Flash LED Torch         OPT-OFF  meizu_torch=0
ECCCI/CLDMA Modem              OPT-OFF  meizu_ccci=0
CONNSYS BTIF Bluetooth         PASS     bt=1 active
MT6625L Wi-Fi (wlan/gen2)      PASS     enabled=1 target_step=12 done_step=12 consys_id=0x6757 wcir_id=0x6625 drv_own=1 fw_up=1 bss=3 status=0
CPUFreq LL/L/CCI + VPROC11     PASS     LL=1638MHz L=2340MHz CCI=988MHz Vproc=1050mV
MT6757 4-Bank Thermal          PASS     soc=41.2C gpu=39.5C lvl=0
Sensors (IMU/ALS/PS/Mag/Hall)  PASS     en=1 flip_wake=1 hz=50 caps=0x7f imu=1(0xae) als=0xe0 prox=1(0x15) mag=1(0x09) a=0,0,9807 g=0,0,0 lux=245000 ps=0 hall=0 orient=1 flip=0 rear_wake=0 seq=128
MT6757 SPI0 Goodix Bus         PASS     spi=1 active
mBack Capacitive/HomeKey       PASS     cap=1 phys=1 tap=back long=siri state=0 probe=1 vid=0x47 back=4 home=2 glitch=0 stuck=0
RUCA Scoped Policy (=2)        PASS     vayu_ruca_scoped=2 + libhakios.ruca.dylib + scoped inject.conf
iOS Daemons & Calm Launchd     PASS     SB=1 mediaremoted=1 sweetd=1 rear=1 hogs=0/49
-----------------------------------------------------------------------------------------------
```

### 4.2 Automation JSON (`pro7_diag_ctl --dry-run --json`, excerpt of 4,330 B validated output)

```json
{
  "schema_version": "p7w3_09.pro7_diag.v1",
  "tool_version": "1.0.0",
  "target": "pro7s",
  "device": "Meizu PRO 7 Standard (M1792L)",
  "soc": "MT6757CD (Helio P25, 8x Cortex-A53, ARMv8.0-A)",
  "dry_run": true,
  "summary": {
    "overall": "PASS",
    "total": 25,
    "pass": 22,
    "opt_off": 3,
    "warn": 0,
    "fail": 0
  },
  "bootargs": {
    "present": true,
    "vayu_ruca_scoped": 2,
    "ruca_scoped_valid": true,
    "jetsam_mem_mb": 4096,
    "token_count": 33
  },
  "telemetry": {
    "board": "pro7",
    "active_mask": 2050047,
    "cpu_ll_mhz": 1638,
    "cpu_l_mhz": 2340,
    "cci_mhz": 988,
    "mali_mhz": 900,
    "temp_mc": 41200,
    "gpu_temp_mc": 39500,
    "thermal_level": 0,
    "vproc_mv": 1050,
    "mali_gpu_id": 2176,
    "osmesa_rwa_finish": true,
    "osmesa_gl_get_string": true
  },
  "subsystems": [
    {"key": "core", "label": "MT6757CD Core/SYSIRQ/WDT", "verdict": "PASS", "detail": "board=pro7 mask=0x1f47ff"},
    {"key": "clks_pins", "label": "Clocks & Pinmux", "verdict": "PASS", "detail": "ready=1 clks_ok=14 pins_ok=18 err=0"}
  ]
}
```

### 4.3 Torch Hard Cap Proof (`pro7_diag_ctl --test-torch --ms 999 --level 1000 --dry-run --json`)

```json
{"test":"torch_pulse","dry_run":true,"verdict":"PASS","effective_ms":300,"max_cap_ms":300,"effective_level":250,"clamped_ms":true,"detail":"dry-run: torch pulse planned 300 ms (req 999 ms, cap 300 ms) @ level 250/1000 (clamped=yes)"}
```

---

## 5. Verification Results (Build VM Ephemeral Sandbox)

All verification ran on `remeizu-build-base` inside `mktemp -d /mnt/rb3/hakios-spill/p7w3_09.XXXXXX` with automatic `trap 'rm -rf "$TD"' EXIT` cleanup (zero live tree mutations, zero binaries left in workspace):

### 5.1 Host ASan + UBSan Suite (`-std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`, `setarch x86_64 -R`)

| Check | Toolchain | Result |
|---|---|---|
| `test_p7w3_09_diag_ctl.c` | GCC (ASan + UBSan) | **259 passed, 0 failed** |
| `pro7_diag_ctl.c --dry-run --json` + `python3 -m json.tool` | GCC (ASan + UBSan) | **PASS** (exit `0`, `4,330 B` valid JSON) |
| All 7 interactive `--dry-run --json` modes (`--test-rear`, `--test-sensors`, `--test-mali`, `--test-audio`, `--test-torch`, `--test-ruca`, `--audit-launchd`) | GCC (ASan + UBSan) | **7/7 PASS** |
| `test_p7w3_09_diag_ctl.c` | Clang (ASan + UBSan) | **259 passed, 0 failed** |
| `pro7_diag_ctl.c --dry-run --json` + `python3 -m json.tool` | Clang (ASan + UBSan) | **PASS** (exit `0`, `4,330 B` valid JSON) |
| All 7 interactive `--dry-run --json` modes | Clang (ASan + UBSan) | **7/7 PASS** |

### 5.2 Real `arm64-apple-ios16.5` `xnu-clang` Mach-O Build & ARMv8.0-A Instruction Audit

Built with:
```bash
xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk \
    -mcpu=apple-a7 -mno-outline-atomics -O2 \
    -Wall -Wextra -Werror -Wl,-adhoc_codesign \
    -o "$TD/stage/bin/pro7_diag_ctl" pro7_diag_ctl.c
```

Audited with [`build_meizu_ios16_rootfs.py`](file:///home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/build_meizu_ios16_rootfs.py) (`--target pro7s --strict-hints --objdump`):

| Artifact | Mach-O Header & Flags | File Size | Exec Size | Linked Libraries | ARMv8.0-A Traps | HINT NOPs (`--strict-hints`) | Status |
|---|---|---:|---:|---|---:|---:|---|
| `bin/pro7_diag_ctl` | `MH_MAGIC_64` `ARM64` `EXECUTE` (`NOUNDEFS DYLDLINK TWOLEVEL PIE`) | `151,322 B` | `70,932 B` | `/usr/lib/libSystem.B.dylib` | **0** | **0** | **PASS (clean ARMv8.0-A)** |

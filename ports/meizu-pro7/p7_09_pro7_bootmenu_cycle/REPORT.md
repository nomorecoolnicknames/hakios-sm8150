# Task P7-09 Report — Meizu PRO 7 `mtkloader` v3 (Interactive Hardware-Key Boot Menu + Hardware Self-Test) & `pro7_xnu_cycle.py`

**Date:** 2026-12-21  
**Workspace:** `/home/vlad/brawl2/meizu-pro7-work/p7_09_pro7_bootmenu_cycle/`  
**Target:** Meizu PRO 7 Standard (`pro7s` / `M1792L`, `MT6757CD` Helio P25 + `MT6355` PMIC, `32 MiB` `boot` partition)

---

## 1. Deliverables

| File | Purpose |
|---|---|
| [pro7_bootmenu.h](file:///home/vlad/brawl2/meizu-pro7-work/p7_09_pro7_bootmenu_cycle/pro7_bootmenu.h) | 100% **READ-ONLY** `PWRAP WACS2` (`0x1000D000` V1 offsets `0x98..0xA8`, `MT6355` `TOPSTATUS=0x0216` `PWRKEY`/`HOMEKEY` mBack) + `KPD` (`0x10010000` `KP_MEM1` `VOL_DOWN`/`VOL_UP`), 2-sample debouncer, embedded 8×8 bitmap font (`760 B`), crisp `1080×1920` Samsung AMOLED UI renderer with Command-Mode `OVL0`/`MUTEX`/`DSI0` flush every frame, and hard **3 s timeout → Android** safety invariant |
| [pro7_selftest.h](file:///home/vlad/brawl2/meizu-pro7-work/p7_09_pro7_bootmenu_cycle/pro7_selftest.h) | Built-in read-only Boot #1 hardware self-test logging to `console-ramoops-0` + `UART0` + main AMOLED summary: `CurrentEL`/`MPIDR`/`CNTFRQ_EL0`, `TOPRGU`, `GICD_TYPER`/`GICR_TYPER`, `MSDC0` PIO GPT partition scan (`boot`/`system`/`userdata`/`xnusys`), `PWRAP MT6355` `HWCID` (RO), 5× `I2C` presence probes (`CS43130@0x30`, `ST_FTS@0x49`, `FocalTech@0x38`, `BQ27532@0x55`, `DRV2604@0x5A`), and `DSI1` Rear AMOLED `240×536` status + live-gated 8-bar test pattern |
| [meizu_pro7_mtkloader_v3.c](file:///home/vlad/brawl2/meizu-pro7-work/p7_09_pro7_bootmenu_cycle/meizu_pro7_mtkloader_v3.c) | Upgraded freestanding AArch64 `mtkloader` v3 preserving verified Wave-1 `mz03` double-console MTK `ramoops` (`cprz=0x4445f000`, `mprz=0x444e0000`), one-shot `pmsg` (`DARWIN-REDWOOD:BOOT-XNU`), 3-copy `MARKER_PA` (`NXRN`/`NXDN`), DRAM carver, Mach-O64 relocator/patcher, ADT builder, `boot_args`, and warm-return stub |
| [pro7_xnu_cycle.py](file:///home/vlad/brawl2/meizu-pro7-work/p7_09_pro7_bootmenu_cycle/pro7_xnu_cycle.py) | Battle-hardened host bench automation harness for `gunwest`: mandatory `-s/--serial`, hard-blocks `11cc4e72` / `882HADTQW3E3C` / `0123456789ABCDEF`, zero-flash `--mode ramboot` (default), `--mode pmsg-oneshot`, automatic `/sys/fs/pstore/console-ramoops-0` (+ `pmsg-ramoops-0` host-keep) pull & milestone parser, optional `--wait-usbnet` (`10.11.0.2` TCP `5140`/`5141`/`5143` `sweetd` + `/redwood/bin/fbshot` PNG screenshot) |
| [test_p7_09.c](file:///home/vlad/brawl2/meizu-pro7-work/p7_09_pro7_bootmenu_cycle/test_p7_09.c) | Host C11 ASan/UBSan test suite (`103` assertions across 5 suites) |
| [test_p7_09_cycle.py](file:///home/vlad/brawl2/meizu-pro7-work/p7_09_pro7_bootmenu_cycle/test_p7_09_cycle.py) | Python `unittest` suite (`10` tests, including forbidden-serial rejection, flash guard, mocked `ramboot`/`pmsg-oneshot`, and real loopback TCP mocks for `5140`/`5141`/`5143` + PNG screenshot) |
| Shared unmodified headers | Local standalone copies of `meizu_mtkloader.h`, `meizu_adt_builder.h`, `meizu_ovl_dsi.h`, `meizu_msdc_pio.h`, `meizu_mtkloader_start.S`, `meizu_mtkloader.ld` (`meizu-ios-work/mz03_mtkloader_xnu/` untouched) |

---

## 2. Interactive Boot Menu Layout (`1080×1920` Samsung Command-Mode AMOLED)

Entered ONLY when `VOL_UP` (`KPD KP_MEM1` bit 1, active-low, 2-sample debounced over `15 ms`) is held at boot (zero delay on normal unattended boot):

```text
+----------------------------------------------------------------------+
| HakiOS Meizu PRO 7 Boot Menu                                         |
| mtkloader v3 | MT6757CD pro7s | 1080x1920 CMD-AMOLED                 |
| PWRAP MT6355: READ-ONLY OK (0 PMIC writes)                           |
+----------------------------------------------------------------------+
| > [1] Boot Android (Default - auto in 3s)                            |
|       Safe default chain-boot to stock Android Image (+0x40000)      |
+----------------------------------------------------------------------+
|   [2] Boot iOS 16.5 (XNU-8796 ARMv8.0)                               |
|       Relocate Mach-O64 kernel + ADT + boot_args (EL1h)              |
+----------------------------------------------------------------------+
|   [3] Hardware Self-Test -> ramoops                                  |
|       WDT+GICv3+MSDC0 GPT+PWRAP+I2C+Rear AMOLED -> ramoops -> Android|
+----------------------------------------------------------------------+
|   [4] Rescue Last XNU Log -> Android                                 |
|       Dump DRAM loader_log & panic_log -> ramoops -> Android         |
+----------------------------------------------------------------------+
| [==================== 3s countdown bar ====================]         |
| SAFETY: 3s inactivity timeout ALWAYS boots Android                   |
+----------------------------------------------------------------------+
| VOL+ / VOL-  : Move selection                                        |
| POWER / mBack: Confirm selection                                     |
| Serial: HAKIOS0000000000 | Default: Android                          |
+----------------------------------------------------------------------+
```

### Hardware Safety Invariants Enforced
1. **Default-Android Timeout Invariant:** On 3 s inactivity timeout, `pro7_bootmenu_run()` **always** returns `PRO7_MENU_BOOT_ANDROID`, even if the user moved the highlight to `[2] Boot iOS 16.5` and walked away. Unattended boot defaults to Android unless `-DMEIZU_FORCE_XNU_RAMBOOT=1` (for RAM-only `fastboot boot`) or one-shot `pmsg` `DARWIN-REDWOOD:BOOT-XNU` is present.
2. **100% Read-Only `PWRAP WACS2`:** `pro7_pwrap_read_only()` masks `WACS2_CMD` bit 31 (`PRO7_PWRAP_CMD_WRITE_BIT`) unconditionally to `0`; zero PMIC write functions exist in `pro7_bootmenu.h` or `pro7_selftest.h`.
3. **Command-Mode `DSI0` Flush Every Frame:** Every frame clears `OVL_CON_AEN` and LK's layer-3 Orange State (`OVL_SRC_CON &= 1`), runs `DISP_MUTEX0`, and pulses `DSI0_START` `0 → 1` (gated strictly on live `DSI_CON_EN == 1 && (DSI_MODE_CTRL & 3) == 0`).
4. **Live-Gated Rear AMOLED `240×536` Bars:** In self-test mode, Rear AMOLED (`OVL1=0x1400C000`, `DSI1=0x14023000`, `MUTEX1`) is probed read-only first; the `240×536` 8-bar pattern and `DSI1_START` flush execute **only** if `DSI1_CON_CTRL.DSI_EN == 1`, `OVL1_EN == 1`, and `OVL1_L0_ADDR >= 0x40000000`. If LK leaves `DSI1` gated off, zero blind writes occur and status is logged cleanly to `console-ramoops-0`.
5. **Host Harness Guards (`pro7_xnu_cycle.py`):** Mandatory `-s/--serial`, hard-blocks `11cc4e72`, `882HADTQW3E3C`, `0123456789ABCDEF`, refuses any `fastboot flash` command, enforces PRO 7 `32 MiB` `boot.img` cap and `ANDROID!` magic.

---

## 3. AArch64 Freestanding Cross-Compile Results (on `build` VM)

Compiler: `aarch64-linux-gnu-gcc -std=c11 -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra -Werror -DTARGET_MEIZU_PRO7 -Wl,--build-id=none -T meizu_mtkloader.ld`

| Variant | Flat Binary Size (`<= 262,144 B`) | ELF `text / data / bss` (total) | `+0x38` Magic | SIMD/FP Insns | SHA-256 |
|---|---:|---|---:|---:|---|
| `pro7_v3_safe` (default Android safe + VOL_UP menu + self-test) | **38,912 B** (`14.8%` of `0x40000`) | `38,324 / 568 / 14,160` (`53,052 B`) | `41524d64` (`ARM\x64`) | **0** | `a7a3a9595d56c5d841e676259c8519b82d9cc613972d55ade047a562fbb16213` |
| `pro7_v3_ramboot` (`-DMEIZU_FORCE_XNU_RAMBOOT=1`) | **38,912 B** (`14.8%` of `0x40000`) | `38,324 / 568 / 14,160` (`53,052 B`) | `41524d64` (`ARM\x64`) | **0** | `4aa1ab8af22ccde4bdc554c909718b660b147911eb78149880274dfdcdc30aee` |
| `pro7_v3_selftest` (`-DPRO7_SELFTEST_ONESHOT=1`) | **38,888 B** (`14.8%` of `0x40000`) | `38,304 / 568 / 14,160` (`53,032 B`) | `41524d64` (`ARM\x64`) | **0** | `7058c229b69cedbd5b2eaca1df164116d7f28aa2455ca68c5535492818a8d30e` |

---

## 4. Test Matrix Results

| Suite | Toolchain / Environment | Result |
|---|---|---|
| `test_p7_09.c` (Suites 1–5) | `gcc -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined` (`setarch x86_64 -R`, `build` VM) | **PASS** — `103 checks, 0 failures`, 0 warnings, 0 ASan/UBSan findings |
| `test_p7_09.c` (Suites 1–5) | `clang -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined` (`setarch x86_64 -R`, `build` VM) | **PASS** — `103 checks, 0 failures`, 0 warnings, 0 ASan/UBSan findings |
| `test_p7_09_cycle.py` | Python 3.13 (`vlad-work`) & Python 3 (`build` VM) | **PASS** — `10/10 tests OK` (serial guards, flash refusal, `ramboot`, `pmsg-oneshot`, ramoops parser, live loopback TCP `5140`/`5141`/`5143` + `sweetd` `fbshot` PNG verification) |

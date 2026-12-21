# MZ02 — XNU-8796 ARMv8.0-A Core Port for Meizu PRO 7 (`MT6757CD`) & Meizu MX6 (`MT6797`)

**Deliverable Directory:** `/home/vlad/brawl2/meizu-ios-work/mz02_xnu_armv80_core/`  
**Target XNU Tree Verified (Read-Only Shadow Copy):** `build:/mnt/rb3/hakios-spill/i16-f12/tree/` (`DEVELOPMENT_ARM64_BCM2837`, XNU-8796)  
**Upstream Reference Inspected:** `wt-upstream-main` (`remotes/upstream/mtk`: `gic_v3_irq.c`, `psci_smp.c/.h`, `loader_return.c`, `generic_arm64_support.c`, `GenericARMPE.cpp`, `docs/mtk-porting.md`)

---

## 1. Stock DTB Hardware Truth Verified

All physical MMIO bases, SPIs, timer frequencies, PSCI FIDs, and CPU MPIDRs were cross-checked directly against the local stock device trees (`pro7s-stock-boot-dtb.dts`, `mx6-stock-boot-dtb.dts`, and `_mt6797.dtsi`):

| Subsystem | Meizu PRO 7 (`MT6757CD`, `meizu_mtk=1`) | Meizu MX6 (`MT6797`, `meizu_mtk=2`) |
|---|---|---|
| **CPU Topology** | 8 cores, 2 clusters (4× A53 + 4× A53) | 10 cores, 3 clusters (4× A53 + 4× A53 + 2× A72) |
| **MPIDR Affinity Table** | `0x000..0x003`, `0x100..0x103` | `0x000..0x003`, `0x100..0x103`, `0x200..0x201` |
| **XNU Cluster Tiers** | Cluster 0: `E`, Cluster 1: `E` | Cluster 0: `E`, Cluster 1: `E`, Cluster 2: `P` |
| **ISA / Page Tables** | ARMv8.0-A (`__ARM_PAN_AVAILABLE__=0`, no `+pan`, `-mcpu=cortex-a53`, 4 KB HW / 16 KB VM `TEST_PAGE_RATIO_4`) | ARMv8.0-A (`__ARM_PAN_AVAILABLE__=0`, no `+pan`, `-mcpu=cortex-a53`, 4 KB HW / 16 KB VM `TEST_PAGE_RATIO_4`) |
| **GICv3 `GICD`** | `0x0C000000` (size `0x40000`) | `0x19000000` (size `0x40000`) |
| **GICv3 `GICR`** | `0x0C200000` (size `0x200000`) | `0x19200000` (size `0x200000` — confirmed in BOTH stock MX6 DTB and `_mt6797.dtsi`!) |
| **2-Bank `mtk_sysirq` (`intpol`)** | Bank 0: `0x10200620` (8w, SPI `0..255`), Bank 1: `0x10200690` (4w, SPI `256..383`) | Bank 0: `0x10220620` (8w, SPI `0..255`), Bank 1: `0x10220690` (4w, SPI `256..383`) |
| **GICv3 EOImode Fix** | Clear `ICC_CTLR_EL1.EOImode` (bit 1) per CPU so `ICC_EOIR1_EL1` drops priority + deactivates | Clear `ICC_CTLR_EL1.EOImode` (bit 1) per CPU |
| **TOPRGU Watchdog** | `0x10007000` (size `0x1000`, SPI `130` / `0x82` `EDGE_FALLING`) | `0x10007000` (size `0x1000`, SPI `137` / `0x89` `EDGE_FALLING`) |
| **AP `UART0` (`8250_mtk`)** | `0x11002000` (size `0x1000`, `reg-shift=2`, 26 MHz, SPI `91` `LEVEL_LOW`) | `0x11002000` (size `0x1000`, `reg-shift=2`, 26 MHz, SPI `91` `LEVEL_LOW`) |
| **ARM Generic Timer** | `13,000,000 Hz` (`0x00C65D40`), exact `rtclock` ratio `1000/13`, `vtimer` PPI 11 → INTID `27` | `13,000,000 Hz` (`0x00C65D40`), exact `rtclock` ratio `1000/13`, `vtimer` PPI 11 → INTID `27` |
| **PSCI Method / FIDs** | `arm,psci-0.2` SMC (`0xC4000003` → `0x84000003` fallback) | `arm,psci-0.2` SMC (stock DTB explicitly lists 32-bit FIDs `0x84000001..0x84000004`; 64→32 fallback + latch) |

---

## 2. Deliverables Produced

1. **`mtk_meizu_xnu_core_logic.h`** — Pure freestanding C11 header (no libc dependencies, compiles under `-DKERNEL` and host `-std=c11 -Wall -Wextra -Wpedantic -Werror`):
   - ARMv8.0-A compile-time guards (`MEIZU_MTK_ARMV80` enforces `__ARM_PAN_AVAILABLE__ == 0`, no `__ARM_FEATURE_PAN`, no `__ARM_16K_PG__`).
   - Board profile tables for PRO 7 (`MT6757CD`) & MX6 (`MT6797`) + exact 13 MHz `rtclock` rational timebase calculator (`1000/13`, `sec_divisor=13000000`, `usec_divisor=13`).
   - Opt-in boot-arg parser (`meizu_mtk=0|1|2`, `mtk_wdt_dis`, `mtk_eoimode_fix`, `mtk_sysirq`, `mtk_psci_smc32`, `mtk_uart`, `mtk_wdt_swrst_on_halt`, `loader_return_after=N`) where **explicit `=0` ALWAYS wins** regardless of token order, `meizu_mtk=0` acts as a master kill switch, and board-MMIO flags never fire without an active board selection (QEMU & `vayu` 100% untouched).
   - `MTK_UART` (`8250_mtk` `reg-shift=2`): masks `IER=0`, preserves Preloader/LK baud/LCR/HIGHS/SAMPLE_COUNT, bounded TX poll (`max_spins`, never hangs if clock-gated), software TX ring buffer with drop accounting.
   - `GICv3` per-CPU `ICC_CTLR_EL1.EOImode` (bit 1) clear + 2-bank `mtk_sysirq` polarity inverter across SPI `0..383` (`INTID 32..415`) for both PRO 7 and MX6 + `GICD_ICFGR` normalization.
   - `TOPRGU` (`0x10007000`) watchdog: reads & latches `WDT_STATUS` **before** writing `WDT_MODE` (hardware clears `WDT_STATUS` on `WDT_MODE` write), disarms with `WDT_MODE_KEY = 0x22000000`, encodes/clamps 1..31 s timeout (`WDT_LENGTH_KEY = 0x8`), pets via `0x1971`, and performs clean software reset via `0x1209`.
   - `PSCI` `CPU_ON` (`0xC4000003` → `0x84000003`) & `AFFINITY_INFO` (`0xC4000004` → `0x84000004`) fallback with latch and >4 GiB `entry_pa` guard (`MTK_PSCI_RET_INVALID_ADDRESS = -9`) + 10-core tri-cluster MPIDR/GICR/SGI1R helpers.
   - `loader_return` state machine matching upstream `remotes/upstream/mtk:loader_return.c`: head+ring log capture & wrapped linearization, TTBR0 4 KB stub validation (`t0sz ∈ [25, 33]`, L1/L2 index math), re-entry guard, TOPRGU quiesce before warm return, checkpoint matching, and optional SWRST fallback.
2. **`mtk_meizu_core.c`** — XNU-8796 BSD kernel wrapper (`bsd/dev/mtk_meizu_core.c`) initialized via `STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, mtk_meizu_core_init)`, exposing `mtk_meizu_sysirq_set_type()`, `mtk_meizu_wdt_pet_now()`, `mtk_meizu_loader_return_quiesce()`, and read-only `kern.meizu_mtk_*` sysctls. Completely inert (0 `ml_io_map`, 0 MMIO writes) when `meizu_mtk=0` or absent.
3. **`apply_mz02_xnu_armv80.py`** — 2-pass idempotent, lexical-brace-checked patcher (`--check`, `--apply`, `--verify-applied`, `--print-hashes`) targeting `BCM2837.h`, `board_config.h`, `MakeInc.def`, `pe_serial.c`, `gic_v3_irq.c`, `psci_smp.c`, `bsd/conf/files`, and installing `bsd/dev/mtk_meizu_core.c` + `bsd/dev/mtk_meizu_xnu_core_logic.h`.
4. **`test_mz02_xnu_core.c`** — Host C11 unit test suite exercising all 7 subsystems under GCC and Clang with ASan + UBSan.
5. **`REPORT.md`** — This report.

---

## 3. Verification Results

### 3.1 Host Unit Tests (GCC 11.4 + Clang 14, `-std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined`)

| Compiler | Flags | Test Suites | Assertions | Result |
|---|---|---:|---:|---|
| `gcc` (11.4.0) | `-std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -DMEIZU_MTK_ARMV80=1 -D__ARM_PAN_AVAILABLE__=0` | **7 / 7** | **6,196** | **PASS (0 warnings, 0 ASan/UBSan errors)** |
| `clang` (14.0.0) | `-std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -DMEIZU_MTK_ARMV80=1 -D__ARM_PAN_AVAILABLE__=0` | **7 / 7** | **6,196** | **PASS (0 warnings, 0 ASan/UBSan errors)** |
| `clang` (`aarch64`) + `aarch64-linux-gnu-gcc` | `-mcpu=cortex-a53 -std=c11 -ffreestanding -DKERNEL -Wall -Wextra -Wpedantic -Werror` | Header syntax | — | **PASS (both compilers)** |

Suites covered: `test_board_profiles_and_timer`, `test_boot_args_precedence`, `test_mtk_uart_regshift_lk_baud_and_ring`, `test_gicv3_eoimode_and_sysirq_2bank` (exhaustive SPI `0..383` sweep on both PRO 7 and MX6), `test_toprgu_wdt_state_machine`, `test_psci_fallback_and_10core_mpidr`, `test_loader_return_state_machine`.

### 3.2 Shadow Copy 2-Pass Patcher Verification (Temporary `mktemp -d` Copy of `build:/mnt/rb3/hakios-spill/i16-f12/tree/`)

Live tree `/mnt/rb3/hakios-spill/i16-f12/tree/` was **never mutated**. On a temporary shadow copy:
- `--check`: **9 / 9 targets OK** (all anchors unique, all C/H files lexically brace-balanced).
- `--apply` Pass 1 vs Pass 2: **9 / 9 files SHA-256 byte-for-byte identical** (`diff` empty):

| Target File | Pass 1 Status | Pass 2 Status | Verified SHA-256 (Pass 1 == Pass 2) |
|---|---|---|---|
| `pexpert/pexpert/arm64/BCM2837.h` | `patched` | `already` | `532b2236db8ae137254c08a336623c016afaca6f8cc307ef5f5bc27a8bb98772` |
| `pexpert/pexpert/arm64/board_config.h` | `patched` | `already` | `7c87c46f4ebd9b1f1729a21b76d8aafee13ba4daea89df9c76349d4bf952bc25` |
| `makedefs/MakeInc.def` | `patched` | `already` | `fb14216c0742c18372b50ae98815e27c115997ca712798f184af1e21a817409f` |
| `pexpert/arm/pe_serial.c` | `patched` | `already` | `0eb22ea8f16faf2f1b09a046cace49244eb0cc147fbdf092a722de293dd71963` |
| `osfmk/arm64/gic_v3_irq.c` | `patched` | `already` | `7a2bf6184f41ae42584c2bbbab90f8ca77fcf88454dc37b06d1816dd0fb96fb3` |
| `osfmk/arm64/psci_smp.c` | `patched` | `already` | `1561cbed490fdce9a381bead66723d793e610562be52230afedee8b24e84c0d7` |
| `bsd/conf/files` | `patched` | `already` | `66901ba5a7a6202113070e06e0ab202a3a875cf9ae84d2911f3c70df19a03502` |
| `bsd/dev/mtk_meizu_core.c` | `installed` | `already` | `24c27be9732232dc94da4d0974a8a259efc6dbf3d1f36467eecf47ae352d2804` |
| `bsd/dev/mtk_meizu_xnu_core_logic.h` | `installed` | `already` | `4e813d9f3c4ce5cbebefb6729d068e72a83bc5b7d5bda67c35d76fad7793d8b2` |

- `--verify-applied`: **9 / 9 targets verified OK** (markers, SHA-256, lexical brace balance).

### 3.3 Real XNU-8796 `-DKERNEL` Compile & Zero-PAN Disassembly Audit (`xnu-clang` + `llvm-objdump`)

Compiled directly against the exact `DEVELOPMENT_ARM64_BCM2837` component `.CFLAGS` (`arm64-apple-ios16.5`, `-DKERNEL`) with our patched shadow tree prepended:

| Object | Build Mode | Size (B) | Total Insns | PAN Insns (`pan`/`S3_0_C4_C2_3`/`S0_0_C4_C[01]_4`) | LSE Atomics |
|---|---|---:|---:|---:|---:|
| **BASELINE `copyio.o`** (`i16-f12` unpatched) | `BCM2837` (`+pan`, `__ARM_PAN_AVAILABLE__=1`) | 79,928 | 460 | **24** *(traps on A53/A72!)* | 0 |
| **`copyio_mx6.o`** (patched) | `MEIZU_MTK_ARMV80=1` MX6 (`-mcpu=cortex-a53`, `PAN=0`) | 77,640 | 403 | **0** | **0** |
| **`copyio_pro7.o`** (patched) | `MEIZU_MTK_ARMV80=1` PRO 7 (`-mcpu=cortex-a53`, `PAN=0`) | 77,640 | 403 | **0** | **0** |
| **`gic_v3_irq.o`** (patched) | `MEIZU_MTK_ARMV80=1` MX6 (10c/3cl) | 112,304 | 2,099 | **0** | **0** |
| **`gic_v3_irq_pro7.o`** (patched) | `MEIZU_MTK_ARMV80=1` PRO 7 (8c/2cl) | 112,288 | 2,099 | **0** | **0** |
| **`mtk_meizu_core.o`** (new) | `MEIZU_MTK_ARMV80=1` MX6 | 56,944 | 1,218 | **0** | **0** |
| **`pe_serial.o`** (patched) | `MEIZU_MTK_ARMV80=1` MX6 | 24,808 | 730 | **0** | **0** |
| **`psci_smp.o`** (patched) | `MEIZU_MTK_ARMV80=1` MX6 | 136,080 | 2,425 | **0** | **0** |
| **Total (7 ARMv8.0-A Objects)** | `MEIZU_MTK_ARMV80=1` | — | **9,374** | **0** | **0** |

Additionally verified:
- **Default `BCM2837` (QEMU / `vayu`) regression compile:** `mtk_meizu_core_def.o` (55,128 B), `pe_serial_def.o` (24,200 B), `gic_v3_irq_def.o` (95,632 B), `psci_smp_def.o` (134,592 B) all compile with 0 errors.
- **`ICC_CTLR_EL1` EOImode clear emitted in `gic_v3_irq.o`:** verified via `llvm-objdump -d` (`mrs x8, ICC_CTLR_EL1` / `msr ICC_CTLR_EL1, x8` present in both cold bring-up and CPU re-arm paths, runtime-gated behind `mtk_eoimode_fix=1`).

---

## 4. Recommended Boot-Arg Progression (One Variable Per Run)

```text
# Default QEMU / Qualcomm vayu (100% untouched):
(no meizu_mtk boot-arg)

# Day-1 Bring-Up (Meizu PRO 7 MT6757CD):
meizu_mtk=1 mtk_wdt_dis=1 mtk_eoimode_fix=1 loader_return_after=30
# Add UART0 polling console:
meizu_mtk=1 mtk_wdt_dis=1 mtk_eoimode_fix=1 mtk_uart=1 loader_return_after=30
# Add 2-bank sysirq + PSCI 64->32 fallback:
meizu_mtk=1 mtk_wdt_dis=1 mtk_eoimode_fix=1 mtk_sysirq=1 mtk_psci_smc32=1 loader_return_after=60

# Day-1 Bring-Up (Meizu MX6 MT6797, 10-core tri-cluster, SMC32 PSCI):
meizu_mtk=2 mtk_wdt_dis=1 mtk_eoimode_fix=1 mtk_sysirq=1 mtk_psci_smc32=1 loader_return_after=60
```

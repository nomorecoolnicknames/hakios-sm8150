# Task MZ03 Report — Milestone 1–2 Bare-Metal `mtkloader` Upgrade & Real Stock `boot.img` Packing Verification

**Date:** 2026-12-21  
**Workspace:** `/home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/`  
**Targets:**
- **Meizu PRO 7 Standard (`pro7s` / `M1792L`, `MT6757CD`)** — `-DTARGET_MEIZU_PRO7` (`32 MiB` `boot` partition)
- **Meizu MX6 (`mx6` / `m95` / `M685`, `MT6797`)** — `-DTARGET_MEIZU_MX6` (`16 MiB` `boot` partition)

---

## 1. Deliverables

| File | Description |
|---|---|
| [meizu_mtkloader.h](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/meizu_mtkloader.h) | Verified stock-DTB board maps for PRO 7 & MX6, compile-time switches (`XNU_SERIAL` placeholder `"HAKIOS0000000000"`, `MEIZU_FORCE_XNU_RAMBOOT`, `MSDC_TEST`, `XNU_CORES`, `XNU_WDT_SECONDS`), `mz_boot_args` rev 2 / ver 2 (`_Static_assert`-checked), Mach-O64 / `XNUP` / `ramoops` / state-machine API |
| [meizu_mtkloader_start.S](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/meizu_mtkloader_start.S) | Freestanding AArch64 entry with 64-byte ARM64 Linux `Image` header (`ARM\x64` at `+0x38`, `res2`/`res3` packer slots), `meizu_jump_to_xnu` (zeroes `CNTVOFF_EL2` on EL2→EL1h drop), `meizu_xnu_return_stub` (set/way PoC D-cache clean + MMU/cache off + `x29/x30/TCR/TTBR1` capture → `meizu_xnu_returned`), PIC `meizu_chain_stub`, `meizu_psci_system_reset`, dual SMC64→SMC32 `meizu_psci_cpu_on`, exception vector table |
| [meizu_mtkloader.ld](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/meizu_mtkloader.ld) | Linker script rooted at `0x40080000` with link-time `ASSERT((__loader_end - _start) <= 0x40000)` |
| [meizu_adt_builder.h](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/meizu_adt_builder.h) | Bounds-checked little-endian Apple DeviceTree (ADT) binary serializer emitting `/`, `/chosen` (+ Adler-32 CHRP NVRAM bank), `/chosen/memory-map` (`RAMDisk`/`RAMDisk1`), `/defaults`, `/product`, `/options`, `/pram`, `/cpus/cpu0..N` (exact MPIDRs, `timebase-frequency = 13000000`, **strictly excluding watcher core**), `/arm-io`, `/arm-io/gic`, `/arm-io/uart0`, `/arm-io/mtk-fb`, `/arm-io/mtk-msdc`, `/arm-io/mtk-usb` |
| [meizu_ovl_dsi.h](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/meizu_ovl_dsi.h) | `DISP_OVL0` alpha (`OVL_CON_AEN`) & layer-3 Orange State clearing + `DISP_MUTEX` commit + **live-readback-gated `DSI0_START` Command-Mode trigger** (`DSI_CON_EN == 1 && (DSI_MODE_CTRL & 3) == 0` for PRO 7 Samsung AMOLED, leaving MX6 Video-Mode Sharp LCD undisturbed) |
| [meizu_msdc_pio.h](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/meizu_msdc_pio.h) | Optional (`-DMSDC_TEST=1`) read-only `MSDC0` (`0x11230000`) PIO eMMC GPT reader adapted from upstream `mtkloader/msdc.h` |
| [meizu_mtkloader.c](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/meizu_mtkloader.c) | Full freestanding v2 loader: `TOPRGU` WDT disarm, bounds-checked FDT parser, default-Android safe one-shot `pmsg` (`"DARWIN-REDWOOD:BOOT-XNU"`) + 3-copy majority-voted `MARKER_PA` (`NXRN` hung-XNU log rescue / `NXDN` clean-return Android handoff), largest 32 MiB-aligned DRAM hole carver, Mach-O64 `LC_SEGMENT_64` / `LC_UNIXTHREAD` / `LC_SYMTAB` relocator + `XNULDRST` stub + `EOImode` + `vc_colors` + `vmapple_uart` patcher, warm-return handler |
| [chainboot_meizu_v2.py](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/chainboot_meizu_v2.py) | Upgraded AOSP `boot.img` v0 packer supporting `--target pro7|mx6` (`32 MiB` / `16 MiB` partition guards), exact `zlib` `Image.gz-dtb` split + verbatim trailing DTB preservation, `XNUP` container builder, ARM64 header patching, AOSP v0 SHA-1 recomputation, and round-trip self-verification |
| [test_mz03_loader.c](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/test_mz03_loader.c) | Host C unit test suite (GCC & Clang `-fsanitize=address,undefined`) covering ADT binary parsing, watcher-core exclusion, Mach-O64 relocation & patching, `pmsg`/`NXRN`/`NXDN`/`RAMBOOT` state machine, real PRO 7 & MX6 `reserved-memory` DRAM carving, `boot_args`, CMD vs VDO display gating, FDT parser, and GPT parser |

---

## 2. Verified Hardware Truth Table (Extracted from Real Stock DTBs & Partitions)

All register bases below were verified directly against `pro7s-stock-boot-dtb.dts`, `mx6-stock-boot-dtb.dts`, and the real stock `boot.img` dumps on `n8n`:

| Subsystem | Meizu PRO 7 (`pro7s`, `MT6757CD`) | Meizu MX6 (`m95`, `MT6797`) | Notes |
|---|---|---|---|
| **Boot partition max** | **`33,554,432 B` (`32 MiB`)** | **`16,777,216 B` (`16 MiB`)** | MX6 is 16 MiB (not 32 MiB!); enforced by `--target mx6` |
| **Boot header / page** | AOSP v0, `2048 B`, `Image.gz-dtb` | AOSP v0, `2048 B`, `Image.gz-dtb` | `kaddr=0x40080000`, `raddr=0x45000000`, `taddr=0x44000000` |
| **GIC (`arm,gic-v3`)** | `GICD=0x0c000000` (`0x40000`), `GICR=0x0c200000` (`0x200000`) | `GICD=0x19000000` (`0x40000`), `GICR=0x19200000` (`0x200000`) | Both confirmed GICv3 |
| **`sysirq` (intpol)** | `0x10200620`, `0x10200690` | `0x10220620`, `0x10220690` | 2 banks each |
| **`/arm-io` ADT span** | `0x0c000000 + 0x0c000000` (`0x0c000000..0x18000000`) | `0x10000000 + 0x0a000000` (`0x10000000..0x1a000000`) | Covers GIC, WDT, UART0, MSDC0, USB, DISP |
| **CPUs & MPIDRs** | 8× A53: `0x000..0x003` (1.638 GHz), `0x100..0x103` (2.340 GHz) | 10-core: `0x000..0x003` (A53 1.391G), `0x100..0x103` (A53 1.950G), `0x200..0x201` (A72 2.288G) | Offer order puts boot `0x000` first, then fastest cluster; watcher strictly excluded |
| **Arch Timer** | `13,000,000 Hz` (`0xc65d40`), PPI 27 | `13,000,000 Hz` (`0xc65d40`), PPI 27 | `CNTVOFF_EL2` zeroed on EL2→EL1h drop |
| **`pstore` / `ram_console`** | `pstore@44410000` (`0xe0000`), `ram_console@44400000` (`0x10000`) | `pstore@44410000` (`0xe0000`), `ram_console@44400000` (`0x10000`) | `pmsg` at `0x444e0000` (`0x10000`), `console` at `0x444a0000` (auto-detects `0x4449f000` 4K ftrace) |
| **`DISP_OVL0`** | **`0x1400b000`** (fixed from old `0x14007000` guess!) | **`0x1400b000`** | `0x14007000` was `mdp_wrot0`! |
| **`MM_MUTEX` (`DISP_MUTEX`)** | **`0x14025000`** | **`0x1401f000`** | Differs between SoCs |
| **`DSI0` / Panel Mode** | **`0x14022000`** (`d53g_fhd_dsi_cmd_sec`, **Command Mode**) | **`0x1401c000`** (`ft8716_fhd_vdo_sharp`, **Video Mode**) | `DSI_START` gated on live `DSI_MODE_CTRL == 0` |
| **`APUART0` / `TOPRGU` / `MSDC0` / `SSUSB`** | `0x11002000` / `0x10007000` / `0x11230000` / `0x11270000` | `0x11002000` / `0x10007000` / `0x11230000` / `0x11270000` | Identical bases on both SoCs |

---

## 3. Host Sanitizer Tests & AArch64 Freestanding Build Matrix

Executed on `build` VM inside an ephemeral `/tmp/mz03_build.*` directory (`trap "rm -rf $TD" EXIT`):

### 3.1 Host Unit Tests (`test_mz03_loader.c` — 6 Test Suites)

| Toolchain & Flags | Targets | Result |
|---|---|---|
| `gcc -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined` | `TARGET_MEIZU_PRO7`, `TARGET_MEIZU_MX6` | **PASS** (6/6 suites × 2 targets, 0 warnings, 0 ASan/UBSan findings) |
| `clang -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined` (`setarch x86_64 -R` on Linux 6.8) | `TARGET_MEIZU_PRO7`, `TARGET_MEIZU_MX6` | **PASS** (6/6 suites × 2 targets, 0 warnings, 0 ASan/UBSan findings) |

### 3.2 Real AArch64 Freestanding Cross-Compiles (`aarch64-linux-gnu-gcc`)

Compiler flags: `-std=c11 -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra -Werror`

| Variant | Flat Binary Size (`<= 262,144 B`) | ELF `text / data / bss` | `+0x38` Magic | SIMD/FP Insns | SHA-256 |
|---|---|---|---|---|---|
| `pro7` (default Android safe) | **25,304 B** (`9.7%` of 256 KiB) | `25124 / 176 / 13648` | `41524d64` (`ARM\x64`) | **0** | `071a572e68df76215e08ec3fc076fde473d6dbae78090181af36d7f0ddacda2f` |
| `mx6` (default Android safe) | **25,312 B** (`9.7%` of 256 KiB) | `25134 / 176 / 13648` | `41524d64` (`ARM\x64`) | **0** | `e113df1d445c219330fbd5fa1b081f0238f7d7af1a9df4c5d312edabda374434` |
| `pro7_msdc` (`-DMSDC_TEST=1`) | **26,240 B** (`10.0%` of 256 KiB) | `26064 / 176 / 14176` | `41524d64` (`ARM\x64`) | **0** | `e94222ec82f2a69f3091a67d37d0c8a10425c80d9a4f54c1cc7faaeb09919f17` |
| `pro7_ramboot` (`-DMEIZU_FORCE_XNU_RAMBOOT=1`) | **25,304 B** (`9.7%` of 256 KiB) | `25124 / 176 / 13648` | `41524d64` (`ARM\x64`) | **0** | `827576cd4d6bc2b1d58450697384ac7b09969b30088b3b8f6c0feaa551450d32` |
| `mx6_msdc` (`-DMSDC_TEST=1`) | **26,256 B** (`10.0%` of 256 KiB) | `26074 / 176 / 14176` | `41524d64` (`ARM\x64`) | **0** | `3c0ca5a1bd66b84bc5b50268e0fa8680dfee81b7626bcbaf4deec2de5f9af9f7` |
| `mx6_ramboot` (`-DMEIZU_FORCE_XNU_RAMBOOT=1`) | **25,312 B** (`9.7%` of 256 KiB) | `25134 / 176 / 13648` | `41524d64` (`ARM\x64`) | **0** | `07ab96f5639fd7b31ace5d79da3efb307bb61c843a9f36da1d81178e8859a98a` |

---

## 4. Real Stock `boot.img` End-to-End Packing & Round-Trip Verification (on `n8n`)

Tested read-only against the actual stock device dumps on `n8n` inside an ephemeral `/tmp/mz03_pack.*` directory (`trap "rm -rf $TD" EXIT`, zero files left behind, zero phones touched):

### 4.1 Real Stock PRO 7 `boot.img` (`/srv/forge/android/pro7s-stock-dump-20261130/partitions/boot.img`)
- **Stock:** `33,554,432 B` (`32.00 MiB`), AOSP v0, `page_size=2048`, `uncomp Image=19,540,640 B`, `DTB=114,094 B` (`sha256=024c5768e3d07305d6adbd4a19c5dfb14fbbca71634c6e4913824acb99061c38`), `ramdisk=2,318,546 B`, `cmdline="bootopt=64S3,32N2,64N2"`.
- **M1 Packed (`pro7_m1.img`, loader `25,304 B`, no XNUP):**
  - `total = 10,553,344 B / 33,554,432 B` (**`23,001,088 B` / `21.94 MiB` free headroom**)
  - `VERIFY OK`: verbatim DTB match (`024c5768e3d07305...`), verbatim stock Android Image match, AOSP v0 SHA-1 `f6ae39c01942224f1f4fe02bd8a388bdf5fa795d`, output SHA-256 `cfd3c6d261df436d53989d5863636dccd0679bdcd3cf2120c9a11b0487f51149`.
- **M2 Packed (`pro7_m2_xnup.img`, loader + `XNUP` `393,344 B` `{kernel: 262176, ramdisk: 131076}`):**
  - `total = 10,555,392 B / 33,554,432 B` (**`22,999,040 B` / `21.93 MiB` free headroom**)
  - `VERIFY OK`: verbatim DTB + stock Android Image + `XNUP` entries verified, AOSP v0 SHA-1 `4556df4e380e0c21ad3d68af322dcbb4ac5f6203`, output SHA-256 `87437204c7a69ee3846c911df445c56c5fd4ffc527423c425c97c679eb31cdbc`.

### 4.2 Real Stock MX6 `boot.img` (`/srv/forge/android/meizu-fleet/captures/m95-boot-before-fox-20260929.img`)
- **Stock:** `16,777,216 B` (`16.00 MiB`), AOSP v0, `page_size=2048`, `uncomp Image=22,487,328 B`, `DTB=101,820 B` (`sha256=fdb55490fdba9d78f4a2d1eedf04091f8b67d0d6253e3852d117402f94303b52`), `ramdisk=1,364,739 B`.
- **M1 Packed (`mx6_m1.img`, loader `25,312 B`, no XNUP):**
  - `total = 10,594,304 B / 16,777,216 B` (**`6,182,912 B` / `5.90 MiB` free headroom**)
  - `VERIFY OK`: verbatim DTB match (`fdb55490fdba9d78...`), verbatim stock Android Image match, fresh AOSP v0 SHA-1 `aa52b7e668d62b74ca75c759b01f92f321b52a22`, output SHA-256 `3f1082a6013b9365c3035eec94632da264b4da87411e392f9e7feb6753e9c16b`.
- **M2 Packed (`mx6_m2_xnup.img`, loader + `XNUP` `393,344 B` `{kernel: 262176, ramdisk: 131076}`):**
  - `total = 10,596,352 B / 16,777,216 B` (**`6,180,864 B` / `5.89 MiB` free headroom**)
  - `VERIFY OK`: verbatim DTB + stock Android Image + `XNUP` entries verified, AOSP v0 SHA-1 `05d405f9224f03fd009f3395198f28f609aca291`, output SHA-256 `7228dfab1d2d27fd6993814c2785b51ae5e4c0a6f1193265e0fc087cb3231485`.
- **Negative Overflow Guard (`mx6` > `16 MiB`):**
  - Packing an incompressible 7 MiB XNU test payload failed cleanly as required:
    `ERROR: packed boot.img (17938432 B) exceeds partition limit (16777216 B) by 1161216 B`

> **Engineering Note for MX6 Milestone 2+:** Because MX6's flashed `boot` partition is `16 MiB` (`5.90 MiB` compressed headroom after stock Android kernel+ramdisk), full XNU+ramdisk payloads (`~10–15 MiB` compressed) should either be tested via one-shot `fastboot boot` RAM probe (`-DMEIZU_FORCE_XNU_RAMBOOT=1`) or fetched from an eMMC partition via `MSDC0` (`meizu_msdc_pio.h`). PRO 7's `32 MiB` `boot` partition has **`21.94 MiB`** compressed headroom and fits the full XNU + small root `XNUP` payload directly in `boot`.

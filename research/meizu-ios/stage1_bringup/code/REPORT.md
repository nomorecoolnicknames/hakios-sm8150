# Task F46-05 Report — Stage-1 `mtkloader` C Prototype & `chainboot-meizu.py` Packer (Meizu PRO 7 & MX6)

**Date:** 2026-12-21  
**Targets:**
- **Meizu PRO 7 Standard (`M1792L` / `pro7s`, `MT6757CD`)** — `-DTARGET_MEIZU_PRO7`
- **Meizu MX6 (`m95` / `M685`, `MT6797`)** — `-DTARGET_MEIZU_MX6`

---

## 1. Deliverables (`/home/vlad/brawl2/meizu-ios-research/stage1_bringup/code/`)

| File | Role |
|---|---|
| [meizu_stage1.h](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/code/meizu_stage1.h) | Shared public API, `meizu_ramoops_hdr` (`DBGC`), `meizu_fdt_info`, `meizu_payload_info`, and `_Static_assert`-verified XNU-8796 `struct meizu_boot_args` (rev 2, ver 2) |
| [meizu_stage1_start.S](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/code/meizu_stage1_start.S) | Freestanding AArch64 entry with 64-byte ARM64 Linux `Image` header (`ARM\x64` at `+0x38`, `res2`/`res3` packer slots), EL1/EL2 vector install, stack at `0x40078000`, `.bss` zeroing, `meizu_chain_stub`, `meizu_jump_to_xnu` (zeroing `CNTVOFF_EL2` on EL2→EL1h drop), and `meizu_psci_smc` |
| [meizu_stage1.ld](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/code/meizu_stage1.ld) | Linker script rooted at `0x40080000` (`MTK_KERNEL_LOAD_PA`) with `.text.boot` first, aligned `.bss`, and link-time `ASSERT` enforcing total image size `<= 0x40000` (256 KiB `MTK_CHAIN_OFFSET`) |
| [meizu_stage1_loader.c](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/code/meizu_stage1_loader.c) | Freestanding bare-metal Stage-1 loader (`-mgeneral-regs-only -mstrict-align -fno-builtin -nostdlib`): immediate `TOPRGU` WDT disarm, bounds-checked FDT parser (`/memory`, `/reserved-memory/ramoops`, `/chosen/bootargs`, `atag,videolfb-*`, `simple-framebuffer`, GIC, `sysirq`, `UART0`, `PMIC/PWRAP`, `/cpus`), `UART0` + RAM `plog` (`DBGC`) dual logger, `DISP_OVL0` Orange State clearing + Milestone 0 diagnostic banner & 6 color bars, and `XNUP` payload / `boot_args` Milestone 1 handoff stub |
| [chainboot-meizu.py](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/code/chainboot-meizu.py) | Standalone Python 3 `boot.img` v0 (`ANDROID!`) packer: exact `zlib` framing split of `Image.gz-dtb`, verbatim stock DTB preservation, `XNUP` container builder, ARM64 header patching (`image_size`, `res2`, `res3`), AOSP v0 SHA-1 recomputation, page-alignment & partition-size checks, and full round-trip self-verification (`--inspect` / `--verify-only` supported) |
| [test_meizu_stage1_host.c](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/code/test_meizu_stage1_host.c) | Host C unit test suite (GCC & Clang under `-fsanitize=address,undefined`) covering WDT disarm, bounded UART TX timeout, `plog` ring wrap/recovery, valid + malformed FDT safety, `DISP_OVL0` + framebuffer pixel verification, and `XNUP` / Mach-O 64 / `boot_args` handoff |
| [test_meizu_stage1.py](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/code/test_meizu_stage1.py) | Python 3 unit & end-to-end test suite for `chainboot-meizu.py` (2048/4096 pages, multi-DTB + alignment pads, `XNUP` payloads, negative rejection tests, and real cross-compiled AArch64 Stage-1 binaries) |

---

## 2. Key Engineering Highlights

1. **Immediate `TOPRGU` Watchdog Disarm (`meizu_stage1_run` Step 1):**
   - Reads `MTK_WDT_STATUS` (`+0x0C`) first to preserve boot-reason telemetry, then calls `mtk_wdt_disable()` (`WDT_MODE_KEY = 0x22000000`, clears `EN | IRQ_EN | DUAL_EN`, kicks `WDT_RST = 0x1971`) and verifies `MTK_WDT_MODE.EN == 0` so LK's 30-second watchdog never resets the handset during bring-up.
2. **Zero-Soldering Telemetry (`UART0` + TWRP `ramoops` `plog` + Display):**
   - Preserves LK's `UART0` baud/pinmux (`mtk_uart_init_keep_baud`) with a bounded TX spin timeout (`20,000` polls) so a gated UART clock can never hang the loader.
   - Writes an Android/TWRP pstore-compatible `"DBGC"` (`0x43474244`) circular ring buffer directly into the DTB-discovered `/reserved-memory/ramoops` console zone (falling back cleanly to an 8 KiB BSS ring buffer if `ramoops` is absent), allowing full DTB/hardware probe readback via `/sys/fs/pstore/console-ramoops-0` without soldering UART pads.
3. **Bounds-Checked FDT Probe (Resolves PRO 7 & MX6 Hardware Discrepancies on Boot #1):**
   - Parses LK's `x0` DTB using strict byte-wise big-endian reads (zero unaligned loads; safe with MMU off) and prints a full summary of `/memory`, `/reserved-memory`, `/chosen/bootargs`, `atag,videolfb-*`, `simple-framebuffer`, **GIC** (`arm,gic-v3` vs `arm,gic-400` + exact `GICD`/`GICR` bases), `sysirq` banks, `UART0` base/SPI, `TOPRGU` base, read-only `PMIC/PWRAP` probe (zero PMIC writes), and `/cpus` `MPIDR`s.
4. **Visual Milestone 0 Verification (`DISP_OVL0` + High-Contrast Banner):**
   - Clears LK's `DISP_OVL0` per-pixel alpha (`OVL_CON_AEN`) and layer-3 "Orange State" overlay (`OVL_SRC_CON = 1`), then renders a high-contrast `1080×1920` (4352-byte aligned pitch) banner, 6 labeled RGB/CMY/White verification bars, and live `CurrentEL`/`MPIDR`/`CNTFRQ_EL0`/`SCTLR`/WDT/RAM/DTB/GIC/UART/PMIC/`XNUP` status using a compact built-in 8×8 bitmap font.
5. **Milestone 1 `XNUP` Handoff Readiness:**
   - Parses HakiOS-compatible 16-byte-aligned `"XNUP"` payloads (`kernel` + `ramdisk`), validates 64-bit Mach-O `LC_SEGMENT_64` and `LC_UNIXTHREAD` entry VA, carves the largest 32 MiB-aligned DRAM window avoiding DTB reserved holes, and populates `_Static_assert`-verified `struct meizu_boot_args` (rev 2, ver 2). Gated behind `-DMEIZU_ENABLE_XNU_JUMP=1` (0 by default in M0).
6. **Meizu `boot.img` v0 Packer (`chainboot-meizu.py`):**
   - Uses `zlib.decompressobj(16 + MAX_WBITS)` to locate the exact gzip member boundary in `Image.gz-dtb` and re-appends the stock trailing DTB(s) byte-for-byte after the repacked gzip stream, recomputing AOSP v0 SHA-1 and self-verifying every output image before exit.

---

## 3. Build & Verification Matrix (All Passing)

Executed via clean stdin-streamed build in an ephemeral `/tmp` directory on `build` VM (`trap "rm -rf $TD" EXIT`, zero leftover files on VM; zero phones touched):

| Check | Toolchain / Flags | Target(s) | Result |
|---|---|---|---|
| **Host C Unit Tests (GCC)** | `gcc -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined` | `TARGET_MEIZU_PRO7`, `TARGET_MEIZU_MX6` | **PASS** (0 warnings, 0 ASan/UBSan findings) |
| **Host C Unit Tests (Clang)** | `clang -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined` | `TARGET_MEIZU_PRO7`, `TARGET_MEIZU_MX6` | **PASS** (0 warnings, 0 ASan/UBSan findings) |
| **AArch64 Freestanding Build (PRO 7)** | `aarch64-linux-gnu-gcc -std=c11 -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra -Werror` | `TARGET_MEIZU_PRO7` | **PASS** — `22,064 B` (`text=21880, data=184, bss=15552`), `+0x38 = "ARM\x64"`, `0` SIMD/FP insns |
| **AArch64 Freestanding Build (MX6)** | same | `TARGET_MEIZU_MX6` | **PASS** — `22,048 B` (`text=21858, data=184, bss=15552`), `+0x38 = "ARM\x64"`, `0` SIMD/FP insns |
| **AArch64 M1 Jump Link Check** | same + `-DMEIZU_ENABLE_XNU_JUMP=1` | `TARGET_MEIZU_PRO7`, `TARGET_MEIZU_MX6` | **PASS** (clean link to `meizu_jump_to_xnu`) |
| **Python `chainboot-meizu.py` Suite** | `python3 test_meizu_stage1.py` (local + VM with real AArch64 binaries) | Synthetic v0 + real `meizu_stage1_{pro7,mx6}.bin` | **PASS** (`5/5` tests OK) |

### Verified Flat Binary Hashes (Reference Build)
- `meizu_stage1_pro7.bin` (`22,064 B`, `< 262,144 B`): `c9cadd2ff8dcf18da29dc3f988f023b9e2c371447a9a34ad4237c92346961c73`
- `meizu_stage1_mx6.bin` (`22,048 B`, `< 262,144 B`): `7df667be9c07e17667e34c3722bbe59ad609dbce52674886d17694044e7310ca`

---

## 4. Build & Pack Quick-Start (For Milestone 0 RAM-Boot When Ready)

```bash
# 1. Cross-compile freestanding Stage-1 binary (on build VM):
A64_FLAGS="-std=c11 -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra -Werror"
aarch64-linux-gnu-gcc $A64_FLAGS -DTARGET_MEIZU_PRO7 -c meizu_stage1_start.S -o start.o
aarch64-linux-gnu-gcc $A64_FLAGS -DTARGET_MEIZU_PRO7 -c meizu_stage1_loader.c -o loader.o
aarch64-linux-gnu-gcc -nostdlib -static -Wl,-T,meizu_stage1.ld -Wl,--build-id=none start.o loader.o -o meizu_stage1_pro7.elf
aarch64-linux-gnu-objcopy -O binary meizu_stage1_pro7.elf meizu_stage1_pro7.bin

# 2. Pack into a verified boot.img v0 preserving the stock DTB verbatim:
./chainboot-meizu.py --stock stock_boot.img --stage1 meizu_stage1_pro7.bin --out m0_pro7_boot.img

# 3. (Only after M0 stock DTB audit & Vlad's approval) RAM-boot test only:
# fastboot boot m0_pro7_boot.img
```

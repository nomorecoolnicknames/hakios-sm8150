# Task MZ09 — ARM Mali-T880 (Midgard v5) Hardware GPU Driver & Mesa 25.0.7 Panfrost Midgard Metal Bridge for Meizu PRO 7 (`MT6757CD` MP2) & Meizu MX6 (`MT6797` MP4)

## Executive Summary

Task MZ09 delivers a complete, freestanding C11 hardware GPU driver core (`mtk_mali_t880_logic.h`), XNU-8796 kernel driver (`mtk_mali_t880.c`), Mesa 25.0.7 Panfrost Midgard v5 audit & automated patcher (`panfrost_midgard_meizu_audit.md`, `apply_mz09_panfrost_midgard.py`), and ASan+UBSan verification suite (`test_mz09_mali_t880.c`) adapting upstream HakiOS's working MediaTek Mali + Panfrost Metal stack (`remotes/upstream/mtk`) from **Infinix Hot 20 (`MT6768` Mali-G52, Bifrost v7)** to **Meizu PRO 7 Standard (`MT6757CD`, Mali-T880 MP2)** and **Meizu MX6 (`MT6797`, Mali-T880 MP4)**.

Every hardware register write is strictly opt-in behind boot-arg `meizu_mali=0|1|2` (default **`0`**, zero MMIO writes) and defaults to synchronous fence completion (`meizu_mali_sync=1`, enforcing the `rwm_async=0 rwm_finish=1` anti-tearing invariant proven in `remotes/upstream/mtk:docs/metal-x6826b-plan.md`).

---

## 1. Deliverables Inventory (`/home/vlad/brawl2/meizu-ios-work/mz09_mali_t880_panfrost/`)

| File | Role |
|---|---|
| [mtk_mali_t880_logic.h](file:///home/vlad/brawl2/meizu-ios-work/mz09_mali_t880_panfrost/mtk_mali_t880_logic.h) | Pure freestanding C11 hardware logic (`-DKERNEL` + host `-Wpedantic -Werror`): MT6757CD MP2 & MT6797 MP4 `SCPSYS`/MTCMOS + `TOPCKGEN` + `INFRACFG_AO` bus-prot + `MFGCFG` BG3D sequences, Midgard v5 `GPU_ID` & quirks, 4-level `ARM_MALI_LPAE` 48-bit MMU + AS `LOCK`/`FLUSH_PT`/`FLUSH_MEM`/`UPDATE` engine, JS0/JS1/JS2 Job Manager + sync fence + fault decoder + soft-reset recovery, Panfrost DRM `GET_PARAM`/IOVA/ioctl compatibility layer |
| [mtk_mali_t880.c](file:///home/vlad/brawl2/meizu-ios-work/mz09_mali_t880_panfrost/mtk_mali_t880.c) | XNU-8796 `bsd/dev/` kernel driver cleanly adapted from upstream `redwood_mali.c`, exporting the drop-in `redwood_mali_*` kernel ABI for `RedwoodMali.cpp` + `redwood_drm.c` behind `meizu_mali=0|1|2` & `meizu_mali_sync=1` |
| [panfrost_midgard_meizu_audit.md](file:///home/vlad/brawl2/meizu-ios-work/mz09_mali_t880_panfrost/panfrost_midgard_meizu_audit.md) | Hunk-by-hunk audit of upstream `tools/mesa/{panfrost-darwin,air-panfrost,panfrost-redwood-perf,panfrost-osmesa-air}.patch`, `air_metal.c`, `redwood_drm.c`, and Midgard v5 16-bit / `midgard_compile_shader_nir()` behavior |
| [apply_mz09_panfrost_midgard.py](file:///home/vlad/brawl2/meizu-ios-work/mz09_mali_t880_panfrost/apply_mz09_panfrost_midgard.py) | Idempotent `--check` / `--dry-run` / `--apply` patcher adapting `panfrost-darwin.patch` & `air-panfrost.patch` to Midgard v5 (`--arches 5,7` or `--arches 5`) |
| [test_mz09_mali_t880.c](file:///home/vlad/brawl2/meizu-ios-work/mz09_mali_t880_panfrost/test_mz09_mali_t880.c) | 8-suite host C11 ASan+UBSan verification harness with simulated MediaTek `TOPCKGEN`/`INFRACFG`/`SPM`/`MFGCFG`/`Mali-T880` MMIO bank and 4 KB page-table pool |

---

## 2. Critical Hardware Audit: Midgard v5 (`Mali-T880`) vs Bifrost v7 (`Mali-G52`)

### 2.1 `GPU_ID` Correction (`0x0880` vs `0x0820`)
Verified directly from both `n8n` vendor Midgard kernels (`mali_kbase_gpu_id.h:35-38`) and Mesa 25.0.7 (`src/panfrost/lib/pan_props.c:52-60`):
- **`0x0880` (`GPU_ID_PI_TFRX`) = ARM Mali-T880** (`MODEL(0x880, 0, "T880", ...)` — Midgard v5, hierarchical tiling enabled, 8192 px max texture).
- **`0x0820` (`GPU_ID_PI_T82X`) = ARM Mali-T820** (`no_hierarchical_tiling = true`).
- `mtk_mali_t880_logic.h` reads the real hardware `GPU_ID`, accepts Midgard v5 family IDs (`0x0880`, `0x0860`, `0x0830`, `0x0820`, `0x0750`), applies the Mali-T880 r2p0+ (`rev >= 0x2000`) `GPU_JM_CONFIG` (`0xF00`) job-throttle erratum (`0x3F << 3`), and **strictly rejects Bifrost/Valhall (`prod >= 0x1000`, e.g., `0x7212` G52)**.

### 2.2 MMU Delta: Midgard `ARM_MALI_LPAE` vs Bifrost `AArch64` Stage-1
Verified directly against `pro7s-kernel-lts44/.../mali_kbase_mmu_mode_lpae.c` and `mali_midg_regmap.h`:

| Feature | Upstream `redwood_mali.c` (Bifrost `Mali-G52`) | `mtk_mali_t880_logic.h` (Midgard v5 `Mali-T880`) |
|---|---|---|
| **MMU Mode Register** | `AS_TRANSCFG` (`+0x30`) = mode `6` (`AARCH64_4K`) | **Legacy `ARM_MALI_LPAE` (`AS_TRANSCFG` does NOT exist; writes blocked by MMIO guard!)** |
| **VA Depth** | 35-bit (3 levels: L1/L2/L3) | **48-bit (4 levels: L0[47:39], L1[38:30], L2[29:21], L3[20:12])** |
| **`AS_TRANSTAB` Format** | Pure PGD PA (`pt_top_phys`) | `(pgd_pa & ~0xFFFULL) \| ADRMODE_TABLE (3) \| READ_INNER (4)` |
| **Identity Mode** | `AS_TRANSTAB=0`, `AS_TRANSCFG=2` | `AS_TRANSTAB = ADRMODE_IDENTITY (2)` |
| **L3 Leaf Low Bits** | `0b11` (`PTE_PAGE`) | **`0b01` (`ENTRY_IS_ATE`)** — `0b11` at L3 is invalid on Midgard! |
| **Read/Write Permissions** | AArch64 `AP[7:6] = 0b01` (`1 << 6`) | **Independent bits: `RD = (1 << 6)`, `WR = (1 << 7)`** — AArch64 `AP_RW` would fault read-only on Midgard! |
| **`AS_MEMATTR` Encoding** | `0x88888888_88888888` | `idx0=0x48` (normal), `idx1=0x4F` (cache-all), `idx2=0x4D` (write-alloc), `idx3=0x88` (outer), `idx4=0x8D` (outer-WA), `idx5=0x44` (uncached) |
| **TLB Flush** | `TRANSCFG_WALK_NC` fastmap skip | Explicit `AS_LOCKADDR` (min 32 KB, `width - 1`) -> `LOCK` -> `FLUSH_PT`/`FLUSH_MEM` -> `UNLOCK` |

---

## 3. Verified Vendor `SCPSYS` / `MFG` Power Sequences (`n8n` Citations)

Every single register offset, status bit, SRAM PDN/ACK bit, clock mux shift, bus-protection bit, and GIC SPI was verified directly from the real Meizu stock DTBs and vendor kernels on `n8n` (notice how **all three** differ from `MT6768` in upstream `mtkmali.h`!):

| Parameter | MT6768 (Upstream `mtkmali.h`, Bifrost) | **MT6757CD (PRO 7 Std, Mali-T880 MP2)** | **MT6797 (MX6, Mali-T880 MP4)** |
|---|---|---|---|
| **Vendor Sources** | `clk-mt6768-pg.c` | `pro7s-kernel-lts44/.../clk-mt6757{-pg,}.c`, `mtk_config_platform.c`, `pro7s-stock-boot-dtb.dts:3342` | `meizu_mx6_m95/.../clk-mt6797{-pg,}.c`, `mtk_config_platform.c`, `mx6-stock-boot-dtb.dts:3708` |
| **Mali MMIO / MFGCFG** | `0x13040000` / `0x13000000` | `0x13040000` (`0x4000`) / `0x13000000` (`BG3D=bit 0`) | `0x13040000` (`0x4000`) / `0x13000000` (`BG3D=bit 0`) |
| **IRQs (`JOB/MMU/GPU`, `LEVEL_LOW`)** | MT6768 SPIs | **SPI `0xF7` / `0xF6` / `0xF5`** (GIC `279/278/277`) | **SPI `0x108` / `0x107` / `0x106`** (GIC `296/295/294`) |
| **`TOPCKGEN CLK_CFG_1 (0x50)`** | shift 0, gate 7, `syspll_d3=2` | **shift 24, gate 31, `UPDATE=0x04` bit 7, `syspll_d3=3`** | **shift 24, gate 31, `UPDATE=0x04` bit 7, `syspll_d3=2`** |
| **`SPM POWERON_CONFIG_EN`** | `0x10006000` | `0x000 = (0x0B16 << 16) \| 1` | `0x000 = (0x0B16 << 16) \| 1` |
| **`MFG_ASYNC`** | `0x334`, sta `1<<14` | `0x334`, **sta `1<<23`**, no SRAM | `0x334`, **sta `1<<13`**, no SRAM |
| **`MFG`** | `0x338`, sta `1<<11`, SRAM `8/12` | `0x338`, **sta `1<<4`**, **SRAM PDN `1<<8`, ACK `1<<16`** | `0x338`, **sta `1<<12`**, **shared `MFG_SRAM_CON (0x33C)` PDN `0x3<<0`, ACK `0x3<<16`** |
| **`MFG_CORE0..N`** | `0x34C`/`0x310`, sta `12/13`, SRAM `8/12` | `CORE0=0x33C` (sta `31`), `CORE1=0x340` (sta `30`), **SRAM PDN `1<<5`, ACK `1<<6`** | `CORE0..3=0x340..0x34C` (sta `11..8`), **PDN `1<<8` in own `PWR_CON`, ACK `1<<(20+i)` in `MFG_SRAM_CON (0x33C)`**, order `RST_B=1 -> ISO=0 -> CLK_DIS=0` |
| **`INFRACFG_AO` Bus Prot** | `0x2A4` bits `21,22,25` | `0x220`/`0x228` **bits `21\|22`**, cleared right after `MFG` | `0x220`/`0x228` **bit `21`**, cleared after `BG3D` + 100 us |
| **`SHADER_PRESENT`** | `0x3` (G52 MC2) | **`0x3` (T880 MP2)** | **`0xF` (T880 MP4)** |

---

## 4. Build, Sanitizer, Cross-Compile & Patch Verification Results

Executed cleanly on `build` (`remeizu-build-base`) and locally (zero live trees mutated):

| Verification Step | Command / Toolchain | Result |
|---|---|---|
| Host C11 + ASan + UBSan (GCC) | `gcc -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined test_mz09_mali_t880.c` | **8/8 tests PASSED**, 0 warnings, 0 ASan/UBSan findings |
| Host C11 + ASan + UBSan (Clang) | `clang -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined test_mz09_mali_t880.c` | **8/8 tests PASSED**, 0 warnings, 0 ASan/UBSan findings |
| XNU `-DKERNEL` Freestanding (GCC + Clang) | `{gcc,clang} -std=c11 -DKERNEL -DMEIZU_MALI_KERNEL_SHIM -O2 -Wall -Wextra -Werror -Wpedantic -c mtk_mali_t880.c` | **PASSED**, 0 warnings (`43,432 B` GCC / `39,888 B` Clang) |
| AArch64 Cross-Compile (Linux ELF) | `aarch64-linux-gnu-gcc -std=c11 -DKERNEL -DMEIZU_MALI_KERNEL_SHIM -O2 -Wall -Wextra -Werror -Wpedantic -c mtk_mali_t880.c` | **PASSED**, clean `ELF 64-bit LSB relocatable, ARM aarch64` (`31,704 B`) |
| Darwin ARM64 XNU Cross-Compile (`xnu-clang`) | `xnu-clang -arch arm64 -std=c11 -DKERNEL -DMEIZU_MALI_KERNEL_SHIM -O2 -Wall -Wextra -Werror -Wpedantic -c mtk_mali_t880.c` | **PASSED**, clean `Mach-O 64-bit arm64 object` |
| Mesa 25.0.7 Midgard Patcher (`--arches 5,7` & `5`) | `python3 apply_mz09_panfrost_midgard.py --dry-run / --apply / --check` + `patch --dry-run` vs `mesa-25.0.7` | **PASSED**, idempotent; all 4 Panfrost Midgard v5 hunks apply cleanly with zero fuzz |

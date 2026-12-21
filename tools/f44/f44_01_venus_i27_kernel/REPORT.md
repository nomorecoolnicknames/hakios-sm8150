# F44-01 Report: SM8150 Venus `VIDC_CTRL_INIT` Layout + XNU-12377 Alias-Free Normal-NC HFI (`vayu_wcomb_handoff`)

- **Role:** F44-01 Kernel Coder
- **Target:** POCO X3 Pro (`vayu`, SM8150-AC), iOS 27 (`XNU-12377`, `macbuild:~/hakios-build/vayu-shared/`)
- **Live trees modified:** **NONE** (all anchors verified read-only against live `macbuild` files and 2-pass self-tested on temporary copies).
- **Inputs:** [`R44_01_venus_vidc_init.md`](file:///home/vlad/brawl2/f44-work/research/R44_01_venus_vidc_init.md), [`R44_02_venus_hfi_vt_bridge.md`](file:///home/vlad/brawl2/f44-work/research/R44_02_venus_hfi_vt_bridge.md)

---

## 1. Deliverables

All deliverables live exclusively in `/home/vlad/brawl2/f44-work/f44_01_venus_i27_kernel/`:

1. [`vayu_venus_f44_logic.h`](file:///home/vlad/brawl2/f44-work/f44_01_venus_i27_kernel/vayu_venus_f44_logic.h) — Pure C11 freestanding layout constants, boot-register & layout validator, Apps-SMMU 4 KiB L3 page-index math, early Normal-NC carveout + WB-physmap zero-overlap prover, `VIDC_CTRL_INIT` `arg0` classifier, and NC-barrier vs WB-sync planner (`_Static_assert` verified).
2. [`apply_f44_01_venus_i27.py`](file:///home/vlad/brawl2/f44-work/f44_01_venus_i27_kernel/apply_f44_01_venus_i27.py) — Idempotent 2-pass verified + lexer-aware C delimiter-balance-checked patcher targeting 3 XNU-12377 files (`15` hunks total).
3. [`test_f44_01.c`](file:///home/vlad/brawl2/f44-work/f44_01_venus_i27_kernel/test_f44_01.c) — Host C11 ASan+UBSan test suite (`121,026 checks, 0 failures`).
4. [`REPORT.md`](file:///home/vlad/brawl2/f44-work/f44_01_venus_i27_kernel/REPORT.md) — This report.

---

## 2. Summary of Kernel Changes (15 Hunks Across 3 Files)

### A. `bsd/dev/vayu_venus.c` (8 hunks)

1. **Exact Linux `hfi_venus.c` SM8150 HFI Shared-Memory Layout (`F44_01_VENUS_LINUX_HFI_LAYOUT`):**
   - `VENUS_TABLE_OFF = 0x0` → `g_table_iova = 0x25800000` (1 MiB & 2 MiB aligned; matches `UC_REGION_ADDR` and `CPU_CS_SCIACMDARG2`).
   - `VENUS_QUEUES_OFF = 0xc0` (64B cache-line aligned; 3 × `0xc8000` = `0x258000` bytes).
   - `VENUS_SFR_OFF = 0x259000` (`g_sfr_iova = 0x25a59000`, strictly after queues, zero collision with `UC_REGION_ADDR = 0x25800000`).
   - `VENUS_QDSS_OFF = 0x25a000` (`0x1000` bytes).
   - `VENUS_SHARED_BYTES = 0x300000` (3 MiB = exact Linux `SHARED_QSIZE`, fixing the `0x2600000` 38 MiB typo).
   - `VENUS_POOL_IOVA = 0x25b00000` (`VENUS_IOVA + VENUS_SHARED_BYTES`).
2. **`smmu_up()` 4 KiB L3 Bounds & Non-512-Multiple Page Verification (`F44_01_VENUS_SMMU_BOUNDS`):**
   - Verified `smmu_up()`'s `thirds`/`pages` L3 loop for `3 MiB` (`768` pages, NOT a multiple of 512) standalone (`2` L3 tables, `t=1, p=256..511` unmapped) and `3 MiB + 64 MiB` (`17,152` pages, `34` L3 tables, seamless `t=1, p=255 -> 256` transition from `g_shared_pa` to `g_pool_pa` at exact `IOVA 0x25b00000`).
   - Added explicit 2 MiB `VENUS_IOVA` alignment check, PA 4 KiB alignment check, `uint64_t` overflow check on `bytes + pool_bytes`, and `l2_start + thirds <= 512` 1 GiB boundary guard.
3. **`venus_run()` `VIDC_CTRL_INIT` Sequence & `show_sfr()` Diagnostics (`F44_01_VENUS_RUN_LINUX_INIT`, `F44_01_VENUS_WRAPPER_INTR_MASK`):**
   - Clears `CPU_CS_SCIACMDARG0 = 0` + `dsb sy` before writing boot registers.
   - Writes `UC_REGION_ADDR = g_table_iova (0x25800000)`, `UC_REGION_SIZE = VENUS_SHARED_BYTES (0x300000)`, `CPU_CS_SCIACMDARG2 = g_table_iova (0x25800000)`, `CPU_CS_SCIACMDARG1 = 1`, `SFR_ADDR = g_sfr_iova (0x25a59000)`.
   - Writes `WRAPPER_INTR_MASK = 0x8` (`WRAPPER_INTR_MASK_A2HVCODEC_MASK`, matching Linux `hfi_venus.c` `venus_boot_core()`) alongside `VIDC_CTRL_INIT = 1` + `dsb sy`.
   - Calls `venus_regs_dump("VIDC_CTRL_INIT")` **and** `show_sfr()` on **every** timeout or error path (`arg0 == 0`, `arg0 == 0xffffffff`, `(arg0 & 0xfe) == 4`, or any non-zero `(arg0 & 0xfe)`).
4. **WB Initial Sync + Opt-in Alias-Free Normal-NC HFI (`F44_01_VENUS_NC_STATE`, `F44_01_VENUS_NC_BARRIER_SYNC`, `F44_01_VENUS_QUEUES_NC_AND_LAYOUT`, `F44_01_VENUS_NC_BOOTARG`):**
   - `queues_alloc()` updates WB cache sync to `shared_for_device(0, VENUS_SFR_OFF + VENUS_SFR_BYTES)` (`[0, 0x25a000)`) so both `table` (`0x0`) and `SFR` (`0x259000`) are cleaned.
   - When `vayu_venus_nc_handoff_get(&nc_pa, &nc_sz)` returns `true` (only when `vayu_venus_nc=1` in boot-args): maps once via permanent `ml_io_map_wcomb(nc_pa, VENUS_SHARED_BYTES)` (cached in `g_shared_nc_kva`, never passed to `vayu_dma_free()` or `ml_io_unmap()` in `queues_free()`!), zeroes via `volatile uint64_t *` stores (never `DC ZVA`), and sets `g_shared_is_nc = true`.
   - When `g_shared_is_nc == true`, `shared_for_device()` and `shared_for_cpu()` execute pure `__asm__ volatile ("dsb sy" : : : "memory")` barriers (zero `dc cvac`/`dc civac` clobber of adjacent `read_idx`/`write_idx` inside HFI queue header cache lines 1–2!), while the M2/M3 buffer pool (`64 MB`) remains fast WB `vayu_dma_alloc()` RAM.
   - Preserves full `vayu_venus_hfi=1` (`SYS_INIT` -> `SYS_IMAGE_VERSION` -> `SYS_PING` -> `step_m2` 1080p H.264/HEVC encode) and `vayu_venus_vt=1` operation seamlessly over NC HFI.

### B. `osfmk/arm64/arm_vm_init.c` (3 hunks)

- Guarded by `#if defined(ARM64_BOARD_CONFIG_VAYU) && !KASAN` and **opt-in `vayu_venus_nc=1` (default 0)**:
  - Carves out `4 MiB` (`0x400000`, 2 MiB-aligned) from the top of kernel RAM (`mem_size`, `gPhysSize`, `real_phys_size`) **before** `hakios_extra_ram_init()`, `avail_end`, `real_avail_end`, `arm_vm_physmap_init()`, `ml_static_mfree()`, and `pmap_bootstrap()`.
  - Because `real_avail_end` stops at `carve_pa` (2 MiB-aligned), `arm_vm_page_granular_prot()` splits any trailing partial 32 MiB L2 twig into 16 KiB L3 PTEs that terminate cleanly at `carve_pa` (and `ARM_PTE_HINT` 2 MiB hints stop cleanly at `carve_pa`), leaving `[carve_pa, carve_pa + 0x400000)` **completely unmapped in the WB physmap** and **excluded from `vm_pages`** (zero WB alias anywhere!).
  - Enforces a `64 MiB` minimum headroom guardrail above `args->topOfKernelData`.
  - Logs one line in `arm_vm_prot_finalize()` only when `vayu_venus_nc_size != 0`.

### C. `osfmk/arm/pmap/pmap.c` (4 hunks)

- Inside `#if defined(ARM64_BOARD_CONFIG_VAYU)`:
  - Registers `("vayu-venus-nc", vayu_venus_nc_pa, vayu_venus_nc_size)` in `vayu_wcomb_handoff[]` (occupying free **slot 4** of `VAYU_HANDOFF_MAX = 4`; `4 MiB <= 64 MiB` `VAYU_HANDOFF_MAX_BYTES`) inside `vayu_wcomb_setup()`.
  - Exports `bool vayu_venus_nc_handoff_get(uint64_t *pa, uint64_t *size)`, returning `false` when unset or if `vayu_wcomb_safe=1` ever rejects the range via `vayu_wcomb_normal_range()`.
- Inside `#if !defined(ARM64_BOARD_CONFIG_VAYU)`: provides a `false`-returning stub so non-`vayu` board builds link cleanly.

---

## 3. Verification Results

| Check | Command / Target | Result |
| --- | --- | --- |
| **Host C11 ASan+UBSan Suite** | `clang -std=c11 -Wall -Wextra -Werror -O2 -fsanitize=address,undefined` on `test_f44_01.c` (macbuild ephemeral `/tmp`) | **PASS: `121,026 checks, 0 failures`** |
| **Patcher 2-Pass Self-Test (`bsd/dev/vayu_venus.c`)** | `apply_f44_01_venus_i27.py --self-test` against live `macbuild` copy | **PASS: 8 hunks, 2-pass idempotent, delimiter delta=0** |
| **Patcher 2-Pass Self-Test (`osfmk/arm64/arm_vm_init.c`)** | `apply_f44_01_venus_i27.py --self-test` against live `macbuild` copy | **PASS: 3 hunks, 2-pass idempotent, delimiter delta=0** |
| **Patcher 2-Pass Self-Test (`osfmk/arm/pmap/pmap.c`)** | `apply_f44_01_venus_i27.py --self-test` against live `macbuild` copy | **PASS: 4 hunks, 2-pass idempotent, delimiter delta=0** |

---

## 4. Suggested Single-Variable Phone Bring-Up Plan (Once Built & RAM-Probed)

1. **Run 1 (`VIDC_CTRL_INIT` layout fix alone, `vayu_venus_nc=0` default):**
   `vayu27=1 vayu_venus27=1 vayu_venus_pwr=4 vayu_venus27_voted=1 vayu_venus_regs=1`
   - Expect `arg0 == 1`, wrapper version printed, zero SMMU faults (`fsr=0`), or full SFR text on any failure.
2. **Run 2 (Opt-in Alias-Free Normal-NC HFI + `SYS_INIT` / `SYS_IMAGE_VERSION` / `SYS_PING`):**
   Add `vayu_venus_nc=1 vayu_venus_hfi=1` (also compatible with `vayu_wcomb_safe=1`).
   - Expect `vayu: venus_nc carveout [...]`, `HFI queues: 3072 KB ... Normal-NC handoff (alias-free, dsb sy)`, `SYS_INIT` + firmware version + `ping 0xbeef` PASS.
3. **Run 3 (M2/M3 1080p HEVC/H.264 encode over NC HFI + WB 64 MB buffer pool):**
   Switch `vayu_venus27=1` → `vayu_venus27=2` with `vayu_venus_nc=1 vayu_venus_hfi=1`.
   - Expect `vayu-venus: 2: PASS: one NV12 frame became a bitstream, 1 frames`.

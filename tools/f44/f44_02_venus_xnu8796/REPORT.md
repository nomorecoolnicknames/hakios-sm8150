# Track F44-02 — SM8150 Venus Multi-OS Backport for XNU-8796 (`iOS 16.5` & `macOS 13.4`)

## Summary

Backported the complete SM8150 Venus hardware bring-up stack (**F42-06** + **F43-02** + **R44-01** + **R44-08** cacheability hardening) into ONE brace-checked, 2-pass idempotent patcher targeting the byte-identical XNU-8796 `vayu_venus.c` & `vayu_venus_pwr.h` shared by **both** `iOS 16.5` (`i16-f12`) and `macOS 13.4` (`mac-f12`).

**Live trees verified untouched on `build`:**
- `build:/mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_venus.c` — SHA-256 `f5a2413d7b5df04491ad7f62810ef6fa9c049858333ccb3d93c535835bb6b6d1` (3,178 lines)
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/dev/vayu_venus.c` — SHA-256 `f5a2413d7b5df04491ad7f62810ef6fa9c049858333ccb3d93c535835bb6b6d1` (byte-identical)
- `build:/mnt/rb3/hakios-spill/i16-f12/tree/bsd/sys/vayu_venus_pwr.h` — SHA-256 `56fefeeeef0c0222758abec77e8db87920b8ff07306586445a4db2239147da25` (154 lines)
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/sys/vayu_venus_pwr.h` — SHA-256 `56fefeeeef0c0222758abec77e8db87920b8ff07306586445a4db2239147da25` (byte-identical)

**Strictly opt-in:** `vayu_venus=0` (default/absent) leaves all Venus hardware completely untouched.

---

## Changes Backported (1 Hunk in `vayu_venus_pwr.h` + 17 Hunks in `vayu_venus.c`)

### 1. F42-06 — 19-Step Power Mode 4 (`vayu_venus_pwr=4`), `g_voted` & Reverse Teardown
- **`bsd/sys/vayu_venus_pwr.h` (`F44_02_VENUS_XNU8796_PWR_MODE4`):**
  - Appends `VAYU_VENUS_POWER_GCC_XO`, `GCC_AXIC`, `GCC_AXI0`, `GCC_AXI1`, `MMCC_HANDSHAKE` after `VAYU_VENUS_POWER_RESETS` (preserving existing step IDs `1..15`).
  - Adds `VAYU_VENUS_POWER_GDSC_THEN_REST = 4u`, bumps `VAYU_VENUS_POWER_MODES = 5u`, keeps modes `0..3` bit-for-bit unchanged.
  - Adds `vayu_venus_mmcc_deferred()` and `vayu_venus_power_mode_name()`; `vayu_venus_mmcc_control(4)` returns `1` (tolerant).
  - Exact 19-step Mode 4 plan: `RAILS -> BCM -> GCC_AHB -> CC_XO -> GCC_XO -> PLL0 -> IRIS_RCG -> IRIS_AHB -> GDSC_MVSC -> MVSC_CORE -> GCC_AXIC -> GDSC_MVS0 -> MVS0_CORE -> GCC_AXI0 -> GDSC_MVS1 -> MVS1_CORE -> GCC_AXI1 -> MMCC_HANDSHAKE -> RESETS`.
- **`bsd/dev/vayu_venus.c` (`F44_02_X8796_GCC_GATING`, `DEFERRED_MMCC`, `CC_VOTED`, `MODE4_EXEC`, `MODE4_QUIESCE`, `INIT_ARGS`):**
  - Gates `gcc video_axi0` (`0xb024`) on `(g_gdsc_mask & 2u)` and `gcc video_axi1` (`0xb028`) on `(g_gdsc_mask & 4u)` in both `gcc_video_rest_up()` and `venus_resets()`.
  - Extracts `gdsc_mmcc_handshake()` / `gdsc_mmcc_down()` and `gcc_branch_down()`; defers MMCC + `HW_CONTROL` bit 1 in Mode 4 until core + AXI clocks are running (tolerant SW-control fallback when no ACK).
  - Adds `g_voted` (`vayu_venus_voted=1`, auto-enabled when `vayu_venus_pwr=4` unless overridden with `vayu_venus_voted=0`) so SM8150 voted branches (`0x8f4`, `0x890`, `0x8d0`) with `CLK_OFF=0` succeed cleanly.
  - Exact 17-step reverse teardown in `venus_power_down()` and `vayu_venus_quiesce()` (`MMCC -> axi1/mvs1/GDSC_MVS1 -> axi0/mvs0/GDSC_MVS0 -> axic/mvsc/GDSC_MVSC -> iris_ahb -> RCG -> PLL0 -> gcc_xo -> cc_xo -> gcc_ahb -> BCM(MM3)`), leaving shared rails (`mmcx.lvl`/`mx.lvl`) and `SH0`/`MC0`/`ACV` untouched.

### 2. F43-02 — Apps-SMMU Hardening, `SCM_FOUR_VALUES = 4ull`, `show_sfr()` & `VIDC_CTRL_INIT`
- **`smmu_find()` (`F44_02_X8796_SMMU_FIND`):**
  - Initializes `g_smmu_sid = VENUS_SID (0x2300)` and `g_smmu_sid_mask = VENUS_SID_MASK (0x60)`.
  - Replaces 1-way overlap check with bidirectional 15-bit overlap mask: `((stream ^ g_smmu_sid) & ~(mask | g_smmu_sid_mask) & 0x7fffu) == 0`.
  - Iterates all unreferenced CBs, skipping any CB with `(SCTLR & 1) != 0` and calling `ml_io_unmap()` on skipped CBs; resets `g_smmu_match = ~0u; g_smmu_context = 0;` on all failures.
- **`smmu_up()` (`F44_02_X8796_SMMU_UP`):**
  - Computes `sees = (1u << 31) | ((g_smmu_sid_mask & 0x7fffu) << 16) | (g_smmu_sid & 0x7fffu)` **after** `smmu_find()` succeeds, with SM8150 HYP denylist guard rejecting `0x80000000` and `0x800002e0` under `0x80007fffu`.
  - Validates L2 range (`l2_start + thirds <= 512`), 4 KiB-aligned `table_pa` and L3 `page_pa`, adds `"memory"` clobbers, and issues a trailing `dsb sy` before unlocking `&hakios_smmu_lock`.
- **`SCM_FOUR_VALUES` (`F44_02_X8796_SCM_FOUR_VALUES`):**
  - Fixes `#define SCM_FOUR_VALUES 0x11114ull` -> **`4ull`** (Qualcomm SCM 2-bit arg types, `VAL = 0`).
- **`show_sfr()` & `venus_run()` (`F44_02_X8796_HFI_SYNC_AND_SFR`, `F44_02_X8796_VENUS_RUN`):**
  - `show_sfr()` calls `shared_for_cpu(VENUS_SFR_OFF, VENUS_SFR_BYTES)` + `dmb sy` **before** reading `sfr[0]`.
  - `venus_run()` expands poll window to 500 ms (immediate exit on `arg0 != 0`), rejects any non-zero `(arg0 & 0xfe)`, and calls `venus_regs_dump("VIDC_CTRL_INIT"); show_sfr();` on **both** timeout and firmware error paths.

### 3. R44-01 — Exact SM8150 3 MiB HFI Layout & SMMU L3 Mapping
- **`bsd/dev/vayu_venus.c` (`F44_02_X8796_HFI_LAYOUT_AND_SYNC`, `F44_02_X8796_VENUS_RUN`):**
  - `VENUS_TABLE_OFF = 0x0`, `VENUS_QUEUES_OFF = 0xc0`, `VENUS_QUEUE_AREA_BYTES = 0x259000`, `VENUS_SFR_OFF = 0x259000`, `VENUS_QDSS_OFF = 0x25a000`, `VENUS_SHARED_BYTES = 0x300000` (3 MiB, exact Linux `SHARED_QSIZE`), `VENUS_POOL_IOVA = 0x25b00000`.
  - Boot registers: `UC_REGION_ADDR = CPU_CS_SCIACMDARG2 = 0x25800000` (1 MiB-aligned), `UC_REGION_SIZE = 0x300000`, `SFR_ADDR = 0x25a59000` (zero collision), `CPU_CS_SCIACMDARG0 = 0` pre-clear, `WRAPPER_INTR_MASK = g_intr_mask` (default `0x8`, overridable via `vayu_venus_imask`).
  - SMMU L3 4 KiB mapping verified across 3 MiB (`L2[300..301]`, 768 pages, 16 KiB tables) and 3 MiB + 64 MiB pool (`L2[300..333]`, 17,152 pages, exact handoff at `L2[301], L3[255] = 0x25aff000` -> `L2[301], L3[256] = 0x25b00000`).

### 4. R44-08 — XNU-8796 Cacheability Safety (Zero Unsafe WB/NC Alias by Default)
- Confirmed `i16-f12` and `mac-f12` previously allocated `kmem_alloc_contig()` (WB) and mapped a separate `ml_io_map_unmappable(..., VM_WIMG_WCOMB)` alias over the XNU-8796 `XNU_MONITOR=0` / `__ARM_PTE_PHYSMAP__=0` L2-block WB physmap.
- Default mode (`vayu_venus_wcomb=0`) now uses **pure WB `g_shared = g_shared_kva`** + `cache_line_ok()` (`CTR_EL0` 64B check) + explicit 64-byte-line `shared_for_device()` (`dc civac` + `dsb sy`) and `shared_for_cpu()` (`dc ivac` + `dsb sy`) across `queues_alloc()`, `hfi_write()` (with ring-wrap two-span sync), `hfi_read()` (with ring-wrap two-span sync and `table_for_device()` before `hfi_doorbell()`), and `show_sfr()`.
- Opt-in diagnostic `vayu_venus_wcomb=1` retains A/B comparison capability on a single variable without rebuilding.

---

## Deliverables

All files reside strictly in `/home/vlad/brawl2/f44-work/f44_02_venus_xnu8796/`:
- [vayu_venus_xnu8796_f44_logic.h](file:///home/vlad/brawl2/f44-work/f44_02_venus_xnu8796/vayu_venus_xnu8796_f44_logic.h) — Pure C11 zero-float host-testable logic header covering F42-06, F43-02, R44-01, and R44-08.
- [apply_f44_02_venus_xnu8796.py](file:///home/vlad/brawl2/f44-work/f44_02_venus_xnu8796/apply_f44_02_venus_xnu8796.py) — Brace-checked, 2-pass idempotent patcher for `bsd/sys/vayu_venus_pwr.h` + `bsd/dev/vayu_venus.c`.
- [test_f44_02.c](file:///home/vlad/brawl2/f44-work/f44_02_venus_xnu8796/test_f44_02.c) — C11 ASan+UBSan host test suite with patched `vayu_venus_pwr.h` ABI parity checks.
- [REPORT.md](file:///home/vlad/brawl2/f44-work/f44_02_venus_xnu8796/REPORT.md) — This report.

---

## Verification Results

1. **Live Tree 2-Pass Idempotency & Delimiter Balance (`--self-test` on `build`, read-only against live trees):**
   - `build:/mnt/rb3/hakios-spill/i16-f12/tree`: `SELF-TEST PASS` (1 `pwr.h` hunk + 17 `venus.c` hunks, balanced C delimiters, all invariants verified, pass 2 `ALREADY_APPLIED` byte-identical).
   - `build:/mnt/rb3/hakios-spill/mac-f12/tree`: `SELF-TEST PASS` (identical).
   - Live tree SHA-256 hashes confirmed 100% unmodified afterwards.
2. **C11 ASan + UBSan Host Test Suite (`-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g -DF44_02_CHECK_PATCHED_PWR_H`):**
   - **GCC 11.4.0:** `test_f44_02: PASS=286 FAIL=0` (0 warnings, 0 ASan/UBSan findings).
   - **Clang 14.0.0:** `test_f44_02: PASS=286 FAIL=0` (0 warnings, 0 ASan/UBSan findings).

---

## Integration Usage (Both `iOS 16.5` & `macOS 13.4`)

```bash
# Dry-run check on i16-f12 and mac-f12:
python3 apply_f44_02_venus_xnu8796.py --tree /mnt/rb3/hakios-spill/i16-f12/tree --dry-run
python3 apply_f44_02_venus_xnu8796.py --tree /mnt/rb3/hakios-spill/mac-f12/tree --dry-run

# Apply to both XNU-8796 trees:
python3 apply_f44_02_venus_xnu8796.py --tree /mnt/rb3/hakios-spill/i16-f12/tree --apply
python3 apply_f44_02_venus_xnu8796.py --tree /mnt/rb3/hakios-spill/mac-f12/tree --apply

# Recommended opt-in boot-args for first SM8150 Venus M1 bring-up probe:
# vayu_venus=1 vayu_venus_pwr=4 vayu_venus_gdsc=3 vayu_venus_regs=1
```

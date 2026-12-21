# Track F45-03 — Official Xiaomi POCO X3 Pro (`vayu`, SM8150) VPU5 Venus Backport for XNU-8796 (`iOS 16.5` `i16-f12` & `macOS 13.4` `mac-f12`)

## Summary

Backported all **four** official Xiaomi `vayu-r-oss` (`drivers/media/platform/msm/vidc/{venus_hfi.c,vidc_hfi_io.h}`) SM8150 VPU5 (`WRAPPER_HW_VERSION = 0x5010002f`) fixes, plus `venus_mem_protect()` post-`auth_and_reset()` ordering and `bounds`/`clk_cfg` diagnostics, cleanly on top of the F44-02 XNU-8796 `bsd/dev/vayu_venus.c` shared by both **`iOS 16.5` (`i16-f12`)** and **`macOS 13.4` (`mac-f12`)**.

**Live & local trees verified untouched:**
- `build:/mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_venus.c` (F44-02) — SHA-256 `ead0b8239c7b41cbe3caba3efe05a77a7e924f5d9b76c6bb9f6a7604df111688` (3,610 lines)
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/dev/vayu_venus.c` (F44-02) — SHA-256 `ead0b8239c7b41cbe3caba3efe05a77a7e924f5d9b76c6bb9f6a7604df111688` (byte-identical)
- `build:/mnt/rb3/hakios-spill/{i16-f12,mac-f12}/tree/bsd/sys/vayu_venus_pwr.h` (F44-02) — SHA-256 `d02b7dbad3cd911021af0c0eef6319b99c581c79a1fd80ed6fbd864bad53ad6c` (no F45-03 edits needed)
- `/home/vlad/brawl2/rb-k33/tree/bsd/dev/vayu_venus.c` (pre-F44-02 base, byte-identical to `f38-work/ctx/{i16_k,mac13_k}/vayu_venus.c`) — SHA-256 `f5a2413d7b5df04491ad7f62810ef6fa9c049858333ccb3d93c535835bb6b6d1` (3,178 lines)

**Strictly opt-in:** `vayu_venus=0` (default/absent) returns immediately at the top of `vayu_venus_init()` and leaves all Venus hardware completely untouched.

---

## The Four Official SM8150 VPU5 (`0x5010002f`) Fixes Backported

1. **Fix #1 — `QCOM_SCM_MP_VIDEO_VAR = SCM_CALL(0x0c, 0x08)` + Post-`auth_and_reset()` Ordering:**
   - Replaced broken `SCM_MP_VIDEO_VAR_VENDOR = SCM_CALL(0x0c, 0x02)` (actually `RESTORE_SEC_CFG`, returning `-5`) and `SCM_MP_VIDEO_VAR_LINUX = SCM_CALL(0x04, 0x0d)` (`-1`) with `QCOM_SCM_SVC_MP = 0x0c`, `QCOM_SCM_MP_VIDEO_VAR = 0x08` (`SCM_MP_VIDEO_VAR = SCM_CALL(0x0c, 0x08)`), preserving F43-02's `SCM_FOUR_VALUES = 4ull`.
   - Moved `(void)venus_mem_protect();` inside `firmware_up()` to **AFTER `auth_and_reset()`** (and after `g_firmware_up = true`), passing the exact SM8150 VPU5 range `(0, 0x25800000, 0x01000000, 0x24800000)` by default (`g_memprot = 2u`; `vayu_venus_memprot=0` disables for A/B diagnosis, `=1` retains legacy `0x70800000` with an explicit overlap warning).
2. **Fix #2 — `clock_config_on_enable_vpu5()` + `clk_cfg` Diagnostics:**
   - Added `#define WRAPPER_CPU_CLOCK_CONFIG 0x2000` (`WRAPPER_BASE + 0x2000 = 0x000e2000`) alongside `WRAPPER_CPU_CGC_DIS 0x2010` (`0x000e2010`).
   - Added `clock_config_on_enable_vpu5(const char *when)` which writes `WRAPPER_CPU_CGC_DIS = 0` AND `WRAPPER_CPU_CLOCK_CONFIG = 0`, reads both back, and logs `vpu5 clk_cfg (<when>): cgc_dis <before> -> <after>, clk_cfg <before> -> <after>`.
   - Called BOTH at the end of `venus_resets()` (after clocks/resets are enabled) AND inside `venus_run()` (after `auth_and_reset()`, before `VIDC_CTRL_INIT`), plus dumped in `venus_regs_dump()` and `venus_run()` success logs.
3. **Fix #3 — `setup_dsp_uc_memmap_vpu5()`:**
   - Added `HFI_DSP_QTBL_ADDR` (`CPU_CS_BASE + 0x34 = 0x000d2034`), `HFI_DSP_UC_REGION_ADDR` (`CPU_CS_BASE + 0x38 = 0x000d2038`), and `HFI_DSP_UC_REGION_SIZE` (`CPU_CS_BASE + 0x3c = 0x000d203c`).
   - Inside `venus_run()` before `VIDC_CTRL_INIT`, writes and readback-verifies (`put()`) all three registers to `(g_table_iova = 0x25800000, uc_base = 0x25800000, uc_size = VENUS_SHARED_BYTES = 0x300000)` alongside `UC_REGION_ADDR/SIZE`, `CPU_CS_SCIACMDARG1/2`, and `SFR_ADDR`.
4. **Fix #4 — `interrupt_init_vpu5()` (`WRAPPER_INTR_MASK` `0x1f6 -> 0x1e2`):**
   - Reset value of `WRAPPER_INTR_MASK` is `0x1f6` (all masked; bit=1 masked, bit=0 unmasked).
   - Added `interrupt_init_vpu5()` inside `venus_run()` which reads `WRAPPER_INTR_MASK` (seeding `0x1f6` if `0` or `0xffffffff`) and clears **ONLY** `0x10 | 0x04` (`A2HWD | A2HCPU`) -> `0x1e2`, preserving `A2HVCODEC` bit 3 and upper masked bits (never writing `0x8` directly). Explicit `vayu_venus_imask=...` remains supported as a single-variable diagnostic override (`g_intr_mask_override`).
   - Fixed `venus_resets()`, `venus_down()`, and `vayu_venus_quiesce()` to mask `WRAPPER_INTR_MASK` to `VENUS_VPU5_INTR_MASK_RESET` (`0x1f6u`) instead of `0` (which accidentally unmasked all bits).
5. **Diagnostics (`bounds` & `clk_cfg`):**
   - `venus_mem_protect()` logs CP and non-pixel end bounds vs `VENUS_IOVA` (`0x25800000`) and flags any CP overlap.
   - `venus_run()` logs a structured `vpu5 bounds:` line covering `uc`, `dsp_qtbl`, `dsp_uc`, `sfr`, `pool`, and `memprot` confirmation state before `VIDC_CTRL_INIT`.
   - `venus_regs_dump()` adds `clk_cfg %#x` to the CPU dump line and a `dsp/bounds:` line reading back `HFI_DSP_QTBL_ADDR`, `HFI_DSP_UC_REGION_ADDR`, `HFI_DSP_UC_REGION_SIZE`, shared span, SFR IOVA, and `memprot` state.

---

## Exact Patch Anchors on F44-02 `bsd/dev/vayu_venus.c` (8 Hunks)

| # | Hunk Name | Marker | F44-02 Line Range (`i16-f12` / `mac-f12`) | Purpose |
|---|---|---|---|---|
| 1 | `01_vpu5_regs_and_intr_defs` | `/* F45_03_X8796_VPU5_REGS */` | L215–L240 | Adds `WRAPPER_CPU_CLOCK_CONFIG (0x2000)`, `HFI_DSP_QTBL_ADDR (0x34)`, `HFI_DSP_UC_REGION_ADDR (0x38)`, `HFI_DSP_UC_REGION_SIZE (0x3c)`, `VENUS_VPU5_HW_VERSION (0x5010002f)`, and VPU5 mask defines (`0x1f6`, `0x14`, `0x1e2`). |
| 2 | `02_vpu5_boot_vars` | `/* F45_03_X8796_VPU5_STATE */` | L298–L303 | Defaults `g_memprot = 2u` (SM8150 VPU5 `0x25800000`), updates `g_intr_mask` default to `0x1e2u`, adds `g_intr_mask_override` and `g_memprot_ok`. |
| 3 | `03_vpu5_clk_cfg_intr_dump_resets` | `/* F45_03_X8796_VPU5_CLK_CFG_AND_DUMP */` | L1072–L1114 | Adds `clk_cfg` & `dsp/bounds` to `venus_regs_dump()`, adds `clock_config_on_enable_vpu5()` & `interrupt_init_vpu5()`, calls `clock_config_on_enable_vpu5("after resets")` and masks `WRAPPER_INTR_MASK = 0x1f6u` in `venus_resets()`. |
| 4 | `04_vpu5_venus_run` | `/* F45_03_X8796_VPU5_VENUS_RUN */` | L2989–L3043 | Adds `vpu5 bounds` log, `clock_config_on_enable_vpu5("before VIDC_CTRL_INIT")`, `put()` of all 3 DSP UC memmap registers (`0x34`/`0x38`/`0x3c`), `interrupt_init_vpu5()`, and `clk_cfg`/`intr_mask`/`VPU5` tag in success log. |
| 5 | `05_vpu5_scm_memprot_ordering` | `/* F45_03_X8796_VPU5_MEMPROT */` | L3071–L3210 | Replaces `(0x0c, 0x02)` & `(0x04, 0x0d)` with `SCM_MP_VIDEO_VAR = SCM_CALL(0x0c, 0x08)`, adds bounds check/log in `venus_mem_protect()`, and moves `(void)venus_mem_protect();` to **after** `auth_and_reset()` in `firmware_up()`. |
| 6 | `06_vpu5_down_and_quiesce_mask` | `/* F45_03_X8796_VPU5_MASK_ON_DOWN */` | L3305–L3340 | Masks `WRAPPER_INTR_MASK = VENUS_VPU5_INTR_MASK_RESET` (`0x1f6u`) instead of `0` in `venus_down()` and `vayu_venus_quiesce()`. |
| 7 | `07_vpu5_init_args` | `/* F45_03_X8796_VPU5_INIT_ARGS */` | L3550–L3556 | Captures `g_intr_mask_override = PE_parse_boot_argn("vayu_venus_imask", ...)` and clamps invalid `g_memprot > 2` to `2u` (SM8150 VPU5). |
| 8 | `07b_vpu5_init_log` | `g_intr_mask_override ? "(override)" : "(vpu5)"` | L3596–L3599 | Annotates `imask=%#x(vpu5|override)` in the boot summary log. |

> **Pre-F44-02 compatibility:** When pointed at an unpatched local tree (such as `/home/vlad/brawl2/rb-k33/tree` or `f38-work/ctx/{i16_k,mac13_k}`), the patcher automatically detects the absent `F44_02_X8796_VENUS_RUN` marker, stages the F44-02 prerequisite first (`apply_f44_02_venus_xnu8796.py`), and then applies all 8 F45-03 VPU5 hunks cleanly. Pass `--require-f44-02` to enforce F44-02 already present (standalone mode on `build`).

---

## Deliverables

All files live strictly in `/home/vlad/brawl2/f45-work/f45_03_venus_vpu5_8796/`:
- [vayu_venus_vpu5_f45_logic.h](file:///home/vlad/brawl2/f45-work/f45_03_venus_vpu5_8796/vayu_venus_vpu5_f45_logic.h) — Pure C11 zero-float freestanding logic header modeling all 4 VPU5 fixes, post-`auth_and_reset()` ordering, `bounds`/`clk_cfg` diagnostics, and a full SM8150 VPU5 bring-up state-machine simulator with `_Static_assert` checks.
- [apply_f45_03_venus_vpu5_8796.py](file:///home/vlad/brawl2/f45-work/f45_03_venus_vpu5_8796/apply_f45_03_venus_vpu5_8796.py) — Lexer-aware brace-checked, 2-pass idempotent patcher for XNU-8796 (`i16-f12` & `mac-f12`), with standalone `--require-f44-02` mode and automatic F44-02 staging for pre-F44-02 local copies.
- [test_f45_03.c](file:///home/vlad/brawl2/f45-work/f45_03_venus_vpu5_8796/test_f45_03.c) — C11 ASan+UBSan host unit test suite covering nominal VPU5 bring-up, strict ordering verification, and negative fault injection for every single one of the 4 VPU5 bugs.
- [REPORT.md](file:///home/vlad/brawl2/f45-work/f45_03_venus_vpu5_8796/REPORT.md) — This report.

---

## Verification Results

1. **Local Dry-Run & 2-Pass Self-Test (pre-F44-02 local trees, untouched):**
   - `/home/vlad/brawl2/rb-k33/tree` (`--dry-run` & `--self-test`): `DRY_RUN_OK (F44-02:17 + F45-03:8 hunks)` -> `SELF-TEST PASS` (pass 2 `ALREADY_APPLIED`, byte-identical, balanced delimiters, all invariants verified).
   - `/home/vlad/brawl2/f38-work/ctx/i16_k/vayu_venus.c` & `/home/vlad/brawl2/f38-work/ctx/mac13_k/vayu_venus.c` (`--dry-run`): `DRY_RUN_OK (F44-02:17 + F45-03:8 hunks)`.
   - Local SHA-256 verified unchanged (`f5a2413d...` / `56fefeee...`).
2. **Live XNU-8796 Tree Standalone Verification on `build` (read-only `--require-f44-02`):**
   - `build:/mnt/rb3/hakios-spill/i16-f12/tree`: `DRY_RUN_OK (F45-03:8 hunks)` & `SELF-TEST PASS` (8 hunks, balanced delimiters, pass 2 `ALREADY_APPLIED` byte-identical).
   - `build:/mnt/rb3/hakios-spill/mac-f12/tree`: `DRY_RUN_OK (F45-03:8 hunks)` & `SELF-TEST PASS` (identical).
   - Live SHA-256 verified unchanged (`ead0b823...` / `d02b7dba...`).
3. **Host Unit Test Suite (`-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g`):**
   - **GCC 11.4.0 (`build`):** `test_f45_03: PASS=94 FAIL=0` (0 warnings, 0 ASan/UBSan findings).
   - **Clang 14.0.0 (`build`):** `test_f45_03: PASS=94 FAIL=0` (0 warnings, 0 ASan/UBSan findings).

---

## Integration Usage (`iOS 16.5` `i16-f12` & `macOS 13.4` `mac-f12`)

```bash
# Dry-run on both live XNU-8796 trees:
python3 apply_f45_03_venus_vpu5_8796.py --tree /mnt/rb3/hakios-spill/i16-f12/tree --require-f44-02 --dry-run
python3 apply_f45_03_venus_vpu5_8796.py --tree /mnt/rb3/hakios-spill/mac-f12/tree --require-f44-02 --dry-run

# Apply to both XNU-8796 trees:
python3 apply_f45_03_venus_vpu5_8796.py --tree /mnt/rb3/hakios-spill/i16-f12/tree --require-f44-02 --apply
python3 apply_f45_03_venus_vpu5_8796.py --tree /mnt/rb3/hakios-spill/mac-f12/tree --require-f44-02 --apply

# Recommended opt-in boot-args for SM8150 VPU5 Venus M1 probe (memprot=2 & VPU5 imask=0x1e2 active by default):
# vayu_venus=1 vayu_venus_pwr=4 vayu_venus_gdsc=3 vayu_venus_regs=1
```

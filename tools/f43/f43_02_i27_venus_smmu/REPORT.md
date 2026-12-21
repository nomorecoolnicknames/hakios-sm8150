# F43-02 Report — SM8150 Venus Apps-SMMU Fix (`vayu_venus.c`)

## Summary

Fixed the SM8150 Venus Apps-SMMU (`qcom,qsmmu-v500`) bug identified by R43-06 in `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_venus.c` (verified against live SHA-256 `51a89227e47b521123279629d53cc84e7bf2a2dfe0d2ae72ff2381d4f6c80d03`, untouched on `macbuild`), plus concrete secondary bugs discovered in the post-`smmu_up()` bring-up path (`smmu_up()`, `show_sfr()`, `venus_run()`, `venus_mem_protect()`).

All deliverables live exclusively in `/home/vlad/brawl2/f43-work/f43_02_i27_venus_smmu/`:
- [`vayu_venus_smmu_f43_logic.h`](file:///home/vlad/brawl2/f43-work/f43_02_i27_venus_smmu/vayu_venus_smmu_f43_logic.h) — Pure C11 logic header (SMR construction, HYP denylist guard, bidirectional 15-bit overlap check, active-CB-skipping scan, table-PA / `VIDC_CTRL_INIT` / SCM arginfo validators).
- [`apply_f43_02_venus_smmu.py`](file:///home/vlad/brawl2/f43-work/f43_02_i27_venus_smmu/apply_f43_02_venus_smmu.py) — Brace-checked, 2-pass idempotent Python patcher with `--dry-run`, `--check`, `--apply`, and `--self-test`.
- [`test_f43_02.c`](file:///home/vlad/brawl2/f43-work/f43_02_i27_venus_smmu/test_f43_02.c) — C11 ASan+UBSan host test suite simulating SM8150 `qcom,qsmmu-v500` SMR/S2CR/CB registers and hypervisor write emulation (`PASS=349 FAIL=0`).
- [`REPORT.md`](file:///home/vlad/brawl2/f43-work/f43_02_i27_venus_smmu/REPORT.md) — This report.

---

## Root Causes & Fixes (7 Hunks in `bsd/dev/vayu_venus.c`)

### Primary SMMU Fixes (R43-06)

1. **`smmu_up()` premature `sees` computation & HYP denylist guard (`vayu_venus.c:1566` → after `:1577`, marker `F43_02_VENUS_SMMU_SEES_AFTER_FIND`)**
   - **Bug:** `sees = 1u << 31 | g_smmu_sid_mask << 16 | g_smmu_sid;` ran BEFORE `smmu_find()` initialized `g_smmu_sid = VENUS_SID (0x2300)` and `g_smmu_sid_mask = VENUS_SID_MASK (0x60)` on default runs (`vayu_venus_real < 2`, including `vayu_venus_vt=1` and `vayu_venus27=1`). This computed `sees = 0x80000000` (HYP-denylisted invalid SID 0), causing `SMMU_SMR(8) <- 0x80000000` to silently drop and read back `0`.
   - **Fix:**
     - Compute `sees = (1u << 31) | ((g_smmu_sid_mask & 0x7fffu) << 16) | (g_smmu_sid & 0x7fffu);` **after** `if (!smmu_find())` succeeds (`0x80602300` for live DT, `0x80601300` for `vayu_venus_real=2`).
     - Validate `g_smmu_sid != 0`, 15-bit SID/mask bounds, and `(sees & 0x80007fffu) != 0x80000000u && (sees & 0x80007fffu) != 0x800002e0u` **before** allocating page tables or writing any SMMU register.
     - Also validates `table_pa = kvtophys(g_smmu_tables)` is non-zero and 4 KiB-aligned (`(table_pa & 0x0000fffffffff000ULL) == table_pa`), resets `g_smmu_match = ~0u; g_smmu_context = 0;` on all pre-programming failures (preventing `smmu_down()` from clobbering an untouched/unowned CB), and adds `: : : "memory"` clobber to the page-table `dsb sy`.

2. **Bidirectional 15-bit SMR overlap check (`smmu_find():1515` & `smmu_families():1423`, markers `F43_02_VENUS_SMMU_FIND_SCAN`, `F43_02_VENUS_SMMU_OVERLAP_FAMILIES`)**
   - **Bug:** `((stream ^ g_smmu_sid) & ~mask) == 0` ignored `g_smmu_sid_mask` (and `VENUS_SID_MASK` in `smmu_families()`), missing subset/partial overlaps such as an existing SMR for `0x2320/0x0` inside Venus's `0x2300/0x60` (`{0x2300, 0x2320, 0x2340, 0x2360}`).
   - **Fix:** Generalized bidirectional check matching `vayu_ipa_smmu.c:168` / `vayu_wifi_smmu.c:174`:
     `((stream ^ g_smmu_sid) & ~(mask | g_smmu_sid_mask) & 0x7fffu) == 0`
     (and equivalent in `smmu_families()`), resetting `g_smmu_match = ~0u` on conflict abort.

3. **Active-CB-skipping context bank scan (`smmu_find():1529-1550`, marker `F43_02_VENUS_SMMU_FIND_SCAN`)**
   - **Bug:** `smmu_find()` picked only the first unreferenced CB and aborted if `(sctlr & 1) != 0` — and left `g_smmu_match` and `g_smmu_context` populated on failure, so `smmu_down()` subsequently wrote `TTBR0 = 0` to that unowned active CB!
   - **Fix:** Match `vayu_wifi_smmu.c:204-212`: check `g_smmu_match != ~0u` first, map `g_smmu_second` only once if `0`, iterate all `contexts` skipping `used[cb]` and skipping any unreferenced CB with `(cb_sctlr & 1u) != 0` (logging `"unreferenced context %u is already on (sctlr %#x); trying the next"`), and commit `g_smmu_context` only once a free disabled CB is found. Clear `g_smmu_match = ~0u` on every failure path.

---

### Secondary Audit (`smmu_up()` → `firmware_up()` → `venus_run()` → `hfi_exchange()`)

Checked `firmware_up()`, `struct vayu_rproc venus` (`pas_id = 9`, `pil_video_region = 0x97600000` / `0x500000`, `AUTH_AND_RESET`, `SET_REMOTE_STATE`), `venus_run()`, `show_sfr()`, and `hfi_exchange()` / `hfi_write()` / `hfi_read()`. Found and fixed **4 concrete secondary bugs**:

4. **`smmu_up()` post-SMR barrier & rejection diagnostics (`vayu_venus.c:1637-1655`, marker `F43_02_VENUS_SMMU_POST_SMR_DSB`)**
   - Calls `smmu_rejected(...)` if `put(SMMU_S2CR/SMMU_SMR)` itself fails (previously skipped on `put()` early return), and issues `__asm__ volatile ("dsb sy" : : : "memory");` after SMR readback before unlocking and entering `firmware_up()` SMC.

5. **`show_sfr()` reads `sfr[0]` before cache invalidation (`vayu_venus.c:2282-2297`, marker `F43_02_VENUS_SFR_CACHE_ORDER`)**
   - Previously read `uint32_t size = sfr[0]` from potentially stale D-cache (and before null-checking `g_shared_kva`) prior to calling `shared_for_cpu(VENUS_SFR_OFF, VENUS_SFR_BYTES)`. Fixed to call `shared_for_cpu()` + `dmb sy` first, then read and bounds-check `sfr[0]`.

6. **`venus_run()` `VIDC_CTRL_INIT` barrier, cold-boot timeout & full error mask (`vayu_venus.c:3118-3137`, marker `F43_02_VENUS_RUN_POLL_AND_ERR`)**
   - Adds `dsb sy` after `VIDC_CTRL_INIT <- 1`, increases poll budget from 100 ms to 500 ms (still exits immediately on first non-zero `arg0`), and rejects any non-zero `(arg0 & 0xfe)` firmware init error (previously only checked `== 4`).

7. **`SCM_FOUR_VALUES` wrong Qualcomm SCM arginfo encoding (`vayu_venus.c:3187`, marker `F43_02_VENUS_SCM_FOUR_VALUES`)**
   - Previously `#define SCM_FOUR_VALUES 0x11114ull`, which mis-encoded 4 plain `VAL` args with 4-bit-spaced `1`s (`RO` on args 0/2/4/6). Cross-checked against `vayu_pas.c:1937-1939, 1979` (`SCM_ONE_VALUE = 1`, `SCM_THREE_VALUES = 3`, `SCM_SEVEN_ARGS = 0x1117ull`: 2 bits per arg, `VAL = 0`). Fixed to `#define SCM_FOUR_VALUES 4ull` (already gated behind opt-in `vayu_venus_memprot=1/2`, default `0`).

**Verified clean (no changes needed):**
- `struct vayu_rproc venus`: `pas_id = 9`, `memory = 0x97600000`, `memory_size = 0x500000`, `firmware = "venus"`.
- `auth_and_reset()` & `SET_REMOTE_STATE`: `arguments = 1` (1 VAL) and `arguments = 2` (2 VALs), matching `vayu_scm.c` / `vayu_pas.c`.
- `queues_alloc()` / `hfi_exchange()` / `hfi_write()` / `hfi_read()`: proper 64-byte cache-line alignment, `dmb sy`, ring bounds checks, and `table_for_cpu()`/`table_for_device()` ordering.
- Zero behavioral change when `vayu_venus27=0` and `vayu_venus_vt=0`.

---

## Verification

1. **C11 ASan + UBSan Host Test Suite** (`Apple clang 21.0.0`, `-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g`):
   - Result: `test_f43_02: PASS=349 FAIL=0` (0 warnings, 0 ASan/UBSan findings).
   - Coverage:
     - Reproduces exact pre-fix R43-06 failure (`0x80000000` dropped by simulated `qsmmu-v500` HYP → reads back `0`).
     - Verifies fixed `smmu_up()` writes `0x80602300` (live DT default) and `0x80601300` (`vayu_venus_real=2`), with all 4 masked streams routing to our CB and outside streams excluded.
     - Verifies HYP denylist (`0x80000000`, `0x80600000`, `0x800002e0`, `0x806002e0`) and invalid PA rejected with zero hardware register writes.
     - Brute-force 15-bit proof of bidirectional overlap across 256 `(sid, mask)` pairs + subset overlap (`0x2320/0` vs `0x2300/0x60`).
     - Active-CB skipping (skips unreferenced enabled CBs `8..10` and picks `11`; clean `~0u` failure state when all CBs active, all SMRs full, or `EXIDS=1`; 256×256 boundary).
     - Secondary validators (`table_pa`, `CPU_CS_SCIACMDARG0`, Qualcomm SCM 2-bit arginfo).

2. **Patcher Verification**:
   - `--self-test` on exact live `macbuild` snapshot (`sha256 51a89227...`): `PASS: 7 hunks applied cleanly, C delimiters balanced, all invariants verified, 2nd pass byte-identical.`
   - `--dry-run` streamed directly against live `macbuild:~/hakios-build/vayu-shared`: `OK: would apply 7 hunks ... C balance & invariants PASS`.
   - `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_venus.c` confirmed unmodified (`sha256 51a89227e47b521123279629d53cc84e7bf2a2dfe0d2ae72ff2381d4f6c80d03`).

---

## Integration Usage

```bash
python3 apply_f43_02_venus_smmu.py --tree ~/hakios-build/vayu-shared --dry-run
python3 apply_f43_02_venus_smmu.py --tree ~/hakios-build/vayu-shared --apply
python3 apply_f43_02_venus_smmu.py --tree ~/hakios-build/vayu-shared --check
```

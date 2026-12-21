# Track F43-11 Report — Permanent Eradication of i16-f42 Touch ID Phantom Wrong-Finger Bug

- **Target:** POCO X3 Pro (`vayu`, Qualcomm SM8150, Goodix GF3626 / `gfvayu` TA), iOS 16.5 (`20F66`, `i16-f43`) + iOS 27 userland compatibility (`f43_07`)
- **Deliverables directory:** `/home/vlad/brawl2/f43-work/f43_11_touchid_phantom_fix/`
- **Constraints honored:** Zero live tree edits (`build` read-only via SSH), zero Codex calls, zero DualSense/gamepad code, zero secrets, explicit `=0` override precedence preserved on every single boot-arg.

---

## 1. Root Cause Chain (Verified on Live `i16-f42`)

On `triboot-f42-i16-daily-flash.img`, empty air triggered `"Повторите ввод"` (wrong finger) on every lock while a real finger got zero reaction because four failures chained together:

1. **Cmdline regression (`f40 -> f41 -> f42`):** `vayu_f20=1` was dropped in `f41` and `vayu_fp_ta_no_assign=1` in `f42`.
2. **Kernel TA loader (`bsd/dev/vayu_fp_ta.c:351,3271` + `bsd/dev/vayu_fp.c:1330`):** `vayu_fp_ta_init()` and `ta_no_assign_allowed()` only armed TA defaults under `vayu_f20=1` (and `vayu_fp.c:fp_ta_start()` only checked `vayu_fp_ta_no_assign` directly!), leaving `ta_scm=false`, `ta_region=false`, `ta_start_enabled=false`, `ta_start_cmnlib=false`, `ta_gpfile_mode=0`, `ta_gf_raw_errno=false`, and `no_assign=false`, so `gfvayu` TA never started (`fp.ta_ready=false`).
3. **Kernel driver (`bsd/dev/vayu_fp.c:1395,2166,2461`):**
   - `fp_bio_auth()` and `fp_bio_ids()` gated on `vayu_fp_ta_gf_real_enabled() && fp.ta_ready`; when `!fp.ta_ready`, both fell through to legacy `fp_op_auth()` / `fp_op_id_list()`, which returned `EINVAL` (unarmed `fp_ta_rows[...].code == 0`) instead of `ENOTCONN`.
   - Even when `APP_LOOKUP` succeeded directly (`FP_QSEE_RESULT_SUCCESS`) in `fp_ta_start()` (`:1395`), the `GF_CMD_*` dispatch table (`1006..1015`) was only populated inside `fp_ta_from_loader()` (`:1270`), leaving `fp_ta_rows[...].code == 0`.
4. **Userland daemon (`ul/userland/src/vayu_biod.c:2304-2386`):** `-EINVAL` was NOT excluded from the "transient wake/quality err -> `-ENOENT`" rewrite. After 4 retries (240 ms), `vayu_biod` overwrote `answer.result = -ENOENT` and emitted `BK_STATUS_FINGER_ON` + `matchResult:nil` (NO_MATCH) + `BK_STATUS_FINGER_OFF` on empty air in an infinite 450 ms loop.

---

## 2. Deliverables Summary

| File | Purpose | Verification |
|---|---|---|
| [`vayu_fp_f43_logic.h`](file:///home/vlad/brawl2/f43-work/f43_11_touchid_phantom_fix/vayu_fp_f43_logic.h) | Pure freestanding C11 header (zero OS/libc-only dependencies): umbrella TA default + `no_assign` resolver with explicit `=0` override precedence, override-preserving `GF_CMD_*` table armer (`1006..1015` vs `1007..1016`), `fp_bio_auth`/`fp_bio_ids` `ENOTCONN` router, and `vayu_biod` fatal-vs-transient auth error classifier (with portable Darwin/XNU + host errno map). | GCC 11.4 `-ffreestanding -std=c11 -Wall -Wextra -Werror` **PASS**; G++ 11.4 `-std=c++17` **PASS**; Clang 14 `-ffreestanding -std=c11` **PASS**; Clang++ 14 `-std=c++17` **PASS**. |
| [`apply_f43_11_touchid_fix.py`](file:///home/vlad/brawl2/f43-work/f43_11_touchid_phantom_fix/apply_f43_11_touchid_fix.py) | 2-pass idempotent, lexical brace-checked patcher (`--dry-run` / `--check` / `--apply`) for `vayu_fp_ta.c`, `vayu_fp.c`, and `vayu_biod.c` (automatically syncs `vayu_fp_f43_logic.h`). | Verified against live `build:/mnt/rb3/hakios-spill/i16-f12/` copies: `--dry-run` PASS, Pass 1 = `3/8/2` edits, `--check` PASS (`ALL APPLIED`), Pass 2 = `0/0/0` edits (`SHA256` 5/5 byte-identical), and commutative byte-identical compatibility with `f43_07` on `vayu_biod.c`. |
| [`test_f43_11.c`](file:///home/vlad/brawl2/f43-work/f43_11_touchid_phantom_fix/test_f43_11.c) | Host C11 ASan+UBSan test suite covering default-OFF invariance, all 4 umbrella triggers (`vayu_f20`, `vayu_bio_unlock_f41`, `vayu_f43`, `vayu_fp_gf_real && vayu_bio`), explicit `=0` overrides, `GF_CMD` arming + override preservation, `ENOTCONN` routing, and `vayu_biod` fatal abort vs 4x transient retry (both host and exact Darwin/XNU errno numbers). | GCC 11.4 ASan+UBSan: **`232 PASS, 0 FAIL`**; Clang 14 ASan+UBSan: **`232 PASS, 0 FAIL`**. |
| [`i16_f43_cmdline_delta.txt`](file:///home/vlad/brawl2/f43-work/f43_11_touchid_phantom_fix/i16_f43_cmdline_delta.txt) | Audited `f40` vs `f41` vs `f42` cmdline restoration & compaction delta for `i16-f43`, restoring Touch ID (`vayu_f20=1`, `vayu_f43=1`), LTE/IPA (`vayu_cell_lte=1`, `vayu_ipa_dl_rules=1`, `vayu_ipa_dl_rules_relbase=1`), BlastDoor, AirDrop, and F43-01 camera flash/torch (`vayu_cam_flash=1`, `vayu_torch_fix=2`, `vayu_cam_torch_sync=1`). | **222 tokens**, `3589 B` raw / **`3944 B`** with `+355 B` loader suffix (`<= 3950 B` strict cap, `151 B` under `4095 B` XNU `BOOT_ARGS`, `0` duplicates). |

---

## 3. Exact Fixes Applied by `apply_f43_11_touchid_fix.py`

### 3.1 `bsd/dev/vayu_fp_ta.c` (`3` anchors)
- Includes `<sys/vayu_fp_f43_logic.h>`.
- **`ta_no_assign_allowed()` (`:347-356`):** Uses `vayu_fp_f43_resolve_no_assign()` — arms `true` when `vayu_f20=1 || vayu_bio_unlock_f41=1 || vayu_f43=1 || (vayu_fp_gf_real=1 && vayu_bio=1)`, while explicit `vayu_fp_ta_no_assign=0` ALWAYS overrides back to `false`.
- **`vayu_fp_ta_init()` (`:3266-3315`):** Uses `vayu_fp_f43_resolve_ta_cfg()` — arms `ta_scm=true`, `ta_region=true`, `ta_start_enabled=true`, `ta_start_cmnlib=true`, `ta_gf_real_enabled=true`, `ta_gpfile_mode=2`, `ta_gf_min_tpl=12` (`18` with `vayu_f37=1`), `ta_gf_raw_errno=true` under any of the 4 umbrella triggers, while every explicit `=0`/`=N` boot-arg (`vayu_fp_ta_scm=0`, `vayu_fp_ta_region=0`, `vayu_fp_ta_start=0`, `vayu_fp_ta_cmnlib=0`, `vayu_fp_gf_real=0`, `vayu_fp_gpfile=0`, `vayu_fp_gf_raw_errno=0`, `vayu_fp_min_tpl=N`) unconditionally overrides back.

### 3.2 `bsd/dev/vayu_fp.c` (`8` anchors)
- Includes `<sys/vayu_fp_f43_logic.h>`.
- **Extracted `fp_ta_arm_gf_codes(void)`** from `fp_ta_from_loader()` (`:1270-1301`): arms `1006..1015` when `vayu_fp_ta_gf_real_enabled()` else `1007..1016`, preserving any non-zero `vayu_fp_ta_codes` / `VAYU_FP_IOC_TA_MAP` overrides in BOTH modes, and stamps `GF_CHIP_3626ZS1` (`0x36260001`) when `vayu_fp_ta_gf_sensor_ready()`.
- **Bonus bug caught & fixed in `fp_ta_start()` (`:1328-1331`):** `fp_ta_start()` previously checked ONLY `PE_parse_boot_argn("vayu_fp_ta_no_assign", ...)`, which would have failed `vayu_scm_assign_shared()` BEFORE reaching `fp_ta_from_loader()` on boots without explicit `vayu_fp_ta_no_assign=1`. Now uses `vayu_fp_f43_resolve_no_assign()` identically to `ta_no_assign_allowed()`.
- **Armed `fp_ta_arm_gf_codes()` across ALL ready paths:** `fp_ta_from_loader()` (`:1270`), `fp_ta_start()` explicit `vayu_fp_ta_app_id` (`:1361`) and direct `APP_LOOKUP` `FP_QSEE_RESULT_SUCCESS` (`:1395`), AND every `fp.ta_ready == true` path inside `fp_bio_ta_ready()` (`:1417,1433,1441`).
- **`fp_bio_ids()` (`:2166`) & `fp_bio_auth()` (`:2461`):** When `vayu_fp_ta_gf_real_enabled() && !fp.ta_ready` (`VAYU_FP_F43_ROUTE_ENOTCONN`), immediately return `ENOTCONN` (setting `auth->finger_id = 0; auth->result = -ENOTCONN;` in `fp_bio_auth`) instead of falling through to legacy `fp_op_id_list()` / `fp_op_auth()` -> `EINVAL`.

### 3.3 `ul/userland/src/vayu_biod.c` (`2` anchors, F43-07 compatible)
- Includes `"vayu_fp_f43_logic.h"` after `"vayu_fp.h"` (completely disjoint from `f43_07`'s `<IOKit/IOKitLib.h>` and `main()` edits).
- **Match loop (`:2304-2332`):** Classifies `answer.result` via `vayu_fp_f43_classify_auth_rc(answer.result)`:
  - `VAYU_FP_F43_AUTH_FATAL` (`-EINVAL`, `-ENOTCONN`, `-EACCES`, `-ENOTTY`, `-EPERM`, `-ENOSYS`, `-ENODEV`, `-EBADF`, `-ENXIO`, or any unknown negative errno): logs `match: fatal sensor/TA err rc=%d (NOT a finger mismatch); aborting match` and `break;` immediately — **NEVER** overwrites `answer.result = -ENOENT`, **NEVER** emits `BK_STATUS_FINGER_ON` or `matchResult:nil` (NO_MATCH) to SpringBoard (both normal match and `extendEnroll`).
  - `VAYU_FP_F43_AUTH_TRANSIENT` (`-EIO`, `-ETIMEDOUT`, `-EBUSY`, or positive Goodix quality codes `> 0`): retains `faults < 4` silent retry when `gBioSleepFix` is enabled.

---

## 4. Integration Command (on `build`)

```bash
# Dry-run first:
python3 apply_f43_11_touchid_fix.py --dry-run \
  --vayu-fp-ta /mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp_ta.c \
  --vayu-fp    /mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp.c \
  --vayu-biod  /mnt/rb3/hakios-spill/i16-f12/ul/userland/src/vayu_biod.c

# Apply idempotently & verify:
python3 apply_f43_11_touchid_fix.py --apply \
  --vayu-fp-ta /mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp_ta.c \
  --vayu-fp    /mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp.c \
  --vayu-biod  /mnt/rb3/hakios-spill/i16-f12/ul/userland/src/vayu_biod.c

python3 apply_f43_11_touchid_fix.py --check \
  --vayu-fp-ta /mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp_ta.c \
  --vayu-fp    /mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp.c \
  --vayu-biod  /mnt/rb3/hakios-spill/i16-f12/ul/userland/src/vayu_biod.c
```

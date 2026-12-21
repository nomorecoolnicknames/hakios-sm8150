# Track F46-03 Report — Full Goodix GF3626 Touch ID (`'P'`-Group `vayu_fp_ta` + `F45-01` Safety + `arm64e vayu_biod`) for iOS 27 (`vayu-shared` XNU-12377)

- **Target:** POCO X3 Pro (`vayu`, Qualcomm SM8150, Goodix GF3626 side-mounted power-button sensor / `gfvayu app 0x3` on TZ-owned QUPv3 wrap0 SE3 `0x88c000`, Reset GPIO 37 TLMM NORTH, IRQ GPIO 120 TLMM SOUTH active-HIGH rising-edge)
- **OS / Kernel:** iOS 27 (`24A446`, XNU-12377 `vayu-shared`, `arm64e -fno-ptrauth-returns` `pac_ret=0`)
- **Deliverables directory:** `/home/vlad/brawl2/f46-work/f46_03_i27_touchid_full/`
- **Opt-in boot-args:** `vayu_fp_bio_ta=1 vayu_fp_f45=1` (default `0` -> 100% legacy `'F'`/`'T'` behavior preserved; explicit `<flag>=0` ALWAYS overrides umbrellas `vayu_f46=1` / `vayu_f45=1` / `vayu_bio27=1`)
- **Live trees untouched:** Verified read-only against live `macbuild:~/hakios-build/vayu-shared/` and `macbuild:~/hakios-build/f43-work/i16-src/` snapshots; zero mutations on `macbuild` or `build`.

---

## 1. Live `vayu-shared` Audit Findings (What Was Present vs Missing)

Inspection of the live read-only `macbuild:~/hakios-build/vayu-shared/` tree revealed:
1. **`bsd/dev/vayu_fp_ta.c` (3,902 lines) & `bsd/sys/vayu_fp_ta.h` (276 lines):** Already carry the QSEECOM `cmnlib`/`gfvayu` loader, GPFILE (`0x7000`) / FILE_SERVICE (`0x0a`) listeners, and `vayu_fp_ta_gf_*` helpers — **but still had 5 open bugs**:
   - `TA_GPFILE_MAX_FILES = 16u` (exhausts with 5 fingers + calibration/OTP/FDT/nav/group SFS files).
   - No all-`0x00`/all-`0xFF` corruption check on SFS blob preload (`gf_fdt_base.so` etc.).
   - No late-mount `GF_CMD_SET_ACTIVE_GROUP(0)` template reload when `/private/var/db/vayu-fp-sfs/manifest.txt` mounts after `ta_gf_bringup_real()`.
   - `vayu_fp_ta_gf_irq()` froze `best_fid = 0` on pass 0 (`GET_IRQ`) and overwrote matched `fid != 0` back to `0` after `CLEAR_IRQ`, while `ta_rc_err` poisoned a successful final match and `0xffffffff` DMA garbage was not rejected.
   - `vayu_fp_ta_stage()` skipped `ta_gf_bringup_real()` when `ta_ioctl_lookup()` found an already-loaded `gfvayu` (`app 0x3`), leaving GPFILE unregistered and `DETECT_SENSOR`/`INIT`/`INIT_FINISHED` unrun; `ta_gf_auth()` also lacked 2-sample debounce and mandatory lift gating.
2. **`bsd/dev/vayu_fp.c` (2,619 lines) & `bsd/sys/vayu_fp.h` (330 lines):**
   - Only dispatched `'F'`-group diagnostic ioctls and `'T'`-group TA ioctls; **returned `ENOTTY` for every `'P'`-group biometric ioctl** (`VAYU_FP_IOC_BIO_INFO/_IDS/_ENROLL/_AUTH/_CANCEL/_REMOVE/_DETECT/_CAPTURE`) spoken by `vayu_biod` and `libhakios.bio`.
   - Struct-name collision hazard carefully resolved: `vayu-shared/bsd/sys/vayu_fp.h` defines a 40-byte `'F'`-group `struct vayu_fp_capture` and 80-byte `struct vayu_fp_event`, whereas `i16`'s `'P'`-group capture is 4128 bytes. `vayu_fp_f46_logic.h` defines the exact binary-compatible `'P'`-group structs (using `struct vayu_fp_bio_capture` inside the kernel with identical 4128-byte layout -> exact ioctl `0xd0205007u`) with `_Static_assert`s verifying every size and ioctl encoding against `i16` `vayu_biod`.
   - **Critical hardware fix in `fp_probe()`:** `tz_only` skips ONLY the AP MMIO block on TZ-owned QUPv3 wrap0 SE3 (`0x88c000`) via `goto fp_probe_pins;`, so GPIO 37 (reset, NORTH), GPIO 120 (IRQ, SOUTH), and optional `vayu_fp_pwr=1` (`ldoa17` 3.0 V RPMh vote) STILL resolve and map cleanly.
3. **`arm64e` Userland (`vayu_biod.c`, `inject_bio.c`, `passcoded.m`):**
   - `inject_bio.c:bio_driver_usable()` previously only used the real 120-byte `'P'`-group `VAYU_FP_IOC_BIO_INFO` probe under `vayu_bio_unlock_f41=1`; now wired for `vayu_bio27=1`, `vayu_fp_bio_ta=1`, and `vayu_fp_f45=1`.
   - `vayu_biod.c` now enforces strict zero-phantom-`ENOENT` classification via `vayu_fp_f46_biod_classify()` and rejects `0xffffffff` garbage `finger_id`.

---

## 2. Deliverables & Exact Coverage of All 7 `F45-01` Safety Invariants

| Deliverable | Purpose |
|---|---|
| [`vayu_fp_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_03_i27_touchid_full/vayu_fp_f46_logic.h) | Pure freestanding C11/C++17 header carrying: (a) exact `'P'`-group 120-byte `struct vayu_fp_info` + 8 biometric ioctl ABI structs & `_Static_assert` encodings; (b) opt-in boot-arg resolver (`vayu_fp_bio_ta=1 vayu_fp_f45=1`, default `0`, explicit `=0` override precedence); (c) `vayu_fp_f46_bio_info_fill()` truth-table builder; (d) all 7 `F45-01` safety invariants: (1) 2-sample GPIO 120 rising-edge debounce + stuck-HIGH detector, (2) mandatory finger-lift `WAIT_LIFT` gate, (3) all-`0x00`/`0xFF` SPI/DMA/SFS bus-garbage rejection, (4) `GF_CMD_IRQ` `fid`-preserving & anti-poison accumulator, (5) clean-air FDT drift storm detector & `gf_fdt_base.so` recalibration trigger, (6) late-mount GPFILE `SET_ACTIVE_GROUP(0)` reload decision, (7) strict zero-phantom-`ENOENT` `vayu_biod` classifier. |
| [`apply_f46_03_i27_touchid.py`](file:///home/vlad/brawl2/f46-work/f46_03_i27_touchid_full/apply_f46_03_i27_touchid.py) | 2-pass idempotent, lexical brace-checked patcher (`--check` / `--dry-run`, `--apply`, `--verify-applied`) patching `vayu-shared/bsd/{sys/vayu_fp_ta.h, dev/vayu_fp_ta.c, dev/vayu_fp.c}` and staged `arm64e` userland `{vayu_biod.c, inject_bio.c, passcoded.m}` while auto-syncing `vayu_fp_f46_logic.h`. Verified compatible with both raw `i16-src` and `f43_07`-patched userland. |
| [`build_f46_03_i27_biod.sh`](file:///home/vlad/brawl2/f46-work/f46_03_i27_touchid_full/build_f46_03_i27_biod.sh) | `macbuild` `iPhoneOS27.2.sdk` build & ad-hoc sign script producing `vayu_biod.f46.i27`, `libhakios.bio.f46.i27.dylib`, `passcoded.f46.i27` (`-arch arm64e -fno-ptrauth-returns`), emitting `/private/bootstrap/` LaunchDaemon plists, and enforcing `lipo -archs` (`arm64e`), `otool -tV` (`pac_ret=0`), and entitlements verification. |
| [`vayu_biod_i27_entitlements.plist`](file:///home/vlad/brawl2/f46-work/f46_03_i27_touchid_full/vayu_biod_i27_entitlements.plist) | Ad-hoc Touch ID entitlements XML (`AppleBiometricServicesUserClient`, `com.apple.keystore.sik.access`, `com.apple.private.applemesa.allow`, `com.apple.private.MobileKeyBag.unlock`). |
| [`test_f46_03.c`](file:///home/vlad/brawl2/f46-work/f46_03_i27_touchid_full/test_f46_03.c) | Comprehensive host C11 test suite verifying `'P'`-group binary ABI sizes/offsets/ioctls, default-OFF & explicit `=0` override precedence, `struct vayu_fp_info` truth table, SPI/DMA/SFS garbage rejection, 10,000 idle-air ticks, 1,000 EMI spikes, power-button lock bounce, 500-tick stuck-HIGH fault & recovery, `GF_CMD_IRQ` `best_fid=0` & `ta_rc_err` regressions, FDT air-drift recalibration, late-mount GPFILE reload, 600-case Darwin+Linux zero-phantom-`ENOENT` sweep, and a 100-cycle E2E iOS 27 Lock Screen simulation. |
| [`REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_03_i27_touchid_full/REPORT.md) | This report. |

---

## 3. Verification Results

1. **Freestanding C11, C++17 & Dual-World Header Coexistence Checks:**
   - GCC 16.2.0 `-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic`: **PASS (`0` warnings, `0` errors)**
   - Clang 22.1.8 (`python-zig cc`) `-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic`: **PASS (`0` warnings, `0` errors)**
   - Clang++ 22.1.8 (`python-zig c++`) `-std=c++17 -O2 -Wall -Wextra -Werror -Wpedantic`: **PASS (`0` warnings, `0` errors)**
   - Coexistence with live `vayu-shared/bsd/sys/vayu_fp.h` (i27 `'F'`-group 136B status / 40B capture / 80B event + `'P'`-group 120B info / 4128B bio_capture): **GCC + Clang PASS (`0` collisions)**
   - Coexistence with live `i16-src/vayu_fp.h` (userland `'P'`-group): **GCC + Clang PASS (`0` redefinitions)**
2. **Host Unit & E2E Simulation Tests (`test_f46_03.c`):**
   - GCC 16.2.0 `-std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`: **`2237 PASS, 0 FAIL`** (`0` ASan/UBSan findings)
   - Clang 22.1.8 (`python-zig cc`) `-std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`: **`2237 PASS, 0 FAIL`** (`0` ASan/UBSan findings)
   - 100-cycle Lock Screen simulation: **`0` false air/EMI/lock-button triggers**, **`100/100` truthful wrong-finger detections**, **`100/100` real enrolled-finger matches**.
3. **Patcher `--check` Dry-Run, 2-Pass Idempotency & Chaining (`apply_f46_03_i27_touchid.py`):**
   - `--check` against read-only snapshot of live `macbuild:~/hakios-build/vayu-shared/` + `i16-src/`: **6/6 PASS** (`bsd/sys/vayu_fp_ta.h`: 1 edit, `bsd/dev/vayu_fp_ta.c`: 12 edits, `bsd/dev/vayu_fp.c`: 11 edits, `vayu_biod.c`: 7 edits, `inject_bio.c`: 4 edits, `passcoded.m`: 3 edits; Pass 2 = `0` edits on all 6; braces balanced).
   - 2-pass `--apply` on scratch copy: **all 7 files SHA-256 byte-identical on Pass 2**, `--verify-applied` **ALL APPLIED**.
   - Chained `apply_f43_07_i27_sweetkeystore.py -> apply_f46_03_i27_touchid.py` on userland scratch copy: **PASS (`ALL APPLIED`, idempotent, braces balanced)**.
4. **Build Script & Entitlements Verification:**
   - `bash -n build_f46_03_i27_biod.sh` & `./build_f46_03_i27_biod.sh --dry-run`: **PASS**
   - `plistlib` parse of `vayu_biod_i27_entitlements.plist`: **PASS** (all 4 Touch ID entitlement keys verified `True`).

---

## 4. Integration Commands (When Ready to Build on `macbuild`)

```bash
# 1. Verify read-only against live vayu-shared first (zero writes):
python3 apply_f46_03_i27_touchid.py --check \
  --vayu-shared ~/hakios-build/vayu-shared

# 2. Apply to vayu-shared (idempotent, copies bsd/sys/vayu_fp_f46_logic.h automatically):
python3 apply_f46_03_i27_touchid.py --apply \
  --vayu-shared ~/hakios-build/vayu-shared

# 3. Build & ad-hoc sign arm64e pac_ret=0 userland binaries + LaunchDaemon plists:
SRC_DIR=~/hakios-build/f43-work/i16-src \
OUT_DIR=~/hakios-build/f46-work/out_bio \
  ./build_f46_03_i27_biod.sh
```

**Recommended 1-variable opt-in boot-arg progression on iOS 27:**
- Keystore + safe zero-phantom-air check (no QSEE TA yet): `vayu_bio27=1 vayu_fp_f45=1`
- Full Goodix GF3626 Touch ID (`'P'`-group `vayu_fp_ta` `gfvayu app 0x3` + all 7 `F45-01` safety invariants): `vayu_bio27=1 vayu_fp_bio_ta=1 vayu_fp_f45=1`
- Instant rollback: `vayu_fp_bio_ta=0 vayu_fp_f45=0` (returns 100% to legacy `'F'`/`'T'` behavior).

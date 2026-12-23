# F46-15 Report — iOS 16.5 Touch ID `F45-01` Refinements, `nfcd` Crash-Loop Fix, `jbreg` Fix, AirDrop & `vayu_nvt` Idle Backoff

- **Target:** POCO X3 Pro (`vayu`, SM8150, HakiOS iOS 16.5 / `i16-f12`, XNU-8796; plus optional `mac-f12` `vayu_nvt.c` parity)
- **Deliverables Directory:** `/home/vlad/brawl2/f46-work/f46_15_i16_fp_nfcd_power/`
  - [vayu_i16_f46_15_logic.h](file:///home/vlad/brawl2/f46-work/f46_15_i16_fp_nfcd_power/vayu_i16_f46_15_logic.h) — Pure freestanding C11/C++17 logic header (zero libc/XNU deps, all `static inline`).
  - [apply_f46_15_i16_fixes.py](file:///home/vlad/brawl2/f46-work/f46_15_i16_fp_nfcd_power/apply_f46_15_i16_fixes.py) — Brace-checked, 2-pass idempotent patcher (verified read-only via `--check` against live `build:/mnt/rb3/hakios-spill/i16-f12/{tree,ul}` and `mac-f12/tree`).
  - [test_f46_15.c](file:///home/vlad/brawl2/f46-work/f46_15_i16_fp_nfcd_power/test_f46_15.c) — Host C11 ASan+UBSan unit test suite (GCC 11.4 + Clang 14, **606/606 PASS, 0 warnings**).
  - [REPORT.md](file:///home/vlad/brawl2/f46-work/f46_15_i16_fp_nfcd_power/REPORT.md) — This report.

---

## 1. Summary of Fixes & Safety Guarantees

### 1.1 `R46-01 P0-4` — 4 Critical Touch ID `F45-01` Bugs (`bsd/dev/vayu_fp.c` & `bsd/sys/vayu_fp_f45_logic.h`)
1. **Bug A — Power-button hold >100 ms wiped `gf_fdt_base.so` while user's thumb was on sensor:**
   - **Root Cause:** `vayu_fp.c:2551-2581` with `max_pre_drains=2`, `drain_interval_samples=5`, and `10 ms` poll sleep hit `VAYU_FP_F45_ACT_FAULT_BACKOFF` at sample 10 (**100 ms**) and immediately invoked `vayu_fp_ta_gf_recal_fdt()` while GPIO 120 was HIGH, deleting `gf_fdt_base.so` and calibrating FDT against the user's thumb.
   - **Fix:** Replaced with `vayu_f46_15_fp_hold_sm` + hard safety guard `vayu_f46_15_fp_recal_allowed()`:
     - **Hard Invariant:** `vayu_fp_ta_gf_recal_fdt()` is **NEVER** invoked while GPIO 120 is HIGH.
     - Normal power-button presses/holds (`150 ms`, `500 ms`, `< 2000 ms`) drain up to `max_pre_drains=2` times (spaced `150 ms`), stay in `WAIT_LIFT`, and return silent `-EAGAIN` without corrupting `gf_fdt_base.so`.
     - Only sustained continuous HIGH `>= 2000 ms` (`VAYU_F46_15_FP_STUCK_HIGH_MS`) declares `STUCK_HIGH` (`ACT_STUCK_BACKOFF_NO_RECAL`), setting `fp_f46_recal_pending = true` and returning `-EAGAIN`.
     - Deferred FDT recalibration (`ACT_DEFERRED_RECAL_AIR`) executes **only** after GPIO 120 returns LOW and remains continuously LOW for `>= 500 ms` (`VAYU_F46_15_FP_RECAL_MIN_CLEAN_LOW_MS`) on verified clean air.
2. **Bug B — FDT drift-storm detector reset after 20 ms LOW (`vayu_fp_f45_logic.h:599-603`, `vayu_fp.c:2584-2587`):**
   - **Root Cause:** Two `10 ms` LOW samples set `clean_idle_seen = true` and called `vayu_fp_f45_fdt_note_clean_idle()`, resetting `rapid_mismatches = 1` on every auth attempt so drifting `gf_fdt_base.so` could never reach `storm_limit = 3`.
   - **Fix:** Removed premature 20 ms reset; `vayu_f46_15_fp_fdt_guard` now tracks continuous clean LOW duration via `vayu_f46_15_fp_fdt_note_clean_low()` and requires a real sustained clean-idle window `>= 1500 ms` (`VAYU_F46_15_FP_CLEAN_IDLE_RESET_US`) or a real match (`vayu_f46_15_fp_fdt_note_match()`) before decaying `rapid_mismatches`. Also hardened `vayu_fp_f45_logic.h`'s legacy `vayu_fp_f45_fdt_accept_mismatch()` directly. When `storm_limit = 3` triggers, `vayu_fp.c` verifies GPIO 120 is cleanly LOW before calling `vayu_fp_ta_gf_recal_fdt()` (otherwise defers recal cleanly).
3. **Bug C — Swallowed `AUTH_START` failure after quality retry (`vayu_fp.c:2678-2684`):**
   - **Root Cause:** `if (vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc) != 0) break;` exited the loop and returned `0` with stale `auth->result = -EAGAIN`.
   - **Fix:** Uses `vayu_f46_15_fp_quality_retry_ok(rerr, &ioctl_rc, &ares)`, logging the error, setting `auth->finger_id = 0; auth->result = -rerr;`, cancelling cleanly, releasing the auth owner lock, and returning the real non-zero `ioctl_rc`.
4. **Bug D — Premature `end_us` deadline (`vayu_fp.c:2545`) & missing boot banner (`vayu_fp.c:3602`):**
   - **Fix:** Moved `end_us = vayu_f46_15_fp_compute_auth_deadline(fp_now_us(), wait_ms)` strictly **after** the `400 ms` `lift_deadline` wait loop so finger-lift wait never eats into the capture budget, and added a single boot banner immediately after `vayu_fp_f45_resolve_cfg()`:
     `vayu-fp: f45: enabled=... fdt_recal=... bio_sleep_fix=... lift_low=... edge_high=... stuck_high_ms=2000 (f46-15)`.

### 1.2 `R46-01 P0-2` — `com.apple.nfcd` 33x Crash-Loop Fix (`MiniAppleStockholm.cpp` + `inject_nfcrestore.m` + `build.sh`)
- **Opt-In Boot-Arg:** `vayu_nfc_nodl_loop=1` (**default `0`** = exact legacy behavior).
- **PN553 Hardware Safety Invariant:** Download mode is **structurally impossible** — `kStockholmSetDownloadRequest` with non-zero value ALWAYS returns `kIOReturnNotPermitted` and NEVER raises PN553 `DWL_REQ`.
- **Kernel Layer (`iokit/Kernel/MiniAppleStockholm.cpp`):**
  - Parses `vayu_nfc_nodl_loop` (default `0`).
  - Uses `vayu_f46_15_nfcd_on_dl_request()` to rate-limit refusal logs (max 3 lines -> 1 quiesce summary -> silent refusal forever after, eliminating boot-log spam).
  - Uses `vayu_f46_15_nfcd_fwver_payload_len()` so `vayu_nfc_fwver=1` + `vayu_nfc_nodl_loop=1` emits the full `0x0e`-byte `A01A/A01B/A01C` response (fixing `A01C` truncation).
- **Userland Layer (`ul/userland/src/inject_nfcrestore.m` + `ul/userland/build.sh` `-framework IOKit`):**
  - Parses `vayu_nfc_nodl_loop` from `kern.bootargs` via `sysctlbyname` (default `0`).
  - Uses native Darwin `__DATA,__interpose` on `IOConnectCallScalarMethod` (detects `selector == 1` non-zero returning `kIOReturnNotPermitted`) and `exit`: when `nfcd` attempts `exit(1)` within 30 s of a refused `SetDownloadRequest(1)`, `vayu_f46_15_nfcd_should_park_exit()` parks `nfcd` cleanly (with a `SIGTERM`/`SIGINT` handler that exits `0` cleanly on shutdown), eliminating the 10-second `launchd` respawn storm without masking clean `exit(0)` or unrelated crashes.

### 1.3 `R46-01 P1-5` — `com.hakios.jbreg` `exit(78)` Fix (`ul/userland/src/init.c` & `com.hakios.jbreg.plist`)
- **Root Cause:** Stock iOS 16.5 rootfs has no `/bin/sh` (`build.sh:61`: `/bin` contains only `df` and `ps`), and `/var/jb/bin/sh` does not exist when the Procursus prefix is unmounted or `/dev/ufs_var` falls back to RAMFS — causing `xpcproxy` `access(/var/jb/bin/sh, X_OK)` -> `ENOENT` -> `exit(78)` on every boot and preventing `HakiosMetal.clients` + `ls_rebuild` from running.
- **Fix:**
  - Added native `--jbreg` mode to `ul/userland/src/init.c` (`getpid() != 1`), driven by `vayu_f46_15_jbreg_plan_build()`.
  - Updated `com.hakios.jbreg.plist` (`ul/userland/com.hakios.jbreg.plist` and `ul/stage-f17/LaunchDaemons/com.hakios.jbreg.plist`) to run `["/redwood/sbin/init", "--jbreg"]`.
  - `/redwood/sbin/init` is **always** present on every HakiOS boot: writes `/private/var/tmp/HakiosMetal.clients` (`BrawlStars\n`), runs `/var/jb/usr/bin/uicache` only when both `/private/preboot/jb-rw/Applications` and `/var/jb/usr/bin/uicache` exist, runs `/redwood/bin/ls_rebuild` if present, and exits `0` cleanly.

### 1.4 `R46-05 P1-2` — `vayu_nvt.c` Adaptive Idle Backoff & Instant Wake (`bsd/dev/vayu_nvt.c`)
- **Opt-In Boot-Arg:** `vayu_nvt_idle_hz=60` (**default `0`** = exact legacy 240 Hz behavior).
- **Behavior when `vayu_nvt_idle_hz=60`:**
  - With 0 active touch contacts, smoothly steps down `240 Hz -> 120 Hz` at `500 ms` (`VAYU_F46_15_NVT_STEP1_IDLE_MS`) -> `60 Hz` at `1000 ms` (`VAYU_F46_15_NVT_STEP2_IDLE_MS`), cutting idle SPI/QUP CPU burn by **4×** (`~17.1% -> ~4.3%` of 1 core).
  - On the **first** touch contact (`nvt_fingers() > 0`), fresh report (`seen.fresh` incremented), or GPIO `PIN_INT` assertion (when non-QUP GPIO mode is mapped), snaps **INSTANTLY** back to `240 Hz` and resets `next = after` (`snap_wake = true`) so **0 ms** of stale idle period leaks into the next refresh-grid deadline.
  - Screen-off `vayu_display_touch_hz()` (`touch_off_hz=5`) always takes precedence so screen-off polling is never sped up.
  - Also verified against `mac-f12/tree/bsd/dev/vayu_nvt.c` via optional `--mac-kernel-tree`.

### 1.5 `R46-01 P1-4` — AirDrop `f38` Overlay Note
- Included `vayu_f46_15_airdrop_overlay_enabled()` helper in `vayu_i16_f46_15_logic.h` preserving explicit `vayu_sharingd_fix=0` override over `vayu_airdrop_f38=1` and default-OFF discipline. Live `i16-f12` `init.c:3747` already implements `airdrop_daemons_prepare()` behind `vayu_airdrop_f38=1` / `vayu_sharingd_fix=1`; test as a single-variable RAM probe once cmdline budget (`46 B` margin) is consolidated.

---

## 2. Verification Results

All tests ran on `build` (Ubuntu 22.04 `x86_64`) in an ephemeral `/tmp` sandbox; **zero** live trees were modified.

| Verification Check | Command / Target | Result |
|---|---|---|
| **GCC 11.4 C11 ASan+UBSan** | `gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -fsanitize=address,undefined -O2` | **606 passed, 0 failed, 0 warnings** |
| **Clang 14 C11 ASan+UBSan** | `clang -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -fsanitize=address,undefined -O2` (`setarch x86_64 -R`) | **606 passed, 0 failed, 0 warnings** |
| **Clang++ C++17 Header Check** | `clang++ -std=c++17 -x c++ -fsyntax-only -Wall -Wextra -Werror -Wpedantic vayu_i16_f46_15_logic.h` | **0 warnings** |
| **Live Read-Only `--check`** | `apply_f46_15_i16_fixes.py --kernel-tree /mnt/rb3/hakios-spill/i16-f12/tree --userland-dir /mnt/rb3/hakios-spill/i16-f12/ul --mac-kernel-tree /mnt/rb3/hakios-spill/mac-f12/tree --check` | **13/13 OK (`idempotent=YES, balanced=YES, 0 files modified`)** |
| **2-Pass Sandbox Apply** | Pass 1 + Pass 2 on temporary copies of all 10 source files + 3 header installs | **Pass 1: 13/13 APPLIED/INSTALLED; Pass 2: 13/13 ALREADY_APPLIED/UP_TO_DATE** |

---

## 3. Recommended Opt-In RAM-Probe Boot-Args (1 Variable per Run)
- Touch ID `F45-01` refinements: active automatically whenever `vayu_fp_f45=1` is enabled (still `0` by default).
- `nfcd` crash-loop fix: `vayu_nfc_nodl_loop=1` (default `0`).
- `vayu_nvt` idle backoff: `vayu_nvt_idle_hz=60` (default `0`).
- `com.hakios.jbreg` `exit(78)` fix: active cleanly on next userland rebuild (`init` + `com.hakios.jbreg.plist`), zero boot-arg budget consumed.

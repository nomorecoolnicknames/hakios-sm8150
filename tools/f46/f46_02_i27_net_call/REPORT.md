# Track F46-02 Report — iOS 27 `arm64e` (`pac_ret=0, pac_call=0`) `net_test` + `ctshimd` / `apphangd` Native XPC `callstatecontroller` + `launchd` Registration

- **Date:** 2026-12-21
- **Target Device / OS:** POCO X3 Pro (`vayu`, SM8150 / Kryo 485 — no ARMv8.3 PAC hardware), HakiOS iOS 27 (`XNU-12377`, `iPhoneOS27.2.sdk`)
- **Inputs Audited:** [`f45_06_outdoor_audit/REPORT.md`](file:///home/vlad/brawl2/f45-work/f45_06_outdoor_audit/REPORT.md), [`f45_10_i16_outdoor_fixes/REPORT.md`](file:///home/vlad/brawl2/f45-work/f45_10_i16_outdoor_fixes/REPORT.md), [`f45_09_i27_outdoor_fixes/REPORT.md`](file:///home/vlad/brawl2/f45-work/f45_09_i27_outdoor_fixes/REPORT.md), [`f43_06_i27_cell_umbrella/build_f43_06_cell_daemons.sh`](file:///home/vlad/brawl2/f43-work/f43_06_i27_cell_umbrella/build_f43_06_cell_daemons.sh), [`f44_09_i27_vt_and_calm/vayu_launchd_merge_rules.f44.{h,c}`](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/vayu_launchd_merge_rules.f44.c), live read-only inspection of `i27-f44-daily-probe.img` Bootstrap HFSX + `macbuild:~/hakios-build/vayu-shared`.
- **Constraints Respected:** ZERO DualSense/gamepad code, ZERO secrets, ZERO phone/adb/fastboot access, ZERO subagents/Codex, ZERO mutations to live `vayu-shared` or `build` trees, ZERO leftover temp files.

---

## 5 Critical Real-World iOS 27 Blockers Found & Fixed

Inspecting live `i27-f44-daily-probe.img`, `f43-work/out/{ctshimd,apphangd}.f43.i27`, and `vayu-shared` uncovered **5 concrete blockers** that prevented cellular data & voice calls from working on iOS 27 userland:

1. **Missing `-fno-ptrauth-calls` in `f43-06` binaries (SM8150 `SIGILL` risk):**
   - `otool -tV` on existing `macbuild:~/hakios-build/f43-work/out/ctshimd.f43.i27` and `apphangd.f43.i27` found **12** and **6** PAC call/sign instructions (`pacia`, `blraa`) because `f43-06` only passed `-fno-ptrauth-returns`.
   - **Fix:** All binaries (`net_test.f46.i27`, `ctshimd.f46.i27`, `apphangd.f46.i27`, `vayu_launchd_merge.f46.i27`) now enforce compile-time `#if __has_feature(ptrauth_returns)` & `#if __has_feature(ptrauth_calls)` guards, build with `-arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics`, and pass automated `otool -tV` **`pac_ret=0, pac_call=0`** verification.
2. **All 3 daemons unregistered in iOS 27 `launchd.plist` + conflicting stock `callservicesd`:**
   - Inside live `i27-f44-daily-probe.img` Bootstrap HFSX, `/bin/ctshimd` and `/bin/apphangd` existed on disk while `/bin/net_test` was completely absent — and `/xpc/launchd.plist` (`718` LaunchDaemons) registered **none** of the 3 (`only com.hakios.sweetd` and `com.hakios.lockdown.bridge` were present!). Meanwhile, stock `com.apple.telephonyutilities.callservicesd` remained enabled owning all `com.apple.telephonyutilities.callservicesdaemon.*` MachServices!
   - **Fix:** Delivered 3 `plistlib`-validated LaunchDaemon plists (`com.hakios.net_test.plist`, `com.hakios.ctshimd.plist`, `com.hakios.apphangd.plist`), `--launchd-plist` registration in `apply_f46_02_i27_net_call.py`, AND live pre-PID-1 `vayu_launchd_merge` Step 3e registration (`--launchd-merge-dir`) that neutralizes conflicting stock `com.apple.telephonyutilities.callservicesd` / `com.apple.CommCenter`, preserves `com.apple.identityservicesd` untouched (since `apphangd` only claims the 10 `TelephonyUtilities` services in `kNoServiceNames`), protects `"net_test"` in `VLM_PROTECTED_COMMS`, and verifies **0 duplicate MachServices** across all enabled jobs.
3. **`kern.vayu_wifi_sta` sysctl is absent in `vayu-shared` (`bsd/dev/vayu_wifi_sta.c`):**
   - Porting `F45-10`'s fail-closed `sysctlbyname("kern.vayu_wifi_sta")` directly to `i27` would hit `ENOENT` on 100% of ticks and falsely scrub healthy home Wi-Fi `en0`!
   - **Fix (dual-layer):**
     - In `net_test_i27.m` (`vayu_f46_i27_wifi_sta_linked()`): primary check uses `F45-10` fail-closed `kern.vayu_wifi_sta` (`state=4` delimiter-bounded); **ONLY on `ENOENT`**, falls back to kernel-authoritative `SIOCGIFFLAGS("en0")` `(IFF_UP | IFF_RUNNING)` (which `F45-09` W2 syncs directly with `n->up` in `hakios.net.c`). Any non-`ENOENT` error (`EPERM`, etc.) or cleared flag stays strictly **FAIL-CLOSED (`false`)**.
     - Optional `--vayu-shared` patch in `apply_f46_02_i27_net_call.py` exports read-only `kern.vayu_wifi_sta` (`SYSCTL_PROC`, zero secrets) natively in `vayu-shared/bsd/dev/vayu_wifi_sta.c`.
4. **`net_test.m` `vayu_cell_configd=1` / `vayu_cell_failover=1` exited immediately under iOS 27 cmdline umbrellas:**
   - Live `i27` daily cmdline passes `vayu_cell27=1 vayu_i27_f43=1 vayu_cell27_data=1` (and `vayu_cell27_outdoor=1` post-`F45-09`) rather than explicit `vayu_cell_configd=1 vayu_cell_failover=1`.
   - **Fix:** `vayu_f46_resolve_net_test_cfg()`, `vayu_f46_resolve_ctshim_cfg()`, and `vayu_f46_resolve_apphang_cfg()` recognize iOS 27 umbrellas cleanly while keeping default OFF (`=0`) and ensuring explicit `=0` overrides always win.
5. **`apphangd.m` `F45-10` native XPC `callstatecontroller` discovery ported to `i27`:**
   - Staged `apphangd.f46.i27` includes `F45-10`'s expanded `TU_DISCOVERED_MAX=256` 2-pass scanner (`TU*`/`CSD*`/`CX*` + `CallKit`/`CallServices`/`TelephonyUtilities` + `NSXPCInterface`), `"observer"`-before-`"server"` side non-confusion ranking (`vayu_f45_xpc_rank_candidate`), `kCallStateAltSrvSels`/`kCallStateAltCliSels` probing, and `iOS 27` umbrella activation (`vayu_i27_f43=1` / `vayu_cell27=1 vayu_cell27_outdoor=1`).

---

## Deliverables (`/home/vlad/brawl2/f46-work/f46_02_i27_net_call/`)

| File | Purpose |
|---|---|
| [`vayu_i27_net_call_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_02_i27_net_call/vayu_i27_net_call_f46_logic.h) | Pure freestanding C11 logic header: strict token-bounded boot-arg parser, iOS 27 umbrella resolvers (`net_test`, `ctshimd`, `apphangd`, `vayu_launchd_merge`), fail-closed `kern.vayu_wifi_sta` + `ENOENT`-only `SIOCGIFFLAGS(en0)` evaluator, and declarative 12-service MachServices/conflict validator. |
| [`net_test_i27.m`](file:///home/vlad/brawl2/f46-work/f46_02_i27_net_call/net_test_i27.m) | Portable iOS 27 `arm64e` (`-fno-ptrauth-returns -fno-ptrauth-calls`, ARC) `net_test` with full `F45-10` fail-closed Wi-Fi STA check, stale Wi-Fi `configd` scrubbing (0-tick drop edge, `en0`-only UUID guard, `PrimaryRank="Never"` fallback), `pdp_ip0` `SCDynamicStore` `IPv4`/`DNS`/`PrimaryRank="First"` publisher, RFC1918 DNS guard, and iOS 27 umbrella resolution. |
| [`apply_f46_02_i27_net_call.py`](file:///home/vlad/brawl2/f46-work/f46_02_i27_net_call/apply_f46_02_i27_net_call.py) | Brace-checked, 2-pass idempotent patcher supporting `--validate-plists`, `--stage-userland`, `--launchd-plist`, `--launchd-merge-dir`, and optional `--vayu-shared` (`--dry-run` / `--check` supported). |
| [`build_f46_02_i27_net_call.sh`](file:///home/vlad/brawl2/f46-work/f46_02_i27_net_call/build_f46_02_i27_net_call.sh) | End-to-end `macbuild` `arm64e` build script compiling `net_test.f46.i27`, `ctshimd.f46.i27`, `apphangd.f46.i27`, and optional `vayu_launchd_merge.f46.i27` in a temp staging dir against `iPhoneOS27.2.sdk` + `vayu-shared/bsd/sys/{vayu_voice.h,vayu_sms.h}` with automated `pac_ret=0, pac_call=0` enforcement. |
| [`com.hakios.net_test.plist`](file:///home/vlad/brawl2/f46-work/f46_02_i27_net_call/com.hakios.net_test.plist) | Validated iOS 27 LaunchDaemon plist (`/private/bootstrap/bin/net_test cell-net`, `KeepAlive.SuccessfulExit=false`). |
| [`com.hakios.ctshimd.plist`](file:///home/vlad/brawl2/f46-work/f46_02_i27_net_call/com.hakios.ctshimd.plist) | Validated iOS 27 LaunchDaemon plist (`/private/bootstrap/bin/ctshimd`, 2 CoreTelephony `MachServices`). |
| [`com.hakios.apphangd.plist`](file:///home/vlad/brawl2/f46-work/f46_02_i27_net_call/com.hakios.apphangd.plist) | Validated iOS 27 LaunchDaemon plist (`/private/bootstrap/bin/apphangd`, exact 10 `TelephonyUtilities` `MachServices`, 0 `identityservicesd` overlap). |
| [`test_f46_02.c`](file:///home/vlad/brawl2/f46-work/f46_02_i27_net_call/test_f46_02.c) | Host C11 unit test suite (`108/108` assertions PASS under both GCC 11.4 and Clang 14.0 ASan+UBSan). |
| [`REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_02_i27_net_call/REPORT.md) | This report. |

---

## Verification Evidence

### 1. Real `arm64e` iOS 27 Compile & Strict PAC Audit (`macbuild`, `iPhoneOS27.2.sdk`, temp `/tmp` dir, zero live mutations)
Compiled with `-arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics -miphoneos-version-min=16.0 -O2 -Wl,-adhoc_codesign` + `codesign`/`ldid`:

| Built Binary | Arch | `pac_ret` | `pac_call` | Size | Linked Libraries |
|---|---|---|---|---|---|
| **`net_test.f46.i27`** | `arm64e` | **`0`** | **`0`** | `112,800 B` | `Foundation`, `CoreFoundation`, `SystemConfiguration`, `libobjc.A`, `libSystem.B` |
| **`ctshimd.f46.i27`** | `arm64e` | **`0`** | **`0`** | `158,048 B` | `Foundation`, `CoreFoundation`, `libobjc.A`, `libSystem.B` |
| **`apphangd.f46.i27`** | `arm64e` | **`0`** | **`0`** | `135,504 B` | `Foundation`, `CoreFoundation`, `libobjc.A`, `libSystem.B` |
| **`vayu_launchd_merge.f46.i27`** | `arm64e` | **`0`** | **`0`** | `88,880 B` | `CoreFoundation`, `libSystem.B` (`-Wall -Wextra -Werror`, 0 warnings) |

### 2. Host C11 Unit Tests & Freestanding Checks (`test_f46_02.c` on `build`, temp `/tmp` cleaned on exit)
- **GCC 11.4.0** (`-std=c11 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -O1 -g`): **`[test_f46_02] checks=108 fails=0`**
- **Clang 14.0.0** (`-std=c11 -Wall -Wextra -Werror -Wshadow -Wconversion -fsanitize=address,undefined -O1 -g`): **`[test_f46_02] checks=108 fails=0`**
- **Freestanding C11 (`-ffreestanding -Wall -Wextra -Werror`):** **`FREESTANDING_GCC_AND_CLANG_OK`**

### 3. 2-Pass Idempotency & Live `i27-f44` `/xpc/launchd.plist` Integration Verification (shadow copies only)
- **Userland (`ctshimd.m`, `apphangd.m`) + live `i27-f44` `/xpc/launchd.plist` + `vayu_launchd_merge_rules.f44.{h,c}`:**
  - **Pass 1:** `applied=21 skipped=0` (`[AUDIT] launchd.plist: all 12 claimed MachServices have unique owners (0 conflicts)`)
  - **Pass 2:** `applied=0 skipped=21` (100% strict idempotency)
  - Verified live merged `launchd.plist`: `com.hakios.net_test` (`0` MachServices), `com.hakios.ctshimd` (`2` MachServices), `com.hakios.apphangd` (`10` MachServices), stock `com.apple.telephonyutilities.callservicesd` `Disabled=True` (10 conflicting MachServices stripped `35 -> 25`), `com.apple.identityservicesd` untouched (`Disabled=None`, `8` MachServices).
- **Optional `--vayu-shared` (`vayu_wifi_sta.c` `kern.vayu_wifi_sta` sysctl):**
  - Read-only `--dry-run` against live `macbuild:~/hakios-build/vayu-shared`: `applied=2 skipped=0` (live tree untouched).
  - Shadow copy Pass 1: `applied=2 skipped=0`; Pass 2: `applied=0 skipped=2`.
- **Standalone plist validation (`apply_f46_02_i27_net_call.py --validate-plists`):** `3/3` plists valid via `plistlib`, `0` conflicts.

---

## Integration Notes (When Packing Next `i27` Probe)

1. Build binaries on `macbuild`:
   ```bash
   PULL_FROM_BUILD=1 MERGE_DIR=/path/to/f44_09_i27_vt_and_calm \
   VAYU_SHARED=~/hakios-build/vayu-shared OUT_DIR=~/hakios-build/f46-work/out \
   ./build_f46_02_i27_net_call.sh
   ```
2. Stage in `i27` Bootstrap HFSX ramdisk:
   - `/bin/net_test` <- `net_test.f46.i27` (`0755`)
   - `/bin/ctshimd` <- `ctshimd.f46.i27` (`0755`)
   - `/bin/apphangd` <- `apphangd.f46.i27` (`0755`)
   - `/bin/vayu_launchd_merge` <- `vayu_launchd_merge.f46.i27` (`0755`)
   - Optionally patch `/xpc/launchd.plist` with `apply_f46_02_i27_net_call.py --launchd-plist ...` (and `vayu_launchd_merge.f46.i27` also registers all 3 daemons live into `/System/Library/xpc/launchd.plist` + `disabled*.plist` when `nbdroot_launchd_merge=1` + `vayu_cell27=1` + `vayu_cell27_data=1` or `vayu_cell27_outdoor=1`).
3. Optional kernel companion: apply `apply_f46_02_i27_net_call.py --vayu-shared /path/to/vayu-shared` to expose native `kern.vayu_wifi_sta` (not required for first probe thanks to `net_test_i27.m`'s `ENOENT -> SIOCGIFFLAGS(en0)` fallback!).

# Track F46-10 Report — iOS 27 `MiRemote.app` Home Screen LaunchServices Registration & `Settings -> General -> About` Polish

- **Target Device / OS:** POCO X3 Pro (`vayu`, SM8150 / Kryo 485 — no ARMv8.3 PAC hardware), HakiOS iOS 27 (`24A446`, `XNU-12377`, `iPhoneOS27.2.sdk`)
- **Deliverables Directory:** `/home/vlad/brawl2/f46-work/f46_10_i27_miremote_settings/`
- **Constraints Honored:** ZERO Codex calls, ZERO subagents, ZERO phone/adb/fastboot commands, ZERO mutations to live trees, ZERO DualSense/gamepad code, ZERO secrets, ZERO leftover temp files.

---

## 1. Forensic Audit Findings (Read-Only Live Inspection)

Inspected `macbuild:~/hakios-build/{lsreg27,miremote,f42-work/out,f43-work/out}`, `build:/mnt/rb3/hakios-spill/f45-probe/{i27-f45-daily-probe.img,hkboot-ios27-f45-daily.slot}` (Bootstrap HFSX `14,680,064 B`), `build:/mnt/rb3/hakios-spill/{ref-guacamole/userland/flame/lsreg.m,f32-work/stage-i16/LaunchDaemons/com.hakios.jbreg.plist}`, and `gunwest:/home/gun/vayu-claude/part4/f45-probe/i27-f45-run/i27_f45_5140.log` (`1,138,167 B`, `15,707` lines).

### 1.1 Why `MiRemote.app` Icon Did NOT Appear on iOS 27 SpringBoard Home Screen
1. **Unentitled `SpringBoard` fallback failed (`i27_f45_5140.log:2438,9700-9701`):**
   - `vayu-preboot` Action F staged `/Applications/MiRemote.app` (`6 files`) and unlinked `LastBuildInfo.plist` (`unlink LastBuild=0 Migration=-1`), and `lsd[110]` + `installd` launched, **but `installd` did not auto-register the ad-hoc `/Applications/MiRemote.app`**.
   - At `+18s`, `vayu-preboot` running inside `SpringBoard` (uid `501`, lacking `com.apple.lsapplicationworkspace.rebuildappdatabases` and `com.apple.private.mobileinstall.allowedSPI`) logged:
     ```
     vayu-preboot: SB MiRemote: +18s applicationIsInstalled(com.hakios.miremote)=0
     vayu-preboot: SB MiRemote: fallback regApp=0 rebuildSys=0 -> installed=0
     ```
2. **`vayu_lsreg` was completely absent from `i27-f45` Bootstrap HFSX and `launchd.plist`:**
   - `Bootstrap/bin/` contained 17 tools (`sweetd`, `vayu_irsend`, `vayu_launchd_merge`, etc.) — **`vayu_lsreg` was missing**, and `Bootstrap/xpc/launchd.plist` (`718` LaunchDaemons) had **no `com.hakios.lsreg27.plist`** job.
   - By contrast, `i16-f45` registers `MiRemote.f41` reliably on try 1 via `com.hakios.jbreg.plist` running in `user/501` (`mobile`) calling `uicache -p` (which registers via `LSApplicationWorkspace registerApplicationDictionary:` in uid 501's LaunchServices DB).
   - Meanwhile `macbuild:~/hakios-build/lsreg27/vayu_lsreg.i27` lacked `registerApplicationDictionary:`, lacked `InstallCoordination`/`MobileContainerManager`/`LookupForLaunchServices` entitlements, had no bounded retry/settle loop, and had **`pac_ret=4, pac_call=4`**.
3. **Non-zero PAC instructions across staged `i27-f45` binaries (SM8150 has NO PAC hardware):**
   - `macbuild:~/hakios-build/miremote/out/MiRemote.i27.app/MiRemote`: **419 PAC instructions**, unsigned.
   - `f43-work/out/MiRemote.f43.i27` (staged inside `i27-f45` `Bootstrap/share/MiRemote.vmc.gz`, `252,400 B`): **`pac_ret=0, pac_call=103`** (built without `-fno-ptrauth-calls -fno-ptrauth-intrinsics`).
   - `lsreg27/vayu_lsreg.i27`: **`pac_ret=4, pac_call=4`**.
   - `f42-work/out/libhakios-prefs27.f42.dylib` (staged inside `i27-f45` `Bootstrap/lib/libprefs27.dylib`, `131,328 B`): **`pac_ret=0, pac_call=75`**.
4. **`MiRemote.app/Info.plist` metadata gaps for iOS 27 LaunchServices / IconServices:**
   - Staged `Info.plist` (`2,181 B`) was missing `LSApplicationCategoryType` (`public.app-category.utilities`), missing top-level `CFBundleIconFiles` (`["AppIcon60x60@2x.png", "AppIcon60x60@3x.png"]`), and carried stale `DTSDKName=iphoneos16.5` + `2.8.0`/`28`.

### 1.2 `Settings -> General -> About` (`libprefs27.dylib`) Audit Findings
1. **`pac_call=75` in staged `Bootstrap/lib/libprefs27.dylib`** (`f42` build lacked `-fno-ptrauth-calls -fno-ptrauth-intrinsics`).
2. **`vayu_cell27=1` regression disabled SEID / Postponement / empty-SIM crash guards in `vayu_libprefs27.f42.m` + `vayu_f42_05_logic.h`:**
   - Live `i27-f45` cmdline sets `vayu_cell27=1` (`g_cell27=1`).
   - In `vayu_libprefs27.f42.m`, `swizzled_setupSEIDSpecifier`, `swizzled_fetchActivationPolicyState`, `swizzled_subscriptionContexts`, and `swizzled_mobileEquipmentInfoLength` all checked `if (g_about_fix && !g_cell27)` — **bypassing every guard on `i27-f45`!**
   - POCO X3 Pro (`vayu`) has **no Apple Secure Element (`SEID`)** even with `vayu_cell27=1`, and `ctshimd` does not serve CoreTelephony Postponement XPC (`fetchActivationPolicyState`). Likewise `vayu_f42_05_logic.h` gated `SecureElement=false` behind `if (!has_cell)`.
3. **iOS 27 Liquid Glass & overlay visual polish in `VayuAboutViewController` / `vp42_populate_inset_table`:**
   - `vp42_populate_inset_table` overlaid `UITableView` without hiding stale blank/`EXHost` subviews or setting `systemGroupedBackgroundColor`.
   - `VayuAboutViewController` did not set `navigationItem.largeTitleDisplayMode = Never (2)` (preventing Liquid Glass header clipping on Section 0) or explicit `labelColor` / `secondaryLabelColor` / `secondarySystemGroupedBackgroundColor` / `NSLineBreakByTruncatingMiddle` (preventing light/dark contrast glitches and long-string overlap under Adreno 640 Metal).

---

## 2. Deliverables & Architecture

| File | Description |
|---|---|
| [`vayu_i27_miremote_ls_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_10_i27_miremote_settings/vayu_i27_miremote_ls_f46_logic.h) | Pure freestanding C11 header (zero libc/ObjC deps): `MiRemote.app` bundle & `Info.plist` validator (`CFBundleIdentifier`, `CFBundleExecutable`, `CFBundleIconFiles`, `LSApplicationCategoryType`, `/dev/vayu-ir`, `arm64e`, `pac_ret=0`, `pac_call=0`, codesign, `120x120`/`180x180` icons), bounded non-stalling 4-tier `lsd` registration FSM (`VMLS_MAX_ATTEMPTS=6`, `VMLS_TOTAL_BUDGET_SEC=90`, uid `501`), LaunchDaemon config validator, and `Settings -> General -> About` F46 policy resolver. |
| [`vayu_lsreg_f46.m`](file:///home/vlad/brawl2/f46-work/f46_10_i27_miremote_settings/vayu_lsreg_f46.m) | iOS 27 `arm64e` (`pac_ret=0, pac_call=0`, compile-time PAC `#error` guards) LaunchServices helper switching to `uid=501, gid=501` (`mobile`) and driving the 4-tier registration ladder (`registerApplicationDictionary:` → `registerApplication:` → `MobileInstallationUpdateSystemAppState` → `_LSPrivateRebuildApplicationDatabasesForSystemApps` + `_LSPrivateSyncWithMobileInstallation`) with bounded retries and fast-path exit. |
| [`vayu_lsreg_f46_entitlements.plist`](file:///home/vlad/brawl2/f46-work/f46_10_i27_miremote_settings/vayu_lsreg_f46_entitlements.plist) | Minimal, complete LaunchServices + MobileInstallation (`8` SPIs) + InstallCoordination + MobileContainerManager entitlements. |
| [`com.hakios.lsreg27.plist`](file:///home/vlad/brawl2/f46-work/f46_10_i27_miremote_settings/com.hakios.lsreg27.plist) | One-shot background LaunchDaemon (`RunAtLoad=true`, `KeepAlive=false`, `ProcessType=Background`, `AbandonProcessGroup=true`, `ThrottleInterval=30`, `0` MachServices — zero boot stall, zero launchd loop). |
| [`build_f46_10_i27_miremote.sh`](file:///home/vlad/brawl2/f46-work/f46_10_i27_miremote_settings/build_f46_10_i27_miremote.sh) | Self-contained `macbuild` Xcode 27.2 builder compiling `MiRemote.f46.i27` (+ `MiRemote.f46.i27.vmc.gz`), `vayu_lsreg.f46.i27`, and `libprefs27.f46.dylib` in a temp `mktemp` dir with `-arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics`, verifying `otool -tV` `pac_ret=0, pac_call=0`, `codesign --verify --deep --strict`, `plutil -lint`, PNG IHDR dimensions, and VMC1 round-trip. |
| [`apply_f46_10_i27_miremote_settings.py`](file:///home/vlad/brawl2/f46-work/f46_10_i27_miremote_settings/apply_f46_10_i27_miremote_settings.py) | 2-pass idempotent, brace-checked, `plistlib`-validated patcher supporting `--validate-plists`, `--miremote-plist`, `--launchd-plist`, `--launchd-merge-dir`, and `--prefs27-dir` (with `--dry-run` / `--check`). |
| [`test_f46_10.c`](file:///home/vlad/brawl2/f46-work/f46_10_i27_miremote_settings/test_f46_10.c) | Host C11 ASan + UBSan unit + 500-trial deterministic fuzz test suite (`2094/2094` checks PASS under both GCC and Clang). |

---

## 3. Verification Results

### 3.1 Real `macbuild` Xcode 27.2 (`Apple clang 21.0.0`, `iPhoneOS27.2.sdk`) Build & PAC Verification
Executed in isolated `/tmp` directories on `macbuild` (zero mutations to live trees, cleaned on exit):

| Built Artifact | Arch | `pac_ret` | `pac_call` | Codesign | Size | Extra Checks |
|---|---|---:|---:|---|---:|---|
| **`MiRemote.f46.i27`** | `arm64e` | **`0`** | **`0`** | `codesign --verify --deep --strict` OK | `252,400 B` | was `pac_call=103` (`f43`) / `419` (`miremote/out`) |
| **`MiRemote.f46.i27.vmc.gz`** | `VMC1+gz` | — | `_CodeResources` (`2,325 B`) | `plutil -lint OK` | `117,311 B` | 6 entries (`raw=291,448 B`); `120×120` & `180×180` PNGs verified |
| **`vayu_lsreg.f46.i27`** | `arm64e` | **`0`** | **`0`** | `codesign --verify --strict` OK | `72,976 B` | `-Wall -Wextra -Werror` 0 warnings; entitlements embedded; was `4/4` |
| **`libprefs27.f46.dylib`** | `arm64e` | **`0`** | **`0`** | `codesign --verify --strict` OK | `131,408 B` | `-Wall -Wextra -Werror` 0 warnings; was `pac_call=75` (`f42`) |
| **`vayu_launchd_merge.f46`** | `arm64e` | **`0`** | **`0`** | `codesign --verify --strict` OK | `87,456 B` | `-Wall -Wextra -Werror` 0 warnings (`com.hakios.lsreg27` Step 3f) |

### 3.2 Host C11 Freestanding + ASan + UBSan Test Suite (`build`, Ubuntu 22.04)
- **Freestanding C11 (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wshadow -Wconversion`):** GCC 11.4 + Clang 14.0 — **`FREESTANDING_GCC_AND_CLANG_OK`** (`0` warnings).
- **GCC 11.4 ASan + UBSan (`test_f46_10.c`):** **`[test_f46_10] checks=2094 fails=0`** (`0` warnings).
- **Clang 14.0 ASan + UBSan (`setarch $(uname -m) -R`, `test_f46_10.c`):** **`[test_f46_10] checks=2094 fails=0`** (`0` warnings).
- **Patched `vayu_f42_05_logic.h` regression check (`test_f42_05.c`):** **`test_f42_05: 110 passed, 0 failed`**.
- **Patched `vayu_launchd_merge_rules.f44.h` rule validator:** **`vlm_validate_rules=0x0 vayu_lsreg_protected=1`**.

### 3.3 2-Pass Idempotency Verification (Shadow Copies Only)
- `--validate-plists`: `com.hakios.lsreg27.plist` (`KeepAlive=False`, `MachServices=0`) and `vayu_lsreg_f46_entitlements.plist` (`12` keys, `8` SPIs) PASS.
- Live `i27-f45` `/xpc/launchd.plist` shadow copy: Pass 1 `applied=1` (`718 -> 719` LaunchDaemons), Pass 2 `applied=0` (byte-identical SHA-256 `e70936acfc17cd0d...`).
- `vayu_launchd_merge_rules.f44.{h,c}` + `vayu_f42_05_logic.h` + `vayu_libprefs27.f42.m`: Pass 1 `applied=11`, Pass 2 `applied=0` (byte-identical SHA-256 across all files, balanced braces).

---

## 4. Integration Guide for `i27-f46`

1. **Build all 3 `arm64e pac_ret=0 pac_call=0` artifacts on `macbuild`:**
   ```bash
   bash build_f46_10_i27_miremote.sh --out ~/hakios-build/f46-work/out
   ```
2. **Stage into iOS 27 Bootstrap HFSX ramdisk:**
   - `/share/MiRemote.vmc.gz` ← `MiRemote.f46.i27.vmc.gz` (`0644`)
   - `/bin/vayu_lsreg` ← `vayu_lsreg.f46.i27` (`0755`)
   - `/lib/libprefs27.dylib` ← `libprefs27.f46.dylib` (`0755`)
3. **Register `com.hakios.lsreg27` (static + live `vayu_launchd_merge`):**
   - Static Bootstrap `/xpc/launchd.plist`: `python3 apply_f46_10_i27_miremote_settings.py --launchd-plist <hfsx>/xpc/launchd.plist`
   - Live pre-PID-1 `vayu_launchd_merge`: `python3 apply_f46_10_i27_miremote_settings.py --launchd-merge-dir <f44_09_dir>` (protects `vayu_lsreg`/`lsreg27` and registers `com.hakios.lsreg27` automatically when `/private/bootstrap/bin/vayu_lsreg` is present).
4. **Opt-in boot-args (0 extra bytes needed on daily `i27-f45`/`f46`):**
   - `vayu_lsreg` auto-enables when `vayu_preboot=1` + `vayu_ir27=1` (or explicit `vayu_lsreg27=1` / `vayu_i27_f46=1`; explicit `vayu_lsreg27=0` disables).
   - `libprefs27.f46` activates under existing `vayu_prefs27=1` (or `vayu_prefs27_f46=1`; explicit `vayu_prefs27_f46=0` disables; `vayu_about27_mg_patch=0` remains strictly OFF by default).
   - Live verification after boot: check `vayu-lsreg27: REGISTERED com.hakios.miremote` in 5140 log, run `/private/bootstrap/bin/vayu_lsreg --status`, verify MiRemote icon on SpringBoard Home Screen, and open `Settings -> General -> About` (`vayu_prefs27: loaded (f46 ...)`).

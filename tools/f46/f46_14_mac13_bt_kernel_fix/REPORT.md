# F46-14 — macOS 13.4 `bluetoothd` Crash-Loop Fix, `Private.symbolset` Kernel Build Fix, `vayu_en2_isolate`, `vayu_chg_sdp_cap`, `cpufreq` & `desktoppicture.db` Ownership Fix

**Target:** POCO X3 Pro (`vayu`, SM8150, `mac-f12` / macOS 13.4)  
**Deliverables directory:** `/home/vlad/brawl2/f46-work/f46_14_mac13_bt_kernel_fix/`  
**Mode & Safety Compliance:** Zero live-tree mutations on `build`/`macbuild`, zero phone/adb/fastboot commands, zero Codex/subagent calls, zero DualSense/gamepad code, zero secrets, zero blind PMIC writes, all new kernel behaviors strictly opt-in (`default 0`).

---

## 1. Root Causes Diagnosed & Fixed

### 1.1 `R46-03 P0-2`: `bluetoothd` 20x Crash-Loop (`-[NSString initWithBytes:length:encoding:]: unrecognized selector sent to instance`)

Two independent defects caused the `mac13-f45` regression (`20` crash-looping PIDs in `200.4 s`, `0` `bt_kc` / `BlueTool` / `hb armed` log lines):

1. **Primary Crash Cause (reproduced 1:1 on `macbuild`, `exit=134` `SIGABRT`):**
   - `inject_bt_mac_kc_f45.m:557` invoked `hk_disable_kc_ui()` → `SecKeychainSetUserInteractionAllowed(false)` **as the very first line of `__attribute__((constructor))` (`hk_bt_kc_ctor()`)**, before any `hk_log_line()`.
   - Because `libbt_mac_kc.dylib` is injected via `DYLD_INSERT_LIBRARIES` and links only `Security`, `CoreFoundation`, and `libSystem.B.dylib` (NOT `Foundation.framework`), `dyld` runs `hk_bt_kc_ctor()` **before `Foundation.framework`'s static initializer** (`NSPlaceholderString` setup).
   - Inside `Security.framework`, `SecKeychainSetUserInteractionAllowed()` calls `countLegacyAPI` → `__countLegacyAPI_block_invoke` → `Foundation!+[NSString stringWithCString:encoding:]` → `-[NSString initWithBytes:length:encoding:]` on an uninitialized abstract `NSString` instance, throwing `NSInvalidArgumentException` (`SIGABRT`, exit 134) at `+0.1 s` before `bt_kc` logged or `bluetoothd`'s `main()` ran.
2. **Secondary Mach-O / Linker Regression:**
   - `mac13-f45-out/libbt_mac_kc.dylib` (`58,975 B`) was cross-linked on Linux with `xnu-clang` (`ld64.lld`) and `-target arm64-apple-macos13.4` against `MacOSX13.3.sdk`, emitting legacy `LC_DYLD_INFO_ONLY` (`0x80000022`), `__DATA_CONST,__mod_init_func`, `__DATA,__la_symbol_ptr` + `dyld_stub_binder`, `minos 13.4 > sdk 13.3`, and a non-16-byte-aligned file size.
   - Working `f20`/`f24` builds used native Apple `clang`/`ld64` on `macbuild` (`-arch arm64 -mmacosx-version-min=13.0`), emitting `LC_DYLD_CHAINED_FIXUPS`, `LC_DYLD_EXPORTS_TRIE`, `__TEXT,__init_offsets`, 16-byte alignment, and 4 KiB-page adhoc `LC_CODE_SIGNATURE`.

**Fix (`inject_bt_mac_kc_f46.m` + `build_f46_14_bt_kc.sh`):**
- Removed all `Security.framework` / `Foundation.framework` calls from `hk_bt_kc_ctor()`. `hk_bt_kc_ctor()` now logs FIRST (pure POSIX/`os_log`), rewrites `BT_HCI_TRANSPORT` to `H4:POSIX:/dev/cu.bluetooth,115200`, and resolves the fallback plist path.
- Moved `SecKeychainSetUserInteractionAllowed(false)` into lazy `dispatch_once`-guarded `hk_disable_kc_ui_once()`, invoked on the first interposed `hk_SecItem*` call after `bluetoothd` and `Foundation.framework` have finished initialization.
- Retained belt-and-suspenders `kSecUseAuthenticationUI = kSecUseAuthenticationUIFail` cloning, expanded `hk_is_fallback_error()` (`-36, -50, -128, -25291, -25293, -25294, -25295, -25307, -25308, -34018`), in-process `com.apple.BlueTool` XPC responder (`kern.vayu_bt_ready`, `result=0`, `firmware="crbtfw21"`, `manufacturer=29`), and root-only `0600` atomic `/var/db/bluetooth_kc.plist` fallback.
- Built on `macbuild` with native Apple `clang`/`ld64` (`-arch arm64 -mmacosx-version-min=13.0`).

### 1.2 `R46-03 P0-5`: `mac-f12/tree` `config/Private.symbolset` (+ `IOKit`/`Libkern`/`check_all_exports`) Kernel Build Error 1

**Root Causes (two coupled failures during `config_all_bootstrap`):**
1. `mach.development.bcm2837` links cleanly, but `config/Makefile` runs `kextsymboltool` in strict `require_imports = true` mode against generic `arm64` exports (`Private.arm64.exports`, `IOKit.exports`, `Libkern.exports`), which list 131 Apple Silicon DART/SART/UAT/PPL/PMAP_IOMMU (`_pmap_iommu_*`, `_t6000dart_*`, `_t8020dart_*`, `_t8110dart_*`, `_sart_get_desc`, `_uat_get_desc`, `IOUnifiedAddressTranslator::*`) and DriverKit `IORPC` symbols intentionally absent from `BCM2837` (`MASTER.arm64.bcm2837`).
2. Even with `kextsymboltool -sect` (`require_imports = false`), `check_all_exports` writes `-output /dev/null`; on Linux build hosts, `lseek(/dev/null, symsoffset, SEEK_SET)` returns `0 != symsoffset`, causing `kextsymboltool.c:seekFile()` to fail with `couldn't write output: Success`.

**Fix (`mac-f12/tree/config/Makefile`):**
- Scoped strictly to `ifeq ($(CURRENT_MACHINE_CONFIG),BCM2837)` (all other boards retain strict checks unchanged):
  - `KEXT_SYMBOLSET_BOARD_FLAGS := -sect` (emits every symbol present in `allsymbols` while still rejecting duplicate exports across symbolsets).
  - `KEXT_CHECK_EXPORTS_OUT := $(TARGET)/check_all_exports.tmp` (with `rm -f $(TARGET)/check_all_exports.tmp` cleanup after `check_all_exports`).

### 1.3 `R46-05 P0-2`: `vayu_en2_isolate=1` Missing in `mac-f12/tree/bsd/dev/vayu_usbnet_ecm.c`

**Root Cause:** `mac-f12/tree/bsd/dev/vayu_usbnet_ecm.c:1856-1867` unconditionally installed `0.0.0.0/0` via `10.11.0.1`, leaking internet traffic onto USB `en2` instead of `en0`.  
**Fix:** Opt-in `vayu_en2_isolate=1` (`default 0`) parsed via `PE_parse_boot_argn("vayu_en2_isolate", ...)`; when non-zero, skips `rtrequest(RTM_ADD, ...)` and logs `vayu-usbnet: vayu_en2_isolate=1: no default route via en2 (10.11.0.0/24 stays local)`, keeping `10.11.0.0/24` (`5140/5141/5143/5144`) reachable.

### 1.4 `R46-05 P0-4`: `vayu_chg_sdp_cap=1` Missing in `mac-f12/tree/bsd/dev/hakios.battery.c`

**Root Cause:** `mac-f12` raised PM8150B USBIN `0x21370` to `900 mA` even on PC USB 2.0 SDP ports (`APSD 0x1`), risking USB droop/suspends.  
**Fix:** Ported the read-gated `vayu_chg_sdp_cap=1` (`default 0`) check from `i16-f12/tree/bsd/dev/hakios.battery.c` (`CHG_APSD_SDP = (1u << 0)`, `CHG_APSD_HIGH_POWER = CDP|DCP|QC2|QC3`). When enabled on `APSD 0x1/0x0` without high-power bits, skips raising `0x21370` (zero new PMIC writes; leaves UEFI's safe `500 mA`) and rate-limits hold logging via `chg.last_why`.

### 1.5 `R46-05 P1-1`: `vayu_cpufreq.c` `cpufreq_touch_boost_ms` Parse-Order Bug & `cpufreq_screen_off=1` Verification

**Root Cause:** `mac-f12/tree/bsd/dev/vayu_cpufreq.c:1727` called `governor_power_init()` (which logs `governor.touch_boost_ms` when `cpufreq_touch_boost_fix=1`) **before** parsing `cpufreq_touch_boost_ms` at line `1734`, logging a misleading `0 ms` while the real hold was `1200 ms`.  
**Fix:** Moved `governor_power_init()` after `governor.touch_boost_ms` assignment in `vayu_thermal_init()`. Verified existing opt-in `cpufreq_screen_off=1` (`default 0`) is already implemented and wired via `vayu_cpufreq_display()` from `vayu_display_power.c:217` and `MiniIOMobileFramebuffer.cpp:3494`.

### 1.6 `R46-03 P1-5`: `desktoppicture.db` & `com.apple.dock.launchpad/db` Ownership Fix (`vayu-wifi-up`)

**Root Cause:** `vayu_wifi_up_mac13.f45.c:126-135` (`ensure_dir_one()`) returned early when `stat(path) == 0` without repairing `root:wheel` ownership on pre-existing user directories, and never repaired ownership of `Library/Application Support/Dock/desktoppicture.db*` or `/private/var/folders/<x>/<y>/0/com.apple.dock.launchpad/db{,/db*}`.  
**Fix:** Updated `ensure_dir_one()` to `chown(path, uid, gid)` when `set_owner && (st.st_uid != uid || st.st_gid != gid)`, added `repair_dock_db_ownership()` for `desktoppicture.db{,-wal,-shm,-journal}`, and added `repair_launchpad_db_ownership()` for user-owned (`uid >= 500`, non-`zz`) `/private/var/folders/<bucket>/<hash>/0/com.apple.dock.launchpad/db{,/db*}`.

---

## 2. Deliverables

| File | Purpose |
|---|---|
| [`vayu_mac13_f46_14_logic.h`](file:///home/vlad/brawl2/f46-work/f46_14_mac13_bt_kernel_fix/vayu_mac13_f46_14_logic.h) | Freestanding C11 logic header covering all 6 subsystems |
| [`inject_bt_mac_kc_f46.m`](file:///home/vlad/brawl2/f46-work/f46_14_mac13_bt_kernel_fix/inject_bt_mac_kc_f46.m) | Fixed `bluetoothd` non-interactive Keychain + `BlueTool` XPC dylib source |
| [`build_f46_14_bt_kc.sh`](file:///home/vlad/brawl2/f46-work/f46_14_mac13_bt_kernel_fix/build_f46_14_bt_kc.sh) | Non-destructive `macbuild` build + Mach-O/codesign/disasm/live smoke-test script |
| [`apply_f46_14_mac13_fixes.py`](file:///home/vlad/brawl2/f46-work/f46_14_mac13_bt_kernel_fix/apply_f46_14_mac13_fixes.py) | 2-pass idempotent, C-brace-checked patcher (`--check`, `--dry-run`, `--apply`, `--self-test`) |
| [`test_f46_14.c`](file:///home/vlad/brawl2/f46-work/f46_14_mac13_bt_kernel_fix/test_f46_14.c) | Host C11 unit test suite (`392` checks, ASan+UBSan GCC & Clang) |
| [`REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_14_mac13_bt_kernel_fix/REPORT.md) | This report |

---

## 3. Verification Results

| Check | Environment | Result |
|---|---|---|
| Live bug reproduction (`SecKeychainSetUserInteractionAllowed` in `DYLD_INSERT_LIBRARIES` ctor) | `macbuild` scratch dir | Reproduced exact `-[NSString initWithBytes:length:encoding:]: unrecognized selector sent to instance` (`exit=134`) |
| `build_f46_14_bt_kc.sh` native arm64 build (`-Wall -Wextra -Werror`) | `macbuild` scratch dir | **PASS** — `59,088 B` (16B-aligned), `Mach-O 64-bit dylib arm64`, `ncmds=18`, `LC_DYLD_CHAINED_FIXUPS`, `LC_DYLD_EXPORTS_TRIE`, `__TEXT,__init_offsets`, `minos 13.0`, zero `LC_DYLD_INFO_ONLY` / `__la_symbol_ptr` |
| `codesign --verify --strict` + 4 KiB pageSize + `otool -L` + ctor disasm audit | `macbuild` scratch dir | **PASS** — `valid on disk`, `flags=0x20002`, `pageSize=4096` (`15` hashes, `codeLimit=58480`), deps ONLY `Security` + `CoreFoundation` + `libSystem.B.dylib`, `_hk_bt_kc_ctor` (`82` insns) has **0** Security/Foundation calls |
| Live `DYLD_INSERT_LIBRARIES` smoke test (`Foundation` + `Security` + `com.apple.BlueTool` XPC) | `macbuild` scratch dir | **PASS** (`exit=0`) — ctor logs FIRST, rewrites `BT_HCI_TRANSPORT`, lazy `SecKeychainSetUserInteractionAllowed(false) rc=0`, `NSString` OK, `BlueTool` intercepted |
| `kextsymboltool -sect` + temp output against live `mac-f12` `mach.development.bcm2837` | `build` `/tmp` scratch | **PASS** — all 7 `.symbolset` targets (`BSDKernel`, `IOKit`, `Libkern`, `Mach`, `MACFramework`, `Unsupported`, `Private`) + both `check_all_exports` checks exited `0` |
| `apply_f46_14_mac13_fixes.py --check` (READ-ONLY) | `build` live `mac-f12/tree` + `vayu_wifi_up_mac13.f45.c` | **PASS** — all 5 targets verified, 2-pass idempotent, brace-checked |
| `apply_f46_14_mac13_fixes.py --self-test` | `build` temp copies | **PASS** — Pass 1 applied, Pass 2 byte-identical `already-applied` on all 5 targets |
| Cross-compile patched `vayu_wifi_up_mac13.f46.c` (`xnu-clang -std=c11 -Wall -Wextra -Werror`) | `build` temp dir | **PASS** — `0` warnings, `0` errors (`68,797 B`) |
| `test_f46_14.c` GCC 11.4 (`-std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`) | `build` temp dir | **PASS** — `392/392` checks, `0` warnings, `0` fails |
| `test_f46_14.c` Clang 14.0 (`-std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`, `setarch x86_64 -R`) | `build` temp dir | **PASS** — `392/392` checks, `0` warnings, `0` fails |

---

## 4. Integration Commands (For Staging / Release Integrator)

1. **Build `libbt_mac_kc.f46.dylib` on `macbuild`:**
   ```bash
   bash build_f46_14_bt_kc.sh inject_bt_mac_kc_f46.m /path/to/stage/libbt_mac_kc.dylib
   ```
2. **Apply kernel & `vayu-wifi-up` fixes on a staged copy of `mac-f12/tree`:**
   ```bash
   python3 apply_f46_14_mac13_fixes.py \
       --kernel-tree /path/to/staged/mac-f12/tree \
       --wifi-up /path/to/staged/vayu_wifi_up_mac13.f45.c \
       --apply
   ```
3. **Recommended opt-in boot-args (test one variable per RAM probe):**
   - `vayu_en2_isolate=1` (keeps `10.11.0.0/24` local; no default route via `10.11.0.1`)
   - `vayu_chg_sdp_cap=1` (with `vayu_chg_enable=1`: caps PC USB 2.0 SDP at UEFI's safe `500 mA`)
   - `cpufreq_screen_off=1 cpufreq_touch_boost_ms=350` (already wired in `mac-f12`; now logs accurate hold ms with `cpufreq_touch_boost_fix=1`)

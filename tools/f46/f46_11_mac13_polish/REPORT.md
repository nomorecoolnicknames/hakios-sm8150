# F46-11 — macOS 13.4 LaunchDaemons (`vayu-wifi-up`), `bluetoothd`, Camera DAL, CoreAudio HAL & Trackpad Polish

**Deliverable directory:** [`/home/vlad/brawl2/f46-work/f46_11_mac13_polish/`](file:///home/vlad/brawl2/f46-work/f46_11_mac13_polish/)  
**Live evidence audited (read-only):**
- `gunwest:/home/gun/vayu-claude/part4/f45-probe/mac13-f45-run/mac13_f45_5140.log` (`43,621` lines) vs `mac13-f44b` baseline
- `build:/mnt/rb3/hakios-spill/f45-work/` (`pack_mac13_f45.py`, `f10-mac-ul-f45/`, `vayu_wifi_up_mac13.f45.c`, `mac13-f45-out/`)
- `build:/mnt/rb3/hakios-spill/f45-probe/` (`mac13-f45-probe.img`, `hkboot-macos-f45.slot`)
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/` (`iokit/Kernel/VayuTouchPointer.cpp`, `iokit/Kernel/vayu_mac_trackpad.h`)

**Compliance:** Zero live tree mutations (all patcher tests & cross-compiles ran in `/tmp` and were cleaned up), zero Codex/subagent calls, zero phone/adb/fastboot commands, zero forbidden controller code, zero secrets. All new init runtime behavior is strictly opt-in behind **`macos_f46_polish=1`** (default `0`). Slot size strictly `< 16,383 × 4K` blocks (`sda35@3686399` untouched).

---

## 1. Root-Cause Forensic Findings & Fixes (`mac13-f45` Live Audit)

### Bug #1 (P0 — LaunchDaemon `Missing executable` + Early-Boot Prefs Race): `com.hakios.wifi-native` Missing `/Library/HakiOS/bin/vayu-wifi-up`
- **Live proof (`mac13_f45_5140.log:1473, 1477, 1922`):**
  - `L1473`: `macos_wifi_native: added Wi-Fi/airportd jobs from /macos/System/Volumes/Data/redwood/share/macos-jobs/wifi/LaunchDaemons (1 mount)`
  - `L1477`: `f44-jobs: overlaid sweetd + vayu-wifi-up onto /System/Library/LaunchDaemons from /share/macos-jobs/f44/LaunchDaemons (ok)`
  - `L1922`: `com.apple.xpc.launchd ... (system/com.hakios.wifi-native [31]) <Error>: Missing executable detected. Job: 'com.hakios.wifi-native' Executable: '/Library/HakiOS/bin/vayu-wifi-up'`
  - Additionally, `opendirectoryd[41]` (`L1781`, `17:36:32.615`) and `cfprefsd[55]` (`749×` `Couldn't open parent path due to [2: No such file or directory]` starting at `17:36:32.676`) started *before* `vayu-wifi-up[46]` (`L1921`, `17:36:32.904`) created `/Library/Preferences/OpenDirectory/DynamicData` and cache/prefs parent dirs.
- **Root cause:**
  1. `macos_subsystem_jobs()` (`macos_root.h:411`) prefers persistent HFSX `MACOS_DATA/redwood/share/macos-jobs/wifi/LaunchDaemons` (which contains `com.apple.airportd.plist` alongside a stale pre-F44 `com.hakios.wifi-native.plist` pointing to `/Library/HakiOS/bin/vayu-wifi-up`), while `pack_mac13_f45.py` stages `vayu-wifi-up` at `/redwood/bin/vayu-wifi-up` and `macos_f44_jobs()` already overlays `com.hakios.wifi-up.plist`.
  2. `vayu_wifi_up_mac13.f45.c` lacked `/Library/Preferences/OpenDirectory/DynamicData` in `sysdirs[]` and had no single-instance lock against concurrent invocation.
- **Fix:**
  1. **`macos_root.h` (`macos_f46_polish=1`, default `0`):** Added `macos_f46_polish_overlay()` before `macos_subsystem_jobs()` to:
     - Prune stale `MACOS_DATA/redwood/share/macos-jobs/wifi/LaunchDaemons/com.hakios.wifi-native.plist` when it references `/Library/HakiOS/bin/vayu-wifi-up` or duplicates `f44/LaunchDaemons/com.hakios.wifi-up.plist` (leaving `com.apple.airportd.plist` completely untouched).
     - Ensure compatibility symlink `/Library/HakiOS/bin/vayu-wifi-up -> /redwood/bin/vayu-wifi-up` on the Data volume.
     - Pre-create `/Library/Preferences`, `/Library/Preferences/OpenDirectory`, `/Library/Preferences/OpenDirectory/DynamicData`, `/Library/Preferences/SystemConfiguration`, `/Library/Keychains`, `/private/var/db/LaunchServices`, `/private/var/db/hakios-metal-cache` (`01777`), `/private/var/tmp/hakios-metal-cache` (`01777`), `/private/var/hakios/wifi` (`0700`), and `/private/var/root/Library/Preferences/ByHost` (`0700`) **before** `execve("/sbin/launchd")`.
  2. **`vayu_wifi_up_mac13.f45.c`:** Added `/Library/Preferences/OpenDirectory/DynamicData` to `sysdirs[]` and non-blocking `flock()` single-instance lock (`/private/var/run/vayu-wifi-up.lock`).
  3. **`pack_mac13_f45.py`:** Added strict LaunchDaemon plist & executable validator rejecting `/Library/HakiOS/*`, duplicate labels, invalid XML, or missing/non-executable `/redwood/*` binaries at pack time.

---

### Bug #2 (P0 — `KeepAlive` Crash Storm): `bluetoothd` Crashes Every 10 s (`20×` in 3 min) Inside `libbt_mac_kc.dylib` Constructor
- **Live proof (`mac13_f45_5140.log:3017, 5098, 8457, 10582, ...` — `20` crashes exactly 10.0 s apart):**
  - `bluetoothd[53:436] -[NSString initWithBytes:length:encoding:]: unrecognized selector sent to instance 0x14260efb0`
  - `HakiOS bt_kc f45:` logged **0 times** (vs `12×` for `f24` in `mac13-f44b`); `'BluT'` heartbeat registered **0 times** (vs `2×` in `mac13-f44b`).
- **Root cause (`llvm-nm -u` diff `libbt_mac_kc_f24.dylib` vs `f45` `libbt_mac_kc.dylib`):**
  - The sole new imported symbol in F45's `libbt_mac_kc.dylib` is `_SecKeychainSetUserInteractionAllowed`, called at line 492 (first statement) of `__attribute__((constructor)) hk_bt_kc_ctor()`.
  - Because `libbt_mac_kc.dylib` is injected via `DYLD_INSERT_LIBRARIES` and did NOT link `-framework Foundation`, its constructor runs **before** `Foundation` initializes `NSString` categories, causing `SecKeychainSetUserInteractionAllowed(false)` to throw `-[NSString initWithBytes:length:encoding:]: unrecognized selector` and abort `bluetoothd` every 10 s (`ThrottleInterval`) before `hk_bt_kc_ctor` even reaches `setenv("BT_HCI_TRANSPORT", ...)`.
- **Fix (`inject_bt_mac_kc_f45.m` + `build_f45_02_mac13_artifacts.sh`):**
  1. Removed `hk_disable_kc_ui()` from `hk_bt_kc_ctor()` so the `DYLD_INSERT_LIBRARIES` constructor executes only pure POSIX/C.
  2. Deferred `SecKeychainSetUserInteractionAllowed(false)` to a single-shot `dispatch_once` + Objective-C `@try / @catch` guard (`hk_disable_kc_ui_lazy()`) invoked lazily on the first `hk_SecItem*` call.
  3. Linked `-framework Foundation` alongside `-framework Security -framework CoreFoundation` in `build_f45_02_mac13_artifacts.sh`.

---

### Bug #3 (P0 — Camera DAL `HakiosCamera.plugin`): `153×` `CMIO_DAL_PlugIn.cpp:260:ObjectSetPropertyData Error: 1852797029` (`'nope'`) + Bundle Staging Permissions/Bloat
- **Live proof (`mac13_f45_5140.log:19578-19586, 23117-23123, ...` — `153` errors across 17 `ControlCenter` runs):**
  - `ControlCenter[191:1218] [] CMIO_DAL_PlugIn.cpp:260:ObjectSetPropertyData Error: 1852797029, got an error from the plug-in routine`
  - Verified against `MacOSX13.3.sdk/.../CMIOHardware.h:110`: `1852797029 == 0x6E6F7065 == 'nope' == kCMIOHardwareIllegalOperationError`.
- **Root cause:**
  1. `vayu_mac_cmio_bridge.c:1309-1345` did not handle `kCMIOObjectPropertyListenerAdded` (`'lisa'`) or `kCMIOObjectPropertyListenerRemoved` (`'lisr'`) in `ObjectHasProperty`, `ObjectIsPropertySettable`, or `ObjectSetPropertyData`. Every `CMIOObjectAddPropertyListener` / `RemovePropertyListener` from `ControlCenter`, `AVFoundation`, `Photo Booth`, or `FaceTime` failed with `'nope'`.
  2. `kCMIODevicePropertyHogMode` and `kCMIODevicePropertyExcludeNonDALAccess` were read-only and lacked `plug->lock` protection.
  3. `pack_mac13_f45.py:480-484` used raw `shutil.copytree()` (bypassing `_copy_bundle_tree()`'s `0755`/`0644` enforcement) and copied `HakiosCamera.plugin` three times (`redwood/share/`, `redwood/share/cmio-dal/`, and redundant `share/cmio-dal/`), wasting slot blocks.
- **Fix:**
  1. **`vayu_mac_cmio_bridge.c`:** Added `kCMIOObjectPropertyListenerAdded` (`'lisa'`) and `kCMIOObjectPropertyListenerRemoved` (`'lisr'`) across plugin/device/stream objects, plus mutex-protected settable `kCMIODevicePropertyHogMode` (with clean owner/busy state machine) and `kCMIODevicePropertyExcludeNonDALAccess`.
  2. **`pack_mac13_f45.py`:** Replaced raw `shutil.copytree()` with `_copy_bundle_tree()` and removed the redundant `share/cmio-dal/` duplicate (`macos_root.h:689` mounts `/redwood/share/cmio-dal` first).

---

### Bug #4 (P1 — CoreAudio HAL `HakiosAudio.driver`): Format Flag Acceptance Gap & Static `GetZeroTimeStamp` Clock Seed
- **Root cause (`f10-mac-ul-f45/userland/src/HakiosAudioPlugin.c:481-497, 1448-1513`):**
  1. `format_supported()` checked only `kAudioFormatFlagIsFloat | kAudioFormatFlagIsSignedInteger` and failed to reject `kAudioFormatFlagIsBigEndian` or `kAudioFormatFlagIsNonInterleaved` — allowing non-native LPCM layouts into `do_io_operation()`'s 16-bit `memcpy` fast path.
  2. `get_zero_time_stamp()` returned hardcoded `*seed = 1` even after `start_io()` reset `device->anchor = mach_absolute_time()`, violating Apple's `AudioServerPlugIn.h` clock-discontinuity contract.
- **Fix (`HakiosAudioPlugin.c`):**
  1. Enforced strict `vayu_f46_audio_format_flags_valid()` inside `format_supported()`.
  2. Added per-device `clock_seed` bumped monotonically via `vayu_f46_audio_next_clock_seed()` on every `0 -> 1` `start_io()` transition, and switched `get_zero_time_stamp()` to overflow-safe `vayu_f46_audio_calc_zero_ts()` returning `device->clock_seed`.

---

### Bug #5 (P1 — Trackpad `VayuTouchPointer` + `vayu_mac_trackpad.h`): Ghost Inertia, Late-Timer Hot-Loop, Pinch/Scroll Misfire & Startup Banner
- **Root cause (`mac-f12/tree/iokit/Kernel/vayu_mac_trackpad.h:595, 896, 1132` & `VayuTouchPointer.cpp:1326`):**
  1. Pausing fingers >80 ms after a fast 2-finger scroll and lifting still launched full-speed ghost inertia because `s->vel_x_q8` / `s->vel_y_q8` were never expired against `now_us - s->vel_window_us`.
  2. After a scheduling stall (>128 ms), `vmt_tick()` exited at `guard == 8` with `s->next_inertia_us <= now_us`, causing `VayuTouchPointer::rearm()` to arm a past deadline in a hot loop.
  3. In `VMT_TWO_PENDING`, pinch (`|dd| >= 18 px`) preempted 2-finger scroll even when fingers started very close (`< 40 px`) or centroid scroll displacement clearly dominated spacing drift.
  4. `VayuTouchPointer.cpp:1326` printed `started, absolute mode` (`mac13_f45_5140.log:1374`) even when `vayu_mac_trackpad=1` (`virtual trackpad ON`) was active.
- **Fix (`vayu_mac_trackpad.h` + `VayuTouchPointer.cpp`):**
  1. Added >80 ms pause guard (`vayu_f46_tp_should_launch_inertia()`), late-timer rebase/cancel guard (`vayu_f46_tp_rearm_inertia_deadline()`), and pinch-vs-scroll dominance filter (`vayu_f46_tp_two_finger_prefers_pinch()`).
  2. Updated `VayuTouchPointer.cpp` startup banner via `vayu_f46_tp_banner_mode_str()` to report `virtual-trackpad` accurately.

---

## 2. Deliverables

| File | Description |
|---|---|
| [`vayu_mac13_polish_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_11_mac13_polish/vayu_mac13_polish_f46_logic.h) | Pure C11 freestanding (`-DKERNEL` + C++17 + `libmini` clean, zero floats/libc) logic & validators for slot bounds, opt-in boot-args, LaunchDaemon paths, `libbt_mac_kc` ctor safety, CMIO listeners/HogMode, CoreAudio HAL format/seed, and trackpad FSM invariants. |
| [`apply_f46_11_mac13_polish.py`](file:///home/vlad/brawl2/f46-work/f46_11_mac13_polish/apply_f46_11_mac13_polish.py) | Brace/AST-checked, 2-pass idempotent patcher & read-only `--check` / `--validate-stage` / `--validate-slot` validator covering `macos_root.h`, `HakiosAudioPlugin.c`, `vayu_wifi_up_mac13.f45.c`, `inject_bt_mac_kc_f45.m`, `build_f45_02_mac13_artifacts.sh`, `vayu_mac_cmio_bridge.c`, `vayu_mac_trackpad.h`, `VayuTouchPointer.cpp`, and `pack_mac13_f45.py`. |
| [`test_f46_11.c`](file:///home/vlad/brawl2/f46-work/f46_11_mac13_polish/test_f46_11.c) | Host C11 ASan+UBSan test suite (`106` standalone + `111` with `-DF46_TEST_PATCHED_TRACKPAD` assertions). |
| [`REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_11_mac13_polish/REPORT.md) | This forensic report & integration guide. |

---

## 3. Verification Results (0 Warnings, 0 Failures)

All tests ran without modifying any live tree on `build` (all temp `/tmp/f46_11_*` workspaces auto-cleaned on exit):

| Check | Result |
|---|---|
| `test_f46_11.c` standalone — GCC 11.4 `-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` | **PASS: 106 / 106 (0 FAIL)** |
| `test_f46_11.c` standalone — Clang 14.0 (`setarch $(uname -m) -R`) `-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined` | **PASS: 106 / 106 (0 FAIL)** |
| `test_f46_11.c` + patched `vayu_mac_trackpad.h` (`-DF46_TEST_PATCHED_TRACKPAD`) — GCC 11.4 + Clang 14.0 ASan+UBSan | **PASS: 111 / 111 (0 FAIL)** |
| `vayu_mac13_polish_f46_logic.h` `-DKERNEL -ffreestanding` (GCC + Clang) & `-std=c++17 -DKERNEL` (G++ + Clang++) | **PASS (0 warnings)** |
| `apply_f46_11_mac13_polish.py --check` read-only against ALL live `build` targets + `--validate-slot hkboot-macos-f45.slot` | **PASS (`applied=37, already=0`; slot `15058/16383 blks`, `last_lba=3685073 < 3686399`, `5.176 MiB` free)** |
| 2-pass idempotency on temp copies of all 9 live files (`sha256sum` Pass 1 == Pass 2 + `bash -n`) | **PASS (`IDEMPOTENT_SHA256_EXACT_MATCH`)** |
| Real `arm64-apple-macos13.4` (`xnu-clang` + `MacOSX13.3.sdk`, `-Wall -Wextra -Werror`) cross-compiles of patched binaries | **PASS: `libbt_mac_kc.dylib` (`Foundation` linked!), `HakiosCamera.plugin` (71K), `HakiosAudio.driver` (70K), `vayu-wifi-up` (68K), `init.o` (`libmini`, 126K)** |
| `--validate-stage` positive + negative (`/Library/HakiOS/bin/vayu-wifi-up` rejection) tests | **PASS** |

---

## 4. Integration Steps for `mac13-f46`

1. **Apply patches to a staging copy of the `mac13-f46` userland, kernel, and packer trees:**
   ```bash
   python3 /path/to/f46_11_mac13_polish/apply_f46_11_mac13_polish.py \
     --userland-tree <stage>/f10-mac-ul/userland \
     --wifi-up <stage>/vayu_wifi_up_mac13.c \
     --bt-kc <stage>/f45_02_mac13_aqua_polish/inject_bt_mac_kc_f45.m \
     --bt-build <stage>/f45_02_mac13_aqua_polish/build_f45_02_mac13_artifacts.sh \
     --cmio <stage>/f45_04_mac13_camera/vayu_mac_cmio_bridge.c \
     --kernel-tree <stage>/mac-f12/tree \
     --pack-script <stage>/pack_mac13_f46.py
   ```
2. **Rebuild macOS 13.4 arm64 artifacts** (`init` / `sbin/launchd`, `libbt_mac_kc.dylib` with `-framework Foundation`, `HakiosCamera.plugin`, `HakiosAudio.driver`, `vayu-wifi-up`) and the `mac13-f46` XNU kernel (`vayu_mac_trackpad.h` + `VayuTouchPointer.cpp`).
3. **Add opt-in boot-arg `macos_f46_polish=1`** to `mac13_f46_cmdline.txt` (default `0` preserves exact legacy init behavior).
4. **Verify stage & slot bounds before flashing:**
   ```bash
   python3 /path/to/f46_11_mac13_polish/apply_f46_11_mac13_polish.py \
     --validate-stage <stage>/resident_stage \
     --validate-slot <out>/hkboot-macos-f46.slot
   ```
   Confirm `payload_blocks <= 16382` and `last_lba < 3686399` (`sda35@3686399` untouched).

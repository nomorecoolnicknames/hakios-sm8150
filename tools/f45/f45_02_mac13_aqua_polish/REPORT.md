# Task F45-02 — macOS 13.4 Ventura Aqua Desktop Polish Fixes (`mac13-f44b` Live Audit)

**Deliverables directory:** [`/home/vlad/brawl2/f45-work/f45_02_mac13_aqua_polish/`](file:///home/vlad/brawl2/f45-work/f45_02_mac13_aqua_polish/)  
**Live evidence audited (read-only):**
- `gunwest:/home/gun/vayu-claude/part4/f44-probe/mac13-f44b-run/mac13_f44b_5140.log` (`4.94 MB`)
- [`mac13_f44b_final_upright.png`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_final_upright.png), [`macos-aq61-uname.png`](file:///home/vlad/brawl2/reports/videos/macos-aq61-uname.png)
- `build:/mnt/rb3/hakios-spill/f44-work/f10-mac-ul/` (live `mac13-f44b` Metal userland tree)
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/iokit/Kernel/vayu.bt.dt.cpp` (live F44-04 kernel tree)
- `build:/mnt/rb3/hakios-spill/libbt_mac_kc_f24.dylib` (live `f24` bluetoothd interposer)
- [`vayu_wifi_up_mac13.c`](file:///home/vlad/brawl2/f44-work/f44_07_mac13_net_sweetd/vayu_wifi_up_mac13.c)

**Compliance:** Zero edits to live `build` trees (all builds & 2-pass tests verified in `/tmp/f45_02_verify/` and cleaned up); zero phone/adb/fastboot contact; zero gamepad/controller code; zero secrets; all new runtime behavior strictly opt-in behind default-`0` boot-args.

---

## 1. Exact Root Causes (Proven by Live `mac13-f44b` Logs & Source `file:line`)

### Bug #1 — Black Desktop Wallpaper behind Finder & Dock
1. **Primary Root Cause — `f44-work/f10-mac-ul/` lacks T5 (`metal_cc=0x08|0x40|0x80`) + T6 (`metal_cc=0x10|0x20`) Metal compute specialization:**
   - How macOS 13.4 Ventura draws wallpaper (confirmed in working baseline [`HakiosMetal-Dock-196.log:1-423`](file:///home/vlad/brawl2/reports/mfix/audio/round2/phone/macos/pull-aq60/tree/private/var/tmp/HakiosMetal-Dock-196.log#L1-L423) and [`hakios-windows.txt:10`](file:///home/vlad/brawl2/reports/mfix/audio/round2/phone/macos/pull-aq60/tree/private/var/tmp/hakios-windows.txt#L10)): `Dock` owns window `#5 "Desktop Picture - DefaultDesktop.heic"` (layer `-2147483624`), `VTDecoderXPCService` decodes `DefaultDesktop.heic` into four `1024x1024 '420f'` NV12 IOSurfaces, and `Dock` dispatches VideoToolbox's Metal compute kernel **`VTMTSComputeFunction`** (**202 declared function constants**) to convert/scale them into `Dock`'s BGRA wallpaper IOSurface.
   - `mac13_f44b_cmdline.txt` set `macos_gpu_plugin=../../../redwood/lib/HakiosMetal` (built from `f44-work/f10-mac-ul/`) + `metal_cc=7` (`0x07`).
   - `f44-work/f10-mac-ul/` is pre-T3/T5/T6 (symlinked `tools -> /mnt/forge/vlad/hakios/w0/t1-spc-ssa/tools`):
     - `userland/src/HakiosMetalCA.m:1281,3796,4115,8755` truncates function constants at `64` (`hakios_metal_constant _fsConstants[64]`, `constants[64]`).
     - `hakios-metal/src/compiler.cpp:338-340` only defines `kCcNullSample` (`0x01`), `kCcDeadScratch` (`0x02`), `kCcScratchSsa` (`0x04`).
     - `tools/mesa/air/air_to_nir.c` lacks `resource_constants` (`0x40`), `fc_defined_cast` (`0x80`), and `scratch_objects` (`0x10`).
   - **Live `mac13_f44b_5140.log` proof:**
     - `L17632`: `HakiosMetal[Dock 237]: function constants: VTMTSComputeFunction declares 202 and was given 64 of them`
     - `L17640, L17709`: `compiled VTMTSComputeFunction: 53 resources` (vs `14/13/9 resources` with T5+T6!)
     - `L17800`: `dispatch 16x13 0 56.81 ms` (vs `6.8 ms` with T6!), writing **all zeros** into `Dock`'s wallpaper IOSurface (exact reproduction of `aq48n` in [`PHONE-RUNS.md:394-406`](file:///home/vlad/brawl2/rb-k33/notes/PHONE-RUNS.md#L394-L406)).
2. **Secondary Cause — Missing user Dock directory for `desktoppicture.db`:**
   - `mac13_f44b_5140.log:9507`: `UserAccountUpdater[156:1019] ... open(/System/Volumes/Data/Users/vayu/Library/Application Support/Dock/desktoppicture.db) - Undefined error: 0`.
   - [`vayu_wifi_up_mac13.c:175-182`](file:///home/vlad/brawl2/f44-work/f44_07_mac13_net_sweetd/vayu_wifi_up_mac13.c#L175-L182) (`ensure_user_pref_dirs`) omits `Library/Application Support` and `Library/Application Support/Dock`.

### Bug #2 — `"Keychain Not Found: Keychain 'System' cannot be found to store 'Identity Root.'"` Modal
1. **Missing native `/Library/Keychains/System.keychain` & `/private/var/db/SystemKey`:**
   - [`mkdata.py`](file:///home/vlad/brawl2/f38-work/ctx/mac13_ul/mkdata.py) seeds `/System/Volumes/Data` from `/System/Library/Templates/Data` (empty `/Library/Keychains/`), and `aqua-final` omits `com.apple.systemkeychaincheck.plist` (`mac13_f44b_5140.log:3134`: `Can not connect to /var/run/systemkeychaincheck.socket`).
2. **Blocking `libbt_mac_kc.dylib` (`f24`) interposer triggers `SecurityAgent` UI & deadlocks `bluetoothd`:**
   - `mac13_f44b_5140.log:3271` (`17:36:33.993`): `bluetoothd[53:429] failed to update keychain data for device Identity Root with result -25300. trying to add it now` -> calls `SecItemAdd()`.
   - Inspected `build:/mnt/rb3/hakios-spill/libbt_mac_kc_f24.dylib` + [`inject_bt_mac_kc.m:208-210,409-455`](file:///home/vlad/brawl2/work/gh-export/unpacked/vayu-f28-export/inject_bt_mac_kc.m#L208-L210):
     - **Never** calls `SecKeychainSetUserInteractionAllowed(false)` and **never** injects `kSecUseAuthenticationUI = kSecUseAuthenticationUIFail`.
     - `securityd` sees `System.keychain` missing and spawns **`SecurityAgent[92]`** (`mac13_f44b_5140.log:3722`, `17:36:34.679`) showing the modal popup seen in [`mac13_f44b_final_upright.png`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_final_upright.png) — **freezing `bluetoothd[53:429]`'s main thread inside `SecItemAdd()` for the entire 120s!**
     - `hk_is_fallback_error()` (`inject_bt_mac_kc.m:208-210`) only checks `-50`, `-25291`, `-34018` — omitting `-25294` (`errSecNoSuchKeychain`), `-25295` (`errSecInvalidKeychain`), `-25307` (`errSecNoDefaultKeychain`), `-25308` (`errSecInteractionNotAllowed`), `-25293` (`errSecAuthFailed`), `-128` (`errSecUserCanceled`), and `-36` (`errSecIO`).

### Bug #3 — `bluetoothd` 120s Heartbeat Timing, Deadlock & Notification ABI (`vayu.bt.dt.cpp`)
- **Live log timeline (`mac13_f44b_5140.log:3190, 3271, 11261, 22937, 23068, 27141`):**
  - `L3190` (`17:36:33.927`): `bluetoothd[53]` registered `'BluT'` (`0x426c7554`) slot 0 (`hb armed`).
  - `L3271` (`17:36:33.993`, **+66 ms**): `bluetoothd[53:429]` froze on `SecItemAdd("Identity Root")` waiting on `SecurityAgent` (Bug #2!).
  - `L11261` (`17:37:03.93`, **+30.00 s**): `IOBluetoothHCIController: bluetoothd 'BluT' heartbeat #1 sent (mode 3, period 30000 ms, kr 0)` DID fire on time for PID 53 (and `L27141` at `17:39:04.07` was `#1` for restarted PID 333 — log omitted PID and stopped after `#1`!).
  - `L22937` (`17:38:33.933`, **+120.0 s**): `bluetoothd[53]` logged `Missed heart beat notification from IOBluetoothFamily` and triggered `BT_RESTART(BT_MISSED_HEART_BEAT_NOTIFICATION)`.
- **Three distinct kernel defects in F44-04 `vayu.bt.dt.cpp`:**
  1. **Broken `mode 3` `OSNotificationHeader64` wire layout (`vayu.bt.dt.cpp:544-545`) & uninitialized `IODataQueue` shared memory (`vayu.bt.dt.cpp:754-765`):**
     - `vayu.bt.dt.cpp:544` set `msg.notify.type = 0x426c7554` (`'BluT'`, outside IOKit's `100..199` range) and `L545` set `msg.notify.reference[1] = refCon` — **WRONG**: per [`OSMessageNotification.h:71-73`](file:///home/vlad/brawl2/rb-k33/tree/iokit/IOKit/OSMessageNotification.h#L71-L73), `reference[1]` is `kIOAsyncCalloutFuncIndex` (function pointer!), whereas `refCon` is **`reference[2]`** (`kIOAsyncCalloutRefconIndex`).
     - `bluetoothd` maps `clientMemoryForType(0xfe)` + `(0xff)` (`65536 B`) alongside `'BluT'` — Apple's `IODataQueue` ABI ([`IODataQueue.cpp:259-292`](file:///home/vlad/brawl2/rb-k33/tree/iokit/Kernel/IODataQueue.cpp#L259-L292): bare 24-byte `mach_msg_header_t` with `msgh_id = 0` paired with `IODataQueueMemory { queueSize, head, tail }` header). `clientMemoryForType` left all 65536 bytes zeroed (`queueSize == 0`).
  2. **Timer synchronization & non-waiting teardown (`vayu.bt.dt.cpp:485, 715-717`):**
     - `registerNotificationPort()` called `timer->setTimeoutMS()` / `cancelTimeout()` outside `fHeartbeatWL` gate (unsynchronized with `IOTimerEventSource::timeoutAndRelease`), and `teardownHeartbeat()` called non-waiting `cancelTimeout()`.
  3. **Slow initial cadence & opaque logging (`vayu.bt.dt.cpp:106, 563, 580`):**
     - First tick waited a full `30000 ms` instead of firing quickly (`1000 ms` initial + `10000 ms` period); log omitted PID and stopped after `#1`.

---

## 2. Deliverables & Native Fixes

| File | Purpose |
|---|---|
| [`vayu_mac13_polish_f45_logic.h`](file:///home/vlad/brawl2/f45-work/f45_02_mac13_aqua_polish/vayu_mac13_polish_f45_logic.h) | Freestanding C11/C++17 host-testable policy header covering Bug #1 (`metal_cc` bits, 1024-FC cap/validation, T6 wave128 rule), Bug #2 (`macos_syskc_init` whole-token parser, System.keychain check, expanded fallback errors), and Bug #3 (`vayu_bt_hb_fix` modes `0..4`, `IODataQueueMemory` init/enqueue wrap safety, fixed `OSNotificationHeader64` fields, generation-guarded `thread_call` state machine). |
| [`inject_bt_mac_kc_f45.m`](file:///home/vlad/brawl2/f45-work/f45_02_mac13_aqua_polish/inject_bt_mac_kc_f45.m) | Complete `libbt_mac_kc.dylib` source preserving 100% of `f24` (`BT_HCI_TRANSPORT` `/dev/cu.bluetooth` rewrite + `com.apple.BlueTool` in-process XPC waiting on `kern.vayu_bt_ready` + `/var/db/bluetooth_kc.plist` atomic fallback) PLUS Bug #2 fixes: `SecKeychainSetUserInteractionAllowed(false)`, `kSecUseAuthenticationUI = kSecUseAuthenticationUIFail` injection on all real `SecItem*` calls, and expanded `hk_is_fallback_error()`. |
| [`apply_f45_02_mac13_polish.py`](file:///home/vlad/brawl2/f45-work/f45_02_mac13_aqua_polish/apply_f45_02_mac13_polish.py) | 2-pass idempotent, brace-checked, sentinel-guarded (`66` hunks across `12` files) patcher with `--check` and symlink-escape guard (protects shared `w0/t1-spc-ssa/tools`). |
| [`build_f45_02_mac13_artifacts.sh`](file:///home/vlad/brawl2/f45-work/f45_02_mac13_aqua_polish/build_f45_02_mac13_artifacts.sh) | Non-destructive build helper on `build` producing T5+T6 `libair.a`, merged `HakiosMetal.bundle` (F43-09 + F44-03 + F45-02 T5+T6), `libbt_mac_kc.dylib`, and `vayu-wifi-up`. |
| [`test_f45_02.c`](file:///home/vlad/brawl2/f45-work/f45_02_mac13_aqua_polish/test_f45_02.c) | C11 ASan+UBSan host unit tests (`127` assertions) + C++17 header check. |
| [`test_f45_02.py`](file:///home/vlad/brawl2/f45-work/f45_02_mac13_aqua_polish/test_f45_02.py) | Python verification suite (`185` assertions: brace checker, all 66 hunk sentinels, hygiene, `inject_bt_mac_kc_f45.m` completeness, 2-pass idempotency on `vayu_wifi_up_mac13.c`). |

### Patch Summary (`apply_f45_02_mac13_polish.py`)
1. **Bug #1A (`--ul-root`, 57 hunks across 10 files):**
   - Ports full T5 (`resource_constants` `0x40`, `fc_defined_cast` `0x80`, 1024-FC extractor `0x08`) + T6 (`scratch_objects` `0x10`, compute wave128 `0x20`) onto `f44-work/f10-mac-ul/` (`tools/mesa/air/*`, `hakios-metal/*`, `userland/src/HakiosMetalCA.m`).
   - Merges T5 `NSData *_fsConstants` cleanly into `F44_03`'s `gHmF44SpecCache` and `F44_03_PIPELINE_SIG_HASH` while preserving all `4` `F43_09_*` and `5+6` `F44_03_*` hunks intact.
   - Adds `F45_02_AIR_HEADER_PRECEDENCE` to `hakios-metal/Makefile` (`-I$(abspath ../tools/mesa/air)`) so `compiler.cpp` compiles against the patched `nir_air.h` instead of Mesa's stock header.
   - **Important operational note:** `build:/mnt/rb3/hakios-spill/f44-work/f10-mac-ul/tools` is a symlink to `/mnt/forge/vlad/hakios/w0/t1-spc-ssa/tools`. Copy `tools/mesa/air` as a real directory in any working tree before applying `--ul-root` (enforced automatically by `apply_f45_02_mac13_polish.py`).
2. **Bug #1B + #2A (`--wifi-up`, 4 hunks in `vayu_wifi_up_mac13.c`):**
   - Adds `Library/Application Support` and `Library/Application Support/Dock` to `ensure_user_pref_dirs()`.
   - Adds `/private/var/db` and `/Library/Keychains` (`0755`) to `ensure_system_dirs()`.
   - Adds opt-in `ensure_native_system_keychain()` gated on whole-token **`macos_syskc_init=1`** (default `0`), running Apple's native `/usr/sbin/systemkeychain -C -f` (15s bounded timeout) once when `/Library/Keychains/System.keychain` is absent or empty.
3. **Bug #3 (`--bt-dt`, 5 hunks in `iokit/Kernel/vayu.bt.dt.cpp`):**
   - Replaces `IOWorkLoop`/`IOTimerEventSource` with race/UAF-free XNU `thread_call_allocate_with_options(..., THREAD_CALL_PRIORITY_KERNEL_HIGH, THREAD_CALL_OPTIONS_ONCE)` + `thread_call_enter1_delayed()` + generation counter `fHeartbeatGen` + synchronous `thread_call_cancel_wait()` + `thread_call_free()` on teardown.
   - Defaults: `vayu_bt_hb_init_ms=1000` (`100..15000 ms`), `vayu_bt_hb_ms=10000` (`1000..30000 ms`).
   - Initializes `clientMemoryForType(0xfe | 0xff)` as valid `IODataQueueMemory` (`queueSize = 65536 - 40 = 65496`, `head = 0`, `tail = 0`) when `vayu_bt_hb_fix != 0`.
   - Modes: `1` (recommended: bare 24-byte `msgh_id=0` `IODataQueue` notification), `2` (`msgh_id='BluT'`), `3` (fixed `OSNotificationHeader64`: `msgh_id=53`, `type=160` `kIOServiceMessageNotificationType`, `reference[1]=0`, `reference[2]=refCon`), `4` (enqueue 4-byte heartbeat entry in `0xfe` ring + bare `msgh_id=0`).
   - Captures `fClientPid` and logs PID + ticks `#1..#4` and every 16th tick.

### Recommended Opt-In Boot-Args Delta for Next `mac13-f45` Probe
Change `metal_cc=7` -> **`metal_cc=255`** (`0xFF` = `0x07 | 0x08 | 0x10 | 0x20 | 0x40 | 0x80`), add **`macos_syskc_init=1`**, and set **`vayu_bt_hb_fix=1 vayu_bt_hb_ms=10000`** (keeping `macos_fb_fetch_null=1` and `macos_bt_kc=1`; optionally test `vayu_bt_hb_fix=3` or `4` only if `1` needs a follow-up A/B).

---

## 3. Verification Results (100% Passed, `0` FAIL)

1. **Python Verification Suite (`test_f45_02.py`):** **`185 PASS, 0 FAIL`** (brace checker, all 66 hunk sentinels unique & present in replacements, zero forbidden terms, `inject_bt_mac_kc_f45.m` completeness, 2-pass idempotency on `vayu_wifi_up_mac13.c`).
2. **C11 ASan+UBSan Host Tests (`test_f45_02.c` on `build`):**
   - `gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g`: **`127 PASS, 0 FAIL`**
   - `clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -g` (`setarch -R`): **`127 PASS, 0 FAIL`**
   - `g++ -std=c++17 -Wall -Wextra -Werror -x c++ -fsyntax-only vayu_mac13_polish_f45_logic.h`: **PASS**
3. **Full 2-Pass Idempotency on Temp Copies of Live `build` Files (12 files, 66 hunks):**
   - `--check` before: `pending=66, already=0`
   - Pass 1 apply: `applied=66, already=0` (all C/C++/ObjC brace checks `OK`)
   - Pass 2 apply: `applied=0, already=66` (100% idempotent)
   - `--check` after: `pending=0, already=66`; preserved markers confirmed (`F43_09`: 4 in `compiler.cpp`; `F44_03`: 5 in `compiler.cpp`, 6 in `HakiosMetalCA.m`).
4. **Real `arm64-apple-macos13.4` + XNU `arm64` Cross-Compilation (on `build` in scratch `/tmp/f45_02_verify/`, cleaned up after):**
   - T5+T6 `libair.a`: **PASS** (`336,768 B`, 8 AIR objects, `0` errors).
   - `HakiosMetal.bundle`: **PASS** (`8.5 MB`, Mach-O 64-bit arm64 bundle, `libhakios-metal.a` built with `-Wall -Wextra -Werror`, verified `1024 entries`, `ir3 doubled a compute stage`, `argumentBufferLayoutConstants`).
   - `libbt_mac_kc.dylib`: **PASS** (`58 KB`, Mach-O 64-bit arm64 dylib, `-Wall -Wextra -Werror`, verified `_SecKeychainSetUserInteractionAllowed`, `_kSecUseAuthenticationUI`, `_kSecUseAuthenticationUIFail`, `_SecItem*`, `_xpc_connection_create_mach_service`).
   - `vayu-wifi-up`: **PASS** (Mach-O 64-bit arm64 PIE executable, `-std=c11 -Wall -Wextra -Werror`, verified `Library/Application Support/Dock`, `macos_syskc_init`, `/usr/sbin/systemkeychain`).
   - Patched `vayu.bt.dt.cpp`: **PASS** (Mach-O 64-bit arm64 XNU kernel object compiled with exact `DEVELOPMENT_ARM64_BCM2837` `.CFLAGS + .CXXFLAGS` + `-Wall -Wextra -Werror`, verified `heartbeatCallout`, `sendHeartbeatTick`, `teardownHeartbeat`, `armHeartbeatLocked`, `enqueueHeartbeatDataQueueLocked`, `thread_call_cancel_wait`, `thread_call_enter1_delayed`).

# R46-03 — Deep Forensic Audit of macOS 13.4 (`mac13-f45`) on POCO X3 Pro (`vayu`, `11cc4e72`)

**Auditor:** R46-03 (read-only; zero live-tree mutations, zero phone/adb/fastboot commands, zero Codex/subagents, zero secrets, zero gamepad ideas)  
**Primary live evidence:**
- `gunwest:/home/gun/vayu-claude/part4/f45-probe/mac13-f45-run/mac13_f45_5140.log` (`6,520,384 B`, `43,621` lines, boot span `200.4 s`: `17:36:30.369` → `17:39:50.745`)
- `gunwest:/home/gun/vayu-claude/part4/f44-probe/mac13-f44b-run/mac13_f44b_5140.log` (`4.8 MB`, `33,391` lines — baseline diff)
- `gunwest:/home/gun/vayu-claude/part4/f45-probe/mac13-f45-shaders.json` (`562` saved: `548` `.stage`, `14` `.kernel`, `0` errors)
- `gunwest:/home/gun/vayu-claude/part4/f45-probe/mac13-f45-run/mac13_f45_{130s,185s,240s}_upright.png` & `mac13_f45_rear_flash.jpg`
- `gunwest:/home/gun/vayu-claude/part4/f45-probe/flash_f45_verified.log`
- `build:/mnt/rb3/hakios-spill/f45-work/` (`mac13_f45_cmdline.txt`, `pack_mac13_f45.py`, `f10-mac-ul-f45/`, `mac13-f45-out/`, `build-mac13-f45.log`)
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/`
- Local deliverables: [`f44_08_mac13_pack_and_harvest`](file:///home/vlad/brawl2/f44-work/f44_08_mac13_pack_and_harvest/REPORT.md), [`f45_02_mac13_aqua_polish`](file:///home/vlad/brawl2/f45-work/f45_02_mac13_aqua_polish/REPORT.md), [`f45_04_mac13_camera`](file:///home/vlad/brawl2/f45-work/f45_04_mac13_camera/REPORT.md), [`f46_04_mac13_wifi_persist`](file:///home/vlad/brawl2/f46-work/f46_04_mac13_wifi_persist/REPORT.md)

---

## Executive Summary & `f44b` → `f45` Delta

| Metric | `mac13-f44b` | `mac13-f45` | Status |
|---|---:|---:|---|
| `VTMTSComputeFunction` `was given 64` (of 202) | `1` | `1` | **P0 STILL BROKEN** (`HAKIOS_METAL_CC` never set from `metal_cc=255`!) |
| `compiled VTMTSComputeFunction: 53 resources` | `85` | `85` | **P0 STILL BROKEN** (all T1/T3/T5/T6 `metal_cc` bits evaluated to `0`) |
| `bluetoothd` unique PIDs (in ~200 s) | `2` | **`20`** | **P0 REGRESSION** (crash-looping every `10.1 s`!) |
| `bluetoothd` `-[NSString initWithBytes:length:encoding:]` | `0` | **`20`** | **P0 REGRESSION** (`libbt_mac_kc.dylib` never logged `bt_kc`!) |
| `bt_kc` / `BlueTool` / `hb armed` / `heartbeat #` log hits | `12 / 6 / 2 / 2` | **`0 / 0 / 0 / 0`** | **P0 REGRESSION** (`Identity Root: 0` & `Missed heart beat: 0` are false positives!) |
| `ControlCenter` unique PIDs / `exitStatus=0` churn | `11` (`20` lines) | **`18` (`34` lines)** | **P0 STILL BROKEN / WORSE** (restarts every `5.7 s`!) |
| `CMIO_DAL_PlugIn.cpp:260:ObjectSetPropertyData Error: 1852797029` | `9` | **`153`** | **P1 REGRESSION** (`9 × 17` CC launches; `'nope'` error) |
| `CLIENT_NOT_SANDBOXED` (`registerassistantservice[63]`) | `0` | **`254`** | **P1 REGRESSION** (log storm from unsandboxed `registerassistantservice`) |
| `ControlCenter` `NSCocoaErrorDomain Code=4099` | `205` | **`344`** | **P1 WORSE** (amplified by CC restart loop) |
| `Missing executable` (`com.hakios.wifi-native`) | `1` | `1` | **P1 STILL BROKEN** (`/Library/HakiOS/bin/vayu-wifi-up` missing; `com.hakios.wifi-up` ran OK) |
| `systemkeychain -C -f rc=0` | `0` | `1` | **FIXED** (`vayu-wifi-up` created native `System.keychain`) |
| `SecurityAgent[` appearances | `76` | `40` | **IMPROVED** (no `Identity Root` modal freeze) |
| `vayu-camera` capture + JFIF JPEG | `5` | `92` | **FIXED** (`960×540` real JFIF, `91,663 B`, mean `52.61`, `100%` nonzero!) |
| `awdl0: attached` / `en0 ready` | `1 / 1` | `1 / 1` | OK at boot (**P0 long-run 1 h kill switch still active** without `vayu_wifi_persist=1`!) |
| `accountsd` `-25291` (`errSecNotAvailable`) | `29` | `28` | **P1 STILL BROKEN** |
| `systemkeychaincheck.socket` missing | `10` | `9` | **P1 STILL BROKEN** |
| `desktoppicture.db` `Undefined error: 0` | `1` | `1` | **P1 STILL BROKEN** (`UserAccountUpdater[157]` races/fails) |
| `opendirectoryd` `EMailAddress` / `AltSecurityIdentities` invalid | `249` | `249` | **P2** (`498` lines total) |
| `cfprefsd` `Couldn't open parent path [2: ENOENT]` | (not diffed) | **`749`** | **P2** (#1 error-like line in entire log!) |
| `GPU is not done after 12 ms` / `given to the GPU again` | (not diffed) | `176 / 26` | **P2** (`specialise:` >1 s: `16x`, up to `5739 ms`) |

**Screenshot verification (confirms black wallpaper live in `mac13-f45`):**
- `mac13_f45_130s_upright.png`: `540×1200`, mean `12.83`, **`93.5%` pure black pixels** (`max(RGB) <= 2`)
- `mac13_f45_185s_upright.png`: `540×1200`, mean `3.49`, **`97.1%` pure black pixels**
- `mac13_f45_240s_upright.png`: `540×1200`, mean `26.70`, **`71.6%` pure black pixels**

---

## P0 — Critical Bugs (Must Fix Before Next Flash)

### P0-1. Black Desktop Wallpaper: `metal_cc=255` Is **100% Dead** (`HAKIOS_METAL_CC` Is Never `setenv()`'d)
- **Root cause (proven in both source and shader cache):**
  - `build:/mnt/rb3/hakios-spill/f45-work/mac13_f45_cmdline.txt` **does** pass `metal_cc=255`.
  - `build:/mnt/rb3/hakios-spill/f45-work/mac13-f45-out/HakiosMetal.bundle/Contents/MacOS/HakiosMetal` (`8,861,464 B`) **does** contain the T5+T6 code (`1024 entries`, `ir3 doubled a compute stage requiring single waves`, `argumentBufferLayoutConstants`).
  - **HOWEVER**, all three readers in `f10-mac-ul-f45` **only** call `getenv("HAKIOS_METAL_CC")`:
    - `f10-mac-ul-f45/userland/src/HakiosMetalCA.m:1933`: `const char *cc = getenv("HAKIOS_METAL_CC");`
    - `f10-mac-ul-f45/userland/src/HakiosMetalCA.m:3819`: `const char *cc = getenv("HAKIOS_METAL_CC");`
    - `f10-mac-ul-f45/hakios-metal/src/compiler.cpp:351`: `const char* e = getenv("HAKIOS_METAL_CC");`
  - An exhaustive grep of `f10-mac-ul-f45/userland/src/`, `f10-mac-ul-f45/hakios-metal/src/`, `mac-f12/tree/bsd/`, `mac-f12/tree/iokit/`, and `strings init.f45` shows **ZERO** code anywhere that parses `metal_cc=` from `kern.bootargs` and calls `setenv("HAKIOS_METAL_CC", ...)`!
  - By contrast, `HakiosMetalCA.m:3026-3055` *does* parse `macos_fb_fetch_null=` / `metal_fb_null=` and calls `setenv("HAKIOS_METAL_FB_FETCH_NULL", buf, 0);` — which is why `fb-fetch null fallback: active (mode=1)` logged at `L4523`, while `metal_cc=255` silently evaluated to **`0`**!
- **Exact live proof:**
  - `L13327`: `HakiosMetal[Dock 190]: function constants: VTMTSComputeFunction declares 202 and was given 64 of them (the first function seen with constants)`
  - `L13487` (`85×`): `HakiosMetal[Dock 190]: compiled VTMTSComputeFunction: 53 resources, 1024 threads a threadgroup at most, execution width 64, 0 bytes of threadgroup memory`
  - `L16361` (`4×`): `HakiosMetal[Dock 190]: fps: ... passes timed by the GPU: 250 ms in all; the slowest: dispatch 16x13 0 59.57 ms; dispatch 16x13 0 56.88 ms; dispatch 16x13 0 56.3`
  - **Shader cache proof:** `mac13-f44b` (`603` shaders) vs `mac13-f45` (`562` shaders) share **`443` identical shader cache filenames** (`overlap=443`)! Because `compiler.cpp:1610` mixes `"metal_cc"` into the cache key whenever `compilerSwitches() != 0`, identical hashes mathematically prove `compilerSwitches() == 0` in `mac13-f45`!
- **Secondary pack trap:** `build:/mnt/rb3/hakios-spill/f45-work/pack_mac13_f45.py:80` still defaults `DEFAULT_METAL_BUNDLE` to the stale pre-T5/T6 bundle `/mnt/rb3/hakios-spill/f10-mac/ul/userland/obj-macos/HakiosMetal.bundle` (`8,822,424 B`, `0` hits for `1024 entries`).
- **Fix:**
  1. In `HakiosMetalCA.m` right next to `F44_03_BOOTARG_FB_FETCH_NULL` (`:3055`), whole-token parse `metal_cc=` from `hm_bootargs()` (supporting decimal & `0x` hex via `strtoul(..., 0)`) and call `setenv("HAKIOS_METAL_CC", buf, 0);` + `hm_print("metal_cc: active (0x%x)\n", ccVal);`.
  2. Update `pack_mac13_f45.py:80` `DEFAULT_METAL_BUNDLE` to the T5+T6 bundle (and verify `1024 entries` in the staged bundle).
  3. Re-harvest shaders *after* `metal_cc=255` is actually active (`VTMTSComputeFunction` should drop from `53` resources to ~`9–14` and dispatch from `~57 ms` to `~7 ms`).

### P0-2. `bluetoothd` Crash-Loops Every `10.1 s` (20 PIDs in `200.4 s`) — `libbt_mac_kc.dylib` Regression
- **Severity:** **Critical regression** (`f44b`: `2` PIDs, `0` selector crashes → `f45`: `20` PIDs, **`20`** crashes!).
- **Exact log proof (`mac13_f45_5140.log`):**
  - `L3017` (`17:36:33.853`): `bluetoothd[53:436] -[NSString initWithBytes:length:encoding:]: unrecognized selector sent to instance 0x14260efb0`
  - `L5098` (`17:36:43.277`): `bluetoothd[106:724] -[NSString initWithBytes:length:encoding:]: unrecognized selector sent to instance 0x13cf09e00`
  - `L8457` (`17:36:53.373`): `bluetoothd[153:966] ...` → repeats every `~10.1 s` through `L41343` (`bluetoothd[488:3340]`).
  - **`bt_kc`: `0` hits** (vs `12` in `f44b`), **`BlueTool`: `0` hits** (vs `6` in `f44b`), **`bluetooth_kc`: `0` hits** (vs `6` in `f44b`), **`hb armed`: `0` hits** (vs `2` in `f44b`), **`heartbeat #`: `0` hits** (vs `2` in `f44b`).
  - **False positive warning:** `f45` showing `Identity Root: 0` and `Missed heart beat: 0` does **NOT** prove `f45_02` Bug #2/#3 passed — `bluetoothd` died at `+0.1 s` before ever touching `Identity Root`, `BlueTool`, or `'BluT'`!
- **Suspect root causes (pinpointed):**
  1. `inject_bt_mac_kc_f45.m:557` calls `hk_disable_kc_ui()` (`SecKeychainSetUserInteractionAllowed(false)`) inside `__attribute__((constructor))` **before** line `562`'s first `hk_log_line("HakiOS bt_kc f45: ...")`! If `SecKeychainSetUserInteractionAllowed(false)` throws/crashes during dyld init, line `562` is never reached.
  2. Mach-O load-command diff between working `f24` and broken `f45`:
     - `libbt_mac_kc_f24.dylib` (`58,512 B`, `ncmds=18`): `LC_DYLD_CHAINED_FIXUPS` (`0x80000034`) + `LC_DYLD_EXPORTS_TRIE` (`0x80000033`)
     - `mac13-f45-out/libbt_mac_kc.dylib` (`58,975 B`, `ncmds=17`): `LC_DYLD_INFO_ONLY` (`0x80000022`) (and non-16-byte file size; check `codesign` validity).
     Both link `Security`, `CoreFoundation`, `libSystem.B.dylib` and carry `LC_CODE_SIGNATURE` (`0x1d`).
- **Fix:**
  1. Log **first** in `hk_bt_kc_ctor()` (line 556, before `hk_disable_kc_ui()`), and move `SecKeychainSetUserInteractionAllowed(false)` out of the dyld constructor into lazy first-call inside `hk_SecItem*` (guarded by `dispatch_once` and `@try/@catch` or C CF API check).
  2. Also confirm `libbt_mac_kc.dylib` is linked with `-target arm64-apple-macos13.4` (matching `f24`'s `LC_DYLD_CHAINED_FIXUPS` / `LC_DYLD_EXPORTS_TRIE` Mach-O layout) and verify `bluetoothd` reaches `bt_kc`, `BlueTool`, `hb armed`, and `heartbeat #1..#4` under `vayu_bt_hb_fix=1 vayu_bt_hb_ms=10000`!

### P0-3. `ControlCenter` Exits & Respawns Every `5.7 s` (`18` PIDs in `156 s`)
- **Severity:** Severe desktop/CPU churn (amplifies `Code=4099` and `CMIO_DAL_PlugIn` errors by `17×`).
- **Exact log proof (`mac13_f45_5140.log`):**
  - Spawn timeline: `191` (`17:37:14.4`), `309` (`17:38:04.6`), `314` (`17:38:10.3`), `328` (`17:38:16.0`), `329` (`17:38:21.7`), `354` (`17:38:27.4`), `367` (`17:38:33.1`), `371` (`17:38:38.8`), `384` (`17:38:44.5`), `386` (`17:38:50.1`), `400` (`17:38:55.8`), `401` (`17:39:01.5`), `415` (`17:39:07.2`), `452` (`17:39:26.9`), `461` (`17:39:32.5`), `477` (`17:39:38.3`), `480` (`17:39:43.9`), `498` (`17:39:50.1`).
  - Exits cleanly (`exitStatus=0`, NOT SIGSEGV): `L19600: launchservicesd[42:1378] [cas] ADDING: App:"Control Center" ... pid:191 ... exitStatus=0`, `L23144` (`pid:309 exitStatus=0`), `L24450` (`pid:314 exitStatus=0`).
  - Every launch prints the exact same failing sequence right before exiting:
    - `L17052` (`17×`): `[DisplayMode] -[MPDisplay bucketizeDisplayModes] -- Failed to find enough (0 of 4) valid modes.`
    - `L23109` (`15×`): `[display] [1] get brightness failed` & `[display] [1] get preset brightness lock failed`
    - `L19578–L19586` (`9×` per launch = `153×`): `CMIO_DAL_PlugIn.cpp:260:ObjectSetPropertyData Error: 1852797029`
    - `L16965` (`96×`): `NSCocoaErrorDomain Code=4099` + `SLDServiceCenter` (`67×`) + `low-battery` (`17×`) + `MobileTimer` (`17×`) + `VoiceShortcutClient` (`17×`) + `SCContentSharingSessionManager` (`17×`).
  - Note: `f44b` also had `11` CC PIDs (`20` `exitStatus` lines), so this is a **pre-existing** Ventura `aqua-final` bug worsened by longer runtime / CMIO loading.
- **Fix:** Capture `ControlCenter` stdout/stderr (or `log stream --predicate 'process == "ControlCenter"'`) via `sweetd` to pinpoint the exact trigger of `exit(0)`. High-probability culprits: missing `com.apple.controlcenter` / `WindowManager` display brightness property (returning error on `1080×2400` panel) or `aqua-final` missing `DisplayServices` / `corebrightnessd` / `usernotifications` Mach services causing CC to self-exit after failed handshake. Also fix P1-2 (`CMIO_DAL_PlugIn Error 1852797029`) to cut CC's DAL error burst immediately.

### P0-4. Deterministic 1-Hour (`3600 s`) Wi-Fi + Modem Kill Switch (`vayu_wifi_persist=1` Not Integrated)
- **Evidence:** `mac13_f45_cmdline.txt` still has `vayu_modem=3 vayu_modem_listen=3600 vayu_modem_keep_wifi=1` and **no** `vayu_wifi_persist=1` (and `mac-f12/tree/bsd/dev/vayu_modem.c` is unpatched from Nov 24). Also note `vayu_modem_fw_wait` is absent from `mac13_f45_cmdline.txt` (and ignored by unpatched `vayu_modem.c`).
- **Impact:** After 1 hour of healthy uptime, `step_link()` exits the finite `3600 s` loop with `modem_fatal == false`, unconditionally calling `vayu_wifi_stop()`, `vayu_qrtr_detach()`, `vayu_glink_down()`, and `vayu_pas_stop()` — killing `en0` and `awdl0` for the rest of the boot (exact root cause proved in [`f46_04_mac13_wifi_persist/REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_04_mac13_wifi_persist/REPORT.md)).
- **Fix:** Apply `f46_04_mac13_wifi_persist/apply_f46_04_mac13_wifi_persist.py` to `mac-f12/tree` and add `vayu_wifi_persist=1` (and `vayu_modem_fw_wait=30`) to cmdline.

### P0-5. Kernel Build Broken in `mac-f12/tree` (`Private.symbolset` Export Error)
- **Evidence:** `build:/mnt/rb3/hakios-spill/f45-work/build-mac13-f45.log` tail:
  - `make[4]: *** [.../config/Private.symbolset] Error 1` — `exported name not in import list:` for `IOUnifiedAddressTranslator::*`, `OSAction_IOUserClient_KernelCompletion::*`, `_pmap_cs_configuration`, `_pmap_iommu_*`, `_sart_get_desc`, `_t6000dart_*`, `_t8020dart_*`, `_t8110dart_*`, `_uat_get_desc`.
- **Note:** `mac13-f45-probe.img` booted a previously-built kernel (which is why `vayu_bt_hb_fix` code exists in `mac-f12/tree/iokit/Kernel/vayu.bt.dt.cpp` while `build-mac13-f45.log` failed during `config_all_bootstrap`). Clean up `Private.symbolset` / rebuild path before attempting `f46` kernel builds so `f46_04` and `vayu_venus` actually compile into the shipped kernel!

---

## P1 — High-Priority Subsystem Bugs & Regressions

### P1-1. `Missing executable detected. Job: 'com.hakios.wifi-native' Executable: '/Library/HakiOS/bin/vayu-wifi-up'`
- **Log quote (`L1922`):**
  `com.apple.xpc.launchd|2026-11-22 17:36:32.904136 (system/com.hakios.wifi-native [31]) <Error>: Missing executable detected. Job: 'com.hakios.wifi-native' Executable: '/Library/HakiOS/bin/vayu-wifi-up'`
- **Root cause:** A **stale** `com.hakios.wifi-native.plist` pointing at `/Library/HakiOS/bin/vayu-wifi-up` is still baked into the Data volume / profile (note: no *source* plist in `f45-work` or `f10-mac-ul-f45` references `/Library/HakiOS/bin/vayu-wifi-up` — current plists all point to `/redwood/bin/vayu-wifi-up`, and `pack_mac13_f45.py:468` overlaid `com.hakios.wifi-up.plist` which **did** run and succeed: `L1835` `vayu-wifi-up(46)` → `L1921` → `L3068` → `L4940` `native systemkeychain -C -f rc=0` → `L18853` `set en0 IFF_UP` → `L21025` `done (en0 ready)`!).
- **Launchd audit:** This is the **ONLY** `Missing executable` job in all `43,621` lines of `mac13_f45_5140.log`!
- **Other `launchd` warnings/errors (`8` total):**
  - `L1540` (`1×`): `assertion failed: 22F66: launchd + 332612 ...`
  - `L1541` (`1×`): `Failed to set kern.osproductversioncompat: 2 - No such file or directory`
  - `L1583` (`1×`): `fsctl(APFSIOC_GET_DEV_BY_ROLE) error: 2`
  - `L1584` (`2×`): `Unable to get apfsprebootuuid`
  - `L1585` (`2×`): `Unable to get bootuuid. Giving up`
- **Fix:** Remove the stale `com.hakios.wifi-native.plist` from `/Library/LaunchDaemons` (or replace it with `/redwood/bin/vayu-wifi-up` and remove the duplicate `com.hakios.wifi-up.plist` so only **one** job runs `vayu-wifi-up`).

### P1-2. `HakiosCamera.plugin` Returns `kCMIOHardwareIllegalOperationError` (`1852797029` = `'nope'`) `153×`
- **Log quotes:** `L19578–L19586`, `L23115–L23123` (`9×` per `ControlCenter` launch, `153×` total vs `9×` in `f44b`!).
- **Source proof:** `build:/mnt/rb3/hakios-spill/f45-work/f45_04_mac13_camera/vayu_mac_cmio_bridge.c:1335-1375` — `vayu_cmio_object_set_data()` only handles `DeviceMaster`, `FormatDescription`, and `FrameRate`, returning **`kCMIOHardwareIllegalOperationError` (`'nope'` = `1852797029`)** for everything else (e.g., `kCMIOObjectPropertyListenerAdded`, `kCMIODevicePropertyExcludeNonDALAccess`, `kCMIODevicePropertyHogMode`, `kCMIOHardwarePropertyAllowScreenCaptureDevices`).
- **Also verify end-to-end app enumeration:** `HakiosCamera.plugin` **was** union-mounted cleanly (`L1480–L1481`), and `mac13_cam_photo` **worked** (`960×540` JFIF, `91,663 B`, mean `52.61`, `100%` nonzero!). However, there is **no** live log proof of Photo Booth / QuickTime / Firefox WebRTC opening a stream from `HakiosCamera.plugin` (`vayu_mac_cmio_bridge.c` didn't emit any probe/open/frame log).
- **Fix:**
  1. In `vayu_cmio_object_set_data()` (and matching `IsPropertySettable`), log unknown `mSelector` FourCC once (rate-limited) and properly handle read-only vs optional CMIO selectors (`kCMIOHardwareUnknownPropertyError` when absent, `kCMIOHardwareNoError` for benign notifications/no-ops like `ExcludeNonDALAccess`/`AllowScreenCaptureDevices` if appropriate).
  2. Add a live `AVCaptureDevice` / QuickTime / Firefox WebRTC enumeration test via `sweetd` on the next probe (checking `kTCCServiceCamera` prompt behavior).

### P1-3. `com.apple.cmio.registerassistantservice[63]` Spam: `254×` `CLIENT_NOT_SANDBOXED`
- **Log quotes (`1,225` total lines — #6 loudest process in entire log!):**
  - `L3580` (`254×`): `containermanagerd[84:657] command=35, client=<com.apple.cmio.registerassistantservice, u=<0/0/0/2/0>, uid=0, pid=63, sandboxed=0`
  - `L3581` (`254×`): `container_acquire_sandbox_extension: error = ((container_error_t)89) CLIENT_NOT_SANDBOXED`
  - `L3582` (`254×`): `RegisterAssistantService.m:502:-[RegisterAssistantConnection userDefaults] [54] could not get container sandbox`
  - `L3524` (`1×`): `RegisterAssistantService.m:1130 ... launchdJobsForSystemExtensions: Failed to fetch`
  - `L3528` (`1×`): `Canceling event publisher for com.apple.cmio.registerassistantservice.system-extensions.matching`
- **Root cause:** `f45_04_mac13_camera/com.apple.cmio.registerassistantservice.plist` launches the daemon unsandboxed (expected on XNU without full Seatbelt containerization), and every client connection hits `userDefaults` container lookup and logs 3 lines.
- **Fix:** Check if `com.apple.cmio.registerassistantservice` needs `UserName`/`GroupName` `_cmiodalassistants` (`uid=262`) or its stock macOS `OSLaunchdDomain` / `ProcessType` plist keys, and avoid unnecessary repeated `ControlCenter` reconnects (fixing P0-3 eliminates ~`17×` of this storm).

### P1-4. Keychain / `systemkeychaincheck.socket` / `accountsd` `-25291` / Clock-Skew `trustd`
- `systemkeychain -C -f rc=0` (`L4940`) **did** succeed!
- **Remaining Keychain / Trust defects:**
  - `accountsd[186]` (`28×`, `L13743–L13744`): `Error Domain=com.apple.accounts Code=12 "Unable to fetch credential from keychain (-25291)"` (`errSecNotAvailable`).
  - `appstoreagent[230]` (`L15276`): `ASDErrorDomain Code=523 "Keychain failed to return value (error -25291)"`.
  - `trustd[82]`, `locationd[44]`, `callservicesd[237]` (`9×`, `L6732`, `L8091`, `L17517`): `Can not connect to /var/run/systemkeychaincheck.socket: No such file or directory`.
  - `trustd[82:628]` (`2×`, `L3464`): `could not create path: /var/empty/Library/Keychains/D830CCA5-... (Permission denied)`.
  - `trustd[147:911]` (`L6568`): `Failed to read from permanent storage at 'file:///var/db/locationd/Library/Keychains/...'`.
  - `mDNSResponder[149:935]` (`L7370–L7372`): `mDNSKeychainGetSecrets ... error_code is -2` / `SetDomainSecrets failed error -5`.
  - `trustd` TLS clock skew (`L43597–L43602`, `L15438–L15442`): `SCT is in the future: 1797287069511 > 1795397990000` (Nov 22, 2026 `epoch=1795397787` is ~21.8 days behind the SCT timestamp Dec 14, 2026!) + `NSOSStatusErrorDomain Code=-67818 "ocsp2.apple.com certificate is expired"`.
- **Fix:**
  1. Set boot `epoch=` to the real build/host UTC timestamp (or sync via SNTP once `en0`/`en2` is up) to eliminate `SCT is in the future` and expired OCSP certs.
  2. Overlay `com.apple.systemkeychaincheck.plist` in `aqua-final` (or create `/var/run/systemkeychaincheck.socket`) and pre-create `/var/db/locationd/Library/Keychains/` so `trustd`/`locationd`/`callservicesd` stop failing.
  3. Investigate `securityd[43]` Data Protection / login keychain seeding (`-25291`) for `accountsd` and `appstoreagent`.

### P1-5. `desktoppicture.db` & `launchpad/db` Open Errors (`UserAccountUpdater[157]`)
- **Log quotes (`L9019–L9024`):**
  - `open(/System/Volumes/Data/Users/vayu/Library/Application Support/Dock/desktoppicture.db) - Undefined error: 0`
  - `open(/System/Volumes/Data/private/var/folders/wp/80cp11sngrzc5ttg70xn1rkc0000gn/0/com.apple.dock.launchpad/db/db) - Undefined error: 0`
- **Note:** `vayu-wifi-up` runs `ensure_user_pref_dirs()` (`L3068`, `17:36:33.928`), well *before* `UserAccountUpdater[157]` (`17:36:54.517`) — so this is likely ownership (`root:wheel` vs `vayu:staff` `501:20`) or missing `0700`/`0755` parent permissions when `vayu-wifi-up` ran `mkdir` as `root`, causing SQLite's `open()` to report `(0)`.
- **Fix:** In `vayu_wifi_up_mac13.c`, `chown` created `/Users/<name>/Library/Application Support` and `.../Dock` to the user's `st_uid:st_gid` (not `root:wheel`!).

### P1-6. `vayu-wifi` RSN/PMK Not Configured (`W25 S0 pmk: ERROR not set`)
- **Log quote (`L18580`):** `vayu-wifi: W25 S0 pmk: ERROR not set (vayu_wifi_pmk_file=1 needed for RSN)` and `L18856: vayu-wifi-up: no on-device wifi.conf/PMK found; leaving join to UI/wifi_ctl_macos`.
- **Fix:** Expected when no on-device `wifi.conf`/PMK is provisioned (keep secrets strictly off git/logs); add `vayu_wifi_pmk_file=1` only when using on-device RSN join.

---

## P2 — Noise, Performance, Readiness & Budget Audit

### P2-1. Top Log Noise & Non-Fatal Daemon Errors
| Count | Process | Message / Root Cause |
|---:|---|---|
| `749×` | `cfprefsd[55/155]` | `Couldn't open parent path due to [2: No such file or directory]` (`L1806`, `L9013–L9021`) — missing user/system prefs parent dirs. |
| `498×` | `opendirectoryd[41]` | `249×` `query values were invalid for 'dsAttrTypeStandard:EMailAddress'` + `249×` `AltSecurityIdentities` (`L2909–L2910`). |
| `159×` | `diskarbitrationd[38]` | `unable to copy disk description ... (status code 0xF8DA0003)` on bindfs/union mounts (`/dev//redwood/share/cmio-dal`, `/dev//redwood/share/macos-jobs/cmio-assist/LaunchDaemons`, `/System/Volumes/Preboot`, `/dev/disk2s1`). |
| `56×` | `AirPlayXPCHelper[54]` | `### Get paired peers failed: NSXPCConnectionInvalid` (`L2844`, `L39977`). |
| `32×` / `20×` | `callservicesd` / `fileproviderd` | `Connection Invalid for service com.apple.apsd` (`L19589`, `L16239`) — `apsd` omitted in `aqua-final`. |
| `18×` | `iconservicesagent[203]` | `Failed to render 324 pixels because a CIKernel's ROI function did not allow tiling` (`L16328–L16329`). |
| `14×` / `7×` | `configd[34]` | `Failed to open NECP session fd: [13] Permission denied` (`L3075–L3079`) → `AgentController could not be initialized`. |
| `171×` | `powerd[35]` | `[batteryhealth] Persistent storage missing!` (`L2291`), `Seed change detected: 5166 5166` (`42×`, `L2300`). |
| `1×` | `coreaudiod[107]` | `[audio_dsp_manager] unable to load system configuration` (`L5546`). CoreAudio HAL itself **loaded cleanly** (`L5487`: `hakios-audio: vayu_audio_swap_lr=2`). |
| `1×` | `com.apple.dock.extra[239]` | `No Metal renderer available` / `Unable to create basic Accelerated OpenGL renderer` (`L20274–L20282`) — not in `macos_metal_clients=` allowlist (harmless or add if Dock extras need Metal). |
| `1×` | `VTDecoderXPCService[201]` | `No error handler for XPC error: Connection invalid` (`L12999`). |

### P2-2. GPU / Metal Performance & `MiniIOMobileFramebuffer`
- `GPU is not done with surface X after 12 ms; shown as it is`: **`176×`**
- `given to the GPU again while it was copied`: **`26×`**
- `specialise:` taking `> 1000 ms`: **`16×`** (up to `5739 ms` for `fixed_vert_lpf_gen+fixed_frag_lpf_cpf`, `4029 ms` for `fixed_vert_lpf_spc+fixed_frag_lpf_cpf` — `L21474`, `L43616`).
- Because `metal_cc=255` was dead (P0-1), null-sample folding (`0x01`), dead-scratch drop (`0x02`), scratch-SSA (`0x04`), and compute wave128 (`0x20`) were **all OFF**! Re-measure stalls and `specialise:` times after fixing P0-1.
- Kernel Adreno IRQ healthy: `L39966` (`225/225` `CACHE_FLUSH_TS`, `0` stalls, `0` restarts, `71` frames/s peak!).

### P2-3. Subsystems Verified Healthy (or Ready)
- **CoreAudio HAL (`HakiosAudio`):** Healthy (`L736–L742`, `L5487`: stereo `macos_audio_full=1`, DVC `55/52`, `vayu_audio_swap_lr=2`, `vayu-jack` `225` lines).
- **Touch / Trackpad (`VayuTouchPointer`):** Healthy (`L1373`: `virtual trackpad ON (natural=1 pinch_keys=1 rot=90)`, `L94`: `macos_btn_chords=1`).
- **Camera hardware & `mac13_cam_photo`:** Healthy (`L39963–L40019`: IMX582 ID `0x582` match, `410+111` writes acked, SMMU `fsr=0`, PM8150L torch on/off; `mac13_f45_rear_flash.jpg` is valid `960×540` JFIF, `91,663 B`, mean `52.61`, `max=255`, `100.0%` nonzero).
- **Wi-Fi / AWDL / AirDrop (at boot):** `en0` attached & `IFF_UP` (`L18853`, `L21025`), `awdl0` attached with `airdrop_hb=on` (`L19670–L19671`), `vayu-usbnet` up (`2` USB resets during boot, `39` dropped frames out of `1680` in / `2743` out). *Long-run blocked by P0-4!*
- **Venus VPU5 opt-in readiness:** `mac-f12/tree/bsd/dev/vayu_venus.c` is present (SM8150 HFI 4xx, opt-in behind `vayu_venus`), **not** enabled in `mac13_f45_cmdline.txt` (0 kernel hits). Keep off until P0-5 (`Private.symbolset`) is fixed and `vayu_venus` is smoke-tested in RAM-probe.
- **Battery / Thermals / Charging:** `SOC: 83% -> 82%`, `V=4205 mV`, `vayu-chg: input limit 900 mA`, `T_hottest: 63.8–75.7 °C` (`268` lines at `temperature level 1`, `0` at `level 2`). No `sleep/wake` (`DarkWake`) regressions; `powerd` ran cleanly aside from `batteryhealth` persistence noise.
- **`vayu_ir=1` / `vayu_mac_f42=1`:** Present in cmdline, `0` log lines (silent/unused in this capture).

### P2-4. Cmdline & Slot Size Budgets (Safety Check)
- **Cmdline:** `3,417 B` (`mac13_f45_cmdline.txt`) + `355 B` loader prefix = **`3,772 / 4,095 B`** (`178 B` below the `3,950 B` safety cap, `323 B` below hard `4,095 B`). Adding `vayu_wifi_persist=1 vayu_modem_fw_wait=30` costs only `40 B` (`3,812 / 4,095 B`).
- **Slot (`hkboot-macos-f45.slot`):** `61,677,568 B` = **`15,058` 4K blocks** (`1` header + `15,057` payload blocks), ending at `LBA 3685074 < 3686399` (`HKLAYOUT_LBA`).
  - **Margin:** **`1,325` 4K blocks (`5.18 MiB`)** free before `sda35@3686399`!
  - **Note:** `flash_f45_verified.log` reports `15058/16383 x 4K` (total including header), which is exact since `3670016 + 1 + 16382 = 3686399` (`16383` total blocks = `1` header + `16382` payload max). Never exceed `16,383` total / `16,382` payload blocks!

---

## Recommended Next-Wave Fix Order (`mac13-f46`)

1. **[P0-1] Wire `metal_cc=` -> `setenv("HAKIOS_METAL_CC", ...)` in `HakiosMetalCA.m:3055`** + update `DEFAULT_METAL_BUNDLE` in `pack_mac13_f45.py:80` → fixes black wallpaper + activates all 8 T1/T3/T5/T6 GPU optimizations + re-harvest shaders.
2. **[P0-2] Fix `libbt_mac_kc.dylib` (`inject_bt_mac_kc_f45.m:557`)**: log first in ctor, move `SecKeychainSetUserInteractionAllowed(false)` out of dyld ctor (lazy once + safe), rebuild matching `f24` linker flags → stops 20× `bluetoothd` crash-loop and unlocks live testing of `f45_02` Bug #2/#3 (`vayu_bt_hb_fix=1`).
3. **[P0-5] Fix `mac-f12/tree` `Private.symbolset` build error** so `f46_04` and kernel changes actually build cleanly.
4. **[P0-4] Apply `f46_04_mac13_wifi_persist`** + add `vayu_wifi_persist=1 vayu_modem_fw_wait=30` → eliminates 1-hour Wi-Fi/AWDL kill switch.
5. **[P0-3] Trace & stop `ControlCenter` `5.7 s` `exit(0)` loop** (check `display brightness` / `MPDisplay` / missing `aqua-final` Mach services).
6. **[P1-1] Remove stale `com.hakios.wifi-native.plist`** referencing `/Library/HakiOS/bin/vayu-wifi-up` (keep single `/redwood/bin/vayu-wifi-up` job).
7. **[P1-2] Fix `vayu_mac_cmio_bridge.c:1335` `ObjectSetPropertyData`** (`'nope'` `1852797029` ×153) + run live `AVCaptureDevice`/Photo Booth/QuickTime/WebRTC enumeration probe.
8. **[P1-4 & P1-5] Fix `vayu_wifi_up_mac13.c` `chown` on `Application Support/Dock` (`desktoppicture.db`)**, set real UTC `epoch=`, and add `com.apple.systemkeychaincheck.plist` / `/var/db/locationd/Library/Keychains/`.

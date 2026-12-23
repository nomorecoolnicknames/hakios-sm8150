# Track F47-10: Deep Forensic Live Log Audit of All Three Fresh `f46` Boots (`i16-f46`, `i27-f46`, `mac13-f46`)

**Audit mode:** 100% read-only against `gunwest:/home/gun/vayu-claude/part4/f46-probe/` and local source trees in `/home/vlad/brawl2/`. Zero phone/adb/fastboot commands, zero Codex, zero secrets.

## 1. Audited Live Logs

| OS / Run | File on `gunwest` | Size | Lines | Consecutive Exact Dup Lines | Window / Notes |
| --- | --- | ---: | ---: | ---: | --- |
| **iOS 16.5 (`i16-f46` live2)** | `i16-f46-airdrop-live2/i16_f46_airdrop_live2_5140.log` | 2,667,292 B | 27,997 | 103 (0.4%) | AirDrop/Camera live run; ends in `vayu_cam_05x` storm |
| **iOS 16.5 (`i16-f46` coldboot)** | `i16-f46-coldboot/i16_f46_coldboot_5140.log` | 984,569 B | 10,185 | — | Coldboot verify (clean shutdown via `recovery` cmd) |
| **iOS 27 (`i27-f46` final)** | `i27-f46-final-run/i27_f46_final_5140.log` | 1,114,118 B | 14,320 | **4,806 (33.6%)** | `CommandLine 1023 of 1024 bytes`! |
| **macOS 13.4 (`mac13-f46`)** | `mac13-f46-run/mac13_f46_5140.log` | 8,616,164 B | 59,854 | 73 (0.1%) | `17:36:31.912` – `17:39:34.097` (182.2 s) |

---

## 2. Executive Summary — Biggest Hidden Non-Manual Bugs Discovered

1. **[P0 · macOS 13] `bluetoothd` 10 s crash-loop (16 PIDs, 15,170 lines = 25.3% of log):** Every single restart is fatal `reason=718` (`Scan stopped improperly with result 718 -- restart`) because `vayu-bt`'s `leinit` hook (`0x200c(0)` -> `0x2005` random addr -> `0x200b`) **never fired on the `tty` HCI transport** (only on iOS's `kctl` transport!). Without `0x2005`, `0x200b` uses `Own_Address_Type=0x01` (Random) and WCN3990 rejects `0x200c` (`enable=1`) with **HCI status `0x12` (Invalid HCI Command Parameters)**. Additionally, `mac13` lacks `vayu_bt_vsc_dup=16`.
2. **[P0 · macOS 13] `ControlCenter` 5.65 s crash-loop (17 PIDs):** After initial `pid=188` dies, `ControlCenter` respawns every ~5.65 s (`306, 312, 325, 327, 351, 353, 369, 382, 384, 397, 399, 412, 414, 427, 448, 472`), dying ~5.2 s after spawn right after `-[MPDisplay bucketizeDisplayModes] -- Failed to find enough (0 of 4) valid modes.`, `[display] [1] get brightness failed`, `[display] [1] get preset brightness lock failed`, and 96× `NSCocoaErrorDomain Code=4099`.
3. **[P0 · iOS 16.5] `com.apple.nfcd` 10.4 s crash-loop persists EVEN WITH `vayu_nfc_nodl_loop=1` (15 spawns, 15 throttles, 15× `exit(1)` in `live2`; 3× in `coldboot`):** Kernel log confirms `f46-15: vayu_nfc_nodl_loop=1` and `quiescing refusal logs` fired on `nfcd[259]`, AND userland `libnfcrestore` printed `active (park on DL refusal exit)` — yet **`parking nfcd` fired 0 times!** `nf_interpose_ioconnect_scalar` / `nf_interpose_exit` missed `nfcd`'s exit path (either `_exit()` vs `exit()`, `IOConnectCallMethod` vs `IOConnectCallScalarMethod`, or selector mismatch).
4. **[P0 · iOS 16.5] `vayu_cam_05x` tight infinite retry storm (`1,194` `RequestStreams single Wide` + `1,195` `MultipleOutputSupportEnabled yes` lines):** After initial `L5417`/`L5422`, lines `L24130–L27996` fire every **2 lines** nonstop — even mid-hardware bring-up (`imx582: up: ...` at `L27000–L27012`).
5. **[P0 · iOS 27] Severe syscall/trap log storm + 33.6% duplicate kernel lines + 1-byte cmdline margin:**
   - `TRAP host_self_trap(-29)(...) = 0xa03 -> 0x0`: **2,989 lines** (20.9% of log).
   - `SYS launchd[1] sendto(133) = 55` (`ENOBUFS`): **1,139 lines** (launchd log/IPC socket overflowing).
   - `SYS launchd[1] __mac_syscall(381) = 103`: **766 lines**.
   - **4,806 exact consecutive duplicate lines (33.6%)** from kernel printf double-output.
   - `CommandLine 1023 of 1024 bytes` — literally **1 byte** left before boot-args truncation!
6. **[P1 · iOS 16.5] `oslogfwd` CPU hog root cause (`59.3%` CPU + `diagnosticd` `41.8%` CPU):** Processed **7,881 live events** (`L26371`) with **`0 with a subsystem, 0 printed`**, plus fell back to scanning a **1.09 GB** diagnostics archive (540 `.tracev3` files + 237 MB `uuidtext` = **1.33 GB** total on disk) and suffered 1970→2026 epoch skew (`1798012459 s`).
7. **[P1 · macOS 13] Sustained 1.31 A (~5.5 W) battery drain & thermal throttling:** While USB SDP stayed capped at 500 mA, battery gauge current surged to **`-1312 mA`** (`4192 mV`), **`-1227 mA`** (`4203 mV`, with spurious **`battery=0`** flag flicker at read 241), and **`-1064 mA`** (`4229 mV`). Battery temp rose 32 °C → 36 °C in 182 s. `vayu-usbnet` dropped **344 frames** (~3.2%) after 2 resets and 1 suspend.
8. **[P1 · iOS 27] `irq watchdog` overruns (3×, 12.4–15.9 ms), `vayu-venus` failures, `bluetoothd` privilege denial, `COPYIO FAULT`s, missing Cryptex executables:**
   - 3× `irq watchdog` holding IRQs off `14,794 µs` (cpu 6), `15,878 µs` (cpu 4), `12,408 µs` (cpu 5) on handler `0xfffffff0075eec08` (`1 overrun line replaced`).
   - `vayu-venus: vt`: `FAILED FBD wait sid=0x5e551001` & `FAILED SESSION_INIT sid=0x5e551002`.
   - `SWEET Sandbox: bluetoothd privilege 1002 denied` (the **only** denial among all daemons).
   - 8× `SWEET COPYIO FAULT: ... type 3 code 0x6 result 1 map pgshift 14 voids -1`.
   - `Missing executable detected`: `/System/Cryptexes/App/usr/libexec/webinspectord` & `/System/Cryptexes/App/usr/libexec/webbookmarksd`.
   - `vayu-cell`: 68× `ICCID/IMSI` errors (3 / 37) and 68× `signal info error 74` (`-2147483648 dBm`).

---

## 3. Per-OS Forensic Tables

### 3.1 Crash-Looping & Respawning Daemons / Abnormal Exits

| OS | Service / Process | Spawns / Unique PIDs | Throttled | Exit / Failure Reason |
| --- | --- | ---: | ---: | --- |
| **i16 live2** | `user/501/com.apple.nfcd` | **15** | **15** | 15× `exited due to exit(1)` every ~10.4 s after `SetDownloadRequest(1) REFUSED` |
| **i16 live2** | `user/501/com.apple.aggregated` | 2 | 1 | `exited due to exit(1)` (`[84]`, L6718); `addaily` exited `0` |
| **i16 live2** | `com.apple.Maps.GeneralMapsWidget` | 2 | 0 | `exited due to SIGKILL \| sent by launchd[1]` (`pkd.133` removed extension) |
| **i16 live2** | `com.apple.datamigrator` / `WiFiCloudAssets` / `siri.embeddedspeech` / `extensionkitservice` / `CollectionsPoster` | 2 each | 0 | Normal/demand respawn (`datamigrator` `exit(0)`) |
| **i16 cold** | `user/501/com.apple.nfcd` | **3** | 1 | 3× `exited due to exit(1)` (`[35]`, `[161]`, `[265]`) |
| **i16 cold** | `user/501/com.apple.aggregated` | 2 | 0 | `exited due to exit(1)` (`[86]`, L8571) |
| **i27 final** | *(no launchd respawn lines logged — serial format uses `SYS`/`exec`)* | — | — | `exec xpcproxy`: 261×; `exec com.apple.datamigrator`, `BlueTool`, `SetStoreUpdateService`, `venus_vt_ctl`: 3× each |
| **mac13** | **`ControlCenter`** | **17 PIDs** | — | Restarts every ~5.65 s after `0 of 4 valid modes` + `get brightness failed` + `Code=4099` |
| **mac13** | **`bluetoothd`** | **16 PIDs** | — | 16/16 `Bluetooth error - restarting { reason=718 }` every ~10.0 s (`0x200c` status `0x12`) |
| **mac13** | `distnoted` | 7 PIDs | — | Per-user/session instances |
| **mac13** | `dirhelper` | 5 PIDs | — | Transient helper |
| **mac13** | `UserEventAgent` / `cfprefsd` / `trustd` / `containermanagerd` | 3 PIDs each | — | System + uid 501 + session |

### 3.2 Top Log Spammers (`>200` lines, normalized)

| OS | Count | % of Log | Pattern / Source |
| --- | ---: | ---: | --- |
| **i16 live2** | 1,329 | 4.7% | `ctshim: reply 0xX: sig "v24@?0@8@16" argc 2` |
| **i16 live2** | **1,195** | 4.3% | `hakios: camera: stream: MultipleOutputSupportEnabled yes` |
| **i16 live2** | **1,194** | 4.3% | `hakios: camera: vayu_cam_05x: RequestStreams single Wide (sensor 1)` (every 2 lines at end!) |
| **i16 live2** | 454 | 1.6% | `launchd\| <Warning>: kpersona_find_by_type() failed with ret -1 errno 3 - No such process` |
| **i16 live2** | 356 | 1.3% | `launchd\| (user/501) <Error>: Unable to find persona with type 6: 3 - No such process` |
| **i16 live2** | 313 (+95) | 1.5% | `ctshim: copyCarrierBundleValue[WithDefault]:... replied with (nil)` |
| **i16 cold** | 286 | 2.8% | `launchd\| <Warning>: kpersona_find_by_type() failed with ret -1 errno 3 - No such process` |
| **i16 cold** | 250 | 2.5% | `launchd\| (user/501) <Error>: Unable to find persona with type 6: 3 - No such process` |
| **i16 cold** | 207 | 2.0% | `ctshim: reply 0xX: sig "v24@?0@8@16" argc 2` |
| **i27 final** | **2,989** | **20.9%** | `TRAP host_self_trap(-29)(0xX, 0xX, 0xX, 0xX) = 0xa03 -> 0x0` |
| **i27 final** | **1,139** | 8.0% | `SYS launchd[1] sendto(133)(...) = 55` (`ENOBUFS`) |
| **i27 final** | **766** | 5.3% | `SYS launchd[1] __mac_syscall(381)(0x104b77ffa, 0x2d, ...) = 103` |
| **i27 final** | 261 | 1.8% | `exec xpcproxy` |
| **i27 final** | *(+68 ea)* | — | `vayu-cell` (`ICCID`/`IMSI` err 3/37, `signal info` err 74, `NOT REGISTERED`, `CS/PS detached`) |
| **mac13** | **15,170** | **25.3%** | **`bluetoothd` total lines** (1,121× `PowerManager power state is 2`, 215× `state is 1`, 256× `RBSRequestErrorDomain Code=3`, 144+141× `Power state changed`) |
| **mac13** | **7,622** | 12.7% | `tccd` total lines (614× `TCCAccessRequest`, 498× `REPLY_MSG`, 209× `kTCCServiceAddressBook`) |
| **mac13** | **4,085** | 6.8% | `opendirectoryd` total lines (397× `ODQueryCreateWithNode`, 249× invalid `EMailAddress`, 248× invalid `AltSecurityIdentities`) |
| **mac13** | **2,105** | 3.5% | `distnoted` total lines |
| **mac13** | **1,328** | 2.2% | `locationd` total lines |
| **mac13** | **1,158** | 1.9% | `com.apple.cmio.registerassistantservice` (240× `CLIENT_NOT_SANDBOXED`) |
| **mac13** | **866** | 1.4% | `cfprefsd` (862× `Couldn't open parent path due to [2: No such file or directory]`) |
| **mac13** | 501 | 0.8% | `thermal: vayu: rows: temperature level 0` (452×) + `level 1` (49×) |
| **mac13** | 232 | 0.4% | `containermanagerd` (`Expected to find at least one persona`) |

### 3.3 Thermal, Battery, Charger & USB Telemetry Across All 3 OSes

| Metric | `i16-f46` (`live2` / `cold`) | `i27-f46` (`final`) | `mac13-f46` |
| --- | --- | --- | --- |
| **Throttle policy** | 80 °C (L1), 90 °C (L2), −10 °C hyst, 3 s hold | 80 °C (L1), 90 °C (L2), −10 °C hyst, 3 s hold | **75 °C (L1)**, 85 °C (L2), −10 °C hyst, 3 s hold |
| **Initial hottest** | `cpu7-top` 47.6 °C (both) | `cpu7-top` 51.1 °C | `cpu7-top` 46.9 °C |
| **Peak hottest** | **83.0 °C** (`cpu6-top`, `live2`) / **81.1 °C** (`cold`) | **83.0 °C** (`cpu6-top`) | **79.9 °C** (`cpu7-bottom`) |
| **L0 → L1 trips** | **5×** (`live2`) / **3×** (`cold`) | **5×** (`cpu5-top`/`cpu6-top`) | **5×** (`cpu5-top`/`cpu7-top`/`cpu7-bottom`) |
| **Battery SOC / Voltage** | 100%, 4402 → 4313 → 4383 mV | 100%, 4400 → 4351 mV | 100%, 4401 → **4192** → 4203 → 4229 mV |
| **Gauge current (raw = drain)** | 77 → 520 → 100 mA (`live2`); 40 mA (`cold`) | 28 → 244 mA | 168 → **1,312** → **1,227** → **1,064 mA** (~5.5 W peak!) |
| **Battery temp (rradc)** | 32 → 33 °C | 34 °C (constant) | 32 → 34 → 35 → **36 °C** (+4 °C in 182 s) |
| **Charger state & ICL** | Plugged, full-on/taper/terminated; USB ICL 500 mA (AICL dipped 500 → **450 mA**) | Plugged, **not charging** (`terminated`, `action=-1`); ICL held 500 mA | Plugged, full-on (`charging=1`); SDP capped 500 mA (**>800 mA net discharge!**) |
| **Anomalies** | `action=7` → `action=3` normal | `xnuloader published no battery_shared_pa` (live fallback OK) | **`battery=0` glitch** at read 241 (`L38001`, 4203 mV, 1227 mA); `powerd` 37× `Seed change detected: 5166 5166` |
| **USB / `vayu-usbnet`** | `cold`: 2× `USB reset`, clean `recovery` exit | Clean (no drops logged) | 2× `USB reset`, 1× `suspend`, **344 dropped frames** (3,963 in / 6,878 out = **3.2% drop**) |
| **`irq watchdog`** | 0 hits | **3 hits** (`14,794`, `15,878`, `12,408 µs` on `0xfffffff0075eec08`, CPUs 6/4/5) | 0 hits |

### 3.4 User-Facing `failed lookup` / `Missing executable` / Sandbox / SMMU / TZ / FS Errors

| OS | Category | Count | Finding & Impact |
| --- | --- | ---: | --- |
| **i16** | `failed lookup` | 16/6/4+ | `com.apple.locationd.synchronous` (`searchpartyd`, `navd`, `mapspushd`, `contextstored`, `calaccessd`) & `com.apple.locationd.registration` (`passd`, `chronod`, `GeneralMapsWidget`, `wifid`, `bluetoothd`, `SpringBoard`) — breaks location-dependent widgets/FindMy/Maps |
| **i16** | `failed lookup` | 15+6+6+5+4+3 | `com.apple.mobileassetd.v2` (`nfcd`, `bluetoothd`, `axassetsd`, `triald`, `WiFiCloudAssets`, `corespeechd`, `suggestd`, `mediaserverd`, `seserviced`) — blocks asset/voice/Siri/NFC downloads |
| **i16** | `failed lookup` | 15 | `com.apple.nfcd.xpc.homed.uaevents` (`nfcd`) — HomeKit NFC events unavailable |
| **i16** | `failed lookup` | 5 / 4 | `com.apple.wifip2pd` / `com.apple.wifianalyticsd` (`wifid`) — AWDL/AirDrop P2P daemon missing in userland! |
| **i16** | `failed lookup` | 9 / 4 | `com.apple.kvsd` (`WeatherWidget`, `suggestd`, `CloudKeychainProxy`, `identityservicesd`) — iCloud KVS broken |
| **i16** | `failed activation` | 3+ | `com.apple.private.alloy.iratmanager-idswake`, `osintelligence.inactivity.notifications`, `Translate.CacheDeleteExtension` |
| **i16** | `vayu-cell-data` | multi | `errors 4294967295/4294967295` (`0xffffffff` uninitialized sentinel reported as error count) |
| **i16** | `TZ` / `SMMU` | OK | `vayu-fp-ta` TrustZone `ta_rc=0` (coldboot persisted all 4 `gpfile` blobs OK); `vayu-camera` SMMU `fsr 0, sgfsr 0`; `vayu-wifi` SMMU OK |
| **i27** | `Missing executable` | 2 | `/System/Cryptexes/App/usr/libexec/webinspectord` (`L7837`) & `/System/Cryptexes/App/usr/libexec/webbookmarksd` (`L8067`) — breaks Safari remote Web Inspector & bookmarks daemon |
| **i27** | `SWEET Sandbox` | **1 denied** | `bluetoothd privilege 1002 denied` (`L6996`) — blocks `bluetoothd` from `global-proc-info` / platform daemon privilege 1002 |
| **i27** | `SWEET COPYIO FAULT` | **8** | `type 3 code 0x6 result 1 map pgshift 14 voids -1` (first at `L9865` right after `cameracaptured` Metal pipeline link) |
| **i27** | Crypto / Keybag | 1 | `Failed to handle the new encryption key. Error 0xe00002d8` (`L9987`) |
| **i27** | `vayu-venus` (HW codec) | 2 fails | `FAILED FBD wait sid=0x5e551001` (`L13977`) & `FAILED SESSION_INIT sid=0x5e551002 dom=1 codec=0x2` (`L14236`), SMMU `fsr 0` |
| **i27** | `devfs` / HFS+ | 1 | `devfs: ufs_bk44: name slot allocation failed (Errno=17)` (`L713`); HFS+ clean (`set hardlink bit` only) |
| **i27** | `vayu-cell` | 68 ea | `ICCID`/`IMSI` `error 3` / `error 37` (empty strings), `signal info` `error 74` (`-2147483648 dBm`), `NOT REGISTERED` |
| **mac13** | `bluetoothd` socket | 25 | `Can not connect to /var/run/systemkeychaincheck.socket: No such file or directory` (despite `macos_syskc_init=1` in cmdline!) |
| **mac13** | `configd` | 7 | `Failed to open NECP session fd: [13] Permission denied` |
| **mac13** | `Finder` KVS | 1 | `BUG IN CLIENT OF KVS: Tried to access NSUbiquitousKeyValueStore without being able to mach-lookup com.apple.kvsd` |
| **mac13** | `cmio` / `containermanagerd` | 240 / 232 | `CLIENT_NOT_SANDBOXED` (`error 89`), `Expected to find at least one persona`, `isCaseSensitive called before createIfNecessaryWithError` (8×) |
| **mac13** | `cfprefsd` | 862 | `Couldn't open parent path due to [2: No such file or directory]` (missing prefs parent dirs) |
| **mac13** | `diskarbitrationd` | 4 | `unable to copy disk description, id = /dev/ufs_macos_data` |
| **mac13** | `AirPlayXPCHelper` | 124 | `NSXPCConnectionInvalid` (`Get paired peers failed`) |
| **mac13** | `WindowServer` | 86 | `CGLayerKit called back with no connection` + `ColorSyncUtilsUpdateDisplayProfiles ... NULL` (2×) + `Display:Config validation failed` (2×) |

*(No `SIGSEGV`, `SIGABRT`, `SIGILL`, `SIGBUS`, `SIGTRAP`, `panic()`, or `AMFI` kills occurred in any of the 4 audited logs.)*

---

## 4. Ranked Actionable Fixes for `f47` (with Exact Paths & Line Numbers)

1. **[P0 · macOS 13] Fix `bluetoothd` 16× `reason=718` crash-loop (`0x200c` status `0x12`):**
   - **Root cause:** `vayu-bt` `leinit` (`0x200c(0)` → `0x2005` random addr → `0x200b`) ran on iOS `kctl` (`i16_live2` `L10421–L10491`, status `0`) but **skipped macOS `tty` `0x200b`** (`mac13` `L14472–L14480`, status `0x12`). Also `vayu_bt_vsc_dup=16` is present on iOS 16 ([test_f46_12.c:95](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/test_f46_12.c#L95)) but missing from `mac13` ([test_f46_12.c:239-260](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/test_f46_12.c#L239-L260)).
   - **Fix:** Trigger the `leinit` sequence (`0x2005` static-random addr before `0x200b`) on the `tty` HCI path in `vayu-bt`, and add `vayu_bt_vsc_dup=16` to `mac13` boot-args. Immediately eliminates **15,170 log lines (25.3%)**, 16× restarts, and significant CPU/thermal/power load!
2. **[P0 · iOS 16.5] Fix `libnfcrestore.dylib` `nfcd` parking failure (15× `exit(1)` crash-loop):**
   - **Evidence:** `MiniAppleStockholm` fired `quiescing refusal logs` (`L259`), yet `libnfcrestore` never printed `parking nfcd`.
   - **Exact code:** [apply_f46_15_i16_fixes.py:865-912](file:///home/vlad/brawl2/f46-work/f46_15_i16_fp_nfcd_power/apply_f46_15_i16_fixes.py#L865-L912) & [vayu_i16_f46_15_logic.h:582-615](file:///home/vlad/brawl2/f46-work/f46_15_i16_fp_nfcd_power/vayu_i16_f46_15_logic.h#L582-L615). Only `IOConnectCallScalarMethod` (selector `1u`) and `exit()` are interposed.
   - **Fix:** Verify `kStockholmSetDownloadRequest` selector value in `MiniAppleStockholm.cpp` (`apply_f46_15_i16_fixes.py:598-619`), add interposers for `IOConnectCallMethod` and `_exit()` (plus log when `exit(status)` is called with `dl_refusals_total == 0` so we see why it bypassed the gate).
3. **[P0 · macOS 13] Root-cause & stop `ControlCenter` 17-PID crash-loop (every 5.65 s):**
   - **Evidence:** Every instance fails with `-[MPDisplay bucketizeDisplayModes] -- Failed to find enough (0 of 4) valid modes.`, `[display] [1] get brightness failed`, `[display] [1] get preset brightness lock failed`, and `NSCocoaErrorDomain Code=4099` (also check `WindowServer` `ColorSyncUtilsUpdateDisplayProfiles NULL` and `CGLayerKit called back with no connection`).
   - **Fix:** Publish ≥4 valid display modes / brightness service response in `MiniIOMobileFramebuffer` / `DisplayServices` shim for macOS 13 so `ControlCenter` stops respawning every 5.65 s and burning CPU/battery (major contributor to the **1.31 A** drain!).
4. **[P0 · iOS 16.5] Stop `vayu_cam_05x` tight `RequestStreams` retry storm (`1,194×` + `1,195×` lines):**
   - **Exact code:** [camera_device.c:1715](file:///home/vlad/brawl2/hackios-xnu-userland-vayu/userland/src/camera_device.c#L1715) (and `MultipleOutputSupportEnabled` at [camera_device.c:295](file:///home/vlad/brawl2/hackios-xnu-userland-vayu/userland/src/camera_device.c#L295)); patched by [apply_f46_09_i16_camera_05x.py](file:///home/vlad/brawl2/f46-work/f46_09_i16_camera_05x_pill/apply_f46_09_i16_camera_05x.py).
   - **Fix:** Deduplicate/guard `RequestStreams` when the requested sensor (`1`, IMX582) is already active/bringing up, and rate-limit the `vayu_cam_05x: RequestStreams single Wide` and `MultipleOutputSupportEnabled` logs. Investigate which client call triggers the 2-line loop during IMX582 bring-up (`L27000–L27012`).
5. **[P0 · iOS 27] Cut `i27` log storm (67.8% noise) & fix 1-byte `CommandLine` ceiling:**
   - **Exact code:**
     - `TRAP host_self_trap(-29)` (**2,989 lines**, 20.9%) and `SYS launchd[1] sendto(133) = 55 (ENOBUFS)` (**1,139 lines**) and `SYS launchd[1] __mac_syscall(381) = 103` (**766 lines**) — see [hakios.patch:265-293](file:///home/vlad/brawl2/hackios-xnu-kernel-vayu/xnu/hakios.patch#L265-L293) and [kern_minimac.c:5](file:///home/vlad/brawl2/hackios-xnu-kernel-vayu/xnu/files/bsd/kern/kern_minimac.c#L5).
     - Double-printing (**4,806 exact consecutive duplicates = 33.6%**!) — fix dual console/msgbuf emit path.
     - `CommandLine 1023 of 1024 bytes` — consolidate flags behind umbrella boot-arg (coordinate with Track F47-09).
6. **[P1 · iOS 16.5] Disable/throttle `oslogfwd` waste (`59.3%` CPU + `41.8%` `diagnosticd` CPU):**
   - **Evidence:** `L20055–L20060` + `L26371`: scanned 540 `.tracev3` files (**1.09 GB**) + 237 MB `uuidtext` and processed **7,881 live events** with **`0 with a subsystem, 0 printed`**.
   - **Fix:** Gate `oslogfwd` behind a diagnostic boot-arg (off by default on daily boot) or fix subsystem predicate matching & disable archive fallback scan. Also prune old `.tracev3` files (>1.3 GB wasted in `/private/var/db/diagnostics`).
7. **[P1 · iOS 27] Fix `bluetoothd privilege 1002 denied`, `irq watchdog` overruns, `vayu-venus` & Cryptex paths:**
   - Grant `bluetoothd` privilege `1002` in `SWEET Sandbox` policy (matches `rapportd`/`logd`/`audiomxd` under `vayu_apps27_fix=1`).
   - Symbolicate `0xfffffff0075eec08` (3× `irq watchdog` overruns: 12.4–15.9 ms on CPUs 4/5/6).
   - Coordinate `vayu-venus` `FBD wait` / `SESSION_INIT` failures with Track F47-01.
   - Symlink or check `/System/Cryptexes/App/usr/libexec/{webinspectord,webbookmarksd}` if Safari Web Inspector/bookmarks are needed.
8. **[P1 · macOS 13] Fix `powerd` 5166 storm, `battery=0` glitch, `cfprefsd` 862× ENOENT, `NECP` EPERM, `/var/run/systemkeychaincheck.socket`:**
   - Ensure `macos_syskc_init=1` creates `/var/run/systemkeychaincheck.socket` before `bluetoothd` starts (25× failures).
   - Debounce `vayu_battery_health=1` seed publication (stops 37× `Seed change detected: 5166 5166`) and filter transient `battery=0` gauge reads (`L38001`).
   - Pre-create missing preference parent dirs so `cfprefsd` stops 862× `ENOENT`.
   - Fix `vayu-usbnet` **344 dropped frames** (3.2%) under high serial/log load (reducing `bluetoothd`/`ControlCenter` spam will help immediately).
9. **[P2 · iOS 16.5] Silence `ctshim` & `launchd` persona spam + fix `vayu-cell-data` sentinel:**
   - Quiet `ctshim: reply ... sig "v24@?0@8@16" argc 2` (**1,329 lines**) and `copyCarrierBundleValue ... (nil)` (**408 lines**).
   - Investigate `kpersona_find_by_type()` / `Unable to find persona with type 6` (**810 lines** in `live2`, **536** in `cold`).
   - Fix `vayu-cell-data` formatting so `0xffffffff` prints `n/a` instead of `4294967295`.
   - Investigate `com.apple.wifip2pd` (AirDrop P2P) and `com.apple.aggregated` `exit(1)` (both `live2` and `cold`).

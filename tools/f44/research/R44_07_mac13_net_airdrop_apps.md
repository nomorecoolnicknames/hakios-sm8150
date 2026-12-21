# R44-07 — macOS 13.4 Wi-Fi, Bluetooth, AirDrop, Apps, System Daemons & Interactive Access Audit

**Source artifacts analyzed (read-only):**
- Live log: `gunwest:/home/gun/vayu-claude/part4/f43-probe/mac13-run/mac13_f43_5140.log` (`3,106,915 B`, `19,224` lines, Darwin 22.5.0 / macOS 13.4 `22F66`, kernel built `Mon Dec 21 00:26:03 UTC 2026`)
- Image packer & cmdline: `build:/mnt/rb3/hakios-spill/f43-work/pack_mac13_f43.py`, `build:/mnt/rb3/hakios-spill/f43-work/f43_09_mac13_aqua_fast/mac13_f43_cmdline.txt`
- Kernel tree: `build:/mnt/rb3/hakios-spill/mac-f12/tree/`
- Userland build & plists: `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/`

**Desktop status check:** Contrary to earlier concern from the small screenshots (`mac13_f43_270s.png` = `4,318 B`, `mac13_f43_330s.png` = `4,517 B`), **Aqua DID reach desktop check-in** near the end of the log: `Dock` (`L16919`), `Control Center` (`L16922`), and `SystemUIServer` (`L17056`) all checked in with `loginwindow[55]`, `Dock[495]` created space 1 (`540x1200`, `L17852`), and `vayu: gpu hw: DIAG` ended clean at `28/28` fences, `0` stalls, `0` restarts, `13` frames/s (`L19199`).

---

## 1. Wi-Fi (`en0`, `airportd`, `configd`, `mDNSResponder`, `trustd`)

### Key Correction: `ocsp2.g.aaplimg.com` resolved over USB `en2`, NOT Wi-Fi `en0`
- `mDNSResponder[105]` DNS traffic (`112` queries logged) used **`via any/0` to `10.11.0.1:53` on `en2`** (USB CDC-ECM `10.11.0.2/24`, default route via `10.11.0.1`, `L242–L244`, `L4871–L4912`, `L8852–L9303`).
- `en0` **never** got an IP address, **never** associated to an AP, and **never** carried DNS/HTTP traffic.

### What DOES work on Wi-Fi
- WCN3990 firmware `WLAN.HL.3.0.c2-00417-QCAHLSWMTPLZ-1` loaded cleanly (`bd_j20s.bin` 26,328 B, `FW_READY`, `WMI READY`, `L10103–L10408`).
- `en0` attached (`L10425`, `17:37:28.787`) and completed a full passive scan (`64 beacons, 43 unique BSSIDs, ch 1,2,3,4,5,6,8,9,10,11,36,44,48,52,157`, `L10664`, `17:37:31`).
- `configd[34]` recognized **both** `en0` (`L10443`, `L10485`: `store_changed: Wi-Fi interface detected (en0, en0)`) and `awdl0` (`L10673`) as `{type = IEEE80211, name(k) = "airport"}`.
- `init` successfully union-mounted `com.apple.airportd.plist` from `/macos/System/Volumes/Data/redwood/share/macos-jobs/wifi/LaunchDaemons` (`L1457–L1458`).

### What is BROKEN on Wi-Fi
1. **Leftover broken job `com.hakios.wifi-native`** (`L1917`):
   `launchd: Missing executable detected. Job: 'com.hakios.wifi-native' Executable: '/Library/HakiOS/bin/vayu-wifi-up'`
2. **`airportd` never ran** (`0` runtime log lines from `airportd`):
   - `com.apple.airportd.plist` is on-demand (`LaunchEvents` matches `IOProviderClass = IO80211Controller` + `MachServices` for `com.apple.airportd`, `com.apple.wifi-xpc`, `com.apple.private.corewifi-xpc`, etc., with NO `RunAtLoad`).
   - `en0` stayed `link down`, `configd[34:1150]` set **`SetInterfaceRank(en0) = Never (3)`** (`L10483`), and `locationd` reported `[GeneralCLX] WifiService, interface invalid` (`7x`).
   - In `mac13_f43_5140.log`, `HakiosWLAN` / `HakiosWLANAWDL` `IOLog` strings do **not** appear at all (even though `configd` saw IEEE80211 properties on `en0`/`awdl0`), and `HakiosWLAN::newUserClient()` (`mac-f12/tree/iokit/Kernel/hakios.wlan.cpp:312-320`) unconditionally returns `kIOReturnUnsupported`.
3. **`configd` errors (`58` error lines / `269` total):**
   - `Failed to open NECP session fd: [13] Permission denied` (`7x`, `L5150`) -> `Error occured while initializing AgentController: Failed to create a policy session`.
   - `networkd_privileged_check_mobile_asset_block_invoke received XPC_ERROR_CONNECTION_INVALID` (`3x`, `L10468`).
   - `networkd_privileged_run_probes_block_invoke received XPC_ERROR_CONNECTION_INVALID` (`3x`, `L10469`).
   - `CaptiveNetworkSupport.bundle`: `dlsym` cannot find `prime` / `prime_CaptiveNetworkSupport` (`L2305–L2306`).
4. **`mDNSResponder` (`1,193` error-matched lines / `1,574` total):**
   - `Penalizing server 10.11.0.1 for 60 seconds` (`31x`) / `Unpenalizing` (`29x`): host DNS server on `en2` returns `Refused` (`flags: 0x8185`) for `HTTPS` RRtype queries (`L8885`, `L9339`, `L9419`).
   - `Failed to send a 6 message to nehelper` (`L4920`) + `Create_Connection xpc: [Connection invalid]` / `SendDict_ToServer returning with errorcode[-3]` (`3x`).
5. **`trustd` (`234` err / `479` total):**
   - `Can not connect to /var/run/systemkeychaincheck.socket: No such file or directory` (`3x`).
   - `OCSPSingleResponse: thisUpdate more than 1:15 from now` (`14x`) — clock skew vs live OCSP responses (boot `epoch=1795397787`).
   - `failed to connect to server: Error Domain=NSOSStatusErrorDomain Code=-67818` (`13x`), `Failed to download ocsp response https://ocsp2.apple.com/...` (`9x`), `Leaf has invalid basic constraints` (`22x`).
   - `Entitlement com.apple.application-identifier=com.apple.geod is ignored because of invalid application signature` (`11x`).
   - `os_unix.c:46922: open(.../ocspcache.sqlite3) - Undefined error: 0` (`L4046`, `L7350`).

---

## 2. Bluetooth & AirDrop (`bluetoothd`, `sharingd`, `rapportd`, `awdl0`)

### P0 BUG: `bluetoothd` is in a deterministic 120-second crash-loop (`reason=3716`)
Every single `bluetoothd` instance dies ~120 seconds after launch:
- `PID 51`: `17:36:46.425` -> `17:38:48.265` (`121.8 s`, `L2881..L11054`)
- `PID 308`: `17:38:48.607` -> `17:40:48.857` (`120.2 s`, `L11069..L18483`)
- `PID 520`: `17:40:49.638` -> still starting at log end (`17:40:59.650`, `L18493..L18649`)

Exact smoking-gun log lines (`L18482–L18483`):
```
bluetoothd[308:1442] [Server.Core] [HeartBeatTimerFired] Missed heart beat notification from IOBluetoothFamily -- calling BT_RESTART(BT_MISSED_HEART_BEAT_NOTIFICATION)
bluetoothd[308:1442] [Stack.UNKNOWN] Bluetooth error - simulated -- build=release, reason=3716
```
Exact kernel root cause (`build:/mnt/rb3/hakios-spill/mac-f12/tree/iokit/Kernel/vayu.bt.dt.cpp:414-455`):
- `bluetoothd` opens `IOBluetoothHCIUserClient` type `0` (`L18602–L18604`), registers notification port `type 0x426c7554` (`'BluT'`) slot `0` (`L18605`), and starts `"IOBluetoothFamily's 30 seconds heart beat notification"` (`L18616`).
- `IOBluetoothHCIUserClient::registerNotificationPort()` (`vayu.bt.dt.cpp:423-424`) explicitly states: **`"Nothing is sent to it yet"`**. Because no heartbeat notification is ever sent, `bluetoothd` misses 4 heartbeats (120 s) and triggers `BT_RESTART(BT_MISSED_HEART_BEAT_NOTIFICATION)`.

### Secondary Bluetooth findings
- Hardware & H4 transport initialize cleanly: `crbtfw21.tlv` + `crnv21.bin` loaded (`L5540`), `vayu_bt_adv_bridge=1` armed (`L70`, `vayu_bt.c:7724-7730`), `macos_bt_kc=1` injected `/redwood/lib/libbt_mac_kc.dylib` (`kern_exec.c:5738-5741`) which rewrote `BT_HCI_TRANSPORT` to `/dev/cu.bluetooth,115200` (`L18493`).
- `bluetoothd` gets `local-mac-address` from `marconi-bt` (`L18506`) and sees `WiFi State: powerState-on, associated-Unassociated` (`L18542`).
- **Keychain & XPC failures (repeating on every 120 s restart):**
  - `_BTKCGetDataCopy returned -25300` (`9x`) + `failed to update keychain data for device Identity Root with result -25300. trying to add it now` (`L18649`).
  - `Can not connect to /var/run/systemkeychaincheck.socket: No such file or directory` (`3x`, `L18564`).
  - `readCloudMasterKeys res = -65004, 0` (`3x`) -> Cloud master keys / IRK unavailable.
  - `PurpleCoexManager XPC connection error: Connection invalid` (`3x`, `L18540`).
  - `XPCServiceConnection (com.apple.BTServer.le) invalidated for 0` (`3x`, `L18635`) and `Not a valid UID 0 for service com.apple.BTServer.cloudpairing` (`4x`).
  - `lsd`: `Failed to fetch app bundle unit: 0 for extension point: com.apple.private.CoreBluetoothUI.BTDevicePicker` (`2x`, `L4529`, `L13819`).
- **Discoverability / power state:** `bluetoothd` never stays alive past initialization long enough to prove sustained discoverability or pairing; `com.apple.BTServer.le` invalidates on UID 0 and `Identity Root` fails `-25300` right before the end of the log.

### AirDrop status: **NOT running**
- **`sharingd`**: `0` lines in `mac13_f43_5140.log`.
- **`rapportd`**: `0` lines in `mac13_f43_5140.log` (and `com.apple.CompanionLink` lookup failed `2x`!).
- **`wirelessproxd`**: `0` lines in `mac13_f43_5140.log`.
- **`awdl0`**: attached (`L10666–L10675`, MTU 1484, social ch 6) and `vayu_wifi_awdl.c:897` calls `(void)HakiosWLANAWDLStart("awdl0", awdl.mac)` (return value discarded!). **However**, `vayu_wifi_awdl.c` has **NO periodic PSF/MIF TX timer/thread** (zero `thread_call`, `kernel_thread`, `awdl_tx_psf`, or `awdl_tick` references — only `vayu_awdl_rx_data`). Without `sharingd`, `rapportd`, `wirelessproxd`, and periodic AWDL frames, AirDrop cannot discover or transfer.

---

## 3. Top Failing / Error-Spamming Daemons (`mac13_f43_5140.log`)

*(Note: zero `usertrap`/`EXC_`/`SIGSEGV`/`SIGABRT` lines occurred; the ONLY crash-looping daemon is `bluetoothd` via `BT_RESTART(reason=3716)`.)*

| Daemon | Err / Total | Root Error Pattern(s) |
|---|---:|---|
| `mDNSResponder` | 1193 / 1574 | `Penalizing server 10.11.0.1` (`31x`, `Refused` HTTPS RR), `nehelper` send fail (`L4920`) |
| `opendirectoryd` | 931 / 3488 | `query values were invalid for EMailAddress` (`248x`) / `AltSecurityIdentities` (`248x`), missing `/Library/Preferences/OpenDirectory/*.plist`, `ACLcheck denied` (`10x`), `getpwuid Not Found` (`10x`) |
| `diskarbitrationd` | 609 / 609 | `unable to create disk, id = (null)/disk1s*/disk2s*`, `unable to copy disk description ... 0xF8DA0003` (`disk2s1`, `Preboot?owner=0`) |
| `lsd` | 594 / 612 | Missing `com.apple.LaunchServices-4035-v2.csstore` (uid 0 & 501), missing `com.apple.LaunchServices.plist`, `LSStringLocalizer` English missing across bundles |
| `cfprefsd` | 398 / 400 | `Couldn't open parent path due to [2: No such file or directory]` (`396x`) |
| `locationd` | 255 / 1829 | `WifiService, interface invalid` (`7x`), `Daemon connection invalidated` (`5x`), missing `geod` container metadata |
| `trustd` | 234 / 479 | `thisUpdate > 1:15` clock skew (`14x`), OCSP `-67818` (`13x`), missing `systemkeychaincheck.socket` (`3x`), invalid `geod` signature (`11x`) |
| `powerd` | 175 / 215 | `Invalid battery data` / `Persistent storage missing!` / `Failed to read battery health data` (`53x` each) |
| `authd` | 139 / 415 | `credential: failed to get user uid -1` (`10x`), `authdb: open /var/db/auth.db (14) unable to open database file` |
| `launchservicesd` | 133 / 339 | `CLIENT: .../78 Need to lookup or create kLSDefaultSessionID` (`97x`), session mismatch (`100002` vs `100000`) |
| `com.apple.geod` | 78 / 128 | `com.apple.nsurlsessiond` invalidated (`12x`), MobileAsset XPC error (`4x`), HTTP error `-1202` (`4x`) |
| `AirPlayXPCHelper` | 74 / 75 | `Get paired peers failed: NSXPCConnectionInvalid` (`74x`), CoreMedia/BTAudioHAL MachServices absent |
| `configd` | 58 / 269 | `NECP session fd: [13] Permission denied` (`7x`), `networkd_privileged` XPC invalid (`6x`), `SetInterfaceRank(en0) = Never (3)` |
| `accountsd` | 58 / 65 | `Unable to fetch credential from keychain (-25291)` (`10x`), `SCPreferencesLock error 1003` (`8x`) |
| `loginwindow` | 57 / 654 | `com.apple.windowmanager.server` invalidated (`2x`), `universalaccessd` missing (`2x`), `ScreensharingLoginNotification BOOTSTRAP_UNKNOWN_SERVICE` (`1x`) |
| `sharedfilelistd` | 47 / 48 | `FavoriteItems` & `iCloudItems` failed to load; `ProjectsItems` updates with `(null)[498]` |
| `bluetoothd` | 44 / 414 | **120 s crash-loop `BT_MISSED_HEART_BEAT_NOTIFICATION` (`reason=3716`)**, `-25300` keychain (`9x`), missing `systemkeychaincheck.socket` (`3x`) |
| `SecurityAgent` | 38 / 78 | `windowmanager.server` invalidated (`9x`), `CFPasteboardRef` setup failures (`10x`), `CGSWindowShmemCreateWithPort failed on port 0` (`2x`) |
| `WindowManager` | 19 / 26 | File state load error (`Code=260`), XPC `Connection invalid` |
| `containermanagerd` | 14 / 19 | `sessdiag` shows `state = not running`, `isCaseSensitive` `ENOENT` (`2x`), missing `com.apple.geod` metadata |
| `Finder` | 13 / 14 | `com.apple.amp.devicediscoveryd` invalidated, missing `Users/vayu/Library/Mobile Documents`, `Metadata` invalid port |
| `activateSettings` | 12 / 12 | Trackpad palm/jitter properties return `-536870201` (`kIOReturnUnsupported`) |
| `languageassetd` / `fontd` | 11 / 8 | `MAXpcManager` invalid, `com.apple.FontWorker` missing (`2x`), read-only DB `PRAGMA journal_mode = WAL` |
| `amsaccountsd` | 17 / 54 | `com.apple.apsd` (`3x`), `com.apple.homed.xpc`, `com.apple.xpc.amsuniversallinks` missing |
| `iconservicesagent` | 6 / 8 | `Unable to create basic Accelerated OpenGL renderer` (`2x`), resets icon cache |

### Missing MachServices (NSCocoaErrorDomain `4099` / `lookup error 3`)
Top absent services (omitted from `macos_profile=aqua-final`):
`com.apple.nsurlsessiond` (`24x`), `com.apple.windowmanager.server` (`15x`), `com.apple.remindd` (`10x`), `com.apple.dmd.policy` (`10x`), `com.apple.trustdFileHelper` (`6x`), `com.apple.iconservices` (`6x`), `com.apple.CoreAuthentication.daemon` (`4x`), `com.apple.FontWorker` (`4x`), `com.apple.homed.xpc` (`4x`), `com.apple.apsd` (`3x`), `com.apple.backlightd` (`2x`), `com.apple.CompanionLink` (`2x`), `com.apple.amp.devicediscoveryd` (`2x`), `com.apple.mbbackgrounduseragent` (`2x`), `com.apple.xpc.amsuniversallinks` (`2x`), `com.apple.icloud.searchpartyuseragent.*` (`4x`), `universalaccessd` (`3x`), `nehelper` (`1x`), `com.apple.BTServer` / `BTServer.le` (`2x`), `com.apple.coremedia.endpoint*` (`5x`).

---

## 4. Interactive Debugging / Access (`sweetd`, SSH, VNC / Screen Sharing)

- **`sweetd` (TCP 5143 on `en2`) is NOT running on `mac13-f43`:**
  1. `mac13_f43_cmdline.txt` does **not** contain `sweetd=1` (`sweetd.c:470, 488` exits 0 immediately without it).
  2. `build-macos.sh` (`f10-mac/ul/userland/build-macos.sh`) does **not** stage `com.hakios.sweetd.plist` into `macos-jobs/` (only `cam`, `bio`, `wifi`, `bt`).
  3. `mac13_f43_5140.log` has `0` lines from `sweetd` (and `mac13-f42-probe.img` ramdisk has no `sweetd` string — the single `5143` hit at `0xa5cee4` is a numeric string `2156514318`).
- **SSH / `sshd`**: `0` lines in `mac13_f43_5140.log`, not included in `aqua-final`.
- **Screen Sharing / VNC**: `loginwindow[55]` reports `Failed GetScreensharingPort, returned error BOOTSTRAP_UNKNOWN_SERVICE` (`L12312`).
- **Active USB ports right now**: Only kernel TCP `5140` (live log) and TCP `5141` (command port: `ping`, `status`, `bcb`, `recovery`, `reboot`).

---

## 5. Prioritized Fix List (Exact `file:line` Targets)

| Priority | Issue | Exact Target & Fix |
|---:|---|---|
| **P0** | **No remote shell (`sweetd` 5143) on macOS 13.4** | Add `sweetd=1` to `f43_09_mac13_aqua_fast/mac13_f43_cmdline.txt`, stage `/redwood/bin/sweetd` + `/redwood/etc/sweetd.token` (chmod 0600, never in git) and `com.hakios.sweetd.plist` into `f10-mac/ul/userland/build-macos.sh` (under `macos-jobs/sweetd/LaunchDaemons/` or `aqua-final`) and mount in `f10-mac/ul/userland/src/macos_root.h:391-405`. Unlocks instant USB shell verification (`ps`, `ifconfig`, `launchctl`, `open Safari`, `mac13_cam_photo`). |
| **P0** | **`bluetoothd` 120 s crash-loop (`BT_MISSED_HEART_BEAT_NOTIFICATION`, `reason=3716`)** | In `mac-f12/tree/iokit/Kernel/vayu.bt.dt.cpp:414-455`, implement a periodic 15–20 s heartbeat Mach notification sent on `fNotifyPorts[slot]` when `fNotifyTypes[slot] == 0x426c7554` (`'BluT'`) (or confirm the `IOBluetoothFamily` heartbeat message payload via `macbuild`/disassembly of `bluetoothd`'s handler), and clean up the timer in `clientClose()`/`free()` (`:379, :397`). Also check `libbt_mac_kc.dylib` for `-25300` `Identity Root` keychain persistence. |
| **P1** | **Wi-Fi `en0` never connects; `airportd` never starts; broken `wifi-native` job** | 1) Remove stale `/Library/LaunchDaemons/com.hakios.wifi-native.plist` (referencing missing `/Library/HakiOS/bin/vayu-wifi-up`, `L1917`). 2) Add `RunAtLoad=true` or confirm `IO80211Controller` match event triggers `com.apple.airportd` (`f10-mac/ul/userland/com.apple.airportd.plist`). 3) Verify `HakiosWLANStart`/`HakiosWLANAWDLStart` actually fire and check `SetInterfaceRank(en0)` (`L10483`) once `en0` link comes up. 4) Check `vayu_wifi_net.c` + `hakios.apple80211.c` so macOS Control Center / System Settings Wi-Fi menu sees scan results (43 BSSIDs already found!) and joins via native UI. |
| **P1** | **AirDrop non-functional (`sharingd`, `rapportd`, `wirelessproxd`, AWDL TX missing)** | 1) Add `com.apple.sharingd`, `com.apple.rapportd` (`com.apple.CompanionLink`), and `com.apple.wirelessproxd` to `aqua-final` (or a new `airdrop` `macos-jobs` overlay gated by `vayu_mac_airdrop=1` in `macos_root.h:391`). 2) Add a periodic PSF/MIF TX timer/thread in `mac-f12/tree/bsd/dev/vayu_wifi_awdl.c` (and check the discarded return value of `HakiosWLANAWDLStart()` at `:897`). |
| **P2** | **Core `aqua-final` XPC gaps breaking Safari, Apps, Settings, AirPlay, Accounts** | Audit and selectively enable in `aqua-final`: `com.apple.nsurlsessiond` (fixes `geod`/`Safari`/background downloads), `com.apple.windowmanager.server` (`SecurityAgent`/`loginwindow`), `com.apple.FontWorker`, `com.apple.iconservices`, `com.apple.CoreAuthentication.daemon`, `com.apple.nehelper`, `com.apple.apsd`, `com.apple.universalaccessd`, and `systemkeychaincheck`. |
| **P2** | **Data-volume state & DB errors (`authd`, `cfprefsd`, `lsd`, `powerd`, `trustd`, `mDNSResponder`)** | Pre-create missing parent dirs (eliminates `396x` `cfprefsd ENOENT` and `lsd` missing `csstore` dirs), fix `/var/db/auth.db` permissions (`authd`), ensure `epoch` matches current wall-clock within 1 h (`trustd` OCSP `thisUpdate` errors), stub/persist battery health store (`powerd` `159x`), and handle `HTTPS` RRtype cleanly in `gunwest`'s DNS forwarder (eliminates `31x` `10.11.0.1` penalties). |
| **P3** | **Optional interactive polish** | Enable `com.openssh.sshd` (for direct SSH over `en2`/`en0`) and `com.apple.screensharing` (for VNC) behind opt-in boot-args if desired beyond `sweetd`; check `activateSettings` `-536870201` trackpad properties in `VayuTouchPointer.cpp`. |

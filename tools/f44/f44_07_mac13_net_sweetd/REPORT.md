# F44-07 — macOS 13.4 `sweetd` (TCP 5143) + Native Wi-Fi `en0` (`vayu-wifi-up`) + AirDrop `awdl0` + System Dirs

**Deliverable directory:** `/home/vlad/brawl2/f44-work/f44_07_mac13_net_sweetd/`  
**Live-tree safety:** Zero edits made to `build` live trees; all anchors verified read-only on `build` and patcher + builds tested exclusively on temporary copies in `/tmp` (cleaned up after verification).  
**Secrets policy:** Zero hardcoded Wi-Fi SSIDs, passphrases, PMKs, or `sweetd` tokens anywhere in code, plists, scripts, or tests.

---

## 1. Summary of Fixes

### 1.1 `sweetd` (TCP Port 5143 on USB `en2`) — Live on macOS 13.4 with Zero `gunwest` Changes
- **Verified `sweetd.c` compatibility:** `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/src/sweetd.c` already cross-compiles cleanly with zero edits to `arm64-apple-macos13.4` (`52 KB` Mach-O, `LC_BUILD_VERSION platform=macos minos=13.4`, `LC_CODE_SIGNATURE`).
- **Token & wire-protocol compatibility with `gunwest:~/vayu-claude/eyes/eyes.py`:**
  - `eyes.py:69-70` connects to `10.11.0.2:5143` using `SWEETD_TOKEN` (default `~/vayu-claude/b1repo/userland/sweetd.token`, 48-byte `0600` file on `gunwest`).
  - `sweetd.c:53-54,470,522` binds strictly to `en2` (`IP_BOUND_IF`), accepts `10.11.0.0/24` peers only, checks `sweetd=1` in `kern.bootargs`, reads `/redwood/etc/sweetd.token`, and speaks the exact `RUN <token> <timeout> <argc>\n` / `\n__SWEETD_END__ <status>\n` protocol.
  - Staging the existing `sweetd.token` (`0600`, never in git) at `resident:/redwood/etc/sweetd.token` and passing `sweetd=1` makes `eyes.sweet()` work on macOS 13.4 with **zero changes on `gunwest`**.
- **LaunchDaemon & `init` overlay:**
  - Added `com.hakios.sweetd.macos.plist` (`Label=com.hakios.sweetd`, `/redwood/bin/sweetd`, `KeepAlive.SuccessfulExit=false`, `LimitLoadToSessionType=System`).
  - Patched `src/macos_root.h` (`macos_subsystem_jobs()`) to add opt-in `{ "sweetd", "sweetd", ... , optional=1 }` and `in_image("/redwood/share/macos-jobs/...")` fallback so `resident`-staged overlays mount cleanly without touching `sda35`.

### 1.2 Native Wi-Fi `en0` (`vayu-wifi-up`) + `configd` Rank + `cfprefsd` / Metal Cache Dirs
- **Fixes R44-07 failures:**
  - Replaces the missing `/Library/HakiOS/bin/vayu-wifi-up` job (`com.hakios.wifi-native`) with standalone C11 binary `/redwood/bin/vayu-wifi-up` (`vayu_wifi_up_mac13.c`, `52 KB` signed `arm64-apple-macos13.4` Mach-O) + `com.hakios.wifi-native.macos.plist` (staged in `macos-jobs/wifi-up/LaunchDaemons/` so it overlays cleanly even when `sda35` already holds `macos-jobs/wifi/LaunchDaemons/`).
  - **System directories (stops 396× `cfprefsd ENOENT` & ensures writable Metal shader cache):**
    - `/private/var/db/hakios-metal-cache` (`01777`, explicit `chmod(01777)` for `_windowserver` UID 88)
    - `/private/var/tmp/hakios-metal-cache` (`01777`)
    - `/private/var/db/LaunchServices`, `/Library/Preferences/{,OpenDirectory,SystemConfiguration}`, `/private/var/hakios/wifi`, `/private/var/root/Library/Preferences/ByHost`
    - `/Users/<user>/Library/{Preferences/ByHost,Caches,Mobile Documents}` (preserving each user's home `uid:gid` via `chown` so UID 501 `cfprefsd` can write without `EACCES`).
  - **Zero-secret Wi-Fi bringup (`macos_wifi_native=1`):**
    - Waits for `en0`, sets `IFF_UP`, powers radio ON via Apple80211 ioctl (`SIOCSA80211`, verified 40 B `apple80211req` & 592 B `apple80211_assoc` with `offsetof(key) == 0x48`, `CIPHER_PMK=6`, `CIPHER_PASSPHRASE=10` matching `src/wifi_ctl_macos.c`).
    - Reads ONLY existing on-device config (`/private/var/hakios/wifi/wifi.conf`, `/Library/HakiOS/etc/wifi.conf`, `/redwood/etc/vayu-wifi/wifi.conf`, or `vayu_wifi_pmk_file=1` PMK file + SSID), wipes key material immediately via `vayu_wifi_up_secure_zero()`, and never logs secrets.
    - Fixes `configd` `SetInterfaceRank(en0) = Never (3)` and wakes on-demand `airportd` via bounded native macOS calls (`networksetup -detectnewhardware`, `-setnetworkserviceenabled Wi-Fi on`, `-getairportpower en0`, `addNetworkInterface -i en0` fallback, and `ipconfig set en0 DHCP` when associated without IPv4).

### 1.3 AirDrop `awdl0` (`mac-f12/tree/bsd/dev/vayu_wifi_awdl.c:897`)
- **Fixes discarded return value:** Captures `bool iokit_ok = HakiosWLANAWDLStart("awdl0", awdl.mac);`, stores `awdl.hb.iokit_published`, logs `iokit=ok|FAILED` and `airdrop_hb=on|off`, and exposes `iokit=%u hb=%u hbt=%u` in `kern.awdl_ctl`.
- **Opt-in periodic PSF/MIF presence heartbeat (`vayu_mac_airdrop=1`):**
  - Strictly gated behind `vayu_mac_airdrop != 0` (when `0`, zero timer is allocated or scheduled).
  - Driven by XNU `thread_call_t` (`220 ms` base cadence, master emits MIF every 4th tick / PSF otherwise), coordinated via `awdl.last_psf_ms` so it never double-TXs with `vayu_awdl_poll()`.
  - Generation-counter (`hb.gen`) protects against concurrent quiesce/restart races; exponential backoff (`220 -> 440 -> 880 -> 1760 -> 2000 ms` cap) prevents WMI queue flooding on transient TX errors.
  - Cleanly cancelled (`thread_call_cancel()` outside `awdl_lock`) on interface down (`SIOCSIFFLAGS`), `vayu_awdl_iface_delete()`, `vayu_awdl_stop()`, `vayu_awdl_reset()`, and `kern.awdl_ctl "down"`.
  - Synchronizes `awdl.ops` teardown under `awdl_mgmt_lock` to eliminate use-after-NULL races in `awdl_mgmt_tx()`.

---

## 2. Deliverables

| File | Purpose |
|---|---|
| `vayu_mac13_net_sweetd_f44_logic.h` | Pure C11 shared logic (`KERNEL` + userspace `-Wpedantic` clean): AWDL heartbeat state machine, zero-secret `wifi.conf`/PMK/boot-arg parsers, `sweetd` compatibility helpers |
| `apply_f44_07_mac_net_sweetd.py` | Brace-checked, 2-pass idempotent patcher for `vayu_wifi_awdl.c`, `macos_root.h`, and `build-macos.sh` |
| `vayu_wifi_up_mac13.c` | Standalone C11 macOS 13.4 `/redwood/bin/vayu-wifi-up` helper (zero secrets) |
| `com.hakios.sweetd.macos.plist` | macOS 13.4 LaunchDaemon for `/redwood/bin/sweetd` (`sweetd=1`) |
| `com.hakios.wifi-native.macos.plist` | macOS 13.4 LaunchDaemon for `/redwood/bin/vayu-wifi-up` (`macos_wifi_native=1`) |
| `build_f44_07_mac_tools.sh` | `build` VM compile + Mach-O verification + plist + host ASan/UBSan test runner |
| `test_f44_07.c` | Host C11 ASan+UBSan unit & sandbox test suite |
| `REPORT.md` | This report |

---

## 3. Verification Results

All verifications executed on `build` inside a temporary `/tmp/f44_07_verify/` sandbox (removed after run):

| Check | Result |
|---|---|
| `apply_f44_07_mac_net_sweetd.py` Pass 1 + Pass 2 idempotency (SHA-256 identical) + brace balance | **PASS** (`vayu_wifi_awdl.c` +4742 B, `macos_root.h` +432 B, `build-macos.sh` +731 B) |
| `bash -n build-macos.sh` after patch | **PASS** |
| `plistlib.load()` validation (`com.hakios.sweetd.macos.plist`, `com.hakios.wifi-native.macos.plist`) | **PASS** |
| `test_f44_07.c` (`clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined`) | **PASS: 105 / 105 (0 failures)** |
| `vayu_mac13_net_sweetd_f44_logic.h` `-Wpedantic -Werror` (userspace + `-DKERNEL`) | **PASS** |
| macOS 13.4 `arm64` cross-compile (`xnu-clang`, `MacOSX13.3.sdk`) | **PASS**: `sweetd` (52 KB) & `vayu-wifi-up` (52 KB) — both `platform macos`, `minos 13.4`, `LC_CODE_SIGNATURE` |

---

## 4. Integration Boot-Args & Packing Notes

- Add **`sweetd=1`** to `mac13_f44` cmdline and stage existing `sweetd.token` (`chmod 0600`, from operator/packer env, NEVER committed) at `resident:/redwood/etc/sweetd.token`.
- Keep existing **`macos_wifi_native=1 vayu_wifi_awdl=1 vayu_mac_airdrop=1`** in cmdline to activate `vayu-wifi-up` + `airportd` + `awdl0` periodic presence heartbeat.
- Stage `/redwood/bin/{sweetd,vayu-wifi-up}` and `/redwood/share/macos-jobs/{sweetd,wifi-up}/LaunchDaemons/*.plist` in `resident` (`md0`) alongside rebuilt `sbin/launchd` (`init.c` + patched `macos_root.h`) and kernel (`vayu_wifi_awdl.c`).

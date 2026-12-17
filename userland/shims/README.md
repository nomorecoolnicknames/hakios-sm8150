# Vayu Userland Shims

Standalone userland shims for POCO X3 Pro (`vayu`, SM8150):

- **`vayu_libprefs27.m` + `vayu_prefs27_logic.h`** — iOS 27 (`24A446`) `Preferences` / `AboutSettings` shim (`vayu_about27_fix=1`). Prevents the `NSRangeException` on empty `subscriptionContexts[0]` in non-cellular / early-bringup mode so `Settings -> General -> About` renders cleanly.
- **`inject_bt_mac_kc.m`** — macOS 13.4 (`22F66`) `bluetoothd` keychain fallback shim (`macos_bt_kc=1`). Calls real `Security.framework` first via `__DATA,__interpose` and falls back to root-only `0600 /var/db/bluetooth_kc.plist` when Bluetooth keychain items fail (`-50` / `-25291` / `-34018`), allowing native `bluetoothd` to reach `PowerState:1 managerState:5` with zero restarts.

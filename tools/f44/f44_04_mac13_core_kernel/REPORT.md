# F44-04 — macOS 13.4 Core Kernel Fixes Report

**Role:** F44-04 — macOS 13.4 Core Kernel Fix Coder (`SDP Hold` CPU Unlock + `bluetoothd` 120s Heartbeat Fix + `powerd` Battery Health/Time/Temp + `thermal` Typo)
**Target kernel tree (read-only verified against live files):** `build:/mnt/rb3/hakios-spill/mac-f12/tree/` (NO live edits made)
**Deliverables directory:** `/home/vlad/brawl2/f44-work/f44_04_mac13_core_kernel/`

---

## 1. Deliverables

| File | Purpose |
|---|---|
| [`vayu_mac13_core_f44_logic.h`](file:///home/vlad/brawl2/f44-work/f44_04_mac13_core_kernel/vayu_mac13_core_f44_logic.h) | Pure C11 freestanding logic header (C11 & C++11 clean): SDP hold ICL-lift + emergency VBAT policy, `'BluT'` heartbeat state machine & 1:1 port refcount model, battery deci-Kelvin / `TimeRemaining` / `AvgTimeToFull` / `AvgTimeToEmpty` / health condition math. |
| [`apply_f44_04_mac_core_kernel.py`](file:///home/vlad/brawl2/f44-work/f44_04_mac13_core_kernel/apply_f44_04_mac_core_kernel.py) | Brace-checked (`{}` / `()` comment/string-stripped delta == 0), sentinel-guarded, 2-pass idempotent patcher for all 4 kernel files (`--tree` and `--check`). |
| [`test_f44_04.c`](file:///home/vlad/brawl2/f44-work/f44_04_mac13_core_kernel/test_f44_04.c) | C11 ASan+UBSan host test suite (`130 passed, 0 failed` on both Clang 14 and GCC). |
| [`REPORT.md`](file:///home/vlad/brawl2/f44-work/f44_04_mac13_core_kernel/REPORT.md) | This summary and integration specification. |

---

## 2. Fixes Implemented (All Opt-In Behind Boot-Args, Default 0 / Legacy)

### 2.1 P0 `SDP hold ON` CPU Unlock (`bsd/dev/vayu_cpufreq.c`)
- **Verified live anchors:** `struct thermal` (`:775-779`), `effective_level()` (`:876-884`), `sdp_check()` (`:1371-1395`), `vayu_thermal_init()` (`:1699-1703`, where `vayu_sdp_below` already defaults to `50` and clamps to `0..95`).
- **Root cause:** On `mac13-f43`, battery `4%` on a PC USB SDP port (`APSD 0x1`) engaged `thermal.sdp_hold = true` even after `vayu_chg_enable=1 vayu_chg_ma=900` raised USBIN ICL (`0x21370`) to `900 mA` with healthy `vbat = 3665–3702 mV`, forcing `effective_level() = 2` (`300 / 710 / 825 MHz`) and completely defeating `cpufreq_busy_floor=1500`.
- **Fix (3 hunks):**
  - Preserves `vayu_sdp_below=N` (default `50`, `0..95`) and exact legacy behavior when `vayu_sdp_icl_lift=0` (default).
  - Adds opt-in **`vayu_sdp_icl_lift=1`** (default `0`):
    - Reads PM8150B `USBIN_ICL_CFG` (`0x213`, `0x70`, `50 mA/step`) and FG `VBAT` (`0x241`, `0xa0/0xa1` shadow `0xa6/0xa7`, `122070 nV/step`) purely read-only via `hakios_spmi_peek()`.
    - **Emergency low-battery guard (highest priority):** if `vbat_ok && vbat_mv < 3500`, ALWAYS forces `thermal.sdp_hold = true` (`effective_level = 2`), preventing brownout.
    - **ICL lift:** if `icl_ok && icl_ma >= 900 && vbat_ok && vbat_mv >= 3600`, clears `thermal.sdp_hold = false` so `effective_level()` is NOT forced to `2` and `cpufreq_busy_floor=1500` runs Kryo 485 cores at `>= 1500 MHz` (with `3500..3599 mV` hysteresis band to prevent load-sag chatter).
    - **Thermal protection unchanged:** `effective_level()` still enforces `thermal.level` (`vayu_thermal_hot=80`) and `governor.screen_hold`.

### 2.2 P0 `bluetoothd` 120s Crash-Loop Fix (`iokit/Kernel/vayu.bt.dt.cpp`)
- **Verified live anchors:** includes (`:45-48`), constants (`:93-96`), `IOBluetoothHCIUserClient` class (`:294-327`), `initWithTask()` (`:331-352`), `start()` (`:354-376`), `clientClose()` (`:378-394`), `free()` (`:396-411`), `registerNotificationPort()` (`:413-455`).
- **Root cause:** `bluetoothd` opens `IOBluetoothHCIUserClient` type `0`, calls `registerNotificationPort(port, 0x426c7554 /* 'BluT' */, refCon)`, maps shared memory types `0xfe`/`0xff`, and starts a 120 s `HeartBeatTimer` expecting 30 s notifications from `IOBluetoothFamily`. Because nothing was sent to the `'BluT'` port, `bluetoothd` died every 120 s with `BT_RESTART(BT_MISSED_HEART_BEAT_NOTIFICATION, reason=3716)`.
- **Fix (7 hunks):**
  - Strictly opt-in behind **`vayu_bt_hb_fix=N`** (default `0` = disabled; `1` = `mach_msg_header_t` with `msgh_id=0` matching `IODataQueue::sendDataAvailableNotification()`, `2` = `msgh_id='BluT' (0x426c7554)`, `3` = `OSNotificationHeader64` with `msgh_id=kOSNotificationMessageID` carrying `refCon`) and optional **`vayu_bt_hb_ms=N`** (default `30000` ms, clamped `1000..60000` ms).
  - Runs an `IOTimerEventSource` on a dedicated `IOWorkLoop`, armed only when a non-NULL `'BluT'` port is registered and cancelled when unregistered (`port == NULL`).
  - Sends via non-blocking `mach_msg_send_from_kernel_with_options(..., MACH_SEND_TIMEOUT, MACH_MSG_TIMEOUT_NONE)` using `MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0)` (never blocks the workloop, preserves exact 1:1 port right ownership).
  - Immediately disarms on `MACH_SEND_INVALID_DEST` (dead port) and bounds consecutive fatal errors to `8`.
  - Strict lock ordering (`fHeartbeatWL` gate -> `fNotifyLock`, never inverted; `fHeartbeatTimer` retained under lock before calling `setTimeoutMS`/`cancelTimeout` outside lock).
  - Idempotent `teardownHeartbeat()` invoked from `stop()`, `clientClose()`, and `free()` with exact 1:1 `releaseNotificationPort()` cleanup outside lock.

### 2.3 `powerd` Battery Health, TimeRemaining & Temperature Units (`iokit/Kernel/hakios.battery.cpp` + `iokit/Kernel/hakios.thermal.cpp`)
- **Verified live anchors:** `HakiosBattery::publishHealth()` (`:156-254`), `HakiosBattery::report()` (`:274-357`), `HakiosThermalReport()` (`hakios.thermal.cpp:55`).
- **Fix (3 hunks in `hakios.battery.cpp` + 1 hunk in `hakios.thermal.cpp`):**
  - Strictly gated behind existing **`vayu_battery_health=1`** (default `0` leaves `Temperature` and all legacy properties untouched):
    - **`Temperature` unit fix:** publishes deci-Kelvin `(centiC / 10) + 2731` (e.g., `3300` -> `3061` = `306.1 K`; out-of-range sentinel falls back to `2981` = `25.0 °C`) instead of raw centi-°C `3300`.
    - **Time estimates:** computes overflow-free 64-bit `setTimeRemaining()`, `"AvgTimeToFull"`, `"AvgTimeToEmpty"`, and `"InstantTimeToEmpty"` (`0` when full, `1..14400` min when charging/discharging with `|current_ua| >= 10000`, `-1` / `65535` when indeterminate/net-drain while plugged in).
    - **`BatteryData` health dict:** bumps capacity `12 -> 16` and adds `"MaxCapacity"`, `"PermanentFailureStatus"`, and `"BatteryHealthCondition"` (`"Normal"` / `"Check Battery"`) alongside `"DesignCapacity"` and `"CycleCount"`, plus top-level `"BatteryHealthCondition"`.
  - **`hakios.thermal.cpp:55`:** fixes `const const OSSymbol *key;` -> `const OSSymbol *key;`.

---

## 3. Recommended `mac13-f44` Boot-Args (Opt-In)

```
vayu_sdp_below=10 vayu_sdp_icl_lift=1 vayu_thermal_hot=80 vayu_bt_hb_fix=1 vayu_battery_health=1
```
*(Optional A/B if `bluetoothd` inspects `msgh_id`: `vayu_bt_hb_fix=2` or `vayu_bt_hb_fix=3`; optional `macos_thermal=1 macos_vbus_adc=1`.)*

---

## 4. Verification Results

1. **Patcher 2-Pass Verification (on temp copies of live `build:/mnt/rb3/hakios-spill/mac-f12/tree/` files):**
   - Pass 0 (`--check`): `vayu_cpufreq=3, vayu.bt.dt=7, hakios.battery=3, hakios.thermal=1 (total=14 hunks; brace & paren deltas verified)`
   - Pass 1 (apply): `total=14 hunks` applied cleanly, 0 brace/paren deltas.
   - Pass 2 (re-apply idempotency): `total=0 hunks`.
   - Pass 3 (`--check` after apply): `total=0 hunks`.
2. **Host Test Suite (`test_f44_04.c` with ASan + UBSan on `build`):**
   - `clang -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow -fsanitize=address,undefined -fno-omit-frame-pointer -O1`: **`130 passed, 0 failed`**
   - `gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow -fsanitize=address,undefined -fno-omit-frame-pointer -O1`: **`130 passed, 0 failed`**
   - `g++ -std=c++11 -Wall -Wextra -Werror -fsyntax-only -x c++ vayu_mac13_core_f44_logic.h`: **PASS**

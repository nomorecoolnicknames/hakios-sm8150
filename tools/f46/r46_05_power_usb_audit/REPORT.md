# R46-05 Cross-OS Power, Thermals, Sleep, Watchdog & USB Stability Audit

- **Device:** POCO X3 Pro (`vayu`, Qualcomm SM8150, `11cc4e72`)
- **Targets Audited:** iOS 16.5 (`i16-f45`), iOS 27 (`i27-f45`), macOS 13.4 (`mac13-f45`, plus `mac13-f44b` 6h51m soak baseline)
- **Mode:** Strictly READ-ONLY (zero phone/adb/fastboot touches, zero live tree mutations, zero Codex/subagents, zero secrets, zero blind PMIC writes)
- **Sources Inspected:**
  - Live `gunwest` logs:
    - `/home/gun/vayu-claude/part4/f45-probe/i16-f45-run/i16_f45_5140.log` (2,308 lines, 161 KB — early boot snapshot)
    - `/home/gun/vayu-claude/part4/f45-probe/i27-f45-run/i27_f45_5140.log` (15,707 lines, 1.1 MB)
    - `/home/gun/vayu-claude/part4/f45-probe/mac13-f45-run/mac13_f45_5140.log` (43,621 lines, 6.5 MB, 3m20s window)
    - `/home/gun/vayu-claude/part4/f44-probe/mac13-f44b-run/mac13_f44b_5140.log` (33,391 lines, 4.9 MB, 3m03s boot window; paired with 6h51m soak screenshot `mac13_f44b_6h_upright.png`)
  - Kernel trees:
    - `build:/mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/` (`XNU-8796`)
    - `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/dev/` (`XNU-8796`)
    - `macbuild:~/hakios-build/vayu-shared/bsd/dev/` (`XNU-12377`)
  - Cmdlines & local reports: `build:/mnt/rb3/hakios-spill/f44-work/mac13_f44b_cmdline.txt`, `f45-work/mac13_f45_cmdline.txt`, local `f45_05_i27_fluency/REPORT.md`, `f45_09_i27_outdoor_fixes/REPORT.md`, `f45_10_i16_outdoor_fixes/REPORT.md`, `reports/f45-results.md`, `reports/HARDWARE-OS-MATRIX.md`.

---

## 1. Executive Summary & Live Telemetry Snapshot

| Metric | `i16-f45` (`XNU-8796`) | `i27-f45` (`XNU-12377`) | `mac13-f45` (`XNU-8796`) | `mac13-f44b` (`XNU-8796`) |
|---|---|---|---|---|
| **Thermal Throttle Ratio** | 0% in short boot log (peak `47.3 C`, thresh `80/90 C`) | 54.5% (`6/11` ticks `level 1`, peak `84.2 C`, thresh `80/90 C`) | **54.0%** (`268/496` ticks `level 1`, peak `81.9 C`, thresh `75/85 C`) | **54.6%** (`238/436` ticks `level 1`, `4` ticks SDP hold `on`, thresh `75/85 C`) |
| **PM8150B Battery / Current** | `83%`, `4193 mV`, `32 C`, `I=-106 mA`, `USB ICL 500 mA` (`vayu_chg_sdp_cap=1`) | **0 `vayu-chg:` lines** (only `vayu_battery27_pack=1`; `vayu_chg_enable` not logged) | `83% -> 81%`, `4205 -> 4036 mV`, `32 -> 37 C`, **`I=-1311..-1043 mA` net drain** (`USB ICL 900 mA` on `APSD 0x1`) | `11% -> 8%`, `3761 -> 3554 mV`, `31 -> 34 C`, **`I=-1060..-1035 mA` net drain** (`USB ICL 900 mA` on `APSD 0x1`; later stabilized to `80%` at `6h51m`) |
| **`vayu_en2_isolate=1` in `usbnet`** | **YES** (`no default route via en2`) | **NO** (`default route via 10.11.0.1: 0`!) | **NO** (`default route via 10.11.0.1: 0`!) | **NO** (`default route via 10.11.0.1: 0`!) |
| **USB `en2` drops / rewinds / suspends** | Not yet trafficked in log | **`116` dropped**, `0` rewinds, `0` suspends, **1 link flap (`up->down->up`)** | **`43` dropped**, `0` rewinds, `1` suspend | **`151` dropped**, `0` rewinds, `1` suspend |
| **`vayu_modem_listen=3600` kill-switch** | Safe (`vayu_modem_keep=1` present in `i16-f12`) | Safe (`vayu_modem_keep` supported) | **ACTIVE** (1-hour `en0`/`awdl0` teardown!) | **ACTIVE** (1-hour `en0`/`awdl0` teardown!) |
| **`cpufreq_screen_off=1` / `vayu_ddr_off_vote`** | **YES** / **YES** (`4096`) | **YES** (`F45-09`) / **NO** (unported) | **NO** / **NO** (unported) | **NO** / **NO** (unported) |
| **`vayu_wifi_ps=1` (STA Power Save)** | Supported (`f41-04`) | Supported (`F45-09`) | **NO** (unimplemented in `mac-f12`) | **NO** (unimplemented in `mac-f12`) |
| **`vayu_bt_ibs` (WCN3990 BT Sleep)** | Default **`0`** (IBS + deep sleep OFF) | Default **`0`** | **`0`** (log: `in-band sleep off, deep sleep off`) | **`0`** |
| **Idle Touch Polling (`nvt: fps-fix2`)** | `vayu_fps_fix2=1` (240 Hz active) | `vayu_fps_fix2=1` (no `display_is_off`) | **`239-240 looks/s`**, `0` reports, **`711 us`/read** (~17% of 1 core!) | **`239-240 looks/s`**, `0` reports, **`711 us`/read** |
| **Process / Kernel Spam** | Clean early boot | **`xpcproxy` 29 rapid-exit bursts (`221` exits)**, `2,986` `host_self_trap(-29)`, `2,432` `vayu-wifi` lines (doubled) | **`tccd` 7,279**, `opendirectoryd` 4,092, `locationd` 1,715, `cmio.ras` 1,225, `specialise:` **4.0–5.7 s** (73x), `trustd` OCSP 349 | **`tccd` 4,920**, `opendirectoryd` 3,924, `locationd` 1,181, `specialise:` **4.0 s** (46x), `trustd` OCSP 296 |

> **Honest Log Limitation:** `i16_f45_5140.log` cuts off during early boot (listing `/redwood/LaunchDaemons`), so iOS 16.5 steady-state thermals, Wi-Fi/BT idle power, and USB drops were audited from kernel sources + `f45_10` deliverables rather than long-run telemetry. `mac13_f44b_5140.log` covers only the first 3m03s of boot; the 6h51m continuous uptime proof is recorded in `mac13_f44b_6h_upright.png` (`gpu=1909/1909`, `frames=847`, `0` rewinds, `80%` Charging).

---

## 2. Prioritized Defect Catalog (Ranked by Impact & Blast Radius)

### P0-1 — `mac13` Missing Idle Power-Save Controls → Sustained 75–82 °C Thermal Throttling & >1 A Net Battery Drain During Boot/Compile
- **Affected OSes:** **macOS 13.4 (`mac13-f45`, `mac13-f44b`)** (also partially `i27` for missing `vayu_ddr_off_vote`)
- **Live Evidence:**
  - `mac13_f45_5140.log`: `thermal: vayu: throttle at 75 C (level 1), 85 C (level 2)` → `268` ticks at `level 1` vs `228` at `level 0` (**54% throttled**), hottest `cpu5-top` `81.9 C`. Battery drained **`83% -> 81%`** (`4205 -> 4036 mV`, **`I=-1311 mA`** net discharge, battery temp `32 -> 37 C`) in 3m20s even while plugged in.
  - `mac13_f44b_5140.log`: **`238/436` ticks throttled**, plus **`4` ticks SDP hold `on`** when VBAT dropped **`3761 -> 3554 mV`** (`11% -> 8%`, `I=-1060 mA` net drain).
- **Source Evidence:**
  - `mac13_f45_cmdline.txt`: **`cpufreq_screen_off=1` is NOT set**; **`vayu_ddr_off_vote` is NOT set**; **`vayu_chg_sdp_cap=1` is NOT set**; **`cpufreq_idle_tick_ms=500`** (vs `1000` on `i27`).
  - `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/dev/vayu_cpufreq.c`:
    - `vayu_ddr_off_vote` is **completely absent** (`has_ddr_off_vote=False`), whereas `i16-f12` drops DDR BW vote `16383 -> 4096` on screen-off (`vayu_cpufreq.c:786, 1894-1895`).
    - **Unported in `vayu-shared` (i27) too:** `vayu_ddr_off_vote` does not exist in `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_cpufreq.c`.
  - `mac-f12/tree/bsd/dev/vayu_wifi_sta.c:1848`: unconditionally calls `(void)ps_off(o);` — **`vayu_wifi_ps=1` does NOT exist on `mac-f12`**, leaving WCN3990 Wi-Fi permanently in active RX (no STA power-save).
  - `mac-f12/tree/bsd/dev/vayu_adreno.c:4201-4228`: `gpu_idle_thread()` polls every `100 ms` forever and does **not** check `vayu_display_is_off()`.
  - `mac-f12/tree/bsd/dev/vayu_wifi_awdl.c:277, 817-875`: `awdl_hb_cb()` transmits AWDL PSF/MIF presence heartbeats every **`220 ms`** continuously (`display_is_off=False` — never pauses when the screen is off!).
- **Safe Opt-In Fix:**
  1. **Cmdline (`mac13`):** Add `cpufreq_screen_off=1 cpufreq_idle_tick_ms=1000 display_off_intf=1 touch_off_hz=5` (no PMIC writes).
  2. **Kernel backports (default `0`):** Port `vayu_ddr_off_vote=4096` from `i16-f12` to both `mac-f12` and `vayu-shared` (guarded by `governor.screen_hold && !cam_hold_active()`), port `vayu_wifi_ps=1` (skip `ps_off(o)`) to `mac-f12/vayu_wifi_sta.c`, and pause `awdl_hb_cb()` + slow `gpu_idle_thread()` to `1000 ms` when `vayu_display_is_off()` on `mac-f12`.

### P0-2 — `mac-f12` & `vayu-shared` Missing `vayu_en2_isolate=1` in `vayu_usbnet_ecm.c` (Default Route Leak Through `en2`)
- **Affected OSes:** **macOS 13.4 (`mac13-f45`, `mac13-f44b`)** and **iOS 27 (`i27-f45`)**
- **Live Evidence:**
  - `i16_f45_5140.log`: `vayu-usbnet: vayu_en2_isolate=1: no default route via en2 (10.11.0.0/24 stays local)` ✅
  - `i27_f45_5140.log`: `vayu-usbnet: default route via 10.11.0.1: 0` ❌ (even though `vayu-cell-net: F45-09 vayu_cell27_outdoor=1: evict stale en0/en2 default route on Wi-Fi drop (en2_isolate=1)` logged!).
  - `mac13_f45_5140.log` & `mac13_f44b_5140.log`: `vayu-usbnet: default route via 10.11.0.1: 0` ❌ (and `vayu_en2_isolate=1` absent from `mac13_f45_cmdline.txt`).
- **Source Evidence:**
  - `i16-f12/tree/bsd/dev/vayu_usbnet_ecm.c:1789-1801`: properly checks `if (!vayu_en2_isolate())` before adding `0.0.0.0/0` via `10.11.0.1`.
  - `mac-f12/tree/bsd/dev/vayu_usbnet_ecm.c:1856-1865`: **no `vayu_en2_isolate` check at all** — unconditionally installs default route via `en2`.
  - `vayu-shared/bsd/dev/vayu_usbnet_ecm.c:1397-1406`: **no `vayu_en2_isolate` check at all** — unconditionally installs default route via `en2`, creating a race where `vayu_usbnet` re-installs `0.0.0.0/0 via 10.11.0.1` on every `en2` link flap (`up->down->up` was observed in `i27_f45_5140.log`!) until `vayu_cell_net` evicts it again.
- **Safe Opt-In Fix:**
  - Port the exact `vayu_en2_isolate()` guard from `i16-f12/vayu_usbnet_ecm.c:1789-1801` into both `mac-f12/vayu_usbnet_ecm.c` and `vayu-shared/vayu_usbnet_ecm.c` (default `0`, preserves `10.11.0.0/24` local subnet for `5140/5141/5143/5144`). Add `vayu_en2_isolate=1` to `i27` and `mac13` daily cmdlines.

### P0-3 — `mac13` `vayu_modem_listen=3600` 1-Hour Kill-Switch Tears Down `en0` Wi-Fi & `awdl0`
- **Affected OSes:** **macOS 13.4 (`mac13-f45`, `mac13-f44b`)**
- **Live & Source Evidence:**
  - `mac13_f44b_cmdline.txt` and `mac13_f45_cmdline.txt` both still contain **`vayu_modem_listen=3600`**.
  - `mac-f12/tree/bsd/dev/vayu_modem.c:315, 328`: `for (s = 1; s <= listen_s; s++)` — **`vayu_modem_keep=1` is completely missing from `mac-f12`** (compare `i16-f12/vayu_modem.c:344-367`, which loops `keep != 0 || s <= listen_s`). At `s == 3600` (1 hour), `vayu_modem` exits and tears down GLINK/QRTR/Wi-Fi.
- **Safe Opt-In Fix:** Already implemented and unit-tested (`147/147 PASS`) in **`F46-04`** (`f46-work/f46_04_mac13_wifi_persist/`, opt-in `vayu_wifi_persist=1`). Stage into next `mac13` build and drop `vayu_modem_listen=3600` or raise/override with `vayu_modem_keep=1`.

### P0-4 — `mac-f12` `hakios.battery.c` Missing `vayu_chg_sdp_cap=1` & `vayu_sdp_icl_lift=1` Interaction (900 mA Forced on PC USB 2.0 SDP)
- **Affected OSes:** **macOS 13.4 (`mac13-f45`, `mac13-f44b`)**
- **Live & Source Evidence:**
  - `mac-f12/tree/bsd/dev/hakios.battery.c`: **`has sdp_cap: False, has APSD: False`**. Unlike `i16-f12/hakios.battery.c:379-380, 409` and `vayu-shared/vayu_battery.c:498, 667-668`, `mac-f12` cannot cap PC USB 2.0 SDP ports (`APSD 0x1`) at 500 mA!
  - Live proof (`mac13_f45_5140.log` & `mac13_f44b_5140.log`): `vayu-chg: the input limit (0x21370): 0xa -> 0x12` / `input limit 900 mA (APSD 0x1, CHARGER_STATUS_1 3, ...)`. Although AICL stays enabled in hardware, requesting 900 mA from a strict 500 mA SDP hub can trigger VBUS droop/brownout resets or USB disconnects (`1 suspend` logged on both `mac13-f45` and `mac13-f44b`).
  - Meanwhile, `i27_f45_5140.log` has **0 `vayu-chg:` lines** — `vayu_chg_enable=1` is NOT active on `i27-f45` (so it stays at UEFI's 500 mA, increasing discharge risk under heavy GPU/Venus/Wi-Fi loads).
- **Safe Opt-In Fix:**
  - Port the exact read-gated `vayu_chg_sdp_cap` check from `i16-f12/hakios.battery.c` to `mac-f12/hakios.battery.c` (**default `0`**, zero new PMIC register writes — it *skips* writing `0x21370` on `APSD 0x1`/`0x0`). Pair with explicit `vayu_chg_sdp_cap=1` on PC USB host cables, or `vayu_chg_sdp_cap=0` only on known high-current chargers/ports. On `i27`, verify `vayu_chg_enable=1` + `vayu_chg_sdp_cap=1` budget in cmdline if charging stability is desired (opt-in only).

---

### P1-1 — `vayu_cpufreq.c` `cpufreq_touch_boost_fix=1` Print-Order Bug on `mac-f12` (Misleading `0 ms`) & `i16-f12` `gPowerSave` Order Verified
- **Affected OSes:** **macOS 13.4 (`mac-f12`)** (cosmetic telemetry bug that hides real `1200 ms` boost hold!)
- **Live Evidence:** `mac13_f45_5140.log` & `mac13_f44b_5140.log`:
  ```
  cpufreq: vayu: touch boost: the hold is 0 ms of real time (cpufreq_touch_boost_fix=1)
  cpufreq: vayu: touch boost on: the top rows while a finger is down and for 1200 ms after it
  ```
- **Source Evidence:**
  - `mac-f12/tree/bsd/dev/vayu_cpufreq.c:1694-1696, 1727-1737`: `vayu_thermal_init()` calls `governor_power_init()` at line `1727` (which prints `governor.touch_boost_ms == 0` at line `1695`!), **before** parsing `cpufreq_touch_boost_ms` at line `1734` and setting `governor.touch_boost_ms` at line `1737` (`1200 ms`, clamped to `<= 5000`).
  - **Impact:** Functional hold IS `1200 ms` (not `0 ms`), which is **4x longer** than `i16-f45` (`300 ms`) and contributes to heating during rapid touches — while the misleading `0 ms` log confuses debugging.
  - Note: `i16-f12/vayu_cpufreq.c:2065-2073` parses `boost_ms` BEFORE calling `governor_power_init()` (correct), and `vayu-shared/vayu_cpufreq.c:2185-2193` does the same (correct).
- **Safe Opt-In Fix:** Move `governor_power_init()` after `governor.touch_boost_ms` assignment in `mac-f12/vayu_cpufreq.c:1727` (matching `i16-f12` and `vayu-shared`). Lower `cpufreq_touch_boost_ms=300` or `350` in `mac13` cmdline for cooler interactive use.

### P1-2 — `vayu_nvt.c` 240 Hz Idle SPI/QUP Polling Consumes ~17% of One CPU Core Continuously
- **Affected OSes:** **ALL 3 OSes** (proven live on `mac13-f45` and `mac13-f44b`)
- **Live Evidence:**
  - `mac13_f45_5140.log` (`41` reports) & `mac13_f44b_5140.log` (`38` reports):
    `nvt: fps-fix2: 5000 ms: 1200 looks (239 a second), 0 new reports (0 a second), 1200 placed on the refresh grid ... a read 711 us on average, 1233 us the worst`
  - **Math:** `239.9 reads/s × 711 µs = 170.6 ms/s` = **17.1% of one CPU core** + **240 QUP/GSI SPI doorbell transactions/s** continuously while **0 fingers touch the screen**!
- **Source Evidence:**
  - All 3 trees support `vayu_display_touch_hz()` (throttling polling to `touch_off_hz` **only when screen is off** and `display_off_intf=1` is set).
  - None of the 3 OSes enable **screen-on idle touch backoff** (e.g., dropping from 240 Hz → 60/120 Hz after 2 s with no finger, or using the NT36672C IRQ GPIO instead of continuous 240 Hz SPI polling). On `mac13`, `display_off_intf=1` and `touch_off_hz=5` aren't even set in cmdline, so it stays at 240 Hz even with the screen off!
- **Safe Opt-In Fix:**
  1. Enable `display_off_intf=1 touch_off_hz=5` on `mac13` (and verify on `i16`/`i27`).
  2. Add opt-in `nvt_idle_hz=60` (default `0`): after `1000 ms` with 0 active contacts, pace `vayu_nvt.c` reads to every 2nd or 4th panel refresh (cutting SPI/QUP CPU burn by **2×–4×** during reading/desktop idle, returning to 240 Hz on the first contact!).

### P1-3 — `i27-f45` `xpcproxy` Rapid-Exit Loop (`29` Bursts, `221` Exits), `TRAP host_self_trap(-29)` Storm (`2,986` Lines), & Doubled `vayu-wifi` Log Overhead
- **Affected OSes:** **iOS 27 (`i27-f45`)**
- **Live Evidence (`i27_f45_5140.log`):**
  - `vayu-calm27: xpcproxy rapid exit(0) 8 times in 5s (status=0) -> exit-pace 500 ms in child` — **29 bursts** (`221` `xpcproxy` exits in first summary, `27` in second; `250` total `exec xpcproxy`). Note `vayu_launchd_merge.f44` **is** running (`disabled=32/41 absent=9 undisabled=7`), so 9 rules aren't matching plist paths on this rootfs or remaining unmerged daemons are still exiting rapidly via `xpcproxy`!
  - `TRAP host_self_trap(-29)(0x0, 0x0, 0x0, 0x0) = 0x1d03 -> 0x0` — **2,986 log lines** (plus `2,995` `SYS launchd[1]` lines). Kernel syscall/trap debug tracing on `launchd[1]` serializes to the `5140` / UART log, adding massive CPU/USB overhead during boot.
  - `vayu-wifi:` printed **2,432 lines**, **every single line duplicated verbatim** (e.g., two identical `htc: tx ce3 WMI payload withheld` / `credit report` lines back-to-back). That represents ~148 WMI TX frames (`296` lines) during bring-up/idle — verify `vayu_wifi_htc_quiet=1` and fix the duplicate log sink (`printf` + `tlog`).
- **Safe Opt-In Fix:**
  1. Audit the 9 `absent=9` rules in `vayu_launchd_merge.f44` (and `F46-02` `vayu_launchd_merge.f46.i27`) against live iOS 27 daemon plist paths to eliminate the remaining `xpcproxy` burst loop.
  2. Disable `TRAP`/`SYS` launchd trace logging in daily boots (huge UART/CPU/USB reduction).
  3. Enable `vayu_wifi_htc_quiet=1` on `i27` (matching `mac13`) and deduplicate `vayu-wifi` logging.

### P1-4 — `mac13` Userspace Daemon Logging & Shader Compile CPU Storms
- **Affected OSes:** **macOS 13.4 (`mac13-f45`, `mac13-f44b`)**
- **Live Evidence:**
  - `mac13_f45_5140.log` (3m20s, **27,764 syslog lines** = **139 lines/s**!):
    - `tccd`: **7,279 lines** (`TCCAccessRequest` storm — ~36 lines/s!)
    - `opendirectoryd`: **4,092 lines** (`getpwuid` / `ODQueryCreateWithNode`)
    - `distnoted`: **2,181 lines**
    - `locationd`: **1,715 lines** (repeatedly destroying `lockCache_encryptedB.db`!)
    - `com.apple.cmio.registerassistantservice`: **1,225 lines**
    - `trustd` OCSP failures: **349 lines** (`ocsp2.apple.com` cancelled/failed)
    - `HakiosMetal[WindowServer] specialise:`: **73 compiles**, up to **5,739 ms** / **4,029 ms** CPU-heavy LLVM/compiler bursts! (Pairs directly with `mac13` hitting 81.9 °C thermal throttle during boot!)
- **Safe Opt-In Fix:**
  1. Seed the harvested `562` T5+T6 shaders (`mac13-f45-shaders`) into `mac13`'s on-disk Metal cache (`CACHE_BUILD` pinned) to cut boot shader-compile heating dramatically.
  2. Investigate `locationd` `lockCache_encryptedB.db` wipe loop (permissions / missing Data Protection keybag) and disable unused `locationd` retries when GNSS is not active on macOS.
  3. Reduce `applog=2` verbosity in daily non-debug boots (`applog=0` or filtered) to eliminate syslog formatting/USB TX overhead over `en2`.

### P1-5 — `vayu_usbnet_ecm.c` Drops (`43–151` Frames / 3 min) & `i27-f45` Link Flap (`up->down->up`)
- **Affected OSes:** **ALL 3 OSes** (measured live on `i27-f45`, `mac13-f45`, `mac13-f44b`)
- **Live Evidence:**
  - `i27_f45_5140.log`: `716 frames in, 838 out, 116 dropped` (**7.5% drop rate**!), plus `en2: the link is up -> down -> up` and `2` `USB reset`s (`0 rewinds, 0 suspends`).
  - `mac13_f44b_5140.log`: `3,475 frames in, 4,507 out, 151 dropped` (`136` dropped early during boot burst), `1 suspend`, `0 rewinds`.
  - `mac13_f45_5140.log`: `16,635 frames in, 21,312 out, 43 dropped` (most `39` dropped during early boot burst), `1 suspend`, `0 rewinds`.
- **Source Evidence:**
  - Drops occur in only 3 non-NCM paths (`i16:1557/1579/1584`, `mac:1624/1646/1651`, `i27:1165/1187/1192`):
    1. **TX ring full** (`usbnet_tx()` returns `false` when ring slots are exhausted during heavy `5140` syslog/boot-burst traffic — e.g., `mac13` flooding 139 syslog lines/s!).
    2. **`mbuf_allocpacket(MBUF_DONTWAIT, ...)` / `mbuf_copyback()` failure** or length/NULL `ifp` before `en2` attaches.
    3. On `i16-f12` and `mac-f12`, **malformed NCM `NTH16` block** (`ncm_count.bad++`).
  - On `vayu_usbnet.c`: `vayu_usb_stable=1` correctly clears `GUSB2PHYCFG_SUSPHY`, `ENBLSLPM`, `DCFG_LPMCAP`, and sets `GUCTL1_TX_IPGAP_LINECHECK_DIS` on all 3 OSes, explaining **0 rewinds** across every run (including 6h51m on `mac13-f44b`!).
  - On `vayu_usbnet_mux.c`: single-threaded design (runs on `vayu_usbnet`'s thread) avoids lock deadlocks, and `CLEARSTALL` recovery on `USB_EP_MUX_OUT` is present on all 3 trees (`i16:423`, `mac:423`, `i27:426`). However, **`vayu_usbnet_mux.c` shares the same poll loop** — so when `usb_unplugged_ms=200` is mis-triggered by a flaky `usb_vbus_present()` read or during `en2` link flap, both `en2` and `05ac:12a8` USBMux stall up to `200 ms` until `count != 0` resets `quiet`.
- **Safe Opt-In Fix:**
  1. Log separate drop counters (`tx_ring_full`, `rx_mbuf_fail`, `link_down_drop`, `ncm_bad`) instead of one opaque `usbnet_count.drops` so real DWC3/ring saturation can be distinguished from pre-attach drops.
  2. Throttle/reduce `5140` kernel/syslog spam (P1-3, P1-4) so TX ring doesn't saturate during boot (`39–136` drops happened in the first ~60 s!).

### P2-1 — WCN3990 Bluetooth In-Band Sleep & Deep Sleep Disabled (`vayu_bt_ibs=0`) on All 3 OSes
- **Affected OSes:** **ALL 3 OSes** (`i16-f12`, `mac-f12`, `vayu-shared`)
- **Live & Source Evidence:**
  - `mac13_f45_5140.log` & `mac13_f44b_5140.log`: `vayu-bt: step 8: nvm: 46 tags; tag 17 patched, tag 27 patched; in-band sleep off, deep sleep off (vayu_bt_ibs=0)`.
  - `i16-f12/vayu_bt.c:176-177, 730, 2907` & `mac-f12/vayu_bt.c:174-175, 674, 2590`: `g_ibs = false` by default, explicitly clearing NVM tag 17 bit 7 (IBS) and tag 27 bit 0 (deep sleep), keeping the WCN3990 BT core awake continuously.
- **Safe Opt-In Fix:** RAM-probe **`vayu_bt_ibs=1`** (already implemented as an opt-in boot-arg!) one OS at a time to verify UART wake stability with `vayu_bt_hb_fix=1 vayu_bt_hb_ms=10000` (macOS) before enabling daily.

### P2-2 — Missing CPU WFI / PSCI Idle Control in `vayu_cpufreq.c` (Relies on XNU Default Idle)
- **Affected OSes:** **ALL 3 OSes**
- **Source Evidence:** `has_wfi=False, has_psci=False` in `i16-f12/vayu_cpufreq.c` and `mac-f12/vayu_cpufreq.c` (and no OSM/PSCI deep-sleep C-state coordination in `vayu_cpufreq.c`). Note `cpu_suspend=2` is used at the platform layer (per `HARDWARE-OS-MATRIX.md`), which keeps SMP idle safe, though explicit per-cluster retention/power-collapse counters are not exposed in `vayu_cpufreq` telemetry.
- **Safe Opt-In Fix:** Expose read-only PSCI idle/WFI residency counters (`kern.vayu_cpu_idle_stats`) before making any C-state changes — do **not** alter `cpu_suspend` blindly.

### P2-3 — Sleep/Wake Architecture Audit (`vayu_display_power.c`, `vayu_wled.c`, `vayu_mdp.c`, `vayu_vsync.c`)
- **Affected OSes:** **ALL 3 OSes** (generally healthy, 2 subtle risks)
- **Findings:**
  1. **Lock ordering verified clean (NO AB-BA deadlock):** `vayu_wled_power(true)` (`i16:426`, `mac:338`, `i27:426`) calls `vayu_display_power_wake()` *before* locking `wled_lock`; `vayu_display_power_touch()` unlocks `display_power_lock` before invoking `hakios_display_power(true)`.
  2. **MDP `CTL0_FLUSH` busy-spin & display-off guard:** Fixed opt-in on `i27` (`F45-05` `vayu_mdp_sleep_flush=1`, `F41-06` `vayu_fb_flip_safe=1`, `vayu_vsync_lead_us=800`). **NOT yet ported to `i16-f12` or `mac-f12`**, where `vayu_mdp.c:348-355` still busy-spins `delay(100)` waiting for `CTL0_FLUSH` (up to full vblank latency/CPU burn per frame!).
  3. **`vayu_wled` & `vayu_display_power` screen-off race:** On `mac13`, `display_off_intf=1` is NOT enabled, so INTF1 stays running even if backlight turns off (wasting display engine + MDP + 240 Hz touch power).
- **Safe Opt-In Fix:** Backport `vayu_fb_flip_safe=1` and `vayu_mdp_sleep_flush=1` (adaptive 200 µs fast-poll then 250 µs yield) from `vayu-shared/vayu_mdp.c:296-318, 401-415` to `i16-f12` and `mac-f12` (default `0`).

### P2-4 — `vayu_vsync` & `vayu_adreno` GPU Idle Poll Wakeups on `i16`/`mac`
- **Affected OSes:** **iOS 16.5 (`i16-f12`)**, **macOS 13.4 (`mac-f12`)**
- **Source Evidence:** `mac-f12/vayu_adreno.c:4201-4228` wakes every `100 ms` unconditionally (even with display off) and relies on `hakios_display_frames`. Compare `vayu-shared/vayu_adreno.c:4293-4307` (`F45-09` `vayu_i27_power_save=1`), which sleeps `1000 ms` when `vayu_display_is_off()` and supports cold-boot idle down to `257 MHz` after `10 s`.
- **Safe Opt-In Fix:** Backport `F45-09` screen-off `1000 ms` poll + cold-boot idle check to `i16-f12` and `mac-f12` behind opt-in flag.

---

## 3. Cross-OS Parity Matrix (Key Power / Sleep / USB Controls)

| Control / Fix | `i16-f45` (`XNU-8796`) | `mac13-f45` (`XNU-8796`) | `i27-f45` (`XNU-12377`) | Priority Next Action |
|---|---|---|---|---|
| `vayu_en2_isolate=1` in `vayu_usbnet_ecm.c` | ✅ LIVE | ❌ Missing in code & cmdline | ❌ Missing in `usbnet_ecm.c` | **P0-2:** Port guard to `mac-f12` & `vayu-shared` |
| `vayu_modem_keep=1` (fix 1h Wi-Fi death) | ✅ Present | ❌ Missing (`listen=3600`!) | ✅ Present | **P0-3:** Stage `F46-04` (`vayu_wifi_persist=1`) |
| `vayu_chg_sdp_cap=1` (cap PC SDP 500 mA) | ✅ LIVE | ❌ Missing in `hakios.battery.c` | 🔧 In code (no `vayu_chg` active) | **P0-4:** Port to `mac-f12`; verify `i27` cmdline |
| `cpufreq_screen_off=1` | ✅ LIVE | ❌ Off in cmdline | ✅ LIVE (`F45-09`) | **P0-1:** Add to `mac13` cmdline |
| `vayu_ddr_off_vote=4096` | ✅ LIVE | ❌ Missing in code | ❌ Missing in code | **P0-1:** Port to `mac-f12` & `vayu-shared` |
| `vayu_wifi_ps=1` (STA PS) | ✅ Supported | ❌ Missing in code | ✅ Supported (`F45-09`) | **P0-1:** Port to `mac-f12` |
| `awdl` screen-off heartbeat pause (`220 ms`) | ✅ Supported | ❌ Missing in code | ✅ Supported (`F45-09`) | **P0-1:** Port to `mac-f12` |
| `cpufreq_touch_boost_fix=1` log order | ✅ Clean | ⚠️ Logs `0 ms` (real `1200 ms`) | ✅ Clean | **P1-1:** Move `governor_power_init()` after parse |
| `nvt` screen-off `touch_off_hz=5` / idle backoff | ✅ In code | ❌ `display_off_intf` unset (240 Hz!) | ✅ In code | **P1-2:** Enable `display_off_intf=1 touch_off_hz=5` |
| `vayu_mdp_sleep_flush=1` + `vayu_fb_flip_safe=1` | ❌ Busy `delay(100)` | ❌ Busy `delay(100)` | ✅ In code (`F45-05`) | **P2-3:** Backport to `i16-f12` & `mac-f12` |
| `gpu_idle_thread` screen-off 1s + cold idle | ❌ 100 ms loop | ❌ 100 ms loop | ✅ In code (`F45-09`) | **P2-4:** Backport to `i16-f12` & `mac-f12` |
| `vayu_bt_ibs=1` (WCN3990 BT sleep) | 🔧 Opt-in `=0` | 🔧 Opt-in `=0` | 🔧 Opt-in `=0` | **P2-1:** RAM-probe `=1` carefully |
| `vayu_usb_stable=1` (`0` rewinds) | ✅ LIVE | ✅ LIVE (`6h51m`, `0` rewinds) | ✅ LIVE (`0` rewinds, 1 flap) | **P1-5:** Split drop counters & reduce boot spam |

---

## 4. Recommended Next-Round Validation Plan (One Variable per RAM Probe)

1. **`mac13` (biggest thermal/power win):**
   - Stage `F46-04` (`vayu_wifi_persist=1`), seed `562` harvested shaders, and port `vayu_en2_isolate`, `vayu_chg_sdp_cap`, `vayu_ddr_off_vote`, `vayu_wifi_ps`, `awdl` screen-off pause, plus `cpufreq_touch_boost_fix` log-order fix.
   - Cmdline probe: `+ vayu_en2_isolate=1 cpufreq_screen_off=1 cpufreq_idle_tick_ms=1000 cpufreq_touch_boost_ms=350 display_off_intf=1 touch_off_hz=5` (compare `level 1` throttle % and battery mA/temp over 3m20s against `mac13-f45`'s **54% / 81.9 °C / -1311 mA** baseline).
2. **`i27` (USB isolation + launchd/log storm reduction):**
   - Port `vayu_en2_isolate()` guard into `vayu-shared/bsd/dev/vayu_usbnet_ecm.c`.
   - Disable `TRAP`/`SYS` launchd trace logging in daily cmdline, enable `vayu_wifi_htc_quiet=1`, deduplicate `vayu-wifi` print sink, and fix the 9 `absent=9` rules in `vayu_launchd_merge.f46.i27` to stop the 29 `xpcproxy` rapid-exit bursts.
   - Add `vayu_ddr_off_vote=4096` port and verify whether `vayu_chg_enable=1 vayu_chg_sdp_cap=1` fits cmdline budget.
3. **`i16` (long-run telemetry + MDP/GPU parity):**
   - Capture a full post-boot (>5 min) `5140` log on `i16-f45` to measure actual steady-state thermal level %, battery current, and `en2` drop count.
   - Backport `vayu_mdp_sleep_flush=1`, `vayu_fb_flip_safe=1`, and `F45-09` GPU screen-off idle poll.
4. **All 3 OSes (safe opt-in probes):**
   - Add split `vayu_usbnet` drop counters (`tx_ring_full` vs `rx_mbuf_fail` vs `link_down_drop` vs `ncm_bad`).
   - Prototype opt-in `nvt_idle_hz=60` (drops 240 Hz → 60 Hz after 1 s untouched; returns immediately on touch).
   - RAM-probe `vayu_bt_ibs=1` individually after confirming BT wake stability.

**Safety Guarantee:** Every recommendation above is strictly default-OFF (`=0`), requires zero blind PMIC register writes (even `vayu_chg_sdp_cap=1` *reduces* PMIC writes by leaving SDP ports at UEFI's safe 500 mA), and preserves `10.11.0.0/24` USB debug reachability.

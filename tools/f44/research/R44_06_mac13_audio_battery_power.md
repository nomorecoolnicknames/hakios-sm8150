# R44-06 — macOS 13.4 Audio, Battery/Power (`powerd`), Haptics & Sleep/Wake Audit

**Scope:** Read-only audit of:
- `gunwest:/home/gun/vayu-claude/part4/f43-probe/mac13-run/mac13_f43_5140.log` (19,018 lines, 3.1 MB) and screenshots `mac13_f43_{90,150,210,270,330}s.png`
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/` (kernel tree powering `mac13.f43`)
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/` (`build-macos.sh`, `HakiosAudioPlugin.c`, `HakiosAudio.plist`, `macos_audio_check.c`, `audio_userclient.h`)

No edits were made to `build`, `gunwest`, or the phone. No secrets are included.

---

## Executive Summary

| Subsystem | Status on `mac13-f43` | Headline Finding |
|---|---|---|
| **Audio (`coreaudiod` + `HakiosAudio.driver`)** | **Loaded, untested for playback/capture** | `adsp`, `WCD934x`, MBHC (`kern.macos_audio_jack=3`), `/dev/hakios-mic`, and `coreaudiod[136]` + `HakiosAudio.driver[143]` all started cleanly. `maudio-test` opened `HakiosAudioUserClient` (`ABI 2, 48000 Hz, 2ch`) but hung waiting for `"Vayu Speaker"` (driver publishes `"Built-in Speakers"`). |
| **Battery & Power (`powerd[35]`, `HakiosBattery`)** | **Live %/AC works; 159 error lines** | `powerd[35]` sees real PM8150B battery (`4%`, `3665–3702 mV`, `charging`, `33 °C`, ICL raised `500 → 900 mA`). Missing `vayu_battery_health=1` causes 53×3 = **159 `[batteryhealth]` error lines** (every 5 s). `Temperature` unit bug (`3300` centi-°C instead of deci-K) and missing `TimeRemaining` (`Time:0` while charging). |
| **CPUFreq / Thermal / GPU Idle** | **Severe throttling by SDP hold** | At `4%` SOC on SDP (`APSD 0x1`), **`SDP hold ON` pinned all 3 CPU clusters + L3 to row 0 (`300/710/825 MHz`) for the entire boot** (`98–100%` busy, `49–52.6 °C`), overriding `cpufreq_gov_prop=1`, `cpufreq_ui_floor=1`, and `cpufreq_busy_floor=1500`. GPU idle (`499 → 257 MHz`) worked cleanly. `macos_thermal=1` is OFF. |
| **Sleep / Wake / Display Sleep** | **No system sleep exercised; `cpu_suspend` absent** | `cpu_suspend=2` does **not exist** in `mac-f12/tree/`. `display_off_intf=1`, `touch_off_hz`, `wake_on_touch` are all OFF. `vayu-usbnet` had 1 boot suspend, 0 rewinds, stayed up. `270s`/`330s` 4 KB PNGs are NOT display sleep (WLED stayed ON; extrema `0..253`). |
| **Haptics (`vayu_haptic.c`)** | **Not enabled / no macOS client** | Zero `vayu-haptic:` lines in log. macOS `HakiosAudio.driver` does not expose or drive `/dev/hakios-haptic`. |
| **Buttons (`hakios.buttons.c`)** | **Working (polling only)** | PM8150 PON (power, vol-down) + GPIO6 (vol-up) polled at 16 ms (`39,119` reads, `6 µs` avg, `4` transient failures = 0.01%). No PMIC IRQ wake from sleep; `macos_vol_sync=1` OFF. |

---

## 1. Audio (`coreaudiod`, `HakiosAudio.driver`, `vayu_audio.c`, `vayu_jack.c`, `HakiosAudio.cpp`)

### 1.1 Evidence from `mac13_f43_5140.log`
- **Kernel bring-up succeeded:**
  - L725–734: `macos_audio_full=1`, `vayu_audio=4`, `vayu_audio_swap_lr=2`, `vayu_mic=1` (explicitly passed — `vayu_audio.c:6839` only sets `mic_arg="macos_audio_full=1"` if `!mic_ios`), `vayu_audio_dvc=52` (-6 dB), `vayu_audio_ear=1` at `vayu_audio_ear_dvc=46` (-18 dB), guard gain `12.000 dB`, AFE port `0x4001` (`vayu_mic_cold=1`).
  - L4847: `adsp: THE AUDIO DSP IS UP ("slave-kernel" 0x6)`
  - L5529: `vayu-audio: 3: THE AUDIO SERVICES ARE UP` (QRTR + APR `0x1290d` / `0x12906` OK).
  - L5574: `vayu-jack: J7: CHIP ID 01 00 08 01: WCD934x v1.1` (SLIMbus NGD `0x171c0000`, `MCLK 9.6 MHz`, PGD `0xcf`, IFD `0xce`).
  - L5737: `vayu-jack: J10: ready for the headphone path`
  - L5761: `vayu-jack: J11: MBHC armed: MECH 0x0614=bd RESULT_3 0x0619=10 STATUS1 0x0412=00 -> no plug` (23× `MBHC: alive, state 0, gen 0, RESULT_3 10, sw_det 0`).
  - L5764: `kern.macos_audio_jack 3`.
  - L5765–5766: `/dev/hakios-mic is made` (AFE `0x4001`, session 2, TX7/AMIC3, mono).
  - L5767: `vayu-audio: keep: vayu_sound_keep=1: vayu_sound=5 on demand ... down after 3000 ms without sound; the DVC at most index 52 (-6 dB)`.
- **`coreaudiod` & `HakiosAudio.driver` loaded cleanly:**
  - L6252–6259: `Core Audio Driver (HakiosAudio.driver)[143:913]` matched `HakiosAudioDevice`, extended sandbox for `HakiosAudioUserClient`, loaded `com.hakios.audio.macos`, ran `HakiosAudio_Create()` + `Initialize()`:
    - `hakios-audio: vayu_audio_swap_lr=2: the stream's left and right channels are exchanged here`
    - `hakios-audio: the kernel's path is on (macos_audio_full=1, kern.macos_audio_jack 3): Built-in Speakers, Headphones, Microphone`
    - `hakios-audio: the driver started: Built-in Speakers (stereo, the amplifiers' own volume), Headphones (the jack, while a plug is in), Microphone (the handset's), 48000 Hz`
  - L6599: `Using Mach Semaphores for OoP I/O.`
  - L6475–6777: `tccd[56]` verified `com.apple.audio.coreaudiod` (pid 136, uid 202) entitlement `com.apple.private.tcc.manager.check-by-audit-token` for `kTCCServiceMicrophone`.
- **Non-fatal `coreaudiod[136]` errors in log:**
  - L6437–6438: `[audio_dsp_manager] Can't determine device HW identifier` / `unable to load system configuration`.
  - L6575: `[plugin] AddInstanceForFactory: No factory registered for id F8BB1C28-BAE8-11D6-9C31-00039315CD46` (system AudioHAL plug-in UUID, not `HakiosAudio`).
  - L6323: `CMContinuityCaptureAudioDevice` duplicate class warning.
  - L6328: `ContinuityCaptureAudioPlugin` XPC `com.apple.continuitycaptureaudio.receiverhelper.xpc` invalidated.
- **`build-macos.sh` packaging:**
  - Lines 66–74, 202, 322, 330: builds `HakiosAudio.driver/Contents/MacOS/HakiosAudio` (ad-hoc signed, links `CoreFoundation`, `CoreAudio`, `IOKit`), copies `src/HakiosAudio.plist` to `Contents/Info.plist`, creates `Contents/Resources`, installs to `/Library/Audio/Plug-Ins/HAL/HakiosAudio.driver` with `0755`/`0644`.
  - `HakiosAudio.plist` declares `CFPlugInTypes`/`CFPlugInFactories` (`HakiosAudio_Create`), `AudioServerPlugIn_IOKitUserClients` = `["HakiosAudioUserClient"]`, and `AudioServerPlugIn_LoadingConditions` (`IOProviderClass = HakiosAudioDevice`).
  - Also builds `macos_audio_check` (`src/macos_audio_check.c`) into `/redwood/bin/` and `/Library/HakiOS/bin/`.
- **NO playback or capture ran during this boot:** Zero `vayu-audio: 4:`, `vayu-audio: 5:`, `sound goes to`, `hakios-audio: Built-in Speakers runs`, or `hakios-audio: the microphone runs` lines.

### 1.2 Concrete Audio Bugs & Gaps

| # | Severity | File & Line | Bug / Gap | Fix Spec |
|---|---|---|---|---|
| **A1** | **High** | `mac13_f43_5140.log:13090–13092` vs `HakiosAudioPlugin.c:126,691–692` | `com.hakios.maudio-test` Aqua agent opened `HakiosAudioUserClient` cleanly (`ABI 2, 48000 Hz, 2ch`) then blocked forever at `"waiting for Vayu Speaker"`. `HakiosAudioPlugin.c` publishes `"Built-in Speakers"` (UID `"HakiosBuiltInSpeakers"`), `"Headphones"` (`"HakiosHeadphones"`), `"Microphone"` (`"HakiosMicrophone"`). | Update `maudio-test` on Data volume (or run `macos_audio_check --select` which matches `SPEAKERS_UID = "HakiosBuiltInSpeakers"`). |
| **A2** | **High** | `iokit/Kernel/HakiosAudio.cpp:66–74` + `bsd/dev/vayu_audio.c:4507–4518,4521–4536` | **`clientClose()` kills active mic recording with no refcount.** `HakiosAudioUserClient::clientClose()` unconditionally calls `vayu_audio_mic_want(false)` (`ios_wants = 0`). Any second client opening and closing `HakiosAudioUserClient` (e.g., `maudio-test` at L13091, `macos_audio_check`) stops an active capture! Also `ios_wants` lacks atomic/mutex synchronization between `vayu_audio_mic_want()` and `ios_mic_open`/`ios_mic_close`. | Track a per-userclient `bool micWanted` member in `HakiosAudioUserClient` and maintain an atomic/locked refcount `ios_mic_clients` in `vayu_audio.c` (only clearing `ios_wants` when refcount drops to 0). |
| **A3** | **Medium** | `bsd/dev/hakios.audio.c:203–206,417–423` + `iokit/Kernel/HakiosAudio.cpp:104–108` | **Dropped frames silently reported as written.** `audio_play()` computes `stretch_lost += count - taken` but returns `void`. `hakios_audio_user_write()` always returns `0`, so `HakiosAudioUserClient` always returns `scalarOutput[0] = bytes / HAKIOS_AUDIO_FRAME` even when the kernel ring is full. | Return `uint32_t taken` from `audio_play()` → `hakios_audio_user_write()` (via out-param), and pass the real `taken` count to `arguments->scalarOutput[0]`. |
| **A4** | **Medium** | `mac13_f43_5140.log:733` + `bsd/dev/vayu_audio.c:6888–6915,6950–6956` | **Boot-args cap speaker at -6 dB & earpiece at -18 dB (12 dB L/R stereo imbalance!).** `mac13-f43` passed `vayu_audio_dvc=52` (-6 dB) and `vayu_audio_ear_dvc=46` (-18 dB), overriding `macos_audio_full=1`'s `DVC_TOP` (`55`, 0 dB) and `EAR_DVC_TOP` (`52`, -6 dB). Log line 733 also prints misleading text: `at DVC 46, -18 dB, which is its own ceiling EAR_DVC_TOP -6 dB`. | Drop explicit `vayu_audio_dvc=52`/`vayu_audio_ear_dvc=46` (or pass `55`/`52` if hardware-safe) so `macos_audio_full=1` sets both L/R cleanly. Fix the log format string in `vayu_audio.c:6950–6956` to only say `"which is its own ceiling"` when `ear_dvc_index == EAR_DVC_TOP`. |
| **A5** | **Medium** | `bsd/dev/vayu_audio.c:6885–6886,6954` | **`vayu_audio_amp=1` / `vayu_audio_xnu_tlmm=1` not verified active** in `mac13-f43` boot log (because no playback triggered `step_sound()`). Note `macos_audio_full=1` intentionally does **not** imply them. | Verify `mac13` boot-args explicitly include `vayu_audio_amp=1 vayu_audio_xnu_tlmm=1` and run a real tone playback test (`macos_audio_check --select --secs 2`) to confirm TAS2562/TAS2564 come up. |
| **A6** | **Low** | `mac13_f43_5140.log` + `bsd/dev/hakios.audio.c:397–402` | `macos_vol_sync=1` is NOT enabled (no `hakios-audio: macos_vol_sync=1:` line), so HAL volume change logs and `hakios_vol_osd_start()` (`vayu_vol_osd.c`) are inactive. (Note `vayu_audio.c:3165–3175` still handles `macos_volume_sysctl` and `vayu_jack_mute()` under `macos_full=1`.) | Add `macos_vol_sync=1` to mac13 boot-args if volume HUD diagnostics/logging are desired. |
| **A7** | **Low** | `userland/src/HakiosAudioPlugin.c:668` | Rejects any property address where `mElement != kAudioObjectPropertyElementMain` (per-channel element 1/2 queries return invalid/unknown). | Allow `mElement == 1 || mElement == 2` for stereo device properties if clients query per-channel volume/mute/channel-names. |
| **A8** | **Low** | `userland/src/HakiosAudioPlugin.c:1750–1769` | `read_jack()` clears `jack_present` only when `state == 0`, not when `state < 0` (sysctl failure leaves stale `Headphones` device listed). Also 200 ms polling means `jack_routed` can lag a route switch by up to 200 ms (double-attenuation or brief full-scale burst). | Change `state == 0` → `state <= 0` in `HakiosAudioPlugin.c:1760`. Consider pushing `kern.vayu_audio_route` via `HakiosAudioUserClient` status/property query during `start_io()`/`do_io_operation()` or shortening poll interval when active. |
| **A9** | **Low** | `userland/src/HakiosAudioPlugin.c:130` | `Microphone` object publishes no input gain/mute controls (`.volume = 0, .mute = 0`). | Optional: add a software input volume/mute control on `OBJECT_MICROPHONE` applying gain to captured S16 samples in `do_io_operation()` if System Settings input slider is desired. |

---

## 2. Battery & Power (`powerd[35]`, `hakios.battery.c`, `hakios.battery.cpp`)

### 2.1 Evidence from `mac13_f43_5140.log`
- **PM8150B live telemetry works:**
  - L95, L148, L237, L250–256: `battery: fuel gauge 4% (raw 10/255)`, `3665 mV`, `gauge current 6 mA (raw sign)` → `I=-6 mA` (drain), `33 C (rradc, subtype 19)`, `charger charging` (`CHARGER_STATUS_1 3`, `APSD 0x1` SDP).
  - L259–260: `vayu-chg: the input limit (0x21370): 0xa -> 0x12` (`500 mA → 900 mA`; AICL settled at `900 mA` at L10117).
  - Progression during run:
    - t≈0s: `4%, 3665 mV, I=-6 mA` (net drain)
    - t≈120s (L10118): `4%, 3663 mV, I=-43 mA` (net drain)
    - t≈180s (L10887): `4%, 3700 mV, I=+154 mA` (charging)
    - t≈240s (L11641): `4%, 3702 mV, I=+158 mA` (charging)
    - t≈300s (L14591): `4%, 3688 mV, I=+72 mA` (charging)
- **`powerd[35]` sees the battery and AC:**
  - L2138: `powerd[35:425] [battery] Found battery: 1`
  - L2145: `posted 'com.apple.system.powersources.attach'`
  - L2152: `posted 'com.apple.system.powermanagement.poweradapter'`
  - L2163: `Battery time remaining posted(0x1000000004fffff) Time:-1 Source:AC`
  - L2263: `posted 'com.apple.system.powersources.lowbattery'`
  - L2264: `Battery capacity change posted(0xb0004). Capacity:4 Source:AC`
  - L2265: `Power Source change. Source:AC`
  - L10734: `Battery time remaining posted(0x1000000004b0000) Time:0 Source:AC`
- **53×3 = 159 lines of `[batteryhealth]` spam** (L2158..18959, every 5 s):
  - `[batteryhealth] Invalid battery data`
  - `[batteryhealth] Persistent storage missing!`
  - `[batteryhealth] Failed to read battery health data`

### 2.2 Concrete Battery & Power Bugs & Gaps

| # | Severity | File & Line | Bug / Gap | Fix Spec |
|---|---|---|---|---|
| **B1** | **High** | `iokit/Kernel/hakios.battery.cpp:67–81,292–308,332–340` + `bsd/dev/hakios.battery.c:645,1351` | **`vayu_battery_health=1` is NOT enabled on `mac13-f43`.** Without it, `HakiosBattery` omits `BatteryData` dict (`DesignCapacity`, `CycleCount`, `StateOfCharge`, `Voltage`, `FccComp1/2`, `Qmax`, `WeightedRa`, `LifetimeData`), `CellVoltage`, `kIOPMPSBatteryHealthKey`, `kIOPMPSHealthConfidenceKey`, `DesignCycleCount9C`, `PermanentFailureStatus`, `MaxErr`, `DeviceName`, `Manufacturer`, `Model`, `Serial`, and `AdapterDetails.{Description,AdapterID}`. This directly drives `powerd[35]`'s `[batteryhealth] Invalid battery data` spam every 5 s. | Enable `vayu_battery_health=1` (default 5160 mAh BM53 design capacity) in `mac13` boot-args. Separately check which persistent path `powerd`'s `[batteryhealth] Persistent storage missing!` expects on macOS Data volume (likely `/var/db` / IORegistry/prefs). |
| **B2** | **Medium** | `iokit/Kernel/hakios.battery.cpp:274–357` | **Missing `TimeRemaining` / `AvgTimeToFull` / `AvgTimeToEmpty`.** `HakiosBattery::report()` never calls `setTimeRemaining()`. `powerd[35]` posts `Time:-1` (L2163) then **`Time:0 Source:AC`** (L10734) while charging at 4% — misleading macOS Menu Bar Battery ETA. | Compute an estimate when `current_ua != 0` and `full_uah > 0` (charging: `(full_uah - charge_uah) * 60 / current_ua`; discharging: `charge_uah * 60 / (-current_ua)`), else pass `setTimeRemaining(-1)` (or `0xffff` unknown sentinel) and set `AvgTimeToFull` / `AvgTimeToEmpty` accordingly. |
| **B3** | **Medium** | `iokit/Kernel/hakios.battery.cpp:233–234,291` + `bsd/dev/hakios.battery.c:574` | **`Temperature` unit mismatch.** `hakios.battery.c:574` stores `st.temperature_hundredths = sample.temperature_c * 100` (`3300` for 33 °C), and `hakios.battery.cpp:291` publishes it directly as `"Temperature"`. Apple's `AppleSmartBattery` / `IOPMPowerSource` uses **deci-Kelvin** (`temp_c * 10 + 2732` ≈ `3062` for 33 °C), while `LifetimeData.MinimumTemperature`/`MaximumTemperature` in `hakios.battery.cpp:233–234` use `200`/`350` (deci-Celsius). | Convert `"Temperature"` to deci-Kelvin (`(b->temperature_hundredths + 27315) / 10`) in `hakios.battery.cpp:291` (and check macOS 13.4 `pmset -g rawlog` / `ioreg -rn HakiosBattery` to confirm). Note: Menu Bar `%` and charging bolt are unaffected (they use `CurrentCapacity`/`MaxCapacity`/`IsCharging`/`ExternalConnected`). |
| **B4** | **Low** | `mac13_f43_5140.log` + `bsd/dev/hakios.battery.c:286–341,1338` | `macos_vbus_adc=1` NOT enabled — `AdapterDetails.AdapterVoltage` uses nominal 5 V instead of PM8150B ADC5 `usb_in_v_div_16` reading (`kern.hakios.battery_vbus_mv = -1`). | Add `macos_vbus_adc=1` to `mac13` boot-args (read-only ADC5 conversion). |
| **B5** | **Low** | `mac13_f43_5140.log:2276,2281` | `powerd[35]` logs `[pmSettings] No SC based prefs file found` and `[pmSettings] Failed to get the model name` at boot. | Non-blocking; ensure `/Library/Preferences/SystemConfiguration/com.apple.PowerManagement.plist` exists if custom sleep timers are desired. |

---

## 3. Sleep / Wake / Idle Power / Thermal (`vayu_cpufreq.c`, `hakios.thermal.cpp`, `vayu_adreno.c`, `vayu_display_power.c`)

### 3.1 Evidence from `mac13_f43_5140.log`
- **CPUFreq & SDP hold (`CRITICAL`):**
  - L8–33: `cpufreq_gov_prop=1`, `cpufreq_touch_boost_fix=1`, `cpufreq_ui_floor=1`, `cpufreq_busy_floor=1500`, `vayu_l3_hyst=1`, `vayu_l3_low=1` initialized cleanly (group 0: 1785 MHz, group 1: 2419 MHz, group 2: 2956 MHz, L3: 1612 MHz, DDR MC0/SH0 vote 16383).
  - L1402–1406: **`thermal: vayu: SDP hold ON: the slowest rows while a 500 mA PC port charges (cable in, APSD 0x1 = SDP, battery 4 %; below 50 % holds)`** → forced `group 0 -> row 0 (300 MHz)`, `group 1 -> row 0 (710 MHz)`, `group 2 -> row 0 (825 MHz)`, `L3 -> row 0` (`level 2`)!
  - Every governor summary (L1742..18998) stayed at **`rows 0/0/0`** with CPU busy up to **`100/100/100 %`** and SoC temp only **`46.3 → 52.6 °C`** (well below 75 °C throttle threshold).
- **GPU idle:**
  - L722: `vayu: gpu idle: on: 257 MHz after 500 ms with no submission (vayu_gpu_idle_speed=1, the boot speed 499)`.
  - Repeatedly dropped `499 MHz → 257 MHz` during idle windows and ramped back to `499 MHz` on submission (L10034, L10568, L10622, L11515, etc.). Worked cleanly.
- **Thermal sensors:**
  - 28/28 TSENS sensors valid (`41.1–48.8 °C` boot, `52.6 °C` peak). PMIC alarm stages `PM8150 0, PM8150B 0, PM8150L 0` (L1401).
  - **Zero `HakiosThermal:` lines** — `macos_thermal=1` is NOT enabled.
- **Sleep / Wake / USB / Display:**
  - `powerd[35]` saw `vm.darkwake_mode: 0 -> 0` (L2126), `Sleep timer 1 display timer 10` (L2352), `rootDomain clamshell state 4 -> 0` (L3855, L6042), `Display state: On` (L6059), `Created UserIsActive ... [System: PrevIdle DeclUser kDisp]` (L6103).
  - `loginwindow[55]` checked `PMDisplaySleepIsBlocked` → `NOT blocked` (L7605, L15577).
  - WLED backlight turned on at L3654 (`0x46 0x80 -> 0x80`) and never turned off during the run.
  - Screenshot extrema on `gunwest`: `90s/150s/210s` = `87235 B`, `(0, 152)`; `270s` = `4318 B`, `(0, 253)`; `330s` = `4517 B`, `(0, 248)` — **not** display sleep.
  - `vayu-usbnet`: `recovery: 0 rewinds, 1 suspends; the bus is on` throughout the entire run (zero disconnects or hangs).

### 3.2 Concrete Sleep / Wake / Power / Thermal Bugs & Gaps

| # | Severity | File & Line | Bug / Gap | Fix Spec |
|---|---|---|---|---|
| **P1** | **Critical** | `bsd/dev/vayu_cpufreq.c:880,1364–1396` + `mac13_f43_5140.log:1402–1406` | **SDP hold ignores `vayu_chg_enable=1`'s raised 900 mA ICL and throttles entire macOS boot to 300/710/825 MHz.** When battery is `< 50%` and `APSD == SDP`, `sdp_hold` stays ON unconditionally even though USBIN ICL is `900 mA` (and `cpufreq_busy_floor=1500` / `cpufreq_ui_floor=1` are overridden at L880). This makes macOS 13.4 boot & Aqua startup 3–5× slower (100% CPU saturated at 49–52 °C). | In `vayu_cpufreq.c:1375–1390`, either pass `vayu_sdp_slow=0` for bench runs or lower the threshold / consult `kern.hakios.battery_chg_ma` (e.g., skip SDP hold when `chg_ma >= 900` and AICL holds, or cap to level 1 instead of level 2). |
| **P2** | **High** | `mac-f12/tree/` (absent!) | **`cpu_suspend=2` is NOT implemented in the `mac13` (`mac-f12/tree/`) kernel** (0 hits for `cpu_suspend` across `bsd/` and `osfmk/`). Idle cores remain in WFI only; deep cluster/PSCI suspend is unavailable on macOS 13.4. | Backport `cpu_suspend` from the iOS kernel branch only after testing display-sleep + USB `vayu-usbnet` wake stability. |
| **P3** | **Medium** | `bsd/dev/vayu_display_power.c:108–124` + `mac13_f43_5140.log` | **Display-sleep power savings are all OFF** (`display_off_intf=1`, `touch_off_hz=N`, `wake_on_touch=1`, `wake_on_touch_hid=1`). Even when `vayu_wled=2` blanks the backlight on macOS display sleep, MDP `INTF1` keeps scanning `1080×2400@120 Hz` (~1.2 GB/s DRAM read) and touch polls at full rate. | Enable `display_off_intf=1 touch_off_hz=10 wake_on_touch=1 wake_on_touch_hid=1` one variable at a time and verify `display-power: on: INTF1 running again` on wake + USB `en2` stays alive. |
| **P4** | **Low** | `iokit/Kernel/hakios.thermal.cpp:55,69–75` + `bsd/dev/vayu_cpufreq.c:733–736` | `macos_thermal=1` is NOT enabled on `mac13-f43`, so `IOPMrootDomain` receives no `kIOPMThermalLevelWarningKey`, `HakiosThermalTemperature`, or `HakiosThermalLevel`. Also minor duplicate qualifier `const const OSSymbol *key;` at `hakios.thermal.cpp:55`. | Add `macos_thermal=1` to `mac13` boot-args and fix `const const OSSymbol *` → `const OSSymbol *`. |

---

## 4. Haptics (`vayu_haptic.c`) & Volume/Power Buttons (`hakios.buttons.c`)

### 4.1 Evidence & Gaps
- **Haptics (`bsd/dev/vayu_haptic.c`):**
  - **Not enabled** on `mac13-f43` (zero `vayu-haptic:` lines in log).
  - Driver supports `vayu_haptic=1` (read-only), `2` (test pulses), `3` (`/dev/hakios-haptic`, PM8150B LRA @ slave 3 `0xc000`, `2800 mV`, `5102 µs`), plus `vayu_haptic_node=1` (node-only).
  - **Gap H1:** macOS `HakiosAudio.driver` (`HakiosAudioPlugin.c`) has **no** haptic/actuator output path (unlike iOS's `audio_plugin.c` writing `/dev/hakios-haptic`), and macOS 13.4 has no native Taptic Engine HAL client for a phone LRA. Only explicit userspace writers (or a future HID/ForceTouch haptic bridge) would use `/dev/hakios-haptic`.
- **Volume & Power Buttons (`bsd/dev/hakios.buttons.c`):**
  - **Working cleanly** on `mac13-f43`: PM8150 PON (`ch 249`, `type 0x1 subtype 0x4`, power=`0x1`, vol-down=`0x2`) and PM8150 GPIO6 (`ch 262`, `type 0x10 subtype 0x11`, vol-up, input pulled up high).
  - Polled at `16 ms` (`60 Hz`): `0` presses, `39,119` SPMI reads, `6 µs` avg (`920 µs` max), `4` failed reads (`0.01%`, transient).
  - **Gap K1:** Polling-only (`hakios.buttons.c:984–993`) — no PMIC interrupt enabled, so power key cannot wake the SoC from true deep sleep (`cpu_suspend`) without adding PMIC IRQ routing (which requires PMIC writes to interrupt enable registers).
  - **Gap K2:** `macos_vol_sync=1` is OFF, so `vayu_vol_osd.c` HUD duration logging is disabled.

---

## 5. Recommended Priority Fix Queue (One Variable Per Run)

1. **Unblock CPU speed when charging low (`P1`):** Test `vayu_sdp_slow=0` (or fix `vayu_cpufreq.c:1375–1390` to respect raised 900 mA ICL) so macOS 13.4 isn't pinned at `300/710/825 MHz`.
2. **Silence `powerd[35]` `[batteryhealth]` storm (`B1`):** Add `vayu_battery_health=1` to `mac13` boot-args; check whether `Persistent storage missing!` clears or needs a Data volume backing file.
3. **Verify real audio playback & capture (`A1`, `A5`, `A4`):** Fix `maudio-test` device name (`"Vayu Speaker"` → `"Built-in Speakers"` / `"HakiosBuiltInSpeakers"`), confirm `vayu_audio_amp=1 vayu_audio_xnu_tlmm=1`, run `macos_audio_check --select --secs 2`, and align L/R DVC (`vayu_audio_dvc` / `vayu_audio_ear_dvc`) so stereo isn't skewed 12 dB.
4. **Fix `HakiosAudioUserClient` mic refcount & dropped-frame accounting (`A2`, `A3`).**
5. **Fix `HakiosBattery` `TimeRemaining` + `Temperature` units (`B2`, `B3`) and enable `macos_vbus_adc=1` (`B4`) + `macos_thermal=1` (`P4`).**
6. **Test display-sleep power saving (`P3`):** Enable `display_off_intf=1 touch_off_hz=10 wake_on_touch=1 wake_on_touch_hid=1` and verify clean wake without dropping USB `en2`.

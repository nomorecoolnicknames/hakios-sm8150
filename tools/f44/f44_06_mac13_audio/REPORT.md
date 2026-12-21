# F44-06 — macOS 13.4 Audio (`HakiosAudio` Mic Refcount, L/R Balance, Amp Auto-Enable, Drop Accounting & HAL Plugin)

**Deliverables directory:** `/home/vlad/brawl2/f44-work/f44_06_mac13_audio/`  
**Input audit:** [R44_06_mac13_audio_battery_power.md](file:///home/vlad/brawl2/f44-work/research/R44_06_mac13_audio_battery_power.md)  
**Safety policy:** Zero edits made to live `build` trees (`mac-f12/tree` and `f10-mac/ul/userland/src` timestamps unchanged). All kernel behavioral changes are **strictly opt-in behind boot-args (default `0`)**. No Codex, no DualSense, no secrets.

---

## 1. Deliverables

| File | Purpose |
|---|---|
| [vayu_mac13_audio_f44_logic.h](file:///home/vlad/brawl2/f44-work/f44_06_mac13_audio/vayu_mac13_audio_f44_logic.h) | Pure C11 freestanding (`<stdint.h>`, `<stdbool.h>`, `<stddef.h>`) logic header shared across XNU C, XNU C++ (`extern "C"`), macOS HAL C, and host unit tests. |
| [apply_f44_06_mac_audio.py](file:///home/vlad/brawl2/f44-work/f44_06_mac13_audio/apply_f44_06_mac_audio.py) | Idempotent, C/C++ brace-checked patcher targeting `mac-f12/tree` kernel files + `f10-mac/ul/userland/src/HakiosAudioPlugin.c` (+ optional `--maudio-test`). Includes `--check` and `--verify-2pass`. |
| [test_f44_06.c](file:///home/vlad/brawl2/f44-work/f44_06_mac13_audio/test_f44_06.c) | C11 ASan+UBSan host test suite covering every bug fix, opt-in boot-arg default-off behavior, boundary clamps, and null/overflow guards (13 test suites). |
| [REPORT.md](file:///home/vlad/brawl2/f44-work/f44_06_mac13_audio/REPORT.md) | This summary and verification report. |

---

## 2. Opt-In Boot-Arg Design (Default `0`)

All kernel behavioral changes default to **OFF (`0`)** so existing boot configurations remain unchanged until explicitly opted in (one variable per run):

- `macos_audio_f44=1` (default `0`): master switch enabling all F44-06 kernel fixes when paired with `macos_audio_full=1`.
- Individual per-feature overrides (all default `0`, implied `1` by `macos_audio_f44=1` unless explicitly set `=0`):
  - `macos_audio_mic_refcount=0|1` — A2 refcounted mic ownership (`HakiosAudio.cpp` + `vayu_audio.c`)
  - `macos_audio_drop_acct=0|1` — A3 real `taken` / `stretch_lost` drop accounting (`hakios.audio.c` + `HakiosAudio.cpp`)
  - `macos_audio_amp_auto=0|1` — A4/A5 amp+TLMM auto-enable (`vayu_audio_amp=1`, `vayu_audio_xnu_tlmm=1`, respecting explicit `=0`) + balanced stereo L/R (`DVC_TOP=55` / `EAR_DVC_TOP=52`)

---

## 3. Bug-by-Bug Fix Summary (R44-06 A1–A8)

| Bug | Target File(s) | Fix Implemented |
|---|---|---|
| **A1** (`maudio-test` `"waiting for Vayu Speaker"` hang) | `vayu_mac13_audio_f44_logic.h` + `apply_f44_06_mac_audio.py --maudio-test` | Confirmed `maudio-test` source is **not present** in `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/src/` (the current in-tree verification tool is `macos_audio_check.c`, which already matches `SPEAKERS_UID = "HakiosBuiltInSpeakers"`). Provided `vayu_mac13_audio_is_speaker_device()` matching `"Built-in Speakers"` / `"HakiosBuiltInSpeakers"` AND legacy `"Vayu Speaker"` / `"com.hakios.maudio.speaker"`, plus optional `--maudio-test <src>` patching in `apply_f44_06_mac_audio.py` (verified 2-pass on a mock source). |
| **A2** (`clientClose()` kills active mic with no refcount) | `iokit/Kernel/HakiosAudio.cpp:66-74,160-168` + `bsd/dev/vayu_audio.c:4506-4536` | Added `gMicRefLock` (`IOLock`), `gMicActiveClients`, and per-client `fMicWanted` (initialized in `initWithTask()`) in `HakiosAudioUserClient`. `clientClose()` only invokes `vayu_audio_mic_want(false)` when this client actually held a mic request (`fMicWanted == true`) **and** `gMicActiveClients` drops to `0`. Added synchronized `mic_wants_lock` + `ios_mic_clients` refcount + atomic `ios_wants` stores in `vayu_audio.c` across `vayu_audio_mic_want()`, `ios_mic_open()`, and `ios_mic_close()`. |
| **A3** (Dropped frames silently reported as written) | `bsd/sys/hakios.audio.h:84` + `bsd/dev/hakios.audio.c:186-225,416-423` + `iokit/Kernel/HakiosAudio.cpp:104-108` | Changed `audio_play()` to return actual `taken` frames via `vayu_mac13_audio_account_write()` (clamping sink over-reports and accurately accumulating `stretch_lost`, including no-sink drops under `f44_drop_acct`). Added `hakios_audio_user_write_ex(..., uint32_t *taken_out)` (preserving `hakios_audio_user_write()` ABI wrapper) and returned real `taken` in `arguments->scalarOutput[0]` in `HakiosAudio.cpp` so `HakiosAudioPlugin.c:1678-1679` sees real buffer pressure. |
| **A4** (12 dB L/R stereo imbalance & misleading ceiling log) | `bsd/dev/vayu_audio.c:6877-6973` | Unified DVC resolution through `vayu_mac13_audio_resolve_boot_cfg()`: enforces hardware ceilings `DVC_TOP=55` (0 dB) and `EAR_DVC_TOP=52` (-6 dB), eliminates >6 dB L/R skew (e.g. `52/46` -> `52/52` 0 dB imbalance; `55/46` -> `55/52` 6 dB hardware-safe ceiling; explicit earpiece mute `0` preserved), and fixes the log format at `:6950-6958` to print `"which is its own ceiling"` only when `ear_dvc_index == EAR_DVC_TOP` and `"below ceiling"` otherwise. |
| **A5** (`macos_audio_full=1` amp/TLMM auto-enable) | `bsd/dev/vayu_audio.c:123,5332,6877-6973` | Stored resolved `amp_enabled` in a file-static variable shared with `step_sound()` (`:5332`) and `swap_lr` logging (`:6964`). When `macos_audio_full=1` and opt-in `macos_audio_f44=1` (or `macos_audio_amp_auto=1`), implies `vayu_audio_amp=1` and `vayu_audio_xnu_tlmm=1` unless explicitly set to `=0` (explicit `=0` always wins). |
| **A7** (HAL rejects elements `1`/`2` for volume/mute) | `userland/src/HakiosAudioPlugin.c:668,882-890,1267-1345` | Replaced `mElement != kAudioObjectPropertyElementMain` with `vayu_mac13_hal_element_allowed()`, accepting elements `0, 1, 2` (Main, Left, Right) on volume & mute controls (get + settable + set + multi-element change notifications) and elements `1, 2` (`"Left"` / `"Right"`) for `kAudioObjectPropertyElementName` on stereo output devices while rejecting `>= 3`. |
| **A8** (`read_jack()` leaves stale `Headphones` on `< 0` error) | `userland/src/HakiosAudioPlugin.c:1748-1770` | Uses `vayu_mac13_jack_transition()` (`state <= 0` instead of `state == 0`) and `vayu_mac13_jack_route_active()` so any `kern.vayu_jack` sysctl failure (`state < 0`) clears both stale `jack_present` and `jack_routed` and notifies CoreAudio. |

---

## 4. Verification Results

All tests and patcher checks were run in isolated `/tmp` directories on `build` without touching any live tree:

1. **Patcher 2-Pass Idempotency + Brace Check against live `build` trees (`mac-f12/tree` + `f10-mac/ul/userland/src`):**
   - `pass1 changed=7, pass2 changed=0, all brace checks PASS` (and `pass1 changed=8, pass2 changed=0` with mock `maudio-test.c`).
   - Python syntax check (`py_compile`): **PASS**.
2. **Host C11 ASan+UBSan Suite (`test_f44_06.c`):**
   - **Clang 14** (`-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`): **13/13 PASS**.
   - **GCC 11** (`-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`): **13/13 PASS**.
3. **Freestanding C++14 Header Check (IOKit compatibility):**
   - **Clang++ 14** (`-std=c++14 -Wall -Wextra -Werror -fsanitize=undefined`): **PASS**.
4. **Live `build` Tree Integrity:**
   - Verified `stat` timestamps of all 5 target files on `build` remain unmodified.

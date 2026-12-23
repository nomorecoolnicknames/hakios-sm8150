# Track F47-03 Report — AirDrop Part 2: WCN3990 AWDL 5 GHz Social Channel (`149`/`44`), WMI `0x7006` (`tag 0x1a7`) Parser, STA-Safe Off-Channel Dwell & `i27`/`mac13` Parity

## 1. Root-Cause Findings from Live `i16-f46` Hardware Probe

Analysis of `gunwest:/home/gun/vayu-claude/part4/f46-probe/i16-f46-airdrop-live2/i16_f46_airdrop_live2_5140.log` and all three live trees (`i16-f12`, `vayu-shared` / `i27`, `mac-f12` / `mac13`) uncovered **five concrete bugs**:

1. **WCN3990 truncates `WMI_MGMT_TX_SEND` `desc_id` to 16 bits (`0x5a000001` -> `0x00000001`):**
   - `i16-f12/bsd/dev/vayu_wifi_awdl.c:388` sent `desc_id = 0x5a000000U | (awdl.desc & 0x00ffffffU)` (`104`-byte WMI TX at log line `23354`).
   - 1 ms later (`23357`–`23718`), WCN3990 replied with `event 0x7006 len 28` (`first tlv tag 0x1a7 len 20`) carrying `desc = 1, 2, 3, ..., 14` (upper 16 bits zeroed by WCN3990's internal 16-bit `msdu_id`/`desc_id`).
   - Because `vayu_awdl_wmi_rx()` matched only `(desc_id & 0xff000000U) == 0x5a000000U`, **0 of 53 completions matched**, leaving `kern.awdl_ctl` stuck at `tx_ok=0 tx_fail=0` and leaking every event into `vayu_sta_wmi_rx()` and `vayu_wifi_wmi.c`'s `(not parsed)` fallback.
2. **Wrong TLV field offset in `vayu_wifi_awdl.c` (`pdev_id` read as `status`):**
   - `WMI_TLV_MGMT_TX_COMPLETION_EVENTID (0x7006)` TLV `0x1a7` (len `20` = 5 × LE32) layout is `{desc_id (+0), status (+4), pdev_id (+8), ppdu_id (+12), ack_rssi (+16)}` (matching `vayu_wifi_sta.c:817` and `ath10k` `struct wmi_mgmt_tx_compl_event`).
   - `i16-f12/bsd/dev/vayu_wifi_awdl.c:765` read `status` from `p + 12` (`pdev_id`, always `0`) instead of `p + 8` (`status`), which would have falsely counted `status=1 (DISCARD)` as `tx_ok++`.
3. **Every single AWDL MGMT TX frame was rejected with `status = 1 (DISCARD)`:**
   - Live probe log lines `23357`–`23718` show `mgmt tx completion desc 1..14 status 1 (0 ok, 1 discard, 2 inspect, 3 no ack)`.
   - `en0` STA (`vdev 0`) was associated on **5 GHz ch `161` (`5805 MHz`)**, whereas `awdl_mgmt_tx()` sent `WMI_MGMT_TX_SEND` on `vdev 0` with hardcoded **`chanfreq = 2437` (2.4 GHz ch `6`)** while no off-channel dwell was active. WCN3990 firmware discards any `WMI_MGMT_TX_SEND` whose non-zero `chanfreq` mismatches the currently tuned channel (unlike `sta.c`/`ap.c`, which pass `chanfreq = 0` and get `status = 0`).
4. **No 5 GHz AWDL social channel (`149`/`44`), no off-channel passive RX dwell, and un-clamped `0x7001` RX:**
   - `REG_CHAN_LIST_CC` (`country CN`) permits 5 GHz channels `36/40/44/48/149/153/157/161/165`, yet `awdl.chan` stayed hardcoded to `6`.
   - With `vdev 0` parked on ch `161`, WCN3990 never tuned to `5745 MHz` (ch `149`) or `5220 MHz` (ch `44`) where Apple MacBooks/iPhones transmit AWDL Action frames (`af_rx = 0`, `other mgmt = 0`).
   - In `vayu_wifi_scan.c`, `mgmt_rx()` dropped all non-beacon/probe-resp frames into `sc.other_mgmt++`; in `vayu_wifi_awdl.c`, `0x7001` parsing did not clamp `TAG_ARRAY_BYTE` length to `hdr->buf_len` (leaving 4-byte TLV padding).
5. **`i27` (`vayu-shared`) & `mac13` (`mac-f12`) AWDL parity gaps:**
   - Both lacked `vayu_wifi_awdl_proto.h`, `awdl_tx_enabled()`, `IFEF_AWDL` + `in6_domifattach(awdl0)`, `AWDL_MGMT_FRAME_MAX = 64U` (still `384U`, exceeding WCN3990's 64B inline limit), `DECAP_NATIVE_WIFI` (`decap == 1`), static TX/RX staging (3 KB stack frame in `awdl_ifnet_output()`), and `0x7006` completion parsing.
   - Both `vayu-shared/bsd/dev/vayu_wifi_ap.c:1434` and `mac-f12/bsd/dev/vayu_wifi_ap.c:1422` unconditionally returned `1` on `EV_MGMT_TX_COMPL`, swallowing AWDL and STA completions whenever `vayu_wifi_ap=1`.

---

## 2. Implemented Fixes (Strictly Opt-In, Default `0` = Exact Legacy Behavior)

All new behavior is gated behind **`vayu_airdrop_f47=1`** (with optional **`vayu_awdl_chan=149|44|6`** and **`vayu_awdl_dwell_ms=0|20..80`**, default `40 ms`). When `vayu_airdrop_f47=0`, every modified code path preserves exact legacy behavior and never alters `en0` STA Wi-Fi.

| Fix | Files | Details |
|---|---|---|
| **1. WMI `0x7006` (`tag 0x1a7`) Parser & Dual 32/16-bit `desc_id`** | `vayu_awdl_f47_logic.h`, `vayu_wifi_wmi.c`, `vayu_wifi_ap.c`, `vayu_wifi_awdl.c` | Parses TLV `0x1a7` (`desc_id` at `+0`, `status` at `+4`, `pdev_id` at `+8`, `ppdu_id` at `+12`, `ack_rssi` at `+16`) in `vayu_wifi_wmi.c` -> `vayu_awdl_mgmt_tx_compl(desc_id, status)`. Tags AWDL with `0x5a005a00 \| (seq & 0xff)` and AP with `0x41004100 \| (seq & 0xff)` plus an 8-slot inflight ring so both 32-bit and WCN3990 16-bit-truncated echoes route unambiguously while preserving AP `0x41000000` and STA `1..0x3fff`. Reports real `tx_ok`, `tx_fail`, `last_st` in `kern.awdl_ctl`. |
| **2. 5 GHz Social Channel (`149`/`44`) & OPCLASS Band Matching** | `vayu_awdl_f47_logic.h`, `vayu_wifi_sta.c`, `vayu_wifi_scan.c`, `vayu_wifi_awdl.c` | Queries `vayu_sta_current_chan()` & `vayu_scan_freq_allowed()`. When `en0` is on 5 GHz (e.g. ch `161`), automatically selects ch `149` (`5745 MHz`, OPCLASS `0x7c95`) or EU/JP ch `44` (`5220 MHz`, OPCLASS `0x732c`), or ch `6` (`2437 MHz`, OPCLASS `0x5106`) on 2.4 GHz; honors `vayu_awdl_chan=` and runtime `kern.awdl_ctl="chan N"`. Uses `chanfreq = 0` when `sta_chan == awdl_chan`, and defers mismatched off-channel TX outside dwell windows to eliminate `status=1` discards. |
| **3. STA-Safe Off-Channel Dwell & Action Frame RX Dispatch** | `vayu_awdl_f47_logic.h`, `vayu_wifi_scan.c`, `vayu_wifi_awdl.c` | Schedules brief passive `WMI_START_SCAN_CMDID (0x3001)` dwells with isolated `scan_id = 0xa047` (routed cleanly out of `vayu_wifi_scan.c:scan_event()` without touching iOS scan `0xa001`), `dwell_ms = 40` (`[20..80]` ms, `< 1` AP beacon interval of `102.4 ms`), **1 channel per dwell** while `en0` STA is associated (`2000 ms` cadence, weighted `149/149/44/6`), skipped whenever STA is joining, iOS scan is running, SoftAP is up, display is off, or `tx_consec_fail > 0`, with stuck-scan watchdog + exponential backoff to `10 s`. Transmits PSF/MIF on-channel right inside `FOREIGN_CHANNEL` via non-reentrant `ops->wait()` in `vayu_awdl_poll()`. Clamps `0x7001` RX to `hdr->buf_len` and forwards `0xd0` Action frames from both `vayu_awdl_wmi_rx()` and `vayu_wifi_scan.c:mgmt_rx()` -> `vayu_awdl_rx_action()`. |
| **4. Full `i27` (`vayu-shared`) & `mac13` (`mac-f12`) Parity** | `apply_f47_03_awdl_5ghz.py` | Ports `vayu_wifi_awdl_proto.h`, `awdl_tx_enabled()`, `IFEF_AWDL` + `in6_domifattach(awdl0)` (verified `_in6_domifattach` & `_ifnet_set_eflags` in i27 kernel binary), `AWDL_MGMT_FRAME_MAX = 64U`, static TX/RX buffers, `DECAP_NATIVE_WIFI`, 71B Sync TLV, Election v2, selective AP `0x7006` routing, and all F47-03 features while preserving `i27`'s `vayu_dma_compat.h`/`vayu_display_power.h` and `mac13`'s `awdl_hb_*`/`vayu_wifi_persist` hooks. |

---

## 3. Deliverables

Located strictly in `/home/vlad/brawl2/f47-work/f47_03_airdrop_awdl_5ghz/`:
- `vayu_awdl_f47_logic.h` — Freestanding C11 logic header (GCC + Clang + XNU clean)
- `apply_f47_03_awdl_5ghz.py` — Self-contained 2-pass idempotent, brace-checked patcher for `i16-f12`, `vayu-shared` (`i27`), and `mac-f12` (`mac13`)
- `test_f47_03.c` — Host C11 ASan+UBSan test suite (5 suites, runs both standalone and proto-integrated)
- `REPORT.md` — This report

---

## 4. Verification Results

- **Unit tests (GCC 11.4 & Clang 14.0, `-std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined`):**
  - Standalone GCC: **PASS** (5/5 suites, 0 warnings, 0 sanitizer errors)
  - Standalone Clang: **PASS** (5/5 suites, 0 warnings, 0 sanitizer errors)
  - Proto-integrated (`+ vayu_wifi_awdl_proto.h`) GCC: **PASS** (5/5 suites, 0 warnings, 0 sanitizer errors)
  - Proto-integrated (`+ vayu_wifi_awdl_proto.h`) Clang: **PASS** (5/5 suites, 0 warnings, 0 sanitizer errors)
- **2-pass idempotency & brace-balance verification on ephemeral `/tmp` copies (cleaned on exit; live trees 100% untouched):**
  - `i16-f12` (`target=i16`): Pass 1 -> `9 modified, 1 unchanged`; Pass 2 -> `0 modified, 10 unchanged`
  - `vayu-shared` (`target=i27`): Pass 1 -> `10 modified, 0 unchanged`; Pass 2 -> `0 modified, 10 unchanged`
  - `mac-f12` (`target=mac13`): Pass 1 -> `10 modified, 0 unchanged`; Pass 2 -> `0 modified, 10 unchanged`

## 5. Recommended RAM-Probe Boot-Args

```text
vayu_airdrop_f47=1 vayu_awdl_dwell_ms=40
```
- Optional channel pin: `vayu_awdl_chan=149` (or `44` / `6`).
- Diagnostic readout: `sysctl kern.awdl_ctl kern.vayu_wifi_sta` — expect `f47=1 ch=149 freq=5745 opc=0x7c95`, `dwell=N/N`, `oc_tx>0`, real `tx_ok`/`tx_fail`/`last_st`, and `af_rx>0` / `peers>0` with `en0` STA staying stably associated on ch `161`.

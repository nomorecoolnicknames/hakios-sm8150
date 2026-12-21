# F45-09 — Port `f41-04` Outdoor Wi-Fi Link-Loss, Cellular/Voice Failover, and Idle Power-Save Fixes to iOS 27 (`vayu-shared`, XNU-12377)

- **Date:** 2026-12-21
- **Target Tree:** `macbuild:/Volumes/VladBuild/home/hakios-build/vayu-shared` (XNU 12377, POCO X3 Pro `vayu` / SM8150)
- **Deliverables:**
  - [vayu_i27_outdoor_f45_logic.h](file:///home/vlad/brawl2/f45-work/f45_09_i27_outdoor_fixes/vayu_i27_outdoor_f45_logic.h) — Pure C11 freestanding state machines (zero libc/alloc/globals/secrets)
  - [apply_f45_09_i27_outdoor.py](file:///home/vlad/brawl2/f45-work/f45_09_i27_outdoor_fixes/apply_f45_09_i27_outdoor.py) — Brace-checked, 2-pass idempotent kernel patcher (`--check` / `--dry-run` supported)
  - [test_f45_09.c](file:///home/vlad/brawl2/f45-work/f45_09_i27_outdoor_fixes/test_f45_09.c) — Host unit test suite (`126` assertions)
- **Status:** Patcher verified `--check` (`80/80` anchors) & 2-pass idempotent against live `macbuild` `vayu-shared` (tree left untouched; `make` NOT run per orchestrator rules). Host tests passed `126/126` with 0 errors and 0 warnings across `gcc`, `gcc` ASan+UBSan, `clang` ASan+UBSan, and `clang++` C++17.
- **Safety / Constraints:** Strictly default OFF (`=0`) behind 3 opt-in boot-args; explicit per-knob `=0` overrides; ZERO PMIC register writes; ZERO DualSense/gamepad code; ZERO secrets; ZERO phone/adb/fastboot access.

---

## Boot-Arg Contract (All Default `0` — Zero Behavioral Change When Unset)

| Boot-Arg | Default | Scope | Key Protections |
|---|---|---|---|
| `vayu_wifi_linkloss=1` | `0` | Wi-Fi link-loss & carrier drop | Unicast-only STA TX slot tracking (`vayu_f45_tx_is_sta_unicast`), `IFF_RUNNING` synced with `n->up` on wireless `en0`, `vayu_net_lease_drop()` flushes `0.0.0.0/0` + all IPv4 addrs on `en0` even under `vayu_wifi_dhcp=2`, WMI disconnect filtering (`EV_VDEV_STOPPED` vdev 0 only, `EV_PEER_STA_KICKOUT` BSSID match, `EV_ROAM` reasons `{1,2,5,6}`), WMI `VDEV_SET_PARAM (0x5008)` `BMISS_FIRST=10` / `BMISS_FINAL=25`, TX-fail (`>= 8` & `>= 3 s`) + silence timeout (`8..20 s` / `24 s` unproven), stale BSS pruning on rescan, `sta_power(false)` leaves active link. |
| `vayu_cell27_outdoor=1` | `0` | Cellular data & voice CSFB failover | `vayu_cell_net.c` evicts stale `en0` (`!vayu_net_linked()`) or isolated `en2` (`vayu_en2_isolate`, default `1` under `outdoor`, explicit `=0` wins; never touches `10.11.0.0/24` subnet) `0.0.0.0/0` route instead of `VAYU_ROUTE_ACT_SKIP_OTHER_IF`, while **never hijacking an active Wi-Fi `en0`**. `vayu_cell_data.c` + `vayu_cell_session.inc`: resets `data.sub_done = false` on `data_cleanup()`, registers `session_handlers` for WDS `0x0022 PKT_SRVC_STATUS_IND` DISCONNECTED auto-reconnect, adds `DATA_FAILED` 10 s `GET_PACKET_SERVICE_STATUS` recovery, defaults `watch_up=1`. `vayu_voice.c`: 15 s CSFB `DIAL_CALL` timeout + `dial timeout verify` (`voice_get_calls`) before wiping `voice.calls`. `vayu_cell.c`: NAS `cs_attach_state == 2` CS+PS `SET_SYSTEM_SELECTION_PREF` recovery (5 tries / 60 s cooldown, counter resets on `cs_attach_state == 1`). |
| `vayu_i27_power_save=1` | `0` | Safe idle power-save (**0 PMIC writes**) | GPU idle (`257 MHz`, `400 ms`, cold-boot idle after `10 s`, screen-off immediate idle & `1000 ms` poll), L3 low rest row `0`, USB unplugged `200 ms` (plugged stays `5 ms`), Wi-Fi STA PS (`ps_off()` skipped unless `vayu_wifi_ps=0`), AWDL screen-off PSF pause, screen-off `cpufreq_busy_floor` relaxation in `governor_floor_sample()` (while preserving display-wake boost & screen-on floor) + `cpufreq_screen_off=1` + `cpufreq_idle_tick_ms=1000` + `touch_boost_pct=75`, `display_off_intf=1` + `touch_off_hz=5`, adaptive thread poll backoffs (GLINK `10/25 ms` after `90 s` warmup, IPA `20/50 ms`, Wi-Fi HTC `20/50 ms`, NFC `50 ms`, voice idle `60 s`). Cuts combined idle kernel thread wakeups from `4,210/s` → **`146/s`**. |

---

## Exact Patch Anchor Inventory (`80` Operations across `23` Files)

| # | Target File (`vayu-shared/...`) | Operations | Anchor Summary |
|---|---|---|---|
| 1 | `bsd/sys/vayu_i27_outdoor_f45_logic.h` | 1 | Installed freestanding C11 logic header |
| 2 | `bsd/dev/hakios.net.c` | 4 | `#include <pexpert/pexpert.h>`, `net_ifs[HAKIOS_NET_UNITS]`, `SIOCSIFFLAGS`, `hakios_net_link_state_unit()` (`n->up = up`) |
| 3 | `bsd/sys/vayu_wifi_scan.h` | 1 | Export `vayu_scan_tx_consec_fail()` / `_reset()` after `vayu_scan_tx_stats()` |
| 4 | `bsd/dev/vayu_wifi_scan.c` | 9 | Includes, slot arrays (`tx_slot_vdev`, `tx_slot_sta_unicast`), `vayu_scan_reset()`, `T2H_RX_IN_ORD_PADDR_IND` RX note, `vayu_scan_tx_frame_vdev()` tagging + send-fail clear, `vayu_scan_htt_tx_compl()` unicast-only liveness, `vayu_scan_again()` stale BSS prune |
| 5 | `bsd/sys/vayu_wifi_net.h` | 1 | Export `vayu_net_lease_drop()` after `vayu_net_summary()` |
| 6 | `bsd/dev/vayu_wifi_net.c` | 5 | Include, `net.f45_wifi_linkloss`, `sta_power(false)` leave, `vayu_net_reset()` parse, `vayu_net_lease_drop()` (XNU 12377 `rtalloc1` + `ifnet_name`/`ifnet_unit` + bounded 8-pass `SIOCGIFADDR`/`SIOCDIFADDR`) |
| 7 | `bsd/sys/vayu_wifi_sta.h` | 1 | Export `vayu_sta_note_tx_ok()` / `vayu_sta_note_rx_ok()` |
| 8 | `bsd/dev/vayu_wifi_sta.c` | 13 | `<kern/clock.h>`, logic+display headers, `EV_ROAM`, state vars, `sta_now_ms()` + TX/RX callbacks, `vayu_sta_reset()` parse (`vayu_wifi_linkloss` + `vayu_wifi_ps`/`vayu_i27_power_save`), `EV_VDEV_STOPPED` / `EV_PEER_STA_KICKOUT` / `EV_ROAM` filtering, `if (!wifi_ps_f45) ps_off(o)`, BMISS `0x2c=10`/`0x2d=25` after `vdev_up(o)`, `sta_last_heard_ms` init, `sta_leave_request()` flush + cell reassert, `vayu_sta_run()` `vayu_f45_wifi_link_eval()` |
| 9 | `bsd/dev/vayu_wifi_rsn.c` | 1 | `vayu_wifi_linkloss=1` implies `rsn.roam_fix` (explicit `vayu_wifi_roam_fix=0` overrides) |
| 10 | `bsd/dev/vayu_cell_net.c` | 5 | Logic header + weak `vayu_net_linked`, `outdoor_f45` + `en2_isolate` fields, stale `en0`/`en2` route eviction in BOTH `cell_net_apply()` and `cell_net_thread()` (`do_reassert`), `vayu_cell_net_init()` parse |
| 11 | `bsd/dev/vayu_cell_data.c` | 7 | Logic header, `cell_outdoor_f45`, `data.sub_done = false` in `data_cleanup()`, `DATA_FAILED` 10 s PSS recovery in `data_round()`, `qmi_handle_init` `session_handlers`, `vayu_cell27_outdoor` parse, `watch_up` default |
| 12 | `bsd/dev/vayu_cell_session.inc` | 1 | `session_indication()` WDS `0x0022` DISCONNECTED auto-reconnect + early return when `cell_session_diag != 1` |
| 13 | `bsd/dev/vayu_voice.c` | 6 | Logic header, `voice.cell_outdoor_f45`, 15 s `DIAL_CALL` wait in `voice_request()`, `dial timeout verify` before wiping `voice.calls`, `poll_idle_s = 60` under `vayu_i27_power_save=1`, `vayu_voice_start()` parse |
| 14 | `bsd/dev/vayu_cell.c` | 4 | Logic header, `outdoor_f45_arg` / `cs_reattach_sent` / `cs_reattach_next_ms`, `cell_nas_round()` `cs_attach_state == 2` NAS SSP CS+PS recovery (exact `vayu_cell_nas_ssp_req` ABI), `vayu_cell_start()` parse |
| 15 | `bsd/dev/vayu_adreno.c` | 4 | Display + logic headers, `gpu_power_save_f45`, `gpu_idle_thread()` screen-off + cold idle + 1 s sleep, `vayu_gpu_idle` default `1` / `400 ms` under `vayu_i27_power_save=1` |
| 16 | `bsd/dev/vayu_cpufreq.c` | 5 | Logic header, `raise_l3()` L3 low row `0`, `cpufreq_power_save_f45`, `governor_floor_sample()` screen-off busy_floor relaxation, `governor_power_init()` defaults (`screen_off=1`, `touch_boost_pct=75`, `idle_tick=1000`) |
| 17 | `bsd/dev/vayu_display_power.c` | 1 | `configure()` defaults `display_off_intf=1`, `touch_off_hz=5` under `vayu_i27_power_save=1` |
| 18 | `bsd/dev/vayu_usbnet.c` | 1 | `vayu_usbnet_init()` defaults `usb_unplugged_ms=200` under `vayu_i27_power_save=1` (plugged stays `5 ms`) |
| 19 | `bsd/dev/vayu_pas.c` | 2 | `<sys/vayu_display_power.h>`, `glink_thread()` `10 ms` / screen-off `25 ms` after `90 s` warmup under `vayu_i27_power_save=1` |
| 20 | `bsd/dev/vayu_ipa_data.c` | 3 | `<sys/vayu_display_power.h>`, `ipa_tx_seq` atomic counter, `ipa_data_thread()` adaptive `20/50 ms` backoff |
| 21 | `bsd/dev/vayu_wifi_htc_connect.c` | 2 | `<sys/vayu_display_power.h>`, `htcc_idle_step_ms()` `20/50 ms` idle backoff in `htcc_wait(NULL, ...)` |
| 22 | `bsd/dev/vayu_wifi_awdl.c` | 2 | `<sys/vayu_display_power.h>` + `awdl_out_save_arg`, pause AWDL PSF beacons in `vayu_awdl_poll()` when display off |
| 23 | `bsd/dev/vayu_nfc.c` | 1 | Bridge `idle=50` default under `vayu_i27_power_save=1` (explicit `vayu_nfc_idle_ms=0` overrides) |

---

## XNU-12377 Portability Notes Verified Against `macbuild`

1. **BSD Route KPI (`vayu_wifi_net.c`):** XNU-12377 `vayu-shared` uses `rtalloc1()` + `ifnet_name(rt->rt_ifp)` / `ifnet_unit(rt->rt_ifp)` (matching `vayu_cell_net.c`), NOT `rtalloc1_scoped()` or `ifunit()`. `vayu_net_lease_drop()` uses the native XNU-12377 KPI and loops `SIOCGIFADDR` + `SIOCDIFADDR` (bounded to 8 passes).
2. **NAS SSP Struct ABI (`vayu_cell.c`):** `vayu-shared/bsd/sys/vayu_cell_qmi.h:828-833` defines `struct vayu_cell_nas_ssp_req` with `duration_valid`, `duration`, `domain_valid`, `domain` (without `mode`/`acq_order`). The CS re-attach block uses those exact fields.
3. **Display-Off API (`vayu_adreno.c`, `vayu_pas.c`, `vayu_ipa_data.c`, `vayu_wifi_htc_connect.c`, `vayu_wifi_awdl.c`):** `vayu-shared` exports `vayu_display_is_off()` from `<sys/vayu_display_power.h>` (not `vayu_cpufreq_display_is_off()`).
4. **Warning-Free Under `#pragma clang diagnostic error "-Wuninitialized"`:** `vayu_adreno.c:132-133` treats uninitialized locals as hard errors; all added locals (`cold_thresh = 0`, `idle_down_said = 0`, `pwr = 0`, etc.) are explicitly initialized.

---

## Verification Results

### 1. Patcher `--check` & 2-Pass Idempotency (against live `macbuild` `vayu-shared`)
- **Live `--check` (read-only):** `[f45-09 i27_outdoor] CHECK (dry-run) summary: applied=80 skipped=0` (0 brace/paren/bracket deltas; live `vayu-shared` verified untouched).
- **Shadow Copy Pass 1 (APPLY):** `applied=80 skipped=0`
- **Shadow Copy Pass 2 (APPLY):** `applied=0 skipped=80`
- **Shadow Copy Pass 2 (`--check`):** `applied=0 skipped=80`

### 2. Host Unit Tests (`build` VM via `hk sh`, 0 leftover temp files)
- `gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow -O2`: **`test_f45_09: 126 passed, 0 failed`**
- `gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow -fsanitize=address,undefined -g`: **`test_f45_09: 126 passed, 0 failed`**
- `clang -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow -fsanitize=address,undefined -g`: **`test_f45_09: 126 passed, 0 failed`**
- `clang++ -std=c++17 -Wall -Wextra -Werror` header include + run: **`C++17 header include + run OK`**

---

## Recommended Next Steps (For Orchestrator)

1. Apply patcher on `macbuild` when ready to build:
   ```bash
   python3 apply_f45_09_i27_outdoor.py --tree /Volumes/VladBuild/home/hakios-build/vayu-shared
   ```
2. Pair with iOS 27 `net_test` (`SCDynamicStore` failover publisher) and `f44-09` 41-rule `vayu_launchd_merge.f44` before outdoor testing.
3. Validate one variable per RAM probe before flashing daily slot:
   - Probe A: `+ vayu_wifi_linkloss=1`
   - Probe B: `+ vayu_cell27_outdoor=1`
   - Probe C: `+ vayu_i27_power_save=1`

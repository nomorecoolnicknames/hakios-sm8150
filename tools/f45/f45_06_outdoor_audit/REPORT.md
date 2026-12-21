# F45-06 — Comprehensive Outdoor Street-Test Audit (`iOS 16.5` & `iOS 27`)

- **Date:** 2026-12-21
- **Target Device:** POCO X3 Pro (`vayu`, SM8150, `11cc4e72`)
- **Audited Flashed Baseline:**
  - **iOS 16.5 (`i16-f43b`, `boot`/`sde49`):** `triboot-f43b-i16-daily-flash.img` (`5c988c27…`) — `✅ FLASHED & COLD-BOOTED (+108.2 s)`
  - **iOS 27 (`i27-f43b`, `sda34@6275072`):** `hkboot-ios27-f43b-daily.slot` (`d2d36b9a…`) — `✅ FLASHED`
- **Source Scope Audited:** `f37-outdoor-tests/`, `f39-work/`, `f40-work/`, `f41-work/`, `f42-work/`, `f43-work/`, `f44-work/`, `hackios-xnu-kernel-vayu/xnu/hakios.patch`, `reports/HARDWARE-OS-MATRIX.md`, `reports/f37-outdoor-fixes.md`, `reports/f41-results.md`, `reports/f42-results.md`, `reports/f43-results.md`, `STATE.md`.
- **Verification Discipline:** Note exact distinction between:
  - **Flashed & Live** (active in `i16-f43b` / `i27-f43b` on phone)
  - **Code/Patcher Only** (exists in `f41..f44` workdirs, NOT yet built/staged/flashed/enabled)
  - **Unfixed Root Cause** (still broken in current code or missing entirely)
- **Safety / Constraints:** Zero phone/adb/fastboot access, zero DualSense/gamepad code, zero secrets.

---

## Executive Matrix (5 Outdoor Failures × Both OSes)

| # | Outdoor Failure | iOS 16.5 (`i16-f43b`, flashed) | iOS 27 (`i27-f43b`, flashed) |
|---|---|---|---|
| **1** | **Wi-Fi "always connected" outdoors** | **⚠️ PARTIAL** — `f37` + `f41-04` fixes (`vayu_wifi_linkloss=1`) are in `i16-f43b` cmdline (`i16_f43_cmdline_delta.txt:87`), but **unverified outdoors**; `configd` `State:/Network/Service/<wifi>/IPv4` / `Link` stale lease race remains after `SIOCDIFADDR`, and `net_test.m` fails *open* (`return true`) if `kern.vayu_wifi_sta` fails. | **❌ UNFIXED** — **ZERO** of `f41-04`'s Wi-Fi link-loss fixes (`W1`–`W4`: unicast-only TX slot tracking, `IFF_RUNNING` sync, `vayu_net_lease_drop()` under `dhcp=2`, WMI disconnect filtering, `BMISS` params) were ported to `vayu-shared`. `f43-06` only added `vayu_cell_net_reassert_default()` calls on `sta_leave` / `ap_left`. |
| **2** | **Mobile internet (`pdp_ip0`) failed** | **⚠️ PARTIAL** — `WDA DL agg=0`, `flt_lift=1`, `vayu_cell_failover=1`, `net_test.m` `PrimaryRank="First"`, and stale RFC1918 DNS guard are wired in `i16-f43b`, **BUT** (a) **`vayu_en2_isolate=1` was dropped** from `i16_f43_cmdline_delta.txt:87`, (b) `apply_f41_04_i16_kernel.py:844` forgets to set `data.wda_dl_agg = 0` from `vayu_cell_failover=1` (relies on `vayu_f37=1`), and (c) real outdoor LTE data traffic off Wi-Fi is still **untested**. | **❌ MOSTLY UNFIXED** — `f43-06` flashed `pdp_ip0` (`IFT_CELLULAR`) + `flt_lift` + `WDA normalize` + `en0`-safe route check, **BUT** (a) **NO `net_test.m` port exists for iOS 27** (`SCDynamicStore` `State:/Network/Service/<pdp>/IPv4`, `DNS`, `PrimaryRank="First"` failover are completely absent), (b) `vayu_cell_net.c` never evicts a stale `en0`/`en2` default route, and (c) `vayu_cell_data.c` lacks `f37`'s `sub_done = false` reset, WDS `0x0022` disconnect auto-reconnect, and `DATA_FAILED` 10 s recovery. |
| **3** | **Voice calls failed** | **⚠️ PARTIAL** — `mic_paused_for_call`, `apphangd` 12 s CSFB grace + `explicit_dial_err`, `vayu_voice` 15 s dial timeout + CS path 3/VoLTE path 2 fix, `cs_attach_state == 2` reset, and E.164 `+` sanitizer are in `i16-f43b`, **BUT** `callstatecontroller` still fell back to `manual` XPC interface in `f37b` (`reports/f37-outdoor-fixes.md:130`), and **no real carrier voice call on `250-02` has been confirmed**. | **❌ UNFIXED (userland/CSFB gaps)** — `vayu_call_mic_share=1` (`f43-03`) and `vayu_voice.c` `f42-03` audio-path/gen-bump (`f43-06`) are in `i27-f43b`, **BUT** (a) `ctshimd.f43.i27` / `apphangd.f43.i27` are only compiled by `f43_06/build_f43_06_cell_daemons.sh` and **NOT verified launched/registered in `i27-f43b`**, (b) `vayu_voice.c` on `i27` lacks the 15 s `DIAL_CALL` CSFB timeout + timeout verify, and (c) `vayu_cell.c` lacks `cs_attach_state == 2` CS re-attach recovery. |
| **4** | **Phone got hot & drained battery fast** | **⚠️ PARTIAL** — `i16-f43b` restores `vayu_f37=1` + `vayu_i16_power_save=1` + `cpu_suspend=2` + `fb_120_idle=1` (bringing wakeups from `~4,210/s → ~146/s`, verified `39.6 °C / -8 mA` on bench in `f37b`). **Residual:** `vayu_i16_power_save=1` has NOT been power-profiled outdoors with LTE + GPS + screen-on, and `vayu_wifi_out_save` / `awdl_pause` / `vayu_glink_idle_ms` need thermal logging off USB. | **❌ UNFIXED (Major Thermal Drain)** — `launchd` PID 1 still burns **`~93%` CPU** on `i27-f43b` (`f44-09` 41-rule `vayu_launchd_merge.f44` is **NOT flashed**); **ZERO** of `f41-04`'s `vayu_i16_power_save` stack (`vayu_gpu_idle=1`, `vayu_l3_low=1`, `vayu_ddr_off_vote=4096`, `glink`/`ipa`/`wifi_htc`/`nfc` idle backoff, `vayu_usb_unplugged_ms=200`, `vayu_wifi_ps=1`, `vayu_wifi_out_save=1`) is enabled on `i27-f43b`; `cpufreq_ui_floor=1`, `cpufreq_boot_hold=180`, `cpufreq_busy_floor=1500`, `vayu_usb_idle_ms=5` stay hot. *(Note: `noidle=1` is NOT the CPU WFI culprit — verified below.)* |
| **5** | **Touch ID false wrong-finger on air & ignores real finger** | **✅ ROOT CAUSE FIXED & FLASHED (`i16-f43b`)** — `F43-11` restored TA defaults (`gfvayu app 0x3`), armed `GF_CMD` table, returned `-ENOTCONN` instead of `-EINVAL`, stopped `vayu_biod` from mapping driver errors to `-ENOENT`, and created `/private/var/db/vayu-fp-sfs` (`0700`). **Remaining:** Vlad still needs to enroll a real finger and verify unlock in hand (cold-boot hit 2–3% battery right after flash). | **❌ UNFIXED / NOT WIRED** — Only `SweetKeyStore` (`vayu_bio27=1 kHK*`) is live in `i27-f43b`. `vayu-shared/bsd/sys/vayu_fp.h` still exposes the legacy **`'F'`-group** diagnostic ioctl ABI instead of the **`'P'`-group** 120-byte `struct vayu_fp_info` biometric ABI; `vayu_biod.f43.i27` / `libhakios.bio.f43.i27.dylib` / `passcoded.f43.i27` (`f43-07`) are build-script only; `F43-11` phantom-finger fix is NOT ported to `i27`; `vayu_fp_real=3 vayu_fp_qsee=1` is OFF. |

---

## Detailed Evidence & Audit per Failure

### Failure 1: Phone Thinks Wi-Fi Is Always Connected Outdoors

#### A. iOS 16.5 (`i16-f43b`)
- **Already Fixed & Flashed (`f37`, `f41-04`, `f43-11`):**
  - `f40`/`f40c` had stripped `vayu_f37=1` from cmdline (`f41_04_i16_street_cell_wifi_power/REPORT.md:19-24`), disabling `vayu_wifi_reconn`, `vayu_wifi_roam_fix`, `vayu_wifi_out_save`, `vayu_wifi_ps`. `i16_f43_cmdline_delta.txt:87` restores both `vayu_f37=1` and `vayu_wifi_linkloss=1`.
  - **W1** (`vayu_wifi_scan.c`, `apply_f41_04_i16_kernel.py:228-344`): Added `tx_slot_sta_unicast[TX_SLOTS]` using `vayu_f41_tx_is_sta_unicast()` (`vayu_street_net_power_logic.h:83-108`) so broadcast/multicast ARP/mDNS/ND TX completions (`status=0`) no longer reset `tx_consec_fail` or refresh `rc_heard()`.
  - **W2** (`hakios.net.c`, `apply_f41_04_i16_kernel.py:178-206`): Syncs `IFF_RUNNING` with `vayu_f41_ifnet_should_run(true, IFF_UP, n->up)` in both `SIOCSIFFLAGS` and `hakios_net_link_state_unit()`.
  - **W3** (`vayu_wifi_net.c`, `apply_f41_04_i16_kernel.py:376-412`): On `vayu_net_lease_drop()` under `vayu_wifi_dhcp=2` (`configd` DHCP), deletes `0.0.0.0/0` owned by `en0` and runs `SIOCGIFADDR` + `SIOCDIFADDR`.
  - **W4** (`vayu_wifi_sta.c`, `apply_f41_04_i16_kernel.py:515-610`): Filters `EV_VDEV_STOPPED` (`vdev == 0`), `EV_PEER_STA_KICKOUT` (MAC match), `EV_ROAM` (`BMISS=1`, `BEACON_MISS=2`, `DEAUTH=5`, `HO_FAILED=6`), and sends `WMI_VDEV_SET_PARAM (0x5008)` for `BMISS_FIRST_BCNT (0x2c) = 10` and `BMISS_FINAL_BCNT (0x2d) = 25`.
  - `vayu_wifi_scan.c` (`f37`, `reports/f37-outdoor-fixes.md:27`): Prunes stale `sc.bss[]` entries older than `scan_started_ms`.
- **Remaining Root Causes / Risks on iOS 16.5:**
  1. **`net_test.m:cell_net_wifi_sta_linked()` fails OPEN (`apply_f41_04_i16_userland.py:161-170`):** If `sysctlbyname("kern.vayu_wifi_sta")` fails (sandbox `EPERM` or absent sysctl), it returns `true`, telling the failover FSM that Wi-Fi is still connected!
  2. **`vayu_wifi_net.c:vayu_net_lease_drop()` (`apply_f41_04_i16_kernel.py:376-412`) only touches BSD kernel state (`RTM_DELETE` + `SIOCDIFADDR`), NOT `configd`'s `State:/Network/Interface/en0/Link` or `State:/Network/Service/<wifi>/IPv4` / `DNS`**, relying on `configd` observing `KEV_DL_LINK_OFF` + `IFF_RUNNING=0` promptly. Also, it deletes only the *first* IPv4 address returned by `SIOCGIFADDR` and does not verify `SIOCGIFFLAGS` / `rt->rt_ifp != NULL` before returning.
  3. **Untested in real outdoor transition:** `f41-04` has unit tests (`167` assertions PASS) and `f43b` passed cold boot, but no logged outdoor walk test proved `en0` actually drops `IFF_RUNNING` + `State:/Network/Global/IPv4` changes away from the home AP.

#### B. iOS 27 (`i27-f43b`)
- **Already Fixed & Flashed:**
  - Only `f43_06`'s `vayu_cell_net_reassert_default()` hook on `sta_leave` / `ap_left` (`apply_f43_06_i27_cell_umbrella.py:1050-1084`).
- **UNFIXED Root Causes on iOS 27 (`vayu-shared`):**
  1. **`bsd/dev/vayu_wifi_scan.c` (unported `W1`):** Broadcast/multicast TX completions (`mDNSResponder`, `sharingd`, `rapportd`, ARP) with HTT `status == 0` still reset `tx_consec_fail = 0` and call `vayu_sta_note_tx_ok()` -> `rc_heard()`, making `rc_alive()` permanently `true` outdoors.
  2. **`bsd/dev/hakios.net.c` (unported `W2`):** `en0` keeps `IFF_RUNNING` set even when `n->up == false` (and `SIOCSIFFLAGS` forces `IFF_RUNNING` whenever `IFF_UP` is set). `SCNetworkReachability` and `configd` therefore continue to treat `en0` as connected!
  3. **`bsd/dev/vayu_wifi_net.c` (unported `W3`):** `i27` boots with `vayu_wifi_dhcp=2` (`test_f41_07.c:332,389`), yet `vayu_net_lease_drop()` returns early when `fallback_bound == false`, leaving the stale home `0.0.0.0/0` route and `en0` IPv4 intact.
  4. **`bsd/dev/vayu_wifi_sta.c` (unported `W4`):** Missing `BMISS_FIRST_BCNT` / `BMISS_FINAL_BCNT` (`WMI_VDEV_SET_PARAM 0x5008`), missing `EV_ROAM` (`1,5,6`) / `EV_PEER_STA_KICKOUT` MAC filtering / `EV_VDEV_STOPPED` `vdev == 0` filtering.

---

### Failure 2: Mobile Internet (`pdp_ip0` / LTE) Did Not Work

#### A. iOS 16.5 (`i16-f43b`)
- **Already Fixed & Flashed (`f37`, `f41-04`, `f42-03`, `f43b`):**
  - `vayu_ipa_data.c` (`f42-03`): Live banner verified on cold boot (`STATE.md:14`, `reports/f42-results.md:83`): `filter_accept=1 vendor_acks=1 flt_lift=1 filter_failed=0`.
  - `vayu_cell_data.c` + `vayu_cell_session.inc` (`f37`): `data.sub_done = false` reset on `data_cleanup()`, WDS `0x0022 PKT_SRVC_STATUS_IND` auto-reconnect, `DATA_FAILED` 10 s recovery (`i16-f37-outdoor.patch:221-293, 405-417`).
  - `vayu_cell_net.c` (`f41-04`, `apply_f41_04_i16_kernel.py:725-765`): Evicts stale `en0` (`!vayu_net_linked()`) or isolated `en2` (`vayu_en2_isolate()`) default route before installing `pdp_ip0` `0.0.0.0/0`.
  - `net_test.m` (`f41-04`, `apply_f41_04_i16_userland.py:215-312`): Queries `kern.vayu_wifi_sta`, promotes `pdp_ip0` to `PrimaryRank="First"`, detects stale RFC1918/link-local `Global/DNS`, and republishes carrier/fallback DNS.
- **Remaining Root Causes / Bugs on iOS 16.5:**
  1. **Missing `vayu_en2_isolate=1` in `i16_f43_cmdline_delta.txt:87`:** Verified absent via grep across the entire recommended cmdline. If a stale `en2` USB default route exists, `vayu_f41_cell_should_evict_default()` (`vayu_street_net_power_logic.h:392-406`) refuses to evict it.
  2. **Silent logic bug in `apply_f41_04_i16_kernel.py:842-846` (`vayu_cell_data.c`):** Comment claims `"f41-04: vayu_cell_failover enforces WDA DL agg=0"`, but the code only executes `data.wda_dl_agg = 0;` under `vayu_f37 != 0` — NOT under `cf != 0`! (Currently masked in `i16-f43b` because `vayu_f37=1` is present, but breaks immediately if `vayu_f37` is dropped or overridden.)
  3. **No live post-`f43b` outdoor `curl`/`ping`/DNS proof over `pdp_ip0` off Wi-Fi.**

#### B. iOS 27 (`i27-f43b`)
- **Already Fixed & Flashed (`f43-06`):**
  - `vayu_i27_f43=1` + `vayu_cell27_data=1` umbrella saves `343 B` cmdline (`f43_06/REPORT.md:47-48`).
  - `vayu_ipa_data.c` (`apply_f43_06_i27_cell_umbrella.py:610-720`): Fixed hardcoded `false` in banner + `flt_lift` non-latching in `vayu_ipa_data_filter_error()`.
  - `vayu_cell_data.c` (`:725-845`): `wda_dl_agg=0` + 1-shot `data_wda_normalize()` (`0x3f` TLV `0x16` guard).
  - `vayu_cell_net.c` (`:850-1040`): RX MRU floor `1500` + `vayu_i27_route_reassert_plan()` (protects active `en0`).
  - Live `i27-f43b` confirmed `pdp_ip0` (`IFT_CELLULAR, raw IPv4`) attached + `UIM`/`NAS`/`DMS` live (`reports/f43-results.md:60`).
- **UNFIXED Root Causes on iOS 27:**
  1. **NO `SCDynamicStore` publisher (`net_test.m`) for iOS 27!** Across `f39`–`f44`, `net_test.m` was **never ported or built as `arm64e`** for `i27` (`f43_06/build_f43_06_cell_daemons.sh` only builds `ctshimd.f43.i27` and `apphangd.f43.i27`). Without `State:/Network/Service/<pdp>/IPv4`, `State:/Network/Service/<pdp>/DNS`, `State:/Network/Global/DNS`, and `PrimaryRank="First"` failover, **iOS 27 apps/Safari/CFNetwork/mDNSResponder have zero DNS and zero route priority for `pdp_ip0`!**
  2. **`vayu_cell_net.c` (`apply_f43_06_i27_cell_umbrella.py:905-920, 965-985`) refuses to evict stale `en0`/`en2` default route:** `vayu_i27_route_reassert_plan()` returns `VAYU_ROUTE_ACT_SKIP_OTHER_IF` unconditionally whenever *any* non-`pdp_ip0` interface owns `0.0.0.0/0` — even when `en0` is dead outdoors! (`vayu_f41_cell_should_evict_default()` was never ported to `i27`.)
  3. **`vayu_cell_data.c` (`i27`) lacks `f37` roam recovery:** `data.sub_done = false` reset on `data_cleanup()`, WDS `0x0022 PKT_SRVC_STATUS_IND` auto-reconnect, and `DATA_FAILED` 10 s recovery are absent from `apply_f43_06_i27_cell_umbrella.py` / `m06_i27_hw_parity`.
  4. **Verify APN/roaming/MTU:** Ensure `vayu_cell_apn=internet` (or carrier APN) and `vayu_cell_register=1` / `vayu_cell_online=1` are set in `i27-f43b` (not visible in `test_f41_07.c` base cmdline).

---

### Failure 3: Phone Calls (Voice) Did Not Work

#### A. iOS 16.5 (`i16-f43b`)
- **Already Fixed & Flashed (`f37`, `f37b`, `f39 M08`, `f41-04`, `f42-03`):**
  - `vayu_audio.c`: `vayu_call_mic_share=1` pauses `/dev/hakios-mic` during `q6voice` calls (`i16-f37-outdoor.patch:38-142`; unified under `vayu_voice_f41=1` in `f42-03`).
  - `vayu_audio.c`: Re-arms `VAPR_MVM_START_VOICE` (`gave_up_said = false`) on `CONVERSATION` after >30 s ring (`i16-f37-outdoor.patch:129-135`).
  - `vayu_voice.c` (`f41-04` + `f42-03`): 15 s QMI `DIAL_CALL` timeout, `dial timeout verify` before wiping `voice.calls`, `record_generation++` on dial refusal, `vayu_f42_voice_select_audio_path()` (CS path 3 for CSFB, VoLTE path 2 for genuine `VOICE_IP` / LTE `CONVERSATION`/`HOLD`).
  - `vayu_cell.c` (`f41-04`): Resets `cs_reattach_sent = 0` on `cs_attach_state == 1`, retries `NAS SSP (CS+PS)` on `cs_attach_state == 2`.
  - `apphangd.m` (`f37` + `f41-04` + `f42-03`): `g_call_connections` restricted to `callstatecontroller`; adopts modem `call->id` while `DIALING`; 12 s CSFB grace window + `dial_write_err` / `saw_modem_call` / `dial_record_gen` immediate termination.
  - `ctshimd.m` (`f41-04`): `vayu_f41_voice_sanitize_dial()` preserves leading `+` on E.164 numbers (`+7...`).
- **Remaining Root Causes / Risks on iOS 16.5:**
  1. **`callstatecontroller` XPC interface fallback (`reports/f37-outdoor-fixes.md:130`):** Even after `f37b`'s native `TelephonyUtilities` XPC resolution, 5/6 services resolved native interfaces while **`callstatecontroller` still fell back to `manual`**. If `TUCallServicesXPCServer` sends any non-`TU*` `NSSecureCoding` class, `NSXPCConnection` invalidates `SpringBoard`/`Phone`/`callservicesd` mid-dial!
  2. **No live real-carrier call test on MegaFon (`250-02`) post-`f43b`**, and confirm whether `vayu_call_type=1` (CSFB) vs `2` (VoLTE) matches MegaFon's IMS provisioning on this SIM.

#### B. iOS 27 (`i27-f43b`)
- **Already Fixed & Flashed (`f43-03`, `f43-06`):**
  - `vayu_audio.c` (`f43-03`, `f43_03_i27_cam_torch_mic/REPORT.md:27`): `vayu_call_mic_share=1` ported to `i27`.
  - `vayu_voice.c` (`f43-06`, `apply_f43_06_i27_cell_umbrella.py:1139-1230`): `vayu_f42_voice_select_audio_path()`, `record_generation++` on dial refusal, `voice_f41_arg` / `route_fix_arg` / `nolist_arg` / `bind_fix_arg`.
- **UNFIXED Root Causes on iOS 27:**
  1. **`ctshimd.f43.i27` and `apphangd.f43.i27` NOT confirmed installed/running in `i27-f43b`:** `f43-06` provided `build_f43_06_cell_daemons.sh` (`REPORT.md:62-75`), and `HARDWARE-OS-MATRIX.md:45` only records `"ctshimd/apphangd arm64e собраны; нужен полевой тест"` — no live PID or `launchd` LaunchDaemon plist check appears in `reports/f43-results.md`!
  2. **`vayu_voice.c` (`i27`) missing 15 s CSFB `DIAL_CALL` timeout & `dial timeout verify`** (`apply_f43_06_i27_cell_umbrella.py` did NOT port `f41-04` edits `extend_dial_timeout_for_csfb` or `dial_timeout_verify_before_wipe`; still uses 5 s `VOICE_REPLY_MS`!).
  3. **`vayu_cell.c` (`i27`) missing `cs_attach_state == 2` CS re-attach recovery** (when LTE-attached PS-only, CSFB calls fail with `NO_SERVICE`).
  4. **`callstatecontroller` XPC interface gap** inherited from `i16` `apphangd.m` — plus iOS 27 `TelephonyUtilities` XPC protocols may have new selectors/classes.
  5. **Verify `vayu_call_mic_share=1` and `vayu_call=2 vayu_call_audio=1 vayu_voice_real=1 vayu_mic=1`** are actually active in `i27-f43b` cmdline (not hidden behind `vayu_i27_f43=1` — `vayu_i27_f43_umbrella.h:309-342` does NOT imply `vayu_call`, `vayu_call_audio`, `vayu_voice_real`, or `vayu_call_mic_share`!).

---

### Failure 4: Phone Got Hot and Drained Battery Very Fast

#### A. Clarifying `noidle=1` (Important Evidence Check)
- **Verified in `hackios-xnu-kernel-vayu/xnu/hakios.patch:1581-1606`:** `noidle=1` ONLY populates `static uint32_t gNoIdleFlag` in `IOPMrootDomain::start()`. It does **NOT** disable ARM64 CPU `WFI` or PSCI `cpu_suspend`. (Separately, `gSleepDisabledFlag = 1` prevents `IOCPUSleepKernel()` unless `syssleep=1` is passed, which is intentional for HakiOS.) So **do NOT chase `noidle=1` as the CPU heat root cause**.

#### B. iOS 16.5 (`i16-f43b`)
- **Already Fixed & Flashed (`f37`, `f37b`, `f41-04`, `f43b`):**
  - `i16_f43_cmdline_delta.txt:87` carries `vayu_f37=1 vayu_i16_power_save=1 cpu_suspend=2 fb_120_idle=1`:
    - `vayu_adreno.c`: `vayu_gpu_idle=1` (`257 MHz`, `400 ms`), cold-boot idle (`10 s`), screen-off `1000 ms` poll sleep.
    - `vayu_cpufreq.c`: `vayu_l3_low=1` (`300 MHz`), `vayu_ddr_off_vote=4096` (after 90 s warmup), touch boost `75% / 300 ms / ui_floor=0`.
    - `vayu_display_power.c`: `display_off_intf=1`, `touch_off_hz=5`.
    - Adaptive poll backoffs (`vayu_pas.c` GLINK `10/25 ms` after 90 s warmup, `vayu_ipa_data.c` `20/50 ms`, `vayu_wifi_htc_connect.c` `20/50 ms`, `vayu_usbnet.c` `200 ms` when `VBUS=0`, `vayu_nfc.c` `50 ms`).
    - `vayu_wifi_awdl.c` (`awdl_pause` screen-off), `vayu_wifi_sta.c` (`vayu_wifi_ps=1`, `180 s` screen-off scan backoff), `vayu_voice.c` (`poll_idle_s=60`).
  - Bench-measured in `f37b`: `36,000+` PSCI `cpu_suspend=2` power collapses, **`39.6 °C`, `-8 mA`**.
- **Remaining Risks / Unchecked Power Leaks on iOS 16.5:**
  1. **`vayu_usb_idle_ms` / `vayu_usbnet.c`:** When `vbus_present` detection (`PM8150B 0x213:0x10`) isn't cleared cleanly or returns true on floating CC/USB, `usbnet` stays at `5 ms` (200 wakeups/s).
  2. **Camera/Torch/Modem outdoor power:** No outdoor thermal/current log (`mA` + `°C` + `cpu_suspend` count) has been captured on `i16-f43b` while running LTE data + screen-on + GPS/SLPI off charger.
  3. **`vayu_cam_torch_sync=1` + `vayu_torch_fix=2`** (newly added in `f43b`): confirm PM8150L torch always returns to `0/1000` after `Camera.app` closes (never stuck low-level glow).

#### C. iOS 27 (`i27-f43b`) — **SEVERE UNFIXED HEAT & DRAIN**
- **Already Fixed & Flashed:**
  - `vayu_calm27=2` (no `ENOEXEC` spin, 32 sleepers, `f42-04`/`f43-04`).
  - `vayu_launchd_merge.f43` (35 disabled loopers, `f43-04`) — cut `launchd` from `159.8%` → `111.8%` → **`~93%` CPU**.
  - `vayu_sleep_f41=1` (`kIOPMDriverAssertionCPUBit` prevents demand-sleep WDT loop, `vayu_vsync_set_paused()`).
- **UNFIXED Root Causes on iOS 27:**
  1. **`launchd` PID 1 still burns `~93%` CPU (`reports/f43-results.md:64`, `f44_09/REPORT.md:20-34`):** The 6 remaining CPU hogs (`fitcored`, `audioaccessoryd`, `homed`, `biomed`, `cloudd`, `modelmanagerd`) were only added in **`f44-09`** (`vayu_launchd_merge.f44`, 41 rules) — **NOT built/flashed into `i27-f43b`!**
  2. **ZERO `f41-04` street power-save stack on `i27` (`vayu-shared`):**
     - `vayu_gpu_idle=1` (257 MHz) is NOT enabled in `i27` cmdline (`test_f41_07.c:314-357`).
     - `vayu_l3_low=1` (300 MHz rest row) and `vayu_ddr_off_vote=4096` are NOT enabled on `i27`.
     - `display_off_intf=1`, `cpufreq_screen_off=1`, `touch_off_hz=5` are NOT in `i27` daily cmdline (`f41_06/REPORT.md:53` listed them only for Probe 2).
     - **Wakeup storm (~4,200/s):** `vayu_glink_idle_ms`, `vayu_ipa_idle_ms`, `vayu_wifi_poll_idle_ms`, `vayu_nfc_idle_ms`, `vayu_usb_unplugged_ms=200` (`vayu_usb_idle_ms=5` stays 200 Hz even unplugged!), `vayu_wifi_ps=1`, `vayu_wifi_out_save=1` (AWDL pause screen-off, 180 s reconn backoff), and `vayu_call_poll_idle=60` are **all unported / unset** on `i27-f43b`.
  3. **Aggressive CPU clocks on `i27`:** `cpufreq_boot_hold=180`, `cpufreq_ui_floor=1`, `cpufreq_busy_floor=1500` (`test_f41_07.c:322,340,352-353`) keep Kryo 485 cores boosted whenever `launchd` PID 1 spins at ~93% (creating a **self-reinforcing thermal feedback loop**: `launchd` 93% → `cpufreq_busy_floor=1500` locks >= 1.5 GHz forever → 70–82 °C!).
  4. **7 cores SMP (`vayu_smp=1`, `cpus=7`) without verified `cpu_suspend=2`:** `test_f41_07.c` cmdline has **no `cpu_suspend=2`** — idle cores may never enter PSCI power collapse on `i27-f43b`!

---

### Failure 5: Touch ID False Wrong-Finger on Air & Real Finger Ignored

#### A. iOS 16.5 (`i16-f43b`) — **FIXED & FLASHED**
- **Root Cause Chain (`f43_11_touchid_phantom_fix/REPORT.md:9-19`):**
  1. `f41`/`f42` dropped `vayu_f20=1` and `vayu_fp_ta_no_assign=1`.
  2. `vayu_fp_ta.c:351,3271` + `vayu_fp.c:1330` left `gfvayu` TA unloaded (`fp.ta_ready == false`).
  3. `vayu_fp.c:1395,2166,2461` left `GF_CMD` table unarmed on direct `APP_LOOKUP` and fell through to legacy `fp_op_auth()` -> `-EINVAL (-22)`.
  4. `vayu_biod.c:2304-2386` rewrote `-EINVAL` to `-ENOENT` (`NO_MATCH`) after 4 retries (240 ms), firing infinite `"Повторите ввод"` on empty air every 450 ms.
- **Verified Fix in Flashed `i16-f43b` (`reports/f43-results.md:28-40`):**
  - `gfvayu` loaded in TZ (`app_id=3 / 0x3`), `GF_CMD table armed`, all 4 SFS files persisted in `/private/var/db/vayu-fp-sfs` (`0700`, `err=0 resid=0`), `lockout state=0x208`, **`0` driver errors, `0` false `"Повторите ввод"` on air**.
- **Remaining Check on iOS 16.5:**
  - Physical enrollment + unlock test by Vlad on charged battery (post-flash cold boot had only 2–3% battery).
  - Verify `vayu_biod.c` + `vayu_fp.c` behavior when phone sleeps/wakes repeatedly (confirm `vayu_fp_auth_settle=2` + `vayu_fp_btn_guard=2` + `fp_bio_cancel()` latched GPIO 120 drain hold up after 10+ lock/unlock cycles).

#### B. iOS 27 (`i27-f43b`) — **UNFIXED / NOT WIRED**
- **Already Fixed & Flashed (`f43-07`):**
  - `SweetKeyStore.cpp` `vayu_bio27=1` `kHK*` selectors (`0x100..0x103`, `BioUnlocked (7)` 15 s TTL, `0x208`/`0x210`/`0x204` wire lockout) are live (`reports/f43-results.md:61`).
- **UNFIXED Root Causes on iOS 27:**
  1. **Kernel ioctl ABI mismatch (`f43_07_i27_touchid/REPORT.md:54-56`):** `vayu-shared/bsd/sys/vayu_fp.h` still implements the old **`'F'`-group** diagnostic ABI (`VAYU_FP_IOC_STATUS`, `0x56554650u`), whereas `vayu_biod` / `inject_bio` speak the **`'P'`-group** biometric ABI (`VAYU_FP_IOC_BIO_INFO/_ENROLL/_AUTH/_IDS/_REMOVE/_CANCEL`, 120-byte `struct vayu_fp_info`).
  2. **`arm64e` userland not active in `i27-f43b`:** `build_f43_07_bio_arm64e.sh` builds `vayu_biod.f43.i27`, `libhakios.bio.f43.i27.dylib`, and `passcoded.f43.i27` — NOT yet staged/registered in `i27-f43b` `launchd.plist` / `kern.exec_inject`.
  3. **`F43-11` phantom-finger fix not ported to `vayu-shared`:** Before enabling `vayu_fp_real=3 vayu_fp_qsee=1` on `i27`, port `vayu_fp_f43_logic.h` (`ENOTCONN` routing, `fp_ta_arm_gf_codes()`, `ta_no_assign` umbrella, `vayu_biod` fatal-error abort) so `i27` cannot repeat `i16-f42`'s phantom-finger bug!

---

## Prioritized Action Plan (Concrete Code Fixes Needed)

### P0 — Must Fix First (Immediate Daily-Driver Blockers)

1. **`iOS 27` Launchd PID 1 CPU Killer + Thermal Loop Break**
   - **Files:** `f44-work/f44_09_i27_vt_and_calm/vayu_launchd_merge_rules.f44.h` + `vayu_launchd_merge_rules.f44.c` -> build `vayu_launchd_merge.f44` (`arm64e -fno-ptrauth-returns`) and install into `i27` bootstrap ramdisk.
   - **Design:** Flash the already-tested 41-rule merger (disables `fitcored`, `audioaccessoryd`, `homed`, `biomed`, `cloudd`, `modelmanagerd`), then read the `vayu-calm27: top exits ...` 30 s summary from `5140` to kill any remaining spinner until `launchd` PID 1 `< 25%`. Also disable `cpufreq_busy_floor=1500` after boot (`cpufreq_boot_hold=60` instead of `180`) so background work doesn't peg Kryo 485 >= 1.5 GHz.

2. **`iOS 27` Wi-Fi Link-Loss Port (`W1`–`W4`)**
   - **Files:** `vayu-shared/bsd/dev/{vayu_wifi_scan.c, hakios.net.c, vayu_wifi_net.c, vayu_wifi_sta.c}` + `bsd/sys/vayu_street_net_power_logic.h`.
   - **Design:** Port `f41-04`'s exact 4 minimal edits behind `vayu_wifi_linkloss=1` (implied by `vayu_i27_f43=1`):
     - `vayu_wifi_scan.c`: track `tx_slot_sta_unicast[TX_SLOTS]` via `vayu_f41_tx_is_sta_unicast()` (ignore mcast/bcast HTT `status=0`).
     - `hakios.net.c`: sync `IFF_RUNNING` with `n->up` on wireless `en0` in `SIOCSIFFLAGS` and `hakios_net_link_state_unit()`.
     - `vayu_wifi_net.c`: in `vayu_net_lease_drop()` under `dhcp=2`, delete `0.0.0.0/0` owned by `en0` and `SIOCDIFADDR`.
     - `vayu_wifi_sta.c`: filter `EV_VDEV_STOPPED`/`EV_PEER_STA_KICKOUT`/`EV_ROAM` through `vayu_f41_wmi_event_is_sta_disconnect()` and send `WMI_VDEV_SET_PARAM (0x5008)` for `BMISS_FIRST=10` / `BMISS_FINAL=25`.

3. **`iOS 27` Cellular `net_test` (`SCDynamicStore`) + Stale Route Eviction + WDS Roam Recovery**
   - **Files:**
     - `ul/userland/src/net_test.m` -> build `arm64e -fno-ptrauth-returns` as `/private/bootstrap/bin/net_test.i27` + LaunchDaemon plist.
     - `vayu-shared/bsd/dev/vayu_cell_net.c`: replace unconditional `VAYU_ROUTE_ACT_SKIP_OTHER_IF` with `vayu_f41_cell_should_evict_default()` (keep active `en0`, evict dead `en0` when `!vayu_net_linked()` or isolated `en2`).
     - `vayu-shared/bsd/dev/vayu_cell_data.c`: port `f37`'s `data.sub_done = false` in `data_cleanup()`, WDS `0x0022 PKT_SRVC_STATUS_IND` auto-reconnect, and `DATA_FAILED` 10 s recovery.
   - **Design:** Fix `net_test.m:cell_net_wifi_sta_linked()` (both `i16` and `i27`!) to return `false` / fall back to `en0Active && en0HasIp` on `sysctlbyname` error instead of returning `true`.

4. **`iOS 16.5` Small P0 Hygiene Fixes**
   - **Cmdline:** Add `vayu_en2_isolate=1` back to `i16` daily cmdline (`i16_f43_cmdline_delta.txt:87`) so stale `en2` never blocks `pdp_ip0` failover (reclaim 19 B by dropping redundant `vayu_modem_listen=3600` or `vayu_ipa_dl_rules=1`).
   - **`vayu_cell_data.c` (`apply_f41_04_i16_kernel.py:844`):** Fix condition to `if ((f37 != 0 || cf != 0)) data.wda_dl_agg = 0;` so `vayu_cell_failover=1` truly guarantees `wda_dl_agg=0`.
   - **`net_test.m` (`apply_f41_04_i16_userland.py:165`):** Change `sysctlbyname` failure return from `return true;` to `return en0ActiveFallback;` (don't blindly assume Wi-Fi linked!).

### P1 — Voice Calls & Power Parity

5. **`iOS 27` Voice Daemons Activation + CSFB Fixes**
   - **Files:** `f43_06/build_f43_06_cell_daemons.sh` (`ctshimd.f43.i27`, `apphangd.f43.i27`) + LaunchDaemons in `i27` bootstrap ramdisk; `vayu-shared/bsd/dev/vayu_voice.c` + `vayu_cell.c`.
   - **Design:** Stage & register `ctshimd` and `apphangd` in `i27` bootstrap (verify live PIDs + `5140` logs); add `vayu_call=2 vayu_call_audio=1 vayu_voice_real=1 vayu_mic=1 vayu_call_mic_share=1` (explicitly or via `vayu_i27_f43=1`); port `f41-04`'s 15 s `DIAL_CALL` timeout + timeout verify (`vayu_voice.c`) and `cs_attach_state == 2` CS re-attach loop (`vayu_cell.c`).

6. **`iOS 16.5` & `iOS 27` `apphangd.m` `callstatecontroller` Native XPC Interface**
   - **File:** `ul/userland/src/apphangd.m` (`build` `i16-f12/ul/userland/src/apphangd.m`).
   - **Design:** Add runtime Objective-C class/protocol scan for `TUCallServicesXPCServer` / `callstatecontroller` (as noted in `reports/f37-outdoor-fixes.md:130`) so it stops falling back to `manual` class whitelisting; test with a real outbound & inbound call on `250-02` verifying `q6voice` audio path (`3` for CSFB, `2` for VoLTE) and `mic_paused_for_call` resume on hangup.

7. **`iOS 27` Street Power-Save Stack (`vayu_i27_power_save=1`)**
   - **Files:** `vayu-shared/bsd/dev/{vayu_adreno.c, vayu_cpufreq.c, vayu_display_power.c, vayu_pas.c, vayu_ipa_data.c, vayu_wifi_htc_connect.c, vayu_wifi_awdl.c, vayu_wifi_sta.c, vayu_usbnet.c, vayu_nfc.c}`.
   - **Design:** Port `f41-04` power-save hooks (`vayu_gpu_idle=1`, `vayu_l3_low=1`, `vayu_ddr_off_vote=4096` after 90 s, `display_off_intf=1`, `touch_off_hz=5`, `cpufreq_screen_off=1`, adaptive idle poll backoffs, `vayu_usb_unplugged_ms=200` on `VBUS=0`, `vayu_wifi_ps=1`, `vayu_wifi_out_save=1` AWDL pause + 180 s reconn backoff). Test `cpu_suspend=2` separately in a single-variable `i27` RAM probe (with 10 s+ WDT safety check) before adding to daily slot.

### P2 — Touch ID Parity & Field Validation

8. **`iOS 27` Touch ID `'P'`-Group Ioctl Port + `F43-11` Safety**
   - **Files:** `vayu-shared/bsd/sys/vayu_fp.h`, `vayu-shared/bsd/dev/{vayu_fp.c, vayu_fp_ta.c}` + `f43_07/build_f43_07_bio_arm64e.sh` outputs.
   - **Design:** Port the 120-byte `struct vayu_fp_info` + `'P'`-group `VAYU_FP_IOC_BIO_*` handlers from `i16-f12` into `vayu-shared` **together with `vayu_fp_f43_logic.h` (`F43-11`)** so `i27` never hits `-EINVAL → -ENOENT` phantom wrong-finger loops; stage `vayu_biod.f43.i27`, `libhakios.bio.f43.i27.dylib`, `passcoded.f43.i27` in `i27` bootstrap; validate `vayu_bio27=1` → `vayu_bio27_hw=1` → `vayu_fp_real=3 vayu_fp_qsee=1` one variable per RAM probe.

9. **Live Street Acceptance Checklist (on charged battery `> 40%`, `i16-f43b` first, then `i27` post-fixes)**
   - **Wi-Fi off:** Toggle Wi-Fi OFF in CC and walk out of AP range -> verify `en0` clears `IFF_RUNNING` + `State:/Network/Global/IPv4 PrimaryInterface=pdp_ip0` within `<= 5 s` (disconnect) / `<= 15 s` (walk-away).
   - **Cellular data:** With Wi-Fi OFF -> verify DNS resolve + HTTPS fetch over `pdp_ip0`, and verify clean return to `en0` when back in range.
   - **Voice:** One real outbound `+7...` call + one inbound call on `250-02` -> verify ringing, audio both ways, hangup, and `/dev/hakios-mic` resume.
   - **Thermal / battery:** 15 min pocket screen-off + 10 min screen-on LTE off charger -> log `°C`, `mA`, `cpu_suspend` collapses, `launchd` `%CPU`, verify torch `0/1000`.
   - **Touch ID (`i16-f43b`):** Enroll Vlad's finger, verify 0 false errors on air across 20 locks, 10/10 real-finger unlocks, and clean cancel on screen-off.

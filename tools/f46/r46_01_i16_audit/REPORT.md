# R46-01 Deep Forensic Bug Audit — HakiOS iOS 16.5 (`i16-f45`) on POCO X3 Pro (`vayu`, SM8150)

- **Date:** 2026-12-23
- **Device:** POCO X3 Pro (`vayu`, SM8150, `11cc4e72`)
- **Flashed Image Audited:** `build:/mnt/rb3/hakios-spill/f45-probe/triboot-f45-i16-daily-flash.img` (`27,523,072 B`, Android boot hdr v1, `kernel=27,518,976 B`, `ramdisk=5 B`, `page_sz=2048`, gzip payload @ `0x800` -> `56,848,976 B` + `669,248 B` DTB trailer)
- **Live & Historical Logs Audited (READ-ONLY):**
  - `gunwest:/home/gun/vayu-claude/part4/f45-probe/i16-f45-run/i16_f45_5140.log` (`2,307 lines`, `161,184 B`)
  - `gunwest:/home/gun/vayu-claude/part4/f45-probe/probe_i16_f45.py`
  - `gunwest:/home/gun/vayu-claude/part4/f43-probe/i16b-run/i16_f43b_5140.log` (`47,682 lines`, `4,671,952 B`)
  - `gunwest:/home/gun/vayu-claude/part4/f43-probe/i16b-run/i16_f43b_5140_tail.log` (`35,612 lines`, `3,241,664 B`)
- **Source Trees Audited (READ-ONLY):** `build:/mnt/rb3/hakios-spill/i16-f12/tree/`, `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/`, `build:/mnt/rb3/hakios-spill/f45-work/`
- **Constraints Honored:** Read-only across all remote hosts, zero phone/adb/fastboot actions, zero Codex/subagents, zero DualSense/gamepad items, zero secrets (sensitive boot-arg values masked).

---

## Executive Summary

All `F45-01` (Touch ID), `F45-10` (outdoor networking/XPC), and `F45-03` (Venus VPU5 kernel) source patches **are** present and compiled into `triboot-f45-i16-daily-flash.img` (`build-i16-f45.log` confirms `CC vayu_fp.o`, `CC vayu_fp_ta.o`, `CC vayu_cell_data.o`, `CC vayu_venus.o`; staged `/redwood/bin/{apphangd,net_test,vayu_biod}` sizes `130112`/`108160`/`131594` match `f45-work/i16-ul-stage/bin/`). `vayu_en2_isolate=1` is confirmed active live.

However, this audit uncovered **4 P0 (Critical)**, **6 P1 (High)**, and **7 P2 (Medium/Low)** concrete bugs and regressions explaining why Touch ID, persistence, NFC, Camera `[0.5x|1x]`, RUCA (`qr.nspk.ru`), battery/thermals, and Venus HW encode still misbehave.

---

## P0 — Critical Findings

### P0-1: `/dev/ufs_var` HFSX Volume Is Corrupt -> Every Boot Falls Back to Ephemeral RAMFS (`var_store` Never Saved)
- **Evidence:** Both `i16_f45_5140.log` (lines ~1615–1695) AND `i16_f43b_5140.log`:
  ```
  vayu_hfs_clean_unmount=1: /dev/ufs_var: the kernel marked it inconsistent: not marked clean here, fsck_hfs runs below
  ** Checking catalog file.
     Invalid record count
  (4, 368)
  ** The volume Data could not be verified completely.
  fsck_hfs: it could not mend it (8)
  HFS Plus on /dev/ufs_var: Invalid argument: a memory filesystem instead, for this boot only (var_store's newest save read into it, and never saved)
  var_store: slot 1: generation 68 of 689 seconds, 17838 entries, 361944552 bytes
  ```
- **Impact:** Every single boot runs on volatile RAMFS seeded from old `var_store` generation 68 and **discards all writes on reboot**:
  - Newly enrolled Touch ID fingers (`template_*.so`, `manifest.txt`) and calibrated `gf_fdt_base.so` are wiped every reboot (`i16_f43b_5140.log:5580`: `gf_enum: cnt=0`; `:5486-5584`: `gf_fdt_base.so` missing and recreated every boot).
  - `/private/var/hakios/sms.db`, Wi-Fi credentials, App Store/Sileo state, user photos in `/private/var`, and settings do not persist.
  - Forces `f38-dac` to repair **65/126** container paths (`501:0 -> 493:501`) on every boot.
- **Concrete Fix:**
  1. Back up raw `ufs_var` (and `var_store` slot 1) in TWRP, then repair or re-format `/dev/ufs_var` as clean case-sensitive Journaled HFSX (or restore from clean `var_store` gen 68 snapshot with `f38-dac` ownership already applied).
  2. Investigate why the HFSX catalog `Invalid record count (4, 368)` occurred (likely hard power-off during active write before `vayu_hfs_clean_unmount=1` ran). Ensure `sync` + clean unmount on `5141` `recovery`/`reboot` and verify `fsck_hfs` exit 0 on the next boot.
  3. Add a clear on-screen/status warning (or `init` health flag) whenever `/private/var` falls back to non-persistent RAMFS so silent data loss is never missed.

### P0-2: `com.apple.nfcd` Infinite Crash-Loop (33x Respawns / 36x `exit(1)` in ~6 Minutes)
- **Evidence:** `i16_f43b_5140.log`:
  - `33x user/501/com.apple.nfcd: Service only ran for 0 seconds. Pushing respawn out by 10 seconds.`
  - `36x user/501/com.apple.nfcd :: exited due to exit(1)`
  - Exact trigger (`i16_f43b_5140.log:5331-5333`, immediately before `exited due to exit(1)` at `:6384`):
    ```
    MiniAppleStockholm: nfcd[35] SetDownloadRequest(1) REFUSED: the PN553 is never put in download mode [+3.269015]
    MiniAppleStockholm: nfcd[35] closed the connection [+3.269512]
    MiniAppleStockholm: nfcd[35] disconnected unit 1 [+3.269520]
    ```
- **Root Cause:** After `nfcd` initializes the PN553 (`CORE_INIT_RSP` spoofed `0x41 -> 0x06`, `2F 19` local version table), `nfcd` concludes the controller needs a firmware update and calls `SetDownloadRequest(1)`. `MiniAppleStockholm` refuses (correctly, to avoid bricking PN553), whereupon `nfcd` disconnects and exits `1` every 10 seconds forever.
- **Impact:** Continuous CPU wakeups, battery drain, log spam, and broken native `nfcd` / CoreNFC daemon uptime.
- **Concrete Fix:** Inspect `inject_nfcrestore.m` and `MiniAppleStockholm`'s `2F 19` / `2F 06` / `CORE_INIT_RSP` answers (`vayu_nfc_f15=1` / `n13c` table) against what iOS 16.5 `20F66` `nfcd` expects so `nfcd` sees a matching firmware version and does not request download mode — or gate `com.apple.nfcd` `KeepAlive` / hook `SetDownloadRequest(1)` cleanly to return already-up-to-date status rather than exiting.

### P0-3: `Camera.app` Shows `2x` Instead of `[0.5x | 1x]` Dual-Wide Zoom Pill
- **Evidence:**
  1. `i16_f43b_5140.log:6372`:
     ```
     hakios: mediaserverd: f43 patched FigCaptureSourceBackings dualwide=0 flash=3 of 5
     ```
     Source root cause at `i16-f12/ul/userland/src/cam_05x_f42_logic.h:449-459`: `vayu_f42_is_dualwide_fcs_dict(unique_id, device_type)` only matches `device_type == VAYU_F42_FCS_DEV_TYPE_DUAL_WIDE` or `"built-in_video:6"`. Neither matched any of the 5 `FigCaptureSourceBackings` entries (`dualwide=0`).
  2. `i16_f43b_5140.log:41978-41981`:
     ```
     vayu_cam_05x_f42: DiscoverySession devices count=3
       dev[0] uid=com.apple.avfoundation.avcapturedevice.built-in_video:0 type=AVCaptureDeviceTypeBuiltInWideAngleCamera pos=1 sw_cnt=0
       dev[1] uid=com.apple.avfoundation.avcapturedevice.built-in_video:1 type=AVCaptureDeviceTypeBuiltInWideAngleCamera pos=2 sw_cnt=0
       dev[2] uid=com.apple.avfoundation.avcapturedevice.built-in_video:5 type=AVCaptureDeviceTypeBuiltInUltraWideCamera pos=1 sw_cnt=0
     ```
     No virtual `AVCaptureDeviceTypeBuiltInDualWideCamera` (`built-in_video:6`, `sw_cnt=1`, `BravoSwitchOver=@[@2]`) is ever returned by `AVCaptureDeviceDiscoverySession`.
  3. `i16_f43b_5140.log:41894, 41968`:
     - `significantZoomFactors(mode=6 dev=0) orig_cnt=1`
     - `CAMCaptureCapabilities summary hooked=37 missed=12 skipped=0` — missed selectors include:
       `isBackDualWideSupported`, `isDualWideSupportedForDevicePosition:`, `isContinuousZoomSupportedForMode:device:videoConfiguration:`, `zoomControlDisplayMode`, `maximumZoomFactorForMode:device:videoConfiguration:shouldDisableZoom:`, `supportedSuperWideLogicalZoomFactor`, `backSuperWideLogicalZoomFactor`, `displayVideoZoomFactorMultiplier`, `_setZoomFactors:displayZoomFactors:zoomFactor:animated:`, `backFlashSupported`, `backTorchSupported`.
- **Root Cause:** iPhone X (`iPhone10,3` / D22) defaults to Wide+Telephoto (`[1x | 2x]`). Because `FigCaptureSourceBackings` patched `dualwide=0` and `DiscoverySession` never presents a `DualWide` virtual device, `Camera.app`'s zoom pill lacks the DualWide coordinate space (`1.0=0.5x`, `2.0=1x`) and several iOS 16.5 `CAMCaptureCapabilities` / `CAMZoomControl` selectors missed.
- **Concrete Fix:**
  1. Log all 5 `f43 sourceInfo[i]` dicts in `inject_media.c:1623-1626` (verify why `logged_once` output didn't appear as text in `f43b` — binary bytes in log caused grep mismatch) and match the real rear backing entry for D22 (`built-in_video:0` / virtual aggregate) so `FigCaptureSourceBackings` reports `dualwide >= 1`.
  2. Expose/synthesize the `AVCaptureDeviceTypeBuiltInDualWideCamera` virtual device (`built-in_video:6`, `BravoSwitchOverVideoZoomFactors=@[@2]`) in `inject_app.c` / `camera_device.c` `DiscoverySession` hook.
  3. Update the 12 missed iOS 16.5 `CAMCaptureCapabilities` / `CAMZoomControl` selector names by dumping actual method lists from `CameraUI.framework` (`20F66`).

### P0-4: Touch ID `F45-01` Still Has 4 Subtle Edge-Case Bugs (Including FDT Wipe on Power-Button Hold >100 ms & Storm-Detector Reset)
- **Source Files:**
  - `build:/mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp.c:2543-2685`, `:3595-3603`
  - `build:/mnt/rb3/hakios-spill/i16-f12/tree/bsd/sys/vayu_fp_f45_logic.h:269-304`, `:545-615`
  - `build:/mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_fp_ta.c:2332-2363`
  - `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/vayu_biod.c:2309-2326`, `:3041-3070`
- **Confirmed Code Bugs:**
  1. **100 ms power-button hold wipes `gf_fdt_base.so` while finger is on sensor (`vayu_fp.c:2551-2581` + `vayu_fp_f45_logic.h:294-303`):**
     `max_pre_drains=2`, `drain_interval_samples=5`, and `delay_for_interval(10, NSEC_PER_MSEC)` hit `VAYU_FP_F45_ACT_FAULT_BACKOFF` at sample 10 (**only 100 ms**). `vayu_fp.c:2575` immediately calls `vayu_fp_ta_gf_recal_fdt()`, which **deletes `gf_fdt_base.so`** and runs `GF_CMD_INIT_FINISHED` while the user's thumb is still pressing the side power button! Goodix then calibrates FDT *against the user's finger*, breaking both air idle and real-finger matching.
  2. **FDT drift-storm detector can never trigger (`vayu_fp.c:2584-2587, 2657-2659` + `vayu_fp_f45_logic.h:599-603`):**
     Just 20 ms of LOW (`lift_low_samples=2` × 10 ms) sets `clean_idle_seen = true`. When a drifted `gf_fdt_base.so` fires spurious `ta_rc=1064` IRQs every 50–500 ms on air, `vayu_fp_f45_fdt_accept_mismatch()` sees `had_clean_idle_gap == true` and resets `rapid_mismatches = 1` **every single time** — never reaching `storm_limit = 3`.
  3. **Swallowed `AUTH_START` failure after quality retry (`vayu_fp.c:2678-2684`):**
     If `vayu_fp_ta_gf_auth_start(0, op_id, &ta_rc) != 0` inside the loop after a quality code, it executes `break;`, cancels, and **returns `0` with stale `auth->result = -EAGAIN`** instead of propagating the error.
  4. **Lift wait eats into auth timeout (`vayu_fp.c:2545`):**
     `end_us = fp_now_us() + wait_ms * 1000u` is computed *before* the up-to-400 ms `lift_deadline` wait.
  5. **No boot banner (`vayu_fp.c:3595-3603`):**
     `vayu_fp_f45_resolve_cfg()` never logs whether `vayu_fp_f45=1`, `fdt_auto_recal`, or `bio_sleep_fix` resolved ON/OFF.
  6. **Note on `vayu_biod.c:2318-2322` / `inject_bio.c:1231`:**
     When `F45` returns `ABORT_QUIET`, it breaks cleanly to `:2417-2423` emitting `BK_STATUS_CANCELLED` (good). `libhakios.bio: SpringBoard/backboardd: scanner not usable` (`i16_f43b_5140.log:5585-5586`) happens when `inject_bio.c:1233` checks `bio_sensor_usable()` before `vayu_biod` finishes bringing up the sensor service.
  7. **Note on `vayu_fp_ta.c:1361`:** `TA_GPFILE_MAX_FILES` is already raised to `32u` in live `i16-f12` (good).
- **Concrete Fix:**
  1. Never call `vayu_fp_ta_gf_recal_fdt()` while GPIO 120 is HIGH (finger may be on the power button!). Only back off with `-EAGAIN` during `WAIT_LIFT`; require sustained confirmed clean-air LOW (e.g., ≥500 ms) before running FDT recalibration.
  2. Raise `max_pre_drains` / `stuck_high` threshold from 100 ms to ≥2,000 ms for a true stuck-HIGH fault.
  3. Fix `vayu_fp_f45_fdt_accept_mismatch()` to require a longer quiet gap (e.g., ≥2 s) or a real match before clearing `rapid_mismatches`, and compute `end_us` *after* the `lift_deadline` loop.
  4. Propagate `AUTH_START` error at `vayu_fp.c:2680`, add a single `vayu-fp: f45: enabled=... fdt_recal=...` boot log line, and fix **P0-1** so enrolled fingers and calibrated `gf_fdt_base.so` actually survive reboots.

---

## P1 — High Findings

### P1-1: `inject_ruca.c` (`vayu_ruca_scoped=2`) Omits Sub CA, Mutates `SecTrustRef` In-Place & Lacks Offline Fallback
- **What IS Good (Scoping Verified Clean):**
  `i16-f12/ul/userland/src/vayu_ruca_policy.h:1-361` is strictly scoped and safe:
  - Mode `2` (`vayu_ruca_scoped=2`) allows **only** explicit Russian gov/bank/NSPK/Mir/domestic domains (`gosuslugi.ru`, `nspk.ru`, `sberbank.ru`, `tbank.ru`, `vtb.ru`, `alfabank.ru`, `yandex.ru`, `vk.ru`, etc.).
  - Anti-MITM brand denylist rejects `google.*`, `apple.*`, `telegram.*`, `github.*`, `cloudflare.*`, etc.
  - Checks raw byte length against embedded `\0` smuggling, rejects IP literals and non-SSL policies, enforces hardcoded 32-byte SHA-256 pin of `Russian Trusted Root CA`, and never writes to the global iOS TrustStore.
  - Sandbox `EPERM` fallback (`inject_ruca.c:68`) fails strict to mode `2`.
- **Bugs Remaining in `i16-f12/ul/userland/src/inject_ruca.c`:**
  1. Only loads `russian_trusted_root_ca.der` (`:43`, `:92-128`), **NOT** `russian_trusted_sub_ca.der` (`serial=0x1005`) — even though `/redwood/etc/certs/ru-scoped/russian_trusted_sub_ca.der` is present on disk (`i16_f45_5140.log`). AIA-only servers like `qr.nspk.ru` fail chain building.
  2. Mutates caller's `SecTrustRef` in-place (`inject_ruca.c:292-305`: `SecTrustSetAnchorCertificates` -> `NULL`), risking races on async callbacks (`SecTrustEvaluateAsyncWithError`).
  3. No offline CoreCrypto `SecKeyVerifySignature` fallback when `trustd` XPC fails — and `i16_f43b_5140.log:44756` proves `trustd` lookup **does** fail in system domain:
     `failed lookup: name = com.apple.trustd, requestor = ruca_selftest[294], error = 3: No such process`
- **Concrete Fix:** Backport the proven `F46-01` 3-tier verifier (fresh offline `SecTrustRef` + `russian_trusted_sub_ca.der` chain support + strict RFC 5280/6125 `SecKeyVerifySignature` fallback pinned to `Russian Trusted Root CA`) from `f46-work/f46_01_ruca_nspk_fix/` to `i16-f12/ul/userland/src/inject_ruca.c`.

### P1-2: Screen-Off 100/100/100% CPU Burn (`63.0 °C` `cluster0`) & 500 mA USB SDP Charging Cap
- **Evidence:** `i16_f43b_5140.log`:
  - Repeated governor summaries: `cpufreq: vayu: governor: steps 0/0/0, 300/710/825 MHz, busiest 100/100/100 %, 53.8 C, screen off: slowest`, climbing to `61.5 C` (`thermal: vayu: hottest cluster0 (tsens0 s5) 63.0 C of 28 valid`).
  - `vayu-chg: holding at UEFI's limit (USB SDP port (APSD 0x1/0x0): capped at UEFI 500 mA (vayu_chg_sdp_cap=1); 3641 mV, 34 C, APSD 0x1, status 3)` — net charge current only `I=-94 mA` (f43b, SOC `3%`) / `I=-106 mA` (f45, SOC `83%`).
- **Impact:** Severe idle battery drain, warm chassis even with display off, and very slow charging on standard PC/USB SDP ports.
- **Concrete Fix:** Capture a `ps -axo pid,pcpu,time,comm` + thread wakeup sample during screen-off idle on `11cc4e72` to pinpoint the 3-cluster spin culprit (suspects: `nfcd` crash-loop P0-2, `wifid`/`sharingd` polling, `ctshimd` notification storm, or kernel poll threads like `vayu_fp` 2 ms / `buttons` 16 ms / `nvt` 20 Hz). Keep `vayu_chg_sdp_cap=1` safe by default on PC USB ports, or allow 900 mA only when negotiated.

### P1-3: Venus VPU5 (`vayu_venus=1`) Has Kernel Backport Only — Missing `/dev/vayu-venus` & Userland VT Stack on iOS 16.5
- **Verified Status in `i16-f12`:**
  - **PRESENT:** `F45-03` kernel backport in `i16-f12/tree/bsd/dev/vayu_venus.c` (`F45_03_X8796=7`, `HFI_DSP_QTBL_ADDR=4`, `WRAPPER_CPU_CLOCK_CONFIG=8`, `VENUS_VPU5_INTR_MASK=6`). Opt-in `vayu_venus=0` (absent from cmdline).
  - **MISSING completely on iOS 16.5:**
    - `cdevsw_add` / `/dev/vayu-venus` char device (`count('cdevsw_add') = 0`, `count('vayu_venus_vt') = 0`, `count('SESSION_OPEN') = 0` in `vayu_venus.c`)
    - `bsd/sys/vayu_venus_vt_abi.h`
    - `ul/userland/src/venus_vt_ctl.c`, `libhakios-venus-vt.c`, and staged `venus_vt_ctl` binary.
  - **Upstream Blocker (from `reports/f45-results.md`):** Even on iOS 27 where VPU5 firmware (`14:VIDEO.IR.1.2-00065-PROD-4`) boots live, `SESSION_OPEN[0]` returns `Input/output error (state=2)`.
- **What Is Needed for Safe, Working `vayu_venus=1` on iOS 16.5:**
  1. Fix the `SESSION_OPEN` HFI error first on iOS 27 (`5140` HFI error word dump) so HW encode/decode actually succeeds.
  2. Backport `F45-07` (`vayu_venus_vt_abi.h`, `/dev/vayu-venus` cdevsw, `venus_vt_ctl`, `libhakios-venus-vt.dylib`) to XNU-8796 (`i16-f12`), keeping `vayu_venus=0` default until RAM-probed.
  3. Free cmdline space (see P2-2) before adding `vayu_venus=1 vayu_venus_pwr=4 vayu_venus_gdsc=3`.

### P1-4: AirDrop `f38` Overlay Disabled & Hardcoded `"PIXEL"` Wi-Fi MAC (`02:50:49:58:45:4c`)
- **Evidence:**
  - `i16_f45_5140.log` & `i16_f43b_5140.log:100`: `vayu-bt: adv_bridge: mode 1 (0xfce9/0xfd54 -> legacy LE 0x2006/0x2008/0x200a; vayu_airdrop_f38=0)`.
  - `vayu_airdrop_f38` and `vayu_sharingd_fix` are **absent** from the flashed cmdline -> `init.c:3747` skips overlaying `/redwood/etc/airdrop-ld-f38/{com.apple.sharingd,com.apple.rapportd,com.apple.mDNSResponder}.plist`.
  - `i16_f43b_5140.log:37339` & `vayu_wifi.c:3601`:
    ```c
    static const uint8_t mac[VAYU_WLFW_MAC_ADDR_SIZE_V01] = { 0x02, 0x50, 0x49, 0x58, 0x45, 0x4c }; /* "PIXEL" */
    ```
  - `awdl0` attaches cleanly (`MTU 1484`, `social ch 6`, `MAC xx:xx:xx:xx:45:4e`); `ap1` SoftAP (`vayu_wifi_ap=1` via `vayu_f38=1`) and `vayu_hotspot_fix=1` are armed.
- **Concrete Fix:** Test `vayu_airdrop_f38=1 vayu_sharingd_fix=1` as a 1-variable RAM probe (after consolidating cmdline budget) and replace the hardcoded `"PIXEL"` Wi-Fi MAC in `vayu_wifi.c:3601` with a deterministic per-device MAC derived from device serial/NV.

### P1-5: `com.hakios.jbreg` Fails Every Boot With `exit(78)` (`ENOENT: /var/jb/bin/sh`)
- **Evidence:** `i16_f43b_5140.log:4354-4375` (`3x` occurrences across boot logs) & `ul/stage-f17/LaunchDaemons/com.hakios.jbreg.plist`:
  ```
  Could not find and/or execute program specified by service: 2: No such file or directory: /var/jb/bin/sh
  xpcproxy exited due to exit(78)
  ```
- **Impact:** `/private/var/tmp/HakiosMetal.clients` (`BrawlStars`) is never written, and `uicache`/`ls_rebuild` for `/private/preboot/jb-rw/Applications/*.app`, `org.coolstar.SileoStore`, and `com.tigisoftware.Filza` never runs.
- **Concrete Fix:** Use `/bin/sh` (or `/redwood/bin/sh` / a guard checking `[ -x /var/jb/bin/sh ]`) as `ProgramArguments[0]` in `com.hakios.jbreg.plist`, and verify `/var/jb` mount/symlink state after fixing **P0-1** (`ufs_var`).

### P1-6: IPA Downlink SRAM Route Mismatch (`vayu-dl-fix3`) & Incomplete `i16-f45` Live Verification
- **Evidence:**
  - `i16_f43b_5140.log:2710-2722`:
    ```
    vayu-dl-fix3: SRAM v6-hash slot 8 = 0xf8d20000, expected 0xf8da0000
    vayu-dl-fix3: route slots 2 of 4 MISMATCH; mux rule 0xf8da0080 (mux 1, bound 1), catch-all 0xf8da0000
    vayu-dl-fix4: modem rule: no rule to EP11 in the first 8 slots of the four route tables
    ```
  - `i16_f43b_5140.log:41582`: `net_test: cell-net: f41 failover (prim=pdp_ip0 en0Act=0 en0Ip=0 staUp=0 stalePrivDNS=1) -> rank=2` (F45-10 patched `net_test.m` for configd scrubbing & rank logging, and `vayu_cell_data.c:1975-1994` enforces `wda_dl_agg=0` under `vayu_cell_failover=1`).
  - **Verification Gap:** `i16_f45_5140.log` stopped at line 2,307 mid-`init` (`LaunchDaemons` listing), so **zero** post-boot runtime lines from `vayu_biod`, `net_test` (F45-10 scrub), `apphangd` (`callstatecontroller`), `SpringBoard`, or `Camera.app` were captured in the `f45` RAM probe.
- **Concrete Fix:** Investigate the `v6-hash slot 8 = 0xf8d20000` mismatch in `vayu_ipa_data.c`, verify `apphangd` `callstatecontroller` and `net_test` failover live outdoors (Wi-Fi link loss -> `pdp_ip0` + DNS), and extend `probe_i16_f45.py` to capture `5140` *after* `SpringBoard` settles plus run `ps -axo pid,pcpu,rss,comm`.

---

## P2 — Medium / Low Findings

| ID | Area | Evidence / `file:line` | Fix Recommendation |
|---|---|---|---|
| **P2-1** | `launchd` error/warning storm | `i16_f43b_5140.log`: `1386x Unable to find persona with type N`, `60x Invalid XPCService dictionary` (`MediaConversionService.framework/XPCServices`), `21x ThrottleInterval set to zero`, `6x com.apple.liveactivitiesd` `ThrottleInterval` string-vs-int. | Fix `ThrottleInterval` type in `com.apple.liveactivitiesd.plist`, clean `MediaConversionService` XPCService dict or disable unused stub, reduce persona lookup churn. |
| **P2-2** | Tight cmdline budget | `triboot-f45-i16-daily-flash.img`: raw `3,549 B` (`221` tokens, `0` duplicates), `+355` prefix = **`3,904 / 3,950 B`** (`46 B` pack margin, `191 B` XNU margin). | Consolidate redundant `f37`/`f38`/`f39`/`f41`/`f43`/`f45` flags under umbrella presets before adding `vayu_airdrop_f38=1`, `vayu_cam_rec_af=1`, or `vayu_venus=1`. |
| **P2-3** | Video AF fine-steps off | `i16-f12/ul/userland/src/camera_device.c:2656`: `vayu_cam_rec_af` defaults to `0` and is absent from cmdline. | Enable `vayu_cam_rec_af=1` in next Camera RAM probe. |
| **P2-4** | `bluetoothd` missing lookups & PMIC warnings | `i16_f43b_5140.log`: `vayu-bt: pmic pm8150 S4A/L7A/L2C/L11C: no channel` (read-only apps arbiter; RPMh votes succeed); failed XPC lookups `com.apple.BTServer.le`, `locationd.registration`, `wifi.manager`, `BTPacketLogger` (`err=37`). | Downgrade expected `no channel` PMIC probe messages to info; verify `BTServer.le` / BLE Continuity advertises properly with `vayu_airdrop_f38=1`. |
| **P2-5** | Minor HW warnings | `i16_f45_5140.log`: `buttons: 1 failed` SPMI read (`transfer was dropped` / 1662); `vayu-haptic: 0x52 <- 0x02, reads 0000` (`ILIM_CFG`); `vayu: 18: GMU does not answer (0)` to msg 30 (answered late `verdict 0`). | Monitor `buttons` drop rate; verify `ILIM_CFG` writeability on PM8150B; give msg 30 slightly longer poll window in `vayu_adreno.c`. |
| **P2-6** | Boot-log noise & `probe_i16_f45.py` truncation | `nvt-qup: gsi: 64 transfers traced` dumps ~350 lines on every boot; `i16_f45_5140.log` ended at line 2,307 inside `LaunchDaemons` listing (`grep` also flags `i16_f43b_5140.log` as binary due to NUL/control bytes). | Default `nvt_qup_gsi_trace=0` in daily images; strip NUL bytes in log capture and wait until `+140s` post-boot in probe scripts. |
| **P2-7** | Untested working-looking features | `vayu-mux` (`05ac:12a8` Apple USBMux v2): `interface 2 ready`, `sock_connect 127.0.0.1:62078 ok`, `open=1 close=1 bad=0 drop=0`, `vayu_lockdown_bridge` + `usbctld` running (no AFC copy test logged). `/dev/vayu-ir` ready + `MiRemote.app` mounted (no IR TX test logged). `vayu_smsd` runs cleanly (polls `/dev/vayu-sms` 1/s until modem init). | Add automated AFC read/write test, `vayu_irtest` smoke check, and post-modem `vayu_smsd` + `vayu-voice` live checks to the next probe. |

---

## Verified Clean / Working Checks
- **`vayu_en2_isolate=1`:** Confirmed live in `i16_f45_5140.log` (`no default route via en2 (10.11.0.0/24 stays local)`).
- **Cmdline Hygiene:** `0` duplicate tokens across 221 tokens; `build-i16-f45.log` compiled cleanly (`0` errors, only `make -j9` & `--minimize` warnings).
- **RUCA Scoping (`vayu_ruca_policy.h`):** Strictly scoped to Russian gov/bank/NSPK/Mir/domestic in mode `2`, anti-MITM brand denylist active, SHA-256 pin verified, zero global TrustStore writes.
- **Display & Touch:** `120.000 Hz` INTF1 vsync grid armed (`0` dropped frames, `0` late >¼ frame), Novatek NT36675 fw `198` active at `240 Hz` (idle `30/20 Hz`).
- **GPU:** Adreno 640 (`0x6040001`, speed bin 1) up at `585 MHz` (idles down to `257 MHz`), zap shader authenticated, `0x600dc0de` write verified.
- **Audio / Haptics / Torch / Buttons:** `vayu-audio=4`, `vayu_call_mic_share=1`, `vayu_calls_fix=1`, `vayu_torch_fix=2` (`125 mA`, `10 s` cap), `vayu-haptic` ready, buttons active.
- **F45-01 & F45-10 Source Presence:** All 4 kernel objects recompiled in `build-i16-f45.log` and all 3 userland binaries (`vayu_biod`, `net_test`, `apphangd`) matched staged `i16-ul-stage/bin/` sizes.

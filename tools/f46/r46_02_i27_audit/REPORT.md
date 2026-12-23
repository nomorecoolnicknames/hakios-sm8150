# R46-02 Forensic Audit Report — HakiOS iOS 27 (`i27-f45`) on POCO X3 Pro (`vayu`, SM8150, `11cc4e72`)

- **Auditor:** R46-02 (Deep Forensic Bug Hunter, strictly READ-ONLY)
- **Date:** 2026-12-23
- **Primary Evidence Inspected:**
  - `gunwest:/home/gun/vayu-claude/part4/f45-probe/i27-f45-run/i27_f45_5140.log` (`1,138,167 B`, `15,707` lines)
  - `gunwest:/home/gun/vayu-claude/part4/f45-probe/i27_f44c_m1/i27_f44c_m1_5140.log` (`856 KB`) & `i27_f44c_m2/i27_f44c_m2_5140.log` (`900 KB`)
  - `gunwest:/home/gun/vayu-claude/part4/f45-probe/probe_i27_f45.py`, `probe_i27_f45_hw_encode.py`, `flash_f45_verified.log`
  - Visual screenshot: [`f45-work/shots/i27_f45_lock_upright.png`](file:///home/vlad/brawl2/f45-work/shots/i27_f45_lock_upright.png) (exact live cmdline transcribed from console)
  - `macbuild`: `~/hakios-build/vayu-shared/`, `~/hakios-build/f43-work/`, `~/hakios-build/f44-work/`, `~/hakios-build/f45-work/`, `~/hakios-build/lsreg27/`, `~/hakios-build/miremote/`
  - Local reports/packages: `f44_09`, `f45_05`, `f45_07`, `f45_09`, `f46_01`, `f46_02`, `f46_03`, `reports/f45-results.md`, `reports/HARDWARE-OS-MATRIX.md`
- **Safety / Hygiene:** Zero mutations to live trees, zero phone/adb/fastboot calls, zero Codex/subagent calls, zero DualSense/gamepad ideas, zero secrets.

---

## Executive Summary

Cross-checking the live `i27_f45_5140.log`, `i27_f44c_m1/m2` logs, the **actual `i27_f45_lock_upright.png` screenshot**, and `macbuild` Mach-O disassemblies uncovered **10 P0 blockers**, **7 P1 issues**, and **5 P2 items**.

The **single biggest shock**: **`i27_f45_lock_upright.png` is NOT a Lock Screen** — it is the raw boot console (`log: handed to the kernel (usb_handover=1)`), because **`backboardd[62]` suffered a `58.48 s` cold shader compile stall on `VfxXgh+A3Xghfc` (`0 hits, 2 misses`)** and recorded **`0 vsync notifications, 0 swaps, 0 presents`** across the entire 155 s capture — even though `i27_f44c_m1/m2` hit `198 cache hits / 1 miss` (`0.16–1.07 ms`) with the exact same `HakiosMetal` binary size (`8,873,408 B`) and `917`-stage cache!

---

## P0 — Critical Blockers / Regressions (Live-Proven)

### P0-1: Complete Shader Cache Miss in `i27-f45` (`58.48 s` Stall, `0` Frames Presented, Boot Console Captured)
- **Evidence:**
  - `i27_f45_5140.log:2425-2427`: `Action A: installed HakiosMetal.f33 -> /System/Library/Extensions/HakiosMetal.bundle/HakiosMetal (8873408 bytes)` + `Action B: unpacked 917 stage(s) from /private/bootstrap/share/metal-cache.vmc.gz`.
  - `i27_f45_5140.log:14102`: `HakiosMetal[backboardd 62]: pipeline cache: render VfxXgh+A3Xghfc in 58477.37 ms, 0 stages from the cache, 2 compiled (this process: 0 hits, 2 misses)`!
  - `i27_f45_5140.log:9621,9705,9720`: `cameracaptured[60]` also missed (`1786.77 ms`, `4461.74 ms`, `1839.84 ms`; ending at `36 hits, 48 misses`).
  - Contrast with `i27_f44c_m1_5140.log`: `backboardd[62]` `VfxXgh+A3Xghfc` in **`2.91 ms` (`2 hits, 0 misses`)**; `i27_f44c_m2_5140.log`: **`0.91 ms` (`198 hits, 1 miss`)** and `99 swaps / 85 presents` (`m1`), `69 swaps / 55 presents` (`m2`).
  - `i27_f45_5140.log:14339,14707,15095,15465`: **`0 vsync notifications, 0 swaps, 0 presents`** throughout the entire `i27-f45` run.
  - Visual proof: [`i27_f45_lock_upright.png`](file:///home/vlad/brawl2/f45-work/shots/i27_f45_lock_upright.png) literally shows the raw boot console text log instead of iOS UI.
  - Also note: **`vayu_metal_turbo=1`, `metal_spec_halve=1`, `vayu_metal_fg_prio=1` are ALL missing (0 log hits)** from the `i27-f45` cmdline (only `vayu_metal_wb_fast=1` is active via `vayu_i27_f43=1`).
- **Root Cause:** Either a `CACHE_BUILD` mismatch / staging race against `metal-cache.vmc.gz`, or CPU contention (`xpcproxy` storm + thermal throttling `80.3–82.2 °C`) combined with missing `vayu_metal_fg_prio=1` (`CompilerGateF45`) / `vayu_metal_turbo=1` (`ShaderL1Cache(256)`).
- **Fix Plan:**
  1. Pin `CACHE_BUILD` in `HakiosMetal` (or verify/re-harvest `metal-cache.vmc.gz` against the exact staged `HakiosMetal` binary) so `backboardd[62]` hits `VfxXgh+A3Xghfc` in `< 3 ms`.
  2. Add `vayu_metal_turbo=1 metal_spec_halve=1 vayu_metal_fg_prio=1` (paired with already-active `vayu_metal_wb_fast=1`).
  3. Fix the misleading hardcoded `"HakiosMetal.f33"` log string in `vayu_preboot.f43.c:209`.
  4. Never mark a RAM-probe shot as `lock_upright.png` without asserting `presents > 0` in `VAYU FB120`!

### P0-2: Systemic `pac_ret` / `pac_call` Left Inside Shipped `arm64e` Userland Binaries (74.8M+ EL1 PAC Traps + `82.2 °C` Throttling)
- **Evidence (`otool -tV` on `macbuild`):**
  | Binary | `pac_ret` | `pac_call` | Notes |
  |---|---:|---:|---|
  | `f43-work/out/MiRemote.f43.i27` | **42** | **61** | `15 blraa, 4 braa, 42 pacda, 42 pacia` |
  | `miremote/out/MiRemote.i27.app/MiRemote` | **238** | **92** | `162 pacibsp, 76 retab, 39 pacia, 39 pacda, 10 blraa, 4 braa` |
  | `miremote/out/vayu_irsend.i27` | **39** | **6** | `21 pacibsp, 18 retab, 6 blraa` |
  | `lsreg27/vayu_lsreg.i27` | **3** | **2** | `2 pacibsp, 1 retab, 1 pacia, 1 pacda` |
  | `f43-work/out/passcoded.f43.i27` | 0 | **44** | Missing `-fno-ptrauth-calls` |
  | `f43-work/out/libhakios.bio.f43.i27.dylib` | **3** | **36** | Missing both flags |
  | `f43-work/out/vayu_biod.f43.i27` | **9** | **10** | Replaced by `F46-03` |
  | `f43-work/out/libvayu-preboot.f43.dylib` | 0 | **19** | Missing `-fno-ptrauth-calls` |
  | `f43-work/out/ctshimd.f43.i27` | **8** | **13** | Fixed in `F46-02` (`0/0`) |
  | `f43-work/out/apphangd.f43.i27` | **3** | **6** | Fixed in `F46-02` (`0/0`) |
  | `f43-work/out/libhakios.ruca.f43.i27.dylib` | **2** | **8** | Fixed in `F46-01` (`0/0`) |
  | `f43-work/out/ruca_selftest.f43.i27` | **2** | **2** | Fixed in `F46-01` (`0/0`) |
  | `f44-work/out/libhakios-venus-vt.f44.dylib` | 0 | **3** | `pac_call=3` |
  | `f45-work/out/libhakios-venus-vt.f45.dylib` | 0 | **3** | `pac_call=3` |
  | `f43-work/out/cam27_photo` | 0 | **5** | Missing `-fno-ptrauth-calls` |
  | `f43-work/out/vayu_launchd_merge.f43` / `f44` | 0 | **1** | Fixed in `F46-02` (`0/0`) |
  | `f45-work/out/venus_vt_ctl.f45` | 0 | **1** | Minor |
  | `HakiosMetal.f43.arm64e.gz` / `vayu_screenrec.f45` | **0** | **0** | Clean |
- **Live Impact (`i27_f45_5140.log:15084`):** `VAYU PACEMU: traps by cpu at beat 12: 15282200 16517600 13237892 11416885 5626761 2499707 10214566 0` (**74.8M+ EL1 traps** in ~155 s; CPU 0–6 hitting **80.3–82.2 °C** thermal throttle `level 0 -> 1` three times at L6901, L7687, L13869, L14149, L14730!).
- **Fix Plan:** Rebuild EVERY HakiOS-owned `arm64e` binary/dylib (`MiRemote`, `vayu_irsend`, `vayu_lsreg`, `libvayu-preboot`, `cam27_photo`, `libhakios-venus-vt`, `venus_vt_ctl`, plus staging `F46-01`/`F46-02`/`F46-03` outputs) with `-arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics` and enforce `pac_ret=0 && pac_call=0` in CI.

### P0-3: `xpcproxy` Respawn Storm (`250` Execs, `29` Exit-Pace Bursts) & `vayu_launchd_merge.f44` `absent=9`
- **Evidence:**
  - `i27_f45_5140.log:2073`: `vayu_launchd_merge.f44: disabled=32/41 absent=9 undisabled=7`.
  - Top exec count: **`xpcproxy = 250x`** (next highest is `SetStoreUpdateService = 7x`!).
  - `i27_f45_5140.log:4956..10364`: **29 separate `vayu-calm27: xpcproxy rapid exit(0) 8 times in 5s -> exit-pace 500 ms` bursts!**
  - `i27_f45_5140.log:10076`: `vayu-calm27: top exits xpcproxy=221(0/2/0) keybagd=5(0/1/0) MSUEarlyBootTask=2(1/0/0) launchd=2(1/0/0) CloudKeychainPro=2(0/0/0) mount=2(0/0/0)`.
  - `i27_f45_5140.log:13849`: `xpcproxy=27(0/0/0) com.apple.datami=2 BlueTool=1 UserEventAgent=1 peakpowermanager=1 addNetworkInterf=1`.
  - `vayu_calm27` successfully capped `xpcproxy` sleep to `500 ms` (confirming `F45-05` cap worked), **but** because `calm27` only logs `p->p_comm` (`"xpcproxy"`), the real culprit(s) exiting before `exec()` are masked, AND `vayu_launchd_merge.f44` still leaves **9** rules unmatched/absent.
- **Fix Plan:**
  1. Log `proc_name`/`argv[0]` or `launchd` job label on rapid `xpcproxy` exit before `exec()` so we can add the exact storming daemon(s) to `vayu_launchd_merge` (rule 42+).
  2. Audit the 9 `absent` labels in `vayu_launchd_merge_rules.f44.h` against the live iOS 27 `/System/Library/LaunchDaemons` and `/xpc/launchd.plist` to confirm whether any are renamed in iOS 27 (e.g., `fitcored`, `modelmanagerd`, etc.).

### P0-4: `MiRemote.app` Icon Missing on Home Screen (`regApp=0 rebuildSys=0 -> installed=0`)
- **Evidence:**
  - `i27_f45_5140.log:2438`: `vayu-preboot: Action F: staged MiRemote.app (6 files) -> /Applications/MiRemote.app (unlink LastBuild=0 Migration=-1)`.
  - `i27_f45_5140.log:9700-9701` (and identically in `f44c_m1:10049-10050`, `f44c_m2:10036-10038`):
    ```
    vayu-preboot: SB MiRemote: +18s applicationIsInstalled(com.hakios.miremote)=0
    vayu-preboot: SB MiRemote: fallback regApp=0 rebuildSys=0 -> installed=0
    ```
  - Code inspection ([`vayu_preboot.f43.c:855-863`](file:///Volumes/VladBuild/home/hakios-build/f43-work/f43_05_i27_ruca_sapd_miremote/vayu_preboot.f43.c)): `SpringBoard` runs as uid `501` (`mobile`) **without** `com.apple.lsapplicationworkspace.rebuildappdatabases` or `com.apple.private.mobileinstall.allowedSPI`, so `registerApplication:` and `_LSPrivateRebuildApplicationDatabasesForSystemApps:internal:user:` both silently return `0`!
  - Furthermore, `MiRemote.f43.i27` still has **`pac_ret=42 pac_call=61`** (and `miremote/out/MiRemote.i27.app/MiRemote` has `pac_ret=238 pac_call=92`; `vayu_irsend.i27` has `39/6`; `vayu_lsreg.i27` has `3/2`), AND `Info.plist` omits `CFBundleExecutable`/`LS` metadata compatibility check (`DTSDKName=iphoneos16.5`, `_CodeSignature` rebuilt from flat `_CodeResources`).
- **Fix Plan:**
  1. Rebuild `MiRemote.app`, `vayu_irsend.i27`, and `vayu_lsreg.i27` with `-fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics` (`pac_ret=0, pac_call=0`).
  2. Call `vayu_lsreg` (root, carrying `com.apple.lsapplicationworkspace.rebuildappdatabases` + `com.apple.private.mobileinstall.allowedSPI`) from `vayu-preboot` (uid `0`!) or launchd **after** `installd`/`lsd` are up — NOT from `SpringBoard` (uid `501`).
  3. Capture `installd` / `lsd` rejection reason (ad-hoc `_CodeSignature/CodeResources` validation vs `DTSDKName=iphoneos16.5` / `MiRemote` binary).

### P0-5: `vayu-ipa-qmi` Failure Blocks All Cellular Data (`firmware NOT READY`)
- **Evidence:**
  - `i27_f45_5140.log:6839`: `vayu-ipa: firmware probe: ipa_fws.mdt not found in /fw, /private/bootstrap/fw, or /redwood/fw`.
  - `i27_f45_5140.log:12208`: `vayu-ipa-qmi: S1 SMP2P: ERROR ours (428, AP -> modem) "ipa" absent 0, the modem's (435, its clock query) "ipa" absent 0, firmware NOT READY (5000 ms)`.
  - `i27_f45_5140.log:12212`: `vayu-ipa-qmi: S2 PUBLISH 0x31/1: ERROR IPA firmware/SMP2P not ready; no INIT_MODEM_DRIVER`.
  - Code location: `vayu-shared/bsd/dev/vayu_ipa_qmi.c:1587-1603`.
- **Impact:** Zero `INIT_MODEM_DRIVER`, zero `vayu_ipa_ready()`, zero WDS packet data on `pdp_ip0`.
- **Fix Plan:** Ensure `ipa_fws.mdt` (or `vayu_pas_load` IPA firmware handoff) runs and finishes SMP2P `"ipa"` (entry 428) handshake before `vayu_ipa_qmi` times out at 5,000 ms (or increase wait / retry after modem SMP2P `slave-kernel = 0x6`).

### P0-6: Cellular Stack Stuck in DMS Mode `5` (Offline / LPM), ICCID/IMSI Errors & `F46-02` Missing
- **Evidence:**
  - `i27_f45_5140.log:659`: `vayu-cell-net: ready: pdp_ip0, vayu_wds=1 default_route=1; no CommCenter, no configd, no DNS publication` (`F46-02` `net_test`/`ctshimd`/`apphangd` NOT staged/registered!).
  - `i27_f45_5140.log:12021-12023`: **`vayu-cell: DMS operating mode 5 (not online), offline reason 65535, hardware restricted 255`** -> **`NAS automatic registration paused (DMS not ONLINE)`**.
  - `i27_f45_5140.log:14908-14918,15650-15670`: SIM slot 2 PRESENT (USIM+ISIM), but `ICCID`/`IMSI` fail (`result 1 error 3`, then `result 1 error 37`), `network: SEARCHING (2), CS detached (2), PS detached (2), signal -2147483648 dBm`.
  - `i27_f45_5140.log:11961,12011-12015`: `vayu-sms`: `get supported messages error 71`, `list messages result 1 error 47` (`storage 0 not ready`).
- **Fix Plan:**
  1. Investigate why DMS starts in `operating mode 5` (LPM/low-power) instead of `0` (ONLINE) on iOS 27 — likely missing `DMS_SET_OPERATING_MODE(0)` or `vayu_cell_online` flag.
  2. Integrate **`F46-02`** (`net_test.f46.i27`, `ctshimd.f46.i27`, `apphangd.f46.i27`, `vayu_launchd_merge.f46.i27`, all `pac_ret=0 pac_call=0`) so `pdp_ip0` publishes to `configd`/`SCDynamicStore` and `apphangd` replaces stock `callservicesd`.
  3. **F46-02 integration gap:** `vayu-shared/bsd/dev/vayu_wifi_sta.c` still lacks native `kern.vayu_wifi_sta` sysctl (works via `ENOENT -> SIOCGIFFLAGS(en0)` fallback, but apply `--vayu-shared` patch for clean parity).

### P0-7: `vayu-jack` J9 Codec Init Failed -> 3.5 mm Jack & Microphone Capture Dead
- **Evidence:**
  - `i27_f45_5140.log:11397`: `vayu-jack: J9: after the SIDO switch to RCO/BG the codec answers but does not keep its state (0x0606=00, wanted bit 2)`.
  - `i27_f45_5140.log:11423-11425`: `FAILED: J9: the codec is gone after the SIDO switch to RCO/BG (5 tries, addresses asked again)` -> `did not come up in 3 attempts (reset retries 2)`.
  - `i27_f45_5140.log:11465-11467`: `J8: POWER INACTIVE after the failure` -> **`vayu-audio: mic: the capture needs vayu_jack>=2 (the codec): not started`**.
  - Code location: `vayu-shared/bsd/dev/vayu_jack.c:1707-1725` (`wcd_update(0x0603, 0x80)` -> `0x0606` bits `0x02/0x01/0x04`, `spin_us(110)`).
- **Fix Plan:** Compare WCD934x SIDO switch sequencing/rail timing (`lnbclka2+4` + `0x0602`/`0x0603`/`0x0606`) against `i16` working `vayu_jack` run and mainline `wcd934x.c` (check if `0x0602` bits 7 & 2 are cleared prior to switch or if `spin_us(110)` is too short / regulator missing).

### P0-8: `vayu-wifi` Has No PMK Loaded (`W25 S0 pmk: ERROR not set`)
- **Evidence:**
  - `i27_f45_5140.log:12600`: `vayu-wifi: W25 S0 pmk: ERROR not set (vayu_wifi_pmk_file=1 needed for RSN)`.
  - `i27_f45_5140.log:13016`: Passive scan DID work and saw a real AP (`ch 1 rssi -85`), but RSN association cannot run without PMK / `vayu_wifi_pmk_file=1`.
  - Meanwhile, `i27_f45_5140.log:14851..15707` spammed hundreds of `vayu-wifi: htc: wmi tx eid 1 on ce3 252 bytes ... WMI payload withheld` lines.
- **Fix Plan:** Enable `vayu_wifi_pmk_file=1` (pointing to local non-secret credential file on device) or test live Settings Wi-Fi join flow; rate-limit HTC WMI TX spam in daily logs.

### P0-9: Touch ID Completely Disabled in `i27-f45` (`F46-03` Not Integrated)
- **Evidence:**
  - `i27_f45_5140.log:256`: `VAYU FP: AppleBiometricServices not registered (vayu27=1 and vayu_fp_real=N or vayu_bio27_hw=1 are needed)`.
  - `i27_f45_lock_upright.png`: `sweetinject` omits `libhakios.bio.dylib`; cmdline lacks `vayu_fp_bio_ta=1 vayu_fp_f45=1`.
  - `f43-work/out/vayu_biod.f43.i27` has `pac_ret=9 pac_call=10` and `libhakios.bio.f43.i27.dylib` has `pac_ret=3 pac_call=36`.
- **Fix Plan:** Apply **`F46-03`** (`apply_f46_03_i27_touchid.py` + `build_f46_03_i27_biod.sh`), **AND add `-fno-ptrauth-calls -fno-ptrauth-intrinsics`** to `build_f46_03_i27_biod.sh` (currently it only passes `-fno-ptrauth-returns` — see P1-4!).

### P0-10: `VAYU SURFPOOL` Only Allocated `1 of 3` Below-4G Contiguous Display Slots (`KERN_NO_SPACE`)
- **Evidence:**
  - `i27_f45_5140.log:84-129` (also reproduced identically in `i27_f44c_m1` and `m2`!):
    - `block of 3 x 10452992 bytes` failed all 4 rungs (`0x100000000` -> `0xf7000000`) with `KERN_NO_SPACE (3)`.
    - `slot 0` placed at `0xfee48000..0xff840000`; `slot 1` failed all 4 rungs with `KERN_NO_SPACE (3)`.
    - `ready requested=3 slots=1 bytes=10452992`.
  - Code location: `osfmk/arm64/vayu_mem.c:600-660`.
- **Impact:** Triple-buffered compositor (`backboardd` + 2 swap surfaces) only gets **1** zero-copy contiguous below-4G slot; the other 2 fall back to normal IOSurfaces.
- **Fix Plan:** Reserve `vayu_surface_pool` earlier (or widen/lower ceiling ladder below `0xf7000000` / audit what occupies `< 4 GiB` DMA region before `vayu_surface_pool_start()`).

---

## P1 — High-Impact Subsystem Bugs & Integration Gaps

### P1-1: ReplayKit / `vayu_screenrec` Still Running `f41` SW-Only (`maxFps=24`, NO `vayu_replay_hw_prefer=1`)
- **Evidence:** `i27_f45_5140.log:14316-14338,14709`:
  - `vayu-replay-f41[299]: armed: vayu_screenrec ... localMux=2 ... threads=2 maxInflight=2 maxFps=24 fallback=1`
  - `session: req='hvc1' step=0('hvc1' id=-) 540x1200 -> 0 (sw=1)`
  - `vayu_replay_hw_prefer` has **0 hits** in `i27_f45_5140.log` and `vayu-shared/bsd/` (only defined in header `vayu_i27_fluency_f45_logic.h`).
  - Meanwhile, `venus_vt_ctl[296,297,298]` ran at `L14300-14315` with **zero** `vayu-venus:` kernel log lines recorded (and `i27-f45-hwenc/` on `gunwest` is empty — `0` MP4s saved!).
- **Fix Plan:** Stage `libhakios-replay.f45.i27.dylib` (`pac_ret=0, pac_call=0`), add `vayu_replay_hw_prefer=1`, and fix `SESSION_OPEN EIO` in `vayu_venus.c` so `venus_vt_ctl` / `vayu_screenrec vthw` actually encode via SM8150 VPU5 (`14:VIDEO.IR.1.2-00065-PROD-4`).

### P1-2: `F45-05` Fluency Features Partially Unwired (`vayu_fluency27=1` Only Hit `cpufreq` + `vsync_lead=800`)
- **Evidence (`i27_f45_5140.log` grep):**
  - **ACTIVE:** `cpufreq: vayu: f45 fluency: touch_poke=1 latch_ms=350 ui_floor=1(200 ms) sdp_icl_lift=1` (L1968), `vayu-vsync: 2: f45 lead=800 us` (L621), `vayu_surface_ev27=1` (L150), `vayu_metal_wb_fast=1` (L6386, L7613), `vayu_wifi_linkloss=1` (L12606), `vayu_cell27_outdoor=1` (L646, L11573, L11581), `vayu_i27_power_save=1` (L1959).
  - **NOT LOGGED / MISSING:** `vayu_metal_turbo=1`, `metal_spec_halve=1`, `vayu_metal_fg_prio=1`, `vayu_replay_hw_prefer=1`, `hakios_display_frames` activity, `vayu_mdp_sleep_flush=1` (verify `vayu_mdp.c` and `SweetFramebuffer.cpp` hooks).
  - **Also check `i27_f45_5140.log:15541`:** `cpufreq: vayu: boot hold over: the rows follow the load` fired very late (near the end of the 155 s run — `vayu_boot_hold=180`!), keeping clocks pinned hot during the thermal spikes.

### P1-3: `EXC_RESOURCE` High-Watermark & `EXC_CORPSE_NOTIFY` Errors + Thread Limit Hits
- **Evidence (`i27_f45_5140.log`):**
  - `L5418-5435`: `driverkitd [74]` crossed `ActiveSoft 6 MB` -> `vm: WARNING truncating corpse footprint buffer (25168 KiB) to maximum size (512 KiB)` -> `Failed to send exception EXC_CORPSE_NOTIFY. error code: 5 for pid 74`.
  - `L7490-7733`: `donotdisturbd [126]` crossed `9 MB` -> same corpse truncation + `EXC_CORPSE_NOTIFY err=5`.
  - `L9691-9694`: `nehelper [134]` crossed `6 MB` -> same corpse truncation + `EXC_CORPSE_NOTIFY err=5`.
  - `L6900`: `CommCenter[90]` crossed thread count high watermark (`32`).
  - `L8307`: `contextstored[59]` crossed thread count high watermark (`32`).
  - `L9917`: `dasd[75]` crossed thread count high watermark (`32`).
- **Root Cause:** `ReportCrash` / `ReportCrashService` are disabled by `vayu_launchd_merge` (causing `EXC_CORPSE_NOTIFY err=5`), while stock iOS 27 `jetsamproperties.D22.plist` soft limits (`6–9 MB`, `32` threads) are tight for `driverkitd`/`donotdisturbd`/`nehelper`/`CommCenter`/`contextstored`/`dasd` under `arm64e` + `dyld` shared-region unnest.
- **Fix Plan:** Disable `driverkitd`/`donotdisturbd` if unneeded, or accept `EXC_CORPSE_NOTIFY err=5` as benign noise when `ReportCrash` is off; inspect why `vm` allocates a `25,168 KiB` corpse footprint buffer on every soft high-watermark event (memory/CPU spike!).

### P1-4: `F46-01` (`qr.nspk.ru`) & `F46-03` (`vayu_biod`) Integration Gaps
- **`F46-01` (RUCA `qr.nspk.ru`):** Ready and clean (`pac_ret=0, pac_text=0`, `696/696 PASS`, macOS 27 Layer 1+3 `10/10 PASS`), **but NOT yet staged** into `i27-f45` (still ships `libhakios.ruca.f43.i27.dylib`, `pac_ret=2 pac_call=8`). Note: `i27_f45_5140.log:2437` confirms `Action RUCA` merged it cleanly into `kern.exec_inject` (`894 B, mode=2-strict-RU, 6 scoped targets ONLY`), and `L6644` injected into `nsurlsessiond`, but `ruca_selftest` was NOT run in `i27-f45`.
- **`F46-03` (`vayu_biod` / Touch ID):** `build_f46_03_i27_biod.sh` builds with `-arch arm64e -fno-ptrauth-returns` **without `-fno-ptrauth-calls -fno-ptrauth-intrinsics`** (same gap that left `pac_call=10..44` in `f43-07` binaries!). Add those flags + `pac_call=0` check before staging.
- **`F46-02` (`net_test` / `ctshimd` / `apphangd`):** Clean `pac_ret=0, pac_call=0` and `0` MachService conflicts, **but NOT yet staged** into `i27-f45`. Remember to pair with `--vayu-shared` `kern.vayu_wifi_sta` patch for full parity with `F45-09`.

### P1-5: `vayu_usbnet` Packet Drops (`116 / 838`) & Apple USB `05ac:12a8` AFC Not Exercised
- **Evidence:**
  - `i27_f45_5140.log:14078`: `vayu-usbnet: 716 frames in (57129 bytes), 838 out (1081972 bytes), 116 dropped; 1904 events` (**13.8% drop rate** relative to outbound frames!).
  - `i27_f45_5140.log:10052-12093`: Repeated `setup 21 43 000e 0000 0000` / `packet filter 000e` chatter (`14x`).
  - `vayu_lockdown_bridge` spawned cleanly at `L2419` (pid 14), **but** zero `05ac:12a8` / AFC verification occurred in `i27_f45_5140.log`.
- **Fix Plan:** Inspect `vayu-usbnet` RX/TX ring drop counter (`116 dropped`), verify `vayu_usb_mux=1` + `05ac:12a8` AFC live in next RAM probe.

### P1-6: `vayu-venus` Dual-Logging & Missing `ping` Response (`EVENT_NOTIFY 0x1004/0`)
- **Evidence:**
  - `i27_f45_5140.log:9565-9590`: `SYS_INIT done: error 0, 75 properties`, `FIRMWARE VERSION: "14:VIDEO.IR.1.2-00065-PROD-4"`, `EVENT_NOTIFY: session 0xbeef, event 0x2, data 0x1004/0`, **`3 packets; SYS_INIT OK, version SEEN, ping not seen`**.
  - Notice `vayu-venus`, `vayu-wifi`, `vayu-bt`, `vayu-cell`, `vayu-jack`, `vayu-audio`, `vayu-camera`, `vayu-sms`, `vayu-ipa` print **every single log line TWICE** (`L692/693`, `L9565/9566`, `L11425/11426`, `L14906/14907`, etc.), doubling serial I/O overhead and causing garbled interleaved lines (`L667`, `L669`, `L11658`, `L11965`, `L11971`, `L11983`).
- **Fix Plan:** Deduplicate `say()` output path (writing to both console and serial ring without duplicating on `5140` stream), and fix the `ping` event / `SESSION_OPEN EIO` inside `vayu_venus.c`.

### P1-7: Camera Hardware Deferred Only — Zero Live Camera Capture Tested in `i27-f45`
- **Evidence:** `i27_f45_5140.log:480-505` confirms all 3 sensors configured (`IMX582` rear, `S5K3T2` front, `OV8856` ultrawide, `vayu_cam_uw=1`, `vayu_cam_uw_pin=1`, `vayu_torch_fix=1`, `lazy ring deferred 0 KB at idle`). However, **no `cam27_photo` or Camera.app capture ran** during `i27-f45`, and `cameracaptured[60]` hit `1.79–4.46 s` shader compiles (`L9621-9720`). Also `vayu_cam27` logs `gcc camera_ahb 0xb008 = 0x80000003 (OFF), camera_xo 0xb044 = 0x80000000 (OFF)` at boot (expected for lazy power-on, verify live capture after fixing P0-1 shader cache).

---

## P2 — Minor Bugs, Power/Thermal Waste & Cmdline Hygiene

### P2-1: `devfs: ufs_bk44: name slot allocation failed (Errno=17)`
- **Evidence:** `i27_f45_5140.log:719`: `devfs: ufs_bk44: name slot allocation failed (Errno=17)` (`EEXIST`). Minor duplicate devfs node registration.

### P2-2: Bluetooth / AirDrop `BlueTool` Unnest & Missing `bluetoothd` Verification
- **Evidence:** `i27_f45_5140.log:9894-9899`: `vayu-bt` reached step `9/9` (`115200 8N1`, `vayu_bt_keep=1`). `L2431`: `vayu-preboot` flipped `com.apple.bluetoothd` disabled->false in RAM-COW. `BlueTool` ran `3x`, exited once (`L13849`), and `L14419` triggered DYLD shared-region unnest (`0x1fa000000->0x1fe000000`). No live BLE/AirDrop transfer tested in `i27-f45`.

### P2-3: `dyld` Shared-Region Unnest Warnings Increase Memory Footprint
- **Evidence:** `i27_f45_5140.log:14301,14303,14315,14318,14332,14419` (`venus_vt_ctl`, `vayu_screenrec`, `BlueTool`). Triggered by ad-hoc/debug/interpose binaries (`DYLD_INSERT_LIBRARIES`) — expected for diagnostic CLIs, monitor RAM impact on 6 GB `vayu`.

### P2-4: `vayu_boot_hold=180` + `vayu-cpufreq` High Thermals (`80.3–82.2 °C`) & `cpus=7`
- **Evidence:** `i27_f45_5140.log:15541` (`boot hold over` fires at ~150 s), `L13778/14568/15335` (`1785/1804/2131 MHz` at `100%` CPU0, `69.9–76.1 °C`), 3 thermal throttle excursions `> 80 °C` in 155 s. Fixing P0-1 (`58.5 s` compile) + P0-2 (`74.8M` PAC traps) + P0-3 (`250x xpcproxy`) will slash both CPU load and thermals.

### P2-5: Cmdline Budget (`3636 / 4095` Bytes — Only `459 Bytes` Left!)
- **Evidence:** [`reports/f45-results.md:27`](file:///home/vlad/brawl2/reports/f45-results.md#L27) and full cmdline in [`i27_f45_lock_upright.png`](file:///home/vlad/brawl2/f45-work/shots/i27_f45_lock_upright.png).
- **Exact Byte Cost of Proposed `f46` / Fluency Flags:**
  | Flag(s) | Bytes (incl. space) |
  |---|---:|
  | `vayu_metal_turbo=1 metal_spec_halve=1 vayu_metal_fg_prio=1` | `58` |
  | `vayu_replay_hw_prefer=1` | `24` |
  | `vayu_fp_bio_ta=1 vayu_fp_f45=1` | `31` |
  | `vayu_wifi_pmk_file=1` | `21` |
  | **Total new flags** | **`134 B`** |
  | **Projected cmdline** | **`3770 / 4095` (`325 B` headroom left)** |
- **Recommendation (save ~120+ bytes):** Consolidate redundant individual flags already implied by `vayu_i27_f43=1` / `vayu_fluency27=1` / `vayu_i27_power_save=1`, and move `sweetinject=` targets out of kernel cmdline into `/private/bootstrap/` config so cmdline stays well below `3,500 B` permanently.

---

## Priority Fix Order for Next Build (`i27-f46`)

1. **Fix P0-1 (Shader Cache Miss + `vayu_metal_turbo=1 metal_spec_halve=1 vayu_metal_fg_prio=1`)** — restores `< 3 ms` `backboardd` launch & actual Lock Screen rendering.
2. **Fix P0-2 (Zero-PAC Rebuild Sweep)** — compile ALL `arm64e` userland binaries with `-fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics` (`pac_ret=0, pac_call=0`), including fixing `build_f46_03_i27_biod.sh`.
3. **Fix P0-4 (`MiRemote.app`)** — zero-PAC rebuild + root `vayu_lsreg` registration after `installd`/`lsd` boot.
4. **Integrate `F46-01` (RUCA `qr.nspk.ru`), `F46-02` (`net_test`/`ctshimd`/`apphangd` + `kern.vayu_wifi_sta`), `F46-03` (Touch ID `'P'`-group + `vayu_biod`)**.
5. **Fix P0-3 (`xpcproxy` storm + 9 absent `launchd_merge.f44` labels)** and **P1-6 (duplicate `say()` logging)**.
6. **Fix P0-5 (`vayu-ipa-qmi` firmware/SMP2P), P0-6 (DMS mode 5 -> ONLINE), P0-7 (`vayu-jack` J9 SIDO switch), P0-8 (Wi-Fi PMK), P0-10 (`VAYU SURFPOOL` 1/3 -> 3/3 slots)**.
7. **Fix P1-1 (`libhakios-replay.f45` + `vayu_replay_hw_prefer=1` + Venus `SESSION_OPEN EIO`)**.
8. **Next RAM-probe acceptance gates:** assert `VAYU FB120 presents > 0`, `backboardd VfxXgh < 10 ms`, `ruca_selftest 10/10 PASS`, `MiRemote installed=1`, `05ac:12a8` AFC, `venus_vt_ctl` MP4 `> 0 B`, and visually inspect screenshot before marking PASS.

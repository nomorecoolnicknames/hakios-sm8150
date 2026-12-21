# Round F44-09 Report — iOS 27 Venus VideoToolbox Userland Encoder Bridge (`libhakios_venus_vt.m`) + Final 6 `launchd` CPU-Hog Disabler (`vayu_launchd_merge.f44`)

**Role:** F44-09 Coder  
**Target:** POCO X3 Pro (`vayu`, SM8150-AC), iOS 27 (`XNU-12377`, `arm64e -fno-ptrauth-returns`, `pac_ret=0`)  
**Safety Policy:** Strictly opt-in (`vayu_venus_vt=2`, `nbdroot_launchd_merge=1`, default OFF), ZERO edits to live `macbuild`/`build` trees, ZERO Codex, ZERO DualSense, ZERO secrets, ZERO ReplayKit screencast regressions.

---

## 1. Summary of Changes

### Goal 1 — `libhakios_venus_vt.m` (`R44-02` Gaps #1 & #6, strictly opt-in `vayu_venus_vt=2`)

| Gap | Root Cause (`R44-02`) | F44-09 Clean Fix |
|---|---|---|
| **Gap #1** (`libhakios_venus_vt.m:515-560`) | `venus_hevc_encoder_create_instance()` opened & immediately destroyed a dummy `1920x1080` handle and fell straight back to `VCPHEVC`; `venus_h264_encoder_create_instance()` always returned `kVTCouldNotFindVideoEncoderErr`. | Implemented a full `VTVideoEncoder` / `CMBaseObject` derived-object wrapper (`CMDerivedObjectCreate`, `CMBaseObjectGetDerivedStorage`, `VTVideoEncoderGetClassID` resolved dynamically via `dlsym`, matching `camera_device.c`), strictly gated behind boot-arg `vayu_venus_vt=2` (or `VAYU_VENUS_VT_MODE=2`). Calls `/dev/vayu-venus` via exact `vayu_venus_ioctl.h` ABI v1 ioctls (`VAYU_VENUS_IOC_GET_CAPS`, `VAYU_VENUS_IOC_SESSION_OPEN` / `_OPEN`, `VAYU_VENUS_IOC_PROCESS_FRAME` / `_ENCODE`, `VAYU_VENUS_IOC_FLUSH`, `VAYU_VENUS_IOC_SESSION_CLOSE` / `_CLOSE`). Safely falls back to SW `VCPHEVC` (HEVC) / built-in `H264SW` (H.264) when `vayu_venus_vt < 2`, when `/dev/vayu-venus` returns `ENODEV`/`EIO`/`ETIMEDOUT` (sticky latch) or `EBUSY` (per-session fallback), or if any CoreMedia symbol is absent — **ZERO regressions to ReplayKit screencast**. |
| **Gap #6** (`libhakios_venus_vt.m:480-496`) | `hakios_venus_vt_encode_pixelbuffer()` omitted `kCMSampleAttachmentKey_NotSync`, breaking QuickTime / Photos / `AVAssetWriter` seeking & scrubbing on MP4/HLS muxes. | Extended `venus_hw_update_format_desc()` to report actual Annex-B IDR/IRAP NAL presence (`ps.has_idr`: H.264 NAL type `5` / HEVC IRAP types `19/20/21`), fed into `vayu_venus_vt_classify_sync()`. On non-IDR frames, attaches `kCMSampleAttachmentKey_NotSync = kCFBooleanTrue` via `CMSampleBufferGetSampleAttachmentsArray(*out_sbuf, true)`. On IDR keyframes, omits/removes `kCMSampleAttachmentKey_NotSync` and sets `kCMSampleAttachmentKey_DependsOnOthers = kCFBooleanFalse`. Bitstream ground truth overrides firmware flag mismatches. |
| **`macbuild` `arm64e` Build** | Needed reproducible `arm64e -fno-ptrauth-returns` build script with automated `pac_ret=0` verification. | Added [build_f44_09_i27.sh](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/build_f44_09_i27.sh) building both `libhakios-venus-vt.f44.dylib` and standalone `vayu_launchd_merge.f44` with `-arch arm64e -fno-ptrauth-returns -Wall -Wextra -Werror`, ad-hoc `codesign`, and `otool -tV` zero-PAC-return enforcement (`pacibsp|paciasp|pacib|pacia|retab|retaa == 0`). Also verified `iPhoneOS27.2.sdk` symbol availability (using `CFSTR("UsingHardwareAcceleratedVideoEncoder")` to avoid `-Wunguarded-availability-new` at `-miphoneos-version-min=16.5`). |

### Goal 2 — iOS 27 `launchd` PID 1 CPU `< 25%` (`vayu_launchd_merge.f44`)

Expanded `VLM_DISABLE_RULES` from `35` (`f43-04`) to **`41`** (`f44-09`) by adding the final 6 non-essential iOS 27 background CPU hogs spotted live in `i27-f43` `ps aux`:

| # | LaunchDaemon Label | `comm` | Role & Safety Audit |
|---|---|---|---|
| 36 | `com.apple.fitcored` | `fitcored` | Fitness+ / workout telemetry. Not in `VLM_UNDISABLE_LABELS`; not needed by UI/Wi-Fi/BT/AirDrop/Camera/Cellular/AppStore/ReplayKit. |
| 37 | `com.apple.audioaccessoryd` | `audioaccessoryd` | AirPods/Beats companion accessory manager. Core audio uses `mediaserverd`/`audiomxd`/`coreaudiod`; core BT uses `bluetoothd`. |
| 38 | `com.apple.homed` | `homed` | HomeKit smart-home daemon. Non-essential background looper. |
| 39 | `com.apple.biomed` | `biomed` | Apple Biome ML event stream (sibling of `biomeagent`). Distinct from Touch ID `biometrickitd` & `vayu_biod` (both verified strictly protected in `test_f44_09.c`). |
| 40 | `com.apple.cloudd` | `cloudd` | CloudKit background sync daemon. Distinct from App Store `appstored`/`itunesstored`/`amsaccountsd`/`akd`/`fairplayd.H2`/`sapd`/`mobileactivationd`. |
| 41 | `com.apple.modelmanagerd` | `modelmanagerd` | Apple Intelligence on-device foundation-model manager (sibling of `intelligenceplatformd` & `aned`). |

All 41 rules set `Disabled=true`, `ThrottleInterval=300`, strip all 5 activation/respawn triggers (`KeepAlive`, `MachServices`, `RunAtLoad`, `LaunchEvents`, `EnableTransactions`), sync both `disabled.plist` and `disabled.501.plist` (plus any `disabled.<uid>.plist`), force all `VLM_UNDISABLE_COUNT = 7u` essential labels (`bluetoothd`, `replayd`, `sharingd`, `rapportd`, `mDNSResponder.reloaded`, `bootpd`, `MobileInternetSharing`) to `<false/>`, and emit one clean boot summary line:
`vayu_launchd_merge.f44: disabled=X/41 absent=Z undisabled=7`.

---

## 2. Deliverables (`/home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/`)

| File | Purpose |
|---|---|
| [vayu_venus_vt_f44_logic.h](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/vayu_venus_vt_f44_logic.h) | Pure C11/C++17 shared logic: `vayu_venus_vt=2` boot-arg parser, HW-vs-SW fallback policy (`ENODEV`/`EIO`/`ETIMEDOUT`/`EBUSY`), Gap #6 `kCMSampleAttachmentKey_NotSync` classifier, overflow-safe `CMTime` -> `pts_us`, GOP scheduler, and mockable `/dev/vayu-venus` `VTVideoEncoder` session state machine. |
| [apply_f44_09_i27_vt_and_calm.py](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/apply_f44_09_i27_vt_and_calm.py) | Brace-checked, 2-pass idempotent patcher for `libhakios_venus_vt.m` (supports both `f40` and `f41` copies) and optional `vayu_i27_perf_sleep_logic.h` preboot table sync (`35 -> 41`). |
| [vayu_launchd_merge_rules.f44.h](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/vayu_launchd_merge_rules.f44.h) | Pure C11 declarative rules (`VLM_DISABLE_RULE_COUNT = 41u`, `VLM_UNDISABLE_COUNT = 7u`, protected daemon guards, `vlm_validate_rules()`). |
| [vayu_launchd_merge_rules.f44.c](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/vayu_launchd_merge_rules.f44.c) | Arm64e `-fno-ptrauth-returns` CoreFoundation pre-PID-1 merger (`vayu_launchd_merge.f44`) with compile-time PAC-return guard and atomic writes. |
| [build_f44_09_i27.sh](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/build_f44_09_i27.sh) | `macbuild` build script for `libhakios-venus-vt.f44.dylib` + standalone `vayu_launchd_merge.f44` (`arm64e -fno-ptrauth-returns`) with `otool -tV` `pac_ret=0` verification. |
| [test_f44_09.c](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/test_f44_09.c) | C11 ASan + UBSan host test suite covering Gaps #1 & #6, mock `/dev/vayu-venus` lifecycle/fault fallback, Annex-B -> AVCC/HVCC + `NotSync`, and live `vayu_launchd_merge.f44` plist merge + 2-pass idempotency. |
| [REPORT.md](file:///home/vlad/brawl2/f44-work/f44_09_i27_vt_and_calm/REPORT.md) | This report. |

---

## 3. Verification Results

1. **Host C11 ASan + UBSan Suite** (`python-zig cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -I . -I ../../f40-work/n03_venus_hw_vt test_f44_09.c ../../f40-work/n03_venus_hw_vt/venus_vt_conv.c -o test_f44_09 && ./test_f44_09`):
   - **`[F44-09 TEST] 1623 PASS, 0 FAIL`** (zero warnings, zero ASan/UBSan leaks or errors).
   - Verified boot summary line: `vayu_launchd_merge.f44: disabled=40/41 absent=1 undisabled=7`.
2. **Host C++17 Header Compile Check** (`python-zig c++ -std=c++17 -O2 -Wall -Wextra -Werror`): **`PASS`**.
3. **Patcher Self-Test & Syntax Checks** (`bash -n build_f44_09_i27.sh`, `py_compile`, `apply_f44_09_i27_vt_and_calm.py --self-test`):
   - **`27 checks PASS`**, 2-pass idempotent on both `f40` and `f41` `libhakios_venus_vt.m` copies and `vayu_i27_perf_sleep_logic.h`, brace balance `delta == 0` on all C/H/M files.
4. **Live `macbuild` Read-Only Anchor Verification** (copied `~/hakios-build/f41-work/n03_venus_hw_vt/libhakios_venus_vt.m` and `~/hakios-build/vayu-shared/bsd/sys/vayu_i27_perf_sleep_logic.h` into local `/tmp`, zero `macbuild` mutations):
   - `--check`: `PATCHED` (both files)
   - Pass 1: `PATCHED` (both files)
   - Pass 2: `ALREADY_APPLIED` (both files, byte-for-byte idempotent)
5. **`iPhoneOS27.2.sdk` Header Availability Check (read-only on `macbuild`):**
   - Verified `kCMSampleAttachmentKey_NotSync`, `kCMSampleAttachmentKey_DependsOnOthers`, `kVTEncodeFrameOptionKey_ForceKeyFrame`, `kVTCompressionPropertyKey_{AverageBitRate,ExpectedFrameRate,MaxKeyFrameInterval,RealTime}`, `kVTPropertyNotSupportedErr`, and `UsingHardwareAcceleratedVideoEncoder` compatibility at `-miphoneos-version-min=16.5`.

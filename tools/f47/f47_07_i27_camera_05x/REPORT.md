# F47-07 Report: iOS 27 `Camera.app` `[0.5x | 1x]` DualWide Zoom Pill Port (`arm64e pac_ret=0 pac_call=0`) + Daily `vayu_cam27` Readiness

**Target:** POCO X3 Pro (`vayu`, SM8150) — Rear Wide `1x` (Sony IMX582, hw sensor `1`, role `0`), Rear UltraWide `0.5x` (OmniVision OV8856, hw sensor `3`, role `1`), Front Selfie (Samsung S5K3T2, hw sensor `2`, role `2`).  
**OS:** HakiOS iOS 27 (`24A446`, `iPhone12,1` / `N104` baseline, XNU 12377).  
**Status:** Forensic iOS 27 `24A446` `dyld_shared_cache_arm64e` ObjC + ARM64e disassembly audit complete; dedicated `libvayu-cam05x-i27.f47.dylib` + 2-pass idempotent `vayu_preboot` `kern.exec_inject` wiring built & verified on `macbuild` (`Xcode iPhoneOS27.2.sdk`, `arm64e`, `pac_ret=0`, `pac_call=0`, `codesign` `flags=0x2` / SHA-256 / 16K pages); host GCC + Clang freestanding + ASan/UBSan + VEIM co-inclusion tests (`374/374` checks) all PASS.

---

## 1. Forensic iOS 27 (`24A446`) vs iOS 16.5 (`20F66`) Selector Audit

Inspected directly from `build:/mnt/ios27/24A446/cache-stock/dyld_shared_cache_arm64e` (`CameraUI.framework`, `AVFCapture.framework`, `CMCapture.framework`) via `ipsw dyld macho --objc`, `--symbols`, and `ipsw dyld disass`:

| Class / Framework | iOS 16.5 (`20F66`, F46-09) | iOS 27 (`24A446`, F47-07) | Verdict |
|---|---|---|---|
| `CAMZoomControlUtilities` | `+shouldApplyContinuousZoomForMode:device:videoConfiguration:videoStabilizationStrength:zoomFactors:displayZoomFactors:` (6 args) | `+shouldApplyContinuousZoomForMode:device:videoConfiguration:videoStabilizationStrength:frontRearSimultaneousVideoEnabled:zoomFactors:displayZoomFactors:` (**7 args**) | **CHANGED** (added `BOOL frontRearSimultaneousVideoEnabled`) |
| `CAMZoomPoint` | `+zoomPointsWithFactors:displayZoomFactors:` (2 args) | `+zoomPointsWithFactors:displayZoomFactors:customLensGroup:` (**3 args**, pass `nil`; 2-arg removed!) + `+zoomPointWithFactor:displayed:` | **CHANGED** |
| `CAMZoomControl` (continuous) | `-configureForContinuousZoomWithZoomFactor:zoomPoints:animated:` (3 args, `BOOL`) | `-configureForContinuousZoomWithZoomFactor:zoomPoints:createButtonForMaxZoomFactor:compactPlatterLayout:animated:` (**5 args**, `BOOL`; 3-arg removed!) | **CHANGED** (must force `createButtonForMaxZoomFactor=NO`) |
| `CAMZoomControl` (internal) | `-_configureForControlMode:zoomFactor:zoomPoints:zoomFactors:displayZoomFactors:zoomButtonContentType:compactPlatterLayout:animated:` (8 args) | `-_configureForControlMode:zoomFactor:zoomPoints:zoomFactors:displayZoomFactors:createButtonForMaxZoomFactor:zoomButtonContentType:compactPlatterLayout:animated:` (**9 args**) | **CHANGED** (added `BOOL createButtonForMaxZoomFactor` at arg 6) |
| `CAMZoomControl` (toggle/dual) | `-configureForToggleOnlyWithZoomFactor:displayZoomFactor:`, `-configureForDualDeviceWithZoomFactor:...` | **MATCHES** + new `-configureForSingleCameraToggleOnlyWithZoomFactor:minimumZoomFactor:displayMinimumZoomFactor:maximumZoomFactor:displayMaximumZoomFactor:` | **MATCH + NEW** |
| `CAMCaptureCapabilities` (default zoom) | `-defaultZoomFactorForGraphConfiguration:captureOrientation:overrodeWithForcedZoomValue:` (3 args), `-_defaultZoomFactorForMode:...` (7 args) | `-defaultZoomFactorForGraphConfiguration:captureOrientation:customLens:outputToExternalStorage:overrodeWithForcedZoomValue:` (**5 args**), `-defaultZoomFactorForMode:device:videoConfiguration:captureOrientation:videoStabilizationStrength:videoEncodingBehavior:customLens:outputToExternalStorage:isTrueVideo:frontRearSimultaneousVideoEnabled:prefersHDR10BitVideo:smartFramingFieldOfView:overrodeWithForcedZoomValue:` (**13 args**, public), `-defaultZoomFactorForMode:device:videoConfiguration:captureOrientation:` (4 args) | **CHANGED** |
| `CAMCaptureCapabilities` (video cfg / platter / zoom limits) | `+capabilities`, `-initWithHostProcess:`, `-isCameraSupportedForDevice:`, `-isZoomAllowedForMode:...` (3/4-arg), `-maximumZoomFactorForMode:...` (3/4/5-arg), `-isSupportedVideoConfiguration:forMode:device:` | **ALL MATCH** + iOS 27 adds `-isSupportedVideoConfiguration:forMode:device:trueVideoEnabled:frontRearSimultaneousVideoEnabled:`, `-isZoomPlatterSupportedForMode:devicePosition:videoConfiguration:`, `-superWideDisplayZoomFactor`, `-wideDisplayZoomFactor`, `-wideDualCameraSwitchOverZoomFactorForDevicePosition:` | **MATCH + NEW** |
| `CAMViewfinderViewController` | `-zoomControl:didChangeSelectedButtonIndex:displayZoomFactor:`, `-zoomControl:didChangeZoomFactor:interactionType:` | **BOTH MATCH** | **MATCH** |
| `AVCaptureDeviceDiscoverySession` & `AVCaptureFigVideoDevice` | `-devices`, `+allVideoDevices`, `-displayVideoZoomFactorMultiplier`, `-virtualDeviceSwitchOverVideoZoomFactors`, `-dualCameraSwitchOverVideoZoomFactor`, `-setVideoZoomFactor:` | **ALL MATCH** | **MATCH** |
| `AVGestalt` (`AVFCapture`) | C symbols `AVGestaltGetBoolAnswer`, `AVGestaltGetFloatAnswer` + `AVGQ*` globals | **ALL MATCH** (`_AVGQDeviceHasAggregateCamera`, `_AVGQDeviceSupportsWideBravoCamera`, `_AVGQRearFacingCameraSuperWideCameraCapability`, `_AVGQRearFacingTelephotoCameraCapability`, `_AVGQSuperWideCameraToWideCameraRelativeZoomFactor`, `_AVGQAggregateDevicePhotoZoomFactor`, `_AVGQAggregateDeviceVideoZoomFactor`) | **MATCH** |
| `CMCapture` (`cameracaptured`) | `FigCaptureSourceBackings` `-sourceInfoDictionaries` | **RENAMED -> `FigCaptureSourceBackingsProvider`** (`-initWithSourceInfoDictionaries:commonSettings:`, `-sourceBackings` -> `FigCaptureSourceBacking` / `FigCaptureSourceExtendedAttributes`) | **CHANGED** |

### Exact iOS 27 `24A446` `CAMZoomControl` Platter Invariant (Disassembly Proof)
- **`-[CAMZoomControl configureForContinuousZoomWithZoomFactor:zoomPoints:createButtonForMaxZoomFactor:compactPlatterLayout:animated:]`** (`0x1befad924`):
  ```asm
  0x1befad9c0: cmp   x0, #0x2               ; [CAMZoomPoint significantIndexesInZoomPoints:].count > 2?
  0x1befad9c4: csinc w8, w23, wzr, ls       ; w8 = (sigCount > 2) ? 1 : createButtonForMaxZoomFactor
  0x1befad9c8: cmp   w8, #0
  0x1befad9cc: mov   w8, #0x2               ; controlMode = 2 (SingleCamera -> platter HIDDEN)
  0x1befad9d0: csel  x2, xzr, x8, ne        ; controlMode = (w8 != 0) ? 0 (Continuous) : 2
  ```
- **`-[CAMZoomControl _isButtonPlatterSupportedForConfiguration]`** (`0x1befb1d98`): rejects `controlMode > 1` (`cmp x0, #0x1; b.hi NO`) and requires `_buttonPlatter != nil`.
- **`-[CAMZoomControl _numberOfZoomPlatterButtonsForZoomFactorCount:]`** (`0x1befb1e2c`): in `controlMode == 0`, computes `count - (createButtonForMaxZoomFactor ? 0 : 1)` (`eor w8, w0, #0x1; sub x0, x19, x8`).
- **Conclusion:** iOS 27 requires **3 zoom points** (`{1.0, 2.0, 10.0}` / `{0.5, 1.0, 5.0}` Photo; `{1.0, 2.0, 6.0}` / `{0.5, 1.0, 3.0}` Video) **AND `createButtonForMaxZoomFactor = NO`** to select `controlMode = 0` and render exactly `3 - 1 = 2` platter pills **`[0.5 | 1x]`** (never 3 pills `[0.5 | 1x | 5x]`), launching on logical `2.0` (`1x` Wide IMX582).

---

## 2. Seatbelt `EPERM` Safety & Opt-In Architecture

- Strictly opt-in behind **`vayu_cam27_05x=1`** (default `0`, kill-switch `vayu_cam27_05x=0`).
- **Why stock `N104` `AVCaptureSession.plist` cannot be used as the Seatbelt fallback:** iOS 27 `24A446` (`iPhone12,1` / `N104`) already contains `"built-in_video:6"` and `"Back Dual Wide Camera"` in its stock Apple plist — checking that would falsely enable hooks when `vayu_cam27_05x=0`.
- **Clean opt-in-safe fallback:** Root `vayu-preboot` (`Action CAM05X`) checks `vayu_cam27_05x=1` in `kern.bootargs`:
  - When **`1`**: atomically stages `/System/Library/PrivateFrameworks/CMCapture.framework/VayuCam27DualWide.plist` (RAM-COW, mode `0644`, universally readable inside Seatbelt-sandboxed `Camera.app`) and `/private/var/tmp/com.hakios.cam27_05x.plist` containing `<key>VayuCam27DualWideEnabled</key><true/>`, and merges `/private/bootstrap/lib/libvayu-cam05x-i27.dylib Camera cameracaptured` into `kern.exec_inject` via `veim_merge_cam05x_only()`.
  - When **`0`** (default): unlinks any stale marker plists and leaves `kern.exec_inject` 100% untouched.

---

## 3. Daily `vayu_cam27` Readiness, Idle Memory (`0 KB`) & Cmdline Cost (for `F47-09`)

### Idle RAM & Thermal Audit (`vayu-shared/bsd/dev/vayu_camera.c`)
- Inspected live `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_camera.c` (`L7279-7353`, `L7689-7768`, `L7936-7946`) and `vayu_cam27_f43_logic.h`:
  - `vayu_cam27_f39=1` enables `g_cam27_lazy_ring = 1`, `g_uw_fix = 1`, `g_cam_idle_ms = 3000`, `g_cam27_csiphy_diag = 1`.
  - In `cam_step6()` (`L7759-7760`), `cam_fake_ring_defer()` leaves `g_cam27_ring_sm.state = VAYU_CAM_RING_UNALLOCATED` (**`0 KB` resident at idle**; allocates ring only on first `open("/dev/hakios-camera")` via `cam_fake_ring_ensure_open()`).
  - Camera clocks (`gcc camera_ahb`, `camera_xo`), CSIPHY, SMMU tables, and sensor regulators remain **OFF** until first camera open -> **zero idle RAM and zero thermal regression**.

### Exact `vayu_cam27` Cmdline Token Cost (`i27-f46-daily-probe.img` vs `F47-09` Budget)
Inspected live `build:/mnt/rb3/hakios-spill/f46-probe/i27-f46-daily-probe.img` (`payload_len = 3614 B`, `185 words`, `live_len_worst = 3950 B`, `margin_to_4095_worst = 145 B`):
- `i27-f46-daily-probe.img` **already carries** all 8 base `vayu_cam27` tokens (`vayu_cam27=1 vayu_camera=6 vayu_camera_xnu_tlmm=1 vayu_cam_pins=1 vayu_cam_uw=1 vayu_cam_uw_pin=1 vayu_cam27_smmu_free=1 vayu_cam27_f39=1` = `138 B` with spaces) plus torch (`vayu_torch27=3 vayu_torch_fix=1` = `32 B`).

| Token / Change | Exact Bytes (with 1 leading space) | Notes for `F47-09` Budget |
|---|---:|---|
| `vayu_cam27_05x=1` | **`+17 B`** (`16` chars + `1` space) | Sole new opt-in token needed for F47-07! |
| `sweetinject=` entry for `libvayu-cam05x-i27.dylib` | **`0 B`** | Merged dynamically at boot by `vayu-preboot` Action CAM05X into `kern.exec_inject`! |
| Redundant `vayu_camera=6` removal (optional diet) | **`-14 B`** | `vayu_camera.c:7890-7893` auto-defaults `g_level = 6` when `vayu_cam27=1 vayu_camera_xnu_tlmm=1`! |
| **Net delta over `i27-f46-daily-probe.img`** | **`+17 B`** (or **`+3 B`** if dropping `vayu_camera=6`) | Keeps `live_len_worst` at `3967 B` (or `3953 B`), well inside `4095 B`! |
| Full 9-token `vayu_cam27` set (if adding from a camera-less image) | **`155 B`** (`141 B` without `vayu_camera=6`) | `vayu_cam27=1` (13) + `vayu_camera=6` (14) + `vayu_camera_xnu_tlmm=1` (23) + `vayu_cam_pins=1` (16) + `vayu_cam_uw=1` (14) + `vayu_cam_uw_pin=1` (18) + `vayu_cam27_smmu_free=1` (23) + `vayu_cam27_f39=1` (17) + `vayu_cam27_05x=1` (17) |

---

## 4. Deliverables & Verification Evidence

All deliverables live in `/home/vlad/brawl2/f47-work/f47_07_i27_camera_05x/`:

1. [vayu_cam27_05x_f47_logic.h](file:///home/vlad/brawl2/f47-work/f47_07_i27_camera_05x/vayu_cam27_05x_f47_logic.h) — Pure freestanding C11 logic header (boot-arg + Seatbelt opt-in plist resolver, iOS 27 `24A446` capability & 3-point platter math, OV8856 `< 1.95` / IMX582 `>= 1.95` mapping, `cameracaptured` FigCaptureSource classifiers, lens IPC codec, cmdline cost struct).
2. [vayu_libcam05x_i27_f47.m](file:///home/vlad/brawl2/f47-work/f47_07_i27_camera_05x/vayu_libcam05x_i27_f47.m) — Dedicated `arm64e pac_ret=0 pac_call=0` ObjC dylib (`libvayu-cam05x-i27.f47.dylib`, install name `/private/bootstrap/lib/libvayu-cam05x-i27.dylib`) handling both `Camera` (`CameraUI` + `AVFCapture`) and `cameracaptured` (`FigCaptureSourceBackingsProvider` + `BWFigCaptureStream`).
3. [apply_f47_07_i27_cam05x.py](file:///home/vlad/brawl2/f47-work/f47_07_i27_camera_05x/apply_f47_07_i27_cam05x.py) — 2-pass idempotent, C-brace-checked patcher wiring `VEIM_LIB_CAM05X` / `veim_merge_cam05x_only()` and `vayu_preboot` Action CAM05X (`Camera` + `cameracaptured` `kern.exec_inject` + Seatbelt marker plist).
4. [build_f47_07_i27_cam05x.sh](file:///home/vlad/brawl2/f47-work/f47_07_i27_camera_05x/build_f47_07_i27_cam05x.sh) — Ephemeral `/tmp` `macbuild` Xcode 27.2 `arm64e` (`pac_ret=0`, `pac_call=0`, `codesign -f -s -`) build & verification script (auto-cleans `/tmp` on exit).
5. [test_f47_07.c](file:///home/vlad/brawl2/f47-work/f47_07_i27_camera_05x/test_f47_07.c) — Host GCC + Clang ASan+UBSan test suite (standalone + `-DVAYU_TEST_VEIM` co-included with patched `vayu_exec_inject_merge.f43.h`).

### Verification Results (All Ephemeral `/tmp`, Live Trees Untouched)
- **`macbuild` Xcode `iPhoneOS27.2.sdk` `arm64e` build (`build_f47_07_i27_cam05x.sh`):**
  - `libvayu-cam05x-i27.f47.dylib`: **92,144 B**, `arm64e`, **`pac_ret=0`**, **`pac_call=0`**, `codesign --verify --strict` PASS (`flags=0x2(adhoc)`, `SHA-256`, `Page size=16384`), 0 warnings under `-Wall -Wextra -Werror`.
  - 2-pass patcher against ephemeral copy of live `vayu_preboot.f43.c` + `vayu_exec_inject_merge.f43.h`: Pass 1 applied `3+3` hunks + header, `--check` PASS, Pass 2 **0-byte SHA-256 diff**.
  - Patched `libvayu-preboot.f47.dylib`: **121,408 B**, `arm64e`, **`pac_ret=0`**, **`pac_call=0`**, `codesign --verify --strict` PASS (`flags=0x2(adhoc)`, `SHA-256`, `Page size=16384`).
- **Host C11 freestanding + GCC/Clang ASan+UBSan (`build:/tmp`):**
  - Freestanding C11 (`-std=c11 -ffreestanding -Wall -Wextra -Werror -Wshadow -Wconversion`): **GCC PASS**, **Linux Clang PASS**, **Xcode arm64e Clang PASS**.
  - Standalone `test_f47_07.c` (`-fsanitize=address,undefined`): **GCC `90/90`**, **Clang `90/90`**.
  - Co-included `-DVAYU_TEST_VEIM`: **GCC `97/97`**, **Clang `97/97`**. Total: **374/374 PASS, 0 failures**.

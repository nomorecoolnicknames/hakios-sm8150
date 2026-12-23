# F46-09 Report: iOS 16.5 `Camera.app` `[0.5x | 1x]` DualWide Zoom Pill & Physical Sensor-Switching Fix

**Target:** POCO X3 Pro (`vayu`, SM8150) — Rear Wide `1x` (Sony IMX582, hw sensor `1`, logical role `0`), Rear UltraWide `0.5x` (OmniVision OV8856, hw sensor `3`, logical role `1`), Front Selfie (Samsung S5K3T2, hw sensor `2`, logical role `2`).  
**OS:** HakiOS iOS 16.5 (`20F66`, `iPhone10,3` / D22 baseline).  
**Status:** Forensic root cause 100% confirmed by ARM64 disassembly of 20F66 `CameraUI.framework`, fix implemented, 2-pass idempotent patcher verified against live `i16-f12/ul/userland/src` copy, `arm64` dylibs compiled & `CS_ADHOC`-verified, host GCC + Clang freestanding + ASan/UBSan tests (`144/144` checks × 4 configurations = 576/576) all PASS.

---

## 1. Forensic Root Cause: Why `Camera.app` Rendered `2×` Instead of `[0.5x | 1x]`

Visual evidence from `i16-f42` / `i16-f43` (`i16b_camera_app.jpg`, `i16_f42_cam_real_1x.jpg`) confirmed `Camera.app` displayed a **single `2×` zoom button** (no button platter) even when booted with `vayu_cam_05x=1 vayu_cam_05x_f41=1 vayu_cam_05x_f42=1 vayu_cam_flash=1`. Direct ARM64 disassembly of 20F66 `CameraUI.framework` (`0x1cdc3d000`) and inspection of `i16-f12/ul/userland/src/{inject_app.c,camera_device.c,inject_media.c,init.c}` exposed **five compounding root causes**:

### Root Cause 1 (Primary): Seatbelt `EPERM` on `sysctlbyname("kern.bootargs")` in `Camera.app`
- In [inject_app.c](file:///mnt/rb3/hakios-spill/i16-f12/ul/userland/src/inject_app.c) line 2855 (`hakios_app_init`), `libhakios.app.dylib` gated **all** F41/F42/F43 hooks on `sysctlbyname("kern.bootargs", ba, &bsz, NULL, 0) == 0`.
- Inside Seatbelt-sandboxed iOS 16.5 apps (`Camera.app`), `sysctlbyname("kern.bootargs")` returns `-1` (`EPERM`, same sandbox restriction documented by F42-09 in `inject_ruca.c`). `ba` remained zeroed, so `f41c`, `f42c`, and `f43c` all evaluated `false` and **zero** `AVGestalt` / `CAMCaptureCapabilities` / `AVCaptureFigVideoDevice` / `CAMZoomControl` hooks installed in `Camera.app`.
- Meanwhile, unsandboxed `mediaserverd` read `vayu_cam_05x=1`, served `built-in_video:6` (`Back Dual Wide Camera`, `BaseZoomFactors = {Wide: 2.0, SuperWide: 1.0}`), and reported `videoZoomFactor = 2.0` via KVO. Unhooked `Camera.app` (stock `iPhone10,3` D22 Wide+Tele, `displayZoomFactors = [1.0, 2.0, 10.0]`, `_buttonPlatter = nil`) rendered logical `2.0` directly as **`2×`**.
- **Opt-in-safe fix:** Increase `ba` buffer to `8192` bytes; on `sysctlbyname` failure (`EPERM`/`EACCES`), inspect `/System/Library/PrivateFrameworks/CMCapture.framework/D22/AVCaptureSession.plist`, which `init.c:321-325` bind-mounts over stock D22 **strictly and exclusively when `boot_number("vayu_cam_05x", 0) != 0`**. F46 activates only if the plist contains both `"built-in_video:6"` and `"Back Dual Wide Camera"` (never present in stock Apple D22).

### Root Cause 2 (Fatal Platter Bug): Non-Existent `CAMZoomControl` Selectors & 2-Point SingleCamera Trap
Disassembly of 20F66 `CameraUI.framework` proved F42/F43 hooked selectors that either do not exist or are never called on iOS 16.5:
- `-_setZoomFactors:displayZoomFactors:zoomFactor:animated:` — **DOES NOT EXIST** in 20F66 `CAMZoomControl`.
- `-configureForToggleOnlyWithZoomFactor:displayZoomFactor:minimumZoomFactor:...` — **DOES NOT EXIST** (real 20F66 selector is 2-arg `-configureForToggleOnlyWithZoomFactor:displayZoomFactor:` @ `0x1cdcc67e0`).
- `-configureForDualDeviceWithZoomFactor:...` (`0x1cdcc64f0`) — **never called** by 20F66 `CAMViewfinderViewController`.

Actual 20F66 `CAMViewfinderViewController` call chain (`0x1cdcf26d8..0x1cdcf28c0`):
1. `+[CAMZoomControlUtilities shouldApplyContinuousZoomForMode:device:videoConfiguration:videoStabilizationStrength:zoomFactors:displayZoomFactors:]` (`0x1cdca972c`)
2. `+[CAMZoomPoint zoomPointsWithFactors:displayZoomFactors:]` (`0x1cdcc5334`)
3. `-[CAMZoomControl configureForContinuousZoomWithZoomFactor:zoomPoints:animated:]` (`0x1cdcc623c`, returns **`BOOL`**!)
4. `-[CAMZoomControl _configureForControlMode:zoomFactor:zoomPoints:zoomFactors:displayZoomFactors:zoomButtonContentType:compactPlatterLayout:animated:]` (`0x1cdcc5f08`, returns `void`)

**Critical 3-point invariant (verified at `0x1cdcc6268`, `0x1cdcc9fd8`, `0x1cdcca068`):**
```asm
; -[CAMZoomControl configureForContinuousZoomWithZoomFactor:zoomPoints:animated:]
1cdcc6268: cmp x0, #0x3        ; zoomPoints.count >= 3 ?
1cdcc626c: b.cc 0x1cdcc627c
1cdcc6274: mov x2, #0x0        ; controlMode = 0 (Continuous -> platter ON!)
...
1cdcc6284: cmp x0, #0x2        ; zoomPoints.count == 2 ?
1cdcc6290: mov w2, #0x2        ; controlMode = 2 (SingleCamera -> platter HIDDEN!)
```
- `-[CAMZoomControl _isButtonPlatterSupportedForConfiguration]` (`0x1cdcc9fd8`) rejects `controlMode > 1`, so any **2-element** array (such as F43's `{1.0, 2.0}/{0.5, 1.0}`) forces `controlMode = 2` and **hides the platter**.
- `-[CAMZoomControl _numberOfZoomPlatterButtonsForZoomFactorCount:]` (`0x1cdcca068`) returns `count - 1` in `controlMode == 0`.
- Therefore, iOS 16.5 DualWide **must** provide **3 zoom points**:
  - Photo / Square: `zoomFactors = @[1.0, 2.0, 10.0]`, `displayZoomFactors = @[0.5, 1.0, 5.0]` -> `3 - 1 = 2` platter pills **`[0.5 | 1x]`**, launch logical `2.0` -> `piecewiseLinearMappingForX(2.0) = 1.0` (**`1×`**).
  - Video / Timelapse: `zoomFactors = @[1.0, 2.0, 6.0]`, `displayZoomFactors = @[0.5, 1.0, 3.0]` -> `3 - 1 = 2` platter pills **`[0.5 | 1x]`**, launch logical `2.0` -> **`1×`**.

### Root Cause 3: Missing Real 20F66 `CAMCaptureCapabilities` Selectors & Singleton Prewarming
- F42 hooked non-existent `-maximumZoomFactorForMode:device:videoConfiguration:shouldDisableZoom:` and missed the real 20F66 selectors:
  - `+[CAMCaptureCapabilities capabilities]` (`0x1cdc4045c`) — singleton may be constructed before `hakios_app_init`, bypassing `-initWithHostProcess:`; hooking `+capabilities` idempotently patches all ivars even if prewarmed.
  - `-isCameraSupportedForDevice:` (`0x1cdc41a14`) — must return `YES` for `BackAuto(0)`, `BackWide(2)`, `BackSuperWide(5)`, `BackWideDual(6)`, `FrontAuto(1)`, `FrontWide(8)` and **`NO`** for `BackTelephoto(3)`, `BackDual(4)`, `BackTriple(7)`.
  - `-isZoomAllowedForMode:device:videoConfiguration:videoStabilizationStrength:` (`0x1cdd55138`).
  - `-maximumZoomFactorForMode:device:videoConfiguration:` (`0x1cdc53d24`), `...videoStabilizationStrength:` (`0x1cdd55204`), `...shouldResolveDevice:` (`0x1cdd5520c`).
  - `-defaultZoomFactorForGraphConfiguration:captureOrientation:overrodeWithForcedZoomValue:` (`0x1cdd553ec`) and `-_defaultZoomFactorForMode:device:videoConfiguration:captureOrientation:videoStabilizationStrength:videoEncodingBehavior:overrodeWithForcedZoomValue:` (`0x1cdd554c8`) — return `2.0` (`1×` Wide) on Back DualWide.
  - `-isSupportedVideoConfiguration:forMode:device:` (`0x1cdc41ee8`) — queried by `isWideDualSupportedForMode:` (`0x1cdd54830`) for Video mode; remapping `BackWideDual(6)`/`BackSuperWide(5)` -> `BackWide(2)` prevents Video mode from falling back to single-camera.

### Root Cause 4: Missing `AVGestalt` Aggregate Zoom Float Keys & `FigCaptureSource` Multiplier
- `AVGQAggregateDevicePhotoZoomFactor` (`10.0`) and `AVGQAggregateDeviceVideoZoomFactor` (`6.0`) (exported in 20F66 `AVFCapture.framework` at `0x1d76c0360`/`0x1d76c0368`) were not intercepted in `inject_app.c`.
- `inject_media.c:vayu_f42_patch_fcs_attrs()` patched `DeviceType = 8`, `BravoSwitchOverVideoZoomFactors = @[2]`, and `ConstituentDeviceTypes = @[7, 2]` on `built-in_video:6`, but omitted `DisplayVideoZoomFactorMultiplier = @(0.5)`.

### Root Cause 5: DualWide Launch Sensor Persistence & Threshold Mismatch in `camera_device.c`
- `camera_device.c:4120` legacy fallback used `z < 1.5f` instead of `z < 1.95`.
- `camera_device.c:4594` (`device_request_streams`) kept `vayu_desired_sensor == 3` (OV8856 `0.5x`) if a previous single-UW session left it at `3`. Resetting `vayu_desired_sensor = 1` (IMX582 `1x` Wide) on fresh DualWide entry (`!was_dw`) guarantees `Camera.app` always launches on `1x` Wide.

---

## 2. Deliverables Created

All files live in `/home/vlad/brawl2/f46-work/f46_09_i16_camera_05x_pill/`:

1. [vayu_cam_05x_f46_logic.h](file:///home/vlad/brawl2/f46-work/f46_09_i16_camera_05x_pill/vayu_cam_05x_f46_logic.h) — Pure freestanding C11 logic header (zero libc-IO / Apple headers):
   - Boot-arg parser + opt-in-safe Seatbelt `EPERM` D22 plist DualWide marker detector (`vayu_cam_05x_f46_cfg_resolve`).
   - Capability table (`DualWide=YES`, `UltraWide=YES`, `Telephoto=NO`, `DualCamera=NO`, `TripleCamera=NO`, `ZoomPlatter=YES`, `ZoomDialStyle=1`, `displayMultiplier=0.5`, `switchOver=2.0`, `launchZoom=2.0`).
   - Exact 3-point DualWide platter planner (`vayu_f46_build_platter_plan`), promotion predicate (`vayu_f46_should_promote_zoom_points`, never touches Front), and piecewise-linear display mapper (`vayu_f46_piecewise_linear_map`).
   - Unified zoom <-> physical sensor mapper (`vayu_f46_map_logical_zoom` / `vayu_f46_map_display_zoom`: `< 1.95 -> OV8856 (role 1, hw sensor 3)`, `>= 1.95 -> IMX582 (role 0, hw sensor 1)`, Front -> `S5K3T2 (role 2, hw sensor 2)`).
2. [apply_f46_09_i16_camera_05x.py](file:///home/vlad/brawl2/f46-work/f46_09_i16_camera_05x_pill/apply_f46_09_i16_camera_05x.py) — 2-pass idempotent, lexically C-brace/paren/bracket-checked patcher (`--dry-run`, `--apply`, `--check`) targeting `inject_app.c` (9 hunks), `camera_device.c` (4 hunks), `inject_media.c` (2 hunks), and installing `vayu_cam_05x_f46_logic.h`.
3. [build_f46_09_i16_cam.sh](file:///home/vlad/brawl2/f46-work/f46_09_i16_camera_05x_pill/build_f46_09_i16_cam.sh) — Scratch verification build script (streams to `build:/tmp` scratch, zero mutations to live trees) verifying `--dry-run`, Pass 1 `--apply`, `--check`, Pass 2 0-byte idempotency, `xnu-clang` `arm64` compilation of both `libhakios.app.dylib` and `libhakios.media.dylib`, `pack_ios_userland.macho_check()` signature validation, symbol presence, and all 4 host GCC/Clang ASan+UBSan test matrices.
4. [test_f46_09.c](file:///home/vlad/brawl2/f46-work/f46_09_i16_camera_05x_pill/test_f46_09.c) — 144-assertion host C11 ASan+UBSan test suite covering opt-in gating, Seatbelt `EPERM` fallback, capability invariants (`Telephoto=NO`), 3-point platter math, promotion of D22 `[1x|2x]` and broken 2-point configs, Front preservation, `0.5x <-> 1x` transitions (`1.949 -> OV8856`, `1.950 -> IMX582`), launch default `1x`, NaN/Inf/edge-value safety, and F41+F42+F43 co-inclusion.
5. [REPORT.md](file:///home/vlad/brawl2/f46-work/f46_09_i16_camera_05x_pill/REPORT.md) — This report.

---

## 3. Exact Symbol / File / Line Patch Map (Live `i16-f12/ul/userland/src`)

| Target File | Hunks | Anchor Region (Original Lines) | Behavior Added |
|---|---:|---|---|
| `vayu_cam_05x_f46_logic.h` | copy | new header | Pure freestanding C11 DualWide logic & sensor mapping |
| `inject_app.c` | 1–4 | L20, L111, L169–178, L382–388 | `#include <errno.h>`, `"vayu_cam_05x_f46_logic.h"`, `AVGQAggregateDevicePhotoZoomFactor` (`10.0`) & `VideoZoomFactor` (`6.0`) |
| `inject_app.c` | 5–6 | L659, L817 | `+[CAMCaptureCapabilities capabilities]` singleton ivar patch + real 20F66 `isCameraSupportedForDevice:`, `isZoomAllowedForMode:...`, `maximumZoomFactorForMode:...` (3/4/5-arg), `defaultZoomFactorForGraphConfiguration:...`, `_defaultZoomFactorForMode:...`, `isSupportedVideoConfiguration:forMode:device:` |
| `inject_app.c` | 7–8 | L1096–1130, L1158–1170 | Real 20F66 `+[CAMZoomControlUtilities shouldApplyContinuousZoomForMode:...]` (3-point DualWide), `-configureForContinuousZoomWithZoomFactor:zoomPoints:animated:` (`BOOL`), `-_configureForControlMode:...` (8-arg `void`), `-configureForToggleOnlyWithZoomFactor:displayZoomFactor:` (2-arg), plus F46 `< 1.95` / `>= 1.95` delegate IPC |
| `inject_app.c` | 9 | L2849–2865 | `ba[8192]` + Seatbelt `EPERM` opt-in-safe D22 plist DualWide marker fallback (`vayu_cam_05x_f46_cfg_resolve`) |
| `camera_device.c` | 1–4 | L123, L4082–4083, L4120, L4592–4595 | Include F46 header; unify DualWide `ZoomFactor` `< 1.95 -> OV8856(3)` / `>= 1.95 -> IMX582(1)`; reset `vayu_desired_sensor = 1` on fresh DualWide `RequestStreams` |
| `inject_media.c` | 1–2 | L65, L1579–1581 | Include F46 header; set `DisplayVideoZoomFactorMultiplier = @(0.5)` on `built-in_video:6` in `vayu_f42_patch_fcs_attrs()` |

---

## 4. Build, Signing & Test Verification Evidence

Executed via `bash /home/vlad/brawl2/f46-work/f46_09_i16_camera_05x_pill/build_f46_09_i16_cam.sh` against an isolated `/tmp` copy of live `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src` (live tree untouched):

- **Patcher dry-run, Pass 1, `--check`, Pass 2 idempotency:**
  - `inject_app.c`: 9/9 hunks applied, C balance OK, Pass 2 `changed=False` (`sha256=ffa8ec789e49`)
  - `camera_device.c`: 4/4 hunks applied, C balance OK, Pass 2 `changed=False` (`sha256=3426f17dc4eb`)
  - `inject_media.c`: 2/2 hunks applied, C balance OK, Pass 2 `changed=False` (`sha256=b54fe97d459f`)
  - `vayu_cam_05x_f46_logic.h`: balance OK, Pass 2 `changed=False` (`sha256=086429490038`)
- **`arm64` iOS 16.5 compilation (`xnu-clang -arch arm64 -isysroot .../iPhoneOS16.5.sdk -O2 -Wl,-adhoc_codesign`):**
  - `libhakios.app.dylib`: **183 KiB** — 0 errors, all F46-09 selectors & log strings confirmed via `strings`.
  - `libhakios.media.dylib`: **372 KiB** (linked with `inject_media.c`, `camera_device.c`, `camera_isp.c`, `camera_isp_gcam.c`, `camera_hdrplus.c`, `camera_portrait.c`, `camera_style.c`) — 0 errors, `DisplayVideoZoomFactorMultiplier` and `vayu_cam_05x_f46` strings confirmed.
- **Mach-O & `CS_ADHOC` signing (`pack_ios_userland.macho_check(..., require_signature=True)`):**
  - `libhakios.app.dylib`: **12/12 PASS** (`arm64`, `iOS 16.5 / sdk 16.5`, `CS_ADHOC flags 0x20002`, SHA-256 32-byte hashes, 46/46 page hashes verified, matching live `f43-work/i16-ul-stage/lib/libhakios.app.dylib`).
  - `libhakios.media.dylib`: **12/12 PASS** (`arm64`, `iOS 16.5 / sdk 16.5`, `CS_ADHOC flags 0x20002`, SHA-256 32-byte hashes, 93/93 page hashes verified, matching live `f43-work/i16-ul-stage/lib/libhakios.media.dylib`).
- **Host C11 freestanding + ASan/UBSan tests (`-std=c11 -O2 -Wall -Wextra -Werror -Wshadow -Wconversion`):**
  - Freestanding check (`-ffreestanding`): **GCC PASS, Clang PASS** (0 warnings).
  - Standalone `test_f46_09.c` (`-fsanitize=address,undefined`): **GCC `checks=144 fails=0`**, **Clang (`setarch $(uname -m) -R`) `checks=144 fails=0`**.
  - Co-included with live F41+F42+F43 headers (`-DVAYU_TEST_COINCS`): **GCC `checks=144 fails=0`**, **Clang (`setarch $(uname -m) -R`) `checks=144 fails=0`**.

---

## 5. Integration Steps for `i16-f46`

1. On `build`, apply the patcher to the `i16-f46` staging copy of `userland/src` (after snapshot backup):
   ```bash
   python3 apply_f46_09_i16_camera_05x.py --src-dir /path/to/stage/userland/src --apply
   python3 apply_f46_09_i16_camera_05x.py --src-dir /path/to/stage/userland/src --check
   ```
2. Rebuild `libhakios.app.dylib` and `libhakios.media.dylib` with `xnu-clang` + `iPhoneOS16.5.sdk` + `-Wl,-adhoc_codesign`, verify with `pack_ios_userland.macho_check()`, and stage both into `/redwood/lib/`.
3. Keep `etc/inject.conf` injecting `/redwood/lib/libhakios.app.dylib` into `Camera` and `/redwood/lib/libhakios.media.dylib` into `mediaserverd`.
4. Boot with `vayu_cam_05x=1 vayu_cam_05x_f46=1` (or existing `vayu_cam_05x=1 vayu_cam_05x_f41=1 vayu_cam_05x_f42=1`; opt-out kill-switch: `vayu_cam_05x_f46=0` or `vayu_cam_05x=0`).
5. On-device verification checklist:
   - Console log shows `vayu_cam_05x_f46: Camera init enabled=1 eperm_plist=1 ...` and `cap HIT +shouldApplyContinuousZoomForMode:...` + `cap HIT -configureForContinuousZoomWithZoomFactor:zoomPoints:animated:`.
   - `Camera.app` opens on `1x` Wide (IMX582) with `[0.5 | 1x]` platter visible at bottom of viewfinder (never `2×`).
   - Tapping `0.5` switches live preview to OV8856 (`sensor 3`); tapping `1x` switches cleanly back to IMX582 (`sensor 1`); switching to Front uses S5K3T2 (`sensor 2`) with no DualWide zoom platter interference.

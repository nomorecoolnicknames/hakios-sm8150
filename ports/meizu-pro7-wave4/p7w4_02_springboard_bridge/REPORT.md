# P7W4-02 Report — Meizu PRO 7 `1080×1920` 16:9 SpringBoard, MobileGestalt `iPhone10,2`, Wallpaper & `mBack` Native iOS 16.5 Bridge

**Target:** Meizu PRO 7 Standard (`M1792L`, `pro7s`), MT6757CD (8× Cortex-A53 ARMv8.0-A) + ARM Mali-T880 MP2 + `1080×1920` 5.2" Super AMOLED + physical/capacitive `mBack` Home button + optional 1.91" Rear AMOLED.  
**Deliverable Directory:** `/home/vlad/brawl2/meizu-pro7-wave4/p7w4_02_springboard_bridge/`  
**Install Path:** `/redwood/lib/libpro7_sb_bridge.dylib` (injected via `/redwood/etc/inject.conf` / `kern.exec_inject`; **ZERO `DYLD_INSERT_LIBRARIES`**).

---

## 1. Geometry & MobileGestalt Specification (`1080×1920` 16:9)

Without a dedicated PRO 7 SpringBoard bridge, iOS 16.5 inherits `vayu`'s `1080×2400` 20:9 notch geometry (`360×800 pt @3x`), cropping the bottom dock/keyboard by `160 pt` (`480 px`) and triggering black wallpapers when `PosterBoard` fails screen-class matching. Meizu PRO 7's `1080×1920` 16:9 AMOLED + physical `mBack` button matches Apple **`iPhone 8 Plus` (`iPhone10,2` / `D21AP`)** pixel-for-pixel.

| Parameter | Default (`pro7_notch_mode=0`, `iPhone10,2`) | Plus Logical (`pro7_plus_logical=1`) | Opt-In Notch (`pro7_notch_mode=1`, `iPhone10,3`) |
|---|---|---|---|
| `ProductType` / `HWModelStr` | `iPhone10,2` / `D21AP` | `iPhone10,2` / `D21AP` | `iPhone10,3` / `D22AP` |
| Physical Panel (`BGRX8888`) | `1080×1920` @60 Hz (stride `4352 B`) | `1080×1920` @60 Hz (`4352 B`) | `1080×1920` @60 Hz (`4352 B`) |
| Fast-Mode FB (`fbscale=2 fbfit=3`) | `540×960` (`2×` integer fit) | `540×960` (`2×` integer fit) | `540×960` (`2×` integer fit) |
| Active UIKit Bounds (`@3x`) | `360×640 pt` (`1.00×` native 1:1) | `414×736 pt` (`1242×2208`, `1.15×` downsampled) | `360×640 pt` (16:9 aspect-preserving, 0 crop) |
| `ArtworkDeviceSubType` | `1920` | `1920` | `2436` |
| `HomeButtonType` | `1` (physical `mBack`) | `1` (physical `mBack`) | `2` (swipe home-bar) |
| `main-screen-class` | `9` (5.5" Plus 16:9) | `9` (5.5" Plus 16:9) | `15` (iPhone X class) |
| Safe-Area Insets (Top / Bottom) | `20 pt` / `0 pt` | `20 pt` / `0 pt` | `44 pt` / `34 pt` |
| Usable Vertical Space | `620 pt` (Dock `96` + KB `226` fit cleanly) | `716 pt` | `562 pt` (Dock `96` + KB `250` fit cleanly) |
| `DeviceCornerRadius` | `0 pt` (flat AMOLED) | `0 pt` | `16 pt` |
| `DeviceSupportsDynamicIsland` / `FaceID` | `false` / `false` | `false` / `false` | `false` / `false` (no Pearl HW stall) |

### Touch Coordinate Scaling (`touch_raw_0_65535 -> FB & UIKit Points`)
- Implemented in `pro7_sb_map_touch_raw()` and `pro7_sb_map_fb_to_uikit_pt()` (`pro7_sb_geometry_logic.h`).
- Uses 64-bit rounded fixed-point scaling `(raw * (limit - 1) + 32767) / 65535` with strict clamping on both input (`> 65535`) and output (`< limit`), supporting all four orientations (`0°/90°/180°/270°`), `fbscale=2 fbfit=3` (`540×960`), and native `1080×1920` with **0 out-of-bounds** coordinates.

### Anti-Recursion MobileGestalt Safety (Eliminating the `f38b` Trap)
- **Zero `__DATA,__interpose`** and **zero `dlsym` inside hooks**.
- `MGCopyAnswerWithError` is pre-resolved **once** during library initialization into `g_orig_MGCopyAnswerWithError` and is **never** patched.
- `MGCopyAnswer` and `MGGetBoolAnswer` are verified via a strict ARMv8.0-A prologue decoder (`pro7_mg_decode_prologue`, rejecting unknown prologues, early branches/returns, own-page collisions, and already-patched targets), patched via private CoW `VM_PROT_COPY` + `sys_icache_invalidate`, and guarded by `_Thread_local int tl_in_mg_hook`. Every unhandled key forwards straight to `g_orig_MGCopyAnswerWithError(key, NULL, NULL)`.

---

## 2. Procedural Wallpaper Fallback, `mBack` Routing & About Integration

1. **Non-Blocking Procedural "Silk Aurora" Wallpaper (`pro7_wp_generate_buffer`):**
   - Pure freestanding integer math (parabolic `sin256` ribbons + 4×4 Bayer dithering, zero `libm`, zero heap) supporting `RGBA8888`, `BGRA8888` (stride `4352 B` native or `540×960` fast-mode), and `RGB888` + freestanding binary PPM `P6` headers.
   - Dynamically resolves `CoreGraphics` symbols via `dlsym` once off the main thread so `libpro7_sb_bridge.dylib` links strictly against `Foundation`, `CoreFoundation`, `libobjc`, and `libSystem` only.
   - Never deletes `PRBPosterExtensionDataStore`; places a single static opaque `UIView` (`tag='P7WP'`) inside `SBWallpaperWindow`/`PBUIWallpaperWindow` (strictly excluding CoverSheet, HomeScreen, StatusBar, Keyboard, ControlCenter).
   - Validated non-black (`avg_luma >= 20`, `nonblack_pct >= 95%`, luma spread `>= 30`, top clock band darkened `<= 145` for legible white Lock Screen typography, `0` non-opaque pixels).

2. **Darwin Notification `mBack` Gesture Router & Rear AMOLED Handoff:**
   - Listens on `com.meizu.mback.tap` (`NAV_BACK` / dismiss switcher), `com.meizu.mback.double_tap` (`SBReachabilityManager toggleReachability`), `com.meizu.mback.click` (`SBUIController handleHomeButtonSinglePressUp` / wake lock screen), `com.meizu.mback.double_click` (`handleHomeButtonDoublePressDown` / App Switcher), and `com.meizu.mback.long_press` (Siri by default, or Lock Screen with `pro7_mback_long_lock=1`), with 60 ms duplicate burst debouncing.
   - All SpringBoard private classes (`SBUIController`, `SBWorkspace`, `SBReachabilityManager`, `SBLockScreenManager`, `SBMainSwitcherViewController`, `SBAssistantController`) are looked up via `NSClassFromString` and guarded with `respondsToSelector:`.
   - Coordinates Rear 1.91" AMOLED StandBy handoff (`com.meizu.rear.handoff.wake` / `com.meizu.rear.handoff.sleep` + `com.meizu.rear.notif.dismiss`) when `meizu_rear_amoled=1`.

3. **`Settings -> General -> About` Hardware Specifiers & Milestone Log:**
   - Injects clean `PSTitleValueCell` rows into `PSGAboutController`/`AboutController`: `Hardware = Meizu PRO 7 (MT6757CD / Mali-T880 MP2)`, `Display`, and `UI Profile`, while guarding `PSUICoreTelephonyPostponementCache -fetchActivationPolicyState` and `PSGSEIDDetailsController -_setupSEIDSpecifier` against Wi-Fi-only stalls.
   - Tracks and logs `INIT -> BACKBOARD_READY -> FB_ATTACHED -> WALLPAPER_OK -> SB_READY -> FIRST_FRAME` asynchronously (background serial queue, never blocking UI) to `/var/log/pro7_sb_ready.log`.

---

## 3. SpringBoard Integration Guide (`/redwood/etc/inject.conf` & Boot-Args)

Add to `/redwood/etc/inject.conf` (strictly via `kern.exec_inject`, zero `DYLD_INSERT_LIBRARIES`):

```text
SpringBoard:/redwood/lib/libpro7_sb_bridge.dylib
backboardd:/redwood/lib/libpro7_sb_bridge.dylib
Preferences:/redwood/lib/libpro7_sb_bridge.dylib
PosterBoard:/redwood/lib/libpro7_sb_bridge.dylib
```

**Strictly Opt-In Boot-Arguments (one variable per run, default OFF):**

| Boot-Arg | Default | Effect |
|---|---|---|
| `pro7_sb_bridge=1` | `0` (OFF) | Master enable for `libpro7_sb_bridge.dylib` (zero overhead when `0`). |
| `pro7_notch_mode=1` | `0` (`iPhone10,2`) | Opt-in `iPhone10,3` swipe home-bar profile on `1080×1920`. |
| `pro7_plus_logical=1` | `0` (`360×640`) | Use canonical `iPhone 8 Plus` `414×736 @3x` (`1.15×` downsampled) bounds. |
| `pro7_wp_fallback=0\|1` | inherits master | Enable/disable non-blocking procedural wallpaper fallback. |
| `pro7_wp_force=1` | `0` | Force procedural overlay even when PosterBoard configs exist. |
| `pro7_mback_bridge=0\|1` | inherits master | Enable/disable `com.meizu.mback.*` Darwin notification router. |
| `pro7_mback_long_lock=1` | `0` (Siri) | Route `mBack` long-press to Lock Screen (+ Rear AMOLED StandBy wake). |
| `pro7_about_hw=0\|1` | inherits master | Enable/disable PRO 7 hardware rows in `Settings -> General -> About`. |

---

## 4. Deliverables & Verification Results

### Deliverables
1. [pro7_sb_geometry_logic.h](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_02_springboard_bridge/pro7_sb_geometry_logic.h) — Pure freestanding C11 header (zero libc, zero heap).
2. [libpro7_sb_bridge.m](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_02_springboard_bridge/libpro7_sb_bridge.m) — Real `arm64-apple-ios16.5` Objective-C ARC bridge dylib.
3. [test_p7w4_02_sb_bridge.c](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_02_springboard_bridge/test_p7w4_02_sb_bridge.c) — Host C11 ASan/UBSan verification suite (`225` assertions).
4. [REPORT.md](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_02_springboard_bridge/REPORT.md) — This report.

### Build & Audit Verification (`build` VM, ephemeral `/mnt/rb3/hakios-spill/p7w4_02.*` cleaned on exit)

| Check | Command / Flags | Result |
|---|---|---|
| Freestanding C11 Header (GCC & Clang) | `-ffreestanding -std=c11 -Wall -Wextra -Wpedantic -Werror` | **PASS** (`0` warnings) |
| Host C11 ASan + UBSan (GCC) | `gcc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined` (`setarch -R`) | **`225 PASS, 0 FAIL`** |
| Host C11 ASan + UBSan (Clang) | `clang -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined` (`setarch -R`) | **`225 PASS, 0 FAIL`** |
| Real iOS 16.5 `arm64` Dylib (`xnu-clang`) | `-arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 -mno-outline-atomics -O2 -Wall -Wextra -Werror -fobjc-arc -dynamiclib -install_name /redwood/lib/libpro7_sb_bridge.dylib -framework Foundation -framework CoreFoundation -lobjc -Wl,-adhoc_codesign` | **PASS** (`109,620 B` Mach-O, `28,612 B` exec, links only Foundation/CoreFoundation/libobjc/libSystem) |
| ARMv8.0-A Mach-O ISA Audit | `build_meizu_ios16_rootfs.py --target pro7s --strict-hints --objdump` | **PASS** (**`traps=0, hints=0`**, clean ARMv8.0-A) |

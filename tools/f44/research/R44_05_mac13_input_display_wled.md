# R44-05 — macOS 13.4 Touchpad/Pointer, Virtual Keyboard, Display Rotation & WLED Backlight Research

**Target kernel tree:** `build:/mnt/rb3/hakios-spill/mac-f12/tree/` (XNU 22.5.0 / macOS 13.4 `arm64`, built into `mac-f43/mach.development.bcm2837.mac13.f43`)  
**Live probe analyzed:** `gunwest:/home/gun/vayu-claude/part4/f43-probe/mac13-run/mac13_f43_5140.log` (19,224 lines) + `mac13_f43_330s.png`  
**Boot-arg source:** `build:/mnt/rb3/hakios-spill/f43-work/f43_09_mac13_aqua_fast/mac13_f43_cmdline.txt` (packed by `pack_mac13_f43.py`)  
**Mode:** Read-only research. No edits to `build`, `gunwest`, or phone. Zero Codex, zero DualSense, zero secrets.

---

## Executive Summary

| Subsystem | Live `mac13-f43` Status | Primary Root Cause(s) |
|---|---|---|
| **Display orientation & `mac13_f43_330s.png`** | `WindowServer` swaps **portrait `1080×2400`** (`BGRA`, rb `4352`). `eyes.py --div 2 --rot 90` turned it 90° CW into `1200×540` landscape. | The rounded "vertical Dock" is actually an **upright centered `848×346` px box at `(x=114..962, y=557..903)`** in portrait `1080×2400`! Meanwhile `mac13_f43_cmdline.txt` sets `macos_hid_rot=270` (**opposite** of `--rot 90`). |
| **HiDPI / Retina `2×` scaling** | Only **1 mode** published: `1080×2400 @ 120 Hz` (`1×`). No `IODisplay` child (`macos_display_fix=1`, not `2`). | `macos_panel_native=1` overrides `macos_scale`; `publishModes()` emits no `2×` mode; `gMacDisplayFix < 2` skips `publishDisplay()` (`IODisplayEDID`, `DisplayVendorID 0x2173` / `0x7679`). `WindowServer` logs `ColorSyncUtilsUpdateDisplayProfiles ... NULL`. |
| **Touchpad (`vayu_mac_trackpad=1`)** | `nvt` QUP SPI runs cleanly at `240 Hz` on `vayu_fps_fix2=1` grid (`0` touches during automated run). **`VayuTouchPointer` logged 0 lines on TCP 5140.** | (1) `VayuTouchPointer.cpp` uses raw `IOLog()` without teeing to `loader_log_putc()`; (2) `vayu_mac_trackpad.h` **scroll sign is inverted** vs `VayuTouchGesture.h`; (3) `VMT_OUT_ZOOM` is a **no-op** and `pinch_key_mode=0`; (4) `VMT_ONE_PENDING -> VMT_ONE_MOVE` drops initial drag displacement; (5) volume chord & `kern.macos_touch_mode` **do not touch `fTrackpad.trackpad_mode`**; (6) `macos_hid_rot=270` mismatch risk. |
| **Virtual Keyboard (`AssistiveControl`)** | `loginwindow`/`SecurityAgent`/`WindowManager` register for `UniversalAccessDomainAssistiveControlSettingsDidChangeNotification`. | No trigger wired on `VayuHIDButtons` or `VayuHIDKeyboard`; `cfprefsd` also rejected a `ByHost/.GlobalPreferences` write (`Directory needed`). |
| **WLED Backlight (`vayu_wled=2`)** | PM8150L WLED channels `334`/`335` owned by us, `4` strings on `MOD_A` (`12-bit`, max `4095`), **boot level `491/4095` (~12%)**, `vayu_wled_power(true)` verified on `RequestPowerChange(1)`. | `UserEventAgent[25]` logs **`com.apple.backlightd` lookup error 3 (`No such process`)**. `AppleARMBacklight` is an iOS-only class under `GenericARMPE`, not a macOS `IODisplay` child; missing `linear-brightness`, missing readback refresh, no `DisplayServices` bridge, and no `vayu_wled_level` boot-arg. |
| **Hardware buttons (`hakios.buttons.c`)** | PM8150 PON (`ch 249`, subtype `0x4`) + GPIO6 (`ch 262`, subtype `0x11`) polled cleanly at `16 ms` (`6 µs` avg, 39,119 reads, 4 failed). | `macos_pwr_btn=1` is **absent** from `mac13_f43_cmdline.txt`; VolUp+VolDown chord calls broken `toggleMode()`; no button chord for brightness or Accessibility Keyboard. |

> **Unrelated GPU note (for completeness):** `mac13_f43_5140.log:10906-10919` shows `HakiosMetal[WindowServer 40]: refused: a draw of fixed_vert_lpf_spc+fixed_frag_lpf_cpf` / `fixed_vert_lpf_gen+fixed_frag_lpf_cpf`, explaining why most of the `mac13_f43_330s.png` framebuffer remained black (`36,912 / 40,500` pixels `0x00000000`).

---

## 1. Active `mac13-f43` Input / Display / WLED Boot-Args

From `build:/mnt/rb3/hakios-spill/f43-work/f43_09_mac13_aqua_fast/mac13_f43_cmdline.txt` (verified packed by `pack_mac13_f43.py`):

```text
vayu_wled=2  buttons=1  touchscreen=1  nvt_qup=1  nvt_wait_rek=1000  vayu_fps_fix2=1
macos_panel_native=1  macos_display_area=1  macos_display_fix=1  fb_rf=1  fb_120=1  fb_fit=1  fb_crop=1
macos_hid=1  macos_hid_rel=0  macos_hid_rot=270  macos_hid_params=1  macos_hid_shmem=2
macos_hid_buttons_publish=1  macos_touch_ux=1  vayu_mac_trackpad=1  macos_app_compat=1
```

Notable **omissions**: `vayu_wled_level`, `vayu_mac_trackpad_natural`, `vayu_mac_trackpad_pinch_keys`, `macos_pwr_btn`, `macos_hid_log`, `macos_display_fix=2`, `macos_landscape`/`macos_scale`.

---

## 2. Live Log Cross-Check (`mac13_f43_5140.log`)

Key verbatim lines from `gunwest:/home/gun/vayu-claude/part4/f43-probe/mac13-run/mac13_f43_5140.log`:

- **Display / Framebuffer:**
  - `L5:` `MiniIOMobileFramebuffer: macos_panel_native=1: the display is the 1080x2400 panel as it is; landscape is macOS's own display rotation`
  - `L6:` `MiniIOMobileFramebuffer: display 1080x2400 on a panel of 1080x2400 (4320 bytes per row)`
  - `L7:` `MiniIOMobileFramebuffer: macos_display_fix=1: the display is 70 x 154 mm (392 x 396 dpi), 120 Hz; its refresh is to follow the panel's frame counter`
  - `L1354:` `MiniIOMobileFramebuffer: fb_rf=1: published IOMFBDisplayRefresh (120 Hz, inv32=35791394, stepTicks=159999)`
  - `L1355:` `MiniIOMobileFramebuffer: published source limits (buf 8192x8192, rect 4096x4096, total 16777216) [macos_display_fix=1 macos_gpu_hw=1]`
  - `L11634:` `MiniIOMobileFramebuffer: swap 1 layer 0: surface 3 (1080x2400 'BGRA') from 0,0 1080x2400 to 0,0 1080x2400, layers set 0x80000007`
  - `L11637:` `MiniIOMobileFramebuffer: fb_swap_stats: swap 1 surface 3 copy: 112 of 40500 sampled not black, in x 20..948 y 20..900, brightest B 255 G 255 R 255; e.g. ffffffff at 20,20 ff454545 at 28,28 ffffffff at 20,36`
  - `L12746, L12767:` `WindowServer[40:650] [com.apple.CoreDisplay:default] [ERROR] - ColorSyncUtilsUpdateDisplayProfiles display profile info list is NULL`
- **WLED & Backlight:**
  - `L94, L96:` `vayu-wled: channel 334 is the PM8150L's WLED control (0x105d800); written by system 0, which is us` / `channel 335 is the PM8150L's WLED sink (0x105d900); written by system 0, which is us`
  - `L138-146:` `type 0x17 subtype 0x12; module ON (0x46 = 0x80); sink: strings 0xf; MOD_A en 1 width 12-bit brightness 491; MOD_B en 0 ... sync 0x3; 4 on A, 0 on B ... at most 4095: brightness may be set; writes allowed`
  - `L1356:` `AppleARMBacklight: published for the brightness system (a backlight driver is there)`
  - `L2856:` `UserEventAgent[25:464] ... "The connection to service named com.apple.backlightd was invalidated: failed at lookup with error 3 - No such process."`
  - `L3659-3661:` `WindowServer[40] selector 12 (scalars 1 in [0x1 0x0])` → `vayu-wled: backlight on (0x46 0x80 -> 0x80)` → `power change asked ... display on`
- **Touch (`nvt`):**
  - `L723-727:` `nvt: init from bsd_init (root mounted); touchscreen=1` / `QUP backend, polling thread` / `vayu_fps_fix2=1`
  - `L1004-1005:` `chip id 0c 00 00 72 66 03` (`NT36675`)
  - `L1389-1395:` `firmware downloaded and running ... reset state 0xa1 after 10 ms more (REK: calibrated)` / `firmware 198 (type 0x1), panel 1080 x 2400, event buffer at 0x22d00` / `240 Hz` / `refresh grid is up after 0 ms; one frame 8333281 ns`
  - `L10232, L10975, L11745, L14728:` `0 finger positions` (no physical touch performed in automated probe).
- **Buttons (`hakios.buttons.c`):**
  - `L136, L147, L151-152, L238, L252, L254-255:` `channel 249` PM8150 PON (`type 0x1 subtype 0x4`, power bit `0x1`, vol-down `0x2`), `channel 262` PM8150 GPIO6 (`type 0x10 subtype 0x11`, active-low pulled up), polling every `16 ms`.
  - `L1748, L10663, L10999, L11977, L16593:` `39119 reads of the bus, 6 us each (the longest 920), 4 failed`, `0 presses`.
- **HID / Trackpad / Accessibility:**
  - **0 lines** for `VayuTouchPointer`, `VayuHIDKeyboard`, `VayuHIDButtons`, `MiniIOHIDSystem`, `HIDParameters` (confirmed strings **are** present in `mac-f43/mach.development.bcm2837.mac13.f43`, so `VayuTouchPointer.cpp`'s raw `IOLog()` simply bypasses `loader_log_putc()`!).
  - `L3495:` `powerd[35:463] IOHIDEventSystemServer died. Reestablishing connection.`
  - `L4758, L7135, L8035, L12608, L15558:` `distnoted` registers `UniversalAccessDomainAssistiveControlSettingsDidChangeNotification` for `loginwindow`, `SecurityAgent`, `WindowManager`.
  - `L17774:` `cfprefsd[427:2150] rejecting write of key(s) com.apple.trackpad.version in ... /Users/vayu/Library/Preferences/ByHost/.GlobalPreferences... from process 499 (activateSettings) because Directory needed`

---

## 3. Exact Root Causes & File+Line Fix Specifications

### 3.1 Display Orientation, Rotation & HiDPI Retina `2×` Scaling

**Decoded `mac13_f43_330s.png` proof:**
- Capture command (`probe_mac13_f43.py`): `eyes.py --os macos shot ... --div 2 --rot 90` (`eyes.py:215-234`: 90° **clockwise**, `(x_p, y_p) -> (H-1-y_p, x_p)`).
- PNG header: `1200×540` RGB (i.e., `2400×1080` halved).
- Arrow cursor: `x=1174..1191, y=9..20` → native portrait `x_p ≈ 18..40, y_p ≈ 18..52` (matches `fb_swap_stats` `ffffffff at 20,20`).
- Rounded outline: `x=748..921 (w=174), y=57..481 (h=425)` → full-res `x=1496..1842, y=114..962` → native portrait **`x_p = 114..962 (w=848 px), y_p = 557..903 (h=346 px)`** (matches `fb_swap_stats` `x 20..948 y 20..900`!).
  - It is centered horizontally across `1080` (`114 px` left margin, `118 px` right margin) and sits in the upper half — **not** at the bottom edge `y=2400` — so it only looked like a "vertical Dock on the right" because `--rot 90` rotated the `1080×2400` portrait panel sideways.

**Root causes in `iokit/Kernel/MiniIOMobileFramebuffer.cpp`:**
1. **No HiDPI `2×` mode (`L1069-1216` `publishModes()`, `L1395-1415` `start()`):**
   - `macos_panel_native=1` (`L1395-1406`) locks `fWidth=1080, fHeight=2400` and ignores `gMacScale` (`L252`).
   - `publishModes()` publishes only one `1×` timing (`1080×2400 @ 120 Hz`). On a 6.67" panel (`392×396 dpi`), `1×` UI is microscopic.
   - `macos_display_fix=1` leaves `gMacDisplayFix < 2`, so `publishDisplay()` (`L1294-1319`) never creates `IODisplay display0` with `IODisplayEDID`, `DisplayVendorID=0x2173`, `DisplayProductID=0x7679`. (`ColorSyncUtilsUpdateDisplayProfiles ... NULL` at `L12746`.)
   - Note `bsd/sys/vayu_mac_pocket_display.h:202-211` already defines `VAYU_DISP_PRESET_1200X540_2X` (`logical 1200×540`, `2×`, `backing 2400×1080`, `155×70 mm`), currently unused.
2. **Coordinate/Rotation alignment (`macos_hid_rot` vs `WindowServer` `Rotation`):**
   - `MiniIOMobileFramebuffer.cpp:259-269` publishes no `"SupportsRotation"` and expects `com.apple.windowserver.displays.plist` (`Rotation`) to rotate inside the `1080×2400` surface.
   - **Rule:**
     - **Option A — Portrait `1080×2400` (`540×1200 @ 2×` HiDPI):** `Rotation = 0` in `displays.plist`, `macos_hid_rot=0`, `eyes.py --rot 0`.
     - **Option B — Landscape-Left (phone top on left, `2400×1080` / `1200×540 @ 2×`):** `Rotation = 90` in `displays.plist`, `macos_hid_rot=90`, `eyes.py --rot 90`.
     - **Option C — Landscape-Right (phone top on right, `2400×1080` / `1200×540 @ 2×`):** `Rotation = 270` in `displays.plist`, `macos_hid_rot=270`, `eyes.py --rot 270`.
   - Current `mac13_f43` mixes `macos_hid_rot=270` with `eyes.py --rot 90`, and the live swap buffer shows upright portrait coordinates (`cursor @ 20,20`, box `x=114..962 y=557..903`).
   - **Caveat on `macos_landscape=1 macos_scale=2` (`L1407-1413`):** Fallback option if `displays.plist` rotation isn't desired — exposes `1200×540` directly (`drawLayerTurned`), **but** uses single-thread nearest-neighbor software turn/scale and loses `fb_crop`/`fb_120` fast row copy. Best kept only as a fallback; `macos_panel_native=1` + HiDPI `2×` override plist (or `IODisplay` EDID) is the clean native macOS path.

**Fix Spec (Display + HiDPI):**
1. **Verify/align rotation end-to-end:** Pick one orientation (recommend **Landscape-Left `90`** or **Portrait `0`** matching how the owner holds the phone) and set `Rotation`, `macos_hid_rot`, and `eyes.py --rot` to the **same** value.
2. **HiDPI `2×` scaling without slowing `fb_120`:**
   - Under `macos_display_fix=2` (`MiniIOMobileFramebuffer.cpp:1294-1319`), `publishDisplay()` attaches `IODisplay display0` with `DisplayVendorID=0x2173`, `DisplayProductID=0x7679`, and `IODisplayEDID` (`1080×2400`, `70×154 mm`). Add a matching `scale-resolutions` plist on the Data volume at `/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-2173/DisplayProductID-7679` (or keep `DisplayVendorID-610/DisplayProductID-756e6b6e` if keeping `macos_display_fix=1`) with **`540×1200` (HiDPI `2×` for `1080×2400`)** — note QuartzCore automatically swaps to `1200×540` logical when `Rotation` is `90` or `270` (`MiniIOMobileFramebuffer.cpp:267-269`).
   - Add `DisplayProductName = "vayu Pocket Display"` and `IODisplayConnectFlags` / basic sRGB ColorSync fallback notes on `IODisplay` so `ColorSync` stops logging a NULL profile list.
   - Ensure `selector 29` (`L3168-3177`) continues returning `(70/25.4, 154/25.4)` in portrait (`!fTurned`) so DPI stays finite (`392×396 dpi`).

---

### 3.2 Responsive Touchpad (`VayuTouchPointer.cpp`, `vayu_mac_trackpad.h`) & Virtual Keyboard

**Exact bugs found (file + line):**

1. **Inverted 2-finger scroll sign (`iokit/Kernel/vayu_mac_trackpad.h:918-920, 951-953`):**
   - `VayuTouchGesture.h:505-510` (proven natural scrolling) **negates** `(lu, lv)` when `scroll_px > 0` (`finger up` = `dy < 0` → `lv > 0` on `IOHIDEvent::scrollEvent`).
   - `vayu_mac_trackpad.h:918-920` and `951-953` do `sign = s->cfg.natural_scroll ? 1 : -1; sx = (cx - s->two_last_cx) * sign; sy = (cy - s->two_last_cy) * sign;` — **backwards!**
   - **Fix:** Flip to `int32_t sign = s->cfg.natural_scroll ? -1 : 1;` at both `:918` and `:951`.

2. **Pinch-to-zoom is a silent no-op (`iokit/Kernel/VayuTouchPointer.cpp:446-452, 1148-1155`):**
   - `case VMT_OUT_ZOOM:` only calls `IOLog(...)` when `gVayuHIDLog` is enabled and dispatches **no** event.
   - `vayu_mac_trackpad_pinch_keys` defaults to `0` (`:1148`) and is absent from `mac13_f43_cmdline.txt`.
   - **Fix:** Either pass `vayu_mac_trackpad_pinch_keys=1` (already wired to emit `Cmd+'='` / `Cmd+'-'` via `VMT_OUT_KEY_COMBO` when `gVayuKeyboard != NULL`, `:453-457`) **and/or** dispatch `IOHIDEvent::zoomEvent(stamp, 0, 0, 0, ...)` / `kIOHIDEventTypeScale` magnification event in `case VMT_OUT_ZOOM:`.

3. **Initial move delta discarded on tap-slop exit (`iokit/Kernel/vayu_mac_trackpad.h:831-837`):**
   - Leaving `VMT_ONE_PENDING` for `VMT_ONE_MOVE` emits only `px - prev_x, py - prev_y` (tiny 240 Hz sample), losing the `12 px` travel since `f->start_x/y`.
   - **Fix:** On transition `VMT_ONE_PENDING -> VMT_ONE_MOVE` (`:831-836`), emit `px - f->start_x, py - f->start_y` (with `dt = now_us - f->down_us`).

4. **Volume chord & `kern.macos_touch_mode` broken under `vayu_mac_trackpad=1` (`iokit/Kernel/VayuTouchPointer.cpp:490-500, 572-617`):**
   - `applyMode()` (`:572-593`) and `toggleMode()` (`:597-617`) only modify `fGesture.cfg.relative` and never update `fTrackpad.trackpad_mode`.
   - Because `post()` (`:490-500`) checks `if (fTrackpad.cfg.enabled)` first, the sysctl and volume chord have **zero effect** while `vayu_mac_trackpad=1`.
   - Worse, toggling `trackpad_mode` off via 4-finger tap falls back to `macos_hid_rel=0` (absolute mode), which `VayuTouchPointer.cpp:382-386` notes is broken on macOS 13.4 (cursor creeps to `2,6`).
   - **Fix:** Add `vmt_set_mode(&fTrackpad, want)` in `applyMode()`/`toggleMode()` (when `active_count == 0`), and keep `macos_hid_rel=1` as the safe fallback mode if `vayu_mac_trackpad=1` is toggled off.

5. **Zero diagnostic visibility on TCP 5140 (`iokit/Kernel/VayuTouchPointer.cpp:122-160`):**
   - Add a `tpLog()` wrapper mirroring `MiniIOMobileFramebuffer.cpp:49-73` (`fbLog()` → `loader_log_putc()` + `(IOLog)`) so startup, `VayuMode`, `VayuRotation`, `clientCount()`, and gesture transitions actually appear in `5140.log`!
   - Also increment `gVayuReports[]` inside `deliverTrackpad()` (`:429-473`) so self-test/telemetry counts trackpad events.

6. **Virtual On-Screen Keyboard (`AssistiveControl.app`) + `ByHost` prefs fix:**
   - macOS 13.4 already monitors `UniversalAccessDomainAssistiveControlSettingsDidChangeNotification` (`mac13_f43_5140.log:4758,7135,8035,12608,15558`).
   - **Native toggle:** Send HID shortcut **`Option + Command + F5`** (`kHIDUsage_KeyboardLeftAlt=0xE2`, `kHIDUsage_KeyboardLeftGUI=0xE3`, `kHIDUsage_KeyboardF5=0x3E`) through existing `vayu_hid_key()` (`VayuHIDKeyboard`, `VayuTouchPointer.cpp:949-957`) — opens macOS's native Accessibility Shortcuts panel (with **Accessibility Keyboard** / `AssistiveControl.app`).
   - For always-available on-screen keyboard at login/desktop, enable `virtualKeyboardOnOff = true` in `com.apple.universalaccess.plist` on `ufs_macos_data` AND create missing `/Users/vayu/Library/Preferences/ByHost` (fixes `cfprefsd` error at `mac13_f43_5140.log:17774` so trackpad/scroll/accessibility prefs persist).

7. **Touch driver check (`bsd/dev/vayu_nvt.c`):**
   - QUP SPI `240 Hz` polling on `vayu_fps_fix2=1` grid is healthy; `nvt_report()` (`L1019-1065`) posts raw `0..65535` upright coordinates with `flip = 0`. No bug in `vayu_nvt.c` or `hakios.input.c`! (Note: verify `touch_flip=0` with a live finger tap after aligning `macos_hid_rot`.)

---

### 3.3 macOS Display Brightness → PM8150L WLED (`vayu_wled.c`, `MiniIOMobileFramebuffer.cpp`)

**What already works:**
- `vayu_wled.c` (`vayu_wled=2`) owns both PM8150L WLED channels (`334` ctrl `0x5d8`, `335` sink `0x5d9`), verified `4` strings on `MOD_A`, 12-bit max `4095`, `brightness_ok = true`, `writes_ok = true`.
- `hakios_display_power` and `hakios_display_brightness` (`vayu_wled.c:482-483`) are both registered and read-back verified.
- `vayu_wled_power(true)` ran cleanly during boot (`mac13_f43_5140.log:3660`).
- **Minor brightness default:** UEFI leaves `MOD_A = 491/4095` (**~12%**). Adding `vayu_wled_level=500` (~50%) makes the screen comfortably readable from boot.

**Root causes why macOS Control Center / System Settings brightness slider does nothing:**
1. **`com.apple.backlightd` is not running** (`mac13_f43_5140.log:2856`: `error 3 - No such process`).
2. **`AppleARMBacklight` (`MiniIOMobileFramebuffer.cpp:3558-3759`) is an iOS-only class attached to `GenericARMPE`, not macOS's `IODisplay` / `IOBacklightDisplay` child:**
   - `publishDisplay()` (`:1294-1319`, only when `gMacDisplayFix >= 2`) creates a bare `IODisplay` with **no** `IODisplayParameters`, **no** `backlight-control`, and **no** `setProperties()` override!
   - `AppleARMBacklight::setProperties()` (`:3673-3736`) misses **`"linear-brightness"`** (sent by macOS `DisplayServices` / `IODisplaySetFloatParameter`) and never refreshes `publishParameters()` with the new `"value"` (so Control Center readback stays stuck at `32768/65536`).
3. **No consumer brightness key handling (`0x6F`/`0x70`) or hardware button fallback:**
   - `VayuHIDButtons` sends only Power/VolUp/VolDown; neither `VayuHIDButtons` nor `hakios.buttons.c` exposes a WLED brightness step.

**Fix Spec (WLED Brightness):**
1. **In `MiniIOMobileFramebuffer.cpp`:**
   - Inside `IODisplay` subclass (used by `publishDisplay()` under `macos_display_fix=2`): override `setProperties()`, publish `IODisplayParameters` (`brightness` `0..65536`, `linear-brightness` `0..4095`, `rawBrightness` `0..4095`, `commit`), and route `"brightness"`, `"linear-brightness"`, `"rawBrightness"`, and nested `"IODisplayParameters"` through `backlightApply()` → `hakios_display_brightness(permille)`.
   - In `backlightApply()` (`:3654-3669`), update the published `IODisplayParameters` `"value"` (both on `IODisplay` and `AppleARMBacklight`) so macOS sliders do not snap back on readback.
   - Add `"linear-brightness"` matching in `AppleARMBacklight::setProperties()` (`:3717-3730`).
   - Also expose a tiny `kern.vayu_wled_permille` RW sysctl in `bsd/dev/vayu_wled.c` (gated on `writes_ok && brightness_ok`, clamped `1..1000`) for immediate verification/CLI dimming and for a lightweight macOS Control Center / Menu Bar helper while `com.apple.backlightd` is absent.
2. **In `mac13` boot-args:**
   - Set `vayu_wled_level=500` (50% brightness at boot instead of UEFI's 12%).
   - Consider `vayu_wled_min` / allowing `value == 0` in `vayu_wled_brightness` to mean `vayu_wled_power(false)` only when explicitly requested (keep `permille >= 1` safety clamp by default so a misread never blanks the panel).

---

### 3.4 Physical Hardware Buttons (`bsd/dev/hakios.buttons.c`, `iokit/Kernel/VayuTouchPointer.cpp`)

- **Confirmed working:** `hakios.buttons.c` polls PM8150 PON (`ch 249`, power=`0x1`, vol-down=`0x2`) and GPIO6 (`ch 262`, vol-up active-low) every `16 ms` cleanly.
- **Fixes (opt-in behind `macos_pwr_btn=1` + new `macos_btn_chords=1`, default `0`):**
  1. Enable **`macos_pwr_btn=1`** in `mac13` boot-args so short Power press sleeps/wakes backlight via `VayuHIDButtons::press()` (`:706-735`) and hold ≥800 ms sends `Csmr_Power` (`NX_POWER_KEY` dialog).
  2. Fix `hakios.buttons.c:704-710`: when `macos_pwr_btn=1`, let `VayuHIDButtons::press()` own the sleep/wake toggle instead of unconditionally calling `display_power(true)` on every Power press (avoids brief wake flash before sleeping).
  3. Re-purpose **VolUp + VolDown chord** (when `macos_btn_chords=1`, inside `vayuChord()` at `VayuTouchPointer.cpp:740-772`) to trigger macOS Accessibility Shortcuts / On-Screen Keyboard (`LALT + LGUI + F5` via `vayu_hid_key()`) instead of toggling into broken absolute mode.
  4. Optional **Power + VolUp / Power + VolDown** chord (under `macos_btn_chords=1`, canceling the Power hold timer so no power dialog appears): step `vayu_wled_brightness` by `±100` permille (10% per press) — gives instant hardware brightness control independent of `com.apple.backlightd`.
  5. Keep 5-finger `1500 ms` hold emergency exit (`hakios.input.c:83-120`) untouched.

---

## 4. Recommended Single-Variable Validation Order (Next Round)

1. **Visibility + Trackpad Core Fixes** (`VayuTouchPointer.cpp` `loader_log_putc` tee + `gVayuReports` + `vayu_mac_trackpad.h` scroll sign fix + initial drag delta + `applyMode`/`toggleMode` sync + `vayu_mac_trackpad_pinch_keys=1`).
2. **Orientation + HiDPI `2×`** (align `macos_hid_rot`, `com.apple.windowserver.displays.plist` `Rotation`, and `eyes.py --rot`; add `macos_display_fix=2` + `DisplayVendorID-2173/DisplayProductID-7679` `2×` override plist + ensure `/Users/vayu/Library/Preferences/ByHost` exists).
3. **WLED Brightness + Hardware Buttons** (`IODisplay` subclass `IODisplayParameters`/`linear-brightness` + `backlightApply` readback update + `kern.vayu_wled_permille` sysctl + `vayu_wled_level=500` + `macos_pwr_btn=1` + `macos_btn_chords=1`).

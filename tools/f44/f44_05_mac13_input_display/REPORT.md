# F44-05 — macOS 13.4 Touchpad, Display EDID/HiDPI, WLED Brightness Slider & Hardware Button Chords

**Target kernel tree:** `build:/mnt/rb3/hakios-spill/mac-f12/tree/` (live tree verified read-only via `--check`, **unmodified**; 2-pass idempotency verified on temp copies).  
**Input research:** [`R44_05_mac13_input_display_wled.md`](file:///home/vlad/brawl2/f44-work/research/R44_05_mac13_input_display_wled.md).  
**Constraints verified:** ZERO Codex, ZERO DualSense, ZERO secrets, ZERO floats in kernel code, strictly opt-in behind default-off (`0`) boot-args.

---

## Deliverables

| File | Purpose |
|---|---|
| [`vayu_mac13_input_disp_f44_logic.h`](file:///home/vlad/brawl2/f44-work/f44_05_mac13_input_display/vayu_mac13_input_disp_f44_logic.h) | Pure C11 freestanding (zero floats, zero libc/stdio, C/C++ safe) logic for EDID/HiDPI `2×` mode + `scale-resolutions` encoding, WLED slider conversion/readback + 15% chord stepping (`128..3600`), trackpad helpers, and hardware button chord FSM. |
| [`apply_f44_05_mac_input_disp.py`](file:///home/vlad/brawl2/f44-work/f44_05_mac13_input_display/apply_f44_05_mac_input_disp.py) | Idempotent 2-pass verified + lexical C/C++ brace/paren-checked patcher targeting `mac-f12/tree` (`--check` dry-run supported). |
| [`test_f44_05.c`](file:///home/vlad/brawl2/f44-work/f44_05_mac13_input_display/test_f44_05.c) | C11 ASan+UBSan host test suite covering all display/HiDPI, WLED slider, trackpad, and hardware button chord logic (plus direct `-DF44_TEST_PATCHED_TRACKPAD` verification of patched `vayu_mac_trackpad.h`). |
| [`REPORT.md`](file:///home/vlad/brawl2/f44-work/f44_05_mac13_input_display/REPORT.md) | This implementation & verification report. |

---

## Summary of Implemented Fixes

### 1. Display EDID/ColorSync, HiDPI `2×` & WLED Brightness Slider
*(Target: `iokit/Kernel/MiniIOMobileFramebuffer.cpp`, `bsd/dev/vayu_wled.c`, `bsd/sys/vayu_wled.h` — note the tree path is `iokit/Kernel/MiniIOMobileFramebuffer.cpp`, not `iokit/Kernel/arm/`.)*

- **EDID & ColorSync under `macos_display_fix=1`:**
  - Changed `publishModes()` gating from `gMacDisplayFix >= 2` to `vayu_f44_should_publish_display(hakios_macos_abi, gMacDisplayFix, gMacWledSlider)` so `publishDisplay()` runs under `macos_display_fix=1` (as well as `>= 2` and `macos_wled_slider=1`).
  - Instantiates `IOBacklightDisplay : public IODisplay` (conforming to both `"IODisplay"` and `"IOBacklightDisplay"`) as `display0`, publishing `IODisplayEDID` (128-byte sRGB EDID 1.4, `70×154 mm`, valid checksum), `DisplayVendorID = 0x2173`, `DisplayProductID = 0x7679`, `DisplayProductName = {"en_US": "vayu Pocket Display"}`, `IODisplayConnectFlags = 0x00000840`, `DisplayYearManufacture = 2021`, `DisplayWeekManufacture = 1` — eliminating `ColorSyncUtilsUpdateDisplayProfiles display profile info list is NULL`.
- **Opt-in HiDPI `2×` Mode (`macos_hidpi=1`, default `0`):**
  - Preserves native `1×` Timing ID `1` (`1080×2400`, `IsVirtual=false`, `IsPreferred=true`) so `WindowServer` and `kFBMethodGetBlock(0x40)` (`{1, 1}`) remain 100% compatible with `fb_120=1` / `fb_fit=1` / `fb_crop=1`.
  - Appends virtual `2×` HiDPI Timing ID `2` (`540×1200 @ 2x` for portrait `1080×2400`, `1200×540 @ 2x` for landscape `2400×1080`) with `PixelScale=2`, `Scale=2`, `DisplayScale=2`, `BackingActive`, and publishes big-endian macOS `scale-resolutions` entries (`540×1200@2x`, `1200×540@2x`, and `1080×2400@1x`) on `DisplayAttributes`, `IOMobileFramebuffer`, and `display0`.
- **WLED Brightness Slider (`macos_wled_slider=1` or `macos_display_fix=1`, default `0`):**
  - Added read-back-verified `vayu_wled_set(uint32_t raw_level)` and `vayu_wled_get(void)` in `bsd/dev/vayu_wled.c` + `bsd/sys/vayu_wled.h` (strictly gated on `writes_ok && brightness_ok`, i.e., `vayu_wled=2`; seeded from hardware `MOD_A`/`MOD_B` boot level `491`).
  - Wired `setProperties()` on `IOMobileFramebuffer`, `IOBacklightDisplay` (`display0`), and `AppleARMBacklight` to handle `brightness`, `linear-brightness` (both 12-bit `0..4095` and 16-bit `0..65536`), `rawBrightness`, `commit`, and nested `IODisplayParameters` -> calls `vayu_wled_set()` (or powers off on `0`) and refreshes `IODisplayParameters` readback (`brightness`, `linear-brightness`, `rawBrightness`, `BrightnessMilliNits`, `commit`) across all three IORegistry nodes so Control Center / System Settings sliders never snap back.

### 2. All 5 Touchpad Bugs Fixed
*(Target: `iokit/Kernel/VayuTouchPointer.cpp`, `iokit/Kernel/vayu_mac_trackpad.h`)*

1. **Natural scroll sign inversion (`vayu_mac_trackpad.h`):** Flipped `sign = s->cfg.natural_scroll ? -1 : 1` in both `VMT_TWO_PENDING` and `VMT_SCROLL` (matching proven `VayuTouchGesture.h:525-531`, so finger-up emits `+sy` and inertia coasts in the matching direction).
2. **`VMT_OUT_ZOOM` wired (`VayuTouchPointer.cpp`):** Under `vayu_mac_trackpad_pinch_keys=1`, dispatches `Cmd+'='` / `Cmd+'-'` cleanly (avoiding double-dispatch when `VMT_OUT_KEY_COMBO` is already present in the batch); when `pinch_key_mode=0`, dispatches native `IOHIDEvent::zoomEvent(stamp, 0, 0, zfix, 0)` (safe Q8->16.16 fixed conversion, zero UB).
3. **Initial displacement preserved (`vayu_mac_trackpad.h`):** On `VMT_ONE_PENDING -> VMT_ONE_MOVE` (and `VMT_DRAG_ARMED -> VMT_DRAG`), emits `px - f->start_x, py - f->start_y` over `dt = now_us - f->down_us` instead of discarding travel accumulated before crossing `tap_slop_px`.
4. **Mode sync & safe fallback (`vayu_mac_trackpad.h` + `VayuTouchPointer.cpp`):**
   - Added `vmt_set_mode(&fTrackpad, want)` (refuses while `active_count != 0`).
   - Moved `applyMode()` before the `fTrackpad.cfg.enabled` early-return in `VayuTouchPointer::post()`, initialized `gVayuTouchMode = gVayuTouchModeSet = 1` when `vayu_mac_trackpad=1`, and updated `applyMode()`/`toggleMode()` to sync `fTrackpad.trackpad_mode`.
   - Forced safe relative fallback (`fGesture.cfg.relative = true`) when `vayu_mac_trackpad=1` is toggled off (including via 4-finger tap `VMT_OUT_MODE_TOGGLE`) so macOS 13.4 never drops into broken absolute pointer mode.
   - Updated `gVayuReports[]` and `gVayuKeys` in `deliverTrackpad()`.
5. **TCP `5140` diagnostics tee (`VayuTouchPointer.cpp`):** Added `tpLog()` teeing all `IOLog(...)` calls to `loader_log_putc()` (mirroring `MiniIOMobileFramebuffer.cpp::fbLog()`), so startup banner, mode switches, and trackpad diagnostics appear live on TCP `5140`.

### 3. Opt-In Hardware Button Chords (`macos_btn_chords=1`, default `0`)
*(Target: `bsd/dev/hakios.buttons.c`, `iokit/Kernel/VayuTouchPointer.cpp`)*

- **VolUp + VolDown pressed together (either order):** Emits balanced `LALT (0xE2) + LGUI (0xE3) + F5 (0x3E)` via `vayu_hid_key()` to toggle macOS Accessibility Shortcuts / On-Screen Keyboard (`AssistiveControl`), suppressing the chorded button from macOS while preserving paired `DOWN`/`UP` balance (zero stuck keys). Disables legacy `VayuTouchPointer::vayuChord()` when `macos_btn_chords=1`.
- **Power + VolUp / Power + VolDown:** Cancels `VayuHIDButtons` power hold/sleep timer via weak-linked `vayu_hid_cancel_power_hold()`, suppresses volume keys, and steps PM8150L WLED brightness up/down by 15% (`±521` raw units) strictly clamped within safe `[128..3600]` via `vayu_wled_get()` / `vayu_wled_set()`.
- **Clean `macos_pwr_btn=1` handoff:** Suppresses `hakios.buttons.c`'s unconditional `display_power(true)` on Power press when `macos_pwr_btn=1` so `VayuHIDButtons::press()` owns sleep/wake without a brief wake-flash before sleep.

---

## Verification Results

All checks executed without modifying `build:/mnt/rb3/hakios-spill/mac-f12/tree/`:

1. **Live dry-run `--check` on `build:/mnt/rb3/hakios-spill/mac-f12/tree`:**
   - `PASS` — 8 target entries verified, all anchors uniquely matched, all C/C++ braces & parens balanced pre- and post-patch.
2. **2-pass idempotency on temp copy of live `mac-f12/tree`:**
   - Pass 1: `changed=8` (all 6 patched files + 2 synced logic headers, brace-checked).
   - Pass 2: `changed=0` (100% idempotent).
3. **Freestanding C11 + C++17 header compilation (`-Wall -Wextra -Werror`):**
   - `clang -std=c11 -ffreestanding`: **PASS**
   - `gcc -std=c11 -ffreestanding`: **PASS**
   - `clang++ -std=c++17`: **PASS**
4. **ASan + UBSan Host Test Suite (`test_f44_05.c`):**
   - GCC C11 ASan+UBSan standalone: **102 passed, 0 failed**
   - GCC C11 ASan+UBSan + live-patched `vayu_mac_trackpad.h`: **119 passed, 0 failed**
   - Clang C11 ASan+UBSan standalone: **102 passed, 0 failed**
   - Clang C11 ASan+UBSan + live-patched `vayu_mac_trackpad.h`: **119 passed, 0 failed**

---

## Suggested Opt-In Boot-Args (Single-Variable Validation)

- Display EDID + WLED slider: `macos_display_fix=1` (or `macos_wled_slider=1`) + `vayu_wled=2 vayu_wled_level=500`
- HiDPI `2×` scaling: add `macos_hidpi=1`
- Trackpad pinch keys: add `vayu_mac_trackpad=1 vayu_mac_trackpad_natural=1 vayu_mac_trackpad_pinch_keys=1`
- Hardware button chords: add `macos_btn_chords=1 macos_pwr_btn=1`

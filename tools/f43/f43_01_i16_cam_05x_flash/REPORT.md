# F43-01 — iOS 16.5 Camera `[0.5x | 1x]` Pill + Native PM8150L Flash/Torch + AE Recovery + Optical Flash PPM Capture (`vayu`, SM8150)

## Summary of All 4 Fixes

1. **`Camera.app` `[0.5x | 1x]` DualWide Pill & Rogue `2×` Fix (`inject_app.c`, `cam_05x_f42_logic.h`):**
   - **Umbrella gate (`inject_app.c:2762`):** changed from `f41c.ui_platter_hook && f41c.cam_05x` to `vayu_f43_should_install_05x_hooks(f41c.ui_platter_hook, f42c.umbrella_f42, f41c.cam_05x)` (`(ui_platter_hook || umbrella_f42) && cam_05x`), so `vayu_cam_05x=1 vayu_cam_05x_f42=1` activates all F42/F43 hooks without requiring `vayu_cam_05x_f41=1`.
   - **Multiplier tracking & D22 DualWide acceptance (`inject_app.c:821-875`):** added `static bool vayu_f42_dualwide_mult_active`, set `true` **only** when `displayVideoZoomFactorMultiplier` actually returns `0.5` for a matched rear DualWide / D22 `DualCamera` aggregate device (strictly rejecting Front / `built-in_video:1` / `TrueDepth` and single Wide `built-in_video:0`).
   - **Gated `defaultZoomFactor` (`inject_app.c:559, 718-719`, `cam_05x_f42_logic.h:515`):** returns `2.0` **only** when `vayu_f42_dualwide_mult_active == true`; otherwise returns `1.0` (clamping rogue `2.0` -> `1.0` whenever multiplier is `1.0`, eliminating the single `2×` display).
   - **Clean 2-stop pill (`inject_app.c:1015-1042`):** `_setZoomFactors:displayZoomFactors:zoomFactor:animated:` now promotes to 2-stop `{1.0, 2.0}` / `{0.5, 1.0}` (`[0.5x | 1x]`) gated on `vayu_cam_05x_zoomctl=1` or `vayu_cam_05x_f42=1`, logging `orig(cnt, z0, d0, cur, front, gate)` and `cap HIT/MISS`.

2. **Native PM8150L Flash/Torch Wiring + `AVFlashlight hasFlashlight == YES` (`camera_device.c`, `inject_media.c`, `inject_app.c`, `init.c`):**
   - **Opt-in `vayu_cam_flash=1` (default `0`) in `camera_device.c`:**
     - Added `cam_flash`, `flash_mode` (`0=Off, 1=On, 2=Auto`), `flash_active`, `flash_off_at`, and `last_green_mean` to `struct stream`.
     - Exposed `FlashAvailable` / `TorchAvailable` (`ReadOnly`, true on rear sensors `1|3` when `/dev/hakios-torch` exists), returned `s->flash_mode` for `FlashMode` (`~989`) and `s->torch_level / 1000.0` for `TorchLevel` (`~916`), and handled `FlashMode` in `stream_set_property` (`~1274`, clamped `0..2`).
     - Added mutex-serialized `torch_flash_set(s, permille, hold_ms)`: opens `/dev/hakios-torch` `O_RDWR`, enforces `permille <= 1000` and hardware safety cap `hold_ms <= 500` ms via `HAKIOS_TORCH_SYNC`, falling back to `write(uint32_t)` **only** on `errno == ENOTTY`.
     - On `StillImageCaptureNow` (`~1204-1237`): for rear sensors (`1 || 3`), if `flash_mode == 1` or (`flash_mode == 2 && last_green_mean < 35.0`) (also reading per-shot dict `"FlashMode"` if stream `flash_mode == 0`), pulses `torch_flash_set(dst, 500, 500)` outside `dst->lock`, sets `flash_active = true`, `flash_off_at = now_ms() + 500`, turns OFF right after still dispatch or deadline expiry, and calls `isp_mode_changed(&isp)` on flash-off for instant AE recovery.
     - In `stream_stop_locked()` (`~3763`): **unconditionally** turns torch OFF whenever `s->torch_level != 0 || s->flash_active` (fixing the dead `if (s->torch_sync && s->recording)` bug where `s->recording` had already been cleared) and closes `s->torch`.
   - **Root cause & fix for `AVFlashlight hasFlashlight NO`:**
     - `+[AVFlashlight hasFlashlight]` reads MobileGestalt `camera-flash` (which remained `false` in persisted `/private/var/.../com.apple.MobileGestalt.plist` on `var_hfs=1` or when `vayu_torch_fix=1` ran without loader `torch=N`), while `Camera.app` / `CMCapture` also query `AVGestalt` (`AVGQHasFlashlight`) and `FigCaptureSourceBackings` (`FlashAvailable`/`TorchAvailable`).
     - Fixed natively across all layers when `vayu_cam_flash=1` and `/dev/hakios-torch` exists: `init.c` sets `camera-flash=true` + `FlashlightCapability=true` via `/redwood/bin/mgtool` before `launchd` (fixes standalone `torch_test`, Control Center, and apps); `inject_media.c` patches rear `FigCaptureSourceBackings` entries with `FlashAvailable`/`TorchAvailable`/`HasFlash`/`HasTorch = true`, lazy-opens `/dev/hakios-torch`, and hooks `+[AVFlashlight hasFlashlight]`; `inject_app.c` hooks `AVGQHasFlashlight` (isolated from `05x` AVGQ overrides!), `+[AVFlashlight hasFlashlight]`, and `CAMCaptureCapabilities` back flash/torch selectors.

3. **AE Dark-Frame Collapse Fix (`camera_isp.c:740-741`):**
   - Replaced `if (!(want > 0)) { want = 4; }` with `if (!isfinite(want) || want <= 0) { want = (double)fast; }` so dark/NaN frames hold full frame-rate exposure instead of collapsing to 4 lines.

4. **Real Optical Flash Photo Capture + RGB PPM Dump (`vayu_cam_check.m`):**
   - Added `flash` / `-f` and `save` / `-s` modes (preserving backwards-compatible CLI).
   - `flash` mode installs `atexit` + async-signal-safe `SIGINT`/`SIGTERM` torch-off handlers, measures dark baseline `mean[1]` on `wide0` (`/private/var/tmp/vayu_cam_dark_baseline.ppm`), pulses `HAKIOS_TORCH_SYNC` (`level=600, hold_ms=2500`, `ENOTTY` `write(600)` fallback), captures lit `wide0` (1x), `wide1` (4000×3000 1x), and `uw` (0.5x when enabled), turns torch OFF unconditionally, logs optical `dG`, and captures `front` (sensor 2, torch OFF).
   - Saves full-range BT.601 NV12 -> RGB24 binary PPM (`P6`) frames to `/private/var/tmp/vayu_cam_<phase>.ppm` (also fixes the pre-existing `read == 0` / `read > 1` -> `nread` bug in `run_phase()`).

---

## Deliverables (`/home/vlad/brawl2/f43-work/f43_01_i16_cam_05x_flash/`)

| File | Purpose |
|---|---|
| [`cam_flash_f43_logic.h`](file:///home/vlad/brawl2/f43-work/f43_01_i16_cam_05x_flash/cam_flash_f43_logic.h) | Pure C11 header (zero Apple/iOS headers): boot-arg parser, umbrella/DualWide/defaultZoom/2-stop pill policy, flash clamp/trigger/deadline/stop policy, AVGestalt & FCS rear flash matchers, AE dark sanitizer, NV12->RGB24 + P6 PPM writer. |
| [`apply_f43_01_i16_cam_flash.py`](file:///home/vlad/brawl2/f43-work/f43_01_i16_cam_flash/apply_f43_01_i16_cam_flash.py) | Idempotent patcher (`--dry-run` / `--check` / `--apply`, `--src-dir`) with lexical C brace checking across all 8 target files. |
| [`test_f43_01.c`](file:///home/vlad/brawl2/f43-work/f43_01_i16_cam_05x_flash/test_f43_01.c) | C11 ASan+UBSan unit test suite (runs standalone or with `-DVAYU_TEST_WITH_F42_HDR`). |
| [`REPORT.md`](file:///home/vlad/brawl2/f43-work/f43_01_i16_cam_05x_flash/REPORT.md) | This verification summary. |

---

## Exact Anchors Verified Against Live `build:/mnt/rb3/hakios-spill/i16-f12/ul/userland/src/`

- `cam_05x_f42_logic.h:515` (`vayu_f42_cap_default_zoom_for_mode_device`) — unique match, brace check OK
- `inject_app.c:19, 104, 129, 359, 554, 818, 861, 1015, 1110, 2760` — all 9 anchors unique match, brace check OK
- `camera_device.c:122, 461, 864, 916, 989, 1030, 1229, 1271, 1370, 2740, 3294, 3463, 3500, 3763, 4033` — all 14 anchors unique match, brace check OK
- `inject_media.c:63, 225, 1513, 1545, 1699, 1844` — all 6 anchors unique match, brace check OK
- `camera_isp.c:740-741` (`if (!(want > 0)) { want = 4; }`) — unique match, brace check OK
- `vayu_cam_check.m:46, 198, 242, 289, 325, 476` — all 6 anchors unique match, brace check OK
- `init.c:3895-3907` (post `bio_mg` MobileGestalt block, optional-if-present) — unique match, brace check OK

## Verification Results

1. **Patcher against exact live `build` copies (`--dry-run`, `--check`, `--apply` × 2):**
   - `--dry-run`: 8/8 files (`cam_flash_f43_logic.h`, `cam_05x_f42_logic.h`, `inject_app.c`, `camera_device.c`, `inject_media.c`, `camera_isp.c`, `vayu_cam_check.m`, `init.c`) matched uniquely + brace check OK.
   - Pass 1 `--apply`: 8/8 `changed=True`, `--check` -> `F43-01 CHECK: ALL APPLIED` (`rc=0`).
   - Pass 2 `--apply`: 8/8 `changed=False`, `sha256sum -c` -> **8/8 OK (0 byte diffs)**.
2. **Host C11 ASan + UBSan test suite (`clang 22.1.8`, `-std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined`):**
   - Standalone (`test_f43_01.c`): **`152 PASS, 0 FAIL`** (0 warnings, 0 ASan/UBSan findings)
   - Cross-header F42+F43 (`-DVAYU_TEST_WITH_F42_HDR`): **`158 PASS, 0 FAIL`** (0 warnings, 0 ASan/UBSan findings)
   - 3-header co-inclusion (`cam_05x_ui_logic.h` + `cam_05x_f42_logic.h` + `cam_flash_f43_logic.h`): **PASS** (0 warnings)

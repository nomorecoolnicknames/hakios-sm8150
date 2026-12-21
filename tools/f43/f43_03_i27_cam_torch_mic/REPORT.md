# Round f43-03 — iOS 27 Camera (IMX582 + OV8856 + S5K3T2) + PM8150L Flash/Torch + Audio `call_mic_share` Parity

**Coder:** F43-03 (`Gemini Neon (High)`)  
**Target:** POCO X3 Pro (`vayu`, SM8150) — XNU 12377 (`macbuild:~/hakios-build/vayu-shared/`) + iOS 27 userland (`cameracaptured` / `libhakios.media.dylib` / `cam27_photo`)  
**Deliverable Directory:** `/home/vlad/brawl2/f43-work/f43_03_i27_cam_torch_mic/`

---

## Deliverables

1. **`vayu_cam27_f43_logic.h`** — Pure C11 freestanding state machines and helpers (zero kernel-only headers, zero dynamic allocation, zero global mutable state; verified dual-header clean alongside `vayu_i27_cam_bio_f39.h`):
   - `vayu_cam27_f43_resolve_cfg()`: resolves `vayu_cam27_f39=1` (umbrella) and individual overrides (`vayu_cam_uw_fix`, `vayu_cam_idle_ms`, `vayu_cam27_lazy_ring`, `vayu_cam27_csiphy_diag`). Strictly default-`0` when `vayu_cam27_f39=0` (legacy `idle_ms=1000`, eager ring, unchanged behavior).
   - `struct vayu_cam27_lazy_ring`: lazy ring allocation state machine (`UNALLOCATED` -> `ALLOCATING` -> `READY` / retryable `FAILED`), ensuring **0 MB resident at idle** until first `open()`, concurrent-opener synchronization (mutex released across `kmem_alloc`), and overflow-safe page alignment.
   - `struct vayu_cam27_csiphy_irq`: CSIPHY v1.1 IRQ status register offsets (`0x820`, `0x824`, `0x828`) and active-IRQ detector.
   - `struct vayu_call_mic_share_state`: full `vayu_call_mic_share=1` state machine (pause `/dev/hakios-mic` cleanly during `q6voice` calls, keep paused across VoLTE↔CS handover, never count pause as mic failure, unpause on hangup or setup failure, one-shot `CONVERSATION` `START VOICE` re-arm).
   - Torch safety clamps (`vayu_torch_clamp_level`, `vayu_torch_from_float` with NaN/±Inf protection) and exact MIPI RAW10 unpack/stride helpers (`vayu_raw10_stride`, `vayu_raw10_unpack_row`).

2. **`apply_f43_03_i27_kernel.py`** — Idempotent XNU 12377 kernel patcher for `macbuild:~/hakios-build/vayu-shared/`:
   - Installs `bsd/sys/vayu_cam27_f43_logic.h`.
   - Patches `bsd/dev/vayu_camera.c`:
     - Includes `<sys/vayu_cpufreq.h>`, `<sys/vayu_i27_cam_bio_f39.h>`, and `<sys/vayu_cam27_f43_logic.h>` (reusing existing `g_imx582_ghold` at `:602` without redeclaration).
     - Wires OV8856 1-byte AE writes (`0x3500..0x3502`, `0x3508..0x3509` via `vayu_i27_ov8856_build_ae_ops`) in both `cam_stream_up()` (with safe mode-table/default clamping since `cam_streams[2].ae_lines == 0`) and `cam_real_ae()` behind `vayu_cam_uw_fix=1` (implied by `vayu_cam27_f39=1`).
     - Wires wrap-safe idle watchdog (`vayu_i27_cam_idle_expired`, default `3000 ms` under `vayu_cam27_f39=1`, overridable via `vayu_cam_idle_ms=N`), post-`src->start()` and `cam_fake_dev_write()` activity refreshes, and balanced `vayu_cpufreq_camera_hold(true/false)` around `cam_session()`.
     - Forward-declares `g_csiphy_va`/`g_csiphy_n` (deduplicating `:4091`) and logs CSIPHY IRQ status registers `0x820`, `0x824`, `0x828` inside `show_paths()` whenever `g_csiphy_va != 0 && g_csiphy_running`.
     - Defers `cam_fake_ring_alloc()` in `cam_step5()` / `cam_step6()` to first `cam_fake_dev_open()` behind `vayu_cam27_lazy_ring=1` (or `vayu_cam27_f39=1`), saving ~45 MB (or ~180 MB with 48 MP mode) at idle so 120Hz Metal / `vayu_surface_pool` is never starved.
   - Patches `bsd/dev/vayu_audio.c`:
     - Ports `vayu_call_mic_share=1` (default `0`) from iOS 16 `f37/f39` `vayu_audio.c`: pauses `/dev/hakios-mic` cleanly (`mic_paused_for_call`, up to 600 ms poll for `!mic_active`) inside `voice_begin()` (`:6130`), exits `mic_feed()` cleanly without incrementing `mic_failures`, re-arms `START VOICE` on `CONVERSATION` after ring timeout, and resumes `/dev/hakios-mic` on call end / `step_voice()` exit / voice setup failure.

3. **`cam27_photo.c`** — Standalone C11 `arm64e` iOS 27 Flash-Photo & Torch CLI tool:
   - Compiles cleanly with `xcrun --sdk iphoneos clang -arch arm64e -fno-ptrauth-returns -O2 -std=c11 -Wall -Wextra -Werror -lm` on `macbuild` AND with GCC/Clang `-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined` on Linux host.
   - Exact `bsd/sys/hakios.camera.h` ABI (`_Static_assert` verified 120-byte `hakios_camera_frame`, 24-byte `hakios_camera_command`, single-`read()` header+RAW10 capture per frame).
   - Torch safety: clamps levels to `0..1000`, registers `atexit()` and async-signal-safe `SIGINT`/`SIGTERM`/`SIGHUP` handlers that unconditionally write `0` to `/dev/hakios-torch`.
   - CLI modes:
     - `cam27_photo torch <0..1000|status> [--ms <duration_ms>]`
     - `cam27_photo snap <wide0|wide1|uw|front> <frames> <out.ppm> [--torch <0..1000>]`
   - Real ISP pipeline: MIPI RAW10 unpack -> black-level subtraction -> exact `R/G/B mean above black`, 99th-percentile `1% bright`, and 4x4 block-gradient `sharpness` -> gray-world AWB (clamped `[0.5, 3.0]`) -> full bilinear Bayer demosaic (`0=RGGB`, `1=GRBG`, `2=GBRG`, `3=BGGR`) -> linear-light 2x box downscale (`960x540`, `2000x1500`, `816x612`, `640x360`) -> gamma 2.2 LUT -> binary `P6` RGB PPM.

4. **`apply_f43_03_i27_media_bridge.py` + `build_i27_media_bridge.sh`** — iOS 27 `cameracaptured` Media Bridge Patch & arm64e Build Script:
   - Patches `inject_media.c` so under `vayu_cam27=1` it hooks **`cameracaptured`** (iOS 27's camera daemon, skipping dead `mediaserverd`), auto-relaxes 20F66 hardcoded method addresses to class+selector matching, switches `shared_vendor()` `FigFlashlight` detection from 20F66 PC ranges to `dladdr()` symbol/image matching, and bridges `AVFlashlight` in **`Camera`** and **`backboardd`** directly to `/dev/hakios-torch` (`0..1000`).
   - Preserves 100% iOS 16.5 `mediaserverd` behavior when `vayu_cam27=0`.
   - Updates `build.sh` `INJECT` list (`mediaserverd cameracaptured Camera backboardd`) and provides `build_i27_media_bridge.sh` for `-arch arm64e -fno-ptrauth-returns` builds on `macbuild`.

5. **`test_f43_03.c`** — C11 ASan+UBSan+LSan unit & fuzz test suite (2,000 deterministic fuzz rounds).

---

## Verification Results

1. **Host C11 ASan + UBSan + LSan Test Suite (`gcc 16.2.0`, `-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O2 -lm`):**
   - `test_f43_03: checks=17323 failed=0` (0 warnings, 0 sanitizer/leak findings).
   - Standalone `cam27_photo.c` host build: clean, 0 warnings.
   - Dual-header compilation (`vayu_i27_cam_bio_f39.h` + `vayu_cam27_f43_logic.h`): `DUAL_HEADER_OK` (0 collisions, 0 warnings).

2. **Patcher Live-Snapshot & Idempotency Verification (scratch copies in `/tmp`, live trees untouched):**
   - `apply_f43_03_i27_kernel.py` against live `macbuild:~/hakios-build/vayu-shared/bsd/dev/{vayu_camera.c,vayu_audio.c}`:
     - Pass 1: `INSTALLED` header + `PATCHED` `vayu_camera.c` + `PATCHED` `vayu_audio.c`.
     - Pass 2: `ALREADY_UP_TO_DATE` + `ALREADY_APPLIED` × 2 (100% idempotent).
   - `apply_f43_03_i27_media_bridge.py` against live `inject_media.c` + `build:/mnt/rb3/hakios-spill/i27-f12/ul/userland/build.sh`:
     - Pass 1: `PATCHED` `inject_media.c` + `PATCHED` `build.sh`.
     - Pass 2: `ALREADY_APPLIED` × 2 (100% idempotent).

3. **`macbuild` `arm64e` iOS 27.2 SDK Cross-Compilation Verification (`/tmp` scratch, live trees untouched):**
   - `cam27_photo`: `Mach-O 64-bit executable arm64e` (67 KB, `-arch arm64e -fno-ptrauth-returns -O2 -std=c11 -Wall -Wextra -Werror`, **0 warnings**).
   - Patched `libhakios.media.dylib`: `Mach-O 64-bit dynamically linked shared library arm64e` (161 KB, `-arch arm64e -fno-ptrauth-returns -O2`, **0 warnings** in patched `inject_media.c`).

---

## Boot-Args Quick Reference (All Default `0`)

- Camera parity + 0 MB idle lazy ring + OV8856 1-byte AE + 3000 ms idle watchdog:
  `vayu_cam27=1 vayu_camera=6 vayu_camera_xnu_tlmm=1 vayu_cam_uw=1 vayu_cam_uw_pin=1 vayu_cam27_f39=1`
  *(Individual overrides: `vayu_cam27_lazy_ring=0|1`, `vayu_cam_uw_fix=0|1`, `vayu_cam_idle_ms=3000`)*
- PM8150L Flash/Torch:
  `vayu_torch27=3 vayu_torch_fix=1`
- Microphone + Voice Call Sharing:
  `vayu_mic=1 vayu_call_mic_share=1`

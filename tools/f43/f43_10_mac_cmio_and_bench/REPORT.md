# Round f43 — F43-10 Report: macOS 13.4 Flash-Photo CLI, CMIO DAL Bridge Polish & Unified 3-OS Live Bench

**Author:** Coder F43-10 (`Gemini Neon (High)`)  
**Workspace:** `/home/vlad/brawl2/f43-work/f43_10_mac_cmio_and_bench/`  
**Constraints verified:** No Codex used, no DualSense/gamepad code, no secrets, live trees untouched (read-only SSH inspection only).

---

## 1. Kernel Verification on `mac-f12` (`build:/mnt/rb3/hakios-spill/mac-f12/tree`)

Read-only inspection of the macOS 13.4 XNU tree confirmed **both** hardware character devices are already compiled and wired into the kernel:

| Device | Kernel Source | Build Config (`bsd/conf/files`) | Boot Init Caller | Panic / Exit Quiesce (`osfmk/arm64/loader_return.c`) | Required Opt-In Boot-Args |
|---|---|---|---|---|---|
| `/dev/hakios-torch` (`0666`) | `bsd/dev/hakios.torch.c` (PM8150L SPMI slave 5 `0xd300`, max 125 mA / 30 s) | `standard` (line 140) | `bsd/dev/hakios.audio.c:411` (`hakios_torch_init()`) | line 556 (`hakios_torch_quiesce()`) | `torch=3 vayu_torch_fix=1` |
| `/dev/hakios-camera` (`0666`) | `bsd/dev/vayu_camera.c` (ABI in `bsd/sys/hakios.camera.h`) | `standard` (lines 141, 175) | `bsd/dev/hakios.input.c:416` (`vayu_camera_init()`) | line 563 (`vayu_camera_quiesce()`) | `vayu_camera=6 vayu_camera_xnu_tlmm=1 vayu_cam_uw=1 vayu_cam_idle_fix=1` |

- **Kernel ABI note:** In `mac-f12/tree/bsd/dev/hakios.torch.c:854`, `torch_cdevsw.d_ioctl = eno_ioctl`. Torch control uses POSIX `write(fd, &uint32_level, 4)` (`0..1000`, `0` = OFF) and `read(fd, &uint32_lit, 4)` — portable identically across iOS 16.5, iOS 27, and macOS 13.4.
- **Boot-arg note for live macOS 13.4 camera+flash testing:** `f42_08_mac13_aqua_desktop/mac13_f42_cmdline.txt` (3 244 B < 4 095 B limit, ~851 B free) does not yet include `torch=3 vayu_torch_fix=1 vayu_camera=6 vayu_camera_xnu_tlmm=1 vayu_cam_uw=1 vayu_cam_idle_fix=1 vayu_mac_cmio=1`. Adding those opt-in args enables live PM8150L torch + IMX582/S5K3T2/OV8856 capture and `HakiosCamera.plugin` device publication on macOS 13.4.

---

## 2. Deliverables Built

All files live exclusively inside `/home/vlad/brawl2/f43-work/f43_10_mac_cmio_and_bench/`:

1. **[`mac13_cam_photo.c`](file:///home/vlad/brawl2/f43-work/f43_10_mac_cmio_and_bench/mac13_cam_photo.c)** — Clean C11 `arm64` macOS 13.4 CLI tool for `/dev/hakios-torch` + `/dev/hakios-camera`:
   - Exact 120-byte `struct hakios_camera_frame` (`"RWFRAME1"`) and 24-byte `struct hakios_camera_command` (`HAKIOS_CAMERA_SENSOR = 3`), enforced with `_Static_assert`.
   - Unconditional PM8150L torch OFF via `atexit()`, async-signal-safe handlers (`SIGINT`, `SIGTERM`, `SIGHUP`, `SIGQUIT`, `SIGPIPE`, `SIGALRM`, `SIGABRT`), hard `alarm()` leash (capped at `<= 15 s`), and automatic torch clamp to `0` on front sensor (`S5K3T2`).
   - Standalone `--torch-off` and `--torch-status` modes for bench `try/finally` safety calls.
   - Bounds-checked MIPI RAW10 unpack (4 px / 5 bytes) + real color 2×2 Bayer demosaic (all 4 orders `RGGB`/`GRBG`/`GBRG`/`BGGR`), black-level subtraction, bounded gray-world AWB, integer sRGB LUT, binary PPM (`P6`) writer, and `--json` stats output.

2. **[`vayu_mac_cmio_bridge.c`](file:///home/vlad/brawl2/f43-work/f43_10_mac_cmio_and_bench/vayu_mac_cmio_bridge.c)** — Polished `HakiosCamera.plugin` CoreMediaIO DAL bridge (fixing **6 concrete bugs** found in `f38/n10_mac13_full/vayu_mac_cmio_bridge.c`):
   - **Fixed ABI magic mismatch:** `"HAKICAM1"` → `"RWFRAME1"` (previously dropped 100% of frames).
   - **Fixed sensor switch command & struct size:** `cmd = 2` (`HAKIOS_CAMERA_KEEP`, 16 B) → `cmd = 3` (`HAKIOS_CAMERA_SENSOR`, 24 B `struct hakios_camera_command`; previously returned `EINVAL`).
   - **Fixed frame header struct:** added `uint32_t reserved[4]` (exact 120 B ABI).
   - **Fixed per-stream thread context (R43-05):** `vayu_cmio_stream_thread` now receives `vayu_cmio_stream_ctx_t { plug, idx }` instead of scanning `plug->streaming[i]`.
   - **Fixed monochrome fallback (R43-05):** replaced grayscale-only preview with real bounds-checked 2×2 Bayer color RAW10 → `32BGRA` demosaic (`vayu_cmio_raw10_to_bgra()`).
   - **Wired complete COM vtable:** `gVayuCMIOVTable` (`QueryInterface`, `AddRef`, `Release`, `Initialize`, `InitializeWithObjectID`, `Teardown`, property handlers, `DeviceStartStream`/`StopStream`, `StreamCopyBufferQueue` with altered-proc notifications) instead of `plug->vtable = NULL`.

3. **[`build_f43_10_mac_cmio.sh`](file:///home/vlad/brawl2/f43-work/f43_10_mac_cmio_and_bench/build_f43_10_mac_cmio.sh)** — Unified build script supporting:
   - `--host-test`: compiles & runs `test_f43_10.c` with `-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined`.
   - `--macos`: builds `out/mac13_cam_photo` (`arm64` Mach-O executable, `platform macos, minos 13.4`) and `out/HakiosCamera.plugin` (`Contents/Info.plist` + `Contents/MacOS/HakiosCamera` `arm64` `MH_BUNDLE` exporting `_HakiosCameraCMIOFactory`), ad-hoc signed with `ldid -S` / `codesign -s -` on both native macOS SDK and Linux `build` VM Theos cross-toolchain.

4. **[`run_f43_bench.py`](file:///home/vlad/brawl2/f43-work/f43_10_mac_cmio_and_bench/run_f43_bench.py)** — Unified 3-OS Live Flash-Photo & Health Bench Script for `gunwest` (`--os ios16|ios27|macos`, Python 3 stdlib + optional PIL/`ffmpeg`):
   - Strictly enforces `-s 11cc4e72` in `build_adb_cmd()` / `build_fastboot_cmd()` (refuses empty serial).
   - Flash-photo sequence: PM8150L torch ON → rear 1x (`IMX582`, sensor 1) + rear 0.5x (`OV8856`, sensor 3) → **UNCONDITIONAL torch OFF in `try/finally`** (with secondary raw `/dev/hakios-torch` zero-write fallback and status readback verification) → front (`S5K3T2`, sensor 2) capture strictly after torch is OFF.
   - Pure-stdlib PPM P6 parser + `.ppm` → `.jpg` conversion + objective brightness/contrast metrics (`mean_y`, `p01`, `p50`, `p99`, `std_y`, `mean_r/g/b`, `nonzero_pct`). Strict verdict: `PASS` requires `mean_y >= 15.0` & `p99 >= 20` on lit rear and `mean_y >= 10.0` & `p99 >= 15` on front; refuses `PASS` on black/dark frames.
   - Health checks: AFC `READ_DIR` via `apple_usb_sync_tool.f42.py` (**asserted NO `sudo`**), `/redwood/bin/ruca_selftest` (`10/10 PASS`), `launchd` PID 1 CPU%, `5140`/`5141` key markers (`vayu-venus`, `vayu-ipa-data`, `WindowServer`, `bulk=`), framebuffer screenshot via `fbstream2mp4.py`, and clean JSON summary (`f43_bench_<os>.json`).

5. **[`test_f43_10.c`](file:///home/vlad/brawl2/f43-work/f43_10_mac_cmio_and_bench/test_f43_10.c)** & **[`test_f43_10_bench.py`](file:///home/vlad/brawl2/f43-work/f43_10_mac_cmio_and_bench/test_f43_10_bench.py)** — Comprehensive C11 ASan+UBSan and Python test suites.

---

## 3. Verification Results (`0` FAIL)

| Test / Verification | Environment / Flags | Result |
|---|---|---|
| C11 ASan+UBSan (`test_f43_10.c` — ABI, RAW10 unpack, 4-Bayer color demosaic, PPM P6, forked `atexit` & `SIGTERM` torch auto-OFF, full `SOCK_DGRAM` mock `/dev/hakios-camera` E2E, CMIO enum & color BGRA) | `clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined` on `build` | **`130 PASS, 0 FAIL`** |
| C11 ASan+UBSan (`test_f43_10.c`) | `gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined` on `build` | **`130 PASS, 0 FAIL`** |
| Standalone CLI (`mac13_cam_photo.c` `main()`) | `gcc` & `clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined` | **0 warnings, `--help` OK** |
| Real macOS 13.4 `arm64` cross-compile (`build_f43_10_mac_cmio.sh --macos`) | Theos Darwin `clang` + `ldid -S` on `build` | **`mac13_cam_photo` (`52 KB` arm64 exec, `LC_BUILD_VERSION macos 13.4`) + `HakiosCamera.plugin` (`54 KB` arm64 `MH_BUNDLE`, `macos 13.4`, exports `_HakiosCameraCMIOFactory`) — PASS** |
| Python unit tests (`test_f43_10_bench.py` — PPM stats, black-frame rejection, rear/front thresholds, `finally` torch-OFF on exception & failure, `-s 11cc4e72` guard, AFC/RUCA/`launchd`/5140 parsers, 3-OS E2E JSON) | `python3` on `vlad-work` and `build` | **`6/6 tests OK, 0 FAIL`** |
| Static syntax checks (`py_compile`, `bash -n`) | `vlad-work` | **PASS (exit 0)** |

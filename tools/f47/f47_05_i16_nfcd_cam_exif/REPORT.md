# Track F47-05 Report: iOS 16.5 `com.apple.nfcd` Zero-Respawn Fix + Camera Flash Pre-Capture Settle & Real EXIF

## Executive Summary

Track F47-05 resolves two high-priority iOS 16.5 (`20F66`) issues on POCO X3 Pro (`vayu`, SM8150):

1. **Part A — `com.apple.nfcd` 10 s Crash-Loop (`i16-f46` regression):**
   Disassembly of real iOS 16.5 `20F66` `nfcd` + `dyld_shared_cache_arm64` (`libNFC_HAL.dylib`, `libPN548_API.dylib`, `libsystem_c.dylib`) proves why F46-15's `libnfcrestore.dylib` never printed its parking message: **both** `SetDownloadRequest(1)` (`libNFC_HAL` -> `IOKit`) **and** `exit(1)` (`libNFC_HAL!_phOsalNfc_RaiseExceptionWithDescription` -> `libsystem_c!_exit`) are invoked through **intra-dyld-shared-cache direct `__TEXT` branch islands**, which `dyld4` `__DATA,__interpose` cannot intercept. The fix combines an ObjC swizzle on `-[NFDriverWrapper openSession:error:]`, `__DATA,__interpose` on all four C symbols (`IOConnectCallScalarMethod`, `IOConnectCallMethod`, `exit`, `_exit`), and an **`atexit()` catch-all** (verified to run inside `libsystem_c!_exit` before `__exit(1)`), while keeping **PN553 Download Mode 100% IMPOSSIBLE**.
2. **Part B — Camera Flash Pre-Capture Settle & Real EXIF (`R46-06 P1`):**
   Adds opt-in (`vayu_cam_flash_settle=1`, default `0`) `120 ms` / `2`-frame settle gating with a `400 ms` safety timeout (`< 500 ms` PM8150L hardware hold cap) before still capture, cleanly turns flash OFF afterward, persists stream `DeviceOrientation`, replaces hardcoded EXIF IFD0 `0x0112` `Orientation=1` with real `1/3/6/8` mapping, and emits Exif IFD `0x9209` `Flash` (`0x0019` fired / `0x0010` off) in strictly ascending TIFF tag order.

---

## Part A: Root Cause & Fix for `com.apple.nfcd` 10 s Respawn Loop

### 1. Live Evidence (`i16-f46`)

From `gunwest:/home/gun/vayu-claude/part4/f46-probe/i16-f46-airdrop-live2/i16_f46_airdrop_live2_5140.log`:

- Line 4022: `libnfcrestore: f46-15: vayu_nfc_nodl_loop=1 active (park on DL refusal exit)`
- Line 4352: `MiniAppleStockholm: nfcd[35] SetDownloadRequest(1) REFUSED: the PN553 is never put in download mode [+1.579438]`
- Line 4354–4355: `nfcd[35]` closes the Stockholm userclient and disconnects unit 1 (`+1.579522`)
- Line 4385: `com.apple.nfcd [35] exited due to exit(1)` (~55 ms later) — `libnfcrestore` **never** logged parking, and `launchd` throttled/respawned `nfcd` every 10 s (`pid 35 -> 167 -> 259 -> ...`).

### 2. Disassembly Proof on Real iOS 16.5 (`20F66`) Binaries

Inspected `/mnt/forge/vlad/hakios/legacy/sysimage/rootfs/usr/libexec/nfcd` and `20F66__iPhone10,3_6/dyld_shared_cache_arm64`:

| Link in Failure Chain | Image & Address | Instruction / Mechanism | Why F46-15 Missed It |
| --- | --- | --- | --- |
| `SetDownloadRequest(1)` call | `libNFC_HAL.dylib` (`0x1f51f0968` `_NFHardwareGPIOSetDownloadRequest` -> `0x1f51e8e08`, `bl` at `0x1f51e8e6c`) | `bl 0x1fa82bf6c` (shared-cache branch island: `adrp x16; add x16, #184; br x16` -> `IOKit!_IOConnectCallScalarMethod` @ `0x18e5390b8`) | Both `libNFC_HAL` and `IOKit` are in `dyld_shared_cache_arm64`; `dyld4` `__DATA,__interpose` only rebinds non-cached GOT/stubs, never intra-cache `__TEXT` branches. `nf_dl_gate.dl_refusals_total` stayed `0`. |
| Fatal `exit(1)` after refusal | `libNFC_HAL.dylib` (`0x1f51fa900` `_phOsalNfc_RaiseExceptionWithDescription`, at `0x1f51faa6c..0x1f51faa70`) | `bl _NFSimulateCrash`; `mov w0, #1`; `bl 0x1fa82c22c` (shared-cache branch island -> `libsystem_c!_exit` @ `0x18dc443cc`) | Direct intra-shared-cache branch island completely bypassed `inject_nfcrestore.m`'s `__DATA,__interpose` of `exit`. (Same pattern in `libPN548_API.dylib` @ `0x1f13f1bf0`.) |
| `atexit()` execution guarantee | `libsystem_c.dylib` (`0x18dc443cc` `_exit`) | `0x18dc443e4: bl __cxa_finalize` -> runs every registered `atexit()` handler **before** `0x18dc443fc: bl libsystem_kernel!__exit` | Any `atexit()` handler registered by `libnfcrestore.dylib` **is guaranteed to execute** even for intra-shared-cache `exit(1)` calls! |
| `nfcd` driver open entry | `nfcd` (`0x10013484c` `-[NFDriverWrapper openSession:error:]`, encoding `"Q32@0:8@16^@24"`) | Calls `_NFDriverOpen` (`0x100134fb8`) and `_NFDriverLoadStack` (`0x1001359d8`); on failure calls `_NFDriverClose` (`0x100135504`) and returns `2` | Standalone main executable ObjC method — 100% swizzlable via `class_copyMethodList` + `method_setImplementation` with zero extra link flags. |
| `nfcd` signal handling | `nfcd` `main()` (`0x100147418`) | Calls `signal(SIGTERM, SIG_IGN)` and uses a `dispatch_source` | Parking loop re-arms `signal(SIGTERM, nf_on_sigterm)` and `signal(SIGINT, nf_on_sigterm)` so `launchd` stop/shutdown exits cleanly with `_exit(0)`. |

### 3. Multi-Layer Zero-Respawn Fix (`inject_nfcrestore.m` + `vayu_i16_f47_05_logic.h`)

All gated behind `vayu_nfc_nodl_loop=1` (default `0` = exact legacy behavior; last-wins boot-arg parsing):

1. **ObjC Swizzle on `-[NFDriverWrapper openSession:error:]`** (`"Q32@0:8@16^@24"`): tracks re-entrant `open_depth` while `NFDriverOpen`/`NFDriverLoadStack` is executing and records `open_failures` + `last_open_failure_us` if it returns non-zero. Lock is released before calling original IMP so `atexit()` on the same thread cannot deadlock.
2. **`__DATA,__interpose` (4 pairs = 64 B):** interposes `IOConnectCallScalarMethod`, `IOConnectCallMethod`, `exit`, and `_exit`. Clean `exit(0)`/`_exit(0)` marks `clean_exit_requested = true` and passes straight through.
3. **`atexit(nf_on_atexit_park)` catch-all:** catches direct intra-shared-cache `libsystem_c!_exit(1)` from `libNFC_HAL` / `libPN548_API` when `open_depth > 0`, `open_failures > 0` (within 10 s), or `dl_refusals > 0` (within 10 s), unless `SIGTERM` or `clean_exit_requested` was seen. Parks cleanly via `sleep(3600)` with `SIGTERM`/`SIGINT` re-armed to call `_exit(0)` -> **0 respawns**.
4. **Hard Hardware Safety Invariant:** `MiniAppleStockholm.cpp` is untouched; `SetDownloadRequest(1)` is ALWAYS refused with `kIOReturnNotPermitted`; `vayu_f47_05_nfcd_pn553_dl_allowed()` unconditionally returns `false`. PN553 `DWL_REQ` is never raised.

---

## Part B: Camera Flash Pre-Capture Settle & Real EXIF (`R46-06 P1`)

### 1. Flash Pre-Capture Settle (`camera_device.c`, opt-in `vayu_cam_flash_settle=1`, default `0`)

- Added stream fields `cam_flash_settle`, `flash_armed_at`, `flash_settle_frames` (parsed via `vayu_f47_05_cam_flash_settle_enabled()` in both `load_fast()` and `stream_create()`, defaulting to `false`).
- In `StillImageCaptureNow`: when `torch_flash_set(dst, 500, 500)` succeeds, records `dst->flash_armed_at = now_ms()`, `dst->flash_settle_frames = 0`.
- In the worker loop (before `hdr_add()` and `deliver()`): when `vayu_cam_flash_settle=1` and `s->flash_active`, skips pre-flash frames via `vayu_f47_05_flash_settle_should_skip()` until:
  - `(now_ms - flash_armed_at) >= 120 ms` **AND** `flash_settle_frames >= 2`, **OR**
  - safety timeout `(now_ms - flash_armed_at) >= 400 ms` (strictly `< 500 ms` PM8150L hold cap so the LED is still lit at capture time).
- Right after still capture (or worker exit), clears `flash_active`, `flash_off_at`, `flash_armed_at`, `flash_settle_frames` and calls `torch_flash_set(s, 0, 0)` to turn the flash OFF cleanly.

### 2. Real EXIF `Orientation` (`0x0112`) & `Flash` (`0x9209`) (`camera_device.c`, `camera_isp.h`, `camera_isp.c`)

- Persists stream `DeviceOrientation` in `stream_set_property()` and returns it in `stream_copy_property()` (and propagates from source stream to routed `dst` in `StillImageCaptureNow` for DualWide `vayu_cam_05x=1`).
- Snapshots `j->device_orientation = s->device_orientation` and `j->flash_fired = s->flash_active` inside `still_capture()` (covers both single stills and HDR/merged stills) before `flash_active` is cleared.
- Extends `struct isp_exif` in `camera_isp.h` with `uint16_t orientation` and `bool flash_fired` (zero-initialized legacy callers safely default to `Orientation=1` and `Flash=0x0010`).
- Maps `DeviceOrientation` -> EXIF IFD0 `0x0112`: `1`/`90` -> `6` (90° CW Portrait), `2`/`270` -> `8` (270° CW PortraitUpsideDown), `3`/`0` -> `1` (LandscapeLeft), `4`/`180` -> `3` (LandscapeRight), other/unset -> `1`.
- Emits Exif IFD `0x9209` `Flash` (`EXIF_SHORT`, count `1`, `0x0019` fired / `0x0010` off) strictly between `0x9000` (`ExifVersion`) and `0x920A` (`FocalLength`) (ascending TIFF tag order), expanding `exif[12]` -> `exif[13]` and `data_at = exif_at + 2 + 13 * 12 + 4`.

---

## Deliverables

All deliverables live strictly in `/home/vlad/brawl2/f47-work/f47_05_i16_nfcd_cam_exif/`:

1. [vayu_i16_f47_05_logic.h](file:///home/vlad/brawl2/f47-work/f47_05_i16_nfcd_cam_exif/vayu_i16_f47_05_logic.h) — Pure freestanding C11/C++17 logic header (boot-arg parser, `nfcd` zero-respawn state machine, PN553 DL safety invariant, flash settle gate, EXIF orientation/flash mappers).
2. [apply_f47_05_i16_nfcd_cam.py](file:///home/vlad/brawl2/f47-work/f47_05_i16_nfcd_cam.py) — 2-pass idempotent, brace-checked patcher for `inject_nfcrestore.m`, `camera_isp.h`, `camera_isp.c`, `camera_device.c`.
3. [test_f47_05.c](file:///home/vlad/brawl2/f47-work/f47_05_i16_nfcd_cam_exif/test_f47_05.c) — Host unit test suite (180 assertions covering boot-arg parsing, `nfcd` intra-cache `atexit`/openSession/interpose/SIGTERM/clean-exit paths, flash settle timing/timeout/default-off, and binary TIFF/EXIF APP1 tag order & values).
4. [REPORT.md](file:///home/vlad/brawl2/f47-work/f47_05_i16_nfcd_cam_exif/REPORT.md) — This report.

---

## Verification Summary (Ephemeral `/tmp` Only — Zero Live Tree Mutations)

| Check | Result |
| --- | --- |
| GCC (`-std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -fsanitize=address,undefined`) `test_f47_05.c` | **PASS** (180/180 assertions) |
| Clang (`-std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -fsanitize=address,undefined`) `test_f47_05.c` | **PASS** (180/180 assertions) |
| Freestanding header syntax (`gcc -std=c11 -ffreestanding`, `clang -std=c11 -ffreestanding`, `clang++ -std=c++17 -ffreestanding`, `-Werror -Wpedantic -Wshadow -Wconversion`) | **PASS** (0 warnings) |
| `apply_f47_05_i16_nfcd_cam.py` `--dry-run`, Pass 1, `--check`, Pass 2 + `sha256sum -c` + brace checks | **PASS** (0-byte diff on Pass 2 across all 4 files) |
| iOS 16.5 ARM64 `xnu-clang -O2 -Wall -Wextra -Werror -Wl,-adhoc_codesign` -> `libnfcrestore.dylib` (68 KiB) | **PASS** (`12/12` `pack_ios_userland.macho_check()`, `CS_ADHOC 0x20002`, 17/17 page hashes, 64-byte `__DATA,__interpose` for `IOConnectCallScalarMethod`, `IOConnectCallMethod`, `exit`, `_exit`, plus `_atexit` lazy-bind & `openSession:error:`) |
| iOS 16.5 ARM64 `xnu-clang -O2 -Wl,-adhoc_codesign` -> `libhakios.media.dylib` (372 KiB, 7 camera sources) | **PASS** (`12/12` `pack_ios_userland.macho_check()`, `CS_ADHOC 0x20002`, 93/93 page hashes, `vayu_cam_flash_settle` + `DeviceOrientation` + ascending EXIF `0x9000 < 0x9209 < 0x920A` verified) |
| Read-only & cleanup check | **PASS** (all `/tmp/f47_05_*` removed via `trap`; live `build:/mnt/rb3/hakios-spill/i16-f12/` timestamps untouched) |

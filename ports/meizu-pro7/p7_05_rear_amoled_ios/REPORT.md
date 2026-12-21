# P7-05 Engineering Report — Meizu PRO 7 Rear 1.91" AMOLED (`RM67162`) Native iOS 16.5 Userland Daemon & SpringBoard/Camera/Notification Integration

## 1. Architecture Overview

Task P7-05 delivers the complete native iOS 16.5 userland stack driving the Meizu PRO 7 (`MT6757CD` / `pro7s`, ARMv8.0-A) rear 1.91" `240×536` RGB565 AMOLED sub-display (`RM67162` on `DSI1`), bridging Wave-1 kernel drivers to iOS 16.5 system services with zero heap allocation in the render path and zero main-thread blocking in `SpringBoard` or `Camera.app`.

### Dataflow & System Integration

```
  SpringBoard (BBServer / NCNotificationDispatcher / SBLockScreenManager /
               MediaRemote / TUCallCenter / apphangd)
  Camera.app  (CAMViewfinderViewController)
       │
       │  libmeizu_rear_inject.dylib (non-blocking AF_UNIX SOCK_DGRAM, QOS_CLASS_UTILITY)
       ▼
  /var/run/meizu-rear.sock  ──┐
  /dev/meizu-rear-touch     ──┼──► meizu_rear_iosd (LaunchDaemon: com.meizu.reard)
  /dev/meizu-sensors        ──┤       │  • 5-Mode AA RGB565 UI engine (meizu_rear_ui_logic.h)
  /var/run/meizu-rear-selfie.shm      │  • FocalTech gesture FSM + pocket/palm rejection
                              │       │  • Flip-to-wake accel + proximity guard
                              │       │  • Burn-in ±4×6 px orbit + APL limiter + 15s dim / 45s sleep
                              │       ▼
                              │   /dev/meizu-rear-fb (OVL1 -> RDMA1 -> DSI1 RM67162, 240×536 RGB565)
                              │
                              └──► Outbound Darwin notifications (notify_post) + /var/run/meizu-rear-actions.sock
                                   • com.meizu.rear.call.answer / .decline  -> TUCallCenter / apphangd
                                   • com.meizu.rear.camera.shutter          -> Camera.app capture
                                   • com.meizu.rear.media.prev / .toggle / .next -> MediaRemote
                                   • com.meizu.rear.notif.dismiss           -> SpringBoard
```

### Kernel ABI Alignment (Wave-1)

- **Display (`/dev/meizu-rear-fb`)**: Exact binary match to `mz04_display_rear_amoled/mtk_meizu_display_logic.h` & `mtk_pro7_rear_amoled.c` (`240×536` = `128,640` px = `257,280` B RGB565, `MEIZU_REAR_IOC_INFO` [72 B], `MEIZU_REAR_IOC_BLIT_RGB565` [24 B], `MEIZU_REAR_IOC_BLIT_BGRA8888`, `MEIZU_REAR_IOC_SET_BRIGHTNESS`, `MEIZU_REAR_IOC_SET_POWER`, `MEIZU_REAR_IOC_DRAW_STANDBY`).
- **Touch (`/dev/meizu-rear-touch`)**: Exact 24-byte `mz07_rear_touch_event_t` layout and `MZ07_REAR_EVT_*` codes (`TOUCH_DOWN=1`, `TOUCH_MOVE=2`, `TOUCH_UP=3`, `DOUBLE_TAP=10` from FocalTech `0xD3`, `SWIPE_LEFT/RIGHT/UP/DOWN=11..14`) matching `mz07_i2c_touch_mback_pwrap/mtk_meizu_touch.c`, supporting both normalized (`0..65535`) and raw (`0..239 × 0..535`) coordinates.
- **Sensors (`/dev/meizu-sensors`)**: Optional `meizu_rear_sensor_sample_t` (`magic="MZS1"`) carrying milli-g 3-axis accelerometer and proximity flags for sustained face-up → face-down flip-to-wake with pocket suppression.
- **Graceful Degradation**: If `/dev/meizu-rear-fb`, `/dev/meizu-rear-touch`, or `/dev/meizu-sensors` is not yet enabled on boot, `meizu_rear_iosd` logs once and continues running cleanly without crashing or busy-spinning. Boot-arg `meizu_rear_iosd=0` exits cleanly with status `0` so `launchd` (`KeepAlive.SuccessfulExit=false`) does not respawn it.

---

## 2. Deliverables (`/home/vlad/brawl2/meizu-pro7-work/p7_05_rear_amoled_ios/`)

1. **`meizu_rear_ui_logic.h`** — Pure freestanding C11 header (zero libc / zero libm / zero heap allocation) implementing:
   - Anti-aliased RGB565 SDF primitives (`meizu_ui_draw_aa_rounded_rect`, `meizu_ui_draw_aa_circle`, `meizu_ui_draw_aa_ring`, integer `isqrt` & clockwise `atan2` approximation, alpha blending `meizu_ui_blend565`).
   - All **5 native iOS UI modes**:
     1. **`MEIZU_UI_MODE_STANDBY`**: iOS StandBy bold rounded-block stacked clock (`HH`/`MM`), date, animated AA circular **battery ring** + charging lightning bolt, 4-bar cellular + 3-arc Wi-Fi status icons, unread badge pill, `±4×6 px` burn-in pixel-shift orbit, APL limiter (`>140` caps brightness at `180`), and `15 s` ambient dim (`bl=20`) → `45 s` sleep (`POWER_OFF`).
     2. **`MEIZU_UI_MODE_NOTIFICATION`**: Dynamic Island pill with app badge circle & color + AA notification card (title, 4-line wrapped preview, timestamp) pushed via `/var/run/meizu-rear.sock`; swipe left/right dismisses.
     3. **`MEIZU_UI_MODE_INCOMING_CALL`**: Dynamic Island call status pill, caller avatar/label/subtitle, and pulsing green **Answer** & red **Decline/End** buttons aligned with canonical touch hitboxes (`MEIZU_UI_CALL_ANSWER_*` / `MEIZU_UI_CALL_DECLINE_*`).
     4. **`MEIZU_UI_MODE_SELFIE_VIEWFINDER`**: Zero-allocation fixed-point 16.16 DDA mirrored `NV12` (BT.601) and `RGB888` aspect-cropped downscalers (`2016×1508` / `1920×1080` → `240×536` / `224×372`), centered `3-2-1` countdown overlay, white flash feedback, and tap-anywhere shutter trigger.
     5. **`MEIZU_UI_MODE_NOW_PLAYING`**: Dynamic Island animated audio-wave pill, album-art accent card, track title/artist, AA progress bar with `mm:ss` timestamps, and fixed Prev / Play-Pause / Next touch zones.
   - Full **FocalTech gesture recognizer** (`meizu_rear_gesture_fsm_t`): single-tap, software + `0xD3` hardware double-tap wake, horizontal swipe-to-dismiss, vertical swipe mode cycling (`StandBy ↔ Now Playing ↔ Selfie`), and **accidental pocket/palm rejection** (proximity guard, `≥3` simultaneous finger latch, wide 2-finger palm span rejection).
   - Validated binary `AF_UNIX` `SOCK_DGRAM` IPC framing (`meizu_rear_ipc_msg_t`, magic `"MZR5"`, version `1`, strict length & NUL-termination enforcement).
2. **`meizu_rear_iosd.c`** — Native iOS 16.5 LaunchDaemon (`poll()` loop across IPC socket, rear touch, sensors; static 4 KiB-aligned ping-pong `2×240×536` RGB565 buffers; `mmap` selfie frame ring `/var/run/meizu-rear-selfie.shm`; HakiOS sysctl fallback; Darwin `notify_post` + action socket bridge; host `--dry-run --frames N --mode M --dump-ppm` smoke mode).
3. **`libmeizu_rear_inject.m`** — Lean iOS 16.5 Objective-C ARC dylib (`/redwood/lib/libmeizu_rear_inject.dylib`) for `SpringBoard` (`SBLockScreenManager`, `BBServer`, `NCNotificationDispatcher`, `MediaRemote` via `dlopen`, `TUCallCenter`) and `Camera.app` (`CAMViewfinderViewController`), dispatching all IPC over non-blocking `SOCK_DGRAM` (`O_NONBLOCK` + `SO_NOSIGPIPE`) on a `QOS_CLASS_UTILITY` serial queue.
4. **`com.meizu.reard.plist`** — Validated iOS 16.5 LaunchDaemon XML plist (`Label=com.meizu.reard`, `/redwood/bin/meizu_rear_iosd`, `RunAtLoad=true`, `KeepAlive.SuccessfulExit=false`, zero `DYLD_INSERT_LIBRARIES`).
5. **`build_p7_05_ios.sh`** — Self-contained build, ARMv8.0-A Mach-O instruction audit, plist validation, and host GCC/Clang ASan+UBSan verification script executing cleanly inside `mktemp -d /mnt/rb3/hakios-spill/p7_05.XXXXXX` (`trap 'rm -rf "$TD"' EXIT`).
6. **`test_p7_05_rear_ui.c`** — Comprehensive host C11 ASan+UBSan test suite (`133` assertions).

---

## 3. Real iOS 16.5 `arm64` Mach-O Build & ARMv8.0-A Instruction Audit

Executed on `remeizu-build-base` inside an ephemeral `mktemp -d /mnt/rb3/hakios-spill/p7_05.XXXXXX` sandbox (zero live tree mutations) using `xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 -mno-outline-atomics -O2 -Wl,-adhoc_codesign` and audited with `/home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/build_meizu_ios16_rootfs.py --target pro7s --strict-hints --objdump`:

| Artifact | Mach-O Type & Flags | File Size | Exec Size | Linked Libraries | ARMv8.0-A Traps (LSE/PAN/PAC/FP16/DotProd/RCPC) | HINT NOPs (`--strict-hints`) | Status |
|---|---|---:|---:|---|---:|---:|---|
| `bin/meizu_rear_iosd` | `MH_MAGIC_64` `ARM64` `EXECUTE` (`NOUNDEFS DYLDLINK TWOLEVEL PIE`) | `85,580 B` | `23,772 B` | `/usr/lib/libSystem.B.dylib` | **0** | **0** | **PASS (clean ARMv8.0-A)** |
| `lib/libmeizu_rear_inject.dylib` | `MH_MAGIC_64` `ARM64` `DYLIB` (`install_name=/redwood/lib/libmeizu_rear_inject.dylib`) | `71,559 B` | `9,676 B` | `Foundation`, `CoreFoundation`, `libobjc.A.dylib`, `libSystem.B.dylib` | **0** | **0** | **PASS (clean ARMv8.0-A)** |

---

## 4. Verification & Test Counts

All tests compiled with `-std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -fno-omit-frame-pointer` and executed with ASLR disabled (`setarch x86_64 -R`):

| Check | Toolchain / Verifier | Result |
|---|---|---|
| `com.meizu.reard.plist` XML schema & key assertions | Python 3 `plistlib` | **PASS** (`Label=com.meizu.reard`, no `DYLD_INSERT_LIBRARIES`) |
| `meizu_rear_iosd` + `libmeizu_rear_inject.dylib` iOS 16.5 `arm64` build | `xnu-clang` + `iPhoneOS16.5.sdk` | **2/2 PASS** (`0` warnings/errors) |
| ARMv8.0-A instruction safety audit (`--strict-hints --objdump`) | `build_meizu_ios16_rootfs.py` | **2/2 PASS** (`trap_count=0`, `hint_count=0`) |
| `test_p7_05_rear_ui.c` (ABI, AA RGB565, 5 modes, `2016×1508` NV12 + `1920×1080` RGB888 mirrored selfie, gestures/palm-reject, burn-in PM, flip-to-wake, live `AF_UNIX` `SOCK_DGRAM` loopback) | GCC 11.4 ASan+UBSan (`setarch x86_64 -R`) | **133 passed, 0 failed** |
| `test_p7_05_rear_ui.c` (same full suite) | Clang 14.0 ASan+UBSan (`setarch x86_64 -R`) | **133 passed, 0 failed** |
| `meizu_rear_iosd.c --dry-run --frames 50 --dump-ppm` across all 5 modes (`0..4`) | GCC 11.4 ASan+UBSan (`setarch x86_64 -R`) | **5/5 modes PASS** (`250` frames rendered; modes 0/1/4 dim→sleep at `45 s`, modes 2/3 stay awake) |
| `meizu_rear_iosd.c --dry-run --frames 50 --dump-ppm` across all 5 modes (`0..4`) | Clang 14.0 ASan+UBSan (`setarch x86_64 -R`) | **5/5 modes PASS** (`250` frames rendered) |

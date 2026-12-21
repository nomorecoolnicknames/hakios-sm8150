# Round F45 — F45-04 Report: macOS 13.4 `mac13_cam_photo` CLI, `HakiosCamera.plugin` (CMIO DAL) & `init` Overlay Audit & Fixes

**Deliverable directory:** `/home/vlad/brawl2/f45-work/f45_04_mac13_camera/`  
**Constraints verified:** Zero DualSense/gamepad code, zero secrets, zero phone/adb/fastboot touches, zero subagents/Codex, zero edits to `build` live trees (all verification run inside `/tmp/f45_04_verify/` and cleaned up).

---

## 1. Root-Cause Audit Findings

### 1.1 `mac13_cam_photo` CLI (`f43_10_mac_cmio_and_bench/mac13_cam_photo.c`)
When `sweetd` ran `/redwood/bin/mac13_cam_photo --sensor 0 --flash 1 --out /tmp/mac13_f44b_flash.jpg` on `mac13-f44b`, **four distinct bugs** were found:

1. **Rejected `--sensor 0` (`rc=2`) and missing named aliases:** `parse_sensor_arg()` only accepted `1|rear|wide|imx582`, `2|front|s5k3t2`, `3|uw|0.5x|ov8856` — rejecting `--sensor 0` (0-based rear camera index) and `ultrawide`, `ultra`, `back`, `main`, `1x`, `selfie`, as well as `--opt=val` syntax.
2. **Missing `--flash` flag (`rc=2`):** Only accepted `--torch <0..1000>`; passing `--flash 1` failed with `unknown option '--flash'`.
3. **Wrote raw binary PPM (`P6`) into `.jpg` files:** Had no JPEG encoder at all — `--out /tmp/mac13_f44b_flash.jpg` would have written uncompressed `P6\n...` PPM bytes under a `.jpg` filename.
4. **Silent black-frame risk & MIPI RAW10 stride over-read:**
   - Accepted dead/all-black frames (`raw_mean == 0`, `max_y == 0`) with exit `0` instead of retrying and failing loudly.
   - `mac13_raw10_min_stride(w) = (w * 5 + 3) / 4` under-estimated stride by 1 byte when `w % 4 == 2` (e.g. `w = 6` -> `8` instead of `10`), causing a 1-byte OOB read at `src[off + 4]`.
   - Did not verify `last_hdr.sensor == sensor` or dynamically resize `buf` if actual frame stride exceeded probe.

### 1.2 `HakiosCamera.plugin` (`f43_10_mac_cmio_and_bench/vayu_mac_cmio_bridge.c` + `build_f43_10_mac_cmio.sh`)
Auditing the F43-10 plugin binary and source against the real macOS 13.3 SDK (`CoreMediaIO.framework/Headers/CMIOHardware*.h`) uncovered **eight showstopping defects**:

1. **CRITICAL — Wrong `kCMIOHardwarePlugInInterfaceID` UUID:** F43-10's fallback stub defined `454E8F9C-E71C-4E8F-98B8-1B8CD09E4A10`, whereas Apple's real macOS 13.4 SDK (`CMIOHardwarePlugIn.h:82`) requires **`B89DFABA-93BF-11D8-8EA6-000A95AF9C6A`**. CoreMediaIO's `QueryInterface` returned `E_NOINTERFACE` 100% of the time.
2. **CRITICAL — Built against `iPhoneOS16.5.sdk` with missing `CoreMediaIO.framework` link:** `build_f43_10_mac_cmio.sh` missed the real macOS SDK at `/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk`, fell back to `iPhoneOS16.5.sdk` + `-DVAYU_CMIO_STUB_SDK`, emitting iOS framework paths (`/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation` instead of `.../Versions/A/CoreFoundation`) and **zero `LC_LOAD_DYLIB` for `CoreMediaIO.framework`**.
3. **CRITICAL — Streams never published via `CMIOObjectsPublishedAndDied()`:** `InitializeWithObjectID()` created stream objects with `CMIOObjectCreate()` but only published devices (`kCMIOObjectSystemObject`), never calling `CMIOObjectsPublishedAndDied(self, dev_id, 1, &stream_id, 0, NULL)`.
4. **CRITICAL — Missing mandatory CoreMediaIO / AVFoundation properties:** Only 4 device properties and 1 stream property were implemented. Missing `kCMIOStreamPropertyFormatDescription`, `kCMIOStreamPropertyFormatDescriptions` (`CFArrayRef` of `CMVideoFormatDescriptionRef`), `kCMIOStreamPropertyFrameRate`, `kCMIOStreamPropertyFrameRates`, `kCMIOStreamPropertyFrameRateRanges`, `kCMIOStreamPropertyClock`, `kCMIODevicePropertyTransportType`, `DeviceIsAlive`, `ModelUID`, `Manufacturer`, `HogMode`, `DeviceCanBeDefaultDevice`, `DeviceMaster`, `Location`, `PlugInPropertyBundleID`, etc. — without these, `AVCaptureDevice` sees 0 formats and Photo Booth / FaceTime cannot open the camera.
5. **CRITICAL — Missing `420v` (NV12) pixel format & linear-only color:** Only output linear-only `32BGRA` with no gamma/AWB; `Photo Booth`, `FaceTime`, and `VideoToolbox` prefer `kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange` (`'420v'`).
6. **CRITICAL — Stream thread buffer truncation, PTS & queue leaks:** `buf_sz` ignored 16-byte aligned kernel strides (`hdr.stride > min_stride` -> `-ENOBUFS` on every frame), PTS started at `0` instead of host-time clock, full queues were never evicted, queues were not drained on stop, and `cam_fd` stayed open when idle.
7. **CRITICAL — Plugin completely invisible to macOS apps (`/Library/CoreMediaIO/Plug-Ins/DAL/`):** `pack_mac13_f44.py` only staged `HakiosCamera.plugin` at `/redwood/share/HakiosCamera.plugin/`, and `macos_root.h` NEVER bind/union-mounted or symlinked it into `/Library/CoreMediaIO/Plug-Ins/DAL/`!
8. **Missing `com.apple.cmio.registerassistantservice` job when `vayu_mac_cmio=1` & `macos_cam_enable=0`:** In `aqua-final` profile, `/System/Library/LaunchDaemons` is replaced and `com.apple.cmio.registerassistantservice` is absent unless mounted, causing `CMIO_DAL_PlugInManagement.cpp:111 connection invalid`.

### 1.3 `VDCAssistant` / `Photo Booth` / `FaceTime` / TCC Audit
- **`VDCAssistant`:** Does NOT load third-party DAL plugins (it serves Apple's built-in UVC `AppleCamera.plugin` only). Third-party DAL plugins in `/Library/CoreMediaIO/Plug-Ins/DAL/*.plugin` are loaded **in-process** by `CoreMediaIO.framework` inside each client app (`Photo Booth`, `FaceTime`, `QuickTime Player`, `macos_cam_check`), after connecting to `com.apple.cmio.registerassistantservice`.
- **App Sandbox & bundle path:** Using `mount("bindfs", MACOS_DATA "/Library/CoreMediaIO/Plug-Ins/DAL", MNT_RDONLY | MNT_UNION, from)` in `macos_root.h` exposes `HakiosCamera.plugin` as **native in-path vnodes** inside `/Library/CoreMediaIO/Plug-Ins/DAL/`, avoiding Seatbelt symlink-escape denials to `/redwood/share/...`.
- **TCC (`kTCCServiceCamera`):** Never bypassed. Clients request native macOS Camera permission via `AVCaptureDevice` / `tccd` (System Settings → Privacy & Security → Camera). If a strictly sandboxed app denies direct `open("/dev/hakios-camera")` (`EACCES`/`EPERM`), `HakiosCamera.plugin` logs the error cleanly without crashing (and the existing `vayucamd` + `VayuCamDAL.plugin` SHM+IOSurface daemon path behind `macos_cam_enable=1` remains conflict-free: `HakiosCamera.plugin` yields 0 devices whenever `macos_cam_enable=1` unless `vayu_mac_cmio=2`).

---

## 2. Deliverables (`f45-work/f45_04_mac13_camera/`)

| File | Purpose |
|---|---|
| [`mac13_jpeg_enc.h`](file:///home/vlad/brawl2/f45-work/f45_04_mac13_camera/mac13_jpeg_enc.h) | Pure-C11, zero-dependency ITU-T T.81 / JFIF 1.01 Baseline DCT YCbCr 4:4:4 JPEG encoder (`mac13_write_jpeg()`) |
| [`mac13_cam_photo.c`](file:///home/vlad/brawl2/f45-work/f45_04_mac13_camera/mac13_cam_photo.c) | Fixed CLI: accepts numeric (`1`/`2`/`3` + `0` aliased to rear IMX582 `1`) & named (`rear`/`back`/`wide`/`front`/`uw`/`ultrawide`/`0.5x`) sensors, `--flash` & `--torch` with PM8150L readback verification + signal/atexit/alarm auto-OFF, real JFIF `.jpg` & `.ppm` atomic writes, dead/black frame rejection (`rc=3`), fixed RAW10 stride |
| [`vayu_mac_cmio_bridge.c`](file:///home/vlad/brawl2/f45-work/f45_04_mac13_camera/vayu_mac_cmio_bridge.c) | Fixed `HakiosCamera.plugin`: exact Apple `kCMIOHardwarePlugInInterfaceID` (`B89DFABA-...`), linked against real `MacOSX13.3.sdk` `CoreMediaIO.framework`, dual `420v` (NV12 default) + `32BGRA` with AWB + sRGB gamma, full PlugIn/Device/Stream property set, `CMIOStreamClockCreate` + `CMIOSampleBufferCreateForImageBuffer`, publishes devices + streams, 3-sensor enumeration (`1` IMX582, `2` S5K3T2, `3` OV8856), conflict-free yield when `macos_cam_enable=1` |
| [`vayu_mac13_cmio_init_f45_logic.h`](file:///home/vlad/brawl2/f45-work/f45_04_mac13_camera/vayu_mac13_cmio_init_f45_logic.h) | Pure-C11 (`libmini`-compatible, zero `<string.h>` conflict) opt-in boot-arg logic shared by `macos_root.h` and `HakiosCamera.plugin` |
| [`com.apple.cmio.registerassistantservice.plist`](file:///home/vlad/brawl2/f45-work/f45_04_mac13_camera/com.apple.cmio.registerassistantservice.plist) | macOS 13.4 LaunchDaemon plist for `com.apple.cmio.registerassistantservice` (5 Mach services) |
| [`apply_f45_04_mac13_camera.py`](file:///home/vlad/brawl2/f45-work/f45_04_mac13_camera/apply_f45_04_mac13_camera.py) | Brace-checked, 2-pass idempotent patcher for `src/macos_root.h` (adds opt-in `macos_cmio_dal_plugin()` bindfs union mount + legacy symlink fallback + assistant job) and optional `pack_mac13_f44.py` (`redwood/share/cmio-dal/HakiosCamera.plugin/` staging) |
| [`build_f45_04_mac13_camera.sh`](file:///home/vlad/brawl2/f45-work/f45_04_mac13_camera/build_f45_04_mac13_camera.sh) | Host ASan+UBSan test runner + real `MacOSX13.3.sdk` `xnu-clang` arm64 builder with strict Mach-O (`platform macos`, `minos 13.4`, `LC_CODE_SIGNATURE`, `CoreMediaIO.framework/Versions/A/CoreMediaIO`, `_HakiosCameraCMIOFactory`) and `plistlib` checks |
| [`test_f45_04.c`](file:///home/vlad/brawl2/f45-work/f45_04_mac13_camera/test_f45_04.c) | Host C11 ASan+UBSan test suite (`129 PASS, 0 FAIL`) |

---

## 3. Verification Results (`0` FAIL)

| Check | Details | Result |
|---|---|---|
| Host ASan+UBSan C11 (`clang`) | `test_f45_04.c` + standalone `mac13_cam_photo` (`-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined`) | **`129 PASS, 0 FAIL`** |
| Host ASan+UBSan C11 (`gcc`) | `test_f45_04.c` + standalone `mac13_cam_photo` (`-std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined`) | **`129 PASS, 0 FAIL`** |
| Real JPEG validation | `file` (`JPEG image data, JFIF standard 1.01, baseline, precision 8, 32x16, components 3`) + strict ITU-T T.81 full Huffman+IDCT pixel decoder (`left=[230,10,10]`, `right=[10,10,230]`) | **PASS (exact RGB roundtrip)** |
| CLI `--sensor 0 --flash 1 --out ...` check | Verified `--sensor 0` aliases cleanly to rear IMX582 (sensor `1`), `--flash 1` requests torch=`1000` (exits `1` on missing device, NOT `2`!) | **PASS** |
| Real macOS 13.4 arm64 cross-compile | `xnu-clang` + `/mnt/forge/vlad/hakios/w0/b-m/sdk/MacOSX13.3.sdk`: `mac13_cam_photo` (`85 KB`) + `HakiosCamera.plugin` (`71 KB` `MH_BUNDLE`) | **PASS (`platform macos`, `minos 13.4`, `LC_CODE_SIGNATURE`, `CoreMediaIO.framework/Versions/A/CoreMediaIO`, `_HakiosCameraCMIOFactory`)** |
| `plistlib` validation | `HakiosCamera.plugin/Contents/Info.plist` + `com.apple.cmio.registerassistantservice.plist` | **PASS** |
| `apply_f45_04_mac13_camera.py` + `init.c` compile | 2-pass idempotency + brace check on `macos_root.h` (+4 266 B) and `pack_mac13_f44.py` (+639 B); compiled `init.c` (`libmini`, `arm64-apple-macos13.4`) BOTH standalone AND stacked after `f44_07` | **PASS (`0 warnings, 0 errors`, `116 KB` `init_test.o`)** |

---

## 4. Integration Steps for Next `mac13-f45` Build

1. Build macOS 13.4 arm64 binaries on `build`:
   ```bash
   /path/to/f45_04_mac13_camera/build_f45_04_mac13_camera.sh --macos
   ```
2. Patch `f10-mac/ul/userland/src/macos_root.h` (and rebuild `sbin/launchd` / `init.c`):
   ```bash
   python3 /path/to/f45_04_mac13_camera/apply_f45_04_mac13_camera.py --userland-tree /mnt/rb3/hakios-spill/f10-mac/ul/userland
   ```
3. Patch `pack_mac13_f44.py` (or pass `--cam-photo out/mac13_cam_photo --camera-plugin out/HakiosCamera.plugin` after staging `com.apple.cmio.registerassistantservice.plist` alongside `HakiosCamera.plugin`):
   - `mac13_f44_cmdline.txt` already carries `torch=3 vayu_torch_fix=1 vayu_camera=6 vayu_camera_xnu_tlmm=1 vayu_cam_pins=1 vayu_cam_uw=1 vayu_cam_uw_pin=1 vayu_mac_cmio=1`.
   - On live boot, `sweetd` can run `/redwood/bin/mac13_cam_photo --sensor 0 --flash 1 --out /tmp/mac13_f45_flash.jpg` (or `--sensor rear|front|ultrawide`) and get real JFIF `.jpg` photos, while macOS apps see `/Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin` with all 3 sensors (`420v` NV12 + `32BGRA`).

# Round F45-07 Report — End-to-End SM8150 Venus Hardware VideoToolbox & `vayu_screenrec` Integration (iOS 27)

**Target:** POCO X3 Pro (`vayu`, SM8150-AC), iOS 27 (`XNU-12377`, `arm64e -fno-ptrauth-returns`, `pac_ret=0`)  
**Deliverables:** `/home/vlad/brawl2/f45-work/f45_07_venus_vt_e2e/`  
**Safety Policy:** Strictly opt-in (`vayu_venus_vt=2`, default OFF), automatic clean SW fallback (`VCPHEVC` / `H264SW`) whenever `/dev/vayu-venus` is absent/busy/faulted or `vayu_venus_vt < 2`, ZERO live-tree mutations, ZERO phone/adb/fastboot touches, ZERO DualSense/gamepad code, ZERO secrets.

---

## 1. End-to-End Gap Audit (`vayu_venus_ioctl.h` / `vayu_venus.c` / `venus_vt_ctl.c` / `libhakios_venus_vt.m` / `vayu_screenrec.m`)

Struct packing & ioctl ABI audit confirmed exact LP64/ILP32 natural alignment with zero implicit padding (`vayu_venus_caps=128B`, `vayu_venus_session_cfg=64B`, `vayu_venus_frame=80B` with 8B-aligned `pts_us@16`, `in_ptr@24`, `out_ptr@40`, `vayu_venus_session_ctl=16B`, ioctl codes `0x40805601..0x20005606`). Eight concrete end-to-end integration gaps were identified and fixed:

| # | Component | Exact Gap Found | F45-07 Clean Fix |
|---|---|---|---|
| **1** | `vayu_venus_ioctl.h` + `vayu_venus.c` | **Portrait resolution rejected with `EINVAL`:** `GET_CAPS` and `vt_session_open_locked()` capped `max_height = 1080u` (and `VAYU_VENUS_MAX_HEIGHT = 2160u`), rejecting EVERY POCO X3 Pro portrait session (`vayu_screenrec` `540x1200` and `replayd` `1080x1920` / `1080x2400`)! | Lifted `VAYU_VENUS_MAX_HEIGHT` to `2400u` (zero struct size/offset change) and kernel Phase-1 cap to `1920x2400` with pixel budget `<= 1080*2400` (`2.59 MP`, ~3.89 MB NV12), unlocking `540x1200`, `720x1600`, `1080x1920`, `1080x2400`, `1280x720`, and `1920x1080`. |
| **2** | `vayu_venus.c` (`vt_process_frame_locked`) | **Multi-frame FTB priming & buffer ownership bug:** Only queued `g_output[0]` per frame instead of priming all `g_output[0..g_output_n-1]` (stalling Venus firmware expecting `count_actual` FTBs) and blindly re-queued `g_output[0]` even if firmware returned `g_output[k]`. | Added `g_vt_out_primed` + `g_vt_requeue_idx`: primes all `g_output[]` buffers once on first frame (and re-primes after `FLUSH`/`SESSION_OPEN`/`SESSION_CLOSE`/`RESET`), then re-queues strictly the exact returned `FBD` slot (zero firmware double-ownership). |
| **3** | `vayu_venus.c` (`vt_process_frame_locked` & `GET_CAPS`) | **Stale `f->flags` output leak & unsynchronized `GET_CAPS` counters:** Input `VAYU_VENUS_FRAME_KEYFRAME` stayed set in `f->flags` on output even if firmware emitted a non-IDR frame; `GET_CAPS` read `g_vt_session_active`/`g_vt_smmu_fault_cnt` non-atomically. | Captures `in_flags = f->flags` and clears `f->flags = 0u` before setting output flags (`KEYFRAME`/`CSD`/`PORT_RECFG`); uses `__atomic_load_n`/`__atomic_store_n` for `active_sessions` and `smmu_faults`. |
| **4** | `venus_vt_ctl.c` | **No ES/MP4 output, weak header check, no multi-session test, `out_cap` mismatch:** Discarded encoded bitstreams, printed `PASS` even with 0 VPS/SPS/PPS/IDR, lacked `O_CLOEXEC`, and inflated `out_cap` to `2 MiB` on `f40` copy. | Upgraded `venus_vt_ctl.c` with exact `out_cap`, `O_CLOEXEC`, `--out-es PATH` (raw `.h265`/`.h264`), `--out-mp4 PATH` (pure-C11 `hvcC`/`avcC` builder + `vayu_mp4_mux.h` + `vayu_mp4_validate_boxes_ex()` self-check), strict VPS/SPS/PPS/IDR/VCL enforcement, `--sessions N` reuse loop, and `--flush`. |
| **5** | `libhakios_venus_vt.m` (`f44_09`) | **BGRA pixel buffers rejected (`-12914`):** `venus_nv12_lock()` rejected `kCVPixelFormatType_32BGRA` (used by `vayu_screenrec` & `AVAssetWriter`) with `kVTPixelTransferNotSupportedErr`. | Added bounds-checked BT.601 `venus_e2e_bgra_to_nv12()` converter + `venus_pxbuf_to_nv12()` supporting both `'420v'`/`'420f'` NV12 (IOSurface preferred) and `32BGRA` transparently. |
| **6** | `libhakios_venus_vt.m` (`f44_09`) | **Parameter sets leaked into `'hvc1'`/`'avc1'` sample payloads + CSD-only packet bug:** `venus_conv_annexb_to_avcc()` copied VPS/SPS/PPS/AUD NALs into `CMSampleBuffer` data (violating ISO 14496-15 `'hvc1'`/`'avc1'`) and emitted broken samples on CSD-only frames. | Switched to `venus_e2e_annexb_to_avcc_vcl()` stripping VPS/SPS/PPS/AUD into `CMVideoFormatDescription` only, and handling CSD-only packets cleanly (`*out_sbuf = NULL, return noErr`). |
| **7** | `libhakios_venus_vt.m` (`f44_09`) | **Dropped `CMTime duration`, fake HW registration at `mode=1`, mutex races & extra probe fd:** `venus_vt_encode_frame` discarded `duration` & re-quantized `pts`; `hakios_venus_vt_init()` registered Venus HW at `vayu_venus_vt=1`; `venus_cm_copy_property()` and `encoder_create()` read shared fields unlocked; `create_cm_encoder()` opened a second probe fd. | Added `hakios_venus_vt_encode_pixelbuffer_timed()` preserving exact caller `CMTime` PTS & duration; gated HW registration strictly on `vayu_venus_e2e_should_register_hw(vt_mode >= 2 && hw_ok)`; added proper mutex snapshots in `copy_property`/`encoder_create` and eliminated the redundant probe fd. |
| **8** | `vayu_screenrec.m` | **`vtraw` hardcoded `EnableHardwareAcceleratedVideoEncoder=@NO`:** Could never exercise Venus HW `VTCompressionSession` on-device. | Added `vayu_screenrec vthw [--hevc|--h264] [--nv12|--bgra] [--width W] [--height H] [--frames N] [out.mp4]` requesting `EnableHardwareAcceleratedVideoEncoder=@YES` with `RequireHardwareAcceleratedVideoEncoder=@NO` (clean SW fallback), logging `UsingHardwareAcceleratedVideoEncoder`, `NotSync` IDR/P counts, and verifying MP4 atoms. |

---

## 2. Deliverables

| File | Purpose |
|---|---|
| [vayu_venus_vt_e2e.h](file:///home/vlad/brawl2/f45-work/f45_07_venus_vt_e2e/vayu_venus_vt_e2e.h) | Pure C11/C++17 shared E2E helpers: ABI `_Static_assert`s, portrait+landscape dim policy, strict `mode >= 2` HW registration gate, FTB multi-buffer ring tracker, `CMTime` PTS/duration planner, BT.601 `32BGRA -> NV12`, VCL-only Annex-B -> AVCC/HVCC converter, and ISO 14496-15 `avcC`/`hvcC` record builders. |
| [apply_f45_07_venus_vt_e2e.py](file:///home/vlad/brawl2/f45-work/f45_07_venus_vt_e2e/apply_f45_07_venus_vt_e2e.py) | Brace-checked, 2-pass idempotent patcher for `vayu_venus_ioctl.h`, `vayu_venus.c`, `venus_vt_ctl.c`, `libhakios_venus_vt.m` (post-F44-09), and `vayu_screenrec.m` (`--self-test` verified on temp copies of all 5 real repo files). |
| [test_f45_07_vt_e2e.c](file:///home/vlad/brawl2/f45-work/f45_07_venus_vt_e2e/test_f45_07_vt_e2e.c) | Host C11 ASan + UBSan E2E test suite (`12,074` checks + `5,000` randomized fuzz iterations) covering ABI, portrait/landscape, `BGRA->NV12`, FTB tracker, mock `/dev/vayu-venus` HEVC & H.264 ES+MP4 mux & recursive atom validation, CSD-only packets, 5x multi-session reuse with zero fd leaks, and `EBUSY`/`ETIMEDOUT`/`ENODEV` SW fallbacks. |
| [build_f45_07_i27.sh](file:///home/vlad/brawl2/f45-work/f45_07_venus_vt_e2e/build_f45_07_i27.sh) | `macbuild` `arm64e -fno-ptrauth-returns` build script for `venus_vt_ctl.f45`, `libhakios-venus-vt.f45.dylib`, and `vayu_screenrec.f45` with automated `otool -tV` `pac_ret=0` enforcement. |
| [run_on_device_f45_07_verify.sh](file:///home/vlad/brawl2/f45-work/f45_07_venus_vt_e2e/run_on_device_f45_07_verify.sh) | Automated on-device verification harness covering both Phase 1 (`/dev/vayu-venus` via `venus_vt_ctl.f45`) and Phase 2 (`VTCompressionSession` HW + SW fallback via `vayu_screenrec.f45` + `libhakios-venus-vt.f45.dylib`). |
| [REPORT.md](file:///home/vlad/brawl2/f45-work/f45_07_venus_vt_e2e/REPORT.md) | This report. |

---

## 3. Verification Results

All host checks compiled with `-std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wshadow -fsanitize=address,undefined` (**0 warnings, 0 ASan/UBSan findings**):

| Check | Toolchain | Result |
|---|---|---|
| `bash -n build_f45_07_i27.sh run_on_device_f45_07_verify.sh` | `bash` | **PASS** |
| `python3 apply_f45_07_venus_vt_e2e.py --self-test` | `python3` | **PASS (`34 checks`, all 5 targets 2-pass byte-identical, braces balanced)** |
| `test_f45_07_vt_e2e.c` (post-F45-07 `MAX_HEIGHT=2400`) | **GCC 16.2.0** (ASan+UBSan) | **PASS (`12,074 PASS, 0 FAIL`)** |
| `test_f45_07_vt_e2e.c` (post-F45-07 `MAX_HEIGHT=2400`) | **Clang 22.1.8** (`python-zig cc`, ASan+UBSan) | **PASS (`12,074 PASS, 0 FAIL`)** |
| `test_f45_07_vt_e2e.c` (stock `f40` `vayu_venus_ioctl.h`) | **GCC 16.2.0 + Clang 22.1.8** (ASan+UBSan) | **PASS (`12,074 PASS, 0 FAIL` on both)** |
| Patched `venus_vt_ctl.c` (`--selftest-fallback`, `--probe --allow-fallback`) | **GCC 16.2.0 + Clang 22.1.8** (ASan+UBSan) | **PASS (both compilers, 0 warnings, clean SW fallback)** |
| C++17 header compile check (`vayu_venus_vt_e2e.h`) | **Clang 22.1.8 C++17** (`python-zig c++`) | **PASS** |

---

## 4. Rollout Workflow (Once `i27-f44c` Passes `VIDC_CTRL_INIT` + HFI + M2 on Device)

1. **Kernel patch (`vayu-shared`):** Run `apply_f45_07_venus_vt_e2e.py --ioctl-h bsd/sys/vayu_venus_ioctl.h --venus-c bsd/dev/vayu_venus.c`.
2. **Userland `macbuild` (`arm64e`, `pac_ret=0`):** Run `bash build_f45_07_i27.sh` to produce `venus_vt_ctl.f45`, `libhakios-venus-vt.f45.dylib`, and `vayu_screenrec.f45`.
3. **Boot with opt-in flags:** `vayu_venus_nc=1 vayu_venus_vt=2` (and `vayu_venus_vt=0` keeps stock SW path with zero regressions).
4. **On-device smoke test:** Run `sh /private/var/tmp/run_on_device_f45_07_verify.sh` to verify Phase-1 live `/dev/vayu-venus` ES/MP4 output + Phase-2 `VTCompressionSession` HW & SW fallback.

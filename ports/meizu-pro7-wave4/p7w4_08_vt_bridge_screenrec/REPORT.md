# P7W4-08 Engineering Report — Meizu PRO 7 Native iOS 16.5 `VideoToolbox` Hardware Codec Bridge (`libpro7_vcodec_vt.dylib`) & Standalone Screen Recorder (`pro7_screenrec`)

## 1. Overview & Architecture

Task P7W4-08 delivers the native iOS 16.5 `VideoToolbox` hardware codec bridge and standalone H.264 `.mp4` screen recorder for Meizu PRO 7 (`MT6757CD` / Helio P25, `pro7s`, ARMv8.0-A):

- **`/redwood/lib/libpro7_vcodec_vt.dylib`** — Injected via `/redwood/etc/inject.conf` (`kern.exec_inject`) into `mediaserverd`, `replayd`, `Camera`, and `MobileSafari` (**zero `DYLD_INSERT_LIBRARIES`**). Bridges `/dev/meizu-vdec` and `/dev/meizu-venc` into iOS 16.5 `VideoToolbox` (`VTDecompressionSession` / `VTCompressionSession`) and `replayd` (`◉` Control Center Screen Recording) with **automatic, zero-crash fallback** to Apple software `VCPH264` (`H264SW`) / `VCPHEVC`.
- **`/redwood/bin/pro7_screenrec`** — Standalone on-device H.264 `.mp4` screen recorder supporting PRO 7 portrait `1080×1920` and `540×960` (plus arbitrary even `64×64..1920×1920`), probing `/dev/meizu-venc` first and cleanly falling back to the built-in spec-compliant H.264 Constrained Baseline I-PCM encoder + zero-heap ISO BMFF `.mp4` streaming muxer on `--dry-run` or whenever `/dev/meizu-venc` is absent/faulted.

### Deliverables (`/home/vlad/brawl2/meizu-pro7-wave4/p7w4_08_vt_bridge_screenrec/`)

1. **`pro7_vcodec_vt_logic.h`** — Pure freestanding C11 header (**zero heap allocation, zero libc dependency**; verified under `-std=c11 -ffreestanding -Wall -Wextra -Wpedantic -Werror` with both GCC and Clang):
   - Shared userspace/kernel ioctl ABI structs & XNU Darwin ioctl numbers (`MEIZU_VDEC_IOC_*` group `'D'`, `MEIZU_VENC_IOC_*` group `'E'`) with compile-time `_Static_assert` size, alignment, and command-code verification.
   - Boot-args parser (`meizu_vdec=0|1`, `meizu_venc=0|1`, `pro7_replay_compat=0|1`, `pro7_vt_sw_threads=1..4`, `pro7_vt_max_bitrate=N`), capability validation, profile/dimension gate, session lifecycle state machine, and fail-safe SW fallback policy.
   - Strict bounds-checked **AVCC (`4-byte BE length`) ↔ Annex-B (`00 00 00 01` / `00 00 01`)** bitstream converter, H.264 SPS/PPS extractor, and ISO/IEC 14496-15 `avcC` builder.
   - Spec-compliant **ISO/IEC 14496-10 H.264 Constrained Baseline (`profile_idc=66`) I-PCM encoder** with full RBSP emulation prevention (`00 00 03`), non-multiple-of-16 SPS cropping (`540×960` → `34×60 MBs, crop_right=2`; `1080×1920` → `68×120 MBs, crop_right=4`), VUI timing info, and animated SMPTE color-bar NV12 generator.
   - Complete **zero-heap ISO BMFF `.mp4` streaming muxer** (`ftyp` + `free`/`mdat` with automatic 64-bit `largesize` >4 GiB support + `moov`/`mvhd`/`trak`/`tkhd`/`mdia`/`mdhd`/`hdlr`/`minf`/`vmhd`/`dinf`/`dref`/`url `/`stbl`/`stsd`/`avc1`/`avcC`/`pasp`/`colr`/`stts`/`stss`/`stsc`/`stsz`/`stco` with automatic `co64` promotion) plus recursive MP4 box integrity validator.
2. **`libpro7_vcodec_vt.m`** — Real `arm64-apple-ios16.5` Objective-C ARC dylib (`/redwood/lib/libpro7_vcodec_vt.dylib`, links only `Foundation`, `CoreFoundation`, `libobjc`, `libSystem`; resolves `VideoToolbox`/`VCPHEVC` dynamically via `dlopen`/`dlsym`).
3. **`pro7_screenrec.c`** — Real `arm64-apple-ios16.5` & host C11 standalone screen recorder (`/redwood/bin/pro7_screenrec`).
4. **`test_p7w4_08_vt_screenrec.c`** — Host C11 ASan/UBSan test suite (`207` assertions).
5. **`REPORT.md`** — This integration, fallback, MP4 verification, and Mach-O audit report.

---

## 2. `VideoToolbox` Integration & Fail-Safe SW Fallback Matrix

### Boot-Arg Gating (Zero Overhead When Disabled)

| Boot-arg | Default | Behavior |
|---|---:|---|
| `meizu_vdec` | `0` | Opt-in `/dev/meizu-vdec` hardware decode probe & bridge |
| `meizu_venc` | `0` | Opt-in `/dev/meizu-venc` hardware encode probe & bridge |
| `pro7_replay_compat` | `1` (when vdec/venc active) | `FigServer_IsVideocodecd`, `VTSessionSetProperty*` `-12100`/`-12900` sanitizer, `AVAssetWriter*` SW bitrate clamp & `endSessionAtSourceTime:` guard |
| `pro7_vt_sw_threads` | `2` (`1..4`) | Calm SW thread cap on 8× Cortex-A53 |
| `pro7_vt_max_bitrate` | `6000000` | SW fallback bitrate clamp ceiling (prevents `RPMovieWriter`'s 19.4 Mbps HW request from choking SW encode) |

When both `meizu_vdec=0` and `meizu_venc=0`, `pro7_vcodec_vt_init()` exits immediately: **0 device `open()` calls, 0 `dlopen()` calls, 0 swizzles, 0 runtime overhead**.

### Fail-Safe Fallback Matrix (0 Crashes, 0 `-12912`, 0 `-12100`)

| Condition / Failure Mode | Policy Decision | Sticky Latch? | Effective Codec Path | VT Status Returned |
|---|---|:---:|---|---:|
| `meizu_vdec=0` & `meizu_venc=0` | `PRO7_VT_ACT_SW_ONLY` | N/A | Apple SW `VCPH264` / `VCPHEVC` | `0` (`noErr`) |
| Device `READY` + H.264 Baseline/Main/High 8-bit ≤ `1080×1920` / `1920×1080` L4.1/4.2 | `PRO7_VT_ACT_USE_HW` | No | `/dev/meizu-vdec` / `/dev/meizu-venc` HW | `0` (`noErr`) |
| `ENODEV` / `ENOSYS` (device node absent) | `PRO7_VT_ACT_FALLBACK_SW_LATCH` | **Yes** | Apple SW `VCPH264` / `VCPHEVC` | `0` (no `-12912`) |
| `EIO` / `ETIMEDOUT` / `BAD_ABI` (HW fault/hang) | `PRO7_VT_ACT_FALLBACK_SW_LATCH` | **Yes** | Apple SW `VCPH264` / `VCPHEVC` | `0` (no `-12912`) |
| `EBUSY` (all HW sessions occupied) | `PRO7_VT_ACT_FALLBACK_SW_SESSION` | No | Per-session Apple SW fallback | `0` (no `-12912`) |
| Unsupported profile (e.g. H.264 High10 10-bit, HEVC encode on MT6757CD, HEVC Main10) | `PRO7_VT_ACT_FALLBACK_SW_SESSION` | No | Per-session Apple SW (`VCPH264` / `VCPHEVC`) | `0` (no `-12912`) |
| Unsupported dimensions (odd width/height, `<64`, `>1920×1088` pixels / 4K) | `PRO7_VT_ACT_FALLBACK_SW_SESSION` | No | Per-session Apple SW fallback | `0` (no `-12912`) |
| `VTSessionSetProperty(ies)` HW-only key (`-12100` / `-12900` / `-12901`) | Sanitized by ARMv8.0-A prologue hook | No | Ignored cleanly so `replayd` / `AVAssetWriter` proceeds | `0` (`noErr`) |
| `RPMovieWriter` `endSessionAtSourceTime:` while `status == 0` | Guarded by `AVAssetWriter` swizzle | No | No-op (prevents `NSInternalInconsistencyException`) | N/A |

### Shared Ioctl ABI Summary

| Device | Ioctl Macro | Code | Payload Struct (Size) |
|---|---|---|---:|
| `/dev/meizu-vdec` | `MEIZU_VDEC_IOC_GET_CAPS` | `0x40404401` | `struct meizu_vdec_caps` (`64 B`) |
| `/dev/meizu-vdec` | `MEIZU_VDEC_IOC_SESSION_OPEN` | `0xC0404402` | `struct meizu_vdec_session_cfg` (`64 B`) |
| `/dev/meizu-vdec` | `MEIZU_VDEC_IOC_SESSION_CLOSE` | `0xC0104403` | `struct meizu_vdec_session_ctl` (`16 B`) |
| `/dev/meizu-vdec` | `MEIZU_VDEC_IOC_DECODE_FRAME` | `0xC0504404` | `struct meizu_vdec_frame` (`80 B`) |
| `/dev/meizu-vdec` | `MEIZU_VDEC_IOC_FLUSH` | `0xC0104405` | `struct meizu_vdec_session_ctl` (`16 B`) |
| `/dev/meizu-vdec` | `MEIZU_VDEC_IOC_RESET` | `0x20004406` | none (`0 B`) |
| `/dev/meizu-venc` | `MEIZU_VENC_IOC_GET_CAPS` | `0x40404501` | `struct meizu_venc_caps` (`64 B`) |
| `/dev/meizu-venc` | `MEIZU_VENC_IOC_SESSION_OPEN` | `0xC0404502` | `struct meizu_venc_session_cfg` (`64 B`) |
| `/dev/meizu-venc` | `MEIZU_VENC_IOC_SESSION_CLOSE` | `0xC0104503` | `struct meizu_venc_session_ctl` (`16 B`) |
| `/dev/meizu-venc` | `MEIZU_VENC_IOC_ENCODE_FRAME` | `0xC0504504` | `struct meizu_venc_frame` (`80 B`) |
| `/dev/meizu-venc` | `MEIZU_VENC_IOC_FLUSH` | `0xC0104505` | `struct meizu_venc_session_ctl` (`16 B`) |
| `/dev/meizu-venc` | `MEIZU_VENC_IOC_RESET` | `0x20004506` | none (`0 B`) |

---

## 3. Host ASan/UBSan Tests & Live `.mp4` Verification

Executed on `remeizu-build-base` inside ephemeral `mktemp -d /mnt/rb3/hakios-spill/p7w4_08.XXXXXX` (`trap 'rm -rf "$TD"' EXIT`), compiled with `-std=c11 -O2 -g -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -fno-omit-frame-pointer` and run under `setarch x86_64 -R`:

| Check | Toolchain | Result |
|---|---|---|
| Freestanding C11 check (`pro7_vcodec_vt_logic.h` with `-ffreestanding`) | GCC & Clang | **PASS** (0 warnings, 0 errors) |
| `test_p7w4_08_vt_screenrec.c` (ABI, bootargs, caps, fallback policy, AVCC↔Annex-B, EPB, I-PCM, MP4 mux/validator, `co64`, 540×960 on-disk E2E) | GCC ASan+UBSan | **207 passed, 0 failed** |
| `test_p7w4_08_vt_screenrec.c` (same full suite) | Clang ASan+UBSan | **207 passed, 0 failed** |
| `pro7_screenrec --dry-run --out "$TD/dry_gcc.mp4"` (`540×960@30fps`, 30 frames) | GCC ASan+UBSan | **PASS** (`23,624,506 B`, `hw=0 sw=30`) |
| `pro7_screenrec --width 540 --height 960 --fps 30 --seconds 5 --dry-run` (`150` frames) | GCC & Clang ASan+UBSan | **PASS** (`118,119,706 B`, `hw=0 sw=150`) |
| `pro7_screenrec --dry-run --out "$TD/dry_clang.mp4"` (`540×960@30fps`, 30 frames) | Clang ASan+UBSan | **PASS** (`23,624,506 B`, `hw=0 sw=30`) |

### ISO BMFF `.mp4` Box & Bitstream Verification Output

(`ffprobe` is not installed on `remeizu-build-base`; verified with strict Python 3 ISO BMFF recursive box parser + `avcC` SPS/PPS + per-sample `stsz`/`stco`/`mdat` AVCC IDR NAL audit):

```text
MP4_OK: dry_gcc.mp4   size=23624506  top=['ftyp', 'free', 'mdat', 'moov'] brand=mp42 540x960 avcC(prof=66,lvl=31,sps=21B,pps=4B) samples=30  sync=30  all_idr_avcc_ok=1
MP4_OK: dry5s_gcc.mp4 size=118119706 top=['ftyp', 'free', 'mdat', 'moov'] brand=mp42 540x960 avcC(prof=66,lvl=31,sps=21B,pps=4B) samples=150 sync=150 all_idr_avcc_ok=1
MP4_OK: dry_clang.mp4 size=23624506  top=['ftyp', 'free', 'mdat', 'moov'] brand=mp42 540x960 avcC(prof=66,lvl=31,sps=21B,pps=4B) samples=30  sync=30  all_idr_avcc_ok=1
```

---

## 4. Real `arm64-apple-ios16.5` Mach-O Builds & ARMv8.0-A Instruction Audit

Built on `remeizu-build-base` with `xnu-clang -arch arm64 -isysroot iPhoneOS16.5.sdk -mcpu=apple-a7 -mno-outline-atomics -O2 -Wall -Wextra -Werror -Wl,-adhoc_codesign` and audited via `build_meizu_ios16_rootfs.py --target pro7s --strict-hints --objdump`:

| Artifact | Mach-O Type & Flags | File Size | Exec Size | Linked Libraries | ARMv8.0-A Traps | HINT NOPs (`--strict-hints`) | Status |
|---|---|---:|---:|---|---:|---:|---|
| `lib/libpro7_vcodec_vt.dylib` | `MH_MAGIC_64` `ARM64` `DYLIB` (`install_name=/redwood/lib/libpro7_vcodec_vt.dylib`, `NOUNDEFS DYLDLINK TWOLEVEL NO_REEXPORTED_DYLIBS`) | `86,932 B` | `15,324 B` | `Foundation`, `CoreFoundation`, `libobjc.A.dylib`, `libSystem.B.dylib` | **0** | **0** | **PASS (clean ARMv8.0-A)** |
| `bin/pro7_screenrec` | `MH_MAGIC_64` `ARM64` `EXECUTE` (`NOUNDEFS DYLDLINK TWOLEVEL PIE`) | `84,571 B` | `25,144 B` | `libSystem.B.dylib` | **0** | **0** | **PASS (clean ARMv8.0-A)** |

Audit summary: **`trap_count=0, hint_count=0, ok=true`**. Zero binaries left in the workspace; zero live trees mutated.

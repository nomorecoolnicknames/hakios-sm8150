# F46-08 Report — SM8150 Venus VPU5 M2 Hardware Video Encode (`SESSION_OPEN` + Frame Encode) Fix

- **Role:** F46-08 SM8150 Venus VPU5 M2 Fixer Coder
- **Hardware / Firmware:** POCO X3 Pro (`vayu`, SM8150-AC), `WRAPPER_HW_VERSION = 0x5010002f`, firmware `"14:VIDEO.IR.1.2-00065-PROD-4"`
- **Targets:** XNU-12377 (`iOS 27` `vayu-shared`) + XNU-8796 (`iOS 16.5` `i16-f12` & `macOS 13.4` `mac-f12`) + optional userland `venus_vt_ctl.c`
- **Live Trees Modified:** **NONE** (all `--check` runs strictly read-only, SHA-256 verified unchanged)
- **Ground Truth Reference:** Official Xiaomi `MiCode/Xiaomi_Kernel_OpenSource@vayu-r-oss` (`drivers/media/platform/msm/vidc/{vidc_hfi_helper.h,vidc_hfi.h,hfi_packetization.c,hfi_response_handler.c,venus_hfi.c,msm_vidc.c,msm_vidc_common.c,msm_venc.c,msm_vidc_clocks.c,msm_vidc_platform.c}`, `include/uapi/media/{msm_media_info.h,msm_vidc_utils.h}`, `arch/arm64/boot/dts/qcom/sm8150-vidc.dtsi`).

---

## 1. Exact Root-Cause Forensics of `SESSION_OPEN[0] EIO (state=2)`

In `i27-f45` (`i27_f45_5140.log`), M1 boot succeeded cleanly:
- `TrustZone memprot (0x0c,0x08)=0`, `VIDC_CTRL_INIT arg0=0x40000001` (`wrapper 5.16.47`), `HFI: SYS_INIT done: error 0, 75 properties, 3112 bytes` (`enc_codecs=0xb002` = H.264|VP8|HEVC|TME), `FIRMWARE VERSION: "14:VIDEO.IR.1.2-00065-PROD-4"`, `/dev/vayu-venus READY max=1920x2400`.
- Notably, line 9587 of `i27_f45_5140.log` already revealed a live clue:
  `HFI: EVENT_NOTIFY: session 0xbeef, event 0x2, data 0x1004/0` — `14:VIDEO.IR.1.2-00065-PROD-4` rejected `HFI_CMD_SYS_PING (0x00210002)` as an invalid session command (`HFI_EVENT_SESSION_ERROR=0x2`, `HFI_ERR_SESSION_INVALID_SESSION_ID=0x1004`).

In `vayu_venus.c` (`vt_session_open_locked()`), **only** receiving `HFI_MSG_EVENT_NOTIFY` with `EVENT_SYS_ERROR (1)` or `EVENT_SESSION_ERROR (2)` sets `g_hfi_fatal = true` -> latches `/dev/vayu-venus` into `VAYU_VENUS_STATE_FAULT (state=2)` and returns `EIO` (`Input/output error`). Comparing every HFI packet emitted during `SESSION_OPEN` + frame encode against official `vayu-r-oss` exposed **8 concrete protocol/wire-format bugs**:

| # | Severity | Current `vayu_venus.c` / `vayu_venus_hfi*.h` Bug | Official `vayu-r-oss` (`SM8150 VPU5`) Ground Truth | Exact Failure Mechanism |
|---|---|---|---|---|
| **1** | **FATAL (`SESSION_OPEN EIO state=2`)** | Sends `VAYU_HFI_PROPERTY_CONFIG_VENC_MAX_BITRATE` (**`0x02006007`**) in `vt_session_open_locked()` and `venus_session_properties()`. | `vidc_hfi_helper.h:344-365` & `hfi_packetization.c`: **`0x02006007` does not exist** on SM8150 VPU5 (`SLICE_SIZE=+0x005`, `SYNC_FRAME_SEQUENCE_HEADER=+0x008`; `+0x007` is absent and `HAL_CONFIG_VENC_MAX_BITRATE` returns `-ENOTSUPP`, never sent). | Firmware emits async `EVENT_NOTIFY(SESSION_ERROR=0x2, UNSUPPORTED_PROPERTY=0x1007)` -> caught in `venus_buffer_requirements()`'s `hfi_wait()` -> `g_hfi_fatal=true` -> **`state=2`, `EIO`!** |
| **2** | **FATAL (`SESSION_OPEN EIO state=2`)** | Sends `VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO` (**`0x00001002`**) with unaligned packed strides/scanlines (`1280x720`: `720 % 32 != 0`; `540x1200`: `540 % 128 != 0`, `1200 % 32 != 0`). | `hfi_packetization.c:1084`: `case HAL_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO: break;` — **never sent** to SM8150 VPU5. Firmware derives NV12 128x32 geometry natively from `FRAME_SIZE` + `COLOR_FORMAT_NV12`. | Firmware rejects `0x00001002` with `EVENT_SESSION_ERROR` (`0x1007`/`0x1002`) -> `g_hfi_fatal=true` -> **`state=2`, `EIO`!** |
| **3** | **FATAL (`SESSION_OPEN EIO state=2`)** | Sends `HFI_CMD_SESSION_SET_BUFFERS` (`0x00011002`) for **`HFI_BUFFER_INPUT` (1)** and **`HFI_BUFFER_OUTPUT` (2)** in `venus_input_and_output()`, and **never** sends `BUFFER_COUNT_ACTUAL` or `BUFFER_SIZE_MINIMUM`. | `vidc_hfi.h:60`: SM8150 VPU5 uses **`HFI_BUFFER_MODE_DYNAMIC` only**. `msm_vidc_common.c:3222-3265` & `msm_vidc.c:1181-1222`: driver sends `HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL` (`0x00201001`) for INPUT & OUTPUT and `HFI_PROPERTY_PARAM_BUFFER_SIZE_MINIMUM` (`0x0020100c`) for OUTPUT, and calls `SET_BUFFERS` **ONLY** for firmware internal `SCRATCH*`/`PERSIST*` buffers (types 4..8). | `SET_BUFFERS(INPUT/OUTPUT)` in dynamic mode triggers `EVENT_SESSION_ERROR` (`0x1010 UNSUPPORT_BUFFERTYPE` / `0x1006 INCORRECT_STATE`) -> `LOAD_RESOURCES` fails -> **`state=2`, `EIO`!** |
| **4** | **FATAL (Encode RC/Pipeline)** | Sends `TARGET_BITRATE` (`0x02006001`) with `layer_id = 0`; omits `HFI_PROPERTY_PARAM_WORK_ROUTE` (`0x00001017`); omits `PROFILE_LEVEL_CURRENT` for H.264; omits `IDR_PERIOD` (`0x02006002`) & `INTRA_PERIOD` (`0x02006003`). | `msm_venc.c:1531` + `msm_vidc_utils.h:374`: `layer_id = MSM_VIDC_ALL_LAYER_ID` (**`0xFF`**). `msm_vidc_clocks.c:1217-1290` (`core_ops_vpu5`): sets `WORK_ROUTE=2` + `WORK_MODE=2` for H.264/HEVC encoder. | Missing `WORK_ROUTE`, wrong `layer_id`, and missing H.264 profile/level break VPU5 encoder init/RC. |
| **5** | **FATAL (NV12 DMA Geometry)** | Copies tightly packed userland NV12 (`w * h * 3/2`) directly to DMA `in_buf` without SM8150 128x32 hardware alignment. | `msm_media_info.h:918-1367`: SM8150 linear NV12 requires `y_stride = ALIGN(w, 128)`, `y_scanlines = ALIGN(h, 32)`, `uv_stride = ALIGN(w, 128)`, `uv_scanlines = ALIGN(h/2, 16)`, `uv_offset = y_stride * y_scanlines`, `total = ALIGN(y_plane + uv_stride * uv_scanlines + 4096, 4096)`. | Every `1280x720` (`720->736`), `1920x1080` (`1080->1088`), and `540x1200` (`540->640, 1200->1216`) frame mismatches Venus DMA stride/UV offset and `filled_len`. |
| **6** | **HIGH (`BUFFER_REQUIREMENTS` & Internal Buffers)** | `vayu_venus_hfi.h` mapped `w[3]=hold_count, w[4]=count_min, w[5]=count_actual`, and `venus_internal_buffers()` skipped any scratch/persist type with `count_actual == 0` even when `count_min > 0`; port/internal max capped at 4. | `vidc_hfi.h:250-259`: `w[3]=buffer_count_min`, `w[4]=buffer_count_min_host`, `w[5]=buffer_count_actual`. | Could silently skip allocating required scratch/persist buffers or under-allocate below `count_min` (`0x1011 BUFFERCOUNT_TOOSMALL`). Bumped max slots to 8 and uses `max(count_min, count_actual)` (or 1 when `size > 0`). |
| **7** | **HIGH (`SYS_PING` & Compressed ETB)** | `hfi_exchange()` and `VAYU_VENUS_IOC_RESET` send `HFI_CMD_SYS_PING (0x00210002)`; `vayu_venus_hfi_ext.h` compressed ETB is 56 bytes (14 words) missing `extra_data_buffer`. | Proven in `i27_f45_5140.log:9587`: `0x00210002` returns `EVENT_NOTIFY(0x2, 0x1004)` (`vayu-r-oss` never calls `core_ping` at init). `vidc_hfi.h:411-428`: compressed ETB is **60 bytes (15 words)** with `extra_data_buffer` at word 13. | `IOC_RESET` always failed into `STATE_FAULT`; decoder compressed ETB risked `0x100E CMDSIZE`. Fixed: skip `SYS_PING` on VPU5, probe `IMAGE_VERSION` in `IOC_RESET`, and emit 60-byte compressed ETB. |
| **8** | **CRITICAL (Core Fault Latch & Zero Diagnostics)** | Any session-scoped `HFI_EVENT_SESSION_ERROR` latched global `/dev/vayu-venus` into permanent `STATE_FAULT (2)` for the entire boot, and `vt_session_open_locked()` printed zero `error_type`/`msg_hdr`/`stage` diagnostics. | `hfi_response_handler.c:413-464`: `EVENT_SESSION_ERROR (2)` is session-scoped (Venus ARM9 core stays healthy); only `EVENT_SYS_ERROR (1)` or an SMMU fault is core-fatal. | Fixed: isolate `SYS_ERROR` vs `SESSION_ERROR`, roll back failed sessions while keeping `/dev/vayu-venus` `READY`, and log exact `stage`, `msg_hdr`, `error_type` + decoded HFI error name on every error. |

> **Note on `HFI_PROPERTY_SYS_UBWC_CONFIG (0x00000008)`:** Confirmed in `vayu-r-oss` `msm_vidc_platform.c:764-780` that SM8150 (`default_data`, `vpu_ver = VPU_VERSION_5`) sets `.ubwc_config = 0, .ubwc_config_length = 0`, so SM8150 does **not** send `SYS_UBWC_CONFIG`. The exact 44-byte builder (`vayu_hfi_vpu5_sys_ubwc_config()`) is provided in `vayu_venus_m2_f46_logic.h` for completeness and verified by `test_f46_08.c`.

---

## 2. Deliverables

All deliverables live exclusively in `/home/vlad/brawl2/f46-work/f46_08_venus_hw_encode/`:

1. [`vayu_venus_m2_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_08_venus_hw_encode/vayu_venus_m2_f46_logic.h) — Pure freestanding C11 header (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only; zero libc, zero float) containing exact SM8150 VPU5 HFI constants, error/message/event/stage decoders, unsupported-property/command guards, SM8150 NV12 128x32 geometry + freestanding repacker & gradient generator, all VPU5 packet builders (`SESSION_INIT`, `WORK_ROUTE`, `WORK_MODE`, `TARGET_BITRATE(0xFF)`, `PROFILE_LEVEL`, `IDR`/`INTRA_PERIOD`, `BUFFER_COUNT_ACTUAL`, `BUFFER_SIZE_MINIMUM`, internal-only `SET_BUFFERS`, 64B uncompressed ETB, 60B compressed ETB, 44B FTB, optional 44B `SYS_UBWC_CONFIG`), 8-word `BUFFER_REQUIREMENTS` parser + count planner, `SYS` vs `SESSION` fault classifier, and full M2/M3 session FSM.
2. [`apply_f46_08_venus_m2.py`](file:///home/vlad/brawl2/f46-work/f46_08_venus_hw_encode/apply_f46_08_venus_m2.py) — 2-pass idempotent, lexer-aware C delimiter-checked patcher supporting:
   - `--vayu-shared <dir>` (XNU-12377 iOS 27: installs `bsd/sys/vayu_venus_m2_f46_logic.h`, patches `bsd/sys/vayu_venus_hfi_ext.h` [1 hunk] & `bsd/dev/vayu_venus.c` [12 hunks])
   - `--xnu8796 <dir>` (XNU-8796 iOS 16.5 & macOS 13.4: installs `bsd/sys/vayu_venus_m2_f46_logic.h`, patches `bsd/dev/vayu_venus.c` [9 hunks])
   - `--userland <venus_vt_ctl.c>` (enhances `SESSION_OPEN` error print with post-failure `GET_CAPS` `state` & `smmu_faults`; compatible with both stock `f40` and post-`F45-07` `venus_vt_ctl.c`)
   - Opt-in / single-variable A/B control: Venus itself remains default OFF (`vayu_venus=0`/`vayu_venus_vt=0`), and `vayu_venus_vpu5_m2=1` (default when Venus M2/VT is enabled; `=0` reverts to legacy M2 path for A/B bisection).
3. [`test_f46_08.c`](file:///home/vlad/brawl2/f46-work/f46_08_venus_hw_encode/test_f46_08.c) — Comprehensive host C11 ASan+UBSan test suite (`222` checks, 0 failures) verifying every packet byte layout, banned-property/command guards, dynamic `SET_BUFFERS` guard, `BUFFER_REQUIREMENTS` parser, NV12 128x32 geometry & repacking (`1280x720`, `540x1200`, `1920x1080`, `1080x2400`), multi-frame FSM round-trip, and `SESSION_ERROR` vs `SYS_ERROR` fault isolation & rollback.
4. [`REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_08_venus_hw_encode/REPORT.md) — This report.

---

## 3. Verification Results

| Check | Target / Toolchain | Result |
|---|---|---|
| **Freestanding C11 Header** | `gcc 11.4.0 -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic -Wshadow` | **PASS (0 warnings)** |
| **Freestanding C11 Header** | `clang 14.0.0 -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic -Wshadow` | **PASS (0 warnings)** |
| **C++17 Header Compatibility** | `clang++ 14.0.0 -std=c++17 -O2 -Wall -Wextra -Werror` | **PASS (0 warnings)** |
| **Host ASan+UBSan Suite** | `gcc 11.4.0 -std=c11 -O2 -g -Wall -Wextra -Werror -Wpedantic -Wshadow -fsanitize=address,undefined` | **PASS (`PASS=222 FAIL=0`)** |
| **Host ASan+UBSan Suite** | `clang 14.0.0` (`setarch $(uname -m) -R`, ASan+UBSan) | **PASS (`PASS=222 FAIL=0`)** |
| **2-Pass Local Self-Test** | `apply_f46_08_venus_m2.py --self-test` (`vayu-shared` + `xnu8796` + `venus_vt_ctl.c`) | **PASS (all hunks, pass 2 byte-identical, balanced delimiters)** |
| **Live Read-Only `--check` (`macbuild`)** | `macbuild:~/hakios-build/vayu-shared` (`vayu_venus.c` 12 hunks + `vayu_venus_hfi_ext.h` 1 hunk) | **PASS (`CHECK_OK`, SHA-256 unchanged: `3b4a4521...`, `997410af...`)** |
| **Live Read-Only `--check` (`build`)** | `build:/mnt/rb3/hakios-spill/i16-f12/tree` & `mac-f12/tree` (`vayu_venus.c` 9 hunks) | **PASS (`CHECK_OK`, SHA-256 unchanged: `cc5d6205...`)** |

---

## 4. Integration Instructions (When Ready to Build & RAM-Probe)

```bash
# 1. XNU-12377 (iOS 27 on macbuild):
python3 apply_f46_08_venus_m2.py --vayu-shared ~/hakios-build/vayu-shared --check
python3 apply_f46_08_venus_m2.py --vayu-shared ~/hakios-build/vayu-shared --apply

# 2. XNU-8796 (iOS 16.5 i16-f12 & macOS 13.4 mac-f12 on build):
python3 apply_f46_08_venus_m2.py --xnu8796 /mnt/rb3/hakios-spill/i16-f12/tree --check
python3 apply_f46_08_venus_m2.py --xnu8796 /mnt/rb3/hakios-spill/i16-f12/tree --apply
python3 apply_f46_08_venus_m2.py --xnu8796 /mnt/rb3/hakios-spill/mac-f12/tree --apply

# 3. Optional userland diagnostic upgrade (zero ABI change; existing venus_vt_ctl works as-is):
python3 apply_f46_08_venus_m2.py --userland /path/to/venus_vt_ctl.c --apply

# 4. Boot-args for live RAM-probe (opt-in; vayu_venus_vpu5_m2=1 active by default when Venus M2/VT is enabled):
#    iOS 27: vayu_venus_nc=1 vayu_venus_vt=2 vayu_venus_pwr=4 vayu_venus_memprot=2
#    i16/mac13 M2 selftest: vayu_venus=2 vayu_venus_hfi=1 vayu_venus_pwr=4 vayu_venus_gdsc=3
```

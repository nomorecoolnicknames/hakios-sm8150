# F47-01 Report — SM8150 Venus VPU5 Hardware Encode Frame 0+ Fix (`RECON 0x9` + `mvs0` Power + `ETB`/`FTB`/`FBD` Audit)

- **Track:** F47-01 (SM8150 Venus VPU5 Hardware Encode Frame 0+ Fix)
- **Hardware / Firmware:** POCO X3 Pro (`vayu`, SM8150-AC), `WRAPPER_HW_VERSION = 0x5010002f` (`5.16.47`), firmware `"14:VIDEO.IR.1.2-00065-PROD-4"`
- **Targets:** XNU-12377 (`iOS 27` `vayu-shared`) + XNU-8796 (`iOS 16.5` `i16-f12` & `macOS 13.4` `mac-f12`) — full parity
- **Live Trees Modified:** **NONE** (100% read-only; live SHA-256 verified unchanged)
- **Live Evidence:** `gunwest:/home/gun/vayu-claude/part4/f46-probe/i27-f46-final-run/i27_f46_final_5140.log`
- **Ground Truth Reference:** Official Xiaomi `MiCode/Xiaomi_Kernel_OpenSource@vayu-r-oss` (`drivers/media/platform/msm/vidc/{vidc_hfi_helper.h,vidc_hfi.h,vidc_hfi_io.h,hfi_packetization.c,hfi_response_handler.c,venus_hfi.c,msm_vidc.c,msm_vidc_common.c,msm_vidc_clocks.c,msm_venc.c,msm_vidc_platform.c}`, `arch/arm64/boot/dts/qcom/{sm8150-vidc.dtsi,sm8150.dtsi}`) + mainline `drivers/media/platform/qcom/venus/{helpers.c,pm_helpers.c}`.

---

## 1. Live Evidence Forensics (`i27_f46_final_5140.log`)

In `i27-f46`, F46-08 cleanly passed M1 boot, `SESSION_INIT`, 12 encoder `SET_PROPERTY` packets, `BUFFER_REQUIREMENTS`, `BUFFER_COUNT_ACTUAL`, `BUFFER_SIZE_MINIMUM`, internal `SET_BUFFERS`, `LOAD_RESOURCES`, and `START`:

```text
2673: vayu-venus: 1: power step 12/19: GDSC mvs0
2674: vayu-venus: 1: mvs0 (vcodec) GDSC on (0xf8226000)
2687: vayu-venus: 1: mvs0 (vcodec) MMCC: status 0x2, control 0x1 before; writing 1
2688: vayu-venus: 1: mvs0 (vcodec) MMCC handshake: control 0x1 -> 1, status 0x2 (acknowledged)
2689: vayu-venus: 1: mvs0 (vcodec) GDSC hardware trigger on after the handshake (gdscr 0x226002)
2693: vayu-venus: 1: reset gcc video_axi0 (0xb024): 0x4221 -> 0x4221, bit 2 released
2696: vayu-venus: 1: regs (after power-up) video_cc: xo 0x1, iris_ahb 0, mvsc 0x221, mvs0 0x80000221, mvs1 0x80000220
2697: vayu-venus: 1: regs (after power-up) video_cc: pll0 mode 0xd0800005, iris cfg 0x100103, gdscr mvsc 0xf8226000, mvs0 0x226002, mvs1 0x226001
2698: vayu-venus: 1: regs (after power-up) wrapper: hw 0x5010002f, power 0, mmcc0 status 0x5 control 0x1, mmcc1 status 0x4 control 0x1, intr status 0 mask 0x1f6
...
12674: vayu-venus: 2: HFI: BUFFER_REQUIREMENTS: 7 records, 244 bytes
12675: vayu-venus: 2: HFI: buf type 1: size 1413120, region 0, min 3, min_host 0, actual 3, contig 1, align 256
12676: vayu-venus: 2: HFI: buf type 2: size 706560, region 0, min 2, min_host 0, actual 2, contig 1, align 256
12677: vayu-venus: 2: HFI: buf type 4: size 64768, region 0, min 1, min_host 0, actual 1, contig 1, align 256
12678: vayu-venus: 2: HFI: buf type 6: size 3976960, region 0, min 1, min_host 0, actual 1, contig 1, align 1
12679: vayu-venus: 2: HFI: buf type 7: size 1366368, region 0, min 1, min_host 0, actual 1, contig 1, align 1
12680: vayu-venus: 2: HFI: buf type 8: size 7651328, region 0, min 1, min_host 0, actual 1, contig 1, align 1
12681: vayu-venus: 2: HFI: buf type 9: size 1445888, region 0, min 2, min_host 2, actual 2, contig 1, align 1
...
12687: vayu-venus: 2: HFI: 1 internal buffers of type 6, 3976960 bytes each (alloc 3977216)
12688: vayu-venus: 2: HFI: 1 internal buffers of type 7, 1366368 bytes each (alloc 1368064)
12689: vayu-venus: 2: HFI: 1 internal buffers of type 8, 7651328 bytes each (alloc 7651328)
12690: vayu-venus: 2: HFI: 1 internal buffers of type 4, 64768 bytes each (alloc 65536)
12691: vayu-venus: 2: HFI: LOAD_RESOURCES done: error 0(HFI_ERR_NONE)
12692: vayu-venus: 2: HFI: START done: error 0(HFI_ERR_NONE)
12693: vayu-venus: 2: HFI: SET_PROPERTY vt req_sync (0x2006004): 20 bytes
...
13976: vayu-venus: 1: smmu: the firmware was refused nothing (context 9, fsr 0, sgfsr 0)
13977: vayu-venus: vt: FAILED FBD wait sid=0x5e551001 msg_hdr=0 err=0(HFI_ERR_NONE) core_fault=0
...
14127: exec venus_vt_ctl
14235: vayu-venus: 1: smmu: the firmware was refused nothing (context 9, fsr 0, sgfsr 0)
14236: vayu-venus: vt: FAILED SESSION_INIT sid=0x5e551002 dom=1 codec=0x2 stage=SESSION_INIT msg_hdr=0 err=0(HFI_ERR_NONE) data2=0 core_fault=0
```

**Crucial clue (lines 13977 → 14236):** After Frame 0 `FTB + req_sync + ETB` on Session 1 (`0x5e551001`), **no `EBD`, no `FBD`, no `EVENT_NOTIFY`, no `STOP done`, and even Session 2's `SESSION_INIT (0x5e551002)` timed out with `msg_hdr=0 err=0` and `SMMU fsr=0, sgfsr=0`!** The Venus ARM9 CPU was 100% alive through `START done`, and hung hard the exact moment Frame 0 encode touched VCODEC0 (`mvs0`) hardware!

---

## 2. Verification of `HFI_BUFFER_COMMON_INTERNAL_RECON` (`type 9 = 0x9`)

1. **Confirmed skipped in `i27_f46_final_5140.log:12681-12690`:** `venus_internal_buffers()` had `VENUS_INTERNAL_MAX = 5u` (`types[] = {6,7,8,4,5}`) and `vayu_hfi_vpu5_buf_type_uses_set_buffers()` returned `false` for `0x9`.
2. **Verified against official `vayu-r-oss` & mainline Linux — `type 9` is NOT sent via `SET_BUFFERS`!**
   - `vayu_vidc_hfi_helper.h:171`: `#define HFI_BUFFER_COMMON_INTERNAL_RECON (HFI_COMMON_BASE + 0x9)`
   - `vayu_hfi_response_handler.c:1409`: parses `type 9` into `HAL_BUFFER_INTERNAL_RECON`.
   - **`vayu_hfi_packetization.c:472-517` (`get_hfi_buffer()`):** **Does NOT contain `HAL_BUFFER_INTERNAL_RECON`** (calling `session_set_buffers()` with it returns `-EINVAL`).
   - **`vayu_msm_vidc_common.c:5182-5229` (`msm_comm_set_recon_buffers()`):** ONLY allocates host-side `struct recon_buf` list entries (`binfo->buffer_index = i`) to track UBWC compression-ratio statistics reported in `EBD` (`pkt->ubwc_cr_stats.frame_index`). It **NEVER allocates DMA memory and NEVER emits `HFI_CMD_SESSION_SET_BUFFERS` for type 9**.
   - **Mainline Linux `drivers/media/platform/qcom/venus/helpers.c:324-330`:** `intbuf_types_4xx[]` ONLY passes `{SCRATCH, SCRATCH_1, SCRATCH_2, PERSIST, PERSIST_1}` (types `6,7,8,4,5`).
   - On SM8150 VPU5, the encoder's actual reference/reconstructed frame DMA memory lives inside `INTERNAL_SCRATCH_2` (`type 8`, 7,651,328 B); `type 9` is informational stats metadata.
3. **Implementation:** `VENUS_INTERNAL_MAX` bumped to `6u` with explicit `VAYU_HFI_F47_BUF_INTERNAL_RECON (0x9)` logging (`host stats metadata per vayu-r-oss: SET_BUFFERS skipped`), plus an opt-in A/B boot-arg **`vayu_venus_recon_setbuf=1`** (default `0`) for isolated single-variable verification on hardware if ever desired.

---

## 3. Complete Frame 0+ Root-Cause Audit vs `vayu-r-oss`

| # | Severity | Finding in Live `vayu_venus.c` & `i27_f46_final_5140.log` | Official `vayu-r-oss` Ground Truth | F47-01 Fix (Boot-Arg Gated) |
|---|---|---|---|---|
| **1** | **CRITICAL (VCODEC0 `mvs0` Power/Reset Hang)** | Lines 2687-2698: Mode 4 writes `WRAPPER_VCODEC0_CTRL (0x94) = 1` + sets `mvs0` `HW_CONTROL=1` (`gdscr=0x226002` → **`PWR_ON` drops to 0**, `video_cc_mvs0_core=0x80000221` `CLK_OFF=1`), then Step 19 pulses `gcc_video_axi0` reset **after** `mvs0` collapsed! Meanwhile `mvsc` stays ON (`0xf8226000`), so ARM9 answers `SYS_INIT`..`START`, then **deadlocks permanently on Frame 0** when accessing unpowered VCODEC0 (`mvs0`) registers (causing `STOP` & Session 2 `SESSION_INIT` to time out with `SMMU fsr=0`). | `vayu_venus_hfi.c:4714-4751`: resets run **before** clocks & `HW_CONTROL`, never writes `0x94`, and with `msm_vidc_fw_low_power_mode=0` keeps `mvs0` GDSC under **SW control (`PWR_ON=1`, `HW_CONTROL=0`)**. Also `vayu_venus_hfi.c:2119-2142` only sends `HFI_PROPERTY_SYS_CODEC_POWER_PLANE_CTRL` at `session_init` (24B in `vayu_hfi_packetization.c:462`, vs 20B before `SYS_INIT_DONE` in `hfi_exchange()`). | **`vayu_venus_mvs0_sw=1`** (included in `vayu_venus_f47=1`): skips `MMCC=1` & `HW_CONTROL=1` on `mvs0`, keeping `mvs0` SW-powered (`PWR_ON=1`) through `venus_resets()` and Frame 0+ encode! |
| **2** | **CRITICAL (Missing `VIDEOCORES_USAGE` + VENC/VPE Props)** | Lines 12661-12672: `vt_session_open_locked()` never sends `HFI_PROPERTY_CONFIG_VIDEOCORES_USAGE (0x00002002)`, `HFI_PROPERTY_CONFIG_VENC_PERF_MODE (0x0200600e)`, `HFI_PROPERTY_CONFIG_OPERATING_RATE (0x00002003)`, or `HFI_PROPERTY_PARAM_VPE_ROTATION (0x03007001)`. | `vayu_msm_vidc.c:1032-1170` & `vayu_msm_vidc_clocks.c:1495-1725`: always sets `VPE_ROTATION(ROTATE_NONE=1, FLIP_NONE=1)`, `PERF_MODE(MAX_QUALITY=1)`, and **`VIDEOCORES_USAGE(VIDC_CORE_ID_1=1)`** before `GET_BUFFER_REQUIREMENTS` / `LOAD_RESOURCES`. | **`vayu_venus_core_usage=1`** (included in `vayu_venus_f47=1`): sends exact `vayu-r-oss` `VPE_ROTATION`, `OPERATING_RATE`, `PERF_MODE`, and `VIDEOCORES_USAGE(CORE_ID_1)`. |
| **3** | **CRITICAL (`WORK_MODE_2` Pipeline Delay vs Synchronous 1-Frame `PROCESS_FRAME`)** | `vt_session_open_locked()` sets `WORK_MODE=2` (2-stage pipeline), while `venus_vt_ctl` submits 1 `ETB` (Frame 0) and blocks synchronously waiting for `FBD` #0 before ever sending Frame 1. | `vayu_msm_vidc_clocks.c:1395-1445`: `WORK_MODE_1 (1)` + `HFI_PROPERTY_PARAM_VENC_LOW_LATENCY_MODE (0x02005022 = 1)` enables single-stage zero-lookahead encode so Frame 0 ETB emits Frame 0 FBD immediately. | **`vayu_venus_work_mode=1`** (included in `vayu_venus_f47=1`; `work_route` also tunable via `vayu_venus_work_route=1|2`): selects `WORK_MODE_1` + `VENC_LOW_LATENCY_MODE(1)`. |
| **4** | **HIGH (Multi-FTB Priming, Any-Order `EBD`/`FBD` & Input Slot Cycling)** | `out_count` defaulted to `2`; `hfi_wait()` ignored non-zero `EBD` `error_type` (spinning to timeout instead of failing fast); `vt_process_frame_locked()` always reused `g_input[0]` (risking DMA clobber if `FBD` precedes `EBD`). | `vayu_hfi_response_handler.c:1566-1620`: `EBD` and `FBD` may arrive in **any order**; `EBD` carries `error_type` at word `[3]`; driver must track in-flight input/output buffers by IOVA. | Always-on `vayu_hfi_f47_frame_tracker`: cycles `g_input[]` slots round-robin, handles `EBD`/`FBD` in any order, fails fast on `EBD` `error != 0`; **`vayu_venus_out_ftb_min=4`** (in `vayu_venus_f47=1`) primes 4 output FTBs. |
| **5** | **CRITICAL DIAGNOSTICS (Zero DBGQ / SFR / HW Reg / NoC Dump on Timeout)** | On timeout (line 13977), `vayu_venus.c` never drained HFI Debug Queue (`queue 2`, where `g_debug=0x18` logs FW errors/fatals), never called `show_sfr()`, and never dumped `CMDQ/MSGQ/DBGQ` indices, `HFI_CTRL_STATUS`, `WRAPPER_CPU_STATUS`, `gdscr mvsc/mvs0`, `mmcc0`, or `VCODEC0_NOC` error registers. | `vayu_venus_hfi.c:3400-3490` (`__flush_debug_queue`) & `:5104-5131` (`venus_hfi_noc_error_info`). | Always-on `hfi_drain_dbgq()` + `venus_f47_dump_timeout_diag()` on every `VT_FBD`, `M2_FBD`, and `VT_SESSION_INIT` timeout (with GDSC `PWR_ON` guard before reading NoC regs to prevent SError!). |

### Wire-Format Audit Summary (`ETB`, `FTB`, `CACHE`, `DOORBELL`, `SMMU`)
- **64B Uncompressed `ETB` (`VAYU_HFI_CMD_SESSION_EMPTY_BUFFER = 0x00211004`):** Verified word-for-word (`w[0..15]`) against `vayu_vidc_hfi.h:429-446` (`size=64, type, sid, view_id=0, ts_hi, ts_lo, flags, mark_target, mark_data, alloc_len, filled_len, offset, input_tag, packet_buffer, extra_data_buffer, rgData[0]`) — **100% match**.
- **44B `FTB` (`VAYU_HFI_CMD_SESSION_FILL_BUFFER = 0x00211005`):** Verified word-for-word (`w[0..10]`) against `vayu_vidc_hfi.h:466-478` (`size=44, type, sid, stream_id=0 for HFI_BUFFER_OUTPUT(2), offset=0, alloc_len, filled_len=0, output_tag, packet_buffer, extra_data_buffer, rgData[0]`) — **100% match**.
- **D-cache & Doorbell & SMMU:** `vt_process_frame_locked()` cleans `in_buf` (`cache_clean`) before `ETB`, invalidates `out_buf` (`cache_invalidate`) before `copyout`, rings `CPU_IC_SOFTINT (0x8000)` on every `hfi_write()`, uses Normal-NC HFI queues (`dsb sy`), and maps 68,608 KiB (`0x25800000` HFI + `0x25b00000` 64 MiB pool) through SMMU context 9 (`fsr=0, sgfsr=0`) — **all verified clean**.

---

## 4. Deliverables & Verification Results

All files reside strictly in `/home/vlad/brawl2/f47-work/f47_01_venus_recon_hw_encode/`:

1. [`vayu_venus_f47_recon_logic.h`](file:///home/vlad/brawl2/f47-work/f47_01_venus_recon_hw_encode/vayu_venus_f47_recon_logic.h) — Pure freestanding C11 header (`<stdbool.h>`, `<stddef.h>`, `<stdint.h>` only).
2. [`apply_f47_01_venus_recon.py`](file:///home/vlad/brawl2/f47-work/f47_01_venus_recon_hw_encode/apply_f47_01_venus_recon.py) — 2-pass idempotent, lexer-aware C delimiter-checked patcher supporting `--vayu-shared` (17 hunks), `--xnu8796` (10 hunks), `--check`, and `--apply`.
3. [`test_f47_01.c`](file:///home/vlad/brawl2/f47-work/f47_01_venus_recon_hw_encode/test_f47_01.c) — Host ASan+UBSan test suite (`108` checks, `0` failures on both GCC & Clang).
4. [`REPORT.md`](file:///home/vlad/brawl2/f47-work/f47_01_venus_recon_hw_encode/REPORT.md) — This report.

| Check | Toolchain / Target | Result |
|---|---|---|
| **Freestanding C11 Header** | `gcc 11.4.0 -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic -Wshadow` | **PASS (0 warnings)** |
| **Freestanding C11 Header** | `clang 14.0.0 -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic -Wshadow` | **PASS (0 warnings)** |
| **C++17 Header Compat** | `clang++ 14.0.0 -std=c++17 -O2 -Wall -Wextra -Werror -Wshadow` | **PASS (0 warnings)** |
| **Host ASan+UBSan Suite** | `gcc 11.4.0` (`-fsanitize=address,undefined`) | **PASS (`PASS=108 FAIL=0`)** |
| **Host ASan+UBSan Suite** | `clang 14.0.0` (`setarch -R`, `-fsanitize=address,undefined`) | **PASS (`PASS=108 FAIL=0`)** |
| **Ephemeral `/tmp` 2-Pass Test** | `vayu-shared` (17 hunks) + `i16-f12` (10 hunks) + `mac-f12` (10 hunks) | **PASS (pass 2 = 0 hunks, byte-identical, balanced braces, i16==mac parity)** |
| **Live Read-Only `--check`** | `macbuild:~/hakios-build/vayu-shared` | **PASS (`CHECK_OK`, live SHA-256 unchanged: `4c5273ab...`)** |
| **Live Read-Only `--check`** | `build:/mnt/rb3/hakios-spill/{i16-f12,mac-f12}/tree` | **PASS (`CHECK_OK`, live SHA-256 unchanged: `96f86578...`)** |

---

## 5. Integration & Boot-Arg Plan (Opt-In Single-Variable A/B)

```bash
# Check & apply to XNU-12377 (iOS 27 on macbuild):
python3 apply_f47_01_venus_recon.py --vayu-shared ~/hakios-build/vayu-shared --check
python3 apply_f47_01_venus_recon.py --vayu-shared ~/hakios-build/vayu-shared --apply

# Check & apply to XNU-8796 (iOS 16.5 i16-f12 & macOS 13.4 mac-f12 on build):
python3 apply_f47_01_venus_recon.py --xnu8796 /mnt/rb3/hakios-spill/i16-f12/tree --xnu8796 /mnt/rb3/hakios-spill/mac-f12/tree --check
python3 apply_f47_01_venus_recon.py --xnu8796 /mnt/rb3/hakios-spill/i16-f12/tree --xnu8796 /mnt/rb3/hakios-spill/mac-f12/tree --apply
```

**Recommended RAM-probe boot-args:**
- **Full F47-01 fix bundle:** add `vayu_venus_f47=1` (activates `mvs0_sw=1`, `core_usage=1`, `work_mode=1` + low-latency, `out_ftb_min=4`, while keeping `recon_setbuf=0` per `vayu-r-oss`).
- **Single-variable bisection overrides (all default `0`):** `vayu_venus_mvs0_sw=0|1`, `vayu_venus_core_usage=0|1`, `vayu_venus_work_mode=1|2`, `vayu_venus_work_route=1|2`, `vayu_venus_out_ftb_min=2..8`, `vayu_venus_recon_setbuf=0|1`.

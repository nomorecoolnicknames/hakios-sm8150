# R46-04 Forensic Report — SM8150 Venus VPU5 M2 Hardware Encode & `SESSION_OPEN[0] EIO (state=2)` Root-Cause Audit

- **Target:** POCO X3 Pro (`vayu`, SM8150-AC), Venus VPU5 (`WRAPPER_HW_VERSION = 0x5010002f`), firmware `"14:VIDEO.IR.1.2-00065-PROD-4"`
- **Live artifacts inspected (read-only):**
  - `phone-host:/work/phone/vayu-claude/part4/f45-probe/i27-f45-run/i27_f45_5140.log` (`15,707` lines, `1,138,167 B`, `Dec 21 13:22`)
  - `phone-host:/work/phone/vayu-claude/part4/f45-probe/i27_f44c_m1/i27_f44c_m1_5140.log` (`875,916 B`)
  - `phone-host:/work/phone/vayu-claude/part4/f45-probe/i27_f44c_m2/i27_f44c_m2_5140.log` (`921,391 B`)
  - `phone-host:/work/phone/vayu-claude/part4/f45-probe/probe_i27_f45.py`, `probe_i27_f45_hw_encode.py`, `probe_i27_f44c_venus.py`
- **Kernel sources inspected (read-only local copies in `ref/`):**
  - `mac-host:~/hakios-build/vayu-shared/bsd/dev/vayu_venus.c` (`4,585` lines, `Dec 21 13:10`)
  - `mac-host:~/hakios-build/vayu-shared/bsd/sys/vayu_venus_{hfi,hfi_ext,ioctl,pwr}.h`
- **Upstream reference inspected (read-only copies in `ref/`):**
  - Xiaomi `vayu-r-oss`: `drivers/media/platform/msm/vidc/{venus_hfi.c,venus_hfi.h,vidc_hfi.h,vidc_hfi_helper.h,vidc_hfi_io.h,hfi_packetization.c,hfi_response_handler.c,msm_vidc_platform.c,msm_venc.c}` & `arch/arm64/boot/dts/qcom/sm8150-vidc.dtsi`
  - Mainline Linux `v6.6`: `drivers/media/platform/qcom/venus/{hfi_cmds.h,hfi_cmds.c,hfi_msgs.h,helper.h,hfi_venus.c}`
- **Live trees / phone touched:** **NONE** (strictly read-only).

---

## 1. Executive Verdict

1. **Exact HFI error proven verbatim in ALL 3 live boots (`i27_f44c_m1:9893`, `i27_f44c_m2:9884`, `i27_f45:9587`):**
   ```text
   vayu-venus: 1: HFI: EVENT_NOTIFY: session 0xbeef, event 0x2, data 0x1004/0
   vayu-venus: 1: HFI: 3 packets; SYS_INIT OK, version SEEN, ping not seen
   ```
   Decoded against Xiaomi `vayu-r-oss` `vidc_hfi_helper.h:53,77`:
   - `event = 0x2` → **`HFI_EVENT_SESSION_ERROR`**
   - `data0 = 0x1004` → **`HFI_ERR_SESSION_INVALID_SESSION_ID`**
   - `session = 0xbeef` → firmware parsed **`SYS_PING`'s `client_data` cookie (`0xbeef`) as a `session_id`**!
   - Production SM8150 VPU5 firmware `"14:VIDEO.IR.1.2-00065-PROD-4"` **does NOT support `HFI_CMD_SYS_PING (0x00210002)`** (and `vayu-r-oss` `venus_hfi_core_init()` **never** calls `venus_hfi_core_ping()`).

2. **Exact root-cause analysis of `SESSION_OPEN[0] Input/output error (state=2)` on `i27-f45` (`<serial>`):**
   - **Important log-capture finding:** `i27_f45_5140.log` was produced by `probe_i27_f45.py`, **not** `probe_i27_f45_hw_encode.py` (which has **no `5140` drain thread** and left `i27-f45-hwenc/` empty). In `i27_f45_5140.log`, `exec venus_vt_ctl` ran three times (`pid 296` `--probe`, `pid 297` `1280x720`, `pid 298` `540x1200`), yet **ZERO** `vayu-venus: 2:` lines were printed between lines `14300` and `15707` (even though `vayu-wifi:` and `vayu-cell:` kernel `printf`s ARE live on the exact same lines `14280–14315`).
   - **Complete branch proof of `vt_session_open_locked()` (`vayu_venus.c:3673–3818`):** There are only **four** `return EIO` statements in `vt_session_open_locked()`, and only **two** of them also transition `g_vt_state` to **`VAYU_VENUS_STATE_FAULT` (`2`)** (`vayu_venus_ioctl.h:33`):
     | Branch | Location | Sets `state=2`? | Prints `vayu-venus: 2:`? | Exact Trigger |
     | --- | --- | --- | --- | --- |
     | **A** | `vayu_venus.c:3718–3720` | **YES (`FAULT=2`)** | Yes (`hfi_wait` line 2656) | `hfi_wait(HFI_MSG_SYS_SESSION_INIT)` received `EVENT_NOTIFY` with `event == 0x1` (`SYS_ERROR`) or `0x2` (`SESSION_ERROR`) → `g_hfi_fatal = true` |
     | **B** | `vayu_venus.c:3725–3728` | No (leaves `1`) | **NO (completely silent!)** | `!vayu_hfi_session_init_done(...) \|\| error != 0 \|\| session != g_session` |
     | **C** | `vayu_venus.c:3756` | No (leaves `1`) | Yes (`hfi_property` fails) | CMD queue refused a `SET_PROPERTY` packet |
     | **D** | `vayu_venus.c:3803–3807` | **YES (`FAULT=2`)** | Yes (`hfi_wait` line 2656) | `g_hfi_fatal = true` during `BUFFER_REQUIREMENTS` / `SET_BUFFERS` / `LOAD_RESOURCES` / `START` |
   - **Why `state=2` appeared in `probe_i27_f45_hw_encode.py` (`f45-results.md:47`):** Either Branch **A** or Branch **D** fired (`g_hfi_fatal = true` from `HFI_EVENT_SESSION_ERROR = 0x2` or `HFI_EVENT_SYS_ERROR = 0x1`), OR `VAYU_VENUS_IOC_RESET` (`vayu_venus.c:4149`) ran `SYS_PING` and deterministically tripped `FAULT (2)`. Meanwhile, in `i27_f45_5140.log` (`pid 297`), the **only** silent `EIO` path is **Branch B (`vayu_venus.c:3725–3728`)** — returning `EIO` with zero log of `packet[0..4]`, `error_type`, or `session_id`!
   - **Note on `i27_f44c_m2_5140.log`:** `step_m2()` never ran in `i27_f44c_m2` because `vayu_venus_vt=2` took the service-mode branch in `venus_thread()` (`vayu_venus.c:4381`).

3. **Every confirmed defect that MUST be fixed in Wave-2 to get real HW HEVC/H.264 encode frames:**
   1. **`HFI_CMD_SYS_PING (0x00210002)`** is rejected by `"14:VIDEO.IR.1.2-00065-PROD-4"` (`EVENT_NOTIFY: 0xbeef, 0x2, 0x1004`) — called in **both** `hfi_exchange()` (`vayu_venus.c:2474`) AND `VAYU_VENUS_IOC_RESET` (`vayu_venus.c:4149`).
   2. **`hfi_wait()` (`vayu_venus.c:2659–2662`)** globally poisons `g_hfi_fatal = true` on **any** `HFI_EVENT_SESSION_ERROR (0x2)` — **without checking `session == g_session`**, and treating non-fatal/unsupported-property session errors as fatal hardware faults (`VAYU_VENUS_STATE_FAULT = 2`).
   3. **`vt_session_open_locked()` (`vayu_venus.c:3740–3766`)** sends **two properties that Xiaomi `vayu-r-oss` `hfi_packetization.c` does NOT send**:
      - `HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO (0x00001002)` → literally an **empty `break;`** in `vayu_hfi_packetization.c:1084`!
      - `HFI_PROPERTY_CONFIG_VENC_MAX_BITRATE (0x02006007)` → **absent** from `vayu-r-oss` `vidc_hfi_helper.h` and `hfi_packetization.c`!
   4. **`vt_session_open_locked()`** omits **`HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL (0x00201001)`** (and omits `PROFILE_LEVEL_CURRENT` for H.264).
   5. **`venus_input_and_output()` (`vayu_venus.c:2885`)** sends `HFI_CMD_SESSION_SET_BUFFERS` for `VAYU_HFI_BUFFER_INPUT`, whereas `vayu-r-oss` `venus_hfi.c:2667` explicitly skips it (*"Hardware doesn't care about input buffers being published beforehand"*).
   6. **`vt_session_open_locked()`** (`vayu_venus.c:3725–3728`) has **zero diagnostic logging** on `SESSION_INIT_DONE` failure (and `venus_vt_ctl.c` skips printing `errno` vs `state` cleanly on first failure).
   7. **`venus_down()` / `vayu_venus_quiesce()` (`vayu_venus.c:4211,4239`)** write `WRAPPER_INTR_MASK = 0` (which **unmasks** all VPU5 interrupts!) instead of `0x1f6` (reset value; already fixed in F45-03 for XNU-8796). Also `vt_register_dev()` line `4201` prints a stale hardcoded `"WRAPPER_INTR_MASK=0"`.
   8. **Clock OPP:** `PLL0` runs at `200 MHz`, below `sm8150-vidc.dtsi:52`'s lowest OPP `225 MHz` (`{225, 300, 365, 432, 480}` MHz; encoder uses `320–675 MHz`).

---

## 2. What IS Proven Working on `<serial>` (Verified in All 3 Live Logs)

| Subsystem | Observed Live Value (`i27_f45_5140.log`) | Match vs `vayu-r-oss` | Status |
| --- | --- | --- | --- |
| **Power / GDSC / MMCC** | Plan 4, 19 steps, `mvsc`/`mvs0` ON, `mmcc0 status 0x5 ctrl 0x1`, `hw 0x5010002f` | Exact | **OK** |
| **HFI Normal-NC carveout** | `phys 0x273c00000`, `IOVA 0x25800000`, `table 0x25800000`, `SFR 0x25a59000`, `3 MiB`, `dsb sy` | Exact (`SHARED_QSIZE = 3 MiB`) | **OK** |
| **Buffer Pool** | `64 MiB`, `phys 0x113ca8000`, `IOVA 0x25b00000` (`0x25b00000..0x29b00000`) | 4 KiB-aligned, 34 L3 tables (`l2_start=300..333 <= 511`) | **OK** |
| **SMMU Context 9** | `SMR` for `0x2300/0x60` (live DT; vendor dtsi says `0x1300/0x60`), `MAIR0=0xf404ff44` (`AttrIndx 0 = Normal NC`), `SH=2 (OSH)` | Live DT confirmed by `SYS_INIT` + `IMAGE_VERSION` replies! | **OK** |
| **TZ PAS + `memprot`** | `AUTH_AND_RESET` = `0,0`; `svc 0x0c cmd 0x08` (`CP 0+0x25800000`, `nonpixel 0x1000000+0x24800000`) = `0,0` | Exact (`ZERO` overlap with `[0x25800000, 0x29b00000)`) | **OK** |
| **VPU5 CS/Wrapper Regs** | `DSP 0x25800000/0x25800000/0x300000` (`0x34/0x38/0x3c`), `cgc_dis=0`, `clk_cfg=0` (`0x2000`), `intr_mask=0x1e2` (`0x1f6 & ~0x14`) | Byte-exact match vs `vidc_hfi_io.h` | **OK** |
| **`VIDC_CTRL_INIT`** | `arg0 = 0x40000001` (`i27_f44c_m1`, `i27_f45`) / `0x1` (`i27_f44c_m2`); wrapper `5.16.47` | `(arg0 & 0xfe) == 0`; bit 30 is `HFI_CTRL_INIT_IDLE_MSG_BMSK` | **OK** |
| **`HFI_CMD_SYS_INIT`** | `error=0, 75 properties, 3112 bytes`: `word 0=0x1009` (`CODEC_SUPPORTED`), `word 1=0x701a` (DEC), `word 2=0xb002` (ENC = `H264\|VP8\|HEVC\|TME`) | Confirms `H264=0x2` & `HEVC=0x2000` **BOTH supported** for ENC! | **OK** |
| **`SYS_IMAGE_VERSION`** | `"14:VIDEO.IR.1.2-00065-PROD-4"` | Exact reply via MSG queue + doorbell | **OK** |
| **`SYS_UBWC_CONFIG`** | Not sent | `sm8150_data.ubwc_config = 0` (`msm_vidc_platform.c:841`) — **not needed** | **OK** |
| **`SYS_PING (0x00210002)`** | **`EVENT_NOTIFY: session 0xbeef, event 0x2, data 0x1004/0`** | **REJECTED (`HFI_ERR_SESSION_INVALID_SESSION_ID`)** | **BROKEN** |

---

## 3. Byte-Level Field-by-Field Audit (`vayu_venus_hfi.h` / `vayu_venus.c` vs Xiaomi `vayu-r-oss`)

### 3.1 `HFI_CMD_SYS_SESSION_INIT` (20 bytes) & `HFI_MSG_SYS_SESSION_INIT_DONE` (≥20 bytes)

| Word | Byte Off | `vayu_venus_hfi.h` | `vayu-r-oss` (`vidc_hfi_helper.h:964,1078`) | Verdict |
| --- | --- | --- | --- | --- |
| `[0]` | `0x00` | `20` | `sizeof(struct hfi_cmd_sys_session_init_packet)` = `20` | **MATCH** |
| `[1]` | `0x04` | `0x00010007` | `HFI_CMD_SYS_COMMON_START + 0x007` = `0x00010007` | **MATCH** |
| `[2]` | `0x08` | `g_session` (`0x5e551001`) | `hash32_ptr(session)` (arbitrary non-zero 32-bit ID) | **MATCH** |
| `[3]` | `0x0c` | `1` (`ENC`) / `2` (`DEC`) | `HFI_VIDEO_DOMAIN_ENCODER = 1`, `DECODER = 2` | **MATCH** |
| `[4]` | `0x10` | `0x2000` (`HEVC`) / `0x2` (`H264`) | `HFI_VIDEO_CODEC_HEVC = 0x2000`, `H264 = 0x2` | **MATCH** |

Reply `HFI_MSG_SYS_SESSION_INIT_DONE` (`0x00020006`):
- `[0]` `size` (≥20), `[1]` `0x00020006`, `[2]` `session_id`, `[3]` `error_type`, `[4]` `num_properties`, `[5..]` `rg_property_data[]`. **MATCH**!
- *(Note: VPU5 firmware `14:VIDEO.IR.1.2-00065-PROD-4` does **NOT** require `SYS_PC_PREP` or `SYS_SET_RESOURCE` for basic non-SYSCACHE encode; `SYS_SET_RESOURCE` is only for LLCC subcaches `VIDC_RESOURCE_SYSCACHE`.)*

### 3.2 `HFI_CMD_SYS_PING` (12 bytes) — **CONFIRMED INCOMPATIBLE**

| Word | Byte Off | `vayu_venus_hfi.h` | Live Reply (`i27_f44c_m1/m2`, `i27_f45`) | Verdict |
| --- | --- | --- | --- | --- |
| `[0]` | `0x00` | `12` | Parsed as 3-word command | **MATCH** |
| `[1]` | `0x04` | `0x00210002` | `vayu-r-oss` defines `HFI_CMD_SYS_PING = 0x00210002`, **never calls it in `core_init`** | **REJECTED by FW** |
| `[2]` | `0x08` | `0xbeef` | FW echoed `0xbeef` as `session_id` in `EVENT_NOTIFY(0xbeef, 0x2, 0x1004, 0)` | **BUG** |

### 3.3 `HFI_QUEUE_TABLE_HEADER` & `HFI_QUEUE_HEADER`

- `vayu-r-oss` `venus_hfi.h:53` defines `struct hfi_queue_table_header` with trailing `void *device_addr; char name[256];` (host-only fields ignored by FW since `qtbl_qhdr0_offset = 0x18` in mainline `hfi_venus.c`).
- All 14 `qhdr` words (`0x38` bytes) and `q_size = 0xc8000 / 4 = 0x32000` match `vayu-r-oss` byte-for-byte.
- Doorbell `CPU_IC_SOFTINT (0x000df018) = 0x8000` matches `vidc_hfi_io.h:76–77`.
- `WRAPPER_INTR_MASK (0x000e0010)` = `0x1e2` (`0x1f6 & ~(0x10 | 0x04)`) matches `interrupt_init_vpu5()` (`venus_hfi.c:4648–4659`).
- **Confirmed working** by `SYS_INIT_DONE` + `SYS_IMAGE_VERSION` round-trips in all 3 boots.

### 3.4 Encoder `SESSION_SET_PROPERTY` (`0x00011001`) Diff Table

| Order | Property ID | Payload Words | `vayu_venus.c` | `vayu-r-oss` (`hfi_packetization.c`) | Action |
| --- | --- | --- | --- | --- | --- |
| 1 | `0x00001002` (`UNCOMPRESSED_PLANE_ACTUAL_INFO`) | `{1, 2, sy, sl, suv, h/2}` | **SENT** | **Empty `case: break;` (`:1084`)** | **REMOVE** |
| 2 | `0x00001001` (`FRAME_SIZE`) `INPUT` | `{1, w, h}` | SENT | SENT (`:1092`) | Keep |
| 3 | `0x00001001` (`FRAME_SIZE`) `OUTPUT` | `{2, w, h}` | SENT | SENT (`:1092`) | Keep |
| 4 | `0x00001003` (`UNCOMPRESSED_FORMAT_SELECT`) | `{1, 2 (NV12)}` | SENT | SENT (`:1039`) | Keep |
| 5 | `0x00001015` (`WORK_MODE`) | `{2 (WORKMODE_2)}` | SENT | SENT (`:1989`) | Keep (A/B `1` if rejected) |
| 6 | `0x00002001` (`CONFIG_FRAME_RATE`) | `{2, fps << 16}` | SENT | SENT (`:1007`) | Keep |
| 7 | `0x00001005` (`PROFILE_LEVEL_CURRENT`) | `{profile, level}` | HEVC only (`1, 0x100`) | SENT for both HEVC & H.264 (`:1297`) | **Add for H.264 too** (`H264_HIGH` / `L5.1`) |
| 8 | `0x02005004` (`RATE_CONTROL`) | `{0x01000003 (VBR_CFR)}` | SENT | SENT (`:1338`) | Keep |
| 9 | `0x02006001` (`TARGET_BITRATE`) | `{bitrate, 0}` | SENT | SENT (`:1283`) | Keep (check `layer_id` if FW rejects) |
| 10 | `0x02006007` (`MAX_BITRATE`) | `{max_br, 0}` | **SENT** | **NOT IN `vidc_hfi_helper.h` OR `hfi_packetization.c`!** | **REMOVE** |
| 11 | `0x02006008` (`SYNC_FRAME_SEQUENCE_HEADER`) | `{1}` | SENT | SENT (`:1243`) | Keep |
| 12 | `0x00201001` (`BUFFER_COUNT_ACTUAL`) | `{buf_type, actual, min_host}` | **MISSING** | SENT (`:1121`) before `LOAD_RESOURCES` | **ADD after `GET BUFFER_REQUIREMENTS`** |

### 3.5 Buffer Setup & Frame Packets

- **`SESSION_GET_PROPERTY` (`0x00211009`)** for `HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS (0x00202001)`: `{20, 0x00211009, sid, 1, 0x00202001}`. **MATCH**.
- **`struct hfi_buffer_requirements`** (8 words): `[0]=type, [1]=size, [2]=region_size, [3]=count_min, [4]=count_min_host, [5]=count_actual, [6]=contiguous, [7]=alignment`. **MATCH** (`[5]`/`[7]` agree).
- **`SESSION_SET_BUFFERS` (`0x00011002`)**:
  - `INPUT (1)`: `vayu-r-oss` `venus_hfi.c:2667` **SKIPS** `SET_BUFFERS` for `HAL_BUFFER_INPUT`! → **Skip for ENC**.
  - `OUTPUT (2)`: `{addr, 0}` pairs (`extra_data_size = 0`). **MATCH**.
  - `INTERNAL_{SCRATCH,SCRATCH_1,SCRATCH_2,PERSIST,PERSIST_1} (6,7,8,4,5)`: 1 address per packet, `size = req[type].size`. **MATCH**.
- **`SESSION_LOAD_RESOURCES (0x00211001)`** → **`SESSION_START (0x00211002)`** → **`FILL_BUFFER (0x00211005, 44 B)`** (prime all `g_output[]`) → **`EMPTY_BUFFER (0x00211004, 64 B)`** (uncompressed plane0 NV12) → **`FILL_BUFFER_DONE (0x00221008, ≥72 B)`** → **`STOP (0x00211003)`** → **`RELEASE_RESOURCES (0x0021100c)`** → **`SESSION_END (0x00010008)`**. All opcodes and word offsets **MATCH** `vayu-r-oss` byte-for-byte.
- **Note for future DEC:** `vayu_hfi_session_empty_buffer_compressed()` in `vayu_venus_hfi_ext.h` is `56 B` (14 words), omitting `extra_data_buffer` (`60 B` / 15 words in `vayu-r-oss` `vidc_hfi.h:411`).

---

## 4. Exact Byte-Level Fix Specification for Wave-2 (`F46-08`)

1. **`bsd/dev/vayu_venus.c` — Disable `SYS_PING` on VPU5 (`hfi_exchange()` `:2474` & `IOC_RESET` `:4149`):**
   - In `hfi_exchange()`: send only `SYS_INIT`, `SYS_DEBUG_CONFIG`, `SYS_CODEC_POWER_PLANE_CTRL`, `SYS_GET_PROPERTY(IMAGE_VERSION)`. Do **not** send `SYS_PING (0x00210002)` (gate behind `g_ping` boot-arg defaulting to `0`).
   - In `VAYU_VENUS_IOC_RESET`: drop `SYS_PING`; after closing any active session & resetting the pool, check `g_firmware_up && g_queues_ready && !smmu_faults()` and set `g_vt_state = VAYU_VENUS_STATE_READY`.
2. **`bsd/dev/vayu_venus.c` — Fix `hfi_wait()` fatal classification (`:2659–2662`):**
   - Always log `vayu-venus: 2: HFI: EVENT_NOTIFY: session %#x, event %#x, data %#x/%#x` AND call `show_sfr()`.
   - Only set `g_hfi_fatal = true` on `VAYU_HFI_EVENT_SYS_ERROR (0x1)` (global firmware crash) OR `VAYU_HFI_EVENT_SESSION_ERROR (0x2)` **when `session == g_session`** and `data0` is NOT one of the non-fatal codes (`HFI_ERR_SESSION_INVALID_SCALE_FACTOR = 0x1012`, `HFI_ERR_SESSION_UPSCALE_NOT_SUPPORTED = 0x1013`).
   - Keep `g_vt_state = VAYU_VENUS_STATE_FAULT (2)` **only** for `SYS_ERROR` or `smmu_faults() != 0`; a single bad `SESSION_OPEN` must return `EIO` without permanently bricking `/dev/vayu-venus`!
3. **`bsd/dev/vayu_venus.c` — Align ENC properties & `SET_BUFFERS` with `vayu-r-oss`:**
   - Remove `VAYU_HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_INFO (0x00001002)` and `VAYU_HFI_PROPERTY_CONFIG_VENC_MAX_BITRATE (0x02006007)` from both `venus_session_properties()` and `vt_session_open_locked()` (behind a boot-arg flag if A/B desired).
   - Send `HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL (0x00201001)` (`{buf_type, count_actual, count_min_host}`) for `INPUT` and `OUTPUT` right after `venus_buffer_requirements(req)` and before `venus_input_and_output(req)`.
   - Send `HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT (0x00001005)` for H.264 too (`profile = 0x08` High / `0x01` Baseline, `level = 0x100` L5.1).
   - In `venus_input_and_output()`: skip `SET_BUFFERS` for `VAYU_HFI_BUFFER_INPUT` when encoding (`g_vt_cfg.dir == VAYU_VENUS_DIR_ENC` / `step_m2`), matching `vayu-r-oss` `venus_hfi.c:2667`.
4. **`bsd/dev/vayu_venus.c` — Full M2/VT diagnostics:**
   - At entry/exit of `vt_session_open_locked()`, log:
     - `vayu-venus: 2: VT SESSION_INIT sid=%#x dir=%u codec=%#x %ux%u@%ufps br=%u`
     - On `hfi_wait` failure or `vayu_hfi_session_init_done` failure: dump `size`, raw words `p[0..4]`, `session`, **`error` in hex (`%#x`)**, `properties`, and call `show_sfr()`.
   - Fix `venus_down()` (`:4211`) and `vayu_venus_quiesce()` (`:4239`) to mask `WRAPPER_INTR_MASK` to `0x1f6` (not `0`), and update `vt_register_dev()` `:4201` log to print `WRAPPER_INTR_MASK=%#x`.
   - Bump default encode clock option from `200 MHz` to `225` or `300 MHz` (`sm8150-vidc.dtsi:52`: `{225, 300, 365, 432, 480}` MHz) as a separate single-variable A/B if needed once `SESSION_OPEN` passes.
5. **Verification probe (`probe_i27_f45_hw_encode.py`):**
   - Attach a `5140` drain thread saving to `i27-f45-hwenc/i27_f45_hwenc_5140.log` so every `vayu-venus: 2:` line and `SFR:` is captured on disk alongside pulled `.mp4` files.
   - Test sequence: `venus_vt_ctl --probe` → `--codec hevc 1280x720 10f` → `--codec hevc 540x1200 6f` → `--codec h264 1280x720 6f` → `ffprobe` verify.

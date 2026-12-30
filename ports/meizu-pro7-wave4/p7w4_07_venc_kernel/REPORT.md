# P7W4-07 Engineering Report — Meizu PRO 7 (`MT6757CD`) XNU-8796 Hardware H.264 Video Encoder (`VENC`) Kernel Driver

Scope: **Meizu PRO 7 Standard (`pro7s` / `M1792L`, MediaTek `MT6757CD` / Helio P25)** on HakiOS / XNU-8796 (`bsd/dev/mtk_pro7_venc.c`).

Serves both **iOS Screen Recording (`replayd` / `pro7_screenrec` at `540×960` and `1080×1920` @ 30fps)** and **Camera `1080p30` video recording** using hardware H.264 encoding to keep CPU load low across 8× Cortex-A53 cores.

---

## 1. Deliverables Summary

All files reside exclusively under `/work/port/meizu-pro7-wave4/p7w4_07_venc_kernel/`:

| File | Role |
|---|---|
| `mtk_pro7_venc_logic.h` | Pure freestanding C11 (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`) driver logic: verified MT6757CD MMIO register constants (`file:line` citations), boot-arg-gated power-on/off FSM (`SYS_DIS`/`TOPAXI_PROT` -> `SYS_VEN` 4-bank MTCMOS -> `TOPCKGEN` -> `VENC_GCON` inverse CG -> `SMI_LARB3` non-sec PA-bypass -> `VENC` soft reset), ITU-T H.264 Baseline/Main/High (`profile_idc` 66/77/100, `level_idc` 31/40/41) Exp-Golomb UE/SE Annex-B + `avcC` SPS/PPS synthesizer with exact 4:2:0 cropping, CBR/VBR QP rate controller (`qp 18..46`, IDR cadence, scene-change/window clamp, zero div-by-zero), bounded IRQ wait + timeout soft-reset recovery, and `/dev/meizu-venc` ioctl ABI + multi-session manager. |
| `mtk_pro7_venc.c` | XNU-8796 `bsd/dev/` kernel driver strictly gated on boot-arg `meizu_venc=1` (default `0` -> **0 MMIO maps, 0 MMIO reads/writes, 0 devfs nodes, 0 overhead** on QEMU/`vayu`), exposing `/dev/meizu-venc` only when `meizu_venc=1`, `SYSCTL_DECL(_kern_meizu)` + `sysctl kern.meizu.venc`, `mtk_pro7_venc_init()`, `mtk_pro7_venc_quiesce()`, using `delay()` only (never `clock_delay_usec`). |
| `test_p7w4_07_venc.c` | Host C11 ASan/UBSan test suite (`8` suites, `712` assertions) with simulated 7-block MT6757CD MMIO bank + independent ITU-T H.264 RBSP/Exp-Golomb/SPS/PPS/`avcC` decoder verifying zero-MMIO default gate, power-on/off ordering, inverse `VENC_GCON`, `SMI_LARB3` PA-bypass, exact cropping (`544->540`, `1088->1080`), CBR/VBR convergence, fault-injected timeout/overflow reset recovery, and clean quiesce. |
| `REPORT.md` | Verified register table, `/dev/meizu-venc` ioctl ABI, test counts, and `xnu-clang` Mach-O 0-PAN/0-LSE proof. |

---

## 2. Verified `MT6757CD` Hardware Register Table

Cross-verified read-only against:
- `[D1]` `/work/port/meizu-ios-research/pro7s-stock-boot-dtb.dts`
- `[K1]` `lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757-pg.c`
- `[K2]` `lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757.c`
- `[K3]` `lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/videocodec/mt6757/videocodec_kernel_driver.c`
- `[K4]` `lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/{m4u_reg.h,m4u_platform.h,m4u_hw.c}`
- `[K5]` `lab-host:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_configuration.c`

### 2.1 MMIO Blocks & GICv3 Interrupts

| Block | Physical Base | Size | GIC SPI / INTID | Primary Citations (`file:line`) |
|---|---|---|---|---|
| `TOPCKGEN` | `0x10000000` | `0x1000` | — | `pro7s-stock-boot-dtb.dts:775`, `mtk_pro7_clk_pin_defs.h:47` |
| `INFRACFG_AO` | `0x10001000` | `0x1000` | — | `pro7s-stock-boot-dtb.dts:775`, `clk-mt6757-pg.c:149-151` |
| `SCPSYS / SPM` | `0x10006000` | `0x1000` | — | `pro7s-stock-boot-dtb.dts:775`, `clk-mt6757-pg.c:128-137` |
| `MMSYS_CONFIG` | `0x14000000` | `0x1000` | — | `pro7s-stock-boot-dtb.dts:2281`, `clk-mt6757.c:1273, 1287` |
| `VENC_GCON` | `0x17000000` | `0x1000` | — | `pro7s-stock-boot-dtb.dts:3747-3753`, `clk-mt6757.c:1150-1166` |
| `SMI_LARB3` | `0x17001000` | `0x1000` | SPI `0xD8` (`216`) -> INTID `248` (level-low `0x08`) | `pro7s-stock-boot-dtb.dts:3755-3759` |
| `VENC` | `0x17002000` | `0x1000` | SPI `0xD7` (`215`) -> INTID `247` (level-low `0x08`) | `pro7s-stock-boot-dtb.dts:3761-3765`, `videocodec_kernel_driver.c:177-178, 2366, 2451-2452` |

### 2.2 Key Control, Clock, MTCMOS, SMI LARB3 & VENC Registers

| Block | Register | Offset | Bits / Semantics | Citation (`file:line`) |
|---|---|---|---|---|
| `SCPSYS / SPM` | `POWERON_CONFIG_EN` | `+0x0000` | `(0x0B16 << 16) \| 1` enables SPM register writes | `clk-mt6757-pg.c:128, 161, 1040` |
| `SCPSYS / SPM` | `PWR_STATUS` / `_2ND` | `+0x0180` / `+0x0184` | `BIT(3)` = `SYS_DIS`, `BIT(21)` = `SYS_VEN` | `clk-mt6757-pg.c:129-130, 213, 218` |
| `SCPSYS / SPM` | `VEN_PWR_CON` | `+0x0304` | `[0]` RST_B, `[1]` ISO, `[2]` PWR_ON, `[3]` PWR_ON_2ND, `[4]` CLK_DIS, `[11:8]` 4-bank SRAM_PDN, `[15:12]` 4-bank SRAM_PDN_ACK | `clk-mt6757-pg.c:135, 163-167, 258-263, 1035-1119` |
| `SCPSYS / SPM` | `DIS_PWR_CON` | `+0x030C` | Parent domain (`SYS_DIS`), `[8]` SRAM_PDN, `[12]` ACK | `clk-mt6757-pg.c:137, 239-241, 772-808`; `videocodec_kernel_driver.c:536` |
| `INFRACFG_AO` | `INFRA_TOPAXI_PROTECTEN` / `STA1` | `+0x0220` / `+0x0228` | `DIS_PROT_BIT_MASK = BIT(1) \| BIT(2)` (`0x06`) | `clk-mt6757-pg.c:149-151, 189-192, 799-807` |
| `TOPCKGEN` | `CLK_CFG_1` / `_SET` / `_CLR` | `+0x0050` / `+0x0054` / `+0x0058` | `TOP_MUX_VENC` `[19:16]` (parent `mm_sel`), `BIT(23)` PDN; `CLK_CFG_UPDATE (+0x04)` `BIT(6)` | `clk-mt6757.c:206, 211-213, 519-521, 565-566` |
| `MMSYS_CONFIG` | `MMSYS_CG_CON0` / `SET0` / `CLR0` | `+0x0100` / `+0x0104` / `+0x0108` | `BIT(0)` = `SMI_COMMON` (standard polarity: CLR = ungate) | `clk-mt6757.c:1273, 1287`; `videocodec_kernel_driver.c:542` |
| `VENC_GCON` | `VENC_CG_CON` / `SET` / `CLR` | `+0x0000` / `+0x0004` / `+0x0008` | **INVERSE CG polarity (`CLK_GATE_INVERSE`)**: `SET` = ungate (`CON=1`), `CLR` = gate (`CON=0`). `BIT(0)` LARB3, `BIT(4)` VENC (`0x0011` H.264 mask), `BIT(8)` JPGENC, `BIT(12)` JPGDEC | `clk-mt6757.c:1150-1166, 1279, 1291, 1317` |
| `SMI_LARB3` | `SMI_LARB_OSTD_CTRL_EN` | `+0x0020` | Write `1` on LARB3 init | `smi_configuration.c:146` |
| `SMI_LARB3` | `SMI_LARB_NON_SEC_CON(p)` | `+0x0380 + 4*p` | `BIT(0) = F_SMI_NON_SEC_MMU_EN` (`0` = PA bypass, `1` = M4U). H.264 VENC ports: `0` RCPU, `1` REC, `2` BSDMA, `3` SV_COMV, `4` RD_COMV, `9` CUR_LUMA, `10` CUR_CHROMA, `11` REF_LUMA, `12` REF_CHROMA (`0x1E1F`). `0x0F80+` (`SEC_CON`) is TZ-only and never touched. | `m4u_reg.h:335-341`, `m4u_platform.h:64-76`, `m4u_hw.c:1416-1424` |
| `VENC` | `VENC_IRQ_STATUS` / `VENC_IRQ_ACK` | `+0x005C` / `+0x0060` | `0x01` SPS, `0x02` PPS, `0x04` FRM, `0x08` DRAM, `0x10` PAUSE, `0x20` SWITCH | `videocodec_kernel_driver.c:191-192, 204-209, 683-718, 2503-2504` |
| `VENC` | `VENC_CTRL` .. `VENC_SW_RESET` | `+0x0000` .. `+0x006C` | Core H.264 encode descriptor, DMA PAs, `IRQ_EN (+0x58)`, `BS_DMA_COUNT (+0x64)`, `HW_STATUS (+0x68)`, `SW_RESET (+0x6C)` | MTK H.264 VENC IP block (`0x17002000..0x17002FFF`) |
| `VENC` | `VENC_MP4_*` / `VENC_BYTE_COUNT` / `ZERO_COEF` | `+0x0664`..`+0x06E4` | Verified status/counter registers (`+0x680` byte count, `+0x688` zero coef) | `videocodec_kernel_driver.c:193-200` |

### 2.3 Critical Silicon Traps Handled

1. **`VENC_GCON` Inverse Clock-Gate Polarity**: Unlike `INFRACFG_AO`/`MMSYS`, `VENC_GCON` (`0x17000000`) uses `CLK_GATE_INVERSE` (`clk-mt6757.c:1158-1165, 1317`). Writing to `VENC_CG_SET (+0x04)` ungates (enables) clocks; writing to `VENC_CG_CLR (+0x08)` gates (disables) them.
2. **Sequential 4-Bank `SYS_VEN` SRAM Power-On**: `spm_mtcmos_ctrl_ven()` clears `VEN_SRAM_PDN` bits `8`, `9`, `10`, `11` one by one and polls `VEN_SRAM_PDN_ACK` bits `12`, `13`, `14`, `15` sequentially (`clk-mt6757-pg.c:1087-1115`).
3. **Display-Safe Power-Off**: `mtk_pro7_venc_power_off()` powers down `SYS_VEN` and gates `VENC_GCON`/`TOP_MUX_VENC`, but **never** powers off `SYS_DIS` or `MMSYS SMI_COMMON` so the live AMOLED display (`DISP_OVL0`/`DSI0`) is never disrupted.
4. **Strict Zero-Overhead Default (`meizu_venc=0`)**: When `meizu_venc=0` (default on QEMU/`vayu`/PRO 7 without opt-in), `mtk_pro7_venc_init()` performs **0 `ml_io_map()` calls, 0 MMIO reads/writes, 0 `cdevsw_add()`, and 0 `devfs_make_node()` calls**.
5. **XNU-8796 Timing Safety**: Uses `delay()` exclusively (`_delay` external symbol); zero references to `clock_delay_usec`.

---

## 3. H.264 SPS / PPS & `avcC` Cropping Verification

`mtk_pro7_venc_build_headers()` synthesizes ITU-T H.264 compliant Annex-B (`00 00 00 01 <SPS> 00 00 00 01 <PPS>`) and ISO/IEC 14496-15 `avcC` parameter sets (with EBSP `0x03` emulation prevention and VUI BT.709/BT.601 + timing info + `max_num_reorder_frames=0`) verified by an independent RBSP/Exp-Golomb decoder in `test_p7w4_07_venc.c`:

| Target Use Case | Visible (`W×H`) | Coded MB-Aligned (`W×H`) | `frame_cropping_flag` | `crop_right` | `crop_bottom` | Auto `level_idc` | Decoded Output |
|---|---|---|---|---|---|---|---|
| ScreenRec Half-Res | `540×960` | `544×960` (`34×60` MBs) | `1` | `2` (`4 px`) | `0` | `31` (3.1) | **`540×960`** |
| ScreenRec Full-Res | `1080×1920` | `1088×1920` (`68×120` MBs) | `1` | `4` (`8 px`) | `0` | `40` (4.0) | **`1080×1920`** |
| HD 720p30 | `1280×720` | `1280×720` (`80×45` MBs) | `0` | `0` | `0` | `31` (3.1) | **`1280×720`** |
| Camera 1080p30 | `1920×1080` | `1920×1088` (`120×68` MBs) | `1` | `0` | `4` (`8 px`) | `40` / `41` | **`1920×1080`** |

Supports Baseline (`profile_idc=66`, `constraint=0xC0`, CAVLC), Main (`77`, `0x40`, CABAC), and High (`100`, `0x00`, CABAC + 8×8 DCT + 4:2:0 `avcC` extension bytes `FD F8 F8 00`).

---

## 4. `/dev/meizu-venc` ioctl ABI

Device node `/dev/meizu-venc` (char, mode `0666`) is created **strictly** when `meizu_venc=1`. Magic: `'V'`.

| ioctl Command | Direction | Payload Struct | Purpose |
|---|---|---|---|
| `MEIZU_VENC_IOC_GET_CAPS` | `_IOR('V', 1, ...)` | `meizu_venc_caps_t` | ABI version, VENC PA (`0x17002000`), IRQ INTID (`247`), supported profiles/pixfmts/RC modes, QP bounds (`18..46`), max sessions (`4`). |
| `MEIZU_VENC_IOC_CREATE_SESSION` | `_IOWR('V', 2, ...)` | `meizu_venc_session_cfg_t` | Validates dimensions, powers on `SYS_VEN` (refcounted), initializes CBR/VBR RC & SPS/PPS/`avcC`, returns `session_id`, aligned dimensions, negotiated level. |
| `MEIZU_VENC_IOC_DESTROY_SESSION` | `_IOW('V', 3, ...)` | `uint32_t` (`session_id`) | Releases session slot; powers off `SYS_VEN` when last active session closes. |
| `MEIZU_VENC_IOC_GET_HEADERS` | `_IOWR('V', 4, ...)` | `meizu_venc_headers_t` | Returns both Annex-B (`annexb[]`, `annexb_len`) and ISO `avcC` (`avcc[]`, `avcc_len`) plus raw `sps_len`/`pps_len`. |
| `MEIZU_VENC_IOC_ENCODE_FRAME` | `_IOWR('V', 5, ...)` | `meizu_venc_encode_req_t` | Selects IDR/P + QP via RC, programs VENC DMA PAs, waits bounded IRQ (`FRM`/`DRAM`), updates RC, returns `bytes_used`, `qp_used`, `is_idr`, `irq_status`, `status`; auto-recovers via soft-reset + next-frame IDR on timeout/overflow. |
| `MEIZU_VENC_IOC_REQUEST_IDR` | `_IOW('V', 6, ...)` | `uint32_t` (`session_id`) | Forces next encoded frame on session to be an IDR keyframe. |
| `MEIZU_VENC_IOC_GET_STATS` | `_IOWR('V', 7, ...)` | `meizu_venc_stats_t` | Returns global HW telemetry (power state, frames, timeouts, overflows, resets) and optional per-session RC metrics (`current_qp`, `avg_bitrate_bps`, `idr_count`, `p_frame_count`, `scene_change_count`, `total_bits`). |

Sysctl telemetry: `sysctl kern.meizu.venc` (read-only string registered under `SYSCTL_DECL(_kern_meizu)`).

---

## 5. Verification Results (Build VM `build-host`, Isolated `mktemp` Dir)

| Check | Toolchain & Flags | Result |
|---|---|---|
| Host test suite (GCC) | `gcc 11.4.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch x86_64 -R`) | **PASS — `8/8` suites, `712/712` assertions, `0` failed** |
| Host test suite (Clang) | `clang 14.0.0 -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch x86_64 -R`) | **PASS — `8/8` suites, `712/712` assertions, `0` failed** |
| Freestanding header (`-DKERNEL`) | `clang 14.0.0` + `aarch64-linux-gnu-gcc 11.4.0` (`-DKERNEL -ffreestanding -std=c11 -Wall -Wextra -Wpedantic -Werror`) | **PASS — `0` warnings** |
| Real XNU-8796 ARM64 Mach-O compile | `xnu-clang` (Clang 18.1.8) using `i16-f12/tree` `bsd/DEVELOPMENT/.CFLAGS` (`+pan` stripped) + `-mcpu=cortex-a53 -mno-outline-atomics -Wall -Wextra -Werror` | **PASS — `Mach-O 64-bit arm64 object` (`199,680` B; `__TEXT,__text` `25,528` B; `__BOOTDATA,__init` `104` B; `__BOOTDATA,__init_entry_set` `72` B; `__DATA,__bss` `1,864` B)** |
| ARMv8.0-A ISA & Symbol audit | `llvm-objdump -d mtk_pro7_venc.o` (`6,414` disassembly lines) + `llvm-nm` | **PASS — `0` PAN, `0` LSE, `0` `clock_delay_usec` refs, `1` `_delay` ref, exports `_mtk_pro7_venc_init`, `_mtk_pro7_venc_quiesce`, `_sysctl__kern_meizu_venc`** |

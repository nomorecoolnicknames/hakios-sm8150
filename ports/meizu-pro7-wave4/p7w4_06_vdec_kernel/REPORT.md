# P7W4-06 Report: Meizu PRO 7 (`MT6757CD`) XNU-8796 Hardware Video Decoder (`VDEC`) Kernel Driver

## 1. Deliverables

All files are self-contained inside `/home/vlad/brawl2/meizu-pro7-wave4/p7w4_06_vdec_kernel/`:

1. [mtk_pro7_vdec_logic.h](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_06_vdec_kernel/mtk_pro7_vdec_logic.h) — Freestanding C11 (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`) implementing:
   - Verified `MT6757CD` `TOPCKGEN` / `INFRACFG_AO` / `SCPSYS` (`SYS_VDE` & `SYS_DIS`) / `MMSYS` (`SMI_COMMON`) / `VDEC_GCON` (**`CLK_GATE_INVERSE`**) / `SMI_LARB1` (7 VDEC DMA ports PA-bypass) / `VDEC` core register constants with exact primary-source `file:line` citations.
   - Safe Power-ON / Power-OFF FSM strictly gated on `meizu_vdec=1` (default `0` -> **0 MMIO reads, 0 MMIO writes**), preserving LK's `SYS_DIS` domain on quiesce.
   - Complete H.264 Annex-B (`0x000001`/`0x00000001`) & AVCC (`avcC` configuration record + length-prefixed NALU) bitstream parser with `0x000003` emulation-prevention RBSP unescaping, SPS (Baseline/Main/High profile, cropping, `max_num_ref_frames`), PPS, IDR/non-IDR slice header, plus HEVC 2-byte NAL header classifier (`VPS`/`SPS`/`PPS`/`IDR`/`CRA`/`TRAIL`/`SEI`) and VP9 uncompressed frame header classifier.
   - Bounded 16-slot DPB physical DMA frame manager supporting `MT21` (16×32 tiled) and linear `NV12` layouts, `32-byte` PA alignment enforcement, strict `1920×1088` (FHD) / `3840×2160` (UHD) overflow-safe bounds checks, refcount protection, and per-session flush.
   - Hardware job submission, verified MT6757 `dec_isr()` guard (`VDEC_GCON[0x0] & 0x10 == 0`, `VDEC_MISC[0xA4] & BIT(16)`, clear pulse `|0x11` then `&~0x10`), bounded IRQ wait, and watchdog timeout soft-reset recovery.
2. [mtk_pro7_vdec.c](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_06_vdec_kernel/mtk_pro7_vdec.c) — XNU-8796 `bsd/dev/` kernel driver exposing `/dev/meizu-vdec` (created **only** when `meizu_vdec=1`; default `0` -> **0 `ml_io_map()`, 0 MMIO, 0 devfs nodes, 0 overhead on QEMU/`vayu`**), `SYSCTL_DECL(_kern_meizu)`, `sysctl kern.meizu.vdec`, `mtk_pro7_vdec_init()`, `mtk_pro7_vdec_quiesce()`, `mtk_pro7_vdec_irq_handler()`, using `delay((int)us)` exclusively.
3. [test_p7w4_06_vdec.c](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_06_vdec_kernel/test_p7w4_06_vdec.c) — Host C11 ASan/UBSan test suite (`263` assertions) with simulated 7-block MT6757CD register bank and real-silicon AXI bus-hang fault detector.
4. [REPORT.md](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_06_vdec_kernel/REPORT.md) — This report.

---

## 2. Verified `MT6757CD` (`pro7s`) `VDEC` Hardware Register Table

Primary sources audited read-only:
- `[D1]` `/home/vlad/brawl2/meizu-ios-research/pro7s-stock-boot-dtb.dts`
- `[K1]` `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/videocodec/mt6757/videocodec_kernel_driver.c`
- `[K2]` `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757.c`
- `[K3]` `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/clk/mediatek/clk-mt6757-pg.c`
- `[K4]` `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_reg.h`
- `[K5]` `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/m4u/mt6757/m4u_port.h`
- `[K6]` `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_configuration.c`
- `[K7]` `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/smi/smi_reg.h`
- `[K8]` `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/misc/mediatek/videocodec/include/hal_api.h`

| Block | Physical Base | Size | Key Registers / Bits | Provenance (`file:line`) |
| --- | --- | --- | --- | --- |
| **TOPCKGEN** | `0x10000000` | `0x2000` | `CLK_CFG_1` (`0x50`/`0x54`/`0x58`): `TOP_MUX_VDEC` shift `8` width `3` (`3=syspll1_d2`, `4=syspll1_d4`), PDN `BIT(15)`, `CLK_CFG_UPDATE` (`0x04`) `BIT(5)` | `[K2:211-213, 331-339, 563-564]`, `[D1:3728-3729]` |
| **INFRACFG_AO** | `0x10001000` | `0x1000` | `INFRA_TOPAXI_PROTECTEN` (`0x220`), `STA1` (`0x228`), `DIS_PROT_BIT_MASK = BIT(1)\|BIT(2)` | `[K3:149-151, 799-807]` |
| **SCPSYS / SPM** | `0x10006000` | `0x1000` | `POWERON_CONFIG_EN` (`0x000` = `0x0B160001`), `PWR_STATUS`/`2ND` (`0x180`/`0x184`), `VDE_PWR_CON` (`0x300`, `STA=BIT(7)`, `SRAM_PDN=BIT(8)`, `ACK=BIT(12)`), `DIS_PWR_CON` (`0x30C`, `STA=BIT(3)`) | `[K3:128-137, 213-257, 970-1033]` |
| **MMSYS_CONFIG** | `0x14000000` | `0x1000` | `CG_CON0`/`SET0`/`CLR0` (`0x100`/`0x104`/`0x108`), `BIT(0)` = `MT_CG_DISP0_SMI_COMMON` (`0=ON`) | `[K1:464]`, `mtk_pro7_clk_pin_defs.h:260-269` |
| **VDEC_GCON** | `0x16000000` | `0x10000` | **INVERSE polarity!** `VDEC_CKEN_SET`/`STA` (`0x000`), `VDEC_CKEN_CLR` (`0x004`), `LARB_CKEN_SET`/`STA` (`0x008`), `LARB_CKEN_CLR` (`0x00C`), `BIT(0)=1` ungates; `GCON[0x000] & 0x10 == 0` active guard | `[D1:3725-3733]`, `[K2:1133-1148, 1277-1315]`, `[K1:608-612]` |
| **SMI_LARB1** | `0x16010000` | `0x10000` | `SMI_LARB_STAT` (`0x000`, `0=idle`), `SMI_LARB_NON_SEC_CONx(p)` (`0x380 + 4*p`, `p=0..6`: `MC_EXT`, `PP_EXT`, `VLD_EXT`, `AVC_MV_EXT`, `PRED_RD_EXT`, `PRED_WR_EXT`, `PPWRAP_EXT`), `BIT(0)=0` PA-bypass; IRQ SPI `0xDC` (GIC `252`, level-low) | `[D1:3735-3739]`, `[K4:335-336]`, `[K5:31-37]`, `[K6:1976-1979]`, `[K7:344-360]` |
| **VDEC Core** | `0x16020000` | `0x10000` | `VDEC_MISC` (`+0x0000`), `VDEC_VLD` (`+0x1000`), `VDEC_MC` (`+0x2000`), `VDEC_AVC_VLD` (`+0x3000`), `VDEC_PP` (`+0x5000`); `VDEC_MISC[0x00A4]` (`41*4`): `BIT(16)` `DEC_DONE`, clear via `\|0x11` then `&~0x10`; IRQ SPI `0xDB` (GIC `251`, `IRQF_TRIGGER_LOW`) | `[D1:3741-3745]`, `[K1:213-214, 614-639, 2359, 2513-2514]`, `[K8:74-83]` |
| **M4U** | `0x10205000` | `0x1000` | Bypassed via `SMI_LARB1` `NON_SEC_CONx[0]=0`; IRQ SPI `0x93` (GIC `179`) | `[D1:2203-2210]`, `[K4:335-336]` |

> **Provenance note:** All power-domain (`SYS_VDE`/`SYS_DIS`), `TOPAXI_PROT`, `TOPCKGEN`, `MMSYS`, `VDEC_GCON`, `SMI_LARB1` 7-port PA-bypass, `VDEC_MISC[0x00A4]` IRQ status/clear handshake, and GIC SPI/INTID constants are directly verified from `pro7s-stock-boot-dtb.dts` and `pro7s-kernel-lts44`. In stock Android MT6757, `VDEC_VLD`/`VDEC_MC` per-frame job descriptors are programmed by userspace `libvcodec_oal.so` while the kernel owns power, clocks, `SMI_LARB1`, `LOCKHW`, and `WAITISR`; `mtk_pro7_vdec_logic.h` provides clean bounded VLD/MC command-slot offsets (`+0x10B4..+0x1108`, `+0x2000..+0x2010`) ready for hardware bring-up validation under `meizu_vdec=1`.

---

## 3. `/dev/meizu-vdec` Ioctl ABI (`MEIZU_VDEC_IOC_MAGIC = 'V'`, ABI `v1.0`)

Node `/dev/meizu-vdec` (`0660`, `root:wheel`) is registered **only** when boot-arg `meizu_vdec=1` is passed.

| Ioctl Command | Direction & Payload | Purpose |
| --- | --- | --- |
| `MEIZU_VDEC_IOC_GET_CAPS` | `_IOR('V', 1, meizu_vdec_caps_t)` | Query codecs (`H.264`/`HEVC`/`VP9`), max `1920×1088` / `3840×2160`, `MT21`/`NV12`, 16 DPB slots, 7 LARB1 ports, GIC IRQ `251`, power state |
| `MEIZU_VDEC_IOC_CREATE_SESSION` | `_IOWR('V', 2, meizu_vdec_session_cfg_t)` | Allocate decoder session (`1..8`), validate codec/format/bounds, power ON `SYS_VDE` + `VDEC_GCON` + `SMI_LARB1` PA-bypass on first session |
| `MEIZU_VDEC_IOC_DESTROY_SESSION` | `_IOW('V', 3, uint32_t)` | Flush session DPB slots, free session; power OFF `SYS_VDE` cleanly when active session count reaches `0` |
| `MEIZU_VDEC_IOC_DECODE_FRAME` | `_IOWR('V', 4, meizu_vdec_decode_req_t)` | Parse optional inline Annex-B/`avcC`/HEVC/VP9 header, allocate 32B-aligned DPB slot, submit HW decode job, optionally wait bounded IRQ |
| `MEIZU_VDEC_IOC_FLUSH` | `_IOW('V', 5, uint32_t)` | Flush all DPB slots for session and soft-reset VDEC + drain `SMI_LARB1` |
| `MEIZU_VDEC_IOC_WAIT_ISR` | `_IOWR('V', 6, meizu_vdec_wait_isr_t)` | Bounded wait (`<= 2000 ms`) for `VDEC_MISC[0xA4]` `BIT(16)` decode-done IRQ; triggers watchdog soft-reset recovery on timeout |
| `MEIZU_VDEC_IOC_GET_STATS` | `_IOR('V', 7, meizu_vdec_stats_t)` | Return power transitions, decoded/failed frames, IRQ/spurious/timeout/recovery counts, active sessions/DPB slots, MMIO read/write/blocked counts |

---

## 4. Verification Results (`build` VM, Ephemeral `$TD` Cleaned on Exit)

All host tests and XNU-8796 kernel compilations executed inside `TD=$(mktemp -d /mnt/rb3/hakios-spill/p7w4_06.XXXXXX)` with `trap "rm -rf $TD" EXIT` (zero binaries left in workspace):

| Check | Toolchain & Flags | Result |
| --- | --- | --- |
| **Host Unit Tests (GCC)** | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch $(uname -m) -R`) | **PASS — `263/263` assertions passed, `0` failed, `0` warnings, `0` ASan/UBSan findings** |
| **Host Unit Tests (Clang)** | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch $(uname -m) -R`) | **PASS — `263/263` assertions passed, `0` failed, `0` warnings, `0` ASan/UBSan findings** |
| **XNU-8796 Mach-O Compile** | `xnu-clang` + `i16-f12/tree` `bsd/DEVELOPMENT/.CFLAGS` (`+pan` stripped) + `-mcpu=cortex-a53 -mno-outline-atomics -Wall -Wextra -Werror` | **PASS — `Mach-O 64-bit arm64 object`, `214,368` bytes, `0` warnings, `0` errors** |
| **ARMv8.0-A Cortex-A53 ISA Audit** | `llvm-objdump -d mtk_pro7_vdec.o` | **PASS — `7,086` instructions, `0` PAN instructions, `0` LSE instructions** |
| **Symbol & Linkage Audit** | `llvm-nm mtk_pro7_vdec.o` | **PASS — `U _delay` (`0` `clock_delay_usec`), `U _sysctl__kern_meizu_children`, `S _sysctl__kern_meizu_vdec`, `T _mtk_pro7_vdec_init`, `T _mtk_pro7_vdec_quiesce`, `T _mtk_pro7_vdec_irq_handler`** |

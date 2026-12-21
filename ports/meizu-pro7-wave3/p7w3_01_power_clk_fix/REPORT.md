# P7W3-01 Report: Meizu PRO 7 (`MT6757CD`) Real-Silicon Clock-Gate, SCPSYS MTCMOS & Bus-Protect Pre-Flight Module

## 1. Deliverables

All deliverables are self-contained inside `/home/vlad/brawl2/meizu-pro7-wave3/p7w3_01_power_clk_fix/`:

1. [mtk_pro7_power_clk_logic.h](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_01_power_clk_fix/mtk_pro7_power_clk_logic.h) — Freestanding C11 (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`) implementing:
   - Exact MT6757CD SCPSYS MTCMOS power-on FSM (`SPM_POWERON_CONFIG_EN=0x0B160001` → `PWR_ON=1` → `PWR_STATUS` ACK → `PWR_ON_2ND=1` → `PWR_STATUS_2ND` ACK → `CLK_DIS=0` → `ISO=0` → `PWR_RST_B=1` → `SRAM_PDN=0` → `SRAM_PDN_ACK=0` → `INFRA_TOPAXI_PROT_EN` clear → `STA1=0`) and reverse power-off FSM.
   - `INFRA_SW_CG_{0,1,2}` SET/CLR/STA helpers with exact logical-I2C-bus-to-HW-CG mapping (I2C0..5 + `AP_DMA`), conditional `TOPCKGEN` mux PDN clearing, and `CAMSYS_CG_CLR` (`0x1FC1`).
   - Strictly read-only Display (`SYS_DIS`, `TOPAXI_PROT_STA1[1|2]`, `MM_CG0/1`, **inverted** `MMSYS_DUMMY_CG0` where `1=ON`, `AP_PLL_CON0` `MIPI26M_DSI0/1`) and MSDC0 (`SW_CG_1[2]`, `CLK_CFG_3[23]`) health probes with SCPSYS power-state guards so `0x14000000`/`0x1A000000` are never read while powered down.
   - Strict `meizu_clks_fix=0|1` write gate (default `0` = strictly read-only, 0 MMIO writes). Reuses exact verified constants from [mtk_pro7_clk_pin_defs.h](file:///home/vlad/brawl2/meizu-pro7-work/p7_10_pro7_clks_pins_runbook/mtk_pro7_clk_pin_defs.h).
2. [mtk_pro7_power_clk.c](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_01_power_clk_fix/mtk_pro7_power_clk.c) — XNU-8796 `bsd/dev/` kernel module with double-enforced `meizu_clks_fix` write interlock, mutex locking (`lck_mtx_*`), ARMv8.0 Cortex-A53 `dsb` MMIO barriers, XNU `delay((int)us)` (zero `clock_delay_usec`), `SYSCTL_DECL(_kern_meizu)` (no duplicate `SYSCTL_NODE`), and read-only `sysctl kern.meizu.clks_status`.
3. [test_p7w3_01_power_clk.c](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_01_power_clk_fix/test_p7w3_01_power_clk.c) — Host C11 ASan/UBSan test suite with simulated 6-block MT6757CD MMIO bank and hardware bus-hang fault detector covering all 6 subsystems, exact I2C0..5 logical→HW bits, inverted `MMSYS_DUMMY_CG0`, all 7 timeout paths, warm-return quiesce, and strict 0-write guarantee when `meizu_clks_fix=0`.
4. [REPORT.md](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_01_power_clk_fix/REPORT.md) — This report.

---

## 2. Verification Results (Build VM)

All tests and kernel compilations ran inside `TD=$(mktemp -d /mnt/rb3/hakios-spill/p7w3_01.XXXXXX)` with `trap "rm -rf $TD" EXIT` (zero binaries left in workspace):

| Check | Toolchain & Flags | Result |
| --- | --- | --- |
| **Host Unit Tests (GCC)** | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch -R`) | **PASS — `166/166` assertions passed, `0` failed, `0` warnings, `0` ASan/UBSan findings** |
| **Host Unit Tests (Clang)** | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` (`setarch -R`) | **PASS — `166/166` assertions passed, `0` failed, `0` warnings, `0` ASan/UBSan findings** |
| **XNU-8796 Mach-O Compile** | `xnu-clang` + XNU-8796 `DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/.CFLAGS` (`+pan` stripped) + `-mcpu=cortex-a53 -mno-outline-atomics -Wall -Wextra -Werror` | **PASS — `Mach-O 64-bit arm64 object`, `104,784` bytes, `0` warnings, `0` errors** |
| **ARMv8.0-A Cortex-A53 ISA Audit** | `llvm-objdump -d mtk_pro7_power_clk.o` | **PASS — `2,498` instructions, `0` PAN instructions, `0` LSE instructions** |
| **Symbol & Linkage Audit** | `llvm-nm mtk_pro7_power_clk.o` | **PASS — `U _delay`, `U _sysctl__kern_meizu_children`, `S _sysctl__kern_meizu_clks_status`, all 9 `T _mtk_pro7_clk_*` APIs exported** |

---

## 3. Exact Driver Call-Site Integration Table

All 6 real-silicon bus-hang traps map cleanly to single pre-flight calls before the first MMIO register access in each driver:

| # | Subsystem & Bus-Hang Trap | Driver File & Function | Exact Insertion Point | Pre-Flight API Call & Required Action |
| --- | --- | --- | --- | --- |
| **1** | **I2C0..5 + AP_DMA** (`I2C0=CG0[11]`, `I2C1=CG2[22\|21]`, `I2C2=CG2[24\|23]`, `I2C3=CG2[7]`, `I2C4=CG2[20\|19]`, `I2C5=CG0[14]`, `AP_DMA=CG1[18]`) | [mtk_meizu_i2c.c](file:///home/vlad/brawl2/meizu-ios-work/mz07_i2c_touch_mback_pwrap/mtk_meizu_i2c.c#L75-L105) (`map_bus_slot`) | Immediately after `ml_io_map()` succeeds (line 93), before `s->valid = true` / any PIO transfer | `if (mtk_pro7_clk_enable_i2c_bus(bus_id) != 0) return MZ07_ERR_IO;` |
| **2** | **SSUSB / MTU3** (`INFRA_SW_CG_2[1]` `SSUSB_TOP_CG` + `CLK_CFG_7` PDN bits) | [mtk_mtu3.c](file:///home/vlad/brawl2/meizu-ios-work/mz05_usb_mtu3_musb/mtk_mtu3.c#L825-L838) (`mtk_mtu3_xnu_map`) | Immediately before `ml_io_map()` / `mtk_mtu3_init()` touches `0x11280700` IPPC (line 827) | `if (mtk_pro7_clk_enable_ssusb() != 0) return NULL;` |
| **3** | **Audio AFE** (`SCPSYS SYS_AUDIO 0x10006314`, `STA=24`, `SRAM=0xF<<8/12` + `SW_CG_1[25]` `AUDIO_CG`) | [mtk_meizu_afe.c](file:///home/vlad/brawl2/meizu-ios-work/mz08_audio_afe_cs43130/mtk_meizu_afe.c#L438-L472) (`mtk_meizu_afe_init`) | After `ml_io_map(0x11220000)` and before `mtk_afe_init()` touches `AUDIO_TOP_CON0` (line 469) | `if (soc == MTK_AFE_SOC_MT6757 && mtk_pro7_clk_enable_audio() != 0) return;` |
| **4** | **Camera SENINF / CAMSV** (`SYS_ISP 0x10006308` + `SYS_CAM 0x10006344` + `CAMSYS_CG_CLR 0x1A000008 = 0x1FC1`) | [mtk_meizu_camera.c](file:///home/vlad/brawl2/meizu-ios-work/mz10_camera_seninf_imx386/mtk_meizu_camera.c#L192-L212) (`meizu_power_on`) | Before `mtk_smi_larb2_set_pa_mode()` touches `0x1A001000` / `0x1A040000` / `0x1A050000` (line 206) | `if (ctx->ops.soc == MTK_CAM_SOC_MT6757 && mtk_pro7_clk_enable_camera() != 0) return EIO;` |
| **5** | **CONSYS / BTIF** (`SYS_CONN 0x1000632C`, `STA=1` + `TOPAXI[13\|14]` + `SW_CG_0[31]` `BTIF` + `SW_CG_1[18]` `AP_DMA`) | [mtk_meizu_btif_connsys.c](file:///home/vlad/brawl2/meizu-ios-work/mz11_modem_ccci_connsys/mtk_meizu_btif_connsys.c#L350-L358) (`mtk_meizu_btif_connsys_init`) | After `ml_io_map()` and before `conn_mmio_rd32(g_conn.btif_va, MTK_BTIF_REG_LSR, ...)` (line 355) | `if (g_conn.soc.soc == MTK_CONNSYS_SOC_MT6757_PRO7 && mtk_pro7_clk_enable_consys() != 0) return;` |
| **6a** | **Main Display** (`SYS_DIS[3]`, `TOPAXI[1\|2]`, `MM_CG0/1`, inverted `MM_DUMMY_CG0[15\|19]`, `AP_PLL_CON0[16]`) | [mtk_meizu_fb.c](file:///home/vlad/brawl2/meizu-ios-work/mz04_display_rear_amoled/mtk_meizu_fb.c#L209-L217) (`mtk_meizu_fb_init`) | Before `ml_io_map()` / OVL0+RDMA0+DSI0 MMIO touches on PRO 7 (line 211) | `if (g_fb_ctx.boot_meizu_fb == 1U && mtk_pro7_clk_check_display(false) != 0) return -19;` |
| **6b** | **Rear AMOLED** (`SYS_DIS[3]`, `TOPAXI[1\|2]`, `MM_CG0/1`, inverted `MM_DUMMY_CG0[16\|20]`, `AP_PLL_CON0[17]`) | [mtk_pro7_rear_amoled.c](file:///home/vlad/brawl2/meizu-ios-work/mz04_display_rear_amoled/mtk_pro7_rear_amoled.c#L257-L263) (`mtk_pro7_rear_init`) | Before `ml_io_map()` / OVL1+RDMA1+DSI1 MMIO touches (line 258) | `if (mtk_pro7_clk_check_display(true) != 0) return ENXIO;` |
| **6c** | **MSDC0 / eMMC** (`INFRA_SW_CG_1[2]` `MSDC0_CG` + `CLK_CFG_3[23]` `MSDC50_0_PDN`) | [mtk_meizu_emmc.c](file:///home/vlad/brawl2/meizu-ios-work/mz06_emmc_msdc/mtk_meizu_emmc.c#L601-L613) (`meizu_emmc_root`) | Before `mtk_msdc_ctrl_init()` / GPT reads on `MT6757CD` (line 602) | `if (soc == MTK_MSDC_SOC_MT6757CD && mtk_pro7_clk_check_msdc0() != 0) return ENXIO;` |
| **Reg** | **Init & Warm-Return Quiesce** | [mtk_pro7_registry.c](file:///home/vlad/brawl2/meizu-pro7-work/p7_01_unified_kernel/mtk_pro7_registry.c#L215-L345) (`mtk_pro7_registry_bsd_input_hook`, `mtk_pro7_quiesce_all`) | Early in `bsd_input_hook()` and at end of `mtk_pro7_quiesce_all()` (before `mtk_meizu_loader_return_quiesce()`) | `(void)mtk_pro7_clk_init();` / `mtk_pro7_clk_quiesce();` |

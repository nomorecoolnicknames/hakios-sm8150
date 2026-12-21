# Task P7-06 Report — Meizu PRO 7 (`MT6757CD`) `SPI0` + Goodix `mTouch`/`mBack` + Microtrust `uTOS` TEE Audit

## 1. Deliverables Summary

All deliverables live exclusively inside `/home/vlad/brawl2/meizu-pro7-work/p7_06_pro7_spi_mback_tee/`:

1. [mtk_pro7_spi_mback_logic.h](file:///home/vlad/brawl2/meizu-pro7-work/p7_06_pro7_spi_mback_tee/mtk_pro7_spi_mback_logic.h) — Pure freestanding C11 header (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`) implementing:
   - Exact verified `MT6757` **`SPI0 @ 0x1100A000`** polled-PIO full-duplex master (32-byte hardware FIFO, `SPI_CFG0` CS setup/hold, `SPI_CFG2` `enhance_timing` SCK high/low, `SPI_CFG1` packet len/idle/tick_dly, `SPI_PAD_SEL = 0`, `CPOL`/`CPHA`/endianness, multi-chunk `PAUSE_EN` + `ACT`/`RESUME` CS hold for `>32B`, bounded `SPI_STATUS0` polling, timeout `SPI_CMD_RST` recovery, DMA bits strictly `0`).
   - **Goodix REE SPI protocol & sensor probe** (`0xF0` addr write, `0xF1` read, `0x0000` vendor ID, `0x4220` 9p version, strict all-`0x00`/all-`0xFF` bus-garbage rejection).
   - **`mBack` gesture engine (`meizu_mback_fsm_t`)** fusing physical PMIC `HOMEKEY` click + Goodix capacitive `GPIO10` IRQ / nav events into all 5 native iOS gestures (Light Tap → Back swipe / configurable Home, Double Light Tap → Reachability, Physical Click → `HAKIOS_BUTTON_HOME`, Double Physical Click → App Switcher, Long Press `>= 600 ms` → Siri / configurable Lock), with `F45-01` `WAIT_LIFT` + rising-edge debounce + stuck-HIGH fault suppression + physical-over-capacitive anti-collision.
   - Strict opt-in boot-arg gating (`meizu_spi=0|1`, `meizu_mback_cap=0|1`, `meizu_mback_phys=0|1`, all default `0` → zero hardware writes).
2. [mtk_pro7_spi.c](file:///home/vlad/brawl2/meizu-pro7-work/p7_06_pro7_spi_mback_tee/mtk_pro7_spi.c) — XNU-8796 `bsd/dev/` `MT6757` `SPI0` kernel module (`meizu_spi=0|1`, optional `meizu_spi_clks=0|1`).
3. [mtk_pro7_mback_goodix.c](file:///home/vlad/brawl2/meizu-pro7-work/p7_06_pro7_spi_mback_tee/mtk_pro7_mback_goodix.c) — XNU-8796 `bsd/dev/` Goodix `mTouch` + `mBack` kernel module (`meizu_mback_cap=0|1`, `meizu_mback_phys=0|1`, `meizu_mback_tap_home=0|1`, `meizu_mback_long_lock=0|1`, `meizu_mback_reset=0|1`, `sysctl kern.meizu.mback`, `/dev/hakios-touch` dispatch).
4. [UTOS_TOUCHID_AUDIT.md](file:///home/vlad/brawl2/meizu-pro7-work/p7_06_pro7_spi_mback_tee/UTOS_TOUCHID_AUDIT.md) — Exact forensic audit of Microtrust `uTOS` (`TEEI`, `BS.mt6755.D.2.2.1`) SMC64 FIDs, 32-bit PA NQ/FDRV shared memory, Stage-1 vs Stage-2 cache-coherency quirk, TA loading flow, Goodix TA confirmation, and realistic Touch ID vs Day-1 `MiniAppleKeyStore` + `mBack` engineering trade-off.
5. [test_p7_06_spi_mback.c](file:///home/vlad/brawl2/meizu-pro7-work/p7_06_pro7_spi_mback_tee/test_p7_06_spi_mback.c) — Host C11 ASan+UBSan verification suite with full simulated `MT6757 SPI0` register bank & Goodix slave responder.

---

## 2. Verified Hardware & Kernel Citations (`pro7s-stock-boot-dtb.dts` + `n8n` `pro7s-kernel-lts44`)

| Hardware / Subsystem | Exact Verified Value | Primary Source Citation |
| :--- | :--- | :--- |
| **`SPI0` MMIO Base / Size / IRQ** | `0x1100A000` / `0x1000` / GIC SPI `0x76` (118, INTID 150, level-low), `pad_macro = 0`, `src_clk = 109 MHz` (`0x67f3540`) | `pro7s-stock-boot-dtb.dts:2786-2807` |
| **`SPI0` Registers & `enhance_timing`** | `CFG0=0x00` (`CS_HOLD[15:0]`, `CS_SETUP[31:16]`), `CFG1=0x04` (`CS_IDLE[7:0]`, `PKT_LOOP[15:8]`, `PKT_LEN[25:16]`, `TICK_DLY[31:29]`), `TX_DATA=0x10`, `RX_DATA=0x14`, `CMD=0x18`, `STATUS0=0x1c` (COR), `STATUS1=0x20`, `PAD_SEL=0x24`, `CFG2=0x28` (`SCK_HIGH[15:0]`, `SCK_LOW[31:16]`), 32-byte FIFO | `n8n:/srv/forge/android/pro7s-kernel-lts44/drivers/spi/mediatek/mt6757/mtk_spi_hal.h:20-97`, `spi.c:767-781, 921-995, 1222-1263, 1283-1385` |
| **`SPI0` Clocks (TOPCKGEN + INFRACFG_AO)** | `TOP_MUX_SPI` (`spi_sel`): `CLK_CFG_2` (`0x060`/`_SET 0x064`/`_CLR 0x068`) shift `16`, width `2`, PDN bit `23`, `CLK_CFG_UPDATE (0x004)` bit `10`, parent 0 = `clk26m`; Gate `INFRACFG_AO_SPI0_CG` (ID `30 = 0x1e`): `MODULE_SW_CG_1` (`SET=0x88`, `CLR=0x8c`, `STA=0x94`) bit `1` | `n8n:drivers/clk/mediatek/clk-mt6757.c:206-216, 366-371, 574-575, 838-842, 909-910`; `include/dt-bindings/clock/mt6757-clk.h:161`; `pro7s-stock-boot-dtb.dts:757-764, 2792` |
| **`SPI0` & Goodix Pins (`GPIO @ 0x10005000`)** | `GPIO95` (`0x5f`) M1=`SPI0_MI`, `GPIO96` (`0x60`) M1=`SPI0_CSB`, `GPIO97` (`0x61`) M1=`SPI0_MO`, `GPIO98` (`0x62`) M1=`SPI0_CLK`; `GPIO10` (`0x0a`) M0=`fingerprint_irq` (EINT10 rising edge); `GPIO115` (`0x73`) M0=`reset_high/low` (5 ms active-low); `DIR=0x000`, `DOUT=0x100`, `DIN=0x200`, `MODE=0x300`, stride `0x10` | `pro7s-stock-boot-dtb.dts:1372-1435, 2030-2033, 4305-4320`; `n8n:drivers/pinctrl/mediatek/pinctrl-mtk-mt6757.h:1006-1055`, `pinctrl-mt6757.c:320-329` |
| **Goodix Sensor & REE SPI Protocol** | `GF5216` default (`CONFIG_GOODIX_FINGERPRINT=y`), SPI Mode 0 (`CPOL=0, CPHA=0, MSB, LENDIAN`), max 8 MHz (`0x7a1200`), power `rt5081_ldo` (`2.8-3.2 V`), wire protocol `0xF0` addr + `0xF1` read, `0x0000` vendorID (`0x0a`), `0x4220` 4B 9p version; `GF_KEY_ID_BACK=1 -> KEY_BACK`, `GF_IOC_NAV_EVENT` (`1..10`) | `n8n:arch/arm64/configs/pro7s_defconfig:637`; `drivers/input/fingerprint/goodix/gf_spi_tee.h:135-172, 231-233`; `gf_spi_tee.c:136-161, 356-368, 646-690, 840-949, 1304-1565`; `pro7s-stock-boot-dtb.dts:2799-2806, 4888-4896` |
| **Physical `mBack` Click (`HOMEKEY`)** | `keypad@10010000`: `mediatek,kpd-sw-rstkey = <0x66>` (`KEY_HOME = 102`), `mediatek,kpd-hw-rstkey = <0x11>` (`17` = PMIC `HOMEKEY`) | `pro7s-stock-boot-dtb.dts:2128-2144` |
| **Microtrust `uTOS` (`TEEI`)** | Version `"BS.mt6755.D.2.2.1"`, DTB `microtrust,utos` GIC SPI `0x125` (293) & `0x126` (294); SMC64 Fast `0xF4000000..0xF4000009`, Std `0x75000000..0x75000008`; 512 KiB `FP_SYS_NO=100` FDRV `/dev/teei_fp` `CMD_FP_CMD`; Stage-1-only cache flush rule (`boot_soter_flag == 0`) | `pro7s-stock-boot-dtb.dts:126-129`; `n8n:drivers/misc/mediatek/teei/V1.0/tz_driver/utos_version.h:3`, `include/nt_smc_call.h:19-140`, `include/utdriver_macro.h:20-65`, `include/utdriver_irq.h:15-24`, `include/teei_id.h:95-143`, `include/notify_queue.h:17-51`, `teei_fp.c:70-225`, `irq_register.c:119-215, 601-677`, `teei_client_main.c:580-945`, `teei_fp/fp_func.c:38-190`, `tz_vfs/vfsFun.c:82-220` |

---

## 3. Verification & Compile Metrics

All tests executed cleanly inside an ephemeral `mktemp -d /mnt/rb3/hakios-spill/p7_06.XXXXXX` workspace on `build` VM (`trap "rm -rf $TD" EXIT`, zero live trees mutated):

| Verification Check | Toolchain / Flags | Result | Key Metrics |
| :--- | :--- | :---: | :--- |
| **Host C11 Unit + Sim Suite (GCC)** | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` + `setarch x86_64 -R` | **PASS** | **7/7 tests, 3,113 assertions**, 0 warnings, 0 ASan/UBSan errors |
| **Host C11 Unit + Sim Suite (Clang)** | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -g -fsanitize=address,undefined` + `setarch x86_64 -R` | **PASS** | **7/7 tests, 3,113 assertions**, 0 warnings, 0 ASan/UBSan errors |
| **XNU-8796 Mach-O Build (`mtk_pro7_spi.c`)** | `xnu-clang -DKERNEL -mcpu=cortex-a53 -mno-outline-atomics -O2` (XNU-8796.121.2 headers) | **PASS** | `Mach-O 64-bit arm64 object`, **8,552 B**, **905 insns**, **`PAN=0`**, **`LSE=0`** |
| **XNU-8796 Mach-O Build (`mtk_pro7_mback_goodix.c`)** | `xnu-clang -DKERNEL -mcpu=cortex-a53 -mno-outline-atomics -O2` (XNU-8796.121.2 headers) | **PASS** | `Mach-O 64-bit arm64 object`, **13,792 B**, **1,011 insns**, **`PAN=0`**, **`LSE=0`** |

### Test Coverage Breakdown (`test_p7_06_spi_mback.c`)
1. `test_boot_arg_zero_write_gate`: confirms default `meizu_spi=0` executes **0 MMIO reads and 0 MMIO writes** across `reset`, `configure`, `xfer`, Goodix `read_reg`/`write_reg`, and `probe_sensor`.
2. `test_spi0_register_programming_and_validation`: validates `CFG0`, `CFG2` (`enhance_timing`), `CFG1`, `PAD_SEL`, Mode 0 & Mode 3 `CMD`, endianness, invalid-arg rejection, and `0` DMA bit violations.
3. `test_spi0_pio_1b_to_128b_multichunk`: verifies 20 transfer sizes (`1B..128B`) including exact 32-byte FIFO boundaries (`31/32/33/63/64/65/96/97/127/128B`), single CS assertion across multi-chunk `PAUSE_EN` + `ACT`/`RESUME`, NULL tx/rx handling, and `0` DMA violations.
4. `test_spi0_timeout_recovery`: injects stalled `STATUS0` mid-64B transfer, verifies bounded poll expiry → `SPI_CMD_RST` recovery → clean subsequent 64B transfer.
5. `test_goodix_spi_probe_and_bus_garbage_rejection`: verifies Goodix `0xF0`/`0xF1` vendor ID `0x0a` + 9p version readback, scratch write/read round-trip, and strict rejection of all-`0x00` and all-`0xFF` dead-bus frames.
6. `test_mback_all_five_gestures`: verifies Light Tap → Back swipe (and `tap_as_home=1` → Home), Double Light Tap → Reachability, Single Physical Click (with overlapping capacitive contact → anti-collision suppression!) → Home only, Double Physical Click → App Switcher only, Long Physical Press `>= 600 ms` → Siri (and `long_as_lock=1` → Lock), plus Goodix HAL tap injection.
7. `test_mback_wait_lift_anti_phantom_air_and_gate`: verifies `meizu_mback_cap=0` isolation, stuck-HIGH at boot fault latch + recovery, 200 single-sample EMI glitch rejections, 4+ s pocket continuous-hold fault suppression, 10,000 idle air ticks with 0 false triggers, and clean post-fault tap recovery.

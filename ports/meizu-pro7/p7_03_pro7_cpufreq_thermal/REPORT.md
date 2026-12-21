# Task P7-03 Report — Meizu PRO 7 (`MT6757CD`) CPUFreq, Mali GPU Clocks, Hardware Thermal Sensor & A53 Tuning

## 1. Deliverables Produced

All files are written strictly inside `/home/vlad/brawl2/meizu-pro7-work/p7_03_pro7_cpufreq_thermal/`:

1. [`mtk_pro7_cpufreq_thermal_logic.h`](file:///home/vlad/brawl2/meizu-pro7-work/p7_03_pro7_cpufreq_thermal/mtk_pro7_cpufreq_thermal_logic.h) — Freestanding C11 (`-DKERNEL` + host `-std=c11 -Wall -Wextra -Wpedantic -Werror`) PLL encoder/decoder, verified `MT6757CD` CPU/CCI/Mali OPP tables, `MT6355` PMIC voltage/slew & `VSRAM-VPROC` tracker, mode-gated DVFS safety executor (`mode 0/1/2`), `THERM_CTRL` eFuse calibration & 4-stage hysteretic throttle FSM, and Cortex-A53 `busy_floor` + proportional governor.
2. [`mtk_pro7_cpufreq_thermal.c`](file:///home/vlad/brawl2/meizu-pro7-work/p7_03_pro7_cpufreq_thermal/mtk_pro7_cpufreq_thermal.c) — XNU-8796 `bsd/dev/` kernel module with boot-args (`meizu_cpufreq=0|1|2`, `meizu_mali_mhz=N`, `meizu_thermal=0|1`, `meizu_cpufreq_turbo=0|1`, `meizu_cpufreq_busy_floor=N`, `meizu_cpufreq_gov_ms=N`), `kern.meizu.*` sysctls, weak `HakiosThermalReport()` integration, and clean `meizu_pro7_cpufreq_quiesce()`.
3. [`test_p7_03_cpufreq_thermal.c`](file:///home/vlad/brawl2/meizu-pro7-work/p7_03_pro7_cpufreq_thermal/test_p7_03_cpufreq_thermal.c) — 609-assertion host C11 ASan+UBSan verification suite.
4. [`REPORT.md`](file:///home/vlad/brawl2/meizu-pro7-work/p7_03_pro7_cpufreq_thermal/REPORT.md) — This technical report.

---

## 2. Verified Hardware Register & Driver Citations (`pro7s-stock-boot-dtb.dts` & `n8n:/srv/forge/android/pro7s-kernel-lts44`)

### 2.1 Critical Hardware Findings Caught During Source Inspection
1. **Main PMIC on PRO 7 Standard (`MT6757CD`) is `MT6355`, NOT `MT6351`:**
   - Earlier research (`M06`) assumed `MT6351DV`, whereas both the real PRO 7 stock DTB (`pro7s-stock-boot-dtb.dts:2113-2120` `mt6355 { status = "okay"; }`, lines `4494-4508` `buck_vgpu`/`buck_vproc11`, lines `4632-4638` `ldo_vsram_proc`) AND the vendor defconfig (`arch/arm64/configs/pro7s_defconfig:183` `CONFIG_MTK_PMIC_CHIP_MT6355=y`) prove `MT6355` is active.
   - Voltage steps differ from `MT6351`: on `MT6355`, `VPROC11` and `VGPU` start at **`406.25 mV`** (`0x632ea uV`, `6.25 mV/step`), and `VSRAM_PROC` starts at **`518.75 mV`** (`0x7ea5e uV`, `6.25 mV/step`) — NOT `600 mV` (`mtk_cpufreq.c:535-550`). Using `MT6351` encoding on `MT6355` would under-volt the SoC by `193.75 mV` and cause an immediate hard brownout!
2. **Mali-T880 MP2 GPU PLL on `MT6757` is `MMPLL_CON1` (`APMIXEDSYS + 0x244`):**
   - Verified in `mtk_clkmgr.h:68-70` (`MMPLL_CON1 = clk_apmixed_base + 0x244`) and `mtk_gpufreq.c:1496-1565, 1708-1713` (comments call it `MFGPLL`, registers write `MMPLL_CON1`).
   - Whenever `POSDIV` changes (e.g. `POST_DIV8` at `<375 MHz` ↔ `POST_DIV4` at `375..950 MHz` ↔ `POST_DIV2` at `1000 MHz`), `TOPCKGEN` `CLK_CFG_1[25:24]` (`0x10000050`) must transiently park on `UNIVPLL_D3` (`416 MHz`, `2'b11`) with `CLK_CFG_UPDATE[7]` (`0x10000004`) before rewriting `MMPLL_CON1` (`mtk_gpufreq.c:1463-1542`).
3. **Shared `VPROC11` + `VSRAM_PROC` Rail Across Cluster LL, Cluster L, and CCI:**
   - All three CPU domains share `MT6355_BUCK_VPROC11_CON1` (`0x101C`, bits `[6:0]`) and `MT6355_LDO_VSRAM_PROC_CON1` (`0x18AA`, bits `[6:0]`) (`mt6355_hw.h:324, 947, 5617-5619, 10660-10662`; `mtk_cpufreq.c:1775-1837, 1948-2046, 2190-2262`).
   - Required `VPROC11 = max(V(LL), V(L), V(CCI))`, with `VSRAM_PROC` tracking `VPROC11 + 100 mV` clamped to `[850 mV, 1050/1118.75 mV]` and stepped within `<= 275 mV` (`MAX_DIFF_VSRAM_VPROC - 25 mV`) per iteration (`mtk_cpufreq.c:121-126, 1957-2031`).
4. **Glitch-Free CPU `POSDIV` / `CKDIV1` Sequencing:**
   - When moving from `pos_div=2` (e.g. `1469 MHz` → VCO `2938 MHz`) to `pos_div=1` (`1664 MHz` → VCO `1664 MHz`), PCW **must** lower VCO first while `pos_div=2` stays active, and only then drop `pos_div` `2 -> 1` (`mtk_cpufreq.c:1703-1734`). Reversing that order transiently clocks Cluster L at `2.94 GHz` and crashes the core.

### 2.2 MMIO Base & Register Table (100% Verified)

| Subsystem | Physical Base | Register / Offset | Exact Source Citation |
|---|---|---|---|
| `TOPCKGEN` | `0x10000000` | `CLK_CFG_UPDATE` `+0x004`, `CLK_CFG_1` `+0x050`, `CLK_MISC_CFG_0` `+0x104` | `pro7s-stock-boot-dtb.dts:744`, `mtk_clkmgr.h:97-112`, `mtk_gpufreq.c:1463-1475` |
| `INFRACFG_AO` | `0x10001000` | `TOP_CKMUXSEL` `+0x000`, `CKDIV1_BIG` `+0x024`, `CKDIV1_SML` `+0x028`, `CKDIV1_BUS` `+0x02C` | `mtk_cpufreq.c:75-78, 1629-1638` |
| `APMIXEDSYS` | `0x1000C000` | `ARMPLL_LL_CON1` `+0x204`, `ARMPLL_L_CON1` `+0x214`, `MMPLL_CON1` (`MFGPLL`) `+0x244`, `CCIPLL_CON1` `+0x294`, `TS_CON0/1` `+0x600/+0x604` | `pro7s-stock-boot-dtb.dts:2090`, `mtk_cpufreq.c:71-73`, `mtk_clkmgr.h:56-85`, `tscpu_settings.h:501-504` |
| `PWRAP` | `0x1000D000` | `WACS2_EN` `+0x98`, `INIT_DONE2` `+0x9C`, `WACS2_CMD` `+0xA0`, `WACS2_RDATA` `+0xA4`, `WACS2_VLDCLR` `+0xA8` | `pro7s-stock-boot-dtb.dts:2103`, `pwrap_hal.h:233-237`, `pwrap_hal_v1.h:357-360`, `pwrap_hal.c:592-612` |
| `MT6355` (via `PWRAP`) | PMIC base `0x0000` | `VPROC11_CON1` `0x101C`, `VGPU_CON1` `0x1084`, `VSRAM_PROC_CON1` `0x18AA` (`mask 0x7F`) | `mt6355_hw.h:17, 324, 376, 947, 5617, 6049, 10660`, `pro7s-stock-boot-dtb.dts:4494-4508, 4632-4638` |
| `EFUSEC` | `0x10206000` | Thermal cal words: `WORD1` `+0x180` (`idx 45`), `WORD0` `+0x184` (`idx 46`), `WORD2` `+0x188` (`idx 47`) | `pro7s-stock-boot-dtb.dts:2212`, `tscpu_settings.h:131-133`, `mtk_tc.c:409-454` |
| `THERM_CTRL` | `0x1100B000` | `TEMPMONCTL0..2` `+0x000..0x008`, `TEMPMSR0..2` `+0x090..0x098`, `TEMPMSR3` `+0x0B8`, `PTPCORESEL` `+0x400` | `pro7s-stock-boot-dtb.dts:2810`, `tscpu_settings.h:510-568`, `mtk_tc.c:940-986, 1083-1115` |
| `AUXADC` | `0x11001000` | `AUXADC_CON0` `+0x000`, `CON1_SET/CLR` `+0x008/+0x00C` (CH11 thermal mux) | `pro7s-stock-boot-dtb.dts:2662`, `tscpu_settings.h:445-469`, `mtk_tc.c:1145-1168` |

### 2.3 Verified `MT6757` / `MT6757CD` OPP Tables (`mtk_cpufreq.c:142-355, 898-1156` & `mtk_gpufreq.c:149-176, 292-311`)

- **PRO 7 Stock DTB CPU clocks** (`pro7s-stock-boot-dtb.dts:142, 190`): `cpu@000..003` = `0x61a1e580` (**1638 MHz**), `cpu@100..103` = `0x8b799100` (**2340 MHz**).
- **Segment decoding** (`mtk_cpufreq.c:460-482`, `mtk_gpufreq.c:618-623`): `code = (devinfo[30] >> 5) & 0x7`:
  - `0` (`FY`, `MT6757`): LL `1638..221 MHz`, L `2340..442 MHz`, CCI `988..195 MHz` (`1025..600 mV`), Mali `900..270 MHz` (`900..612.5 mV`).
  - `1` (`FY2`, `MT6757T` / PRO 7 nominal): LL `1638..247 MHz` (OPP0 uses `1025 mV` per `OPP_TBL2` line 920), L `2340..494 MHz` (`1075..600 mV`), CCI `1014..195 MHz` (`1075..600 mV`), Mali Kibo+ `1000..270 MHz` (`900..612.5 mV`).
  - `3` or `7` (`FY3`, `MT6757CD` Kibo+ + `MT6355`): LL `1690..247 MHz`, L `2392..494 MHz`, CCI `1040..195 MHz` (`1118.75..600 mV`), Mali Kibo+ `1000..270 MHz`. Default keeps stock DT `1638/2340 MHz` cap unless `meizu_cpufreq_turbo=1`.

### 2.4 Verified `MT6757` Thermal Calibration Polynomial (`mtk_tc.c:83-96, 351-593, 917-937`)
- **4 Banks:** Bank 0 = CPU-LL (`TS_MCU1`), Bank 1 = CPU-L (`TS_MCU2`), Bank 2 = CCI (`TS_MCU1`, `TS_MCU2`), Bank 3 = GPU (`TS_MCU3`, `TS_MCU4`, `TS_MCU5`).
- **Exact Equation:**
  - `ge = ((adc_ge_t - 512) * 10000) / 4096`, `oe = adc_oe_t - 512`, `gain = 10000 + ge`
  - `x_roomt[s] = ((((o_vts[s] + 3350 - oe) * 10000) / 4096) * 10000) / gain`
  - `T_0.1C = (degc_cali * 5) - (((((raw - oe) * 10000 / 4096) * 10000 / gain - x_roomt[s]) * 15 / 18) * 1000 / (1528 ± o_slope * 10))`
  - `T_mC = T_0.1C * 100`
  - **Silicon rule (`mtk_tc.c:461-462`):** When eFuse `ID == 0` (TSMC), `o_slope` is forced to `0`; when `adc_cali_en_t == 0`, defaults (`ge_t=512`, `oe_t=512`, `o_vts=260`, `degc_cali=40`, `o_slope=0`) apply; out-of-range fields are clamped per `eDataCorrector()` (`mtk_tc.c:368-403`).

---

## 3. Voltage & Thermal Safety Architecture

| Boot-arg Mode | PLL Writes | PMIC (`VPROC11`/`VSRAM`/`VGPU`) Writes | Frequency Ceiling | Thermal Throttle |
|---|---:|---:|---|---|
| **`meizu_cpufreq=0`** *(DEFAULT)* | **0** | **0** | Read-only probe only | Read-only temp reporting |
| **`meizu_cpufreq=1`** *(Safe No-PMIC)* | Allowed (within cap) | **0** *(hard interlock)* | Fastest OPP with `V_opp <= boot_Vproc` / `boot_Vgpu` (e.g. `1183/1820 MHz` at `850 mV`) | Active 4-stage cap |
| **`meizu_cpufreq=2`** *(Full DVFS)* | Allowed | Ordered `VSRAM→VPROC→PLL` (up) / `PLL→VPROC→VSRAM` (down) | Full `1638/2340 MHz` + `900/1000 MHz` Mali | Active 4-stage cap + `HakiosThermalReport()` |

- **Fail-Safe Downgrade:** If `PWRAP` `INIT_DONE2 == 0` or `MT6355` readback fails during init, `meizu_pro7_cpufreq_init()` forces `mode = 0` (strictly read-only).
- **4-Stage Thermal Policy (5 °C Hysteresis):**
  - Stage 0 (`< 70 °C`, iOS `Normal=0`): Uncapped (`2.34 GHz` L / `1.64 GHz` LL / full Mali).
  - Stage 1 (`70–79 °C`, iOS `Danger=1`, clears `<= 65 °C`): `L <= 1.90 GHz` (`1820 MHz` FY2), `LL <= 1.44 GHz`, `Mali <= 720/650 MHz`. (Guarantees step-down at `>= 75 °C`.)
  - Stage 2 (`80–87 °C`, iOS `Danger=1`, clears `<= 75 °C`): `L <= 1.40 GHz` (`1261 MHz` FY2), `LL <= 1.07 GHz`, `Mali <= 485 MHz`.
  - Stage 3 (`>= 88 °C`, iOS `Critical=2`, clears `<= 83 °C`): Emergency floor `L <= 0.90 GHz` (`767 MHz` FY2 / `897 MHz` FY), `LL <= 676 MHz`, `Mali <= 310 MHz`.

---

## 4. Performance & Power Projection on 8× Cortex-A53 (`MT6757CD`)

| Operating Regime | Cluster LL (4×A53) | Cluster L (4×A53) | CCI | `VPROC11` | Relative Single-Thread Speed vs LK Boot (`~1.04–1.18 GHz`) | Relative Dynamic Power ($V^2 \cdot f$) vs Full |
|---|---:|---:|---:|---:|---:|---:|
| **LK Boot Default** *(typical P25 handoff)* | `1066–1183 MHz` | `1040–1183 MHz` | `650–702 MHz` | `~850 mV` | `1.00×` (baseline) | `~0.31×` |
| **Mode 1 Safe Ceiling** (`Vproc = 850 mV`, 0 PMIC writes) | `1183 MHz` | `1820 MHz` | `702 MHz` | `850 mV` *(unchanged)* | **`1.54× – 1.75×`** | `0.49×` |
| **Mode 2 Burst (`busy_floor` / SpringBoard / App Launch)** | `1638 MHz` | **`2340 MHz`** | `1014 MHz` | `1075 mV` | **`1.98× – 2.25×`** | `1.00×` (short burst) |
| **Mode 2 Idle (`<=12%` busy / Display Off)** | `247 MHz` | `494 MHz` | `195 MHz` | `600 mV` | `0.42×` (idle) | **`0.066×` (15.2× lower!)** |

Because Cortex-A53 is a narrow in-order dual-issue core, iOS SpringBoard layout, dyld shared-cache launch, and Metal command encoding are heavily CPU-clock-bound at LK's `~1.04–1.18 GHz` boot clock. Immediate `busy_floor` burst (`55%` busy or touch boost → `2.34 GHz` Cluster L + `1.014 GHz` CCI in 1 sample) delivers **~2.0–2.25× faster UI/app launch latency**, while clean idle drop to `247/494 MHz @ 600 mV` cuts active core dynamic power by **15.2×** between touches.

---

## 5. Verification Results

All tests executed on `build` VM inside an ephemeral `mktemp -d /mnt/rb3/hakios-spill/p7_03.XXXXXX` directory (`trap "rm -rf $TD" EXIT`); zero live trees touched.

| Verification Check | Toolchain / Flags | Result |
|---|---|---|
| Host C11 Unit + Safety Suite (GCC) | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -fsanitize=address,undefined` (`setarch x86_64 -R`) | **609 passed, 0 failed** |
| Host C11 Unit + Safety Suite (Clang) | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -fsanitize=address,undefined` (`setarch x86_64 -R`) | **609 passed, 0 failed** |
| XNU-8796 Kernel Object Compile | `xnu-clang` (`bsd/DEVELOPMENT/.CFLAGS` + `-DKERNEL -mcpu=cortex-a53`) | **PASS** — `Mach-O 64-bit arm64 object` (`0xfeedfacf`), 4,090 disasm lines |
| ARMv8.0 Cortex-A53 ISA Audit | `otool -tv` scan for PAN (`pan` / `s0_0_c4_c[01]_4`) and LSE (`cas*`/`swp*`/`ldadd*`/`stadd*`...) | **`PAN_INSNS=0`, `LSE_INSNS=0`** |

Test coverage across the **609 assertions**:
- `PCW` / `POSDIV` / `CKDIV1` round-trip accuracy across all `3 segments × 3 CPU domains × 16 OPPs = 144` CPU OPPs (**0 kHz error**, VCO strictly within `[1.5, 3.8] GHz`) and all `24` Mali GPU OPPs (`< 1 kHz` error, VCO strictly within `[1.5, 3.8] GHz`), plus canonical `2340 MHz` (`0x168000`) and `1638 MHz` (`0x0FC000`) PCW checks.
- `MT6355` `VPROC11` / `VSRAM_PROC` / `VGPU` voltage round-trip and `PWRAP` `WACS2_CMD` bit encoding.
- `meizu_cpufreq=0` strict 0-write guarantee (0 PLL writes, 0 CKDIV writes, 0 PMIC writes + hard interlock rejection).
- `meizu_cpufreq=1` boot-voltage ceiling enforcement (`850 mV` → OPP7 `1183/1820/702 MHz`, `750 mV` GPU → OPP3 `650 MHz`, strictly 0 PMIC writes).
- `meizu_cpufreq=2` strict ordering invariant: all `VSRAM→VPROC` raises complete before any PLL raise; all PLL drops complete before any `VPROC→VSRAM` drop; zero `VSRAM-VPROC` differential violations; zero transient overspeed glitches during `pos_div 2->1`; shared `VPROC11 = max(LL, L, CCI)` rail tracking; GPU `VGPU↔MMPLL_CON1` ordering.
- `MT6757` `THERM_CTRL` eFuse calibration: uncalibrated defaults (`raw=3610 → 20.0 °C`, `raw=3200 → 74.5 °C`), calibrated non-TSMC `ID=1` round-trip `25–95 °C` (`<= 0.3 °C`), TSMC `ID=0` `O_SLOPE` zeroing, `eDataCorrector` corrupt-field clamping, and 4-bank aggregation.
- 4-stage thermal throttle escalation (`70 / 80 / 88 °C`), 5 °C hysteretic de-escalation (`83 / 75 / 65 °C`), `HakiosThermalReport` `0/1/2` level mapping, and A53 `busy_floor` instant `2.34 GHz` burst + dwell + idle drop + display-off floor.

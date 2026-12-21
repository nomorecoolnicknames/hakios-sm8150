# MZ01 — Ground-Truth Hardware Reconciliation: Meizu PRO 7 Standard (`MT6757CD`) & Meizu MX6 (`MT6797`)

**Status:** COMPLETE — zero `UNVERIFIED` constants remain for either target.  
**Placeholder serial:** `HAKIOS0000000000` (all real serials/credentials excluded).  
**Primary sources cross-checked:**
- Local stock decompiled DTBs:
  - [pro7s-stock-boot-dtb.dts](file:///home/vlad/brawl2/meizu-ios-research/pro7s-stock-boot-dtb.dts) (5,149 lines)
  - [mx6-stock-boot-dtb.dts](file:///home/vlad/brawl2/meizu-ios-research/mx6-stock-boot-dtb.dts) (5,159 lines)
  - [\_mt6797.dtsi](file:///home/vlad/brawl2/meizu-ios-research/_mt6797.dtsi) (473 lines), [pro7s-a15-mt6757.dtsi](file:///home/vlad/brawl2/meizu-ios-research/pro7s-a15-mt6757.dtsi), [pro7s-a15-board.dts](file:///home/vlad/brawl2/meizu-ios-research/pro7s-a15-board.dts)
  - Prior header: [mtk_meizu_board_defs.h](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/mtk_meizu_board_defs.h)
- Read-only `n8n` archives:
  - PRO 7: `/srv/forge/android/pro7s-stock-dump-20261130/partitions/boot.img`, `/srv/forge/android/meizu-fleet/captures/pro7s-stock-20261130/{iomem.txt,interrupts.txt,gpt-table.txt,fastboot-getvar-all.txt,twrp-dmesg.txt,k2-console-ramoops.txt}`, `/srv/forge/android/meizu-fleet/captures/pro7s-k618-live-test-v2-20261221/pstore/{console-ramoops,pmsg-ramoops-0}`, `/srv/forge/android/pro7s-kernel-4.4-base/`
  - MX6: `/srv/forge/android/meizu_mx6_m95/stock/{boot.img,scatter.txt}`, `/srv/forge/android/meizu-fleet/captures/m95-boot-before-fox-20260929.img`, `/srv/forge/android/meizu_mx6_m95/captures/m95-boot-b13-20260807/dmesg-first-b13.txt`, `/srv/forge/android/meizu_mx6_m95/captures/m95-boot-20260805/m95-last_kmsg-new.txt`, `/srv/forge/android/meizu_mx6_m95/{DEVICE_FACTS.md,KAERU_MX6.md}`, `/srv/forge/android/meizu_mx6_m95/kernel-worktrees/lsm6ds3-active-irq/`
- Upstream HakiOS reference: `wt-upstream-main` `remotes/upstream/mtk:docs/mtk-porting.md` & `mtkloader/mtkdbg.h`.

---

## 1. Critical Bugs / Discrepancies Resolved vs Prior `mtk_meizu_board_defs.h`

| Item | Old Header Value | Verified Ground Truth | Impact / Evidence |
| --- | --- | --- | --- |
| **PRO 7 GIC** | `GICD=0x0` / `GICR=0x0` (`UNVERIFIED`) | **`arm,gic-v3`, `GICD=0x0c000000` (0x40000), `GICR=0x0c200000` (0x200000)** | Live `k2-console-ramoops.txt:91,163-182` confirms CPU0..7 redistributors `0x0c200000..0x0c2e0000`. |
| **MX6 GICR** | `0x19200000` (flagged vs M05 `0x190C0000`) | **`0x19200000` (0x200000)** (`GICD=0x19000000`, `0x40000`) | `mx6-stock-boot-dtb.dts:415-428` AND `_mt6797.dtsi:462-472` AND live `dmesg-first-b13.txt` (`CPU0@+0`, `CPU1@+0x20000`, `CPU8@+0x100000`, `CPU9@+0x120000`). `0x190C0000` is debunked. |
| **PRO 7 `sysirq` bank 1** | `0x0`, `0 words` | **`0x10200620` (8 words) + `0x10200690` (4 words)** | `pro7s-stock-boot-dtb.dts:395,397` (`mediatek,reg_len_pol0 = <0x08>`). |
| **PRO 7 `DISP_OVL0_BASE`** | `0x14007000` (WRONG! That is `mdp_wrot0`!) | **`0x1400b000`** | `pro7s-stock-boot-dtb.dts:3423,3455` (`mdp_wrot0@14007000`, `disp_ovl0@1400b000`). |
| **`DISP_MUTEX_BASE`** | Assumed `0x14001000` (WRONG! That is `mdp_rdma0`!) | **PRO 7: `0x14025000`; MX6: `0x1401f000`** | `pro7s-stock-boot-dtb.dts:3608`; `mx6-stock-boot-dtb.dts:2616,3940`. |
| **MTK Double-Console `ramoops`** | Assumed single console | **BOTH kernels allocate `cprz` + `bprz` (`2 * console_size`)!** | `pro7s-kernel-4.4-base/fs/pstore/ram.c:650-672` & MX6 `ram.c:534-555`. Live PRO 7 `console_size=0x40000` (`0x4445f000`), live MX6 `console_size=0x10000` (`0x444bf000`)! |
| **PRO 7 CPU max freqs** | `2.6 GHz / 1.6 GHz` | **`2.340 GHz` (`0x8b799100`) / `1.638 GHz` (`0x61a1e580`)** | `pro7s-stock-boot-dtb.dts:142,190`. |
| **MX6 CPU max freqs** | `2.3 / 2.0 / 1.4 GHz` | **`2.288 / 1.950 / 1.391 GHz`** | `mx6-stock-boot-dtb.dts:120,168,216`. |
| **MX6 Total DRAM** | Unspecified | **3 GiB LPDDR3 (`0x40000000..0xffffffff`)** | `dmesg-first-b13.txt:191` (`phone_dram_sz: 0xc0000000`). |
| **PRO 7 PWRAP offsets** | `MTK_PWRAP_OFFSETS_VERIFIED 0` | **VERIFIED (`1`): identical WACS2 offsets `0x98/0x9C/0xA0/0xA4/0xA8`** | `pro7s-kernel-4.4-base/drivers/misc/mediatek/pmic_wrap/mt6757/pwrap_hal_v1.h:356-360` & `mt6797/pwrap_hal_d2.h:43-47`. |
| **`/arm-io` span** | PRO 7 `0x10000000+0x4000000` (missed GIC/CONSYS/CAM!) | **PRO 7: `0x0c000000+0x0f000000`; MX6: `0x10000000+0x0b000000`** | Covers GIC, TOPRGU, PWRAP, SYSIRQ, UART0, AFE, MSDC0, SSUSB, MALI, DISP, CONSYS, SENINF/CAMSV (`..0x1b000000`). |

---

## 2. Side-by-Side Verified Ground-Truth Table

### 2.1 Identity, CPUs, PSCI, Timer & GIC

| Field | Meizu PRO 7 Standard (`pro7s`, `MT6757CD`) | Citation | Meizu MX6 (`m95`, `MT6797`) | Citation |
| --- | --- | --- | --- | --- |
| `compatible` / SoC | `mediatek,mt6757` (`MT6757CD`) | `cpuinfo.txt` | `mediatek,mt6797` | `_mt6797.dtsi:12` |
| DRAM | **4 GiB** (`0x40000000..0x13fffffff`, 2 ranks) | `twrp-dmesg.txt:155` | **3 GiB** (`0x40000000..0xffffffff`, 2 ranks) | `dmesg-first-b13.txt:191,242-247` |
| CPU topology | 8x Cortex-A53: `0x000..0x003` (1.638 GHz), `0x100..0x103` (2.340 GHz) | `pro7s-stock-boot-dtb.dts:131-230` | 10-core: 4x A53 `0x000..0x003` (1.391 GHz) + 4x A53 `0x100..0x103` (1.950 GHz) + 2x A72 `0x200..0x201` (2.288 GHz) | `mx6-stock-boot-dtb.dts:109-235`; `_mt6797.dtsi:23-98` |
| `psci` | `arm,psci-0.2`, `method="smc"` | `pro7s-stock-boot-dtb.dts:121-124` | `arm,psci-0.2`, `method="smc"`, `cpu_on=0x84000003` (SMC32) | `mx6-stock-boot-dtb.dts:85-92` |
| `armv8-timer` | `13 MHz` (`0xc65d40`), PPI 13/14/11/10 (INTID 29/30/27/26) | `pro7s-stock-boot-dtb.dts:439-443`; `interrupts.txt:9-10` | `13 MHz` (`0xc65d40`), PPI 13/14/11/10 (INTID 29/30/27/26) | `mx6-stock-boot-dtb.dts:2179-2183` |
| GIC `compatible` | **`arm,gic-v3`** (maint PPI 9 / INTID 25) | `pro7s-stock-boot-dtb.dts:388-396` | **`arm,gic-v3`** (maint PPI 9 / INTID 25) | `mx6-stock-boot-dtb.dts:415-423` |
| `GICD` base / size | `0x0c000000` / `0x40000` | `pro7s-stock-boot-dtb.dts:395` | `0x19000000` / `0x40000` (mainline `0x10000`) | `mx6-stock-boot-dtb.dts:422`; `_mt6797.dtsi:468` |
| `GICR` base / size | `0x0c200000` / `0x200000` (live CPU0..7 `0x0c200000..0x0c2e0000`) | `pro7s-stock-boot-dtb.dts:395`; `k2-console-ramoops.txt:91,163-182` | `0x19200000` / `0x200000` (live stride `0x20000` for 10 CPUs) | `mx6-stock-boot-dtb.dts:422`; `dmesg-first-b13.txt:77,212-222,3682` |
| `GICC` legacy | none | `pro7s-stock-boot-dtb.dts:395` | `0x10240000` (`0x40000` stock / `0x2000` mainline) | `mx6-stock-boot-dtb.dts:2878-2881`; `_mt6797.dtsi:470` |
| `sysirq` / `intpol` | `0x10200620` (map `0x1000`, `reg_len_pol0=8` words), `0x10200690` (map `0x1000`, 4 words) | `pro7s-stock-boot-dtb.dts:395,397` | `0x10220620` (map `0x1000`, `reg_len_pol0=8` words), `0x10220690` (map `0x1000`, 4 words) | `mx6-stock-boot-dtb.dts:422,425`; `_mt6797.dtsi:227-228` |
| `/arm-io` span | `0x0c000000`, size `0x0f000000` (`..0x1b000000`) | Derived | `0x10000000`, size `0x0b000000` (`..0x1b000000`) | Derived |

### 2.2 Core Peripherals, Display, GPU, Audio, Connectivity & Camera

| Peripheral | PRO 7 (`MT6757CD`) Base / Size / SPI | Citation | MX6 (`MT6797`) Base / Size / SPI | Citation |
| --- | --- | --- | --- | --- |
| `toprgu` | `0x10007000` / `0x1000` / SPI 130 (INTID 162, edge) | `pro7s-stock-boot-dtb.dts:2041-2045`; `interrupts.txt:35` | `0x10007000` / `0x1000` / SPI 137 (INTID 169, `wdt_irq=0xa9`) | `mx6-stock-boot-dtb.dts:424,2166-2170` |
| `apuart0` | `0x11002000` / `0x1000` / SPI 91 (INTID 123), 26 MHz | `pro7s-stock-boot-dtb.dts:2678-2687`; `interrupts.txt:14` | `0x11002000` / `0x1000` / SPI 91 (INTID 123), 26 MHz | `mx6-stock-boot-dtb.dts:2934-2950` |
| `msdc0` | `0x11230000` / `0x10000` / SPI 79 (INTID 111), 8-bit HS400 | `pro7s-stock-boot-dtb.dts:27-49`; `interrupts.txt:37` | `0x11230000` / `0x10000` / SPI 79 (INTID 111), 8-bit HS400 | `mx6-stock-boot-dtb.dts:32-52` |
| `ssusb` / `mtu3` / `xhci` | MAC `0x11270000` (dev `+0x1000`), SIF `0x11280000` (IPPC `+0x700`), T-PHY `0x11290000`; dev SPI 72, xHCI SPI 123 | `pro7s-stock-boot-dtb.dts:3283-3302`; `iomem.txt` | MAC `0x11270000`, SIF `0x11280000`, T-PHY `0x11290000`; dev SPI 127 (`0x7f`), xHCI SPI 126 (`0x7e`) | `mx6-stock-boot-dtb.dts:3616-3665` |
| `mmsys` | `0x14000000` / `0x1000` / SPI 213 (`0xd5`) | `pro7s-stock-boot-dtb.dts:3352-3361` | `0x14000000` / `0x1000` / SPI 232 (`0xe8`) | `mx6-stock-boot-dtb.dts:3718-3727` |
| `disp_ovl0` | **`0x1400b000`** / `0x1000` / SPI 188 (`0xbc`) | `pro7s-stock-boot-dtb.dts:3455-3459` | **`0x1400b000`** / `0x1000` / SPI 213 (`0xd5`) | `mx6-stock-boot-dtb.dts:3821-3825` |
| `disp_rdma0` | `0x1400f000` / `0x1000` / SPI 192 (`0xc0`) | `pro7s-stock-boot-dtb.dts:3479-3483` | `0x1400f000` / `0x1000` / SPI 217 (`0xd9`) | `mx6-stock-boot-dtb.dts:3845-3849` |
| `disp_mutex` | **`0x14025000`** (`EN+0x20`, `RST+0x28`, `MOD0+0x30`, `MOD1+0x34`) | `pro7s-stock-boot-dtb.dts:3608-3611`; `ddp_reg.h:1789-1819` | **`0x1401f000`** / SPI 202 (`EN+0x20`, `RST+0x28`, `MOD+0x2c`) | `mx6-stock-boot-dtb.dts:3940-3944`; `ddp_reg.h:1977-1979` |
| `dsi0` / `dsi1` | `0x14022000` (SPI 210) / `0x14023000` (SPI 211) | `pro7s-stock-boot-dtb.dts:3590-3600` | `0x1401c000` (SPI 229) / `0x1401d000` (SPI 230) | `mx6-stock-boot-dtb.dts:3922-3932` |
| Main / Sub Panels | Main: `d53g_fhd_dsi_cmd_sec` (1080×1920, TE=GPIO44, RST=GPIO158); Sub: `rm67162_hvga_vdo_m1791` (240×536, DSI1, TE1=GPIO190, RST=GPIO191) | `pro7s-stock-boot-dtb.dts:18`; `pro7s-a15-board.dts` | Main: `ft8716_fhd_vdo_sharp` (1080×1920, DSI0); no rear panel | `mx6-stock-boot-dtb.dts:18`; `DEVICE_FACTS.md` |
| `OVL0` reg offsets | `SRC_CON=0x02c`, `L0_CON=0x030`, `L0_PITCH=0x044`, `L0_ADDR=0xf40` | `mt6757/dispsys/ddp_reg_ovl.h:102-127` | `SRC_CON=0x02c`, `L0_CON=0x030`, `L0_PITCH=0x044`, `L0_ADDR=0xf40` | `mt6797/dispsys/ddp_reg.h:2129-2135` |
| `mali` | `0x13040000` / `0x4000` / SPI 247/246/245 (JOB/MMU/GPU), `0x0880 r1p0` | `pro7s-stock-boot-dtb.dts:3342-3350`; `twrp-dmesg.txt:796` | `0x13040000` / `0x4000` / SPI 264/263/262 (JOB/MMU/GPU) | `mx6-stock-boot-dtb.dts:3708-3716` |
| `pwrap` + PMIC | `0x1000d000` / `0x1000` / SPI 163; **MT6355** (EINT 150); WACS2 `0x98/0x9c/0xa0/0xa4/0xa8` | `pro7s-stock-boot-dtb.dts:2103-2121`; `pwrap_hal_v1.h:356-360` | `0x1000d000` / `0x1000` / SPI 178; **MT6351** (EINT 262); WACS2 `0x98/0x9c/0xa0/0xa4/0xa8` | `mx6-stock-boot-dtb.dts:2238-2250`; `pwrap_hal_d2.h:43-47` |
| `afe` (audio) | `0x11220000` / `0x1000` / SPI 142 (`0x8e`); SRAM `0x11221000` (`0xb400`) | `pro7s-stock-boot-dtb.dts:3246-3253,3278-3281` | `0x11220000` / `0x10000` / SPI 151 (`0x97`) | `mx6-stock-boot-dtb.dts:3446-3453` |
| `mdcldma` | `0x10014000` / `0x1000` / SPI 251,139,252 | `pro7s-stock-boot-dtb.dts:2157-2165` | `0x10014000` / `0x1e00` / SPI 265,147,266 | `mx6-stock-boot-dtb.dts:2427-2436` |
| `consys` | `0x18070000` / `0x200` / SPI 266,268 | `pro7s-stock-boot-dtb.dts:3783-3797` | `0x18070000` / `0x200` / SPI 284,285 | `mx6-stock-boot-dtb.dts:4129-4145` |
| `btif` | `0x1100c000` / `0x1000` / SPI 112 (`0x70`) | `pro7s-stock-boot-dtb.dts:2825-2833` | `0x1100c000` / `0x1000` / SPI 130 (`0x82`) | `mx6-stock-boot-dtb.dts:3139-3145` |
| `seninf` / `camsv` | `seiinfa@1a040000`, `seiinfb@1a041000`, `camsva@1a050000` (SPI 228)..`camsvf@1a055000` | `pro7s-stock-boot-dtb.dts:3918-3962` | `seninf0@1a040000`..`seninf7@1a047000`, `camsv00@1a050000` (SPI 252)..`camsv21@1a055000` | `mx6-stock-boot-dtb.dts:4237-4344` |

### 2.3 I2C Bus Map (Touch / DAC / Flash / PMIC)

| Bus | PRO 7 (`MT6757CD`) | MX6 (`MT6797`) |
| --- | --- | --- |
| `i2c0` | `0x11007000` (SPI 84): `0x0c` cam2_af, `0x10` imx386_mono, `0x2d` s5k3p8sp, `0x3e` lcd_bias, `0x5a` drv2604 | `0x11007000` (SPI 84): `0x11` lcd_bl_bias, `0x21` fusb301a, `0x25` tsu6721, `0x47` tusb320, `0x55` bq27532, **`0x63` strobe_main (flash)**, `0x6b` bq2589x_main, `0x70` buck_boost |
| `i2c1` | `0x11014000` (SPI 270): sensors (`0x0c`, `0x1e`, `0x30`, `0x48`, `0x53`) | `0x11008000` (SPI 85): `0x53` apds9922, `0x6a` lsm6ds3 |
| `i2c2` | `0x11015000` (SPI 271): **`0x30` cs43130 DAC**, `0x34` tfa98xx, `0x68` icm20608d, `0x6a` lsm6ds3 | `0x11013000` (SPI 95, IMM): `0x34` tfa98xx |
| `i2c3` | `0x11011000` (SPI 88, label swapped w/ i2c5 in stock DTB): `0x55` bq27532 | `0x11014000` (SPI 96, IMM): `0x0c` cam_af, `0x1a` cam_main, `0x36` cam_sub |
| `i2c4` | `0x11017000` (SPI 272): `0x0c`/`0x1a` main cam, **`0x38` FT6336GU sub-touch**, **`0x49` ST FTS main touch** | `0x11011000` (SPI 90): **`0x20` cap_touch (FT8716)** |
| `i2c5` | `0x1100f000` (SPI 87, label swapped w/ i2c3 in stock DTB, APPM): **`0x34` RT5081/MT6370 sub-PMIC + flash**, `0x4e` TCPC | `0x1101c000` (SPI 83): `0x5a` motor, `0x6b` bq2589x_sub |
| `i2c6..9` | `i2c6@11008000` (SPI 85), `i2c7@11009000` (SPI 86), `i2c8@11016000` (SPI 269) | `i2c6@1100e000` (SPI 88, `vproc_buck@68`), `i2c7@11010000` (SPI 89, `rt5735@1c`, `fan53200@60`), `i2c8@11009000` (SPI 86), `i2c9@1100d000` (SPI 87) |

### 2.4 Reserved Memory, `ramoops` Sub-Offsets & Safe XNU DRAM Plan

| Region | PRO 7 (`MT6757CD`) | MX6 (`MT6797`) |
| --- | --- | --- |
| `ram_console` | `0x44400000` (`0x10000`) | `0x44400000` (`0x10000`) |
| `pstore` (`ramoops`) | `0x44410000` (`0xe0000`) | `0x44410000` (`0xe0000`) |
| └─ dump records (`przs`) | `0x44410000` (`0x4f000`, 79× `0x1000`) | `0x44410000` (`0xaf000`, 175× `0x1000`) |
| └─ **`console-ramoops` (`cprz`)** | **`0x4445f000` (`0x40000`)** — live file `262132 B` | **`0x444bf000` (`0x10000`)** — live `last-kmsg` `65814 B` |
| └─ MTK backup console (`bprz`) | `0x4449f000` (`0x40000`) | `0x444cf000` (`0x10000`) |
| └─ `ftrace` (`fprz`) | `0x444df000` (`0x1000`) | `0x444df000` (`0x1000`) |
| └─ **`pmsg-ramoops-0` (`mprz`)** | **`0x444e0000` (`0x10000`)** — live file `65524 B` | **`0x444e0000` (`0x10000`)** |
| `minirdump` | `0x444f0000` (`0x10000`) | `0x444f0000` (`0x10000`) |
| `atf` / `atf_ramdump` | `0x44600000` (`0x10000`) / `0x44610000` (`0x30000`) | `0x44600000` (`0x10000`) / `0x44610000` (`0x30000`) + `cache_dump@44640000` (`0x30000`) |
| `tee` | `0x9ffc0000` (`0x5040000` = `mblock-3`+`mblock-2`) | `0xbb7c0000` (`0x4840000`) |
| `consys` / `spm` | `0xbdc00000` (`0x200000`) / `0xbdfa0000` (`0x38000`) | `0xb9600000` (`0x200000`) / `0xb99c0000` (`0x16000`) |
| `md1` / `ccci` | `0xb4000000` (`0x600000`), `0xbc000000` (`0xc00000`) | `0x8e000000` (`0x600000`), `0xae000000` (`0x8000000`), `0xb8000000` (`0xc00000`) |
| LK `fb` VRAM (live / DTB stub) | **`0xbe3a0000`** (`0x1be0000`) / stub `0x5e605000` | **`0xb9be0000`** (`0x1be0000`) / stub `0x5e605000` |
| `XNU_PHYS_BASE` / `XNU_MEM_SIZE` | **`0xc0000000` / `0x7e000000`** (2016 MiB, clears dummy_read `0x13ffff000`) | **`0xc0000000` / `0x40000000`** (1024 MiB, clean `mblock[5][r1]`) |
| `MARKER_PA` / `PANIC_LOG_BASE` | **`0x80000000` / `0x80100000`** | **`0x80000000` / `0x80100000`** |
| `MTK_CHAIN_STUB_PA` | `0x4a000000` | `0x4a000000` |

> **Note on PRO 7 `ramoops`:** In `pro7s-kernel-4.4-base/arch/arm64/configs/N1_defconfig`, `CONFIG_PSTORE_CONSOLE_SIZE=0x10000` (which would place `cprz` at `0x444bf000`), whereas the live stock Flyme 4.4 boot image on the handset reports `console_size is 0x40000` (`cprz = 0x4445f000`) and produces a `262132 B` (`0x40000 - 12`) `console-ramoops`. `mprz` (`0x444e0000`) is invariant either way.

### 2.5 `boot.img` v0 Header & Partition Limits

| Field | PRO 7 stock `boot.img` | MX6 stock `boot.img` (`Flyme`) | MX6 `m95-boot-before-fox` (`userdebug`) |
| --- | --- | --- | --- |
| Magic / header version | `ANDROID!` / v0 | `ANDROID!` / v0 | `ANDROID!` / v0 |
| Max `boot` partition size | **32 MiB** (`0x2000000`, `mmcblk0p26`) | **16 MiB** (`0x1000000`, scatter `0x2dd40000`) | **16 MiB** (`0x1000000`) |
| `page_size` | `2048` (`0x800`) | `2048` (`0x800`) | `2048` (`0x800`) |
| `kernel_addr` | `0x40080000` | `0x40080000` | `0x40080000` |
| `ramdisk_addr` | `0x45000000` | `0x45000000` | `0x45000000` |
| `second_addr` | `0x40f00000` | `0x40f00000` | `0x00000000` |
| `tags_addr` | `0x44000000` | `0x44000000` | `0x44000000` |
| `kernel_size` / `ramdisk_size` | `0x7d474f` / `0x2360d2` | `0x7a514e` / `0x242554` | `0x8c81c7` / `0x14d303` |
| `os_version` / `name` | `0x0e000119` / `1510019970` | `0x0e04093a` / `1623837408` | `0x1a0001a2` / `""` |
| `cmdline` | `bootopt=64S3,32N2,64N2` | `bootopt=64S3,32N2,64N2 buildvariant=user` | `bootopt=64S3,32N2,64N2 androidboot.hardware=mt6797 androidboot.selinux=permissive slub_debug=- lockdep.prove_locking=0 dma_debug=off trace_buf_size=1M buildvariant=userdebug` |
| Kernel wrapper | gzip `Image` + appended DTB (no 512 B MTK hdr) | gzip `Image` + appended DTB (no 512 B MTK hdr) | gzip `Image` + appended DTB (no 512 B MTK hdr) |

---

## 3. Deliverables Verification

- [pro7s_verified_hw.json](file:///home/vlad/brawl2/meizu-ios-work/mz01_hw_truth/pro7s_verified_hw.json)
- [mx6_verified_hw.json](file:///home/vlad/brawl2/meizu-ios-work/mz01_hw_truth/mx6_verified_hw.json)
- [mtk_meizu_board_defs_v2.h](file:///home/vlad/brawl2/meizu-ios-work/mz01_hw_truth/mtk_meizu_board_defs_v2.h) (zero `UNVERIFIED` occurrences; local host has no `gcc`/`clang` installed and `/usr/local/bin/cc` is Claude Code, so verified read-only via stdin on `n8n` `/usr/bin/gcc -std=c11 -fsyntax-only -Wall -Wextra -Werror -x c` for both `-DTARGET_MEIZU_PRO7` and `-DTARGET_MEIZU_MX6` — **PASS, exit 0**).

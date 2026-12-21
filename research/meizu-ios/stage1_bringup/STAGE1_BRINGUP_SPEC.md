# Stage-1 HakiOS (XNU-8796 / `mtkloader`) Bring-Up Blueprint — Meizu PRO 7 (`MT6757CD`) & Meizu MX6 (`MT6797`)

**Task:** F45-08  
**Date:** 2026-12-21  
**Targets:**
1. **Meizu PRO 7 Standard (`M1792L` / `pro7s`, `MT6757CD` Helio P25)** — **attached on `gunwest` `1-9.4` right now** (`unlocked: yes, secure: no`, Orange State, full partition dump + 43-patch K6.18.54 on `n8n`) → **fastest first live RAM-boot test!**
2. **Meizu MX6 (`m95` / `M685`, `MT6797` Helio X20)** — **#1 MediaTek GPU/mainline target** (`Kaeru`-patched LK, official upstream `mt6797.dtsi`, verified `GICv3`, 2×A72 + 8×A53, Mali-T880 MP4 Panfrost).

**Companion C header:** [mtk_meizu_board_defs.h](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/mtk_meizu_board_defs.h)  
**Feasibility synthesis:** [meizu-ios-feasibility.md](file:///home/vlad/brawl2/reports/meizu-ios-feasibility.md)

> [!IMPORTANT]
> **Hard Safety Rules (Apply to Every Milestone):**
> - **RAM boot first:** Test every Stage-1 image via `fastboot boot` (or temporary one-shot `chainboot` only after BROM + full partition backup verification).
> - **Zero PMIC/pin/flash writes** in Stage-1 unless behind an explicit boot-arg (`mtk_wdt` disable/pet and `UART0` IER mask only).
> - **One variable per run.** Never touch `vayu` (`11cc4e72`) or locked `Meizu 16th` (`882HADTQW3E3C`).
> - **No secrets** (IMEI, real serial, Wi-Fi creds, ICCID/IMSI) in headers, DT, logs, or commits.

---

## 1. Why Bare-Metal `mtkloader` (No UEFI / EDK2)

Unlike `vayu` (`SM8150`), which chains `ABL → BootShim → Mu-Silicium UEFI → xnuloader (loader.efi)`, MediaTek Little Kernel (`LK`) **natively boots an ARM64 Linux `Image`** (`0x644D5241` `"ARM\x64"` magic at `+0x38`) loaded at **`0x40080000`** with MMU/caches off and `x0 = FDT`.

Upstream HakiOS already proves this exact path on `MT6768` (`remotes/upstream/mtk:mtkloader/` inside `/home/vlad/brawl2/wt-upstream-main`):

```text
BROM → Preloader → LK (unlocked / Kaeru)
  └─ boot.img (v0!) "kernel" = gzip(mtkloader.bin | pad to 0x40000 | Android Image | [16B] "XNUP") [+ trailing stock DTB!]
       ├─ mtkloader.bin executes at 0x40080000 (MMU/caches OFF, device memory, stack 0x40078000)
       │    build flags: -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os
       ├─ Disarms TOPRGU watchdog, initializes UART0 (keeps LK baud), cleans OVL0 alpha/Orange State
       ├─ Parses live FDT (x0): /memory, /reserved-memory (no-map/EMI MPU), atag,videolfb-*, /cpus, ramoops
       ├─ Picks largest 32 MiB-aligned DRAM window free of ALL reserved holes
       ├─ Copies XNU Mach-O LC_SEGMENT_64 into [physBase + 0x03000000, ...), patches "XNULDRST" return slot
       ├─ Builds Apple DeviceTree (ADT) + struct boot_args (rev 2, ver 2)
       └─ jump_to_kernel(entry_pa, ba_pa) → EL1h, MMU/caches OFF, CNTVOFF_EL2 = 0
```

> **Critical `boot.img` v0 Difference vs `upstream/mtk`:**  
> `remotes/upstream/mtk:tools/chainboot.py` asserts `header_version == 2`. Both **PRO 7 (`M1792L`)** and **MX6 (`m95`)** use Nougat-era **`boot.img` header v0** (`ANDROID!`, 2048-byte page, `Image.gz-dtb`, no 512-byte MTK header). `chainboot-mtk.py` must:
> 1. Split stock `Image.gz-dtb` into `(gzip_stream, trailing_dtb)`.
> 2. Decompress `gzip_stream` to obtain Android's uncompressed `Image`.
> 3. Pack `gzip(mtkloader.bin | zero-pad to 0x40000 | Image | align16("XNUP"))`.
> 4. **Re-append `trailing_dtb` verbatim** so LK's FDT scanner still hands `x0 = dtb_pa`!
> 5. Recompute AOSP v0 SHA-1 `id` and verify total size fits the `boot` partition (check GPT!).

---

## 2. Reconciled Physical MMIO & Hardware Map (PRO 7 vs MX6)

| Subsystem | **Meizu PRO 7 Standard (`MT6757CD`)** | **Meizu MX6 (`MT6797`)** | Verification / Discrepancy Note |
|---|---|---|---|
| **BROM `hw_code` / `dacode`** | `0x551` / `0x6757` *(verify vs `0x688`!)* | `0x279` / `0x6797` | Verified (`mtkclient brom_config.py`, `M05`/`M17`/`M18`) |
| **DRAM base / Kernel load PA** | `0x40000000` / **`0x40080000`** | `0x40000000` / **`0x40080000`** | Shared MTK ARM64 layout (`M03`) |
| **Loader stack PA** | `0x40078000` (`_start - 0x8000`) | `0x40078000` (`_start - 0x8000`) | Matches `mtkloader/start.S` |
| **RAM / Storage** | 4 GB LPDDR4X / eMMC 5.1 (`MSDC0 0x11230000`) | 4 GB LPDDR3 / eMMC 5.1 (`MSDC0 0x11230000`) | Check live GPT size on PRO 7 (dump showed ~31.27 GB) |
| **CPU topology (`MPIDR` `reg`)** | 8× A53 (2 clusters): `0x000..0x003`, `0x100..0x103` | 10-core (3 clusters): `0x000..0x003` (A53), `0x100..0x103` (A53), `0x200..0x201` (A72) | Verified (`_mt6797.dtsi`); **DO NOT copy `core << 8` from `MT6768`!** |
| **`TOPRGU` Watchdog** | **`0x10007000`** *(if `0x688`: `0x10211000`!)* | **`0x10007000`** | `WDT_MODE_KEY = 0x22000000`, `RST = 0x1971`, `SWRST = 0x1209` |
| **AP `UART0` (26 MHz, `reg-shift=2`)** | **`0x11002000`** *(verify SPI in DTB)* | **`0x11002000`** (`GIC_SPI 91` low) | Verified in `_mt6797.dtsi` & `mtkclient` |
| **GIC version & bases** | **⚠ DISCREPANCY:** `M01`/`M05` show **GICv3** (SPI 72/163), bases **UNVERIFIED**; `M03` cites family **GIC-400** (`0x10231000` / `0x10232000`). **Check stock DTB on `n8n`!** | **GICv3** (`arm,gic-v3`): `GICD` **`0x19000000`** (`0x10000`), `GICR` **`0x19200000`** (`0x200000`) *(⚠ `M05` wrote `0x190C0000` — verify live MX6 DTB!)* | `mtk_meizu_board_defs.h` gates PRO 7 via `PRO7_GIC_IS_V3` and trusts `_mt6797.dtsi` for MX6 |
| **`sysirq` / `intpol` banks** | `0x10200620` (**UNVERIFIED** — check DTB) | **`0x10220620`** (`0x20`) & **`0x10220690`** (`0x10`) | Upstream `_mt6797.dtsi` node label `@10200620` is a typo; real `reg` is `0x10220620` / `0x10220690` |
| **ARM Generic Timer** | **`13 MHz`**, `vtimer = INTID 27` (`PPI 11`) | **`13 MHz`**, `vtimer = INTID 27` (`PPI 11`) | Verify `CNTFRQ_EL0` on silicon; write to ADT `timebase-frequency` |
| **`PSCI` (`method = "smc"`)** | Probe `0xC4000003`, fallback `0x84000003` | Probe `0xC4000003`, fallback **`0x84000003`** | MX6 flat DTS explicitly lists `0x84000003` (`M03`)! |
| **Primary Display (`DISP_OVL0`)** | **`0x14007000`**, `1080×1920` AMOLED, pitch `4352` (`32px` align), hint `0xBE3A0000` (`0x01BE0000`) | **`0x1400B000`**, `1080×1920` Sharp TDDI LCD, pitch `4352` (`32px` align) | Read live `atag,videolfb-*` & `OVL_L0_ADDR` (`+0xF40`)! |
| **Rear AMOLED (Stage 4+)** | 1.91" `240×536` EDO `E1918AM3.A` (`RM67162`), 257 KB RGB565 | None | Check `dsi1` vs `spi` node in PRO 7 stock DTB |
| **PMIC (`PWRAP 0x1000D000`)** | `MT6355` (`M01` live dump; `M06` says `MT6351DV`) — **DO NOT write** in Stage-1 | `MT6351V` (`WACS2` offsets verified: `0x98/0x9C/0xA0/0xA4/0xA8`, `write_shift=31`) | Verify `INIT_DONE2 != 0` before any read |
| **USB (Stage 3+)** | `SSUSB / MTU3 + T-PHY` (`0x11270000`/`0x11280000`/`0x11290000`, SPI 72) | `MUSB` (verify live DTB for `mtu3`!) | Reuses all ~1,800+ LOC `vayu_usbnet_ecm.c` + `mux.c` |
| **GPU (Stage 5+)** | `Mali-T880 MP2` (Midgard v5, 0 B FW) | `Mali-T880 MP4` (Midgard v5, 0 B FW) | Stage-1 uses `OSMesa` (`GL=1`) — 0 GPU code! |

---

## 3. Exact HakiOS XNU Abstractions Required (Verified in `/home/vlad/brawl2/rb-k33/tree/`)

| HakiOS File | Exact Current Behavior | Required Stage-1 Delta for `MT6757CD` / `MT6797` |
|---|---|---|
| `pexpert/pexpert/arm64/BCM2837.h` | `#define __ARM_PAN_AVAILABLE__ 1` (line 22) | **CRITICAL:** Set **`#define __ARM_PAN_AVAILABLE__ 0`**. ARMv8.0-A lacks `FEAT_PAN` — `rb-k33` binary has 24 `msr pan` + 14 `mrs pan` that immediately raise EL1 Undefined Instruction! |
| `makedefs/MakeInc.def` | `-Xclang -target-feature -Xclang +pan` (line 63) | **CRITICAL:** Remove `+pan`; use `-mcpu=cortex-a53 -march=armv8-a` (do **not** pass `+crypto` until `ID_AA64ISAR0_EL1` is confirmed on silicon!). |
| `pexpert/pexpert/arm64/board_config.h` | `MAX_CPUS 8`, `MAX_CPU_CLUSTERS 1` (lines 94–95) | PRO 7 (`MT6757CD`): `MAX_CPUS 8` already fits. **MX6 (`MT6797`)**: bump to **`MAX_CPUS 10`**, **`MAX_CPU_CLUSTERS 3`** (matching `T6000`) when enabling all 3 clusters (`HAS_CLUSTER`). Start Milestone 1–2 with `MAX_CPU_CLUSTERS 1` and `cpus=1`. |
| `osfmk/arm/pmap/pmap.c` & `arm_init.c` | `ARM_PGSHIFT = 12` (4K HW), `PAGE_SHIFT_CONST = 14` (16K VM) when `memSize > 1 GiB` | **0 changes needed for XNU-8796!** `TEST_PAGE_RATIO_4` runs automatically (4 GB RAM > 1 GiB). |
| `pexpert/arm/pe_identify_machine.c` | Defaults `timebase_frequency_hz = 24000000`, overrides from `/cpus/*/timebase-frequency` (does **NOT** read `CNTFRQ_EL0`!) | Loader **must** emit 32/64-bit `timebase-frequency = <13000000>` in `/cpus/cpuN`. Exact GCD math in `rtclock.c`: `numer=1000, denom=13`. |
| `pexpert/arm/pe_serial.c` | Has `APPLE_UART`, `DOCKCHANNEL_UART`, `PI3_UART`, `VMAPPLE_UART` (PL011) | Add `MTK_UART` `struct pe_serial_functions` wrapping `mtk_uart_init_keep_baud`, `mtk_uart_tx_ready`, `mtk_uart_putc`, `mtk_uart_rx_ready`, `mtk_uart_getc_nonblock` from `mtk_meizu_board_defs.h`. |
| `osfmk/arm64/gic_v3_irq.c` | Reads `/arm-io/gic` `reg = <gicd_off, gicd_sz, gicr_off, gicr_sz>` relative to `pe_arm_get_soc_base_phys()`. `GICR_FRAME_SIZE = 0x20000`, `GIC_INTID_VTIMER_DEFAULT = 27`, `ICC_*_EL1` Group 1 NS. | (1) Clear **`ICC_CTLR_EL1.EOImode` (bit 1)** via `mtk_gicv3_clear_eoimode()` per CPU (`MTK` ATF leaves `EOImode=1` → 1 tick then deaf!).<br>(2) Call `mtk_sysirq_set_invert()` in `gic_v3_spi_attach()` for `LEVEL_LOW`/`EDGE_FALLING` SPIs.<br>(3) If PRO 7 DTB shows `arm,gic-400` (`GICv2`), add `gic_v2_irq.c` using `GICD`/`GICC` MMIO instead of `gic_v3_irq.c`. |
| `osfmk/arm64/psci_smp.c` | Calls `PSCI_CPU_ON` = `0xC4000003` (`smc #0` unless `/chosen/psci-method` = `"hvc"`). Cleans kernel segments to PoC before `CPU_ON`. | Support SMC32 fallback (`0x84000003`) if `0xC4000003` returns `PSCI_RET_NOT_SUPPORTED` (`-1`). Works across 3 clusters (`Aff1 = 0, 1, 2`). |
| `iokit/Kernel/MiniIOMobileFramebuffer.cpp` | Linear framebuffer scanout (`3,263 LOC`, SoC-independent) | Day-1 uses `boot_args.Video` (`v_display = 0` for `-v` text console, `1` for graphics mode). |

### Required `struct boot_args` (rev 2, ver 2 — `pexpert/pexpert/arm64/boot.h`)

```c
Revision          = 2;
Version           = 2;
virtBase          = 0xFFFFFFF004000000ULL;
physBase          = XNU_PHYS_BASE;           /* 32 MiB aligned, free of ALL no-map holes */
memSize           = XNU_MEM_SIZE;            /* 32 MiB aligned, <= 0x180000000 */
topOfKernelData   = align_up_16k(ba_pa + sizeof(struct boot_args));
Video.v_baseAddr  = lk_fb_pa;                /* from atag,videolfb-fb_base_{h,l} */
Video.v_display   = 0;                       /* 0 = -v text console (M1); 1 = gfx (M3+) */
Video.v_rowBytes  = lk_fb_pitch;             /* READ OVL_L0_PITCH (likely 4352, NOT 4320!) */
Video.v_width     = 1080;
Video.v_height    = 1920;
Video.v_depth     = 32;
deviceTreeP       = (void *)(dt_pa - XNU_SLIDE); /* VIRTUAL address! */
deviceTreeLength  = dt_len;
CommandLine       = "debug=0x8 serial=3 -v cpus=1 rd=md0"; /* <= 607 chars + NUL */
bootFlags         = 0;
memSizeActual     = XNU_MEM_SIZE;
```

### Required Apple DeviceTree (ADT) Nodes

| ADT Path | Required Properties | PRO 7 (`MT6757CD`) | MX6 (`MT6797`) |
|---|---|---|---|
| `/` | `platform-name`, `serial-number`, `#address-cells=<2>`, `#size-cells=<2>` | `"t8015"`, placeholder serial (32 B padded) | `"t8015"`, placeholder serial (32 B padded) |
| `/chosen` | `darwin-board`, `dram-base`, `dram-size`, `psci-method`, `random-seed`, `debug-enabled=1`, `display-scale=2`, `embedded-panic-log-size`, `hakios-bootargs` | `"pro7s"`, `"smc"` | `"mx6"`, `"smc"` |
| `/chosen/memory-map` | `RAMDisk` = `{pa, size}` | Small APFS/test ramdisk in XNU window | Small APFS/test ramdisk in XNU window |
| `/defaults` | `kern.vm_compressor=<2>` | `2` | `2` |
| `/pram` | `reg = {PANIC_LOG_BASE, 0x80000}` | Outside XNU window | Outside XNU window |
| `/cpus/cpuN` | `device_type="cpu"`, `state`, **`reg=(mtk_cpu_mpidr[core])`**, `cpu-id=N`, `timebase-frequency=CNTFRQ`, `fixed-frequency=CNTFRQ`, `clock-frequency` | `0x000..0x003`, `0x100..0x103` | **`0x000, 0x200, 0x201, ...`** (`Aff1:Aff0`, **NOT** `core << 8`!) |
| `/arm-io` | `device_type`, `ranges = {0, MTK_ARM_IO_BASE, MTK_ARM_IO_SIZE}`, `#address-cells=<2>`, `#size-cells=<2>` | `0x10000000`, size `0x04000000` *(adjust after DTB)* | `0x10000000`, size `0x0A000000` |
| `/arm-io/gic` | `compatible`, `reg` (offsets from `MTK_ARM_IO_BASE`!) | Confirm `arm,gic-v3` vs `arm,gic-400` from stock DTB! | `"arm,gic-v3"`, `{0x09000000, 0x10000, 0x09200000, 0x200000}` |
| `/arm-io/uart0` | `compatible="mediatek,mt6577-uart"`, `reg={0x01002000, 0x1000}`, `boot-console=1` | `0x11002000 - 0x10000000` | `0x11002000 - 0x10000000` |

---

## 4. Step-by-Step Milestone Plan (Milestone 0 → Milestone 3)

### Milestone 0 — Read-Only Pre-Flight & DTB Extraction (NO Code Flashed)
**First target: Meizu PRO 7 Standard (`pro7s`, `MT6757CD`)** — already unlocked, full backup already at `n8n:/srv/forge/android/pro7s-stock-dump-20261130/partitions/` (`boot.img`, `lk.img`, `seccfg.img`, `SHA256SUMS`).

1. **Extract & inspect stock `boot.img` DTB** (run on `n8n` / build VM over existing dump files — zero phone risk):
   ```bash
   unpack_bootimg --boot_img boot.img --out out/
   # Split trailing FDT (0xd00dfeed) if header v0 Image.gz-dtb
   dtc -I dtb -O dts -o stock.dts out/dtb
   grep -n -A 15 -E "interrupt-controller@|intpol-controller@|sysirq|watchdog@|serial@110|armv8-timer|cpus \{|ramoops|reserved-memory|ovl0|dsi1|rm67162" stock.dts
   ```
2. **Lock down all 8 values** and update `mtk_meizu_board_defs.h`:
   - `gic`: `arm,gic-v3` vs `arm,gic-400`, exact `GICD`/`GICR` (or `GICC`) bases + sizes.
   - `sysirq`: 1 bank vs 2 banks and exact base addresses.
   - `watchdog`: `0x10007000` vs `0x10211000` (`hw_code 0x551` vs `0x688`).
   - `uart0`: `0x11002000`, GIC SPI number, active-low polarity.
   - `timer`: confirm `GIC_PPI 11` (INTID 27) and `CNTFRQ_EL0 == 13000000`.
   - `/memory` + `/reserved-memory` (`ATF BL31`, `TEE`, `CCCI`, `ramoops` console & `pmsg`, `framebuffer`).
   - `atag,videolfb-*`: `fb_base_{h,l}`, `vramSize`, `lcmname`, `fps`, `OVL_L0_PITCH` (`4352`?).
   - `boot.img` v0 header fields (`pagesize`, `base`, `ramdisk_offset`, `tags_offset`) and GPT `boot` partition max size.
3. **Repeat the exact same 2-step dump for Meizu MX6 (`m95`, `MT6797`)** when plugged in — specifically reconciling `GICR` (`0x19200000` in `_mt6797.dtsi` vs `0x190C0000` in `M05`) and confirming `PSCI CPU_ON` FID (`0x84000003` vs `0xC4000003`).
4. **Verify `fastboot boot` RAM-boot capability** on PRO 7 (re-enumerate hub `1-9.4` physically first — outside this task) using the *unmodified stock* `boot.img` before testing any custom image.

**Exit Criteria (M0):** Complete `stock.dts` diff table committed for `pro7s` (and `mx6`); zero `UNVERIFIED` macros left in `mtk_meizu_board_defs.h` for the target being booted; `ramoops` `console-ramoops-0` confirmed surviving warm reboot.

---

### Milestone 1 — `mtkloader` → Early UART & RAM-FB `"hello from XNU"` (Zero WDT Reboot)
1. **Build `fbdiag-mtk` first** (tiny probe linked at `0x40080000`, built with `clang --target=aarch64-none-elf -ffreestanding -nostdlib -fno-builtin -mgeneral-regs-only -mstrict-align -Os -T link.ld`):
   - Call `mtk_wdt_disable(MTK_TOPRGU_BASE)` (save `mtk_wdt_read_status()` first!).
   - Call `mtk_uart_init_keep_baud(MTK_UART0_BASE)` → print `"fbdiag: hello CurrentEL=%d CNTFRQ=%llu MPIDR=%llx\n"`.
   - Dump `ID_AA64MMFR0_EL1` (`TGran16`), `ID_AA64ISAR0_EL1` (`AES/SHA/CRC32/LSE`), `SCTLR_EL1`, `CNTPCT_EL0 - CNTVCT_EL0` (`CNTVOFF` delta!), and `ICC_CTLR_EL1` (if GICv3).
   - Call `mtk_ovl0_prepare_simplefb(MTK_DISP_OVL0_BASE)` (verify `*(OVL0 + 0xF40) == fb_base_l` *before* writing!), paint 6 alpha test bars + bitmap `"hello from mtkloader"` onto `fb_base`.
   - Save output to `ramoops` console zone + chain-boot back to Android `Image`.
2. **Build XNU-8796 (`DEVELOPMENT_ARM64_BCM2837`) with ARMv8.0-A patches:**
   - Apply `BCM2837.h` (`__ARM_PAN_AVAILABLE__ 0`), `MakeInc.def` (remove `+pan`), `pe_serial.c` (`MTK_UART`), `gic_v3_irq.c` (`mtk_gicv3_clear_eoimode()` + `mtk_sysirq_set_invert()`), `psci_smp.c` (SMC32 fallback).
   - Pack `boot.img` v0 via `chainboot-mtk.py` with `cpus=1 debug=0x8 serial=3 -v`.
3. **Boot in RAM (`fastboot boot`):**
   - `mtkloader` hands off to XNU `_start` → `PE_init_platform()` prints **`"hello from XNU"`** to `UART0` (if wired, 1.8 V pads) **and** linear RAM framebuffer (`-v`) **and** `ramoops` console via `xnu_return_stub`!
   - Wait **> 60 seconds** to prove `TOPRGU` watchdog is disarmed (no 30 s reboot loop).

**Exit Criteria (M1):** Clean `"hello from XNU"` banner visible on screen + `ramoops` `console-ramoops-0` (and `UART0` if physically attached); uptime > 60 s with 0 WDT resets; `xnu_return_stub` returns cleanly to Android with log intact.

---

### Milestone 2 — GICv3 Interrupts & 13 MHz ARM Generic Timer Tick (`cpus=1`)
1. **Verify `CNTVOFF_EL2 == 0`:** In `jump_to_kernel()` (`start.S`), if entered at `EL2`, execute `msr cntvoff_el2, xzr` before `eret`.
2. **Verify `GICv3` distributor/redistributor:**
   - Match `GICR_TYPER[63:32]` against boot core `MPIDR_EL1` (`0x000`).
   - Confirm `mtk_gicv3_clear_eoimode()` cleared `ICC_CTLR_EL1` bit 1 (write-then-read verify!).
   - Confirm `GICR_IGROUPR0` / `GICR_IGRPMODR0` place `INTID 27` (virtual timer PPI 11) in Group 1 NS, `ICC_PMR_EL1 = 0xFF`, `ICC_IGRPEN1_EL1 = 1`.
   - *(PRO 7 contingency: if M0 finds `arm,gic-400`, switch to `-DPRO7_GIC_IS_V3=0` and wire `gic_v2_irq.c` using `GICD=0x10231000`, `GICC=0x10232000`.)*
3. **Wire `sysirq` polarity inverter** (`mtk_sysirq_set_invert()`) in `gic_v3_spi_attach()` so future `LEVEL_LOW` SPIs (UART0 `91`, MSDC0, MTU3 `72`, PWRAP `163`, RDMA0 EOF) fire cleanly without storms.
4. **Verify 13 MHz `rtclock` tick:**
   - ADT `/cpus/cpu0/timebase-frequency = 13000000` (`rtclock.c`: `numer=1000, denom=13`).
   - Run a 5-second sleep test (`delay_for_interval` / `mach_absolute_time()` delta) and confirm wall-clock elapsed time = `5.00 s ± 0.05 s` and IRQ counter increments continuously (> 100 ticks, proving `EOImode=0` didn't silence the timer after tick #1!).

**Exit Criteria (M2):** Stable repeating `vtimer` INTID 27 interrupts (≥ 100 ticks), accurate `13 MHz` clock (`5 s` real ≈ `5 s` XNU), clean `loader_return_after=15` return into Android with log saved.

---

### Milestone 3 — PSCI SMP Secondary Cores & `simplefb` Splash Screen
1. **PSCI `CPU_ON` probe (from `fbdiag` before XNU SMP):**
   - Probe `PSCI_CPU_ON_64` (`0xC4000003`) on one spare core (`0x001` on PRO 7, `0x200` A72 on MX6). If it returns `-1` (`NOT_SUPPORTED`), switch to `PSCI_CPU_ON_32` (`0x84000003`).
   - Confirm `PSCI_SYSTEM_RESET` (`0x84000009`) preserves `ramoops` / `MARKER_PA` (fallback: `mtk_wdt_swrst()`).
2. **Enable SMP incrementally (one core count per run):**
   - **Critical `mtkloader` rule:** Never put `WATCH_CORE` inside ADT `/cpus` (otherwise `PSCI CPU_ON` returns `ALREADY_ON` and hangs XNU rendezvous!).
   - **PRO 7 (`MT6757CD`, 8×A53):** `cpus=2` → `cpus=4` → `cpus=7` (keep 1 spare if watcher active, or `cpus=8` with `XNU_WATCH_SECONDS=0`).
   - **MX6 (`MT6797`, 2×A72 + 8×A53):** `cpus=2` (`0x000` + `0x200` A72!) → `cpus=3` (`0x000` + both A72s `0x200, 0x201`!) → bump `MAX_CPUS=10, MAX_CPU_CLUSTERS=3` (`CLUSTER_TYPE_P` = A72, `CLUSTER_TYPE_E` = both A53 clusters) → `cpus=10`.
   - Verify `psci_smp_start_cpu()` cleans `__TEXT`, `__DATA_CONST`, `__TEXT_EXEC`, `__DATA`, `__BOOTDATA`, and all `cpu_data_t` to PoC before `CPU_ON` (required because secondary cores start with MMU/caches OFF!).
   - Verify every secondary core clears `ICC_CTLR_EL1.EOImode` in `gic_v3_irq_cpu_init()` and checks in with `psci_smp_cpu_running()`.
3. **`simplefb` Splash Screen (`MiniIOMobileFramebuffer` Day-1 Handoff):**
   - Keep `DISP_OVL0` / `DISP_RDMA0` / `DSI0` clocks and `SCPSYS MM` domain **ON** (do **not** gate `MMSYS` or enable `M4U`!).
   - Verify `OVL_L0_ADDR` (`0xF40`) holds a `< 4 GB` PA matching `atag,videolfb-fb_base_l`.
   - Call `mtk_ovl0_prepare_simplefb(MTK_DISP_OVL0_BASE)`: clears `OVL_CON_AEN` (so `0x00RRGGBB` isn't invisible!) and sets `OVL_SRC_CON = 1` (hides LK's layer-3 "Orange State" warning banner!).
   - Honor `MTK_FB_ALIGNMENT_PX = 32` (`pitch = 4352` bytes on `1080×1920`, **not** `4320`!).
   - *PRO 7 AMOLED note:* Check `DSI_MODE_CTRL` in M0/M1 — if Samsung Super AMOLED runs in **Command Mode** (internal GRAM) rather than Video Mode, add `DISP_MUTEX` single-mode trigger + `DSI0` frame-start commit; if Video Mode, continuous `OVL0` scanout updates automatically.
   - Flip `v_display = 1` and draw a clean full-screen HakiOS splash screen + status band (SoC name, CPU count online, `CNTFRQ`, RAM window, uptime counter) using `mtk_fb_put_pixel_argb()` → hand over to `MiniIOMobileFramebuffer` + `OSMesa` (`GL=1`) next (Milestone 4: SpringBoard!).

**Exit Criteria (M3):** All target cores (`8/8` PRO 7, `3/3` or `10/10` MX6) report `PSCI_SMP_CPU_RUNNING` with zero hangs; full-screen `1080×1920` splash screen rendered cleanly with no Orange State overlay, no red/blue channel swap, and correct `4352`-byte stride; clean return to Android.

---

## 5. Next Milestones (Out of Scope for Stage-1, Pointer to M20)
- **M4 (Day-1 SpringBoard `GL=1`):** RAM-disk iOS 16.5 rootfs → `MiniIOMobileFramebuffer` + `OSMesa` → SpringBoard.
- **M5 (USB Bench Parity):** Polled PIO `mtk_mtu3` (PRO 7) / `mtk_musb` (MX6) → reuse ~1,800+ LOC `vayu_usbnet_ecm.c` + `mux.c` (`en2`, TCP `5140`/`5141`/`5143`, `05ac:12a8`).
- **M6 (Offline Daily-Driver):** `mtk_msdc` (eMMC 5.1 PIO→DMA) + `mt65xx_i2c` + Touch + `mBack` (`HAKIOS_BUTTON_HOME`) + `mtk_afe` (`CS43130` on PRO 7) + optional PRO 7 rear 1.91" AMOLED `RM67162` status strip!
- **M7 (Hardware GPU):** `mtk_mali_panfrost` (`ARM_MALI_LPAE` on Mali-T880) + Mesa Panfrost Midgard.

---

## 6. Key References
- Local board header: [mtk_meizu_board_defs.h](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/mtk_meizu_board_defs.h)
- Upstream MTK loader: `/home/vlad/brawl2/wt-upstream-main` ref `remotes/upstream/mtk:mtkloader/{start.S,link.ld,mtkloader.c,mtkdbg.h}`
- Local XNU core: [BCM2837.h](file:///home/vlad/brawl2/rb-k33/tree/pexpert/pexpert/arm64/BCM2837.h), [board_config.h](file:///home/vlad/brawl2/rb-k33/tree/pexpert/pexpert/arm64/board_config.h), [boot.h](file:///home/vlad/brawl2/rb-k33/tree/pexpert/pexpert/arm64/boot.h), [gic_v3_irq.c](file:///home/vlad/brawl2/rb-k33/tree/osfmk/arm64/gic_v3_irq.c), [psci_smp.c](file:///home/vlad/brawl2/rb-k33/tree/osfmk/arm64/psci_smp.c), [pe_serial.c](file:///home/vlad/brawl2/rb-k33/tree/pexpert/arm/pe_serial.c), [pe_identify_machine.c](file:///home/vlad/brawl2/rb-k33/tree/pexpert/arm/pe_identify_machine.c)
- Upstream Linux `mt6797.dtsi`: [_mt6797.dtsi](file:///home/vlad/brawl2/meizu-ios-research/_mt6797.dtsi)
- Research reports: [meizu-ios-feasibility.md](file:///home/vlad/brawl2/reports/meizu-ios-feasibility.md), [M01](file:///home/vlad/brawl2/meizu-ios-research/M01_meizu_fleet_audit.md), [M02](file:///home/vlad/brawl2/meizu-ios-research/M02_hakios_xnu_android_vacuum.md), [M03](file:///home/vlad/brawl2/meizu-ios-research/M03_mtk_bootchain_xnuloader.md), [M04](file:///home/vlad/brawl2/meizu-ios-research/M04_armv80_cpu_16k_xnu.md), [M05](file:///home/vlad/brawl2/meizu-ios-research/M05_mtk_gic_timer_wdt.md), [M06](file:///home/vlad/brawl2/meizu-ios-research/M06_mtk_pmic_pwrap_power.md), [M09](file:///home/vlad/brawl2/meizu-ios-research/M09_mtk_display_pro7_rear_amoled.md), [M10](file:///home/vlad/brawl2/meizu-ios-research/M10_meizu_touch_mback_touchid.md), [M17](file:///home/vlad/brawl2/meizu-ios-research/M17_github_pro7_sources_patches.md), [M18](file:///home/vlad/brawl2/meizu-ios-research/M18_github_mx6_mt6797_mainline.md), [M20](file:///home/vlad/brawl2/meizu-ios-research/M20_meizu_ios_master_roadmap.md)

# M05 — MediaTek GICv2/GICv3, ARM Generic Timer, TOPRGU Watchdog & UART (Meizu PRO 7 / PRO 7 Plus / MX6)

Research date: 2026-12-21  
Scope: Low-level interrupt controller, architected timer, watchdog (`TOPRGU` / `mtk-wdt`), and early serial console (`mtk-uart`) for Day-1 XNU (HakiOS) boot on:
- **Meizu MX6** — `MT6797` (Helio X20, 10-core tri-cluster: 4×A53 + 4×A53 + 2×A72)
- **Meizu PRO 7** — `MT6757CD` (Helio P25, 8-core dual-cluster: 4×A53 + 4×A53)
- **Meizu PRO 7 Plus** — `MT6799` (Helio X30, 10-core tri-cluster: 4×A35 + 4×A53 + 2×A73)

HakiOS reference tree inspected: `build:/mnt/rb3/hakios-spill/i16-f12/tree/` (commit `d8ec192 base`).

> [!IMPORTANT]
> **Hardware safety / honesty note:** Only `MT6797` has a mainline Linux `mt6797.dtsi`. Meizu did **not** release official public kernel sources for PRO 7 (`MT6757CD`) or PRO 7 Plus (`MT6799`). Exact `GIC`/`sysirq` base addresses for `MT6757CD` and `MT6799` are marked **UNVERIFIED — extract from stock `boot.img` DTB** before writing any bootloader or XNU mapping. Do **not** guess MMIO addresses on live phones.

---

## 1. SoC Quick-Reference Matrix

| Subsystem | Meizu MX6 (`MT6797`) | Meizu PRO 7 (`MT6757CD`) | Meizu PRO 7 Plus (`MT6799`) |
|---|---|---|---|
| **BROM `hw_code` / `dacode`** (`mtkclient brom_config.py`) | `0x279` / `0x6797` | `0x551` / `0x6757` *(note: separate `0x688` entry exists — verify on device!)* | `0x562` / `0x6799` |
| **CPU topology** | 10 cores, 3 clusters (4×A53 + 4×A53 + 2×A72) | 8 cores, 2 clusters (4×A53 + 4×A53) | 10 cores, 3 clusters (4×A35 + 4×A53 + 2×A73) |
| **GIC version** | **GICv3** (`arm,gic-v3`, verified in mainline `mt6797.dtsi`) | **GICv3** (indicated by `GICv3: CPU0: found redistributor` boot log; verify in stock DTB) | **UNVERIFIED** (verify `arm,gic-v3` vs `gic-400` in stock DTB) |
| **GICD base / size** | `0x19000000` / `0x10000` | **UNVERIFIED** — extract from stock DTB | **UNVERIFIED** — extract from stock DTB |
| **GICR base / size** | `0x190c0000` / `0x200000` *(min `0x140000` for 10×128 KB frames)* | **UNVERIFIED** — extract from stock DTB | **UNVERIFIED** — extract from stock DTB |
| **`sysirq` / `intpol` base** | Two banks: `0x10220620` (`0x20`) & `0x10220690` (`0x10`) (`mediatek,mt6797-sysirq`) | **UNVERIFIED** — extract from stock DTB | **UNVERIFIED** — extract from stock DTB |
| **ARM Generic Timer (`CNTFRQ`)** | 13 MHz *(verify `CNTFRQ_EL0` on device)* | 13 MHz *(verify on device)* | 13 MHz *(verify on device)* |
| **`vtimer` PPI (`INTID`)** | DT `GIC_PPI 11` → **INTID 27** | **27** expected (verify in stock DTB) | **27** expected (verify in stock DTB) |
| **`TOPRGU` Watchdog base** | **`0x10007000`** (`mt6797.dtsi` & `mtkclient`) | **`0x10007000`** (`0x551` in `mtkclient`) *(verify vs `0x688` = `0x10211000`!)* | **`0x10211000`** (`0x562` in `mtkclient` — **shifted!**) |
| **AP `UART0` base** | **`0x11002000`**, size `0x400`, `GIC_SPI 91 LOW` (`mt6797.dtsi` & `mtkclient`) | **`0x11002000`** (`0x551` in `mtkclient`) | **`0x11020000`** (`0x562` in `mtkclient` — **shifted!**) |
| **UART clock / reg layout** | 26 MHz, `reg-shift = <2>` (32-bit stride) | 26 MHz, `reg-shift = <2>` (verify in DTB) | 26 MHz, `reg-shift = <2>` (verify in DTB) |

> [!WARNING]
> **Critical Watchdog & UART address shift on `MT6799` (and possibly `0x688`):**  
> `bkerler/mtkclient` `brom_config.py` explicitly lists:
> - `0x279` (`MT6797/MT6767`): `watchdog=0x10007000`, `uart=0x11002000`
> - `0x551` (`MT6757/MT6757D`, Helio P20): `watchdog=0x10007000`, `uart=0x11002000`
> - `0x562` (`MT6799`, Helio X30): `watchdog=0x10211000`, `uart=0x11020000`
> - `0x688` (`MT6757/MT6757D` variant entry): `watchdog=0x10211000` (check exact `hw_code` of the PRO 7 unit via BROM/Preloader and stock DTB before writing!).

---

## 2. How HakiOS XNU Handles GIC, `vtimer_intid`, Timebase, SMP & Serial

Inspected directly in `build:/mnt/rb3/hakios-spill/i16-f12/tree/`:

### 2.1 GICv3 Only — No GICv2 Driver
- There is **no GICv2 (`GICC_*` MMIO) driver** in this tree.
- Interrupts are enabled by `#define GENERIC_GIC_V3_IRQ 1` in `pexpert/pexpert/arm64/BCM2837.h:14`.
- `pexpert/arm/pe_fiq.c:172-180` routes `pe_init_fiq()` directly to `gic_v3_irq_cpu_init()` in `osfmk/arm64/gic_v3_irq.c`.
- Everything runs as **Group 1 Non-Secure IRQs** via `ICC_*_EL1` system registers (`ICC_SRE_EL1 |= 1`, `ICC_PMR_EL1 = 0xff`, `ICC_BPR1_EL1 = 0`, `ICC_IGRPEN1_EL1 = 1`, `ICC_IAR1_EL1`, `ICC_EOIR1_EL1`, `ICC_SGI1R_EL1`).
- Device Tree lookup (`gic_v3_irq.c:732-743`):
  ```c
  // Reads /arm-io/gic property "reg":
  // <uint64_t gicd_offset, uint64_t gicd_size, uint64_t gicr_offset, uint64_t gicr_size>
  vm_offset_t soc_base = pe_arm_get_soc_base_phys();
  gicd_base = ml_io_map(soc_base + reg[0], reg[1]);
  gicr_base = ml_io_map(soc_base + reg[2], reg[3]);
  gicr_size = reg[3];
  ```
  - Make sure `soc_base` + `reg[0]`/`reg[2]` yields the real physical `GICD`/`GICR` bases (e.g. for `MT6797`, `soc_base = 0`, `reg = <0 0x19000000 0 0x10000 0 0x190c0000 0 0x200000>`, or offset from `soc_base = 0x10000000`).
- **Redistributor matching** (`gic_v3_irq.c:59,622-640`):
  - Uses `GICR_FRAME_SIZE = 0x20000` (128 KB: 64 KB `RD_base` + 64 KB `SGI_base`).
  - Matches `GICR_TYPER[63:32]` against `((mpidr >> 32) & 0xff) << 24 | (mpidr & 0xffffff)` (full `Aff3.Aff2.Aff1.Aff0`). This **already works** for tri-cluster `MT6797`/`MT6799` (`Aff1 = 0, 1, 2`, `Aff0 = 0..3`).
  - Walks until `GICR_TYPER_LAST (1u << 4)` or end of `gicr_size`.
- **SGI routing** (`gic_v3_irq.c:155-161`):
  - `ICC_SGI1R_EL1 = ((uint64_t)sgi << 24) | (aff1 << 16) | (1ULL << (aff0 & 15))`.
  - Uses `GIC_SGI_SIGNAL = 0` and `GIC_SGI_STOP = 1`. **Already works** for tri-cluster `Aff1 = 0, 1, 2` (and `Aff0 < 16`).
- **SPI attach** (`gic_v3_irq.c:228-270`):
  - Programs `GICD_ICPENDR`, `GICD_ICACTIVER`, `GICD_IGROUPR` (Group 1), `GICD_IGRPMODR` (non-secure), `GICD_IPRIORITYR` (`0xa0`), `GICD_ICFGR` (`edge ? 2 : 0`), `GICD_IROUTER` (full `Aff3.Aff2.Aff1.Aff0`), and `GICD_ISENABLER`.
  - **MISSING for MediaTek:** `gic_v3_spi_attach()` does **NOT** program `intpol` (`sysirq`). Without `intpol` polarity inversion, any `IRQ_TYPE_LEVEL_LOW` or `IRQ_TYPE_EDGE_FALLING` SPI (most MediaTek peripherals, including `uart0`!) will either never fire or storm continuously.
- **Note on GICv2 fallback:** If `MT6799`'s stock DTB ever turns out to be GICv2 (`arm,gic-400` / `arm,cortex-a15-gic`), XNU would need a new `gic_v2_irq.c` using `GICC_*` MMIO registers (cannot reuse `gic_v3_irq.c`).

### 2.2 `vtimer_intid`
- `osfmk/arm64/gic_v3_irq.c:76,720-730`:
  ```c
  #define GIC_INTID_VTIMER_DEFAULT 27 /* EL1 virtual timer PPI on redwood/QEMU */
  ...
  if (PE_parse_boot_argn("vtimer_intid", &vtimer_intid, sizeof(vtimer_intid)) &&
      vtimer_intid >= 16 && vtimer_intid < GIC_INTID_SPI_MIN) {
      gic_vtimer_intid = vtimer_intid;
  }
  ```
- On `vayu` (SM8150), the virtual timer is on PPI 3 → INTID `19` (passed via `vtimer_intid=19`).
- On `MT6797`, upstream `mt6797.dtsi` lists:
  ```dts
  timer {
      compatible = "arm,armv8-timer";
      interrupt-parent = <&gic>;
      interrupts = <GIC_PPI 13 (GIC_CPU_MASK_SIMPLE(4) | IRQ_TYPE_LEVEL_LOW)>, /* Sec Phys = INTID 29 */
                   <GIC_PPI 14 (GIC_CPU_MASK_SIMPLE(4) | IRQ_TYPE_LEVEL_LOW)>, /* NS Phys  = INTID 30 */
                   <GIC_PPI 11 (GIC_CPU_MASK_SIMPLE(4) | IRQ_TYPE_LEVEL_LOW)>, /* Virtual  = INTID 27 */
                   <GIC_PPI 10 (GIC_CPU_MASK_SIMPLE(4) | IRQ_TYPE_LEVEL_LOW)>; /* Hyp      = INTID 26 */
  };
  ```
  - Virtual timer = `16 + 11 = 27` → matches `GIC_INTID_VTIMER_DEFAULT`. No `vtimer_intid` override needed if stock DTBs also use `GIC_PPI 11` (always verify!).
  - Notice `IRQ_TYPE_LEVEL_LOW` is standard for ARM architected timer PPIs into GIC; PPIs are wired directly into GICR, **not** through `sysirq`/`intpol`.

### 2.3 Timebase (`CNTFRQ_EL0` / `timebase-frequency`)
- `pexpert/arm/pe_identify_machine.c:68,85-97`:
  - Defaults `gPEClockFrequencyInfo.timebase_frequency_hz = 24000000`.
  - Overrides it from the running `/cpus/*` DT node property `"timebase-frequency"` (32- or 64-bit).
  - **Does NOT read `CNTFRQ_EL0`** — the bootloader/ADT **must** populate `timebase-frequency = <13000000>`!
- `osfmk/arm/rtclock.c:106-142` (`timebase_callback`):
  - Computes GCD(`NSEC_PER_SEC`, `timebase_frequency_hz`).
  - For **13 MHz** (`13000000`):
    - `GCD(1000000000, 13000000) = 1000000`
    - `rtclock_timebase_const.numer = 1000`
    - `rtclock_timebase_const.denom = 13` (exact rational math, zero drift!)
    - `rtclock_sec_divisor = 13000000`
    - `rtclock_usec_divisor = 13` (exact integer division!)

### 2.4 `MAX_CPUS` for Tri-Cluster Deca-Core SoCs
- `pexpert/pexpert/arm64/board_config.h:90-98`:
  ```c
  #ifdef ARM64_BOARD_CONFIG_BCM2837
  #define MAX_CPUS          8 /* the Raspberry Pi has four; the boards this runs on now have up to eight */
  #define MAX_CPU_CLUSTERS  1
  ```
- `MT6757CD` (8 cores) fits in `MAX_CPUS = 8`.
- `MT6797` (MX6) and `MT6799` (PRO 7 Plus) have **10 cores** across 3 clusters → bump `MAX_CPUS` to `10` (or expose only `<= 8` CPUs in the Day-1 ADT while bringing up single/dual-core).

### 2.5 Serial Console (`pe_serial.c`)
- `pexpert/arm/pe_serial.c` supports only: `DOCKCHANNEL_UART`, `APPLE_UART`, `PI3_UART`, and `VMAPPLE_UART` (PL011).
- There is **no 16550 / `mtk-uart` (`8250_mtk`) backend** yet. You must add a `struct pe_serial_functions` for `MTK_UART` and call `register_serial_functions(&mtk_uart_serial_functions)`.

---

## 3. MediaTek `sysirq` / `intpol` Polarity Inverter (CRITICAL Quirk)

Source: Linux `drivers/irqchip/irq-mtk-sysirq.c` and `mt6797.dtsi`.

On MediaTek SoCs, Shared Peripheral Interrupts (SPIs, `GIC INTID >= 32`, `hwirq = intid - 32`) pass through a **polarity inverter block (`sysirq` / `intpol-controller`)** inside `MCUCFG` before entering `GICD`.

- **GIC only accepts** active-high level (`IRQ_TYPE_LEVEL_HIGH`) or rising-edge (`IRQ_TYPE_EDGE_RISING`) on SPI inputs.
- For an active-low (`IRQ_TYPE_LEVEL_LOW`) or falling-edge (`IRQ_TYPE_EDGE_FALLING`) peripheral IRQ, `sysirq` sets its corresponding `INTPOL` bit to **`1`** (invert), so the GIC sees active-high / rising-edge.
- For `IRQ_TYPE_LEVEL_HIGH` or `IRQ_TYPE_EDGE_RISING`, the `INTPOL` bit is cleared to **`0`** (pass-through).
- **MT6797 quirk:** Unlike older single-bank SoCs, `MT6797` splits `intpol` across **two non-contiguous register banks**:
  ```dts
  sysirq: intpol-controller@10220620 {
      compatible = "mediatek,mt6797-sysirq", "mediatek,mt6577-sysirq";
      interrupt-controller;
      #interrupt-cells = <3>;
      interrupt-parent = <&gic>;
      reg = <0 0x10220620 0 0x20>,   /* Bank 0: 8 x 32-bit regs = 256 SPIs (hwirq 0..255) */
            <0 0x10220690 0 0x10>;   /* Bank 1: 4 x 32-bit regs = 128 SPIs (hwirq 256..383) */
  };
  ```
  *(Note: verify `which_word` / bank mapping against `drivers/irqchip/irq-mtk-sysirq.c` and the stock MX6 DTB; some MediaTek SoCs have non-linear gaps between banks.)*

### Minimal C Helper (for `gic_v3_irq.c`)
```c
/*
 * Invert polarity of a MediaTek SPI before programming GICD_ICFGR/ISENABLER.
 * intid: GIC interrupt ID (>= 32).
 * invert: true for IRQ_TYPE_LEVEL_LOW or IRQ_TYPE_EDGE_FALLING;
 *         false for IRQ_TYPE_LEVEL_HIGH or IRQ_TYPE_EDGE_RISING.
 * NOTE: On MT6797, bank0 = 0x10220620 (0x20, hwirq 0..255),
 *                   bank1 = 0x10220690 (0x10, hwirq 256..383).
 */
static void
mtk_intpol_set(vm_offset_t bank0_va, vm_offset_t bank1_va, uint32_t intid, bool invert)
{
    if (intid < 32) {
        return; /* PPIs/SGIs bypass sysirq/intpol */
    }
    uint32_t hwirq = intid - 32;
    uint32_t word  = hwirq >> 5;   /* / 32 */
    uint32_t bit   = hwirq & 0x1f; /* % 32 */
    vm_offset_t reg;

    if (word < 8) {
        reg = bank0_va + word * 4;
    } else if (word < 12 && bank1_va != 0) {
        reg = bank1_va + (word - 8) * 4;
    } else {
        return;
    }

    uint32_t val = *(volatile uint32_t *)reg;
    if (invert) {
        val |= (1u << bit);
    } else {
        val &= ~(1u << bit);
    }
    *(volatile uint32_t *)reg = val;
    __builtin_arm_dsb(DSB_SY);
}
```
> **Reminder:** In `GICD_ICFGR`, always program the GIC side as **active-high level (`0b00`)** or **rising-edge (`0b10`)** — `intpol` handles the active-low/falling inversion.

---

## 4. MediaTek Watchdog (`TOPRGU` / `mtk-wdt`)

Source: Linux `drivers/watchdog/mtk_wdt.c` and `mt6797.dtsi` / `mtkclient brom_config.py`.

**Base addresses:**
- `MT6797` (MX6): `0x10007000`, size `0x1000` (verified)
- `MT6757CD` (PRO 7): `0x10007000` (`0x551`, verify vs `0x688` = `0x10211000` on device!)
- `MT6799` (PRO 7 Plus): **`0x10211000`** (`0x562` — verify in stock DTB!)

### 4.1 Register Map

| Offset | Register | Key / Magic | Key Bits / Description |
|---|---|---|---|
| `+0x00` | `WDT_MODE` | `WDT_MODE_KEY = 0x22000000` | `[0]` `EN` (enable), `[1]` `EXT_POL_HIGH`, `[2]` `EXRST_EN`, `[3]` `IRQ_EN`, `[4]` `AUTO_START`, `[6]` `DUAL_EN`. Must OR `0x22000000` on **every** write or hardware ignores it! |
| `+0x04` | `WDT_LENGTH` | `WDT_LENGTH_KEY = 0x00000008` | `[15:5]` timeout count (`n << 5`). Driven by 32,768 Hz RTC; 1 unit = `512 / 32768 s = 15.625 ms`. `timeout_sec << 6` = seconds (max `31` s in Linux driver). |
| `+0x08` | `WDT_RST` | `WDT_RST_RELOAD = 0x00001971` | Write `0x1971` to reload (pet/kick) the watchdog counter. |
| `+0x0C` | `WDT_STATUS` | — | Previous reset cause flags. **Cleared** when `WDT_MODE` is written — back up first if needed. |
| `+0x14` | `WDT_SWRST` | `WDT_SWRST_KEY = 0x00001209` | Write `0x1209` to trigger immediate software system reset. |
| `+0x20` | `WDT_NONRST_REG` | — | Scratch register preserved across WDT reset *(verify exact offset per SoC in stock kernel)*. |

### 4.2 Day-1 C Snippets (Disable, Pet, Reboot)

```c
#define WDT_MODE            0x00
#define WDT_MODE_EN         (1u << 0)
#define WDT_MODE_EXT_POL_HI (1u << 1)
#define WDT_MODE_EXRST_EN   (1u << 2)
#define WDT_MODE_IRQ_EN     (1u << 3)
#define WDT_MODE_AUTO_START (1u << 4)
#define WDT_MODE_DUAL_EN    (1u << 6)
#define WDT_MODE_KEY        0x22000000u

#define WDT_LENGTH          0x04
#define WDT_LENGTH_KEY      0x00000008u
#define WDT_LENGTH_TIMEOUT(n) ((uint32_t)(n) << 5)

#define WDT_RST             0x08
#define WDT_RST_RELOAD      0x00001971u

#define WDT_STATUS          0x0c
#define WDT_SWRST           0x14
#define WDT_SWRST_KEY       0x00001209u

static inline void wdt_w32(vm_offset_t base, uint32_t off, uint32_t val) {
    *(volatile uint32_t *)(base + off) = val;
}
static inline uint32_t wdt_r32(vm_offset_t base, uint32_t off) {
    return *(volatile uint32_t *)(base + off);
}

/* 1. Disable watchdog immediately at Day-1 kernel/shim entry (no resets during bring-up). */
static void
mtk_wdt_disable(vm_offset_t wdt_base)
{
    uint32_t mode = wdt_r32(wdt_base, WDT_MODE);
    mode &= ~(WDT_MODE_EN | WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN);
    wdt_w32(wdt_base, WDT_MODE, mode | WDT_MODE_KEY);
    wdt_w32(wdt_base, WDT_RST, WDT_RST_RELOAD);
    __builtin_arm_dsb(DSB_SY);
}

/* 2. Safe alternative: leave WDT armed with 31s timeout and pet periodically. */
static void
mtk_wdt_set_timeout_and_pet(vm_offset_t wdt_base, uint32_t sec)
{
    if (sec > 31) sec = 31;
    wdt_w32(wdt_base, WDT_LENGTH, WDT_LENGTH_TIMEOUT(sec << 6) | WDT_LENGTH_KEY);
    wdt_w32(wdt_base, WDT_RST, WDT_RST_RELOAD);
    __builtin_arm_dsb(DSB_SY);
}

/* 3. Clean software reboot (e.g. panic return / recovery). */
static void __attribute__((noreturn))
mtk_wdt_swrst(vm_offset_t wdt_base)
{
    uint32_t mode = wdt_r32(wdt_base, WDT_MODE);
    mode &= ~(WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN);
    wdt_w32(wdt_base, WDT_MODE, mode | WDT_MODE_KEY);
    __builtin_arm_dsb(DSB_SY);
    wdt_w32(wdt_base, WDT_SWRST, WDT_SWRST_KEY);
    for (;;) {
        __builtin_arm_wfe();
    }
}
```

> [!CAUTION]
> Always verify `wdt_base` from the target device's stock DTB before enabling `mtk_wdt_disable()` or `mtk_wdt_swrst()` — `MT6799` uses `0x10211000`, whereas `MT6797` and `MT6757 (0x551)` use `0x10007000`. Note also that writing `WDT_MODE` clears `WDT_STATUS`; read/save `WDT_STATUS` first if you want boot-reason telemetry.

---

## 5. MediaTek `mtk-uart` (`8250_mtk`) Early `kprintf` Console

Source: Linux `drivers/tty/serial/8250/8250_mtk.c` and `mt6797.dtsi`.

**Base addresses:**
- `MT6797` (MX6): `0x11002000`, size `0x400`, `GIC_SPI 91 IRQ_TYPE_LEVEL_LOW` (verified)
- `MT6757CD` (PRO 7): `0x11002000` (`0x551`, verify in stock DTB!)
- `MT6799` (PRO 7 Plus): **`0x11020000`** (`0x562`, verify in stock DTB!)
- Input clock: **26,000,000 Hz** (26 MHz crystal).
- Register spacing: **`reg-shift = <2>`** (every register offset is multiplied by 4 bytes).

### 5.1 Register Map (`offset << 2`)

| Byte Offset | Index | Register | Notes |
|---|---|---|---|
| `+0x00` | `0x00` | `RBR` / `THR` / `DLL` | RX data (R), TX data (W), Divisor Latch Low (`DLAB=1`) |
| `+0x04` | `0x01` | `IER` / `DLM` | Interrupt Enable / Divisor Latch High (`DLAB=1`) |
| `+0x08` | `0x02` | `IIR` / `FCR` | Interrupt ID (R) / FIFO Control (W) |
| `+0x0C` | `0x03` | `LCR` | Line Control (`0x03` = 8N1, `0x80` = `DLAB`) |
| `+0x10` | `0x04` | `MCR` | Modem Control |
| `+0x14` | `0x05` | `LSR` | Line Status: bit `0` (`0x01`) = `DR` (RX ready), bit `5` (`0x20`) = `THRE` (TX ready) |
| `+0x18` | `0x06` | `MSR` | Modem Status |
| `+0x1C` | `0x07` | `SCR` | Scratchpad |
| `+0x24` | `0x09` | `UART_MTK_HIGHS` | High-speed mode select (MediaTek extension; `0`=/16, `1`=/8, `2`=/4, `3`=custom `SAMPLE_COUNT`) |
| `+0x28` | `0x0a` | `UART_MTK_SAMPLE_COUNT` | Oversampling count (`sample_count - 1`) |
| `+0x2C` | `0x0b` | `UART_MTK_SAMPLE_POINT` | RX sampling point (`(sample_count / 2) - 1`) |
| `+0x34` | `0x0d` | `UART_MTK_RATE_FIX` | Rate fix / clock select |
| `+0x54` | `0x15` | `UART_MTK_FRACDIV_L` | Fractional divider LSB |

### 5.2 Day-1 Polling `pe_serial_functions` Skeleton (for `pexpert/arm/pe_serial.c`)

Preloader/LK already initializes `UART0` (typically `921600` or `115200` 8N1) and enables its infra clock + GPIO pinmux. For Day-1 `kprintf`, **do not touch the baud registers** until you confirm output — just mask UART IRQs and poll `LSR`:

```c
#ifdef MTK_UART
static vm_offset_t mtk_uart_base_vaddr = 0;

#define MTK_UART_RBR_THR  (*(volatile uint32_t *)(mtk_uart_base_vaddr + (0x00u << 2)))
#define MTK_UART_IER      (*(volatile uint32_t *)(mtk_uart_base_vaddr + (0x01u << 2)))
#define MTK_UART_LSR      (*(volatile uint32_t *)(mtk_uart_base_vaddr + (0x05u << 2)))
#define MTK_UART_LSR_DR   0x01u
#define MTK_UART_LSR_THRE 0x20u

static unsigned int mtk_uart_tr0(void) { return (MTK_UART_LSR & MTK_UART_LSR_THRE) != 0; }
static void         mtk_uart_td0(uint8_t c) { MTK_UART_RBR_THR = c; }
static unsigned int mtk_uart_rr0(void) { return (MTK_UART_LSR & MTK_UART_LSR_DR) != 0; }
static uint8_t      mtk_uart_rd0(void) { return (uint8_t)(MTK_UART_RBR_THR & 0xffu); }

static void
mtk_uart_init(void)
{
    /* Leave Preloader/LK baud rate, HIGHS, SAMPLE_COUNT and pinmux intact. */
    MTK_UART_IER = 0;
}
#endif /* MTK_UART */
```
*If UART0 is left uninitialized/silent:* check (a) `infrasys` UART0 clock gate, (b) TX/RX GPIO pinctrl muxing, and (c) board test points (physical UART pads on Meizu phones often run at **1.8 V** logic).

---

## 6. Day-1 Pre-Flight Checklist (Stock DTB Extraction)

Before writing any XNU board header or shim for **PRO 7 (`MT6757CD`)**, **PRO 7 Plus (`MT6799`)**, or **MX6 (`MT6797`)**, extract the exact device tree from each device's stock `boot.img`:

```bash
unpack_bootimg --boot_img boot.img --out out/
dtc -I dtb -O dts -o stock.dts out/dtb   # (or split concatenated DTBs after kernel Image)
grep -n -A 15 -E "interrupt-controller@|intpol-controller@|sysirq|watchdog@|serial@110|armv8-timer|cpus \{" stock.dts
```

Verify and lock down these 7 values per phone:
1. `gic`: `compatible` (`arm,gic-v3` vs `arm,gic-400`), `GICD` base+size, `GICR` base+size (must cover `N_CPUS * 0x20000`).
2. `sysirq` / `intpol-controller`: exact register bank base(s) and size(s) (1 bank vs 2 banks).
3. `timer`: `GIC_PPI` index for virtual timer (`11` → `vtimer_intid = 27`).
4. `CNTFRQ_EL0`: read directly on target CPU in shim/EL1 (`mrs x0, cntfrq_el0`) — confirm `13000000` Hz (0x00C65D40) and put it in ADT `timebase-frequency`.
5. `watchdog`: exact base (`0x10007000` vs `0x10211000`) and `WDT_NONRST_REG` offset.
6. `uart0`: exact base (`0x11002000` vs `0x11020000`), `GIC_SPI` number, clock rate, and baud rate used by LK.
7. `cpus`: exact `reg` (`MPIDR` `Aff1.Aff0`) values for all 8 (`MT6757CD`) or 10 (`MT6797`/`MT6799`) cores, and bump `MAX_CPUS` in `pexpert/pexpert/arm64/board_config.h` to `10` for deca-core targets.

---

## Sources
- HakiOS XNU tree: `build:/mnt/rb3/hakios-spill/i16-f12/tree/` (`osfmk/arm64/gic_v3_irq.c`, `pexpert/arm/pe_fiq.c`, `pexpert/arm/pe_identify_machine.c`, `pexpert/arm/pe_serial.c`, `pexpert/pexpert/arm64/BCM2837.h`, `pexpert/pexpert/arm64/board_config.h`, `osfmk/arm/rtclock.c`).
- Mainline Linux: `arch/arm64/boot/dts/mediatek/mt6797.dtsi` (GICv3 `0x19000000`/`0x190c0000`, `sysirq` `0x10220620`/`0x10220690`, `watchdog` `0x10007000`, `uart0` `0x11002000`, `arm,armv8-timer`).
- Mainline Linux: `drivers/irqchip/irq-mtk-sysirq.c` (`mtk_sysirq_set_type`, `INTPOL` bit polarity logic).
- Mainline Linux: `drivers/watchdog/mtk_wdt.c` (`WDT_MODE`, `WDT_MODE_KEY = 0x22000000`, `WDT_LENGTH_KEY = 0x8`, `WDT_RST_RELOAD = 0x1971`, `WDT_SWRST_KEY = 0x1209`, 32,768 Hz / 512 ticks).
- Mainline Linux: `drivers/tty/serial/8250/8250_mtk.c` (`UART_MTK_HIGHS = 0x09`, `SAMPLE_COUNT = 0x0a`, `SAMPLE_POINT = 0x0b`, `RATE_FIX = 0x0d`, `FRACDIV_L = 0x15`, `reg-shift = 2`, 26 MHz).
- `bkerler/mtkclient`: `mtkclient/config/brom_config.py` (`0x279` MT6797, `0x551` & `0x688` MT6757/MT6757D, `0x562` MT6799).

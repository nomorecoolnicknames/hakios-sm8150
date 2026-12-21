# M06 — MediaTek PMIC (`MT6351` / `MT6335` / `MT6336`), `PWRAP`, Clocks (`CCF`), `SPM` & Power/Battery

Scope: **Meizu MX6 (`MT6797`, Helio X20)**, **Meizu PRO 7 Standard (`MT6757CD`, Helio P25)**, and **Meizu PRO 7 Plus (`MT6799`, Helio X30)**.
Status: Read-only web/source research. Every address/offset verified against public Linux/TF-A/teardown sources is labeled as such; anything absent from public mainline sources is explicitly flagged **MUST verify from stock DT/LK/kernel dump**.

---

## 1. Exact PMIC & Charger Chips

| Device | SoC | Main PMIC (via `PWRAP`) | Sub-PMIC / Charger IC (I²C) | Fast-Charge / Notes |
|---|---|---|---|---|
| **Meizu MX6** (2016) | `MT6797` (Helio X20) | **`MT6351V`** | **TI `BQ25892`** (7-bit I²C **`0x6B`**) | mCharge 3.0 (high-voltage; sibling to MTK Pump Express Plus). Confirmed by [iFixit MX6 teardown](https://www.ifixit.com/). `MT6351` integrates bucks, LDOs, RTC, 15-bit `AUXADC`, `FGADC` fuel gauge, and audio codec. |
| **Meizu PRO 7 Std** (2017) | `MT6757CD` (Helio P25) | **`MT6351DV`** *(platform pair; verify suffix on board)* | **Richtek `RT5081`** (7-bit I²C **`0x34`** PMU/charger, **`0x4E`** USB Type-C/PD TCPC) | High-voltage mCharge. `RT5081` confirmed in PRO 7 Standard teardown (OFweek). `RT5081` is a Richtek (MediaTek subsidiary) sibling/equivalent to **`MT6370`** (charger + USB-C/PD TCPC + flash LED + display bias). **Not `MT6355`** for standard P20/P25 reference designs. |
| **Meizu PRO 7 Plus** (2017) | `MT6799` (Helio X30, 10 nm) | **`MT6335`** (*Artemis*, part `MT6335WP`) | **`MT6336`** (part `MT6336WP`, switching/companion charger) | mCharge 4.0 (25 W, 5 V / 5 A low-voltage direct charge; MT6799 natively supports Pump Express 3.0). Stock profile (`deviceinfohw.ru`): Android 7.0, kernel `4.4.22` (`meizu_PRO7Plus_CN`), Cirrus Logic `CS43130` + `CS35L35` audio. Confirm whether an extra PD/direct-charge load switch sits alongside `MT6336` via stock DT/I2C scan. |

### Key I²C Charger Register Notes
- **TI `BQ25892` (MX6, 7-bit addr `0x6B` — note `BQ25890` is `0x6A`):**
  - Register range `0x00`–`0x14` (`REG00`–`REG14`):
    - `0x00` (`REG00`): Input current limit
    - `0x01` (`REG01`): `VINDPM` offset / watchdog setup
    - `0x02` (`REG02`): Fast-charge current (up to 5 A)
    - `0x03` (`REG03`): Pre-charge / termination current
    - `0x04` (`REG04`): Charge voltage limit (e.g. 4.2 V–4.4 V)
    - `0x05` (`REG05`): Charge termination / safety timer
    - `0x06` (`REG06`): IR compensation / thermal regulation
    - `0x07` (`REG07`): Misc control (`DP/DM` handshake, timers, `BATFET` disable)
    - `0x08` (`REG08`): System status (`VBUS` type, charging state)
    - `0x09` (`REG09`): Fault flags (watchdog, boost, charge, thermal)
    - `0x0A`–`0x14`: ADC readings (`VBAT`, `VSYS`, `TS`, `VBUS`, `ICHG`) and control.
- **Richtek `RT5081` / `RT5081A` (PRO 7 Standard):**
  - Multi-address I²C device: **`0x34`** (core PMU / charger / bias / LEDs) and **`0x4E`** (USB Type-C & PD TCPC). Note adjacent platform display/sensor chips sometimes occupy `0x18` / `0x3E` — confirm exact bus number and addresses from stock DTB before probing.
- **MediaTek `MT6335` + `MT6336` (PRO 7 Plus):**
  - `MT6335` is the primary PMIC (core rails + RTC) accessed over `PWRAP`; `MT6336` handles switching-charger / companion power duties (verify bus — I²C vs `PWRAP` — from stock kernel DT / `mt6336` driver).

---

## 2. MediaTek PMIC Wrapper (`PWRAP`, `0x1000D000`)

MediaTek SoCs do **not** talk to the main PMIC over standard I²C; they use the **PMIC Wrapper (`PWRAP`)**, a specialized SPI master bridge with hardware arbitration and multiple **WACS** (Wrapper Access Control System) channels (`WACS0`..`WACS2`/`WACS3`).

Because **Preloader / LK already initializes `PWRAP`** (SPI timing, pinmux, cipher/handshake, and `WACS2` enable) before jumping to the kernel, **XNU does NOT need the full `pwrap_init()` sequence**. It only needs to verify `INIT_DONE2 != 0` and poll `WACS2` (~60 lines of MMIO code).

### Base Address & Register Offsets

| Register | `MT6797` (verified, mainline `mt6797_regs`) | `MT6757CD` / `MT6799` |
|---|---|---|
| Base (`PWRAP_BASE`) | **`0x1000D000`** (size `0x1000`) | Typically `0x1000D000` — **verify in stock DT** |
| `PWRAP_WACS2_EN` | **`0x98`** | **MUST verify** (v1 IP near `0x98`–`0xC8`; newer v2 IP moved WACS2 to `0xC20`+) |
| `PWRAP_INIT_DONE2` | **`0x9C`** | **MUST verify** |
| `PWRAP_WACS2_CMD` | **`0xA0`** | **MUST verify** |
| `PWRAP_WACS2_RDATA` | **`0xA4`** | **MUST verify** |
| `PWRAP_WACS2_VLDCLR` | **`0xA8`** | **MUST verify** |

### Bitfield Layout (CRITICAL: Check v1 vs v2 IP!)
- **`WACS2_CMD`** (write to issue a transaction):
  - **Classic `MT6797`-era (v1):** `(write << 31) | ((adr >> 1) << 16) | (wdata & 0xFFFF)`
    - `adr` is byte-addressed on PMIC (16-bit registers on even offsets), hence `adr >> 1`.
  - **Newer IP revisions (v2 / SPMI-era):** `write` bit can sit at bit **`29`** (not bit `31`) with different address field width! **Do NOT guess for `MT6757CD`/`MT6799`** — confirm from stock `mtk-pmic-wrap.c` / `pwrap_hal.h` or LK disassembly.
- **`WACS2_RDATA`** (read back data & FSM status):
  - Bits `[15:0]`: `rdata` (PMIC register payload)
  - Bits `[18:16]`: `fsm` (`(val >> 16) & 0x7`):
    - `0x0` = `FSM_IDLE` (ready for next command)
    - `0x2` = `FSM_REQ`
    - `0x4` = `FSM_WFDLE` (wait for data loading/done)
    - `0x6` = `FSM_WFVLDCLR` (read data valid; software **must** write `1` to `WACS2_VLDCLR` to return FSM to `IDLE`)
  - Bit `19`: `WACS_REQ`
  - Bit `20` or `22` (IP-dependent): `INIT_DONE` (also mirrored in `PWRAP_INIT_DONE2` register).

### Minimal Standalone XNU Driver Skeleton (~60 lines)

```c
/* Caller supplies verified offsets from platform config (do NOT hardcode across SoCs). */
struct pwrap_cfg {
    vm_offset_t base;        /* e.g. mapped 0x1000D000 */
    uint32_t init_done2;     /* MT6797: 0x9C */
    uint32_t wacs2_cmd;      /* MT6797: 0xA0 */
    uint32_t wacs2_rdata;    /* MT6797: 0xA4 */
    uint32_t wacs2_vldclr;   /* MT6797: 0xA8 */
    uint32_t write_shift;    /* MT6797 v1: 31 (verify for MT6757/MT6799!) */
    uint32_t addr_shift;     /* MT6797 v1: 16 with (addr >> 1) */
};

#define PWRAP_FSM_SHIFT      16
#define PWRAP_FSM_MASK       0x7u
#define PWRAP_FSM_IDLE       0x0u
#define PWRAP_FSM_WFVLDCLR   0x6u

static inline uint32_t pwrap_rd32(const struct pwrap_cfg *c, uint32_t off) {
    return *(volatile uint32_t *)(c->base + off);
}
static inline void pwrap_wr32(const struct pwrap_cfg *c, uint32_t off, uint32_t v) {
    *(volatile uint32_t *)(c->base + off) = v;
}

static int pwrap_wait_fsm(const struct pwrap_cfg *c, uint32_t want, uint32_t *out) {
    for (uint32_t i = 0; i < 100000; i++) {
        uint32_t v = pwrap_rd32(c, c->wacs2_rdata);
        if (((v >> PWRAP_FSM_SHIFT) & PWRAP_FSM_MASK) == want) {
            if (out) *out = v;
            return 0;
        }
    }
    return -1; /* timeout */
}

static int pwrap_wacs2(const struct pwrap_cfg *c, int write, uint32_t adr,
                       uint16_t wdata, uint16_t *rdata) {
    /* Verify LK already initialized PWRAP before touching hardware. */
    if (pwrap_rd32(c, c->init_done2) == 0)
        return -2;

    /* Clear stale WFVLDCLR if left behind, then wait IDLE. */
    uint32_t v = pwrap_rd32(c, c->wacs2_rdata);
    if (((v >> PWRAP_FSM_SHIFT) & PWRAP_FSM_MASK) == PWRAP_FSM_WFVLDCLR)
        pwrap_wr32(c, c->wacs2_vldclr, 1);
    if (pwrap_wait_fsm(c, PWRAP_FSM_IDLE, NULL) != 0)
        return -1;

    uint32_t cmd = ((uint32_t)(write != 0) << c->write_shift) |
                   ((adr >> 1) << c->addr_shift) |
                   (write ? (uint32_t)wdata : 0u);
    pwrap_wr32(c, c->wacs2_cmd, cmd);

    if (!write) {
        if (pwrap_wait_fsm(c, PWRAP_FSM_WFVLDCLR, &v) != 0)
            return -1;
        if (rdata) *rdata = (uint16_t)(v & 0xFFFFu);
        pwrap_wr32(c, c->wacs2_vldclr, 1);
    }
    return 0;
}

int pwrap_read(const struct pwrap_cfg *c, uint32_t adr, uint16_t *val) {
    return pwrap_wacs2(c, 0, adr, 0, val);
}
int pwrap_write(const struct pwrap_cfg *c, uint32_t adr, uint16_t val) {
    return pwrap_wacs2(c, 1, adr, val, NULL);
}
```

**Concurrency & Safety Notes:**
1. Wrap `pwrap_read`/`pwrap_write` in a spinlock (interrupts off / `IOSimpleLock`).
2. `WACS2` is normally AP-exclusive (modem/SCP/SPM use separate `WACS0`/`WACS1`/`WACS3` channels), but confirm ATF (`EL3`) doesn't issue asynchronous `WACS2` calls on the target Meizu firmware.
3. Read-only smoke test first: read PMIC chip ID register (`CID` / `SWCID`) and confirm it matches `MT6351` / `MT6335`. **Do not write buck/LDO voltage registers blindly.**

---

## 3. Clocks (`CCF`) & `SCPSYS` / `SPM` Power Domains

### Core MMIO Base Addresses

| Block | `MT6797` (Helio X20) | `MT6757CD` / `MT6799` | Purpose |
|---|---|---|---|
| `TOPCKGEN` | `0x10000000` | `0x10000000` *(typical; verify)* | Top clock muxes, dividers, frequency meters |
| `INFRACFG_AO` | `0x10001000` | `0x10001000` *(typical; verify)* | Infra clock gates, SW resets, AXI bus protection |
| `SCPSYS` / `SPM` | **`0x10006000`** (`0x1000`) | `0x10006000` *(typical; verify)* | MTCMOS power domain control (`PWR_CON`) |
| `TOPRGU` (WDT) | **`0x10007000`** | **`0x10007000`** | Watchdog timer, SW reset, `WDT_NONRST_REG` |
| `APMIXEDSYS` | `0x1000C000` | *(verify)* | Main PLLs (`ARMPLL`, `MAINPLL`, `UNIVPLL`, `MMPLL`, `MSDCPLL`, `APLL`) |
| `PWRAP` | **`0x1000D000`** (`0x1000`) | `0x1000D000` *(typical; verify)* | PMIC SPI wrapper |
| `AUDIOSYS` (AFE) | `0x11220000` *(typical; verify)* | *(verify)* | Audio front-end & clock gates |
| `MFGCFG` | `0x13000000` | `0x13000000` *(typical; verify)* | GPU clock gates & config |
| `MMSYS` | `0x14000000` | `0x14000000` *(typical; verify)* | Display / DDP routing & clock gates |
| `IMGSYS` (`CAM`/`ISP`) | `0x15000000` *(verify `0x15020000`)* | *(verify)* | ISP / camera clock gates |
| `VDECSYS` | `0x16000000` *(typical; verify)* | *(verify)* | Video decode clock gates |
| `VENCSYS` | `0x17000000` *(typical; verify)* | *(verify)* | Video encode clock gates |

### `MT6797` `SCPSYS` Power Domain IDs (verified, `include/dt-bindings/power/mt6797-power.h`)

| ID | Macro | Subsystem | Notes |
|---:|---|---|---|
| `0` | `MT6797_POWER_DOMAIN_VDEC` | Video Decoder | Depends on `MM` |
| `1` | `MT6797_POWER_DOMAIN_VENC` | Video Encoder | Depends on `MM` |
| `2` | `MT6797_POWER_DOMAIN_ISP` | Camera / ISP | Depends on `MM` |
| `3` | `MT6797_POWER_DOMAIN_MM` | Display / Multimedia | Usually left **ON** by LK for splash FB |
| `4` | `MT6797_POWER_DOMAIN_AUDIO` | Audio Subsystem | Usually OFF at kernel entry |
| `5` | `MT6797_POWER_DOMAIN_MFG_ASYNC` | GPU Async Bridge | Parent of `MFG` |
| `6` | `MT6797_POWER_DOMAIN_MFG` | Mali-T880 GPU Main | Parent of `MFG_CORE0..3` |
| `7..10` | `MT6797_POWER_DOMAIN_MFG_CORE0..3` | GPU Cores 0–3 | |
| `11` | `MT6797_POWER_DOMAIN_MJC` | Motion Compensation | |

Mainline `mediatek,mt6797-scpsys` requires base clocks: `"mm"`, `"mfg"`, `"vdec"`.

### What `LK` Leaves ON vs OFF at Boot Handoff
- **Left ON by LK (do NOT gate blindly!):**
  - Core DRAM & bus fabric (`ddrphycfg` — flagged `CLK_IS_CRITICAL` in Linux `clk-mt6797.c`, plus `APMIXEDSYS` PLLs, `TOPCKGEN`, `INFRACFG_AO`).
  - `PWRAP` clocks (`CLK_TOP_MUX_PMICSPI`, `CLK_INFRA_PMIC_AP`) — confirmed by `INIT_DONE2 != 0`.
  - **Display (`MM` domain + `MMSYS` + MIPI DSI + LCM backlight):** normally kept ON to preserve the boot logo framebuffer (gives XNU an immediate linear framebuffer if we don't disable `MM` clocks).
  - **eMMC (`MSDC0`) / Storage:** initialized by LK to read `boot.img` (verify whether LK gates `MSDC0` clock right before jumping to kernel; on many MTK LK builds it stays ON or only needs one CG clear).
  - **UART** (console port, if enabled) & **I2C** buses used by LK (charger/display/sub-PMIC).
- **Usually OFF or unconfigured at kernel entry:**
  - **USB** (may be reset/left down after leaving fastboot — XNU needs clock/PHY init or explicit check).
  - **GPU (`MFG_ASYNC`, `MFG`, `MFG_CORE*`)** — must be powered ON via `SPM`.
  - **Audio (`AUDIO`)** — must be powered ON via `SPM` + `AUDIOSYS` CG clear.
  - **Camera (`ISP` / `CAM`)** — must be powered ON via `SPM` + `IMGSYS` CG clear.
  - **VDEC / VENC / MJC** — OFF.
- **Watchdog (`TOPRGU` `0x10007000`):** disable (`WDT_MODE = 0x22000000`) or periodically kick (`WDT_RESTART = 0x1971`) early in XNU boot, or the phone hard-resets after timeout.

### Minimal MTCMOS Power-ON Sequence (`SPM_*_PWR_CON`)
Standard MediaTek sequence (same state machine across `MT8173`/`MT6797`/`MT6757`/`MT6799`, from `mtk-scpsys.c` / Coreboot):
1. Enable required parent bus/subsystem clock(s) (and power ON parent domain first: e.g. `MFG_ASYNC` → `MFG` → `MFG_CORE0..3`; `MM` → `ISP`).
2. Set **`PWR_ON`** bit in `SPM_<DOM>_PWR_CON` → poll matching domain bit in `SPM_PWR_STATUS`.
3. Set **`PWR_ON_2ND`** bit → poll matching bit in `SPM_PWR_STATUS_2ND`.
4. Clear **`PWR_CLK_DIS`**.
5. Clear **`PWR_ISO`**.
6. Set **`PWR_RST_B`** (release active-low reset).
7. Clear **`SRAM_PDN`** bits → poll **`SRAM_PDN_ACK`** bits until `0` (special flags like `MTK_SCPD_FWAIT_SRAM` / `SRAM_ISO` apply on some domains).
8. Clear AXI bus protection in `INFRACFG_AO` (`TOPAXI_PROT_EN` + poll `TOPAXI_PROT_STA1`) if the domain has bus-prot bits.
9. Clear subsystem clock-gate (`CG`) bits in `MFGCFG` / `AUDIOSYS` / `IMGSYS` / `MMSYS` (note: MTK clock gates are commonly *set-to-disable / clear-to-enable*, via separate `CG_SET` / `CG_CLR` registers!).

> **WARNING — Exact `SPM_*_PWR_CON` Offsets Are SoC-Specific!**
> For reference only, legacy `MT8173`/`MT8167`-era chips placed `SPM_MFG_PWR_CON` near `0x0214`, `SPM_ISP_PWR_CON` near `0x0238`, and `SPM_AUDIO_PWR_CON` near `0x029C`. **Do NOT write those offsets on `MT6797`, `MT6757CD`, or `MT6799`.** Extract the exact `PWR_CON`, `SPM_PWR_STATUS`, `SPM_PWR_STATUS_2ND`, `SRAM_PDN`, and `TOPAXI_PROT` bitmasks from the stock kernel/DT (`drivers/soc/mediatek/mtk-scpsys.c`, `mach/mt_spm.h`, or LK binary).

---

## 4. Battery Fuel Gauge, Charging & Clean Reboot-to-Recovery / Fastboot

### Battery Voltage & Current
- **`MT6351` (MX6 & PRO 7 Std):**
  - **15-bit `AUXADC`** (voltage domain):
    - Ch0 **`BATSNS`**: `2.5 V – 4.8 V`, result register `AUXADC_ADC0` (reference offset `0xE00` in MT6351 docs — **verify exact address in MT6351 header before reading**).
    - Ch1 **`ISENSE`**: `2.5 V – 4.8 V` (paired with `BATSNS` across sense resistor).
    - **`BATON`**: NTC battery temperature channel.
  - **`FGADC`** (dedicated Coulomb counter / fuel gauge ADC):
    - Continuously measures signed current across the external sense resistor; instantaneous current is exposed via **`FG_CURRENT_OUT`**.
- **Standalone I²C Charger Status / Telemetry:**
  - **MX6:** `BQ25892` (`0x6B`) provides `REG08` (status), `REG09` (faults), and `REG0A`–`REG14` ADC values directly over I²C (no `PWRAP` needed for charger state).
  - **PRO 7 Std:** `RT5081` (`0x34` / `0x4E`) handles charging & USB-C/PD status.
  - **PRO 7 Plus:** `MT6335` (PMIC/RTC via `PWRAP`) + `MT6336` (switching charger).

### Reboot-to-Recovery / Fastboot (3 Mechanisms — Analogous to `vayu` BCB)

#### A. `MT6351` PMIC RTC Scratch Registers (Native MediaTek Hardware Mechanism)
Battery-backed RTC registers survive warm resets and soft power-offs. Reference MT6351-family offsets (**verify exact base on target `MT6351`/`MT6335` header before writing**):

| Register | Reference Offset | Role |
|---|---:|---|
| `RTC_PDN1` | `0x05B4` | Boot-mode flags (recovery, fastboot, KPOC, bypass PWRKEY) |
| `RTC_PDN2` | `0x05B6` | Alarm / logo / secondary boot flags |
| `RTC_SPAR0` | `0x05B8` | Spare scratch: bits `[5:0]` power-on sec, bit `6` 32K-less flag, bit `7` preloader low-power detect, bits `[15:8]` reserved/vendor |
| `RTC_SPAR1` | `0x05BA` | Spare scratch 1 |
| `RTC_PROT` | `0x05BC` | Write-protection unlock register |
| `RTC_WRTGR` | `0x05C2` | Write trigger (write `1` to commit shadow registers to RTC domain; poll `CBUSY`) |
| `RTC_CON` | `0x05C4` | RTC main control |

**`RTC_PDN1` Bit Layout (`mtk_rtc_common.c`):**
- Bits `[3:0]`: Android flags
- Bits `[5:4]`: **Recovery / Factory Reset** (`0x10` sets recovery request in standard MTK HAL)
- Bit `6`: Bypass `PWRKEY`
- Bit `7`: Power-on time active
- Bits `[12:8]`: RTC GPIO user bits (Wi-Fi/GPS/BT/FM/PMIC)
- **Bit `13` (`0x2000`): `RTC_PDN1_FAST_BOOT` (reboot straight into fastboot/bootloader)**
- **Bit `14` (`0x4000`): KPOC (Kernel Power-Off Charging)**
- Bit `15`: Debug bit

**Mandatory RTC Unlock & Commit Sequence:**
1. Write `0x586A` → `RTC_PROT`, write `1` → `RTC_WRTGR`, poll `CBUSY == 0`.
2. Write `0x9136` → `RTC_PROT`, write `1` → `RTC_WRTGR`, poll `CBUSY == 0`.
3. Read-modify-write `RTC_PDN1` (e.g., `|= 0x2000` for fastboot, or recovery bits `0x0010`).
4. Write `1` → `RTC_WRTGR`, poll `CBUSY == 0` (without `RTC_WRTGR`, writes stay in the shadow queue and are lost on reset!).

#### B. `TOPRGU` (`0x10007000`) Watchdog Soft-Reset & Non-Reset Scratch Registers
| Register | Offset | Key / Usage |
|---|---:|---|
| `WDT_MODE` | `+0x00` | Unlock key **`0x22000000`** (writing `0x22000000` disables WDT) |
| `WDT_RESTART` | `+0x08` | Write **`0x1971`** to feed/reload counter |
| `WDT_SWRST` | `+0x14` | Write **`0x1209`** to trigger immediate software reset |
| `WDT_NONRST_REG` | `+0x20` | Survives SW/WDT reset (verify Meizu LK magic usage) |
| `WDT_NONRST_REG2` | `+0x24` | Survives SW/WDT reset |

#### C. `para` / `misc` Partition (Android BCB)
- MediaTek conventionally names the BCB partition **`para`** (some newer devices use `misc`).
- Writing `"boot-recovery\0"` at offset `0` of `bootloader_message` cleanly routes LK/TWRP into recovery **without touching any PMIC registers** (same concept as `vayu` BCB).
- **Verify Meizu-specific LK behavior** (e.g., Flyme recovery vs TWRP, `proinfo` / custom `para` fields, and whether Meizu LK honors `RTC_PDN1` bit `13` for fastboot).

> **Safety Rule:** Every write to PMIC RTC registers (`RTC_PROT`/`RTC_PDN1`/`RTC_WRTGR`), `TOPRGU`, or the `para` flash partition must stay gated behind an explicit boot-arg until verified via RAM boot + readback on the real handset.

---

## 5. Immediate Next Steps (Verification on Stock Firmware / Handset)
1. Extract stock DTB / `lk.img` / kernel symbols for the chosen target (`MX6`, `PRO 7 Std`, or `PRO 7 Plus`) and fill in:
   - Exact `PWRAP` `INIT_DONE2`, `WACS2_CMD`, `WACS2_RDATA`, `WACS2_VLDCLR`, and `write_shift` (`31` vs `29`).
   - Exact `SPM_*_PWR_CON`, `SPM_PWR_STATUS`, `SPM_PWR_STATUS_2ND`, and `TOPAXI_PROT` offsets for `MFG`, `AUDIO`, `ISP`/`CAM`, `MM`.
   - Exact `MT6351` (or `MT6335`) `RTC_BASE` / `RTC_PDN1` / `RTC_WRTGR` / `CBUSY` bit and `AUXADC_ADC0` offset.
   - Exact I²C bus number + slave addresses for `BQ25892` (MX6) / `RT5081` (PRO 7 Std) / `MT6336` (PRO 7 Plus).
   - Partition name (`para` vs `misc`) and LK strings for `boot-recovery` / `fastboot` / `RTC_PDN1` bits.
2. First XNU bring-up test: disable/feed `TOPRGU` (`0x10007000`), do a read-only `pwrap_read()` of the PMIC chip ID register, and print it to UART/framebuffer.

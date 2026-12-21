# M10: Meizu PRO 7, MX6 & 16th — Touchscreen, Backlight, `mBack` Home/Touch ID, Buttons & Haptics

> **Scope & Epistemic Note:** Read-only research combining public kernel/DTS bindings, teardown & hardware databases, and direct inspection of the local HakiOS XNU tree (`/home/vlad/brawl2/rb-k33/repo/` and `/home/vlad/brawl2/fanout15/src/vayu_biod.c`). Facts **verified** from public sources or local files are marked clearly; items that **cannot be verified** without cloning `meizuosc/m685` or dumping a stock `boot.img` DTB (notably PRO 7, for which Meizu never released kernel sources) are explicitly flagged as **UNCONFIRMED**.

---

## 1. Executive Summary Matrix

| Subsystem | **Meizu MX6** (`m685`, MT6797 Helio X20) | **Meizu PRO 7** (`M792`/`M1792`, MT6757T) & **PRO 7 Plus** (`M793`/`M1793`, MT6799) | **Meizu 16th** (`M1882`, SDM845) |
| :--- | :--- | :--- | :--- |
| **Kernel source on GitHub** | **Yes:** [`meizuosc/m685`](https://github.com/meizuosc/m685) (`mx6_defconfig`) | **No official release** on `meizuosc` (only TWRP/community fragments) | Community trees (MoKee / PA) on GitHub |
| **Front Display** | 5.5" 1080p Sharp **Full In-Cell TDDI LCD** | 5.2" (Std) / 5.7" (Plus) **Super AMOLED On-cell** | 6.0" Samsung **AMOLED** |
| **Rear Sub-Display** | None | **1.91" EDO** (`E1918AM3.A`/`ED191AM8M`), 240×536 RGB AMOLED, 1-lane MIPI DSI (RM67162-class driver IC seen on breakout boards; exact phone IC **UNCONFIRMED**) | None |
| **Touchscreen IC** | **Synaptics TDDI** (integrated display+touch; exact part e.g. TD4300/TD4310/TD4322 **UNCONFIRMED** without cloning `m685`) | **UNCONFIRMED** (AMOLED On-cell; Synaptics/Goodix/FocalTech possible — needs stock DTB) | **Synaptics** (exact IC **UNCONFIRMED** in indexed GitHub snippets) |
| **Touch Bus & XNU Effort** | `mt65xx-i2c` (polling FIFO ~150–250 LOC) + touch protocol (~150–300 LOC) | `mt65xx-i2c` (~150–250 LOC) + touch protocol (~150–300 LOC) | Qualcomm QUP/GENI (same family as HakiOS `hakios.goodix.c` / `vayu_nvt.c`) |
| **Fingerprint Sensor (`mTouch`/`mBack`)** | **Goodix `GDF5116M` / `GF5116`** capacitive (mTouch 2.1, SPI, 360°) | **Goodix** capacitive (confirmed on PRO 7 Plus; exact IC e.g. GF5116/GF5216/GF5288 **UNCONFIRMED**; note some Meizu batches historically also mixed FPC) | **Synaptics Clear ID** under-display optical (e.g. `FS9500`-class) — **NOT Goodix**! *(Correction below)* |
| **TEE** | MediaTek **Trustonic Kinibi (`t-base`)** or **Microtrust (`iSee`/`Beanpod`)** — exact build **UNCONFIRMED** | Same (Meizu historically used Trustonic Kinibi since MX4 Pro; verify `init.*.rc` on device) | Qualcomm **QSEECOM** |
| **Touch ID Feasibility (`vayu_biod`)** | Userspace **ready**; kernel→MTK-TEE bridge = **HARD** (multi-week RE) | Same (**HARD**) | QSEECOM reusable, but optical FOD illumination adds proprietary panel work (**MEDIUM-HARD**) |
| **`mBack` Press = Home** | **YES — trivial!** Physical dome switch GPIO → `HAKIOS_BUTTON_HOME` (already wired!) | **YES — trivial!** Physical dome switch GPIO → `HAKIOS_BUTTON_HOME` | No physical button (in-display) |
| **`mBack` Tap = Back** | Conditional (needs capacitive IRQ without TEE init, or emulate swipe-back in `inject.c`) | Conditional (same) | N/A |
| **Backlight Control** | **`mtk_disp_pwm` (`0x11006000`)** and/or external LCD backlight IC (**UNCONFIRMED** exact IC) | **MIPI DCS `0x51`** (AMOLED — no boost IC!) | **MIPI DCS `0x51`** (AMOLED) |
| **PMIC** | **MT6351** | **MT6351** (`MT6351DV`) on MT6757T; **MT6335 / MT6336 / MT6337** family on MT6799 (`MT6336WP` seen in teardowns) | Qualcomm PM845 / PM8998-class |
| **Haptics** | Traditional **ERM rotary motor** (likely PMIC `ldo_vibr`) | Traditional **ERM rotary motor** (*not* mEngine!) | **mEngine 2.0 linear motor (LRA)** + Awinic **AW869x** (e.g. `AW8691`) |

> [!IMPORTANT]
> **Correction on Meizu 16th (`M1882`) Fingerprint Sensor:**
> Earlier informal mentions sometimes associate Meizu 16th with Goodix optical sensors. Verified specifications and teardown/4PDA reports show the original **Meizu 16th (2018)** uses a **Synaptics Clear ID** optical in-display fingerprint sensor (`FS9500`-class) alongside a Synaptics touch controller. Meizu switched to **Goodix** lens-type optical in-display sensors starting with the **Meizu 16s / 16s Pro / 16T (2019)**.

---

## 2. Touchscreen IC, Bus, IRQ & `mt65xx-i2c` XNU Porting

### 2.1 Meizu MX6 (`m685`, MT6797 Helio X20)
- **Official source:** `https://github.com/meizuosc/m685` (`make ARCH=arm64 mx6_defconfig`). DTS lives under `arch/arm64/boot/dts/` (`mt6797` board files); drivers under `drivers/input/touchscreen/`.
- **Hardware:** Sharp 5.5" 1080p **Full In-Cell LCD** using **TDDI** (Touch and Display Driver Integration) from **Synaptics** (single chip combining LCD driver + touch controller). Public Chinese teardowns and Meizu launch materials confirm Sharp + Synaptics TDDI, though the exact part number (2016-era Synaptics TDDI family such as TD4300/TD4310/TD4322) and exact I2C bus/address/IRQ GPIO are **not indexed in web search** and must be read directly from a clone of `meizuosc/m685`.
- **Aftermarket pitfall:** Community threads (4PDA/XDA) note that third-party replacement MX6 LCD assemblies sometimes ship with different touch controller ICs (e.g. FocalTech/Goodix instead of the stock Synaptics TDDI), causing non-working touch if mismatched.

### 2.2 Meizu PRO 7 (`M792`/`M1792`, MT6757T) & PRO 7 Plus (`M793`/`M1793`, MT6799)
- **Official source:** **None published.** `meizuosc` never dropped PRO 7 / PRO 7 Plus kernel sources.
- **Primary display:** 5.2" (PRO 7) / 5.7" (PRO 7 Plus) Super AMOLED, On-cell touch.
- **Rear "Fenestra" display:** 1.91" AMOLED by **EverDisplay Optronics (EDO)** (`E1918AM3.A` / `ED191AM8M`), 240×536 RGB stripe (~307 PPI), 1-lane MIPI DSI. Breakout boards for the same EDO panel pair it with Raydium `RM67162`-class DDICs, though the exact IC inside the retail PRO 7 is **UNCONFIRMED**.
- **Exact front touch IC, I2C bus, I2C address, IRQ GPIO, and reset GPIO:** **UNCONFIRMED.** Must be extracted from a retail `boot.img` DTB (`dtc -I dtb -O dts`) or live `/sys/class/input/` / `/proc/device-tree`.

### 2.3 Meizu 16th (`M1882`, SDM845)
- Uses a **Synaptics** touch IC paired with a Samsung AMOLED panel and Synaptics Clear ID optical FOD.
- Because it runs Snapdragon 845, its serial bus is **Qualcomm QUP/GENI** — matching HakiOS's existing Snapdragon touchscreen bring-up architecture in [hakios.goodix.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/hakios.goodix.c) rather than MediaTek `i2c-mt65xx`.

### 2.4 How Simple Is Porting `mt65xx-i2c` + Touch Protocol to XNU?
**Much simpler than Qualcomm GENI SPI!**
For reference, HakiOS's current Qualcomm touch driver [hakios.goodix.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/hakios.goodix.c#L1-L30) is **1,528 lines** (RPMh power vote + GCC clocks + TLMM pinctrl + GENI FIFO SPI + CRC-16 + dual Goodix/FocalTech protocols), and it **polls the IRQ GPIO in a thread (~125 Hz / 8 ms)** with no hardware IRQ handler, feeding samples into `/dev/hakios-touch` via `hakios_touch_post()` / `hakios_touch_post_at()` ([hakios.input.h](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/sys/hakios.input.h#L41-L45), [hakios.input.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/hakios.input.c#L1-L30)).

On MediaTek MT6797 / MT6757 / MT6799, the Linux driver `drivers/i2c/busses/i2c-mt65xx.c` binds to:
- `compatible = "mediatek,mt6797-i2c", "mediatek,mt6577-i2c"`
- `compatible = "mediatek,mt6757-i2c", "mediatek,mt6577-i2c"`
- `compatible = "mediatek,mt6799-i2c", "mediatek,mt6577-i2c"`
- Base MMIO addresses (MT6797 verified; MT6757/MT6799 follow the same peripheral map):
  - `i2c0`: `0x11007000` (size `0x1000`)
  - `i2c1`: `0x11008000` (size `0x1000`)
  - `i2c2`: `0x11009000` (size `0x1000`)
  - (additional channels up to `0x1100e000` on MT6797)
- Core FIFO register offsets (`mt_i2c_regs_v1` style — verify exact v1/v2 table against each SoC's `i2c-mt65xx.c` entry):
  - `OFFSET_DATA_PORT = 0x00`
  - `OFFSET_SLAVE_ADDR = 0x04`
  - `OFFSET_INTR_MASK = 0x08`
  - `OFFSET_INTR_STAT = 0x0c`
  - `OFFSET_CONTROL = 0x10`
  - `OFFSET_TRANSFER_LEN = 0x14`
  - `OFFSET_START = 0x24`

Because the bootloader (LK / preloader) has usually already powered the touch rail and configured basic clocks/pins — and polling FIFO mode skips AP DMA (`0x11000100`) and GIC interrupts completely:
- **Minimal polled `mt65xx-i2c` helper:** **~120–180 lines of C** (soft-reset, set `SLAVE_ADDR`, `TRANSFER_LEN`, write FIFO, set `START=1`, poll `INTR_STAT`, read FIFO).
- **Touch protocol reader (polling IRQ GPIO every ~4–8 ms):**
  - If **Synaptics RMI4** (I2C, likely `0x20` or `0x70`): **~150–250 lines** (page select `0xFF`, read `F12`/`F11` finger status + X/Y coords, call `hakios_touch_post()`).
  - If **Goodix GT9xx** (I2C, `0x5d` or `0x14`): **~150–200 lines** (read `0x814E` status, read 8-byte point slots from `0x814F`, write `0x814E = 0`).
  - If **FocalTech FT5x06**: **~100–150 lines**.
- **Total estimate:** **~300–450 lines**, well under a third the size of `hakios.goodix.c` — assuming DTB parameters (bus #, slave addr, reset/IRQ GPIOs) are dumped first.

---

## 3. Fingerprint Sensor (`mBack`), MediaTek TEE & Touch ID Feasibility

### 3.1 Fingerprint Sensor ICs
1. **Meizu MX6 (`m685`):** **Goodix `GDF5116M` / `GF5116`** capacitive sensor (mTouch 2.1, 360° recognition, SPI bus), reported by Chinese teardowns (PCOnline, SMZDM) and DeviceSpecifications. Note: Meizu also used Goodix `GF5116` on the contemporaneous PRO 6, whereas earlier MX5 / PRO 5 used FPC (`FPC1155`).
2. **Meizu PRO 7 / PRO 7 Plus:** **Goodix** capacitive sensor (DeviceSpecifications lists Goodix for PRO 7 Plus). Because Meizu occasionally dual-sourced capacitive sensors across production batches in the mTouch era, **individual units should be checked via `/sys/class/input/` or `dmesg`**. Exact PRO 7 part number (`GF5116` / `GF5216` / `GF5288` / `GF3208`) is **UNCONFIRMED**.
3. **Meizu 16th (`M1882`):** **Synaptics Clear ID** under-display optical sensor (`FS9500`-class) — *not* Goodix.

### 3.2 TEE Architecture: MediaTek vs Qualcomm QSEECOM
| Dimension | **Qualcomm (`vayu` / SM8150, Meizu 16th / SDM845)** | **MediaTek (`MX6` MT6797, `PRO 7` MT6757T / MT6799)** |
| :--- | :--- | :--- |
| **TEE Stack** | Qualcomm **QSEE** / **QSEECOM** | **Trustonic Kinibi (`t-base` / `MobiCore`)** or **Microtrust (`iSee` / `Beanpod`)** |
| **Historical Meizu usage** | Standard QSEECOM on Snapdragon models | Meizu partnered with **Trustonic** starting with MX4 Pro; MT6797/MT6757/MT6799 BSPs commonly run **Kinibi (`mcDriverDaemon`)** or **Microtrust (`teei_daemon`)** — exact TEE on MX6/PRO 7 firmware must be verified in `init.*.rc` |
| **Open-source kernel client docs** | Well-studied (`qseecom.c`, already ported in HakiOS `vayu_fp.c`) | Much sparser documentation; proprietary SMC fastcall + TCI/DCI world-shared-memory protocol |
| **Trustlet binary** | `gfvayu` (ELF/MDT loaded via PAS/QSEECOM) | `*.tlbin` (Trustonic) or vendor TA (Microtrust) — tied to SoC TEE version & hardware key |

### 3.3 Feasibility of Touch ID (`vayu_biod`) on MX6 & PRO 7
Inspection of [vayu_biod.c](file:///home/vlad/brawl2/fanout15/src/vayu_biod.c#L1-L58) shows a clean separation:
- **Userspace (already built & 100% reusable):** `vayu_biod` claims Mach service `com.apple.biometrickitd`, serves `BiometricKitXpcProtocol` for backboardd / SpringBoard / Settings, stores finger names + AppleKeyStore-wrapped HMAC tags in `/private/var/hakios/bio_db.bin`, and delegates all actual biometric ops to `/dev/vayu-fp` using just **4 ioctls**: `VAYU_FP_IOC_BIO_IDS`, `_ENROLL`, `_AUTH`, `_REMOVE`.
- **Kernel → TEE (the hard blocker on MediaTek):**
  - On **MX6 / PRO 7**, making real Touch ID work requires reverse-engineering and reimplementing **Trustonic Kinibi (`t-base`)** (or **Microtrust/Beanpod**) world-shared-memory + SMC ABI inside XNU, loading the vendor's Goodix trustlet (`*.tlbin`), and routing SPI clock/power/IRQ cleanly. **Feasibility: LOW-MEDIUM (multi-week effort; do NOT gate initial port on this).**
  - On **Meizu 16th**, QSEECOM is already proven in HakiOS, *but* Synaptics Clear ID optical FOD requires proprietary display-layer green illumination + high-brightness mode (HBM) coordination on top of loading Synaptics' TA. **Feasibility: MEDIUM.**

### 3.4 `mBack` Interaction on iOS: `press = Home` & `tap = Back`
Meizu's `mBack` / `mTouch` home button flex assembly has **two distinct electrical signals**:
1. **Physical tactile dome / micro-switch** (pressed mechanically) → simple GPIO or keypad line. **Zero TEE required!**
2. **Capacitive finger-touch / finger-present** → comes from the Goodix/FPC fingerprint sensor chip (interrupt line or key event when a finger rests on the ring/glass).

**How this maps onto HakiOS right now:**
- **`press = Home` is ALREADY wired end-to-end in HakiOS!**
  - [hakios.input.h](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/sys/hakios.input.h#L30): `#define HAKIOS_BUTTON_HOME 4`
  - [inject.c](file:///home/vlad/brawl2/rb-k33/repo/userland/src/inject.c#L925): maps `HAKIOS_BUTTON_HOME` directly to `HID_PAGE_CONSUMER` / `HID_USAGE_MENU` (iOS Home button), dispatched via `IOHIDVirtualServiceClientDispatchEvent`.
  - Writing a polled GPIO driver for the physical `mBack` dome switch takes **~20–30 lines of C**. On iOS 16, it gives a **genuine iPhone 7/8-style Home button** immediately with zero TEE!
- **`tap = Back` (optional UX bonus):**
  - iOS 16 has no global hardware Back button. In `inject.c`, a capacitive tap (finger-down + finger-up without dome press) can either synthesize a **left-edge swipe-right gesture** (`x: 0 → 32768`, which triggers `UINavigationController` pop-back in virtually all iOS apps!) or simply act as a soft Home tap.
  - **Caveat:** Some Goodix SPI sensors require a brief firmware/config initialization (or TEE boot) before emitting finger-touch IRQ pulses. That must be tested on real hardware; even if capacitive touch stays silent without TEE, **physical dome press = Home works 100% standalone**.

---

## 4. Backlight, GPIO/Pinctrl, Buttons & Haptics

### 4.1 Backlight Control
- **Meizu PRO 7 & PRO 7 Plus (AMOLED):**
  - Self-emissive AMOLED panels have **no external LED boost backlight IC**. Brightness is controlled directly via **MIPI DCS command `0x51` (`Set Display Brightness`)** over the DSI link.
  - Compared to HakiOS's existing [vayu_wled.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/vayu_wled.c#L1-L40) (503 lines driving PM8150L WLED5 over SPMI), AMOLED DCS `0x51` is **dramatically simpler (~15–30 lines inside the display driver)**.
- **Meizu MX6 (Sharp IPS LCD):**
  - Requires LED backlight control. On MT6797, the standard SoC backlight block is **`disp_pwm` (`compatible = "mediatek,mt6797-disp-pwm", "mediatek,mtk-disp-pwm"`, base `0x11006000`, size `0x1000`)**.
  - Whether MX6 drives its backlight strictly via `mtk_disp_pwm` or uses an external I2C driver/bias IC (such as `LM3697` / `LM3630` / `TPS65132`-class) is **UNCONFIRMED** from web index and should be checked in `meizuosc/m685` DTS.
- **Meizu 16th (AMOLED):** MIPI DCS `0x51` over DSI (same simplicity as PRO 7).

### 4.2 GPIO / Pinctrl (`mt6797-pinctrl`)
Verified mainline Linux DT layout for **MT6797 (MX6)**:
- Node: `pio: pinctrl@10005000` (`compatible = "mediatek,mt6797-pinctrl"`)
- Register regions:
  - `gpio`: **`0x10005000`** (`0x1000`)
  - `iocfgl`: `0x10002000` (`0x0400`)
  - `iocfgb`: `0x10002400` (`0x0400`)
  - `iocfgr`: `0x10002800` (`0x0400`)
  - `iocfgt`: `0x10002c00` (`0x0400`)
- Acts as both GPIO controller and EINT interrupt controller (`drivers/pinctrl/mediatek/pinctrl-mt6797.c`). MT6757 and MT6799 use the same MediaTek `gpio`/`iocfg`/EINT design (verify exact offsets from stock DTB).

### 4.3 Hardware Buttons (Volume / Power / Home)
Compare with HakiOS's [hakios.buttons.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/hakios.buttons.c#L1-L45) (670 lines reading PMIC inputs over Qualcomm SPMI arbiter):
- **Volume Up / Down:** Handled by MediaTek's memory-mapped **Keypad Controller `kpd@10010000`** (`compatible = "mediatek,mt6797-keypad", "mediatek,kp"`, size `0x1000`) — direct MMIO reads, **much simpler than SPMI**.
- **Power Key:** Wired to the companion PMIC's `PWRKEY` input (**MT6351** on MX6 MT6797 and PRO 7 Std MT6757T; **MT6335/MT6336/MT6337** family on PRO 7 Plus MT6799). Reading it from XNU requires a small MediaTek **PWRAP (PMIC Wrapper)** read helper (~50 lines).
- **Home (`mBack` press):** Physical dome switch on a GPIO pin (`pio`), polled directly and posted as `HAKIOS_BUTTON_HOME`.

### 4.4 Haptics / Vibration Motor
- **Meizu MX6:** Confirmed by iFixit teardown to use a **traditional rotary ERM vibration motor** (*not* linear, *not* mEngine). On MT6797 + MT6351, ERMs are normally powered by the PMIC **`ldo_vibr` LDO regulator** (1.3–3.3 V on/off). Simple on/off buzz driver (~80–120 lines via PWRAP), no `DRV2605` I2C chip required.
- **Meizu PRO 7 & PRO 7 Plus:** Confirmed by reviews/specs to use a **traditional rotary ERM vibration motor** (*not* linear, *not* mEngine — Meizu first introduced **mEngine** in **2018 on the Meizu 15**). No `DRV2605` or `AW8697` found in teardowns; likely PMIC vibrator LDO (MT6351 on PRO 7 Std; MT6335/6/7 PMIC on PRO 7 Plus).
- **Meizu 16th (`M1882`):** Features **mEngine 2.0**, a true **linear resonant actuator (LRA)** driven by a high-voltage **Awinic `AW869x`-series** I2C haptic IC (commonly cited as `AW8691`). Closest hardware match to an iPhone Taptic Engine, though it requires writing an I2C AW869x driver (unlike HakiOS's existing [vayu_haptic.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/vayu_haptic.c#L1-L40), which drives Qualcomm PM8150B LRA over SPMI in 1,296 lines).

---

## 5. Recommended Verification Next Steps (Before Coding)

1. **For MX6 (`m685`):** Clone `https://github.com/meizuosc/m685` on the build VM and grep `arch/arm64/boot/dts/` + `drivers/input/`:
   - Exact Synaptics TDDI chip name, I2C controller (`i2c0..N`), slave address, reset/IRQ GPIOs, and LCD backlight IC (`mtk_disp_pwm` vs external IC).
   - Goodix `GDF5116M` SPI bus, IRQ/reset GPIOs, and `mBack` dome-switch GPIO number.
2. **For PRO 7 (`M792`/`M1792`) & PRO 7 Plus (`M793`/`M1793`):** Extract the stock `boot.img` DTB (or read `/proc/device-tree` over ADB) to capture:
   - Exact front & rear touch IC `compatible` strings, I2C bus/addr, reset/IRQ GPIOs.
   - Exact fingerprint IC (`Goodix` vs `FPC`) and `mBack` dome-switch GPIO.
   - Exact `init.*.rc` TEE service (`mcDriverDaemon` = Trustonic Kinibi vs `teei_daemon` = Microtrust/Beanpod) and vibrator regulator/IC.
3. **Bring-up priority recommendation:** Implement `mt65xx-i2c` + touch polling + `kpd`/PWRAP buttons + **`mBack` dome press (`HAKIOS_BUTTON_HOME`)** + AMOLED DCS `0x51` backlight first. Defer real **Touch ID / TEE** matching until core iOS boot, GPU, and input are rock-solid.

---

## 6. Key References
- Official MX6 kernel: `https://github.com/meizuosc/m685`
- Local HakiOS XNU input & biometric code:
  - [hakios.input.h](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/sys/hakios.input.h) (`HAKIOS_BUTTON_HOME = 4`)
  - [hakios.input.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/hakios.input.c)
  - [hakios.goodix.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/hakios.goodix.c)
  - [hakios.buttons.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/hakios.buttons.c)
  - [vayu_wled.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/vayu_wled.c)
  - [vayu_haptic.c](file:///home/vlad/brawl2/rb-k33/repo/xnu/files/bsd/dev/vayu_haptic.c)
  - [inject.c](file:///home/vlad/brawl2/rb-k33/repo/userland/src/inject.c#L920-L937)
  - [vayu_biod.c](file:///home/vlad/brawl2/fanout15/src/vayu_biod.c)
- Linux mainline drivers referenced: `drivers/i2c/busses/i2c-mt65xx.c`, `drivers/pinctrl/mediatek/pinctrl-mt6797.c`, `mt6797.dtsi` (`pinctrl@10005000`, `i2c@11007000`, `disp_pwm@11006000`, `keypad@10010000`).
- Hardware/teardown confirmations: iFixit (MX6 ERM vibrator), PCOnline/SMZDM/DeviceSpecifications (MX6 Sharp TDDI + Goodix `GDF5116M`; PRO 7 Plus Goodix FP; 16th Synaptics Clear ID + AW869x mEngine 2.0), EverDisplay/Panox/OLED-Info (PRO 7 1.91" `E1918AM3.A`/`ED191AM8M` 240×536 rear AMOLED).

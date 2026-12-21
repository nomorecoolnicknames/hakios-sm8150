# M15 — MediaTek Audio (`MT6797` / `MT6757` / `MT6799` AFE + `CS43130` Hi-Fi DAC + SmartPA)

> **Scope:** Read-only research for Meizu PRO 7 (`M792H`/`M792Q`), Meizu PRO 7 Plus (`M793H`), Meizu MX6 (`M685`), and brief contrast with Meizu 16th (`M882`, SDM845).
> **Repo baseline checked:** `/home/vlad/brawl2/wt-vayu-dev/drivers/audio/` (`hakios.audio.c`, `hakios.mic.c`, `hakios.virtio_sound.c`, `sys/hakios.audio.h`).
> **Note on verification:** Register offsets and mainline paths below are pulled from Linux mainline (`torvalds/linux`),googlesource/Bootlin mirrors, iFixit/PConline teardowns, and official Meizu kernel repos. Items that depend on board-specific DTS or vendor `.dtb` (exact I2C bus/addr, reset GPIOs, MT6757/MT6799 AFE deltas vs MT6797) are flagged as **Verify on target DT/kernel**.

---

## 1. Executive Summary & Critical Discovery

1. **Zero Audio DSP Firmware on MediaTek:**
   Unlike Qualcomm Snapdragon platforms (e.g., SM8150 / SM7325 / SDM845 — including **Meizu 16th**), which require loading a ~20 MB signed ADSP firmware image plus full remoteproc / GLINK / QMI / PDR / APR / Q6AFE / Q6ASM / Q6ADM / SoundWire / Bolero plumbing, **MediaTek's Audio Front End (AFE) is a direct AP-side MMIO ring-buffer DMA engine**.
   - Playback = allocate physically contiguous DMA buffer → write `AFE_DL1_BASE` / `AFE_DL1_END` → configure `AFE_CONN*` crossbar → enable `AFE_ADDA_DL_SRC2_*` (or `AFE_I2S_CON*`) → set `AFE_DAC_CON0` (`AFE_ON` + `DL1_ON`) + `AFE_IRQ_MCU_CON` / `AFE_IRQ_CNT1`.
   - Capture = identical pattern on `AFE_VUL_*` + `AFE_ADDA_UL_SRC_*` (or `AFE_I2S_CON*`).
   - **No audio DSP firmware blob, no IPC stack, no remoteproc, no SoundWire!**

2. **Mainline Linux Already Has the Core Drivers:**
   - **SoC AFE:** `sound/soc/mediatek/mt6797/` (`mt6797-afe-pcm.c`, `mt6797-dai-adda.c`, `mt6797-dai-pcm.c`, `mt6797-dai-hostless.c`, `mt6797-mt6351.c`, `mt6797-reg.h`, `mt6797-afe-clk.c/.h`, `mt6797-interconnection.h`) — in mainline since Linux 4.18!
   - **PMIC Codec:** `sound/soc/codecs/mt6351.c` / `.h` (over PMIC Wrap `pwrap` serial bus; zero firmware).
   - **PRO 7 Hi-Fi Headphone DAC:** `sound/soc/codecs/cs43130.c` / `.h` — **Cirrus Logic CS43130**, pure I2C register programming, **no external DSP firmware blob**.
   - **PRO 7 Speaker SmartPA:** `sound/soc/codecs/cs35l35.c` / `.h` — **Cirrus Logic CS35L35**, pure I2C register programming, **no `request_firmware()` / no DSP firmware blob**.
   - **MX6 Speaker SmartPA:** **NXP TFA9911** (confirmed by iFixit & Chinese teardowns) — **caveat:** NXP TFA98xx/TFA99xx SmartPAs normally expect a proprietary `.cnt` firmware/patch container over I2C for their CoolFlux DSP & speaker protection. Verify on stock MX6 `vendor` / `mirsys/mt6797` whether a bypass/raw Class-D mode works or whether loading the small stock `.cnt` blob is required.

3. **DRAMATIC Code Size Reduction vs Current Qualcomm Audio Stack:**
   - Current Qualcomm audio drivers in `wt-vayu-dev/drivers/audio/`: **9,105 LOC** (of which `hakios.adsp.c` 3,304 + `hakios.mic.c` 1,855 + `hakios.sound.c` 1,544 + `hakios.speaker.c` 1,245 = **7,948 LOC** of platform-specific ADSP/SoundWire/SmartPA code, not counting remoteproc/GLINK/QMI).
   - Native XNU MediaTek audio driver (`/dev/hakios-audio` sink + `/dev/hakios-mic` capture): **~1,050–1,800 LOC total** (or **~750–1,100 LOC** if starting with AFE + CS43130/CS35L35 on PRO 7, reusing the existing 370-LOC `hakios.audio.c` frontend + 339-LOC `hakios.guard.c` speaker limiter!).

---

## 2. Per-Device Hardware Matrix

| Device | Model / Codename | SoC | PMIC / Integrated Codec | 3.5mm Hi-Fi DAC | Loudspeaker SmartPA | Audio DSP FW Required? | Mainline Linux Driver Status |
|---|---|---|---|---|---|---|---|
| **Meizu MX6** | `M685` (`m95`) | **MT6797** (Helio X20, 20 nm) | **MT6351** (via `pwrap`) | None (MT6351 analog HP) | **NXP TFA9911** (iFixit verified) | AFE/MT6351: **NO**; TFA9911: **Likely `.cnt` blob** | AFE: **Mainline** (`mt6797/`); MT6351: **Mainline**; TFA9911: out-of-tree (`tfa98xx`) |
| **Meizu PRO 7 (Std)** | `M792H` / `M792Q` | **MT6757CD/T** (Helio P25, 16 nm) | **MT6351** or **MT6355** *(verify target DT)* | **Cirrus Logic CS43130** | **Cirrus Logic CS35L35** *(PConline teardown)* | **NO** (AFE + CS43130 + CS35L35 all register-based) | AFE: **Port from `mt6797/`** (same gen); CS43130: **Mainline**; CS35L35: **Mainline** |
| **Meizu PRO 7 (128G) / PRO 7 Plus** | `M792Q` (128G) / `M793H` | **MT6799** (Helio X30, 10 nm) | **MT6335 + MT6336 + MT6337** (codec in MT6337) | **Cirrus Logic CS43130** | **Cirrus Logic CS35L35** *(verify on Plus)* | **NO** (verify CS35L35 & MT6337 init) | AFE: **Port from `mt6797/`** (verify offsets/clks); MT6337: vendor BSP; CS43130/CS35L35: **Mainline** |
| **Meizu 16th** | `M882` | **SDM845** (Qualcomm) | **WCD9341** (Aqstic) | WCD9341 internal | **CS35L41** *(secondary source — verify DT)* | **YES** (~20 MB ADSP FW + Q6AFE/Q6ASM/SLIMbus/SoundWire) | Completely different stack; closer to `wt-vayu-dev/drivers/audio/` |

> **Important Note on PRO 7 Variants:** Standard PRO 7 uses `MT6757` (Helio P25), while the 128 GB PRO 7 and all **PRO 7 Plus** models use `MT6799` (Helio X30). Both share the flagship **Cirrus Logic CS43130** Hi-Fi DAC and **CS35L35** Class-D SmartPA — meaning the I2C codec drivers are **identical** across PRO 7 and PRO 7 Plus! Only the SoC AFE clock/power-domain init and PMIC codec (`MT6351`/`MT6355` vs `MT6337`) differ for the mic/earpiece path.
>
> **Important Note on MX6:** Official kernel source is available on GitHub at [`mirsys/mt6797`](https://github.com/mirsys/mt6797) (check its `sound/` tree for exact board I2C bus, reset GPIOs, and TFA9911 integration). Note that `meizuosc` on GitHub hosts older Meizu kernels (`m75`, `m576`, `m462`, etc.).

---

## 3. MediaTek AFE Architecture & Register Map (`MT6797` Reference)

### 3.1 Mainline Files & Size (`sound/soc/mediatek/mt6797/`)

From Linux mainline (`torvalds/linux/sound/soc/mediatek/mt6797/`, introduced in v4.18):

| File | Approx. LOC | Purpose |
|---|---:|---|
| `mt6797-afe-pcm.c` | ~914 | Core AFE platform driver, MEMIF DMA table, IRQ handler, regmap |
| `mt6797-dai-adda.c` | ~396 | ADDA uplink/downlink DAI (connects AFE to PMIC codec via MTKAIF) |
| `mt6797-dai-pcm.c` | ~312 | PCM/I2S digital interface DAI |
| `mt6797-mt6351.c` | ~223 | ASoC machine driver gluing MT6797 AFE ↔ MT6351 codec |
| `mt6797-reg.h` | header | Complete register map & bitfields |
| `mt6797-afe-clk.c/.h` | small | Clock tree gating (`AUDIO_TOP_CON0`, `topckgen`, `infrasys`) |
| `mt6797-interconnection.h` | header | Crossbar `AFE_CONN*` mux definitions |
| `mt6797-dai-hostless.c` | small | Modem/hostless voice call DAI links |

Related mainline codec files:
- `sound/soc/codecs/mt6351.c` / `.h` (`CONFIG_SND_SOC_MT6351`)
- `sound/soc/codecs/cs43130.c` / `.h` (`CONFIG_SND_SOC_CS43130`)
- `sound/soc/codecs/cs35l35.c` / `.h` (`CONFIG_SND_SOC_CS35L35`, ~1,100–1,650 LOC)

### 3.2 DT Node, MMIO Base, IRQ, and Clocks (`mediatek,mt6797-audio`)

Verified from mainline/googlesource DT binding for MT6797:

```dts
audio: audio-controller@11220000 {
    compatible = "mediatek,mt6797-audio";
    reg = <0 0x11220000 0 0x1000>;
    interrupts = <GIC_SPI 151 IRQ_TYPE_LEVEL_LOW>;
    power-domains = <&scpsys MT6797_POWER_DOMAIN_AUDIO>;
    clocks = <&infrasys CLK_INFRA_AUDIO>,
             <&infrasys CLK_INFRA_AUDIO_26M>,
             <&infrasys CLK_INFRA_AUDIO_26M_PAD_TOP>,
             <&topckgen CLK_TOP_MUX_AUDIO>,
             <&topckgen CLK_TOP_MUX_AUD_INTBUS>,
             <&topckgen CLK_TOP_SYSPLL3_D4>,
             <&topckgen CLK_TOP_SYSPLL1_D4>,
             <&clk26m>;
    clock-names = "infra_sys_audio_clk",
                  "infra_sys_audio_26m",
                  "mtkaif_26m_clk",
                  "top_mux_audio",
                  "top_mux_aud_intbus",
                  "aud_engen1_clk",
                  "aud_engen2_clk",
                  "audio_26m_clk";
};
```

> **Standard base across MTK generation:** `0x11220000` (size `0x1000`) is used across MT6735, MT6765, MT6797, MT7622, MT8173, and likely MT6757/MT6799 (*verify exact `reg`, `interrupts`, and `power-domains` IDs in target stock DTB*).

### 3.3 Key AFE Register Offsets (`mt6797-reg.h`)

| Register | Offset | Purpose | Status |
|---|---:|---|---|
| `AUDIO_TOP_CON0` | `0x0000` | Audio clock gating / power-down bits (`PDN_AFE`, `PDN_DAC`, `PDN_ADC`, `PDN_I2S`, etc.) | Verified (`mt6797-reg.h`) |
| `AFE_DAC_CON0` | `0x0010` | Global enable (`AFE_ON` bit 0) + MEMIF enable bits (`DL1_ON`, `VUL_ON`, etc.) | Verified (`mt6797-reg.h`) |
| `AFE_DAC_CON1` | `0x0014` | Sample-rate / mono-stereo mode fields for DL1, DL2, VUL, AWB, etc. | Verified (MTK AFE) |
| `AFE_I2S_CON` | `0x0018` | Primary I2S RX/loopback control | Verified (`mt6797-reg.h`) |
| `AFE_CONN0`–`AFE_CONN4` | `0x0020`–`0x0030` | Digital crossbar routing matrix (connects `O00..O31` ↔ `I00..I31`) | Verified (`mt6797-reg.h`) |
| `AFE_I2S_CON1` | `0x0034` | I2S1 TX control (format, WLEN, sample rate, master/slave, enable) | Verified (MTK AFE) |
| `AFE_I2S_CON2` | `0x0038` | I2S2 RX control (external ADC / SmartPA IV-sense capture) | Verified (MTK AFE) |
| `AFE_DL1_BASE` | `0x0040` | Downlink 1 DMA ring buffer physical base address (low 32 bits) | Verified (`mt6797-reg.h`) |
| `AFE_DL1_CUR` | `0x0044` | Downlink 1 current DMA read pointer (read-only HW cursor) | Verified (`mt6797-reg.h`) |
| `AFE_DL1_END` | `0x0048` | Downlink 1 DMA ring buffer physical end address (inclusive/aligned) | Verified (`mt6797-reg.h`) |
| `AFE_I2S_CON3` | `0x004c` | I2S3 TX control (typically secondary output: SmartPA or Hi-Fi DAC) | Verified (MTK AFE) |
| `AFE_CONN_24BIT` | `0x006c` | Crossbar 16-bit vs 24-bit output select | Verified (MTK AFE) |
| `AFE_VUL_BASE` | `0x0080` | Voice Uplink 1 (main mic) DMA ring buffer physical base address | Verified (`mt6797-reg.h`) |
| `AFE_VUL_CUR` | `0x0084`* | Voice Uplink 1 current DMA write pointer (*some MTK SoCs use `0x008c` — verify!*) | Verify offset |
| `AFE_VUL_END` | `0x0088` | Voice Uplink 1 DMA ring buffer physical end address | Verified (MTK AFE) |
| `AFE_MEMIF_MSB` | `0x00cc` | Upper address bits (bit 32+) for >4 GB DMA buffers | Verified (`mt6797-reg.h`) |
| `AFE_ADDA_DL_SRC2_CON0` | `0x0108` | PMIC ADDA Downlink SRC enable, sample rate, gain | Verified (`mt6797-reg.h`) |
| `AFE_ADDA_DL_SRC2_CON1` | `0x010c` | PMIC ADDA Downlink SRC gain / mute | Verified (`mt6797-reg.h`) |
| `AFE_ADDA_UL_SRC_CON0` | `0x0114` | PMIC ADDA Uplink SRC enable, sample rate, voice mode | Verified (`mt6797-reg.h`) |
| `AFE_ADDA_UL_SRC_CON1` | `0x0118` | PMIC ADDA Uplink SRC control 1 | Verified (`mt6797-reg.h`) |
| `AFE_ADDA_UL_DL_CON0` | `0x0124`* | ADDA UL/DL global enable (*verify `0x0124` vs `0x0128` in target header*) | Verify offset |
| `AFE_IRQ_MCU_CON` | `0x03a0` | Enable bits & sample rate selectors for IRQ1..IRQn | Verified (`mt6797-reg.h`) |
| `AFE_IRQ_MCU_STATUS` | `0x03a4` | Pending IRQ flags (read in ISR) | Verified (`mt6797-reg.h`) |
| `AFE_IRQ_MCU_CLR` | `0x03a8` | Write-1-to-clear IRQ flags | Verified (`mt6797-reg.h`) |
| `AFE_IRQ_CNT1` | `0x03ac` | IRQ1 period count in audio frames (e.g., 480 frames = 10 ms @ 48 kHz) | Verified (`mt6797-reg.h`) |
| `AFE_MEMIF_PBUF_SIZE` | `0x03d8` | Pre-fetch FIFO size / burst mode config | Verified (`mt6797-reg.h`) |

> **32-bit DMA Note:** Keep the DMA ring buffer allocated below 4 GB physical (`kmem_alloc_contig` with low-phys constraint or verify `AFE_MEMIF_MSB` bits) to avoid any PAE/33-bit addressing surprises on 64-bit phones with 4–6 GB RAM.

### 3.4 Routing Paths (ADDA vs I2S)

```
Playback (48 kHz, 16-bit LE stereo — matches HAKIOS_AUDIO_RATE/CHANNELS):
  XNU ring buffer ──► DL1 DMA (AFE_DL1_BASE/END/CUR)
                        │
                        ├──► AFE_CONN1/CONN2 crossbar ──► I05/I06 (DL1 L/R)
                        │      ├──► O03/O04 (ADDA DL) ──► AFE_ADDA_DL_SRC2 ──► MTKAIF ──► PMIC (MT6351/MT6355/MT6337)
                        │      │                                                             └── Earpiece / Analog HP (MX6)
                        │      ├──► O00/O01 or O03/O04 ──► AFE_I2S_CON1 (I2S1 TX) ──► CS43130 (PRO 7 3.5mm Hi-Fi HP)
                        │      └──► AFE_I2S_CON3 (I2S3 TX) ──► CS35L35 (PRO 7 Speaker) / TFA9911 (MX6 Speaker)
                        │
                        └── IRQ1 (AFE_IRQ_CNT1 = 480 frames = 10 ms) OR polled 100-200 Hz timer (like virtio_sound)

Capture (48 kHz, 16-bit LE mono/stereo — /dev/hakios-mic):
  Main Mic ──► PMIC ADC (MT6351/MT6355/MT6337) ──► MTKAIF ──► AFE_ADDA_UL_SRC
                        └──► AFE_CONN* crossbar ──► VUL DMA (AFE_VUL_BASE/END/CUR) ──► XNU mic ring
```

*(Verify exact I2S port assignments — I2S0 vs I2S1 vs I2S3 — and pinmux `pinctrl` states on target Meizu stock DTB, since vendors freely pick which I2S goes to CS43130 vs CS35L35/TFA9911.)*

### 3.5 `MT6757` and `MT6799` Compatibility vs `MT6797`

- `MT6757` (Helio P20/P25) and `MT6799` (Helio X30) are **same-generation** MediaTek AFE designs sharing the core `0x11220000` MMIO block layout and `DL1`/`VUL`/`I2S_CON1-3`/`ADDA`/`IRQ_MCU_*` model.
- **What changes across the 3 SoCs:**
  1. **Power domain & clock gate IDs** (`scpsys` audio PD + `topckgen`/`infrasys` clock mux bits).
  2. **Exact `AFE_CONN*` register width/layout** (older MT6797/MT6757 use packed bitfields in `AFE_CONN0..4`; verify if MT6799 uses packed `CONN0..` or expanded `CONN_1..` 1-reg-per-output).
  3. **Companion PMIC audio codec:**
     - `MT6797` (MX6): **MT6351** (mainline `sound/soc/codecs/mt6351.c`, accessed via `pwrap`).
     - `MT6757` (PRO 7 Std): **MT6351** or **MT6355** (*must verify in target stock DT/boot log* — Helio P20/P25 boards exist with both).
     - `MT6799` (PRO 7 Plus): **MT6337** (part of the MT6335 + MT6336 + MT6337 multi-PMIC trio — *no mainline Linux driver; port minimal `pwrap` register writes from vendor kernel for analog mic/earpiece*).
- **Important architectural win for PRO 7 / PRO 7 Plus:** Because 3.5mm headphone (`CS43130`) and loudspeaker (`CS35L35`) are **external I2C + I2S chips**, **playback works even before bringing up the PMIC codec (`pwrap`)!** You only need the PMIC codec (`MT6351`/`MT6355`/`MT6337`) for **internal analog microphones and earpiece**.

---

## 4. External Audio Chips

### 4.1 Cirrus Logic `CS43130` (PRO 7 / PRO 7 Plus 3.5mm Hi-Fi DAC)

- **Mainline driver:** `sound/soc/codecs/cs43130.c` / `.h` (`CONFIG_SND_SOC_CS43130`).
- **Control bus:** I2C.
  - Default 7-bit I2C slave address: **`0x30`** (alternate strap `0x33`; *verify on PRO 7 DT*).
  - **Regmap wire format** (verified verbatim from mainline `cs43130.c`):
    ```c
    .reg_bits = 24,
    .pad_bits = 8,
    .val_bits = 8,
    .use_single_read = true,
    .use_single_write = true,
    ```
    So each I2C register transaction sends a **4-byte address header** (24-bit addr + 8-bit pad) and reads/writes **1 byte** of data!
- **Key registers** (from `cs43130.h`):
  - `CS43130_DEVID_AB` (chip ID check against `CS43130_CHIP_ID` — driver also covers CS4399, CS43131, CS43198)
  - `CS43130_PWDN_CTL` (block power-down / power-up control)
  - `CS43130_SYS_CLK_CTL_1` (MCLK / internal PLL setup — 22.5792 MHz / 24.576 MHz or derived from BCLK/ext XTAL)
  - `CS43130_ASP_*` (Audio Serial Port — I2S slave, 48 kHz, 16/24-bit)
  - `CS43130_INT_STATUS` / `CS43130_INT_MASK_1..5` (HP plug/unplug jack detect, short-circuit, thermal)
  - Digital volume / HP_OUT / mute controls.
- **Firmware:** **NONE.** Pure I2C register configuration (no `CS43130_FIRMWARE_NAME`, no external DSP binary blob).
- **Hardware bring-up requirements:** `VA` / `VP` / `VL` supplies on, `reset-gpios` released, I2C probe + ID read, MCLK/ASP clock running from AFE I2S (or dedicated crystal/PMIC clk — *verify on PRO 7 DT*), unmute HP output.
- **Complexity in XNU:** ~180–280 LOC of clean I2C init + volume + mute + jack-detect helper.

### 4.2 Cirrus Logic `CS35L35` (PRO 7 Speaker SmartPA)

- **Source:** PConline teardown of Meizu PRO 7 (*verify exact chip on PRO 7 Plus board too*).
- **Mainline driver:** `sound/soc/codecs/cs35l35.c` / `.h` (`CONFIG_SND_SOC_CS35L35`, ~1,100–1,650 LOC).
- **Control bus:** I2C.
  - 7-bit I2C slave address: **`0x40`** (`ADR=0`) or **`0x41`** (`ADR=1`).
  - Chip ID: **`CS35L35_CHIP_ID = 0x00035A35`** (read across `CS35L35_DEVID_AB`/`CD`).
  - Regmap: **8-bit register address** (multi-byte/packed values per Cirrus datasheet/header — *verify `val_bits` against mainline `cs35l35.c`*).
- **Key registers:** `CS35L35_PWRCTL1` (`CS35L35_SFT_RST`, `CS35L35_DISCHG_FLT`, `CS35L35_PDN_ALL`), boost/Class-H control, I2S/ASP format, digital volume, mute.
- **Firmware:** **NONE.** Mainline `cs35l35.c` performs **no `request_firmware()`** calls — pure register writes over I2C!
- **Safety note (matches `brawl2/AGENTS.md` rule):** Because a boosted Class-D speaker amp can overdrive a microspeaker, **reuse `hakios.guard.c` (339 LOC, already written!)** in front of the I2S DMA feeder, cap initial volume conservatively (e.g. -18 dB), and keep enable gated behind a boot-arg (e.g. `speaker=1`).
- **Complexity in XNU:** ~150–250 LOC of clean I2C init + safe-volume + power-down/quiesce.

### 4.3 NXP `TFA9911` (Meizu MX6 Speaker SmartPA)

- **Source:** iFixit MX6 teardown + Chinese teardowns (confirmed).
- **Kernel reference:** `mirsys/mt6797` (`sound/` directory) — *must inspect before writing code*.
- **Firmware caveat:** NXP `tfa98xx` / `tfa99xx` SmartPAs normally rely on a proprietary `.cnt` container file (typically `/lib/firmware/tfa98xx.cnt` or under `/vendor/etc/` on Flyme OS) containing DSP patch code, speaker excursion/thermal model, EQ presets, and register tables for the integrated CoolFlux DSP.
  - **Best path for MX6 bring-up:**
    1. First bring up **MT6797 AFE + MT6351 analog headphone/earpiece/mic** (100% firmware-free, mainline-documented!).
    2. For the MX6 loudspeaker (`TFA9911`), inspect `mirsys/mt6797` for either raw Class-D bypass register settings OR extract/replay the tiny Flyme `.cnt` init blob via I2C (similar to how `hakios.speaker.c` replays Awinic `.acf` on redwood, **except much simpler** because there's no Qualcomm ADSP!).

### 4.4 Meizu 16th (`M882`, SDM845) Contrast

- **SoC:** Qualcomm **SDM845** → requires full Qualcomm ADSP firmware (~20 MB), remoteproc, GLINK/SMEM, APR, Q6AFE/Q6ASM/Q6ADM, **WCD9341** Aqstic codec (SLIMbus), and speaker amp (reported CS35L41 — verify DT).
- **Not** in the MediaTek AFE family. Treat Meizu 16th audio as a port of the existing `wt-vayu-dev/drivers/audio/` stack rather than the lightweight MTK driver below.

---

## 5. Integration with Existing HakiOS Audio Interface

Inspected directly in `/home/vlad/brawl2/wt-vayu-dev/xnu/files/bsd/sys/hakios.audio.h` and `drivers/audio/hakios.audio.c`:

- **Device node:** `/dev/hakios-audio` (already exists, **370 LOC** in `hakios.audio.c`, **reusable as-is!**).
- **Fixed PCM format:** `48000 Hz`, `2 channels`, `16-bit signed LE` (`HAKIOS_AUDIO_FRAME = 4` bytes).
- **Sink registration API (super clean!):**
  ```c
  typedef uint32_t (*hakios_audio_sink_t)(const int16_t *frames, uint32_t count);
  void hakios_audio_set_sink(const char *name, hakios_audio_sink_t sink);
  bool hakios_audio_volume(uint32_t *below, bool *muted, uint32_t *generation);
  ```
  The sink callback **must not sleep** — it simply copies stereo `int16_t` frames into a lock-free ring buffer (optionally passed through `hakios_guard_process()` for the loudspeaker!). A periodic `thread_call` (or IRQ1 handler) feeds/paces the AFE `DL1` DMA ring (`AFE_DL1_CUR` tracks hardware read pointer directly!).
- **Recording / debug hook:** `rec_sound=N`, `rec_sound_fed=1`, `rec_sound_mic=1` in `hakios.audio.c` already work out of the box!
- **Microphone (`/dev/hakios-mic`):** Currently `hakios.mic.c` (1,855 LOC) is hardcoded for redwood's WCD938x + SoundWire + ADSP. On MediaTek we only need a clean ~250–350 LOC `hakios.mtk_mic.c` capturing `VUL` DMA → `/dev/hakios-mic` (and optionally `hakios_audio_record_fed()` for `rec_sound_mic=1` loopback verification).

---

## 6. Estimated LOC for Native XNU MediaTek Audio Drivers

| Component | Est. LOC | Notes |
|---|---:|---|
| `hakios.mtk_afe.c` (AFE MMIO, DL1/VUL DMA ring, `CONN*`, `I2S_CON*`, `ADDA`, IRQ1/timer, `hakios_audio_set_sink`) | **450–650** | Direct register driver, zero DSP/IPC; gated by boot-arg (e.g. `mtk_audio=1`) |
| `hakios.mtk_clk_pinctrl.c` (audio PD/clks + I2S GPIO mux — or shared platform helper) | **100–180** | Per-SoC table for MT6797 / MT6757 / MT6799 |
| `hakios.cs43130.c` (PRO 7 / PRO 7 Plus 3.5mm Hi-Fi DAC over I2C, 24+8-bit addr / 8-bit val, volume, mute, jack detect) | **180–280** | Zero firmware |
| `hakios.cs35l35.c` (PRO 7 speaker SmartPA over I2C, safe startup, mute, quiesce) | **150–250** | Zero firmware; pairs with existing `hakios.guard.c` |
| `hakios.mt6351.c` (MX6 / MT6757 PMIC analog codec over `pwrap`: mic bias, ADC, HP/earpiece) | **200–350** | Zero firmware; requires minimal `pwrap` read/write helper |
| `hakios.mtk_mic.c` (VUL DMA ring → `/dev/hakios-mic` + `rec_sound_mic=1`) | **150–250** | Replaces 1,855-LOC redwood `hakios.mic.c` |
| *(Optional)* `hakios.tfa9911.c` (MX6 SmartPA over I2C) | **250–450** | Depends on whether `.cnt` blob replay is needed (inspect `mirsys/mt6797`) |
| **Total — PRO 7 (`MT6757`) / PRO 7 Plus (`MT6799`) Playback (HP + Speaker)** | **~880–1,360** | **+0 MB firmware** (vs ~7,948 LOC + ~20 MB ADSP FW on Qualcomm!) |
| **Total — PRO 7 Full Audio (HP + Speaker + Mic)** | **~1,230–1,960** | Reuses `hakios.audio.c` (370) + `hakios.guard.c` (339) |
| **Total — MX6 (`MT6797`) HP + Mic (no SmartPA yet)** | **~900–1,430** | **+0 MB firmware** |
| **Total — MX6 Full Audio (incl. TFA9911)** | **~1,150–1,880** | Verify TFA9911 `.cnt` requirement |

---

## 7. Recommended Bring-Up Order & Open Checks

1. **Extract target DTS / kernel clues first (before writing a line of XNU code):**
   - For **MX6 (`MT6797`)**: inspect `mirsys/mt6797` (`sound/`, DTS, I2C bus/addr & reset GPIO for `TFA9911`, whether `TFA9911` needs `.cnt` firmware).
   - For **PRO 7 / PRO 7 Plus (`MT6757` / `MT6799`)**: dump `/proc/device-tree` or boot.img DTB from stock Flyme to confirm:
     - exact AFE `reg`, `interrupts`, `power-domains`, clock IDs;
     - whether PRO 7 Std (`MT6757`) uses `MT6351` or `MT6355`, and exact `MT6337` audio regs on PRO 7 Plus (`MT6799`);
     - exact I2S port mapping (`I2S0`/`I2S1`/`I2S3`), pinmux GPIOs, MCLK source;
     - exact I2C bus, slave address, reset GPIO, and regulator names for `CS43130` (`0x30`?) and `CS35L35` (`0x40`/`0x41`?).
     - Confirm whether PRO 7 Plus also uses `CS35L35` (or another amp).
2. **Stage 1 (Safest, Zero-Risk First Sound):** Bring up **AFE `DL1` DMA + `AFE_I2S_CON*` + `CS43130` 3.5mm headphone jack** on PRO 7 (or `AFE + MT6351` HP jack on MX6). Headphones cannot blow a speaker, and `CS43130` has zero firmware! Verify DMA cursor (`AFE_DL1_CUR`) advances at exactly `48,000` frames/s before unmuting!
3. **Stage 2 (Mic Capture):** Enable `MT6351` (or `MT6355`/`MT6337`) uplink + `AFE_VUL_*` DMA → verify with `rec_sound=10 rec_sound_mic=1`.
4. **Stage 3 (Loudspeaker SmartPA):** Gate behind explicit boot-arg, wire `hakios.guard.c` in front of the feeder, start at `-18 dB`, and verify fault/quiesce power-down path on panic/return-to-loader.

---

## 8. Key Sources

- Mainline Linux: `torvalds/linux` — `sound/soc/mediatek/mt6797/` (`mt6797-afe-pcm.c`, `mt6797-dai-adda.c`, `mt6797-dai-pcm.c`, `mt6797-mt6351.c`, `mt6797-reg.h`)
- Mainline Linux: `sound/soc/codecs/mt6351.c`, `sound/soc/codecs/cs43130.c` / `.h`, `sound/soc/codecs/cs35l35.c` / `.h`
- Meizu MX6 kernel source: `https://github.com/mirsys/mt6797`
- Hardware teardowns: iFixit (Meizu MX6 → `MT6797` + `MT6351V` + `NXP TFA9911`), PConline (Meizu PRO 7 → `CS43130` + `CS35L35`)
- Local repo interface: `/home/vlad/brawl2/wt-vayu-dev/xnu/files/bsd/sys/hakios.audio.h`, `drivers/audio/hakios.audio.c`, `drivers/audio/hakios.mic.c`, `drivers/audio/hakios.virtio_sound.c`

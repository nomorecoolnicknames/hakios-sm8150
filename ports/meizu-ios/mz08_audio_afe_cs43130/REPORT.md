# MZ08 — Zero-ADSP-Firmware MediaTek Audio (`MTK_AFE` + `CS43130` + `TFA98xx` + `MT6351`) -> HakiOS `HakiosAudio` CoreAudio HAL

> **Deliverables directory:** `/work/port/meizu-ios-work/mz08_audio_afe_cs43130/`
> **Files:** `mtk_meizu_audio_logic.h`, `mtk_meizu_afe.c`, `mtk_cs43130_dac.c`, `test_mz08_audio.c`, `REPORT.md`
> **Safety policy:** Zero hardware writes by default (`meizu_audio=0`, `meizu_hifi_dac=0`); mandatory digital peak limiter + hardware attenuation ceiling so SmartPA/DAC never clip.

---

## 1. Critical Hardware Truth Verified Against Stock DTBs & `lab-host` Vendor Sources

Direct inspection of the real stock DTBs (`pro7s-stock-boot-dtb.dts`, `mx6-stock-boot-dtb.dts`) and `lab-host` vendor kernels resolved four key hardware facts (correcting earlier teardown assumptions):

1. **PRO 7 Speaker SmartPA is `nxp,tfa98xx` (`2-0034`), NOT `CS35L35`:**
   - `pro7s-stock-boot-dtb.dts:3025-3049`: `i2c@11015000` (`id = <0x02>`, I2C2) hosts BOTH `tfa98xx@34` (`reset-gpio = <&pio 51 0>`, `irq-gpio = <&pio 12 0>`) AND `cs43130@30` (`reset-gpio = <&pio 14 0>`, `cirrus,xtal-ibias = <0x02>`, `cirrus,pcm-volume-a/b = <0x28>`).
   - `mx6-stock-boot-dtb.dts:3278-3300`: `i2c@11013000` (`id = <0x02>`, I2C2) also hosts `tfa98xx@34` (`reset-gpio = <&pio 255 0>`, `irq-gpio = <&pio 71 0>`).
   - Both boards share the same `TFA98xx` I2C 8-bit-reg / 16-bit-BE-val register interface (`0x34`) and support safe low-gain analog pass-through ("no-DSP" bypass) when `meizu_audio=2` is explicitly passed.
2. **`AFE_VUL_CUR` is `0x008C` (NOT `0x0084`) on BOTH `MT6757CD` and `MT6797`:**
   - Verified in `mt6757/mtk-auddrv-afe.h:449-451` and `mt_soc_audio_6797/AudDrv_Afe.h:446-448`: `BASE=0x0080`, `END=0x0088`, `CUR=0x008C`.
3. **24-bit MEMIF Format Delta Between `MT6757CD` and `MT6797`:**
   - **`MT6757CD` (PRO 7):** No `AFE_MEMIF_HD_MODE` at `0x03F8`; fetch format is programmed in `AFE_MEMIF_PBUF_SIZE` (`0x03D8`) bits `[17:16]` for DL1 and `[23:22]` for VUL (`mt6757-sound.c:1506-1543`). Also adds `AFE_CONN_24BIT_1` at `0x0994` (`mtk-auddrv-afe.h:609`).
   - **`MT6797` (MX6):** Uses dedicated `AFE_MEMIF_HD_MODE` (`0x03F8`, `AudDrv_Afe.h:525`, `mt_soc_afe_control.c:2494-2525`) bits `[1:0]` for DL1 and `[13:12]` for VUL.
4. **`CS43130` (`2-0030`, Zero Firmware!) Stock Defaults Match Upstream Datasheet Byte-for-Byte:**
   - `pro7s-kernel-lts44/sound/soc/codecs/cs43130.c:129-150` stock defaults (`0x010006=0x06`, `0x01000B=0x01`, `0x01000C=0x05`, `0x020052=0x04`, `0x080000=0x30`, `0x090001/2=0x78`, `0x090003=0xA8`, `0x0B0000=0x1E`, `0x0D0000=0x04`, `0x0F0010..14=0xFF`) match Linux mainline `sound/soc/codecs/cs43130.h` identically, confirming the 24-bit+8-bit-pad BE address / 8-bit value wire format and 20-bit Device ID `0x43130` across `0x010000..0x010002`.

---

## 2. Exact Register Verification Table (`lab-host` `pro7s` & `mx6` `file:line`)

### 2.1 `MTK_AFE` (`0x11220000`, size `0x1000`)

| Register / Parameter | Offset / Value | PRO 7 (`MT6757CD`) Source (`lab-host` / local DTB) | MX6 (`MT6797`) Source (`lab-host` / local DTB) |
|---|---:|---|---|
| MMIO Base / Size | `0x11220000` / `0x1000` | `pro7s-stock-boot-dtb.dts:3248` | `mx6-stock-boot-dtb.dts:3448,3457` |
| Audio SRAM | `0x11221000` (`0xB400`) | `pro7s-stock-boot-dtb.dts:3278-3280` | — |
| GIC SPI IRQ | `142` (`0x8e`) / `151` (`0x97`) | `pro7s-stock-boot-dtb.dts:3249` (INTID 174) | `mx6-stock-boot-dtb.dts:3449` (INTID 183) |
| I2C2 Base (`0x30`/`0x34`) | `0x11015000` / `0x11013000` | `pro7s-stock-boot-dtb.dts:3025` | `mx6-stock-boot-dtb.dts:3278` |
| `AUDIO_TOP_CON0` | `0x0000` | `mt6757/mtk-auddrv-afe.h:422`, `mtk-auddrv-clk.c:579` | `mt_soc_audio_6797/AudDrv_Afe.h:419`, `AudDrv_Clk.c:536` |
| `AUDIO_TOP_CON1` | `0x0004` | `mt6757/mtk-auddrv-afe.h:423`, `mt6757-sound.c:806-807` | `mt_soc_audio_6797/AudDrv_Afe.h:420`, `mt_soc_afe_control.c:4096-4097` |
| `AFE_DAC_CON0` | `0x0010` | `mt6757/mtk-auddrv-afe.h:425`, `mt6757-sound.c:180-190,968` | `mt_soc_audio_6797/AudDrv_Afe.h:422`, `mt_soc_afe_control.c:984,2134` |
| `AFE_DAC_CON1` | `0x0014` | `mt6757/mtk-auddrv-afe.h:426`, `mt6757-sound.c:129-165` | `mt_soc_audio_6797/AudDrv_Afe.h:423`, `mt_soc_afe_control.c:1127-1182` |
| 48 kHz Sample Rate Code | `10` (`0xA`) | `common/mtk-soc-digital-type.h:405` | `mt_soc_audio_6797/mt_soc_digital_type.h:303` |
| `AFE_CONN0..4` | `0x0020..0x0030` | `mt6757/mtk-auddrv-afe.h:429-433`, `mtk-soc-afe-connection.c:91` | `mt_soc_audio_6797/AudDrv_Afe.h:426-430`, `mt_soc_afe_connection.c:101` |
| `AFE_I2S_CON1` | `0x0034` | `mt6757/mtk-auddrv-afe.h:434`, `mt6757-sound.c:1093-1113` | `mt_soc_audio_6797/AudDrv_Afe.h:431`, `mt_soc_afe_control.c:1786` |
| `AFE_DL1_BASE/CUR/END` | `0x0040` / `0x0044` / `0x0048` | `mt6757/mtk-auddrv-afe.h:437-439`, `mt6757-sound.c:362-363` | `mt_soc_audio_6797/AudDrv_Afe.h:434-436`, `mt_soc_afe_control.c:385-386` |
| `AFE_I2S_CON3` | `0x004C` | `mt6757/mtk-auddrv-afe.h:440`, `mt6757-sound.c:798-815` | `mt_soc_audio_6797/AudDrv_Afe.h:437`, `mt_soc_afe_control.c:1224,1233` |
| `AFE_CONN_24BIT` | `0x006C` | `mt6757/mtk-auddrv-afe.h:445` (`_1` at `0x0994`, `:609`) | `mt_soc_audio_6797/AudDrv_Afe.h:442`, `mt_soc_afe_control.c:2544` |
| `AFE_VUL_BASE/END/CUR` | `0x0080` / `0x0088` / `0x008C` | `mt6757/mtk-auddrv-afe.h:449-451`, `mt6757-sound.c:370-371` | `mt_soc_audio_6797/AudDrv_Afe.h:446-448` |
| `AFE_MEMIF_MSB` | `0x00CC` | `mt6757/mtk-auddrv-afe.h:456` | `mt_soc_audio_6797/AudDrv_Afe.h:453` |
| `AFE_ADDA_DL_SRC2_CON0/1` | `0x0108` / `0x010C` | `mt6757/mtk-auddrv-afe.h:466-467`, `mt6757-sound.c:1087` | `mt_soc_audio_6797/AudDrv_Afe.h:458-459`, `mt_soc_afe_control.c:1759-1760` |
| `AFE_ADDA_UL_SRC_CON0/1` | `0x0114` / `0x0118` | `mt6757/mtk-auddrv-afe.h:468-469`, `mt6757-sound.c:1369` | `mt_soc_audio_6797/AudDrv_Afe.h:460-461`, `mt_soc_afe_control.c:1452,1666` |
| `AFE_ADDA_UL_DL_CON0` | `0x0124` | `mt6757/mtk-auddrv-afe.h:471` | `mt_soc_audio_6797/AudDrv_Afe.h:463`, `mt_soc_afe_control.c:1670,2156` |
| `AFE_IRQ_MCU_CON/STATUS/CLR` | `0x03A0` / `0x03A4` / `0x03A8` | `mt6757/mtk-auddrv-afe.h:505-507`, `mt6757-sound.c:204-220` | `mt_soc_audio_6797/AudDrv_Afe.h:504-506`, `mt_soc_afe_control.c:588-611` |
| `AFE_IRQ_MCU_CNT1/CNT2/EN` | `0x03AC` / `0x03B0` / `0x03B4` | `mt6757/mtk-auddrv-afe.h:508-510`, `mt6757-sound.c:206-220` | `mt_soc_audio_6797/AudDrv_Afe.h:507-509` |
| `AFE_MEMIF_PBUF_SIZE` | `0x03D8` | `mt6757/mtk-auddrv-afe.h:517`, `mt6757-sound.c:1506-1543` | `mt_soc_audio_6797/AudDrv_Afe.h:518`, `mt_soc_afe_control.c:3931` |
| `AFE_MEMIF_HD_MODE` | `0x03F8` (MX6 only) | *Not present (uses `AFE_MEMIF_PBUF_SIZE`)* | `mt_soc_audio_6797/AudDrv_Afe.h:525`, `mt_soc_afe_control.c:2494-2525` |
| `AFE_CONN21/CONN22` | `0x0470` / `0x0474` | `mt6757/mtk-auddrv-afe.h:546-547` | `mt_soc_audio_6797/AudDrv_Afe.h:551-552` |
| `AFE_CONN28/CONN29` | `0x04BC` / `0x04C0` | `mt6757/mtk-soc-afe-connection.c:144-151` (DL1 -> I2S1_DAC_2) | `mt_soc_audio_6797/AudDrv_Afe.h:560-561` |

### 2.2 External Codecs (`CS43130`, `TFA98xx`, `MT6351`)

| Chip | Bus / Addr | Verified Key Registers | Source Citation |
|---|---|---|---|
| **CS43130** (PRO 7 Hi-Fi DAC, **0 B FW**) | I2C2 `0x30` (32-bit BE addr, 8-bit val) | `DEVID_AB/CD/E=0x010000..02` (`0x43130`), `SYS_CLK_CTL_1=0x010006`, `SP_SRATE=0x01000B`, `SP_BITSIZE=0x01000C`, `PWDN_CTL=0x020000`, `CRYSTAL_SET=0x020052` (`ibias=2`), `PLL_SET_1..9=0x030001..040002`, `ASP_CLOCK/FRAME=0x040018/19`, `HP_OUT_CTL_1=0x080000`, `PCM_VOL_B/A=0x090001/02` (default `0x28`), `PCM_PATH_CTL_1=0x090003`, `CLASS_H_CTL=0x0B0000`, `HP_DETECT/STATUS=0x0D0000/01`, `INT_STATUS/MASK_1=0x0F0000/10` | `pro7s-stock-boot-dtb.dts:3050-3068`, `pro7s-kernel-lts44/sound/soc/codecs/cs43130.c:129-150`, Linux `v6.6` `sound/soc/codecs/cs43130.{h,c}` |
| **TFA98xx** (PRO 7 & MX6 SmartPA) | I2C2 `0x34` (8-bit addr, 16-bit BE val) | `SYS_CTRL=0x00` (`PWDN=bit0`, `MUTE=bit1`), `SYS_STATUS=0x01`, `I2S_CTRL=0x09`, `CLK_CTRL=0x0A`, `PGA_GAIN=0x22`, `VERSION=0x25` | `pro7s-stock-boot-dtb.dts:3037-3048`, `mx6-stock-boot-dtb.dts:3288-3300`, `pro7s-kernel-lts44/sound/soc/codecs/tfa98xx_pro7s/tfa98xx.{h,c}` |
| **MT6351** (MX6 PMIC Codec, **0 B FW**) | PMIC Wrap `pwrap` (16-bit) | `ZCD_CON2=0x0804` (HP gain), `ZCD_CON3=0x0806` (Earpiece), `AUDDEC_ANA_CON0..10=0x0CF2..0x0D06`, `AUDENC_ANA_CON0..9=0x0D08..0x0D1A`, `AFE_DL/UL_SRC_CON0=0x2002..0x200C` | `meizu_mx6_m95/.../mt_soc_audio_6797/AudDrv_Ana.h:69-311`, `mt_soc_codec_63xx.c:800-927` |

---

## 3. Audio Routing Graph (Playback & Capture)

```
                         iOS mediaserverd (CoreAudio)
                                      |
                        HakiosAudio.driver CoreAudio HAL
                       /                              \
       write(48k S16_LE stereo)                read(48k S16_LE mono)
       ioctl(HAKIOS_AUDIO_SET_VOLUME)                  ^
                      v                                |
            /dev/hakios-audio                  /dev/hakios-mic
         (bsd/dev/hakios.audio.c)             (mtk_meizu_afe.c)
                      |                                ^
       hakios_audio_set_sink()                mtk_mic_ring_t (RING_KEEP=1920,
                      v                        RING_MOST=4800, non-blocking)
         mtk_pcm_ring_t (lock-free,                    ^
         mandatory peak limiter,                       |
         S16->S24 upconvert, underrun silence)    VUL DMA Ring (0x0080/88/8C)
                      |                           IRQ2 (AFE_IRQ_MCU_CNT2=480)
                      v                                ^
          DL1 DMA Ring (0x0040/44/48)                  |
          IRQ1 (AFE_IRQ_MCU_CNT1=480)          AFE_CONN9/10 (I03/I04 -> O09/O10)
                      |                                ^
        +-------------+----------------+               |
        |             |                |       AFE_ADDA_UL_SRC (48 kHz)
        v             v                v               ^
  [PRO 7 Hi-Fi] [PRO 7 / MX6 Spk] [MX6 HP/Ear]         |
  O28/O29       O00/O01           O03/O04          MTKAIF UL
  AFE_CONN28/29 AFE_CONN0/1       AFE_CONN3/4          ^
        |             |                |               |
  AFE_I2S_CON1  AFE_I2S_CON3      AFE_ADDA_DL      MT6351 ADC
  (bit16=0,     (GPIO24/26 PRO7,  SRC2 + I2S1      (AUDENC_ANA_CON0/9)
   GPIO18..20)   GPIO69..73 MX6)       |               ^
        |             |                v               |
        v             v           MT6351 DAC      Main Handset Mic
   CS43130 DAC   TFA98xx SmartPA  (ZCD_CON2/3)
   (I2C2 0x30)   (I2C2 0x34,           |
   0 B firmware!  meizu_audio=2        v
   pop-free ramp  clamped <= -18dB) 3.5mm HP / Earpiece (MX6)
        |             |
        v             v
  3.5mm Hi-Fi HP  Loudspeaker
```

---

## 4. HakiOS Integration & Safety Contract

1. **Zero Changes Required in `HakiosAudio` CoreAudio HAL or `hakios.audio.c`:**
   - `mtk_meizu_afe_init()` calls `hakios_audio_set_sink("mtk-afe", mtk_afe_audio_sink)` directly, consuming the exact 48 kHz 16-bit LE stereo stream (`HAKIOS_AUDIO_RATE=48000`, `HAKIOS_AUDIO_CHANNELS=2`, `HAKIOS_AUDIO_FRAME=4`) from `bsd/dev/hakios.audio.c`.
   - Volume updates from `ioctl(HAKIOS_AUDIO_SET_VOLUME)` are polled via `hakios_audio_volume(&below, &muted, &gen)` in the 10 ms pump and translated to pop-free soft-ramped attenuation steps on `CS43130` (`below / 4` -> 0.5 dB/step) and clamped PGA steps on `TFA98xx`.
   - `/dev/hakios-mic` is registered with the exact same `cdevsw` + `devfs_make_node(..., "hakios-mic")` non-blocking 48 kHz mono ABI as `bsd/dev/hakios.mic.c:1463-1543`, and supports `rec_sound_mic=1` via `hakios_audio_recording_mic()` + `hakios_audio_record_fed()`.
2. **Strict Boot-Arg Opt-In & Anti-Clip Protections:**
   - `meizu_audio=0` (default): **zero** MMIO, I2C, or PMIC writes executed.
   - `meizu_audio=1`: AFE + HP/Mic safe mode; `TFA98xx` SmartPA strictly blocked.
   - `meizu_audio=2`: Full mode enabling `TFA98xx` safe bypass behind a mandatory `-18.0 dB` attenuation ceiling (`MTK_SAFE_SPK_MIN_BELOW_EIGHTHS = 144`) AND hard digital sample peak ceiling (`±16384` = `-6 dBFS`).
   - `meizu_hifi_dac=0|1` (default `0`): `CS43130` I2C2 `0x30` writes are blocked unless BOTH `meizu_audio >= 1` AND `meizu_hifi_dac == 1`. Headphone gain is clamped to `>= -8.0 dB` (`0x10`) and ramps smoothly in <= 2 dB steps from full mute (`0xFF`) to stock PRO 7 `-20.0 dB` (`0x28`) on init.
   - Panic/shutdown path: `mtk_meizu_afe_quiesce()` immediately mutes & powers down `TFA98xx`, `CS43130`, `MT6351`, and halts AFE DMA/IRQs without sleeping.

---

## 5. Verification Results (`build` VM)

All 5 build & test gates passed with zero warnings and zero errors:

| Gate | Command / Toolchain | Result |
|---|---|---|
| 1. Host GCC ASan+UBSan | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined` | **9/9 tests passed (361 assertions)** |
| 2. Host Clang ASan+UBSan | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined` | **9/9 tests passed (361 assertions)** |
| 3. AArch64 GCC `-DKERNEL` | `aarch64-linux-gnu-gcc -std=c11 -DKERNEL -ffreestanding -Wall -Wextra -Wpedantic -Werror` | **PASS** (`mtk_meizu_afe.o`, `mtk_cs43130_dac.o`, ELF 64-bit AArch64) |
| 4. AArch64 Clang `-DKERNEL` | `clang --target=aarch64-linux-gnu -std=c11 -DKERNEL -ffreestanding -Wall -Wextra -Wpedantic -Werror` | **PASS** (`mtk_meizu_afe_clang.o`, `mtk_cs43130_dac_clang.o`, ELF 64-bit AArch64) |
| 5. Header-only `-DKERNEL` | `aarch64-linux-gnu-gcc -std=c11 -DKERNEL -ffreestanding -Wall -Wextra -Wpedantic -Werror -x c -c mtk_meizu_audio_logic.h` | **PASS** (`hdr.o`, pure freestanding C11 verified) |

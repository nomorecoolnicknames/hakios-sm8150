# P7W3-07 — Meizu PRO 7 `HakiosAudio` CoreAudio HAL <-> `MTK_AFE` + `CS43130` Hi-Fi DAC & 3.5 mm Jack Auto-Routing Bridge

> **Deliverables directory:** `/home/vlad/brawl2/meizu-pro7-wave3/p7w3_07_audio_hal_cs43130/`
> **Files:**
> - `mtk_pro7_audio_hal_bridge_logic.h` — Pure freestanding C11 (`-DKERNEL` + host, 0 FP, 0 LSE) SPSC PCM ring, 16/24->32-bit AFE conversion, 8 ms anti-pop ramp, `CS43130` perceptual logarithmic volume curve, headphone `-6 dB` load-impedance cap, `TFA98xx` `-18 dB` hard clamp, automatic routing FSM (jack + call + F37 mic-share pause), and P7-10 `SYS_AUDIO` + `INFRA_SW_CG` + `GPIO11` bring-up logic.
> - `mtk_pro7_audio_hal_bridge.c` — XNU-8796 `bsd/dev/` kernel module bridging `hakios.audio.c` / `/dev/hakios-audio` and `/dev/hakios-mic` directly to `MTK_AFE` (`0x11220000`) + `CS43130` (`I2C2 0x30`) + `TFA98xx` (`I2C2 0x34`), strictly gated on `meizu_audio=1|2`, exposing `kern.meizu.audio_route` & `kern.meizu.audio_vol` via `SYSCTL_DECL(_kern_meizu);` and using `delay()` exclusively.
> - `test_p7w3_07_audio_bridge.c` — Host C11 ASan/UBSan verification suite (**2,081 assertions**, 0 failures on both GCC and Clang).
> - `REPORT.md` — This report.

---

## 1. HakiOS CoreAudio HAL ABI Mapping (`/dev/hakios-audio` & `/dev/hakios-mic`)

Verified directly against `/mnt/rb3/hakios-spill/i16-f12/tree/bsd/sys/hakios.audio.h`, `bsd/dev/hakios.audio.c`, `bsd/dev/hakios.mic.c`, `bsd/dev/vayu_audio.c` (F37 `mic_paused_for_call`), and upstream `redwood_audio.c`:

| HakiOS CoreAudio HAL Interface | Exact ABI | Bridge Implementation (`mtk_pro7_audio_hal_bridge.c`) |
|---|---|---|
| `/dev/hakios-audio` `write()` | 48 kHz S16_LE stereo (`4 B/frame`), non-blocking RT `mediaserverd` thread | Registered via `hakios_audio_set_sink("mtk-pro7-audio-bridge", bridge_hakios_audio_sink)` -> `pro7_pcm_spsc_write_s16()` lock-free SPSC ring (16,384 frames, ARMv8.0 `LDAR`/`STLR`) with 16->32-bit packed AFE conversion (also supports 24-bit `S24_LE` / `S24_3LE` at 44.1 / 48 / 96 kHz). |
| `/dev/hakios-audio` `ioctl(HAKIOS_AUDIO_SET_VOLUME)` | `_IOW('r', 1, struct hakios_audio_volume)` (`below` in 1/8 dB, `muted`) | Polled in 10 ms `thread_call` via `hakios_audio_volume(&below, &muted, &gen)` -> `pro7_hakios_below_to_ui_vol()` -> `pro7_vol_set_ui()` -> smooth per-step `CS43130` ramp (`0xC0..0x00` / `0xFF`) or `-18.0 dB`-clamped `TFA98xx`. |
| `/dev/hakios-mic` `read()` | 48 kHz S16_LE mono (`2 B/frame`), non-blocking, `RING_KEEP=1920` (40 ms), `RING_MOST=4800` (100 ms) | Character device `bridge_mic_cdevsw` backed by `pro7_ul1_mic_ring_t` + `MTK_AFE` VUL DMA (`0x0080/0088/008C`, mono or stereo->mono) with **F37 mic-share pause**: returns `0` immediately while `mic_paused_for_call == true` so `mediaserverd` pads silence without fighting the voice call mic path. |
| `rec_sound_mic=1` mirror | `hakios_audio_recording_mic()` + `hakios_audio_record_fed()` | Preserved in `bridge_service_vul_dma()` for zero-regression diagnostic capture. |
| Sysctl Telemetry & Control | `SYSCTL_DECL(_kern_meizu);` (shared root owned by `mtk_pro7_registry.c`) | `kern.meizu.audio_route` (RW route FSM status / override `auto|headphones|speaker|earpiece|call=0|1`) and `kern.meizu.audio_vol` (RW `0..100` / `mute` + dB + `CS43130` reg + `-6 dB` HP cap + `TFA98xx` clamp). |

---

## 2. P7-10 Mandatory Power, Clock & Pinmux Sequencing

Executed in `pro7_audio_power_clocks_enable()` **before** any `MTK_AFE (0x11220000)` or `I2C2 (0x11015000)` access (and strictly bypassed with **0 MMIO** when `meizu_audio=0`):

1. **SCPSYS / SPM `SYS_AUDIO` MTCMOS (`0x10006000`):**
   - Write `SPM_POWERON_CONFIG_EN (+0x0000) = 0x0B160001`.
   - Set `PWR_ON (BIT(2))` in `SPM_AUDIO_PWR_CON (+0x0314 = 0x10006314)` -> poll `SPM_PWR_STATUS (+0x0180) & BIT(24)`.
   - Set `PWR_ON_2ND (BIT(3))` -> poll `SPM_PWR_STATUS_2ND (+0x0184) & BIT(24)`.
   - Clear `CLK_DIS (BIT(4))`, clear `ISO (BIT(1))`, set `RST_B (BIT(0))`, clear `AUDIO_SRAM_PDN (0xF<<8)` -> poll `AUDIO_SRAM_PDN_ACK (0xF<<12) == 0`.
2. **INFRACFG_AO Clock Gates (`0x10001000`):**
   - Ungate `INFRA_SW_CG_1_CLR (+0x008C) = BIT(25)` (`AUDIO_CG`), verify `STA (+0x0094) & BIT(25) == 0`.
   - Ungate `INFRA_SW_CG_2_CLR (+0x00A8) = BIT(4) | BIT(23) | BIT(24)` (`AUDIO_26M_BCLK` + `I2C2_ARB` + `I2C2_IMM`), verify `STA (+0x00AC)` clears.
3. **GPIO Pinmux Guard (`0x10005000`):**
   - `GPIO11` is forced/verified as **mode 0 input (`CS43130_IRQ` EINT11)**; `pro7_audio_gpio_set_mode_safe()` explicitly **rejects** any attempt to configure `GPIO11` as mode 3 (`I2S1_MCK`), because PRO 7 `CS43130` clocks from its own 26 MHz XTAL + internal PLL.
   - `GPIO0` = mode 0 input (`ACCDET` EINT0 active-low jack detect); `GPIO18/19/20` = mode 6 (`I2S1_BCK/LRCK/DO`).

---

## 3. Automatic Audio Routing Table & Safety Ceilings

| Route Enum | Trigger Condition (Auto FSM) | AFE Crossbar & DAI | Codec / Amp | Volume & Peak Safety Ceiling | Mic (`UL1` / `/dev/hakios-mic`) |
|---|---|---|---|---|---|
| `PRO7_AUDIO_ROUTE_OFF` (`0`) | `meizu_audio=0` (default) or quiesced | None (**0 MMIO**) | None (**0 I2C**) | Muted | Off |
| `PRO7_AUDIO_ROUTE_HEADPHONES_HIFI` (`1`) | 3.5 mm jack inserted (`ACCDET` GPIO0 low or `CS43130` `HP_STATUS`, 3-tick / 30 ms debounce) with `meizu_hifi_dac=1` | `DL1 (I05/I06) -> O28/O29 -> I2S1_DAC_2` (`AFE_I2S_CON1[16]=0`, 32-bit slot, `CONN_24BIT`) | `CS43130` (`I2C2 0x30`, 0 B FW) | Perceptual log curve `0..100 -> 0xFF, 0xC0 (-96.0 dB)..0x00 (0.0 dB)`; **initial `-6.0 dB` (`0x0C`) headphone load-impedance cap** re-armed on every fresh plug-in until user explicitly turns volume up | Active (or F37 paused if in voice call) |
| `PRO7_AUDIO_ROUTE_SPEAKER` (`2`) | No jack, not in voice call, **`meizu_audio=2`** only (strictly blocked when `meizu_audio<=1`) | `DL1 (I05/I06) -> O00/O01 -> I2S3` (`AFE_I2S_CON3`) | `TFA98xx` (`I2C2 0x34`) | **Hard-clamped `<= -18.0 dB`** (`below_eighths >= 144`) AND **`-6.0 dBFS` digital peak limiter** (`±0x00400000` in 32-bit slot) | Active |
| `PRO7_AUDIO_ROUTE_EARPIECE_CALL` (`3`) | Active voice call (`in_voice_call=true`, no jack) or safe `meizu_audio=1` fallback without Hi-Fi DAC | `DL1 (I05/I06) -> O03/O04 -> ADDA DL SRC2 + I2S1_DAC` (`AFE_I2S_CON1[16]=1`) | Handset Earpiece | `-4.1 dBFS` digital ceiling (`±0x00500000`) | **F37 Mic-Share Pause** (`mic_paused_for_call=true`, VUL stopped, `/dev/hakios-mic` returns `0` non-blockingly until call ends) |

### Anti-Pop & Underrun Guarantees
- **Soft 8 ms fade-in / fade-out ramp** (`pro7_audio_ramp_t`, integer Q15 `0..32768`, zero float): `353` frames @ 44.1 kHz, `384` frames @ 48 kHz, `768` frames @ 96 kHz — applied on start, stop/mute, underrun recovery, and every route transition.
- **Underrun zero-fill:** Any missing DMA frames are overwritten with exact `0` silence (zero stale DMA replay, zero buzz/pop), and the ramp re-arms at `0` so audio resumption smoothly fades back in over 8 ms.

---

## 4. Verification Results (`build` VM Ephemeral Sandbox)

All verification commands executed inside `TD=$(mktemp -d /mnt/rb3/hakios-spill/p7w3_07.XXXXXX)` with `trap "rm -rf $TD" EXIT` (zero live tree mutations, zero binaries left in workspace):

| Gate | Toolchain / Flags | Result |
|---|---|---|
| **1. Host GCC ASan + UBSan** | `gcc -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1` (`setarch $(uname -m) -R`) | **PASS — `2,081 / 2,081` assertions (0 failures, 0 warnings)** |
| **2. Host Clang ASan + UBSan** | `clang -std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -O1` (`setarch $(uname -m) -R`) | **PASS — `2,081 / 2,081` assertions (0 failures, 0 warnings)** |
| **3. Real `xnu-clang` Mach-O Build** | `/mnt/rb3/hakios-spill/f11-xnudeps/host/bin/xnu-clang` + `i16-f12` `bsd/DEVELOPMENT/.CFLAGS` (`+pan` stripped) + `-mcpu=cortex-a53 -mno-outline-atomics -Wall -Wextra -Werror` | **PASS — `Mach-O 64-bit arm64 object`, `172,840` bytes, 0 warnings, 0 errors** |
| **4. ARMv8.0 Cortex-A53 Disasm Audit** | `llvm-objdump -d` + `llvm-objdump -r` + `llvm-nm` on `mtk_pro7_audio_hal_bridge.o` | **`3,976` insns, `PAN = 0`, `LSE = 0`, `FP = 0`, `ARMv8.0 LDAR/STLR = 9`, `clock_delay_usec = 0` (`_delay` used), `_sysctl__kern_meizu_children` + `audio_route` + `audio_vol` verified** |

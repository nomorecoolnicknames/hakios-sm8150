# Meizu PRO 7 (`pro7s` / `M1792L` / `MT6757CD`) First-Silicon Bring-Up Runbook (Day 1 -> Day 10)

**Target Device:** Meizu PRO 7 Standard (`79BHADRMNYDS8`, `MT6757CD`, 4 GiB LPDDR4X, 64 GiB eMMC 5.1, `MT6355` + `RT5081`, 32 MiB `boot` partition)
**Golden Rule:** **One variable per run.** Every subsystem is gated behind its own boot-arg (default `0`). Never flash anything until the exact image has passed a RAM-only `fastboot boot` probe AND fresh backups exist.

> [!CAUTION]
> **Hard Safety Rules (No Exceptions):**
> 1. **Days 1–3 are 100% RAM-only (`fastboot boot`)** — zero writes to eMMC `boot`, `preloader`, `lk`, `nvram`, `tee1/2`, `seccfg`, or `proinfo`.
> 2. **PMIC write lockout stays OFF (`meizu_pwrap_write=0`)** until explicitly approved; Day-1..10 rely on LK rails + read-only PWRAP.
> 3. **Battery >= 50%** before starting each session; keep a reliable USB-C data cable attached.
> 4. **If a run hangs > 45 s:** hold Power 10–12 s to reboot into stock Android (or Recovery) and dump `/sys/fs/pstore/console-ramoops-0` (`0x4445F000`) + `pmsg-ramoops-0` (`0x444E0000`) BEFORE retrying!

---

## Pre-Flight Checklist (Day 0 — Before Touching the Phone)

- [ ] Confirm fresh backups exist and hashes match on `n8n` (`/srv/forge/android/pro7s-stock-dump-20261130/partitions/`): `boot.img` (32 MiB, SHA-256 verified), `lk`, `tee1/2`, `nvram`, `nvdata`, `nvcfg`, `proinfo`, `protect1/2`, `seccfg`.
- [ ] Pre-flight Wave-1 driver clock patches from [PRO7_CLKS_PINS_AUDIT.md](file:///home/vlad/brawl2/meizu-pro7-work/p7_10_pro7_clks_pins_runbook/PRO7_CLKS_PINS_AUDIT.md) applied before enabling the corresponding day's boot-arg:
  - Day 4 (`SSUSB`): ungate `INFRA_SW_CG_2[1]` (`SSUSB_TOP_CG`) before `0x11280700`.
  - Day 5 (`I2C`/`Touch`): ungate `INFRA_SW_CG_{0,1,2}` using the **real logical->HW map** (especially `I2C4` -> `SW_CG_2[20|19]`).
  - Day 7 (`Audio`): power `SYS_AUDIO (0x10006314)` + ungate `INFRA_SW_CG_1[25]` (`AUDIO_CG`).
  - Day 9 (`CONSYS`): power `SYS_CONN (0x1000632C)` + clear `TOPAXI[13|14]` + ungate `BTIF` & `AP_DMA`.
  - Day 10 (`Camera`): power `SYS_ISP (0x10006308)` & `SYS_CAM (0x10006344)` + clear `CAMSYS_CG_CLR (0x1FC1)`.
- [ ] Pack M1/M2 images with `chainboot_meizu_v2.py --target pro7` and confirm `VERIFY OK` and total size `<= 33,554,432 B` (`32 MiB`).

---

## Day 1 — M0/M1 Loader Alive (RAM-Only `fastboot boot`, Zero XNU)

| Step | Change / Image | Command / Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 1.1 | `pro7_m1.img` (default Android safe, no `XNUP`) | `fastboot boot pro7_m1.img` | Phone hands off cleanly into **stock Android**; `dmesg`/UART0 shows `meizu_mtkloader` banner & clean FDT parse + `pstore` intact. | Hold Power 10 s -> stock boot. Compare `console-ramoops-0`. |
| 1.2 | `pro7_m1_ramboot.img` (`-DMEIZU_FORCE_XNU_RAMBOOT=1`, no XNUP) | `fastboot boot pro7_m1_ramboot.img` | Loader cleanly prints no-XNUP fallback -> **warm return / Android boot**, `TOPRGU` disarmed. | Check `ram_console` + `pstore` `MARKER_PA` (`0x80000000`). |

## Day 2 — XNU-8796 Early Boot (1 Core, Polled UART0 + `pstore` Log Rescue)

| Step | Variable Added | Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 2.1 | Single-core XNU + `TOPRGU` disarm + `EOImode` clear | `meizu_mtk=1 mtk_wdt_dis=1 mtk_eoimode_fix=1 mtk_sysirq=1 mtk_uart=1 cpus=1 loader_return_after=30` | Clean 0-PAN boot (`__ARM_PAN_AVAILABLE__=0`), 13 MHz timer ticks match wall clock, `meizu_mtkloader` rescues log on warm return after 30 s into `pmsg-ramoops-0` / UART0! | If hang before `loader_return`, check `NXRN` log rescue in stock Android after reboot. |
| 2.2 | Add `PSCI` SMP (all 8 Cortex-A53 cores, dual cluster) | *(2.1)* + remove `cpus=1` (keep `mtk_psci_smc32=0` first; flip to `=1` only if `0xC4000003` fails) | All 8 CPUs (`0x000..0x003`, `0x100..0x103`, watcher excluded if configured) online without RCU/scheduler stall. | Revert to `cpus=1`; test `mtk_psci_smc32=1`. |

## Day 3 — `MSDC0` eMMC Read-Only + Volatile RAM-COW Overlay

| Step | Variable Added | Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 3.1 | Read-only GPT + eMMC probe | *(2.2)* + `meizu_emmc=1 meizu_emmc_ro=1 meizu_emmc_rw=0` | `MSDC0` reads PMBR + GPT CRC32 cleanly; lists `xnusys` / `userdata`; **0 hardware writes**; `SW_CG_1[2]` verified `0`. | If timeout, check `SW_CG_1[2]` (`MSDC0_CG`) and ensure LK bits in `MSDC_CFG`/`SDC_CFG` were untouched. |
| 3.2 | Mount APFS root via RAM-COW (64 MiB DRAM overlay) | *(3.1)* + `meizu_emmc_cow_mb=64` | Userspace `launchd` starts from APFS; writes go strictly to DRAM overlay; stock Android unchanged on reboot. | Fall back to ramdisk-only root. |

## Day 4 — `SSUSB MTU3` High-Speed USBNet (`en2` `10.11.0.2/24` + USBMux)

| Step | Variable Added | Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 4.1 | Read-only `HW_ID` probe (ungates `SW_CG_2[1]`) | *(3.2)* + `meizu_usb=1 meizu_usb_readonly=1` | Reads valid `U3D_SSUSB_HW_ID` (`0x112807A0`); **0 writes** to MAC. | If `0x00000000`/hang -> `SW_CG_2[1]` (`SSUSB_TOP_CG`) still gated! |
| 4.2 | Active Polled-PIO ECM + USBMux | *(3.2)* + `meizu_usb=1` *(remove `meizu_usb_readonly`)* | Host enumerates `05ac:12a8`; `ping 10.11.0.2` < 2 ms; SSH/log stream over TCP `5140`/`5141`/`5143` works! | Revert to `meizu_usb_readonly=1`. |

## Day 5 — `I2C` + `PWRAP` Read-Only + `mBack` Home + Main/Rear Touch

| Step | Variable Added | Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 5.1 | Read-only `PWRAP` + `MT6355` `HWCID` + physical `mBack` & Volume keys | *(4.2)* + `meizu_keys=1 meizu_pwrap_write=0` | `MT6355` `HWCID` reads cleanly; pressing `mBack` fires `HAKIOS_BUTTON_HOME` (0 TEE!); Vol-/+ match `KP_MEM1` bits 0/1. | Confirm `WACS2` offsets `0x98..0xA8` & `write_denied_count == 0` for non-AUXADC regs. |
| 5.2 | `I2C3` `BQ27532` fuel gauge + `I2C0` `DRV2604` probe *(ungate `SW_CG_2[7]` & `SW_CG_0[11]`!)* | *(5.1)* + `meizu_batt=1` *(then separate run: `+ meizu_haptic=1`)* | Real battery voltage/SOC/temp reported to `redwood_battery_report()`; optional crisp LRA0825 click on `mBack`. | Verify `SW_CG_2[7]` = 0 and `reg=0x11011000` (NOT `0x1100F000`!). |
| 5.3 | `I2C4` ST FTS main touch + FT6336GU rear touch *(ungate `SW_CG_2[20\|19]`!)* | *(5.2)* + `meizu_touch=1` | ST FTS (`0x49`) returns ID `0x3980` and drives `hakios_touch_post()`; FT6336GU (`0x38`) drives `/dev/meizu-rear-touch`. | If NACK/hang -> check `I2C5_IMM`+`I2C5_ARB` (bits 20,19) and `GPIO84`/`GPIO107` reset! |

## Day 6 — Main Command-Mode AMOLED (`DSI0`) + Rear 1.91" AMOLED (`RM67162` / `DSI1`)

| Step | Variable Added | Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 6.1 | Main `OVL0 -> RDMA0 -> DSI0` (CMD mode + `AEN=0` + `DSI_START`) | *(5.3)* + `meizu_fb=1 meizu_fb_flip=1` | Crisp 1080x1920 SpringBoard at 60 Hz (stride `4352` B), zero black-screen alpha bug, clean `RDMA0` W0C VSYNC IRQ. | If frozen frame -> confirm `0x002C3909` CMDQ + `MUTEX0_EN=1` + `DSI0_START` `0->1`. |
| 6.2 | Main DCS `0x51` brightness | *(6.1)* + `meizu_backlight=1` | Smooth brightness slider on `d53g_fhd_dsi_cmd_sec`. | Disable `meizu_backlight=0`. |
| 6.3 | Rear `1.91"` AMOLED (`240x536` `RM67162` on `DSI1`, **zero PMIC/reset writes**) | *(6.2)* + `meizu_rear_amoled=1` | `/dev/meizu-rear-fb` renders StandBy clock & Dynamic Island pill; DCS `0x51` clamped `10..255`. | Confirm `MT6355` `VMIPI` (`0x1730[0]=1`) was left ON by LK; do **not** write `0x1A5C` without explicit flag. |

## Day 7 — `MTK_AFE` + `CS43130` Hi-Fi DAC (`I2C2 0x30`, Zero Firmware)

| Step | Variable Added | Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 7.1 | Power `SYS_AUDIO (0x314)` + `SW_CG_1[25]` + `I2C2` probe `CS43130` | *(6.3)* + `meizu_audio=1 meizu_hifi_dac=1` | `CS43130` returns `DEVID = 0x43130`; pop-free 3.5 mm headphone playback via `HakiosAudio` CoreAudio HAL; `GPIO18..20` = mode 6 (`I2S1`). | Keep `meizu_audio=2` (`TFA98xx` SmartPA) OFF until headphones verified clean; verify `GPIO11` stays EINT11 (not `I2S1_MCK`). |
| 7.2 | Optional loudspeaker `TFA98xx` (`0x34`) no-DSP bypass | *(7.1)* + `meizu_audio=2` | Quiet, undistorted speaker test (clamped `<= -18 dB` ceiling). | Immediately revert to `meizu_audio=1` on any distortion/pop. |

## Day 8 — `Mali-T880 MP2` (`0x13040000`) + Mesa 25.0.7 Panfrost Midgard Metal

| Step | Variable Added | Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 8.1 | Power `MFG_ASYNC -> MFG -> TOPAXI -> CORE0/1 -> BG3D` + read `GPU_ID` | *(7.1)* + `meizu_mali=1 meizu_mali_sync=1` | Reads **`GPU_ID = 0x0880 r1p0`**; `SHADER_PRESENT = 0x3`; all 4 domains stay powered cleanly; `ARM_MALI_LPAE` 4-level MMU flushes cleanly! | If hang -> confirm `vgpu`/`vsram_gpu` enabled by LK & `CLK_CFG_1[25:24]=3` (`UPDATE=0x04` bit 7). |
| 8.2 | Enable Panfrost Midgard v5 Metal SpringBoard | *(8.1)* + Panfrost userspace (`meizu_mali_sync=1` mandatory!) | Hardware-accelerated SpringBoard animations, zero tearing, zero GPU MMU/job faults. | Fall back to software compositor (`meizu_mali=0`). |

## Day 9 — `CONSYS_6757` (`BTIF` / `WMT` Bluetooth + AHB HIF Wi-Fi Probe)

| Step | Variable Added | Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 9.1 | Read-only `BTIF_LSR` + `CONSYS` chip ID probe *(after `SYS_CONN` + `TOPAXI[13\|14]` + `BTIF`/`AP_DMA` CG)* | *(8.2)* + `meizu_connsys_bt=1` | Non-zero `CONSYS_CHIP_ID` (`0x18070008`), clean `BTIF_LSR`, **0 writes**. | Verify `SW_CG_0[31]` + `SW_CG_1[18]` cleared before read. |
| 9.2 | Active WMT/BT-H4 (`bluetoothd`) | *(9.1)* + `meizu_connsys_bt=2` | `WMT HWVER` + 6-command HCI probe pass over STP ARC-16 (`0xA001`). | Revert to `meizu_connsys_bt=0`. |
| 9.3 | Read-only Wi-Fi AHB HIF probe (`MCR_WCIR 0x180F0000`) | *(9.2)* + `meizu_connsys_wifi=1` | Reads valid `MCR_WCIR` chip ID; confirms transport prerequisite for future `wlan/gen2` AHB driver (note: `redwood_mtkwifi.c` WPDMA is incompatible). | Keep `meizu_connsys_wifi=0`. |

## Day 10 — `SENINF`/`CAMSV` Dual `IMX386` + `S5K3P8SP` Camera & Flash Watchdog

| Step | Variable Added | Boot-Args | Success Criteria | Abort / Rollback |
| --- | --- | --- | --- | --- |
| 10.1 | Power `SYS_ISP` & `SYS_CAM` + `CAMSYS_CG_CLR (0x1FC1)` + probe `IMX386 RGB` (`I2C4 0x1A`) & `S5K3P8SP` (`I2C0 0x2D`) | *(9.2)* + `meizu_cam=1 meizu_cam_buf=<PA>` | `IMX386` ID `0x0386` (RGGB) & `S5K3P8SP` ID `0x3108` (`GPIO85=0`); `CAMSV` delivers RAW10 frames (`RWFRAME1`) into `/dev/hakios-camera` -> `camera_isp.c` -> Rear AMOLED selfie viewfinder! | If bus hang -> confirm `SYS_CAM` `PWR_STATUS[27]=1` and `CAMSYS_CG_STA & 0x1FC1 == 0`. |
| 10.2 | Enable `RT5081` torch/flash watchdog (`<= 3000 ms` hard ceiling) | *(10.1)* + `meizu_torch=1` | `/dev/hakios-torch` toggles LED cleanly and auto-shuts off at `<= 3.0 s` (hardware `FLEDSTRBCTRL <= 2432 ms`). | Immediately revert to `meizu_torch=0` if current/thermal abnormal. |

---

## Flash Promotion Gate (Only After Vlad's Explicit Approval)

Only after a build passes RAM-only `fastboot boot` cleanly through the target milestone:
1. Verify fresh backup hashes of `boot` (`mmcblk0p26`).
2. Confirm `chainboot_meizu_v2.py --target pro7` default build keeps **Android-safe default** (`MEIZU_FORCE_XNU_RAMBOOT=0`) and passes `VERIFY OK` (`<= 32 MiB`).
3. Flash `boot` ONLY with Vlad's explicit go-ahead; verify stock Android boot still works via default boot path before enabling one-shot `pmsg` trigger (`"DARWIN-REDWOOD:BOOT-XNU"`).

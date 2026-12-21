# Порт HakiOS / iOS 16.5 (XNU-8796) на Meizu — Итоги волны 12 параллельных Gemini-субагентов (`MZ01..MZ12`), сборка ARMv8.0-A XNU-8796 + QEMU Cortex-A53/A72 PASS + реальные `boot.img` v0

- **Дата:** 2026-12-21
- **Целевые платформы:** **Meizu PRO 7 Standard (`pro7s` / `M1792L`, `MT6757CD`, 8×A53, Mali-T880 MP2, задний 1.91" AMOLED `RM67162`, ЦАП `CS43130`)**, **Meizu MX6 (`m95` / `M685`, `MT6797`, 2×A72+8×A53, Mali-T880 MP4)** и инженерный план для **Meizu 16th (`M1882`, `SDM845`, Adreno 630)**.
- **Архитектура:** Строго на базе рабочего upstream-порта HakiOS MediaTek (`remotes/upstream/mtk` — `Infinix Hot 20 / MT6768`: `mtkloader`, `redwood_emmc.c`, `redwood_mali.c`, `RedwoodMali.cpp`, `tools/mesa/{panfrost-darwin,air-panfrost}.patch`, `redwood_connsys.c`, `redwood_mtkbt_skel.c`, `redwood_mtkcam.c`, `redwood_mtkbatt.c`, `redwood_mtkkeys.c`, `loader_return.c`) + переиспользование нашего iOS 16.5 userland от `vayu` (`f45`).
- **Ограничения соблюдены:** 100% Gemini (`0` Codex), `0` DualSense/gamepad-кода, `0` секретов/серийников/вендорных блобов в git, все записи в железо строго за opt-in boot-аргументами (`default=0`), `0` записей во флеш телефонов.

---

## 1. Главные прорывы и живые доказательства (сборка + QEMU 9.2 + реальная упаковка)

### 1.1 Первое реальное слинкованное ARMv8.0-A ядро XNU-8796 (`mach.development.meizu_armv80`) — **QEMU `-cpu cortex-a53` & `-cpu cortex-a72` PASS!**
- Собрано из изолированной копии XNU-8796 (`i16-f12/tree`) с патчером `MZ02` (`MEIZU_MTK_ARMV80=1`, `__ARM_PAN_AVAILABLE__=0`, снят `+pan`, `-mcpu=cortex-a53`, `GICv3 EOImode=0`, 2-банк `mtk_sysirq`, `TOPRGU` WDT, `MTK_UART`, `PSCI` 64→32):
  - **Размер:** `19 077 688 B` (`7 446 990 B` в `gzip -9`), SHA-256 `69c31d92d371ad5898a98e05a0e59ef06b8f76424e2c518d276ad03cd21a1b8b`.
  - **Полный дизассемблер (`llvm-objdump -d`):** **`2 756 024` инструкций → `0` PAN-инструкций (`msr/mrs pan`), `0` реальных LSE-инструкций!**
  - **Живая эмуляция в QEMU 9.2 (`qemu-system-aarch64`):**
    - **`-cpu cortex-a53` (PRO 7 ARMv8.0-A, без PAN/LSE/16K/PAC):** **`PASS`** — прошёл всю инициализацию Darwin `22.5.0`, `BSD root: md0`, `execve` и вывел **`Hello from user space on Darwin!`** с первой попытки!
    - **`-cpu cortex-a72` (MX6 big cores ARMv8.0-A):** **`PASS`** — дошёл до **`Hello from user space on Darwin!`** с первой попытки!

### 1.2 Аудит 156 реальных iOS 16.5 userland-бинарников (`MZ12`) — **`0` ловушек ARMv8.1+/v8.2+!**
- Два независимых сканера (`llvm-objdump -d` на 152 бинарниках + чистый Python-декодер `build_meizu_ios16_rootfs.py` на 156 бинарниках: `init`, `sweetd`, `libOSMesa.8.dylib` `14.8 МБ`, `libhakios*.dylib`, `HakiosMetal`, `vayu_lockdown_bridge`, `libhakios.ruca.dylib`, `vayu_biod`, `apphangd`, `ctshimd`, `net_test`) подтвердили **`0` ловушек `FEAT_LSE`/`FEAT_PAN`/`FEAT_PAuth`/`FEAT_FP16`** (только `25` безопасных NOP-хинтов `XPACLRI`). Весь наш iOS 16.5 userland готов к запуску на Cortex-A53/A72 без `SIGILL`!

### 1.3 Четыре реальных упакованных и round-trip проверенных `boot.img` v0 поверх стоковых `boot.img` PRO 7 и MX6
Собраны с `meizu_mtkloader` v2 (`25.4 КБ`, `0` SIMD/FP, синхронизирован двойной MTK `ramoops` `cprz=0x4445f000`/`0x444bf000` + `mprz=0x444e0000`) и реальным `mach.development.meizu_armv80` (лежат на `n8n:/srv/forge/android/meizu-ios-images/`, RAM-boot образы зеркалированы на `gunwest:~/vayu-claude/part4/meizu-ios/`):

| Образ (`boot.img` v0) | Назначение | Размер / Лимит | Запас | Стоковый DTB (verbatim) | SHA-256 |
|---|---|---|---|---|---|
| `pro7s-m1-xnu-hello-boot.img` | PRO 7: безопасный default-Android (`DARWIN-REDWOOD:BOOT-XNU`) + реальный XNU-8796 | `17 997 824 / 33 554 432 B` | **`+14.84 MiB`** | `114 094 B` (`024c5768…`) | `12c39a75cd747a2a…` |
| `pro7s-m1-xnu-hello-ramboot.img` | PRO 7: одноразовый RAM-only `fastboot boot` (`MEIZU_FORCE_XNU_RAMBOOT=1`) | `17 997 824 / 33 554 432 B` | **`+14.84 MiB`** | `114 094 B` (`024c5768…`) | `3e9ea19ba446a0c4…` |
| `mx6-m0-diag-boot.img` | MX6: M0 диагностика `mtkloader` + полный сток Android + `ramoops` | `10 594 304 / 16 777 216 B` | **`+5.90 MiB`** | `101 820 B` (`fdb55490…`) | `26d5cd825adba21d…` |
| `mx6-m1-xnu-hello-ramboot.img` | MX6: одноразовый RAM-only `fastboot boot` с реальным XNU-8796 (`<= 16 MiB`!) | `7 567 360 / 16 777 216 B` | **`+8.78 MiB`** | `101 820 B` (`fdb55490…`) | `9230dde3c56f3768…` |

---

## 2. Сводка по всем 12 воркерам (`MZ01..MZ12` — 12/12 PASS, 0 FAIL)

| ID | Подсистема | Ключевые реальные находки и результат | Верификация | Каталог |
|---|---|---|---|---|
| **`MZ01`** | Сверка DTB/MMIO PRO 7 & MX6 | `0` `UNVERIFIED` констант; пойманы 5 ловушек: `DISP_OVL0=0x1400b000` (не `0x14007000`), двойной `ramoops` (`cprz=0x4445f000`/`0x444bf000`), `GICR=0x19200000` MX6, `/arm-io` с `0x0c000000` PRO 7, лимит `boot` `32`/`16 MiB` | `gcc -fsyntax-only -Werror` PRO 7 + MX6 PASS | [mz01_hw_truth](file:///home/vlad/brawl2/meizu-ios-work/mz01_hw_truth/REPORT.md) |
| **`MZ02`** | Ядро XNU-8796 ARMv8.0-A | `__ARM_PAN_AVAILABLE__=0`, `-pan`, 10 ядер / 3 кластера MX6, `GICv3 EOImode=0` + 2-банк `sysirq`, `TOPRGU`, `MTK_UART`, `PSCI` 64→32, `loader_return`; 2-pass idempotent патчер (`9/9` SHA-256) | **`6 196`** ASan/UBSan PASS (GCC+Clang) + **полная линковка 19 МБ ядра + QEMU A53/A72 PASS** | [mz02_xnu_armv80_core](file:///home/vlad/brawl2/meizu-ios-work/mz02_xnu_armv80_core/REPORT.md) |
| **`MZ03`** | Полный `mtkloader` v2 + `chainboot_meizu_v2.py` | Apple DT serializer, Mach-O64 relocator, `DARWIN-REDWOOD:BOOT-XNU` + `NXRN`/`NXDN` rescue, Command-Mode `DSI0` flush, `MSDC_TEST` GPT, двойной `ramoops` | **`24/24`** GCC+Clang ASan/UBSan PASS + AArch64 `25.4 КБ` (`0` SIMD) + **4/4 реальных `boot.img` VERIFY OK** | [mz03_mtkloader_xnu](file:///home/vlad/brawl2/meizu-ios-work/mz03_mtkloader_xnu/REPORT.md) |
| **`MZ04`** | Дисплей `OVL0`/`DSI0` + **Задний 1.91" AMOLED `RM67162`** | Точные базы `DSI0`/`DSI1`/`MM_MUTEX` (с перепутанными `SOF`/`MOD0` на MT6757), Command-Mode RAMWR+TE, `RDMA0` W0C VSYNC, `/dev/meizu-rear-fb` (`OVL1→RDMA1→DSI1`, 19-шаговый init `RM67162`), StandBy/Dynamic Island/NV12 селфи + pixel-shift | **`149/149`** GCC+Clang ASan/UBSan PASS + AArch64 `-DKERNEL` PASS | [mz04_display_rear_amoled](file:///home/vlad/brawl2/meizu-ios-work/mz04_display_rear_amoled/REPORT.md) |
| **`MZ05`** | USB-гаджет `MTU3` + `MUSB` → `vayu_usbnet` | Доказано: **ОБА** (PRO 7 и MX6) используют `SSUSB/MTU3 @ 0x11270000` (идентичные CSR, SPI 72 / 127), исправлен `U3D_RX1CSR0=+0x210`, software TRB→PIO мост в `vayu_usbnet_{ecm,mux}` (**0 строк правок** в `ecm`/`mux`!) | **`7/7`** GCC+Clang ASan/UBSan PASS + AArch64 `-DKERNEL` PASS | [mz05_usb_mtu3_musb](file:///home/vlad/brawl2/meizu-ios-work/mz05_usb_mtu3_musb/REPORT.md) |
| **`MZ06`** | eMMC 5.1 `MSDC0` + GPT + RAM-COW | Адаптация `redwood_emmc.c`, пойман баг `RESP_R1B=7<<7` (против `6<<7` в upstream!), 32-бит DMA cap на MT6797 vs 36-бит на MT6757, жёсткий запрет записи в системные разделы Android, RO+RAM-COW по умолчанию | **`7/7`** GCC+Clang ASan/UBSan PASS + **реальный XNU-8796 Mach-O `mtk_meizu_emmc.o`** (`33.5 КБ`) | [mz06_emmc_msdc](file:///home/vlad/brawl2/meizu-ios-work/mz06_emmc_msdc/REPORT.md) |
| **`MZ07`** | `mt65xx_i2c` + Тач + **`mBack` Home** + `PWRAP` батарея | `ST FTS` (`4-0049`), задний `FocalTech` (`4-0038`), `FT8716`, `mBack`→`HAKIOS_BUTTON_HOME` через PMIC `HOMEKEY` (0 TEE!), `DRV2604` вибро, `MT6355`/`MT6351` PWRAP V1 (`0x98..0xA8`, RO по умолчанию!), поймана перестановка `I2C3`/`I2C5` в DTB PRO 7 | **`494/494`** GCC+Clang ASan/UBSan PASS + `3/3` AArch64 `-DKERNEL` PASS | [mz07_i2c_touch_mback_pwrap](file:///home/vlad/brawl2/meizu-ios-work/mz07_i2c_touch_mback_pwrap/REPORT.md) |
| **`MZ08`** | Аудио `MTK_AFE` + **Hi-Fi ЦАП `CS43130`** + `TFA98xx` | 0 байт ADSP-прошивки! `MTK_AFE` (`0x11220000`) DL1/UL1 DMA ring + zero-FW `CS43130` (`2-0030`, ID `0x43130`, pop-free ramp) + `TFA98xx` (`2-0034`) + `MT6351` → прямо в `HakiosAudio` CoreAudio HAL | **`361/361`** GCC+Clang ASan/UBSan PASS + AArch64 GCC & Clang `-DKERNEL` PASS | [mz08_audio_afe_cs43130](file:///home/vlad/brawl2/meizu-ios-work/mz08_audio_afe_cs43130/REPORT.md) |
| **`MZ09`** | **ARM Mali-T880 Midgard v5** + Panfrost Metal | Адаптация `redwood_mali.c` + `panfrost-darwin.patch`: исправлен `GPU_PROD_ID=0x0880`, точные `SCPSYS` последовательности PRO 7 (`MP2`) и MX6 (`MP4`), 4-уровневый `ARM_MALI_LPAE` (`ENTRY_IS_ATE=0x1`), `rwm_async=0 rwm_finish=1` | **`8/8`** GCC+Clang ASan/UBSan PASS + **реальный Darwin `xnu-clang` Mach-O** + **`patch --dry-run` на Mesa 25.0.7 PASS** | [mz09_mali_t880_panfrost](file:///home/vlad/brawl2/meizu-ios-work/mz09_mali_t880_panfrost/REPORT.md) |
| **`MZ10`** | Камера `SENINF`/`CAMSV` + **Dual `IMX386`** + Вспышка | Различия `SMI_LARB2` (PRO 7 per-port `0x380` vs MX6 `0xFC0`), `IMX386` RGB+Mono (`GPIO85`), `S5K3P8SP`, `OV5695`, `RT5081`/`LM3644` с жёстким `<= 3000 ms` авто-выключением → в NEON `camera_isp.c` | **`1 722/1 722`** GCC+Clang ASan/UBSan PASS + **реальные XNU-8796 Mach-O `mtk_meizu_camera.o` + `mtk_meizu_torch.o`** | [mz10_camera_seninf_imx386](file:///home/vlad/brawl2/meizu-ios-work/mz10_camera_seninf_imx386/REPORT.md) |
| **`MZ11`** | Модем `CCCI`/`CLDMA` + Connsys `BTIF`/`STP`/`WMT` | ECCCI каналы (`CONTROL=0/1`, `UART2=10/12`, `FS=14/15`, `CCMNI1=20/22`), `CLDMA` отличия PRO 7 vs MX6, RO `ccci_fsd` NVRAM RPC с защитой от `../`, `BTIF/STP/WMT` Bluetooth HCI-H4 (`>85%` переиспользования `redwood_mtkbt_skel.c`) + разбор AHB Wi-Fi `0x180F0000` | **`376/376`** GCC+Clang ASan/UBSan PASS + **реальные XNU-8796 Mach-O `mtk_meizu_ccci.o` + `mtk_meizu_btif_connsys.o`** | [mz11_modem_ccci_connsys](file:///home/vlad/brawl2/meizu-ios-work/mz11_modem_ccci_connsys/REPORT.md) |
| **`MZ12`** | Аудит ARMv8.0-A iOS 16.5 + план **Meizu 16th (`SDM845`)** | 156 реальных userland-бинарников = `0` ловушек ARMv8.1+; `build_meizu_ios16_rootfs.py` с бюджетом `32`/`16 MiB` (`Day-1 = 21.56 MiB`); честный разбор анлока `M1882` и `vayu`→`SDM845` дельты | **`10/10`** Python + real `mkapfs.py` round-trip PASS | [mz12_armv80_rootfs_and_16th](file:///home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/REPORT.md) |

---

## 3. Команда первого безопасного RAM-теста (когда воткнёшь PRO 7 или MX6 в fastboot)

> **НОЛЬ записей во флеш** — только загрузка в RAM (`fastboot boot`), при перезагрузке телефон вернётся в обычный Android, а лог XNU окажется в `/sys/fs/pstore/console-ramoops-0`:

```bash
# На gunwest (подставить серийный номер нужного Meizu через -s!):
# Meizu PRO 7 Standard (MT6757CD):
fastboot -s <PRO7_SERIAL> boot /home/gun/vayu-claude/part4/meizu-ios/pro7s-m1-xnu-hello-ramboot.img

# Meizu MX6 (MT6797):
fastboot -s <MX6_SERIAL> boot /home/gun/vayu-claude/part4/meizu-ios/mx6-m1-xnu-hello-ramboot.img
```

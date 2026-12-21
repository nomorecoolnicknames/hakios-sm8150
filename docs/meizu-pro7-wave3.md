# Meizu PRO 7 (`M1792L` / `pro7s`, `MT6757CD`) — Волна 3 (`P7W3-01..P7W3-10`): Единое 31-модульное ядро XNU-8796 с реальным IOKit `RedwoodMali.cpp`, фиксы всех 6 гейтов клоков/MTCMOS, полные мосты iOS 16.5 и оптимизация под 8× A53 + 4 ГБ RAM

- **Дата:** 2026-12-21
- **Целевое устройство:** **Meizu PRO 7 Standard (`pro7s` / `M1792L`, `MT6757CD` Helio P25, 8× Cortex-A53 `1.638/2.340 ГГц`, ARMv8.0-A, Mali-T880 MP2 `0x0880`, 4 ГБ LPDDR4X, 64 ГБ eMMC 5.1, `MT6355` + `RT5081`, основной `1080×1920` AMOLED + задний 1.91" `240×536` AMOLED `RM67162`, Hi-Fi ЦАП `CS43130`)**.
- **База:** Строго поверх upstream HakiOS MediaTek (`remotes/upstream/mtk`: `RedwoodMali.cpp`, `RedwoodBluetooth.cpp`, `redwood_apple80211.c`, `redwood_audio.c`, `tools/mesa/`) + Волна 1 ([`reports/meizu-ios-mz-wave.md`](file:///home/vlad/brawl2/reports/meizu-ios-mz-wave.md)) + Волна 2 ([`reports/meizu-pro7-unified.md`](file:///home/vlad/brawl2/reports/meizu-pro7-unified.md)).
- **Гарантии:** 100% Gemini (`0` Codex), `0` записей во флеш телефонов, `0` секретов/бинарников/вендорных DTB в git, строгая периферийная гигиена, все записи в железо строго за независимыми opt-in boot-аргументами (`default=0`).

---

## 1. Главные прорывы Волны 3 (доказано сборками, дизассемблером и QEMU 9.2)

### 1.1 Единое **31-модульное ARMv8.0-A ядро `mach.development.pro7s`** (включая реальный IOKit C++ `RedwoodMali.cpp`!) — **QEMU `-cpu cortex-a53` PASS!**
- Мастер-патчер [`apply_pro7_full_kernel.py`](file:///home/vlad/brawl2/meizu-pro7-work/p7_01_unified_kernel/apply_pro7_full_kernel.py) (**74 цели**, 2-pass idempotent, `--verify-applied` PASS) объединил **30 BSD-драйверов + реальный C++ IOKit `iokit/Kernel/RedwoodMali.cpp`** (`iokit/conf/files`):
  - **Размер:** `19 542 680 B` (`18.64 MiB`), `gzip -9` = `7.4 MiB`, SHA-256 `fc6bc52d771f66db4e9888e1e2fda897913895250dceab365cbdd3bd1662db00`.
  - **Символы IOKit `RedwoodMali` в слинкованном ядре:** **`68`** (`_RedwoodMaliStart`, `RedwoodMaliUserClient::submitJobs`, `createBO`, `surfaceBuffer`, `externalMethod`, `clientMemoryForType`, `flushSubmitSurfaces` — сильные экспорты заместили слабую заглушку!); всего **`320`** символов PRO 7!
  - **Полный дизассемблер (`llvm-objdump -d`):** **`2 841 887` инструкций → `PAN_INSNS = 0`**, `0` реальных LSE.
  - **Живая загрузка в QEMU 9.2 `-cpu cortex-a53`:** **`PASS`** → `Darwin Kernel Version 22.5.0` → `BSD root: md0` → **`Hello from user space on Darwin!`**!

### 1.2 Все 6 нативных iOS 16.5 `arm64` Mach-O утилит/демонов/dylibs (`traps=0, hints=0`) в едином `pro7_root.apfs` (`v4`)
Проверена вся связка из **11 Mach-O бинарников** (`f45` + 6 нативных PRO 7 + `panfrost-midgard-v5/libOSMesa.8.dylib` + `HakiosMetal`) через `build_meizu_ios16_rootfs.py --target pro7s --strict-hints --objdump`: **`traps = 0, safe_hints = 0`**:
- `/redwood/bin/meizu_rear_iosd` (`85 580 B`, `ca92bd0e…`) + `/redwood/lib/libmeizu_rear_inject.dylib` (`71 559 B`, `6bbad2b5…`)
- `/redwood/bin/mtk_at_ctshim_adapter` (`85 330 B`, `7b357f50…`) — мост `/dev/mtk-at` ↔ `ctshimd`/`apphangd` + настройка `pdp_ip0`
- `/redwood/bin/pro7_camera_isp_daemon` (`85 443 B`, `bc9ba064…`) — A53 NEON ARMv8.0-A ISP + Dual-IMX386 RGB+Mono слияние (**`+5.91 dB` SNR**, `NEON == scalar` 100% бит-в-бит под `qemu-aarch64-static`!) + живой видоискатель на задний AMOLED (`0.32 ms`)
- `/redwood/bin/pro7_diag_ctl` (`151 322 B`, `4e689582…`) — бортовая проверка всех 25 подсистем, `RedwoodMali 0x0880`, `libOSMesa.8.dylib`, заднего AMOLED, ЦАП, датчиков, вспышки и `vayu_ruca_scoped=2`
- `/redwood/lib/libpro7_a53_boost.dylib` (`70 964 B`, `0389fae7…`) — ускорение CoreAnimation blur в 4× для Mali-T880 MP2 / 8× A53 (подключён через `/redwood/etc/inject.conf` `kern.exec_inject`, `0` `DYLD_INSERT_LIBRARIES`!)
- **`pro7_root.apfs` (`v4`):** `4 194 304 B` raw / **`236 444 B` `gzip -9`**, SHA-256 `d66cae7846171ac0…`.

### 1.3 Четыре финальных `pro7-unified-v4` `boot.img` v0 поверх стокового `boot.img` (`32 MiB`)
Упакованы и round-trip проверены `chainboot_meizu_v2.py --target pro7` на `n8n:/srv/forge/android/meizu-ios-images/pro7-unified-v4/` (RAM-boot образы + `pro7_xnu_cycle.py` + `pro7_fw_stage_tool.py` зеркалированы на `gunwest:/home/gun/vayu-claude/part4/meizu-ios/pro7-unified-v4/` со 100% совпадением SHA-256):

| Образ (`boot.img` v0) | Содержимое | Размер / `32 MiB` | Запас | Стоковый DTB | SHA-256 |
|---|---|---|---|---|---|
| **`pro7s-v4-selftest-ramboot.img`** | **Boot #1:** read-only Hardware Self-Test → `console-ramoops-0` → сток Android | `10 557 440 B` (`10.07 MiB`) | **`+21.93 MiB`** | `114 094 B` (`024c5768…`) | `8831af46ddc468f5…` |
| **`pro7s-unified-v4-hello-ramboot.img`** | **Boot #2:** **31-модульное `mach.development.pro7s`** (с IOKit `RedwoodMali`) + `hello` | `18 221 056 B` (`17.38 MiB`) | **`+14.62 MiB`** | `114 094 B` (`024c5768…`) | `02ccda0d68e6a278…` |
| **`pro7s-unified-v4-ramboot.img`** | **Stage 2–5 (RAM-only):** **31-модульное ядро** + **`pro7_root.apfs` v4** (все 6 PRO 7 бинарников + `f45` + `inject.conf` + `vayu_ruca_scoped=2`) | `18 458 624 B` (`17.60 MiB`) | **`+14.40 MiB`** | `114 094 B` (`024c5768…`) | `ca0127ed1efa237b…` |
| **`pro7s-unified-v4-boot.img`** | **Безопасный default-Android + `VOL_UP` Boot Menu** (3 с таймаут → ВСЕГДА Android) | `18 458 624 B` (`17.60 MiB`) | **`+14.40 MiB`** | `114 094 B` (`024c5768…`) | `2b895ff33339b269…` |

---

## 2. Сводка по всем 10 воркерам Волны 3 (`P7W3-01..P7W3-10` — 10/10 PASS, 0 FAIL, `46` файлов / `36 035` строк)

| ID | Подсистема | Ключевые реальные находки и результат | Верификация | Отчёт / Код |
|---|---|---|---|---|
| **`P7W3-01`** | Фикс 6 гейтов клоков / SCPSYS MTCMOS / bus-protect | `mtk_pro7_power_clk.c` (`meizu_clks_fix=0|1`, `kern.meizu.clks_status`): точный FSM SCPSYS (`SYS_AUDIO`/`SYS_ISP`/`SYS_CAM`/`SYS_CONN`) + `TOPAXI_PROT` + карта `I2C0..5`→HW CG (`I2C4=SW_CG_2[20\|19]`) + `SSUSB_TOP_CG` + RO-проверка `MMSYS`/`MSDC0` | **`166/166`** GCC+Clang ASan/UBSan + `xnu-clang` (`2 498` инстр., `PAN=0`, `LSE=0`) | [p7w3_01_power_clk_fix](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_01_power_clk_fix/REPORT.md) |
| **`P7W3-02`** | **Реальный IOKit C++ `RedwoodMali.cpp`** (`0x0880`) | Полный порт `RedwoodMali` + `RedwoodMaliUserClient` из `remotes/upstream/mtk` на `i16-f12` (`MiniIOSurface::drawn`, `FlushPoC_DcacheRegion`, все селекторы `redwood_drm.c` `0x09`/`0x40..0x48`/`0x7c..0x7f`, сильный `_RedwoodMaliStart`) | **`6/6`** GCC+Clang ASan/UBSan + `xnu-clang++` (`1 510` инстр., `PAN=0`, `LSE=0`) + **влинкован в `mach.development.pro7s` (`68` символов!)** | [p7w3_02_redwood_mali_iokit](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_02_redwood_mali_iokit/REPORT.md) |
| **`P7W3-03`** | Wi-Fi `MT6625L` → `en0` / `Apple80211` / WPA2-PSK + FW stager | Полный `SIOCGA80211`/`SIOCSA80211` + IEEE 802.11i 4-way EAPOL + `F45-10` уличный fail-CLOSED (`kern.meizu.wifi_sta`) + `pro7_fw_stage_tool.py` (поймано, что сток PRO 7S хранит **`WIFI_RAM_CODE_6755`** → нормализуется в `WIFI_RAM_CODE_6757`, `4/4` SHA-256 на дампе `n8n` PASS!) | **`157/157`** GCC+Clang + **`14/14`** Python + `xnu-clang` (`7 976` инстр., `PAN=0`, `LSE=0`) | [p7w3_03_wifi_en0_bridge](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_03_wifi_en0_bridge/REPORT.md) |
| **`P7W3-04`** | Bluetooth `CONSYS_6757` → `bluetoothd` HCI-H4 + AirDrop BLE | Полный HCI-H4 мультиплексор поверх `STP` + щит `F45-02` против `Missed heart beat` (`0xFCE2`/`0xFD1B`/`0xFD48`) + AirDrop BLE Continuity (`0x004C` + `0xFCE9`/`0xFD54`) + `/dev/meizu-bt` (`selrecord`/`kqueue`) | **`256/256`** GCC+Clang ASan/UBSan + `xnu-clang` (`7 214` инстр., `PAN=0`, `LSE=0`) | [p7w3_04_bt_airdrop_bridge](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_04_bt_airdrop_bridge/REPORT.md) |
| **`P7W3-05`** | Модем `CCCI`/`CCMNI1` → `pdp_ip0` LTE + Звонки + SMS | `mtk_pro7_modem_ios_bridge.c` (`pdp_ip0` `IFT_CELLULAR` `MTU 1410`, `/dev/mtk-at`, `/dev/meizu-voice`, `+ECPI` звонки, GSM-7/UCS-2 SMS PDU) + демон `mtk_at_ctshim_adapter` (`85 КБ`, `traps=0 hints=0`) | **`263/263`** + **`34/34`** GCC+Clang ASan/UBSan + `xnu-clang` ядро (`PAN=0`, `LSE=0`) и userland (`traps=0 hints=0`) | [p7w3_05_modem_calls_lte](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_05_modem_calls_lte/REPORT.md) |
| **`P7W3-06`** | A53 NEON Camera ISP + Dual-IMX386 Fusion + Live Selfie | 100% бит-в-бит `NEON == scalar` (проверено в `qemu-aarch64-static`!), RAW10→NV12 `'420f'`, Dual-IMX386 RGB+Mono слияние (**`+5.91 dB` SNR**, `0 B` искажения цветности!), селфи на задний AMOLED за `0.32 ms` + JFIF JPEG | **`195/195`** GCC+Clang+QEMU AArch64 NEON + `arm64` Mach-O (`85 КБ`, **`traps=0 hints=0`**) | [p7w3_06_camera_isp_selfie](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_06_camera_isp_selfie/REPORT.md) |
| **`P7W3-07`** | `HakiosAudio` CoreAudio HAL ↔ `MTK_AFE` + `CS43130` Hi-Fi DAC | Lock-free SPSC PCM (44.1/48/96 кГц 16/24-бит), 8 мс anti-pop рампа, логарифмическая кривая громкости `CS43130` (`-96..0 дБ`), автопереключение 3.5 мм джек / динамик `TFA98xx` (`<= -18 дБ`) / звонок (`F37` mic-share) | **`2 081/2 081`** GCC+Clang ASan/UBSan + `xnu-clang` (`3 976` инстр., `PAN=0`, `LSE=0`, `FP=0`) | [p7w3_07_audio_hal_cs43130](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_07_audio_hal_cs43130/REPORT.md) |
| **`P7W3-08`** | 60 Гц `TE`/`RDMA0` VSYNC + Touch Boost + Samsung AMOLED PM | Фазовый 60 Гц VSYNC pacer (`1200 us` lead), double-buffer swap (`1080×1920` и `fbscale=2 fbfit=3`), мгновенный touch-boost до `2.34 ГГц`, DCS сон/пробуждение `d53g` + Flip-to-Rear-AMOLED взаимоисключение | **`1 281/1 281`** GCC+Clang ASan/UBSan + `xnu-clang` (`2 377` инстр., `PAN=0`, `LSE=0`) | [p7w3_08_display_vsync_pm](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_08_display_vsync_pm/REPORT.md) |
| **`P7W3-09`** | Бортовая диагностика `pro7_diag_ctl` (25 подсистем) | Читает все `kern.meizu.*`, тестирует `RedwoodMali` (`GPU_ID==0x0880`), `libOSMesa.8.dylib`, `/dev/meizu-rear-fb`, `/dev/meizu-sensors`, `/dev/hakios-audio` (`440 Hz`), `/dev/hakios-torch` (`<=300 ms`), `vayu_ruca_scoped=2` и `launchd` | **`259/259`** GCC+Clang ASan/UBSan + `arm64` Mach-O (`151 КБ`, **`traps=0 hints=0`**) | [p7w3_09_pro7_diag_ctl](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_09_pro7_diag_ctl/REPORT.md) |
| **`P7W3-10`** | A53 Fluency Booster + 4 ГБ Jetsam + RUCA `qr.nspk.ru` | `libpro7_a53_boost.dylib` (кламп blur `<=8.0` + 1/4-res area = **-4× нагрузка на Mali-T880 MP2**, `p50/p95/p99` ms телеметрия), `mtk_pro7_a53_sched_jetsam.c` (UI на Cluster-L `2.34 ГГц`, точный бюджет 4096 MiB Jetsam), `F46-01` строгий RUCA (47 RU / 17 foreign reject) | **`450/450`** GCC+Clang ASan/UBSan + `xnu-clang` ядро (`PAN=0`, `LSE=0`) + dylib (`71 КБ`, **`traps=0 hints=0`**) | [p7w3_10_a53_fluency_jetsam](file:///home/vlad/brawl2/meizu-pro7-wave3/p7w3_10_a53_fluency_jetsam/REPORT.md) |

---

## 3. Команды безопасного старта на реальном Meizu PRO 7 (`gunwest`, 0 записей во флеш)

```bash
cd /home/gun/vayu-claude/part4/meizu-ios/pro7-unified-v4

# Шаг 1 (Boot #1) — Безопасный read-only Hardware Self-Test -> console-ramoops-0 -> сток Android:
python3 ./pro7_xnu_cycle.py -s <PRO7_SERIAL> --mode ramboot \
  --image ./pro7s-v4-selftest-ramboot.img

# Шаг 2 (Boot #2) — 31-модульное ядро XNU-8796 (с IOKit RedwoodMali) + hello -> ramoops:
python3 ./pro7_xnu_cycle.py -s <PRO7_SERIAL> --mode ramboot \
  --image ./pro7s-unified-v4-hello-ramboot.img

# Шаг 3 (Stage 2+) — 31-модульное ядро + полный pro7_root.apfs v4 (все 6 PRO 7 бинарников):
python3 ./pro7_xnu_cycle.py -s <PRO7_SERIAL> --mode ramboot \
  --image ./pro7s-unified-v4-ramboot.img --wait-usbnet
```

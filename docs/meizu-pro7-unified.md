# Meizu PRO 7 (`M1792L` / `pro7s`, `MT6757CD`) — Единый 23-драйверный ARMv8.0-A стек HakiOS / iOS 16.5 (Волна 2: `P7-01..P7-10`)

- **Дата:** 2026-12-21
- **Целевое устройство:** **Meizu PRO 7 Standard (`pro7s` / `M1792L`)** — MediaTek `MT6757CD` (Helio P25, 8× Cortex-A53 `4×1.638 ГГц + 4×2.340 ГГц`, ARMv8.0-A), **ARM Mali-T880 MP2** (`GPU_PROD_ID = 0x0880`, Midgard v5), 4 ГБ LPDDR4X, 64 ГБ eMMC 5.1, PMIC **`MT6355`** + `RT5081`, основной `1080×1920` Samsung Command-Mode AMOLED (`d53g_fhd_dsi_cmd_sec`, шаг `4352 B`), **задний 1.91" `240×536` AMOLED (`RM67162` / `DSI1`)**, **Hi-Fi ЦАП Cirrus Logic `CS43130`**, `32 MiB` раздел `boot` (`unlocked: yes, secure: no`).
- **Архитектура:** Построен строго поверх рабочего upstream-порта HakiOS MediaTek (`remotes/upstream/mtk` — `X6826B`/`MT6768`: `mtkloader`, `redwood_emmc`, `redwood_mali`, `RedwoodMali`, `tools/mesa/{panfrost-darwin,air-panfrost}.patch`, `loader_return.c`) + наша база Wave-1 (`MZ01..MZ12`, [`reports/meizu-ios-mz-wave.md`](file:///home/vlad/brawl2/reports/meizu-ios-mz-wave.md)) + проверенный iOS 16.5 userland от `vayu` (`f45`).
- **Гарантии безопасности и гигиены:** 100% Gemini (`0` Codex), `0` записей во флеш телефонов, `0` секретов/серийников/бинарников/вендорных DTB в git, строгая периферийная гигиена, каждое аппаратное действие за своим независимым opt-in boot-аргументом (`default=0`, **нет** общего включателя `meizu_pro7_all`, строгий принцип «одна переменная на прогон»).

---

## 1. Главные прорывы Волны 2 (доказано реальными сборками, дизассемблером и QEMU 9.2)

### 1.1 Единое 23-драйверное ARMv8.0-A ядро XNU-8796 (`mach.development.pro7s`) — **QEMU `-cpu cortex-a53` PASS!**
- Слинковано из изолированной копии `i16-f12/tree` патчером [`apply_pro7_full_kernel.py`](file:///home/vlad/brawl2/meizu-pro7-work/p7_01_unified_kernel/apply_pro7_full_kernel.py) со **всеми 23 драйверами PRO 7** (`18` из Wave-1 `MZ02..MZ11` + `5` новых из Wave-2 `P7-02/03/04/06` + реестр [`mtk_pro7_registry.c`](file:///home/vlad/brawl2/meizu-pro7-work/p7_01_unified_kernel/mtk_pro7_registry.c) + [`mtk_pro7_clk_pin_defs.h`](file:///home/vlad/brawl2/meizu-pro7-work/p7_10_pro7_clks_pins_runbook/mtk_pro7_clk_pin_defs.h)):
  - **Размер:** `19 338 224 B` (`18.44 MiB`), `gzip -9` = `7 564 273 B` (`7.21 MiB`), SHA-256 `a189d9c618d8dfe9a98d855ee42fa4b92bace32298e9efa0a8f152073cb43bd0`.
  - **Полный аудит инструкций (`llvm-objdump -d`):** **`2 802 890` инструкций** (`+46 866` инстр. новых драйверов поверх Wave-1), **`PAN_INSNS = 0`**, **`0` реальных LSE-атомиков** (`1` известный литерал таблицы переходов из Wave-1).
  - **Живая загрузка в QEMU 9.2 (`qemu-system-aarch64 -M virt,gic-version=3 -cpu cortex-a53`):** **`PASS`** — прошёл `XNULOADER v3` → `Darwin Kernel Version 22.5.0` → `BSD root: md0` → **`Hello from user space on Darwin!`** без единого `SIGILL`/паники!

### 1.2 Первый реальный Darwin `arm64-apple-ios16.5` кросс-билд Mesa 25.0.7 **Panfrost Midgard v5 (`Mali-T880 MP2` `0x0880`)** + `air_to_nir` + `air_metal` + `redwood_drm` (`P7-07`)
- Собрано через [`build_pro7_panfrost_midgard.sh`](file:///home/vlad/brawl2/meizu-pro7-work/p7_07_pro7_panfrost_mesa/build_pro7_panfrost_midgard.sh) из чистой `mesa-25.0.7.tar.xz` (`Ninja [1092/1092]` + `air_run [4/4]`) с исправлением **2 реальных 16-битных Midgard v5 + Metal AIR багов** ([`pro7_panfrost_midgard_v5.patch`](file:///home/vlad/brawl2/meizu-pro7-work/p7_07_pro7_panfrost_mesa/pro7_panfrost_midgard_v5.patch): `midgard_lower_fp16_derivatives` и `midgard_widen_subdword_ubo`):
  - **`libOSMesa.8.dylib`:** `11 706 376 B` (`11.16 MiB`, `gzip -9` = `2.96 MiB`), SHA-256 `5a225bf8046bb5e81f29e4159e1c04830e9b6ad98676bff6cc3a91ba36e86611` — **`1 296` `gl*` + `42` `rwa_*` экспортов**, активны `_midgard_compile_shader_nir` и `_panfrost_cmdstream_screen_init_v5`, v7 вычищен (dead-stripped).
  - **`air_run`:** `7 586 892 B` (`7.24 MiB`), SHA-256 `3120a7aab828c96bfb0f943e4186c341ac5e448cd50450684c993550d64b127e`.
  - **Двойной аудит ARMv8.0-A (`build_meizu_ios16_rootfs.py` + `llvm-objdump -d`):** **`7 216 880 B` исполняемого кода + все 69 `.o` файлов → `traps = 0`, `hints = 0`!** (Пригодно также для **Meizu MX6 `Mali-T880 MP4`**, т.к. оба имеют `GPU_PROD_ID = 0x0880`, `PAN_ARCH = 5`!)

### 1.3 Нативная поддержка заднего 1.91" AMOLED (`RM67162`) в iOS 16.5 (`P7-05`) + физические датчики с Flip-to-Wake (`P7-04`)
- Собраны реальные `arm64-apple-ios16.5` Mach-O бинарники (`xnu-clang -mcpu=apple-a7 -mno-outline-atomics`, **`traps = 0`, `hints = 0`**):
  - **`meizu_rear_iosd`** (`85 580 B`, SHA-256 `ca92bd0e6b1dd775…`) + **`libmeizu_rear_inject.dylib`** (`71 559 B`, SHA-256 `6bbad2b562770d2b…`) — 5 режимов (`StandBy` с часами/батареей/сетью + pixel-shift от выгорания, `Dynamic Island` уведомления, входящий звонок с кнопками ответа/сброса, **селфи-видоискатель с двойной `IMX386`** с обратным отсчётом `3-2-1`, `Now Playing`), жесты FocalTech с защитой от кармана/ладони.
  - **`mtk_pro7_sensors.c`** (`P7-04`) — реальный набор датчиков `M1792L`: `ICM-20608-D` (`I2C2 0x68`, пойман баг endianness в вендорном ядре!), `BH1745NUC` (`I2C1 0x38`), `STK3311-SR` (`I2C1 0x48`), `MMC3530X` (`I2C1 0x30`, восстановлена база trim `1000`), датчик Холла `BU52013HFV` (`GPIO13`) + автомат `Flip-to-Rear-AMOLED` (переворот экраном вниз автоматически будит задний AMOLED).

### 1.4 4 реальных упакованных и round-trip проверенных `boot.img` v0 v3 поверх стокового `boot.img` PRO 7 (`32 MiB`)
Упакованы `chainboot_meizu_v2.py --target pro7` на `n8n:/srv/forge/android/meizu-ios-images/pro7-unified-v3/` (RAM-образы + `pro7_xnu_cycle.py` зеркалированы на `gunwest:/home/gun/vayu-claude/part4/meizu-ios/pro7-unified-v3/`):

| Образ (`boot.img` v0) | Содержимое | Размер / `32 MiB` | Запас | Стоковый DTB | SHA-256 |
|---|---|---|---|---|---|
| **`pro7s-v3-selftest-ramboot.img`** | **Boot #1:** `mtkloader` v3 Self-Test (`WDT`/`GICv3`/`MSDC0 GPT`/`PWRAP RO`/`5× I2C`/`DSI1` → `console-ramoops-0` → сток Android) | `10 557 440 B` (`10.07 MiB`) | **`+21.93 MiB`** | `114 094 B` (`024c5768…`) | `8831af46ddc468f5…` |
| **`pro7s-unified-v3-hello-ramboot.img`** | **Boot #2 (Stage 1):** `mtkloader` v3 RAMBOOT + **23-драйверное `mach.development.pro7s`** + `hello` | `18 124 800 B` (`17.29 MiB`) | **`+14.71 MiB`** | `114 094 B` (`024c5768…`) | `6f2800a5a201255f…` |
| **`pro7s-unified-v3-ramboot.img`** | **Stage 2–5 (RAM-only):** `mtkloader` v3 RAMBOOT + **23-драйверное `mach.development.pro7s`** + **`pro7_root.apfs`** (`f45` + `meizu_rear_iosd` + 49 отключённых CPU-хогов + строгий `vayu_ruca_scoped=2`) | `18 274 304 B` (`17.43 MiB`) | **`+14.57 MiB`** | `114 094 B` (`024c5768…`) | `e2246fe8b70896ed…` |
| **`pro7s-unified-v3-boot.img`** | **Безопасный default-Android + `VOL_UP` Boot Menu:** 3 с таймаут → **ВСЕГДА Android**, меню `[1] Android / [2] iOS 16.5 / [3] Self-Test / [4] Log Rescue` | `18 274 304 B` (`17.43 MiB`) | **`+14.57 MiB`** | `114 094 B` (`024c5768…`) | `1a2aec91506fb093…` |

---

## 2. Сводка по всем 10 воркерам Волны 2 (`P7-01..P7-10` — 10/10 PASS, 0 FAIL)

| ID | Подсистема | Ключевые реальные находки и результат | Верификация | Отчёт / Код |
|---|---|---|---|---|
| **`P7-01`** | Единая интеграция ядра XNU-8796 (`23` драйвера) | 2-pass idempotent мастер-патчер [`apply_pro7_full_kernel.py`](file:///home/vlad/brawl2/meizu-pro7-work/p7_01_unified_kernel/apply_pro7_full_kernel.py) + [`mtk_pro7_registry.c`](file:///home/vlad/brawl2/meizu-pro7-work/p7_01_unified_kernel/mtk_pro7_registry.c) (`sysctl kern.meizu.pro7_status`, 10 glue-хуков XNU, `mtk_pro7_quiesce_all`) | **Полная линковка 23 драйверов `mach.development.pro7s` (`2 802 890` инстр., `0` PAN) + QEMU `-cpu cortex-a53` PASS** | [p7_01_unified_kernel](file:///home/vlad/brawl2/meizu-pro7-work/p7_01_unified_kernel/REPORT.md) |
| **`P7-02`** | Нативный Wi-Fi `MT6625L` (`CONSYS_6757` `wlan/gen2`) | Пойманы 3 критических отличия `wlan/gen2` от `gen3`: окно AHB HIF `0x5C` (`WRPLR=0x50`), `AP_DMA_HIF=0x11000080`, `WIFI_CMD_T=0x50`, `CONSYS_CHIP_ID=0x0551`, `TOPCKGEN+0x1380` EMI remap, 12-шаговая лестница `meizu_wifi_step=0..12`, мост в `en0`/`vayu_wifi_rsn` | **`137/137`** GCC+Clang ASan/UBSan + `xnu-clang` Mach-O (`3 022` инстр., `0` PAN/LSE) | [p7_02_pro7_wifi_mt6625l](file:///home/vlad/brawl2/meizu-pro7-work/p7_02_pro7_wifi_mt6625l/REPORT.md) |
| **`P7-03`** | CPUFreq, Mali-клоки, Термодатчик и A53-тюнинг | Поймано: PMIC на PRO 7 — **`MT6355`** (`406.25/518.75 mV`), а не `MT6351` (защита от просадки `-193.75 mV`!); `ARMPLL_LL` `1.64 ГГц`, `ARMPLL_L` `2.34 ГГц`, `MMPLL` Mali `900/1000 МГц`, `busy_floor` буст (`2.25×` быстрее LK), `THERM_CTRL` 4 банка + eFuse, `meizu_cpufreq=0` RO / `1` без PMIC / `2` полный DVFS | **`609/609`** GCC+Clang ASan/UBSan + влинкован в `mach.development.pro7s` (`0` PAN/LSE) | [p7_03_pro7_cpufreq_thermal](file:///home/vlad/brawl2/meizu-pro7-work/p7_03_pro7_cpufreq_thermal/REPORT.md) |
| **`P7-04`** | Физические датчики + Flip-to-Rear-AMOLED | `ICM-20608-D` (`I2C2 0x68`, исправлен BE-декодер), `BH1745NUC` (`I2C1 0x38`), `STK3311-SR` (`I2C1 0x48`), `MMC3530X` (`I2C1 0x30`, исправлен Z-trim), Hall `BU52013HFV` (`GPIO13`) + автомат переворота экраном вниз с подавлением кармана и звонка | **`290/290`** GCC+Clang ASan/UBSan + `xnu-clang` Mach-O (`4 398` инстр., `0` PAN/LSE) | [p7_04_pro7_sensors](file:///home/vlad/brawl2/meizu-pro7-work/p7_04_pro7_sensors/REPORT.md) |
| **`P7-05`** | Нативный демон заднего AMOLED в iOS 16.5 | `meizu_rear_iosd` (`85.5 КБ`) + `libmeizu_rear_inject.dylib` (`71.5 КБ`) — 5 режимов UI (StandBy, Dynamic Island уведомления, звонки, селфи с `IMX386`, Now Playing), `±4×6 px` pixel-shift, жесты FocalTech, `0` аллокаций в рендере | **`133/133`** GCC+Clang ASan/UBSan + `250` кадров dry-run + **`arm64` Mach-O `traps=0 hints=0`** | [p7_05_rear_amoled_ios](file:///home/vlad/brawl2/meizu-pro7-work/p7_05_rear_amoled_ios/REPORT.md) |
| **`P7-06`** | `SPI0` + Goodix `GF5216` `mBack` + аудит `uTOS` TEE | `MT6757 SPI0` (`0x1100A000`, `CFG2` `enhance_timing`), 5 жестов `mBack` с анти-фантомной `F45-01 WAIT_LIFT` логикой, полный аудит Microtrust `uTOS` `BS.mt6755.D.2.2.1` ([`UTOS_TOUCHID_AUDIT.md`](file:///home/vlad/brawl2/meizu-pro7-work/p7_06_pro7_spi_mback_tee/UTOS_TOUCHID_AUDIT.md)) | **`3 113/3 113`** GCC+Clang ASan/UBSan + 2 `xnu-clang` Mach-O (`0` PAN/LSE) | [p7_06_pro7_spi_mback_tee](file:///home/vlad/brawl2/meizu-pro7-work/p7_06_pro7_spi_mback_tee/REPORT.md) |
| **`P7-07`** | **Реальный Mesa 25.0.7 Panfrost Midgard v5 Darwin** | Собраны реальные `libOSMesa.8.dylib` (`11.16 МБ`, `1 296` `gl*` + `42` `rwa_*`) и `air_run` (`7.24 МБ`) для `Mali-T880 MP2` (`0x0880`, `PAN_ARCH=5`) + фиксы 16-бит AIR derivatives и UBO | **Ninja `[1092/1092]` + `traps=0 hints=0` по `7.2 МБ` кода и 69 `.o` файлам!** | [p7_07_pro7_panfrost_mesa](file:///home/vlad/brawl2/meizu-pro7-work/p7_07_pro7_panfrost_mesa/REPORT.md) |
| **`P7-08`** | iOS 16.5 A53-Calm бандл и упаковщик `pro7_root.apfs` | Отключены 49 CPU-хогов A53, защищены 67 daily-driver служб (вкл. `mediaremoted`, AirDrop, App Store, `meizu_rear_iosd`), строгий `vayu_ruca_scoped=2`, сплит `osmesa_ext=1` на `xnusys`, 5 стадий boot-args | **`8/8 PASS`**, 32 бинарника `traps=0`, собран `pro7_root.apfs` (`148 КБ` gz9, запас `+14.57 MiB`) | [p7_08_pro7_ios16_bundle](file:///home/vlad/brawl2/meizu-pro7-work/p7_08_pro7_ios16_bundle/REPORT.md) |
| **`P7-09`** | Интерактивное меню `mtkloader` v3 + `pro7_xnu_cycle.py` | Меню по `VOL_UP` на `1080×1920` AMOLED, 100% RO `PWRAP`, таймаут 3 с → ВСЕГДА Android, встроенный Hardware Self-Test, стендовый скрипт с блокировкой чужих серийников (`11cc4e72`/`882HADTQW3E3C`/`0123456789ABCDEF`) и запретом `flash` | **`103/103`** GCC+Clang ASan/UBSan + **`10/10`** Python + `37.8 КБ` (`0` SIMD/FP) | [p7_09_pro7_bootmenu_cycle](file:///home/vlad/brawl2/meizu-pro7-work/p7_09_pro7_bootmenu_cycle/REPORT.md) |
| **`P7-10`** | Аудит клоков/LDO/пинов + 10-дневный ранбук | Пойманы **6 критических гейтов клоков/доменов питания** до 1-го старта (перестановка `I2C3`/`I2C5` и гейт `I2C4`=`SW_CG_2[20\|19]`, `SSUSB_TOP_CG`, `SYS_AUDIO`, `SYS_ISP`/`SYS_CAM`, `SYS_CONN`/`BTIF`, инверсный `MMSYS_DUMMY_CG0`; `Mali-T880` совпал на 100%) + полный ранбук | `gcc` + `clang` `-std=c11 -Werror -Wpedantic` PASS | [PRO7_CLKS_PINS_AUDIT.md](file:///home/vlad/brawl2/meizu-pro7-work/p7_10_pro7_clks_pins_runbook/PRO7_CLKS_PINS_AUDIT.md) · [PRO7_FIRST_SILICON_RUNBOOK.md](file:///home/vlad/brawl2/meizu-pro7-work/p7_10_pro7_clks_pins_runbook/PRO7_FIRST_SILICON_RUNBOOK.md) |

---

## 3. Команды безопасного старта на реальном Meizu PRO 7 (`gunwest`, 0 записей во флеш!)

Когда подключишь PRO 7 (`M1792L`) в `fastboot` к `gunwest`, **НЕ прошивая** ничего во флеш:

```bash
cd /home/gun/vayu-claude/part4/meizu-ios/pro7-unified-v3

# Шаг 1 (Boot #1) — Безопасный read-only Hardware Self-Test -> console-ramoops-0 -> сток Android:
python3 ./pro7_xnu_cycle.py -s <PRO7_SERIAL> --mode ramboot \
  --image ./pro7s-v3-selftest-ramboot.img

# Шаг 2 (Boot #2, Stage 1) — Единое 23-драйверное ARMv8.0-A ядро XNU-8796 + hello -> ramoops:
python3 ./pro7_xnu_cycle.py -s <PRO7_SERIAL> --mode ramboot \
  --image ./pro7s-unified-v3-hello-ramboot.img

# Шаг 3 (Stage 2+) — Единое 23-драйверное ядро + полный iOS 16.5 pro7_root.apfs (с meizu_rear_iosd):
python3 ./pro7_xnu_cycle.py -s <PRO7_SERIAL> --mode ramboot \
  --image ./pro7s-unified-v3-ramboot.img --wait-usbnet
```

Пошаговое включение подсистем по одной переменной на прогон (Дни 1–10) и обязательные пререквизиты клоков/доменов описаны в [`PRO7_FIRST_SILICON_RUNBOOK.md`](file:///home/vlad/brawl2/meizu-pro7-work/p7_10_pro7_clks_pins_runbook/PRO7_FIRST_SILICON_RUNBOOK.md) и [`PRO7_CLKS_PINS_AUDIT.md`](file:///home/vlad/brawl2/meizu-pro7-work/p7_10_pro7_clks_pins_runbook/PRO7_CLKS_PINS_AUDIT.md).

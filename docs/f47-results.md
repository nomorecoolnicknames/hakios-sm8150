# HakiOS / POCO X3 Pro (`vayu`, SM8150) — Отчёт раунда `f47` (10 параллельных Gemini-субагентов `F47-01..F47-10`, 3 ОС прошиты и проверены на `11cc4e72`)

- **Дата:** 2026-12-23
- **Устройство:** POCO X3 Pro (`vayu`, Qualcomm SM8150 / Snapdragon 860, серийный `11cc4e72`)
- **Исполнители:** 10 параллельных Gemini-субагентов (`F47-01..F47-08` Neon, `F47-09..F47-10` Helium) — **0 Codex**, **0 DualSense/gamepad**, **0 секретов**, **0 бинарников/`._*` в git**.
- **Безопасность флеша:** все 3 образа сначала прошли живые RAM-пробы на `11cc4e72`, сняты свежие побитовые бэкапы (`gunwest:~/vayu-claude/part4/backups/pre-f47-flash/SHA256SUMS`), **3/3 SHA-256 readback EXACT MATCH**, `sda35@3686399` (`HKLAYOUT`) **НЕ ТРОНУТ** (`dc7795f38b48f1e6b00b3a31fda854793191f58d7ea3753ac9d2d1032cd2a7c3`), `/dev/ufs_var` (`sda33@3145728`) **НЕ ТРОНУТ**.

---

## 1. Главные результаты раунда `f47` (подтверждено вживую на реальном `11cc4e72`)

| Направление | Что исправлено (`F47-01..F47-10`) | Живое доказательство на `11cc4e72` (`f46` → `f47`) |
|---|---|---|
| **AWDL 5 ГГц + AirDrop (`F47-03`, `F47-04`)** | WCN3990 16-бит усечение `desc_id` (`0x5a005a00\|seq`), реальный `status` на `p+8`, переход с `ch 6` на 5 ГГц `ch 149`/`44`, STA-safe 40 мс off-channel dwell (`scan_id=0xa047`), Action `0xd0` RX, нативный кросс-ОС `vayu_airdrop_probe`, фикс 3 missing `sharingd` `idswake` MachServices (`0` конфликтов среди 432 демонов) | **`i27-f47`:** `tx_ok=0, tx_fail=53, last_st=1` → **`tx_ok=8, tx_fail=0, last_st=0, dwell=8/8, oc_tx=8` (ch 149, 5745 МГц)**! **`mac13-f47`:** **`tx_ok=55, tx_fail=0, last_st=0, dwell=55/55, oc_tx=55` (`psf=48, mif=7`)**! **`i16-f47`:** `sharingd` `override 2826 B`, **`0` ошибок `idswake EPERM`** (было 3/3)! |
| **AirDrop BLE Continuity TX + `mac13` `tty` `leinit` (`F47-02`)** | Мультиплексор 8 инстансов Broadcom Multi-Adv `0xfd48..0xfd4e` → реальные legacy LE `0x2005..0x200a` под `vayu_airdrop_f47=1`; на `mac13` включён `tty` `leinit` (`0x200c(0)` + `0x2005` до `0x200b`) + `vayu_bt_vsc_dup=16` | **`i16-f47`:** `BTServer` выделил 4 инстанса `0xfd48` (`0..3`) + `0xfd4e` → реальный WCN3990 `0x2005 status 0 (ok=4, err=0)`! **`mac13-f47`:** **`0` рестартов `bluetoothd reason=718`** (было 16× `0x200c -> 0x12`), `0x200c` → **`status 0`**, `bluetoothd` PID `339` (`0.0%` CPU, стабилен)! |
| **`i16` `com.apple.nfcd` 0 рестартов + Камера (`F47-05`, `F47-10`)** | `atexit(nf_on_atexit_park)` + `NFDriverWrapper openSession:error:` перехватывают внутри-DSC `exit(1)` при `vayu_nfc_nodl_loop=1` (PN553 DL заблокирован); 120 мс flash settle (`vayu_cam_flash_settle=1`) + EXIF `Orientation`/`Flash`; rate-limit `RequestStreams` в `camera_device.c` | **`i16-f47` (RAM + холодный старт):** `parking nfcd via atexit (reason=NFDriverWrapper-openSession-failure, dl_ref=0)` → **`0` рестартов `nfcd`** (вместо 22 смертей/4 мин в `f46`!), `RequestStreams` **`1 194 → 2` строки (-99.83%)**, `/dev/ufs_var` RW, `RUCA 10/10 PASS`, AFC `45` фото! |
| **`mac13` `ControlCenter` + EXIF 2.31 + AWB (`F47-08`)** | `macos_f47_polish=1` (`ThrottleInterval=300`, без `KeepAlive`/`GameController`), EXIF 2.31 `APP1` + AWB `[0.5, 3.0]` в `mac13_cam_photo`, BT.601/709 в `HakiosCamera.plugin` | **`mac13-f47`:** `ControlCenter` **`48+` крашей (`1 210` строк `MPDisplay`) → `1` строка и `0` рестартов**! Полноцветные обои Ventura `100.0% non-black` (`764 КБ`), реальный EXIF 2.31 (`FF E1` на байте 20, `Exif`/`POCO`/`vayu HakiOS`) + ровный AWB `R=53.7 G=54.6 B=54.0` (`94 КБ` JPEG со вспышкой)! |
| **`i27` PID-1-safe `vayu_lsreg`, `/dev/vayu-ir`, `Camera [0.5x\|1x]`, цветной скриншот (`F47-06`, `F47-07`, `F47-09`)** | Безопасный спаун `vayu_lsreg --daemon` из `libvayu-preboot.f47.dylib` (`pac=0`, `0` правок PID 1 `launchd`), включены `vayu_ir_pins=1 vayu_ir=1`, порт `libvayu-cam05x-i27.dylib` (`arm64e pac=0`, 5 селекторов iOS 27 `CameraUI`/`CMCapture`, `0 B` в `sweetinject=`), пробуждение экрана `eyes.py wake` | **`i27-f47`:** полноцветный чёткий скриншот Home Screen **`172 КБ`** (вместо чёрного `1 965 B` в `f46`), `/dev/vayu-ir` `0666` ready, `libvayu-cam05x-i27.dylib` инжектирован в `cameracaptured`, `RUCA 10/10 PASS`, `05ac:12a8` USB LIVE! |
| **SM8150 Venus VPU5 (`F47-01`, `vayu_venus_f47=1`)** | Удержание `mvs0` SW `PWR_ON=1`, свойства `VIDEOCORES_USAGE`/`VENC_PERF_MODE`/`OPERATING_RATE`/`VPE_ROTATION`/`WORK_MODE_1`/`LOW_LATENCY_MODE`, 4 FTB, дренаж `DBGQ`/`SFR` + полная телеметрия `TIMEOUT_DIAG` | **`i27-f47`:** `mvs0` GDSC больше НЕ схлопывается (`0xf8226000`), `LOAD_RESOURCES=0`, `START=0`, `0` SMMU-фолтов, `cmdq=270/270` (ARM9 принял кадр 0). `TIMEOUT_DIAG` точно вскрыл последний хвост для `f48`: пропуск шага 18 оставил `WRAPPER_CORE_POWER_CONTROL (mmcc0)` = `0x1` (`status 0x2` = изоляция VCODEC0, `mvs1=0x226001` off) → `ARM9_BUSY_STALL`. SW fallback `vayu_screenrec vthw` выдал валидный `40 690 B` HEVC MP4 (`ftyp+mdat+moov`). |

---

## 2. Прошитые артефакты `f47` на `11cc4e72` (100% SHA-256 readback MATCH)

| Слот / Раздел | Артефакт | Размер / Блоки | Cmdline (payload / worst / лимит) | SHA-256 (`gunwest` == UFS readback) | Статус |
|---|---|---|---|---|---|
| **`boot` (`sde49`)** | `triboot-f47-i16-daily-flash.img` | `27 600 896 B` (`13 477 × 2K`) | `3 510` / `3 890` / `4 095 B` | `c335bed046e3e2622eb605bbdc040af5aa41ba710a2a5af0806484f73f96fe51` | ✅ RAM + ✅ FLASH + ✅ COLD-BOOT |
| **`sda34@6275072`** | `hkboot-ios27-f47-daily.slot` (`iOS 27 (f47 Venus+AD+Cam)`) | `52 543 488 B` (`12 828/16 384 × 4K`) | `3 612` / `3 948` / `4 095 B` | `60b4212cd7acfcc2bfe999f62e64c5dce357e7cb49e940e0fec5bf95203a53dd` | ✅ RAM + ✅ FLASH |
| **`sda35@3670016`** | `hkboot-macos-f47.slot` (`macOS 13.4 (f47 Wall+AD)`) | `61 726 720 B` (`15 070/16 383 × 4K`, до LBA `3685086 < 3686399`) | `3 318` / `3 883` / `4 095 B` | `7366b1b0df16f7fe97ce9d37ab7ad5444b8e36131de36a03ed93c8396ae78d28` | ✅ RAM + ✅ FLASH |
| **`sda35@3686399`** | `HKLAYOUT` (НЕ ТРОНУТ) | `4 096 B` | — | `dc7795f38b48f1e6b00b3a31fda854793191f58d7ea3753ac9d2d1032cd2a7c3` | ✅ UNTOUCHED BEFORE == AFTER |
| **`/dev/ufs_var`** | `sda33@3145728` (НЕ ТРОНУТ) | `12 GiB` | — | Восстановленный HFSX из `f46` (`0` ошибок) | ✅ RW JOURNALED COLD-BOOT |

- **Свежие бэкапы до прошивки:** `gunwest:/home/gun/vayu-claude/part4/backups/pre-f47-flash/` (`boot` `47d5d9a0…`, `sda34` `2dbaf328…`, `sda35` `b23b7ee5…`).
- **Строгая автопроверка:** `verify_f47_artifacts.py --strict-f47` — **5/5 PASS**, `0` ошибок, `0` секретов, `0` DualSense.

---

## 3. Живые скриншоты и фото `f47` (проверены глазами)

- **iOS 27 (`i27-f47`) полноцветный Home Screen (Liquid Glass):** [`i27_f47_lock_woken.png`](file:///home/vlad/brawl2/f47-work/shots/i27_f47_lock_woken.png) (`169 КБ`)
- **iOS 16.5 (`i16-f47`) полноцветный Lock Screen:** [`i16_f47_screen.png`](file:///home/vlad/brawl2/f47-work/shots/i16_f47_screen.png) (`2.0 МБ`)
- **macOS 13.4 (`mac13-f47`) полноцветный рабочий стол Ventura (`100.0% non-black`):** [`mac13_f47_195s_upright.png`](file:///home/vlad/brawl2/f47-work/shots/mac13_f47_195s_upright.png) (`746 КБ`)
- **macOS 13.4 (`mac13-f47`) реальное фото IMX582 со вспышкой + EXIF 2.31 (`FF E1` `POCO / vayu HakiOS`):** [`mac13_f47_rear_flash.jpg`](file:///home/vlad/brawl2/f47-work/shots/mac13_f47_rear_flash.jpg) (`92 КБ`)

---

## 4. Честные остатки для `f48` и что проверить Владу в руках

### Что осталось для автоматического `f48`
1. **SM8150 Venus VPU5 кадр 0 (`i27`):** в `vayu_venus.c` на шаге 18 записать `WRAPPER_CORE_POWER_CONTROL (mmcc0) = 0` (сняв изоляцию VCODEC0 `status 0x2`) **без** включения `GDSC HW_CONTROL` (бит 1), расшифровать 4 пакета `FW_DBG` (`hdr=0x20004`) и при необходимости проверить `vayu_venus_gdsc=0x7` (`mvs1`/CVP).
2. **`i27` `MiRemote.app` регистрация иконки:** `vayu-lsreg27` безопасно запускается из `preboot` без краша PID 1 (`0` крашей), но все 4 API-уровня вернули `0` (`reason=4`) на iOS 27 — нужен прямой разбор XPC-протокола `lsd` / `installd` в iOS 27 (`24A446`).
3. **Запас cmdline на `i27` (`3 948 / 4 095 B`):** вынести 556-байтный `sweetinject=` в файл `/private/bootstrap/etc/sweetinject.conf` (+575 B запаса).

### Что проверить Владу в руках (требует человека / разблокировки / улицы)
1. **AirDrop с MacBook (после разблокировки экрана):** на BFU (до первого ввода пароля) Keychain `sharingd` закрыт; после разблокировки i16/i27 и включения AirDrop «Для всех» проверить появление MacBook в Share Sheet (BLE `0xfd48..0xfd4e -> 0x2005` + AWDL 5 ГГц ch `149` `tx_ok 100%` уже работают!).
2. **Touch ID на iOS 16.5 и iOS 27:** приложить/перерегистрировать палец и проверить разблокировку после перезагрузки (постоянный RW `/dev/ufs_var` и `F46-15` уже прошиты).
3. **Камера `[0.5x | 1x]` в руках на iOS 16.5 и iOS 27:** поднять телефон со стенда, переключить `0.5x` ↔ `1x`, проверить вспышку (`vayu_cam_flash_settle=1`) и фото.
4. **Мобильный интернет, звонки, SMS, GPS и уход с Wi-Fi на улице.**
5. **ИК-пульт (`MiRemote` / `/dev/vayu-ir`) на реальном телевизоре/кондиционере** и **жесты тачпада пальцем на macOS 13.4**.

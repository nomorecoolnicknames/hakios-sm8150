# HakiOS / POCO X3 Pro (`vayu`, SM8150) — Итоги полного 3-ОС релиза `f46` (100% Gemini, полноцветные обои macOS 13.4, Venus VPU5 `SESSION_OPEN[0] OK`, RUCA v3 `10/10` на i16+i27, `-26.9 °C` на iOS 27, хирургическое восстановление `/dev/ufs_var` и холодный старт из флеша)

- **Дата:** 2026-12-23
- **Устройство:** POCO X3 Pro (`vayu`, Qualcomm SM8150 / Snapdragon 860, серийный `11cc4e72` — другие телефоны не трогались)
- **Состав воркеров (строго 100% Gemini — 0 Codex, 0 DualSense/gamepad, 0 секретов):**
  - **Фаза аудита (6 параллельных `Gemini Helium`):** `R46-01` (iOS 16.5), `R46-02` (iOS 27), `R46-03` (macOS 13.4), `R46-04` (Venus VPU5 M2), `R46-05` (питание/термо/USB), `R46-06` (функции + строгий аудит RUCA).
  - **Фаза фиксов (11 параллельных `Gemini Neon`):** `F46-07` (обои macOS + `metal_cc` forwarding), `F46-08` (Venus VPU5 M2 HFI), `F46-09` (i16 `Camera.app` `[0.5x | 1x]` пилюля), `F46-10` (i27 `MiRemote` LS + `Settings -> About`), `F46-11` (macOS polish + CMIO DAL), `F46-12` (интегратор + строгий `verify_f46_artifacts.py --strict-f46` + бюджет cmdline), `F46-13` (i27 `metal_cc=3` + Zero-PAC + `vayu_en2_isolate`), `F46-14` (macOS `bluetoothd` fix + `Private.symbolset` + `vayu_en2_isolate` + `vayu_chg_sdp_cap`), `F46-15` (i16 Touch ID `F45-01` доработка + `nfcd` + `jbreg` + `vayu_nvt_idle_hz=60` + `vayu_airdrop_f38=1`), `F46-16` (жёсткий RUCA v3 для i16 + i27), `F46-17` (безопасное backup-first восстановление `/dev/ufs_var` + `vayu_hfs_clean_unmount=1`).
  - **Опережающие пакеты `f46` (интегрированы в `f46`):** `F46-01` (заменён усиленным `F46-16`), `F46-02` (Zero-PAC `net_test`/`ctshimd`/`apphangd`), `F46-03` (полный Goodix GF3626 Touch ID на iOS 27), `F46-04` (`vayu_wifi_persist=1` на macOS 13.4).

---

## 1. Прошитые образы `f46` на `11cc4e72` (свежие бэкапы + 100% SHA-256 readback MATCH)

- **Свежие бэкапы до прошивки (`gunwest:/home/gun/vayu-claude/part4/backups/pre-f46-flash/SHA256SUMS`):**
  - `boot_sde49_pre_f46.img.bak` (`128 MiB`): `27289907f5f5d2b9901655480f2f4827f4b64d4af1982a99afc5eab4fb464b9b`
  - `sda34_hkboot_lba6275072_pre_f46.slot.bak` (`64 MiB`): `a0025480f38c5cd24b99a8028f94f9c384b9dec3ffd877de87327a8cd2fd898b`
  - `sda35_hkboot_lba3670016_pre_f46.slot.bak` (`16 383 × 4K`): `99524b134a0140d567e6ac339cd43cd09d68d3a890c448c865076c33731a4d73`
- **Защита таблицы разделов macOS (`sda35@3686399`, `HKLAYOUT`):** `dc7795f38b48f1e6b00b3a31fda854793191f58d7ea3753ac9d2d1032cd2a7c3` — **идентичен ДО и ПОСЛЕ прошивки 3 слотов, ДО и ПОСЛЕ восстановления `/dev/ufs_var`, и ПОСЛЕ холодного старта (НЕ ТРОНУТ)**.
- **Побитовый SHA-256 readback (TWRP, батарея `100% Charging`, `4.407 -> 4.367 V`, `34.7 °C`, `backlight=0`, `verify_f46_artifacts.py --strict-f46` PASS на всех 3 образах):**

| Слот / Раздел | Образ `f46` | Размер / блоки / cmdline | SHA-256 (100% EXACT MATCH) | Проверки |
|---|---|---|---|---|
| `boot` (`sde49`) | `triboot-f46-i16-daily-flash.img` (iOS 16.5 `f46` + Tri-Boot 2.9) | `27 553 792 B` (`13 454 × 2K`), cmd `3559 B` (`worst 3939/4095`) | `0f9013ba85692a572a291b35417c3c0c21be7f3a39763af815556d18bd5304ee` | `✅ QEMU` + `✅ RAM` + `✅ FLASH` + **`✅ COLD-BOOT`** |
| `sda34@6275072` | `hkboot-ios27-f46-daily.slot` (`iOS 27 (f46 Daily)`) | `52 506 624 B` (`12 819 / 16 384 × 4K`), cmd `3614 B` (`worst 3950/4095`) | `a9759422c2b66051ab6dcc39b929a630b02893e47590b14ff9e61d3551604bff` | `✅ RAM` + `✅ FLASH` |
| `sda35@3670016` | `hkboot-macos-f46.slot` (`macOS 13.4 (f46 Aqua+Wall)`) | `61 681 664 B` (`15 059 / 16 383 × 4K`, `last_lba 3685074 < 3686399`), cmd `3367 B` (`worst 3932/4095`) | `82fe9ee85745eb9afe6eac373897a9d26bba78e7b7ca473213c9cae137ad159b` | `✅ RAM` + `✅ FLASH` |
| `sda33@3145728` | `/dev/ufs_var` (HFSX `Data`, хирургически восстановлен) | `12 751 704 064 B` (`3 113 209 × 4K`, ровно 100% данных) | `6c14cfd275580b101c154092764f3bed95f70991d721ca5803b9fa3f371ceef0` | `✅ fsck -fn rc=0` + `✅ READBACK` + **`✅ COLD-BOOT RW`** |

---

## 2. Главные прорывы `f46` (подтверждено вживую на реальном `11cc4e72`)

### A. Хирургическое восстановление `/dev/ufs_var` без потери данных (100% сохранено — `24 914` записей / `16 049` файлов) + живой холодный старт из флеша!
- **Причина многомесячного сбоя (`Invalid record count (4, 368)`, exit 8):** форензика выгруженного бэкапа (`gunwest:/home/gun/vayu-claude/part4/backups/pre-f46-ufs-var/ufs_var_sda33_lba3145728_pre_f46.raw.zst`, несжатый SHA-256 `45cbfb56d71cb1b23ac33706a6fe3f0cf6545a63d321414d8d65015f1f641826`) показала, что **ровно один** 8 КБ узел B-дерева каталога (узел `368`, смещение `0x8942000`, блок `35138`) был когда-то перезаписан строкой лога `== XNULOADER v3 ==`, тогда как остальные `2 815` узлов каталога были на 100% целы (`prev=325`, `next=326`, родительский индексный узел `453`). Из-за этого и iOS `fsck_hfs -f -r -y` падал с `exit 8`, и Linux `fsck.hfsplus -f -r -y` падал с `SIGSEGV`.
- **Безопасное офлайн-лечение:** на рабочей копии аккуратно отвязан узел `368` (`325.fLink=326`, `326.bLink=325`, удалена ссылка из `453`, обнулён узел, очищен бит в карте, увеличен `freeNodes`), после чего `fsck.hfsplus -f -y` (2 прохода) полностью починил том -> **`fsck.hfsplus -f -n` `rc=0` (`The volume Data appears to be OK.`)**, образ усечён ровно до `12 751 704 064 B` с синхронизированным альтернативным VHB и повторной проверкой `fsck.hfsplus -f -n rc=0`.
- **Верифицированная запись обратно на `sda33@3145728`:** `repair_ufs_var_safe.py --apply-image` записал `12 751 704 064 B` (`37.4 MiB/s`), прошёл **100% SHA-256 readback MATCH (`6c14cfd275580b10…`)**, и подтвердил идентичность всех 5 защищённых контрольных блоков (включая `sda35@3686399` `dc7795f38b48f1e6…`).
- **Холодный старт `11cc4e72` напрямую из прошитого `boot (sde49)` (`adb reboot`, БЕЗ `fastboot boot`):**
  - `Darwin Kernel Version 22.5.0: Wed Dec 23 05:42:30 UTC 2026`
  - **`/dev/ufs_var on /private/var (hfs, local, journaled)` — нативный RW-том (`12Gi`, `2.4Gi` занято, `9.5Gi` свободно, `25 229` inodes, `0` строк `Invalid record`, `0` откатов в RAMFS)!**
  - Все пользовательские данные, `/private/var/db/vayu-fp-sfs` (Touch ID), `/private/var/hakios`, `sapd.real`, `Sileo`, `MiRemote.app` и **все `45` фото в `/DCIM/100APPLE`** (доступны по Apple USB `05ac:12a8` AFC, `rc=0`) вернулись на постоянное хранилище!
  - `vayu_hfs_clean_unmount=1: the last boot unmounted it: nothing to mark`, `VHB POST`: `inconsistent=False, journaled=True`.
  - **`RUCA_SELFTEST: 10/10 PASS`** (жёсткий RUCA v3 `F46-16`, Минцифры строго только на РФ-сервисы!).
  - **`vayu-fp: f45: enabled=1 fdt_recal=1 bio_sleep_fix=1 lift_low=2 edge_high=2 stuck_high_ms=2000 (f46-15)`**, `0` ложных `NO_MATCH`.
  - **`vayu_nvt_idle_hz=60`** (`240 -> 120 @500ms -> 60 Hz @1000ms`), **`vayu_en2_isolate=1`**, **`vayu_airdrop_f38=1`**, **`[ ok ] vayu_cam_05x=1: D22 AVCaptureSession.plist DualWide overlay`**, `com.hakios.jbreg` запущен без `exit(78)`.
  - **`vayu_nfc_nodl_loop=1`:** PN553 Download Mode жёстко заблокирован, спам ядра подавлен после 3 строк (*честный остаток:* `com.apple.nfcd` ещё респаунится раз в 10 с до подхватывания userland-инжекта, но ядро и PN553 полностью защищены).

### B. macOS 13.4 (`mac13-f46`) — Впервые полноцветные обои Ventura + 0 крашей `bluetoothd` + 0 ошибок CMIO `'nope'` + `vayu_wifi_persist=1`
- **Прорыв `F46-07` (`HakiosMetalCA.m`):** найдено и починено отсутствие проброса `metal_cc=` -> `setenv("HAKIOS_METAL_CC")` и `metal_rt_barrier=1` -> `setenv("HAKIOS_METAL_RT_BARRIER")` в `mac13-f45`!
  - Вживую на `11cc4e72`: `metal_cc=220 (0xdc)`, **`0` ошибок `given 64`** (`VTMTSComputeFunction` скомпилирован с `11` ресурсами и `0` scratch — ускорение >8×!), на рабочем столе впервые отобразились **полноцветные официальные оранжево-синие обои macOS Ventura**: [`mac13_f46_shot1_upright.png`](file:///home/vlad/brawl2/f46-work/shots/mac13_f46_shot1_upright.png) (`741 КБ`, 100% не-чёрный!), [`mac13_f46_shot2_upright.png`](file:///home/vlad/brawl2/f46-work/shots/mac13_f46_shot2_upright.png) (`582 КБ`), плюс живое фото со вспышкой PM8150L [`mac13_f46_rear_flash.jpg`](file:///home/vlad/brawl2/f46-work/shots/mac13_f46_rear_flash.jpg) (`flash_verified=true`).
- **Прорыв `F46-14` + `F46-11` + `F46-04`:**
  - Нативно собранная на `macbuild` `libbt_mac_kc.dylib` с отложенным `SecKeychainSetUserInteractionAllowed(false)` -> **`0` крашей `bluetoothd`** (вместо 20 за 3 мин в `f45`!), живой `bt_kc f46` и `'BluT' heartbeat #1`, **`0` модалок Keychain**!
  - **`0` ошибок `1852797029` CMIO `'nope'`** (снижено со `153` до **`0`**!).
  - **`0` ошибок `Missing executable`**, починен `config/Makefile` `Private.symbolset` под Linux-сборку ядра.
  - Включены **`vayu_wifi_persist=1`** (снят 1-часовой kill-switch `vayu_modem_listen=3600` для `en0`+`awdl0`), **`vayu_en2_isolate=1`**, **`vayu_chg_sdp_cap=1`**, **`vayu_nvt_idle_hz=60`**, `thermal level 0`.

### C. iOS 27 (`i27-f46`) — Прорыв Venus VPU5 M2 `SESSION_OPEN[0] OK`, RUCA v3 `10/10 PASS`, `-26.9 °C` (`55.3 °C`) и `199/205` попаданий шейдерного кэша!
- **Исторический прорыв SM8150 Venus VPU5 M2 (`F46-08`):** устранены все 8 протокольных расхождений HFI с `vayu-r-oss` (запрещённые `0x02006007`/`0x00001002`, `HFI_BUFFER_MODE_DYNAMIC` + `BUFFER_COUNT_ACTUAL`/`BUFFER_SIZE_MINIMUM`, `WORK_ROUTE=2`, `layer_id=0xFF`, 128×32 NV12 DMA, 60B compressed ETB, изоляция `SESSION_ERROR` vs `SYS_ERROR`).
  - Вживую на `11cc4e72`: `HFI: BUFFER_REQUIREMENTS: 7 records` (типы `1,2,4,6,7,8,9`), `LOAD_RESOURCES done: error 0`, `START done: error 0`, **`venus_vt_ctl: SESSION_OPEN[0] OK (sid=0x5e551001, out_min=1048576 bytes)`**!
  - *Честный микро-остаток M2:* ожидание первого закодированного кадра (`FBD wait`) вышло по таймауту с `err=0, core_fault=0` (вероятно, нужен буфер типа `9` `SCRATCH_2` `1 445 888 B`, `min=2`) — ядро чисто освободило сессию без паник, SW-кодек `VCPHEVC` работает штатно.
- **Прорыв `F46-13` (`metal_cc=3` + Zero-PAC + `vayu_en2_isolate=1`):**
  - Восстановлен `metal_cc=3` под пре-сгенерированный кэш из `917` шейдеров -> `HakiosMetal[backboardd 62]`: **`199 hits, 6 misses` (`0.24–3.38 ms` вместо `58.48 s` промаха в `f45`!)**, `cameracaptured`: `82 hits, 2 misses`, `32 presents`!
  - **Температура CPU упала с `82.2 °C` (`level 1`) до `55.3 °C` (`level 0`, `-26.9 °C`!)**.
  - Пересобраны все 17 `f46` `arm64e` бинарников с **`pac_ret=0, pac_call=0`** и Apple `codesign -f -s -` (`flags=0x2`, SHA-256, 16K pages).
  - `netstat -rn` подтвердил `vayu_en2_isolate=1` (`0` маршрутов по умолчанию через `en2`), `Apple USB 05ac:12a8 AFC READ_DIR /` `rc=0` (`7` каталогов), Wi-Fi scan `48 beacons / 34 BSSIDs` + `awdl0` UP.
- **Прорыв `F46-16` (жёсткий RUCA v3 для i16 + i27):** закрыт баг кодов отзыва `SecBase.h` (`errSecCertificateRevoked = -67820`, `errSecTrustSettingDeny = -67654`, 11 `_Static_assert`), двухуровневая проверка запрета/отзыва. Вживую на `i27-f46`: **`RUCA_SELFTEST: 10/10 PASS`** (`qr.nspk.ru` sync+async ALLOW через запиненный Russian Trusted Root CA; `google.com`/`telegram.org`/`apple.com`/`qr.nspk.ru.evil.com`/`1.1.1.1`/`BasicX509`/`custom-pin`/`trust-reuse` — **100% REJECT**, `0` глобальных записей в TrustStore!).
- **Touch ID Goodix GF3626 на iOS 27 (`F46-03`):** вживую `vayu-fp-ta: f46: vayu_fp_bio_ta=1 armed gfvayu TA (scm=1 start=1 cmnlib=1 gf_real=1 region=1 gpfile=2 f45=1)`, `/dev/vayu-fp (0666)` готов.

---

## 3. GitHub и артефакты (0 секретов, 0 бинарников, 0 `._*`, 0 DualSense, без `--force`)

- `nomorecoolnicknames/hackios-xnu-kernel-vayu` (ветка `vayu`): **`528a7d5ed2af0a9d9b9f442f5f1f0011f34f7118`** (`50` исходных файлов ядра, userland и Metal для i16 / i27 / mac13).
- `nomorecoolnicknames/hakios-sm8150` (ветка `main`): полный набор `tools/f46/{r46_01..06, f46_07..17}`, `docs/f46-results.md`, `docs/HARDWARE-OS-MATRIX.md`.
- Скриншоты и фото `f46`:
  - macOS 13.4 полноцветные обои Ventura: [`mac13_f46_shot1_upright.png`](file:///home/vlad/brawl2/f46-work/shots/mac13_f46_shot1_upright.png), [`mac13_f46_shot2_upright.png`](file:///home/vlad/brawl2/f46-work/shots/mac13_f46_shot2_upright.png)
  - macOS 13.4 фото 1x IMX582 + вспышка PM8150L: [`mac13_f46_rear_flash.jpg`](file:///home/vlad/brawl2/f46-work/shots/mac13_f46_rear_flash.jpg)
- Сводная матрица всех модулей и 3 ОС: [`reports/HARDWARE-OS-MATRIX.md`](file:///home/vlad/brawl2/reports/HARDWARE-OS-MATRIX.md)

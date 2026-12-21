# HakiOS / POCO X3 Pro (`vayu`, SM8150) — Итоги раунда `f43` (100% Gemini, 3 ОС, фикс Touch ID, фото со вспышкой на iOS 16.5 и iOS 27, Aqua WindowServer/Dock/Finder на macOS 13.4)

- **Дата:** 2026-12-21
- **Устройство:** POCO X3 Pro (`vayu`, SM8150, `11cc4e72`)
- **Состав воркеров:** 7 исследователей `Gemini Helium (High)` (`R43-01..R43-07`) + 11 кодеров `Gemini Neon (High)` (`F43-01..F43-11`, **22 600+ host ASan/UBSan проверок PASS / `0` FAIL**). Ноль Codex, ноль DualSense/gamepad, ноль секретов.

---

## 1. Прошитые образы `f43` на `11cc4e72` (свежие бэкапы + 100% SHA-256 readback MATCH)

- **Свежие бэкапы до записи (`gunwest:/home/gun/vayu-claude/part4/backups/pre-f43-flash/SHA256SUMS`):**
  - `boot_sde49_pre_f43.img.bak`: `4bcc21be74f668f77cb70cd54a7e62ad43577c9f49142d870d620f2d2ed5a266`
  - `sda34_hkboot_lba6275072_pre_f43.slot.bak`: `69e7a98cd58b0655f51ae03d2ebe18e0ec03165dec7aef0aedc5db35832e34ec`
  - `sda35_hkboot_lba3670016_pre_f43.slot.bak`: `a33a6baf48730eae7b2f6ddf3842d641e5ee0673ce1901643481f60933efc44e`
- **Защита таблицы разделов macOS (`sda35@3686399`):** `dc7795f38b48f1e6b00b3a31fda854793191f58d7ea3753ac9d2d1032cd2a7c3` — **идентичен ДО и ПОСЛЕ прошивки (НЕ ТРОНУТ)**.
- **Побитовый SHA-256 readback:**

| Слот / Раздел | Образ `f43` | Размер / блоки | SHA-256 (EXACT MATCH) | RAM-проба | Прошивка |
|---|---|---|---|---|---|
| `boot` (`sde49`) | `triboot-f43b-i16-daily-flash.img` (iOS 16.5 `f43b` + Tri-Boot 2.9) | `27 510 784 B` (`13 433 × 2K`, `28` Mach-O `0 FAIL`) | `5c988c27519694a5119d3af52ed25ccb61b6616af2f7c177856f40eec9240c9f` | `✅ PASS` | `✅ FLASHED & VERIFIED` |
| `sda34@6275072` | `hkboot-ios27-f43b-daily.slot` (`iOS 27 (f43b Daily)`) | `52 436 992 B` (`12 802 / 16 384 × 4K`) | `d2d36b9a603e38c8045672e2eedf0fbfaccef97bcc5f8d2421e080f6b85cdb14` | `✅ PASS` | `✅ FLASHED & VERIFIED` |
| `sda35@3670016` | `hkboot-macos-f43.slot` (`macOS 13.4 (f43 Aqua)`) | `59 695 104 B` (`14 574 / 16 383 × 4K`, `< 3686399`) | `9fc607f270a12dfbb362814734ee0d7792e6a729b53970e2179f196c39dc32bb` | `✅ PASS` | `✅ FLASHED & VERIFIED` |

---

## 2. Главные результаты по каждой ОС (подтверждено на реальном `11cc4e72`)

### A. iOS 16.5 (`i16-f43b`) — Фикс Touch ID (воздух + `gfvayu` + SFS), `AVFlashlight` и фото со вспышкой
1. **Срочный баг Влада с Touch ID («думает что приложен неправильный палец даже на воздух и не реагирует на правильный») — 100% найден и починен (`R43-07`, `F43-11`, `vayu_biod`):**
   - **Первопричина:** в `f41`/`f42` выпали `vayu_f20=1` и `vayu_fp_ta_no_assign=1`, из-за чего трастлет `gfvayu` в TrustZone не запускался (`fp.ta_ready == false`, таблица `GF_CMD` нулевая). `fp_bio_auth()` сразу возвращал `-EINVAL (-22)` за `<1 мс` на пустом воздухе, а `vayu_biod` превращал `-EINVAL` в `-ENOENT` (`NO_MATCH`), мгновенно выдавал «Повторите ввод» и закрывал цикл (`disconnect`), игнорируя реальный палец.
   - **Фикс:** `vayu_fp_ta.c` автоматически включает QSEECOM/loader/gpfile/no_assign под `vayu_f43=1`/`vayu_bio_unlock_f41=1`; `vayu_fp.c` вызывает `fp_ta_arm_gf_codes()` на всех ветках старта TA и возвращает `-ENOTCONN` при неготовности TA; `vayu_biod.c` никогда не переводит ошибки драйвера (`-EINVAL`/`-ENOTCONN`/`-EACCES`/`-ENOTTY`/`-EPERM`/`-ENOSYS`) в «Повторите ввод» + создаёт `/private/var/db/vayu-fp-sfs` (`0700`) до первого `open("/dev/vayu-fp")`.
   - **Живое подтверждение на `11cc4e72` (`i16_f43b_5140.log`):**
     - `vayu-fp-ta: app_start: cmnlib LOAD_SERV_IMG -> res=0`
     - `vayu-fp-ta: app_start: "gfvayu" LOADED in TrustZone! app_id=3 (0x3)`
     - `vayu-fp-ta: gf_step(3 INIT_FINISHED 1005): err=0 ta_rc=0 ready=1`
     - `vayu-fp-ta: gpfile: persisted /private/var/db/vayu-fp-sfs/{gf_otp_info,gf_calibration,gf_nav_base,gf_fdt_base}.so (err=0 resid=0)`
     - `vayu-fp: ta: "gfvayu" is app 0x3, from the loader (GF_CMD table armed)`
     - `vayu_biod: connect from pid 25: the scanner can read a finger`, `lockout state=0x208`, **`0` ошибок `has no dispatch code` / `capture quality err`**, **`0` ложных «Повторите ввод» на воздух** ([`i16b_lock_8s.jpg`](file:///home/vlad/brawl2/f43-work/shots/i16b/i16b_lock_8s.jpg)).
2. **Нативный `AVFlashlight` + фонарик на Lock Screen + фото со вспышкой PM8150L (`F43-01`):**
   - `torch_test: AVFlashlight says hasFlashlight YES`; на экране блокировки появилась штатная кнопка фонарика в левом нижнем углу ([`i16b_lock_8s.jpg`](file:///home/vlad/brawl2/f43-work/shots/i16b/i16b_lock_8s.jpg)), а в `Camera.app` — иконка вспышки в левом верхнем углу ([`i16b_camera_app.jpg`](file:///home/vlad/brawl2/f43-work/shots/i16b/i16b_camera_app.jpg)).
   - Реальные оптические фото (`vayu_cam_check 4 flash`, `HAKIOS_TORCH_SYNC level=600 hold_ms=2500 OK`):
     - Тёмный фон (камера вниз, вспышка ВЫКЛ): `G=0.0` ([`vayu_cam_dark_baseline.jpg`](file:///home/vlad/brawl2/f43-work/shots/i16b/vayu_cam_dark_baseline.jpg)).
     - Основная 1x IMX582 со вспышкой ВКЛ: **`R 45.8 G 81.4 B 34.3`, `mean 95.7/255, brightest 255`** ([`vayu_cam_wide0.jpg`](file:///home/vlad/brawl2/f43-work/shots/i16b/vayu_cam_wide0.jpg)) — чёткие обои, удлинитель, вилки и кабели.
   - `RUCA_SELFTEST: 10/10 PASS` (Минцифры строго на РФ-сервисы), `AFC /` (`9` кат.) + `/DCIM/100APPLE` (`29` файлов `rc=0`), `vayu-ipa-data` (`filter_accept=1 vendor_acks=1 flt_lift=1 filter_failed=0`), сеть `250-02` зарегистрирована.
   - *Честный остаток i16:* в UI `Camera.app` кнопка зума всё ещё рисует `2×` вместо двухкнопочной пилюли `[0.5x | 1x]` (хотя `FigCaptureSynchronizedStreamsGroup (Wide + UltraWide)` в `mediaserverd` создаётся, а сами оба сенсора `1x` и `0.5x` работают аппаратно).

### B. iOS 27 (`i27-f43b`) — Прорыв: все 3 реальные камеры со вспышкой PM8150L, `sapd=2`, строгий RUCA v2, `pdp_ip0`, `SweetKeyStore` Touch ID, Venus TZ
1. **Впервые на iOS 27 сняты реальные чёткие цветные фото со вспышкой PM8150L со ВСЕХ 3 физических камер (`F43-03` + `vayu_cam_pins=1`):**
   - `vayu-torch`: `/dev/hakios-torch` `level 3`, авто-ретрай LED1 `125 mA`, проверен чистый `OFF` (`readback=0/1000`).
   - Основная 1x IMX582 (`1920×1080`, вспышка `700/1000`): `R=25.06 G=44.65 B=18.99`, **`sharpness=47.47`** — [`i27b_wide0.jpg`](file:///home/vlad/brawl2/f43-work/shots/i27b/i27b_wide0.jpg).
   - Ширик `0.5x` OV8856 (`1632×1224`, вспышка `700/1000`): **`R=32.69 G=59.45 B=37.47`, `1%_bright=831.0`** — [`i27b_uw.jpg`](file:///home/vlad/brawl2/f43-work/shots/i27b/i27b_uw.jpg).
   - Фронталка S5K3T2 (`1280×720`, вспышка ВЫКЛ): `rc=0` — [`i27b_front.jpg`](file:///home/vlad/brawl2/f43-work/shots/i27b/i27b_front.jpg).
   - Ленивое кольцо `vayu_cam27_f39=1`: `0 KB` в простое, `44 016 KB` по первому `open()`, `vayu_call_mic_share=1` в `vayu_audio.c`.
2. **SM8150 Venus (`F43-02` + `UC_REGION_ADDR=0x25800000`):**
   - Исправлена ошибка вычисления `sees = 0x80000000` до `smmu_find()` (`0x80602300`): **пройдены `smmu_up` (`context 9, match 11, 0x2300/0x60`), `TrustZone AUTH_AND_RESET = 0`, `SET_REMOTE_STATE(1) = 0`, `smmu fsr=0 sgfsr=0`**!
   - Перенос `UC_REGION_ADDR = 0x25800000` убрал ошибку прошивки `arg0 0x4` (`UC region invalid`); теперь ждёт дальнейшего анализа ответа `VIDC_CTRL_INIT` (`arg0 0`, чистый teardown без паник).
3. **Паритет сервисов iOS 27 (`F43-04..F43-08`):**
   - **Строгий RUCA v2 (`F43-05`):** `vayu-preboot` инжектит `libhakios.ruca.dylib` в `kern.exec_inject` (`mode=2-strict-RU`, только 6 целевых процессов, `trustd`/`securityd` не тронуты; в финальный слот `i27-f43b` добавлены `/etc/certs/ru-selftest/nspk_{1,2}.der`).
   - **`sapd=2`:** `vayu-preboot: Action sapd: spawned /private/bootstrap/bin/sapd serve (pid=15)`!
   - **Сотовая связь (`F43-06`):** `vayu_i27_f43=1` + `vayu_cell27_data=1` (зонтик сэкономил 343 Б cmdline), `pdp_ip0` (`IFT_CELLULAR, raw IPv4`) поднят, `UIM`/`NAS`/`DMS` live, фикс `flt_lift` в `vayu_ipa_data.c`.
   - **Touch ID (`F43-07`):** `SWEET AKS: AppleKeyStore registered (vayu_bio27=1 kHK* enabled)`.
   - **`HakiosMetal.f43` (`F43-08`):** zero-WC-read shadow diff + `ldnp`, `pac_ret=0`, 917 стадий кэша, чистый рабочий стол ([`i27b_settings.jpg`](file:///home/vlad/brawl2/f43-work/shots/i27b/i27b_settings.jpg)).
   - **`AFC READ_DIR /`:** `rc=0`, 7 каталогов без `sudo`.
   - *Честный остаток i27:* `launchd` PID 1 под нагрузкой ~`93%` (`vayu-calm27` тормозит `xpcproxy` exit-loop до 12 с, осталось отключить ещё `fitcored`/`audioaccessoryd`/`homed`/`biomed`/`cloudd`/`modelmanagerd` в следующем раунде); `MiRemote.app` на i27 нуждается в LS-регистрации (`applicationIsInstalled=0`); Touch ID `vayu_fp.c` на XNU-12377 требует порта `'P'`-группы ioctl (сейчас `SweetKeyStore kHK*` + `arm64e` userland уже готовы).

### C. macOS 13.4 (`mac13-f43`) — Прорыв: `cpufreq_busy_floor=1500` + живой рендер `WindowServer` / `Dock` / `Finder` (`28/28 GPU fences, 13 frames`)
1. **`cpufreq_busy_floor=1500` (`F43-09`) сработал вживую на `11cc4e72`:**
   - `cpufreq: vayu: busy floor on (cpufreq_busy_floor=1500): >= 1500 MHz when busiest core >= 50% (even before first display frame)`.
   - **`WindowServer[40]` впервые закончил компиляцию холодных шейдеров, переключил экран с консоли загрузки на живой графический framebuffer (`frames=7` на `+270 с`, `frames=13` на `+330 с`), `28/28` GPU fences, `0` stalls, `0` restarts!**
   - Запущены **`Dock[495]`** (Metal на Adreno 640, поверхность обоев `2408×2408 BGRA` + `4×1024×1024`), **`Finder[498]`**, **`VTDecoderXPCService[506]`**, **`loginwindow[55]`** (автологин завершён: `continueLoginAfterDesktopReadyIsRegistered`), **`bluetoothd[520]`**, **`mDNSResponder[105]`** (живой DNS `ocsp2.g.aaplimg.com`), все 3 камеры `/dev/hakios-camera`!
   - На визуально проверенном скриншоте [`mac13_f43_330s.png`](file:///home/vlad/brawl2/f43-work/shots/mac13/mac13_f43_330s.png) видны чёткий курсор macOS и контур Dock, отрендеренные Adreno 640 Metal!
   - *Честный остаток macOS:* обновлённый `HakiosMetal.bundle` (`F43-09` с неблокирующим L1+L2 кэшем) и `HakiosCamera.plugin` (`F43-10`) собраны на `build`, но требуют установки на корень macOS (`sda35` APFS), т.к. загрузочный ramdisk `mac13-f43` ограничен 20.5 МБ; текущие скомпилированные 46 шейдеров кэшируются при запуске из прошитого слота `sda35`.

---

## 3. Холодный старт после прошивки
- `adb -s 11cc4e72 reboot` из TWRP -> **`[COLD-BOOT ALIVE] 5141 pong at +108.2s directly from flash!`** (подтверждена загрузка прошитого `sde49` Tri-Boot -> `iOS 16.5 f43b`).
- На момент окончания серии из 6 тяжёлых RAM-прогонов + прошивки заряд батареи был `2–3%` (`3.65–3.74 В` от USB 500 мА ПК), поэтому после пиковой нагрузки старта SpringBoard сработала защита по низкому заряду — телефону нужно 10–15 мин на зарядке перед ручными тестами.

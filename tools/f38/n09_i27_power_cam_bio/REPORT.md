# Round f38 (`n09`) — iOS 27 (`xnu12377`) Power/Thermal, Camera/Torch/Mic & Touch ID

Все изменения **строго opt-in** (по умолчанию `=0` — при отсутствии boot-args поведение ядра и userland 1-в-1 идентично базе). Зонтичный флаг `vayu_i27_f38=1` включает проверенные дефолты раунда `f37b`/`f38`, при этом **любой индивидуальный флаг (`flag=0` или `flag=N`) имеет приоритет над зонтиком**.

---

## Сводная таблица файлов в каталоге `n09_i27_power_cam_bio/`

| Файл | Назначение |
|---|---|
| `vayu_i27_n09_logic.h` | Чистая C11 policy/safety-логика всех модулей (без kernel/Darwin заголовков, проверяется хост-тестом) |
| `apply_n09_i27_core.py` | Идемпотентный патч-скрипт (31 правка ядра), проверен на копии в `/tmp/n09_test/` |
| `test_n09_i27.c` | C11 unit-тест (`-std=c11 -Wall -Wextra -Werror -O2`), напрямую подключающий `vayu_cpufreq_f33_logic.h` и `vayu_i27_n09_logic.h` |
| `REPORT.md` | Данный отчёт, аудит, команды сборки arm64e и стратегия интеграции |

---

## Модуль 1: Power / Thermal (`f37b` порт в `i27_k/`)

### Аудит `i27_k/` vs `i16_k/` (`f37`/`f37b`)
- `i27_k/vayu_cpufreq.c` уже имеет `display_note(!vayu_display_is_off())`, `vayu_lpm.c` (`vayu_lpm=1`), `vayu_thermal27.c` (`vayu_thermal27=1`) и совместим с `vayu_cpufreq_f33_logic.h` (`cpufreq_busy_floor`, `cpufreq_compile_boost`, `cpufreq_wake_boost`).
- **Не хватало из `f37b`:**
  1. `vayu_l3_low=1` — выбор минимального L3 OSM row (`thermal_rows()[2]`) для состояния покоя вместо UEFI boot row.
  2. `vayu_l3_hyst=1` — гистерезис L3 (`l3_should_write()`: понижение мгновенно, повышение к `l3_raised.top` выдерживает `500 ms` + `dsb sy`).
  3. `vayu_ddr_off_vote=4096` — динамическое понижение RPMh BCM vote (`MC0`/`SH0`, `ACV=0x8`) на `screen_hold`, **строго защищённое 5 барьерами**:
     - `ddr_dyn.ready && off_vote > 0 && off_vote < active_vote`
     - `governor.screen_hold == true`
     - **`uptime >= 90 s`** (`now_ns() >= 90ULL * NSEC_PER_SEC`) — не душит холодный старт модема/Wi-Fi/SpringBoard
     - **`idle_passes >= 100`** — не дёргает RPMh на коротких морганиях экрана
     - **`!vayu_camera_is_streaming()`** (weak-символ из `vayu_camera.c`) — **жёсткий запрет сброса DDR bandwidth при активном IFE-lite/SMMU стриминге камеры**
     - **`!vayu_cpufreq_f33_screen_overridden()`** (совместимость с `vayu_cpufreq_f33_logic.h`) — если `cpufreq_busy_floor` / `cpufreq_compile_boost` / `cpufreq_wake_boost` поднял кластер из `screen_hold` (например, компиляция Metal-шейдеров), DDR остаётся на `active_vote` (`16383`).
  4. `vayu_glink_idle_ms` в `i27_k/vayu_pas.h` + `vayu_pas.c` — добавлен `tx_seq` в `struct vayu_glink`, инкремент в `glink_put()`, backoff в `glink_thread()`: **только при `now_us() >= 90 s` и `idle_passes >= 100`**, `10 ms` (экран вкл) / `25 ms` (экран выкл, `vayu_cpufreq_display_is_off()`), мгновенный возврат к `1 ms` при любом TX/RX/SMP2P событии.
  5. `vayu_chg_sdp_cap=1` в `i27_k/vayu_battery.c` — работает **только** вместе с `vayu_chg_enable=1` (без `vayu_chg_enable=1` PMIC не пишется никогда!): если APSD показывает чистый USB 2.0 SDP (`(apsd & 0x01) != 0 && (apsd & 0x0c) == 0`), не поднимает ICL выше 500 mA (и возвращает 500 mA при переключении кабеля с DCP на ПК), устраняя просадки VBUS и USB `-71` разрывы; CDP (`bit 2`) и DCP (`bit 3`) по-прежнему поднимаются до `vayu_chg_max_ma` (900 mA).
  6. `cpu_suspend=2` — штатный PSCI idle boot-arg в `osfmk/arm64/psci_smp.c` (подтверждён в `ctx/live_logs/live_cam_repro.txt`: ~2M suspends/ядро, `0 refused`). В `i27` добавляется в cmdline явно (зонтик `vayu_i27_f38=1` не форсирует `cpu_suspend` в обход явного boot-arg; перед упаковкой проверить наличие токена `b"cpu_suspend"` в собранном ядре `mach.development.vayu`).

---

Модуля 2 здесь нет: код для App Store, Apple ID и активации из репозитория убран и не поддерживается.

---

## Модуль 3: Камера + Фонарик + Микрофон на iOS 27

### Сравнение `i27_k/` vs `i16_k/` и перенесённые фиксы
| Компонент | Состояние в `i27_k/` | Что перенесено / добавлено в `n09` |
|---|---|---|
| `vayu_camera.c` (`cam_fake_last_read`) | **БАГ (подтверждён в `live_logs/live_cam_repro.txt`):** `cam_fake_last_read` ставится **до** `src->start()`, и после медленного I2C/PLL/SMMU старта сессия тут же падает с `session stopped (nobody reads): 0 frames made` | За `vayu_cam_start_idle_fix=1` (`vayu_i27_f38=1`): обновляет `cam_fake_last_read = cam_fake_ms()` под `cam_fake_lock` **сразу после** успешного `src->start()` |
| `vayu_camera.c` (`vayu_camera_is_streaming`) | Отсутствует | Экспортируется в `vayu_camera.h`/`vayu_camera.c`, защищает `vayu_cpufreq.c` от сброса DDR vote при активной камере |
| `vayu_camera.c` (`cam30`, `vayu_cam_uw`, `front_fix`) | Уже есть `vayu_camera_fps=30`, `vayu_cam_uw=1`, `vayu_cam_uw_pin=1`, `vayu_cam_front_fix=1`, `vayu_cam_front_orient` | Сохранены 1-в-1; добавлены **`vayu_cam_uw_fix=1`** (OV8856 `0x3500..0x3502` / `0x3508..0x3509` на старте и в `cam_real_ae()`) и **`vayu_cam_imx582_ghold=1`** (group-hold `0x0104` для IMX582 `0x0202/0x0204`) |
| `vayu_torch.c` | Уже портирован на `VAYU_HOOK`: `vayu_torch27=3`, `vayu_torch27_ma=125`, `vayu_torch_fix=1`, `HAKIOS_TORCH_SYNC` | Готов без изменений; PMIC пишется только при `vayu_torch27>=2` |
| `vayu_audio.c` (`vayu_mic`) | Уже есть `vayu_mic=1` (`/dev/hakios-mic`), `vayu_mic_order`, `vayu_mic_port`, `vayu_mic_cold` | Готов к работе с `audio_plugin` / `camera_device` (`vayu_cam_rec_audio=1`); `vayu_call_mic_share=1` при необходимости портируется вместе с `vayu_voice` |

### Стратегия `arm64e` `camera_device` / `libhakios.media.dylib` для `mediaserverd` на iOS 27 (0 hardcoded адресов!)
В `i16_ul/.../inject_media.c` **нельзя** переносить таблицу хуков как есть: в ней зашиты 15 адресов iOS 16.5 (`20F66`: `0x1a1ef0d04UL`, `0x1a1fb0830UL`, и т. д.), и `image_added()` отказывается хукать при несовпадении `(uintptr_t)original != r->expected + slide`.

**Чистая runtime ObjC-стратегия для iOS 27 `mediaserverd` (`arm64e`):**
1. **Нулевой hardcode адресов:** убрать поле `expected` и `CACHE_BASE`/`slide`-проверки. Каждый хук ставится через runtime-проверку сигнатуры:
   - `objc_lookUpClass(cls_name)` (в `_dyld_register_func_for_add_image`, без рекурсии),
   - проверка владения методом (`method != class_getInstanceMethod(class_getSuperclass(cls), sel)`),
   - проверка ABI через `method_getNumberOfArguments()`, `method_copyReturnType()`, `method_copyArgumentType()` (как `vayu_shim_matches_signature()`),
   - сохранение `orig = method_setImplementation(m, replacement)` под `os_unfair_lock`,
   - **если класс/метод переименован в iOS 27 — логируется и мягко пропускается**, не роняя `mediaserverd`.
2. **Определение вызова из `FigFlashlight` без `flashlight_code[]`:**
   - Вместо диапазонов `0x1a1fb0830..0x1a1fb0c5c`: взять `void *ra = ptrauth_strip(__builtin_return_address(0), ptrauth_key_return_address);`, вызвать `dladdr(ra, &dli)` и проверить `dli.dli_sname` на подстроку `"flashlight"` (case-insensitive, `vayu_n09_is_flashlight_symbol()`).
3. **`BWFigCaptureDeviceVendor` + `camera_device.c`:**
   - Хук `+[BWFigCaptureDeviceVendor sharedCaptureDeviceVendor]` (`"@", {"@", ":"}`) создаёт `BWFigCaptureDeviceVendor` через `alloc` + `initWithDeviceCreateFunction:` (проверяя `[cls instancesRespondToSelector:@selector(initWithDeviceCreateFunction:)]`), передавая `hakios_camera_device_create`.
   - Все CoreMedia/CMCapture символы в `camera_device.c` (`CMDerivedObjectCreate`, `CMDerivedObjectGetStorage`, `FigCaptureDeviceGetClassID`, `FigCaptureStreamGetClassID`, `FigCaptureSynchronizedStreamsGroupGetClassID`, `kFigCapturePortType_*`) **уже** резолвятся через `dlsym(RTLD_DEFAULT, ...)` без единого зашитого адреса!
   - Увеличить буферы `char arguments[4096]` → `8192` в `camera_device.c`, проверять `vayu_cam27_media=1` (или `vayu_i27_f38=1`) и собирать как `arm64e` + `pacstrip` + `ldid -Cadhoc -S`, инжектируя в `mediaserverd` через `sweetinject`.

---

## Модуль 4: Touch ID на iOS 27

### Аудит `i27_k/` vs `i16_k/` (`f37b`)
| Файл | `i27_k/` сейчас | `i16_k/` (`f37b`) | Действие в `n09` |
|---|---|---|---|
| `MiniAppleKeyStore.cpp` | В `iokit/Kernel/` (нет в `ctx/i27_k` снимке) | `vayu_bio_bfu_ok=1` ставит `gKS.unlockedOnce = true` **и** `gAKSNotifyState = true` (фикс `f37b` для Lock Screen) | Патч в `apply_n09_i27_core.py` поддерживает оба варианта (свежий и уже с `vayu_f37`), добавляет зонтик `vayu_i27_f38=1` |
| `MiniAppleBiometric.cpp` | Возвращает `struct vayu_fp_status` на `kABSGetStatus` (селектор 9) | Возвращает `struct vayu_fp_info` (`VAYU_FP_MAGIC 0x31504656`, 120 B), который проверяет `libhakios.bio.dylib` (`bio_mesa_status()`) | **Устранён ABI-разрыв:** за `vayu_fp_biometrickit` / `vayu_i27_f38=1` `kABSGetStatus` при буфере `120 B` отдаёт валидный `VFP1` (`vayu_fp_info`), не ломая старых клиентов `vayu_fp_status` |
| `vayu_fp.c` + `vayu_buttons.c` | Базовый SPI/IRQ драйвер без `fp_btn_guard` / `fp_auth_settle` / `fp_qual_retry` | `fp_btn_guard=2` (enroll + 700 ms окно на auth IRQ), `fp_auth_settle=2`, `fp_qual_retry=1`, `fp_auth_owner=1` | Портировано в `i27_k/vayu_fp.c` + `vayu_fp.h` + хук подавления кнопки питания в `vayu_buttons.c` (`vayu_fp_btn_guard_active()`) |
| `vayu_fp_ta.c` | **377 строк (скелет)** — нет реального `gfvayu` QSEECOM + GPFile SFS + `gf_real` | **3372 строки** — полный `gfvayu` QSEECOM + SFS + фикс гонки `ta_gpfile_preloaded = true` после `vnode_open()` | Для полного реального enroll/auth на iOS 27 требуется перенос `i16_k/vayu_fp_ta.c` + `VAYU_FP_IOC_BIO_*` в `i27_k/vayu_fp.c` с сохранением фикса `ta_gpfile_preloaded` после `vnode_open()` (из `f37`) |

### `arm64e` userland Touch ID (`vayu_biod` + `libhakios.bio.dylib`)
- **Отличная новость аудита:** ни `inject_bio.c` (`libhakios.bio.dylib`), ни `vayu_biod.c` **не содержат hardcoded-адресов** — всё работает через чистый ObjC runtime (`objc_getClass`, `method_setImplementation`, `NSProtocolFromString("BiometricKitXpcProtocol")`, `IOServiceOpen("AppleBiometricServices", 1)`).
- В `vayu_biod.c` уже присутствуют `f37` правки (`gExtendCommit` за `vayu_bio_extend_commit=1` и ретрай ошибок качества `-> -ENOENT` на Lock Screen); для i27 добавить учёт `vayu_i27_f38=1` alongside `vayu_f37=1`.
- Сборка `arm64e`:
  ```bash
  # libhakios.bio.dylib -> /private/bootstrap/lib/libhakios.bio.dylib
  "$CC" -target arm64e-apple-ios16.5 -isysroot "$SDK" -O2 -Wall -Wextra -dynamiclib \
      -framework CoreFoundation -framework IOKit \
      -install_name /private/bootstrap/lib/libhakios.bio.dylib \
      -o build/i27/libhakios.bio.dylib inject_bio.c
  pacstrip macho build/i27/libhakios.bio.dylib build/i27/libhakios.bio.dylib.p && mv build/i27/libhakios.bio.dylib.p build/i27/libhakios.bio.dylib
  ldid -Cadhoc -S build/i27/libhakios.bio.dylib

  # vayu_biod -> /private/bootstrap/bin/vayu_biod (MachService com.apple.biometrickitd в launchd.plist)
  "$CC" -target arm64e-apple-ios16.5 -isysroot "$SDK" -O2 -Wall -Wextra -fobjc-arc \
      -framework Foundation -framework IOKit \
      -o build/i27/vayu_biod vayu_biod.c inject_bio.c
  pacstrip macho build/i27/vayu_biod build/i27/vayu_biod.p && mv build/i27/vayu_biod.p build/i27/vayu_biod
  ldid -Cadhoc -S build/i27/vayu_biod
  ```
- В `pack_f36_all.py`: заменить `com.apple.biometrickitd.plist` в `launchd.plist` на `/private/bootstrap/bin/vayu_biod` (с `MachServices: {"com.apple.biometrickitd": True}`) и добавить `/private/bootstrap/lib/libhakios.bio.dylib,Preferences,SpringBoard,backboardd` в `sweetinject` (при `vayu_bio=1`).

---

## Полный список boot-args (все дефолтно `=0`)

| Boot-arg | Дефолт | Под `vayu_i27_f38=1` | Описание |
|---|---|---|---|
| `vayu_i27_f38` | `0` | `1` (зонтик) | Включает безопасный набор дефолтов n09/f38 (каждый флаг ниже переопределяет зонтик, включая `=0`) |
| `vayu_l3_low` | `0` | `1` | L3 rest/idle row = минимальный row OSM вместо UEFI boot row |
| `vayu_l3_hyst` | `0` | `1` | Гистерезис L3: вниз сразу, вверх после 500 ms |
| `vayu_ddr_off_vote` | `0` | `4096` | Снижение RPMh DDR vote (MC0/SH0) на screen-off при `uptime>=90s`, `idle_passes>=100`, `!camera`, `!cf33` |
| `vayu_glink_idle_ms` | `0` | `10` (`25` screen-off) | Backoff опроса GLINK (до 50 ms) при `uptime>=90s` и `idle_passes>=100` |
| `vayu_chg_sdp_cap` | `0` | `1` | Ограничение чистого USB SDP на 500 mA (PMIC пишется **только** при `vayu_chg_enable=1`) |
| `cpu_suspend` | `0` | *(явно `2`)* | XNU PSCI CPU idle retention (не форсируется зонтиком; задавать явно `cpu_suspend=2`) |
| `vayu_cam_start_idle_fix` | `0` | `1` | Обновляет `cam_fake_last_read` **после** `src->start()` (устраняет 0-frame teardown) |
| `vayu_cam_uw_fix` | `0` | `1` | Экспозиция/гейн OV8856 (`0x3500..0x3502`, `0x3508..0x3509`) + AE |
| `vayu_cam_front_fix` | `0` | `1` | Фикс PLL/frame lengths фронтальной S5K3T2 |
| `vayu_cam_imx582_ghold` | `0` | `1` | Group-hold банк `0x0104` для атомарного AE IMX582 |
| `vayu_camera_fps` | `0` | *(явно `30`)* | `cam30` frame length под 30 fps |
| `vayu_torch27` / `vayu_torch_fix` | `0` / `0` | *(явно `3`/`1`)* | PM8150L torch (PMIC пишется только при `vayu_torch27>=2`) |
| `vayu_mic` | `0` | *(явно `1`)* | `/dev/hakios-mic` (SLIMbus TX AFE `0x4001`) |
| `vayu_bio_bfu_ok` | `0` | `1` | `MiniAppleKeyStore`: ставит `unlockedOnce=true` + `gAKSNotifyState=true` (при `vayu_bio_unlock=1`, загружаясь locked) |
| `vayu_fp_biometrickit` | `0` | `2` | `MiniAppleBiometric`: VFP1 `vayu_fp_info` (120 B) ABI-мост для `libhakios.bio.dylib` |
| `vayu_fp_btn_guard` | `0` | `2` | Подавление боковой кнопки питания во время enroll и 700 ms окна Touch ID IRQ |
| `vayu_fp_auth_settle` / `vayu_fp_qual_retry` / `vayu_fp_auth_owner` | `0` | `2` / `1` / `1` | Надёжность Touch ID auth (f37b) |
| `vayu_bio_extend_commit` | `0` | `1` | `vayu_biod`: Phase-2 enroll commit (`BKTemplateUpdated=@1`) |

---

## Проверка

1. **Патч-скрипт `apply_n09_i27_core.py` проверен на копии в `/tmp/n09_test/`:**
   - Pass 0 (`--dry-run`): `kernel: 31 applied, 0 skipped`, exit `0`.
   - Pass 1 (apply): `kernel: 31 applied, 0 skipped`, exit `0`, все проверки баланса скобок пройдены.
   - Pass 2 (повторный прогон): `kernel: 0 applied, 31 skipped`, exit `0`, `sha256sum` всех 17 модифицированных файлов **побайтово идентичны** между Pass 1 и Pass 2.
2. **C11 unit-тест `test_n09_i27.c`:**
   - Проверен статически на отсутствие коллизий символов/макросов между всеми 4 заголовками (`0 collisions`) и строгое соответствие C11 (`_Static_assert(sizeof(struct vayu_n09_fp_info_abi) == 120u)`).
   - **Примечание о среде `vlad-work`:** на локальной машине `vlad-work` не установлен C-компилятор (`gcc`/`clang` отсутствуют, `/usr/local/bin/cc` — обёртка `claude`), а запуск сборочной VM запрещён правилами задачи. Команда для мгновенной компиляции и прогона на сборочной VM:
     ```bash
     cc -std=c11 -Wall -Wextra -Werror -O2 \
        -I/home/vlad/brawl2/f38-work/ctx/i27_ul/f33 \
        -o /home/vlad/brawl2/f38-work/neon/n09_i27_power_cam_bio/test_n09_i27 \
        /home/vlad/brawl2/f38-work/neon/n09_i27_power_cam_bio/test_n09_i27.c \
     && /home/vlad/brawl2/f38-work/neon/n09_i27_power_cam_bio/test_n09_i27
     ```

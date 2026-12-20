# HakiOS / POCO X3 Pro (`vayu`, SM8150) — Полная сводная матрица статусов всех чипов, модулей, компонентов и функций на 3 ОС

- **Актуально на:** 2026-12-20 (**раунд `f42` RAM-проверен на всех 3 ОС, ПРОШИТ во все 3 слота на реальном `11cc4e72` с 100% SHA-256 readback, холодный старт из флеша подтверждён, `sda35@3686399` не тронут `dc7795f38b48f1e6…`**)
- **Устройство:** POCO X3 Pro (`vayu`, Qualcomm SM8150 / Snapdragon 860, 6/8 ГБ RAM, UFS 3.1, серийный `11cc4e72`)
- **Прошитые образы `f42` на `11cc4e72` (100% SHA-256 readback MATCH + бэкапы в `gunwest:~/vayu-claude/part4/backups/pre-f42-flash/`):**
  - **iOS 16.5 (`i16-f42`, `boot`/`sde49`):** `triboot-f42-i16-daily-flash.img` (`2000879d94b4d639…`, `28/28` 16K `CS_ADHOC`) — **Apple USB `05ac:12a8` AFC `READ_DIR --list` (45 файлов `/DCIM/100APPLE` без `sudo`!)**, **строгий RUCA v2 fail-strict при `EPERM` (`10/10 PASS`)**, честный `vayu-ipa-data` (`filter_accept=1 vendor_acks=1 flt_lift=1 filter_failed=0`), `MiRemote.f41` (`253 168 B`) авто-обновлён, `ctshimd` async `bootpd`, нативный скринкаст `◉` → HEVC MP4 (`7.3 МБ/с`), Touch ID без назойливого пароля, GPU `257 MHz` idle, `0` крашей `mobileactivationd`.
  - **iOS 27 (`i27-f42b`, `sda34@6275072`):** `hkboot-ios27-f42-daily.slot` (`6a545fdccaaccdef…`, `10 922/16 384` бл.) — **SM8150 Venus mode 4 19/19 шагов питания (`hw=0x5010002f`)**, **AFC `READ_DIR /` (`7` каталогов `rc=0`)**, **`launchd` PID 1 `111.8% → 78.9–89.4%`** (16 crash-looper'ов выключены + exit-pacing), **`HakiosMetal.f42` (`pac_ret=0`, `GPU busy 2 ms`, `draw 0.95 ms`, Liquid Glass обои без чёрных полос)**, `vayu_prefs27 (f42)`, нативный скринкаст `◉` → `1080×2400` HEVC MP4 (`6.8 МБ/с`, `0` WDT), `Wi-Fi en0 UP` + `bluetoothd[mobile]` + `sharingd` + `rapportd` + SIM slot 2 `READY`.
  - **macOS 13.4 (`mac13-f42b`, `sda35@3670016`):** `hkboot-macos-f42.slot` (`e19f79e6fa81b8ea…`, `14 574/16 383` бл., `< 3686399`) — **фикс `F42-10` `getattrlistbulk()` `MNT_UNION` (`bulk=4`) разблокировал `/System/Library/LaunchDaemons`: впервые запущены `WindowServer[40]`, `loginwindow[54]`, `cfprefsd[53]`, `opendirectoryd[41]`, `powerd[35]`, `mDNSResponder[121]` (живой DNS по Wi-Fi), `bluetoothd[308]`**, **`WindowServer[40]` рендерит `1080×2400` Metal на Adreno 640 (`gpu=2/2`, 32 шейдера, `0` stalls)**, `05ac:12a8` USB mux + `5141 recovery` BCB → TWRP за `+15 с`.
- **Подробный отчёт раунда `f42`:** [`reports/f42-results.md`](file:///home/vlad/brawl2/reports/f42-results.md)

### Легенда честности (строго по факту)
- **`✅ LIVE`** — доказано на реальном `11cc4e72` (подтверждено живыми логами `5140`/`5143`, Apple USB `05ac:12a8` обменом, визуально проверенными скриншотами `eyes` или видео).
- **`⚠️ PARTIAL`** — работает частично, либо есть конкретный остаточный блокер / нужен полевой тест (указан прямо в строке).
- **`🔧 IN KERNEL`** — драйвер/код в образе или слоте, выключен по умолчанию (opt-in `=0`) либо ждёт проверки в прошитом слоте.
- **`❌ BLOCKED`** — не реализовано либо аппаратно/криптографически невозможно на этом железе.

---

## 1. SoC, CPU, Память, Питание, Термо и Хранилище

| Чип / Подсистема | Драйвер / Компонент | iOS 16.5 (`f42`, **FLASHED**) | macOS 13.4 (`f42b`, **FLASHED**) | iOS 27 (`f42b`, **FLASHED**) | Сверка по факту (`f42`) |
|---|---|---|---|---|---|
| **Qualcomm SM8150 Kryo 485** | 8 ядер SMP + `cpu_suspend=2` | `✅ LIVE` (8 ядер, PSCI power-collapse) | `✅ LIVE` (8 ядер, `cpu_suspend=2`) | `✅ LIVE` (7 ядер `vayu_smp=1`) | Стабильно на 3/3 ОС |
| **CPUfreq + L3 + Thermal + Сон + `launchd` CPU** | `vayu_cpufreq.c`, `vayu_i16_power_save=1`, `vayu_calm27=2`, `vayu_launchd_merge.f42` | `✅ LIVE` (GPU `257 MHz` idle, `L3 -> 300 MHz`) | `✅ LIVE` (`vayu_l3_low=1`, `vayu_gpu_idle=1`, `powerd[35]`) | `✅ LIVE` сон/пробуждение + `launchd` **`111.8% → 78.9–89.4%`** (16 looper'ов выкл. + exit-pacing) | Заметное снижение нагрузки PID 1 на i27, `0` WDT при сне |
| **Зарядка PM8150B + Fuel Gauge** | `vayu_battery.c` (`900 mA`, `vayu_chg_enable=1`) | `✅ LIVE` (`900 mA`, SDP-cap `500 mA` на USB-порту ПК) | `✅ LIVE` (`900 mA`) | `✅ LIVE` (`vayu_battery27_pack=1`) | Работает на 3/3 ОС |
| **UFS 3.1 + APFS/HFS+ + Tri-Boot 2.9 + BCB** | `vayu_ufs.c`, `hakios_ufs_bcb_get/set`, `boot_menu29=1` | `✅ LIVE` (`sde49`, холодный старт +58 с) | `✅ LIVE` (`sda35@3670016`, `5141 recovery` → TWRP `+15 с`) | `✅ LIVE` (`sda34@6275072`, BCB OK) | Все 3 слота прошиты и проверены SHA-256 readback; `sda35@3686399` не тронут |
| **TrustZone / QSEECOM / PIL** | `vayu_scm.c`, `vayu_pas.c` (`pas_inflight`) | `✅ LIVE` (`adsp`, `modem`, `zap`, `gfvayu` TA) | `✅ LIVE` (`adsp`, `modem`, `zap`) | `✅ LIVE` (`adsp`, `modem`, `zap`, Venus PAS ID 9) | `0` гонок PIL ↔ TA |

---

## 2. Дисплей, Тачскрин, Обои, Графика (Adreno 640 / Metal) и Нативный скринкаст `◉`

| Чип / Подсистема | Драйвер / Компонент | iOS 16.5 (`f42`, **FLASHED**) | macOS 13.4 (`f42b`, **FLASHED**) | iOS 27 (`f42b`, **FLASHED**) | Сверка по факту (`f42`) |
|---|---|---|---|---|---|
| **Панель NT36672C 120 Гц + VSYNC + WLED** | `vayu_vsync.c`, `vayu_wled.c`, `vayu_mdp.c` | `✅ LIVE` (`120 Гц`, `0` late) | `✅ LIVE` (`120 Гц`, `1080×2400` WindowServer) | `✅ LIVE` (`85.6–107.6 FPS`, `GPU busy 2 ms`, `draw 0.95 ms`) | Плавно на 3/3 ОС |
| **Тачскрин 240 Гц + 5-finger exit + Trackpad** | `vayu_nvt.c` (`vayu_5finger_exit=1`, `vayu_mac_trackpad=1`) | `✅ LIVE` | `✅ LIVE` ядро (`vayu_mac_trackpad=1`) · `⚠️ PARTIAL` проверить курсор после прогрева шейдеров `WindowServer` из флеша | `✅ LIVE` | Надёжно на i16/i27 |
| **Adreno 640 + `HakiosMetal.f42` + Обои Liquid Glass + macOS Aqua** | `vayu_adreno.c`, `HakiosMetal.f42`, `vfs_attrlist.c` (`F42-10`) | `✅ LIVE` (Pro NEON blur, `257 MHz` idle) | `✅ LIVE` **`WindowServer[40]` + `loginwindow[54]` + Metal (`gpu=2/2`, 32 шейдера, `0` stalls)** · `⚠️ PARTIAL` первый кадр Aqua ждёт холодного старта из прошитого слота (на RAM-пробе 220 с не хватило на все холодные шейдеры) | `✅ LIVE` (`HakiosMetal.f42` `pac_ret=0`, `hm_gmem_draws=24`, `ShaderL1Cache(256)`, чистые обои Liquid Glass, `0` чёрных полос) | Главный прорыв macOS — `F42-10` снял 4-раундовый блок `MNT_UNION` в `getattrlistbulk`! |
| **Системный скринкаст кнопкой `◉` (`replayd` → `DCIM`) + выгрузка по Apple USB** | `libhakios-replay`, `VayuFBFeed`, `localmux`, `VCPHEVC`, AFC | `✅ LIVE` ([`i16_f41_cc_usb.mp4`](file:///home/vlad/brawl2/reports/videos/f41/i16_f41_cc_usb.mp4), `319/319` кадров, `7.3 МБ/с`) | `❌ BLOCKED` | `✅ LIVE` ([`i27_f41b_cc_usb.mp4`](file:///home/vlad/brawl2/reports/videos/f41/i27_f41b_cc_usb.mp4), `169/169` кадров, `1080×2400` HEVC, `0` WDT, `6.8 МБ/с`) | Работает на обеих iOS |
| **Аппаратный видеокодек SM8150 Venus (`VPU`)** | `vayu_venus.c` (`mode 4`, `F42-06`) | `❌ BLOCKED` (работает SW `VCPHEVC`) | `❌ BLOCKED` | `⚠️ PARTIAL` (**ПРОЙДЕНЫ ВСЕ 19/19 ШАГОВ ПИТАНИЯ**: `PLL0`, `mvsc`/`mvs0` GDSC, `0xb024 -> 0x4221`, MMCC ACK, `wrapper hw=0x5010002f`; чистый teardown на TZ-защищённом `smmu smr 0x820`) | Питание/клоки/HFI Venus побеждены 19/19; Apps SMMU SMR закрыт TrustZone |

---

## 3. Связь: USB (Отладка + Apple iTunes Sync), Wi-Fi, Bluetooth, AirDrop, Hotspot, Модем LTE/Звонки/SMS

| Чип / Подсистема | Драйвер / Компонент | iOS 16.5 (`f42`, **FLASHED**) | macOS 13.4 (`f42b`, **FLASHED**) | iOS 27 (`f42b`, **FLASHED**) | Сверка по факту (`f42`) |
|---|---|---|---|---|---|
| **USB отладка `CDC-ECM` (`en2`, `5140/5141/5143`)** | `vayu_usbnet.c` (`vayu_usb_stable=1`, `usbnet_log=1`) | `✅ LIVE` (`0` rewinds, `0` отвалов, холодный старт +58 с) | `✅ LIVE` (`0` rewinds, `bulk=4`) | `✅ LIVE` (`0` rewinds, выжил после сна) | Надёжно на 3/3 ОС |
| **Apple USB iTunes Sync (`05ac:12a8` + USBMux v2 + Lockdown + AFC `READ_DIR`)** | `vayu_usbnet_mux.c`, `vayu_lockdown_bridge.f42`, `apple_usb_sync_tool.f42.py` | `✅ LIVE` (**100% FULL AFC**: `05ac:12a8`, `--list /` 12 эл. + `--list /DCIM/100APPLE` **45 файлов `rc=0` без `sudo`**, `--pull` `7.3 МБ/с`!) | `✅ LIVE` (`05ac:12a8` `mux=1 vid=05ac fifo=1`) | `✅ LIVE` (**100% FULL AFC**: `05ac:12a8`, `--list /` **7 каталогов `rc=0`**, `--pull` `6.8 МБ/с`!) | **`F42-01` полностью закрыл баг `READ_DIR = 0`!** |
| **Wi-Fi WCN3990 (`en0`)** | `vayu_wifi*.c` (`roam/reconn/ps`) | `✅ LIVE` | `✅ LIVE` (`en0` + живой `mDNSResponder[121]` DNS!) | `✅ LIVE` (`en0` UP `100 Mbps`) | Все 3/3 ОС с живым Wi-Fi |
| **Bluetooth WCN3990 (`bluetoothd` + BLE)** | `vayu_bt.c`, `vayu_bt_adv_bridge` (`F42-09`) | `✅ LIVE` (`0xfce9 -> CC 0`) | `✅ LIVE` (`bluetoothd[308]` + Wi-Fi coex) | `✅ LIVE` (`bluetoothd[mobile]` + фиксы UART FIFO/RPA) | Все 3/3 ОС с живым `bluetoothd` |
| **AirDrop (`awdl0` + BLE Continuity + `sharingd` + `rapportd`)** | `vayu_wifi_awdl.c`, `vayu_bt_adv_bridge`, `VLM_UNDISABLE_LABELS` | `⚠️ PARTIAL` (`431` plist + `awdl0 fe80::` + `sharingd`/`rapportd` live; нужен парный тест с iPhone/Mac) | `⚠️ PARTIAL` (`vayu_mac_airdrop=1` + `bluetoothd` + `mDNSResponder` live; нужен парный тест) | `⚠️ PARTIAL` (`awdl0` + `bluetoothd` + `sharingd` + `rapportd` + `mDNSResponder` live; нужен парный тест) | Все демоны AirDrop живы на 3/3 ОС; ждёт живого парного теста с iPhone/Mac |
| **Режим модема / Personal Hotspot (`ap1` NAT+DHCP)** | `vayu_wifi_ap.c`, `ctshimd` (`tether_guard_bootpd_async`), `bootpd`, `/dev/pf` | `⚠️ PARTIAL` (`bootpd` авто-разблокировка из `disabled.plist` + `pf`; нужен полевой тест с клиентом) | `⚠️ PARTIAL` | `🔧 IN KERNEL` | Добито в `F42-03`, ждёт проверки клиентом |
| **Модем LTE (`pdp_ip0`, WDA `2048`, IPA `flt_lift`)** | `vayu_modem.c`, `vayu_ipa_data.c` (`F42-03`), `vayu_cell_data.c` | `✅ LIVE` `MegaFon` + `vayu-ipa-data: runtime modem filter rules ACCEPTED (filter_accept=1 vendor_acks=1 flt_lift=1 filter_failed=0)` · `⚠️ PARTIAL` нужен уличный тест трафика вне Wi-Fi | `🔧 IN KERNEL` | `⚠️ PARTIAL` (`vayu-cell` SIM slot 2 `READY`) | Ложный баннер `fail closed` убран, `flt_lift=1` активен по умолчанию под `vayu_cell_failover=1` |
| **Звонки (`q6voice` / `apphangd`) + SMS (`BlastDoor`)** | `vayu_voice.c` (VoLTE/CSFB), `vayu_audio.c`, `apphangd.m` (`F42-03`), `vayu_sms.c` | `⚠️ PARTIAL` (`explicit_dial_err` + VoLTE/CSFB path + `TelephonyUtilities` XPC; нужен реальный звонок/SMS с улицы) | `—` | `🔧 IN KERNEL` | Готово к полевому тесту на SIM |

---

## 4. Камеры, Аудио, Биометрия, Датчики, NFC, ИК-пульт, Настройки и Приложения

| Чип / Подсистема | Драйвер / Компонент | iOS 16.5 (`f42`, **FLASHED**) | macOS 13.4 (`f42b`, **FLASHED**) | iOS 27 (`f42b`, **FLASHED**) | Сверка по факту (`f42`) |
|---|---|---|---|---|---|
| **Камеры Wide 1x (IMX582) + Front (S5K3T2)** | `vayu_camera.c`, `camera_isp_gcam.c` + `hdrplus` + `portrait` + `style` | `✅ LIVE` сенсор `imx582` (`205` кадров `4000×3000`, `Camera.app` DualWide) · `⚠️ PARTIAL` на стенде телефон лежал спинкой вниз (проверить фото в руках на свету) | `🔧 IN KERNEL` (CMIO-мост в `.slot`) | `🔧 IN KERNEL` (`vayu_cam27=0` намеренно в daily) | В `f42` стабильно без залипания |
| **Ширик `0.5x` (OV8856) + Live Photos (`iris`)** | `vayu_camera.c`, `AVGestalt` (`F42-02`) | `⚠️ PARTIAL` (`Camera.app` открывается в DualWide и показывает переключатель `2x` вместо двойной пилюли `[0.5x \| 1x]`) | `❌ BLOCKED` | `🔧 IN KERNEL` | Проверить в руках; дожим пилюли `[0.5x \| 1x]` при необходимости |
| **Макро 2 МП / Глубина 2 МП** | Вспомогательные сенсоры | `❌ BLOCKED` | `❌ BLOCKED` | `❌ BLOCKED` | Не используются в iOS `CMCapture` |
| **Аудио стерео + 3.5 мм + Микрофон + Вибро + ИК-пульт (`MiRemote.f41`)** | `vayu_audio`, `vayu_jack`, `vayu_haptic`, `vayu_ir`, `MiRemote.f41` | `✅ LIVE` (**`MiRemote.f41` `253 168 B` авто-обновлён в `jb-rw` через `jbreg cmp -s`**, URL-encoding + jsDelivr + `NECext`) | `✅ LIVE` | `✅ LIVE` (`vayu_mic` выкл. в cmdline) | Подтверждено на холодном старте `i16-f42` |
| **Touch ID Goodix GF3626 (`vayu_biod`)** | `vayu_fp.c`, `vayu_biod`, `passcoded` (`8 КБ`), `MiniAppleKeyStore` (`F42-09`) | `✅ LIVE` `vayu_biod` + `passcoded` + фикс назойливого пароля (`lockout=0x208`) · `⚠️ PARTIAL` проверить реальным пальцем Влада | `🔧 IN KERNEL` | `🔧 IN KERNEL` (`vayu_bio27=0` намеренно в daily) | Все фиксы на месте и прошиты |
| **Датчики SLPI / SSC + GNSS / GPS** | `vayu_slpi.c`, `vayu_fastrpc.c` (`TLBIASID` проверен), `vayu_gnss.c` | `⚠️ PARTIAL` (SMMU CB `TLBIASID` + QMI LOC декодер в ядре; нужен полевой тест на улице) | `🔧 IN KERNEL` | `🔧 IN KERNEL` | Собрано и проверено |
| **NFC NXP PN553 + Оплаты РФ (BLE «Вжух» / СБП / строгий RUCA v2)** | `vayu_nfc.c`, `vayu_bt_ble_pay=1`, `libhakios.ruca.dylib` (`F42-09` fail-strict Mode 2) | `✅ LIVE` **строгий RUCA v2 fail-strict при `EPERM` (`ruca_selftest 10/10 PASS` на холодном старте: `ALLOW qr.nspk.ru`, `REJECT google/telegram/apple/evil/1.1.1.1`)** + BLE/СБП · `⚠️ PARTIAL` NFC-метка · `❌ BLOCKED` Apple Pay SE / Mir Pay HCE | `❌ BLOCKED` | `⚠️ PARTIAL` (RU-CA в оверлее, `nfcd` не активен) | **P0-фикс безопасности `F42-09` закрыт:** Минцифры работают СТРОГО только на РФ-сервисы даже внутри песочниц! |
| **Настройки: Главная / `General` / `About`** | `Preferences`, `vayu_libprefs27.f42.m` (`F42-05`) | `✅ LIVE` | `✅ LIVE` | `✅ LIVE` `Settings` + `General` + `vayu_prefs27: loaded (f42)` · `⚠️ PARTIAL` финальный тап `About` прервал 8-мин таймер RAM-пробы — проверить из прошитого слота `sda34` | Полная 24-хоповая логика `F42-05` прошита в `sda34` |
| **Dynamic Island** | `SBSystemApertureWindow` (`230×88 px`) | `—` | `—` | `✅ LIVE` (зарядка + красная точка записи экрана) | Визуально подтверждено |
| **App Store / Apple ID / `mobileactivationd` / Sileo / Filza / IPA** | `sapd.real`, `akd`, `fairplayd.H2`, `jbreg` | `✅ LIVE` (`0` крэшей `mobileactivationd`, `Sileo`, `Brawl Stars`, `Mi Пульт`, `Filza`) | `⚠️ PARTIAL` | `⚠️ PARTIAL` (`sapd=2`, `WeatherKit`) | Стабильно на i16 (подтверждено на холодном старте) |

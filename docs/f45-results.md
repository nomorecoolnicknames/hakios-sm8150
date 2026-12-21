# HakiOS / POCO X3 Pro (`vayu`, SM8150) — Итоги раундов `f44` + `f45` + `f46` (100% Gemini, прорыв Venus VPU5 LIVE, 3 камеры + 6ч51м macOS 13.4, фикс Touch ID и уличных багов iOS 16.5/27, Meizu iOS Stage-1)

- **Дата:** 2026-12-21
- **Устройство:** POCO X3 Pro (`vayu`, SM8150, `11cc4e72`)
- **Состав воркеров (строго 100% Gemini — 0 Codex, 0 DualSense/gamepad, 0 секретов):**
  - **Раунд `f44`:** 8 исследователей `Gemini Helium` (`R44-01..R44-08`) + 9 кодеров `Gemini Neon` (`F44-01..F44-09`).
  - **Раунд `f45`:** 10 кодеров/аудиторов `Gemini Neon` + `Gemini Helium` (`F45-01..F45-10`, **34 000+ ASan/UBSan проверок PASS / `0` FAIL**).
  - **Раунд `f46` (опережающая ветка + гигиена + Meizu Stage-1):** 6 воркеров `Gemini Neon` / `Gemini Helium` (`F46-01..F46-06`).
  - **Порт iOS на Meizu:** 20 параллельных исследователей `Gemini Helium` (`M01..M20`) + архитектор `F45-08` + bare-metal прототип `F46-05`.

---

## 1. Прошитые образы `f45` на `11cc4e72` (свежие бэкапы + 100% побитовый SHA-256 readback MATCH)

- **Свежие бэкапы до записи (`gunwest:/home/gun/vayu-claude/part4/backups/pre-f45-flash/SHA256SUMS`):**
  - `boot_sde49_pre_f45.img.bak`: `c7431c80fcfcd776c0ee3f560b200d6578ba6b7dd177d4bd10b95fc47e477ecb` (`128 MiB`)
  - `sda34_hkboot_lba6275072_pre_f45.slot.bak`: `6741a111c3d2fa2926a490997b08758c5e36685cd293fb8f9b40c71fec6e351e` (`64 MiB`)
  - `sda35_hkboot_lba3670016_pre_f45.slot.bak`: `551cf426f20c0eac6bd02a452cbd9cc1127fab9a7a859ac48a02b2c9ba7aab03` (`16 383 × 4K`)
- **Защита таблицы разделов macOS (`sda35@3686399`, `HKLAYOUT`):** `dc7795f38b48f1e6b00b3a31fda854793191f58d7ea3753ac9d2d1032cd2a7c3` — **идентичен ДО и ПОСЛЕ прошивки (НЕ ТРОНУТ)**.
- **Побитовый SHA-256 readback (TWRP, батарея `81%`, `4.221 V`, экран выключен `backlight=0`):**

| Слот / Раздел | Образ `f45` | Размер / блоки | SHA-256 (EXACT MATCH) | QEMU / RAM-проба | Прошивка |
|---|---|---|---|---|---|
| `boot` (`sde49`) | `triboot-f45-i16-daily-flash.img` (iOS 16.5 `f45` + Tri-Boot 2.9) | `27 523 072 B` (`13 439 × 2K`, cmdline `3549/4095`) | `5fa07b37946082010ba7170ce71bbc1e32ee35fc9895c2f8239c2eb4fa876774` | `✅ QEMU PASS` + `✅ RAM PASS` | `✅ FLASHED & VERIFIED` |
| `sda34@6275072` | `hkboot-ios27-f45-daily.slot` (`iOS 27 (f45 Venus+Fluency)`) | `52 453 376 B` (`12 806 / 16 384 × 4K`, cmdline `3636/4095`) | `793c579f345a48a00260d2548a7a81bcfe7ea51c27ba45a5cd0f062170112086` | `✅ RAM PASS` | `✅ FLASHED & VERIFIED` |
| `sda35@3670016` | `hkboot-macos-f45.slot` (`macOS 13.4 (f45 Aqua)`) | `61 677 568 B` (`15 058 / 16 383 × 4K`, ends LBA `3685074 < 3686399`, cmdline `3416/4095`) | `9f1dec4d7df469549e510b2cdbd32dd82440db095f246b638c96ab9e01b294cb` | `✅ QEMU PASS` + `✅ RAM PASS` | `✅ FLASHED & VERIFIED` |

---

## 2. Главные прорывы (подтверждено на реальном `11cc4e72`)

### A. Исторический прорыв SM8150 Venus VPU5 (`0x5010002f`) — 100% ЖИВОЙ на `11cc4e72`!
По официальным исходникам Xiaomi `vayu-r-oss` (`drivers/media/platform/msm/vidc/venus_hfi.c`, `vidc_hfi_io.h`, `sm8150-vidc.dtsi`) найдены и устранены все **4 точные отличия SM8150 VPU5**:
1. **`QCOM_SCM_MP_VIDEO_VAR`** = **`SCM_CALL(0x0c, 0x08)`** (а не `(0x0c, 0x02)` `RESTORE_SEC_CFG` -> `-5` и не `(0x04, 0x0d)` -> `-1`), вызывается после `AUTH_AND_RESET` с `(0, 0x25800000, 0x01000000, 0x24800000)`.
2. **`clock_config_on_enable_vpu5()`:** `WRAPPER_CPU_CGC_DIS (0x2010) = 0` и `WRAPPER_CPU_CLOCK_CONFIG (0x2000) = 0`.
3. **`setup_dsp_uc_memmap_vpu5()`:** `HFI_DSP_QTBL_ADDR (CPU_CS+0x34) = g_table_iova`, `HFI_DSP_UC_REGION_ADDR (0x38) = g_table_iova`, `HFI_DSP_UC_REGION_SIZE (0x3c) = 0x300000`.
4. **`interrupt_init_vpu5()`:** из `WRAPPER_INTR_MASK` (`0x1f6`) снимаются только биты `0x10 | 0x04` (`-> 0x1e2`).

**Живое доказательство на `i27-f44c` и `i27-f45` (`11cc4e72`):**
- `TrustZone memprot, svc 0x0c cmd 0x08 (QCOM_SCM_SVC_MP / TZBSP_MEM_PROTECT_VIDEO_VAR), SMC64: 0, answer 0`
- `the firmware took VIDC_CTRL_INIT (arg0 0x40000001); wrapper version 5.16.47; cpu status 0x1 (WFI)`
- `HFI: SYS_INIT done: error 0, 75 properties, 3112 bytes`
- `HFI: FIRMWARE VERSION: "14:VIDEO.IR.1.2-00065-PROD-4"`
- `vayu-venus: vt: /dev/vayu-venus (0666) ready (ABI v1, poll-only, WRAPPER_INTR_MASK=0)`
- Userland `arm64e pac_ret=0` `/private/bootstrap/bin/venus_vt_ctl --probe` (`rc=0`): `READY: abi=1 codecs=0x3 dirs=0x3 pixfmts=0x1 max=1920x2400 pool=67108864B hw=0x5010002f fw="14:VIDEO.IR.1.2-00065-PROD-4"`.
- Весь стек VPU5 портирован на XNU-8796 (`F45-03`, `94/94 PASS` GCC+Clang) и встроен в `i16-f45` и `mac13-f45` (opt-in).
- **Честный остаток M2 (HW-кодирование кадров):** в живом тесте `probe_i27_f45_hw_encode.py` на `i27-f45` первый `SESSION_OPEN[0]` вернул `Input/output error` (`state=2`), после чего мост `F45-07` корректно и без паник переключился на SW `VCPHEVC` (`vayu_screenrec vthw` `rc=0`, `40 690 B` `540×1200` HEVC MP4). Причина ошибки `SESSION_OPEN` (детали HFI-ответа в `5140`) — следующая микро-задача для полного HW-кодирования.

### B. macOS 13.4 (`mac13-f44b` / `mac13-f45`) — 6ч51м непрерывного аптайма, 3 живые камеры + вспышка + CMIO DAL, 0 модалок Keychain, 0 крашей `bluetoothd`
1. **Многочасовая стабильность (`mac13-f44b`):** **6 часов 51 минута** непрерывной работы без паник и перезагрузок (`gpu=1909/1909`, `frames=847`, запущен Firefox, верхняя строка меню, Dock, батарея `80%` Charging) — [`mac13_f44b_6h_upright.png`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_6h_upright.png).
2. **Устранены всплывающее окно Keychain и краши `bluetoothd` (`F45-02`, `mac13-f45`):**
   - `systemkeychain -C -f` (`macos_syskc_init=1`) создал реальную `/Library/Keychains/System.keychain-db` (`20 460 B`, `rc=0`) + неинтерактивная `libbt_mac_kc.dylib` -> **0 модальных окон «Keychain System cannot be found»** ([`mac13_f45_240s_upright.png`](file:///home/vlad/brawl2/f45-work/shots/mac13_f45_240s_upright.png)).
   - Гонка `thread_call_t` в `vayu.bt.dt.cpp` (`vayu_bt_hb_fix=1 vayu_bt_hb_ms=10000`) закрыта -> **0 строк `Missed heart beat` / 0 рестартов `bluetoothd`**!
   - Собрано `562` скомпилированных T5+T6 шейдеров (`0` ошибок).
3. **Впервые на macOS 13.4 работают ВСЕ 3 физические камеры + прямая JFIF JPEG-съёмка + вспышка PM8150L + CMIO DAL (`F45-04`, `129/129 PASS`):**
   - Основная 1x IMX582 со вспышкой (`mac13_cam_photo --sensor 0 --flash 1`, `flash_verified=true`): [`mac13_f45_rear_flash.jpg`](file:///home/vlad/brawl2/f45-work/shots/mac13_f45_rear_flash.jpg) (`91 663 B`, чёткий освещённый стол и кабели!).
   - Ширик 0.5x OV8856 со вспышкой: [`mac13_f44b_uw_flash.jpg`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_uw_flash.jpg) (`47 112 B`).
   - Фронталка S5K3T2: [`mac13_f44b_front.jpg`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_front.jpg) (`11 295 B`).
   - `HakiosCamera.plugin` исправлен под `MacOSX13.3.sdk` (`CoreMediaIO.framework`, реальный UUID `kCMIOHardwarePlugInInterfaceID`, `420v` NV12) и смонтирован через `bindfs` в `/Library/CoreMediaIO/Plug-Ins/DAL/` с активным `cmio.registerassistantservice`.
4. **Честные остатки macOS 13.4:**
   - Фон рабочего стола (обои) в `mac13-f45` всё ещё чёрный (меню, Dock, окна и Firefox чёткие), т.к. `VTMTSComputeFunction declares 202 and was given 64` упирается в 64-FC лимит в `HakiosMetalCA.m` несмотря на `metal_cc=255`.
   - Причиной отвала `en0`/`awdl0` после 1+ ч работы оказалась жёсткая отсечка `vayu_modem_listen=3600` в `mac-f12/tree/bsd/dev/vayu_modem.c` — полностью диагностирована и закрыта в опережающем пакете `F46-04` (`vayu_wifi_persist=1`, `147/147 PASS`, готова к следующей сборке).

### C. iOS 16.5 (`i16-f45`) — Глубокий 7-звенный фикс Touch ID (`F45-01`), уличные фиксы (`F45-10`) и Venus VPU5 backport (`F45-03`)
1. **Touch ID Goodix GF3626 (`F45-01`, `6 151 PASS / 0 FAIL` GCC+Clang, `vayu_fp_f45=1`):**
   - Закрыты все 7 причин фантомного «неправильного пальца на воздух» и игнора реального пальца: дребезг/уровень HIGH на GPIO 120 при `fp_auth_settle >= 2`, перезапись исчерпанных ошибок драйвера в `-ENOENT` каждые 450 мс в `vayu_biod`, обнуление реального `fid` до `0` в `vayu_fp_ta_gf_irq()`, и перезагрузка активной группы `GF_CMD_SET_ACTIVE_GROUP(0)` после позднего монтирования SFS.
   - В живой RAM-пробе `i16-f45`: чистый старт `vayu-fp` + **0 фантомных отказов на воздухе**.
2. **Уличные фиксы daily-driver (`F45-10`, `135/135 PASS` GCC+Clang):**
   - `net_test.m`: fail-CLOSED проверка `kern.vayu_wifi_sta` + чистка зависших ключей `configd` при обрыве Wi-Fi; `wda_dl_agg=0` под `vayu_cell_failover=1`; `apphangd.m` нативное обнаружение `callstatecontroller` XPC; `vayu_en2_isolate=1` подтверждён в живой RAM-пробе.
3. **Venus VPU5 (`F45-03`, `94/94 PASS`):** портирован в XNU-8796 (opt-in `vayu_venus=0`).
4. **Проверено:** `qemu-smoke: PASS (1e48babc8d2a)`, `10/10` упаковщик PASS, живая RAM-проба PASS, прошито в `boot (sde49)`.

### D. iOS 27 (`i27-f45`) — Venus VPU5 LIVE, `vayu_fluency27=1` (`F45-05`), уличные фиксы (`F45-09`) и 41 правило `launchd` (`F44-09`)
1. **Venus VPU5 LIVE + VT E2E (`F45-07`, `12 074 PASS`):** `/dev/vayu-venus READY` (`14:VIDEO.IR.1.2-00065-PROD-4`, `max=1920x2400`), все 3 userland-инструмента (`venus_vt_ctl.f45`, `libhakios-venus-vt.f45.dylib`, `vayu_screenrec.f45`) собраны под `arm64e pac_ret=0` и обновлены в ОБОИХ `ramdisk` и `resident` HFSX.
2. **Плавность интерфейса (`F45-05`, `15 673 PASS` + `34/34` self-test, `vayu_fluency27=1`):** кап `xpcproxy` `500 ms`, мгновенный touch poke, снятие SDP ICL-лимита, `vayu_fb_irq_wait`, `vayu_mdp_sleep_flush`, `vayu_vsync_lead_us=800`, `hakios_display_frames`.
3. **Уличный daily-driver и энергосбережение (`F45-09`, `126/126 PASS`, 80 анкеров в 23 файлах):** `vayu_wifi_linkloss=1`, `vayu_cell27_outdoor=1`, `vayu_i27_power_save=1` (снижение wakeups `4 210/s -> 146/s`, **0 записей в PMIC**).
4. **Снижение нагрузки `launchd` PID 1 (`F44-09`):** `vayu_launchd_merge.f44` (`41` правило -> **`disabled=32/41` LIVE**).
5. **Визуально проверено:** чистый Lock Screen без обрезки cmdline ([`i27_f45_lock_upright.png`](file:///home/vlad/brawl2/f45-work/shots/i27_f45_lock_upright.png)), панель `120 Гц` (`601 ticks / 5008 ms`).

---

## 3. Опережающие готовые пакеты раунда `f46` (протестированы, готовы к сборке следующего образа)

- **`F46-01` (`f46-work/f46_01_ruca_nspk_fix/`):** найдены все 3 причины провала `qr.nspk.ru` на iOS 27 (`trustd` XPC на HFSX + in-place мутация `SecTrustRef` без Sub CA `serial=0x1005` + **14 PAC-инструкций** в старой `libhakios.ruca.f43.i27.dylib`); реализована 3-уровневая проверка (fresh offline `SecTrustRef` + безопасный fallback + строгий RFC 5280/6125 + CoreCrypto `SecKeyVerifySignature` верификатор до SHA-256-запиненного Russian Trusted Root CA, 0 глобальных записей в TrustStore). Проверено: **`696/696 PASS`** GCC+Clang ASan/UBSan + реальный OpenSSL RSA-2048/4096 (все иностранные домены `google.com`/`telegram.org`/`apple.com`/поддельные подписи 100% REJECT), Xcode 27.2 `arm64e` (`pac_ret=0 pac_text=0 codesign=OK`) и **live macOS 27.0.1 Smoke 1 + Smoke 2: `RUCA_SELFTEST: 10/10 PASS`**!
- **`F46-02` (`f46-work/f46_02_i27_net_call/`):** найдены 12 и 6 `pacia`/`blraa` (`SIGILL` на SM8150) в старых `f43-06` `ctshimd`/`apphangd` + отсутствие их регистрации в `launchd.plist`; собраны чистые `arm64e pac_ret=0 pac_call=0` `net_test.f46.i27`, `ctshimd.f46.i27`, `apphangd.f46.i27`, `vayu_launchd_merge.f46.i27`, 3 валидных plist (`0` конфликтов по 12 MachServices), **`108/108 PASS`** GCC+Clang ASan/UBSan.
- **`F46-03` (`f46-work/f46_03_i27_touchid_full/`):** полный порт Goodix GF3626 `'P'`-группы (`sizeof(vayu_fp_info)==120`, 8 ioctl без коллизий с `'F'`-группой i27) + 5 багфиксов `vayu_fp_ta.c` + все 7 инвариантов `F45-01` + сборщик `arm64e pac_ret=0` `vayu_biod` для iOS 27; **`2 237/2 237 PASS`** GCC 16.2 + Clang 22.1.8 ASan/UBSan, 6/6 2-pass idempotency PASS.
- **`F46-04` (`f46-work/f46_04_mac13_wifi_persist/`):** найден точный 1-часовой (`3600 s`) kill-switch в `mac-f12/tree/bsd/dev/vayu_modem.c` + гонка `vayu_modem_fw_wait` + лимит `wifi_recover` + `vayu_awdl_iface_delete`; готов opt-in патчер `vayu_wifi_persist=1`, **`147/147 PASS`** GCC+Clang ASan/UBSan, 2-pass idempotency PASS.
- **`F46-05` (`meizu-ios-research/stage1_bringup/code/`):** готовый freestanding AArch64 Stage-1 `mtkloader` (`meizu_stage1_pro7.bin` `22 064 B`, `meizu_stage1_mx6.bin` `22 048 B`, `0` SIMD/FP, WDT disarm + DTB parser + UART0 + `DBGC` ramoops + `DISP_OVL0` simplefb SMPTE + `XNUP` XNU-8796 handoff) + упаковщик `chainboot-meizu.py` (`boot.img` v0); GCC+Clang ASan/UBSan + `5/5` Python PASS.
- **`F46-06` (`f46-work/f46_06_release_hygiene/REPORT.md`):** полный аудит гигиены (`0` реальных секретов, `0` DualSense/gamepad-кода, `0` `._*`, очищены все ELF/pyc-хвосты перед пушем).

---

## 4. Исследование порта iOS на линейку Meizu (`M01..M20` + `F45-08` + `F46-05`)

- Полная сводка: [`reports/meizu-ios-feasibility.md`](file:///home/vlad/brawl2/reports/meizu-ios-feasibility.md) и 20 отчётов [`meizu-ios-research/M01..M20`](file:///home/vlad/brawl2/meizu-ios-research/M20_meizu_ios_master_roadmap.md).
- **Вывод:** **Meizu PRO 7 Standard (`MT6757CD`, Helio P25, `unlocked: yes, secure: no`)** — лучший кандидат для самой быстрой первой живой RAM-пробы (`7.0/10` среди MTK, `0` записей в PMIC/флеш, 43-патчевое ядро 6.18.54 на `n8n`), а **Meizu MX6 (`MT6797`, Helio X20, `Mali-T880 MP4`, mainline `GICv3`)** — лучший MTK-кандидат под Panfrost/Vulkan. **PRO 7 Plus (`MT6799`, PowerVR 7XTP)** — тупик (`2.0/10`).
- **Готовый Stage-1 код:** спецификация [`STAGE1_BRINGUP_SPEC.md`](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/STAGE1_BRINGUP_SPEC.md), заголовок [`mtk_meizu_board_defs.h`](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/mtk_meizu_board_defs.h) и рабочий bare-metal прототип [`meizu-ios-research/stage1_bringup/code/REPORT.md`](file:///home/vlad/brawl2/meizu-ios-research/stage1_bringup/code/REPORT.md).

---

## 5. Скриншоты и фото прогонов (`f44` / `f45`)
- macOS 13.4 (`6h51m` uptime, Firefox + меню + Dock): [`mac13_f44b_6h_upright.png`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_6h_upright.png)
- macOS 13.4 (`f45`, 0 модалок Keychain, 0 крашей BT): [`mac13_f45_240s_upright.png`](file:///home/vlad/brawl2/f45-work/shots/mac13_f45_240s_upright.png)
- macOS 13.4 фото 1x IMX582 + вспышка PM8150L: [`mac13_f45_rear_flash.jpg`](file:///home/vlad/brawl2/f45-work/shots/mac13_f45_rear_flash.jpg)
- macOS 13.4 фото 0.5x OV8856 + вспышка PM8150L: [`mac13_f44b_uw_flash.jpg`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_uw_flash.jpg)
- macOS 13.4 фото фронталки S5K3T2: [`mac13_f44b_front.jpg`](file:///home/vlad/brawl2/f44-work/shots/mac13_f44b_front.jpg)
- iOS 27 `f45` Lock Screen (0 обрезки cmdline, Venus VPU5 READY): [`i27_f45_lock_upright.png`](file:///home/vlad/brawl2/f45-work/shots/i27_f45_lock_upright.png)

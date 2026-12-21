# Meizu PRO 7 (`M1792L` / `pro7s`, `MT6757CD`) — Волна 4 (`P7W4-01..P7W4-10`): Полный стек **SpringBoard iOS 16.5 (`1080×1920` 16:9)** + Аппаратный видеокодек **`MT6757CD` `VDEC`/`VENC` (0 прошивок!)** + 33-модульное ядро `v5`

- **Дата:** 2026-12-21
- **Целевое устройство:** **Meizu PRO 7 Standard (`pro7s` / `M1792L`, `MT6757CD` Helio P25, 8× Cortex-A53 ARMv8.0-A, Mali-T880 MP2 `0x0880`, 4 ГБ LPDDR4X, `1080×1920` 16:9 AMOLED + задний 1.91" AMOLED `RM67162` + Hi-Fi ЦАП `CS43130`)**.
- **База:** `remotes/upstream/mtk` + Волна 1 ([`reports/meizu-ios-mz-wave.md`](file:///home/vlad/brawl2/reports/meizu-ios-mz-wave.md)) + Волна 2 ([`reports/meizu-pro7-unified.md`](file:///home/vlad/brawl2/reports/meizu-pro7-unified.md)) + Волна 3 ([`reports/meizu-pro7-wave3.md`](file:///home/vlad/brawl2/reports/meizu-pro7-wave3.md)).
- **Гарантии:** 100% Gemini (`0` Codex), `0` записей во флеш телефонов, `0` секретов/бинарников/вендорных DTB в git, все аппаратные записи строго за независимыми opt-in boot-аргументами (`default=0`).

---

## 1. Главные прорывы Волны 4

### 1.1 Кремниевое открытие: аппаратный видеокодек `MT6757CD` (`VDEC`/`VENC`/`JPGENC`/`JPGDEC`) работает **напрямую с AP MMIO — `0` VPU-прошивок!** (`P7W4-05`)
- Аудит [`VCODEC_SILICON_AUDIT.md`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_05_vcodec_silicon_audit/VCODEC_SILICON_AUDIT.md) и [`mtk_pro7_vcodec_hw_defs.h`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_05_vcodec_silicon_audit/mtk_pro7_vcodec_hw_defs.h) по реальным `pro7s-stock-boot-dtb.dts` + `pro7s-kernel-lts44` доказал:
  - У `MT6757CD` («Olympus») **нет закрытой VPU/SCP-прошивки** — `VDEC @ 0x16020000` (H.264/HEVC/VP8/MPEG4 до 4K30/1080p60, GIC INTID `251`), `VENC @ 0x17002000` (H.264 1080p/4K30, GIC INTID `247`), `JPGENC @ 0x17003000` и `JPGDEC @ 0x17004000` управляются напрямую регистрами с AP!
  - Пойманы 3 реальные кремниевые ловушки: **инверсная полярность** `VDEC_GCON` (`0x16000000`) и `VENC_GCON` (`0x17000000`) (`SET=ON`), 4-банковый последовательный SRAM PDN/ACK у `SYS_VEN` (`0x10006304`), и обязательный сброс `MMU_EN=0` на портах `SMI_LARB1` (`0x16010000`) / `SMI_LARB3` (`0x17001000`) после каждого включения питания для PA-direct DMA bypass!

### 1.2 Единое **33-модульное ARMv8.0-A ядро `mach.development.pro7s` (`v5`)** — **QEMU `-cpu cortex-a53` PASS!**
- Объединено через [`apply_pro7_full_kernel.py`](file:///home/vlad/brawl2/meizu-pro7-work/p7_01_unified_kernel/apply_pro7_full_kernel.py) (**79 целей**) + [`apply_pro7_sb_wiring.py`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_03_sb_kernel_wiring/apply_pro7_sb_wiring.py) (**6 живых SpringBoard-хуков** в `MiniIOMobileFramebuffer.cpp`, `hakios.input.c`, `hakios.audio.c`, `vayu_bt.c`, `vayu_usbnet.c`, `mtk_mali_t880.c`):
  - **32 BSD-модуля** (вкл. `mtk_pro7_vdec.c` + `mtk_pro7_venc.c`) + **реальный IOKit C++ `RedwoodMali.cpp`** (`68` символов Mali IOKit, `18` символов VDEC/VENC, `331` символ PRO 7).
  - **Размер:** `19 595 984 B` (`7.4 MiB` `gzip -9`), SHA-256 `cd1b438c2e79c9dd63b3cf8e047494791b0309099325a94cceac1cc5fdb7fea2`.
  - **Дизассемблер (`llvm-objdump -d`):** **`2 857 347` инструкций → `PAN_INSNS = 0`**, `0` реальных LSE.
  - **QEMU 9.2 `-cpu cortex-a53`:** **`PASS`** → `Darwin Kernel Version 22.5.0` → `BSD root: md0` → **`Hello from user space on Darwin!`**!

### 1.3 Все **12 нативных PRO 7 iOS 16.5 `arm64` Mach-O бинарников (`traps=0, hints=0`)** + полный SpringBoard `xnusys` стек (`v5`)
- Проверены **17 Mach-O** (`f45` + 12 нативных PRO 7 + Panfrost Midgard v5 `libOSMesa.8.dylib` + `HakiosMetal.i16.f38`): **`traps = 0, safe_hints = 0`**!
- На `build` VM подтверждено наличие полного извлечённого `iOS 16.5 20F66 arm64` rootfs (`3.0 GiB` + `2.6 GiB` `dyld_shared_cache_arm64`), где `launchd`, `SpringBoard`, `backboardd` и `mediaremoted` имеют **`traps = 0, hints = 0`** для Cortex-A53!
- Упакованы и round-trip проверены 4 образа **`pro7-unified-v5`** на `n8n:/srv/forge/android/meizu-ios-images/pro7-unified-v5/` + зеркало на `gunwest:/home/gun/vayu-claude/part4/meizu-ios/pro7-unified-v5/` (100% SHA-256 MATCH):

| Артефакт | Назначение | Размер | Запас до `32 MiB` | SHA-256 |
|---|---|---|---|---|
| **`pro7s-v5-selftest-ramboot.img`** | **Boot #1:** read-only Hardware Self-Test → `ramoops` → Android | `10.07 MiB` | `+21.93 MiB` | `8831af46ddc468f5…` |
| **`pro7s-unified-v5-hello-ramboot.img`** | **Boot #2:** **33-модульное ядро `v5`** (`VDEC`+`VENC`+`RedwoodMali`+SB) + `hello` | `17.41 MiB` | `+14.59 MiB` | `543b243e16157267…` |
| **`pro7s-unified-v5-ramboot.img`** | **Stage 2–6 (RAM-only):** **33-модульное ядро `v5`** + `pro7_root.apfs` (`v5`, все 12 бинарников + `inject.conf` + `vayu_ruca_scoped=2`) | `17.75 MiB` | `+14.25 MiB` | `95bc21d1e14a7cd8…` |
| **`pro7s-unified-v5-boot.img`** | **Default-Android + `VOL_UP` Boot Menu** (3 с таймаут → Android) | `17.75 MiB` | `+14.25 MiB` | `34c9919c65c8b1e5…` |
| **`pro7_xnusys_overlay.apfs`** | Полный APFS-оверлей `xnusys` (Panfrost Midgard v5 `libOSMesa.8.dylib` + `HakiosMetal.i16.f38` + все 12 бинарников + `49` disabled / `67` protected) | `6.45 MiB` | *(для `/data/hakios/`)* | `2d1ecf70aeb78a0c…` |

---

## 2. Сводка по всем 10 воркерам Волны 4 (`P7W4-01..P7W4-10` — 10/10 PASS, `40` файлов / `31 873` строк)

| ID | Подсистема | Ключевой результат | Верификация | Отчёт / Код |
|---|---|---|---|---|
| **`P7W4-01`** | Сборщик полного `xnusys` SpringBoard rootfs + TWRP-деплойер | `build_pro7_springboard_rootfs.py` + `pro7_xnusys_deploy.py` (деплой `/data/hakios/pro7_xnusys.apfs` без переразметки eMMC, блок чужих серийников); аудит реального `20F66` rootfs на `build` VM (`launchd`/`SpringBoard`/`backboardd`/`mediaremoted` = `0` traps!) | **`16/16`** Python PASS (локально + VM) + реальный `pro7_xnusys_overlay.apfs` (`6.45 МБ`, `17/17` `traps=0`) | [p7w4_01_springboard_rootfs](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_01_springboard_rootfs/REPORT.md) |
| **`P7W4-02`** | Мост SpringBoard `1080×1920` 16:9 (`iPhone10,2`) + обои + `mBack` | `libpro7_sb_bridge.dylib` (`109 КБ`): точная геометрия `iPhone 8 Plus` (`1080×1920` + физ. `mBack`), процедурные обои Silk Aurora (ноль чёрного фона), безрекурсивный MobileGestalt, `Settings → About` | **`225/225`** GCC+Clang ASan/UBSan + `arm64` Mach-O (**`traps=0, hints=0`**) | [p7w4_02_springboard_bridge](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_02_springboard_bridge/REPORT.md) |
| **`P7W4-03`** | Живая привязка SpringBoard в XNU-8796 (`apply_pro7_sb_wiring.py`) | 6/6 хуков: 60 Гц VSYNC/PM (`MiniIOMobileFramebuffer.cpp`), touch-boost `2.34 ГГц` (`hakios.input.c`), PCM/CS43130 (`hakios.audio.c`), `/dev/vayu-bt` (`vayu_bt.c`), `SSUSB_TOP_CG` (`vayu_usbnet.c`), `RedwoodMaliStart` (`mtk_mali_t880.c`) | **6/6** 2-pass SHA-256 idempotent + 6/6 `xnu-clang`/`xnu-clang++` (`PAN=0`, `LSE=0`) + **влинковано в `v5`!** | [p7w4_03_sb_kernel_wiring](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_03_sb_kernel_wiring/REPORT.md) |
| **`P7W4-04`** | Stage-3 PID-1 загрузчик `/redwood/sbin/pro7_sb_init` | Условный фильтр `inject.conf` (строгий `vayu_ruca_scoped=2`), симлинки `osmesa_ext=1`, аудит `disabled.plist` (живой `mediaremoted`), безопасный fallback в rescue-shell без kernel panic | **`253/253`** GCC+Clang ASan/UBSan + `arm64` Mach-O (`102 КБ`, **`traps=0, hints=0`**) | [p7w4_04_pro7_sb_init](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_04_pro7_sb_init/REPORT.md) |
| **`P7W4-05`** | Кремниевый аудит `VDEC`/`VENC`/`SMI_LARB1/3`/`M4U` | Доказано: register-driven AP `VDEC`/`VENC` (`0` VPU-прошивок!), инверсные `VDEC_GCON`/`VENC_GCON`, 4-банковый `SYS_VEN`, `SMI_LARB1/3` `MMU_EN=0` PA-bypass | GCC+Clang ASan/UBSan + freestanding `-DKERNEL` PASS (`0` `UNVERIFIED`) | [VCODEC_SILICON_AUDIT.md](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_05_vcodec_silicon_audit/VCODEC_SILICON_AUDIT.md) |
| **`P7W4-06`** | Драйвер аппаратного декодера `mtk_pro7_vdec.c` (H.264/HEVC/VP9) | `SYS_VDE` + инверсный `VDEC_GCON` + `SMI_LARB1` PA-bypass + `VDEC 0x16020000` (INTID `251`), Annex-B/AVCC парсер, 16-слот DPB (`MT21`/NV12), `/dev/meizu-vdec` (`meizu_vdec=0|1`) | **`263/263`** GCC+Clang + `xnu-clang` (`7 086` инстр., `PAN=0`, `LSE=0`) + **влинкован в `v5`!** | [p7w4_06_vdec_kernel](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_06_vdec_kernel/REPORT.md) |
| **`P7W4-07`** | Драйвер аппаратного кодера `mtk_pro7_venc.c` (H.264 1080p/4K) | `SYS_VEN` (4 SRAM банка) + инверсный `VENC_GCON` + `SMI_LARB3` PA-bypass + `VENC 0x17002000` (INTID `247`), Exp-Golomb SPS/PPS/`avcC` с кропом `1088→1080`/`544→540`, CBR/VBR QP, `/dev/meizu-venc` | **`712/712`** GCC+Clang + `xnu-clang` (`6 414` инстр., `PAN=0`, `LSE=0`) + **влинкован в `v5`!** | [p7w4_07_venc_kernel](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_07_venc_kernel/REPORT.md) |
| **`P7W4-08`** | Мост `VideoToolbox` `libpro7_vcodec_vt.dylib` + `pro7_screenrec` | Авто-откат HW→SW без `-12912`/`-12100` (`replayd` `◉`), встроенный ISO BMFF `.mp4` муксер (`avc1`/`avcC`) + I-PCM SW fallback (`pro7_screenrec --dry-run` проверен: 150/150 IDR кадров в валидном `.mp4`) | **`207/207`** GCC+Clang + 2 `arm64` Mach-O (`87 КБ` + `85 КБ`, **`traps=0, hints=0`**) | [p7w4_08_vt_bridge_screenrec](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_08_vt_bridge_screenrec/REPORT.md) |
| **`P7W4-09`** | ARMv8.0-A NEON `MT21`/`NV12`↔`BGRA32` + 2× Box-Filter | 4 NEON-ядра (`pro7_mt21_to_nv12`, `bgra_to_nv12`, `bgra_to_nv12_half` `1080×1920→544×960`, `nv12_to_bgra`), `49.84 dB` PSNR, без зелёной каймы | **`280/280`** GCC+Clang+**`qemu-aarch64-static`** (**100% бит-в-бит `NEON==scalar`**) + `arm64` Mach-O (**`traps=0, hints=0`**) | [p7w4_09_video_neon_mt21](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_09_video_neon_mt21/REPORT.md) |
| **`P7W4-10`** | Прогреватель 8 шейдеров Panfrost Midgard v5 + 6-стадийные пресеты | `pro7_panfrost_sb_prewarm` (`dlopen` `libOSMesa.8.dylib` + `RedwoodMali 0x0880`, 8 GLSL 100 шейдеров SpringBoard + NV12 видео без FP16-ловушек) + `pro7_springboard_vcodec_presets.json` | **`279/279`** GCC+Clang + `arm64` Mach-O (`118 КБ`, **`traps=0, hints=0`**) | [p7w4_10_panfrost_sb_prewarm](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_10_panfrost_sb_prewarm/REPORT.md) |

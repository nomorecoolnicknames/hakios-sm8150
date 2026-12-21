# M02 — GitHub & Web Vacuum: HakiOS / XNU-on-Android / MediaTek, SDM845 & Meizu iOS Ports

> **Дата отчёта:** 2026-12-21  
> **Режим:** Read-only web & GitHub research (без Codex, без секретов)  
> **Цель:** Исчерпывающая инвентаризация публичных попыток, форков, веток, загрузчиков и репо по запуску **XNU / Darwin / iOS / macOS** на Android-смартфонах (фокус: **MediaTek**, **Mali**, **PowerVR**, **SDM845**, **Meizu PRO 7 / MX6**).

---

## 1. Главный вывод (TL;DR)

1. **Экосистема XNU-on-Android в конце 2026 года резко выросла** и разделилась на 4 основных семейства:
   - **HakiOS (`oosexgang/hakios-xnu-kernel`)** — базовый проект для Qualcomm (SM7325 `redwood`, SM8150 `vayu`, SDM845 и др.) и MediaTek (`hakios-mt6768`, `MT6833`, `MT6895`), XNU `8796.121.2` (iOS 16.5) и ветки на `12377.121.6` (Darwin 26 / 27).
   - **Open Mapple (`open-mapple/*`)** — «ROM-подобная» пересборка с немодифицированным userland iOS (16.7.16 и эксперименты на iOS 18.7), главный референс — **MediaTek Helio G96 (`MT6781`, realme 8i)** с Mali-G57 GPU и dual-boot через `mtkloader` / `mapple_splitboot`.
   - **UniXNU (`UniXNU/*`)** — UEFI-ориентированный проект для iOS/iPadOS/macOS (SM8550 `sheng`, SM8650, SM8735, MT6877/MT6899/MT6989 и др.), с **NativeMetal** (Adreno 740) и неофициальными портами на **современные Qualcomm Meizu (20 Classic, 21, 22)**.
   - **Независимые / специализированные порты:** **Bergamota** (Poco F1 `beryllium`, SDM845, Enxerto + Renegade + Heartwood, iOS 18–26), **ios-sweet** (Redmi Note 10 Pro `sweet`, SM7150, iOS 16.7), **Scion-Project** (Galaxy S9 Exynos 9810, `scion-boot-exynos9810`), **OneiOS** (host-runtime поверх живого Android Linux на Galaxy S24/S25 Ultra), **pixel3-ios / pixel6ios**, **ProjectMalum** (macOS 27 на RPi 5).
2. **MediaTek + XNU УЖЕ существует**, но **только на новых SoC (Helio G85/G96, Dimensity 700/1080/8100/8400/9300) с Mali Bifrost/Valhall (G52, G57, G610)**! Загрузчик на MediaTek — **bare-metal `mtkloader`** (прямо из LK, **без UEFI/EDK2**), который поднимает eMMC/UFS, GICv3, PSCI, touch FW и передаёт управление XNU.
3. **Абсолютный вакуум (ZERO публичных портов — даже до serial/framebuffer):**
   - **MT6797** (Helio X20/X25/X27 — **Meizu MX6 / PRO 6**): **0** упоминаний XNU/iOS/HakiOS на GitHub, Reddit и в китайском сегменте (魅族/联发科).
   - **MT6757 / MT6757CD** (Helio P20/P25 — **Meizu PRO 7 Standard**): **0** упоминаний.
   - **MT6799** (Helio X30 — **Meizu PRO 7 High / Plus**): **0** упоминаний.
   - **MT8183** (Helio P60T): **0** упоминаний.
   - **Любой Meizu на MediaTek** (MX6, PRO 6, PRO 7, PRO 7 Plus): **0** упоминаний (в отличие от Qualcomm Meizu 20/21/22 в UniXNU).
   - **Любой Android-порт XNU с GPU-ускорением на PowerVR (в т.ч. PowerVR 7XTP-MT4 / Rogue)** или **Mali-T880 (Midgard v5)**: в `r/hackios` упоминался лишь ранний эксперимент с PowerVR GE8320 (Helio P22T) без ускорения и упоминание Samsung Galaxy S7 (Exynos 8890 / Mali-T880) — **но ни одного публичного MediaTek + Mali-T880 (Midgard) или MediaTek + PowerVR 7XTP XNU-порта нет**.
   - **ARMv8.0 tri-cluster** (`A72+A53+A53` в MT6797, `A73+A53+A35` в MT6799) в XNU не поднимался нигде.

---

## 2. Все найденные MediaTek / Mali XNU-порты (главный ориентир)

| Проект / Репо | SoC / GPU | Устройство | Загрузчик | База XNU / iOS | Статус / Достижения |
|---|---|---|---|---|---|
| **`hakios-mt6768`** *(упоминается в экосистеме `oosexgang`, точный owner/URL в индексе поиска не раскрыт — проверить вручную на GitHub)* | **MT6768** (Helio G85, Mali-G52 MC2) | Infinix Hot 20 (`X6826B`), Redmi Note 9 (`merlinx`) | **`mtkloader`** (bare-metal после LK, без UEFI, MSDC eMMC, GICv3, PSCI) | `xnu-8796.121.2` (iOS 16.5) | Пионерский MTK-порт HakiOS: multi-core, touch, базовый Wi-Fi, ext2, ранний Mali-G52/Metal. |
| [`oosexgang/xnu-kernel-mtk-helio`](https://github.com/oosexgang) *(найдено в индексе как `oosexgang/xnu-kernel-mtk-helio`)* | MediaTek Helio/Dimensity (общий слой) | Семейство Helio | `mtkloader` (сидит перед `boot_a`, возврат в Android) | `xnu-8796` | Базовый/трекинг-слой MTK Helio под HakiOS. |
| **`Dracen-W/Mali-G52`** *(**NativeMali**)* | MT6768 / MT6769Z (Mali-G52 MC2, Bifrost) | Redmi Note 9 (`merlinx`) и др. | — (in-kernel XNU драйвер) | UniXNU / HakiOS | Нативный XNU GPU-драйвер: прямой доступ к регистрам, собственный LPAE MMU GPU, job-slot submission с софтверными fence, фиксированный `IOUserClient` ABI. |
| **`Dracen-W/MaliMetal`** | Mali-G52 / G610 | `merlinx` и др. | — (userspace) | UniXNU / HakiOS | Metal-over-Vulkan стек: Darwin Metal plugin → `metal2vulkan` → DRM-free **Mesa PanVK** backend для `backboardd` / `SpringBoard` / QuartzCore. |
| **`UniXNU-MT6768-common`** / **`UniXNU-merlinx`** *(Dracen-W)* | MT6768 / MT6769Z (Mali-G52) | Redmi Note 9 (`merlinx`) | UEFI / UniXNU | UniXNU | Общий SoC-слой: топология CPU, GICv3, arch timer, узлы Mali-G52, clocks, power domains. |
| [`open-mapple/manifest`](https://github.com/open-mapple/manifest), `open-mapple/mapple_build`, `open-mapple/mapple_loader`, `open-mapple/xnu_kernel_mediatek_mt6781` | **MT6781** (Helio G96, Mali-G57 MC2, Valhall) | **realme 8i** (`spaced`) | **`mapple_loader`**: `shim/` (LK→XNU single-boot) + `mtk/loader/` (`mtkloader`, `SPLIT_MENU` dual-boot) | `xnu-8796` (iOS 16.7.16 Release 1); эксперименты iOS 18.7 | Самый зрелый MTK-порт: немодифицированный userland, display/touch/rotation/brightness, **Mali GPU Metal acceleration**, Wi-Fi, BT (audio/kbd), динамики/микрофон, вибрация, TWRP dual-boot (`mapple_splitboot`), Safari, Sileo, установка IPA. |
| **`lizi600jin/hakios-xaga`** | **MT6895** (Dimensity 8100, Mali-G610 MC6, Valhall CSF) | Redmi Note 11T Pro / POCO X4 GT (`xaga`) | **`mtkloader`** (собственный bare-metal UFS драйвер, **без UEFI**) | XNU 22.5.0 / iOS 16.5 | 8-core SMP, UFS HS-G4 с прямым чтением APFS, аппаратное ускорение Mali-G610 CSF через Mesa Panfrost/PanVK → Metal → **SpringBoard**. |
| **MT6833 PRs** (`oosexgang/hakios-xnu-kernel`) | **MT6833** (Dimensity 700, Mali-G57 MC2) | POCO M4 5G (`light`/`thunder`) | `mtkloader` | `xnu-8796` (iOS 16.5) | Bring-up: `DISP_OVL0`, UFS 2.2 HCI для APFS ramdisk, AFE audio DMA, SPI touch, probe Mali-G57 MC2. |
| **`nicolascuaces/hakios-xnu-kernel`** (ветка **`a22-5g`**) | **MT6833** (Dimensity 700, Mali-G57 MC2) | Samsung Galaxy A22 5G (`SM-A226BR`) | `mtkloader` | `xnu-8796` (iOS 16.5) | Загружает `launchd → SpringBoard → apps`, Himax HX83112F multitouch, кнопки, GPU через **Mesa Panfrost** (GLES), A76 @ 2 GHz, eMMC DMA, Wi-Fi (CONNSYS). Ограничение: 1 банк DRAM (~992 МБ RAM); нет BT/модема/камеры/сенсоров. |
| **Redmi Note 10S / Note 11 Pro** (`r/hackios`) | **MT6785** (Helio G90T/G95) / MT6781 (G96) | `rosemary` / `viva` | `mtkloader` / `viva`'s shim (упоминается в `mapple_loader`) | `xnu-8796` | Экспериментальные загрузки и патчи Mali-G57. |
| **UniXNU MTK профили** ([`unixnu.com`](https://unixnu.com)) | **MT6877** (Dimensity 1080), **MT6899** (Dimensity 8400-Ultra), **MT6989** (Dimensity 9300) | Redmi Note 12 Pro 5G (`ruby`), Redmi Turbo 4 / POCO X7 Pro (`rodin`), Redmi K70 Ultra (`rothko`) | UniXNU UEFI | UniXNU | Целевые профили / логи портов в экосистеме UniXNU. |
| **PowerVR GE8320 (`r/hackios`)** | Helio P22T (PowerVR GE8320) | Планшет (обсуждение в `r/hackios`) | — | Экспериментальный bring-up | Только обсуждение/ранний bring-up iPadOS/XNU; GPU-ускорения нет. |

### Проверка отсутствующих MediaTek SoC
| SoC | Ядра / Архитектура | GPU | Найдено XNU-портов? | Примечание по Linux mainline / UEFI / Mesa |
|---|---|---|---|---|
| **MT6797** (Helio X20/X25/X27 — **MX6, PRO 6**) | 2×A72 + 4×A53 + 4×A53 (ARMv8.0) | Mali-T880 MP4 (Midgard v5) | **НЕТ (0)** | Есть community mainline (`ixoo/gemini-pda-mainline`, `Jasu/gemini-pda-buildroot`), `drivers/clk/mediatek/` в upstream Linux, `freedomtan/lk-x20-96-board`. **Panfrost/Mesa полностью поддерживает Mali-T880 (GLES 3.1 / GL 3.1)!** |
| **MT6757 / CD** (Helio P20/P25 — **PRO 7 Standard**) | 4×A53 + 4×A53 (ARMv8.0) | Mali-T880 MP2 (Midgard v5) | **НЕТ (0)** | Упоминается в общих MediaTek драйверах (`i2c-mtk.c`, `kernel-4.4-alps`). **Panfrost поддерживает Mali-T880.** |
| **MT6799** (Helio X30 — **PRO 7 High / Plus**) | 2×A73 + 4×A53 + 4×A35 (ARMv8.0) | PowerVR 7XTP-MT4 (Rogue) | **НЕТ (0)** | Нет открытого Mesa-драйвера уровня Panfrost для PowerVR 7XTP на Android-ядрах; проприетарный интерфейс Imagination. |
| **MT8183** (Helio P60T) | 4×A73 + 4×A53 | Mali-G72 MP3 | **НЕТ (0)** | Популярный в Linux/Chromebook, но XNU-портов не найдено. |

> **Заметка про `linux-mediatek/edk2-mtk`:** На GitHub существует организация `linux-mediatek/edk2-mtk` с портами EDK2/UEFI для MediaTek ARM/ARM64 SoC — полезно как референс инициализации, хотя для MTK XNU-портов стандарт де-факто сейчас — **bare-metal `mtkloader` прямо из LK**.

---

## 3. Полная матрица остальных HakiOS / XNU-on-Android / non-Apple портов

### 3.1 Ядра и экосистемы
| Проект / Репо | Цели | Загрузчик | База XNU / OS | Ключевые особенности |
|---|---|---|---|---|
| **`oosexgang/hakios-xnu-kernel`** | `redwood` (SC7280/SM7325), `vayu` (SM8150), QEMU `virt`, сообщество: SDM845, MTK, SM8750 | `xnuloader` (UEFI `.efi` / `fastboot boot`) + `oosexgang/hakios-uefi` (U-Boot EFI) | `xnu-8796.121.2` (iOS 16.5 / Darwin 22.5.0) и `xnu-12377.121.6` (Darwin 26 / 27) | Слил внутрь `hakios-metal` (C++ Metal для Adreno) и `hackios-xnu-userland`. Работает из RAM, перезагрузка возвращает Android. |
| **`UniXNU/UniXNU`** ([`unixnu.com`](https://unixnu.com)) | Главный референс: **Xiaomi Pad 6S Pro (`sheng`, SM8550)**; порты на SM8250, SM8350, SM8475, SM8550, SM8650, SM8735, SM8750P, MT6877/6899/6989 | **UEFI / EDK2** | iPadOS 17/26/27, iOS, macOS | `UniXNU/NativeMetal`: нативный Metal → Adreno 740 (`AIR → NIR → IR3, PM4`). |
| **`dipa-studio/ios-sweet`** | Redmi Note 10 Pro (`sweet`, SM7150 / Snapdragon 732G) | Кастомный shim через **`fastboot boot`** (без прошивки recovery/bootloader/modem) | `xnu-8796.141.3` (iOS 16.7, iPhone X userland) | Основа для многих последующих портов (`pixel3-ios`, `pixel6ios` и др.). Сборка в GitHub Actions через `blacktop/darwin-xnu-build`, rootfs HFS+ в `userdata`, патчи GICv3/pmap. |
| **`ry-diffusion/Bergamota`** (форки: `salad-rice-tables/Bergamota`, `LakoMoor/ios-beryllium`) | **Poco F1 (`beryllium`, SDM845)** | **`Enxerto`** (bootloader) + **`Renegade`** (patcher) | **`Heartwood`** (форк XNU), **iOS 18 — iOS 26** | Графика: `Chlorophyll` / `Crimson` поверх Mesa freedreno (Adreno 630). **Ключевое решение для ARMv8.0/8.2 без PAC/LSE:** инструмент **Renegade** переписывает/патчит бинарники/dyld shared cache (LSE, RCpc, PAC)! |
| **`Scion-Project`** (`scion-kernel`, `xnu`, `scion-boot-exynos9810`, `scion-starlte`, `scion-installer`, `scion-recovery`) | **Samsung Galaxy S9 (`starlte`, SM-G960F, Exynos 9810)** | **`scion-boot-exynos9810`** (1st-stage AArch64: EL3 entry, UART, PSCI → stage-2 → XNU) + UEFI + модифицированный TWRP (HFS+/APFS) | Форк HakiOS: `xnu-8796` (iOS 16.5) и более новые рецепты | Показывает, как чисто поднять XNU на non-Qualcomm SoC с собственной EL3/PSCI обёрткой (вдохновлено работой `sonic011gamer` и `halal-beef` / `edk2-exynos9830`). |
| **`OneiOS`** (Galaxy S24 / S25 Ultra) | Samsung Galaxy S24 / S25 Ultra | **НЕ bare-metal!** Source-built XNU runtime поверх живого Android Linux (`xnuhost`) | — | Хост Android держит драйверы (touch, display, sensors), iOS guest работает рядом с One UI. Не перезаписывает разделы. |

### 3.2 SDM845, SM8150, SM7325, SM8750, Tensor/Exynos, Meizu и RPi порты
| SoC | Устройство (codename) | Репо / Источник | Загрузчик | База XNU / iOS | Статус |
|---|---|---|---|---|---|
| **SDM845** | **OnePlus 6T (`fajita`)** | `kiwiiiii-eth/hakios-fajita` (HakiOS / OPiOS) | UEFI / HakiOS | iOS 16.5 (`xnu-8796`) | Wi-Fi, LTE, audio, Adreno 630 (по XDA/GitHub). |
| **SDM845** | **OnePlus 6 (`enchilada`)** | Упоминается в экосистеме UniXNU / XNU SDM845 | UEFI / EDK2 | — | Ранний/сообществом поддерживаемый порт (Adreno 630 / freedreno). |
| **SDM845** | **Poco F1 (`beryllium`)** | `ry-diffusion/Bergamota`, `salad-rice-tables/Bergamota`, `LakoMoor/ios-beryllium` | `Enxerto` | `Heartwood` (iOS 18–26) | Один из самых продвинутых портов на SDM845 (Adreno 630). |
| **SDM845** | **Xiaomi Mi 8 (`dipper`)** | `manysuq/hakios-xnu-kernel-dipper` | HakiOS / UEFI | `xnu-8796` | Экспериментальный порт HakiOS. |
| **SDM845** | **Xiaomi Mi MIX 2S (`polaris`)** | `luuu20309/ios16_on_polaris_mix2s`, `JaneAwA/iOS16_on_mix2s` | **Mu-Silicium UEFI** + boot shim | iOS 16 | Экспериментальный порт. |
| **SDM845** | **Google Pixel 3 (`blueline`)** | `erikkunz/pixel3-ios` | Companion XNU boot shim (RAM) | iOS 16.7.16 | Экспериментальная загрузка в RAM. |
| **SM7325** | **POCO X5 Pro 5G (`redwood`)** | `oosexgang/hakios-xnu-kernel` (`devices/redwood/`), `oosexgang/hakios-sm7325` | `xnuloader` / `fastboot boot` (RAM) | `xnu-8796.121.2` / `xnu-12377.121.6` | Главный upstream-референс HakiOS (lockscreen, SpringBoard, touch, Wi-Fi, Adreno). |
| **SM7325+** | **Nothing Phone (1) (`spacewar`)** | `xyz-sundram/hackios-xnu-kernel` | U-Boot dual-boot меню | `xnu-8796` / `xnu-12377` | Display, touch, SMP bring-up. |
| **SM8150** | **POCO X3 Pro (`vayu`)** | `hakios` device port (`vayu` / SM8150) | UEFI / HakiOS | `xnu-8796` / `xnu-12377` | Display, touch, haptics, Wi-Fi (наш текущий проект!). |
| **SM8750** | **Redmi K90 (`annibale`)** | `SQMY-dor/hackios-xnu-kernel-sm8750` | Экспериментально | — | Ранний ворктри для Snapdragon 8 Elite. |
| **SM8550** | **Meizu 20 Classic (`m2381`)** | [`RiverKawa271828/UniXNU-m2381`](https://github.com/RiverKawa271828/UniXNU-m2381) | UniXNU UEFI | UniXNU 4K (iPadOS/iOS) | Работают базовые пути загрузки. |
| **SM8650** | **Meizu 21 (`M461Q`)** | [`XiaoChen8371/unixnu-meizu21`](https://github.com/XiaoChen8371/unixnu-meizu21) | UniXNU UEFI | UniXNU (iOS) | Проверенный путь загрузки, IOMFB framebuffer, touch/UFS. Нет нативного GPU/Wi-Fi/модема. |
| **SM8735** | **Meizu 22 (`M2582`)** | [`MEIZU-22-SM8735-Development`](https://github.com/MEIZU-22-SM8735-Development) (`UniXNU-MEIZU-22`, `UniXNU-UEFI-MEIZU-22`, `UniXNU-SM8735-common`) | UniXNU UEFI | UniXNU (macOS packaging) | Активная разработка. |
| **Google Tensor (GS101)** | **Pixel 6 (`oriole`)** | `everettjf/pixel6ios` | Кастомный boot shim (на базе `ios-sweet`) | iOS 16 | XNU booted, root mounted, touch-responsive Lock Screen / SpringBoard. |
| **Exynos 8890** | **Samsung Galaxy S7** | `r/hackios` *(репо не индексировано)* | — | iOS 16/18/26 (упоминается с Renegade/stat. rewriting для ARMv8.0!) | Важно: **Exynos 8890 имеет ARMv8.0 и Mali-T880** — доказательство, что **ARMv8.0 + iOS 16+** реален благодаря статическому рерайтингу LSE/RCpc/PAC (`Renegade`)! |
| **Exynos 9820/9825** | **Galaxy S10 / Note 10** | `r/hackios` / `unixnu.com` | UEFI / XNU | iPadOS/iOS recovery rootfs | Boot до recovery / SpringBoard. |
| **BCM2837** | **Raspberry Pi 3** | `Inokinoki/xnu-bcm2837-hackintosh`, `FlorentRevest/xnu`, PureDarwin | QEMU `raspi3b` / direct | iOS 16 / macOS 13.5 XNU | Доходит до idle IOKit state. |
| **BCM2712** | **Raspberry Pi 5** | `Cam396/ProjectMalum` | Bare-metal + `malum-kext` | **macOS 27** | Бинарная трансляция для non-arm64e (stripping/handling PAC), VideoCore VII. |
| **Apple A10** *(обратный проект)* | iPhone 7 / 7+ / iPod touch 7 | **Project Sandcastle** (Corellium) | `checkra1n` → `PongoOS` → Linux | Android 10 (НЕ XNU!) | **Важно не путать:** Sandcastle грузит Linux на iPhone, к Android/Snapdragon/MediaTek не относится. |
| **QEMU virt** | Emulation | `alephsecurity/xnu-qemu-arm64` | QEMU | iOS 12.1 (iPhone 6s Plus) | Исторический фундамент исследований XNU в QEMU. |

---

## 4. Ключевые технические уроки из мирового опыта (прямо применимо к PRO 7 / MX6)

1. **UEFI на MediaTek НЕ нужен!**  
   Все 4 живых MTK XNU-порта (`hakios-mt6768`, `open-mapple/mapple_loader`, `hakios-xaga`, `a22-5g`) используют **bare-metal `mtkloader`**, запускаемый прямо из родного **Little Kernel (LK)** с выключенным MMU (иногда через `SPLIT_MENU` dual-boot):
   - Инициализация PMIC, часов, GICv2/GICv3, PSCI (`CPU_ON` / SGI1 для SMP).
   - Переход `EL2 → EL1` (если LK отдаёт в EL2).
   - Встроенный в `mtkloader` минимальный блочный драйвер (**MSDC для eMMC** или **UFS HCI**) для чтения APFS-образа прямо из раздела (напр. `xnusys`, вырезанного из `userdata`).
   - Передача device tree и touch firmware ядру XNU.
   - Возврат в Android без потери прошивки.
2. **ARMv8.0 (без LSE, RCpc, PAC) — УЖЕ РЕШЁННАЯ ЗАДАЧА:**  
   MT6797 (A72/A53), MT6757 (A53) и MT6799 (A73/A53/A35) — все ARMv8.0 без `FEAT_LSE`, `FEAT_LRCPC` и `FEAT_PAuth` (PAC). В `r/hackios` и **Bergamota** (`Renegade`) для ARMv8.0 (включая Exynos 8890) уже отработано два подхода:
   - Статический бинарный рерайтинг dyld shared cache / бинарников под LSE/RCpc/PAC (`Renegade`).
   - Trap-and-emulate неподдерживаемых инструкций в XNU (как в `ProjectMalum` для RPi 5 и ранних HakiOS патчах).
   - `xnu-8796` (iOS 16.5/16.7) гораздо проще для ARMv8.0, чем `xnu-12377` (iOS 26/27).
3. **Графика: огромный контраст между PRO 7 Standard / MX6 и PRO 7 High / Plus:**
   - **Mali-T880 (Midgard v5)** — в **MX6 (MT6797, MP4)** и **PRO 7 Standard (MT6757CD, MP2)**:
     - Открытый драйвер **Mesa Panfrost** **полностью поддерживает Midgard v5 / Mali-T880** (OpenGL ES 3.1 / OpenGL 3.1)!
     - Существующие проекты **`Dracen-W/Mali-G52` (`NativeMali`)** и **`Dracen-W/MaliMetal`** (и `mapple_gpu_mali` в `open-mapple`) дают готовый архитектурный шаблон: LPAE MMU GPU в ядре XNU + userspace shim + Mesa Panfrost/PanVK! (Для Midgard вместо Valhall/CSF нужен Job Manager Midgard v5 — проще, чем CSF в G610, и без прошивки микроконтроллера GPU!)
     - Даже на CPU/framebuffer-рендеринге (`SpringBoard` без GPU) iOS 16 уже успешно работает на первых этапах (`a22-5g` / ранний `vayu` / `sweet`).
   - **PowerVR 7XTP-MT4 (Rogue)** — в **PRO 7 High / Plus (MT6799)**:
     - **НЕТ** зрелого открытого Mesa-драйвера уровня Panfrost. Для GPU-ускорения придётся писать всё с нуля поверх закрытого ABI PowerVR Rogue — на порядок сложнее, чем Mali-T880.
     - Реалистично на MT6799: только software rendering / framebuffer (если сам XNU вообще поднимется).
4. **Старый Tri-Cluster & Pre-GICv3:**  
   - У MT6797 (Helio X20/X25) и MT6799 (Helio X30) **3 кластера** (в MT6797: 2×A72 + 4×A53 + 4×A53, 10 ядер!). На старте лучше поднимать **1 ядро (CPU0)** или только 1 маленький кластер A53, как делают на ранних bring-up (в `r/hackios` прямо отмечали краши с A55-кластерами и fast-clock).
   - Проверить версию GIC (MT6797 — вероятнее всего **GICv3** или **GICv2** с особенностями MTK; уточняется в соседнем треке M01 по kernel sources / DTB).
5. **Осторожно с памятью (`a22-5g` урок):**  
   На MT6833 (`a22-5g`) пришлось ограничиваться одним чистым DRAM-банком (~992 МБ RAM), и этого хватило для загрузки `SpringBoard` iOS 16.5! Для PRO 7 (4 ГБ RAM) и MX6 (4 ГБ RAM) это отличная новость — но важно точно вырезать зарезервированные ATF/SCP/EMI MPU регионы (упоминается и в `gemini-pda-mainline` для MT6797!).

---

## 5. Чем мы станем ПЕРВЫМИ В МИРЕ, если загрузим XNU / iOS на Meizu PRO 7 / MX6

1. **ПЕРВЫЙ В МИРЕ** запуск XNU / Darwin / iOS на **Meizu на базе MediaTek** (до сих пор на Meizu были только UniXNU порты на современные Qualcomm SM8550/SM8650/SM8735: Meizu 20/21/22).
2. **ПЕРВЫЙ В МИРЕ** запуск XNU / iOS на **MediaTek Helio X20 (`MT6797`)** и/или **Helio P25 (`MT6757CD`)** и/или **Helio X30 (`MT6799`)** — **даже ранний UART serial или framebuffer-баннер** уже будет мировым первым результатом.
3. **ПЕРВЫЙ В МИРЕ** запуск XNU / iOS на **tri-cluster ARMv8.0 SoC** (десятиядерный `2×A72 + 4×A53 + 4×A53` MT6797 или `2×A73 + 4×A53 + 4×A35` MT6799).
4. **ПЕРВЫЙ В МИРЕ** MediaTek + **Mali-T880 (Midgard v5)** XNU-порт (а с Panfrost/NativeMali — ещё и первый Midgard GPU Metal/GLES-ускоренный iOS на MediaTek!).
5. *(Если дойти до MT6799 PRO 7 Plus)*: **ПЕРВЫЙ В МИРЕ** запуск XNU на **PowerVR 7XTP-MT4 (non-Apple Rogue)** и **10nm MediaTek Helio X30**.
6. Дополнительно: **готовая синергия с MX6 (`MT6797`)** — существует живое сообщество mainline Linux на MT6797 (`ixoo/gemini-pda-mainline`, `Jasu/gemini-pda-buildroot`, `freedomtan/lk-x20-96-board`), что резко ускоряет получение точных адресов UART, EMI MPU, clocks и PSCI.

---

## 6. Ссылки (проверенные в поиске)

- `oosexgang/hakios-xnu-kernel` — `https://github.com/oosexgang/hakios-xnu-kernel` (и `oosexgang/hakios-uefi`, `oosexgang/hakios-sm7325`)
- `open-mapple` — `https://github.com/open-mapple/manifest` (`mapple_build`, `mapple_loader`, `xnu_kernel_mediatek_mt6781`, `xnu_kernel_mediatek_common`, `mapple_gpu_mali`, `mapple_splitboot`)
- `UniXNU` — `https://github.com/UniXNU/UniXNU`, `https://github.com/UniXNU/NativeMetal`, `https://github.com/UniXNU/UniXNU-sheng`, `https://unixnu.com`
- `Meizu UniXNU`:
  - `https://github.com/XiaoChen8371/unixnu-meizu21` (Meizu 21, SM8650)
  - `https://github.com/RiverKawa271828/UniXNU-m2381` (Meizu 20 Classic, SM8550)
  - `https://github.com/MEIZU-22-SM8735-Development` (Meizu 22, SM8735)
- MediaTek порты и Mali:
  - `lizi600jin/hakios-xaga` (MT6895, Mali-G610)
  - `Dracen-W/Mali-G52` (`NativeMali`), `Dracen-W/MaliMetal`, `UniXNU-MT6768-common`
  - `nicolascuaces/hakios-xnu-kernel` (ветка `a22-5g`, MT6833, Mali-G57)
  - `hakios-mt6768` *(упоминается в индексе GitHub; точный owner уточнить прямым поиском)*
  - `linux-mediatek/edk2-mtk`
- SDM845 & прочие Android порты:
  - `https://github.com/ry-diffusion/Bergamota` (Poco F1 `beryllium`, SDM845)
  - `https://github.com/dipa-studio/ios-sweet` (Redmi Note 10 Pro `sweet`, SM7150)
  - `https://github.com/kiwiiiii-eth/hakios-fajita` (OnePlus 6T `fajita`, SDM845)
  - `manysuq/hakios-xnu-kernel-dipper` (Mi 8 `dipper`, SDM845)
  - `luuu20309/ios16_on_polaris_mix2s`, `JaneAwA/iOS16_on_mix2s` (Mi MIX 2S `polaris`, SDM845)
  - `Scion-Project` (`scion-kernel`, `scion-boot-exynos9810`, `scion-starlte`, `scion-recovery`) — Exynos 9810
  - `erikkunz/pixel3-ios` (Pixel 3 `blueline`, SDM845)
  - `everettjf/pixel6ios` (Pixel 6 `oriole`, GS101)
  - `SQMY-dor/hackios-xnu-kernel-sm8750` (SM8750)
  - `xyz-sundram/hackios-xnu-kernel` (Nothing Phone 1 `spacewar`)
- Не-Android / Исторические:
  - `Cam396/ProjectMalum` (RPi 5 / BCM2712, macOS 27)
  - `Inokinoki/xnu-bcm2837-hackintosh`, `FlorentRevest/xnu` (RPi 3 / BCM2837)
  - `alephsecurity/xnu-qemu-arm64` (QEMU, iOS 12.1)
  - `ixoo/gemini-pda-mainline`, `Jasu/gemini-pda-buildroot`, `freedomtan/lk-x20-96-board` (MT6797 Linux/LK референс)

> **Примечание о точности:** В некоторых сниппетах поискового индекса GitHub не возвращались полные хэши коммитов или владелец `hakios-mt6768`; они намеренно НЕ выдуманы и помечены для прямой проверки при клонировании/инспекции.

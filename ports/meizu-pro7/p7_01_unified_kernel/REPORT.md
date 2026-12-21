# P7-01 — Unified Meizu PRO 7 (`MT6757CD`) XNU-8796 Kernel Integration Patcher & Subsystem Wiring

**Deliverable Directory:** `/home/vlad/brawl2/meizu-pro7-work/p7_01_unified_kernel/`  
**Target XNU Tree Verified (Ephemeral Shadow Copy, Live Tree Never Mutated):** `build:/mnt/rb3/hakios-spill/i16-f12/tree/` (`DEVELOPMENT_ARM64_BCM2837`, XNU-8796)  
**Wave 1 Sources Integrated (Read-Only, Never Mutated):** `/home/vlad/brawl2/meizu-ios-work/mz02..mz11`  
**Upstream Reference Inspected:** `wt-upstream-main` (`remotes/upstream/mtk:xnu/files/osfmk/arm64/loader_return.c`, `xnu/redwood.patch`)

---

## 1. Deliverables Produced

| File | Purpose |
|---|---|
| `apply_pro7_full_kernel.py` | 2-pass idempotent, lexical-brace-checked master patcher (`--check`, `--apply`, `--verify-applied`, `--mz-root`, `--print-hashes`) chaining `MZ02` + installing all 9 standalone freestanding logic headers verbatim + installing/adapting all 18 PRO 7 kernel `.c` modules + wiring all 10 XNU-8796 glue hooks (45 total targets). |
| `mtk_pro7_registry.c` | Unified PRO 7 subsystem coordinator (`STARTUP(EARLY_BOOT, STARTUP_RANK_FIRST/LAST)`), single owner of `SYSCTL_NODE(_kern, OID_AUTO, meizu, ...)`, read-only `sysctl kern.meizu.pro7_status`, BSD opt-in dispatchers, warm-return `mtk_pro7_quiesce_all()`, and weak default linkage shims (`RedwoodMaliStart`, `gMali*`). |
| `mtk_pro7_glue_shims.h` | Shared C/C++ cross-subsystem header declaring all PRO 7 registry, core, display, USB, eMMC, I2C, touch, keys, battery, audio, Mali, camera, torch, CCCI, and CONNSYS entry points cleanly. |
| `REPORT.md` | This report: audit fixes, 30-object real `xnu-clang` compile & zero-PAN/zero-LSE matrix, `llvm-nm` symbol audit, and exact `mach.development.pro7s` build commands. |

---

## 2. Safety & Architecture Invariants

- **Strictly opt-in (`default=0`), one variable per run:** There is **no** `meizu_pro7_all` boot-arg. Every subsystem requires its own independent boot-arg (`meizu_mtk`, `mtk_wdt_dis`, `mtk_eoimode_fix`, `mtk_sysirq`, `mtk_psci_smc32`, `mtk_uart`, `meizu_fb`, `meizu_fb_flip`, `meizu_backlight`, `meizu_rear_amoled`, `meizu_usb`, `meizu_emmc`, `meizu_touch`, `meizu_keys`, `meizu_batt`, `meizu_haptic`, `meizu_audio`, `meizu_hifi_dac`, `meizu_mali`, `meizu_cam`, `meizu_torch`, `meizu_ccci`, `meizu_connsys_bt`, `meizu_connsys_wifi`).
- **Zero QEMU / `vayu` regressions:** When `meizu_mtk=0` / omitted and individual `meizu_*` boot-args are omitted, **zero** `ml_io_map()` calls, **zero** MMIO reads/writes, and **zero** `/dev/` nodes are created by any PRO 7 driver.
- **Strict peripheral hygiene (zero unrelated controller code). Zero secrets.**
- **Dynamic `cdevsw` / `bdevsw` only:** Every character/block device uses `cdevsw_add(-1, ...)` / `bdevsw_add(-1, ...)` — zero hardcoded major/minor conflicts.

---

## 3. Audit Findings & In-Memory Adaptations Resolved (`i16-f12/tree`)

All 9 Wave 1 freestanding logic headers (`mtk_meizu_*_logic.h`, `mtk_usb_udc_logic.h`, `mtk_mali_t880_logic.h`) were copied **verbatim** without modification. The following real `i16-f12/tree` header/symbol quirks were caught and resolved cleanly inside `apply_pro7_full_kernel.py` (never mutating `meizu-ios-work/mz*`):

1. **Unified `kern.meizu` sysctl ownership (`mtk_meizu_emmc.c` + `mtk_pro7_registry.c`):**
   - `mz06/mtk_meizu_emmc.c` originally defined `SYSCTL_NODE(_kern, OID_AUTO, meizu, ...)`, which would collide with `kern.meizu.pro7_status` in `mtk_pro7_registry.c`.
   - Adapted `mtk_meizu_emmc.c` to `SYSCTL_DECL(_kern_meizu)` + exported `bool meizu_emmc_is_active(void)`, with `mtk_pro7_registry.c` owning `SYSCTL_NODE(_kern, OID_AUTO, meizu, ...)`.
2. **`<sys/redwood_input.h>` → `<sys/hakios.input.h>` (`mtk_meizu_touch.c`, `mtk_meizu_pwrap_batt.c`):**
   - `i16-f12/tree/bsd/sys/` provides `hakios.input.h` (not `redwood_input.h`).
   - Removed the `#ifndef hakios_touch_post / #define hakios_touch_post redwood_touch_post` macro that shadowed the real `hakios_touch_post()` function, and mapped `struct redwood_battery_state` / `redwood_battery_report()` to `struct hakios_battery_state` / `hakios_battery_report()` (which directly invokes `HakiosBatteryReport()` in `iokit/Kernel/hakios.battery.cpp`).
3. **`_kern_redwood` sysctl parent & `RedwoodMaliStart` linkage (`mtk_mali_t880.c`):**
   - `i16-f12/tree` has no `_kern_redwood` sysctl node; remapped `mtk_mali_t880.c` sysctls (`mali`, `mali_id`, `mali_soc`, `mali_sync`, `mali_faults`) under `_kern_meizu`.
   - Added `__attribute__((weak))` default symbols for `RedwoodMaliStart()` and `gMali{Clients,Buffers,Submits,Failed,Shown}` in `mtk_pro7_registry.c` so linking succeeds cleanly even without a separate IOKit Mali user-client.
4. **Full USB UDC link closure (`mtk_usbnet_bridge.c` + `mtk_mtu3.c` + `mtk_musb.c`):**
   - Registered both `bsd/dev/mtk_mtu3.c` and `bsd/dev/mtk_musb.c` under `standard` in `bsd/conf/files` so `mtk_musb_xnu_map`, `mtk_musb_xnu_mmio_ops`, and `mtk_musb_ep0_status_ack` resolve cleanly at link time.
5. **Dual board macro in `makedefs/MakeInc.def`:**
   - Added `-DMEIZU_MTK_BOARD_PRO7=1` alongside `-DMEIZU_MTK_ARMV80_PRO7=1` under `MEIZU_MTK_ARMV80=1` (`MEIZU_MTK_BOARD=pro7`).
6. **Exact opt-in XNU-8796 subsystem glue hooks wired:**
   - `bsd/conf/files`: registers all 18 PRO 7 `.c` modules under `standard`.
   - `bsd/dev/vayu_usbnet.c`: `meizu_usb=1|2` → `mtk_usbnet_init()` + full `mtk_usbnet_*` dispatch when `mtk_usbnet_is_active()` (0 overhead when off).
   - `bsd/dev/hakios.input.c`: invokes `mtk_pro7_registry_bsd_input_hook()` (I2C, Touch, Keys, Battery, Rear AMOLED, Mali, CCCI, CONNSYS — each behind its own boot-arg).
   - `bsd/dev/hakios.audio.c`: invokes `mtk_pro7_registry_bsd_audio_hook()` (AFE/CS43130, Torch, Camera — each behind its own boot-arg).
   - `bsd/dev/hakios.image.c`: guards `part_open()` with `meizu_emmc_is_active()` so Qualcomm UFS lookup is skipped when PRO 7 eMMC is active.
   - `bsd/kern/bsd_init.c` + `iokit/bsddev/IOKitBSDInit.cpp`: wires `meizu_emmc_devfs()` after `/dev` mount and `meizu_emmc=2` → `meizu_emmc_root(root)` in `IOFindBSDRoot()`.
   - `iokit/Kernel/MiniIOMobileFramebuffer.cpp`: wires `meizu_fb=1|2` → `mtk_meizu_fb_init()`, per-frame `mtk_meizu_fb_present(0)`, and `meizu_backlight=1` → `hakios_display_brightness`.
   - `iokit/Kernel/hakios.battery.cpp`: tags `MeizuBatteryBackend` IORegistry property when `meizu_batt=1|2`.
   - `pexpert/arm/pe_serial.c` + `osfmk/arm64/loader_return.c`: wires `mtk_pro7_quiesce_all()` in `loader_return()` and opt-in `mtk_uart_loader_log_putc()` mirroring in `loader_log_putc()` (adapted from `remotes/upstream/mtk`; 0 MMIO when `mtk_uart=0` / `meizu_mtk=0`), preserving `loader_return_after=N`.

---

## 4. Verification Results (Ephemeral Shadow Copy on `build` VM)

### 4.1 2-Pass Patcher Idempotency & Lexical Balance

Verified on an ephemeral shadow copy (`mktemp -d /mnt/rb3/hakios-spill/p7_01.XXXXXX`, cleaned on exit; live tree untouched):
- `--check`: **45 / 45 targets OK** (every anchor unique, every C/C++/H file lexically brace-balanced).
- `--apply` Pass 1 vs Pass 2: **45 / 45 files SHA-256 byte-for-byte identical** (`diff -u` empty).
- `--verify-applied`: **45 / 45 targets verified OK**.

### 4.2 Real `xnu-clang` Compile & Zero-PAN / Zero-LSE Disassembly Matrix

Compiled with REAL `xnu-clang` / `xnu-clang++` (`arm64-apple-ios16.5`, exact `i16-f12` `DEVELOPMENT_ARM64_BCM2837` component `.CFLAGS`/`.CXXFLAGS` with `+pan` stripped, `-DMEIZU_MTK_ARMV80=1 -DMEIZU_MTK_ARMV80_PRO7=1 -DMEIZU_MTK_BOARD_PRO7=1 -mcpu=cortex-a53`):

#### A. All 18 PRO 7 Kernel Modules (`bsd/dev/*.c`)

| # | Kernel Module | Object Size (B) | Insns | PAN Insns | LSE Atomics | Status |
|---:|---|---:|---:|---:|---:|---|
| 1 | `bsd/dev/mtk_meizu_core.c` | 56,976 | 1,218 | 0 | 0 | **PASS** |
| 2 | `bsd/dev/mtk_pro7_registry.c` | 40,920 | 490 | 0 | 0 | **PASS** |
| 3 | `bsd/dev/mtk_meizu_fb.c` | 40,232 | 1,047 | 0 | 0 | **PASS** |
| 4 | `bsd/dev/mtk_pro7_rear_amoled.c` | 100,920 | 4,412 | 0 | 0 | **PASS** |
| 5 | `bsd/dev/mtk_mtu3.c` | 72,904 | 3,079 | 0 | 0 | **PASS** |
| 6 | `bsd/dev/mtk_musb.c` | 60,464 | 2,416 | 0 | 0 | **PASS** |
| 7 | `bsd/dev/mtk_usbnet_bridge.c` | 59,544 | 1,729 | 0 | 0 | **PASS** |
| 8 | `bsd/dev/mtk_meizu_emmc.c` | 151,896 | 4,303 | 0 | 0 | **PASS** |
| 9 | `bsd/dev/mtk_meizu_i2c.c` | 42,232 | 1,613 | 0 | 0 | **PASS** |
| 10 | `bsd/dev/mtk_meizu_touch.c` | 57,352 | 1,238 | 0 | 0 | **PASS** |
| 11 | `bsd/dev/mtk_meizu_pwrap_batt.c` | 46,280 | 1,087 | 0 | 0 | **PASS** |
| 12 | `bsd/dev/mtk_meizu_afe.c` | 76,056 | 2,212 | 0 | 0 | **PASS** |
| 13 | `bsd/dev/mtk_cs43130_dac.c` | 42,000 | 1,311 | 0 | 0 | **PASS** |
| 14 | `bsd/dev/mtk_mali_t880.c` | 126,192 | 2,970 | 0 | 0 | **PASS** |
| 15 | `bsd/dev/mtk_meizu_camera.c` | 84,184 | 2,621 | 0 | 0 | **PASS** |
| 16 | `bsd/dev/mtk_meizu_torch.c` | 30,824 | 505 | 0 | 0 | **PASS** |
| 17 | `bsd/dev/mtk_meizu_ccci.c` | 97,736 | 994 | 0 | 0 | **PASS** |
| 18 | `bsd/dev/mtk_meizu_btif_connsys.c` | 61,944 | 1,238 | 0 | 0 | **PASS** |

#### B. All 12 Patched XNU-8796 Core & Subsystem Glue Files

| # | Patched XNU File | Object Size (B) | Insns | PAN Insns | LSE Atomics | Status |
|---:|---|---:|---:|---:|---:|---|
| 19 | `bsd/dev/vayu_usbnet.c` | 105,016 | 3,293 | 0 | 0 | **PASS** |
| 20 | `bsd/dev/hakios.input.c` | 42,824 | 874 | 0 | 0 | **PASS** |
| 21 | `bsd/dev/hakios.audio.c` | 38,288 | 737 | 0 | 0 | **PASS** |
| 22 | `bsd/dev/hakios.image.c` | 90,184 | 1,094 | 0 | 0 | **PASS** |
| 23 | `bsd/kern/bsd_init.c` | 170,312 | 1,080 | 0 | 0 | **PASS** |
| 24 | `pexpert/arm/pe_serial.c` | 25,496 | 758 | 0 | 0 | **PASS** |
| 25 | `osfmk/arm64/gic_v3_irq.c` | 112,304 | 2,099 | 0 | 0 | **PASS** |
| 26 | `osfmk/arm64/psci_smp.c` | 136,016 | 2,421 | 0 | 0 | **PASS** |
| 27 | `osfmk/arm64/loader_return.c` | 126,488 | 2,182 | 0 | 0 | **PASS** |
| 28 | `iokit/bsddev/IOKitBSDInit.cpp` | 299,784 | 2,651 | 0 | 0 | **PASS** |
| 29 | `iokit/Kernel/MiniIOMobileFramebuffer.cpp` | 502,536 | 9,146 | 0 | 0 | **PASS** |
| 30 | `iokit/Kernel/hakios.battery.cpp` | 191,984 | 883 | 0 | 0 | **PASS** |
| — | **TOTAL (30 Objects)** | — | **61,701** | **0** | **0** | **30 / 30 PASS** |

### 4.3 `llvm-nm` Global Symbol Conflict & Link-Closure Audit

- **Defined global symbols across all 18 PRO 7 `.o` files:** `118`
- **Duplicate global symbols across all 18 PRO 7 `.o` files:** **`0`**
- **Cross-module symbols resolved internally among PRO 7 `.o` files:** `34`
- **External kernel symbols referenced by PRO 7 `.o` files:** `106`
- **Cross-check against live linked `mach.development.bcm2837` (56,858 symbols):** **`106 / 106` present (`MISSING_IN_KERNEL=0`)**, **`0` symbol collisions (`PRO7_KERNEL_CLASHES=0`)**.

---

## 5. Exact Integration & Build Command for `mach.development.pro7s`

Run on `build` VM against a dedicated working copy (never directly on `i16-f12/tree`):

```bash
# 1. Create dedicated PRO 7 build tree copy on build VM
cp -a /mnt/rb3/hakios-spill/i16-f12/tree /mnt/rb3/hakios-spill/pro7s-xnu-tree

# 2. Apply unified P7-01 master kernel patcher (2-pass idempotent + verified)
python3 apply_pro7_full_kernel.py \
    --tree /mnt/rb3/hakios-spill/pro7s-xnu-tree \
    --mz-root /path/to/meizu-ios-work \
    --apply
python3 apply_pro7_full_kernel.py \
    --tree /mnt/rb3/hakios-spill/pro7s-xnu-tree \
    --mz-root /path/to/meizu-ios-work \
    --verify-applied

# 3. Build ARMv8.0-A Meizu PRO 7 kernel (PAN=0, -mcpu=cortex-a53, 8 cores / 2 clusters)
cd /mnt/forge/vlad/hakios/legacy
source ./xnu-env.sh
export THEOS=/mnt/forge/vlad/hakios/theos
export PATH=/mnt/forge/vlad/hakios/env/bin:/mnt/forge/vlad/hakios/env/llvm18:$PATH
export XNU_SRC=/mnt/rb3/hakios-spill/pro7s-xnu-tree
make -C "$XNU_SRC" -j8 \
    SDKROOT="$XNU_SDK_PATH" \
    ARCH_CONFIGS=ARM64 \
    KERNEL_CONFIGS=DEVELOPMENT \
    MACHINE_CONFIGS=BCM2837 \
    MEIZU_MTK_ARMV80=1 \
    MEIZU_MTK_BOARD=pro7

# 4. Resulting unified PRO 7 kernel image:
cp "$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837" \
   /mnt/rb3/hakios-spill/meizu-artifacts/mach.development.pro7s
```

### Safe Boot-Arg Matrix (One Variable Per Run)

- **QEMU `-cpu cortex-a53` smoke (0 HW MMIO writes):** *(no `meizu_*` args)*
- **Day-1 PRO 7 bring-up:** `meizu_mtk=1 mtk_wdt_dis=1 mtk_eoimode_fix=1 loader_return_after=30`
- **Add UART0 console mirror:** `+ mtk_uart=1`
- **Add primary AMOLED CMD-mode flush:** `+ meizu_fb=1` (then `+ meizu_backlight=1`)
- **Add rear 1.91" AMOLED `/dev/meizu-rear-fb`:** `+ meizu_rear_amoled=1`
- **Add USB MTU3 CDC-ECM + USBMux:** `+ meizu_usb=1`
- **Add eMMC MSDC0 RO+RAM-COW (`/dev/emmc0` or root):** `+ meizu_emmc=1` (or `meizu_emmc=2`)
- **Add Touch / mBack Keys / Battery:** `+ meizu_touch=1` / `+ meizu_keys=1` / `+ meizu_batt=1`
- **Add Audio AFE + CS43130 Hi-Fi DAC:** `+ meizu_audio=1 meizu_hifi_dac=1`
- **Add Mali-T880 / Camera / Torch / Modem / CONNSYS:** `+ meizu_mali=1`, `+ meizu_cam=1`, `+ meizu_torch=1`, `+ meizu_ccci=1`, `+ meizu_connsys_bt=1`

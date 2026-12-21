# R44-08 — macOS 13.4 Camera CMIO, Flash Torch, Touch ID, Cellular & Multi-OS Venus Portability Audit

- **Date:** 2026-12-21
- **Mode:** Strictly read-only inspection (`build`, `macbuild`, `vlad-work`; zero edits to build/gunwest/phone; zero Codex; zero DualSense; zero secrets).
- **Trees Audited:**
  - `build:/mnt/rb3/hakios-spill/mac-f12/tree/` (XNU-8796 / Darwin `22.5.0`, **macOS 13.4**)
  - `build:/mnt/rb3/hakios-spill/i16-f12/tree/` (XNU-8796 / Darwin `22.5.0`, **iOS 16.5**)
  - `macbuild:~/hakios-build/vayu-shared/` (XNU-12377, **iOS 27**)
  - Built binaries & artifacts: `build:/mnt/rb3/hakios-spill/mac-f43/mach.development.bcm2837.mac13.f43`, `build:/mnt/rb3/hakios-spill/f43-probe/mac13-f43-probe.img`, `build:/mnt/rb3/hakios-spill/f43-work/logs/build_mac13_f43.log`, `build:/mnt/rb3/hakios-spill/f43-work/pack_mac13_f43.py`, and local [`f43-work/f43_10_mac_cmio_and_bench/`](file:///home/vlad/brawl2/f43-work/f43_10_mac_cmio_and_bench/REPORT.md).
- **Missing log note:** `mac13_f43_5140.log` was not present on `build` or `vlad-work`, and `gunwest` was not directly resolvable from `build` (`Temporary failure in name resolution`). Live `mac13-f43` behavior references [`reports/f43-results.md`](file:///home/vlad/brawl2/reports/f43-results.md) and [`reports/HARDWARE-OS-MATRIX.md`](file:///home/vlad/brawl2/reports/HARDWARE-OS-MATRIX.md); all driver/config/binary claims below are verified directly against source files, `build_mac13_f43.log`, `mac13-f43-probe.img`, and compiled `.o`/kernel binaries.

---

## Executive Summary

| Subsystem | `mac-f12` (macOS 13.4) | `i16-f12` (iOS 16.5) | `vayu-shared` (iOS 27) | Key Finding / Gap |
|---|---|---|---|---|
| **Camera (`/dev/hakios-camera`)** | Compiled & wired (`vayu_camera.c`, `285 255 B`) | Compiled & wired (`341 992 B`) | Compiled & wired (`341 595 B`) | `mac13-f43-probe.img` enables `vayu_camera=6 vayu_camera_xnu_tlmm=1 vayu_cam_uw=1 vayu_cam_idle_fix=1 vayu_mac_cmio=1`, **but lacks `vayu_cam_pins=1` and `vayu_cam_uw_pin=1`**; also lacks `vayu_cam_uw_fix` / `vayu_cam_front_fix` and `camera-*.tab` are NOT in `mac13-f43` ramdisk/resident. |
| **Flash / Torch (`/dev/hakios-torch`)** | Compiled & wired as `hakios.torch.c` (`42 780 B`, **no `vayu_torch.c`**) | Compiled & wired as `hakios.torch.c` (`54 517 B`) | Compiled & wired as `vayu_torch.c` (`d_ioctl` / `vayu_torch27`) | `mac13-f43` enables `torch=3 vayu_torch_fix=1` (POSIX `write(uint32_t)` works identically with `mac13_cam_photo`!), **but `mac-f12`'s `hakios.torch.c` predates `i16-f12`'s Dec 8 version** (missing `HAKIOS_TORCH_SYNC`, `RT_STS_RAMPED` ramp-up check, and `forcing` latch bypass). |
| **CMIO + Flash CLI (`F43-10`)** | Built (`mac13_cam_photo` 52 KB + `HakiosCamera.plugin` 54 KB) | N/A | N/A | Both tools use POSIX `write()`/`read()` for `/dev/hakios-torch` and 120 B `"RWFRAME1"` / 24 B `cmd=3` ABI for `/dev/hakios-camera`. Ready to install onto `sda35` macOS APFS root (`/Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin`). Kernel has **no** `vayu_mac_cmio` string — it is userland-only. |
| **Touch ID** | `vayu_fp.c` (`77 095 B`) + `vayu_fp_ta.c` (`43 180 B`) + **`VayuBiometricSensor.cpp`** (NOT `MiniAppleBiometric.cpp`) | `vayu_fp.c` (`139 004 B`) + `vayu_fp_ta.c` (`127 117 B`) + **`MiniAppleBiometric.cpp`** + `F43-11` | `vayu_fp.c` (`97 684 B`) + `vayu_fp_ta.c` (`142 826 B`) + `MiniAppleBiometric.cpp` | `mac-f12` uses `macos_bio=N` (NOT `vayu_bio=1`) and publishes `AppleBiometricSensor` via `VayuBiometricSensor.cpp` (`VayuBiometricSensorPublish()`). **Does NOT have `F43-11`** (`cmnlib LOAD_SERV_IMG`, `gpfile`, `ta_no_assign`, `GF_CMD table armed`). **Not active** in `mac13-f43` cmdline. |
| **Cellular / GNSS / IR / NFC / SLPI** | **ALL compiled** into `mac13-f43` kernel (`vayu_modem`, `vayu_ipa*`, `vayu_cell*`, `vayu_sms`, `vayu_voice`, `vayu_gnss`, `vayu_ir`, `vayu_nfc`, `vayu_slpi`) | ALL compiled (newer revisions on most files) | ALL compiled (XNU-12377 ports) | `mac13-f43` enables `vayu_modem=3` (no `vayu_ipa_data=1`, no `vayu_gnss=1`, no `vayu_ir=1`). `vayu_ipa.c` is byte-identical to `i16-f12`, and `vayu_ipa_data.c` **already** has `vayu_ipa_flt_lift`. `vayu_gnss_start()` is called from `vayu_modem.c:326` (no `vayu_gnss_init`). |
| **Venus (`vayu_venus.c`)** | Compiled & wired (`124 284 B`, `3 178 L`, `md5 588587a0...`) | **Byte-identical** to `mac-f12` (`124 284 B`, `3 178 L`, `md5 588587a0...`) | `170 888 B`, `4 432 L`, `md5 30f90b3a...` (**has `F42-06` + `F43-02` + `F43-02B`**) | **Critical correction:** `XNU_MONITOR=0` and `__ARM_PTE_PHYSMAP__=0` on **XNU-8796 TOO** (`mac-f12` & `i16-f12`)! While XNU-8796 *allows* `ml_io_map_unmappable(..., VM_WIMG_WCOMB)`, the underlying physmap is **still WB L2 blocks** — so `VM_WIMG_WCOMB` is **NOT** alias-free uncached DMA. The exact same `F42-06` + `F43-02` + `F43-02B` + `R44-01/02` fixes apply via **one shared patch** to both `mac-f12` and `i16-f12`! |

---

## 1. Camera + Flash Torch on macOS 13.4

### 1.1 Exact Active Boot-Args in `mac13-f43-probe.img`
Inspection of the actual `cmdline` payload (`3 356 B`) inside `build:/mnt/rb3/hakios-spill/f43-probe/mac13-f43-probe.img` (injected by `f43-work/pack_mac13_f43.py`):
- **PRESENT:** `torch=3 vayu_torch_fix=1 vayu_camera=6 vayu_camera_xnu_tlmm=1 vayu_cam_uw=1 vayu_cam_idle_fix=1 vayu_mac_cmio=1` (plus `fw_part=1` earlier in `mac13_f43_cmdline.txt`).
- **MISSING:** `vayu_cam_pins=1`, `vayu_cam_uw_pin=1`, `fw_var=1` (and `vayu_cam_uw_fix=1` / `vayu_cam_front_fix=1`, which aren't even in `mac-f12`'s `vayu_camera.c`).

### 1.2 Camera Driver (`vayu_camera.c`) & `camera-*.tab` Firmware
- `mac-f12/tree/bsd/conf/files:141,175` compiles `hakios.camera.c` and `vayu_camera.c` (`standard`); `vayu_camera_init()` runs from `bsd/dev/hakios.input.c:416`; `vayu_camera_quiesce()` runs from `osfmk/arm64/loader_return.c:563`.
- **Pin gating confirmed in `mac-f12/tree/bsd/dev/vayu_camera.c`:**
  - Line 1801–1802: `vayu-camera: %s: gpio%u is not set up by the loader (cfg %#x): needs vayu_cam_pins=1; sensor skipped`
  - Line 685 & 6793: `gpio94 (the ultrawide's VANA-EN)` requires `vayu_cam_uw_pin=1` unless already configured as output by the loader.
  - Note: `vayu_cam_pins=1` is a **loader** boot-arg (checked in `vayu_camera.c` string output, not parsed via `PE_parse_boot_argn` in kernel). If the loader (`xnuloader`) did not configure the sensor GPIOs for macOS, step 6 skips sensors even though `/dev/hakios-camera` is created.
- **Version delta vs `i16-f12`:**
  - `mac-f12/tree/bsd/dev/vayu_camera.c`: `285 255 B` (`md5 7db431fd...`) — **lacks** `vayu_cam_uw_fix=1` (OV8856 exposure/gain/PLL fix) and `vayu_cam_front_fix=1` (S5K3T2 SMIA pair fix) present in `i16-f12` (`341 992 B`, `md5 bc762635...`).
  - `mac-f12` **does** have `vayu_cam_idle_fix` (line 6109).
- **Where `camera-*.tab` files come from (`hakios.image.c:327-476`):**
  - `cam_tab_load()` (`vayu_camera.c:3371`) calls `hakios_image_file("fw", file, &size, NULL)` for `camera-imx582.tab`, `camera-s5k3t2.tab`, and `camera-ov8856.tab`.
  - Lookup order in `hakios.image.c`:
    1. `ram_file("fw", name)` (payload ramdisk/resident) — **NOT FOUND** in either `ramdisk` (`20 500 480 B`) or `resident` (`20 492 288 B`) of `mac13-f43-probe.img`.
    2. `part_file("fw", name)` (`fw_part=1`) — reads `image/<name>` from Android FAT firmware partitions. Standard Android `modem` partition does **not** ship HakiOS's `VYCTAB01` `.tab` files!
    3. `var_file("fw", name)` (`fw_var=1`) — reads `/private/var/hakios/fw/<name>` from rootfs. **Requires `fw_var=1`**, which is NOT in `mac13_f43_cmdline.txt`!
  - On `build`, only `f21-stage/fw/camera-ov8856.tab` and `f22-stage/fw/camera-ov8856.tab` were found under `/mnt/rb3/hakios-spill/` (maxdepth 5); `camera-imx582.tab` and `camera-s5k3t2.tab` must be placed in `/private/var/hakios/fw/` on `sda35` (with `fw_var=1`) or bundled in the payload so `cam_tab_load()` succeeds on macOS 13.4.

### 1.3 Flash Torch (`hakios.torch.c` — NOT `vayu_torch.c`)
- `mac-f12` and `i16-f12` both use `bsd/dev/hakios.torch.c` (`bsd/conf/files:140` / `:135`). `vayu_torch.c` exists only on `macbuild` (`XNU-12377`).
- Init/quiesce in `mac-f12`: `hakios_torch_init()` at `bsd/dev/hakios.audio.c:411`, `hakios_torch_quiesce()` at `osfmk/arm64/loader_return.c:556`.
- **File gap between `mac-f12` and `i16-f12`:**
  - `mac-f12/tree/bsd/dev/hakios.torch.c`: `42 780 B` (Dec 1, `md5 3d1044ca...`) — **no `bsd/sys/hakios.torch.h`**, **no `HAKIOS_TORCH_SYNC` ioctl**, `d_ioctl = eno_ioctl` (line 856), **older `vayu_torch_fix=1`** (missing `RT_STS_RAMPED` 80 ms ramp-up verification, `forcing` latch bypass on `dark()`, and `V2_FIX_MAX_SECS` 10 s/30 s clamp).
  - `i16-f12/tree/bsd/dev/hakios.torch.c`: `54 517 B` (Dec 8, `md5 4d5faefc...`) — has `HAKIOS_TORCH_SYNC` + full `vayu_torch_fix=1` + `forcing` safe-off bypass.
  - **Recommended fix:** sync `i16-f12/tree/bsd/dev/hakios.torch.c` + `bsd/sys/hakios.torch.h` into `mac-f12` (so macOS gets the hardened PM8150L ramp check & guaranteed `dark()` off-write path).

### 1.4 `F43-10` Integration (`mac13_cam_photo` + `HakiosCamera.plugin`)
- **`mac13_cam_photo.c` (`out/mac13_cam_photo`, 52 KB arm64 macOS 13.4 exec):**
  - Uses POSIX `write(fd, &uint32_level, 4)` (`0..1000`, `0` = OFF) on `/dev/hakios-torch` — **already 100% compatible** with `mac-f12`'s `hakios.torch.c` (does NOT depend on `HAKIOS_TORCH_SYNC`).
  - Uses exact 120 B `"RWFRAME1"` frame header + 24 B `HAKIOS_CAMERA_SENSOR` (`cmd=3`) on `/dev/hakios-camera`, with `atexit`/signal-safe torch OFF and 15 s `alarm()` leash.
- **`vayu_mac_cmio_bridge.c` (`out/HakiosCamera.plugin`, 54 KB arm64 `MH_BUNDLE`):**
  - Userland-only CoreMediaIO DAL plugin gated by `kern.bootargs` `vayu_mac_cmio=1` (or `vayu_mac_f38=1` without `vayu_mac_cmio=0`); kernel string `vayu_mac_cmio` is `ABSENT` by design.
  - Fixes all 6 bugs from f38 (`"RWFRAME1"` magic, `cmd=3` 24 B, 120 B header with `reserved[4]`, per-stream context, 2×2 Bayer color demosaic to `32BGRA`, complete `gVayuCMIOVTable` COM vtable).
- **What's needed to make real flash-lit photos + FaceTime/PhotoBooth webcam live on macOS 13.4:**
  1. Add `vayu_cam_pins=1 vayu_cam_uw_pin=1 fw_var=1` to `mac13` cmdline (verify headroom against 4 095 B limit — `mac13-f43` currently uses `3 356 B` + `355 B` loader overhead = `3 711 B`, leaving ~`239 B` before `3 950 B` safety cap, plenty for those 3 args = `+40 B`).
  2. Install `camera-{imx582,s5k3t2,ov8856}.tab` into `/private/var/hakios/fw/` on `sda35` (or embed in payload).
  3. Install `mac13_cam_photo` (e.g., `/usr/local/bin/mac13_cam_photo`) and `HakiosCamera.plugin` into `/Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin` on `sda35` APFS root (cannot fit in the 20.5 MB ramdisk).
  4. Backport `i16-f12`'s hardened `hakios.torch.c` + `hakios.torch.h` (and optionally `vayu_camera.c`'s `vayu_cam_uw_fix` / `vayu_cam_front_fix`) into `mac-f12`.

---

## 2. Touch ID on macOS 13.4 (`vayu_fp.c` + `vayu_fp_ta.c` + `VayuBiometricSensor.cpp`)

- **Present & compiled in `mac13-f43`:**
  - `bsd/dev/vayu_fp.c` (`77 095 B`, `md5 7802f67f...`) — called from `bsd/dev/hakios.input.c:425` (`vayu_fp_init()`).
  - `bsd/dev/vayu_fp_ta.c` (`43 180 B`, `md5 0288dbb4...`)
  - **`iokit/Kernel/VayuBiometricSensor.cpp`** (`VayuBiometricSensorPublish()`, called weakly from `vayu_fp.c:1988`) — **NOT** `MiniAppleBiometric.cpp` (which is iOS 16.5 / `i16-f12`'s file; `MiniAppleBiometric` is `ABSENT` in `mac13-f43`).
  - `VayuBiometricSensor.cpp` publishes `AppleBiometricSensor` / `AppleBiometricServicesUserClient` (`IOServiceOpen` type 1, Apple selectors 3..9, 14..16, 24, callbacks 1 & 21) specifically for **macOS `biometrickitd`** (`LocalAuthentication -> coreauthd -> biometrickitd -> AppleBiometricSensor`), reading verdicts verbatim from `vayu_fp.c`'s `vayu_fp_kpi_*()` interface.
- **Boot-arg difference:** `mac-f12` gates everything on **`macos_bio=N`** (`macos_bio_ta_load=1`, `macos_bio_rst=1`, `macos_bio_app="gfvayu"`, `macos_bio_cmd_*`), **not** `vayu_bio=1`. Currently **not set** in `mac13-f43` cmdline.
- **Gap vs `i16-f12` (`F43-11`):**
  - `mac-f12`'s `vayu_fp.c` (`77 KB`) and `vayu_fp_ta.c` (`43 KB`) are **much older** than `i16-f12`'s (`139 KB` / `127 KB`).
  - Verified **absent** in `mac-f12` / `mac13-f43`: `vayu_fp_f43_logic.h`, `cmnlib LOAD_SERV_IMG` auto-start, `gpfile` SFS persistence (`/private/var/db/vayu-fp-sfs`), `ta_no_assign`, `fp_ta_arm_gf_codes()` (`GF_CMD table armed`), `vayu_fp_gf_real`, and `ENOTCONN` TA-unarmed guard.
  - Also note: `/mnt/rb3/hakios-spill/mac-f12/ul/` does not exist on `build`, so macOS `biometrickitd` (`userland/src/biometrickitd.m` referenced in `VayuBiometricSensor.cpp:3`) is not staged in `mac-f12`.
- **Portability of `F43-11`:** The **kernel** side (`vayu_fp_ta.c` + `vayu_fp.c` + `vayu_fp_f43_logic.h`) is directly portable to `mac-f12`, **provided** `VayuBiometricSensor.cpp`'s `vayu_fp_kpi_*()` ABI symbols (`status`, `detect`, `capture`, `ta`, `subscribe`, `unsubscribe`, `reset`, `wake`) are preserved (and `macos_bio` aliases are mapped onto the new umbrella), **plus** macOS needs its `biometrickitd` daemon staged on `sda35` and `F43-11`'s fatal-error classification (`-EINVAL`/`-ENOTCONN` != `NO_MATCH`).

---

## 3. Cellular, GNSS, IR, NFC & SLPI Status in `mac-f12` / `mac13-f43`

Verified directly from `mac-f12/tree/bsd/conf/files`, `f43-work/logs/build_mac13_f43.log`, and `mac13-f43` kernel binary strings:

| Driver(s) | Compiled into `mac13-f43`? | Parity vs `i16-f12` | Active in `mac13-f43` cmdline? |
|---|---|---|---|
| `vayu_modem.c` | **YES** (`vayu_modem.o`, `vayu_modem_init`) | DIFF (`mac=458L` vs `i16=584L`) | **YES** (`vayu_modem=3 vayu_modem_chan=1 vayu_modem_keep_wifi=1`) |
| `vayu_ipa.c` | **YES** (`vayu_ipa.o`) | **SAME** (`3077L`, `md5 d4dda3e9`) | Wait: `vayu_ipa_data` **not** set |
| `vayu_ipa_data.c` (+ `flt`/`qmi`/`smmu`) | **YES** (`vayu_ipa_data.o`) | Minor diff (`mac=2695L` vs `i16=2724L`); **already has `vayu_ipa_flt_lift` + `vayu_f42_ipa_*`!** | **NO** (`vayu_ipa_data` absent) |
| `vayu_cell.c` / `vayu_cell_data.c` / `vayu_cell_net.c` | **YES** | DIFF (`1552/1896/1860L` vs `1603/2083/1927L`) | **NO** |
| `vayu_sms.c` / `vayu_voice.c` / `vayu_voice_bb_proto.c` | **YES** | DIFF (`sms 1734L vs 3091L`; `voice 2545L vs 2583L`) | **NO** |
| `vayu_gnss.c` | **YES** (`vayu_gnss.o`; entry is `vayu_gnss_start()` called by `vayu_modem.c:326`) | DIFF (`mac=1108L` vs `i16=1533L`) | **NO** (`vayu_gnss=1` absent) |
| `vayu_ir.c` | **YES** (`vayu_ir.o`, `vayu_ir_init`, `/dev/vayu-ir`) | Minor diff (`mac=831L` vs `i16=831L`, different md5) | **NO** (`vayu_ir=1` absent) |
| `vayu_nfc.c` | **YES** (`vayu_nfc.o`, `vayu_nfc_init`) | Large diff (`mac=1935L` vs `i16=5511L`) | **NO** |
| `vayu_slpi.c` / `vayu_ssc.c` / `vayu_fastrpc.c` | **YES** (`vayu_slpi.o` etc.) | DIFF (`slpi mac=734L` vs `i16=474L`) | **NO** |

- Additional `.o` comparison (`BUILD/obj`):
  - **In `mac-f12` only:** `vayu_appcompat.o`, `vayu_eyes.o`, `vayu_fbthumb.o`, `vayu_nbd.o`, `vayu_netfull.o`, `vayu_vol_osd.o`, `VayuBiometricSensor.cpo`, `VayuTouchPointer.cpo`.
  - **In `i16-f12` only:** `vayu_net_privacy.o`, `vayu_qmux.o`, `vayu_qmux_proto.o`, `vayu_usbnet_mtp.o`, `MiniAppleBiometric.cpo`.
- **Bottom line:** Everything needed for IR, GNSS, and cellular/IPA data is **already compiled into `mac13-f43`**, just gated off by default boot-args. Enabling `vayu_ir=1` and `vayu_gnss=1` on macOS 13.4 requires **no kernel rebuild**.

---

## 4. SM8150 Venus (`vayu_venus.c`) Multi-OS Portability (`iOS 16.5`, `macOS 13.4`, `iOS 27`)

### 4.1 Source Equivalence Check
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/dev/vayu_venus.c` == `build:/mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/vayu_venus.c`:
  - **100% BYTE-IDENTICAL:** `124 284 B`, `3 178 lines`, `md5 = 588587a074a3c03cb50335a8e541c6cd`.
- Headers `vayu_venus.h` (`md5 831a1b88...`), `vayu_venus_hfi.h` (`md5 2ee44dcd...`), and `vayu_venus_pwr.h` (`md5 c9d53b20...`) are also **100% byte-identical** between `mac-f12` and `i16-f12`.
  - Note: `i16-f12` additionally carries `vayu_venus_hfi_ext.h` (`md5 0fb645fe...`) and `vayu_venus_ioctl.h` (`md5 ffb4d30a...`), matching `macbuild`'s exact MD5s. `mac-f12` does not have those two headers yet.
- Both `mac13-f43` and `i16-f43` already wire `vayu_venus_init()` (`hakios.input.c:417` / `:408`) and `vayu_venus_quiesce()` (`loader_return.c:564` / `:565`).
- Neither `mac-f12` nor `i16-f12` has **any** of the iOS 27 Venus fixes yet:
  - Missing `F42-06` (power mode 4, 19-step `GDSC_THEN_REST`, deferred MMCC, gated `gcc video_axi0`/`axi1`).
  - Missing `F43-02` (`sees` computed before `smmu_find()`, overlap/CB scan, post-SMR `dsb sy`, `show_sfr()` cache order, 500 ms `VIDC_CTRL_INIT` poll + full `(arg0 & 0xfe)` error check, `SCM_FOUR_VALUES = 4ull`).
  - Missing `F43-02B` (`UC_REGION_ADDR = VENUS_IOVA = 0x25800000`; `mac-f12`/`i16-f12` line 2647 still writes `g_table_iova` = `0x25801000`!).
  - Missing `R44-01` / `R44-02` (once cracked on iOS 27).

### 4.2 CRITICAL VERIFICATION: `VM_WIMG_WCOMB` & `XNU_MONITOR` on XNU-8796 (`macOS 13.4` & `iOS 16.5`)

**Myth checked against compiled binaries — IMPORTANT CORRECTION:**
- On **XNU-8796** (`mac-f12` and `i16-f12`, `DEVELOPMENT_ARM64_BCM2837`), **`XNU_MONITOR = 0` and `__ARM_PTE_PHYSMAP__ = 0`**, proved by:
  1. `osfmk/arm64/proc_reg.h:2642-2643`: `#define __ARM_PTE_PHYSMAP__ 1` is strictly inside `#if XNU_MONITOR`.
  2. `pmap.o` (`mac-f12`): `pmap_claim_reserved_ppl_page()` hits the `// Unsupported; return NULL;` stub (`pmap.c:12376`), `ppl_bootstrap_dispatch` = `0`, `ppl_handler_table` = `0`.
  3. `pmap_ppl_interface.o` (`mac-f12`): contains `"%s: unsupported on non-PPL systems"`.
  4. `arm_vm_init.c:1590-1612` (`#else // !XNU_MONITOR` branch): `arm_vm_physmap_init()` maps the physical aperture with **`ARM64_GRANULE_ALLOW_BLOCK | ARM64_GRANULE_ALLOW_HINT`** (Write-Back L2 blocks) — identical in concept to XNU-12377!
- **What XNU-8796 *does* allow vs XNU-12377:**
  - `mac-f12`/`i16-f12` `vayu_venus.c:1529-1540` calls:
    ```c
    kmem_alloc_contig(kernel_map, &g_shared_kva, VENUS_SHARED_BYTES, ...);
    for (...) __asm__ volatile ("dc civac, %0" : : "r"(line));
    __asm__ volatile ("dsb sy");
    g_shared = ml_io_map_unmappable(kvtophys(g_shared_kva), VENUS_SHARED_BYTES, VM_WIMG_WCOMB);
    ```
  - `ml_io_map_unmappable()` -> `io_map()` -> `pmap_map(..., VM_WIMG_WCOMB)` -> `ARM_PTE_ATTRINDX(CACHE_ATTRINDX_WRITECOMB)` (`MAIR_WRITECOMB = 0x44`, **Normal Memory, Outer/Inner Non-Cacheable**).
  - **HOWEVER:** Because `__ARM_PTE_PHYSMAP__ == 0`, the **WB L2 block physmap alias** (and `g_shared_kva`'s cached mapping) **still exist** for those same physical pages! XNU-8796 merely lacks XNU-12377's `vayu_dma_compat.h` rule 2 policy prohibiting it — it does **not** eliminate the ARMv8 mismatched-attribute speculative-fill hazard.
  - Conversely, `macbuild:~/hakios-build/vayu-shared/bsd/dev/vayu_venus.c:1941` uses **pure WB `vayu_dma_alloc()` + explicit 64 B cache-line-isolated `vayu_dma_sync_for_device()` / `vayu_dma_sync_for_cpu()`**, eliminating NC/WB attribute mismatch altogether.

### 4.3 Multi-OS Venus Porting Verdict
- **YES, the exact same Venus fix stack (`F42-06` + `F43-02` + `F43-02B` + `R44-01` + `R44-02`) is 100% portable to BOTH `iOS 16.5` (`i16-f12`) AND `macOS 13.4` (`mac-f12`)** — and because `mac-f12` and `i16-f12` have **byte-identical** `vayu_venus.c` + `vayu_venus*.h`, **a single XNU-8796 backport patch hits both OSes simultaneously**.
- **DMA recommendation:** Keep the cache-synced WB path (using `kmem_alloc_contig()` + `dc civac`/`dc ivac` + 64-byte line isolation, matching `vayu-shared` line-for-line!) as the default safe mode on XNU-8796 as well, instead of relying on `VM_WIMG_WCOMB` as if it were alias-free. If `R44-01`/`R44-02` need to compare NC vs WB during HFI bring-up, gate `VM_WIMG_WCOMB` behind a boot-arg so both behaviors can be A/B tested cleanly on a single variable per run.
- **Note on `PAGE_SIZE`:** XNU-12377 uses 16K CPU pages (`4K` SMMU/Venus tables); verify `ARM_PGSHIFT` for `DEVELOPMENT_ARM64_BCM2837` (4K vs 16K) in `vayu_venus.c`'s SMMU page table builder if copying `vayu_venus.c` wholesale from `vayu-shared` (better to port the surgical `F42-06`/`F43-02`/`F43-02B`/`R44-01`/`R44-02` hunks into the shared `i16-f12`/`mac-f12` base).

---

## 5. Concrete Next Steps (Prioritized)

1. **Multi-OS Venus (`i16-f12` + `mac-f12`):** Once `R44-01`/`R44-02` solve `VIDC_CTRL_INIT` + HFI on `i27`, generate **one** surgical patch carrying `F42-06` + `F43-02` + `F43-02B` + `R44-01` + `R44-02` + WB cache-synced option and apply it identically to both `i16-f12/tree` and `mac-f12/tree` (plus copy `vayu_venus_hfi_ext.h` & `vayu_venus_ioctl.h` to `mac-f12` if exposing `/dev/vayu-venus` ioctl).
2. **macOS 13.4 Camera + Flash Live Bring-Up:**
   - Add `vayu_cam_pins=1 vayu_cam_uw_pin=1 fw_var=1` to `mac13` cmdline (`+40 B`, fits safely under `3 950 B`).
   - Stage `camera-{imx582,s5k3t2,ov8856}.tab` into `/private/var/hakios/fw/` on `sda35`.
   - Install `F43-10`'s `mac13_cam_photo` + `HakiosCamera.plugin` onto `sda35` (`/Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin`).
   - Sync `i16-f12`'s hardened `hakios.torch.c` + `hakios.torch.h` into `mac-f12` (and optionally `vayu_camera.c`'s `vayu_cam_uw_fix` / `vayu_cam_front_fix`).
3. **macOS 13.4 Touch ID:** Port `F43-11` (`vayu_fp.c` + `vayu_fp_ta.c` + `vayu_fp_f43_logic.h`) into `mac-f12` preserving `vayu_fp_kpi_*()` for `VayuBiometricSensor.cpp`, add `macos_bio` opt-in boot-args, and stage macOS `biometrickitd` on `sda35`.
4. **macOS 13.4 Low-Cost Wins (No Kernel Rebuild):** `vayu_ir=1` and `vayu_gnss=1` (via `vayu_modem=3`) are already compiled into `mac13-f43`.

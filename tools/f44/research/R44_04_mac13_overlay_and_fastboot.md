# R44-04 — macOS 13.4 Rootfs Overlay, `HakiosMetal.bundle` + Shader Cache + `HakiosCamera.plugin` Delivery & Fast Boot

**Scope:** Read-only research (zero edits to `build`, `gunwest`, or phone; zero Codex; zero DualSense; zero secrets).  
**Target:** `macOS 13.4` (`mac13-f43`, `sda35@3670016`, slot `build:/mnt/rb3/hakios-spill/f43-probe/hkboot-macos-f43.slot`).

---

## Executive Summary (5 Key Findings)

1. **`resident` (`md0`) & `ramdisk` (`md1`) are two ~19.5 MiB APFS containers — and NEITHER currently holds `HakiosMetal.bundle`, `VayuCamDAL.plugin`, or `macos-jobs`.** Those live on `sda35`'s HFSX Data volume (`ufs_macos_data`), while `pack_mac13_f43.py` only replaced `kernel` and `cmdline` from `mac13-f42-probe.img`.
2. **Zero-`init.c` delivery of `F43-09` `HakiosMetal.bundle` already exists in the kernel!** `mac-f12/tree/iokit/Kernel/hakios.macgpu.cpp:49-51,265` supports **`macos_gpu_plugin=../../../redwood/lib/HakiosMetal`**, which loads `/redwood/lib/HakiosMetal.bundle` directly from `resident` (`md0`) — no `bindfs`, no `init.c` rebuild, no `sda35` write, and instant rollback by dropping the boot-arg.
3. **`mkapfs.py -z` (in-kernel zlib DECMPFS) fits everything cleanly inside the `7.066 MiB` slot headroom.** `HakiosMetal` (`8.41 MiB` raw) compresses to **`1.64 MiB` (gzip/zlib)**, **`1.34 MiB` (zstd-19)**, or **`1.16 MiB` (lzma-6)**, and `mac-f12`'s `bsd/miscfs/apfs/apfs_lib.c` natively decompresses `DECMPFS` types 3 & 4 (`zlib` attr / 64 KB rsrc pieces). Adding `HakiosMetal.bundle` + `HakiosCamera.plugin` + `mac13_cam_photo` with `mkapfs.py -z --plain fw` takes **`~1.76 MiB`** in `resident` (or `~3.48 MiB` in both `resident` and `ramdisk`).
4. **CRITICAL — `macos_ufs_cow=1` discards ALL compiled shaders on reboot, AND `F43-09` changed `MACOS_CACHE_BUILD`!**
   - `mac13_f43_cmdline.txt` sets `macos_ufs_cow=1 macos_ufs_cow_mb=1024`, so writes to `/private/var/db/hakios-metal-cache` go solely to the 1 GiB RAM CoW overlay (`hakios.ufs.c:728,1036`) and **never persist to `sda35`**.
   - `f10-mac/ul/hakios-metal/out/macos/cache-build` is **`1f6f31ed14d979eb6889ce44`**, NOT `e3c879ece65d8b89f3a3623e` (because `F43-09` modified `compiler.cpp` and `Makefile:168-170` hashes `compiler.cpp`). Any pre-baked or previously harvested shaders must match the exact `kCacheBuild` key compiled into the bundle!
5. **CRITICAL off-by-one caught in `pack_mac13_f43.py`:** `hkboot.h:49-50` defines `HKBOOT_SLOT_MACOS_LBA = 3670016` and **`HKBOOT_SLOT_MACOS_MAX = 16382`** payload blocks (`3670016 + 1 + 16382 = 3686399` = `HKLAYOUT` block). `pack_mac13_f43.py` checked `--max-payload-blocks 16383` instead of **`16382`**.

---

## 1. Exact Boot Image & Slot Budget (`mac13-f43`)

Inspected directly from `build:/mnt/rb3/hakios-spill/f43-probe/{mac13-f43-probe.img,hkboot-macos-f43.slot}` and `f12-xnuloader29/{hkboot.h,loader.c,mkboot_slot.py}`:

| Item | Size / Value | Notes |
|---|---|---|
| `hkboot-macos-f43.slot` | `59,695,104 B` (`14,574` blks total) | 1 header blk (`LBA 3670016`) + `14,573` payload blks |
| `HKBOOT_SLOT_MACOS_MAX` | `16,382` payload blks (`16,383` total) | Ends right before `HKLAYOUT` at `LBA 3686399` (`mkboot_slot.py:400`, `hkboot.h:49-50`) |
| **True Free Headroom** | **`1,809` blks = `7,409,664 B` (`7.066 MiB`)** | Payload LBAs `3670017..3684589`, free `3684590..3686398` |
| `mac13-f43-probe.img` (raw Android boot.img) | `26,288,128 B` (`25.07 MiB`) | Gzipped payload inside Android boot image |
| Payload total (`XNUP` uncompressed in slot) | `59,689,024 B` (`56.92 MiB`) | `payload at = 3145904`, `dtb = 667,200 B` |

### `XNUP` Payload Entries

| Entry | Bytes | MiB | Contents |
|---|---:|---:|---|
| `loader.efi` | `192,000` | `0.18` | UEFI loader 2.9 |
| `kernel` | `18,500,664` | `17.64` | `mach.development.bcm2837.mac13.f43` |
| `ramdisk` | `20,500,480` | `19.55` | APFS `Boot` (`16,306,176 B`, 29 files / `14,980,336 B`) + `4 MiB` `apfs_isc` tail |
| `resident` | `20,492,288` | `19.54` | APFS `Boot` (`16,297,984 B`, 28 files / `14,924,592 B`) + `4 MiB` `apfs_isc` tail |
| `cmdline` | `3,356` | `0.00` | `mac13_f43_cmdline.txt` + 7 camera/torch/CMIO flags |
| `standalone` | `2` | `0.00` | `"1\0"` |
| `platform` | `4` | `0.00` | `"vayu"` |

**Why both `resident` and `ramdisk` exist:** `f12-xnuloader29/loader.c:5782` makes `resident` the root **`md0`** and `ramdisk` becomes **`md1`**. Inside `Boot` (`resident`, `md0`):
- `fw/adsp.b10` (`9,765,552 B`), `fw/adsp.b04` (`1,808,392 B`), `fw/adsp.b05` (`895,684 B`), `b13/b11/b08/b03`, `j20s_novatek_ts_fw0{1,2}.bin` (`2 × 139 KB`), `a640_*`
- `sbin/launchd` (`86,440 B` — our `init.c` binary)
- `redwood/lib/libbt_mac_kc.dylib` (`58,768 B`)
- (`ramdisk` additionally has `lib/libbt_mac_kc.dylib` `55,744 B`; neither has `HakiosMetal`, `VayuCamDAL`, `HakiosCamera`, `hakios-metal-cache`, or `macos-jobs`.)

**Note:** `ramdisk` and `resident` each have `1,354` all-zero 4 KB blocks (`5.29 MiB` free/slack), and the proven APFS repack helper is `build:/mnt/rb3/hakios-spill/pack_f24_all.py:116-151,205-206` using `pack_ios_userland.apfs_open_first` / `apfs_extract` + `cmd_i16` with `PLATFORM_MACOS` and `HAKIOS_APFS_TOOLS=/mnt/rb3/hakios-spill/ref-upstream/oosex-kernel/tools/apfs` (preserving the exact `4,194,304 B` `apfs_isc` tail!).

---

## 2. How macOS `init` Mounts/Binds & How to Deliver `F43-09` + `F43-10`

### Current `init.c` / `macos_root.h` Behavior

Inspected `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/src/{init.c,macos_root.h,build-macos.sh}`:
- `init.c:1796-1808`: when `macos_root=` is set, `main()` calls `macos_root(mac)` -> `configure_vnodes()` -> `macos_launchd(envp)` (`/sbin/launchd`). It **does NOT call `bind_metal_plugin()`** (`init.c:263-285`, which is iOS-only and checks `metal=N` and `/lib/HakiosMetal.bundle/HakiosMetal`).
- `macos_root.h:609-702`:
  1. Waits for `/dev/ufs_macos_sys` and `/dev/ufs_macos_data`.
  2. Mounts `apfs` `/dev/ufs_macos_sys` read-only on `/macos`.
  3. Mounts `hfs` `/dev/ufs_macos_data` read-write (backed by RAM CoW when `macos_ufs_cow=1`) on `/macos/System/Volumes/Data`.
  4. Joins firmlinks (`17` symlinks of the image, `0` kernel firmlinks in `mac13_f42b_5140.log:1429`).
  5. `macos_profile()` binds `/macos/System/Volumes/Data/Library/HakiOS/profiles/aqua-final/{LaunchDaemons,LaunchAgents}` and `Data/Launch{Daemons,Agents}`.
  6. `macos_subsystem_jobs()` (`macos_root.h:383-451`) & `macos_bt_jobs()` union-mount `/macos/System/Volumes/Data/redwood/share/macos-jobs/<subsys>/LaunchDaemons` (falling back to `in_image("/share/macos-jobs/...")`) onto `MACOS_DATA/Library/LaunchDaemons`.
     - **Verified in `mac13_f42b_5140.log:1433,1435`:** Wi-Fi and BT plists loaded from `/macos/System/Volumes/Data/redwood/share/macos-jobs/...` (on `sda35`!).
  7. `sysctlbyname("kern.hakios_switch_root", "/macos System/Volumes/Preboot")`: macOS system volume becomes `/`, boot APFS (`md0`, `resident`) becomes `/System/Volumes/Preboot`.
  8. `bind_dir("/System/Volumes/Preboot/redwood", "/redwood")` (`macos_root.h:698`): exposes `resident`'s `redwood/` tree at **`/redwood`**.
  9. `macos_safari_cryptex()` binds `/System/Volumes/Data/Library/HakiOS/Cryptexes` -> `/System/Volumes/Preboot/Cryptexes`.
  10. `execve("/sbin/launchd", ...)`.

### Measured Artifact Sizes & Compression (`build`)

| Artifact | Raw Bytes | `gzip -6` | `gzip -9` | `zstd -19` | `lzma -6` |
|---|---:|---:|---:|---:|---:|
| `HakiosMetal.bundle/Contents/MacOS/HakiosMetal` (arm64, F43-09) | `8,822,424` (`8.41 MiB`) | `1,723,929` (`1.64 MiB`) | `1,717,665` (`1.64 MiB`) | `1,409,673` (`1.34 MiB`) | `1,216,180` (`1.16 MiB`) |
| `HakiosCamera.plugin/Contents/MacOS/HakiosCamera` (arm64, F43-10) | `54,608` (`53 KB`) | ~`20 KB` | — | — | — |
| `HakiosCamera.plugin/Contents/Info.plist` | `1,049` | ~`500 B` | — | — | — |
| `mac13_cam_photo` (arm64, F43-10) | `52,608` (`51 KB`) | ~`20 KB` | — | — | — |
| `VayuCamDAL.plugin` (arm64, `obj-macos`) | ~`72 KB` | ~`25 KB` | — | — | — |

Note: `build-macos.sh:192-196` builds `VayuCamDAL.plugin` (`VayuCamDAL_Create`) and installs `HakiosMetal.bundle` in both `/Library/GPUBundles/` and `/System/Library/Extensions/` (and packs them into the `28 MiB` `macos-metal.tar`). The new `F43-10` `HakiosCamera.plugin` (`_HakiosCameraCMIOFactory`) is separate (`f43_10_mac_cmio_and_bench/out/HakiosCamera.plugin`).

### Recommended Delivery Path (No `init.c` Changes Needed for Metal!)

1. **Use `mkapfs.py -z --plain fw` on `resident` (`md0`)!**
   - `mac-f12/tree/bsd/miscfs/apfs/apfs_lib.c:2719-2726,3231,3351` natively supports `APFS_DECMPFS_TYPE_ZLIB_ATTR` (type 3) and `APFS_DECMPFS_TYPE_ZLIB_RSRC` (type 4, 64 KB zlib chunks).
   - `mkapfs.py -z --plain fw` transparently compresses `HakiosMetal` (`8.41 MiB` → **`~1.64 MiB`**) with **zero userspace decompression code** (unlike `i27`'s `.gz` + `gunzip` in bootstrap HFSX!).
   - Keep `--plain fw` so firmware blobs (`adsp.*`, `a640_*`) remain byte-identical raw files.
   - **Total added slot payload:** **`~1.76 MiB`** (in `resident` only) or **`~3.48 MiB`** (if mirrored in `ramdisk` too) — easily inside **`7.066 MiB` free headroom** (leaving **`~5.3 MiB`** or **`~3.6 MiB`** free for seeded shaders!).
2. **Stage these paths inside `resident` (`md0`)** (all visible at `/redwood/...` after `macos_root.h:698`):
   - `/redwood/lib/HakiosMetal.bundle/Contents/{Info.plist,MacOS/HakiosMetal}` (`F43-09` plain `arm64`, confirmed `ShaderL1CacheF43`, `gStageL1Cache`, `gStageMemCache`, `cacheWriteAtomic` symbols present!)
   - `/redwood/lib/HakiosCamera.plugin/Contents/{Info.plist,MacOS/HakiosCamera}` (`F43-10` `arm64` `MH_BUNDLE`)
   - `/redwood/bin/mac13_cam_photo` (`F43-10` `arm64` exec)
   - `/redwood/share/hakios-metal-cache/*.{stage,kernel}` (once harvested with matching `kCacheBuild` — automatically picked up by `HakiosMetalCA.m:632,2988`!)
3. **Load `F43-09` `HakiosMetal.bundle` via existing kernel boot-arg:**
   - Add **`macos_gpu_plugin=../../../redwood/lib/HakiosMetal`** to `mac13_f44` cmdline (`hakios.macgpu.cpp:49-51,265`: Metal opens `/System/Library/Extensions/../../../redwood/lib/HakiosMetal.bundle` = `/redwood/lib/HakiosMetal.bundle`, matching the lab's proven `../../../redwood/lib/RedwoodMetal` pattern).
   - *(Fallback if a sandboxed process ever rejects `../`)*: add 3 lines in `macos_root.h` after line 698 to `bind_dir("/redwood/lib/HakiosMetal.bundle", "/System/Library/Extensions/HakiosMetal.bundle")` (only if a flag like `macos_metal_overlay=1` is set).
4. **Install `HakiosCamera.plugin` into `/Library/CoreMediaIO/Plug-Ins/DAL/`:**
   - Since `/Library` is firmlinked onto the writable HFSX Data volume (`ufs_macos_data`), `macos_root.h` can (behind `vayu_mac_cmio=1`) either union-mount `bindfs` `/redwood/lib/DAL` onto `/System/Volumes/Data/Library/CoreMediaIO/Plug-Ins/DAL` (wait: check if `VayuCamDAL.plugin` is already there — union-mount keeps both, or replace if UIDs conflict) — **OR** copy `/redwood/lib/HakiosCamera.plugin` into `/Library/CoreMediaIO/Plug-Ins/DAL/HakiosCamera.plugin` before `launchd` starts (note: also needs `macos_cam_enable=1` for `com.apple.cmio.registerassistantservice`!).
   - Note: `mac13_cam_photo` works **directly from `/redwood/bin/mac13_cam_photo`** against `/dev/hakios-camera` and `/dev/hakios-torch` even without CoreMediaIO/DAL!

---

## 3. Shader Cache Paths, `21 hits / 46 misses` vs `11 hits / 32 misses`, & `kCacheBuild` Warning

### Where `HakiosMetal.bundle` Reads/Writes Shaders (`HakiosMetalCA.m:631-632,2974-2990`)

- **Writable cache (`HAKIOS_METAL_CACHE`):** `/private/var/db/hakios-metal-cache` (created with `mkdir(..., 01777)` + `chmod(01777)` so `_windowserver` UID 88 and `root` share it; fallback `/var/tmp/hakios-metal-cache` if unwritable).
- **Read-only seed cache (`HAKIOS_METAL_CACHE_SEED`):** **`/redwood/share/hakios-metal-cache`** (automatically exported if the directory exists!).
- **Confirmed in `mac13_f42b_5140.log:3781`:** `HakiosMetal[WindowServer 40]: ... shader cache /private/var/db/hakios-metal-cache`.

### Why `mac13_f42b` Still Spent `192.43 s` Compiling Cold (and Did It Persist?)

- **Log availability note:** `mac13_f43_5140.log` was **NOT found** on `vlad-work`, `build`, or `gunwest` (only `gunwest:/tmp/mac13_{f40c,f41,f42,f42b}_5140.log` exist).
- In `gunwest:/tmp/mac13_f42b_5140.log`, `WindowServer[40]` logged **17** `pipeline cache: render ...` lines totaling **`192.43 s`** (`max 25.68 s`, final counter **`11 hits, 32 misses`**).
  - The hits occurred **within the same boot/process**: e.g. line 9458 (`SimpleVertexShadow+ShadowHorizontalBlurFragment`, `0 hits, 4 misses`) compiled `SimpleVertexShadow`, then line 9491 (`SimpleVertexShadow+ShadowVerticalBlurRGBAFragment`) hit it (`1 hits, 5 misses`).
  - **Persistence status: NO.** Because `mac13_f43_cmdline.txt` has **`macos_ufs_cow=1 macos_ufs_cow_mb=1024`**, `hakios.ufs.c:728,1036` routes **every write** to `/dev/ufs_macos_data` into RAM. **Nothing written to `/private/var/db/hakios-metal-cache` survives reboot** until either seeded into `/redwood/share/hakios-metal-cache` or written with `macos_ufs_cow=0 ufs_write=1`.

### CRITICAL `MACOS_CACHE_BUILD` Key Mismatch Caught in Built `F43-09` Bundle

- `f10-mac/ul/hakios-metal/Makefile:168-170` computes `MACOS_CACHE_BUILD` as the first 24 hex chars of `sha256(src/compiler.cpp + include/hakios-metal/*.hpp + *.a)`.
- Because `F43-09` edited `src/compiler.cpp`, `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/out/macos/cache-build` is now **`1f6f31ed14d979eb6889ce44`** (NOT `e3c879ece65d8b89f3a3623e`!).
- A scan of `obj-macos/HakiosMetal.bundle/Contents/MacOS/HakiosMetal` found **no** `e3c879ece65d8b89f3a3623e` (and confirmed `ShaderL1CacheF43`, `gStageL1Cache`, `gStageMemCache`, `cacheWriteAtomic` **are** linked in).
- **Consequence:** Before harvesting/baking shaders, rebuild `HakiosMetal.bundle` with an **explicit pinned `MACOS_CACHE_BUILD=e3c879ece65d8b89f3a3623e`** (if reusing existing `mac13` caches) **OR** harvest shaders generated by the `1f6f31ed14d979eb6889ce44` bundle itself — otherwise 100% of seeded `.stage`/`.kernel` filenames will miss!

---

## 4. Harvesting Compiled Shaders from a Live `11cc4e72` Boot

### What Ports Are Actually Live on `mac13-f43`?

Verified in `mac-f12/tree/bsd/dev/` and `mac13_f42b_5140.log`:

| Port / Service | Present on `mac13-f43`? | Supported Commands | Can Pull Files? |
|---|---|---|---|
| TCP `5140` (`usbnet_log=1`) | Yes | Read-only console/kernel log | No (text log only) |
| TCP `5141` (`usbnet_cmd=1`, `vayu_usbnet_ecm.c:1989-2033`) | Yes | `ping`, `bcb`, `recovery`, `status`, `reboot` | No |
| TCP `5142` (`vayu_eyes=1`, `vayu_eyes.c:30-40`) | Yes | `ping`, `info`, `tap`, `swipe`, `button`, `snap`, `stream` | No |
| `sweetd` (TCP `5143`) / `sshd` | **No** | Not present in `aqua-final` launchd profile | N/A |

### Cleanest F44 Harvest Options (Ranked)

1. **RAM-safe USB-ECM cache dumper (recommended — keeps `macos_ufs_cow=1`, zero flash writes):**
   - Put a tiny `arm64` helper (or `sweetd`/one-shot daemon) inside `resident` at `/redwood/bin/` launched from `/redwood/share/macos-jobs/`, serving read-only tar/stream of `/private/var/db/hakios-metal-cache` over `10.11.0.2` (TCP `5143`/`5144`), OR add a read-only `dump_cache` command to `vayu_usbnet_ecm.c` (`5141`) reading `/private/var/db/hakios-metal-cache`.
   - Boot `mac13-f44` once to live Aqua desktop, wait until `WindowServer` finishes compiling, pull `*.{stage,kernel}` with `harvest_mac13_shaders.py`, validate `HMCS`/`HMCK` byte-exactness + `kCacheBuild` + `metal_cc=220`.
   - Bake the harvested `.stage`/`.kernel` files into `resident`'s **`/redwood/share/hakios-metal-cache`** with `mkapfs.py -z --plain fw`!
2. **One-shot persistent write boot (only with explicit backup + user approval):**
   - Boot once with `macos_ufs_cow=0 ufs_write=1` so `/private/var/db/hakios-metal-cache` persists directly onto `sda35` HFSX Data volume. Warning: also persists any other runtime writes; prefer Option 1.

*(Remember: legacy `build:/mnt/ios27/b-aqua/hmcache/` has 179 `.stage` + 2 `.kernel` valid files, `7.57 MB`, but was compiled before `metal_cc=220` — incompatible keys!)*

---

## 5. `macos_metal_clients` Audit

Current `mac13_f43_cmdline.txt`:
```
macos_metal_clients=WindowServer,Dock,VTDecoderXPCService,Finder,SystemUIServer,loginwindow,ControlCenter,macos_wintest,Safari,com.apple.WebKit.WebContent,com.apple.WebKit.WebContent.Safari,com.apple.WebKit.GPU
```
- `HakiosMetalCA.m:2605-2631`: matches `getprogname()` against comma/`|`-separated names (default `macos_metal_test`; also checks `HakiosMetal.clients` beside the bundle or `/private/var/tmp/HakiosMetal.clients`).
- Verified safe in `mac13_f42b_5140.log:7330`: `SecurityAgent[80]` cleanly skipped (`is not shown the device`).
- **Recommendation:** Keep the explicit allowlist (**never** `all`). For fastest first Aqua boot in `f44`, `WindowServer,Dock,Finder,SystemUIServer,loginwindow,ControlCenter,macos_wintest` covers the desktop; adding `Safari,com.apple.WebKit.*,VTDecoderXPCService` is fine once shaders are seeded in `/redwood/share/hakios-metal-cache` and `F43-09`'s lock-free L1-256 + L2-stat cache is active.

---

## 6. Key Files Verified

- `build:/mnt/rb3/hakios-spill/f43-work/pack_mac13_f43.py` (uses `16383` — fix to `16382`!)
- `build:/mnt/rb3/hakios-spill/f12-xnuloader29/hkboot.h:43-50`, `mkboot_slot.py:400`, `loader.c:5782`
- `build:/mnt/rb3/hakios-spill/pack_f24_all.py:116-151,205-206` (proven `mac13` APFS `resident`/`ramdisk` repack)
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/userland/src/{init.c,macos_root.h,build-macos.sh,HakiosMetalCA.m}`
- `build:/mnt/rb3/hakios-spill/f10-mac/ul/hakios-metal/{Makefile,src/compiler.cpp,out/macos/cache-build}`
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/iokit/Kernel/hakios.macgpu.cpp:49-51,261-265`
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/dev/{hakios.ufs.c,vayu_usbnet_ecm.c,vayu_eyes.c}`
- `build:/mnt/rb3/hakios-spill/mac-f12/tree/bsd/miscfs/apfs/apfs_lib.c:2719-2726,3231,3351`
- `gunwest:/tmp/mac13_f42b_5140.log` (`10,842` lines; `mac13_f43_5140.log` absent on `vlad-work`, `build`, `gunwest`)

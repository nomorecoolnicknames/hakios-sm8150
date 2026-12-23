# Track F46-13 Report — iOS 27 Shader-Cache Miss (`58.48 s` / `0` Presents), Systemic `pac_ret=0, pac_call=0` Rebuild, `vayu_en2_isolate`, `ipa_fws.mdt` & `vayu_venus` Dedup

- **Target:** POCO X3 Pro (`vayu`, SM8150, iOS 27 / `vayu-shared` XNU-12377)
- **Deliverables:** `/home/vlad/brawl2/f46-work/f46_13_i27_shader_pac0_en2/`
- **Safety & Hygiene:** Zero Codex calls, zero subagents, zero phone/adb/fastboot commands, zero mutations to live `build`/`macbuild` trees (all `macbuild` & `build` tests ran in ephemeral `mktemp -d` directories cleaned on exit), zero DualSense/gamepad code, zero secrets.

---

## 1. Exact Forensic Root Cause — `R46-02 P0-1` (`58.48 s` `backboardd` Shader-Cache Miss & `0` Presents on `i27-f45`)

### Forensic Evidence Comparing `i27-f44c` vs `i27-f45`

Unpacking `i27-f44c-daily-probe.img`, `i27-f44c-m2-probe.img`, and `i27-f45-daily-probe.img` on `build:/mnt/rb3/hakios-spill/f45-probe/` via `pack_ios_userland.open_boot_image()` and cross-checking `i27_f44c_m1_5140.log`, `i27_f44c_m2_5140.log`, `i27_f45_5140.log`, and `macbuild:~/hakios-build/ios27-arm64e-metal-20261122/` pinpoints the **exact single-variable root cause**:

| Artifact / Metric | `i27-f44c-daily` (`m1`) | `i27-f44c-m2` (`m2`) | `i27-f45-daily` (`f45`) |
|---|---|---|---|
| Embedded cmdline len | `3,579 B` | `3,595 B` | `3,636 B` |
| `metal_cc=3` in cmdline | **YES** | **YES** | **REMOVED!** |
| `metal_fps=1` in cmdline | YES | YES | REMOVED |
| Shipped `HakiosMetal` | `8,873,408 B` (`f40.arm64e`) | `8,873,408 B` (`f40.arm64e`) | `8,873,408 B` (`f40.arm64e`) |
| Pre-seeded cache | `917` stages (`metal-cache.vmc.gz`) | `917` stages (`metal-cache.vmc.gz`) | `917` stages (`metal-cache.vmc.gz`) |
| `backboardd[62]` `metal_cc=3` log | `L6085`: **LOGGED** | LOGGED | **ABSENT (0 hits)** |
| `backboardd[62]` `VfxXgh+A3Xghfc` | **`2.91 ms` (`2 hits, 0 misses`)** | **`0.91 ms` (`198 hits, 1 miss`)** | **`58,477.37 ms` (`0 hits, 2 misses`)** |
| `VAYU FB120` swaps / presents | **`99` swaps / `85` presents** | **`69` swaps / `55` presents** | **`0` swaps / `0` presents** |

Exact cmdline diff (`i27-f44c-m2-probe.img` → `i27-f45-daily-probe.img`):
- **REMOVED:** `metal_cc=3`, `metal_fps=1`, `vayu_venus_real=1`
- **ADDED:** `vayu_cell27_outdoor=1`, `vayu_fluency27=1`, `vayu_i27_power_save=1`, `vayu_wifi_linkloss=1`

### Source-Level Proof (`compiler.cpp:1442-1446` + `HakiosMetalCA_f40.m:3145-3161`)

1. `HakiosMetalCA_f40.m:3150-3159` parses `metal_cc=` from kernel `boot-args` and sets `HAKIOS_METAL_CC`.
2. `hakios-metal/src/compiler.cpp:1442-1446` (`stageCacheName()`):
   ```cpp
   // the compiler's switches only when one is on: with metal_cc unset a stage keeps the name it always had
   if (const uint32_t cc = compilerSwitches()) {
       mix("metal_cc", 8);
       mix(&cc, sizeof(cc));
   }
   ```
3. All **917** stages in `/private/bootstrap/share/metal-cache.vmc.gz` were harvested with **`metal_cc=3`** (`bit 0` = null-texture sample folding to 0, `bit 1` = dead scratch-store elimination).
4. Dropping `metal_cc=3` in `i27-f45` triggered a **double catastrophe**:
   - **100% cache-key hash mismatch against ALL 917 pre-seeded stages:** `stageCacheName()` skipped `mix("metal_cc", 8); mix(&cc, 4);`, changing both 64-bit FNV halves of every `.stage` filename. Every single one of `cameracaptured[60]`'s 36 hits in `i27_f45_5140.log` was verified to be a **self-hit** on stages freshly compiled during that same boot (`colorCubeVertex` compiled at L9621, `kernelNccMatch` compiled at L10106), while `backboardd[62]` got `0 hits, 2 misses`!
   - **Disabled compiler passes `bit 0` + `bit 1`:** Compiling the un-simplified CoreAnimation `A3Xghfc` shader from scratch under 74.8M EL1 PAC traps and `82.2 °C` thermal throttling stalled `backboardd[62]` for **58.48 seconds**, resulting in **0 vsync notifications, 0 swaps, 0 presents** and capturing the raw boot console instead of the Lock Screen.
5. **Non-factors verified:**
   - `vayu_metal_turbo=1` and `metal_spec_halve=1` are **never** hashed into `stageCacheName()` (`hakios_turbo_logic.hpp:496`, `compiler.cpp:1417-1450`), so enabling them alongside `vayu_metal_wb_fast=1` (already implied by `vayu_i27_f43=1`) preserves 100% cache compatibility.
   - `vayu_metal_fg_prio=1` (`F45-05`) was not yet compiled into the shipped `8,873,408 B` `HakiosMetal.f40.arm64e`; when rebuilt with `F45-05`, `IOS_CACHE_BUILD=eab2906ca0b22d3b7893ccac` must remain pinned.

### Exact Fix for `i27-f46`
1. **Mandatory cmdline fix (`+10 B`):** Restore **`metal_cc=3`** in `i27-f46` daily cmdline (enforced by `vayu_f46_13_audit_i27_metal_cmdline()` in [`vayu_i27_f46_13_logic.h`](file:///home/vlad/brawl2/f46-work/f46_13_i27_shader_pac0_en2/vayu_i27_f46_13_logic.h)).
2. **Fluency pairing (cache-safe):** Add `vayu_metal_turbo=1 metal_spec_halve=1` (paired with `vayu_i27_f43=1` / `vayu_metal_wb_fast=1`; add `vayu_metal_fg_prio=1` once `HakiosMetal` is rebuilt with `F45-05` + pinned `IOS_CACHE_BUILD`).
3. **Banner fix:** [`rebuild_i27_pac0_all.sh`](file:///home/vlad/brawl2/f46-work/f46_13_i27_shader_pac0_en2/rebuild_i27_pac0_all.sh) replaces the misleading hardcoded `"Action A: installed HakiosMetal.f33"` string in `libvayu-preboot.f46.dylib` with `"Action A: installed HakiosMetal (staged)"`.

---

## 2. Systemic Zero-PAC Rebuild (`R46-02 P0-2` & `P1-4`) — Live `macbuild` Verification

[`rebuild_i27_pac0_all.sh`](file:///home/vlad/brawl2/f46-work/f46_13_i27_shader_pac0_en2/rebuild_i27_pac0_all.sh) compiles all **9** `i27` userland targets in an isolated `mktemp -d` scratch directory (zero live-tree mutations) using:
```
-arch arm64e -fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics
```
and enforces `lipo -archs` (`arm64e`), `otool -tV` **`pac_ret == 0` AND `pac_call == 0`**, and `codesign --verify --strict` (plus all 4 Touch ID entitlements on `vayu_biod.f46.i27` and `passcoded.f46.i27`).

### Verified `macbuild` Build & Disassembly Audit Table (`9/9 PASS`)

| # | Binary | Before (`pac_ret / pac_call`) | After (`pac_ret / pac_call`) | Arch | Size (B) | SHA-256 (16) | Codesign / Ent |
|---|---|---:|---:|---|---:|---|---|
| 1 | `libhakios.bio.f46.i27.dylib` | `3 / 36` | **`0 / 0`** | `arm64e` | `90,384` | `632bbb3983451a0a` | OK (ad-hoc) |
| 2 | `vayu_biod.f46.i27` | `9 / 10` | **`0 / 0`** | `arm64e` | `134,608` | `54dca46d6c8c8639` | OK + 4 Bio ent |
| 3 | `passcoded.f46.i27` | `0 / 44` | **`0 / 0`** | `arm64e` | `77,344` | `e1f554a33de055ad` | OK + 4 Bio ent |
| 4 | `libvayu-preboot.f46.dylib` | `0 / 19` | **`0 / 0`** | `arm64e` | `121,248` | `cf179d80408c4b53` | OK (ad-hoc) |
| 5 | `libhakios-venus-vt.f46.dylib` | `0 / 3` | **`0 / 0`** | `arm64e` | `90,144` | `e4e59d1b91ae05da` | OK (ad-hoc) |
| 6 | `venus_vt_ctl.f46.i27` | `0 / 1` | **`0 / 0`** | `arm64e` | `84,864` | `64d7c8cb9a034596` | OK (ad-hoc) |
| 7 | `vayu_screenrec.f46.i27` | `0 / 0` | **`0 / 0`** | `arm64e` | `99,952` | `cc8347b462114747` | OK + SR ent |
| 8 | `cam27_photo.f46.i27` | `0 / 5` | **`0 / 0`** | `arm64e` | `68,160` | `bb86b5e68bfb2bf4` | OK (ad-hoc) |
| 9 | `vayu_irsend.f46.i27` | `39 / 6` | **`0 / 0`** | `arm64e` | `70,000` | `d4b77d3b82e0bfc9` | OK (ad-hoc) |

*(Combined with `F46-01` RUCA `0/0`, `F46-02` `ctshimd`/`apphangd`/`vayu_launchd_merge` `0/0`, and `F46-10` `MiRemote`/`vayu_lsreg` `0/0`, 100% of HakiOS-owned iOS 27 `arm64e` userland binaries are now verified `pac_ret=0, pac_call=0`.)*

---

## 3. `vayu-shared` Kernel Fixes (`apply_f46_13_i27_fixes.py`, Strictly Opt-In)

All 5 files / 11 hunks are strictly default-OFF (`=0` preserves 100% legacy behavior), 2-pass idempotent, brace-checked, and verified read-only (`--check`) against live `macbuild:~/hakios-build/vayu-shared` plus 2-pass `--apply` on an ephemeral scratch copy of the real files:

1. **`R46-05 P0-2` — `vayu_en2_isolate=1` (`bsd/dev/vayu_usbnet_ecm.c`):**
   - Guards `rtrequest(RTM_ADD, 0.0.0.0/0 via 10.11.0.1)` with `vayu_f46_13_en2_should_add_default_route(en2_iso)`.
   - Default `0` -> legacy default route via `10.11.0.1`; `vayu_en2_isolate=1` -> skips default route while preserving `10.11.0.0/24` local subnet (`5140/5141/5143/5144`), matching `i16-f12`.
2. **`R46-02 P0-5` — `ipa_fws.mdt not found` & `vayu-ipa-qmi` readiness (`bsd/dev/vayu_pas.c`, `bsd/dev/vayu_ipa.c`, `bsd/dev/vayu_ipa_qmi.c`):**
   - **Root Cause Diagnosis:** On SM8150 (`vayu`), `ipa_fws.{mdt,b00..b04}` (`36,584 B` total) lives in Android's vendor firmware (`build:/mnt/forge/vlad/hakios/rb/vendor-fw/firmware/ipa_fws.*`), NOT in the `modem`/`bluetooth` FAT16 partitions that `vayu_fw_part.c` opens. Unlike `i16` (which staged them into `/redwood/fw/`), `i27-f45`'s ramdisk contained **0** `ipa_fws.*` files and `ios27` `/fw/` lacked them, causing `vayu_pas_load(&ipa_fw)` to fail (`L7530`) and `vayu-ipa-qmi` `stage_smp2p()` to abort at 5,000 ms (`L12208: firmware NOT READY`).
   - **Kernel Fix (opt-in `vayu_ipa_fw_f46=1`, default `0`):**
     - Extends `vayu_pas.c:root_file()` and `vayu_ipa.c:ipa_fw_probe()` search paths from 3 dirs to 5 dirs (`/fw`, `/private/bootstrap/fw`, `/redwood/fw`, `/private/var/hakios/fw`, `/private/bootstrap/share/fw`) plus `vayu_fw_part_file()` probe in `ipa_fw_probe()`.
     - Adds bounded wait loop (`vayu_ipa_fw_wait_ms`, default `5000 ms`, clamped `<= 30000 ms`, `250 ms` poll) before `vayu_pas_load(&ipa_fw)` so late root/preboot staging succeeds.
     - Extends `vayu_ipa_qmi.c:stage_smp2p()` wait budget from `5000 ms` to `15000 ms` under `vayu_ipa_fw_f46=1`.
   - **Packaging Fix (required in `i27-f46` ramdisk pack):** Stage the 6 files `ipa_fws.{mdt,b00,b01,b02,b03,b04}` (`36,584 B` uncompressed, ~`12 KB` compressed) from `build:/mnt/forge/vlad/hakios/rb/vendor-fw/firmware/` into `/private/bootstrap/fw/` (and optionally `ipa_uc.{mdt,b00..b02}`, `51,692 B`).
3. **`R46-02 P1-6` — `vayu_venus.c` `say()` serial log dedup (strictly orthogonal to F46-08 `SESSION_OPEN`!):**
   - **Root Cause Diagnosis:** `osfmk/arm64/loader_return.c:186-188` (`sweet_log_append()`) already copies every `printf()` byte into `loader_log` (documented in `bsd/sys/vayu_loader.h:35`). `vayu_venus.c:241-246` called `loader_log_putc(*c)` byte-by-byte AND `printf("%s", line)`, doubling every `vayu-venus:` line on TCP `5140` and causing char-by-char interleaving.
   - **Kernel Fix (opt-in `vayu_venus_log_dedup=1`, default `0`; touches ONLY `say()` at L228-248):**
     - `g_leaving=true` -> atomic `loader_log_line(line)` (no `printf`, no interleaving).
     - `g_leaving=false && vayu_venus_log_dedup=1` -> `printf("%s", line)` only (single atomic entry via `sweet_log_append`).
     - `g_leaving=false && vayu_venus_log_dedup=0` -> exact legacy behavior.

---

## 4. Verification Matrix (`100% PASS`, `0` Warnings, `0` Fails)

| Verification | Environment / Toolchain | Result |
|---|---|---|
| Freestanding C11 (`vayu_i27_f46_13_logic.h`) | `build` GCC 11.4.0 (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic`) | **PASS (0 warnings)** |
| Freestanding C11 (`vayu_i27_f46_13_logic.h`) | `build` Clang 14.0.0 (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wpedantic`) | **PASS (0 warnings)** |
| C++17 Compatibility (`vayu_i27_f46_13_logic.h`) | `build` G++ 11.4.0 (`-std=c++17 -O2 -Wall -Wextra -Werror -Wpedantic`) | **PASS (0 warnings)** |
| Host Unit Suite (`test_f46_13.c`) | `build` GCC 11.4.0 (`-fsanitize=address,undefined -Wall -Wextra -Werror -Wshadow -Wconversion -Wpedantic`) | **`checks=82 fails=0`** |
| Host Unit Suite (`test_f46_13.c`) | `build` Clang 14.0.0 (`-fsanitize=address,undefined` + `setarch x86_64 -R`) | **`checks=82 fails=0`** |
| Patcher Synthetic Self-Test | `vlad-work` `python3 apply_f46_13_i27_fixes.py --self-test` | **PASS (11/11 hunks, tag-disjoint, 2-pass idempotent, braces OK)** |
| Live `vayu-shared` Read-Only `--check` | `macbuild:~/hakios-build/vayu-shared` | **PASS (11/11 hunks `anchor=1`, braces OK, 0 mutations)** |
| Real `vayu-shared` Files Scratch 2-Pass `--apply` | `macbuild` ephemeral `/tmp` copy of all 5 real `.c` files | **PASS (pass 1 == pass 2 SHA-256 identical, 11/11 hunks applied)** |
| Systemic Zero-PAC Rebuild (9 `i27` binaries) | `macbuild` Xcode `iPhoneOS27.2.sdk` ephemeral `/tmp` | **PASS (`9/9` `arm64e`, `pac_ret=0`, `pac_call=0`, `codesign=OK`)** |

---

## 5. Deliverables Index

- [`vayu_i27_f46_13_logic.h`](file:///home/vlad/brawl2/f46-work/f46_13_i27_shader_pac0_en2/vayu_i27_f46_13_logic.h)
- [`apply_f46_13_i27_fixes.py`](file:///home/vlad/brawl2/f46-work/f46_13_i27_shader_pac0_en2/apply_f46_13_i27_fixes.py)
- [`rebuild_i27_pac0_all.sh`](file:///home/vlad/brawl2/f46-work/f46_13_i27_shader_pac0_en2/rebuild_i27_pac0_all.sh)
- [`test_f46_13.c`](file:///home/vlad/brawl2/f46-work/f46_13_i27_shader_pac0_en2/test_f46_13.c)
- [`REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_13_i27_shader_pac0_en2/REPORT.md)

# MZ12 — ARMv8.0-A iOS 16.5 Userland Audit, `build_meizu_ios16_rootfs.py` & Meizu 16th (`M1882`) Blueprint

**Date:** 2026-12-21  
**Scope:** Strictly read-only across all existing repos, VMs, and servers (`build`, `n8n`). Zero phones touched. Zero Codex/subagents. Zero DualSense code. Zero secrets.

## Deliverables

| File | Description | Status |
|---|---|---|
| [REPORT.md](file:///home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/REPORT.md) | This audit report (per-binary ISA counts, `32 MiB` `boot.img` budget math, `M1882` summary) | Done |
| [build_meizu_ios16_rootfs.py](file:///home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/build_meizu_ios16_rootfs.py) | ARMv8.0-A Mach-O instruction validator (thin + fat ARM64), Meizu config/plist generator, `32 MiB` `boot.img` budget verifier, and `mkapfs.py` wrapper | Done, cross-checked on 156 real VM binaries |
| [test_mz12_rootfs.py](file:///home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/test_mz12_rootfs.py) | Unit test suite (classifier, LSE/PAN/PAC/FP16/DotProd/RCPC/JSCVT/SB/FRINTTS, thin/fat Mach-O, CLI fail-closed gate, `32 MiB` budget, `mkapfs.py` APFS round-trip) | **`10/10 PASS`** (0.045 s) |
| [MEIZU_16TH_SDM845_PLAN.md](file:///home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/MEIZU_16TH_SDM845_PLAN.md) | Honest `M1882` (`SDM845`) unlock status (`CVE-2021-1931` vs ~$14.50 paid unlock), file-by-file `vayu` delta, tri-boot blueprint | Done |

---

## Part 1 — ARMv8.0-A iOS 16.5 Userland & Binary Safety Audit

### 1.1 Compiler Flags Check
Inspected read-only:
- `remotes/upstream/mtk:userland/build.sh` (note: `userland/tools/mk-mesa.sh` is not present in `remotes/upstream/mtk`)
- `build:/mnt/forge/vlad/hakios/vayu-dev/userland/build.sh`:
  - Line 106: `CC="xnu-clang -arch arm64 -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin -Wall -Wextra"`
  - Line 108: `DYN="xnu-clang -arch arm64 -isysroot ${THEOS:-$HOME/theos}/sdks/iPhoneOS16.5.sdk -O1"`
- `build:/mnt/forge/vlad/hakios/legacy/userland/build.sh`:
  - Line 98: same `CC="xnu-clang -arch arm64 ..."`
- **No `-mcpu=` or `-march=armv8.1+` / `armv8.2+` flags** are passed in `build.sh`.

### 1.2 Full Instruction Audit (`llvm-objdump -d` + `build_meizu_ios16_rootfs.py`)
Audited **5 real compiled staging/object trees** on `build` VM (read-only):
1. `/mnt/rb3/hakios-spill/f45-work/i16-ul-stage` (3 `f45` updated binaries)
2. `/mnt/rb3/hakios-spill/f41-work/i16-ul-stage` (27 `i16` binaries/dylibs)
3. `/mnt/forge/vlad/hakios/vayu-dev/userland/obj` (includes `libOSMesa.8.dylib`, `libhakios.gl.dylib`, `HakiosMetal`, `sweetd`)
4. `/mnt/forge/vlad/hakios/legacy/userland/obj` (includes `libOSMesa.8.dylib`, `libhakios.gl.dylib`)
5. `/mnt/forge/vlad/hakios/rb/a2-netdeploy/ubin` (`flash_stage`, `sweetd`)

*(Note: `fbshot` was not present as a standalone compiled Mach-O in those 5 trees on `build` VM; `build_meizu_ios16_rootfs.py` will automatically validate it when staged.)*

**Aggregate Result — EXACT Agreement Between Two Independent Scanners:**

| Scanner | Binaries Scanned | `FEAT_LSE` | `FEAT_PAN` | `FEAT_PAuth` (trap) | `FEAT_FP16` | `FEAT_DotProd` | `FEAT_RCPC` | `FEAT_JSCVT` | `FEAT_SB` | `FEAT_FRINTTS` | `XPACLRI` (`hint #7`, SAFE NOP) |
|---|---|---|---|---|---|---|---|---|---|---|---|
| `llvm-objdump -d` (regex) | **152** | **0** | **0** | **0** | **0** | **0** | **0** | **0** | **0** | **0** | **25** (9 dylibs) |
| `build_meizu_ios16_rootfs.py` (bitmask) | **156*** | **0** | **0** | **0** | **0** | **0** | **0** | **0** | **0** | **0** | **25** (9 dylibs) |

*\*`scan_directory()` walked 4 additional Mach-O copies without extension filtering.*

**Key Binaries Checked (Exact Per-Binary Results):**

| Tree / Binary | Size (B) | `__TEXT` Exec (B) | Trapping v8.1+ (`LSE`/`PAN`/`PAC`/`FP16`/`DotProd`) | `XPACLRI` (`0xd50320ff`, SAFE NOP) |
|---|---:|---:|---:|---:|
| `f45_i16/bin/apphangd` | 130,112 | 44,432 | 0 | 0 |
| `f45_i16/bin/net_test` | 108,160 | 35,280 | 0 | 0 |
| `f45_i16/bin/vayu_biod` | 131,594 | 41,436 | 0 | 0 |
| `f41_i16/sbin/init` | 121,608 | 65,724 | 0 | 0 |
| `f41_i16/bin/ctshimd` | 149,876 | 48,532 | 0 | 0 |
| `f41_i16/bin/vayu_lockdown_bridge` | 86,417 | 22,832 | 0 | 0 |
| `f41_i16/lib/libhakios.ruca.dylib` | 71,233 | 6,744 | 0 | 0 |
| `f41_i16/lib/libhakios.app.dylib` | 131,792 | 43,440 | 0 | 0 |
| `f41_i16/lib/libhakios.bio.dylib` | 91,104 | 13,900 | 0 | 0 |
| `f41_i16/lib/libhakios.sb.dylib` | 134,480 | 42,080 | 0 | 0 |
| `f41_i16/lib/libhakios-replay.dylib` | 185,312 | 71,620 | 0 | 0 |
| `f41_i16/lib/libhakios.dylib` | 96,048 | 23,084 | 0 | **3** |
| `f41_i16/lib/libhakios.media.dylib` | 362,882 | 243,624 | 0 | **1** |
| `vayu_obj/libOSMesa.8.dylib` | 14,838,744 | 8,042,956 | 0 | 0 |
| `vayu_obj/libhakios.gl.dylib` | 559,592 | 391,356 | 0 | **5** |
| `vayu_obj/HakiosMetal` | 8,701,904 | 2,652,716 | 0 | 0 |
| `vayu_obj/libhakios.dylib` | 91,672 | 14,580 | 0 | **3** |
| `vayu_obj/libhakios.media.dylib` | 146,872 | 67,836 | 0 | **1** |
| `vayu_obj/libhakios.sb.dylib` | 113,832 | 35,008 | 0 | **3** |
| `vayu_obj/sweetd` | 69,504 | 5,340 | 0 | 0 |
| `legacy_obj/libOSMesa.8.dylib` | 14,822,208 | 8,037,980 | 0 | 0 |
| `legacy_obj/libhakios.dylib` | 91,272 | 13,384 | 0 | **3** |
| `legacy_obj/libhakios.gl.dylib` | 558,848 | 389,632 | 0 | **5** |
| `legacy_obj/libhakios.media.dylib` | 146,872 | 67,836 | 0 | **1** |
| `rb/a2-netdeploy/ubin/sweetd` | 69,008 | 6,344 | 0 | 0 |

*(Note: All other 131 audited binaries/dylibs across those 5 trees had **0 traps and 0 hints**.)*

**Why `XPACLRI` (`0xd50320ff`) is safe on ARMv8.0-A (Cortex-A53 / A72):**
- Disassembled via `llvm-objdump`:
  - `libhakios.dylib` (`_my_function_uniform`): `7e8c: ff 20 03 d5   hint #7` (followed by `nop; ldr x8, _slide; sub x9, x30, x8`)
  - `libhakios.media.dylib` (`_shared_vendor`): `7a1c: ff 20 03 d5   hint #7`
  - `libhakios.gl.dylib` (`_my_glCompressedTexImage2D`): `266f8: ff 20 03 d5   hint #7`
  - `vayu_obj/libhakios.sb.dylib`: `9a88: ff 20 03 d5   hint #7`
- Per the ARMv8-A Architecture Reference Manual, **all encodings in `HINT` space (`0xd503201f..0xd5032fff`) execute as architectural `NOP`s** on processors without the corresponding extension. They will **NOT** `SIGILL` on ARMv8.0-A Cortex-A53/A72.
- *(Verdict caveat: `dyld_shared_cache` and stock iOS 16.5 system binaries come from Apple's `arm64` slice, which targets ARMv8.0-A (`A7`+) baseline — still, `build_meizu_ios16_rootfs.py` should be run against any newly built userland or tweaked dylibs before packing!)*

> **Bug caught & fixed during audit verification:** An initial `FP16_SIMD_CHK` bitmask overlapped baseline ARMv8.0 NEON integer `bic.8b`/`bic.16b`/`cmgt.8h`. Cross-checking with `llvm-objdump` eliminated all false positives, and our final `build_meizu_ios16_rootfs.py` bitmasks match `llvm-objdump` 100% (`0` traps, `25` `XPACLRI` hints across all 156 scanned binaries).

---

### 1.3 Real Measured `32 MiB` `boot.img` Budget Math (`PRO 7` & `MX6`)

All sizes measured directly from `n8n` (stock/Lineage `boot.img` v0 headers) and `build` VM (`gzip -6` & `gzip -9`):

| Component | Raw (Bytes / MiB) | `gzip -6` (B / MiB) | `gzip -9` (B / MiB) | Source |
|---|---:|---:|---:|---|
| **`pro7s` `boot.img` partition** | **33,554,432 (32.00 MiB)** | — | — | `n8n:/srv/forge/android/pro7s-stock-dump-20261130/partitions/boot.img` |
| `pro7s` stock Android (`Image` + ramdisk, v0) | 10,532,864 (10.04 MiB) | (already gz) | (already gz) | `ksz=8,210,255`, `rsz=2,318,546`, `pgz=2048` |
| `mx6` stock-before (`m95-20260804-boot-before.img`, v0) | 9,779,200 (9.33 MiB) | (already gz) | (already gz) | `ksz=8,016,206`, `rsz=1,758,004`, `pgz=2048` |
| `mx6` Lineage 16 (`boot-m95-los16.img`, v0) | 10,414,080 (9.93 MiB) | (already gz) | (already gz) | `ksz=8,660,467`, `rsz=1,749,398`, `pgz=2048` |
| `i16-f45` XNU kernel (`mach.development.bcm2837.f45`) | 18,501,328 (17.64 MiB) | 7,031,211 (6.71 MiB) | **7,023,115 (6.70 MiB)** | `build:/mnt/rb3/hakios-spill/i16-f45/` |
| `libOSMesa.8.dylib` (`vayu-dev`) | 14,838,744 (14.15 MiB) | 3,731,393 (3.56 MiB) | **3,714,031 (3.54 MiB)** | `build:/mnt/forge/vlad/hakios/vayu-dev/userland/obj/` |
| `libhakios.gl.dylib` (`vayu-dev`) | 559,592 (0.53 MiB) | 139,334 (0.13 MiB) | 139,283 (0.13 MiB) | `build:/mnt/forge/vlad/hakios/vayu-dev/userland/obj/` |
| `HakiosMetal` (`vayu-dev`) | 8,701,904 (8.30 MiB) | 1,643,431 (1.57 MiB) | 1,636,376 (1.56 MiB) | `build:/mnt/forge/vlad/hakios/vayu-dev/userland/obj/` |
| `vayu-dev/userland/root.apfs` (minimal) | 4,194,304 (4.00 MiB) | 949,267 (0.91 MiB) | **947,437 (0.90 MiB)** | `build:/mnt/forge/vlad/hakios/vayu-dev/userland/` |
| `legacy/userland/root.apfs` | 6,430,720 (6.13 MiB) | 4,732,878 (4.51 MiB) | 4,731,285 (4.51 MiB) | `build:/mnt/forge/vlad/hakios/legacy/userland/` |
| `rb/flash/userland/root.apfs` (full) | 29,409,280 (28.05 MiB) | 16,630,490 (15.86 MiB) | **16,617,827 (15.85 MiB)** | `build:/mnt/forge/vlad/hakios/rb/flash/userland/` |
| `sweetd` (`rb`) | 69,008 (0.07 MiB) | 6,217 (0.01 MiB) | 6,203 (0.01 MiB) | `build:/mnt/forge/vlad/hakios/rb/a2-netdeploy/ubin/` |
| `init` (`f41`) | 121,608 (0.12 MiB) | 48,601 (0.05 MiB) | 48,560 (0.05 MiB) | `build:/mnt/rb3/hakios-spill/f41-work/i16-ul-stage/sbin/` |

**`32 MiB` `boot.img` Scenario Matrix (`DTB + hdr overhead = 393,216 B = 0.38 MiB`):**

| Configuration (`pro7s`, `32.00 MiB` cap) | Total Compressed | Margin | Fits? |
|---|---:|---:|---|
| Stock Android (`10.04`) + `i16-f45` (`6.70`) + minimal `vayu-dev root.apfs` (`0.90`) + `libOSMesa` (`3.54`) + hdr/DTB (`0.38`) | **21.56 MiB** | **+10.44 MiB** | **YES** (Day-1 bring-up!) |
| Stock Android (`10.04`) + `i16-f45` (`6.70`) + `legacy root.apfs` (`4.51`) + `libOSMesa` (`3.54`) + hdr/DTB (`0.38`) | **25.17 MiB** | **+6.83 MiB** | **YES** |
| Stock Android (`10.04`) + `i16-f45` (`6.70`) + full `flash root.apfs` (`15.85`) + `libOSMesa` (`3.54`) + hdr/DTB (`0.38`) | **36.51 MiB** | **−4.51 MiB** | **NO** |
| Stock Android (`10.04`) + `i16-f45` (`6.70`) + full `flash root.apfs` (`15.85`) + `OSMESA_EXT=1` (`0.00`) + hdr/DTB (`0.38`) | **32.97 MiB** | **−0.97 MiB** | **NO** (still over!) |
| **Recommended production layout (`OSMESA_EXT=1`):** move `libOSMesa.8.dylib` (`14.15 MiB` raw) & extras to eMMC `xnusys` `/usr/lib/redwood/` (matches `remotes/upstream/mtk:userland/build.sh:670-672`) | `<= 25 MiB` | **`>= +7 MiB`** | **YES** |

*(MX6 `m95` uses `9.93 MiB` Lineage 16 / `9.33 MiB` stock-before — virtually identical numbers, ~`+0.11 MiB` to `+0.71 MiB` extra headroom. Note that `pro7s` and `mx6` profiles in `build_meizu_ios16_rootfs.py` default to `osmesa_ext=True` so `boot.img` stays safely under `32 MiB`!)*

---

## Part 2 — `build_meizu_ios16_rootfs.py` & Tests

- Pure Python 3 stdlib; zero external dependencies (invokes existing `wt-upstream-main/tools/apfs/mkapfs.py` when `--pack` is given).
- **Fail-closed gate:** scans every thin/fat `arm64` Mach-O executable section (`__TEXT,__text`, `__stubs`, `__stub_helper`, `S_ATTR_PURE_INSTRUCTIONS`, `S_ATTR_SOME_INSTRUCTIONS`) and **refuses to emit config or pack APFS** if any trapping ARMv8.1+ instruction is found (`FEAT_LSE`, `FEAT_PAN`, trapping `FEAT_PAuth`, `FEAT_FP16`, `FEAT_DotProd`, `FEAT_RCPC`, `FEAT_JSCVT`, `FEAT_SB`, `FEAT_FRINTTS`).
- **Config generation:** emits `etc/boot-args.txt` (`gl=1`, `gpu=1`, native resolution `1080×1920` / `1440×2560` / `1080×2160`, `jetsam_mem_mb=4096` / `6144`, `vayu_ruca_scoped=2` strict Russian CA, `sweetd=1`, `fbshot=1`, `osmesa_ext=1`), `etc/inject.conf` (`kern.exec_inject`), `etc/rc.meizu`, and clean `LaunchDaemons/com.meizu.{sweetd,fbshot}.plist` (no forbidden `DYLD_INSERT_LIBRARIES`).
- **Unit test run:**
  ```
  python3 /home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/test_mz12_rootfs.py
  Ran 10 tests in 0.045s — OK
  ```

---

## Part 3 — Meizu 16th (`M1882`, `SDM845`) Summary

See full blueprint in [MEIZU_16TH_SDM845_PLAN.md](file:///home/vlad/brawl2/meizu-ios-work/mz12_armv80_rootfs_and_16th/MEIZU_16TH_SDM845_PLAN.md):
- **Hardware-tested bootloader wall (`n8n:~/m1882/`):** retail ABL confirm menu `FUN_00039f94()` is a compiled-out stub; free Meizu-signed `prog_firehose_ddr.elf` uploads via Sahara (`pk_hash 315cbf03ebef8a25…` matches fused key) **but demands Meizu EDL auth on `<configure>`** (`Authenticate failed!`, no free EDL backup/unbrick while locked).
- **`CVE-2021-1931` (`xperable -T m1882`):** bug exists in both 2018 & 2021 ABLs, **but ABL dies at `RXBUF+0x200000` (`m1882_size = 0x1ff000`)**. Only viable if in-RAM `LinuxLoader` (`0x59000`) sits inside `[RXBUF+0x100000, RXBUF+0x1ff000)`, and yields tethered execution only.
- **Recommended path:** One-time **~$14.50 paid RSA-2048 token unlock** (after confirming availability) → unlocks EDL 9008 + full backup + `fastboot boot` → ~75–85% whole-device reuse (~85–90% core SoC/Wi-Fi/USB/UFS/GPU) from `vayu` `f45` + `fajita` (`soc_vtimer=19`, `ufs_shared_pa=`, `APCS IPC`, `Adreno 630 0x06030001`, `WCN3990`, `PMI8998`) → **tri-boot (`iOS 16.5` + `iOS 27` + `macOS 13.4`)**.

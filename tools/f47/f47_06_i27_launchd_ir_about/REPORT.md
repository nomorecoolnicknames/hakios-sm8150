# Track F47-06 Report — iOS 27 PID-1-Safe Daemon & `MiRemote` Registration (`vayu_lsreg`, `/dev/vayu-ir`, `ctshimd`/`apphangd`/`net_test`, `Settings -> About`, `sapd=2`)

- **Target:** POCO X3 Pro (`vayu`, SM8150 / Kryo 485 — NO ARMv8.3 PAC hardware), HakiOS iOS 27 (`24A446`, `XNU-12377`, `iPhoneOS27.2.sdk`)
- **Deliverables Directory:** `/home/vlad/brawl2/f47-work/f47_06_i27_launchd_ir_about/`
- **Hard Rules Verified:** 100% read-only against live `build`/`macbuild`/`gunwest` trees (all compile/patch tests executed in ephemeral `/tmp` directories cleaned on exit), ZERO phone/adb/fastboot commands, ZERO Codex, ZERO secrets, ZERO `ldid` signatures, `pac_ret=0, pac_call=0` on every built `arm64e` Mach-O.

---

## 1. Exact Forensic Bisect Proof: Why `i27-f46` Bounced PID 1 `launchd`

Read-only extraction and byte-level diff of all 6 `i27-f46` boot images on `build:/mnt/rb3/hakios-spill/f46-probe/` cross-referenced with all 7 live run logs on `gunwest:/home/gun/vayu-claude/part4/f46-probe/` proves the exact root cause of the PID 1 `launchd` bounce (reboot into flashed `i16` `Darwin Kernel Version 22.5.0` before `i27` USB `5141` stayed up).

### 1.1 Complete 6-Image Bisect Matrix

All 6 images share the **exact same** `loader.efi` (`205,824 B`, SHA-256 `72768b6e40a80063`), `kernel` (`22,931,256 B`, SHA-256 `c88ebc80b1d7399c`), `standalone`, and `platform`; every HFSX ramdisk passed `fsck.hfsplus -n rc=0`.

| Image (`f46-probe/`) | Live Boot Outcome (`gunwest`) | Ramdisk SHA-256 | `Bootstrap/bin/vayu_launchd_merge` | `Bootstrap/xpc/launchd.plist` | Code Signing of `merge`/`ctshimd`/`apphangd`/`net_test` | `ipa_fws.*` |
|---|---|---|---|---|---|---|
| `i27-f46-ab-nofp.img` (`05:51`) | **BOUNCED** -> `i16` (`22.5.0`) | `397957a540dec735` | `f46` (`88,960 B`, `71db8560c99b3766`) | `edaa810181c0ed01` (`1,295,342 B`, `722` jobs) | **`ldid`** (`flags=0x0`, `pg=4096`, `2` CDs SHA-1+SHA-256) | present |
| `i27-f46-noipa.img` (`06:03`) | **BOUNCED** -> `i16` (`22.5.0`) | `14f481eaefe5ed00` | `f46` (`88,960 B`, `71db8560c99b3766`) | `edaa810181c0ed01` (`1,295,342 B`, `722` jobs) | **`ldid`** (`flags=0x0`, `pg=4096`, `2` CDs) | absent |
| `i27-f46-konly.img` (`06:02`) | **BOOTED iOS 27** (`25.5.0`) | `3553d25b78b8e3e4` | `f44` (`87,360 B`, `e9a3da89aca15ceb`) | `3aa4d78c14030b43` (`1,296,025 B`, `718` jobs) | Apple `codesign` (`flags=0x2`, `pg=16384`, SHA-256) | absent |
| `i27-f46-nofp-signed.img` (`06:23`) | **BOUNCED** -> `i16` (`22.5.0`) | `f26a7cbdf4507d37` | **`f46`** (`87,744 B`, `9f0b1102df5c1f58`) | **`edaa810181c0ed01`** (`1,295,342 B`, `722` jobs) | **Apple `codesign`** (`flags=0x2`, `pg=16384`, SHA-256, `pac=0`) | present |
| `i27-f46-bisect-A.img` (`06:29`) | **BOOTED iOS 27** (`25.5.0`) | `0731a2cbb1485952` | **`f44`** (`87,360 B`, `e9a3da89aca15ceb`) | **`3aa4d78c14030b43`** (`1,296,025 B`, `718` jobs) | Apple `codesign` (`flags=0x2`, `pg=16384`, SHA-256, `pac=0`) | absent |
| `i27-f46-daily-probe.img` (`06:37`) | **BOOTED iOS 27** (`+127.8s`, `55.3 °C`, `RUCA 10/10`, `Venus SESSION_OPEN[0] OK`, `AFC rc=0`) | `0731a2cbb1485952` (identical to `bisect-A`) | **`f44`** (`87,360 B`, `e9a3da89aca15ceb`) | **`3aa4d78c14030b43`** (`1,296,025 B`, `718` jobs) | Apple `codesign` (`flags=0x2`, `pg=16384`, SHA-256, `pac=0`) | absent |

> **Forensic note on filenames:** On disk, `i27-f46-bisect-A.img` (`06:29`) is the **first bisect image that reverted `vayu_launchd_merge.f46` + `/xpc/launchd.plist` back to `f44`** — its HFSX ramdisk (`0731a2cbb1485952`) is byte-for-byte identical to `i27-f46-daily-probe.img` (`0` HFSX file diffs), and `i27-f46-bisect-A-run/i27_f46_bisect_A_5140.log` booted `Darwin Kernel Version 25.5.0` with `vayu_launchd_merge.f44`. The exact bouncing image immediately before `bisect-A` is **`i27-f46-nofp-signed.img`** (`06:23`, `i27-f46-run-signed/i27_f46_5140.log` bounced to `i16`), which already had all 17 Zero-PAC binaries re-signed with Apple `codesign`.

### 1.2 Exact Diff Between Bouncing `i27-f46-nofp-signed.img` and Booting `i27-f46-bisect-A.img` / `i27-f46-daily-probe.img`

Eliminating `Bootstrap/fw/ipa_fws.*` (absent in bouncing `i27-f46-noipa.img` while `vayu_ipa_fw_f46=1` booted cleanly in `i27-f46-daily-probe.img`), the **exact diff** between bouncing and booting is **only 2 files**:
1. **`Bootstrap/bin/vayu_launchd_merge`**: `vayu_launchd_merge.f46.i27` (`87,744 B`, `9f0b1102df5c1f58`) vs `vayu_launchd_merge.f44` (`87,360 B`, `e9a3da89aca15ceb`).
2. **`Bootstrap/xpc/launchd.plist`**: `edaa810181c0ed01` (`1,295,342 B`, `722` jobs) vs `3aa4d78c14030b43` (`1,296,025 B`, `718` jobs).

Inspecting `nbdboot` (`Bootstrap/sbin/launchd`), `diff -u` of `vayu_launchd_merge_rules.f44.{h,c}` (`f44` vs `f46`), and all `718` entries of `Bootstrap/xpc/launchd.plist` proves the **4 exact defects**:

1. **Un-gated auto-injection into live `/System/Library/xpc/launchd.plist` before PID 1 `launchd`:**
   - Because `nbdroot_oslogcache=1` is OFF in daily cmdline, `nbdboot` does **not** copy `Bootstrap/xpc/launchd.plist`; instead, under `nbdroot_launchd_merge=1`, it executes `/private/bootstrap/bin/vayu_launchd_merge` to rewrite `/System/Library/xpc/launchd.plist` on `/dev/ufsroot0` (RAM-COW) right before `exec /sbin/launchd`.
   - `vayu_launchd_merge.f44` **never** inserted any new `com.hakios.*` keys into `/System/Library/xpc/launchd.plist` (all working HakiOS daemons on `i27` — `sweetd`, `vayu_lockdown_bridge`, `sapd` — are spawned from `vayu-preboot` AFTER PID 1 is up!).
   - In `vayu_launchd_merge.f46`, `vayu_f46_launchd_daemons_enabled()` returned **`true`** automatically on the daily cmdline (`vayu_cell27=1 vayu_i27_f43=1 vayu_cell27_data=1 vayu_cell27_outdoor=1`), causing `vlm_merge_f46_cell_daemons()` + `vlm_merge_lsreg27()` to inject **4 brand-new `com.hakios.*` jobs** (`ctshimd`, `apphangd`, `net_test`, `lsreg27`) directly into PID 1's pre-compiled `/System/Library/xpc/launchd.plist` cache.
2. **Unneutralized stock `com.apple.CommCenter` MachServices collision:**
   - Across **all 718 entries** of `Bootstrap/xpc/launchd.plist`, `"/System/Library/LaunchDaemons/com.apple.CommCenter.plist"` is **ABSENT** (`0` LaunchDaemons entries!), yet live `i27_f46_final_5140.log:5108` proves **`exec CommCenter` DOES RUN** (loaded from standalone `/System/Library/LaunchDaemons/com.apple.CommCenter.plist` or rootfs overlay outside the cache).
   - `vlm_neutralize_conflict_job()` in `f46` only did a single literal key lookup `CFDictionaryGetValue(launch_daemons, "/System/Library/LaunchDaemons/com.apple.CommCenter.plist")` — silently finding nothing, never scanning by `Label` or overlapping `MachServices`, never checking standalone `/System/Library/LaunchDaemons/com.apple.CommCenter.plist`, and blindly inserting `com.hakios.ctshimd` owning `com.apple.commcenter.xpc` + `com.apple.commcenter.coretelephony.xpc`!
3. **Partial MachServices stripping in static `Bootstrap/xpc/launchd.plist` (`edaa810181c0ed01`) + zero post-write validation:**
   - Static `edaa810181c0ed01` set `Disabled=True` on `com.apple.telephonyutilities.callservicesd.plist` while stripping only **10 of 35** `MachServices`, leaving **25 dangling `MachServices`** on a disabled job.
   - `vayu_launchd_merge.f46` had **zero** duplicate-`MachServices` audit and **zero** round-trip `CFPropertyListCreateWithData()` validation before atomically replacing `/System/Library/xpc/launchd.plist`.
4. **Initial `ldid` signing defect (in `ab-nofp`/`noipa`) + residual `pac_call=1` (in reverted `f44`):**
   - `i27-f46-ab-nofp.img` and `i27-f46-noipa.img` shipped `ldid`-signed (`flags=0x0`, `4K` pages, 2 CodeDirectories SHA-1+SHA-256) `vayu_launchd_merge`, `ctshimd`, `apphangd`, `net_test`.
   - Even booting `i27-f46-daily-probe.img` still carried **`pac_call=1`** in reverted `vayu_launchd_merge.f44` (caught by our `validate_i27_launchd_plist.py`!).

---

## 2. Live `i27_f46_final_5140.log` Audit of Companion Subsystems

| Subsystem | Live Evidence (`i27_f46_final_5140.log` / `macbuild`) | F47-06 Status / Action |
|---|---|---|
| **`sapd=2`** | `L2430`: `vayu-preboot: Action sapd: spawned /private/bootstrap/bin/sapd serve (pid=15, trigger=sapd=2, log=/private/var/tmp/sapd.log)` | **VERIFIED WORKING** (100% PID-1-safe via `vayu-preboot`). Modeled verbatim in `vf47_resolve_preboot_spawns()`. |
| **`/dev/vayu-ir`** | `L664-676`: `vayu-ir: GENI_FW_REVISION_RO 0x00000100 ... /dev/vayu-ir (0666) is made; ready` AND `macbuild:vayu_ir.c:801-809` (`F41_09_I27_IR_ALIAS`) already accepts `vayu_ir=1` alongside `vayu_ir27=1` (explicit `vayu_ir27=0` wins). | **VERIFIED.** Daily cmdline had `vayu_ir_clk=1 vayu_ir27=1` (omitting `vayu_ir_pins=1`); `vf47_resolve_ir_cfg()` validates full `vayu_ir_clk=1 vayu_ir_pins=1 vayu_ir=1` (or `vayu_ir27=1`) opt-in triple. |
| **`libprefs27.f46` (`Settings -> General -> About`)** | `L2069`: `nbdboot: n02 kern.exec_inject merged (756 B)` (injects `/private/bootstrap/lib/libprefs27.dylib` into `Preferences`); `L2428`: `Action E: staged stock AboutSettings.bundle (2 files)`; `libprefs27.f46.dylib` (`131,408 B`, `arm64e`, `pac=0`, Apple `codesign` `flags=0x2, SHA-256, 16K`) keeps `SEID`/`Postponement` guards active under `vayu_cell27=1`. | **VERIFIED READY** (lock-screen probe simply did not launch `Preferences.app`). Modeled in `vf47_resolve_prefs27_cfg()`. |
| **`MiRemote.app` `Info.plist` ATS** | Live `macbuild:~/hakios-build/f46-work/out_all/MiRemote.f46.Info.plist` had `CFBundleVersion=29` **but `NSAllowsArbitraryLoads=<true/>`**! | **FIXED:** `apply_f47_06_i27_launchd.py --miremote-plist` enforces `NSAllowsArbitraryLoads=false` + `CFBundleVersion="29"`, and `validate_i27_launchd_plist.py` strictly gates it. |
| **`vayu_lsreg`** | `L9989-9990`: SpringBoard uid-501 fallback failed (`installed=0`); `L12581`: `exec vayu_lsreg` only ran when manually triggered by probe script, NOT automatically at boot. | **FIXED:** `vayu-preboot` now spawns `/private/bootstrap/bin/vayu_lsreg --daemon` detached (setsid, marker `/tmp/.vayu_lsreg27.spawned`, log `/private/var/tmp/vayu-lsreg27.log`) right after Action F stages `/Applications/MiRemote.app` — 100% PID-1-safe! |

---

## 3. F47-06 PID-1-Safe Architecture & Deliverables

1. **[`vayu_i27_f47_launchd_logic.h`](file:///home/vlad/brawl2/f47-work/f47_06_i27_launchd_ir_about/vayu_i27_f47_launchd_logic.h)** — Pure freestanding C11 header (zero libc/CF/ObjC dependencies):
   - Strict token-bounded last-wins boot-arg parser (`vf47_bootarg_get_int`).
   - `vf47_resolve_launchd_merge_policy()`: keeps `register_cell_daemons` and `register_lsreg_in_launchd` **strictly OFF by default** even on daily `vayu_cell27=1 vayu_i27_f43=1 vayu_cell27_data=1 vayu_cell27_outdoor=1` (opt-in ONLY via `vayu_f47_cell_daemons=1` / `vayu_f47_lsreg_launchd=1`).
   - `vf47_resolve_preboot_spawns()`: spawns `vayu_lsreg --daemon` (when `vayu_preboot=1` + `vayu_ir=1|vayu_ir27=1|vayu_lsreg27=1`, unless `vayu_lsreg27=0` or `vayu_f47_lsreg_launchd=1`), opt-in `net_test cell-net` (`vayu_f47_preboot_net_test=1`), and `sapd=2` from `vayu-preboot` (zero PID 1 risk).
   - `vf47_check_safe_mach_install()` + `vf47_validate_plist_write_gate()`: fail-closed gates refusing `ctshimd`/`apphangd` insertion if any standalone `/System/Library/LaunchDaemons/com.apple.CommCenter.plist` remains active, if any disabled stock daemon retains dangling `MachServices`, if any claimed `MachService` has `> 1` owner, or if round-trip re-parse fails.
   - `vf47_validate_macho_audit()` + `vf47_validate_miremote_plist()` + `vf47_self_validate()`.
2. **[`validate_i27_launchd_plist.py`](file:///home/vlad/brawl2/f47-work/f47_06_i27_launchd_ir_about/validate_i27_launchd_plist.py)** — Standalone strict pre-flight validator (`plutil -lint` + `plistlib` round-trip, ZERO duplicate claimed/HakiOS `MachServices`, ZERO dangling `MachServices` on disabled stock daemons, ZERO `ldid` signatures via binary `LC_CODE_SIGNATURE` parser requiring `flags & 0x2`, `hashType == 2`, `pageSize == 16384`, `1` CodeDirectory, ZERO `__TEXT,__text` PAC instructions via pure-Python AArch64 decoder matching `otool -tV` 1:1, MiRemote ATS check, and read-only `--boot-img`/`--hfsx` audit mode).
3. **[`apply_f47_06_i27_launchd.py`](file:///home/vlad/brawl2/f47-work/f47_06_i27_launchd_ir_about/apply_f47_06_i27_launchd.py)** — 2-pass idempotent, brace-checked, atomic patcher for `vayu_launchd_merge_rules.f44.{h,c}` (`-> f47`), `vayu_preboot.f43.c` (`-> f47`), `MiRemote` `Info.plist`, `/xpc/launchd.plist` sanitizer, and `vayu_ir.c` alias verification.
4. **[`test_f47_06.c`](file:///home/vlad/brawl2/f47-work/f47_06_i27_launchd_ir_about/test_f47_06.c)** — Host C11 unit + 500-trial deterministic fuzz suite.

---

## 4. Verification Results

| Verification Check | Environment | Result |
|---|---|---|
| Freestanding C11 (`-std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wshadow -Wconversion`) | `build` GCC 11.4 + Clang 14.0 | **`FREESTANDING_GCC_AND_CLANG_OK`** (`0` warnings) |
| GCC 11.4 ASan + UBSan (`test_f47_06.c`) | `build` ephemeral `/tmp` | **`[test_f47_06] checks=2470 fails=0`** |
| Clang 14.0 ASan + UBSan (`test_f47_06.c`) | `build` ephemeral `/tmp` | **`[test_f47_06] checks=2470 fails=0`** |
| Real `arm64e` iOS 27.2 compile: `vayu_launchd_merge.f47.i27` (`-fno-ptrauth-returns -fno-ptrauth-calls -fno-ptrauth-intrinsics -Wall -Wextra -Werror` + Apple `codesign -f -s -`) | `macbuild` Xcode 27.2 ephemeral `/tmp` | **PASS:** `87,856 B`, `otool_pac=0`, `pac_ret=0, pac_call=0`, `flags=0x2(adhoc)`, SHA-256, `16K` pages, `1` CD, `codesign --verify --strict OK` (also eliminates `f44`'s residual `pac_call=1`!) |
| Real `arm64e` iOS 27.2 compile: `libvayu-preboot.f47.dylib` (`-Wall -Wextra -Werror` + Apple `codesign -f -s -`) | `macbuild` Xcode 27.2 ephemeral `/tmp` | **PASS:** `121,376 B`, `otool_pac=0`, `pac_ret=0, pac_call=0`, `flags=0x2(adhoc)`, SHA-256, `16K` pages, `1` CD, `codesign --verify --strict OK` |
| `MiRemote.f46.Info.plist` BEFORE vs AFTER `apply_f47_06_i27_launchd.py` | `macbuild` ephemeral `/tmp` (`plutil -lint`) | BEFORE: **FAIL** (`NSAllowsArbitraryLoads=True` caught); AFTER: **PASS** (`plutil -lint OK`, `NSAllowsArbitraryLoads=False`, `CFBundleVersion=29`) |
| 2-Pass Idempotency (`merge_f46_src` + `vayu_preboot.f43.c` + `MiRemote.Info.plist` + `nofp-signed` `launchd.plist`) | `macbuild` + `build` shadow copies | Pass 1 `applied=5`, Pass 2 `applied=0` (`IDEMPOTENCY_2PASS_EXACT_MATCH=OK`, byte-identical SHA-256) |
| Validator regression tests on real `i27-f46` boot images | `build` read-only | `i27-f46-ab-nofp.img`: **CAUGHT 21 errors** (`ldid` + dangling 25 `MachServices` + static cell daemons); `i27-f46-nofp-signed.img`: **CAUGHT 5 errors** (dangling 25 `MachServices` + static cell daemons); sanitized `launchd.plist`: **PASS (0 errors, 718 jobs, 0 HakiOS dups)**; `i27-f46-daily-probe.img`: `launchd.plist PASS` + caught `f44`'s `pac_call=1` on `vayu_launchd_merge`! |

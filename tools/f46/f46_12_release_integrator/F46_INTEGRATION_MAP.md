# HakiOS `f46` Unified 3-OS Release Integration Map (`i16-f46` + `i27-f46` + `mac13-f46`)

- **Device:** POCO X3 Pro (`vayu`, SM8150 / Snapdragon 860, test unit `11cc4e72`)
- **Track:** `F46-12` — Release Integrator, Cmdline Budgeter & Pre-Flight Verifier
- **Deliverables:** `/home/vlad/brawl2/f46-work/f46_12_release_integrator/`
  - [`F46_INTEGRATION_MAP.md`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/F46_INTEGRATION_MAP.md) (this master build/pack/audit map)
  - [`REPORT.md`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/REPORT.md) (executive summary & verification evidence)
  - [`verify_f46_artifacts.py`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/verify_f46_artifacts.py) (zero-dependency pre-flight validator + SHA-256 manifest gate)
  - [`vayu_f46_cmdline_budget.h`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/vayu_f46_cmdline_budget.h) (pure freestanding C11 cmdline/header/slot/safety verifier)
  - [`test_f46_12.c`](file:///home/vlad/brawl2/f46-work/f46_12_release_integrator/test_f46_12.c) (host C11 ASan+UBSan unit test suite)
- **Hard Safety Invariants:** Zero DualSense/gamepad code or boot-args, zero secrets, zero live-tree mutations during audit, `sda35@3686399` (`HKLAYOUT`, `dc7795f38b48f1e6...`) NEVER overwritten, every image RAM-probed before flashing, fresh verified backups + byte-for-byte SHA-256 readback on every flash.

---

## 1. Iron UFS Partition & Slot Geometry (`11cc4e72` Tri-Boot 2.9)

Verified against `build:/mnt/rb3/hakios-spill/f12-xnuloader29/hkboot.h`, `mkboot_slot.py`, and `gunwest:/home/gun/vayu-claude/part4/f45-probe/flash_f45_verified.py`:

| OS | Artifact Format | Target UFS Region | Start LBA (4K) | Max Payload Blocks | Max Total Size | Last Writable LBA | Protected Boundary | `f45` Measured Size |
|---|---|---|---:|---:|---:|---:|---|---:|
| **iOS 16.5** (`i16`) | `ANDROID!` v1 (`boot.img`, 2K aligned) | `/dev/block/by-name/boot` (`sde49`) | `0` | n/a | **`134,217,728 B`** (`128 MiB`) | end of `boot` | `boot` partition size | `27,523,072 B` (`26.25 MiB`, `20.5%`) |
| **iOS 27** (`i27`) | `HKBOOT01` v1 (`part_name="ios27"`, `flags=0x1`) | `/dev/block/sda34` | `6,275,072` | **`16,383`** | **`67,108,864 B`** (`16,384 × 4K`) | `6,291,455` | end of `sda34` (`6,291,456` blks) | `52,453,376 B` (`12,806/16,384 × 4K`, `78.2%`) |
| **macOS 13.4** (`mac13`) | `HKBOOT01` v1 (`part_name="macos"`, `flags=0x2`) | `/dev/block/sda35` | `3,670,016` | **`16,382`** | **`67,104,768 B`** (`16,383 × 4K`) | **`3,686,398`** | **`HKLAYOUT` @ `sda35@3686399`** (`dc7795f38b48f1e6...`) **NEVER TOUCHED!** | `61,677,568 B` (`15,058/16,383 × 4K`, `91.9%`, `1,325` free blks = `5.18 MiB`) |

> **Critical macOS Slot Rule:** `HKBOOT01` consumes `1` header block + `payload_blocks` payload blocks. Therefore `mkboot_slot.py verify --part-name macos --max-payload-blocks 16382` MUST be enforced (total `<= 16,383` blocks -> LBA `3,670,016..3,686,398`, strictly `< 3,686,399`).

---

## 2. Exact `loader.c` Dynamic Prefix Math & `f45` vs `f46` Cmdline Budget Audit

### 2.1 Exact Byte-for-Byte Prefix Derivation (`build:/mnt/rb3/hakios-spill/f12-xnuloader29/loader.c:5955-6140`)

`xnuloader 2.9` builds `static char full_cmd[4096]` (max `4095` usable bytes before trailing NUL; `boot_check=1` **refuses to boot** if `cl.dropped != 0`!) by prepending runtime words **before** the payload's `cmdline` entry (on `vayu`, `PLAT->uart == 0`, so `serial=3` is never emitted):

| Prefix Component | Exact String Format | Bytes | `i16` | `i27` | `mac13` |
|---|---|---:|---:|---:|---:|
| Base debug | `"debug=0x8 "` | `10` | `10` | `10` | `10` |
| Core fallback | `"cpus=1 "` (skipped when `cpus=` present) | `7` | `0` (`cpus=8`) | `0` (`cpus=7`) | `0` (`cpus=8`) |
| Ramdisk root | `"rd=md0 "` (skipped when `rd=` present) | `7` | `7` | `0` (`rd=md0`) | `0` (`rd=md0`) |
| HV watchdog | `"hv_wdt_pet=1 "` | `13` | `13` | `13` | `13` |
| UFS shared page | `"ufs_shared_pa=0x<16hex> "` | `33` | `33` | `33` | `33` |
| Darwin GPT bounds | `ufs_darwin_{first,blocks}` + `ufs_write_first` | `108` | `108` | `108` | `108` |
| Darwin `var` layout | `ufs_var_{first,blocks}` | `67` | `67` | `67` | `67` |
| Battery shared page | `"battery_shared_pa=0x<16hex> "` (only on `battery=1`) | `37` | `37` | `0` (`vayu_battery27=1`) | `37` |
| **macOS UFS layout** | `ufs_macos_{first,blocks,sys_blocks,data_first,data_blocks}` (`macos_ufs=1`) | **`192`** | `0` | `0` | **`192`** |
| **Subtotal Typical** | *(real phone with `var`, without active `stage_blocks`)* | — | **`275 B`** | **`231 B`** | **`460 B`** |
| Darwin `stage` layout | `ufs_stage_{first,blocks,head}` *(when `stage_blocks != 0`)* | `+105` | `+105` | `+105` | `+105` |
| **Subtotal Worst-Case** | *(real phone with `var` + `stage`, no `boot_tries`/`fb_spare`)* | — | **`380 B`** | **`336 B`** | **`565 B`** |

### 2.2 Forensic Catch on Live `f45` Images vs Cleaned `f46` Budgets

Inspecting all 3 live flashed `f45` images (`build:/mnt/rb3/hakios-spill/f45-probe/`) uncovered **two hidden cmdline budget overruns** that would have caused `f46` to breach the `3,950 B` safety ceiling (or even hit `4,095 B` truncation!):

1. **`i27-f45` (`hkboot-ios27-f45-daily.slot`) was ALREADY over `3,950 B`:** payload = `3,636 B` → `+336 B` worst-case = **`3,972 / 4,095 B`** (`+22 B` over `3,950`, leaving only `123 B` to hard truncation). Adding `vayu_fp_bio_ta=1 vayu_fp_f45=1` (`+31 B`) without cleanup would have pushed `i27-f46` to `4,003 / 4,095 B`.
2. **`mac13-f45` (`hkboot-macos-f45.slot`) carried an unmodeled `+192 B` `ufs_macos_*` prefix:** `pack_mac13_f45.py` assumed `+355 B` (`3,416 + 355 = 3,771`), whereas `loader.c:6069-6095` actually prepends **`460 B` typical / `565 B` worst-case** (`3,416 + 565 = 3,981 > 3,950`).

### 2.3 Verified 100%-Safe Redundant Token Cleanups (Zero Behavior Change)

Every cleanup below was verified directly against live `macbuild:~/hakios-build/vayu-shared/` and `build:/mnt/rb3/hakios-spill/mac-f12/tree/`:

| OS | Token Removed | Bytes Saved | Forensic Proof of 100% Safety |
|---|---|---:|---|
| `i27` & `mac13` | `vayu_wifi_bdf=1` | `16 B` | `vayu_wifi_start()` initializes `wifi_bdf = 1;` (`vayu_wifi.c:5125` i27 / `:5100` mac13) |
| `i27` & `mac13` | `vayu_wifi_wlan=1` | `17 B` | `vayu_wifi_start()` initializes `wifi_wlan = 1;` (`vayu_wifi.c:5126` i27 / `:5101` mac13) |
| `i27` & `mac13` | `vayu_wifi_recover=1` | `20 B` | `vayu_wifi_start()` sets `wifi_recover = 1;` (`vayu_wifi.c:5170` i27 / `:5138` mac13) |
| `i27` & `mac13` | `vayu_wifi_ce_stock=1` | `21 B` | `vayu_wifi_start()` sets `wifi_ce_stock = 1;` (`vayu_wifi.c:5172` i27 / `:5140` mac13) |
| `i27` only | `vayu_replay_local_mux=2` | `24 B` | `0` references in `vayu-shared`, `f43-work`, `i27-f45` `loader.efi`/`ramdisk`/`resident` |
| `i27` only | `vayu_replay_dcim_mirror=1` | `26 B` | `0` references in `vayu-shared`, `f43-work`, `i27-f45` `loader.efi`/`ramdisk`/`resident` |
| `mac13` only | `debug=0x8` | `10 B` | `loader.c:5967` unconditionally prepends `"debug=0x8 "` — literal duplicate in live line |

**Total Reclaimed:** **`-124 B`** on `i27` and **`-84 B`** on `mac13`.

### 2.4 Final `f45` vs `f46` Cmdline Budget Table (ALL 3 `f46` Daily Images Strictly `<= 3,950 / 4,095 B`!)

| Image / Variant | Payload Bytes | Words | Loader Prefix (Typ / Worst) | Live Typical | Live Worst | Safe `<= 3,950`? | Headroom to `4,095` | Delta vs `f45` |
|---|---:|---:|---:|---:|---:|---|---:|---|
| `i16-f45` (`triboot-f45-i16-daily-flash.img`) | `3,549` | `221` | `275 / 380` | `3,824` | `3,929` | **PASS** (`-21 B`) | `166 B` | baseline |
| **`i16-f46` Daily** *(Venus `=0` default)* | **`3,549`** | **`221`** | `275 / 380` | **`3,824`** | **`3,929`** | **PASS (`-21 B`)** | **`166 B`** | `+0 B` (RUCA `F46-01` parity uses existing `vayu_ruca_scoped=2`) |
| `i16-f46` Venus Probe *(opt-in RAM-probe)* | `3,579` | `223` | `275 / 380` | `3,854` | `3,959` | Typ PASS (`-96 B`), Worst `+9 B` | `136 B` | `+30 B` (`vayu_venus=1 vayu_venus_pwr=4`; `memprot=2` is default in `F45-03`) |
| `i27-f45` (`hkboot-ios27-f45-daily.slot`) | `3,636` | `185` | `231 / 336` | `3,867` | **`3,972`** | **WARN (`+22 B` over!)** | `123 B` | baseline |
| **`i27-f46` Daily** *(cleaned + Touch ID `F46-03`)* | **`3,543`** | **`181`** | `231 / 336` | **`3,774`** | **`3,879`** | **PASS (`-71 B`)** | **`216 B`** | `-124 B` cleanup + `+31 B` (`vayu_fp_bio_ta=1 vayu_fp_f45=1`) |
| `mac13-f45` (`hkboot-macos-f45.slot`) | `3,416` | `187` | `460 / 565` | `3,876` | **`3,981`** | **WARN (`+31 B` over!)** | `114 B` | baseline |
| **`mac13-f46` Daily** *(cleaned + Wi-Fi Persist `F46-04`)* | **`3,374`** | **`184`** | `460 / 565` | **`3,834`** | **`3,939`** | **PASS (`-11 B`)** | **`156 B`** | `-84 B` cleanup + `+42 B` (`vayu_modem_fw_wait=30 vayu_wifi_persist=1`) |
| `mac13-f46` Venus Probe *(opt-in RAM-probe)* | `3,404` | `186` | `460 / 565` | `3,864` | `3,969` | Typ PASS (`-86 B`), Worst `+19 B` | `126 B` | `+30 B` (`vayu_venus=1 vayu_venus_pwr=4`) |

---

## 3. Unified `f46` Opt-In Boot-Arg Matrix

Every new `f46` behavior is strictly opt-in (default `0` = legacy parity; explicit `<flag>=0` ALWAYS overrides umbrellas):

| Feature / Track | Boot-Arg(s) | Default | `i16-f46` Daily | `i27-f46` Daily | `mac13-f46` Daily | Instant Rollback |
|---|---|---:|---|---|---|---|
| **USB Stability** *(mandatory safety)* | `vayu_usb_stable=1` | `0` | **ON (`=1`)** | **ON (`=1`)** | **ON (`=1`)** | Mandatory safety invariant |
| **Strict Russian-Only RUCA (`F46-01`)** | `vayu_ruca_scoped=2` | `0` | **ON (`=2` STRICT)** | **ON (`=2` STRICT)** | n/a | Mode `2` required on both iOSes (Mode `1` FORBIDDEN) |
| **iOS 27 Net/Voice/Launchd (`F46-02`)** | `nbdroot_launchd_merge=1 vayu_cell27=1 vayu_i27_f43=1 vayu_cell27_data=1 vayu_cell27_outdoor=1` | `0` | n/a | **ON** *(already in cmdline)* | n/a | `vayu_cell27_outdoor=0` / `vayu_cell27_data=0` |
| **iOS 27 Full Touch ID (`F46-03`)** | `vayu_bio27=1 vayu_fp_bio_ta=1 vayu_fp_f45=1` | `0` | (`vayu_fp_bio_ta=1 vayu_fp_f45=1` already ON) | **ON (`+31 B`)** *(1-var rollout: first `vayu_fp_f45=1`, then `+vayu_fp_bio_ta=1`)* | n/a | `vayu_fp_bio_ta=0 vayu_fp_f45=0` |
| **macOS 13.4 Long-Run Wi-Fi/AWDL (`F46-04`)** | `vayu_wifi_persist=1 vayu_modem_fw_wait=30` | `0` | n/a | n/a | **ON (`+42 B`)** | `vayu_wifi_persist=0` |
| **SM8150 Venus VPU5 (`F45-03` / `F45-07`)** | `vayu_venus=1 vayu_venus_pwr=4` (`i16`/`mac13`), `vayu_venus27=2 vayu_venus_pwr=4 vayu_venus_nc=1 vayu_venus_hfi=1 vayu_venus_vt=2 vayu_venus_memprot=2` (`i27`) | `0` | **OFF (`=0` daily)**; ready for opt-in probe | **ON (`=2` LIVE)** | **OFF (`=0` daily)**; ready for opt-in probe | `vayu_venus=0` / `vayu_venus27=0` |
| **i16 Outdoor Isolation (`F45-10`)** | `vayu_en2_isolate=1 vayu_wifi_linkloss=1 vayu_cell_failover=1` | `0` | **ON** *(already in cmdline)* | (`vayu_wifi_linkloss=1` ON) | n/a | `vayu_en2_isolate=0` |
| **DualSense / Gamepad / Secrets** | *(FORBIDDEN)* | — | **ZERO** | **ZERO** | **ZERO** | Hard-rejected by `verify_f46_artifacts.py` |

---

## 4. Exact Step-by-Step Build, Pack, Verify, Probe & Flash Recipes (All 3 OSes)

### 4.1 OS #1: iOS 16.5 (`i16-f46` → `triboot-f46-i16-daily-flash.img` → `boot` / `sde49`)

1. **Kernel Build (`build` VM, XNU-8796):**
   - Tree: `build:/mnt/rb3/hakios-spill/i16-f12/tree`
   - Build wrapper: `build:/mnt/forge/vlad/hakios/w0/t1-spc-ssa/xnu-build.sh` (sources `xnu-env.sh`, sets `MACHINE_CONFIGS=BCM2837 KERNEL_CONFIGS=DEVELOPMENT ARCH_CONFIGS=ARM64`).
   - Output binary: `build:/mnt/rb3/hakios-spill/i16-f12/tree/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837` (note: final `config/Private.symbolset` step exits non-zero after `STRIP mach.development.bcm2837` has already succeeded — verify timestamp + `built kernel at ...` in log).
   - Mandatory QEMU smoke check before packing (`rb-k33/bin/vmbuild` or `i16-f12/smoke`).
2. **Userland Staging (`build`):**
   - Stage updated `i16` binaries into `/mnt/rb3/hakios-spill/f46-work/i16-ul-stage/` (from `f45-work/i16-ul-stage/bin/{apphangd,net_test,vayu_biod}` + any `f46` `i16` updates such as `F46-01` `libhakios.ruca.dylib` / `ruca_selftest` parity).
3. **Boot Image Packing (`build`):**
   - Base image: `/mnt/rb3/hakios-spill/f45-probe/triboot-f45-i16-daily-flash.img`
   - Packer libs: `/mnt/rb3/hakios-spill/pack_probe_verify.py` (`ppv.rebuild`) + `/mnt/rb3/hakios-spill/pack_ios_userland.py` (`piu.open_boot_image`, `HAKIOS_APFS_TOOLS=/mnt/forge/vlad/hakios/legacy/tools/apfs`)
   - Output: `/mnt/rb3/hakios-spill/f46-probe/triboot-f46-i16-daily-flash.img`
   - Verify:
     ```bash
     python3 /mnt/rb3/hakios-spill/pack_probe_verify.py verify /mnt/rb3/hakios-spill/f46-probe/triboot-f46-i16-daily-flash.img
     python3 verify_f46_artifacts.py --os i16 --strict-f46 /mnt/rb3/hakios-spill/f46-probe/triboot-f46-i16-daily-flash.img
     ```

### 4.2 OS #2: iOS 27 (`i27-f46` → `i27-f46-daily-probe.img` + `hkboot-ios27-f46-daily.slot` → `sda34@6275072`)

1. **Kernel Patching & Build (`macbuild`, XNU-12377 `arm64e`):**
   - Live tree: `macbuild:~/hakios-build/vayu-shared` (always snapshot changed files to `~/hakios-build/bak-f45-pre-f46/` first!).
   - Apply idempotent `f46` kernel patchers (with `--check` first!):
     - `F46-03` Touch ID `'P'`-group + `F45-01` safety: `python3 apply_f46_03_i27_touchid.py --apply --vayu-shared ~/hakios-build/vayu-shared`
     - `F46-02` optional `kern.vayu_wifi_sta` sysctl: `python3 apply_f46_02_i27_net_call.py --vayu-shared ~/hakios-build/vayu-shared`
     - Plus any remaining `f46` i27 kernel tracks once ready.
   - Exact build command on `macbuild`:
     ```bash
     DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer \
     KDKROOT=/Library/Developer/KDKs/KDK_26.5_25F71.kdk \
     DXB=~/hakios-build/scion-kernel/build/dxb-12377 \
     ~/hakios-build/vayu-shared/tools/vayu/build-mac.sh -j4 VAYU DEVELOPMENT
     ```
   - Output kernel: `macbuild:~/hakios-build/vayu-shared/BUILD/obj/DEVELOPMENT_ARM64_VAYU/mach.development.vayu`
2. **`arm64e` (`pac_ret=0, pac_call=0`) Userland Builds (`macbuild`, `iPhoneOS27.2.sdk`):**
   - `F46-01` RUCA (`libhakios.ruca.f46.i27.dylib`, `ruca_selftest.f46.i27`): `build_f46_01_ruca_i27.sh` (`pac_ret=0, pac_text=0`)
   - `F46-02` Net/Voice/Launchd (`net_test.f46.i27`, `ctshimd.f46.i27`, `apphangd.f46.i27`, `vayu_launchd_merge.f46.i27`): `build_f46_02_i27_net_call.sh` (`pac_ret=0, pac_call=0`)
   - `F46-03` Touch ID (`vayu_biod.f46.i27`, `libhakios.bio.f46.i27.dylib`, `passcoded.f46.i27`): `build_f46_03_i27_biod.sh` (`pac_ret=0`, 4 Touch ID entitlements verified)
   - Carry forward `f45-work/out/{libhakios-venus-vt.f45.dylib,vayu_screenrec.f45,venus_vt_ctl.f45}` (or any `f46` Venus updates).
   - Transfer kernel + userland bundle to `build:/mnt/rb3/hakios-spill/f46-work/i27-artifacts/`.
3. **Bootstrap HFSX Ramdisk + Resident + Boot Image + `HKBOOT01` Slot Packing (`build`):**
   - Base image: `/mnt/rb3/hakios-spill/f45-probe/i27-f45-daily-probe.img`
   - Reference packers: `/mnt/rb3/hakios-spill/f44-work/pack_i27_and_i16_f44.py` & `pack_i27_f44b.py` (uses `mkhfsx.py` from `/mnt/rb3/hakios-spill/i27t`, `pack_probe_verify.py`, `pack_ios_userland.py`).
   - **Important `i27` invariant:** Update **BOTH** `ramdisk` AND `resident` Bootstrap HFSX volumes (`14 MiB` each) identically so both RAM-boot and standalone slot-boot carry the exact same `/bin/*`, `/lib/*`, and `/xpc/launchd.plist`!
   - Apply cleaned `i27-f46` cmdline (`3,543 B`, `+336 = 3,879 <= 3,950 B`): remove the 6 redundant keys (`-124 B`) and add `vayu_fp_bio_ta=1 vayu_fp_f45=1` (`+31 B`).
   - Pack `HKBOOT01` slot:
     ```bash
     python3 /mnt/rb3/hakios-spill/f12-xnuloader29/mkboot_slot.py pack \
       -o /mnt/rb3/hakios-spill/f46-probe/hkboot-ios27-f46-daily.slot \
       --os ios27 --label "iOS 27 (f46 Daily)" --part-name ios27 \
       /mnt/rb3/hakios-spill/f46-probe/i27-f46-daily-probe.img
     python3 /mnt/rb3/hakios-spill/f12-xnuloader29/mkboot_slot.py verify \
       --part-name ios27 --max-payload-blocks 16383 \
       /mnt/rb3/hakios-spill/f46-probe/hkboot-ios27-f46-daily.slot
     python3 verify_f46_artifacts.py --os i27 --strict-f46 \
       /mnt/rb3/hakios-spill/f46-probe/i27-f46-daily-probe.img \
       /mnt/rb3/hakios-spill/f46-probe/hkboot-ios27-f46-daily.slot
     ```

### 4.3 OS #3: macOS 13.4 (`mac13-f46` → `mac13-f46-probe.img` + `hkboot-macos-f46.slot` → `sda35@3670016`)

1. **Kernel Patching & Build (`build` VM, XNU-8796):**
   - Tree: `build:/mnt/rb3/hakios-spill/mac-f12/tree`
   - Apply `F46-04` Wi-Fi/AWDL persistence patcher (`--check` first):
     ```bash
     python3 apply_f46_04_mac13_wifi_persist.py --kernel-tree /mnt/rb3/hakios-spill/mac-f12/tree
     ```
   - Build via `build:/mnt/forge/vlad/hakios/w0/t1-spc-ssa/xnu-build.sh` (`XNU_SRC=/mnt/rb3/hakios-spill/mac-f12/tree`), producing `BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837`.
   - Mandatory QEMU smoke check (`mac-f12/smoke`).
2. **Userland / Metal / Camera Artifacts (`build`):**
   - Carry forward `f45-work/mac13-f45-out/{HakiosMetal.bundle,init.f45,libbt_mac_kc.dylib,vayu-wifi-up}` + `f45-work/f45_04_mac13_camera/out/{HakiosCamera.plugin,mac13_cam_photo}` + harvested T5+T6 shader cache (`f45-probe/mac13-f45-shaders`) + any `f46` mac13 wallpaper/Aqua updates.
3. **APFS `resident` + Boot Image + `HKBOOT01` Slot Packing (`build`):**
   - Packer: clone `/mnt/rb3/hakios-spill/f45-work/pack_mac13_f45.py` → `pack_mac13_f46.py`:
     - Rebuilds `resident` (`md0`) APFS `Boot` volume via `mkapfs.py -z --plain fw` while preserving the exact `4 MiB` `apfs_isc` tail (`NXSB` magic checked).
     - Uses cleaned `mac13_f46_cmdline.txt` (`3,374 B`, `+460 = 3,834` typical / `+565 = 3,939 <= 3,950` worst-case): drops the 5 redundant keys (`-84 B`) and adds `vayu_modem_fw_wait=30 vayu_wifi_persist=1` (`+42 B`).
   - Verify strictly with `--max-payload-blocks 16382` (NEVER `16383`!):
     ```bash
     python3 /mnt/rb3/hakios-spill/f12-xnuloader29/mkboot_slot.py verify \
       --part-name macos --max-payload-blocks 16382 \
       /mnt/rb3/hakios-spill/f46-probe/hkboot-macos-f46.slot
     python3 verify_f46_artifacts.py --os mac13 --strict-f46 \
       /mnt/rb3/hakios-spill/f46-probe/mac13-f46-probe.img \
       /mnt/rb3/hakios-spill/f46-probe/hkboot-macos-f46.slot
     ```

---

## 5. Pre-Flight Manifest Gate, RAM-Probe Sequence & Verified Flash (`gunwest` → `11cc4e72`)

1. **Generate Master Pre-Flight SHA-256 Manifest (`build`):**
   ```bash
   python3 verify_f46_artifacts.py --strict-f46 \
     --write-manifest /mnt/rb3/hakios-spill/f46-probe/f46_release_manifest.json \
     /mnt/rb3/hakios-spill/f46-probe/triboot-f46-i16-daily-flash.img \
     /mnt/rb3/hakios-spill/f46-probe/hkboot-ios27-f46-daily.slot \
     /mnt/rb3/hakios-spill/f46-probe/hkboot-macos-f46.slot
   ```
2. **Transfer & Re-Verify Manifest on `gunwest` (`/home/gun/vayu-claude/part4/f46-probe/`):**
   ```bash
   python3 verify_f46_artifacts.py --strict-f46 \
     --verify-manifest /home/gun/vayu-claude/part4/f46-probe/f46_release_manifest.json \
     --manifest-dir /home/gun/vayu-claude/part4/f46-probe
   ```
3. **Mandatory RAM-Probe ALL 3 OSes (Zero Flash Writes!):**
   - `probe_i16_f46.py` (based on `gunwest:/home/gun/vayu-claude/part4/f45-probe/probe_i16_f45.py`): verify Lock Screen, `vayu_fp_f45=1` zero-phantom air, `ruca_selftest` `10/10 PASS`, `vayu_en2_isolate=1`, USB `0` rewinds.
   - `probe_i27_f46.py` (based on `probe_i27_f45.py`): verify `ruca_selftest.f46.i27` `10/10 PASS` (`qr.nspk.ru` ALLOW + `google.com`/`telegram.org`/`apple.com` REJECT), `net_test`/`ctshimd`/`apphangd` running via `launchd` (`0` MachService conflicts), `vayu_biod` + `/dev/vayu-fp` `'P'`-group `VAYU_FP_IOC_BIO_INFO` + zero-phantom air, Venus VPU5 LIVE.
   - `probe_mac13_f46.py` (based on `probe_mac13_f45.py`): verify `vayu_wifi_persist=1` + `vayu_modem_fw_wait=30` (`en0` & `awdl0` attached + surviving past `3600 s`), `0` Keychain modals, `0` `bluetoothd` heartbeat crashes, 3× cameras + CMIO DAL.
4. **Verified Flash (`flash_f46_verified.py`, ONLY after explicit Vlad approval + 3/3 RAM-probe PASS):**
   - Cloned from `gunwest:/home/gun/vayu-claude/part4/f45-probe/flash_f45_verified.py`, calling `verify_f46_artifacts.py --verify-manifest f46_release_manifest.json` as Step 0.
   - Checks battery voltage `>= 3.55 V`, dims TWRP backlight (`0`), captures fresh verified backups of `boot` (`128 MiB`), `sda34@6275072` (`64 MiB`), and `sda35@3670016` (`16,383 × 4K`) into `backups/pre-f46-flash/`, verifies `sda35@3686399` SHA-256 starts with `dc7795f38b48f1e6` BEFORE and matches byte-for-byte AFTER, and verifies exact SHA-256 readback on all 3 written partitions.

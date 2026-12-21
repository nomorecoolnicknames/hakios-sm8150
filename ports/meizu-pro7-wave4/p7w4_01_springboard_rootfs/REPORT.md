# P7W4-01 Report: Meizu PRO 7 Full Bootable iOS 16.5 SpringBoard `xnusys` Rootfs Builder & Safe Deployer

**Target:** Meizu PRO 7 Standard (`M1792L` / `pro7s`, MediaTek `MT6757CD` Helio P25, 8× Cortex-A53 **ARMv8.0-A**, 4 GB LPDDR4X RAM, 64 GB eMMC 5.1, `1080×1920` MIPI DSI0 Command-Mode AMOLED + `240×536` DSI1 Rear AMOLED).  
**Upstream Reference:** `remotes/upstream/mtk:docs/x6826b-emmc.md` & `remotes/upstream/mtk:userland/build.sh`.

---

## 1. Deliverables

All deliverables live strictly inside [`/home/vlad/brawl2/meizu-pro7-wave4/p7w4_01_springboard_rootfs/`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_01_springboard_rootfs):

| File | Purpose |
| --- | --- |
| [`build_pro7_springboard_rootfs.py`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_01_springboard_rootfs/build_pro7_springboard_rootfs.py) | Pure Python 3 stdlib reproducible builder (`--mode overlay` → `pro7_xnusys_overlay.apfs`, `--mode full` → `pro7_xnusys_full.apfs`). Merges iOS 16.5 (`20F66`) rootfs + Cryptexes + `dyld_shared_cache_arm64*` + `stage0` + Wave-1/2/3/4 overlays + Midgard v5 `libOSMesa.8.dylib` & `HakiosMetal` (`/usr/lib/redwood/*`), audits every added/overlaid Mach-O binary via MZ12's ARMv8.0-A scanner (`HARD FAIL` on any trapping ARMv8.1+ instruction), enforces strict hygiene (`0` secrets, `0` vendor blobs, `0` `._*`/`.DS_Store`, `0` `DYLD_INSERT_LIBRARIES`, `0` unrelated peripheral identifiers), emits `/private/var/db/com.apple.xpc.launchd/disabled.plist` + `disabled.501.plist` (49 hogs disabled, 67 daily-driver services forced enabled), `/redwood/etc/inject.conf` (`kern.exec_inject`), APFS container via `mkapfs.py`, `pro7_springboard_manifest.json`, and `pro7_emmc_layout.txt`. |
| [`pro7_xnusys_deploy.py`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_01_springboard_rootfs/pro7_xnusys_deploy.py) | Safe host-side TWRP/`adb` deployer for `gunwest` with mandatory `-s`/`--serial`, hard-blocks `11cc4e72` / `882HADTQW3E3C` / `0123456789ABCDEF`, supports `--mode dry-run` and `--mode userdata-file` (pushes `/data/hakios/pro7_xnusys.apfs` with **ZERO** GPT/partition-table edits, `/data` free-space preflight, atomic staging `.tmp` → SHA-256 readback → `mv` + `sync` → final SHA-256 readback), and hard-refuses any `fastboot flash` or write to `boot`/`lk`/`preloader`/`nvram`/`tee1`/`tee2`/`proinfo`/`/dev/block/*`. |
| [`test_p7w4_01_sb_rootfs.py`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_01_springboard_rootfs/test_p7w4_01_sb_rootfs.py) | 16-test `unittest` suite covering ARMv8.0-A trap rejection, safe HINT gating, hygiene gates (secrets, vendor blobs, AppleDouble, `DYLD_INSERT_LIBRARIES`, forbidden peripheral terms), `disabled*.plist` (49/67) & `inject.conf` (13 rules), `osmesa_ext=1`, real `mkapfs.py` NXSB builds (overlay + full synthetic iOS 16.5 rootfs + `vayu` APFS inspection), serial guards, flash/partition refusal, and mocked TWRP deploy + SHA-256 readback/rollback. |
| [`REPORT.md`](file:///home/vlad/brawl2/meizu-pro7-wave4/p7w4_01_springboard_rootfs/REPORT.md) | This inventory, deployment runbook, and verification report. |

---

## 2. Real iOS 16.5 Rootfs & Artifact Inventory on `build` VM (Read-Only Inspection)

Inspected via `~/.claude/skills/hakios/hk sh` (read-only; zero mutations to live trees). Disk headroom at inspection: `/mnt/forge` `21G` free, `/mnt/rb3` `61G` free.

### 2.1 iOS 16.5 (`20F66`, `iPhone10,3`/`iPhone10,6` plain `arm64`) Base Sources

| Artifact | Path on `build` VM | Size | Details |
| --- | --- | --- | --- |
| Stock IPSW | `/mnt/forge/vlad/hakios/ipsw/iPhone10,3,iPhone10,6_16.5_20F66_Restore.ipsw` | `6,165,698,198 B` (`5.74 GiB`) | Full Apple restore IPSW (plain `arm64`, non-`arm64e`) |
| Extracted Rootfs Tree | `/mnt/forge/vlad/hakios/legacy/sysimage/rootfs` | `3.0 GiB` | Ready for hardlink staging (`os.link`, 0 copy overhead on same FS); also mirrored under `/mnt/forge/vlad/hakios/rb/flash/sysimage/rootfs` |
| OS Cryptex Tree | `/mnt/forge/vlad/hakios/legacy/sysimage/cryptex` | `26 MiB` | Grafted into `/System/Cryptexes/OS` (`cryptex-os.dmg` = `2.6 GiB` also present) |
| App Cryptex Tree | `/mnt/forge/vlad/hakios/legacy/sysimage/cryptex-app` | `11 MiB` | Grafted into `/System/Cryptexes/App` (`cryptex-app.dmg` = `10 MiB` also present) |
| `dyld` Shared Cache | `/mnt/forge/vlad/hakios/legacy/sysimage/20F66__iPhone10,3_6` | `2.6 GiB` | `dyld_shared_cache_arm64` + 42 subcaches (`.01`–`.42.dyldlinkedit`) |
| HakiOS System Manifest | `/mnt/forge/vlad/hakios/legacy/sysimage/system.manifest` | `5.8 MiB` | Ownership/mode/symlink manifest accepted by `mkapfs.py` |
| Pre-built `vayu` `system.apfs` | `/mnt/forge/vlad/hakios/vayu-dev/userland/system.apfs` | `2,517,295,104 B` (`2.34 GiB`) | Verified `NXSB` container: `614,574 × 4096 B` blocks, 1 volume `System` (`45,287` files, `18,126` dirs, `672` symlinks, `0` bad checksums via `apfs.py info`) |
| Legacy `system.apfs` | `/mnt/forge/vlad/hakios/legacy/userland/system.apfs` | `2,511,757,312 B` (`2.34 GiB`) | Earlier reference container |
| `stage0` / `init` | `/mnt/forge/vlad/hakios/vayu-dev/userland/obj/stage0` (`34,584 B`) & `init` (`68,816 B`) | `34 KiB` / `68 KiB` | `stage0` replaces `/sbin/launchd` (Apple's kept at `/sbin/launchd.ios`) |
| `mkapfs.py` & `apfs.py` | `/mnt/forge/vlad/hakios/vayu-dev/tools/apfs/{mkapfs.py,apfs.py}` | `44,169 B` / `43 KiB` | Deterministic zlib APFS container builder & read-only inspector |

### 2.2 PRO 7 Wave-1/2/3/4 Overlays & Graphics Libraries on `build` VM

| Artifact | Path on `build` VM | Size | MZ12 ARMv8.0-A Audit |
| --- | --- | --- | --- |
| Panfrost Midgard v5 `libOSMesa.8.dylib` | `/mnt/rb3/hakios-spill/meizu-pro7-v4-artifacts/panfrost-midgard-v5/libOSMesa.8.dylib` | `11,706,376 B` (`3,103,187 B` gz9) | **`traps=0, hints=0, ok=True`** (`5,076,076 B` exec) |
| `HakiosMetal` (iOS 16.5 `arm64`) | `/mnt/rb3/hakios-spill/f38-work/HakiosMetal.i16.f38` | `8,771,232 B` | **`traps=0, hints=0, ok=True`** (`2,657,368 B` exec) |
| PRO 7 v4 Overlay Stage | `/mnt/rb3/hakios-spill/meizu-pro7-v4-artifacts/pro7_bundle_v4/stage/` | 7 bins + 2 dylibs + 8 LaunchDaemons | **`traps=0, hints=0, ok=True`** across all binaries |
| `vayu` `stage0` & `init` | `/mnt/forge/vlad/hakios/vayu-dev/userland/obj/{stage0,init}` | `34,584 B` / `68,816 B` | **`traps=0, hints=0, ok=True`** |
| iOS 16.5 `launchd`, `SpringBoard`, `backboardd`, `mediaremoted` | `/mnt/forge/vlad/hakios/legacy/sysimage/rootfs/...` | `513K` / `110K` / `1.1M` / `1.6M` | **`traps=0, hints=0, ok=True`** (all 4 confirmed plain ARMv8.0-A clean!) |

> **Heads-up (kernel observation, outside rootfs scope):** Probing `/mnt/rb3/hakios-spill/meizu-pro7-v4-artifacts/mach.development.pro7s` (`19,542,680 B`) reported `1` `FEAT_LSE` match and `160` safe HINTs in its `__TEXT` section; the kernel team should verify whether that single word is runtime-guarded or literal data before booting on Cortex-A53. All userland binaries audited (`16/16` in dry-run + `HakiosMetal.i16.f38` + stock iOS 16.5 core daemons) have **`0` traps and `0` hints**.

---

## 3. Upstream MediaTek Alignment (`x6826b-emmc.md`) & SpringBoard Readiness

1. **4 GB RAM Survival via `emmc_root=1` (`rd=md0`):**
   - Loading a 2.4–2.5 GB `system.apfs` into `md0` DRAM wires `162,878` pages (`2.5 GB`), leaving 10–26 MB free and triggering jetsam kills on SpringBoard.
   - Passing `rd=md0 emmc_root=1 meizu_emmc_ro=1 meizu_emmc_cow_mb=64` keeps `libignition`'s ramdisk path (`rd=md0` skips sealed-root preboot panic) while serving `xnusys` on-demand via MSDC0 PIO (`/dev/emmc0`), wiring only `~89 MB` (`5,699` pages) and leaving `~2.5 GB` available.
2. **32 MiB `boot` Partition Survival via `osmesa_ext=1`:**
   - Installs Panfrost Midgard v5 `libOSMesa.8.dylib` (`11.7 MB` raw) and `HakiosMetal` (`8.8 MB` raw) at `/usr/lib/redwood/` inside `xnusys`, with symlinks at `/redwood/lib/libOSMesa.8.dylib` and `/redwood/lib/HakiosMetal` (also restored at runtime by `/redwood/etc/rc.pro7`).
3. **MediaRemote CPU Spin Fix + A53-Calm `disabled.plist` & `disabled.501.plist`:**
   - Written to `/private/var/db/com.apple.xpc.launchd/disabled.plist` + `disabled.501.plist` and mirrored under `/redwood/etc/` for `/redwood/etc/rc.pro7` restoration onto volatile `/private/var` tmpfs.
   - **49** A53 background CPU hogs explicitly `<true/>` (disabled).
   - **67** daily-driver services (incl. `com.apple.SpringBoard`, `com.apple.backboardd`, `com.apple.mediaserverd`, `com.apple.mediaremoted`, `com.apple.bluetoothd`, `com.apple.sharingd`, `com.apple.rapportd`, `com.apple.sapd`, `com.meizu.rear-iosd`, `com.meizu.sweetd`) explicitly `<false/>` (forced enabled), preventing the upstream MediaRemote XPC spin (`220%` → `0.8%` SpringBoard CPU).
4. **`/redwood/etc/inject.conf` (`sysctl kern.exec_inject`, 13 rules):**
   - Includes all 11 core/PRO 7 rules (`libhakios.dylib`, `libhakios.gl.dylib`, `libhakios.sb.dylib`, `libhakios.media.dylib`, `libhakios.fairplay.dylib`, `libhakios.store.dylib`, `libhakios.bio.dylib`, `libhakios.app.dylib`, `libhakios.ruca.dylib` under `vayu_ruca_scoped=2`, `libmeizu_rear_inject.dylib`, `libpro7_a53_boost.dylib`) PLUS Wave-4 `libpro7_sb_bridge.dylib` (`SpringBoard backboardd`) and `libpro7_vcodec_vt.dylib` (`mediaserverd SpringBoard MobileSafari`). Zero `DYLD_INSERT_LIBRARIES` anywhere.

---

## 4. Exact End-to-End Build & Safe Deployment Steps (Real SpringBoard on PRO 7)

### Step 1 — Build Full `pro7_xnusys_full.apfs` on `build` VM
Run in a temporary build directory on `/mnt/rb3/hakios-spill` (needs ~3 GiB free; `/mnt/rb3` has `61 GiB` free):

```bash
PYTHONDONTWRITEBYTECODE=1 python3 build_pro7_springboard_rootfs.py \
  --mode full \
  --output-dir /mnt/rb3/hakios-spill/pro7_sb_out \
  --ios-rootfs /mnt/forge/vlad/hakios/legacy/sysimage/rootfs \
  --cryptex-os /mnt/forge/vlad/hakios/legacy/sysimage/cryptex \
  --cryptex-app /mnt/forge/vlad/hakios/legacy/sysimage/cryptex-app \
  --dyld-cache-dir /mnt/forge/vlad/hakios/legacy/sysimage/20F66__iPhone10,3_6 \
  --system-manifest /mnt/forge/vlad/hakios/legacy/sysimage/system.manifest \
  --stage0 /mnt/forge/vlad/hakios/vayu-dev/userland/obj/stage0 \
  --vayu-apfs /mnt/forge/vlad/hakios/vayu-dev/userland/system.apfs \
  --overlay-dir /mnt/rb3/hakios-spill/meizu-pro7-v4-artifacts/pro7_bundle_v4/stage \
  --osmesa /mnt/rb3/hakios-spill/meizu-pro7-v4-artifacts/panfrost-midgard-v5/libOSMesa.8.dylib \
  --metal /mnt/rb3/hakios-spill/f38-work/HakiosMetal.i16.f38 \
  --mkapfs /mnt/forge/vlad/hakios/vayu-dev/tools/apfs/mkapfs.py
```

Outputs:
- `pro7_xnusys_full.apfs` (~2.5 GiB valid `NXSB` APFS container, volume `System`)
- `pro7_springboard_manifest.json` (SHA-256, NXSB metadata, every audited Mach-O, `disabled.plist` & `inject.conf` summaries)
- `pro7_emmc_layout.txt` (exact eMMC layout & Stage-3/4/5 boot-arg presets)

### Step 2 — Safe Zero-Repartition Deploy on `gunwest` (TWRP or Rooted Android)
1. Always dry-run first with the explicit PRO 7 serial (never `11cc4e72` / `882HADTQW3E3C` / `0123456789ABCDEF`):
   ```bash
   python3 pro7_xnusys_deploy.py \
     -s <PRO7_SERIAL> \
     --mode dry-run \
     --image pro7_xnusys_full.apfs \
     --companion pro7_springboard_manifest.json
   ```
2. Push to `/data/hakios/pro7_xnusys.apfs` with ZERO GPT/partition-table edits and mandatory double SHA-256 readback:
   ```bash
   python3 pro7_xnusys_deploy.py \
     -s <PRO7_SERIAL> \
     --mode userdata-file \
     --image pro7_xnusys_full.apfs \
     --companion pro7_springboard_manifest.json \
     --companion pro7_emmc_layout.txt
   ```

### Step 3 — Boot Real SpringBoard (RAM-Only `fastboot boot` First!)
Never flash `boot` before a clean RAM probe + fresh backup of stock `boot`. Progress strictly one variable per run:
- **Stage 3 (OSMesa + SpringBoard on 1080×1920 AMOLED):**  
  `serial=3 -v cpus=8 vtimer_intid=27 meizu_soc=6757 rd=md0 emmc_root=1 meizu_emmc_ro=1 meizu_emmc_cow_mb=64 meizu_usb=1 meizu_fb=1 meizu_fb_flip=1 fb_w=1080 fb_h=1920 fbscale=2 fbfit=3 gl=1 osmesa_ext=1 jetsam_mem_mb=4096 vayu_ruca_scoped=2 sweetd=1 meizu_mali=0 meizu_audio=0 meizu_rear_amoled=0`
- **Stage 4 (+ Mali-T880 MP2 Panfrost Metal Bridge with sync fences):**  
  adds `meizu_mali=1 meizu_mali_sync=1 gpu=1 metal=1 camtl=1 rwm_async=0 rwm_finish=1`
- **Stage 5 (+ Touch, Safe CS43130 Audio, CONNSYS BT/Wi-Fi, Rear AMOLED):**  
  adds `meizu_backlight=1 meizu_touch=1 meizu_keys=1 meizu_batt=1 meizu_audio=1 meizu_hifi_dac=1 meizu_connsys_bt=2 meizu_connsys_wifi=2 meizu_rear_amoled=1 meizu_cam=0 meizu_ccci=0`

---

## 5. Verification Results

| Check | Environment | Result |
| --- | --- | --- |
| `PYTHONDONTWRITEBYTECODE=1 python3 test_p7w4_01_sb_rootfs.py` | Local (`vlad-work`) | **16 / 16 PASS** (`0.516s`) |
| `PYTHONDONTWRITEBYTECODE=1 python3 test_p7w4_01_sb_rootfs.py` | `build` VM (`mktemp -d /mnt/rb3/hakios-spill/p7w4_01.XXXXXX` + `trap rm -rf EXIT`) | **16 / 16 PASS** (`1.412s`) |
| Dry-run audit vs `/mnt/rb3/hakios-spill/meizu-pro7-v4-artifacts/` + `pro7_bundle_v4/stage` + Midgard v5 `libOSMesa.8.dylib` + `vayu` `stage0` + `vayu` `system.apfs` | `build` VM | **PASS**: `16` Mach-O binaries audited, **`traps=0, safe_hints=0`**, `0` hygiene violations, `disabled=49`, `protected=67`, `inject_rules=13`, `vayu` `system.apfs` `NXSB` verified (`614,574` blocks) |
| Real `mkapfs.py -z` overlay pack (`pro7_xnusys_overlay.apfs`) with real Midgard v5 `libOSMesa.8.dylib` (`11.7 MB`) + v4 stage | `build` VM | **PASS**: `11` Mach-O binaries audited (`traps=0, hints=0`), valid `NXSB` APFS container (`4,898,816 B`, SHA-256 `8b59851331a79743d19b66e5621b3351e7fbd4747deb170146b351580c034147`) |
| `pro7_xnusys_deploy.py -s PRO7DRYRUN01 --mode dry-run` against real packed `pro7_xnusys_overlay.apfs` | `build` VM | **PASS**: validated `NXSB` magic, SHA-256, planned 8 safe `adb` steps, executed `0` commands |
| Hygiene check (`__pycache__`, `*.pyc`, `._*`, secrets, forbidden peripheral terms) | Local deliverable dir | **CLEAN** (`0` violations, `0` binaries) |

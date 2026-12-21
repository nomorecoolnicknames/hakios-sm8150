# F44-08 — macOS 13.4 Packer (`pack_mac13_f44.py`), Cmdline & Shader Cache Harvester

**Deliverables directory:** `/home/vlad/brawl2/f44-work/f44_08_mac13_pack_and_harvest/`  
**Mode:** Local deliverable implementation + read-only verification against `build` (`pack_mac13_f43.py`, `pack_f24_all.py`, `pack_ios_userland.py`, `mkboot_slot.py`, `mac-f12/tree`, `f10-mac/ul/userland`). Zero live-tree edits on `build`, zero Codex, zero secrets.

---

## 1. Deliverables

| File | Purpose |
|---|---|
| [`pack_mac13_f44.py`](file:///home/vlad/brawl2/f44-work/f44_08_mac13_pack_and_harvest/pack_mac13_f44.py) | Rebuilds `resident` (`md0`) APFS with `mkapfs.py -z --plain fw`, preserves 4 MiB `apfs_isc` tail (`NXSB`), validates/writes `mac13_f44_cmdline.txt`, packs `.img` & `.slot`, verifies via `pack_probe_verify.py verify` + `mkboot_slot.py verify --part-name macos --max-payload-blocks 16382`. |
| [`mac13_f44_cmdline.txt`](file:///home/vlad/brawl2/f44-work/f44_08_mac13_pack_and_harvest/mac13_f44_cmdline.txt) | Clean, deduplicated macOS 13.4 (`f44`) boot-arg line (`3,526 B`, `+355 = 3,881 / 4,095`, `69 B` below `3,950 B` safety cap, `191` unique tokens). |
| [`harvest_mac13_f44_cache.py`](file:///home/vlad/brawl2/f44-work/f44_08_mac13_pack_and_harvest/harvest_mac13_f44_cache.py) | Pulls live `.stage`/`.kernel` shaders from `mac13-f44` via `eyes.sweet()` (port 5143), double-checks `sweetd` remote `sha256` vs local SHA-256, non-empty size, and `HMCS`/`HMCK` magic, saving into a clean `--shader-cache-dir` directory. |
| [`test_f44_08_pack.py`](file:///home/vlad/brawl2/f44-work/f44_08_mac13_pack_and_harvest/test_f44_08_pack.py) | Automated `unittest` suite (`15/15 PASS` under `python3 -W error`). |

---

## 2. Key Technical Details & Verified Fixes

### 2.1 Slot Bound Off-by-One Fix (`16382`, NOT `16383`)
- Verified from `f12-xnuloader29/hkboot.h:49-50` & `mkboot_slot.py:261`:
  - `HKBOOT_SLOT_MACOS_LBA = 3670016` (1 header block)
  - `HKBOOT_SLOT_MACOS_MAX_PAYLOAD_BLOCKS = 16382` (`LBA 3670017..3686398`)
  - `HKLAYOUT_LBA = 3686399` (`3670016 + 1 + 16382`)
- `pack_mac13_f43.py` erroneously passed `--max-payload-blocks 16383`, which would allow a 16,383-block payload to overwrite `HKLAYOUT` at `sda35@3686399`.
- `pack_mac13_f44.py` enforces `--max-payload-blocks 16382` in `mkboot_slot_verify_cmd()` AND validates exact 4 KiB alignment, payload count, and `last_lba < 3686399` in `validate_slot_bounds()`.

### 2.2 `resident` (`md0`) APFS Repack (`mkapfs.py -z --plain fw`) & Exact Mount Mapping
Verified against live `mac13-f43-probe.img`'s `resident` APFS (`Boot` volume `16,297,984 B` + `4,194,304 B` `apfs_isc` tail) and `f10-mac/ul/userland/src/macos_root.h:417,698`:
- `macos_root.h:698` binds `/System/Volumes/Preboot/redwood` -> `/redwood` after `kern.hakios_switch_root`.
- `hakios.image.c` `ram_file("fw", name)` reads `/fw/<name>` from `resident` (`md0`), and `mkapfs.py -z --plain fw` keeps `fw/` raw/uncompressed while compressing Mach-O bundles (`HakiosMetal.bundle` `8.41 MiB -> ~1.64 MiB`) using in-kernel zlib DECMPFS (`apfs_lib.c`).
- Staged overlay inside `resident`:
  - `redwood/lib/HakiosMetal.bundle/` (`0o755` Mach-O, `0o644` plist) — matches `macos_gpu_plugin=../../../redwood/lib/HakiosMetal`
  - `redwood/bin/sweetd`, `redwood/bin/mac13_cam_photo`, `redwood/bin/vayu-wifi-up` (`0o755`)
  - `fw/camera-imx582.tab`, `fw/camera-s5k3t2.tab`, `fw/camera-ov8856.tab` (`0o644`, kept uncompressed by `--plain fw`; auto-extracted from `triboot-f43b-i16-daily-flash.img` if absent in `--fw-dir`)
  - `redwood/share/HakiosCamera.plugin/` (CMIO DAL bundle)
  - `redwood/share/macos-jobs/com.hakios.{sweetd,wifi-native}.plist` AND `share/macos-jobs/{sweetd,wifi}/LaunchDaemons/com.hakios.{sweetd,wifi-native}.plist` (`0o644`, covers both post-switch-root `/redwood/share/macos-jobs` and pre-switch-root `in_image("/share/macos-jobs/<subsys>/LaunchDaemons")`)
  - Optional `redwood/share/hakios-metal-cache/*.{stage,kernel}` (`0o644`, `HMCS`/`HMCK` validated, optional `--expected-cache-build` guard)
  - Optional `redwood/etc/sweetd.token` (`0o600`, only via explicit host `--sweetd-token-file`; never in git)
- Exact `4,194,304 B` `apfs_isc` tail is validated (`len == 4 MiB` and `tail[32:36] == b"NXSB"`) before re-attachment.

### 2.3 `mac13_f44_cmdline.txt` Audit & Budget
- **Length:** `3,526 B` (`+355 B` loader prefix = **`3,881 / 4,095 B`**, **`69 B` below the `3,950 B` cap**), `191` unique tokens, `0` duplicates.
- **Added / updated:**
  - `macos_gpu_plugin=../../../redwood/lib/HakiosMetal`, `macos_fb_fetch_null=1`, `vayu_sdp_below=10`, `vayu_bt_hb_fix=1`, `vayu_battery_health=1`, `macos_thermal=1`, `macos_pwr_btn=1`, `macos_hid_rot=90` (replaces `270`), `macos_hidpi=1`, `vayu_mac_trackpad_pinch_keys=1`, `macos_btn_chords=1`, `vayu_wled_level=1600`, `vayu_cam_pins=1`, `vayu_cam_uw_pin=1`, `sweetd=1`, `vayu_mac_airdrop=1`, `vayu_ir=1`
  - Carried all 7 F43 camera/torch/CMIO flags (`torch=3`, `vayu_torch_fix=1`, `vayu_camera=6`, `vayu_camera_xnu_tlmm=1`, `vayu_cam_uw=1`, `vayu_cam_idle_fix=1`, `vayu_mac_cmio=1`)
  - Appended `SecurityAgent,iconservicesagent` to `macos_metal_clients=`
- **Removed:**
  - `vayu_audio_dvc=52`, `vayu_audio_ear_dvc=46`, and companion `vayu_audio_dvc_max=52` (verified in `mac-f12/tree/bsd/dev/vayu_audio.c:6890-6922`: keeping `vayu_audio_dvc_max=52` would clamp `dvc_index` back to `52` instead of allowing `macos_audio_full=1`'s balanced `55/52`!)
  - 5 dead/unused args verified `0` hits across `mac-f12/tree`, `f12-xnuloader29`, and `f10-mac/ul/userland`: `cpu_suspend=2`, `macos_audio_diag=1`, `macos_audio_test=1`, `macos_audio_login=1`, `macos_task_policy_diag=1` (keeps `vayu_mac_f42=1`, verified active at `bsd/vfs/vfs_attrlist.c:4286`).

### 2.4 Live Shader Cache Harvest Workflow (`harvest_mac13_f44_cache.py`)
1. Boot `mac13-f44` (pass 1, with `sweetd=1`) to live Aqua desktop so `WindowServer` / clients compile shaders into `/private/var/db/hakios-metal-cache` (or fallback `/private/var/tmp/hakios-metal-cache`).
2. Pull & verify on `gunwest` / host:
   ```bash
   python3 harvest_mac13_f44_cache.py -o /tmp/mac13_f44_shaders --manifest /tmp/mac13_f44_shaders_manifest.json
   ```
   - Uses `eyes.sweet()` (`ls`, `sha256`, `cat`), prefers `/private/var/db/hakios-metal-cache` on basename collisions, validates remote `sha256` == local `hashlib.sha256`, non-empty size, and `HMCS`/`HMCK` headers, writes atomically (`0o644`).
3. Re-pack pass 2 on `build` with harvested shaders baked into `resident`:
   ```bash
   python3 pack_mac13_f44.py --shader-cache-dir /tmp/mac13_f44_shaders --expected-cache-build <24-hex-key>
   ```

---

## 3. Verification Results

Command:
```bash
cd /home/vlad/brawl2/f44-work/f44_08_mac13_pack_and_harvest
python3 -W error -m py_compile pack_mac13_f44.py harvest_mac13_f44_cache.py test_f44_08_pack.py
python3 -W error test_f44_08_pack.py
```

Result: **`15/15 PASS`** (`0` warnings, `0` errors, `0.019 s`).

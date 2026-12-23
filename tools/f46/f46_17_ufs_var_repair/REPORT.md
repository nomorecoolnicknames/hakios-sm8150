# F46-17: iOS 16.5 `/dev/ufs_var` HFSX Corruption (`Invalid record count (4, 368)`, exit 8) — Forensic Report & Safe Backup-First Repair

- **Date:** 2026-12-23
- **Target Device:** POCO X3 Pro (`vayu`, SM8150, `11cc4e72`) — Tri-Boot (iOS 16.5 + iOS 27 + macOS 13.4)
- **Constraints Honored:** 100% read-only against live trees, zero phone/ADB/fastboot actions, zero Codex/subagent calls, zero DualSense/gamepad code, zero secrets.

---

## 1. Exact Verified UFS Geometry (`11cc4e72`, `/dev/block/sda`, 4096-byte LBA)

Cross-verified across:
- Live GPT dump (`gunwest:/home/gun/vayu-claude/part4/run-20261208/after-verify.log`)
- Live kernel boot-args (`gunwest:/home/gun/vayu-claude/part4/f46-probe/i16-f45-coldboot/i16_f45_coldboot_5140.log:4118`)
- Kernel/userland sources (`build:/mnt/rb3/hakios-spill/i16-f12/tree/bsd/dev/hakios.ufs.c`, `bsd/sys/hakios.ufs_area.h`, `ul/userland/src/var_store.c`)
- Tri-Boot flash verifier (`gunwest:/home/gun/vayu-claude/part4/f45-probe/flash_f45_verified.py`)

### 1.1 UFS LUN 0 (`/dev/block/sda`) Partition Map

| Part # | Name | Device | Start LBA (`sda`) | End LBA (`sda`, incl.) | Blocks (4 KiB) | Size |
|---:|---|---|---:|---:|---:|---:|
| 32 | `userdata` | `/dev/block/sda32` | `2,851,328` | `41,191,167` | `38,339,840` | `146.25 GiB` |
| 35 | `macos` | `/dev/block/sda35` | `41,191,168` | `49,579,775` | `8,388,608` | `32.00 GiB` |
| 34 | `ios27` | `/dev/block/sda34` | `49,579,776` | `55,871,231` | `6,291,456` | `24.00 GiB` |
| **33** | **`darwin`** | **`/dev/block/sda33`** | **`55,871,232`** (`0x03548700`) | **`62,162,938`** (`0x03b487fa`) | **`6,291,707`** (`0x006000fb`) | **`24.00 GiB`** |

### 1.2 Internal Layout of `darwin` (`/dev/block/sda33`)

| Region | `sda33` Rel LBA Range | Block Count | Absolute `sda` LBA Range | Size | Purpose / Write Policy |
|---|---|---:|---|---:|---|
| `root` (APFS iOS 16.5) | `0 .. 1,374,207` | `1,374,208` | `55,871,232 .. 57,245,439` | `5.24 GiB` | Read-only (`< ufs_write_first`) |
| `oscryptex` | `1,374,208 .. 2,039,807` | `665,600` | `57,245,440 .. 57,911,039` | `2.54 GiB` | Read-only (`< ufs_write_first`) |
| `appcryptex` | `2,039,808 .. 2,042,367` | `2,560` | `57,911,040 .. 57,913,599` | `10 MiB` | Read-only (`< ufs_write_first`) |
| `darwin HKLAYOUT` | `2,097,151` (`0x1fffff`) | `1` | `57,968,383` | `4 KiB` | Read-only layout block (`HKLAYOUT`) |
| `var_store` slot 0 | `2,097,152 .. 2,621,439` (`0x200000`) | `524,288` | `57,968,384 .. 58,492,671` | `2.00 GiB` | Zeroed (aborted old save) |
| `var_store` slot 1 | `2,621,440 .. 3,145,727` (`0x280000`) | `524,288` | `58,492,672 .. 59,016,959` | `2.00 GiB` | Gen 68 snapshot (`361 MB`, fallback safety net) |
| **`/dev/ufs_var` (HFSX `Data`)** | **`3,145,728 .. 6,258,936`** (`0x300000 .. 0x5f80f8`) | **`3,113,209`** (`0x2f80f9`) | **`59,016,960 .. 62,130,168`** | **`12,751,704,064 B`** (`11.876 GiB` / `12,160.97 MiB`) | **ONLY target of repair** (`var_hfs=1`) |
| `boot_tries` | `6,258,937` (`0x5f80f9`) | `1` | `62,130,169` | `4 KiB` | Bootloader retry counter |
| `flash_stage` body | `6,258,938 .. 6,291,705` (`0x5f80fa`) | `32,768` (`0x8000`) | `62,130,170 .. 62,162,937` | `128 MiB` | Staged boot image |
| `flash_stage` header | `6,291,706` (`0x6000fa`) | `1` | `62,162,938` | `4 KiB` | Staged header |

### 1.3 Zero-Overlap Proof Against Protected Tri-Boot Regions

Proven formally in [`vayu_ufs_var_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_17_ufs_var_repair/vayu_ufs_var_f46_logic.h) and verified by 87 unit assertions in [`test_f46_17.c`](file:///home/vlad/brawl2/f46-work/f46_17_ufs_var_repair/test_f46_17.c):
- `boot` (`/dev/block/sde49`): UFS **LUN 4** (completely separate LUN from `sda` LUN 0).
- `ios27` boot slot (`sda34@6275072`, 16,384 blks): abs `sda` `55,854,848 .. 55,871,231` (**3,145,729-block / 12.00 GiB gap** below `ufs_var`).
- `macos` boot slot (`sda35@3670016`, 16,383 blks): abs `sda` `44,861,184 .. 44,877,566` (**14,139,394-block gap** below `ufs_var`).
- `macos` `HKLAYOUT` (`sda35@3686399`, 1 blk, SHA-256 `dc7795f38b48f1e6...`): abs `sda` `44,877,567` (**14,139,393-block gap** below `ufs_var`).
- `darwin` `HKLAYOUT` (`sda33@2097151`): abs `sda` `57,968,383` (**1,048,577-block gap** below `ufs_var`).
- `var_store` slot 1 (`sda33@2621440..3145727`): ends at `59,016,959`, strictly `< 59,016,960`.
- `boot_tries` + `flash_stage` (`sda33@6258937..6291706`): starts at `62,130,169`, strictly `> 62,130,168`.

---

## 2. Root Cause Analysis of `Invalid record count (4, 368)` (Exit 8)

### 2.1 Timeline from Live Logs
- **`f36` & `f38` / `f38b`** (`gunwest:/home/gun/vayu-claude/part4/f38-probe/i16_f38*.txt`): `/dev/ufs_var` mounted successfully (`HFS Plus on /dev/ufs_var, as the last boot left it`), **HOWEVER every single one of the 6 logged boots reported:**
  ```
  vayu_hfs_clean_unmount=1: 368..1644 KB of transactions wait in the journal: HFS replays them at the mount, and nothing of the volume is touched here
  ```
  Not a single reboot ever cleanly unmounted `/private/var`.
- **`f43`, `f43b`, `f45`, `f45-coldboot`** (`i16_f43_5140.log`, `i16_f43b_5140.log`, `i16_f45_5140.log`, `i16_f45_coldboot_5140.log`):
  ```
  vayu_hfs_clean_unmount=1: /dev/ufs_var: the kernel marked it inconsistent: not marked clean here, fsck_hfs runs below
  the volume's header: HFSX, 9565 MB of 12160 MB free, last mounted by "HFSJ"; the last boot left it mounted (a hard end: the journal makes it whole); the kernel found it INCONSISTENT
  the journal: 544 KB of transactions to replay at the mount
  ** Checking catalog file.
     Invalid record count
  (4, 368)
  ** The volume Data could not be verified completely.
  fsck_hfs: it could not mend it (8)
  HFS Plus on /dev/ufs_var: Invalid argument: a memory filesystem instead, for this boot only (var_store's newest save read into it, and never saved)
  ```
- Notably, this is the **second occurrence** of the identical failure mode on `11cc4e72` (first: `Invalid record count (4, 360)` before F11, documented in `rb-k33/notes/PHONE-RUNS.md:612`; second: `Invalid record count (4, 368)` between F38b and F43).

### 2.2 Three Concrete Code Root Causes Found in `i16-f12`

1. **Dead clean-unmount code in `init.c` (`ul/userland/src/var_hfs.h:823,883` vs `init.c:3834,4019`):**
   - `var_hfs_clean_keep()` (background cleaner that unmounts `/private/var` on `kern.hakios.var_unmount == 2`) and `var_hfs_clean_shutdown()` (clean unmount before `reboot(RB_HALT)`) are **defined in `var_hfs.h`**, yet **`init.c` NEVER calls either function!**
2. **Missing kernel clean-unmount handshake (`tree/bsd/dev/hakios.ufs.c:2090-2094` & `vayu_usbnet_ecm.c:2001-2005`):**
   - `kern.hakios.var_unmount` is not implemented in `i16-f12/tree/bsd/dev/hakios.ufs.c`.
   - When TCP `5141` receives `recovery`, `android`, or `reboot`, `vayu_usbnet_ecm.c:2001-2004` executes `sync_internal(); IOSleep(1000); loader_live_stop_set();` while live iOS daemons (`launchd`, `lsd`, `containermanagerd`, `mobileactivationd`, `SpringBoard`) continue mutating the HFSX Catalog B-tree during the 1-second sleep and `loader_stops()` teardown. Every return to UEFI/TWRP therefore cuts the volume off mid-transaction with `kHFSVolumeUnmountedBit = 0` and 368–1,644 KB of dirty journal entries.
   - When a torn/inconsistent Catalog B-tree node (`fileID 4 = kHFSCatalogFileID`, node `368`) was encountered, XNU's HFS+ driver set `kHFSVolumeInconsistentBit` (`1 << 14`), permanently blocking read-write mounts (`EINVAL`).
3. **`var_hfs_fsck()` only runs `-fy`, never `-r` Catalog B-tree rebuild (`ul/userland/src/var_hfs.h:379`):**
   - Standard `fsck_hfs -fy` cannot repair a structural Catalog B-tree `Invalid record count (4, N)` error in-place — it prints `The volume Data could not be verified completely` and exits **8**.
   - `var_hfs_mount()` (`var_hfs.h:522-538`) runs `-fy` twice per boot, fails both times with exit 8, and silently falls back to ephemeral RAMFS seeded from old `var_store` gen 68.

---

## 3. Empirical Verification of Repair Tools (`macbuild` vs `build`)

Tested on synthetic 32 MiB case-sensitive Journaled HFSX volumes populated with `db/`, `mobile/Library/` (100–120 files), `containers/Data/`, `hakios/sms.db`, `.hakios-var-volume`, and injected Catalog B-tree `numRecords`/`leafRecords` corruption + `kHFSVolumeInconsistentBit=1`:

| Host / Tool | Pre-Check (`-fn`) | Legacy (`-fy`) | Repair (`-f -r -y`) | Post-Verify (`-fn`) | Mount & Data Integrity |
|---|---|---|---|---|---|
| **`macbuild` (REAL Apple `/sbin/fsck_hfs` via `hdiutil` `/dev/rdiskN`)** | **exit 8** (`Invalid node structure (4, 1)`) | **exit 8** (could not verify) | **exit 0** (`Rebuilding catalog B-tree` -> repaired) | **exit 0** (`appears to be OK`) | **RO mount OK; 100% files + `sms.db` intact (`UNMOUNTED=1, INCONSISTENT=0`)** |
| **`build` (Linux `/usr/sbin/fsck.hfsplus`, `hfsprogs 540.1`)** | **exit 8** (`Invalid leaf record count`) | **exit 0** (header-only) / **exit 8** (node error) | **exit 0** (`Rebuilding catalog B-tree` -> repaired) | **exit 0** (`appears to be OK`) | VHB verified (`UNMOUNTED=1, INCONSISTENT=0`); no Linux HFSX RO mount needed |

**Recommendation:** Use **`macbuild` (real Apple `/sbin/fsck_hfs -f -r -y` + `hdiutil` + `mount -t hfs -o rdonly`)** as the primary offline repair host because:
1. It runs modern Apple `fsck_hfs` (matching iOS 16.5 HFSX semantics).
2. It mounts the repaired working copy read-only to verify `/db`, `/mobile`, `/containers`, `/hakios`, `/jb` before any writeback.
3. Disk space: `gunwest:/` has only **7.9 GiB** free, whereas raw `ufs_var` is `11.88 GiB` (~79% empty zeroes -> **~1.5–2.5 GiB** with `zstd -3`!). `macbuild` has **34 GiB** free and `build:/mnt/rb3` has **61 GiB** free.

---

## 4. Deliverables & Verification Results

All deliverables are in `/home/vlad/brawl2/f46-work/f46_17_ufs_var_repair/`:

1. [`vayu_ufs_var_f46_logic.h`](file:///home/vlad/brawl2/f46-work/f46_17_ufs_var_repair/vayu_ufs_var_f46_logic.h) — Freestanding C11 UFS bounds/overlap guard proving zero overlap with `boot` (LUN 4), `sda32`, `sda34@6275072`, `sda35@3670016`, `sda35@3686399`, `sda33@2097151`, `var_store`, and `flash_stage`, plus HFSX VHB classifier, `fsck_hfs` exit-code recovery state machine (`vayu_var_fsck_r=1`), and clean-unmount handshake transitions.
2. [`test_f46_17.c`](file:///home/vlad/brawl2/f46-work/f46_17_ufs_var_repair/test_f46_17.c) — Compiled and executed with **0 warnings, 87/87 passed, 0 failed** under BOTH:
   - `gcc -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O2`
   - `clang -std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -O2`
3. [`repair_ufs_var_safe.py`](file:///home/vlad/brawl2/f46-work/f46_17_ufs_var_repair/repair_ufs_var_safe.py) — Safe backup-first offline repair script (default dry-run/no-write; explicit `--apply --confirm-ufs-var-write` dual lock; battery >= 3.60 V check; 5 protected sentinel SHA-256 checks before & after; 100% `BLKFLSBUF` SHA-256 readback verification; `--backup-only`, `--repair-image`, `--apply-image` for split `gunwest` + `macbuild` workflow).
   - `--self-test` **PASS** on `build` (Linux `fsck.hfsplus`: `pre_rc=8 -> repair_rc=0 -> verify_rc=0`, 8 overlaps rejected, simulated writeback + 100% SHA-256 readback + sentinels MATCH).
   - `--self-test` **PASS** on `macbuild` (real Apple `/sbin/fsck_hfs` + `hdiutil` + `mount -t hfs -o rdonly`: `pre_rc=8 -> repair_rc=0 -> verify_rc=0, tree_ok=True`, 100/100 files + `sms.db` intact, simulated writeback + 100% SHA-256 readback + sentinels MATCH).
4. [`apply_f46_17_ufs_var_init.py`](file:///home/vlad/brawl2/f46-work/f46_17_ufs_var_repair/apply_f46_17_ufs_var_init.py) — Brace-checked, 2-pass idempotent opt-in patcher for `i16-f12` (`ul/userland/src/{var_hfs.h,init.c}` + optional `tree/bsd/dev/{hakios.ufs.c,vayu_usbnet_ecm.c}`).
   - Verified `--check` (READ-ONLY) against live `build:/mnt/rb3/hakios-spill/i16-f12`: `check_ok` on all 4 files (zero mutations).
   - Verified 2-pass idempotency on `/tmp` copy: Pass 1 patched all 4 files cleanly, Pass 2 reported `already_patched` with byte-identical SHA-256 hashes.

---

## 5. Step-by-Step Safe Execution Instructions (For Orchestrator, Phone in TWRP)

Because `gunwest` has 7.9 GiB free and connects to `11cc4e72` over USB, while `macbuild` (`192.168.5.2`) has real Apple `fsck_hfs` + 34 GiB free:

### Step 1 & 2 — Pre-Flight + Compressed Raw Backup on `gunwest` (ZERO phone writes)
```bash
# Copy script to gunwest, ensure 11cc4e72 is in TWRP recovery (battery >= 3.60 V)
python3 repair_ufs_var_safe.py \
  --device 11cc4e72 \
  --backup-dir /home/gun/vayu-claude/part4/backups/pre-f46-ufs-var \
  --backup-only
```
This verifies:
- `11cc4e72` in TWRP, battery >= `3.60 V`, `/dev/block/by-name/darwin -> /dev/block/sda33` (`25,770,831,872 B`)
- All 5 protected sentinels (`sda34@6275072`, `sda35@3670016`, `sda35@3686399` `dc7795f38b48f1e6...`, `sda33@2097151`, `sda33@2621440`)
- Streams `sda33@3145728` (`3,113,209` blocks = `12,751,704,064 B`) -> `ufs_var_sda33_lba3145728_pre_f46.raw.zst`, computes raw SHA-256, and verifies decompress-back matches raw SHA-256 100%.

### Step 3 — Repair Working Copy on `macbuild` with Real Apple `fsck_hfs -f -r -y`
```bash
# Transfer ufs_var_sda33_lba3145728_pre_f46.raw.zst to macbuild:/tmp/f46_var_work/
# On macbuild:
zstd -d ufs_var_sda33_lba3145728_pre_f46.raw.zst -o ufs_var_work.raw
python3 repair_ufs_var_safe.py --repair-image ufs_var_work.raw --json-out repair_outcome.json
# Verify repair_outcome.json shows:
#   "repair_rc": 0, "post_verify_rc": 0, "mounted_tree_verified": true,
#   "vhb_after": {"unmounted": true, "inconsistent": false, ...}
#   "critical_dirs_found": {"db": >0, "mobile": >0, "containers": >0}
zstd -3 -T0 ufs_var_work.raw -o ufs_var_repaired_f46.raw.zst
```
**Contingency:** If real Apple `fsck_hfs -f -r -y` STILL fails (exit != 0) on node 368:
- **DO NOT write back.** The untouched raw backup stays safe in `pre-f46-ufs-var/`, and `var_store` slot 1 (gen 68) on `sda33@2621440` is completely untouched.
- Fallback option: create a fresh 12,751,704,064-byte HFSX volume (`newfs_hfs -s -J -b 4096 -v Data`) on `macbuild`, verify with `fsck_hfs -fn` (exit 0), write back with `--apply-image`, and boot once with `var_hfs=1 var_import=1` (matching `PHONE-RUNS.md:612`) to cleanly re-import `var_store` gen 68 + restore `/var/jb` and `/var/hakios`.

### Step 4 — Verified Writeback to `11cc4e72` (ONLY After Step 3 PASS & Vlad's OK)
```bash
# Copy ufs_var_repaired_f46.raw.zst back to gunwest:/home/gun/vayu-claude/part4/backups/pre-f46-ufs-var/
# Read REPAIRED_SHA from repair_outcome.json ("repaired_sha256")
python3 repair_ufs_var_safe.py \
  --device 11cc4e72 \
  --apply-image /home/gun/vayu-claude/part4/backups/pre-f46-ufs-var/ufs_var_repaired_f46.raw.zst \
  --expected-sha256 <REPAIRED_SHA> \
  --apply --confirm-ufs-var-write
```
This writes strictly to `/dev/block/sda33` (`seek=3145728 count=3113209 bs=4096`), flushes (`sync && blockdev --flushbufs /dev/block/sda33`), verifies **100% SHA-256 readback match**, and verifies all 5 protected sentinels remain bit-for-bit identical.

### Step 5 — Optional `i16-f12` Hardening (Prevents Recurrence)
Apply `apply_f46_17_ufs_var_init.py` to the `i16-f12` build staging copy (both `--ul-dir` and `--kernel-tree`), rebuild userland (`init`) + kernel (`hakios.ufs.c`, `vayu_usbnet_ecm.c`), RAM-probe first:
- Existing `vayu_hfs_clean_unmount=1` now actually unmounts `/private/var` cleanly on every `5141` `recovery`/`reboot`/`android` and `reboot(RB_HALT)`!
- New opt-in `vayu_var_fsck_r=1` (default `0`) enables one bounded `fsck_hfs -f -r -y` + `-fn` verify if a future crash ever produces an exit-8 Catalog error.
- Any RAMFS fallback now prints a loud `[WARN][F46-17]` banner and creates `/private/var/.hakios-var-ramfs-fallback`.

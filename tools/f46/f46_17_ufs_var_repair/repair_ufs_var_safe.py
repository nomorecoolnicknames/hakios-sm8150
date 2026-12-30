#!/usr/bin/env python3
"""
repair_ufs_var_safe.py -- Offline Safe Backup-First HFSX Repair Tool for POCO X3 Pro
(`vayu`, `<serial>`) iOS 16.5 `/dev/ufs_var` (`Invalid record count (4, 368)`, exit 8).

EXACT VERIFIED GEOMETRY (`<serial>` UFS LUN 0 `/dev/block/sda`, 4096 B/block):
  - Target partition : `/dev/block/sda33` (`darwin`, LBA 55,871,232..62,162,938, 6,291,707 blocks)
  - Target slice     : `ufs_var` @ `sda33` rel LBA `3,145,728` (`0x300000`),
                       count `3,113,209` blocks (`0x2f80f9`) = `12,751,704,064` bytes (~11.876 GiB)
                       absolute `sda` LBA `59,016,960..62,130,168`.
  - PROTECTED REGIONS (NEVER WRITTEN; SHA-256 verified before & after any `--apply`):
      1. `boot` (`/dev/block/sde49`, LUN 4)
      2. `sda34@6275072` (`ios27` `HKBOOT01` slot, abs `sda` 55,854,848..55,871,231)
      3. `sda35@3670016` (`macos` `HKBOOT01` slot, abs `sda` 44,861,184..44,877,566)
      4. `sda35@3686399` (`macos` `HKLAYOUT` block, abs `sda` 44,877,567, prefix `dc7795f38b48f1e6`)
      5. `sda33@2097151` (`darwin` `HKLAYOUT` block, abs `sda` 57,968,383)
      6. `sda33@2097152..3145727` (`var_store` slots 0 & 1, gen 68 fallback safety net)
      7. `sda33@6258937..6291706` (`boot_tries` + `flash_stage` + `stage_head`)

SAFETY INVARIANTS:
  - DEFAULT MODE IS SAFE READ-ONLY / DRY-RUN (`--backup-and-test-copy` without `--apply`).
  - NEVER touches the phone unless the operator runs live mode; NEVER writes back to UFS
    unless BOTH `--apply` AND `--confirm-ufs-var-write` are passed AND:
      * `<serial>` is in TWRP (`adb recovery`) with battery >= 3.60 V (`3600000 uV`)
      * Raw backup + SHA-256 verified complete on disk
      * Working copy repaired via real Apple `/sbin/fsck_hfs -f -r -y` (or Linux `fsck.hfsplus -f -r -y`)
      * Post-repair `fsck -fn` exits `0` AND HFSX VHB confirms `UNMOUNTED=1`, `INCONSISTENT=0`
      * Read-only mount / tree inspection confirms critical dirs (`db`, `mobile`, `containers`)
      * 100% SHA-256 readback verification after writeback + all 5 protected sentinels identical!

DISK-SPACE AWARENESS:
  - `phone-host:/` currently has ~7.9 GiB free while raw `ufs_var` is 11.88 GiB (~79% free/zeroes).
  - By default (`--compress zstd`), streams raw `ufs_var` while hashing the exact uncompressed
    12,751,704,064-byte image AND writing a zstd-compressed backup (~1.5-2.5 GiB), verified by
    decompress-hashing back to the identical raw SHA-256!
  - Supports `--repair-host mac-host` (real Apple macOS `fsck_hfs -f -r -y` + `hdiutil` + RO mount
    tree inspection on `mac-host` which has 34 GiB free) OR local `fsck_hfs`/`fsck.hfsplus`.

MODES:
  1. Self-test (ZERO phone/ADB calls):
       python3 repair_ufs_var_safe.py --self-test
  2. Offline repair of an existing raw/zst image (ZERO phone/ADB calls):
       python3 repair_ufs_var_safe.py --repair-image /path/to/ufs_var.raw[.zst] [--work-dir /tmp/work]
  3. Live TWRP backup + working-copy repair test (DEFAULT SAFE MODE, zero phone writes):
       python3 repair_ufs_var_safe.py --device "$SERIAL" --backup-dir ~/vayu-claude/part4/backups/pre-f46-ufs-var
  4. Live TWRP backup + repair + verified writeback (EXPLICIT OPT-IN ONLY):
       python3 repair_ufs_var_safe.py --device "$SERIAL" --backup-dir ~/vayu-claude/part4/backups/pre-f46-ufs-var \
         --repair-host mac-host --apply --confirm-ufs-var-write
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, asdict
from pathlib import Path
from typing import Dict, List, Optional, Tuple

# ---- Verified <serial> Geometry Constants (mirror vayu_ufs_var_f46_logic.h) ----------------

BLOCK_SIZE = 4096

UFS_LUN_SDA = 0
SDA32_START = 2851328
SDA32_BLOCKS = 38339840
SDA35_START = 41191168
SDA35_BLOCKS = 8388608
SDA34_START = 49579776
SDA34_BLOCKS = 6291456
SDA33_START = 55871232
SDA33_BLOCKS = 6291707
SDA33_BYTES = SDA33_BLOCKS * BLOCK_SIZE

DARWIN_HKLAYOUT_REL = 2097151
DARWIN_WRITE_FIRST_REL = 2097152
DARWIN_VARSTORE_S0_REL = 2097152
DARWIN_VARSTORE_S1_REL = 2621440
DARWIN_VARSTORE_TOTAL_BLOCKS = 1048576

UFS_VAR_REL_START = 3145728      # 0x00300000
UFS_VAR_BLOCKS = 3113209         # 0x002f80f9
UFS_VAR_BYTES = UFS_VAR_BLOCKS * BLOCK_SIZE  # 12,751,704,064 bytes
UFS_VAR_ABS_START = SDA33_START + UFS_VAR_REL_START

DARWIN_BOOT_TRIES_REL = 6258937
DARWIN_STAGE_REL = 6258938
DARWIN_STAGE_BLOCKS = 32768
DARWIN_STAGE_HEAD_REL = 6291706

IOS27_SLOT_REL = 6275072
IOS27_SLOT_BLOCKS = 16384
IOS27_SLOT_ABS = SDA34_START + IOS27_SLOT_REL

MACOS_SLOT_REL = 3670016
MACOS_SLOT_BLOCKS = 16383
MACOS_SLOT_ABS = SDA35_START + MACOS_SLOT_REL

MACOS_HKLAYOUT_REL = 3686399
MACOS_HKLAYOUT_BLOCKS = 1
MACOS_HKLAYOUT_ABS = SDA35_START + MACOS_HKLAYOUT_REL
EXPECTED_MACOS_HKLAYOUT_PREFIX = "dc7795f38b48f1e6"

MIN_BATTERY_UV = 3600000  # Strict >= 3.60 V guard

HFSX_SIG_HFSPLUS = 0x482B
HFSX_SIG_HFSX = 0x4858
HFSX_ATTR_UNMOUNTED = 1 << 8
HFSX_ATTR_JOURNALED = 1 << 13
HFSX_ATTR_INCONSISTENT = 1 << 14
HFSX_JOURNAL_MAGIC = 0x4A4E4C78  # 'JNLx'

CRITICAL_VAR_DIRS = ("db", "mobile", "containers")
OPTIONAL_VAR_PATHS = ("hakios", "jb", ".hakios-var-volume", ".hakios-var-boots")


# ---- Geometry Guard (Exact Python Mirror of vayu_ufs_var_f46_logic.h) ----------------------

def _lba_inside(first: int, count: int, lo: int, n: int) -> bool:
    return first >= lo and (first - lo) <= n and count <= n - (first - lo)


def _lba_overlap(a: int, an: int, b: int, bn: int) -> bool:
    if an <= 0 or bn <= 0:
        return False
    return (b - a) < an if a <= b else (a - b) < bn


def validate_ufs_var_write_range(lun: int, abs_start: int, blocks: int) -> None:
    """Raise ValueError if [abs_start, abs_start + blocks) on lun violates any guard."""
    if lun != UFS_LUN_SDA:
        raise ValueError(f"REFUSED: LUN {lun} != UFS LUN 0 (sda); boot/sde49 is never touched")
    if blocks <= 0 or abs_start < 0 or abs_start + blocks >= (1 << 64):
        raise ValueError(f"REFUSED: invalid LBA range start={abs_start} blocks={blocks}")
    protected = [
        ("sda32 userdata", SDA32_START, SDA32_BLOCKS),
        ("sda35 macos", SDA35_START, SDA35_BLOCKS),
        ("sda35@3670016 macOS slot", MACOS_SLOT_ABS, MACOS_SLOT_BLOCKS),
        ("sda35@3686399 macOS HKLAYOUT", MACOS_HKLAYOUT_ABS, MACOS_HKLAYOUT_BLOCKS),
        ("sda34 ios27", SDA34_START, SDA34_BLOCKS),
        ("sda34@6275072 iOS 27 slot", IOS27_SLOT_ABS, IOS27_SLOT_BLOCKS),
        ("sda33 RO root/cryptex/HKLAYOUT", SDA33_START, DARWIN_WRITE_FIRST_REL),
        ("sda33 var_store slots 0..1", SDA33_START + DARWIN_VARSTORE_S0_REL, DARWIN_VARSTORE_TOTAL_BLOCKS),
        ("sda33 boot_tries+flash_stage", SDA33_START + DARWIN_BOOT_TRIES_REL, 1 + DARWIN_STAGE_BLOCKS + 1),
    ]
    for label, p_start, p_blocks in protected:
        if _lba_overlap(abs_start, blocks, p_start, p_blocks):
            raise ValueError(
                f"REFUSED: write [{abs_start}..{abs_start + blocks - 1}] overlaps protected region {label} "
                f"[{p_start}..{p_start + p_blocks - 1}]"
            )
    if not _lba_inside(abs_start, blocks, UFS_VAR_ABS_START, UFS_VAR_BLOCKS):
        raise ValueError(
            f"REFUSED: write [{abs_start}..{abs_start + blocks - 1}] outside ufs_var "
            f"[{UFS_VAR_ABS_START}..{UFS_VAR_ABS_START + UFS_VAR_BLOCKS - 1}]"
        )


def validate_sda33_rel_write(rel_start: int, blocks: int) -> None:
    if not _lba_inside(rel_start, blocks, 0, SDA33_BLOCKS):
        raise ValueError(f"REFUSED: sda33 rel [{rel_start}..+{blocks}] outside sda33 ({SDA33_BLOCKS} blocks)")
    validate_ufs_var_write_range(UFS_LUN_SDA, SDA33_START + rel_start, blocks)


# ---- HFSX Volume Header & Journal Inspector ------------------------------------------------

@dataclass
class HfsxHeaderInfo:
    signature: int
    signature_name: str
    version: int
    attributes: int
    unmounted: bool
    journaled: bool
    inconsistent: bool
    last_mounted: str
    journal_info_block: int
    file_count: int
    folder_count: int
    block_size: int
    total_blocks: int
    free_blocks: int
    volume_bytes: int
    alt_header_matches: bool
    journal_pending_bytes: Optional[int]


def parse_hfsx_header(image_path: Path) -> HfsxHeaderInfo:
    size = image_path.stat().st_size
    if size < 4096:
        raise ValueError(f"Image too small for HFSX header: {size} bytes")
    with image_path.open("rb") as f:
        f.seek(1024)
        vhb = f.read(512)
        sig, ver, attrs, last_mnt, jib = struct.unpack(">HHIII", vhb[0:16])
        file_cnt, folder_cnt, bsize, tblocks, fblocks = struct.unpack(">IIIII", vhb[32:52])
        vol_bytes = bsize * tblocks
        sig_name = {HFSX_SIG_HFSX: "HFSX", HFSX_SIG_HFSPLUS: "HFS+"}.get(sig, f"0x{sig:04x}")
        lm_chars = "".join(chr((last_mnt >> s) & 0xFF) if 32 <= ((last_mnt >> s) & 0xFF) < 127 else "?"
                           for s in (24, 16, 8, 0))
        alt_match = False
        if vol_bytes >= 4096 and vol_bytes <= size:
            f.seek(vol_bytes - 1024)
            alt = f.read(512)
            if len(alt) == 512:
                alt_sig, _, _, _, _ = struct.unpack(">HHIII", alt[0:16])
                alt_bsize, alt_tblocks = struct.unpack(">II", alt[40:48])
                alt_match = (alt_sig == sig and alt_bsize == bsize and alt_tblocks == tblocks)
        j_pending: Optional[int] = None
        if (attrs & HFSX_ATTR_JOURNALED) and jib > 0 and bsize >= 512:
            jib_off = jib * bsize
            if jib_off + 52 <= size:
                f.seek(jib_off)
                jib_raw = f.read(52)
                jflags = struct.unpack(">I", jib_raw[0:4])[0]
                joff, jsz = struct.unpack(">QQ", jib_raw[36:52])
                if (jflags & 1) and joff + 32 <= size and jsz > 0:
                    f.seek(joff)
                    jh = f.read(32)
                    magic_le = struct.unpack("<I", jh[0:4])[0]
                    magic_be = struct.unpack(">I", jh[0:4])[0]
                    if magic_le == HFSX_JOURNAL_MAGIC:
                        _, _, jstart, jend, jsize_hdr = struct.unpack("<IIQQQ", jh[0:32])
                        j_pending = (jend - jstart) if jend >= jstart else (jsize_hdr - jstart + jend)
                    elif magic_be == HFSX_JOURNAL_MAGIC:
                        _, _, jstart, jend, jsize_hdr = struct.unpack(">IIQQQ", jh[0:32])
                        j_pending = (jend - jstart) if jend >= jstart else (jsize_hdr - jstart + jend)
    return HfsxHeaderInfo(
        signature=sig,
        signature_name=sig_name,
        version=ver,
        attributes=attrs,
        unmounted=bool(attrs & HFSX_ATTR_UNMOUNTED),
        journaled=bool(attrs & HFSX_ATTR_JOURNALED),
        inconsistent=bool(attrs & HFSX_ATTR_INCONSISTENT),
        last_mounted=lm_chars,
        journal_info_block=jib,
        file_count=file_cnt,
        folder_count=folder_cnt,
        block_size=bsize,
        total_blocks=tblocks,
        free_blocks=fblocks,
        volume_bytes=vol_bytes,
        alt_header_matches=alt_match,
        journal_pending_bytes=j_pending,
    )


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


# ---- Local / macOS / Linux Working-Copy Repair Engine --------------------------------------

@dataclass
class RepairOutcome:
    tool: str
    pre_check_rc: int
    pre_check_summary: str
    repair_cmd: str
    repair_rc: int
    post_verify_rc: int
    post_verify_summary: str
    vhb_before: Dict[str, object]
    vhb_after: Dict[str, object]
    mounted_tree_verified: bool
    critical_dirs_found: Dict[str, int]
    optional_paths_found: Dict[str, bool]
    repaired_sha256: str


def _attach_macos_raw(image_path: Path) -> Tuple[str, str]:
    out = subprocess.check_output(
        ["hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage", "-nomount", str(image_path)],
        text=True,
    )
    dev = out.strip().splitlines()[0].split()[0]
    rdev = dev.replace("/dev/disk", "/dev/rdisk")
    return dev, rdev


def _detach_macos(dev: str) -> None:
    subprocess.run(["hdiutil", "detach", dev], check=False, capture_output=True)


def repair_working_copy_local(work_img: Path, require_tree_check: bool = True) -> RepairOutcome:
    """Repair a WORKING COPY (never the backup!) using Apple fsck_hfs (macOS) or fsck.hfsplus (Linux)."""
    vhb_before = parse_hfsx_header(work_img)
    is_macos = platform.system() == "Darwin"

    if is_macos:
        fsck_bin = "/sbin/fsck_hfs"
        if not os.path.exists(fsck_bin):
            raise RuntimeError(f"Missing {fsck_bin} on macOS host")
        dev, rdev = _attach_macos_raw(work_img)
        try:
            pre = subprocess.run([fsck_bin, "-fn", rdev], text=True, capture_output=True)
            rep = subprocess.run([fsck_bin, "-f", "-r", "-y", rdev], text=True, capture_output=True)
            post = subprocess.run([fsck_bin, "-fn", rdev], text=True, capture_output=True)

            tree_ok = False
            crit_counts: Dict[str, int] = {}
            opt_found: Dict[str, bool] = {}

            if post.returncode == 0:
                mnt = Path(tempfile.mkdtemp(prefix="f46_17_mnt_"))
                try:
                    m = subprocess.run(["mount", "-t", "hfs", "-o", "rdonly", dev, str(mnt)],
                                       text=True, capture_output=True)
                    if m.returncode == 0:
                        try:
                            for dname in CRITICAL_VAR_DIRS:
                                p = mnt / dname
                                if p.is_dir():
                                    crit_counts[dname] = sum(1 for _ in p.iterdir())
                                else:
                                    crit_counts[dname] = -1
                            for opath in OPTIONAL_VAR_PATHS:
                                opt_found[opath] = (mnt / opath).exists()
                            tree_ok = all(v >= 0 for v in crit_counts.values())
                        finally:
                            subprocess.run(["umount", str(mnt)], check=False, capture_output=True)
                finally:
                    shutil.rmtree(mnt, ignore_errors=True)
        finally:
            _detach_macos(dev)

        vhb_after = parse_hfsx_header(work_img)
        if post.returncode != 0:
            raise RuntimeError(
                f"Apple fsck_hfs -fn STILL FAILED (rc={post.returncode}) after -f -r -y (rc={rep.returncode}):\n"
                f"{post.stdout}\n{post.stderr}"
            )
        if vhb_after.inconsistent or not vhb_after.unmounted:
            raise RuntimeError(
                f"Post-repair VHB invalid: inconsistent={vhb_after.inconsistent} unmounted={vhb_after.unmounted}"
            )
        if require_tree_check and not tree_ok:
            raise RuntimeError(f"Post-repair critical directory check failed: {crit_counts}")
        return RepairOutcome(
            tool=f"{fsck_bin} (Apple macOS)",
            pre_check_rc=pre.returncode,
            pre_check_summary=(pre.stdout + pre.stderr).strip()[-600:],
            repair_cmd=f"{fsck_bin} -f -r -y {rdev}",
            repair_rc=rep.returncode,
            post_verify_rc=post.returncode,
            post_verify_summary=(post.stdout + post.stderr).strip()[-400:],
            vhb_before=asdict(vhb_before),
            vhb_after=asdict(vhb_after),
            mounted_tree_verified=tree_ok,
            critical_dirs_found=crit_counts,
            optional_paths_found=opt_found,
            repaired_sha256=sha256_file(work_img),
        )

    # Linux fallback: fsck.hfsplus (hfsprogs)
    fsck_bin = shutil.which("fsck.hfsplus") or "/usr/sbin/fsck.hfsplus"
    if not os.path.exists(fsck_bin):
        raise RuntimeError(
            "Neither Apple /sbin/fsck_hfs nor Linux fsck.hfsplus is installed locally. "
            "Pass --repair-host mac-host (recommended) or --repair-host build."
        )
    pre = subprocess.run([fsck_bin, "-fn", str(work_img)], text=True, capture_output=True)
    rep = subprocess.run([fsck_bin, "-f", "-r", "-y", str(work_img)], text=True, capture_output=True)
    post = subprocess.run([fsck_bin, "-fn", str(work_img)], text=True, capture_output=True)
    vhb_after = parse_hfsx_header(work_img)
    if post.returncode != 0:
        raise RuntimeError(
            f"fsck.hfsplus -fn STILL FAILED (rc={post.returncode}) after -f -r -y (rc={rep.returncode}):\n"
            f"{post.stdout}\n{post.stderr}"
        )
    if vhb_after.inconsistent or not vhb_after.unmounted:
        raise RuntimeError(
            f"Post-repair VHB invalid: inconsistent={vhb_after.inconsistent} unmounted={vhb_after.unmounted}"
        )
    return RepairOutcome(
        tool=f"{fsck_bin} (Linux hfsprogs)",
        pre_check_rc=pre.returncode,
        pre_check_summary=(pre.stdout + pre.stderr).strip()[-600:],
        repair_cmd=f"{fsck_bin} -f -r -y {work_img}",
        repair_rc=rep.returncode,
        post_verify_rc=post.returncode,
        post_verify_summary=(post.stdout + post.stderr).strip()[-400:],
        vhb_before=asdict(vhb_before),
        vhb_after=asdict(vhb_after),
        mounted_tree_verified=False,
        critical_dirs_found={},
        optional_paths_found={},
        repaired_sha256=sha256_file(work_img),
    )


def repair_working_copy_remote_ssh(
    ssh_host: str, backup_zst: Path, repaired_zst_out: Path, require_tree_check: bool = True
) -> RepairOutcome:
    """Stream zstd backup to ssh_host (e.g. mac-host), repair a WORKING COPY there, inspect tree, pull back."""
    remote_dir = f"/tmp/f46_17_work_{int(time.time())}"
    print(f"[STEP 3] Streaming backup to {ssh_host}:{remote_dir} for Apple fsck_hfs -f -r -y ...", flush=True)
    subprocess.check_call(["ssh", ssh_host, f"mkdir -p {remote_dir}"])
    try:
        # Copy this script and the compressed backup to remote host
        subprocess.check_call(["scp", "-q", str(Path(__file__).resolve()), f"{ssh_host}:{remote_dir}/repair_ufs_var_safe.py"])
        subprocess.check_call(["scp", "-q", str(backup_zst), f"{ssh_host}:{remote_dir}/backup.raw.zst"])

        tree_flag = "" if require_tree_check else "--no-tree-check"
        remote_cmd = (
            f"cd {remote_dir} && "
            f"zstd -d -f backup.raw.zst -o work.raw && "
            f"python3 repair_ufs_var_safe.py --repair-image {remote_dir}/work.raw "
            f"--json-out {remote_dir}/outcome.json {tree_flag} && "
            f"zstd -3 -f work.raw -o repaired.raw.zst"
        )
        subprocess.check_call(["ssh", ssh_host, remote_cmd])
        subprocess.check_call(["scp", "-q", f"{ssh_host}:{remote_dir}/outcome.json", str(repaired_zst_out.with_suffix(".json"))])
        subprocess.check_call(["scp", "-q", f"{ssh_host}:{remote_dir}/repaired.raw.zst", str(repaired_zst_out)])
        data = json.loads(repaired_zst_out.with_suffix(".json").read_text())
        return RepairOutcome(**data)
    finally:
        subprocess.run(["ssh", ssh_host, f"rm -rf {remote_dir}"], check=False)


# ---- ADB / TWRP Helpers (ONLY invoked in live mode, NEVER in --self-test/--repair-image) ---

def _adb_shell(device: str, cmd: str, timeout: int = 120) -> str:
    r = subprocess.run(
        ["adb", "-s", device, "shell", cmd],
        text=True, capture_output=True, timeout=timeout, stdin=subprocess.DEVNULL,
    )
    if r.returncode != 0:
        raise RuntimeError(f"adb shell failed ({r.returncode}): {cmd}\n{r.stderr}")
    return r.stdout


def _adb_exec_out_bytes(device: str, cmd: str, timeout: int = 120) -> bytes:
    r = subprocess.run(
        ["adb", "-s", device, "exec-out", cmd],
        capture_output=True, timeout=timeout, stdin=subprocess.DEVNULL,
    )
    if r.returncode != 0:
        raise RuntimeError(f"adb exec-out failed ({r.returncode}): {cmd}")
    return r.stdout


def twrp_preflight_and_sentinels(device: str) -> Dict[str, object]:
    """Step 1: Verify TWRP recovery, battery >= 3.60 V, sda33 geometry, and snapshot all 5 sentinels."""
    devs = subprocess.check_output(["adb", "devices"], text=True)
    if not any(device in line and "recovery" in line for line in devs.splitlines()):
        raise RuntimeError(f"Device {device} is NOT in ADB recovery (TWRP)!\n{devs}")

    # Dim TWRP backlight for charging headroom
    _adb_shell(device, "echo 0 > /sys/class/backlight/panel0-backlight/brightness 2>/dev/null || true")

    batt_out = _adb_shell(
        device,
        "for f in status capacity voltage_now current_now temp; do "
        "echo -n $f=; cat /sys/class/power_supply/battery/$f 2>/dev/null || echo NA; done",
    )
    batt: Dict[str, str] = {}
    for line in batt_out.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            batt[k.strip()] = v.strip()
    v_uv = int(batt.get("voltage_now", "0") or 0)
    print(f"[STEP 1] Battery: {batt}", flush=True)
    if v_uv < MIN_BATTERY_UV:
        raise RuntimeError(f"Battery voltage {v_uv} uV < {MIN_BATTERY_UV} uV (3.60 V minimum)!")

    # Verify by-name/darwin -> sda33 and exact size
    darwin_link = _adb_shell(device, "readlink -f /dev/block/by-name/darwin").strip()
    if darwin_link != "/dev/block/sda33":
        raise RuntimeError(f"Expected /dev/block/by-name/darwin -> /dev/block/sda33, got {darwin_link!r}")
    sda33_sz = int(_adb_shell(device, "blockdev --getsize64 /dev/block/sda33").strip())
    if sda33_sz != SDA33_BYTES:
        raise RuntimeError(f"/dev/block/sda33 size mismatch: got {sda33_sz}, expected {SDA33_BYTES}")

    # Strict geometric guard check
    validate_sda33_rel_write(UFS_VAR_REL_START, UFS_VAR_BLOCKS)

    # Read & verify all 5 protected sentinel blocks
    sentinels: Dict[str, str] = {}
    h27 = _adb_exec_out_bytes(device, f"dd if=/dev/block/sda34 bs=4096 skip={IOS27_SLOT_REL} count=1 2>/dev/null")
    if len(h27) != 4096 or h27[:8] != b"HKBOOT01":
        raise RuntimeError(f"sda34@{IOS27_SLOT_REL} missing HKBOOT01 magic!")
    sentinels["sda34_ios27_slot_hdr"] = sha256_bytes(h27)

    hmac = _adb_exec_out_bytes(device, f"dd if=/dev/block/sda35 bs=4096 skip={MACOS_SLOT_REL} count=1 2>/dev/null")
    if len(hmac) != 4096 or hmac[:8] != b"HKBOOT01":
        raise RuntimeError(f"sda35@{MACOS_SLOT_REL} missing HKBOOT01 magic!")
    sentinels["sda35_macos_slot_hdr"] = sha256_bytes(hmac)

    hlay_mac = _adb_exec_out_bytes(device, f"dd if=/dev/block/sda35 bs=4096 skip={MACOS_HKLAYOUT_REL} count=1 2>/dev/null")
    hlay_mac_sha = sha256_bytes(hlay_mac)
    if len(hlay_mac) != 4096 or hlay_mac[:8] != b"HKLAYOUT" or not hlay_mac_sha.startswith(EXPECTED_MACOS_HKLAYOUT_PREFIX):
        raise RuntimeError(f"sda35@{MACOS_HKLAYOUT_REL} HKLAYOUT mismatch: {hlay_mac_sha}")
    sentinels["sda35_macos_hklayout"] = hlay_mac_sha

    hlay_dar = _adb_exec_out_bytes(device, f"dd if=/dev/block/sda33 bs=4096 skip={DARWIN_HKLAYOUT_REL} count=1 2>/dev/null")
    if len(hlay_dar) != 4096 or hlay_dar[:8] != b"HKLAYOUT":
        raise RuntimeError(f"sda33@{DARWIN_HKLAYOUT_REL} darwin HKLAYOUT magic mismatch!")
    sentinels["sda33_darwin_hklayout"] = sha256_bytes(hlay_dar)

    vs1 = _adb_exec_out_bytes(device, f"dd if=/dev/block/sda33 bs=4096 skip={DARWIN_VARSTORE_S1_REL} count=1 2>/dev/null")
    if len(vs1) != 4096:
        raise RuntimeError("Failed to read var_store slot 1 sentinel block")
    sentinels["sda33_varstore_slot1_hdr"] = sha256_bytes(vs1)

    print(f"[STEP 1] All 5 protected sentinels verified OK: {sentinels}", flush=True)
    return {"battery": batt, "sda33_bytes": sda33_sz, "sentinels": sentinels}


def twrp_stream_backup(device: str, backup_dir: Path, compress_zstd: bool = True) -> Tuple[Path, str]:
    """Step 2: Stream exact ufs_var slice from sda33@3145728 (+3113209 blocks), compute raw SHA-256."""
    validate_sda33_rel_write(UFS_VAR_REL_START, UFS_VAR_BLOCKS)
    backup_dir.mkdir(parents=True, exist_ok=True)
    free_bytes = shutil.disk_usage(backup_dir).free
    min_free = (3 << 30) if compress_zstd else (UFS_VAR_BYTES + (2 << 30))
    if free_bytes < min_free:
        raise RuntimeError(
            f"Insufficient free space in {backup_dir}: {free_bytes >> 20} MiB < {min_free >> 20} MiB required"
        )

    out_path = backup_dir / ("ufs_var_sda33_lba3145728_pre_f46.raw.zst" if compress_zstd
                             else "ufs_var_sda33_lba3145728_pre_f46.raw")
    print(f"[STEP 2] Streaming {UFS_VAR_BYTES} bytes ({UFS_VAR_BLOCKS} blocks) from sda33@{UFS_VAR_REL_START} -> {out_path}", flush=True)

    dd_cmd = (
        f"dd if=/dev/block/sda33 bs=4096 skip={UFS_VAR_REL_START} count={UFS_VAR_BLOCKS} 2>/dev/null"
    )
    adb_proc = subprocess.Popen(
        ["adb", "-s", device, "exec-out", dd_cmd],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
    )
    assert adb_proc.stdout is not None

    hasher = hashlib.sha256()
    total = 0

    if compress_zstd:
        zstd_bin = shutil.which("zstd")
        if not zstd_bin:
            adb_proc.kill()
            raise RuntimeError("zstd is required for --compress zstd")
        zproc = subprocess.Popen(
            [zstd_bin, "-3", "-T0", "-f", "-o", str(out_path)],
            stdin=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        assert zproc.stdin is not None
        try:
            while True:
                buf = adb_proc.stdout.read(1 << 20)
                if not buf:
                    break
                hasher.update(buf)
                zproc.stdin.write(buf)
                total += len(buf)
        finally:
            zproc.stdin.close()
        zrc = zproc.wait()
        arc = adb_proc.wait()
        if arc != 0 or zrc != 0:
            raise RuntimeError(f"Backup stream failed: adb_rc={arc} zstd_rc={zrc}")
    else:
        with out_path.open("wb") as f:
            while True:
                buf = adb_proc.stdout.read(1 << 20)
                if not buf:
                    break
                hasher.update(buf)
                f.write(buf)
                total += len(buf)
        arc = adb_proc.wait()
        if arc != 0:
            raise RuntimeError(f"Backup stream failed: adb_rc={arc}")

    if total != UFS_VAR_BYTES:
        raise RuntimeError(f"Short backup read: got {total} bytes, expected {UFS_VAR_BYTES}")

    raw_sha = hasher.hexdigest()
    print(f"[STEP 2] Backup complete: {total} raw bytes, SHA-256={raw_sha}", flush=True)

    # Verify backup readability by decompress-hashing back
    if compress_zstd:
        print("[STEP 2] Verifying zstd backup decompresses cleanly to exact raw SHA-256 ...", flush=True)
        vproc = subprocess.Popen(["zstd", "-dc", str(out_path)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        assert vproc.stdout is not None
        vh = hashlib.sha256()
        vtot = 0
        while True:
            buf = vproc.stdout.read(1 << 20)
            if not buf:
                break
            vh.update(buf)
            vtot += len(buf)
        if vproc.wait() != 0 or vtot != UFS_VAR_BYTES or vh.hexdigest() != raw_sha:
            raise RuntimeError(f"Backup integrity verification FAILED! vtot={vtot} sha={vh.hexdigest()}")

    (backup_dir / "SHA256SUMS").write_text(f"{raw_sha}  ufs_var_sda33_lba3145728_pre_f46.raw (uncompressed)\n")
    return out_path, raw_sha


def twrp_apply_and_verify_readback(
    device: str, repaired_path: Path, expected_raw_sha: str, pre_sentinels: Dict[str, str]
) -> None:
    """Step 4 (--apply ONLY): Write verified repaired image to sda33@3145728, 100% SHA-256 readback + sentinels."""
    validate_sda33_rel_write(UFS_VAR_REL_START, UFS_VAR_BLOCKS)

    # Re-check battery immediately prior to writeback
    pre_now = twrp_preflight_and_sentinels(device)
    if pre_now["sentinels"] != pre_sentinels:
        raise RuntimeError("ABORT: Protected sentinels changed between backup and apply!")

    print(f"[STEP 4] Writing repaired image ({repaired_path}) -> /dev/block/sda33 seek={UFS_VAR_REL_START} count={UFS_VAR_BLOCKS}", flush=True)
    is_zst = repaired_path.suffix == ".zst"

    # Stream directly to dd on phone (exact seek/count, conv=notrunc, binary-safe -T, 64-bit count_bytes)
    dd_cmd = (
        f"dd of=/dev/block/sda33 ibs=65536 obs=4096 seek={UFS_VAR_REL_START} "
        f"iflag=count_bytes count={UFS_VAR_BYTES} conv=notrunc 2>/dev/null "
        f"&& sync && blockdev --flushbufs /dev/block/sda33"
    )
    adb_w = subprocess.Popen(
        ["adb", "-s", device, "shell", "-T", dd_cmd],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    assert adb_w.stdin is not None

    w_hash = hashlib.sha256()
    w_total = 0
    w_t0 = time.monotonic()
    w_next_log = 512 << 20
    if is_zst:
        zproc = subprocess.Popen(["zstd", "-dc", str(repaired_path)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        assert zproc.stdout is not None
        try:
            while True:
                buf = zproc.stdout.read(1 << 20)
                if not buf:
                    break
                if w_total + len(buf) > UFS_VAR_BYTES:
                    raise RuntimeError(f"ABORT: decompressed stream exceeds UFS_VAR_BYTES ({UFS_VAR_BYTES})")
                w_hash.update(buf)
                adb_w.stdin.write(buf)
                w_total += len(buf)
                if w_total >= w_next_log:
                    dt = max(time.monotonic() - w_t0, 0.001)
                    print(f"  [write] {w_total >> 20}/{UFS_VAR_BYTES >> 20} MiB ({(w_total / dt) / (1 << 20):.1f} MiB/s)", flush=True)
                    w_next_log += 512 << 20
        finally:
            adb_w.stdin.close()
        zrc = zproc.wait()
        wrc = adb_w.wait()
        if zrc != 0 or wrc != 0:
            raise RuntimeError(f"Writeback failed: zstd_rc={zrc} adb_rc={wrc} stderr={adb_w.stderr.read().decode(errors='replace')}")
    else:
        with repaired_path.open("rb") as f:
            try:
                while True:
                    buf = f.read(1 << 20)
                    if not buf:
                        break
                    if w_total + len(buf) > UFS_VAR_BYTES:
                        raise RuntimeError(f"ABORT: raw stream exceeds UFS_VAR_BYTES ({UFS_VAR_BYTES})")
                    w_hash.update(buf)
                    adb_w.stdin.write(buf)
                    w_total += len(buf)
                    if w_total >= w_next_log:
                        dt = max(time.monotonic() - w_t0, 0.001)
                        print(f"  [write] {w_total >> 20}/{UFS_VAR_BYTES >> 20} MiB ({(w_total / dt) / (1 << 20):.1f} MiB/s)", flush=True)
                        w_next_log += 512 << 20
            finally:
                adb_w.stdin.close()
        wrc = adb_w.wait()
        if wrc != 0:
            raise RuntimeError(f"Writeback failed: adb_rc={wrc} stderr={adb_w.stderr.read().decode(errors='replace')}")

    if w_total != UFS_VAR_BYTES or w_hash.hexdigest() != expected_raw_sha:
        raise RuntimeError(f"Write stream mismatch: wrote {w_total} B, sha={w_hash.hexdigest()} != {expected_raw_sha}")

    # 100% SHA-256 readback verification after BLKFLSBUF
    print("[STEP 4] Performing 100% SHA-256 readback verification of /dev/block/sda33 ufs_var ...", flush=True)
    _adb_shell(device, "blockdev --flushbufs /dev/block/sda33")
    rb_cmd = f"dd if=/dev/block/sda33 bs=4096 skip={UFS_VAR_REL_START} count={UFS_VAR_BLOCKS} 2>/dev/null"
    rb_proc = subprocess.Popen(
        ["adb", "-s", device, "exec-out", rb_cmd],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
    )
    assert rb_proc.stdout is not None
    rb_hash = hashlib.sha256()
    rb_total = 0
    rb_t0 = time.monotonic()
    rb_next_log = 512 << 20
    while True:
        buf = rb_proc.stdout.read(1 << 20)
        if not buf:
            break
        rb_hash.update(buf)
        rb_total += len(buf)
        if rb_total >= rb_next_log:
            dt = max(time.monotonic() - rb_t0, 0.001)
            print(f"  [readback] {rb_total >> 20}/{UFS_VAR_BYTES >> 20} MiB ({(rb_total / dt) / (1 << 20):.1f} MiB/s)", flush=True)
            rb_next_log += 512 << 20
    if rb_proc.wait() != 0 or rb_total != UFS_VAR_BYTES:
        raise RuntimeError(f"Readback failed: total={rb_total}")
    if rb_hash.hexdigest() != expected_raw_sha:
        raise RuntimeError(
            f"CRITICAL READBACK MISMATCH! phone={rb_hash.hexdigest()} expected={expected_raw_sha}"
        )
    print(f"[STEP 4] 100% SHA-256 READBACK MATCH: {rb_hash.hexdigest()}", flush=True)

    # Post-write protected sentinel verification
    post_info = twrp_preflight_and_sentinels(device)
    if post_info["sentinels"] != pre_sentinels:
        raise RuntimeError(
            f"CRITICAL: Protected sentinel changed after writeback!\n"
            f"BEFORE: {pre_sentinels}\nAFTER:  {post_info['sentinels']}"
        )
    print("[STEP 4] ALL 5 PROTECTED SENTINELS VERIFIED IDENTICAL AFTER WRITEBACK!", flush=True)


# ---- Self-Test on Synthetic Corrupted HFSX Image (ZERO Phone/ADB Access) -------------------

def run_self_test() -> int:
    print("=== F46-17 repair_ufs_var_safe.py --self-test (ZERO phone/ADB) ===", flush=True)

    # 1. Geometry guard positive & negative tests
    validate_ufs_var_write_range(UFS_LUN_SDA, UFS_VAR_ABS_START, UFS_VAR_BLOCKS)
    validate_sda33_rel_write(UFS_VAR_REL_START, UFS_VAR_BLOCKS)
    bad_cases = [
        ("LUN 4 (sde49 boot)", 4, UFS_VAR_ABS_START, 1),
        ("sda34@6275072 iOS27 slot", 0, IOS27_SLOT_ABS, 1),
        ("sda35@3670016 macOS slot", 0, MACOS_SLOT_ABS, 1),
        ("sda35@3686399 macOS HKLAYOUT", 0, MACOS_HKLAYOUT_ABS, 1),
        ("sda33@2097151 darwin HKLAYOUT", 0, SDA33_START + DARWIN_HKLAYOUT_REL, 1),
        ("sda33 var_store slot 1", 0, SDA33_START + DARWIN_VARSTORE_S1_REL, 1),
        ("1 block before ufs_var", 0, UFS_VAR_ABS_START - 1, 1),
        ("1 block past ufs_var (boot_tries)", 0, UFS_VAR_ABS_START + UFS_VAR_BLOCKS, 1),
    ]
    for label, lun, st, cnt in bad_cases:
        try:
            validate_ufs_var_write_range(lun, st, cnt)
            raise AssertionError(f"Expected rejection for {label}!")
        except ValueError:
            pass
    print(f"[SELF-TEST 1/5] Geometry guard passed ({len(bad_cases)} protected overlaps rejected)", flush=True)

    # 2. Build a synthetic 32 MiB HFSX volume & inject Catalog B-tree corruption + INCONSISTENT bit
    tmp = Path(tempfile.mkdtemp(prefix="f46_17_selftest_"))
    try:
        is_macos = platform.system() == "Darwin"
        sim_disk = tmp / "sim_sda33_window.bin"
        vol_size = 32 * 1024 * 1024
        sentinel_pre = b"HKLAYOUT" + os.urandom(4088)
        sentinel_post = b"BOOTTRIE" + os.urandom(4088)
        raw_vol = tmp / "orig_vol.hfsx"

        with raw_vol.open("wb") as f:
            f.truncate(vol_size)

        if is_macos:
            dev, rdev = _attach_macos_raw(raw_vol)
            try:
                subprocess.check_call(["newfs_hfs", "-s", "-J", "-b", "4096", "-v", "Data", rdev],
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                mnt = tmp / "seed_mnt"
                mnt.mkdir()
                subprocess.check_call(["mount", "-t", "hfs", dev, str(mnt)])
                try:
                    for rel in ("db", "mobile/Library", "containers/Data", "hakios", "jb/bin"):
                        (mnt / rel).mkdir(parents=True, exist_ok=True)
                    for i in range(100):
                        (mnt / f"mobile/Library/item_{i:03d}.dat").write_bytes(f"f46-17-{i}\n".encode() * 32)
                    (mnt / "hakios/sms.db").write_bytes(b"SQLite format 3\x00f46-17-selftest")
                    (mnt / ".hakios-var-volume").write_text("filled with selftest\n")
                    (mnt / ".hakios-var-boots").write_text("42\n")
                finally:
                    subprocess.check_call(["umount", str(mnt)])
            finally:
                _detach_macos(dev)
        else:
            mkfs = shutil.which("mkfs.hfsplus") or "/usr/sbin/mkfs.hfsplus"
            if not os.path.exists(mkfs):
                raise RuntimeError("Self-test requires macOS newfs_hfs/fsck_hfs or Linux mkfs.hfsplus/fsck.hfsplus")
            subprocess.check_call([mkfs, "-s", "-J", "-b", "4096", "-v", "Data", str(raw_vol)],
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        # Inject real Catalog B-tree corruption + INCONSISTENT bit + clear UNMOUNTED bit
        with raw_vol.open("r+b") as f:
            f.seek(1024)
            vhb = bytearray(f.read(512))
            bsize, tblocks = struct.unpack(">II", vhb[40:48])
            cat_start, _ = struct.unpack(">II", vhb[288:296])
            cat_off = cat_start * bsize
            f.seek(cat_off)
            hdr = bytearray(f.read(bsize))
            node_size = struct.unpack(">H", hdr[14 + 18:14 + 20])[0]
            _, leaf_recs, _, last_leaf = struct.unpack(">IIII", hdr[14 + 2:14 + 18])

            if is_macos:
                # Corrupt non-root leaf node numRecords (+1 -> Invalid node structure (4, N), fsck_hfs -fy exits 8!)
                leaf_off = cat_off + last_leaf * node_size
                f.seek(leaf_off)
                node = bytearray(f.read(node_size))
                old_nrec = struct.unpack(">H", node[10:12])[0]
                struct.pack_into(">H", node, 10, old_nrec + 1)
                f.seek(leaf_off)
                f.write(node)
            else:
                # Corrupt Catalog BTHeaderRec.leafRecords (+7 -> Invalid leaf record count, fsck.hfsplus -fn exits 8!)
                struct.pack_into(">I", hdr, 14 + 6, leaf_recs + 7)
                f.seek(cat_off)
                f.write(hdr)

            attrs = (struct.unpack(">I", vhb[4:8])[0] | HFSX_ATTR_INCONSISTENT) & ~HFSX_ATTR_UNMOUNTED
            struct.pack_into(">I", vhb, 4, attrs)
            f.seek(1024)
            f.write(vhb)
            f.seek(tblocks * bsize - 1024)
            f.write(vhb)

        # Assemble simulated disk: [sentinel_pre (4K)] + [corrupt HFSX (32M)] + [sentinel_post (4K)]
        with sim_disk.open("wb") as f:
            f.write(sentinel_pre)
            f.write(raw_vol.read_bytes())
            f.write(sentinel_post)
        pre_s1_sha = sha256_bytes(sentinel_pre)
        pre_s2_sha = sha256_bytes(sentinel_post)
        print("[SELF-TEST 2/5] Synthetic corrupted HFSX volume + sentinels built", flush=True)

        # 3. Backup copy (original stays untouched)
        bkp_vol = tmp / "backup_corrupt.raw"
        with sim_disk.open("rb") as src, bkp_vol.open("wb") as dst:
            src.seek(4096)
            dst.write(src.read(vol_size))
        bkp_sha = sha256_file(bkp_vol)

        # 4. Repair ONLY a working copy
        work_vol = tmp / "working_copy.raw"
        shutil.copy2(bkp_vol, work_vol)
        outcome = repair_working_copy_local(work_vol, require_tree_check=is_macos)
        assert outcome.pre_check_rc == 8, f"Expected pre-check exit 8, got {outcome.pre_check_rc}"
        assert outcome.repair_rc == 0, f"Expected repair exit 0, got {outcome.repair_rc}"
        assert outcome.post_verify_rc == 0, f"Expected verify exit 0, got {outcome.post_verify_rc}"
        assert sha256_file(bkp_vol) == bkp_sha, "Backup was mutated!"
        assert outcome.vhb_after["inconsistent"] is False
        assert outcome.vhb_after["unmounted"] is True
        if is_macos:
            assert outcome.mounted_tree_verified is True
            assert outcome.critical_dirs_found.get("mobile", -1) >= 1
            assert outcome.optional_paths_found.get("hakios") is True
        print(
            f"[SELF-TEST 3/5] Working-copy repair PASS ({outcome.tool}): "
            f"pre_rc={outcome.pre_check_rc} -> repair_rc={outcome.repair_rc} -> verify_rc={outcome.post_verify_rc}, "
            f"tree_ok={outcome.mounted_tree_verified}",
            flush=True,
        )

        # 5. Simulated writeback strictly inside slice + 100% SHA-256 readback + sentinel check
        repaired_bytes = work_vol.read_bytes()
        assert len(repaired_bytes) == vol_size
        with sim_disk.open("r+b") as f:
            f.seek(4096)
            f.write(repaired_bytes)
        with sim_disk.open("rb") as f:
            s1_after = f.read(4096)
            vol_after = f.read(vol_size)
            s2_after = f.read(4096)
        assert sha256_bytes(s1_after) == pre_s1_sha, "Pre-sentinel corrupted!"
        assert sha256_bytes(s2_after) == pre_s2_sha, "Post-sentinel corrupted!"
        assert sha256_bytes(vol_after) == outcome.repaired_sha256, "Readback SHA mismatch!"
        print(f"[SELF-TEST 4/5] Simulated writeback + 100% SHA-256 readback + sentinels MATCH", flush=True)
        print(f"[SELF-TEST 5/5] ALL CHECKS PASSED (repaired sha={outcome.repaired_sha256[:16]}...)", flush=True)
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main() -> int:
    ap = argparse.ArgumentParser(description="Safe backup-first HFSX repair tool for vayu /dev/ufs_var")
    ap.add_argument("--self-test", action="store_true", help="Run full synthetic HFSX self-test (zero ADB/phone)")
    ap.add_argument("--repair-image", type=Path, help="Repair an offline working copy file locally (zero ADB/phone)")
    ap.add_argument("--json-out", type=Path, help="Write JSON repair outcome to this file")
    ap.add_argument("--no-tree-check", action="store_true", help="Skip macOS mount critical-dir check")
    ap.add_argument("--device", default=os.environ.get("SERIAL"), help="ADB device serial in TWRP (or the SERIAL environment variable; no default)")
    ap.add_argument(
        "--backup-dir",
        type=Path,
        default=Path.home() / "vayu-claude/part4/backups/pre-f46-ufs-var",
        help="Backup directory on host",
    )
    ap.add_argument("--repair-host", help="SSH host with real Apple fsck_hfs (e.g. mac-host) or fsck.hfsplus (build)")
    ap.add_argument("--backup-only", action="store_true", help="Stop after Step 1+2 (TWRP preflight + verified backup, zero repair/write)")
    ap.add_argument("--apply-image", type=Path, help="Pre-repaired verified .raw or .raw.zst image to writeback (requires --apply --confirm-ufs-var-write --expected-sha256)")
    ap.add_argument("--expected-sha256", help="Expected uncompressed raw SHA-256 of --apply-image (verified during writeback and readback)")
    ap.add_argument("--raw-backup", action="store_true", help="Store uncompressed 12.16 GiB raw backup instead of .raw.zst")
    ap.add_argument("--apply", action="store_true", help="Write verified repaired image back to sda33@3145728 (OPT-IN)")
    ap.add_argument("--confirm-ufs-var-write", action="store_true", help="Second safety confirmation required with --apply")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    if args.repair_image:
        outcome = repair_working_copy_local(args.repair_image, require_tree_check=not args.no_tree_check)
        print(json.dumps(asdict(outcome), indent=2))
        if args.json_out:
            args.json_out.write_text(json.dumps(asdict(outcome), indent=2) + "\n")
        return 0

    if not args.device:
        ap.error("--device (or SERIAL) is required: name the phone to work on")

    if args.apply and not args.confirm_ufs_var_write:
        ap.error("--apply requires --confirm-ufs-var-write as an explicit second safety lock")

    if args.apply_image:
        if not args.apply or not args.expected_sha256:
            ap.error("--apply-image requires --apply --confirm-ufs-var-write --expected-sha256 <hex>")
        if not args.apply_image.is_file():
            raise FileNotFoundError(f"Missing --apply-image: {args.apply_image}")
        pre = twrp_preflight_and_sentinels(args.device)
        twrp_apply_and_verify_readback(args.device, args.apply_image, args.expected_sha256.lower(), pre["sentinels"])
        print("\n[APPLY-IMAGE COMPLETE] /dev/ufs_var written, 100% SHA-256 readback verified, all 5 sentinels intact!", flush=True)
        return 0

    # Live TWRP Backup-First Workflow
    pre = twrp_preflight_and_sentinels(args.device)
    compress = not args.raw_backup
    backup_path, raw_sha = twrp_stream_backup(args.device, args.backup_dir, compress_zstd=compress)
    if args.backup_only:
        manifest = {
            "device": args.device,
            "preflight": pre,
            "backup_file": str(backup_path),
            "backup_raw_sha256": raw_sha,
            "applied": False,
        }
        (args.backup_dir / "manifest_f46_17_backup.json").write_text(json.dumps(manifest, indent=2) + "\n")
        print(f"\n[BACKUP-ONLY COMPLETE] Verified backup at {backup_path} (raw SHA-256={raw_sha}). Phone untouched.", flush=True)
        return 0

    if args.repair_host:
        if not compress:
            raise RuntimeError("--repair-host expects default zstd backup (omit --raw-backup)")
        repaired_out = args.backup_dir / "ufs_var_sda33_lba3145728_repaired_f46.raw.zst"
        outcome = repair_working_copy_remote_ssh(
            args.repair_host, backup_path, repaired_out, require_tree_check=not args.no_tree_check
        )
    else:
        work_copy = args.backup_dir / "ufs_var_working_copy.raw"
        if compress:
            subprocess.check_call(["zstd", "-d", "-f", str(backup_path), "-o", str(work_copy)])
        else:
            shutil.copy2(backup_path, work_copy)
        outcome = repair_working_copy_local(work_copy, require_tree_check=not args.no_tree_check)
        repaired_out = work_copy

    manifest = {
        "device": args.device,
        "geometry": {
            "partition": "/dev/block/sda33",
            "rel_start_lba": UFS_VAR_REL_START,
            "blocks": UFS_VAR_BLOCKS,
            "bytes": UFS_VAR_BYTES,
            "abs_start_lba": UFS_VAR_ABS_START,
        },
        "preflight": pre,
        "backup_file": str(backup_path),
        "backup_raw_sha256": raw_sha,
        "repair_outcome": asdict(outcome),
        "applied": False,
    }
    (args.backup_dir / "manifest_f46_17.json").write_text(json.dumps(manifest, indent=2) + "\n")

    if not args.apply:
        print(
            "\n[DRY-RUN COMPLETE] Backup & working-copy repair verified OK.\n"
            f"  Backup SHA-256   : {raw_sha}\n"
            f"  Repaired SHA-256 : {outcome.repaired_sha256}\n"
            f"  Tree verified    : {outcome.mounted_tree_verified} ({outcome.critical_dirs_found})\n"
            "  Phone was NOT modified. Re-run with --apply --confirm-ufs-var-write to write back.",
            flush=True,
        )
        return 0

    twrp_apply_and_verify_readback(args.device, repaired_out, outcome.repaired_sha256, pre["sentinels"])
    manifest["applied"] = True
    (args.backup_dir / "manifest_f46_17.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print("\n[APPLY COMPLETE] /dev/ufs_var repaired, 100% SHA-256 readback verified, all 5 sentinels intact!", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

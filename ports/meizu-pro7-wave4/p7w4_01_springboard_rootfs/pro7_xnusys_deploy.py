#!/usr/bin/env python3
"""pro7_xnusys_deploy.py — Safe host-side TWRP/adb deployment helper for
Meizu PRO 7 Standard (M1792L / pro7s) `xnusys` iOS 16.5 SpringBoard APFS rootfs.

SAFETY INVARIANTS (HARD-ENFORCED):
  1. Mandatory `-s` / `--serial <PRO7_SERIAL>` — refuses to run without it.
  2. Hard-blocks forbidden fleet/placeholder serials (case-insensitive):
       0123456789ABCDEF and every serial listed in FORBIDDEN_SERIALS.
  3. Supported modes ONLY:
       --mode dry-run        Validate image & serial, print planned adb commands, execute NOTHING.
       --mode userdata-file  Push validated NXSB APFS image to `/data/hakios/pro7_xnusys.apfs`
                             with ZERO partition-table / GPT edits and mandatory SHA-256 readback.
  4. Hard-refuses ANY `fastboot` / `fastboot flash` command and ANY write targeting
     protected partitions or raw block devices (`boot`, `lk`, `lk2`, `preloader`,
     `nvram`, `nvdata`, `nvcfg`, `tee1`, `tee2`, `proinfo`, `seccfg`, `secro`,
     `protect1`, `protect2`, `md1img`, `md1dsp`, `recovery`, `/dev/block/*`, `/dev/mmcblk*`).
  5. Atomic remote deployment: stages to `.pro7_xnusys.apfs.tmp`, verifies remote
     SHA-256 against local SHA-256, deletes temp file & fails on mismatch, otherwise
     atomically renames to `/data/hakios/pro7_xnusys.apfs`, syncs, and runs final readback.

Pure Python 3 stdlib.
"""
from __future__ import annotations

import argparse
import dataclasses
import hashlib
import json
import os
import posixpath
import re
import shlex
import subprocess
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

NX_MAGIC = b"NXSB"
APFS_BLOCK_SIZE = 4096

# Serials that must never be touched, lowercase: the generic one, plus your own list from
# FORBIDDEN_SERIALS (comma separated, no default)
FORBIDDEN_SERIALS = frozenset({"0123456789abcdef"}) | frozenset(
    s.strip().lower() for s in os.environ.get("FORBIDDEN_SERIALS", "").split(",") if s.strip()
)

# Protected partitions / raw device prefixes that MUST NEVER be written
PROTECTED_PARTITIONS = frozenset({
    "boot", "lk", "lk2", "preloader", "nvram", "nvdata", "nvcfg",
    "tee1", "tee2", "proinfo", "seccfg", "secro", "protect1", "protect2",
    "md1img", "md1dsp", "md3img", "spmfw", "scp1", "scp2", "recovery",
    "system", "vendor", "userdata", "gpt", "pgpt", "sgpt",
})

ALLOWED_REMOTE_PREFIXES: Tuple[str, ...] = (
    "/data/hakios/",
    "/sdcard/hakios/",
)

DEFAULT_REMOTE_PATH = "/data/hakios/pro7_xnusys.apfs"
MIN_FREE_HEADROOM_BYTES = 256 * 1024 * 1024  # keep >= 256 MiB free on /data

_SERIAL_RE = re.compile(r"^[A-Za-z0-9._:-]{4,64}$")
_SHA256_RE = re.compile(r"\b([0-9a-fA-F]{64})\b")
_FORBIDDEN_DEV_RE = re.compile(r"(?i)(?:/dev/block/|/dev/mmcblk|/dev/sd[a-z]|by-name/)")


class SafetyError(ValueError):
    """Raised whenever a device/partition/serial/command safety guard triggers."""


class DeployError(RuntimeError):
    """Raised when an adb transfer, free-space check, or SHA-256 readback fails."""


@dataclasses.dataclass
class CmdResult:
    returncode: int
    stdout: str
    stderr: str


@dataclasses.dataclass
class DeployReport:
    serial: str
    mode: str
    image_path: str
    image_bytes: int
    local_sha256: str
    remote_path: str
    remote_sha256: Optional[str] = None
    device_state: Optional[str] = None
    data_free_bytes: Optional[int] = None
    planned_commands: List[List[str]] = dataclasses.field(default_factory=list)
    executed_commands: List[List[str]] = dataclasses.field(default_factory=list)
    ok: bool = False
    error: Optional[str] = None


def validate_serial(serial: Optional[str]) -> str:
    """Require explicit -s/--serial and hard-block forbidden fleet serials."""
    if serial is None:
        raise SafetyError("missing mandatory -s / --serial <PRO7_SERIAL>")
    s = serial.strip()
    if not s:
        raise SafetyError("empty --serial is not permitted")
    if s.lower() in FORBIDDEN_SERIALS:
        raise SafetyError(
            f"REFUSED: serial '{s}' is in hard-blocked FORBIDDEN_SERIALS "
            "(never touch vayu / non-PRO7 / placeholder devices)"
        )
    if not _SERIAL_RE.match(s):
        raise SafetyError(f"invalid serial format: '{s}'")
    return s


def validate_remote_path(remote_path: str) -> str:
    """Allow deployment ONLY to a clean regular file under /data/hakios/ or /sdcard/hakios/."""
    if not remote_path or "\n" in remote_path or "\r" in remote_path or "\x00" in remote_path:
        raise SafetyError(f"invalid remote path: {remote_path!r}")
    if ".." in remote_path.split("/"):
        raise SafetyError(f"REFUSED: path traversal in remote path: {remote_path}")
    norm = posixpath.normpath(remote_path)
    if _FORBIDDEN_DEV_RE.search(norm):
        raise SafetyError(f"REFUSED: raw block device target forbidden: {norm}")
    # Explicitly reject protected partition names anywhere in path
    parts_low = {p.lower() for p in norm.strip("/").split("/") if p}
    hit_part = sorted(parts_low & (PROTECTED_PARTITIONS - {"userdata"}))
    if hit_part:
        raise SafetyError(f"REFUSED: protected partition name {hit_part} in target path: {norm}")
    if not any(norm.startswith(pref) for pref in ALLOWED_REMOTE_PREFIXES):
        raise SafetyError(
            f"REFUSED: remote path '{norm}' must live under one of {ALLOWED_REMOTE_PREFIXES} "
            "(ZERO partition table or system writes permitted)"
        )
    if norm.endswith("/") or posixpath.basename(norm) in ("", ".", ".."):
        raise SafetyError(f"remote path must be a filename, not directory: {norm}")
    return norm


def validate_apfs_image(image_path: Path) -> Tuple[int, str]:
    """Verify local APFS image exists, has valid NXSB magic at offset 32, and compute SHA-256."""
    if not image_path.is_file():
        raise SafetyError(f"APFS image not found: {image_path}")
    size = image_path.stat().st_size
    if size < APFS_BLOCK_SIZE:
        raise SafetyError(f"APFS image too small ({size} B < {APFS_BLOCK_SIZE} B): {image_path}")
    with image_path.open("rb") as f:
        hdr = f.read(64)
    if hdr[32:36] != NX_MAGIC:
        raise SafetyError(f"Image missing APFS NXSB magic at offset 32 (got {hdr[32:36]!r}): {image_path}")
    h = hashlib.sha256()
    with image_path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return size, h.hexdigest()


def check_command_safety(argv: Sequence[str]) -> None:
    """Hard-block ANY fastboot command, raw block write, dd to block dev, or protected partition write."""
    if not argv:
        raise SafetyError("REFUSED: empty command")
    exe = os.path.basename(argv[0]).lower()
    joined = " ".join(argv)
    joined_low = joined.lower()

    # 1. NEVER allow fastboot (especially fastboot flash / erase / oem / format)
    if exe == "fastboot" or "fastboot flash" in joined_low or "fastboot erase" in joined_low:
        raise SafetyError(f"REFUSED: fastboot/flash operations are strictly forbidden: {argv}")

    # 2. Only adb is permitted as host transport
    if exe != "adb":
        raise SafetyError(f"REFUSED: unexpected executable '{exe}' (only adb is permitted)")

    # 3. NEVER allow writes to raw block devices or protected partitions
    if _FORBIDDEN_DEV_RE.search(joined):
        raise SafetyError(f"REFUSED: raw block device access is forbidden: {argv}")

    # 4. NEVER allow dd/sgdisk/parted/fdisk/mke2fs/mkfs/flash_image in adb shell
    if "shell" in argv:
        shell_idx = argv.index("shell")
        shell_str = " ".join(argv[shell_idx + 1:])
        for dangerous in ("dd ", "sgdisk", "parted", "fdisk", "gdisk", "flash_image", "mkfs", "mke2fs"):
            if dangerous in shell_str.lower():
                raise SafetyError(f"REFUSED: dangerous partition/raw-write command '{dangerous.strip()}': {argv}")
        for part in ("preloader", "nvram", "proinfo", "tee1", "tee2", "seccfg", "secro", "lk2", "boot"):
            if re.search(rf"(?:^|[\s/=])(?:/dev/[^ ]*)?{part}(?:$|[\s/])", shell_str.lower()):
                raise SafetyError(f"REFUSED: protected partition '{part}' referenced in shell command: {argv}")


class SafeAdbRunner:
    """Thin injectable subprocess runner enforcing hard flash/partition safety guards."""

    def __init__(self, dry_run: bool = False) -> None:
        self.dry_run = dry_run
        self.history: List[List[str]] = []

    def run(self, argv: Sequence[str], timeout: float = 600.0) -> CmdResult:
        cmd = list(argv)
        check_command_safety(cmd)
        self.history.append(cmd)
        if self.dry_run:
            return CmdResult(0, "", "")
        proc = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
        return CmdResult(proc.returncode, proc.stdout, proc.stderr)


def parse_df_k_avail_bytes(df_output: str) -> Optional[int]:
    """Parse available bytes from `df -k /data` (supports GNU, toybox, and busybox formats)."""
    lines = [ln.strip() for ln in df_output.splitlines() if ln.strip()]
    if len(lines) < 2:
        return None
    # Join wrapped lines (busybox sometimes wraps long device names onto 2 lines)
    data_tokens: List[str] = []
    for ln in lines[1:]:
        data_tokens.extend(ln.split())
    # Standard columns: Filesystem 1K-blocks Used Available Use% Mounted-on
    # Find the token immediately preceding the percentage column (e.g. '42%')
    for i, tok in enumerate(data_tokens):
        if tok.endswith("%") and i >= 1 and data_tokens[i - 1].isdigit():
            return int(data_tokens[i - 1]) * 1024
    # Fallback: 4th column if numeric
    if len(data_tokens) >= 4 and data_tokens[3].isdigit():
        return int(data_tokens[3]) * 1024
    return None


def parse_sha256_output(text: str) -> Optional[str]:
    m = _SHA256_RE.search(text)
    return m.group(1).lower() if m else None


def deploy_xnusys_image(
    serial: str,
    image_path: Path,
    mode: str = "dry-run",
    remote_path: str = DEFAULT_REMOTE_PATH,
    extra_files: Sequence[Path] = (),
    runner: Optional[SafeAdbRunner] = None,
    min_headroom_bytes: int = MIN_FREE_HEADROOM_BYTES,
) -> DeployReport:
    """Validate and (in userdata-file mode) safely push APFS image via TWRP/adb with SHA-256 readback."""
    if mode not in ("dry-run", "userdata-file"):
        raise SafetyError(f"Unsupported deploy mode: {mode} (only 'dry-run' and 'userdata-file' permitted)")

    clean_serial = validate_serial(serial)
    clean_remote = validate_remote_path(remote_path)
    img_bytes, local_sha = validate_apfs_image(image_path)

    remote_dir = posixpath.dirname(clean_remote)
    remote_base = posixpath.basename(clean_remote)
    remote_tmp = posixpath.join(remote_dir, f".{remote_base}.tmp")
    validate_remote_path(remote_tmp)

    sha_cmd_str = (
        f"(sha256sum {shlex.quote(remote_tmp)} 2>/dev/null || "
        f"toybox sha256sum {shlex.quote(remote_tmp)})"
    )
    final_sha_cmd_str = (
        f"(sha256sum {shlex.quote(clean_remote)} 2>/dev/null || "
        f"toybox sha256sum {shlex.quote(clean_remote)})"
    )

    planned: List[List[str]] = [
        ["adb", "-s", clean_serial, "get-state"],
        ["adb", "-s", clean_serial, "shell", "df -k /data"],
        ["adb", "-s", clean_serial, "shell", f"mkdir -p {shlex.quote(remote_dir)}"],
        ["adb", "-s", clean_serial, "push", str(image_path), remote_tmp],
        ["adb", "-s", clean_serial, "shell", sha_cmd_str],
        ["adb", "-s", clean_serial, "shell", f"mv -f {shlex.quote(remote_tmp)} {shlex.quote(clean_remote)} && sync"],
        ["adb", "-s", clean_serial, "shell", final_sha_cmd_str],
    ]
    for ef in extra_files:
        if ef.is_file():
            dst_ef = validate_remote_path(posixpath.join(remote_dir, ef.name))
            planned.append(["adb", "-s", clean_serial, "push", str(ef), dst_ef])

    # Pre-validate every planned command against safety guards
    for cmd in planned:
        check_command_safety(cmd)

    report = DeployReport(
        serial=clean_serial,
        mode=mode,
        image_path=str(image_path),
        image_bytes=img_bytes,
        local_sha256=local_sha,
        remote_path=clean_remote,
        planned_commands=planned,
    )

    if mode == "dry-run":
        report.ok = True
        return report

    adb = runner if runner is not None else SafeAdbRunner(dry_run=False)

    # 1. Verify target device state (recovery = TWRP, device = rooted Android)
    st = adb.run(["adb", "-s", clean_serial, "get-state"], timeout=15.0)
    state_str = st.stdout.strip()
    report.device_state = state_str
    if st.returncode != 0 or state_str not in ("recovery", "device"):
        report.executed_commands = list(adb.history)
        report.error = f"adb device '{clean_serial}' not ready (rc={st.returncode}, state={state_str!r}, stderr={st.stderr.strip()!r})"
        raise DeployError(report.error)

    # 2. Verify free space on /data before pushing multi-GB APFS image
    df_res = adb.run(["adb", "-s", clean_serial, "shell", "df -k /data"], timeout=15.0)
    avail = parse_df_k_avail_bytes(df_res.stdout)
    report.data_free_bytes = avail
    needed = img_bytes + min_headroom_bytes
    if df_res.returncode != 0 or avail is None:
        report.executed_commands = list(adb.history)
        report.error = f"Failed to query /data free space: rc={df_res.returncode} out={df_res.stdout!r}"
        raise DeployError(report.error)
    if avail < needed:
        report.executed_commands = list(adb.history)
        report.error = (
            f"Insufficient free space on /data: avail={avail} B < needed={needed} B "
            f"(image={img_bytes} B + headroom={min_headroom_bytes} B)"
        )
        raise DeployError(report.error)

    # 3. Create /data/hakios directory
    mk_res = adb.run(["adb", "-s", clean_serial, "shell", f"mkdir -p {shlex.quote(remote_dir)}"], timeout=15.0)
    if mk_res.returncode != 0:
        report.executed_commands = list(adb.history)
        report.error = f"mkdir -p {remote_dir} failed: {mk_res.stderr.strip() or mk_res.stdout.strip()}"
        raise DeployError(report.error)

    # 4. Push image to temporary staging file
    push_res = adb.run(["adb", "-s", clean_serial, "push", str(image_path), remote_tmp], timeout=1800.0)
    if push_res.returncode != 0:
        adb.run(["adb", "-s", clean_serial, "shell", f"rm -f {shlex.quote(remote_tmp)}"], timeout=15.0)
        report.executed_commands = list(adb.history)
        report.error = f"adb push failed: {push_res.stderr.strip() or push_res.stdout.strip()}"
        raise DeployError(report.error)

    # 5. Verify remote SHA-256 of staged file before atomic promotion
    v1 = adb.run(["adb", "-s", clean_serial, "shell", sha_cmd_str], timeout=300.0)
    staged_sha = parse_sha256_output(v1.stdout)
    if v1.returncode != 0 or staged_sha != local_sha:
        adb.run(["adb", "-s", clean_serial, "shell", f"rm -f {shlex.quote(remote_tmp)}"], timeout=15.0)
        report.remote_sha256 = staged_sha
        report.executed_commands = list(adb.history)
        report.error = (
            f"SHA-256 readback MISMATCH (temp file deleted): "
            f"local={local_sha}, remote={staged_sha!r}"
        )
        raise DeployError(report.error)

    # 6. Atomically move into place & sync
    mv_res = adb.run(
        ["adb", "-s", clean_serial, "shell", f"mv -f {shlex.quote(remote_tmp)} {shlex.quote(clean_remote)} && sync"],
        timeout=60.0,
    )
    if mv_res.returncode != 0:
        report.executed_commands = list(adb.history)
        report.error = f"Atomic rename failed: {mv_res.stderr.strip() or mv_res.stdout.strip()}"
        raise DeployError(report.error)

    # 7. Final post-rename SHA-256 readback verification
    v2 = adb.run(["adb", "-s", clean_serial, "shell", final_sha_cmd_str], timeout=300.0)
    final_sha = parse_sha256_output(v2.stdout)
    report.remote_sha256 = final_sha
    if v2.returncode != 0 or final_sha != local_sha:
        report.executed_commands = list(adb.history)
        report.error = f"Final SHA-256 readback failed: local={local_sha}, remote={final_sha!r}"
        raise DeployError(report.error)

    # 8. Optional companion metadata files (manifest / layout)
    for ef in extra_files:
        if ef.is_file():
            dst_ef = validate_remote_path(posixpath.join(remote_dir, ef.name))
            ef_res = adb.run(["adb", "-s", clean_serial, "push", str(ef), dst_ef], timeout=60.0)
            if ef_res.returncode != 0:
                report.executed_commands = list(adb.history)
                report.error = f"Failed pushing companion file {ef.name}: {ef_res.stderr.strip()}"
                raise DeployError(report.error)

    report.executed_commands = list(adb.history)
    report.ok = True
    return report


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Safe TWRP/adb deployer for Meizu PRO 7 iOS 16.5 SpringBoard xnusys APFS rootfs (ZERO partition edits)."
    )
    ap.add_argument("-s", "--serial", required=True, help="Explicit PRO 7 adb serial (mandatory; blocks fleet serials).")
    ap.add_argument("--image", type=Path, required=True, help="Local NXSB APFS image (pro7_xnusys_full.apfs or overlay).")
    ap.add_argument("--mode", choices=("dry-run", "userdata-file"), default="dry-run",
                    help="dry-run (default) or userdata-file (pushes to /data/hakios/pro7_xnusys.apfs with SHA-256 readback).")
    ap.add_argument("--remote-path", default=DEFAULT_REMOTE_PATH,
                    help=f"Remote userdata file path (default: {DEFAULT_REMOTE_PATH}; restricted to /data/hakios/ or /sdcard/hakios/).")
    ap.add_argument("--companion", type=Path, action="append", default=[],
                    help="Optional companion metadata file to push alongside (e.g. pro7_springboard_manifest.json).")
    ap.add_argument("--json-report", type=Path, default=None, help="Write JSON deploy report.")
    return ap


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        rep = deploy_xnusys_image(
            serial=args.serial,
            image_path=args.image,
            mode=args.mode,
            remote_path=args.remote_path,
            extra_files=args.companion,
        )
    except (SafetyError, DeployError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    if args.json_report is not None:
        args.json_report.parent.mkdir(parents=True, exist_ok=True)
        args.json_report.write_text(json.dumps(dataclasses.asdict(rep), indent=2) + "\n", encoding="utf-8")

    if rep.mode == "dry-run":
        print(
            f"DRY-RUN OK: serial={rep.serial} image={rep.image_path} "
            f"size={rep.image_bytes} B sha256={rep.local_sha256} -> {rep.remote_path}"
        )
        for cmd in rep.planned_commands:
            print("  PLAN:", " ".join(shlex.quote(c) for c in cmd))
    else:
        print(
            f"DEPLOY OK: serial={rep.serial} state={rep.device_state} "
            f"remote={rep.remote_path} size={rep.image_bytes} B sha256={rep.remote_sha256} (VERIFIED)"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

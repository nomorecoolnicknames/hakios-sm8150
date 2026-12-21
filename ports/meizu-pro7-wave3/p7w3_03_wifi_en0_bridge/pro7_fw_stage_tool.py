#!/usr/bin/env python3
"""
pro7_fw_stage_tool.py — Clean-Room Meizu PRO 7 / PRO 7S (MT6757CD / MT6625L)
Wi-Fi & CONSYS Firmware Verifier and Stager for HakiOS (/private/var/meizu-fw/).

Clean-room guarantees:
  - Pure Python 3 standard library only (zero third-party dependencies).
  - ZERO vendor firmware blobs or copyrighted binaries embedded in this tool.
  - Records ONLY filenames, expected sizes, binary header format rules
    (verified against pro7s-kernel-lts44), and known-good SHA-256 verification
    digests observed on Vlad's stock PRO 7S dump.

Supported firmware artifacts:
  1. WIFI_RAM_CODE_6757 (accepted from stock filename WIFI_RAM_CODE_6755 or
     WIFI_RAM_CODE_6757, since MT6757 wlan/gen2 ahb.c maps ChipID 0x6755 ->
     WIFI_RAM_CODE_6755; staged to /private/var/meizu-fw/WIFI_RAM_CODE_6757):
       - FIRMWARE_DIVIDED_DOWNLOAD_T header:
           u4Signature == 0x574B544D ('MTKW')
           u4CRC       == IEEE CRC-32(data[8:])
           1 <= u4NumOfEntries <= 16
           Every FWDL_SECTION_INFO_T (offset, reserved, length, dest_addr)
           must stay strictly inside file bounds and past the header table.
  2. ROMv2_lm_patch_1_0_hdr.bin (required CONSYS ROMv2 patch) and
     ROMv2_lm_patch_1_1_hdr.bin (optional companion):
       - 28-byte WMT_PATCH header (wmt_core.h):
           ucDateTime[16] (ASCII build timestamp)
           ucPLat[4]      (ASCII platform tag, e.g. '1712')
           u2HwVer        (big-endian 0x8A00 on MT6757)
           u2SwVer        (big-endian 0x8A00 on MT6757)
           u4PatchVer     (4 bytes)
         followed by non-empty patch body.
  3. WMT_SOC.cfg (optional CONSYS antenna/co-clock config, ASCII key=value).

Supported input sources:
  - Extracted stock dump directory (e.g. .../pro7s-stock-dump-20261130/ or
    .../system/vendor/firmware/)
  - Raw ext4 system.img (read-only pure-stdlib ext4 superblock/extent/dir reader)
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import sys
import tempfile
import zlib
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

DEFAULT_STAGE_DIR = "/private/var/meizu-fw"

# Verified against pro7s-kernel-lts44/drivers/misc/mediatek/connectivity/wlan/gen2/include/wlan_lib.h
MTK_WIFI_SIGNATURE = 0x574B544D  # Little-endian 'MTKW'
MTK_WIFI_HDR_BASE_SIZE = 16
MTK_WIFI_SECTION_SIZE = 16
MTK_WIFI_MAX_SECTIONS = 16
MTK_WIFI_MIN_SIZE = 64
MTK_WIFI_MAX_SIZE = 2 * 1024 * 1024  # 2 MiB sanity cap

# Verified against pro7s-kernel-lts44/drivers/misc/mediatek/connectivity/common/common_main/core/include/wmt_core.h
WMT_PATCH_HDR_SIZE = 28
WMT_PATCH_MIN_SIZE = 1024
WMT_PATCH_MAX_SIZE = 1 * 1024 * 1024  # 1 MiB sanity cap
WMT_SOC_CFG_MAX_SIZE = 4096

# Android sparse image magic (for clear user guidance when given a sparse image)
ANDROID_SPARSE_MAGIC = 0xED26FF3A

# Ext4 constants (pure stdlib read-only extractor)
EXT4_SUPERBLOCK_OFFSET = 1024
EXT4_SUPER_MAGIC = 0xEF53
EXT4_ROOT_INO = 2
EXT4_EXTENTS_FL = 0x00080000
EXT4_EXTENT_MAGIC = 0xF30A
EXT4_FT_REG_FILE = 1
EXT4_FT_DIR = 2


@dataclass(frozen=True)
class FirmwareSpec:
    stage_name: str
    source_aliases: Tuple[str, ...]
    kind: str  # "wifi_ram", "wmt_patch", "wmt_cfg"
    required: bool
    known_size: int
    known_sha256: str


# Known-good metadata observed on Vlad's stock PRO 7S (MT6757CD) dump (ZERO blobs embedded)
PRO7_STOCK_SPECS: Tuple[FirmwareSpec, ...] = (
    FirmwareSpec(
        stage_name="WIFI_RAM_CODE_6757",
        source_aliases=("WIFI_RAM_CODE_6757", "WIFI_RAM_CODE_6755"),
        kind="wifi_ram",
        required=True,
        known_size=429872,
        known_sha256="8937b1994ce42f2a4ad1696bfd96b2eb93c437ec68e0834872b5d1b41bb7e3af",
    ),
    FirmwareSpec(
        stage_name="ROMv2_lm_patch_1_0_hdr.bin",
        source_aliases=("ROMv2_lm_patch_1_0_hdr.bin",),
        kind="wmt_patch",
        required=True,
        known_size=170171,
        known_sha256="3542d7e806a089dbec84781ca2b9194f2190d4a1e02eb8481d92884a3f2bc308",
    ),
    FirmwareSpec(
        stage_name="ROMv2_lm_patch_1_1_hdr.bin",
        source_aliases=("ROMv2_lm_patch_1_1_hdr.bin",),
        kind="wmt_patch",
        required=False,
        known_size=304384,
        known_sha256="9ebe9cf306227a583ea9e719beabf63e513d01eb1d6aa0ca2f83641734b7f914",
    ),
    FirmwareSpec(
        stage_name="WMT_SOC.cfg",
        source_aliases=("WMT_SOC.cfg",),
        kind="wmt_cfg",
        required=False,
        known_size=80,
        known_sha256="cea0a94b8a88e9c24e6835446ebc3106d7b100c3709ea98e8bb7368689c8a2b5",
    ),
)

SEARCH_SUBDIRS: Tuple[str, ...] = (
    "",
    "vendor/firmware",
    "system/vendor/firmware",
    "etc/firmware",
    "system/etc/firmware",
    "firmware",
)


@dataclass
class ValidationResult:
    stage_name: str
    source_name: str
    kind: str
    size: int
    sha256: str
    sha256_matches_stock: bool
    valid: bool
    errors: List[str] = field(default_factory=list)
    metadata: Dict[str, object] = field(default_factory=dict)


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def validate_safe_filename(name: str) -> bool:
    if not name or len(name) > 128:
        return False
    if "/" in name or "\\" in name or ".." in name:
        return False
    return all(0x20 <= ord(c) < 0x7F for c in name)


def validate_wifi_ram_code(data: bytes) -> Tuple[bool, List[str], Dict[str, object]]:
    errors: List[str] = []
    meta: Dict[str, object] = {}
    total = len(data)
    if total < MTK_WIFI_MIN_SIZE or total > MTK_WIFI_MAX_SIZE:
        errors.append(f"size {total} outside valid range [{MTK_WIFI_MIN_SIZE}, {MTK_WIFI_MAX_SIZE}]")
        return False, errors, meta

    sig, hdr_crc, num_entries, reserved = struct.unpack_from("<IIII", data, 0)
    meta["signature"] = f"0x{sig:08x}"
    meta["header_crc32"] = f"0x{hdr_crc:08x}"
    meta["num_entries"] = num_entries
    meta["reserved"] = f"0x{reserved:08x}"

    if sig != MTK_WIFI_SIGNATURE:
        errors.append(f"invalid signature 0x{sig:08x} (expected 0x{MTK_WIFI_SIGNATURE:08x} 'MTKW')")
        return False, errors, meta

    calc_crc = zlib.crc32(data[8:]) & 0xFFFFFFFF
    meta["computed_crc32"] = f"0x{calc_crc:08x}"
    if calc_crc != hdr_crc:
        errors.append(f"CRC-32 mismatch: header=0x{hdr_crc:08x}, computed=0x{calc_crc:08x}")

    if num_entries < 1 or num_entries > MTK_WIFI_MAX_SECTIONS:
        errors.append(f"invalid section count {num_entries} (expected 1..{MTK_WIFI_MAX_SECTIONS})")
        return False, errors, meta

    table_end = MTK_WIFI_HDR_BASE_SIZE + num_entries * MTK_WIFI_SECTION_SIZE
    if table_end > total:
        errors.append(f"section table end {table_end} exceeds file size {total}")
        return False, errors, meta

    sections: List[Dict[str, object]] = []
    prev_end = table_end
    for idx in range(num_entries):
        off, sec_rsv, length, dest_addr = struct.unpack_from(
            "<IIII", data, MTK_WIFI_HDR_BASE_SIZE + idx * MTK_WIFI_SECTION_SIZE
        )
        sec_end = off + length
        sections.append(
            {
                "index": idx,
                "offset": off,
                "length": length,
                "dest_addr": f"0x{dest_addr:08x}",
                "reserved": sec_rsv,
            }
        )
        if off < table_end or length == 0 or sec_end > total:
            errors.append(
                f"section[{idx}] out of bounds (off={off}, len={length}, total={total}, table_end={table_end})"
            )
        if off < prev_end:
            errors.append(f"section[{idx}] overlaps previous section (off={off} < prev_end={prev_end})")
        prev_end = max(prev_end, sec_end)

    meta["sections"] = sections
    return len(errors) == 0, errors, meta


def validate_wmt_patch(data: bytes) -> Tuple[bool, List[str], Dict[str, object]]:
    errors: List[str] = []
    meta: Dict[str, object] = {}
    total = len(data)
    if total < WMT_PATCH_MIN_SIZE or total > WMT_PATCH_MAX_SIZE:
        errors.append(f"size {total} outside valid range [{WMT_PATCH_MIN_SIZE}, {WMT_PATCH_MAX_SIZE}]")
        return False, errors, meta

    raw_date = data[0:16]
    raw_plat = data[16:20]
    hw_ver_be, sw_ver_be, patch_ver_be = struct.unpack_from(">HHI", data, 20)

    if not all((0x20 <= b < 0x7F) or b in (0x0A, 0x0D, 0x00) for b in raw_date):
        errors.append("WMT_PATCH build date header contains non-ASCII bytes")
    if not all(0x20 <= b < 0x7F for b in raw_plat):
        errors.append("WMT_PATCH platform tag contains non-ASCII bytes")

    date_str = raw_date.decode("ascii", errors="replace").strip("\x00\r\n ")
    plat_str = raw_plat.decode("ascii", errors="replace")
    meta["build_date"] = date_str
    meta["platform"] = plat_str
    meta["hw_ver"] = f"0x{hw_ver_be:04x}"
    meta["sw_ver"] = f"0x{sw_ver_be:04x}"
    meta["patch_ver"] = f"0x{patch_ver_be:08x}"
    meta["payload_size"] = total - WMT_PATCH_HDR_SIZE

    if not date_str or not any(ch.isdigit() for ch in date_str):
        errors.append(f"WMT_PATCH build date looks malformed: {date_str!r}")
    if hw_ver_be == 0 or sw_ver_be == 0:
        errors.append(f"WMT_PATCH hw/sw version cannot be zero (hw=0x{hw_ver_be:04x}, sw=0x{sw_ver_be:04x})")
    if total <= WMT_PATCH_HDR_SIZE:
        errors.append("WMT_PATCH payload is empty")

    return len(errors) == 0, errors, meta


def validate_wmt_cfg(data: bytes) -> Tuple[bool, List[str], Dict[str, object]]:
    errors: List[str] = []
    meta: Dict[str, object] = {}
    total = len(data)
    if total == 0 or total > WMT_SOC_CFG_MAX_SIZE:
        errors.append(f"WMT_SOC.cfg size {total} outside [1, {WMT_SOC_CFG_MAX_SIZE}]")
        return False, errors, meta
    try:
        text = data.decode("ascii")
    except UnicodeDecodeError:
        errors.append("WMT_SOC.cfg is not valid ASCII")
        return False, errors, meta
    keys: List[str] = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        if "=" not in line:
            errors.append(f"malformed config line: {line!r}")
            continue
        k, _ = line.split("=", 1)
        keys.append(k.strip())
    if not keys:
        errors.append("WMT_SOC.cfg contains zero key=value entries")
    meta["keys"] = keys
    return len(errors) == 0, errors, meta


def validate_artifact(spec: FirmwareSpec, source_name: str, data: bytes, strict_sha256: bool) -> ValidationResult:
    digest = sha256_hex(data)
    stock_match = (digest == spec.known_sha256) and (len(data) == spec.known_size)
    if spec.kind == "wifi_ram":
        ok, errs, meta = validate_wifi_ram_code(data)
    elif spec.kind == "wmt_patch":
        ok, errs, meta = validate_wmt_patch(data)
    elif spec.kind == "wmt_cfg":
        ok, errs, meta = validate_wmt_cfg(data)
    else:
        ok, errs, meta = False, [f"unknown artifact kind {spec.kind}"], {}

    if strict_sha256 and not stock_match:
        ok = False
        errs.append(
            f"strict SHA-256/size mismatch: got {digest} ({len(data)} B), "
            f"expected {spec.known_sha256} ({spec.known_size} B)"
        )

    return ValidationResult(
        stage_name=spec.stage_name,
        source_name=source_name,
        kind=spec.kind,
        size=len(data),
        sha256=digest,
        sha256_matches_stock=stock_match,
        valid=ok,
        errors=errs,
        metadata=meta,
    )


# =========================================================================
# Minimal Read-Only Pure-Stdlib Ext4 Extractor (for raw system.img)
# =========================================================================


class Ext4ReaderError(RuntimeError):
    pass


class ReadOnlyExt4Image:
    """Minimal pure-stdlib read-only ext4 file reader (direct blocks & extents)."""

    def __init__(self, img_path: Path) -> None:
        self.path = img_path
        self.fh = img_path.open("rb")
        try:
            head4 = self.fh.read(4)
            if len(head4) == 4 and struct.unpack("<I", head4)[0] == ANDROID_SPARSE_MAGIC:
                raise Ext4ReaderError(
                    "Input image is an Android sparse image (magic 0xED26FF3A). "
                    "Convert with simg2img to a raw ext4 image or pass the extracted directory."
                )
            self.fh.seek(EXT4_SUPERBLOCK_OFFSET)
            sb = self.fh.read(1024)
            if len(sb) < 256:
                raise Ext4ReaderError("Image too small to contain an ext4 superblock")
            magic = struct.unpack_from("<H", sb, 0x38)[0]
            if magic != EXT4_SUPER_MAGIC:
                raise Ext4ReaderError(f"Not an ext4 filesystem (magic=0x{magic:04x}, expected 0xEF53)")
            self.inodes_count = struct.unpack_from("<I", sb, 0x00)[0]
            self.log_block_size = struct.unpack_from("<I", sb, 0x18)[0]
            self.block_size = 1024 << self.log_block_size
            self.blocks_per_group = struct.unpack_from("<I", sb, 0x20)[0]
            self.inodes_per_group = struct.unpack_from("<I", sb, 0x28)[0]
            self.rev_level = struct.unpack_from("<I", sb, 0x4C)[0]
            self.inode_size = struct.unpack_from("<H", sb, 0x58)[0] if self.rev_level >= 1 else 128
            self.feature_incompat = struct.unpack_from("<I", sb, 0x60)[0]
            self.desc_size = struct.unpack_from("<H", sb, 0xFE)[0] if (self.feature_incompat & 0x80) else 32
            if self.desc_size < 32:
                self.desc_size = 32
            self.gdt_offset = 2048 if self.block_size == 1024 else self.block_size
        except Exception:
            self.fh.close()
            raise

    def close(self) -> None:
        self.fh.close()

    def __enter__(self) -> "ReadOnlyExt4Image":
        return self

    def __exit__(self, *_exc: object) -> None:
        self.close()

    def _read_block(self, block_num: int) -> bytes:
        self.fh.seek(block_num * self.block_size)
        return self.fh.read(self.block_size)

    def _read_inode(self, ino: int) -> Tuple[int, int, int, bytes]:
        if ino < 1 or ino > self.inodes_count:
            raise Ext4ReaderError(f"inode {ino} out of range")
        group = (ino - 1) // self.inodes_per_group
        index = (ino - 1) % self.inodes_per_group
        self.fh.seek(self.gdt_offset + group * self.desc_size)
        gd = self.fh.read(self.desc_size)
        itable_lo = struct.unpack_from("<I", gd, 8)[0]
        itable_hi = struct.unpack_from("<I", gd, 40)[0] if self.desc_size >= 64 else 0
        itable_blk = itable_lo | (itable_hi << 32)
        inode_off = itable_blk * self.block_size + index * self.inode_size
        self.fh.seek(inode_off)
        raw = self.fh.read(self.inode_size)
        mode = struct.unpack_from("<H", raw, 0x00)[0]
        size_lo = struct.unpack_from("<I", raw, 0x04)[0]
        flags = struct.unpack_from("<I", raw, 0x20)[0]
        i_block = raw[0x28 : 0x28 + 60]
        size_hi = struct.unpack_from("<I", raw, 0x6C)[0] if ((mode & 0xF000) == 0x8000) else 0
        size = size_lo | (size_hi << 32)
        return mode, size, flags, i_block

    def _collect_extent_blocks(self, node: bytes, out: Dict[int, int]) -> None:
        magic, entries, _max_e, depth = struct.unpack_from("<HHHH", node, 0)
        if magic != EXT4_EXTENT_MAGIC:
            raise Ext4ReaderError(f"invalid ext4 extent magic 0x{magic:04x}")
        if depth == 0:
            for i in range(entries):
                ee_blk, ee_len, ee_start_hi, ee_start_lo = struct.unpack_from("<IHHI", node, 12 + i * 12)
                phys = ee_start_lo | (ee_start_hi << 32)
                cnt = ee_len & 0x7FFF
                for b in range(cnt):
                    out[ee_blk + b] = phys + b
        else:
            for i in range(entries):
                _ei_blk, ei_leaf_lo, ei_leaf_hi = struct.unpack_from("<IIH", node, 12 + i * 12)
                leaf = ei_leaf_lo | (ei_leaf_hi << 32)
                self._collect_extent_blocks(self._read_block(leaf), out)

    def _read_inode_data(self, ino: int) -> bytes:
        _mode, size, flags, i_block = self._read_inode(ino)
        if size == 0:
            return b""
        nblocks = (size + self.block_size - 1) // self.block_size
        chunks: List[bytes] = []
        if flags & EXT4_EXTENTS_FL:
            blk_map: Dict[int, int] = {}
            self._collect_extent_blocks(i_block, blk_map)
            for lbn in range(nblocks):
                pbn = blk_map.get(lbn, 0)
                chunks.append(self._read_block(pbn) if pbn else (b"\x00" * self.block_size))
        else:
            direct = struct.unpack_from("<12I", i_block, 0)
            for lbn in range(min(nblocks, 12)):
                pbn = direct[lbn]
                chunks.append(self._read_block(pbn) if pbn else (b"\x00" * self.block_size))
            if nblocks > 12:
                ind_blk = struct.unpack_from("<I", i_block, 48)[0]
                if ind_blk:
                    ind_data = self._read_block(ind_blk)
                    ptrs = struct.unpack_from(f"<{self.block_size // 4}I", ind_data, 0)
                    for idx in range(min(nblocks - 12, len(ptrs))):
                        pbn = ptrs[idx]
                        chunks.append(self._read_block(pbn) if pbn else (b"\x00" * self.block_size))
        return b"".join(chunks)[:size]

    def _list_dir(self, dir_ino: int) -> Dict[str, int]:
        data = self._read_inode_data(dir_ino)
        entries: Dict[str, int] = {}
        pos = 0
        while pos + 8 <= len(data):
            ino, rec_len, name_len, _ftype = struct.unpack_from("<IHBB", data, pos)
            if rec_len < 8 or pos + rec_len > len(data):
                break
            if ino != 0 and name_len > 0 and pos + 8 + name_len <= len(data):
                name = data[pos + 8 : pos + 8 + name_len].decode("utf-8", errors="replace")
                entries[name] = ino
            pos += rec_len
        return entries

    def read_path(self, rel_path: str) -> Optional[bytes]:
        parts = [p for p in rel_path.strip("/").split("/") if p]
        cur_ino = EXT4_ROOT_INO
        for part in parts:
            entries = self._list_dir(cur_ino)
            if part not in entries:
                return None
            cur_ino = entries[part]
        mode, _size, _flags, _blk = self._read_inode(cur_ino)
        if (mode & 0xF000) != 0x8000:
            return None
        return self._read_inode_data(cur_ino)


# =========================================================================
# Source Discovery & Atomic Staging
# =========================================================================


def load_from_directory(src_dir: Path, spec: FirmwareSpec) -> Optional[Tuple[str, bytes]]:
    for sub in SEARCH_SUBDIRS:
        base = src_dir / sub if sub else src_dir
        if not base.is_dir():
            continue
        for alias in spec.source_aliases:
            cand = base / alias
            if cand.is_file():
                return str(cand.relative_to(src_dir)), cand.read_bytes()
    return None


def load_from_ext4(img: ReadOnlyExt4Image, spec: FirmwareSpec) -> Optional[Tuple[str, bytes]]:
    for sub in SEARCH_SUBDIRS:
        for alias in spec.source_aliases:
            rel = f"{sub}/{alias}" if sub else alias
            data = img.read_path(rel)
            if data is not None:
                return rel, data
    return None


def atomic_write_file(dest_dir: Path, filename: str, data: bytes, mode: int = 0o644) -> Path:
    if not validate_safe_filename(filename):
        raise ValueError(f"Unsafe target filename rejected: {filename!r}")
    dest_dir.mkdir(parents=True, exist_ok=True)
    target = dest_dir / filename
    fd, tmp_path = tempfile.mkstemp(prefix=f".{filename}.", dir=str(dest_dir))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(tmp_path, mode)
        os.replace(tmp_path, target)
    except Exception:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass
        raise
    return target


def stage_firmware(
    source: Path,
    dest_dir: Path,
    *,
    strict_sha256: bool = False,
    verify_only: bool = False,
    specs: Sequence[FirmwareSpec] = PRO7_STOCK_SPECS,
) -> Tuple[bool, List[ValidationResult], List[str]]:
    results: List[ValidationResult] = []
    staged_payloads: List[Tuple[str, bytes]] = []
    global_errors: List[str] = []

    if not source.exists():
        return False, results, [f"source path does not exist: {source}"]

    ext4_ctx: Optional[ReadOnlyExt4Image] = None
    try:
        if source.is_file():
            ext4_ctx = ReadOnlyExt4Image(source)
        elif not source.is_dir():
            return False, results, [f"unsupported source type: {source}"]

        for spec in specs:
            found = (
                load_from_ext4(ext4_ctx, spec)
                if ext4_ctx is not None
                else load_from_directory(source, spec)
            )
            if found is None:
                if spec.required:
                    global_errors.append(
                        f"missing required firmware {spec.stage_name} "
                        f"(searched aliases: {', '.join(spec.source_aliases)})"
                    )
                continue
            src_rel, payload = found
            res = validate_artifact(spec, src_rel, payload, strict_sha256=strict_sha256)
            results.append(res)
            if res.valid:
                staged_payloads.append((spec.stage_name, payload))
            else:
                global_errors.append(f"{spec.stage_name} ({src_rel}) failed validation: {'; '.join(res.errors)}")
    except Ext4ReaderError as exc:
        return False, results, [str(exc)]
    finally:
        if ext4_ctx is not None:
            ext4_ctx.close()

    all_ok = len(global_errors) == 0 and any(r.stage_name == "WIFI_RAM_CODE_6757" and r.valid for r in results)

    if all_ok and not verify_only:
        for stage_name, payload in staged_payloads:
            atomic_write_file(dest_dir, stage_name, payload, mode=0o644)
        manifest = {
            "device": "Meizu PRO 7 / PRO 7S (MT6757CD / MT6625L wlan/gen2)",
            "stage_dir": str(dest_dir),
            "strict_sha256": strict_sha256,
            "artifacts": [
                {
                    "stage_name": r.stage_name,
                    "source_name": r.source_name,
                    "kind": r.kind,
                    "size": r.size,
                    "sha256": r.sha256,
                    "sha256_matches_stock": r.sha256_matches_stock,
                    "metadata": r.metadata,
                }
                for r in results
            ],
        }
        atomic_write_file(
            dest_dir,
            "manifest.json",
            (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode("utf-8"),
            mode=0o644,
        )

    return all_ok, results, global_errors


def build_arg_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        description="Clean-room Meizu PRO 7 MT6625L Wi-Fi & CONSYS firmware verifier/stager (zero embedded blobs)."
    )
    p.add_argument(
        "--source",
        required=True,
        type=Path,
        help="Path to stock PRO 7 extracted directory or raw ext4 system.img",
    )
    p.add_argument(
        "--dest",
        default=Path(DEFAULT_STAGE_DIR),
        type=Path,
        help=f"Destination staging directory (default: {DEFAULT_STAGE_DIR})",
    )
    p.add_argument(
        "--strict-sha256",
        action="store_true",
        help="Require exact SHA-256 + byte-size match against verified PRO 7S stock dump manifest",
    )
    p.add_argument(
        "--verify-only",
        action="store_true",
        help="Validate source firmware without writing any files to --dest",
    )
    p.add_argument(
        "--json",
        action="store_true",
        help="Emit machine-readable JSON report to stdout",
    )
    return p


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = build_arg_parser().parse_args(argv)
    ok, results, errors = stage_firmware(
        args.source,
        args.dest,
        strict_sha256=args.strict_sha256,
        verify_only=args.verify_only,
    )
    report = {
        "ok": ok,
        "verify_only": args.verify_only,
        "strict_sha256": args.strict_sha256,
        "source": str(args.source),
        "dest": str(args.dest),
        "errors": errors,
        "artifacts": [
            {
                "stage_name": r.stage_name,
                "source_name": r.source_name,
                "kind": r.kind,
                "size": r.size,
                "sha256": r.sha256,
                "sha256_matches_stock": r.sha256_matches_stock,
                "valid": r.valid,
                "errors": r.errors,
                "metadata": r.metadata,
            }
            for r in results
        ],
    }
    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        for r in results:
            status = "OK" if r.valid else "FAIL"
            stock = "stock-sha256-match" if r.sha256_matches_stock else "structural-only"
            print(f"[{status}] {r.stage_name} <- {r.source_name} ({r.size} B, {stock}, sha256={r.sha256[:16]}...)")
            for e in r.errors:
                print(f"       ERROR: {e}")
        for e in errors:
            print(f"[ERROR] {e}")
        if ok:
            action = "Verified (dry-run)" if args.verify_only else f"Staged into {args.dest}"
            print(f"[DONE] {action}: {len(results)} firmware artifact(s) valid.")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

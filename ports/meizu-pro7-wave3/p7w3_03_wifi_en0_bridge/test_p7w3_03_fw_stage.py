#!/usr/bin/env python3
"""
test_p7w3_03_fw_stage.py — Clean-room unit tests for pro7_fw_stage_tool.py.

Uses 100% synthetic test fixtures constructed in memory/tempdir (ZERO vendor
firmware blobs!). Verifies:
  1. FIRMWARE_DIVIDED_DOWNLOAD_T ('MTKW' + IEEE CRC-32 + section table bounds)
  2. WMT_PATCH 28-byte header validation (ROMv2_lm_patch_1_0_hdr.bin / 1_1)
  3. WMT_SOC.cfg ASCII key=value validation
  4. WIFI_RAM_CODE_6755 -> WIFI_RAM_CODE_6757 alias normalization & atomic staging
  5. Strict SHA-256 verification mode rejection on synthetic mismatch
  6. --verify-only leaves destination untouched
  7. Path traversal filename rejection
  8. Synthetic pure-stdlib read-only ext4 image extraction & Android sparse detection
"""

from __future__ import annotations

import json
import os
import struct
import tempfile
import unittest
import zlib
from pathlib import Path

import pro7_fw_stage_tool as fw


def build_synthetic_wifi_ram(num_sections: int = 2) -> bytes:
    """Build a valid synthetic FIRMWARE_DIVIDED_DOWNLOAD_T image."""
    hdr_size = 16 + num_sections * 16
    sec_payloads = [bytes([(i + 1) * 17 & 0xFF]) * (128 * (i + 1)) for i in range(num_sections)]
    table = bytearray()
    cur_off = hdr_size
    dests = [0x0006A000, 0x0209F800, 0xF0003800, 0xF0054400]
    for i, pay in enumerate(sec_payloads):
        table += struct.pack("<IIII", cur_off, 0, len(pay), dests[i % len(dests)])
        cur_off += len(pay)
    body = struct.pack("<II", num_sections, 0x00001234) + bytes(table) + b"".join(sec_payloads)
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return struct.pack("<II", fw.MTK_WIFI_SIGNATURE, crc) + body


def build_synthetic_wmt_patch(plat: bytes = b"1712", hw_ver: int = 0x8A00, sw_ver: int = 0x8A00) -> bytes:
    """Build a valid synthetic 28-byte WMT_PATCH header + non-empty body."""
    hdr = b"20170721102603a\n" + plat + struct.pack(">HHI", hw_ver, sw_ver, 0x22000600)
    assert len(hdr) == fw.WMT_PATCH_HDR_SIZE
    return hdr + (b"\xAA\x55" * 600)


def build_synthetic_ext4_image(files: dict[str, bytes]) -> bytes:
    """
    Build a minimal valid 4 KiB-block ext4 filesystem image containing:
      /vendor/firmware/<filename>
    using direct block pointers (100% pure Python stdlib, zero external tools).
    """
    bs = 4096
    total_blocks = 64
    img = bytearray(total_blocks * bs)

    # Block 0: superblock at offset 1024
    sb = bytearray(1024)
    struct.pack_into("<I", sb, 0x00, 32)  # s_inodes_count
    struct.pack_into("<I", sb, 0x04, total_blocks)  # s_blocks_count_lo
    struct.pack_into("<I", sb, 0x18, 2)  # s_log_block_size -> 1024 << 2 = 4096
    struct.pack_into("<I", sb, 0x20, total_blocks)  # s_blocks_per_group
    struct.pack_into("<I", sb, 0x28, 32)  # s_inodes_per_group
    struct.pack_into("<H", sb, 0x38, fw.EXT4_SUPER_MAGIC)
    struct.pack_into("<I", sb, 0x4C, 1)  # s_rev_level = 1
    struct.pack_into("<H", sb, 0x58, 128)  # s_inode_size = 128
    img[1024 : 1024 + 1024] = sb

    # Block 1: Group descriptor table (inode table at block 2)
    struct.pack_into("<I", img, bs + 8, 2)

    inode_table_off = 2 * bs
    next_data_blk = 4

    def write_inode(ino: int, mode: int, size: int, blocks: list[int]) -> None:
        off = inode_table_off + (ino - 1) * 128
        struct.pack_into("<H", img, off + 0x00, mode)
        struct.pack_into("<I", img, off + 0x04, size)
        struct.pack_into("<I", img, off + 0x20, 0)  # direct blocks
        for idx, blk in enumerate(blocks[:12]):
            struct.pack_into("<I", img, off + 0x28 + idx * 4, blk)

    def make_dir_block(entries: list[tuple[int, str, int]]) -> bytes:
        buf = bytearray(bs)
        pos = 0
        for idx, (ino, name, ftype) in enumerate(entries):
            nb = name.encode("utf-8")
            rec_len = ((8 + len(nb) + 3) & ~3) if idx < len(entries) - 1 else (bs - pos)
            struct.pack_into("<IHBB", buf, pos, ino, rec_len, len(nb), ftype)
            buf[pos + 8 : pos + 8 + len(nb)] = nb
            pos += rec_len
        return bytes(buf)

    # ino 2 = '/', ino 11 = 'vendor', ino 12 = 'firmware', ino 13.. = files
    root_blk = next_data_blk
    next_data_blk += 1
    vendor_blk = next_data_blk
    next_data_blk += 1
    fw_blk = next_data_blk
    next_data_blk += 1

    img[root_blk * bs : (root_blk + 1) * bs] = make_dir_block(
        [(2, ".", 2), (2, "..", 2), (11, "vendor", 2)]
    )
    img[vendor_blk * bs : (vendor_blk + 1) * bs] = make_dir_block(
        [(11, ".", 2), (2, "..", 2), (12, "firmware", 2)]
    )

    fw_entries: list[tuple[int, str, int]] = [(12, ".", 2), (11, "..", 2)]
    next_ino = 13
    for fname, content in files.items():
        nblks = max(1, (len(content) + bs - 1) // bs)
        blks: list[int] = []
        for i in range(nblks):
            blk = next_data_blk
            next_data_blk += 1
            chunk = content[i * bs : (i + 1) * bs]
            img[blk * bs : blk * bs + len(chunk)] = chunk
            blks.append(blk)
        write_inode(next_ino, 0x81A4, len(content), blks)
        fw_entries.append((next_ino, fname, 1))
        next_ino += 1

    img[fw_blk * bs : (fw_blk + 1) * bs] = make_dir_block(fw_entries)
    write_inode(2, 0x41ED, bs, [root_blk])
    write_inode(11, 0x41ED, bs, [vendor_blk])
    write_inode(12, 0x41ED, bs, [fw_blk])
    return bytes(img)


class TestPro7FirmwareStager(unittest.TestCase):
    def test_valid_wifi_ram_header_and_crc32(self) -> None:
        blob = build_synthetic_wifi_ram(num_sections=4)
        ok, errs, meta = fw.validate_wifi_ram_code(blob)
        self.assertTrue(ok, errs)
        self.assertEqual(meta["num_entries"], 4)
        self.assertEqual(meta["header_crc32"], meta["computed_crc32"])

    def test_corrupt_wifi_ram_crc_rejected(self) -> None:
        blob = bytearray(build_synthetic_wifi_ram(2))
        blob[-1] ^= 0xFF
        ok, errs, _ = fw.validate_wifi_ram_code(bytes(blob))
        self.assertFalse(ok)
        self.assertTrue(any("CRC-32 mismatch" in e for e in errs))

    def test_corrupt_wifi_ram_magic_rejected(self) -> None:
        blob = bytearray(build_synthetic_wifi_ram(2))
        blob[0:4] = b"NOPE"
        ok, errs, _ = fw.validate_wifi_ram_code(bytes(blob))
        self.assertFalse(ok)
        self.assertTrue(any("invalid signature" in e for e in errs))

    def test_wifi_ram_section_oob_rejected(self) -> None:
        # Build section pointing past EOF with valid CRC
        hdr = struct.pack("<IIII", 1, 0, 0x100, 0x10000)  # fake
        bad_sec = struct.pack("<IIII", 32, 0, 999999, 0x0006A000)
        body = struct.pack("<II", 1, 0) + bad_sec + b"\x00" * 64
        crc = zlib.crc32(body) & 0xFFFFFFFF
        blob = struct.pack("<II", fw.MTK_WIFI_SIGNATURE, crc) + body
        ok, errs, _ = fw.validate_wifi_ram_code(blob)
        self.assertFalse(ok)
        self.assertTrue(any("out of bounds" in e for e in errs))

    def test_valid_wmt_patch_header(self) -> None:
        blob = build_synthetic_wmt_patch()
        ok, errs, meta = fw.validate_wmt_patch(blob)
        self.assertTrue(ok, errs)
        self.assertEqual(meta["platform"], "1712")
        self.assertEqual(meta["hw_ver"], "0x8a00")
        self.assertEqual(meta["sw_ver"], "0x8a00")

    def test_invalid_wmt_patch_rejected(self) -> None:
        bad = b"\xff" * 2048
        ok, errs, _ = fw.validate_wmt_patch(bad)
        self.assertFalse(ok)
        self.assertGreaterEqual(len(errs), 1)

    def test_wmt_soc_cfg_validation(self) -> None:
        ok, errs, meta = fw.validate_wmt_cfg(b"coex_wmt_ant_mode=1\nco_clock_flag=1\n")
        self.assertTrue(ok, errs)
        self.assertEqual(meta["keys"], ["coex_wmt_ant_mode", "co_clock_flag"])
        ok2, _, _ = fw.validate_wmt_cfg(b"\x80\x81\x82")
        self.assertFalse(ok2)

    def test_stage_directory_alias_6755_to_6757_and_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "stock" / "system" / "vendor" / "firmware"
            src.mkdir(parents=True)
            dest = Path(td) / "stage"

            wifi_blob = build_synthetic_wifi_ram(3)
            patch10 = build_synthetic_wmt_patch()
            patch11 = build_synthetic_wmt_patch()
            cfg = b"coex_wmt_ant_mode=1\nco_clock_flag=1\n"

            # Stock PRO 7S stores WIFI_RAM_CODE_6755; tool stages it as WIFI_RAM_CODE_6757
            (src / "WIFI_RAM_CODE_6755").write_bytes(wifi_blob)
            (src / "ROMv2_lm_patch_1_0_hdr.bin").write_bytes(patch10)
            (src / "ROMv2_lm_patch_1_1_hdr.bin").write_bytes(patch11)
            (src / "WMT_SOC.cfg").write_bytes(cfg)

            ok, results, errors = fw.stage_firmware(Path(td) / "stock", dest, strict_sha256=False)
            self.assertTrue(ok, errors)
            self.assertEqual(len(results), 4)
            self.assertEqual((dest / "WIFI_RAM_CODE_6757").read_bytes(), wifi_blob)
            self.assertEqual((dest / "ROMv2_lm_patch_1_0_hdr.bin").read_bytes(), patch10)
            self.assertTrue((dest / "manifest.json").is_file())
            manifest = json.loads((dest / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(len(manifest["artifacts"]), 4)

    def test_strict_sha256_rejects_synthetic_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "src"
            src.mkdir()
            (src / "WIFI_RAM_CODE_6757").write_bytes(build_synthetic_wifi_ram(2))
            (src / "ROMv2_lm_patch_1_0_hdr.bin").write_bytes(build_synthetic_wmt_patch())
            dest = Path(td) / "dest"
            ok, _, errors = fw.stage_firmware(src, dest, strict_sha256=True)
            self.assertFalse(ok)
            self.assertTrue(any("strict SHA-256" in e for e in errors))
            self.assertFalse(dest.exists())

    def test_verify_only_does_not_create_dest(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "src"
            src.mkdir()
            (src / "WIFI_RAM_CODE_6755").write_bytes(build_synthetic_wifi_ram(2))
            (src / "ROMv2_lm_patch_1_0_hdr.bin").write_bytes(build_synthetic_wmt_patch())
            dest = Path(td) / "dest_untouched"
            rc = fw.main(["--source", str(src), "--dest", str(dest), "--verify-only", "--json"])
            self.assertEqual(rc, 0)
            self.assertFalse(dest.exists())

    def test_missing_required_patch_fails_closed(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "src"
            src.mkdir()
            (src / "WIFI_RAM_CODE_6757").write_bytes(build_synthetic_wifi_ram(2))
            dest = Path(td) / "dest"
            ok, _, errors = fw.stage_firmware(src, dest)
            self.assertFalse(ok)
            self.assertTrue(any("ROMv2_lm_patch_1_0_hdr.bin" in e for e in errors))

    def test_path_traversal_rejected(self) -> None:
        self.assertFalse(fw.validate_safe_filename("../escape"))
        self.assertFalse(fw.validate_safe_filename("a/b"))
        self.assertFalse(fw.validate_safe_filename("a\\b"))
        self.assertTrue(fw.validate_safe_filename("WIFI_RAM_CODE_6757"))

    def test_ext4_image_extraction_and_staging(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            wifi_blob = build_synthetic_wifi_ram(2)
            patch10 = build_synthetic_wmt_patch()
            img_bytes = build_synthetic_ext4_image(
                {
                    "WIFI_RAM_CODE_6755": wifi_blob,
                    "ROMv2_lm_patch_1_0_hdr.bin": patch10,
                }
            )
            img_path = Path(td) / "system.img"
            img_path.write_bytes(img_bytes)
            dest = Path(td) / "staged"

            ok, results, errors = fw.stage_firmware(img_path, dest)
            self.assertTrue(ok, errors)
            self.assertEqual(len(results), 2)
            self.assertEqual((dest / "WIFI_RAM_CODE_6757").read_bytes(), wifi_blob)
            self.assertEqual((dest / "ROMv2_lm_patch_1_0_hdr.bin").read_bytes(), patch10)

    def test_android_sparse_image_rejected_cleanly(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            sp = Path(td) / "sparse_system.img"
            sp.write_bytes(struct.pack("<I", fw.ANDROID_SPARSE_MAGIC) + b"\x00" * 4096)
            ok, _, errors = fw.stage_firmware(sp, Path(td) / "dest")
            self.assertFalse(ok)
            self.assertTrue(any("Android sparse" in e for e in errors))


if __name__ == "__main__":
    unittest.main()

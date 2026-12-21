#!/usr/bin/env python3
"""
test_meizu_stage1.py — Unit & end-to-end tests for chainboot-meizu.py and
Meizu PRO 7 / MX6 Stage-1 boot.img v0 packing.
"""

from __future__ import annotations

import gzip
import hashlib
import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

CODE_DIR = Path(__file__).resolve().parent
PACKER_PATH = CODE_DIR / "chainboot-meizu.py"

spec = importlib.util.spec_from_file_location("chainboot_meizu", PACKER_PATH)
assert spec is not None and spec.loader is not None
cb = importlib.util.module_from_spec(spec)
sys.modules["chainboot_meizu"] = cb
spec.loader.exec_module(cb)


def make_arm64_image(size: int, fill_byte: int = 0x11) -> bytes:
    assert size >= 64
    buf = bytearray([fill_byte] * size)
    # Branch instruction + Linux ARM64 Image header
    struct.pack_into("<IIQQQ", buf, 0, 0x14000010, 0, 0x80000, size, 0x0A)
    buf[0x38:0x3C] = b"ARM\x64"
    return bytes(buf)


def make_valid_fdt(payload_tag: bytes = b"meizu-dtb") -> bytes:
    """Construct a minimal structurally valid FDT blob with FDT_MAGIC."""
    off_rsv = 40
    off_struct = 56
    struct_data = struct.pack(">I", 9)  # FDT_END
    str_data = payload_tag + b"\x00"
    off_strings = off_struct + len(struct_data)
    totalsize = (off_strings + len(str_data) + 3) & ~3
    hdr = struct.pack(
        ">10I",
        0xD00DFEED,
        totalsize,
        off_struct,
        off_strings,
        off_rsv,
        17,
        16,
        0,
        len(str_data),
        len(struct_data),
    )
    body = hdr + (b"\x00" * 16) + struct_data + str_data
    return body + (b"\x00" * (totalsize - len(body)))


def make_stock_boot_img_v0(
    *,
    page_size: int = 2048,
    android_image: bytes | None = None,
    dtb: bytes | None = None,
    ramdisk: bytes = b"STOCK-RAMDISK-CONTENT-1234",
    second: bytes = b"",
    cmdline: bytes = b"bootopt=64S3,32N2,64N2 console=ttyMT0,921600n1",
    header_version: int = 0,
) -> bytes:
    if android_image is None:
        android_image = make_arm64_image(128 * 1024, fill_byte=0x5A)
    if dtb is None:
        dtb = make_valid_fdt(b"pro7s-mt6757cd")

    gz_kernel = gzip.compress(android_image, compresslevel=6, mtime=0)
    kernel_blob = gz_kernel + dtb

    sha = cb.compute_aosp_v0_sha1(kernel_blob, ramdisk, second)
    hdr = bytearray(page_size)
    struct.pack_into(
        cb.AOSP_V0_HEADER_FMT,
        hdr,
        0,
        b"ANDROID!",
        len(kernel_blob),
        0x40080000,
        len(ramdisk),
        0x45000000,
        len(second),
        0x40F00000,
        0x44000000,
        page_size,
        header_version,
        0x0E000171,
        b"meizu_boot\x00" + b"\x00" * 5,
        cmdline + b"\x00" * (512 - len(cmdline)),
        sha,
        b"\x00" * 1024,
    )
    return (
        bytes(hdr)
        + cb.pad_to(kernel_blob, page_size)
        + cb.pad_to(ramdisk, page_size)
        + cb.pad_to(second, page_size)
    )


class TestChainbootMeizuV0(unittest.TestCase):
    def test_pack_milestone0_pro7_2048_page(self) -> None:
        stock_img = make_arm64_image(96 * 1024, fill_byte=0x33)
        stock_dtb = make_valid_fdt(b"meizu-pro7s-mt6757cd-exact")
        stock_boot = make_stock_boot_img_v0(
            page_size=2048, android_image=stock_img, dtb=stock_dtb
        )
        stage1 = make_arm64_image(16 * 1024, fill_byte=0x77)

        packed = cb.pack_boot_img_v0(stock_boot, stage1)
        info = cb.verify_packed_boot_img(packed, stock_bytes=stock_boot, expected_xnup_len=0)

        self.assertEqual(info["page_size"], 2048)
        self.assertEqual(info["dtb_size"], len(stock_dtb))
        self.assertEqual(info["dtb_sha256"], hashlib.sha256(stock_dtb).hexdigest())
        self.assertEqual(info["android_image_size"], len(stock_img))
        self.assertEqual(info["xnup_offset"], 0)
        self.assertEqual(info["xnup_size"], 0)
        self.assertEqual(len(packed) % 2048, 0)

    def test_pack_milestone1_mx6_with_xnup_and_multi_dtb(self) -> None:
        stock_img = make_arm64_image(112 * 1024, fill_byte=0x42)
        # Multi-DTB + leading 4-byte zero alignment pad after gzip stream
        multi_dtb = b"\x00\x00\x00\x00" + make_valid_fdt(b"mx6-rev1") + make_valid_fdt(b"mx6-rev2")
        stock_boot = make_stock_boot_img_v0(
            page_size=4096,
            android_image=stock_img,
            dtb=multi_dtb,
            ramdisk=b"MX6-INITRD-BYTES" * 100,
        )
        stage1 = make_arm64_image(20 * 1024, fill_byte=0x88)

        fake_xnu = struct.pack("<I", 0xFEEDFACF) + (b"\xCC" * 4092)
        fake_rd = b"APFS-RD" * 256
        xnup = cb.build_xnup_payload(xnu_kernel=fake_xnu, xnu_ramdisk=fake_rd)

        packed = cb.pack_boot_img_v0(
            stock_boot,
            stage1,
            xnup_payload=xnup,
            cmdline_append="hakios.stage1=1",
        )
        info = cb.verify_packed_boot_img(
            packed, stock_bytes=stock_boot, expected_xnup_len=len(xnup)
        )
        self.assertEqual(info["page_size"], 4096)
        self.assertEqual(info["dtb_count"], 2)
        self.assertEqual(info["dtb_size"], len(multi_dtb))
        self.assertEqual(info["xnup_size"], len(xnup))
        self.assertEqual(info["xnup_offset"] % 16, 0)

        parsed = cb.parse_boot_img_v0(packed)
        self.assertIn(b"hakios.stage1=1", parsed.cmdline)

    def test_cli_pack_inspect_and_verify(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            stock_p = tdp / "stock.img"
            stage1_p = tdp / "stage1.bin"
            xnu_p = tdp / "mach_kernel"
            out_p = tdp / "packed.img"

            stock_p.write_bytes(make_stock_boot_img_v0())
            stage1_p.write_bytes(make_arm64_image(12 * 1024))
            xnu_p.write_bytes(struct.pack("<I", 0xFEEDFACF) + b"\x00" * 1020)

            r_pack = subprocess.run(
                [
                    sys.executable,
                    str(PACKER_PATH),
                    "--stock",
                    str(stock_p),
                    "--stage1",
                    str(stage1_p),
                    "--xnu-kernel",
                    str(xnu_p),
                    "--out",
                    str(out_p),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_pack.returncode, 0, r_pack.stderr)
            self.assertIn("PACKED & VERIFIED OK", r_pack.stdout)

            r_insp = subprocess.run(
                [sys.executable, str(PACKER_PATH), "--inspect", str(out_p)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_insp.returncode, 0, r_insp.stderr)
            self.assertIn("OK", r_insp.stdout)

            r_ver = subprocess.run(
                [
                    sys.executable,
                    str(PACKER_PATH),
                    "--verify-only",
                    str(out_p),
                    "--stock",
                    str(stock_p),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_ver.returncode, 0, r_ver.stderr)
            self.assertIn("VERIFY OK", r_ver.stdout)

    def test_negative_rejections(self) -> None:
        stock_boot = make_stock_boot_img_v0()
        stage1 = make_arm64_image(8192)

        # Reject header v2 (this tool targets v0!)
        boot_v2 = make_stock_boot_img_v0(header_version=2)
        with self.assertRaises(cb.BootImgError):
            cb.pack_boot_img_v0(boot_v2, stage1)

        # Reject oversized Stage-1 (> 256 KiB CHAIN_OFFSET)
        huge_stage1 = make_arm64_image(cb.CHAIN_OFFSET + 64)
        with self.assertRaises(cb.BootImgError):
            cb.pack_boot_img_v0(stock_boot, huge_stage1)

        # Reject Stage-1 missing ARM64 magic
        bad_stage1 = b"\x00" * 4096
        with self.assertRaises(cb.BootImgError):
            cb.pack_boot_img_v0(stock_boot, bad_stage1)

        # Reject exceeding max partition size
        with self.assertRaises(cb.BootImgError):
            cb.pack_boot_img_v0(stock_boot, stage1, max_size=4096)

        # Detect corrupted SHA-1 during verification
        packed = bytearray(cb.pack_boot_img_v0(stock_boot, stage1))
        packed[576] ^= 0xFF
        with self.assertRaises(cb.BootImgError):
            cb.verify_packed_boot_img(bytes(packed), stock_bytes=stock_boot)

    def test_optional_real_aarch64_stage1_binaries(self) -> None:
        """If STAGE1_PRO7_BIN / STAGE1_MX6_BIN env vars are set, test real ELF->bin outputs."""
        for env_key, tag in (
            ("STAGE1_PRO7_BIN", b"real-pro7-mt6757cd"),
            ("STAGE1_MX6_BIN", b"real-mx6-mt6797"),
        ):
            bin_path = os.environ.get(env_key)
            if not bin_path:
                continue
            stage1_bytes = Path(bin_path).read_bytes()
            self.assertGreaterEqual(len(stage1_bytes), 64)
            self.assertLessEqual(len(stage1_bytes), cb.CHAIN_OFFSET)
            self.assertEqual(stage1_bytes[0x38:0x3C], b"ARM\x64")

            stock_boot = make_stock_boot_img_v0(dtb=make_valid_fdt(tag))
            packed = cb.pack_boot_img_v0(stock_boot, stage1_bytes)
            info = cb.verify_packed_boot_img(packed, stock_bytes=stock_boot, expected_xnup_len=0)
            self.assertEqual(info["dtb_count"], 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)

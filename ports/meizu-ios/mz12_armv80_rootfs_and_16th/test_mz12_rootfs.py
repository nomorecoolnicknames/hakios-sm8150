#!/usr/bin/env python3
"""Self-test suite for build_meizu_ios16_rootfs.py (ARMv8.0-A Mach-O validator,
config generator, and 32 MiB boot.img budget checker)."""
from __future__ import annotations

import json
import plistlib
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_meizu_ios16_rootfs as mz  # noqa: E402


def make_arm64_macho(insns: list[int], sect_flags: int = mz.S_ATTR_PURE_INSTRUCTIONS) -> bytes:
    """Build a minimal valid thin 64-bit ARM64 Mach-O containing one __TEXT,__text section."""
    code = b"".join(struct.pack("<I", w) for w in insns)
    seg_cmdsize = 72 + 80
    hdr_size = 32
    file_off = 4096
    pad = b"\x00" * (file_off - hdr_size - seg_cmdsize)

    hdr = struct.pack(
        "<IIIIIIII",
        mz.MH_MAGIC_64,
        mz.CPU_TYPE_ARM64,
        0,          # cpusubtype
        2,          # MH_EXECUTE
        1,          # ncmds
        seg_cmdsize,
        0,          # flags
        0,          # reserved
    )
    seg = struct.pack(
        "<II16sQQQQIIII",
        mz.LC_SEGMENT_64,
        seg_cmdsize,
        b"__TEXT",
        0x100000000,
        0x4000,
        0,
        file_off + len(code),
        5, 5, 1, 0,
    )
    sect = struct.pack(
        "<16s16sQQIIIIIIII",
        b"__text",
        b"__TEXT",
        0x100000000 + file_off,
        len(code),
        file_off,
        2, 0, 0,
        sect_flags,
        0, 0, 0,
    )
    return hdr + seg + sect + pad + code


def make_fat_arm64(thin: bytes) -> bytes:
    """Wrap a thin Mach-O in a big-endian FAT header containing an arm64 slice."""
    off = 4096
    fat_hdr = struct.pack(">II", mz.FAT_MAGIC, 1)
    fat_arch = struct.pack(">IIIII", mz.CPU_TYPE_ARM64, 0, off, len(thin), 12)
    return fat_hdr + fat_arch + (b"\x00" * (off - 28)) + thin


class TestARMv80Classifier(unittest.TestCase):
    def test_baseline_v80_instructions_clean(self):
        # NOP, MOV X0, #0, RET, ADD, integer BIC.16B, CMGT.8H, LDXR, STXR
        baseline = [
            0xD503201F,  # nop
            0xD2800000,  # mov x0, #0
            0xD65F03C0,  # ret
            0x910043FF,  # add sp, sp, #16
            0x4E631C00,  # bic.16b v0, v0, v3  (must NOT false-positive as FP16!)
            0x0E631C83,  # bic.8b v3, v4, v3   (must NOT false-positive as FP16!)
            0x4E603612,  # cmgt.8h v18, v16, v0 (must NOT false-positive as FP16!)
            0xC85F7C01,  # ldxr x1, [x0]
            0xC8027C01,  # stxr w2, x1, [x0]
        ]
        for insn in baseline:
            self.assertIsNone(mz.classify_arm64_insn(insn), f"false positive for 0x{insn:08x}")

    def test_lse_atomics_rejected(self):
        lse_words = [
            (0xF8210000, "LDADD"),   # ldadd x1, x0, [x0]
            (0xB8E18000, "SWP"),     # swpal w1, w0, [x0]
            (0xF821301F, "LDSET"),   # stset x1, [x0]
            (0xC8A17C00, "CAS"),     # cas x1, x0, [x0]
            (0x48207C02, "CASP"),    # casp w0, w1, w2, w3, [x0]
        ]
        for w, label in lse_words:
            hit = mz.classify_arm64_insn(w)
            self.assertIsNotNone(hit, f"missed {label} 0x{w:08x}")
            self.assertEqual(hit[0], "FEAT_LSE")
            self.assertEqual(hit[1], "TRAP")

    def test_pan_rejected(self):
        for w in (0xD500419F, 0xD5184260, 0xD5384260):  # msr pan,#1 / msr pan,x0 / mrs x0,pan
            hit = mz.classify_arm64_insn(w)
            self.assertIsNotNone(hit, f"missed PAN 0x{w:08x}")
            self.assertEqual(hit[0], "FEAT_PAN")
            self.assertEqual(hit[1], "TRAP")

    def test_pauth_trapping_vs_hint_nops(self):
        for w in (0xD65F0BFF, 0xD65F0FFF, 0xD71F0801, 0xDAC10000, 0xDAC143E0, 0x9AC13002, 0xF8200401):
            hit = mz.classify_arm64_insn(w)
            self.assertIsNotNone(hit, f"missed PAC trap 0x{w:08x}")
            self.assertEqual(hit[0], "FEAT_PAuth")
            self.assertEqual(hit[1], "TRAP")
        for w in (0xD50320FF, 0xD503233F, 0xD50323FF):  # XPACLRI, PACIASP, AUTIBSP
            hit = mz.classify_arm64_insn(w)
            self.assertIsNotNone(hit)
            self.assertEqual(hit[1], "SAFE_HINT")

    def test_dotprod_rcpc_jscvt_sb_frintts_fp16(self):
        cases = [
            (0x4E829420, "FEAT_DotProd"),  # sdot v0.4s, v1.16b, v2.16b
            (0x6E829420, "FEAT_DotProd"),  # udot v0.4s, v1.16b, v2.16b
            (0xF8BFC000, "FEAT_RCPC"),     # ldapr x0, [x0]
            (0x1E7E0000, "FEAT_JSCVT"),    # fjcvtzs w0, d0
            (0xD50330FF, "FEAT_SB"),       # sb
            (0x1E284000, "FEAT_FRINTTS"),  # frint32z s0, s0
            (0x4E421420, "FEAT_FP16"),     # fadd v0.8h, v1.8h, v2.8h
            (0x1EE20820, "FEAT_FP16"),     # fmul h0, h1, h2
        ]
        for w, expected_cat in cases:
            hit = mz.classify_arm64_insn(w)
            self.assertIsNotNone(hit, f"missed {expected_cat} 0x{w:08x}")
            self.assertEqual(hit[0], expected_cat)
            self.assertEqual(hit[1], "TRAP")


class TestMachOScannerAndBuilder(unittest.TestCase):
    def test_thin_and_fat_macho_scan(self):
        clean_bin = make_arm64_macho([0xD503201F, 0xD65F03C0])
        res = mz.scan_macho_bytes(clean_bin, "clean")
        self.assertIsNotNone(res)
        self.assertTrue(res.ok)
        self.assertEqual(res.arch, "arm64")

        bad_fat = make_fat_arm64(make_arm64_macho([0xD503201F, 0xF8210000, 0xD65F03C0]))
        res_bad = mz.scan_macho_bytes(bad_fat, "bad_fat")
        self.assertIsNotNone(res_bad)
        self.assertFalse(res_bad.ok)
        self.assertEqual(res_bad.arch, "fat-arm64")
        self.assertEqual(len(res_bad.traps), 1)
        self.assertEqual(res_bad.traps[0].va, 0x100001004)

    def test_non_macho_ignored(self):
        self.assertIsNone(mz.scan_macho_bytes(b"#!/bin/sh\necho hello\n", "script"))

    def test_cli_blocks_config_on_trapping_binary_and_passes_with_hints(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            stage_bad = root / "stage_bad"
            stage_bad.mkdir()
            (stage_bad / "bad_lse").write_bytes(make_arm64_macho([0xF8210000, 0xD65F03C0]))
            out_cfg = root / "cfg_bad"
            rep_bad = root / "rep_bad.json"
            rc = mz.main(["--target", "pro7s", "--scan-dir", str(stage_bad),
                          "--emit-config", str(out_cfg), "--json-report", str(rep_bad)])
            self.assertEqual(rc, 1)
            self.assertFalse(out_cfg.exists(), "must refuse to emit config when traps found")
            data = json.loads(rep_bad.read_text())
            self.assertFalse(data["ok"])
            self.assertEqual(data["trap_count"], 1)

            stage_hint = root / "stage_hint"
            stage_hint.mkdir()
            (stage_hint / "hint_ok").write_bytes(make_arm64_macho([0xD50320FF, 0xD65F03C0]))
            out_ok = root / "cfg_ok"
            rc_ok = mz.main(["--target", "pro7s", "--scan-dir", str(stage_hint),
                             "--emit-config", str(out_ok)])
            self.assertEqual(rc_ok, 0)
            self.assertTrue((out_ok / "etc/boot-args.txt").is_file())
            self.assertIn("vayu_ruca_scoped=2", (out_ok / "etc/boot-args.txt").read_text())
            self.assertIn("1080", (out_ok / "etc/boot-args.txt").read_text())
            self.assertIn("jetsam_mem_mb=4096", (out_ok / "etc/boot-args.txt").read_text())
            self.assertIn("osmesa_ext=1", (out_ok / "etc/boot-args.txt").read_text())
            plist = plistlib.loads((out_ok / "LaunchDaemons/com.meizu.sweetd.plist").read_bytes())
            self.assertNotIn("EnvironmentVariables", plist)  # no DYLD_INSERT_LIBRARIES

            rc_strict = mz.main(["--target", "pro7s", "--scan-dir", str(stage_hint), "--strict-hints"])
            self.assertEqual(rc_strict, 1)

    def test_budget_32mib_pro7_and_mx6(self):
        pro7 = mz.TARGETS["pro7s"]
        mx6 = mz.TARGETS["mx6"]
        # Real measured compressed sizes from build VM (2026-12-21):
        # i16-f45 kernel gz9 = 7,023,115 B; vayu-dev root.apfs gz9 = 947,437 B;
        # flash root.apfs gz9 = 16,617,827 B; libOSMesa gz9 = 3,714,031 B.
        b_ok = mz.compute_budget(
            pro7, kernel_gz_bytes=7_023_115, root_apfs_gz_bytes=947_437,
            osmesa_raw_bytes=14_838_744, osmesa_gz_bytes=3_714_031,
            include_stock_android=True, osmesa_embedded=True,
        )
        self.assertTrue(b_ok["fits"])

        b_over = mz.compute_budget(
            pro7, kernel_gz_bytes=7_023_115, root_apfs_gz_bytes=16_617_827,
            osmesa_raw_bytes=14_838_744, osmesa_gz_bytes=3_714_031,
            include_stock_android=True, osmesa_embedded=True,
        )
        self.assertFalse(b_over["fits"])
        self.assertIn("--osmesa-ext", str(b_over["recommendation"]))

        b_mx6 = mz.compute_budget(
            mx6, kernel_gz_bytes=7_023_115, root_apfs_gz_bytes=16_617_827,
            osmesa_raw_bytes=14_838_744, osmesa_gz_bytes=3_714_031,
            include_stock_android=True, osmesa_embedded=False,
        )
        self.assertFalse(b_mx6["fits"])  # 10.41 + 7.02 + 16.62 + 0.39 = 34.44 MiB > 32 MiB

    def test_pack_apfs_roundtrip_if_mkapfs_available(self):
        mkapfs = Path("/home/vlad/brawl2/wt-upstream-main/tools/apfs/mkapfs.py")
        if not mkapfs.is_file():
            self.skipTest("mkapfs.py not available")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            stage = root / "stage"
            stage.mkdir()
            (stage / "bin").mkdir()
            (stage / "bin/hello").write_bytes(make_arm64_macho([0xD503201F, 0xD65F03C0]))
            out_img = root / "root.apfs"
            rc = mz.main(["--target", "pro7s", "--scan-dir", str(stage),
                          "--emit-config", str(stage), "--pack", str(out_img)])
            self.assertEqual(rc, 0)
            self.assertTrue(out_img.is_file())
            self.assertGreater(out_img.stat().st_size, 4096)


if __name__ == "__main__":
    unittest.main(verbosity=2)

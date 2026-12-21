#!/usr/bin/env python3
"""test_p7_08_bundle.py — Automated unit & end-to-end test suite for
Meizu PRO 7 iOS 16.5 Daily-Driver Bundle & pack_pro7_ios16_bundle.py.

Tests:
  1. JSON schema & invariants (A53-calm disjointness, all daily-driver services protected,
     vayu_ruca_scoped=2, 1080x1920 + 4352B stride, 4 GB Jetsam, osmesa_ext=1, 5 staged presets).
  2. Negative ARMv8.0-A gate: rejects LSE (LDADD/CAS/SWP), PAN, and trapping PAuth binaries.
  3. Safe HINT NOPs (XPACLRI): allowed by default, rejected with --strict-hints.
  4. Negative Hygiene gate: rejects forbidden peripheral string, secrets (Wi-Fi passphrase,
     private key, Apple auth token), AppleDouble ._* file, and DYLD_INSERT_LIBRARIES plist.
  5. Negative >32 MiB (33,554,432 B) boot partition overflow gate.
  6. Generated LaunchDaemon plists & disabled*.plist plistlib validation.
  7. End-to-end APFS pack via mkapfs.py (checks NXSB container magic, presets, manifest, budget).
"""
from __future__ import annotations

import base64
import json
import os
import plistlib
import struct
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))
import pack_pro7_ios16_bundle as p7  # noqa: E402


def make_arm64_macho(insns: list[int]) -> bytes:
    """Build a minimal valid thin 64-bit arm64 Mach-O with one __TEXT,__text section."""
    mz = p7.load_mz12_scanner()
    code = b"".join(struct.pack("<I", w) for w in insns)
    seg_cmdsize = 72 + 80
    hdr_size = 32
    file_off = 4096
    pad = b"\x00" * (file_off - hdr_size - seg_cmdsize)
    hdr = struct.pack("<IIIIIIII", mz.MH_MAGIC_64, mz.CPU_TYPE_ARM64, 0, 2, 1, seg_cmdsize, 0, 0)
    seg = struct.pack(
        "<II16sQQQQIIII",
        mz.LC_SEGMENT_64, seg_cmdsize, b"__TEXT", 0x100000000, 0x4000, 0, file_off + len(code), 5, 5, 1, 0,
    )
    sect = struct.pack(
        "<16s16sQQIIIIIIII",
        b"__text", b"__TEXT", 0x100000000 + file_off, len(code), file_off, 2, 0, 0,
        mz.S_ATTR_PURE_INSTRUCTIONS, 0, 0, 0,
    )
    return hdr + seg + sect + pad + code


class TestPro7ConfigsAndInvariants(unittest.TestCase):
    def setUp(self):
        self.calm = json.loads(p7.DEFAULT_CALM_JSON.read_text(encoding="utf-8"))
        self.profile = json.loads(p7.DEFAULT_PROFILE_JSON.read_text(encoding="utf-8"))

    def test_config_invariants_and_strict_disjointness(self):
        violations = p7.validate_calm_and_profile(self.calm, self.profile)
        self.assertEqual(violations, [], f"Unexpected config violations: {violations}")
        # Verify heavy background hogs are disabled
        disabled_set = {d["label"] for d in self.calm["disabled_daemons"]}
        for hog in (
            "com.apple.photoanalysisd", "com.apple.mediaanalysisd", "com.apple.fileindexerd",
            "com.apple.duetexpertd", "com.apple.biomed", "com.apple.fitcored",
            "com.apple.homed", "com.apple.nanoregistryd", "com.apple.triald",
            "com.apple.tipsd", "com.apple.assistantd", "com.apple.cloudd",
        ):
            self.assertIn(hog, disabled_set, f"Expected CPU hog {hog} to be disabled")

        # Verify critical daily-driver services are protected & kept alive
        protected_set = set(self.calm["protected_daemons"])
        for svc in (
            "SpringBoard", "backboardd", "mediaserverd", "mediaremoted", "bluetoothd",
            "mDNSResponder", "sharingd", "rapportd", "sapd", "akd", "fairplayd",
            "mobileactivationd", "sweetd", "vayu_lockdown_bridge", "ctshimd",
            "apphangd", "net_test", "meizu_rear_iosd", "MiRemote",
        ):
            self.assertIn(svc, protected_set, f"Essential service {svc} must be protected")

        # Verify strict Russian-only CA scoping
        self.assertEqual(self.calm["ruca_policy"]["boot_arg"], "vayu_ruca_scoped=2")
        self.assertIn("libhakios.ruca.dylib", self.calm["protected_libraries"])

    def test_pro7_hardware_display_and_5_boot_presets(self):
        disp = self.profile["display"]["primary"]
        self.assertEqual(disp["width"], 1080)
        self.assertEqual(disp["height"], 1920)
        self.assertEqual(disp["stride_bytes"], 4352)
        self.assertEqual(disp["frame_bytes"], 4352 * 1920)
        self.assertEqual(self.profile["memory"]["ram_mb"], 4096)
        self.assertTrue(self.profile["emmc_xnusys_split"]["osmesa_ext"])

        presets = self.profile["boot_presets"]
        # Stage 1 must have all hardware write drivers OFF
        s1 = set(presets["stage1_hello"]["boot_args"])
        for off_arg in ("meizu_fb=0", "meizu_usb=0", "meizu_mali=0", "meizu_audio=0", "meizu_rear_amoled=0", "meizu_emmc_ro=1"):
            self.assertIn(off_arg, s1)
        # Stage 2 turns on emmc_root=1 and meizu_usb=1
        s2 = set(presets["stage2_usb_emmc"]["boot_args"])
        self.assertIn("emmc_root=1", s2)
        self.assertIn("meizu_usb=1", s2)
        self.assertIn("meizu_fb=0", s2)
        # Stage 3 turns on primary AMOLED + osmesa_ext=1 + vayu_ruca_scoped=2 + fbscale=2 fbfit=3
        s3 = set(presets["stage3_osmesa_sb"]["boot_args"])
        for req in ("meizu_fb=1", "meizu_fb_flip=1", "fbscale=2", "fbfit=3", "osmesa_ext=1", "vayu_ruca_scoped=2", "jetsam_mem_mb=4096"):
            self.assertIn(req, s3)
        self.assertIn("meizu_mali=0", s3)
        # Stage 4 adds Mali-T880 Panfrost with mandatory sync fences
        s4 = set(presets["stage4_mali_panfrost"]["boot_args"])
        for req in ("meizu_mali=1", "meizu_mali_sync=1", "gpu=1", "metal=1", "rwm_async=0", "rwm_finish=1"):
            self.assertIn(req, s4)
        # Stage 5 enables daily drivers while keeping cam & ccci isolated at 0
        s5 = set(presets["stage5_full_daily"]["boot_args"])
        for req in ("meizu_touch=1", "meizu_audio=1", "meizu_connsys_bt=2", "meizu_connsys_wifi=2", "meizu_rear_amoled=1", "meizu_cam=0", "meizu_ccci=0"):
            self.assertIn(req, s5)


class TestPackagerGatesAndEndToEnd(unittest.TestCase):
    def test_negative_rejects_lse_pan_pac_binaries(self):
        cases = [
            ("lse_ldadd", [0xD503201F, 0xF8210000, 0xD65F03C0]),  # ldadd x1, x0, [x0]
            ("lse_cas", [0xC8A17C00, 0xD65F03C0]),                # cas x1, x0, [x0]
            ("pan_msr", [0xD500419F, 0xD65F03C0]),                # msr pan, #1
            ("pac_retaa", [0xD65F0BFF]),                          # retaa
        ]
        for name, insns in cases:
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                src = root / "src"
                (src / "bin").mkdir(parents=True)
                (src / "bin" / name).write_bytes(make_arm64_macho(insns))
                out = root / "out"
                rc, rep = p7.pack_pro7_bundle([src], out, skip_apfs=True)
                self.assertEqual(rc, 1, f"{name} MUST hard-fail ARMv8.0-A gate")
                self.assertGreater(rep["armv80_trap_count"], 0)
                self.assertFalse((out / "pro7_root.apfs").exists())

    def test_safe_hint_allowed_by_default_and_rejected_strict(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "src"
            (src / "lib").mkdir(parents=True)
            (src / "lib/libhint.dylib").write_bytes(make_arm64_macho([0xD50320FF, 0xD65F03C0]))  # XPACLRI
            rc_ok, rep_ok = p7.pack_pro7_bundle([src], root / "out_ok", skip_apfs=True)
            self.assertEqual(rc_ok, 0)
            self.assertEqual(rep_ok["armv80_trap_count"], 0)
            self.assertEqual(rep_ok["armv80_hint_count"], 1)

            rc_strict, _ = p7.pack_pro7_bundle([src], root / "out_strict", skip_apfs=True, strict_hints=True)
            self.assertEqual(rc_strict, 1)

    def test_negative_rejects_forbidden_peripheral_secret_and_appledouble(self):
        # 1. Forbidden peripheral string (constructed dynamically via base64 so test file stays grep-clean)
        forbidden_payload = b"init_driver_" + base64.b64decode(b"ZHVhbHNlbnNl") + b"_hid\n"
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "src"
            (src / "etc").mkdir(parents=True)
            (src / "etc/bad.conf").write_bytes(forbidden_payload)
            rc, rep = p7.pack_pro7_bundle([src], root / "out", skip_apfs=True)
            self.assertEqual(rc, 1)
            self.assertTrue(any(v["rule"] == "forbidden_peripheral" for v in rep["hygiene_violations"]))

        # 2. Secret (Wi-Fi passphrase / Apple ID token / private key)
        secret_samples = [
            b"wpa_" + b"passphrase=SyntheticTestOnly123\n",
            b"X-Apple-GS-" + b"Token: SYNTHETIC_TEST_TOKEN_0123456789\n",
            b"-----BEGIN " + b"RSA PRIVATE KEY-----\nMIIEowIBAAKCAQEA\n",
        ]
        for idx, secret_bytes in enumerate(secret_samples):
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                src = root / "src"
                (src / "etc").mkdir(parents=True)
                (src / "etc" / f"leak{idx}.txt").write_bytes(secret_bytes)
                rc, rep = p7.pack_pro7_bundle([src], root / "out", skip_apfs=True)
                self.assertEqual(rc, 1, f"Secret sample {idx} MUST be rejected")
                self.assertTrue(any(v["rule"].startswith("secret_") for v in rep["hygiene_violations"]))

        # 3. AppleDouble ._* file
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "src"
            (src / "bin").mkdir(parents=True)
            (src / "bin/._sweetd").write_bytes(b"\x00\x05\x16\x07appledouble")
            rc, rep = p7.pack_pro7_bundle([src], root / "out", skip_apfs=True)
            self.assertEqual(rc, 1)
            self.assertTrue(any(v["rule"] == "appledouble_junk" for v in rep["hygiene_violations"]))

        # 4. Forbidden DYLD_INSERT_LIBRARIES in staged LaunchDaemon plist
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "src"
            (src / "LaunchDaemons").mkdir(parents=True)
            bad_plist = plistlib.dumps({
                "Label": "com.bad.inject",
                "ProgramArguments": ["/bin/sh"],
                "EnvironmentVariables": {"DYLD_INSERT_LIBRARIES": "/redwood/lib/evil.dylib"},
            })
            (src / "LaunchDaemons/com.bad.inject.plist").write_bytes(bad_plist)
            rc, rep = p7.pack_pro7_bundle([src], root / "out", skip_apfs=True)
            self.assertEqual(rc, 1)
            self.assertTrue(any(v["rule"] == "forbidden_dyld_insert" for v in rep["hygiene_violations"]))

    def test_negative_rejects_32mib_boot_overflow(self):
        mk = p7.find_mkapfs()
        if mk is None:
            self.skipTest("mkapfs.py not available")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "src"
            (src / "bin").mkdir(parents=True)
            (src / "bin/clean").write_bytes(make_arm64_macho([0xD503201F, 0xD65F03C0]))
            # Add 18 MiB of incompressible pseudo-random data so gzip-9 APFS exceeds 32 MiB budget
            # (stock 10.04 MiB + XNU 7.10 MiB + 18 MiB random > 32 MiB!)
            (src / "bin/blob.dat").write_bytes(os.urandom(18 * 1024 * 1024))
            out = root / "out"
            rc, rep = p7.pack_pro7_bundle([src], out, mkapfs_path=mk)
            self.assertEqual(rc, 1, "Overflow > 32 MiB MUST hard-fail")
            self.assertFalse(rep["budget"]["fits"])
            self.assertLess(rep["budget"]["margin_bytes"], 0)
            self.assertFalse((out / "pro7_root.apfs").exists(), "Overflowing APFS image must be removed")

    def test_e2e_pack_apfs_and_plist_validation(self):
        mk = p7.find_mkapfs()
        if mk is None:
            self.skipTest("mkapfs.py not available")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "src"
            (src / "bin").mkdir(parents=True)
            (src / "lib").mkdir(parents=True)
            (src / "bin/sweetd").write_bytes(make_arm64_macho([0xD503201F, 0xD2800000, 0xD65F03C0]))
            (src / "lib/libhakios.ruca.dylib").write_bytes(make_arm64_macho([0xD503201F, 0xD65F03C0]))
            out = root / "out"
            rep_path = out / "pack_report.json"

            rc = p7.main([
                "--source-dir", str(src),
                "--output-dir", str(out),
                "--mkapfs", str(mk),
                "--json-report", str(rep_path),
            ])
            self.assertEqual(rc, 0)
            rep = json.loads(rep_path.read_text(encoding="utf-8"))
            self.assertTrue(rep["ok"])
            self.assertTrue(rep["budget"]["fits"])
            self.assertEqual(rep["armv80_trap_count"], 0)
            self.assertEqual(len(rep["armv80_audits"]), 2)

            apfs_path = out / "pro7_root.apfs"
            self.assertTrue(apfs_path.is_file())
            apfs_hdr = apfs_path.read_bytes()[:64]
            self.assertEqual(apfs_hdr[32:36], b"NXSB", "Expected valid APFS NXSB container magic")

            # Verify generated plists & disabled overrides
            stage = out / "stage"
            for rel_pl in rep["generated_plists"]:
                pl_data = plistlib.loads((stage / rel_pl).read_bytes())
                self.assertIn("Label", pl_data)
                self.assertIn("ProgramArguments", pl_data)
                self.assertNotIn("EnvironmentVariables", pl_data)

            dis = plistlib.loads((stage / "etc/disabled.plist").read_bytes())
            self.assertTrue(dis["com.apple.photoanalysisd"])
            self.assertTrue(dis["com.apple.fitcored"])
            self.assertFalse(dis["com.apple.SpringBoard"])
            self.assertFalse(dis["com.apple.mediaremoted"])
            self.assertFalse(dis["com.apple.bluetoothd"])
            self.assertFalse(dis["com.apple.sharingd"])
            self.assertFalse(dis["com.apple.rapportd"])
            self.assertFalse(dis["com.apple.sapd"])

            # Verify presets & eMMC manifest emitted
            presets_txt = (out / "pro7_boot_presets.txt").read_text(encoding="utf-8")
            for st in ("stage1_hello", "stage2_usb_emmc", "stage3_osmesa_sb", "stage4_mali_panfrost", "stage5_full_daily"):
                self.assertIn(f"[{st}]", presets_txt)
            manifest = json.loads((out / "pro7_emmc_xnusys_manifest.json").read_text(encoding="utf-8"))
            self.assertTrue(manifest["osmesa_ext"])
            self.assertEqual(manifest["emmc_partition"], "xnusys")

    def test_real_vm_f45_stage_dry_run_pack(self):
        """Real dry-run pack against build:/mnt/rb3/hakios-spill/f45-work/i16-ul-stage when run on build VM."""
        f45_stage = Path("/mnt/rb3/hakios-spill/f45-work/i16-ul-stage")
        if not f45_stage.is_dir():
            self.skipTest("f45-work/i16-ul-stage not present on this host (run on build VM)")
        mk = p7.find_mkapfs()
        self.assertIsNotNone(mk, "mkapfs.py must be present on build VM")
        kernel = Path("/mnt/rb3/hakios-spill/meizu-artifacts/mach.development.meizu_armv80")
        osmesa = Path("/mnt/forge/vlad/hakios/vayu-dev/userland/obj/libOSMesa.8.dylib")
        metal = Path("/mnt/forge/vlad/hakios/vayu-dev/userland/obj/HakiosMetal")
        hello = Path("/mnt/rb3/hakios-spill/meizu-artifacts/hello")
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "pro7_f45_out"
            rc, rep = p7.pack_pro7_bundle(
                source_dirs=[f45_stage],
                output_dir=out,
                mkapfs_path=mk,
                kernel_path=kernel if kernel.is_file() else None,
                osmesa_path=osmesa if osmesa.is_file() else None,
                metal_path=metal if metal.is_file() else None,
                hello_path=hello if hello.is_file() else None,
                osmesa_ext=True,
            )
            self.assertEqual(rc, 0, f"Real f45 pack failed: {rep}")
            self.assertTrue(rep["ok"])
            self.assertEqual(rep["armv80_trap_count"], 0)
            self.assertEqual(rep["hygiene_violations"], [])
            self.assertTrue(rep["budget"]["fits"])
            self.assertGreaterEqual(len(rep["armv80_audits"]), 3)
            apfs_path = out / "pro7_root.apfs"
            self.assertTrue(apfs_path.is_file())
            self.assertEqual(apfs_path.read_bytes()[32:36], b"NXSB")


if __name__ == "__main__":
    unittest.main(verbosity=2)

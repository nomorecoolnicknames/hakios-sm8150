#!/usr/bin/env python3
"""test_p7w4_01_sb_rootfs.py — Comprehensive unittest suite (16 tests) for
P7W4-01 Meizu PRO 7 Full Bootable iOS 16.5 SpringBoard `xnusys` Rootfs Builder
and Safe TWRP/adb Deployer.

Covers:
  1. 49 disabled A53 CPU hogs + 67 protected daily-driver services (incl. SpringBoard,
     backboardd, mediaremoted, bluetoothd, sharingd, rapportd, sapd, meizu_rear_iosd)
     in disabled.plist & disabled.501.plist.
  2. /redwood/etc/inject.conf strictly via kern.exec_inject (incl. libhakios.ruca.dylib,
     libmeizu_rear_inject.dylib, libpro7_a53_boost.dylib, libpro7_sb_bridge.dylib,
     libpro7_vcodec_vt.dylib).
  3. ARMv8.0-A Mach-O trap rejection (LSE LDADD/CAS, PAN, PAC RETAA, DotProd UDOT, JSCVT).
  4. ARMv8.0-A safe HINT NOP (XPACLRI/BTI): allowed by default, rejected under --strict-hints.
  5. Strict Hygiene: secrets rejection (Wi-Fi passphrase, PMK, private key, Apple GS token, IMEI/ICCID/IMSI).
  6. Strict Hygiene: proprietary vendor blob rejection (MT6625 FW, ADSP, amp calibration, preloader/nvram).
  7. Strict Hygiene: AppleDouble `._*` & `.DS_Store` rejection.
  8. Strict Hygiene: `DYLD_INSERT_LIBRARIES` inside LaunchDaemon plist rejection.
  9. Strict Hygiene: forbidden peripheral identifier rejection (filename & content).
 10. `osmesa_ext=1`: installs Midgard v5 libOSMesa.8.dylib + HakiosMetal under /usr/lib/redwood/
     with /redwood/lib/* symlinks, SHA-256, and ARMv8.0-A audit.
 11. End-to-end overlay APFS build via real `mkapfs.py` -> NXSB superblock, manifest, eMMC layout.
 12. End-to-end full iOS 16.5 synthetic rootfs build -> stage0 `/sbin/launchd` + `launchd.ios`,
     Cryptexes/OS + App + dyld_shared_cache_arm64, LaunchDaemons symlink, valid `pro7_xnusys_full.apfs`.
 13. Real synthetic `vayu` APFS container inspection & provenance recording (`--vayu-apfs`).
 14. Deployer serial guard: rejects missing/empty serial and hard-blocked serials
     (`FORBIDDEN_SERIALS` and `0123456789ABCDEF`).
 15. Deployer safety guard: refuses `fastboot flash` and any write to `boot`, `lk`, `preloader`,
     `nvram`, `tee1`, `tee2`, `proinfo`, `/dev/block/*`, or paths outside `/data/hakios/`.
 16. Mocked TWRP `userdata-file` deploy + SHA-256 readback match, mismatch rollback,
     low-space rejection, and `dry-run` zero-execution guarantee.
"""
from __future__ import annotations

import os

# read by the tool when it is imported
os.environ["FORBIDDEN_SERIALS"] = "VAYUTEST0001,OTHERTEST0002"

import base64
import json
import os
import plistlib
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from typing import List, Sequence

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

import build_pro7_springboard_rootfs as builder  # noqa: E402
import pro7_xnusys_deploy as deployer  # noqa: E402


def make_arm64_macho(insns: List[int]) -> bytes:
    """Build a minimal valid thin 64-bit arm64 Mach-O with one __TEXT,__text section."""
    mz = builder.load_mz12_scanner()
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


def make_minimal_apfs_blob(size: int = 8192) -> bytes:
    """Construct a minimal synthetic buffer with valid NXSB magic at offset 32."""
    buf = bytearray(size)
    struct.pack_into("<QQQ", buf, 0, 0x1122334455667788, 1, 1)
    buf[32:36] = b"NXSB"
    struct.pack_into("<IQ", buf, 36, 4096, size // 4096)
    return bytes(buf)


class MockAdbRunner(deployer.SafeAdbRunner):
    """Injectable mock adb runner that still enforces check_command_safety()."""

    def __init__(
        self,
        state: str = "recovery",
        free_kib: int = 8 * 1024 * 1024,
        remote_sha_override: str | None = None,
        expected_sha: str = "",
    ) -> None:
        super().__init__(dry_run=False)
        self.state = state
        self.free_kib = free_kib
        self.remote_sha_override = remote_sha_override
        self.expected_sha = expected_sha

    def run(self, argv: Sequence[str], timeout: float = 600.0) -> deployer.CmdResult:
        cmd = list(argv)
        deployer.check_command_safety(cmd)
        self.history.append(cmd)
        if "get-state" in cmd:
            return deployer.CmdResult(0, f"{self.state}\n", "")
        if "push" in cmd:
            return deployer.CmdResult(0, "1 file pushed.\n", "")
        if "shell" in cmd:
            sh = cmd[cmd.index("shell") + 1]
            if "df -k /data" in sh:
                return deployer.CmdResult(
                    0,
                    f"Filesystem 1K-blocks Used Available Use% Mounted on\n"
                    f"/dev/block/dm-0 52428800 1000000 {self.free_kib} 2% /data\n",
                    "",
                )
            if "sha256sum" in sh:
                sha = self.remote_sha_override if self.remote_sha_override is not None else self.expected_sha
                return deployer.CmdResult(0, f"{sha}  /data/hakios/pro7_xnusys.apfs\n", "")
            return deployer.CmdResult(0, "", "")
        return deployer.CmdResult(0, "", "")


class TestPro7SpringBoardRootfsBuilder(unittest.TestCase):
    def test_01_calm_counts_49_disabled_67_protected(self):
        calm_path = builder._first_existing(None, builder.DEFAULT_CALM_CANDIDATES, "calm")
        profile_path = builder._first_existing(None, builder.DEFAULT_PROFILE_CANDIDATES, "profile")
        calm = json.loads(calm_path.read_text(encoding="utf-8"))
        profile = json.loads(profile_path.read_text(encoding="utf-8"))

        self.assertEqual(builder.validate_calm_and_profile(calm, profile), [])
        raw_plist, stats = builder.generate_disabled_plist_bytes(calm)
        parsed = plistlib.loads(raw_plist)

        self.assertEqual(stats["disabled_count"], 49)
        self.assertEqual(stats["protected_services_count"], 67)
        self.assertGreaterEqual(stats["forced_enabled_labels_count"], 67)

        # Disabled hogs must be True
        for hog in ("com.apple.photoanalysisd", "com.apple.fileindexerd", "com.apple.duetexpertd", "com.apple.watchdogd"):
            self.assertIs(parsed[hog], True, f"{hog} must be disabled")

        # Essential daily-driver services must be explicitly forced enabled (False)
        for req_enabled in (
            "com.apple.SpringBoard",
            "com.apple.backboardd",
            "com.apple.mediaserverd",
            "com.apple.mediaremoted",
            "com.apple.bluetoothd",
            "com.apple.sharingd",
            "com.apple.rapportd",
            "com.apple.sapd",
            "com.meizu.rear-iosd",
            "com.meizu.sweetd",
        ):
            self.assertIn(req_enabled, parsed, f"{req_enabled} missing from disabled.plist")
            self.assertIs(parsed[req_enabled], False, f"{req_enabled} must be forced enabled (<false/>)")

    def test_02_inject_conf_kern_exec_inject_complete(self):
        calm_path = builder._first_existing(None, builder.DEFAULT_CALM_CANDIDATES, "calm")
        calm = json.loads(calm_path.read_text(encoding="utf-8"))
        conf_txt, rules = builder.generate_inject_conf(calm)

        self.assertNotIn("DYLD_INSERT_LIBRARIES", conf_txt.replace("NO DYLD_INSERT_LIBRARIES", ""))
        libs = {r["library"] for r in rules}
        for req_lib in (
            "/redwood/lib/libhakios.ruca.dylib",
            "/redwood/lib/libmeizu_rear_inject.dylib",
            "/redwood/lib/libpro7_a53_boost.dylib",
            "/redwood/lib/libpro7_sb_bridge.dylib",
            "/redwood/lib/libpro7_vcodec_vt.dylib",
        ):
            self.assertIn(req_lib, libs, f"Missing required inject.conf library {req_lib}")
            self.assertIn(req_lib, conf_txt)

    def test_03_armv80_rejects_lse_pan_pac_fp16_dotprod(self):
        trap_cases = [
            ("lse_ldadd", [0xD503201F, 0xF8210000, 0xD65F03C0]),
            ("lse_cas", [0xC8A17C00, 0xD65F03C0]),
            ("pan_msr", [0xD500419F, 0xD65F03C0]),
            ("pac_retaa", [0xD65F0BFF]),
            ("dotprod_udot", [0x6E829420, 0xD65F03C0]),
            ("jscvt_fjcvtzs", [0x1E7E0000, 0xD65F03C0]),
        ]
        for name, insns in trap_cases:
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                ov = root / "ov"
                (ov / "bin").mkdir(parents=True)
                (ov / "bin" / name).write_bytes(make_arm64_macho(insns))
                out = root / "out"
                rc, rep = builder.build_pro7_springboard_rootfs(
                    output_dir=out, mode="overlay", overlay_dirs=[ov], dry_run=True
                )
                self.assertEqual(rc, 1, f"{name} MUST hard-fail ARMv8.0-A gate")
                self.assertFalse(rep["ok"])
                self.assertGreater(rep["armv80_trap_count"], 0)

    def test_04_armv80_safe_hint_default_vs_strict(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ov = root / "ov"
            (ov / "lib").mkdir(parents=True)
            # XPACLRI (0xD50320FF) + BTI c (0xD503245F) + RET
            (ov / "lib/libhint_safe.dylib").write_bytes(make_arm64_macho([0xD50320FF, 0xD503245F, 0xD65F03C0]))

            rc_ok, rep_ok = builder.build_pro7_springboard_rootfs(
                output_dir=root / "out_ok", mode="overlay", overlay_dirs=[ov], dry_run=True
            )
            self.assertEqual(rc_ok, 0)
            self.assertEqual(rep_ok["armv80_trap_count"], 0)
            self.assertEqual(rep_ok["armv80_hint_count"], 2)

            rc_strict, rep_strict = builder.build_pro7_springboard_rootfs(
                output_dir=root / "out_strict", mode="overlay", overlay_dirs=[ov], dry_run=True, strict_hints=True
            )
            self.assertEqual(rc_strict, 1)
            self.assertFalse(rep_strict["ok"])

    def test_05_hygiene_rejects_secrets(self):
        samples = [
            b"wpa_" + b"passphrase=SyntheticSecret999\n",
            b"wifi_" + b"pmk=" + (b"a1b2c3d4" * 8) + b"\n",
            b"-----BEGIN " + b"EC PRIVATE KEY-----\nMHcCAQEEI...\n",
            b"X-Apple-GS-" + b"Token: SYNTHETIC_SECRET_TOKEN_123456\n",
            b"imei=358240051111110\n",
            b"iccid=8970101999999999999\n",
            b"imsi=250019999999999\n",
        ]
        for idx, payload in enumerate(samples):
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                ov = root / "ov"
                (ov / "etc").mkdir(parents=True)
                (ov / "etc" / f"leak_{idx}.conf").write_bytes(payload)
                rc, rep = builder.build_pro7_springboard_rootfs(
                    output_dir=root / "out", mode="overlay", overlay_dirs=[ov], dry_run=True
                )
                self.assertEqual(rc, 1, f"Secret sample {idx} MUST be rejected")
                self.assertTrue(any(v["rule"].startswith("secret_") for v in rep["hygiene_violations"]))

    def test_06_hygiene_rejects_vendor_blobs(self):
        blob_names = [
            "etc/WIFI_RAM_CODE_MT6625.bin",
            "etc/adsp.mdt",
            "etc/aw882xx_acf.bin",
            "etc/preloader_pro7.bin",
            "etc/nvram.bin",
        ]
        for rel in blob_names:
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                ov = root / "ov"
                p = ov / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"\x00\x01\x02\x03vendorblob")
                rc, rep = builder.build_pro7_springboard_rootfs(
                    output_dir=root / "out", mode="overlay", overlay_dirs=[ov], dry_run=True
                )
                self.assertEqual(rc, 1, f"Vendor blob {rel} MUST be rejected")
                self.assertTrue(any(v["rule"].startswith("vendor_blob") for v in rep["hygiene_violations"]))

    def test_07_hygiene_rejects_appledouble_and_ds_store(self):
        for junk in ("bin/._SpringBoard", "etc/.DS_Store"):
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                ov = root / "ov"
                p = ov / junk
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"\x00\x05\x16\x07junk")
                rc, rep = builder.build_pro7_springboard_rootfs(
                    output_dir=root / "out", mode="overlay", overlay_dirs=[ov], dry_run=True
                )
                self.assertEqual(rc, 1)
                self.assertTrue(any(v["rule"] == "appledouble_junk" for v in rep["hygiene_violations"]))

    def test_08_hygiene_rejects_dyld_insert_in_launchdaemon(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ov = root / "ov"
            (ov / "LaunchDaemons").mkdir(parents=True)
            bad_plist = plistlib.dumps({
                "Label": "com.bad.daemon",
                "ProgramArguments": ["/redwood/bin/foo"],
                "EnvironmentVariables": {"DYLD_INSERT_LIBRARIES": "/redwood/lib/evil.dylib"},
            })
            (ov / "LaunchDaemons/com.bad.daemon.plist").write_bytes(bad_plist)
            rc, rep = builder.build_pro7_springboard_rootfs(
                output_dir=root / "out", mode="overlay", overlay_dirs=[ov], dry_run=True
            )
            self.assertEqual(rc, 1)
            self.assertTrue(any(v["rule"] == "forbidden_dyld_insert" for v in rep["hygiene_violations"]))

    def test_09_hygiene_rejects_forbidden_controller_terms(self):
        tok = base64.b64decode(b"ZHVhbHNlbnNl")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ov = root / "ov"
            (ov / "etc").mkdir(parents=True)
            (ov / "etc/bad_cfg.txt").write_bytes(b"driver=" + tok + b"_hid\n")
            rc, rep = builder.build_pro7_springboard_rootfs(
                output_dir=root / "out", mode="overlay", overlay_dirs=[ov], dry_run=True
            )
            self.assertEqual(rc, 1)
            self.assertTrue(any(v["rule"] == "forbidden_peripheral" for v in rep["hygiene_violations"]))

    def test_10_osmesa_ext_installs_midgard_and_metal(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            clean_bin = make_arm64_macho([0xD503201F, 0xD2800000, 0xD65F03C0])
            osmesa = root / "libOSMesa.8.dylib"
            metal = root / "HakiosMetal"
            osmesa.write_bytes(clean_bin)
            metal.write_bytes(clean_bin)
            out = root / "out"

            rc, rep = builder.build_pro7_springboard_rootfs(
                output_dir=out,
                mode="overlay",
                osmesa_path=osmesa,
                metal_path=metal,
                dry_run=True,
                keep_stage=True,
            )
            self.assertEqual(rc, 0, f"Unexpected failure: {rep.get('error')}")
            self.assertEqual(rep["armv80_trap_count"], 0)
            self.assertEqual(len(rep["osmesa_ext"]["installed_libs"]), 2)
            self.assertTrue((out / "stage/usr/lib/redwood/libOSMesa.8.dylib").is_file())
            self.assertTrue((out / "stage/usr/lib/redwood/HakiosMetal").is_file())
            self.assertEqual(
                os.readlink(out / "stage/redwood/lib/libOSMesa.8.dylib"),
                "/usr/lib/redwood/libOSMesa.8.dylib",
            )
            self.assertEqual(
                os.readlink(out / "stage/redwood/lib/HakiosMetal"),
                "/usr/lib/redwood/HakiosMetal",
            )

    def test_11_e2e_overlay_apfs_pack_nxsb_and_manifest(self):
        mk = builder.find_mkapfs()
        if mk is None:
            self.skipTest("mkapfs.py not available")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ov = root / "ov"
            (ov / "bin").mkdir(parents=True)
            (ov / "lib").mkdir(parents=True)
            clean_bin = make_arm64_macho([0xD503201F, 0xD65F03C0])
            (ov / "bin/meizu_rear_iosd").write_bytes(clean_bin)
            (ov / "lib/libpro7_sb_bridge.dylib").write_bytes(clean_bin)
            (ov / "lib/libpro7_vcodec_vt.dylib").write_bytes(clean_bin)
            osmesa = root / "libOSMesa.8.dylib"
            osmesa.write_bytes(clean_bin)
            out = root / "out"

            rc = builder.main([
                "--output-dir", str(out),
                "--mode", "overlay",
                "--overlay-dir", str(ov),
                "--osmesa", str(osmesa),
                "--mkapfs", str(mk),
            ])
            self.assertEqual(rc, 0)
            apfs = out / "pro7_xnusys_overlay.apfs"
            self.assertTrue(apfs.is_file())
            self.assertEqual(apfs.read_bytes()[32:36], b"NXSB")

            manifest = json.loads((out / "pro7_springboard_manifest.json").read_text(encoding="utf-8"))
            self.assertTrue(manifest["ok"])
            self.assertEqual(manifest["armv80_trap_count"], 0)
            self.assertGreaterEqual(len(manifest["armv80_audits"]), 4)
            self.assertEqual(manifest["apfs_nxsb"]["block_size"], 4096)

            layout_txt = (out / "pro7_emmc_layout.txt").read_text(encoding="utf-8")
            self.assertIn("emmc_root=1", layout_txt)
            self.assertIn("osmesa_ext=1", layout_txt)
            self.assertIn("com.apple.mediaremoted", layout_txt)
            self.assertIn("/data/hakios/pro7_xnusys.apfs", layout_txt)

    def test_12_e2e_full_mode_synthetic_ios16_rootfs(self):
        mk = builder.find_mkapfs()
        if mk is None:
            self.skipTest("mkapfs.py not available")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            clean_bin = make_arm64_macho([0xD503201F, 0xD65F03C0])

            # Build synthetic iOS 16.5 rootfs + cryptex + dyld cache + stage0
            ios_root = root / "ios_rootfs"
            (ios_root / "sbin").mkdir(parents=True)
            (ios_root / "System/Library/LaunchDaemons").mkdir(parents=True)
            (ios_root / "System/Library/CoreServices/SpringBoard.app").mkdir(parents=True)
            (ios_root / "private/var/staged_system_apps/TestApp.app").mkdir(parents=True)
            (ios_root / "sbin/launchd").write_bytes(b"APPLE_LAUNCHD_STUB")
            (ios_root / "System/Library/LaunchDaemons/com.apple.stock.plist").write_text("<plist/>")
            (ios_root / "System/Library/CoreServices/SpringBoard.app/SpringBoard").write_bytes(clean_bin)
            (ios_root / "private/var/staged_system_apps/TestApp.app/Info.plist").write_text("<plist/>")

            cryptex_os = root / "cryptex_os"
            (cryptex_os / "usr/lib").mkdir(parents=True)
            (cryptex_os / "usr/lib/libobjc.A.dylib").write_bytes(b"stub")

            cryptex_app = root / "cryptex_app"
            (cryptex_app / "Applications").mkdir(parents=True)
            (cryptex_app / "Applications/Safari.txt").write_text("ok")

            dyld_dir = root / "dyld_cache"
            dyld_dir.mkdir(parents=True)
            (dyld_dir / "dyld_shared_cache_arm64").write_bytes(b"dyld_v1   arm64")
            (dyld_dir / "dyld_shared_cache_arm64.symbols").write_bytes(b"SKIP_ME")

            stage0 = root / "stage0"
            stage0.write_bytes(clean_bin)

            ov = root / "ov"
            (ov / "bin").mkdir(parents=True)
            (ov / "bin/sweetd").write_bytes(clean_bin)

            out = root / "out"
            rc, rep = builder.build_pro7_springboard_rootfs(
                output_dir=out,
                mode="full",
                ios_rootfs=ios_root,
                cryptex_os=cryptex_os,
                cryptex_app=cryptex_app,
                dyld_cache_dir=dyld_dir,
                stage0_path=stage0,
                overlay_dirs=[ov],
                mkapfs_path=mk,
                keep_stage=True,
            )
            self.assertEqual(rc, 0, f"Full mode failed: {rep.get('error')}")
            self.assertTrue((out / "pro7_xnusys_full.apfs").is_file())
            self.assertEqual((out / "pro7_xnusys_full.apfs").read_bytes()[32:36], b"NXSB")
            stage = out / "stage"
            self.assertEqual((stage / "sbin/launchd.ios").read_bytes(), b"APPLE_LAUNCHD_STUB")
            self.assertEqual((stage / "sbin/launchd").read_bytes(), clean_bin)
            self.assertEqual(os.readlink(stage / "System/Library/LaunchDaemons"), "/redwood/LaunchDaemons")
            self.assertTrue((stage / "Applications/TestApp.app/Info.plist").is_file())
            self.assertTrue((stage / "System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64").is_file())
            self.assertFalse((stage / "System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64.symbols").exists())
            self.assertTrue((stage / "private/var/db/com.apple.xpc.launchd/disabled.plist").is_file())
            self.assertTrue((stage / "private/var/db/com.apple.xpc.launchd/disabled.501.plist").is_file())
            self.assertTrue((stage / "redwood/etc/inject.conf").is_file())
            # Source ios_rootfs must remain completely untouched
            self.assertTrue((ios_root / "sbin/launchd").is_file())
            self.assertFalse((ios_root / "sbin/launchd.ios").exists())

    def test_13_vayu_apfs_inspection_and_overlay_composition(self):
        mk = builder.find_mkapfs()
        if mk is None:
            self.skipTest("mkapfs.py not available")
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            vayu_src = root / "vayu_src"
            (vayu_src / "sbin").mkdir(parents=True)
            (vayu_src / "sbin/init").write_bytes(b"vayu_stub")
            vayu_apfs = root / "vayu_system.apfs"
            import subprocess
            proc = subprocess.run([sys.executable, str(mk), "-z", "-o", str(vayu_apfs), f"System={vayu_src}"], check=True)
            self.assertEqual(proc.returncode, 0)

            out = root / "out"
            rc, rep = builder.build_pro7_springboard_rootfs(
                output_dir=out, mode="overlay", vayu_apfs=vayu_apfs, mkapfs_path=mk, dry_run=True
            )
            self.assertEqual(rc, 0)
            self.assertIsNotNone(rep["vayu_apfs_info"])
            self.assertEqual(rep["vayu_apfs_info"]["block_size"], 4096)
            self.assertGreater(rep["vayu_apfs_info"]["block_count"], 0)
            self.assertEqual(len(rep["vayu_apfs_info"]["sha256"]), 64)


class TestPro7XnusysDeploySafetyAndMock(unittest.TestCase):
    def test_14_deploy_serial_guard_and_forbidden_serials(self):
        with self.assertRaises(deployer.SafetyError):
            deployer.validate_serial(None)
        with self.assertRaises(deployer.SafetyError):
            deployer.validate_serial("   ")
        for bad in ("VAYUTEST0001", "vayutest0001", "OTHERTEST0002", "othertest0002", "0123456789ABCDEF", "0123456789abcdef"):
            with self.assertRaises(deployer.SafetyError, msg=f"{bad} MUST be blocked"):
                deployer.validate_serial(bad)
        self.assertEqual(deployer.validate_serial("PRO7TEST0001"), "PRO7TEST0001")

    def test_15_deploy_refuses_fastboot_flash_and_protected_partitions(self):
        # Fastboot flash hard-blocked
        for bad_cmd in (
            ["fastboot", "-s", "PRO7TEST0001", "flash", "boot", "boot.img"],
            ["fastboot", "-s", "PRO7TEST0001", "erase", "userdata"],
            ["adb", "-s", "PRO7TEST0001", "shell", "dd if=/data/a of=/dev/block/by-name/boot"],
            ["adb", "-s", "PRO7TEST0001", "shell", "sgdisk --new=1 /dev/block/mmcblk0"],
            ["adb", "-s", "PRO7TEST0001", "push", "x.apfs", "/dev/block/by-name/preloader"],
        ):
            with self.assertRaises(deployer.SafetyError, msg=f"Command MUST be refused: {bad_cmd}"):
                deployer.check_command_safety(bad_cmd)

        # Protected partitions & unsafe remote paths refused
        for bad_path in (
            "/dev/block/by-name/boot",
            "/dev/block/by-name/lk",
            "/dev/block/by-name/preloader",
            "/dev/block/by-name/nvram",
            "/dev/block/by-name/tee1",
            "/dev/block/by-name/tee2",
            "/dev/block/by-name/proinfo",
            "/data/hakios/../boot/x.apfs",
            "/system/pro7_xnusys.apfs",
            "/data/hakios/preloader",
        ):
            with self.assertRaises(deployer.SafetyError, msg=f"Remote path MUST be refused: {bad_path}"):
                deployer.validate_remote_path(bad_path)

    def test_16_deploy_mocked_twrp_userdata_file_and_sha256_readback(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            img = root / "pro7_xnusys_full.apfs"
            img.write_bytes(make_minimal_apfs_blob(16384))
            _, expected_sha = deployer.validate_apfs_image(img)

            # A. Dry-run executes ZERO commands
            dry_rep = deployer.deploy_xnusys_image(
                serial="PRO7TEST0001", image_path=img, mode="dry-run"
            )
            self.assertTrue(dry_rep.ok)
            self.assertEqual(dry_rep.executed_commands, [])
            self.assertGreaterEqual(len(dry_rep.planned_commands), 7)

            # B. Successful mocked TWRP userdata-file deploy + SHA-256 readback
            mock_ok = MockAdbRunner(state="recovery", expected_sha=expected_sha)
            ok_rep = deployer.deploy_xnusys_image(
                serial="PRO7TEST0001", image_path=img, mode="userdata-file", runner=mock_ok
            )
            self.assertTrue(ok_rep.ok)
            self.assertEqual(ok_rep.remote_sha256, expected_sha)
            self.assertEqual(ok_rep.device_state, "recovery")
            self.assertTrue(any("push" in c for c in mock_ok.history))
            self.assertTrue(any("mv -f" in " ".join(c) for c in mock_ok.history))

            # C. SHA-256 mismatch triggers temp file deletion & DeployError
            mock_bad = MockAdbRunner(state="recovery", remote_sha_override="0" * 64)
            with self.assertRaises(deployer.DeployError):
                deployer.deploy_xnusys_image(
                    serial="PRO7TEST0001", image_path=img, mode="userdata-file", runner=mock_bad
                )
            self.assertTrue(any("rm -f" in " ".join(c) for c in mock_bad.history))

            # D. Insufficient /data free space refuses before pushing
            mock_full = MockAdbRunner(state="recovery", free_kib=1024, expected_sha=expected_sha)
            with self.assertRaises(deployer.DeployError):
                deployer.deploy_xnusys_image(
                    serial="PRO7TEST0001", image_path=img, mode="userdata-file", runner=mock_full
                )
            self.assertFalse(any("push" in c for c in mock_full.history))


if __name__ == "__main__":
    unittest.main(verbosity=2)

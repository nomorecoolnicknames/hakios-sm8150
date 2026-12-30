#!/usr/bin/env python3
"""Unit tests for run_f43_bench.py (Round f43, F43-10):
  - PPM P6 parsing & RGB/luma/percentile/contrast stats
  - Strict black-frame rejection (refuses PASS on black or dark frames)
  - Lit rear (>= 15) vs front (>= 10) verdict thresholds
  - Unconditional torch OFF inside `try/finally` even when rear capture fails or raises!
  - Strict `-s <serial>` enforcement for adb/fastboot helpers
  - No-sudo AFC READ_DIR parser, ruca_selftest 10/10 parser, launchd CPU parser, 5140 markers parser
  - Full mock 3-OS end-to-end bench runs (`ios16`, `ios27`, `macos`) producing valid JSON summaries.
"""
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import run_f43_bench as bench


def make_ppm_bytes(w: int, h: int, r: int, g: int, b: int, comment: str = "") -> bytes:
    hdr = f"P6\n# {comment}\n{w} {h}\n255\n" if comment else f"P6\n{w} {h}\n255\n"
    return hdr.encode("ascii") + bytes([r, g, b]) * (w * h)


def make_gradient_ppm(w: int, h: int, lo: int, hi: int) -> bytes:
    hdr = f"P6\n{w} {h}\n255\n".encode("ascii")
    buf = bytearray()
    span = max(1, w * h - 1)
    for i in range(w * h):
        v = lo + ((hi - lo) * i) // span
        buf.extend((v, v, v))
    return hdr + bytes(buf)


class FakeTransport(bench.DeviceTransport):
    """In-memory deterministic transport simulating phone responses for unit tests."""

    def __init__(self, target_os: str, fail_rear_1x: bool = False, raise_on_rear_05x: bool = False,
                 black_rear: bool = False, afc_ok: bool = True, ruca_ok: bool = True):
        super().__init__(host="10.11.0.2", serial="VAYUTEST0001")
        self.target_os = target_os
        self.fail_rear_1x = fail_rear_1x
        self.raise_on_rear_05x = raise_on_rear_05x
        self.black_rear = black_rear
        self.afc_ok = afc_ok
        self.ruca_ok = ruca_ok
        self.commands_log = []
        self.torch_level = 0
        self.torch_off_called = False
        self.remote_files = {}

    def sweetd_text(self, args, timeout=45):
        self.commands_log.append(list(args))
        if "--torch-off" in args:
            self.torch_level = 0
            self.torch_off_called = True
            return 0, '{"torch_dev":"/dev/hakios-torch","level":0,"status":"off"}\n'
        if "--torch-status" in args:
            return 0, json.dumps({"torch_dev": "/dev/hakios-torch", "level": self.torch_level}) + "\n"
        if args and args[0].endswith("mac13_cam_photo") and "--sensor" in args:
            sensor = int(args[args.index("--sensor") + 1])
            torch_req = int(args[args.index("--torch") + 1])
            out_path = args[args.index("--out") + 1]
            if torch_req > 0:
                self.torch_level = torch_req
            if sensor == 1 and self.fail_rear_1x:
                return 1, "capture failed EIO\n"
            if sensor == 3 and self.raise_on_rear_05x:
                raise RuntimeError("simulated USB disconnect during rear_05x")
            if sensor in (1, 3):
                ppm = make_ppm_bytes(16, 12, 0, 0, 0) if self.black_rear else make_gradient_ppm(16, 12, 20, 180)
            else:
                # Front sensor: assert torch was ALREADY turned OFF before front capture runs!
                assert self.torch_level == 0, "Torch MUST be OFF before front sensor capture!"
                ppm = make_gradient_ppm(16, 12, 12, 95)
            self.remote_files[out_path] = ppm
            return 0, json.dumps({"sensor": sensor, "out": out_path}) + "\n"
        if args and args[0] == "rm":
            for p in args[1:]:
                self.remote_files.pop(p, None)
            return 0, ""
        if args and args[0] == "/redwood/bin/ruca_selftest":
            if self.target_os == "macos":
                return 127, "No such file or directory"
            if self.ruca_ok:
                return 0, "RUCA_SELFTEST: 10/10 PASS\n"
            return 1, "RUCA_SELFTEST: 8/10 PASS\n"
        if args and ("ps" in args[0]):
            cpu = "82.4" if self.target_os == "ios27" else "3.2"
            return 0, f"1 {cpu} /sbin/launchd\n"
        return 0, ""

    def sweetd_pull(self, remote_path, local_path, timeout=60):
        data = self.remote_files.get(remote_path)
        if data is None:
            return 1
        with open(local_path, "wb") as fp:
            fp.write(data)
        return 0

    def ctrl_5141(self, cmd, timeout=4.0):
        if cmd == "ping":
            return "pong"
        if cmd == "status":
            if self.target_os == "macos":
                return "ok bulk=4 WindowServer=40"
            return "ok"
        return "ok"

    def read_5140_snapshot(self, log_file=None, duration_s=2.0):
        if self.target_os == "ios16":
            return "vayu-ipa-data: GSI/tables READY (filter_accept=1 vendor_acks=1)\n"
        if self.target_os == "ios27":
            return "vayu-venus: wrapper hw=0x5010002f power mode 4 19/19 OK\n"
        return "WindowServer[40]: Metal 1080x2400 gpu=2/2\nvfs: getattrlistbulk union bulk=4\n"

    def run_afc_list(self, remote_dir, wait_ready=20):
        if not self.afc_ok:
            return 1, "", "Apple USB device 05ac:12a8 not found"
        out = (
            "QueryType: {'Type': 'com.apple.mobile.lockdown'}\n"
            "  ProductType: iPhone10,3\n"
            "  ProductVersion: 16.5\n"
            "  USB iSerialNumber: 6552418b (UDID match=YES)\n"
            f"AFC READ_DIR {remote_dir} (12 items):\n"
            "  IMG_0001.JPG                         size=    123456 ifmt=S_IFREG\n"
        )
        return 0, out, ""

    def capture_screenshot(self, out_png):
        with open(out_png, "wb") as fp:
            fp.write(b"\x89PNG\r\n\x1a\nFAKEPNG")
        return True, "saved 15 B"


class TestF43Bench(unittest.TestCase):
    def test_serial_enforcement_adb_and_fastboot(self):
        self.assertEqual(bench.build_adb_cmd("VAYUTEST0001", "shell", "id"), ["adb", "-s", "VAYUTEST0001", "shell", "id"])
        self.assertEqual(bench.build_fastboot_cmd("VAYUTEST0001", "devices"), ["fastboot", "-s", "VAYUTEST0001", "devices"])
        with self.assertRaises(ValueError):
            bench.build_adb_cmd("", "devices")
        with self.assertRaises(ValueError):
            bench.build_fastboot_cmd("   ", "reboot")

    def test_ppm_parse_and_stats(self):
        ppm = make_ppm_bytes(10, 6, 100, 150, 50, comment="vayu test")
        w, h, rgb = bench.parse_ppm_p6(ppm)
        self.assertEqual((w, h), (10, 6))
        self.assertEqual(len(rgb), 10 * 6 * 3)
        st = bench.compute_rgb_stats(w, h, rgb)
        self.assertEqual(st["mean_r"], 100.0)
        self.assertEqual(st["mean_g"], 150.0)
        self.assertEqual(st["mean_b"], 50.0)
        # BT.601 luma for (100, 150, 50) ~= 123.6
        self.assertAlmostEqual(st["mean_y"], 124.0, delta=1.0)
        self.assertEqual(st["nonzero_pct"], 100.0)

        # Bad/truncated PPM rejected
        with self.assertRaises(ValueError):
            bench.parse_ppm_p6(b"P5\n4 4\n255\n" + b"\x00" * 16)
        with self.assertRaises(ValueError):
            bench.parse_ppm_p6(b"P6\n4 4\n255\n" + b"\x00" * 10)

    def test_black_frame_rejection_and_thresholds(self):
        # Solid black frame MUST FAIL on all roles
        _, _, black_rgb = bench.parse_ppm_p6(make_ppm_bytes(16, 16, 0, 0, 0))
        black_st = bench.compute_rgb_stats(16, 16, black_rgb)
        for role in ("rear_1x", "rear_05x", "front"):
            v, reason = bench.evaluate_frame_verdict(black_st, role)
            self.assertEqual(v, "FAIL", f"Black frame must FAIL for {role}")
            self.assertIn("BLACK", reason)

        # Dark frame with mean_y=12: FAILS lit rear (<15), PASSES front (>=10) if p99 >= 15
        _, _, dim_rgb = bench.parse_ppm_p6(make_gradient_ppm(20, 10, 6, 18))
        dim_st = bench.compute_rgb_stats(20, 10, dim_rgb)
        self.assertGreaterEqual(dim_st["mean_y"], 10.0)
        self.assertLess(dim_st["mean_y"], 15.0)
        v_rear, _ = bench.evaluate_frame_verdict(dim_st, "rear_1x")
        v_uw, _ = bench.evaluate_frame_verdict(dim_st, "rear_05x")
        v_front, _ = bench.evaluate_frame_verdict(dim_st, "front")
        self.assertEqual(v_rear, "FAIL")
        self.assertEqual(v_uw, "FAIL")
        self.assertEqual(v_front, "PASS")

        # Well-lit rear frame (mean_y ~ 100, p99 ~ 178): PASSES all roles
        _, _, lit_rgb = bench.parse_ppm_p6(make_gradient_ppm(20, 10, 20, 180))
        lit_st = bench.compute_rgb_stats(20, 10, lit_rgb)
        self.assertEqual(bench.evaluate_frame_verdict(lit_st, "rear_1x")[0], "PASS")
        self.assertEqual(bench.evaluate_frame_verdict(lit_st, "rear_05x")[0], "PASS")

    def test_finally_torch_off_guarantee_on_exception_and_failure(self):
        # Case 1: Exception raised mid-rear capture -> finally MUST still run --torch-off!
        tr = FakeTransport("ios16", raise_on_rear_05x=True)
        with tempfile.TemporaryDirectory() as td:
            with self.assertRaises(RuntimeError):
                bench.run_flash_photo_bench(tr, "ios16", td)
        self.assertTrue(tr.torch_off_called, "finally block MUST call --torch-off on exception!")
        self.assertEqual(tr.torch_level, 0, "torch_level MUST be 0 after exception!")

        # Case 2: rear_1x returns non-zero rc -> finally STILL runs --torch-off, front still runs with torch=0
        tr2 = FakeTransport("macos", fail_rear_1x=True)
        with tempfile.TemporaryDirectory() as td:
            res = bench.run_flash_photo_bench(tr2, "macos", td)
        self.assertTrue(tr2.torch_off_called)
        self.assertEqual(tr2.torch_level, 0)
        self.assertTrue(res["torch_safety"]["forced_off_in_finally"])
        self.assertEqual(res["photos"]["rear_1x"]["verdict"], "FAIL")
        self.assertEqual(res["photos"]["front"]["verdict"], "PASS")
        self.assertEqual(res["verdict"], "FAIL")

        # Case 3: Black rear frames -> bench MUST refuse PASS
        tr3 = FakeTransport("ios16", black_rear=True)
        with tempfile.TemporaryDirectory() as td:
            res = bench.run_flash_photo_bench(tr3, "ios16", td)
        self.assertTrue(tr3.torch_off_called)
        self.assertEqual(res["photos"]["rear_1x"]["verdict"], "FAIL")
        self.assertEqual(res["photos"]["rear_05x"]["verdict"], "FAIL")
        self.assertEqual(res["verdict"], "FAIL")

    def test_health_parsers(self):
        afc_out = (
            "ProductType: iPhone10,3\nProductVersion: 16.5\n"
            "  USB iSerialNumber: deadbeef (UDID match=YES)\n"
            "AFC READ_DIR /DCIM/100APPLE (45 items):\n"
            "  IMG_0001.JPG size=100 ifmt=S_IFREG\n"
        )
        afc = bench.parse_afc_output(afc_out, "", 0)
        self.assertEqual(afc["verdict"], "PASS")
        self.assertEqual(afc["item_count"], 45)
        self.assertTrue(afc["udid_match"])

        afc_empty = bench.parse_afc_output("AFC READ_DIR / (0 items):\n", "", 0)
        self.assertEqual(afc_empty["verdict"], "FAIL")

        self.assertEqual(bench.parse_ruca_selftest("RUCA_SELFTEST: 10/10 PASS\n", 0)["verdict"], "PASS")
        self.assertEqual(bench.parse_ruca_selftest("RUCA_SELFTEST: 9/10 PASS\n", 0)["verdict"], "FAIL")
        self.assertEqual(bench.parse_ruca_selftest("RUCA_SELFTEST: 10/10 PASS\n", 1)["verdict"], "FAIL")

        self.assertEqual(bench.parse_launchd_cpu("1 84.2 /sbin/launchd\n", "ios27")["verdict"], "PASS")
        self.assertEqual(bench.parse_launchd_cpu("1 98.5 /sbin/launchd\n", "ios27")["verdict"], "WARN")
        self.assertEqual(bench.parse_launchd_cpu("1 4.1 /sbin/launchd\n", "macos")["verdict"], "PASS")

        m_mac = bench.parse_5140_markers("WindowServer[40] live\n", "ok bulk=4", "macos")
        self.assertEqual(m_mac["verdict"], "PASS")
        self.assertEqual(m_mac["markers"]["bulk="]["max_value"], 4)

        m_mac_bad = bench.parse_5140_markers("WindowServer[40] live\n", "ok bulk=0", "macos")
        self.assertEqual(m_mac_bad["verdict"], "FAIL")

    def test_full_3os_bench_e2e(self):
        for target_os in ("ios16", "ios27", "macos"):
            tr = FakeTransport(target_os)
            with tempfile.TemporaryDirectory() as td:
                rep = bench.run_full_bench(tr, target_os, td)
                self.assertEqual(rep["overall_verdict"], "PASS", f"{target_os} full bench failed: {rep}")
                self.assertEqual(rep["serial"], "VAYUTEST0001")
                self.assertTrue(os.path.isfile(rep["summary_json"]))
                with open(rep["summary_json"], "r", encoding="utf-8") as fp:
                    loaded = json.load(fp)
                self.assertEqual(loaded["overall_verdict"], "PASS")
                self.assertTrue(loaded["flash_photo"]["torch_safety"]["forced_off_in_finally"])
                self.assertEqual(loaded["flash_photo"]["torch_safety"]["final_level"], 0)
                self.assertEqual(loaded["flash_photo"]["photos"]["rear_1x"]["verdict"], "PASS")
                self.assertEqual(loaded["flash_photo"]["photos"]["rear_05x"]["verdict"], "PASS")
                self.assertEqual(loaded["flash_photo"]["photos"]["front"]["verdict"], "PASS")


if __name__ == "__main__":
    unittest.main(verbosity=2)

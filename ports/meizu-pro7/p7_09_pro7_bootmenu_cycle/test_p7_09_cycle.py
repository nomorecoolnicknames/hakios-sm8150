#!/usr/bin/env python3
"""
test_p7_09_cycle.py — Unit tests for pro7_xnu_cycle.py (zero real phones touched!).

Covers:
  1. Mandatory --serial guard and hard-block of FORBIDDEN_SERIALS and
     0123456789ABCDEF (including case-insensitive variants).
  2. boot.img ANDROID! magic & PRO 7 32 MiB size-cap validation.
  3. SubprocessRunner hard-refusal of `fastboot flash`.
  4. --mode ramboot end-to-end mocked workflow (ZERO flash, -s <SER> enforced,
     ramoops + host-keep pull, milestone extraction).
  5. --mode pmsg-oneshot end-to-end mocked workflow (DARWIN-REDWOOD:BOOT-XNU
     to /dev/pmsg0, reboot, ramoops pull, self-test + XNU milestone parsing).
  6. --wait-usbnet against real local loopback TCP mock servers (5140 live log,
     5141 ping->pong + return cmd, 5143 sweetd uname + /redwood/bin/fbshot PNG).
  7. CLI --dry-run exit codes.
"""

from __future__ import annotations

import os

# read by the tool when it is imported
os.environ["FORBIDDEN_SERIALS"] = "VAYUTEST0001,OTHERTEST0002"

import socketserver
import struct
import sys
import tempfile
import threading
import unittest
import zlib
from pathlib import Path
from typing import Dict, List, Sequence

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pro7_xnu_cycle as cyc

SAMPLE_RAMOOPS = """\
== p7-09 mtkloader v3 (pro7s / MT6757CD) ==
p7-09: MENU choice=0x2 (key-selected)
=== P7-09 HARDWARE SELF-TEST BEGIN (pro7s / MT6757CD) ===
ST[CPU] CurrentEL=EL1 MPIDR=0x80000000 CNTFRQ_EL0=13000000Hz delta=26000 [PASS]
ST[WDT] TOPRGU@0x10007000 MODE=0x0 LEN=0xffe0 STA=0x0 [PASS:DISARMED]
ST[GIC] GICD_TYPER=0x37a000a (irqs=352) IIDR=0x100043b GICR_TYPER=0x10 WAKER=0x0 [PASS]
ST[MSDC0] GPT OK entries_lba=2 max=16 parts: proinfo boot system userdata xnusys
ST[GPT] key: boot=OK system=OK userdata=OK xnusys=OK total=5 [PASS]
ST[PWRAP] MT6355 HWCID=0x5520 TOPSTATUS=0xffff CHR_CON0=0x20 (RO) [PASS]
ST[I2C2] CS43130@0x30: ACK val=0x43130 [PASS]
ST[I2C4] ST_FTS@0x49: ACK val=0x1001 [PASS]
ST[I2C4] FocalTech@0x38: ACK val=0x54 [PASS]
ST[I2C3] BQ27532@0x55: ACK val=0x1018 [PASS]
ST[I2C0] DRV2604@0x5a: ACK val=0x60 [PASS]
ST[DSI1] Rear AMOLED CON=0x2 MODE=0x0 OVL1_EN=0x1 FB=0xbf000000 BARS=DRAWN FLUSH=OK [PASS]
=== P7-09 HARDWARE SELF-TEST END (passed=7/7) ===
p7-09: XNU DRAM 0x60000000 + 0x5c000000
p7-09: jumping to XNU entry=0x60080000 ba=0x61200000 dt_len=0x1800
Darwin Kernel Version 22.5.0: HakiOS ARMv8.0 PRO7
=== XNU returned to p7-09 mtkloader v3: reason=2 code=0x0 len=1234 ===
"""


def make_minimal_png(width: int = 1080, height: int = 1920) -> bytes:
    """Create a valid minimal PNG with exact IHDR dimensions and IEND chunk."""
    def chunk(ctype: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", zlib.crc32(ctype + data) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    idat = zlib.compress(b"\x00\x00\x00\x00")
    return cyc.PNG_SIG + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def make_fake_boot_img(path: Path, size: int = 4096, magic: bytes = cyc.ANDROID_BOOT_MAGIC) -> Path:
    data = bytearray(size)
    data[: len(magic)] = magic
    path.write_bytes(bytes(data))
    return path


class MockRunner(cyc.SubprocessRunner):
    def __init__(self, responses: List[cyc.CmdResult]) -> None:
        super().__init__(dry_run=False)
        self._responses = list(responses)

    def run(self, argv: Sequence[str], timeout: float = 30.0) -> cyc.CmdResult:
        cmd = list(argv)
        if cmd and cmd[0] == "fastboot" and "flash" in cmd:
            raise cyc.SafetyError("REFUSED flash")
        self.history.append(cmd)
        if not self._responses:
            raise AssertionError(f"unexpected command: {cmd}")
        return self._responses.pop(0)


class TestSerialAndSafetyGuards(unittest.TestCase):
    def test_missing_or_empty_serial_refused(self) -> None:
        with self.assertRaises(cyc.SafetyError):
            cyc.validate_serial(None)
        with self.assertRaises(cyc.SafetyError):
            cyc.validate_serial("")
        with self.assertRaises(cyc.SafetyError):
            cyc.validate_serial("   ")

    def test_forbidden_serials_hard_blocked(self) -> None:
        for bad in (
            "VAYUTEST0001",
            "vayutest0001",
            "OTHERTEST0002",
            "othertest0002",
            "0123456789ABCDEF",
            "0123456789abcdef",
        ):
            with self.subTest(serial=bad):
                with self.assertRaises(cyc.SafetyError):
                    cyc.validate_serial(bad)

    def test_bad_serial_chars_refused(self) -> None:
        for bad in ("abc;rm -rf /", "has space", "a", "foo/bar"):
            with self.assertRaises(cyc.SafetyError):
                cyc.validate_serial(bad)

    def test_valid_placeholder_serial_accepted(self) -> None:
        self.assertEqual(cyc.validate_serial("HAKIOS0000000000"), "HAKIOS0000000000")

    def test_fastboot_flash_always_refused(self) -> None:
        r = cyc.SubprocessRunner(dry_run=True)
        with self.assertRaises(cyc.SafetyError):
            r.run(["fastboot", "-s", "HAKIOS0000000000", "flash", "boot", "x.img"])

    def test_boot_img_validation(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p_missing = Path(td) / "missing.img"
            with self.assertRaises(cyc.SafetyError):
                cyc.validate_boot_img(p_missing)

            p_badmagic = make_fake_boot_img(Path(td) / "bad.img", 4096, b"NOTBOOT!")
            with self.assertRaises(cyc.SafetyError):
                cyc.validate_boot_img(p_badmagic)

            p_good = make_fake_boot_img(Path(td) / "good.img", 8192)
            self.assertEqual(cyc.validate_boot_img(p_good), 8192)

            p_big = make_fake_boot_img(Path(td) / "big.img", cyc.PRO7_MAX_BOOT_IMG_BYTES + 4096)
            with self.assertRaises(cyc.SafetyError):
                cyc.validate_boot_img(p_big)


class TestCycleModesAndParser(unittest.TestCase):
    def test_ramboot_mode_end_to_end(self) -> None:
        ser = "HAKIOS0000000000"
        with tempfile.TemporaryDirectory() as td:
            img = make_fake_boot_img(Path(td) / "pro7_v3.img", 8192)
            out_log = Path(td) / "ramoops.log"

            runner = MockRunner([
                cyc.CmdResult(0, "", ""),                       # in_fastboot? no
                cyc.CmdResult(0, "device\n", ""),               # adb get-state
                cyc.CmdResult(0, "", ""),                       # adb reboot bootloader
                cyc.CmdResult(0, f"{ser}\tfastboot\n", ""),     # fastboot devices
                cyc.CmdResult(0, "Finished.\n", ""),            # fastboot -s SER boot
                cyc.CmdResult(0, "device\n", ""),               # wait_for_android
                cyc.CmdResult(0, SAMPLE_RAMOOPS, ""),           # cat console-ramoops-0
                cyc.CmdResult(0, "=== kept for the host by the kernel: test ===\nhello\n", ""),
            ])

            clock = [0.0]
            harness = cyc.Pro7CycleHarness(
                serial=ser,
                runner=runner,
                sleep_fn=lambda dt: clock.__setitem__(0, clock[0] + dt),
                now_fn=lambda: clock[0],
            )
            rep = harness.run_cycle(mode="ramboot", out_path=out_log, boot_img=img)

            self.assertTrue(rep.ok)
            self.assertTrue(rep.host_keep_appended)
            self.assertTrue(out_log.is_file())
            self.assertIn("kept for the host by the kernel", out_log.read_text(encoding="utf-8"))

            # Verify ZERO flash calls and explicit -s <ser> on every targeted command
            for cmd in runner.history:
                self.assertNotIn("flash", cmd)
                if cmd[0] in ("adb", "fastboot") and cmd != ["fastboot", "devices"]:
                    self.assertEqual(cmd[1:3], ["-s", ser])

            self.assertIn(["fastboot", "-s", ser, "boot", str(img)], runner.history)

            # Verify parsed milestones
            st = rep.milestones["selftest"]
            self.assertEqual(st["passed"], 7)
            self.assertEqual(st["total"], 7)
            self.assertEqual(st["gpt"]["boot"], "OK")
            self.assertEqual(st["gpt"]["xnusys"], "OK")
            self.assertIn("CS43130@0x30", st["i2c"])
            self.assertIn("BQ27532@0x55", st["i2c"])
            self.assertIn("DRV2604@0x5a", st["i2c"])
            self.assertIsNotNone(rep.milestones["xnu"]["darwin_banner"])
            self.assertIsNotNone(rep.milestones["xnu"]["returned"])

    def test_pmsg_oneshot_mode_end_to_end(self) -> None:
        ser = "HAKIOS0000000000"
        with tempfile.TemporaryDirectory() as td:
            out_log = Path(td) / "pmsg_ramoops.log"
            runner = MockRunner([
                cyc.CmdResult(0, "device\n", ""),     # adb get-state
                cyc.CmdResult(0, "", ""),             # printf DARWIN-REDWOOD:BOOT-XNU > /dev/pmsg0
                cyc.CmdResult(0, "", ""),             # adb reboot
                cyc.CmdResult(0, "device\n", ""),     # wait_for_android
                cyc.CmdResult(0, SAMPLE_RAMOOPS, ""), # cat console-ramoops-0
                cyc.CmdResult(0, "", ""),             # cat pmsg-ramoops-0 (none)
            ])
            harness = cyc.Pro7CycleHarness(serial=ser, runner=runner, sleep_fn=lambda _: None)
            rep = harness.run_cycle(mode="pmsg-oneshot", out_path=out_log)

            self.assertTrue(rep.ok)
            self.assertFalse(rep.host_keep_appended)
            self.assertIn(
                ["adb", "-s", ser, "shell", 'su -c "printf DARWIN-REDWOOD:BOOT-XNU > /dev/pmsg0"'],
                runner.history,
            )
            self.assertIn(["adb", "-s", ser, "reboot"], runner.history)


class _ReusableTCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


class TestUsbNetAndSweetdLoopback(unittest.TestCase):
    def test_usbnet_5140_5141_5143_and_screenshot(self) -> None:
        valid_png = make_minimal_png(1080, 1920)
        token = "TEST_TOKEN_0000"
        seen_cmds: List[str] = []

        class LiveHandler(socketserver.BaseRequestHandler):
            def handle(self) -> None:
                self.request.sendall(b"[XNU] en2 up 10.11.0.2\n[sweetd] listening 5143\n")

        class CmdHandler(socketserver.BaseRequestHandler):
            def handle(self) -> None:
                data = self.request.recv(1024).decode("ascii", errors="replace").strip()
                seen_cmds.append(data)
                if data == "ping":
                    self.request.sendall(b"pong\n")
                else:
                    self.request.sendall(b"ok\n")

        class SweetdHandler(socketserver.BaseRequestHandler):
            def handle(self) -> None:
                raw = self.request.recv(4096).decode("utf-8", errors="replace")
                lines = raw.splitlines()
                hdr = lines[0].split()
                if len(hdr) < 4 or hdr[0] != "RUN" or hdr[1] != token:
                    self.request.sendall(b"auth fail\n__SWEETD_END__ 1\n")
                    return
                args = lines[1 : 1 + int(hdr[3])]
                if args == ["uname", "-a"]:
                    self.request.sendall(b"Darwin pro7s 22.5.0 arm64\n__SWEETD_END__ 0\n")
                elif args and args[0] == "/redwood/bin/fbshot":
                    self.request.sendall(b"\n__SWEETD_END__ 0\n")
                elif args and args[0] == "cat":
                    self.request.sendall(valid_png + b"\n__SWEETD_END__ 0\n")
                else:
                    self.request.sendall(b"unknown\n__SWEETD_END__ 2\n")

        srv_live = _ReusableTCPServer(("127.0.0.1", 0), LiveHandler)
        srv_cmd = _ReusableTCPServer(("127.0.0.1", 0), CmdHandler)
        srv_sw = _ReusableTCPServer(("127.0.0.1", 0), SweetdHandler)

        threads = [
            threading.Thread(target=s.serve_forever, daemon=True)
            for s in (srv_live, srv_cmd, srv_sw)
        ]
        for t in threads:
            t.start()

        try:
            with tempfile.TemporaryDirectory() as td:
                live_out = Path(td) / "live.log"
                shot_out = Path(td) / "screen.png"
                rep = cyc.probe_usbnet(
                    ip="127.0.0.1",
                    wait_timeout=5.0,
                    poll_interval=0.1,
                    live_log_out=live_out,
                    screenshot_out=shot_out,
                    sweetd_token=token,
                    port_live=srv_live.server_address[1],
                    port_cmd=srv_cmd.server_address[1],
                    port_sweetd=srv_sw.server_address[1],
                )
                self.assertTrue(rep.reachable)
                self.assertTrue(rep.port_5140_ok)
                self.assertTrue(rep.port_5141_pong)
                self.assertTrue(rep.port_5143_ok)
                self.assertIn("Darwin pro7s", rep.sweetd_uname)
                self.assertEqual(rep.screenshot_size, (1080, 1920))
                self.assertEqual(rep.screenshot_bytes, len(valid_png))
                self.assertEqual(shot_out.read_bytes(), valid_png)
                self.assertIn("en2 up 10.11.0.2", live_out.read_text(encoding="utf-8"))
                self.assertEqual(rep.errors, [])
                self.assertIn("ping", seen_cmds)
        finally:
            for s in (srv_live, srv_cmd, srv_sw):
                s.shutdown()
                s.server_close()


class TestCliDryRun(unittest.TestCase):
    def test_cli_dry_run_and_forbidden_exit(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            img = make_fake_boot_img(Path(td) / "pro7.img", 4096)
            rc_ok = cyc.main(["-s", "HAKIOS0000000000", "--boot-img", str(img), "--dry-run"])
            self.assertEqual(rc_ok, 0)

            rc_bad = cyc.main(["-s", "VAYUTEST0001", "--boot-img", str(img), "--dry-run"])
            self.assertEqual(rc_bad, 1)

            rc_bad2 = cyc.main(["-s", "OTHERTEST0002", "--mode", "pmsg-oneshot", "--dry-run"])
            self.assertEqual(rc_bad2, 1)

            rc_bad3 = cyc.main(["-s", "0123456789ABCDEF", "--mode", "pmsg-oneshot", "--dry-run"])
            self.assertEqual(rc_bad3, 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)

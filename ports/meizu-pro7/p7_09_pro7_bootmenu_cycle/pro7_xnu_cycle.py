#!/usr/bin/env python3
"""
pro7_xnu_cycle.py — Battle-hardened host bench automation harness for
Meizu PRO 7 Standard (pro7s / MT6757CD) HakiOS mtkloader v3 & XNU-8796.

SAFETY INVARIANTS:
  1. Mandatory explicit --serial / -s <PRO7_SERIAL> — refuses to run without it.
  2. Hard-blocks forbidden fleet / placeholder serials:
       0123456789ABCDEF and every serial listed in FORBIDDEN_SERIALS.
  3. Default mode is --mode ramboot (`fastboot -s <SER> boot`), which performs
     ZERO flash writes! `fastboot flash` is NEVER called anywhere in this script.
  4. --mode pmsg-oneshot writes `DARWIN-REDWOOD:BOOT-XNU` to `/dev/pmsg0` on
     rooted Android, reboots once, waits for Android return, pulls
     `/sys/fs/pstore/console-ramoops-0` (+ optional `pmsg-ramoops-0` host-keep),
     and parses mz03 / p7-09 self-test / XNU milestones.
  5. Optional --wait-usbnet watches for USB-net (`en2` / `10.11.0.2`), checks
     TCP 5140 (live log), TCP 5141 (command port `ping`->`pong`), TCP 5143
     (`sweetd`), and optionally grabs a PNG screenshot via `/redwood/bin/fbshot`.
  6. ZERO hardcoded real serials or secrets; strict peripheral hygiene.
"""

from __future__ import annotations

import argparse
import dataclasses
import json
import os
import re
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path
from typing import Callable, Dict, List, Optional, Sequence, Tuple

# Serials that must never be touched, lowercase: the generic one, plus your own list from
# FORBIDDEN_SERIALS (comma separated, no default)
FORBIDDEN_SERIALS = frozenset({"0123456789abcdef"}) | frozenset(
    s.strip().lower() for s in os.environ.get("FORBIDDEN_SERIALS", "").split(",") if s.strip()
)

PRO7_MAX_BOOT_IMG_BYTES = 32 * 1024 * 1024  # Verified stock pro7s boot partition = 32 MiB
ANDROID_BOOT_MAGIC = b"ANDROID!"
PMSG_BOOT_XNU_TOKEN = "DARWIN-REDWOOD:BOOT-XNU"
SWEETD_END_MARKER = b"__SWEETD_END__"
PNG_SIG = b"\x89PNG\r\n\x1a\n"

USBNET_DEFAULT_IP = "10.11.0.2"
PORT_LIVE_LOG = 5140
PORT_CMD = 5141
PORT_SWEETD = 5143

_SERIAL_RE = re.compile(r"^[A-Za-z0-9._:-]{4,64}$")


class SafetyError(ValueError):
    """Raised when a safety invariant (serial guard, boot.img cap, flash guard) fails."""


class HarnessError(RuntimeError):
    """Raised when a host/device automation step fails or times out."""


@dataclasses.dataclass
class CmdResult:
    returncode: int
    stdout: str
    stderr: str


@dataclasses.dataclass
class UsbNetReport:
    ip: str
    reachable: bool = False
    port_5140_ok: bool = False
    port_5141_pong: bool = False
    port_5143_ok: bool = False
    live_log_bytes: int = 0
    sweetd_uname: str = ""
    screenshot_path: Optional[str] = None
    screenshot_size: Optional[Tuple[int, int]] = None
    screenshot_bytes: int = 0
    errors: List[str] = dataclasses.field(default_factory=list)


@dataclasses.dataclass
class CycleReport:
    serial: str
    mode: str
    ok: bool
    ramoops_path: Optional[str] = None
    ramoops_bytes: int = 0
    host_keep_appended: bool = False
    milestones: Dict[str, object] = dataclasses.field(default_factory=dict)
    usbnet: Optional[UsbNetReport] = None
    elapsed_sec: float = 0.0
    error: Optional[str] = None


def validate_serial(serial: Optional[str]) -> str:
    """Strictly validate --serial and hard-block forbidden fleet serials."""
    if serial is None:
        raise SafetyError("missing mandatory --serial (-s <PRO7_SERIAL>)")
    s = serial.strip()
    if not s:
        raise SafetyError("empty --serial is not allowed")
    if s.lower() in FORBIDDEN_SERIALS:
        raise SafetyError(
            f"REFUSED: serial '{s}' is in hard-blocked FORBIDDEN_SERIALS "
            f"(never touch vayu / non-PRO7 / generic devices!)"
        )
    if not _SERIAL_RE.match(s):
        raise SafetyError(f"invalid serial format: '{s}'")
    return s


def validate_boot_img(path: Path) -> int:
    """Verify boot.img exists, starts with ANDROID! magic, and fits PRO 7 32 MiB cap."""
    if not path.is_file():
        raise SafetyError(f"boot image not found: {path}")
    size = path.stat().st_size
    if size < 2048:
        raise SafetyError(f"boot image too small ({size} B): {path}")
    if size > PRO7_MAX_BOOT_IMG_BYTES:
        raise SafetyError(
            f"boot image ({size} B) exceeds PRO 7 32 MiB limit ({PRO7_MAX_BOOT_IMG_BYTES} B)"
        )
    with path.open("rb") as f:
        magic = f.read(8)
    if magic != ANDROID_BOOT_MAGIC:
        raise SafetyError(f"boot image missing ANDROID! magic (got {magic!r})")
    return size


class SubprocessRunner:
    """Thin injectable subprocess wrapper enforcing zero `fastboot flash` calls."""

    def __init__(self, dry_run: bool = False) -> None:
        self.dry_run = dry_run
        self.history: List[List[str]] = []

    def run(self, argv: Sequence[str], timeout: float = 30.0) -> CmdResult:
        cmd = list(argv)
        # Hard safety guard: NEVER allow `fastboot ... flash ...`
        if cmd and os.path.basename(cmd[0]) == "fastboot" and "flash" in cmd:
            raise SafetyError(f"REFUSED: flash operation is forbidden in pro7_xnu_cycle.py: {cmd}")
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


def parse_ramoops_milestones(text: str) -> Dict[str, object]:
    """Extract mz03 / p7-09 bootmenu, self-test, and XNU milestones from ramoops text."""
    lines = text.splitlines()
    loader_banners: List[str] = []
    menu_events: List[str] = []
    selftest_i2c: Dict[str, str] = {}
    selftest_gpt: Dict[str, str] = {}
    selftest_passed: Optional[Tuple[int, int]] = None
    xnu_dram: Optional[str] = None
    xnu_jump: Optional[str] = None
    xnu_return: Optional[str] = None
    xnu_rescued = False
    darwin_banner: Optional[str] = None
    panics: List[str] = []
    cpu_line: Optional[str] = None
    wdt_line: Optional[str] = None
    gic_line: Optional[str] = None
    pwrap_line: Optional[str] = None
    dsi1_line: Optional[str] = None

    for line in lines:
        s = line.strip()
        if not s:
            continue
        if "mtkloader" in s and ("mz03" in s or "p7-09" in s):
            loader_banners.append(s)
        if "MENU choice=" in s:
            menu_events.append(s)
        if s.startswith("ST[CPU]"):
            cpu_line = s
        elif s.startswith("ST[WDT]"):
            wdt_line = s
        elif s.startswith("ST[GIC]"):
            gic_line = s
        elif s.startswith("ST[PWRAP]"):
            pwrap_line = s
        elif s.startswith("ST[DSI1]"):
            dsi1_line = s
        elif s.startswith("ST[GPT]"):
            for key in ("boot", "system", "userdata", "xnusys"):
                m = re.search(rf"\b{key}=([A-Z]+)", s)
                if m:
                    selftest_gpt[key] = m.group(1)
        elif s.startswith("ST[I2C"):
            m = re.match(r"ST\[I2C\d+\]\s+([A-Za-z0-9_]+@0x[0-9a-fA-F]+):\s+(.+)", s)
            if m:
                selftest_i2c[m.group(1)] = m.group(2)

        m_end = re.search(r"P7-09 HARDWARE SELF-TEST END \(passed=(\d+)/(\d+)\)", s)
        if m_end:
            selftest_passed = (int(m_end.group(1)), int(m_end.group(2)))

        if "XNU DRAM" in s:
            xnu_dram = s
        if "jumping to XNU" in s:
            xnu_jump = s
        if "XNU returned to" in s:
            xnu_return = s
        if "rescuing" in s and "XNU log" in s:
            xnu_rescued = True
        if "Darwin Kernel Version" in s and darwin_banner is None:
            darwin_banner = s
        if "panic(" in s or "Debugger called:" in s:
            panics.append(s)

    return {
        "line_count": len(lines),
        "loader_banners": loader_banners,
        "menu_events": menu_events,
        "selftest": {
            "passed": selftest_passed[0] if selftest_passed else None,
            "total": selftest_passed[1] if selftest_passed else None,
            "cpu": cpu_line,
            "wdt": wdt_line,
            "gic": gic_line,
            "gpt": selftest_gpt,
            "pwrap": pwrap_line,
            "i2c": selftest_i2c,
            "dsi1": dsi1_line,
        },
        "xnu": {
            "dram": xnu_dram,
            "jump": xnu_jump,
            "darwin_banner": darwin_banner,
            "returned": xnu_return,
            "rescued_hung_log": xnu_rescued,
            "panic_count": len(panics),
            "panics": panics[:5],
        },
    }


def _tcp_exchange(
    ip: str,
    port: int,
    payload: bytes,
    timeout: float = 5.0,
    max_bytes: int = 2 * 1024 * 1024,
) -> bytes:
    with socket.create_connection((ip, port), timeout=timeout) as sock:
        sock.settimeout(timeout)
        if payload:
            sock.sendall(payload)
            try:
                sock.shutdown(socket.SHUT_WR)
            except OSError:
                pass
        chunks: List[bytes] = []
        got = 0
        while got < max_bytes:
            try:
                chunk = sock.recv(min(65536, max_bytes - got))
            except socket.timeout:
                break
            if not chunk:
                break
            chunks.append(chunk)
            got += len(chunk)
        return b"".join(chunks)


def sweetd_run(
    ip: str,
    token: str,
    args: Sequence[str],
    port: int = PORT_SWEETD,
    timeout: float = 30.0,
    exchange_fn: Callable[[str, int, bytes, float], bytes] = _tcp_exchange,
) -> Tuple[bytes, int]:
    """Execute a command over HakiOS sweetd (TCP 5143) matching userland/src/sweetd.c."""
    req = (
        f"RUN {token} {int(timeout)} {len(args)}\n".encode("utf-8")
        + b"".join(a.encode("utf-8") + b"\n" for a in args)
    )
    raw = exchange_fn(ip, port, req, timeout + 5.0)
    cut = raw.rfind(b"\n" + SWEETD_END_MARKER)
    if cut < 0:
        if raw.startswith(SWEETD_END_MARKER):
            cut = 0
            tail = raw[len(SWEETD_END_MARKER):]
        else:
            raise HarnessError(f"sweetd response missing {SWEETD_END_MARKER!r} ({len(raw)} B)")
    else:
        tail = raw[cut + 1 + len(SWEETD_END_MARKER):]
    parts = tail.strip().split()
    if not parts:
        raise HarnessError("sweetd response missing exit status")
    return raw[:cut], int(parts[0])


def probe_usbnet(
    ip: str = USBNET_DEFAULT_IP,
    wait_timeout: float = 90.0,
    poll_interval: float = 2.0,
    live_log_out: Optional[Path] = None,
    screenshot_out: Optional[Path] = None,
    sweetd_token: Optional[str] = None,
    port_live: int = PORT_LIVE_LOG,
    port_cmd: int = PORT_CMD,
    port_sweetd: int = PORT_SWEETD,
    exchange_fn: Callable[[str, int, bytes, float], bytes] = _tcp_exchange,
    sleep_fn: Callable[[float], None] = time.sleep,
    now_fn: Callable[[], float] = time.monotonic,
) -> UsbNetReport:
    """Wait for en2 USB-net (10.11.0.2), verify 5140/5141/5143, and optionally grab screenshot."""
    rep = UsbNetReport(ip=ip)
    deadline = now_fn() + wait_timeout

    while now_fn() <= deadline:
        try:
            ans = exchange_fn(ip, port_cmd, b"ping\n", 3.0)
            if b"pong" in ans:
                rep.reachable = True
                rep.port_5141_pong = True
                break
        except OSError:
            pass
        if now_fn() >= deadline:
            break
        sleep_fn(poll_interval)

    if not rep.port_5141_pong:
        rep.errors.append(f"port {port_cmd} did not answer pong within {wait_timeout:.0f}s")
        return rep

    # Check TCP 5140 live kernel log stream (short bounded read).
    try:
        live = exchange_fn(ip, port_live, b"", 2.5)
        rep.port_5140_ok = True
        rep.live_log_bytes = len(live)
        if live_log_out is not None and live:
            live_log_out.parent.mkdir(parents=True, exist_ok=True)
            live_log_out.write_bytes(live)
    except OSError as exc:
        rep.errors.append(f"port {port_live} live log unavailable: {exc}")

    # Check TCP 5143 sweetd reachability + optional uname & fbshot PNG screenshot.
    try:
        if sweetd_token:
            out, st = sweetd_run(
                ip, sweetd_token, ["uname", "-a"],
                port=port_sweetd, timeout=15.0, exchange_fn=exchange_fn,
            )
            if st == 0:
                rep.port_5143_ok = True
                rep.sweetd_uname = out.decode("utf-8", errors="replace").strip()
            else:
                rep.errors.append(f"sweetd uname exited {st}")

            if screenshot_out is not None and rep.port_5143_ok:
                remote_png = f"/private/var/tmp/pro7-shot-{os.getpid()}.png"
                _, st_fb = sweetd_run(
                    ip, sweetd_token, ["/redwood/bin/fbshot", remote_png],
                    port=port_sweetd, timeout=25.0, exchange_fn=exchange_fn,
                )
                if st_fb != 0:
                    rep.errors.append(f"fbshot exited {st_fb}")
                else:
                    png, st_cat = sweetd_run(
                        ip, sweetd_token, ["cat", remote_png],
                        port=port_sweetd, timeout=30.0, exchange_fn=exchange_fn,
                    )
                    if st_cat == 0 and len(png) >= 32 and png[:8] == PNG_SIG and b"IEND" in png[-16:]:
                        w, h = struct.unpack(">II", png[16:24])
                        screenshot_out.parent.mkdir(parents=True, exist_ok=True)
                        screenshot_out.write_bytes(png)
                        rep.screenshot_path = str(screenshot_out)
                        rep.screenshot_size = (w, h)
                        rep.screenshot_bytes = len(png)
                    else:
                        rep.errors.append(f"invalid PNG from sweetd (status={st_cat}, bytes={len(png)})")
        else:
            # Probe TCP 5143 accept without sending a token (safe reachability check).
            _ = exchange_fn(ip, port_sweetd, b"", 2.0)
            rep.port_5143_ok = True
    except (OSError, HarnessError) as exc:
        rep.errors.append(f"port {port_sweetd} sweetd probe failed: {exc}")

    return rep


class Pro7CycleHarness:
    """Automated host bench harness for Meizu PRO 7 HakiOS cycles."""

    def __init__(
        self,
        serial: str,
        runner: Optional[SubprocessRunner] = None,
        sleep_fn: Callable[[float], None] = time.sleep,
        now_fn: Callable[[], float] = time.monotonic,
        exchange_fn: Callable[[str, int, bytes, float], bytes] = _tcp_exchange,
    ) -> None:
        self.serial = validate_serial(serial)
        self.runner = runner if runner is not None else SubprocessRunner()
        self.sleep = sleep_fn
        self.now = now_fn
        self.exchange_fn = exchange_fn

    def adb_state(self) -> str:
        res = self.runner.run(["adb", "-s", self.serial, "get-state"], timeout=8.0)
        return res.stdout.strip() if res.returncode == 0 else ""

    def in_fastboot(self) -> bool:
        res = self.runner.run(["fastboot", "devices"], timeout=8.0)
        if res.returncode != 0:
            return False
        for line in res.stdout.splitlines():
            parts = line.split()
            if parts and parts[0] == self.serial:
                return True
        return False

    def wait_for_fastboot(self, timeout_sec: float = 90.0) -> None:
        deadline = self.now() + timeout_sec
        while self.now() <= deadline:
            if self.in_fastboot():
                return
            if self.now() >= deadline:
                break
            self.sleep(1.0)
        raise HarnessError(f"PRO 7 ({self.serial}) did not appear in fastboot within {timeout_sec:.0f}s")

    def wait_for_android(self, timeout_sec: float = 240.0) -> None:
        deadline = self.now() + timeout_sec
        while self.now() <= deadline:
            if self.adb_state() == "device":
                return
            if self.now() >= deadline:
                break
            self.sleep(2.0)
        raise HarnessError(f"PRO 7 ({self.serial}) did not return to Android adb within {timeout_sec:.0f}s")

    def pull_ramoops(self, out_path: Path, retries: int = 8) -> Tuple[str, bool]:
        """Pull /sys/fs/pstore/console-ramoops-0 and optional pmsg-ramoops-0 host-keep."""
        console_text = ""
        for _ in range(max(1, retries)):
            res = self.runner.run(
                ["adb", "-s", self.serial, "shell", 'su -c "cat /sys/fs/pstore/console-ramoops-0"'],
                timeout=15.0,
            )
            if res.returncode == 0 and res.stdout:
                console_text = res.stdout
                break
            self.sleep(2.0)

        if not console_text:
            raise HarnessError("failed to pull non-empty /sys/fs/pstore/console-ramoops-0")

        host_keep_appended = False
        keep_res = self.runner.run(
            ["adb", "-s", self.serial, "shell", 'su -c "cat /sys/fs/pstore/pmsg-ramoops-0"'],
            timeout=15.0,
        )
        if keep_res.returncode == 0 and "kept for the host by the kernel" in keep_res.stdout[:128]:
            console_text = console_text + "\n" + keep_res.stdout
            host_keep_appended = True

        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(console_text, encoding="utf-8")
        return console_text, host_keep_appended

    def run_cycle(
        self,
        mode: str,
        out_path: Path,
        boot_img: Optional[Path] = None,
        wait_android_sec: float = 240.0,
        wait_usbnet: bool = False,
        usbnet_ip: str = USBNET_DEFAULT_IP,
        usbnet_timeout_sec: float = 90.0,
        screenshot_out: Optional[Path] = None,
        sweetd_token: Optional[str] = None,
        return_cmd_after_usbnet: Optional[str] = None,
        skip_ramoops_pull: bool = False,
    ) -> CycleReport:
        t0 = self.now()
        rep = CycleReport(serial=self.serial, mode=mode, ok=False)

        if mode not in ("ramboot", "pmsg-oneshot"):
            raise SafetyError(f"unsupported mode: {mode}")

        if mode == "ramboot":
            if boot_img is None:
                raise SafetyError("--boot-img is required for --mode ramboot")
            validate_boot_img(boot_img)

            if not self.in_fastboot():
                if self.adb_state() == "device":
                    r = self.runner.run(["adb", "-s", self.serial, "reboot", "bootloader"], timeout=15.0)
                    if r.returncode != 0:
                        raise HarnessError(f"adb reboot bootloader failed: {r.stderr.strip()}")
                self.wait_for_fastboot(timeout_sec=90.0)

            boot_res = self.runner.run(
                ["fastboot", "-s", self.serial, "boot", str(boot_img)],
                timeout=60.0,
            )
            if boot_res.returncode != 0:
                raise HarnessError(f"fastboot boot failed: {boot_res.stderr.strip()}")

        elif mode == "pmsg-oneshot":
            if self.adb_state() != "device":
                self.wait_for_android(timeout_sec=60.0)
            pmsg_cmd = f'su -c "printf {PMSG_BOOT_XNU_TOKEN} > /dev/pmsg0"'
            r1 = self.runner.run(["adb", "-s", self.serial, "shell", pmsg_cmd], timeout=15.0)
            if r1.returncode != 0:
                raise HarnessError(f"failed writing /dev/pmsg0: {r1.stderr.strip()}")
            r2 = self.runner.run(["adb", "-s", self.serial, "reboot"], timeout=15.0)
            if r2.returncode != 0:
                raise HarnessError(f"adb reboot failed: {r2.stderr.strip()}")

        if wait_usbnet:
            live_path = out_path.with_suffix(".live.log")
            rep.usbnet = probe_usbnet(
                ip=usbnet_ip,
                wait_timeout=usbnet_timeout_sec,
                live_log_out=live_path,
                screenshot_out=screenshot_out,
                sweetd_token=sweetd_token,
                exchange_fn=self.exchange_fn,
                sleep_fn=self.sleep,
                now_fn=self.now,
            )
            if return_cmd_after_usbnet and rep.usbnet.port_5141_pong:
                try:
                    self.exchange_fn(
                        usbnet_ip,
                        PORT_CMD,
                        (return_cmd_after_usbnet.strip() + "\n").encode("ascii"),
                        5.0,
                    )
                except OSError as exc:
                    rep.usbnet.errors.append(f"port {PORT_CMD} return cmd failed: {exc}")

        if not skip_ramoops_pull:
            self.wait_for_android(timeout_sec=wait_android_sec)
            text, kept = self.pull_ramoops(out_path)
            rep.ramoops_path = str(out_path)
            rep.ramoops_bytes = len(text.encode("utf-8"))
            rep.host_keep_appended = kept
            rep.milestones = parse_ramoops_milestones(text)

        rep.ok = True
        rep.elapsed_sec = round(self.now() - t0, 2)
        return rep


def build_arg_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Safe Meizu PRO 7 HakiOS boot cycle & ramoops/USB-net bench harness"
    )
    ap.add_argument(
        "-s", "--serial",
        required=True,
        help="MANDATORY Meizu PRO 7 adb/fastboot serial (blocks 0123456789ABCDEF and FORBIDDEN_SERIALS)",
    )
    ap.add_argument(
        "--mode",
        choices=("ramboot", "pmsg-oneshot"),
        default="ramboot",
        help="ramboot (default, ZERO flash writes via fastboot boot) or pmsg-oneshot (/dev/pmsg0)",
    )
    ap.add_argument("--boot-img", type=Path, help="Packed PRO 7 boot.img (required for --mode ramboot)")
    ap.add_argument("--out", type=Path, default=Path("pro7-last-ramoops.log"), help="Output ramoops log file")
    ap.add_argument("--json-out", type=Path, help="Optional JSON report path")
    ap.add_argument("--wait-android", type=float, default=240.0, help="Seconds to wait for Android return")
    ap.add_argument("--wait-usbnet", action="store_true", help="Watch en2 (10.11.0.2) 5140/5141/5143")
    ap.add_argument("--usbnet-ip", default=USBNET_DEFAULT_IP, help="USB-net phone IP (default 10.11.0.2)")
    ap.add_argument("--usbnet-timeout", type=float, default=90.0, help="Seconds to wait for USB-net pong")
    ap.add_argument("--sweetd-token-file", type=Path, help="Path to sweetd auth token (never logged)")
    ap.add_argument("--screenshot-out", type=Path, help="Optional PNG screenshot output via sweetd fbshot")
    ap.add_argument(
        "--return-cmd",
        choices=("android", "reboot", "recovery"),
        default=None,
        help="Optional command sent to TCP 5141 after USB-net probe",
    )
    ap.add_argument("--skip-ramoops-pull", action="store_true", help="Skip waiting for Android / pstore pull")
    ap.add_argument("--dry-run", action="store_true", help="Validate arguments/guards and print plan only")
    return ap


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = build_arg_parser()
    args = ap.parse_args(argv)

    try:
        serial = validate_serial(args.serial)
        if args.mode == "ramboot":
            if args.boot_img is None:
                raise SafetyError("--boot-img is required for --mode ramboot")
            validate_boot_img(args.boot_img)

        token: Optional[str] = None
        if args.sweetd_token_file is not None:
            token = args.sweetd_token_file.read_text(encoding="utf-8").strip()

        if args.dry_run:
            print(
                f"DRY-RUN OK: serial={serial} mode={args.mode} "
                f"boot_img={args.boot_img} wait_usbnet={args.wait_usbnet} "
                f"usbnet_ip={args.usbnet_ip} out={args.out}"
            )
            return 0

        harness = Pro7CycleHarness(serial=serial)
        report = harness.run_cycle(
            mode=args.mode,
            out_path=args.out,
            boot_img=args.boot_img,
            wait_android_sec=args.wait_android,
            wait_usbnet=args.wait_usbnet,
            usbnet_ip=args.usbnet_ip,
            usbnet_timeout_sec=args.usbnet_timeout,
            screenshot_out=args.screenshot_out,
            sweetd_token=token,
            return_cmd_after_usbnet=args.return_cmd,
            skip_ramoops_pull=args.skip_ramoops_pull,
        )

        if args.json_out is not None:
            args.json_out.parent.mkdir(parents=True, exist_ok=True)
            args.json_out.write_text(
                json.dumps(dataclasses.asdict(report), indent=2, sort_keys=True),
                encoding="utf-8",
            )

        print(
            f"PRO7 CYCLE OK: mode={report.mode} ramoops={report.ramoops_bytes} B "
            f"elapsed={report.elapsed_sec}s"
        )
        return 0
    except (SafetyError, HarnessError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

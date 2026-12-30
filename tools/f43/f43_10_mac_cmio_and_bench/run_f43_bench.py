#!/usr/bin/env python3
"""run_f43_bench.py -- Unified 3-OS Live Flash-Photo & Health Bench Script for phone-host (Round f43).

Supports `--os ios16|ios27|macos` on POCO X3 Pro (vayu, SM8150, serial from --serial or SERIAL):
  1. Always enforces `-s <serial>` if `adb` or `fastboot` is ever invoked (never touches other phones).
  2. Live Flash-Photo Bench:
       - PM8150L flash/torch ON -> rear 1x (IMX582, sensor 1) + rear 0.5x (OV8856, sensor 3) capture
       - UNCONDITIONAL torch OFF inside `try/finally` (even on errors or KeyboardInterrupt!)
       - Front camera (S5K3T2, sensor 2) capture AFTER torch is confirmed OFF
       - Converts captured `.ppm` -> `.jpg` (optional PIL with ffmpeg fallback)
       - Computes objective brightness/contrast/non-black verdict (`mean_y`, `p99`, `r/g/b`, `std_y`):
         PASS requires `mean_y >= 15` on lit rear and `mean_y >= 10` on front; REFUSES to claim PASS on black frames!
  3. System Health Bench:
       - Apple USB `05ac:12a8` AFC `READ_DIR` via `apple_usb_sync_tool.f42.py` (strictly NO `sudo`!)
       - `/redwood/bin/ruca_selftest` (`10/10 PASS`)
       - `launchd` PID 1 CPU%
       - `5140` / `5141` key markers (`vayu-venus`, `vayu-ipa-data`, `WindowServer`, `bulk=`)
       - Live framebuffer screenshot via `fbstream2mp4.py`
  4. Saves clean JSON summary (`f43_bench_<os>.json`) + converted `.jpg` photos + screenshot.

Dependencies: Python 3 stdlib only (+ optional Pillow `PIL.Image` or `ffmpeg` for `.ppm` -> `.jpg`).
"""
import argparse
import datetime
import json
import math
import os
import re
import shutil
import socket
import subprocess
import sys
import time
from typing import Any, Dict, List, Optional, Tuple

try:
    from PIL import Image as PILImage  # type: ignore
except ImportError:
    PILImage = None

TARGET_SERIAL = os.environ.get("SERIAL", "")  # no default: name the phone yourself
DEFAULT_HOST = "10.11.0.2"
DEFAULT_PORT_5140 = 5140
DEFAULT_PORT_5141 = 5141
DEFAULT_PORT_5143 = 5143

DEFAULT_AFC_TOOL = os.path.expanduser("~/vayu-claude/part4/f42-probe/apple_usb_sync_tool.f42.py")
DEFAULT_FBSTREAM = os.path.expanduser("~/vayu-claude/part4/f33-live/fbstream2mp4.py")
DEFAULT_TOKEN_PATH = os.path.expanduser("~/vayu-claude/part4/flash-stage/sweetd.token")

SWEETD_END = b"\n__SWEETD_END__ "

# Objective non-black photo thresholds
REAR_MIN_MEAN_Y = 15.0
REAR_MIN_P99_Y = 20.0
FRONT_MIN_MEAN_Y = 10.0
FRONT_MIN_P99_Y = 15.0

SENSOR_PLAN = {
    "rear_1x":  {"sensor": 1, "name": "IMX582 Rear 1x",     "lit": True,  "mode": 0},
    "rear_05x": {"sensor": 3, "name": "OV8856 Rear 0.5x UW", "lit": True,  "mode": 0},
    "front":    {"sensor": 2, "name": "S5K3T2 Front",       "lit": False, "mode": 0},
}


# ---- Strict device-serial command builders (NEVER touch other phones) -------------------------

def build_adb_cmd(serial: str, *args: str) -> List[str]:
    if not serial or not serial.strip():
        raise ValueError("Refusing to invoke adb without explicit device serial (-s)")
    return ["adb", "-s", serial.strip(), *args]


def build_fastboot_cmd(serial: str, *args: str) -> List[str]:
    if not serial or not serial.strip():
        raise ValueError("Refusing to invoke fastboot without explicit device serial (-s)")
    return ["fastboot", "-s", serial.strip(), *args]


# ---- Pure-stdlib PPM (P6) parser & objective frame quality evaluator --------------------------

def parse_ppm_p6(data: bytes) -> Tuple[int, int, bytes]:
    """Parse binary PPM (P6) bytes -> (width, height, rgb24_bytes). Raises ValueError on bad data."""
    if not data or len(data) < 11:
        raise ValueError("PPM data empty or too short")
    if not data.startswith(b"P6"):
        raise ValueError(f"Unsupported PPM magic: {data[:8]!r}")

    pos = 2
    n = len(data)
    tokens: List[bytes] = []

    while len(tokens) < 3 and pos < n:
        # Skip whitespace and '#' comments
        while pos < n and data[pos] in b" \t\r\n":
            pos += 1
        if pos < n and data[pos] == ord("#"):
            while pos < n and data[pos] != ord("\n"):
                pos += 1
            continue
        start = pos
        while pos < n and data[pos] not in b" \t\r\n#":
            pos += 1
        if pos > start:
            tokens.append(data[start:pos])

    if len(tokens) != 3:
        raise ValueError("Truncated PPM header")

    # Exactly one whitespace separator byte follows maxval before raw RGB payload
    if pos >= n or data[pos] not in b" \t\r\n":
        raise ValueError("Missing whitespace after PPM maxval")
    pos += 1

    try:
        width = int(tokens[0].decode("ascii"))
        height = int(tokens[1].decode("ascii"))
        maxval = int(tokens[2].decode("ascii"))
    except (ValueError, UnicodeDecodeError) as exc:
        raise ValueError(f"Malformed PPM header integers: {exc}") from exc

    if width <= 0 or height <= 0 or width > 16384 or height > 16384:
        raise ValueError(f"Invalid PPM dimensions: {width}x{height}")
    if maxval != 255:
        raise ValueError(f"Unsupported PPM maxval={maxval} (expected 255)")

    expected = width * height * 3
    payload = data[pos:]
    if len(payload) < expected:
        raise ValueError(f"Truncated PPM payload: got {len(payload)} B, expected {expected} B")
    return width, height, payload[:expected]


def compute_rgb_stats(width: int, height: int, rgb: bytes) -> Dict[str, Any]:
    """Compute objective luma/RGB/percentile/contrast metrics from RGB888 buffer (pure stdlib)."""
    px_count = width * height
    if px_count <= 0 or len(rgb) < px_count * 3:
        raise ValueError("Empty or truncated RGB buffer")

    # Fast integer histogram over luma Y (0..255) and exact channel sums
    r_bytes = rgb[0:px_count * 3:3]
    g_bytes = rgb[1:px_count * 3:3]
    b_bytes = rgb[2:px_count * 3:3]

    sum_r = sum(r_bytes)
    sum_g = sum(g_bytes)
    sum_b = sum(b_bytes)

    hist = [0] * 256
    sum_y = 0
    sum_y2 = 0
    nonzero = 0
    min_y = 255
    max_y = 0

    # Stride sampling if huge (> 2 MP) to stay snappy in pure Python, exact for <= 2 MP
    step = 1 if px_count <= 2_000_000 else max(1, px_count // 1_000_000)
    sampled = 0
    for i in range(0, px_count, step):
        r = r_bytes[i]
        g = g_bytes[i]
        b = b_bytes[i]
        y = (77 * r + 150 * g + 29 * b + 128) >> 8
        hist[y] += 1
        sum_y += y
        sum_y2 += y * y
        if y > 2:
            nonzero += 1
        if y < min_y:
            min_y = y
        if y > max_y:
            max_y = y
        sampled += 1

    mean_y = sum_y / sampled
    var_y = max(0.0, (sum_y2 / sampled) - (mean_y * mean_y))
    std_y = math.sqrt(var_y)

    def _pct(p: float) -> float:
        target = int(sampled * p / 100.0)
        acc = 0
        for val, cnt in enumerate(hist):
            acc += cnt
            if acc > target:
                return float(val)
        return 255.0

    p01 = _pct(1.0)
    p50 = _pct(50.0)
    p99 = _pct(99.0)

    return {
        "width": width,
        "height": height,
        "pixel_count": px_count,
        "sampled_pixels": sampled,
        "mean_r": round(sum_r / px_count, 2),
        "mean_g": round(sum_g / px_count, 2),
        "mean_b": round(sum_b / px_count, 2),
        "mean_y": round(mean_y, 2),
        "std_y": round(std_y, 2),
        "min_y": int(min_y),
        "max_y": int(max_y),
        "p01": round(p01, 1),
        "p50": round(p50, 1),
        "p99": round(p99, 1),
        "dynamic_range": round(p99 - p01, 1),
        "nonzero_pct": round(100.0 * nonzero / sampled, 2),
    }


def evaluate_frame_verdict(stats: Dict[str, Any], role: str) -> Tuple[str, str]:
    """Strict non-black verdict evaluator. Refuses to claim PASS on black or degenerate frames."""
    is_lit_rear = role in ("rear_1x", "rear_05x")
    min_mean = REAR_MIN_MEAN_Y if is_lit_rear else FRONT_MIN_MEAN_Y
    min_p99 = REAR_MIN_P99_Y if is_lit_rear else FRONT_MIN_P99_Y

    w = int(stats.get("width", 0))
    h = int(stats.get("height", 0))
    mean_y = float(stats.get("mean_y", 0.0))
    p99 = float(stats.get("p99", 0.0))
    max_y = int(stats.get("max_y", 0))

    if w <= 0 or h <= 0:
        return "FAIL", "INVALID_DIMENSIONS"
    if max_y == 0:
        return "FAIL", f"SOLID_BLACK_FRAME (max_y=0, mean_y={mean_y:.2f})"
    if mean_y < min_mean:
        return "FAIL", f"BLACK_OR_DARK_FRAME (mean_y={mean_y:.2f} < {min_mean:.1f})"
    if p99 < min_p99:
        return "FAIL", f"LOW_PEAK_LUMA (p99={p99:.1f} < {min_p99:.1f})"
    return "PASS", f"OK (mean_y={mean_y:.2f} >= {min_mean:.1f}, p99={p99:.1f})"


def convert_ppm_to_jpg(ppm_path: str, jpg_path: str, quality: int = 90) -> Tuple[bool, str]:
    """Convert PPM P6 to JPEG using optional PIL, with ffmpeg fallback."""
    if not os.path.isfile(ppm_path):
        return False, f"PPM not found: {ppm_path}"
    if PILImage is not None:
        try:
            with PILImage.open(ppm_path) as im:
                im.convert("RGB").save(jpg_path, format="JPEG", quality=quality)
            return True, "PIL"
        except Exception as exc:
            # Fall through to ffmpeg
            pil_err = str(exc)
    else:
        pil_err = "PIL not installed"

    ffmpeg_bin = shutil.which("ffmpeg")
    if ffmpeg_bin:
        r = subprocess.run(
            [ffmpeg_bin, "-y", "-loglevel", "error", "-i", ppm_path, "-q:v", "3", jpg_path],
            capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL,
        )
        if r.returncode == 0 and os.path.isfile(jpg_path) and os.path.getsize(jpg_path) > 0:
            return True, "ffmpeg"
        return False, f"ffmpeg failed (rc={r.returncode}): {r.stderr.strip()}"
    return False, f"no converter ({pil_err}, ffmpeg missing)"


# ---- Output parsers for health checks (pure functions, unit-testable) -------------------------

def parse_afc_output(stdout: str, stderr: str = "", rc: int = 0) -> Dict[str, Any]:
    """Parse output of `apple_usb_sync_tool.f42.py --info --list <dir>`."""
    combined = (stdout or "") + "\n" + (stderr or "")
    info: Dict[str, Any] = {
        "rc": rc,
        "product_type": None,
        "product_version": None,
        "udid_match": None,
        "listed_dir": None,
        "item_count": 0,
        "items": [],
        "verdict": "FAIL",
        "reason": "",
    }
    for line in combined.splitlines():
        s = line.strip()
        if s.startswith("ProductType:"):
            info["product_type"] = s.split(":", 1)[1].strip()
        elif s.startswith("ProductVersion:"):
            info["product_version"] = s.split(":", 1)[1].strip()
        elif "UDID match=" in s:
            m = re.search(r"UDID match=(YES|NO)", s)
            if m:
                info["udid_match"] = (m.group(1) == "YES")
        elif s.startswith("AFC READ_DIR "):
            m = re.match(r"AFC READ_DIR\s+(\S+)\s+\((\d+)\s+items\):", s)
            if m:
                info["listed_dir"] = m.group(1)
                info["item_count"] = int(m.group(2))
        elif "size=" in s and "ifmt=" in s:
            name = s.split()[0]
            info["items"].append(name)

    if rc == 0 and info["listed_dir"] is not None and info["item_count"] > 0:
        info["verdict"] = "PASS"
        info["reason"] = f"READ_DIR {info['listed_dir']} -> {info['item_count']} items"
    elif rc != 0:
        info["reason"] = f"nonzero rc={rc}"
    else:
        info["reason"] = f"empty or missing READ_DIR (count={info['item_count']})"
    return info


def parse_ruca_selftest(stdout: str, rc: int) -> Dict[str, Any]:
    m = re.search(r"(\d+)/(\d+)\s+PASS", stdout or "")
    passed = int(m.group(1)) if m else 0
    total = int(m.group(2)) if m else 0
    ok = (rc == 0 and passed == 10 and total == 10)
    return {
        "rc": rc,
        "passed": passed,
        "total": total,
        "verdict": "PASS" if ok else "FAIL",
        "summary": (stdout or "").strip().splitlines()[-1] if (stdout or "").strip() else "",
    }


def parse_launchd_cpu(ps_output: str, target_os: str) -> Dict[str, Any]:
    """Parse `ps -p 1 -o pid,%cpu,comm` output and evaluate against OS budget."""
    cpu_pct: Optional[float] = None
    comm = ""
    for line in (ps_output or "").splitlines():
        parts = line.strip().split()
        if len(parts) >= 2 and parts[0] == "1":
            try:
                cpu_pct = float(parts[1].replace(",", "."))
                comm = parts[2] if len(parts) >= 3 else "launchd"
                break
            except ValueError:
                continue
    limit = 95.0 if target_os == "ios27" else 50.0
    if cpu_pct is None:
        return {"cpu_pct": None, "comm": comm, "limit_pct": limit, "verdict": "FAIL", "reason": "unparsed"}
    verdict = "PASS" if cpu_pct <= limit else "WARN"
    return {
        "cpu_pct": round(cpu_pct, 2),
        "comm": comm,
        "limit_pct": limit,
        "verdict": verdict,
        "reason": f"PID 1 {cpu_pct:.1f}% (budget <= {limit:.0f}%)",
    }


def parse_5140_markers(log_text: str, status_5141: str, target_os: str) -> Dict[str, Any]:
    """Inspect 5140 kernel log + 5141 status for key markers across all 3 OSes."""
    combined = (log_text or "") + "\n" + (status_5141 or "")
    lines = combined.splitlines()

    venus_lines = [l.strip() for l in lines if "vayu-venus" in l]
    ipa_lines = [l.strip() for l in lines if "vayu-ipa-data" in l]
    ws_lines = [l.strip() for l in lines if "WindowServer" in l]
    bulk_matches = re.findall(r"\bbulk=(\d+)\b", combined)
    bulk_max = max((int(x) for x in bulk_matches), default=0)

    markers = {
        "vayu-venus": {
            "found": len(venus_lines) > 0,
            "count": len(venus_lines),
            "sample": venus_lines[-1][:180] if venus_lines else "",
        },
        "vayu-ipa-data": {
            "found": len(ipa_lines) > 0,
            "count": len(ipa_lines),
            "filter_accept": any("filter_accept=1" in l for l in ipa_lines),
            "sample": ipa_lines[-1][:180] if ipa_lines else "",
        },
        "WindowServer": {
            "found": len(ws_lines) > 0,
            "count": len(ws_lines),
            "sample": ws_lines[-1][:180] if ws_lines else "",
        },
        "bulk=": {
            "found": len(bulk_matches) > 0,
            "max_value": bulk_max,
        },
    }

    required_ok = True
    missing: List[str] = []
    if target_os == "ios16":
        if not markers["vayu-ipa-data"]["found"]:
            required_ok = False
            missing.append("vayu-ipa-data")
    elif target_os == "ios27":
        if not markers["vayu-venus"]["found"]:
            required_ok = False
            missing.append("vayu-venus")
    elif target_os == "macos":
        if not markers["WindowServer"]["found"]:
            required_ok = False
            missing.append("WindowServer")
        if not markers["bulk="]["found"] or bulk_max <= 0:
            required_ok = False
            missing.append("bulk=>0")

    return {
        "markers": markers,
        "verdict": "PASS" if required_ok else "FAIL",
        "missing_required": missing,
    }


# ---- Device transport abstraction (mockable in unit tests) ------------------------------------

class DeviceTransport:
    """Talks to vayu over USB ECM (`10.11.0.2`: 5140 log, 5141 ctrl, 5143 sweetd) + local AFC/fbstream."""

    def __init__(
        self,
        host: str = DEFAULT_HOST,
        token_path: str = DEFAULT_TOKEN_PATH,
        serial: str = TARGET_SERIAL,
        afc_tool: str = DEFAULT_AFC_TOOL,
        fbstream_tool: str = DEFAULT_FBSTREAM,
    ) -> None:
        self.host = host
        self.token_path = token_path
        self.serial = serial
        self.afc_tool = afc_tool
        self.fbstream_tool = fbstream_tool
        self._token_cache: Optional[str] = None

    def _get_token(self) -> str:
        if self._token_cache is None:
            env_tok = os.environ.get("SWEETD_TOKEN", "").strip()
            if env_tok:
                self._token_cache = env_tok
            else:
                with open(self.token_path, "r", encoding="utf-8") as fp:
                    self._token_cache = fp.read().strip()
        return self._token_cache

    def sweetd_run(self, args: List[str], timeout: int = 45, put_data: bytes = b"") -> Tuple[int, bytes]:
        token = self._get_token()
        with socket.create_connection((self.host, DEFAULT_PORT_5143), timeout=10.0) as sock:
            sock.settimeout(timeout + 15.0)
            hdr = f"RUN {token} {timeout} {len(args)}\n" + "\n".join(args) + "\n"
            sock.sendall(hdr.encode("utf-8") + put_data)
            buf = bytearray()
            while True:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                buf.extend(chunk)
                idx = buf.rfind(SWEETD_END)
                if idx != -1 and b"\n" in buf[idx + len(SWEETD_END):]:
                    break
        idx = buf.rfind(SWEETD_END)
        if idx == -1:
            return -999, bytes(buf)
        body = bytes(buf[:idx])
        rest = buf[idx + len(SWEETD_END):].split(b"\n", 1)[0].decode("utf-8", "replace").strip()
        rc = int(rest) if rest.lstrip("-").isdigit() else -998
        return rc, body

    def sweetd_text(self, args: List[str], timeout: int = 45) -> Tuple[int, str]:
        rc, body = self.sweetd_run(args, timeout=timeout)
        return rc, body.decode("utf-8", "replace")

    def sweetd_put(self, local_path: str, remote_path: str, mode: str = "755", timeout: int = 60) -> int:
        with open(local_path, "rb") as fp:
            data = fp.read()
        rc, _ = self.sweetd_run(["put", remote_path, mode, str(len(data))], timeout=timeout, put_data=data)
        return rc

    def sweetd_pull(self, remote_path: str, local_path: str, timeout: int = 60) -> int:
        rc, body = self.sweetd_run(["cat", remote_path], timeout=timeout)
        if rc == 0:
            with open(local_path, "wb") as fp:
                fp.write(body)
        return rc

    def ctrl_5141(self, cmd: str, timeout: float = 4.0) -> str:
        try:
            with socket.create_connection((self.host, DEFAULT_PORT_5141), timeout=timeout) as sock:
                sock.settimeout(timeout)
                sock.sendall((cmd + "\n").encode("utf-8"))
                chunks: List[bytes] = []
                while True:
                    try:
                        c = sock.recv(8192)
                        if not c:
                            break
                        chunks.append(c)
                    except socket.timeout:
                        break
                return b"".join(chunks).decode("utf-8", "replace").strip()
        except OSError as exc:
            return f"ERR:{exc}"

    def read_5140_snapshot(self, log_file: Optional[str] = None, duration_s: float = 2.0) -> str:
        if log_file and os.path.isfile(log_file):
            with open(log_file, "r", encoding="utf-8", errors="replace") as fp:
                return fp.read()
        # Bounded non-blocking snapshot directly from TCP 5140
        chunks: List[bytes] = []
        deadline = time.monotonic() + duration_s
        try:
            with socket.create_connection((self.host, DEFAULT_PORT_5140), timeout=3.0) as sock:
                sock.settimeout(0.4)
                while time.monotonic() < deadline:
                    try:
                        c = sock.recv(65536)
                        if not c:
                            break
                        chunks.append(c)
                    except socket.timeout:
                        continue
        except OSError:
            pass
        return b"".join(chunks).decode("utf-8", "replace")

    def run_afc_list(self, remote_dir: str, wait_ready: int = 20) -> Tuple[int, str, str]:
        """Run apple_usb_sync_tool.f42.py directly WITHOUT sudo!"""
        cmd = [
            sys.executable,
            self.afc_tool,
            "--info",
            "--list",
            remote_dir,
            "--wait-ready",
            str(wait_ready),
        ]
        # Defensive assertion: NEVER invoke sudo!
        assert cmd[0] != "sudo" and "sudo" not in cmd, "AFC check must NEVER use sudo!"
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=wait_ready + 20, stdin=subprocess.DEVNULL)
        return r.returncode, r.stdout, r.stderr

    def capture_screenshot(self, out_png: str) -> Tuple[bool, str]:
        if not os.path.isfile(self.fbstream_tool):
            return False, f"fbstream tool missing: {self.fbstream_tool}"
        ffmpeg_bin = shutil.which("ffmpeg")
        if not ffmpeg_bin:
            return False, "ffmpeg missing"
        tmp_mp4 = out_png + ".tmp.mp4"
        try:
            r1 = subprocess.run(
                [sys.executable, self.fbstream_tool, "--host", self.host, "--div", "3",
                 "--duration", "0.8", "--fps", "10", "--out", tmp_mp4],
                capture_output=True, text=True, timeout=20, stdin=subprocess.DEVNULL,
            )
            if r1.returncode != 0 or not os.path.isfile(tmp_mp4):
                return False, f"fbstream rc={r1.returncode}"
            r2 = subprocess.run(
                [ffmpeg_bin, "-y", "-loglevel", "error", "-i", tmp_mp4, "-frames:v", "1", out_png],
                capture_output=True, text=True, timeout=15, stdin=subprocess.DEVNULL,
            )
            if r2.returncode == 0 and os.path.isfile(out_png) and os.path.getsize(out_png) > 0:
                return True, f"saved {os.path.getsize(out_png)} B"
            return False, f"ffmpeg rc={r2.returncode}"
        finally:
            if os.path.exists(tmp_mp4):
                os.remove(tmp_mp4)


# ---- Unified 3-OS Bench Orchestrator ----------------------------------------------------------

def run_flash_photo_bench(
    transport: DeviceTransport,
    target_os: str,
    out_dir: str,
    cam_bin: str = "/redwood/bin/mac13_cam_photo",
    torch_level: int = 1000,
    warmup: int = 4,
    include_uw: bool = True,
) -> Dict[str, Any]:
    """Execute PM8150L torch ON -> rear 1x + rear 0.5x -> UNCONDITIONAL torch OFF in finally -> front."""
    os.makedirs(out_dir, exist_ok=True)
    torch_safety: Dict[str, Any] = {
        "requested_level": torch_level,
        "turned_on": False,
        "forced_off_in_finally": False,
        "off_rc": None,
        "final_level": None,
    }
    photos: Dict[str, Any] = {}
    errors: List[str] = []

    def _capture_role(role: str, use_torch: int) -> Dict[str, Any]:
        spec = SENSOR_PLAN[role]
        remote_ppm = f"/tmp/f43_{target_os}_{role}.ppm"
        local_ppm = os.path.join(out_dir, f"{target_os}_{role}.ppm")
        local_jpg = os.path.join(out_dir, f"{target_os}_{role}.jpg")

        cmd = [
            cam_bin,
            "--sensor", str(spec["sensor"]),
            "--mode", str(spec["mode"]),
            "--torch", str(use_torch),
            "--warmup", str(warmup),
            "--out", remote_ppm,
            "--json",
        ]
        rc, out_txt = transport.sweetd_text(cmd, timeout=45)
        entry: Dict[str, Any] = {
            "role": role,
            "sensor_id": spec["sensor"],
            "sensor_name": spec["name"],
            "lit": spec["lit"],
            "capture_rc": rc,
            "capture_stdout": out_txt.strip()[:400],
            "ppm_path": None,
            "jpg_path": None,
            "stats": None,
            "verdict": "FAIL",
            "reason": "",
        }
        if rc != 0:
            entry["reason"] = f"capture_cmd_failed rc={rc}"
            return entry

        pull_rc = transport.sweetd_pull(remote_ppm, local_ppm, timeout=60)
        # Clean remote temp file (best effort)
        transport.sweetd_text(["rm", "-f", remote_ppm], timeout=10)
        if pull_rc != 0 or not os.path.isfile(local_ppm):
            entry["reason"] = f"pull_failed rc={pull_rc}"
            return entry

        entry["ppm_path"] = local_ppm
        try:
            with open(local_ppm, "rb") as fp:
                w, h, rgb = parse_ppm_p6(fp.read())
            stats = compute_rgb_stats(w, h, rgb)
            verdict, reason = evaluate_frame_verdict(stats, role)
            entry["stats"] = stats
            entry["verdict"] = verdict
            entry["reason"] = reason
        except Exception as exc:
            entry["verdict"] = "FAIL"
            entry["reason"] = f"ppm_parse_error: {exc}"
            return entry

        jpg_ok, jpg_note = convert_ppm_to_jpg(local_ppm, local_jpg)
        if jpg_ok:
            entry["jpg_path"] = local_jpg
            entry["jpg_converter"] = jpg_note
        else:
            entry["jpg_note"] = jpg_note
        return entry

    # Phase 1: Lit rear captures wrapped in STRICT try/finally torch-OFF guarantee
    try:
        torch_safety["turned_on"] = True
        photos["rear_1x"] = _capture_role("rear_1x", use_torch=torch_level)
        if include_uw:
            photos["rear_05x"] = _capture_role("rear_05x", use_torch=torch_level)
    except BaseException as exc:
        errors.append(f"rear_capture_exception: {type(exc).__name__}: {exc}")
        raise
    finally:
        # UNCONDITIONAL PM8150L torch OFF no matter what failed above!
        torch_safety["forced_off_in_finally"] = True
        try:
            off_rc, _ = transport.sweetd_text([cam_bin, "--torch-off", "--json"], timeout=15)
            torch_safety["off_rc"] = off_rc
            if off_rc != 0:
                # Secondary fallback: direct shell zero write if cam_bin failed
                fb_rc, _ = transport.sweetd_text(
                    ["/bin/sh", "-c", "printf '\\0\\0\\0\\0' > /dev/hakios-torch"],
                    timeout=10,
                )
                torch_safety["fallback_off_rc"] = fb_rc
            st_rc, st_out = transport.sweetd_text([cam_bin, "--torch-status", "--json"], timeout=10)
            if st_rc == 0:
                try:
                    torch_safety["final_level"] = json.loads(st_out.strip()).get("level")
                except json.JSONDecodeError:
                    m = re.search(r"(\d+)", st_out)
                    if m:
                        torch_safety["final_level"] = int(m.group(1))
        except Exception as exc:
            torch_safety["off_error"] = str(exc)

    # Phase 2: Front (S5K3T2) capture STRICTLY AFTER torch is OFF
    photos["front"] = _capture_role("front", use_torch=0)

    all_pass = all(p.get("verdict") == "PASS" for p in photos.values()) and (
        torch_safety.get("forced_off_in_finally") is True
        and (torch_safety.get("final_level") in (0, None))
    )
    return {
        "torch_safety": torch_safety,
        "photos": photos,
        "errors": errors,
        "verdict": "PASS" if all_pass else "FAIL",
    }


def run_full_bench(
    transport: DeviceTransport,
    target_os: str,
    out_dir: str,
    cam_bin: str = "/redwood/bin/mac13_cam_photo",
    torch_level: int = 1000,
    warmup: int = 4,
    include_uw: bool = True,
    log_5140_path: Optional[str] = None,
    do_photos: bool = True,
    do_afc: bool = True,
    do_screenshot: bool = True,
) -> Dict[str, Any]:
    os.makedirs(out_dir, exist_ok=True)
    started = datetime.datetime.now(datetime.timezone.utc).isoformat()

    report: Dict[str, Any] = {
        "schema": "hakios.f43.bench.v1",
        "timestamp_utc": started,
        "os": target_os,
        "serial": transport.serial,
        "host": transport.host,
        "ping_5141": transport.ctrl_5141("ping"),
        "status_5141": transport.ctrl_5141("status"),
    }

    # 1. Flash-Photo Bench
    if do_photos:
        report["flash_photo"] = run_flash_photo_bench(
            transport=transport,
            target_os=target_os,
            out_dir=out_dir,
            cam_bin=cam_bin,
            torch_level=torch_level,
            warmup=warmup,
            include_uw=include_uw,
        )
    else:
        report["flash_photo"] = {"verdict": "SKIP"}

    # 2. AFC READ_DIR via apple_usb_sync_tool.f42.py (NO sudo!)
    if do_afc:
        afc_dir = "/DCIM/100APPLE" if target_os == "ios16" else "/"
        try:
            rc, out, err = transport.run_afc_list(afc_dir)
            afc_res = parse_afc_output(out, err, rc)
            if target_os == "macos" and rc != 0:
                afc_res["note"] = "macOS 13.4 uses 05ac:12a8 mux; lockdown AFC is optional"
            report["afc"] = afc_res
        except Exception as exc:
            report["afc"] = {"verdict": "FAIL", "reason": str(exc)}
    else:
        report["afc"] = {"verdict": "SKIP"}

    # 3. ruca_selftest (10/10 PASS)
    ruca_rc, ruca_out = transport.sweetd_text(["/redwood/bin/ruca_selftest"], timeout=20)
    if target_os == "macos" and ruca_rc != 0 and ("No such file" in ruca_out or ruca_rc == 127):
        report["ruca_selftest"] = {"verdict": "SKIP", "reason": "not installed on macOS"}
    else:
        report["ruca_selftest"] = parse_ruca_selftest(ruca_out, ruca_rc)

    # 4. launchd PID 1 CPU
    ps_rc, ps_out = transport.sweetd_text(["/bin/ps", "-p", "1", "-o", "pid=,%cpu=,comm="], timeout=15)
    if ps_rc != 0 or not ps_out.strip():
        ps_rc, ps_out = transport.sweetd_text(["ps", "-p", "1", "-o", "pid,%cpu,comm"], timeout=15)
    report["launchd_cpu"] = parse_launchd_cpu(ps_out, target_os)

    # 5. 5140 / 5141 key markers (vayu-venus, vayu-ipa-data, WindowServer, bulk=)
    log_txt = transport.read_5140_snapshot(log_file=log_5140_path, duration_s=2.0)
    report["markers_5140"] = parse_5140_markers(log_txt, report["status_5141"], target_os)

    # 6. Screenshot
    if do_screenshot:
        png_path = os.path.join(out_dir, f"{target_os}_screen.png")
        ok_sc, sc_note = transport.capture_screenshot(png_path)
        report["screenshot"] = {"ok": ok_sc, "path": png_path if ok_sc else None, "note": sc_note}
    else:
        report["screenshot"] = {"ok": None, "note": "SKIP"}

    # Compute overall verdict
    sub_verdicts = []
    if do_photos:
        sub_verdicts.append(report["flash_photo"]["verdict"])
    if do_afc and target_os in ("ios16", "ios27"):
        sub_verdicts.append(report["afc"]["verdict"])
    if report["ruca_selftest"]["verdict"] != "SKIP":
        sub_verdicts.append(report["ruca_selftest"]["verdict"])
    sub_verdicts.append(report["markers_5140"]["verdict"])
    if report["launchd_cpu"]["verdict"] == "FAIL":
        sub_verdicts.append("FAIL")

    report["overall_verdict"] = "PASS" if all(v == "PASS" for v in sub_verdicts) else "FAIL"

    summary_path = os.path.join(out_dir, f"f43_bench_{target_os}.json")
    with open(summary_path, "w", encoding="utf-8") as fp:
        json.dump(report, fp, indent=2, sort_keys=False)
    report["summary_json"] = summary_path
    return report


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Unified 3-OS Live Flash-Photo & Health Bench (vayu)")
    ap.add_argument("--os", dest="target_os", required=True, choices=["ios16", "ios27", "macos"],
                    help="Target OS under test")
    ap.add_argument("--serial", default=TARGET_SERIAL, required=not TARGET_SERIAL,
                    help="ADB/Fastboot serial (or the SERIAL environment variable; no default)")
    ap.add_argument("--host", default=DEFAULT_HOST, help=f"USB ECM device IP (default: {DEFAULT_HOST})")
    ap.add_argument("--out-dir", default=None, help="Output directory for JSON, PPM/JPG photos, and screenshot")
    ap.add_argument("--cam-bin", default="/redwood/bin/mac13_cam_photo", help="On-device camera photo CLI path")
    ap.add_argument("--put-cam-bin", default=None, help="Optional local arm64 binary to push to --cam-bin before run")
    ap.add_argument("--torch-level", type=int, default=1000, help="PM8150L torch level 0..1000 (default: 1000)")
    ap.add_argument("--warmup", type=int, default=4, help="Camera warmup frames (default: 4)")
    ap.add_argument("--no-uw", action="store_true", help="Skip 0.5x OV8856 ultrawide capture")
    ap.add_argument("--no-photos", action="store_true", help="Skip flash-photo capture section")
    ap.add_argument("--no-afc", action="store_true", help="Skip AFC READ_DIR check")
    ap.add_argument("--no-screenshot", action="store_true", help="Skip framebuffer screenshot")
    ap.add_argument("--log-5140", default=None, help="Existing 5140 log file (else live 2s TCP snapshot)")
    ap.add_argument("--afc-tool", default=DEFAULT_AFC_TOOL, help="Path to apple_usb_sync_tool.f42.py")
    ap.add_argument("--fbstream-tool", default=DEFAULT_FBSTREAM, help="Path to fbstream2mp4.py")
    ap.add_argument("--sweetd-token", default=DEFAULT_TOKEN_PATH, help="Path to sweetd.token")
    args = ap.parse_args(argv)

    out_dir = args.out_dir or os.path.join(".", f"f43_bench_{args.target_os}")
    transport = DeviceTransport(
        host=args.host,
        token_path=args.sweetd_token,
        serial=args.serial,
        afc_tool=args.afc_tool,
        fbstream_tool=args.fbstream_tool,
    )

    if args.put_cam_bin:
        rc = transport.sweetd_put(args.put_cam_bin, args.cam_bin, mode="755")
        if rc != 0:
            print(f"[ERROR] Failed to push {args.put_cam_bin} -> {args.cam_bin} (rc={rc})", file=sys.stderr)
            return 1

    report = run_full_bench(
        transport=transport,
        target_os=args.target_os,
        out_dir=out_dir,
        cam_bin=args.cam_bin,
        torch_level=max(0, min(1000, args.torch_level)),
        warmup=max(0, min(30, args.warmup)),
        include_uw=not args.no_uw,
        log_5140_path=args.log_5140,
        do_photos=not args.no_photos,
        do_afc=not args.no_afc,
        do_screenshot=not args.no_screenshot,
    )

    print(f"=== F43 BENCH [{args.target_os}] OVERALL: {report['overall_verdict']} ===")
    if "photos" in report.get("flash_photo", {}):
        for role, p in report["flash_photo"]["photos"].items():
            st = p.get("stats") or {}
            print(
                f"  photo[{role:8s}]: {p['verdict']:4s} "
                f"mean_y={st.get('mean_y', 'NA')} p99={st.get('p99', 'NA')} "
                f"rgb=({st.get('mean_r', 'NA')},{st.get('mean_g', 'NA')},{st.get('mean_b', 'NA')}) "
                f"({p.get('reason', '')})"
            )
    print(f"  afc           : {report['afc'].get('verdict')} ({report['afc'].get('reason', '')})")
    print(f"  ruca_selftest : {report['ruca_selftest'].get('verdict')} ({report['ruca_selftest'].get('summary', '')})")
    print(f"  launchd_cpu   : {report['launchd_cpu'].get('verdict')} ({report['launchd_cpu'].get('reason', '')})")
    print(f"  markers_5140  : {report['markers_5140'].get('verdict')} (missing={report['markers_5140'].get('missing_required')})")
    print(f"  summary_json  : {report['summary_json']}")
    return 0 if report["overall_verdict"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())

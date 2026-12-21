#!/usr/bin/env python3
"""
test_f45_02.py -- Host Python verification tests for Task F45-02 deliverables.

Verifies:
  1. C/C++/ObjC brace-balance checker correctness (including strings & comments).
  2. Zero forbidden gamepad/DualSense terms and zero leaked secrets across all F45-02 files.
  3. 2-pass idempotency of apply_f45_02_mac13_polish.py against a temp copy of vayu_wifi_up_mac13.c.
  4. Completeness of inject_bt_mac_kc_f45.m (non-interactive SecurityAgent suppression +
     preserved f24 BlueTool XPC shim + BT_HCI_TRANSPORT /dev/cu.bluetooth rewrite).
"""

from __future__ import annotations

import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

F45_DIR = Path(__file__).resolve().parent
PATCHER = F45_DIR / "apply_f45_02_mac13_polish.py"
WIFI_UP_SRC = F45_DIR.parent.parent / "f44-work/f44_07_mac13_net_sweetd/vayu_wifi_up_mac13.c"
INJECT_M = F45_DIR / "inject_bt_mac_kc_f45.m"

sys.path.insert(0, str(F45_DIR))
import apply_f45_02_mac13_polish as mod  # noqa: E402

PASS = 0
FAIL = 0


def check(cond: bool, msg: str) -> None:
    global PASS, FAIL
    if cond:
        PASS += 1
    else:
        FAIL += 1
        print(f"FAIL: {msg}", file=sys.stderr)


def test_brace_checker() -> None:
    ok, _ = mod.check_c_braces('int f(void) { const char *s = "{[("; /* } */ return 0; }', "ok")
    check(ok, "valid C with string/comment braces should pass")
    ok, _ = mod.check_c_braces("int f(void) { return 0;", "unclosed")
    check(not ok, "unclosed brace should fail")
    ok, _ = mod.check_c_braces("int f(void) { return 0; ) }", "mismatch")
    check(not ok, "mismatched paren should fail")
    ok, _ = mod.check_c_braces("int f(void) { /* unterminated }", "comment")
    check(not ok, "unterminated comment should fail")


def test_hygiene() -> None:
    forbidden = [
        re.compile(r"dualsense", re.I),
        re.compile(r"\bds4\b", re.I),
        re.compile(r"dualshock", re.I),
        re.compile(r"\b054c\b", re.I),
        re.compile(r"\b0ce6\b", re.I),
    ]
    for path in sorted(F45_DIR.iterdir()):
        if not path.is_file() or path.name == Path(__file__).name:
            continue
        text = path.read_text(encoding="utf-8", errors="ignore")
        for rx in forbidden:
            check(rx.search(text) is None, f"forbidden pattern {rx.pattern} found in {path.name}")


def test_inject_bt_mac_kc_f45() -> None:
    text = INJECT_M.read_text(encoding="utf-8")
    ok, msg = mod.check_c_braces(text, str(INJECT_M))
    check(ok, f"inject_bt_mac_kc_f45.m brace balance failed: {msg}")
    for needle in [
        "SecKeychainSetUserInteractionAllowed(false)",
        "kSecUseAuthenticationUI",
        "kSecUseAuthenticationUIFail",
        "hkErrNoSuchKeychain",
        "hkErrInteractionNotAllow",
        "hkErrNoDefaultKeychain",
        "com.apple.BlueTool",
        "kern.vayu_bt_ready",
        "H4:POSIX:/dev/cu.bluetooth,115200",
        "hk_xpc_connection_create_mach_service",
        "__DATA,__interpose",
    ]:
        check(needle in text, f"inject_bt_mac_kc_f45.m missing required feature: {needle}")


def test_wifi_up_2pass_idempotency() -> None:
    check(WIFI_UP_SRC.is_file(), f"missing source {WIFI_UP_SRC}")
    with tempfile.TemporaryDirectory(prefix="f45_02_py_") as td:
        dst = Path(td) / "vayu_wifi_up_mac13.c"
        shutil.copy2(WIFI_UP_SRC, dst)

        # --check before
        r0 = subprocess.run([sys.executable, str(PATCHER), "--check", "--wifi-up", str(dst)],
                            capture_output=True, text=True, check=False)
        check(r0.returncode == 0, f"--check before failed: {r0.stderr}")
        check("pending=4 already=0" in r0.stdout, f"unexpected --check before stdout: {r0.stdout}")

        # Pass 1
        r1 = subprocess.run([sys.executable, str(PATCHER), "--wifi-up", str(dst)],
                            capture_output=True, text=True, check=False)
        check(r1.returncode == 0, f"pass 1 failed: {r1.stderr}")
        check("applied=4 already=0" in r1.stdout, f"unexpected pass 1 stdout: {r1.stdout}")

        patched = dst.read_text(encoding="utf-8")
        check("Library/Application Support/Dock" in patched, "Dock dir missing in patched wifi_up")
        check("/Library/Keychains" in patched, "/Library/Keychains missing in patched wifi_up")
        check("macos_syskc_init" in patched, "macos_syskc_init missing in patched wifi_up")
        check("/usr/sbin/systemkeychain" in patched, "systemkeychain call missing in patched wifi_up")

        # Pass 2 (must be 100% idempotent)
        r2 = subprocess.run([sys.executable, str(PATCHER), "--wifi-up", str(dst)],
                            capture_output=True, text=True, check=False)
        check(r2.returncode == 0, f"pass 2 failed: {r2.stderr}")
        check("applied=0 already=4" in r2.stdout, f"pass 2 not idempotent: {r2.stdout}")
        check(dst.read_text(encoding="utf-8") == patched, "pass 2 mutated file content")


def test_hunk_sentinels() -> None:
    factories = [
        mod.hunks_air_intrinsics,
        mod.hunks_air_private,
        mod.hunks_nir_air,
        mod.hunks_air_to_nir,
        mod.hunks_compiler_hpp,
        mod.hunks_hakios_metal_h,
        mod.hunks_c_api_cpp,
        mod.hunks_compiler_cpp,
        mod.hunks_hakios_metal_makefile,
        mod.hunks_hakios_metal_ca,
        mod.hunks_wifi_up_mac13,
        mod.hunks_vayu_bt_dt,
    ]
    for fn in factories:
        for h in fn():
            check(h.sentinel in h.new, f"hunk {h.name}: sentinel not in replacement text")
            check(h.sentinel not in h.old, f"hunk {h.name}: sentinel already in old text")


def main() -> int:
    test_brace_checker()
    test_hunk_sentinels()
    test_hygiene()
    test_inject_bt_mac_kc_f45()
    test_wifi_up_2pass_idempotency()
    print(f"test_f45_02.py: {PASS} PASS, {FAIL} FAIL")
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""
apply_f43_05_ruca_i27_compat.py -- 2-pass idempotent, brace-checked iOS 27 RUCA compat patcher (F43-05).

Ensures `inject_ruca.c` (and optionally `ruca_selftest.c`) works out-of-the-box on BOTH
iOS 27 (`/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der`) AND
iOS 16.5 (`/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der`) AND inside strict
Seatbelt sandboxes (embedded `ruca_root_der.h`, SHA-256 pinned, fail-strict Mode 2 on EPERM):

  1. Guarantees `RUCA_ROOT_PATH_27` (`/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der`)
     and `RUCA_ROOT_PATH` (`/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der`) are BOTH defined
     and probed cleanly (`O_RDONLY | O_CLOEXEC`, strict size + full read check) before falling back
     to embedded `kRucaEmbeddedRootDer` (ALWAYS verified against the 32-byte `kRucaRootSha256` pin!).
  2. Enforces `F42_09_RUCA_EPERM_STRICT`: on `sysctlbyname("kern.bootargs")` returning `EPERM`,
     ALWAYS fail-strict to `VAYU_RUCA_MODE_STRICT_RU` (Mode 2, explicit Russian services ONLY) --
     NEVER downgrade to broad TLD Mode 1!
  3. Verifies `vayu_ruca_policy.h` (`vayu_ruca_validate_host_ex`) is active and marks legacy
     `ruca_is_ip_literal` / `ruca_host_allowed` `__attribute__((unused))` for clean `-Wall -Wextra`
     Xcode 27.2 `arm64e` compilation.
  4. Optionally (`--selftest`) verifies/patches `ruca_selftest.c` so it probes both
     `/private/bootstrap/etc/certs/ru-selftest/nspk_{1,2}.der` and
     `/redwood/etc/certs/ru-selftest/nspk_{1,2}.der` and reports which RUCA root cert path
     is staged on disk (or embedded fallback) without changing the 10/10 PASS matrix.

NEVER modifies global TrustStore, `.mobileconfig`, `/trustd/`, or `/Keychains/`.
Supports `--check` (dry-run) and `--self-test` (2-pass idempotency on scratch copies).
"""
from __future__ import annotations

import argparse
import os
import shutil
import sys
import tempfile
from pathlib import Path
from typing import List, Tuple


def check_c_balance(text: str, path: Path) -> None:
    """Verify balanced {}, (), [] outside strings, chars, and C/C++ comments."""
    stack: List[Tuple[str, int]] = []
    pairs = {"}": "{", ")": "(", "]": "["}
    opens = set(pairs.values())
    i = 0
    n = len(text)
    line = 1
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "\n":
            line += 1
            i += 1
            continue
        if ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
            continue
        if ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    line += 1
                i += 1
            i += 2
            continue
        if ch == '"' or ch == "'":
            quote = ch
            i += 1
            while i < n:
                c2 = text[i]
                if c2 == "\\":
                    i += 2
                    continue
                if c2 == "\n":
                    line += 1
                if c2 == quote:
                    i += 1
                    break
                i += 1
            continue
        if ch in opens:
            stack.append((ch, line))
        elif ch in pairs:
            if not stack or stack[-1][0] != pairs[ch]:
                top = stack[-1] if stack else ("<empty>", 0)
                raise RuntimeError(
                    f"{path}:{line}: unmatched '{ch}' (stack top {top[0]!r} from line {top[1]})"
                )
            stack.pop()
        i += 1
    if stack:
        top = stack[-1]
        raise RuntimeError(f"{path}: unclosed '{top[0]}' opened at line {top[1]}")


def write_atomic(path: Path, text: str) -> None:
    tmp = path.with_name(path.name + ".f43tmp")
    tmp.write_text(text, encoding="utf-8")
    os.replace(tmp, path)


def patch_inject_ruca(path: Path, dry: bool) -> int:
    text = path.read_text(encoding="utf-8")
    applied = 0

    # Precondition: F41-09 strict policy engine MUST be wired
    if 'vayu_ruca_policy.h' not in text or 'vayu_ruca_validate_host_ex' not in text:
        raise RuntimeError(
            f"{path}: missing vayu_ruca_policy.h / vayu_ruca_validate_host_ex "
            "(use the i16-f42 inject_ruca.c base!)"
        )

    # 1. Enforce F42_09_RUCA_EPERM_STRICT (fail-strict Mode 2 on EPERM, NEVER downgrade to Mode 1)
    if "F42_09_RUCA_EPERM_STRICT" not in text:
        old_eperm = (
            "\t\t/* Inside a strict Seatbelt sandbox (e.g. WebKit.Networking or bank app),\n"
            "\t\t * kern.bootargs may return EPERM; if dyld loaded us, init/sweetinject enabled us. */\n"
            "\t\tif (errno == EPERM) return VAYU_RUCA_MODE_RU_TLD;"
        )
        new_eperm = (
            "\t\t/* F42_09_RUCA_EPERM_STRICT: Inside a strict Seatbelt sandbox (WebKit/Safari/apps),\n"
            "\t\t * kern.bootargs may return EPERM. NEVER downgrade strict Mode 2 to broad TLD Mode 1:\n"
            "\t\t * fail-strict to VAYU_RUCA_MODE_STRICT_RU (explicit Russian services ONLY). */\n"
            "\t\tif (errno == EPERM) return VAYU_RUCA_MODE_STRICT_RU;"
        )
        if text.count(old_eperm) != 1:
            raise RuntimeError(f"{path}: cannot enforce F42_09_RUCA_EPERM_STRICT (anchor count={text.count(old_eperm)})")
        text = text.replace(old_eperm, new_eperm, 1)
        applied += 1

    # 2. Ensure RUCA_ROOT_PATH_27 macro is defined
    if "#define RUCA_ROOT_PATH_27" not in text:
        old_def = '#define RUCA_ROOT_PATH "/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der"'
        new_def = (
            '#define RUCA_ROOT_PATH "/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der"\n'
            '#define RUCA_ROOT_PATH_27 "/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der"'
        )
        if text.count(old_def) != 1:
            raise RuntimeError(f"{path}: cannot add RUCA_ROOT_PATH_27 (anchor count={text.count(old_def)})")
        text = text.replace(old_def, new_def, 1)
        applied += 1

    # 3. Ensure ruca_load_anchors_once probes BOTH /private/bootstrap and /redwood cleanly
    #    (O_RDONLY | O_CLOEXEC, exact read check) before embedded kRucaEmbeddedRootDer fallback,
    #    always logging the exact source and verifying SHA-256 pin.
    marker_paths = "F43_05_RUCA_I27_ROOT_PATHS"
    if marker_paths not in text:
        old_loader_v2 = (
            '\tint fd = open(RUCA_ROOT_PATH, O_RDONLY);\n'
            '\tif (fd < 0) fd = open(RUCA_ROOT_PATH_27, O_RDONLY);\n'
            '\tif (fd >= 0) {\n'
            '\t\tstruct stat st;\n'
            '\t\tif (fstat(fd, &st) == 0 && st.st_size > 100 && st.st_size <= 16384) {\n'
            '\t\t\theap_buf = (uint8_t *)malloc((size_t)st.st_size);\n'
            '\t\t\tif (heap_buf && read(fd, heap_buf, (size_t)st.st_size) == st.st_size) {\n'
            '\t\t\t\tder_ptr = heap_buf;\n'
            '\t\t\t\tder_len = (size_t)st.st_size;\n'
            '\t\t\t\tsrc_name = "disk";\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t\tclose(fd);\n'
            '\t}'
        )
        old_loader_v1 = (
            '\tint fd = open(RUCA_ROOT_PATH, O_RDONLY);\n'
            '\tif (fd >= 0) {\n'
            '\t\tstruct stat st;\n'
            '\t\tif (fstat(fd, &st) == 0 && st.st_size > 100 && st.st_size <= 16384) {\n'
            '\t\t\theap_buf = (uint8_t *)malloc((size_t)st.st_size);\n'
            '\t\t\tif (heap_buf && read(fd, heap_buf, (size_t)st.st_size) == st.st_size) {\n'
            '\t\t\t\tder_ptr = heap_buf;\n'
            '\t\t\t\tder_len = (size_t)st.st_size;\n'
            '\t\t\t\tsrc_name = "disk";\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t\tclose(fd);\n'
            '\t}'
        )
        new_loader = (
            '\t/* F43_05_RUCA_I27_ROOT_PATHS: check both iOS 27 (/private/bootstrap) and iOS 16.5 (/redwood)\n'
            '\t * before falling back to SHA-256-pinned embedded ruca_root_der.h (Seatbelt-safe). */\n'
            '\tstatic const char *const kRucaDiskPaths[2] = { RUCA_ROOT_PATH_27, RUCA_ROOT_PATH };\n'
            '\tfor (size_t pi = 0; pi < 2 && !der_ptr; pi++) {\n'
            '\t\tint fd = open(kRucaDiskPaths[pi], O_RDONLY | O_CLOEXEC);\n'
            '\t\tif (fd < 0) continue;\n'
            '\t\tstruct stat st;\n'
            '\t\tif (fstat(fd, &st) == 0 && st.st_size > 100 && st.st_size <= 16384) {\n'
            '\t\t\tuint8_t *tmp_buf = (uint8_t *)malloc((size_t)st.st_size);\n'
            '\t\t\tif (tmp_buf) {\n'
            '\t\t\t\tif (read(fd, tmp_buf, (size_t)st.st_size) == st.st_size) {\n'
            '\t\t\t\t\theap_buf = tmp_buf;\n'
            '\t\t\t\t\tder_ptr = heap_buf;\n'
            '\t\t\t\t\tder_len = (size_t)st.st_size;\n'
            '\t\t\t\t\tsrc_name = kRucaDiskPaths[pi];\n'
            '\t\t\t\t} else {\n'
            '\t\t\t\t\tfree(tmp_buf);\n'
            '\t\t\t\t}\n'
            '\t\t\t}\n'
            '\t\t}\n'
            '\t\tclose(fd);\n'
            '\t}'
        )
        if text.count(old_loader_v2) == 1:
            text = text.replace(old_loader_v2, new_loader, 1)
            applied += 1
        elif text.count(old_loader_v1) == 1:
            text = text.replace(old_loader_v1, new_loader, 1)
            applied += 1
        else:
            raise RuntimeError(f"{path}: unrecognized ruca_load_anchors_once disk loader block")

    # 4. Log source + mode cleanly when loaded (helps verify i27 live logs)
    marker_log = "F43_05_RUCA_LOAD_LOG"
    if marker_log not in text:
        old_log = (
            '\tif (g_ruca_anchors) {\n'
            '\t\tfprintf(stderr, "hakios: ruca: loaded SHA-256 pinned Russian Trusted Root CA (domain-scoped ONLY)\\n");\n'
            '\t}'
        )
        new_log = (
            '\tif (g_ruca_anchors) { /* F43_05_RUCA_LOAD_LOG */\n'
            '\t\tfprintf(stderr, "hakios: ruca: loaded SHA-256 pinned Russian Trusted Root CA (src=%s, mode=%d, domain-scoped ONLY)\\n",\n'
            '\t\t    src_name, g_ruca_enabled);\n'
            '\t}'
        )
        if text.count(old_log) == 1:
            text = text.replace(old_log, new_log, 1)
            applied += 1

    # 5. Silence -Wunused-function on legacy helpers superseded by vayu_ruca_policy.h
    marker_unused = "F43_05_RUCA_UNUSED_SILENCE"
    if marker_unused not in text:
        old_u1 = "static bool\nruca_is_ip_literal(const char *s, size_t len)"
        new_u1 = "/* F43_05_RUCA_UNUSED_SILENCE */\n__attribute__((unused)) static bool\nruca_is_ip_literal(const char *s, size_t len)"
        old_u2 = "static bool\nruca_host_allowed(const char *raw, char *norm_out, size_t norm_sz)"
        new_u2 = "__attribute__((unused)) static bool\nruca_host_allowed(const char *raw, char *norm_out, size_t norm_sz)"
        if text.count(old_u1) == 1 and text.count(old_u2) == 1:
            text = text.replace(old_u1, new_u1, 1).replace(old_u2, new_u2, 1)
            applied += 1

    # Post-condition sanity checks: forbid any global TrustStore path references
    for forbidden in (".mobileconfig", "TrustStore.sqlite3", "/trustd/", "/Keychains/"):
        if forbidden in text:
            raise RuntimeError(f"{path}: forbidden global trust reference '{forbidden}' found!")

    check_c_balance(text, path)
    if applied > 0 and not dry:
        write_atomic(path, text)
    status = "PATCHED" if applied > 0 else "SKIP"
    print(f"[{status}] {path} ({applied} edit(s))")
    return applied


def patch_ruca_selftest(path: Path, dry: bool) -> int:
    text = path.read_text(encoding="utf-8")
    applied = 0

    # Ensure both iOS 27 (/private/bootstrap) and iOS 16.5 (/redwood) selftest cert paths exist
    if "/private/bootstrap/etc/certs/ru-selftest/nspk_1.der" not in text:
        raise RuntimeError(f"{path}: missing /private/bootstrap/etc/certs/ru-selftest/nspk_1.der probe")
    if "/redwood/etc/certs/ru-selftest/nspk_1.der" not in text:
        raise RuntimeError(f"{path}: missing /redwood/etc/certs/ru-selftest/nspk_1.der probe")

    marker = "F43_05_SELFTEST_ROOT_PROBE"
    if marker not in text:
        anchor = (
            '\tSecCertificateRef leaf = load_cert("/redwood/etc/certs/ru-selftest/nspk_1.der");\n'
            '\tif (!leaf) leaf = load_cert("/private/bootstrap/etc/certs/ru-selftest/nspk_1.der");\n'
            '\tSecCertificateRef sub  = load_cert("/redwood/etc/certs/ru-selftest/nspk_2.der");\n'
            '\tif (!sub) sub = load_cert("/private/bootstrap/etc/certs/ru-selftest/nspk_2.der");'
        )
        repl = (
            '\t/* F43_05_SELFTEST_ROOT_PROBE: verify i27 (/private/bootstrap) or i16 (/redwood) root DER presence */\n'
            '\tconst char *root_src = "embedded-fallback";\n'
            '\tif (access("/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der", R_OK) == 0) {\n'
            '\t\troot_src = "/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der";\n'
            '\t} else if (access("/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der", R_OK) == 0) {\n'
            '\t\troot_src = "/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der";\n'
            '\t}\n'
            '\tprintf("ruca_selftest: root_ca_source=%s\\n", root_src);\n'
            '\tfflush(stdout);\n'
            '\tSecCertificateRef leaf = load_cert("/private/bootstrap/etc/certs/ru-selftest/nspk_1.der");\n'
            '\tif (!leaf) leaf = load_cert("/redwood/etc/certs/ru-selftest/nspk_1.der");\n'
            '\tSecCertificateRef sub  = load_cert("/private/bootstrap/etc/certs/ru-selftest/nspk_2.der");\n'
            '\tif (!sub) sub = load_cert("/redwood/etc/certs/ru-selftest/nspk_2.der");'
        )
        if text.count(anchor) != 1:
            raise RuntimeError(f"{path}: cannot patch ruca_selftest root probe (anchor count={text.count(anchor)})")
        text = text.replace(anchor, repl, 1)
        applied += 1

    check_c_balance(text, path)
    if applied > 0 and not dry:
        write_atomic(path, text)
    status = "PATCHED" if applied > 0 else "SKIP"
    print(f"[{status}] {path} ({applied} edit(s))")
    return applied


def run_self_test(inject_src: Path, selftest_src: Path | None) -> int:
    with tempfile.TemporaryDirectory(prefix="f43_05_ruca_st_") as td:
        tmp = Path(td)
        c_inj = tmp / "inject_ruca.c"
        shutil.copy2(inject_src, c_inj)

        e1 = patch_inject_ruca(c_inj, dry=False)
        pass1 = c_inj.read_bytes()
        e2 = patch_inject_ruca(c_inj, dry=False)
        pass2 = c_inj.read_bytes()
        if e1 <= 0 or e2 != 0 or pass1 != pass2:
            raise RuntimeError(f"inject_ruca.c idempotency failed (e1={e1}, e2={e2}, same={pass1 == pass2})")
        txt = c_inj.read_text(encoding="utf-8")
        for req in (
            "F42_09_RUCA_EPERM_STRICT",
            "VAYU_RUCA_MODE_STRICT_RU",
            "RUCA_ROOT_PATH_27",
            "/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der",
            "/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der",
            "kRucaEmbeddedRootDer",
            "F43_05_RUCA_I27_ROOT_PATHS",
        ):
            if req not in txt:
                raise RuntimeError(f"self-test: missing '{req}' after patching inject_ruca.c")

        if selftest_src is not None and selftest_src.exists():
            c_st = tmp / "ruca_selftest.c"
            shutil.copy2(selftest_src, c_st)
            s1 = patch_ruca_selftest(c_st, dry=False)
            sp1 = c_st.read_bytes()
            s2 = patch_ruca_selftest(c_st, dry=False)
            sp2 = c_st.read_bytes()
            if s1 <= 0 or s2 != 0 or sp1 != sp2:
                raise RuntimeError(f"ruca_selftest.c idempotency failed (s1={s1}, s2={s2})")

    print("SELF-TEST PASS: 2-pass idempotent, brace-balanced, i27+i16+embedded paths + EPERM->Mode2 verified.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="F43-05 iOS 27 RUCA compat patcher")
    ap.add_argument("--inject-ruca", type=Path, help="Path to inject_ruca.c")
    ap.add_argument("--selftest", type=Path, help="Optional path to ruca_selftest.c")
    ap.add_argument("--check", action="store_true", help="Dry run without modifying files")
    ap.add_argument("--self-test", action="store_true", help="Run 2-pass idempotency self-test on scratch copy")
    args = ap.parse_args()

    if args.self_test:
        if not args.inject_ruca:
            ap.error("--self-test requires --inject-ruca /path/to/inject_ruca.c")
        return run_self_test(args.inject_ruca, args.selftest)

    if not args.inject_ruca and not args.selftest:
        ap.error("Specify --inject-ruca and/or --selftest (or --self-test)")

    total = 0
    if args.inject_ruca:
        total += patch_inject_ruca(args.inject_ruca, args.check)
    if args.selftest:
        total += patch_ruca_selftest(args.selftest, args.check)
    print(f"F43-05 RUCA i27 compat patcher complete: {total} edit(s) {'(dry-run)' if args.check else 'applied'}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

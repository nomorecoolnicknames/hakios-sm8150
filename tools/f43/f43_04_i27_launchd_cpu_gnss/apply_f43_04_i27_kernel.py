#!/usr/bin/env python3
"""
apply_f43_04_i27_kernel.py -- Brace-checked, 2-pass idempotent XNU-12377 kernel patcher
for Round F43-04 (POCO X3 Pro vayu, SM8150, iOS 27), applied on top of F42-04 + F42-09.

Changes applied to vayu-shared XNU-12377:
  1. bsd/sys/vayu_i27_perf_sleep_logic.h:
       - Passes `bool is_jetsam` (p->p_exit_reason && p->p_exit_reason->osr_namespace == OS_REASON_JETSAM)
         into vayu_calm27_record_exit_status() to pace OS_REASON_JETSAM (SIGKILL) respawn loops
         (>= 4 in 30s -> 5/10/15s sleep in dying child thread; protected daemons untouched).
       - Paces rapid exit(0) spin-loops (>= 8 exits in 5s -> 3/6/12s sleep; one-shot helpers untouched).
       - Adds rate-limited every-30s top-6 exit/respawn summary collector
         (vayu_calm27_summary_record + vayu_calm27_summary_maybe_collect).
       - Unifies vayu_calm27_is_protected() with all essential App Store, Camera, Touch ID,
         Hotspot, AirDrop, Cellular, Media, UI, and HakiOS bridge daemons.
       - Expands preboot disable table to 35 verified non-essential iOS 27 loopers (disjoint).
  2. bsd/dev/vayu_proclog.c:
       - Deduplicates vayu_calm_whitelist[] and vayu_calm27_protected(): BOTH vayu_calm27_on_exit()
         AND vayu_calm27_check_spawn() now call the single unified vayu_calm27_is_protected().
       - Passes `is_jetsam` into vayu_calm27_record_exit_status() in VAYU_CALM27_EXIT_PACE mode
         (vayu_calm27=2, strictly opt-in, default 0, ZERO ENOEXEC).
       - Emits rate-limited every-30s top-6 summary line:
           vayu-calm27: top exits comm=N(sig/st/js) ... sleepers=X/32 capped=Y
  3. bsd/sys/vayu_gnss_qmi.h (ABI SAFETY AUDIT -- NO MUTATION):
       - Verifies struct vayu_gnss_xtra_part_req::size remains `uint32_t` with QMI_DATA_LEN
         .elem_size = sizeof(uint16_t) at :1295.
       - IMPORTANT CATCH: bsd/dev/hakios.qmi.c:209,363,506 (`encode_counted` / `decode_counted`)
         UNCONDITIONALLY reads/writes `sizeof(uint32_t)` (4 bytes) in C for EVERY QMI_DATA_LEN
         field (while `.elem_size` is the 1- or 2-byte wire prefix length, matching Linux QMI).
         Changing `uint32_t size;` -> `uint16_t size;` would cause `load(structure + 8, 4)` to
         read `data[0..1]` into the upper 16 bits of `count` and fail every XTRA inject with
         -EINVAL! Therefore this patcher guards and verifies the correct ABI rather than
         introducing that regression.

Usage:
  python3 apply_f43_04_i27_kernel.py --xnu /path/to/vayu-shared [--check]
  python3 apply_f43_04_i27_kernel.py --self-test

SPDX-License-Identifier: MIT
"""

import argparse
import os
import pathlib
import py_compile
import shutil
import sys
import tempfile


def strip_c_comments_and_strings(src: str) -> str:
    """Strip C/C++ comments and string/char literals for exact brace/paren balance verification."""
    out = []
    i = 0
    n = len(src)
    state = "code"
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if state == "code":
            if c == "/" and nxt == "/":
                state = "line_comment"
                i += 2
                continue
            if c == "/" and nxt == "*":
                state = "block_comment"
                i += 2
                continue
            if c == '"':
                state = "string"
                i += 1
                continue
            if c == "'":
                state = "char"
                i += 1
                continue
            out.append(c)
            i += 1
        elif state == "line_comment":
            if c == "\n":
                state = "code"
                out.append("\n")
            i += 1
        elif state == "block_comment":
            if c == "*" and nxt == "/":
                state = "code"
                i += 2
            else:
                if c == "\n":
                    out.append("\n")
                i += 1
        elif state == "string":
            if c == "\\" and i + 1 < n:
                i += 2
            elif c == '"':
                state = "code"
                i += 1
            else:
                i += 1
        elif state == "char":
            if c == "\\" and i + 1 < n:
                i += 2
            elif c == "'":
                state = "code"
                i += 1
            else:
                i += 1
    return "".join(out)


def verify_brace_balance(src: str, label: str) -> None:
    """Verify standalone C/C++ source has zero unbalanced braces or parentheses."""
    clean = strip_c_comments_and_strings(src)
    for op, cl in [("{", "}"), ("(", ")")]:
        diff = clean.count(op) - clean.count(cl)
        if diff != 0:
            raise RuntimeError(
                f"[BRACE BALANCE FAILED] {label}: net {op}/{cl} = {diff}"
            )


def verify_brace_delta(before: str, after: str, label: str) -> None:
    """Ensure every patch hunk preserves exact net brace/paren balance (delta == 0)."""
    b = strip_c_comments_and_strings(before)
    a = strip_c_comments_and_strings(after)
    for op, cl in [("{", "}"), ("(", ")")]:
        db = b.count(op) - b.count(cl)
        da = a.count(op) - a.count(cl)
        if db != da:
            raise RuntimeError(
                f"[BRACE CHECK FAILED] {label}: delta({op}/{cl}) changed from {db} to {da}"
            )


def patch_once(path: pathlib.Path, sentinel: str, old: str, new: str, label: str, dry_run: bool) -> bool:
    text = path.read_text(encoding="utf-8")
    if sentinel in text:
        return False
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"[{label}] expected 1 match in {path}, found {count}")
    updated = text.replace(old, new, 1)
    verify_brace_delta(text, updated, f"{path.name}:{label}")
    if not dry_run:
        tmp = path.with_name(path.name + ".f43_04.tmp")
        tmp.write_text(updated, encoding="utf-8")
        os.replace(tmp, path)
    return True


def install_header(src_header: pathlib.Path, dst_header: pathlib.Path, dry_run: bool) -> bool:
    src_text = src_header.read_text(encoding="utf-8")
    verify_brace_balance(src_text, src_header.name)
    if "VAYU_CALM27_F43_04" not in src_text:
        raise RuntimeError(f"Header {src_header} is missing VAYU_CALM27_F43_04 marker")
    if dst_header.exists():
        old_text = dst_header.read_text(encoding="utf-8")
        if old_text == src_text:
            return False
        verify_brace_delta(old_text, src_text, f"{dst_header.name}:install_f43_04_header")
    if not dry_run:
        dst_header.parent.mkdir(parents=True, exist_ok=True)
        tmp = dst_header.with_name(dst_header.name + ".f43_04.tmp")
        tmp.write_text(src_text, encoding="utf-8")
        os.replace(tmp, dst_header)
    return True


def patch_vayu_proclog(path: pathlib.Path, dry_run: bool) -> int:
    """
    Patch bsd/dev/vayu_proclog.c on top of F42-04:
      1. Remove duplicate vayu_calm_whitelist[] & vayu_calm27_protected(); both
         vayu_calm27_on_exit() and vayu_calm27_check_spawn() call vayu_calm27_is_protected().
      2. Pass is_jetsam (p->p_exit_reason && osr_namespace == OS_REASON_JETSAM) into
         vayu_calm27_record_exit_status() to pace Jetsam SIGKILL loops (>= 4 in 30s -> 5/10/15s)
         and rapid exit(0) spin-loops (>= 8 in 5s -> 3/6/12s).
      3. Emit rate-limited every-30s top-6 exit/respawn summary line:
           vayu-calm27: top exits comm=N(sig/st/js) ... sleepers=X/32 capped=Y
    """
    text = path.read_text(encoding="utf-8")
    if "F43_04_CALM27_EXIT_PACE" in text:
        return 0

    changes = 0

    # Hunk 1: Remove duplicate vayu_calm_whitelist[] array (lines 295-303)
    old_whitelist = (
        "static const char *const vayu_calm_whitelist[] = {\n"
        "\t\"launchd\", \"SpringBoard\", \"backboardd\", \"Preferences\", \"sweetd\",\n"
        "\t\"mediaserverd\", \"audiomxd\", \"bluetoothd\", \"wifid\", \"securityd\",\n"
        "\t\"lsd\", \"installd\", \"MobileSafari\", \"AppStore\", \"Camera\", \"Photos\",\n"
        "\t\"MiRemote\", \"vayu_irsend\", \"sh\", \"bash\", \"zsh\", \"cfprefsd\",\n"
        "\t\"runningboardd\", \"assertiond\", \"usernoted\", \"chronod\", \"WindowServer\",\n"
        "\t\"iconservicesagen\", \"WidgetRenderer_D\", \"mDNSResponder\", \"configd\",\n"
        "\t\"nfcd\", \"sharingd\", \"CommCenter\", \"coreaudiod\", \"biometrickitd\",\n"
        "};\n\n"
    )
    new_whitelist = (
        "/* F43_04_DEDUP_PROTECTED: unified protection list lives in vayu_calm27_is_protected() (vayu_i27_perf_sleep_logic.h) */\n\n"
    )
    changes += int(patch_once(
        path,
        "F43_04_DEDUP_PROTECTED",
        old_whitelist,
        new_whitelist,
        "vayu_proclog.c remove duplicate vayu_calm_whitelist",
        dry_run,
    ))

    # Hunk 2: Remove duplicate vayu_calm27_protected() + upgrade vayu_calm27_on_exit()
    old_on_exit = (
        "static bool\n"
        "vayu_calm27_protected(const char *name)\n"
        "{\n"
        "\tif (name == NULL || name[0] == '\\0') {\n"
        "\t\treturn true;\n"
        "\t}\n"
        "\tfor (size_t i = 0; i < sizeof(vayu_calm_whitelist) / sizeof(vayu_calm_whitelist[0]); i++) {\n"
        "\t\tif (strncmp(name, vayu_calm_whitelist[i], MAXCOMLEN) == 0) {\n"
        "\t\t\treturn true;\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn false;\n"
        "}\n"
        "\n"
        "static void\n"
        "vayu_calm27_on_exit(proc_t p, int rv)\n"
        "{\n"
        "\tuint64_t now_ns = 0;\n"
        "\tint sig, idx = -1, oldest = 0;\n"
        "\tuint64_t oldest_ts = ~0ULL;\n"
        "\n"
        "\tenum vayu_calm27_mode cmode = vayu_calm27_mode_get();  /* F42_04_CALM27_EXIT_PACE */\n"
        "\tif (cmode == VAYU_CALM27_OFF || p == NULL) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (vayu_calm27_protected(p->p_comm) || vayu_calm27_is_protected(p->p_comm)) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (cmode == VAYU_CALM27_EXIT_PACE) {\n"
        "\t\tuint32_t hold_ms = 0, bursts = 0;\n"
        "\t\tenum vayu_calm27_exit_kind ekind = VAYU_CALM27_EXIT_IGNORE;\n"
        "\t\tint ecode = 0;\n"
        "\t\tbool can_sleep = (get_preemption_level() == 0 && !ml_at_interrupt_context());\n"
        "\t\tif (vayu_calm27_classify_wait_status(rv, &ecode) == VAYU_CALM27_EXIT_IGNORE) {\n"
        "\t\t\treturn;\n"
        "\t\t}\n"
        "\t\tabsolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);\n"
        "\t\tlck_mtx_lock(&vayu_calm_mtx);\n"
        "\t\tvayu_calm_f41_tr.active_sleepers = os_atomic_load(&vayu_calm_f41_sleepers, relaxed);\n"
        "\t\thold_ms = vayu_calm27_record_exit_status(&vayu_calm_f41_tr, cmode, p->p_comm, rv,\n"
        "\t\t    now_ns, can_sleep, &bursts, &ekind, &ecode);\n"
        "\t\tif (hold_ms > 0) {\n"
        "\t\t\tos_atomic_inc(&vayu_calm_f41_sleepers, relaxed);\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&vayu_calm_mtx);\n"
        "\t\tif (hold_ms > 0) {\n"
        "\t\t\tprintf(\"vayu-calm27: %s %s %u times in 30s (%s=%d) -> exit-pace %u ms in child (burst %u, sleepers=%u/%u, ZERO ENOEXEC)\\n\",\n"
        "\t\t\t    p->p_comm,\n"
        "\t\t\t    ekind == VAYU_CALM27_EXIT_NONZERO_CODE ? \"exited nonzero\" : \"crashed\",\n"
        "\t\t\t    VAYU_CALM27_THRESHOLD,\n"
        "\t\t\t    ekind == VAYU_CALM27_EXIT_NONZERO_CODE ? \"status\" : \"sig\",\n"
        "\t\t\t    ecode, hold_ms, bursts,\n"
        "\t\t\t    os_atomic_load(&vayu_calm_f41_sleepers, relaxed),\n"
        "\t\t\t    VAYU_CALM27_MAX_SLEEPERS);\n"
        "\t\t\tIOSleep(hold_ms);\n"
        "\t\t\tos_atomic_dec(&vayu_calm_f41_sleepers, relaxed);\n"
        "\t\t}\n"
        "\t\treturn;\n"
        "\t}"
    )

    new_on_exit = (
        "static void\n"
        "vayu_calm27_on_exit(proc_t p, int rv)\n"
        "{\n"
        "\tuint64_t now_ns = 0;\n"
        "\tint sig, idx = -1, oldest = 0;\n"
        "\tuint64_t oldest_ts = ~0ULL;\n"
        "\n"
        "\tenum vayu_calm27_mode cmode = vayu_calm27_mode_get();  /* F43_04_CALM27_EXIT_PACE */\n"
        "\tif (cmode == VAYU_CALM27_OFF || p == NULL) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (cmode == VAYU_CALM27_EXIT_PACE) {\n"
        "\t\tuint32_t hold_ms = 0, bursts = 0;\n"
        "\t\tenum vayu_calm27_exit_kind ekind = VAYU_CALM27_EXIT_IGNORE;\n"
        "\t\tint ecode = 0;\n"
        "\t\tos_reason_t er = p->p_exit_reason;\n"
        "\t\tbool is_jetsam = (er != OS_REASON_NULL && er->osr_namespace == OS_REASON_JETSAM);\n"
        "\t\tbool can_sleep = (get_preemption_level() == 0 && !ml_at_interrupt_context());\n"
        "\t\tbool emit_summary = false;\n"
        "\t\tstruct vayu_calm27_top_slot top6[VAYU_CALM27_TOP_N];\n"
        "\t\tuint32_t top_cnt = 0, sum_sleepers = 0, sum_capped = 0;\n"
        "\n"
        "\t\tbzero(top6, sizeof(top6));\n"
        "\t\tabsolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);\n"
        "\t\tlck_mtx_lock(&vayu_calm_mtx);\n"
        "\t\tvayu_calm_f41_tr.active_sleepers = os_atomic_load(&vayu_calm_f41_sleepers, relaxed);\n"
        "\t\tvayu_calm27_summary_record(&vayu_calm_f41_tr, p->p_comm, rv, is_jetsam, now_ns);\n"
        "\t\temit_summary = vayu_calm27_summary_maybe_collect(&vayu_calm_f41_tr, now_ns,\n"
        "\t\t    top6, &top_cnt, &sum_sleepers, &sum_capped);\n"
        "\t\tif (!vayu_calm27_is_protected(p->p_comm)) {\n"
        "\t\t\thold_ms = vayu_calm27_record_exit_status(&vayu_calm_f41_tr, cmode, p->p_comm, rv,\n"
        "\t\t\t    is_jetsam, now_ns, can_sleep, &bursts, &ekind, &ecode);\n"
        "\t\t\tif (hold_ms > 0) {\n"
        "\t\t\t\tos_atomic_inc(&vayu_calm_f41_sleepers, relaxed);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tlck_mtx_unlock(&vayu_calm_mtx);\n"
        "\n"
        "\t\tif (emit_summary && top_cnt > 0) {\n"
        "\t\t\tchar sbuf[320];\n"
        "\t\t\tsize_t spos = 0;\n"
        "\t\t\tint sn = snprintf(sbuf, sizeof(sbuf), \"vayu-calm27: top exits\");\n"
        "\t\t\tif (sn > 0 && (size_t)sn < sizeof(sbuf)) {\n"
        "\t\t\t\tspos = (size_t)sn;\n"
        "\t\t\t}\n"
        "\t\t\tfor (uint32_t ti = 0; ti < top_cnt && spos + 1 < sizeof(sbuf); ti++) {\n"
        "\t\t\t\tsn = snprintf(sbuf + spos, sizeof(sbuf) - spos, \" %s=%u(%u/%u/%u)\",\n"
        "\t\t\t\t    top6[ti].name, top6[ti].total, top6[ti].sig, top6[ti].st, top6[ti].js);\n"
        "\t\t\t\tif (sn > 0 && spos + (size_t)sn < sizeof(sbuf)) {\n"
        "\t\t\t\t\tspos += (size_t)sn;\n"
        "\t\t\t\t} else {\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\tprintf(\"%s sleepers=%u/%u capped=%u\\n\", sbuf, sum_sleepers,\n"
        "\t\t\t    VAYU_CALM27_MAX_SLEEPERS, sum_capped);\n"
        "\t\t}\n"
        "\t\tif (hold_ms > 0) {\n"
        "\t\t\tconst char *verb = \"crashed\";\n"
        "\t\t\tconst char *tag = \"sig\";\n"
        "\t\t\tuint32_t thr = VAYU_CALM27_THRESHOLD;\n"
        "\t\t\tuint32_t win_s = 30u;\n"
        "\t\t\tif (ekind == VAYU_CALM27_EXIT_NONZERO_CODE) {\n"
        "\t\t\t\tverb = \"exited nonzero\";\n"
        "\t\t\t\ttag = \"status\";\n"
        "\t\t\t} else if (ekind == VAYU_CALM27_EXIT_JETSAM) {\n"
        "\t\t\t\tverb = \"jetsam-killed\";\n"
        "\t\t\t\ttag = \"sig\";\n"
        "\t\t\t} else if (ekind == VAYU_CALM27_EXIT_RAPID_ZERO) {\n"
        "\t\t\t\tverb = \"rapid exit(0)\";\n"
        "\t\t\t\ttag = \"status\";\n"
        "\t\t\t\tthr = VAYU_CALM27_ZERO_THRESHOLD;\n"
        "\t\t\t\twin_s = 5u;\n"
        "\t\t\t}\n"
        "\t\t\tprintf(\"vayu-calm27: %s %s %u times in %us (%s=%d) -> exit-pace %u ms in child (burst %u, sleepers=%u/%u, ZERO ENOEXEC)\\n\",\n"
        "\t\t\t    p->p_comm, verb, thr, win_s, tag, ecode, hold_ms, bursts,\n"
        "\t\t\t    os_atomic_load(&vayu_calm_f41_sleepers, relaxed),\n"
        "\t\t\t    VAYU_CALM27_MAX_SLEEPERS);\n"
        "\t\t\tIOSleep(hold_ms);\n"
        "\t\t\tos_atomic_dec(&vayu_calm_f41_sleepers, relaxed);\n"
        "\t\t}\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (vayu_calm27_is_protected(p->p_comm)) {\n"
        "\t\treturn;\n"
        "\t}"
    )

    changes += int(patch_once(
        path,
        "F43_04_CALM27_EXIT_PACE",
        old_on_exit,
        new_on_exit,
        "vayu_proclog.c Jetsam + rapid exit(0) + top-6 summary + unified protected",
        dry_run,
    ))

    # Hunk 3: Switch vayu_calm27_check_spawn() to unified vayu_calm27_is_protected()
    old_spawn = (
        "\tstrlcpy(comm, base, sizeof(comm));\n"
        "\tif (vayu_calm27_protected(comm)) {\n"
        "\t\treturn 0;\n"
        "\t}"
    )
    new_spawn = (
        "\tstrlcpy(comm, base, sizeof(comm));\n"
        "\tif (vayu_calm27_is_protected(comm)) {  /* F43_04_SPAWN_UNIFIED_PROTECTED */\n"
        "\t\treturn 0;\n"
        "\t}"
    )
    changes += int(patch_once(
        path,
        "F43_04_SPAWN_UNIFIED_PROTECTED",
        old_spawn,
        new_spawn,
        "vayu_proclog.c vayu_calm27_check_spawn unified protected check",
        dry_run,
    ))

    return changes


def audit_vayu_gnss_qmi_abi(xnu: pathlib.Path) -> None:
    """
    Verify bsd/sys/vayu_gnss_qmi.h matches bsd/dev/hakios.qmi.c QMI_DATA_LEN ABI.
    hakios.qmi.c:363 unconditionally loads sizeof(uint32_t) bytes for QMI_DATA_LEN while
    emitting count_size(length) = (elem_size == 1 ? 1 : 2) bytes on the wire.
    Changing `uint32_t size;` to `uint16_t size;` would read data[0..1] into the upper 16 bits
    of count and break every XTRA inject packet with -EINVAL.
    """
    gnss_h = xnu / "bsd" / "sys" / "vayu_gnss_qmi.h"
    if not gnss_h.exists():
        return
    txt = gnss_h.read_text(encoding="utf-8")
    want_field = "\tuint32_t size;                  /* TLV 0x04's length prefix (two bytes on the wire) */"
    want_ei = "{ .data_type = QMI_DATA_LEN, .elem_len = 1, .elem_size = sizeof(uint16_t), .array_type = NO_ARRAY,"
    if want_field not in txt or want_ei not in txt:
        raise RuntimeError(
            f"[vayu_gnss_qmi.h ABI AUDIT FAILED] expected QMI_DATA_LEN uint32_t field + sizeof(uint16_t) wire elem_size in {gnss_h}"
        )


def apply_all(xnu: pathlib.Path, header: pathlib.Path, dry_run: bool) -> int:
    total = 0
    total += int(install_header(header, xnu / "bsd" / "sys" / "vayu_i27_perf_sleep_logic.h", dry_run))
    total += int(patch_vayu_proclog(xnu / "bsd" / "dev" / "vayu_proclog.c", dry_run) > 0)
    audit_vayu_gnss_qmi_abi(xnu)
    return total


def run_self_test() -> int:
    """
    Build a realistic post-F42-04/F42-09 mock vayu-shared XNU tree matching live macbuild,
    run Pass 1 (apply) + Pass 2 (idempotency check) + brace verification + py_compile.
    """
    print("=== apply_f43_04_i27_kernel.py --self-test ===")
    here = pathlib.Path(__file__).resolve().parent
    repo = pathlib.Path("/home/vlad/brawl2")
    f43_header = here / "vayu_i27_perf_sleep_logic.h"
    f42_header = repo / "f42-work" / "f42_04_i27_launchd_cpu" / "vayu_i27_perf_sleep_logic.h"
    f42_patcher = repo / "f42-work" / "f42_04_i27_launchd_cpu" / "apply_f42_04_i27_kernel.py"
    f41_patcher = repo / "f41-work" / "f41_06_i27_60fps_turbo_sleep" / "apply_f41_06_kernel.py"
    base_proclog = repo / "f38-work" / "ctx" / "i27_k" / "vayu_proclog.c"
    calm27_patch = repo / "work" / "gh-export" / "unpacked" / "vayu-f28-export" / "i27-vayu-calm27-f27.patch"

    py_compile.compile(str(pathlib.Path(__file__).resolve()), doraise=True)

    with tempfile.TemporaryDirectory(prefix="f43_04_ktest_") as tmpdir:
        xnu = pathlib.Path(tmpdir) / "vayu-shared"
        (xnu / "bsd" / "sys").mkdir(parents=True)
        (xnu / "bsd" / "dev").mkdir(parents=True)

        # 1. Start from post-F42 header
        shutil.copy2(f42_header, xnu / "bsd" / "sys" / "vayu_i27_perf_sleep_logic.h")

        # 2. Reconstruct exact post-f27 -> post-f41 -> post-f42 bsd/dev/vayu_proclog.c
        proclog_dst = xnu / "bsd" / "dev" / "vayu_proclog.c"
        shutil.copy2(base_proclog, proclog_dst)
        sys.path.insert(0, str(f42_patcher.parent))
        sys.path.insert(0, str(f41_patcher.parent))
        import apply_f42_04_i27_kernel  # type: ignore
        import apply_f41_06_kernel      # type: ignore

        patch_lines = calm27_patch.read_text(encoding="utf-8").splitlines(keepends=True)
        start = next(i for i, l in enumerate(patch_lines) if l.startswith("--- a/bsd/dev/vayu_proclog.c"))
        apply_f42_04_i27_kernel._apply_unified_diff_single(proclog_dst, patch_lines[start:])
        assert apply_f41_06_kernel.patch_vayu_proclog(proclog_dst, False) == 4
        assert apply_f42_04_i27_kernel.patch_vayu_proclog(proclog_dst, False) == 1

        # 3. Fixture for bsd/sys/vayu_gnss_qmi.h matching macbuild
        (xnu / "bsd" / "sys" / "vayu_gnss_qmi.h").write_text(
            "struct vayu_gnss_xtra_part_req {\n"
            "\tuint32_t total;\n"
            "\tuint16_t parts;\n"
            "\tuint16_t part;\n"
            "\tuint32_t size;                  /* TLV 0x04's length prefix (two bytes on the wire) */\n"
            "\tuint8_t  data[1024];\n"
            "\tuint32_t format;\n"
            "};\n"
            "static const struct qmi_elem_info vayu_gnss_xtra_part_req_ei[] = {\n"
            "\t{ .data_type = QMI_DATA_LEN, .elem_len = 1, .elem_size = sizeof(uint16_t), .array_type = NO_ARRAY,\n"
            "\t  .tlv_type = 0x04, .offset = offsetof(struct vayu_gnss_xtra_part_req, size) },\n"
            "};\n",
            encoding="utf-8",
        )

        # Dry-run check before applying
        c_check = apply_all(xnu, f43_header, True)
        assert c_check == 2, f"expected 2 files in --check, got {c_check}"

        # Pass 1: apply
        c1 = apply_all(xnu, f43_header, False)
        assert c1 == 2, f"expected 2 files in Pass 1, got {c1}"
        print(f"  Pass 1: {c1}/2 files updated (all brace-checked) + vayu_gnss_qmi.h ABI audited")

        # Verify standalone brace balance on every patched file
        for rel in [
            "bsd/sys/vayu_i27_perf_sleep_logic.h",
            "bsd/dev/vayu_proclog.c",
        ]:
            verify_brace_balance((xnu / rel).read_text(encoding="utf-8"), rel)

        # Verify key F43-04 invariants exist in patched outputs
        hdr_txt = (xnu / "bsd" / "sys" / "vayu_i27_perf_sleep_logic.h").read_text(encoding="utf-8")
        assert "#define VAYU_CALM27_F43_04" in hdr_txt
        assert "VAYU_CALM27_EXIT_JETSAM" in hdr_txt
        assert "VAYU_CALM27_EXIT_RAPID_ZERO" in hdr_txt
        assert "vayu_calm27_summary_maybe_collect" in hdr_txt

        pl_txt = proclog_dst.read_text(encoding="utf-8")
        assert "F43_04_DEDUP_PROTECTED" in pl_txt
        assert "F43_04_CALM27_EXIT_PACE" in pl_txt
        assert "F43_04_SPAWN_UNIFIED_PROTECTED" in pl_txt
        assert "vayu_calm_whitelist" not in pl_txt
        assert "vayu_calm27_protected(" not in pl_txt
        assert "OS_REASON_JETSAM" in pl_txt
        assert "vayu-calm27: top exits" in pl_txt

        snap = {
            rel: (xnu / rel).read_bytes()
            for rel in [
                "bsd/sys/vayu_i27_perf_sleep_logic.h",
                "bsd/dev/vayu_proclog.c",
                "bsd/sys/vayu_gnss_qmi.h",
            ]
        }

        # Pass 2: idempotency check
        c2 = apply_all(xnu, f43_header, False)
        assert c2 == 0, f"expected 0 changes in Pass 2, got {c2}"
        for rel, before in snap.items():
            assert (xnu / rel).read_bytes() == before, f"non-idempotent diff in {rel}"
        print("  Pass 2: 0/2 files changed (byte-for-byte identical)")
        print("[PASS] apply_f43_04_i27_kernel.py 2-pass idempotency + brace check + py_compile PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Idempotent F43-04 XNU-12377 kernel patcher on top of F42-04/F42-09")
    ap.add_argument("--xnu", type=pathlib.Path, help="Path to vayu-shared XNU tree (post-F42)")
    ap.add_argument("--header", type=pathlib.Path,
                    default=pathlib.Path(__file__).resolve().parent / "vayu_i27_perf_sleep_logic.h",
                    help="Path to F43-04 vayu_i27_perf_sleep_logic.h")
    ap.add_argument("--check", action="store_true", help="Dry-run verification without writing files")
    ap.add_argument("--self-test", action="store_true", help="Run 2-pass idempotency + brace self-test")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    if args.xnu is None:
        ap.error("--xnu is required unless --self-test is set")

    total = apply_all(args.xnu, args.header, args.check)
    mode = "CHECK" if args.check else "APPLY"
    print(f"[F43-04 KERNEL {mode}] total files updated: {total}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

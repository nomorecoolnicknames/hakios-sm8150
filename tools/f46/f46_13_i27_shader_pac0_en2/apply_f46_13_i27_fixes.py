#!/usr/bin/env python3
"""
apply_f46_13_i27_fixes.py -- 2-pass idempotent, brace-checked kernel patcher for
Track F46-13 on `vayu-shared` (XNU-12377 / iOS 27):

  1. R46-05 P0-2 (`vayu_usbnet_ecm.c`): opt-in `vayu_en2_isolate=1` (default 0) skips
     default route 0.0.0.0/0 via 10.11.0.1 while keeping 10.11.0.0/24 local.
  2. R46-02 P0-5 (`vayu_pas.c`, `vayu_ipa.c`, `vayu_ipa_qmi.c`): opt-in `vayu_ipa_fw_f46=1`
     (default 0) adds `/private/var/hakios/fw` & `/private/bootstrap/share/fw` + `fw_part`
     probe + bounded wait (`vayu_ipa_fw_wait_ms`, default 5000 ms) + 15000 ms QMI S1 SMP2P wait.
  3. R46-02 P1-6 (`vayu_venus.c` `say()` ONLY -- strictly orthogonal to F46-08 SESSION_OPEN):
     opt-in `vayu_venus_log_dedup=1` (default 0) avoids duplicate `loader_log_putc` + `printf`
     serial log doubling on TCP 5140 (and uses atomic `loader_log_line()` when `g_leaving`).

Usage:
  python3 apply_f46_13_i27_fixes.py --vayu-shared ~/hakios-build/vayu-shared --check
  python3 apply_f46_13_i27_fixes.py --vayu-shared /tmp/vayu_copy --apply
  python3 apply_f46_13_i27_fixes.py --self-test
"""
import argparse
import os
import shutil
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
LOGIC_HEADER = os.path.join(SCRIPT_DIR, "vayu_i27_f46_13_logic.h")


def check_brace_balance(src: str, label: str) -> None:
    """Verify balanced {} outside C comments, strings, and char literals."""
    depth = 0
    i = 0
    n = len(src)
    in_line = False
    in_block = False
    in_str = False
    in_chr = False
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if in_line:
            if c == "\n":
                in_line = False
            i += 1
            continue
        if in_block:
            if c == "*" and nxt == "/":
                in_block = False
                i += 2
                continue
            i += 1
            continue
        if in_str:
            if c == "\\":
                i += 2
                continue
            if c == '"':
                in_str = False
            i += 1
            continue
        if in_chr:
            if c == "\\":
                i += 2
                continue
            if c == "'":
                in_chr = False
            i += 1
            continue
        if c == "/" and nxt == "/":
            in_line = True
            i += 2
            continue
        if c == "/" and nxt == "*":
            in_block = True
            i += 2
            continue
        if c == '"':
            in_str = True
            i += 1
            continue
        if c == "'":
            in_chr = True
            i += 1
            continue
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth < 0:
                raise RuntimeError(f"{label}: negative brace depth at byte {i}")
        i += 1
    if depth != 0:
        raise RuntimeError(f"{label}: unbalanced braces (final depth={depth})")


class Hunk:
    def __init__(self, rel_path: str, tag: str, anchor: str, replacement: str):
        self.rel_path = rel_path
        self.tag = tag
        self.anchor = anchor
        self.replacement = replacement


HUNKS = [
    # ------------------------------------------------------------------
    # 1. bsd/dev/vayu_usbnet_ecm.c -- R46-05 P0-2 vayu_en2_isolate=1
    # ------------------------------------------------------------------
    Hunk(
        "bsd/dev/vayu_usbnet_ecm.c",
        "F46_13_EN2_HDR_INC",
        "#include <sys/vayu_loader.h>\n",
        "#include <sys/vayu_loader.h>\n"
        "#include <sys/vayu_i27_f46_13_logic.h> /* F46_13_EN2_HDR_INC */\n",
    ),
    Hunk(
        "bsd/dev/vayu_usbnet_ecm.c",
        "F46_13_EN2_ROUTE_GUARD",
        """\t/* the default route through the host (10.11.0.1: the same /24, host part 1) */
\t{
\t\tstruct sockaddr_in dst = { .sin_len = sizeof(dst), .sin_family = AF_INET };
\t\tstruct sockaddr_in mask = { .sin_len = sizeof(mask), .sin_family = AF_INET };
\t\tstruct sockaddr_in gateway = { .sin_len = sizeof(gateway), .sin_family = AF_INET };

\t\tgateway.sin_addr.s_addr = htonl((ip & 0xffffff00) | 1);
\t\terror = rtrequest(RTM_ADD, (struct sockaddr *)&dst, (struct sockaddr *)&gateway, (struct sockaddr *)&mask,
\t\t    RTF_UP | RTF_GATEWAY | RTF_STATIC, NULL);
\t\tprintf("vayu-usbnet: default route via %u.%u.%u.1: %d\\n", (ip >> 24) & 0xff, (ip >> 16) & 0xff,
\t\t    (ip >> 8) & 0xff, error);
\t}""",
        """\t/* F46_13_EN2_ROUTE_GUARD: opt-in vayu_en2_isolate=1 skips default route via 10.11.0.1 (default 0 -> legacy) */
\t{
\t\tuint32_t en2_iso = 0;

\t\t(void)PE_parse_boot_argn("vayu_en2_isolate", &en2_iso, sizeof(en2_iso));
\t\tif (vayu_f46_13_en2_should_add_default_route(en2_iso)) {
\t\t\tstruct sockaddr_in dst = { .sin_len = sizeof(dst), .sin_family = AF_INET };
\t\t\tstruct sockaddr_in mask = { .sin_len = sizeof(mask), .sin_family = AF_INET };
\t\t\tstruct sockaddr_in gateway = { .sin_len = sizeof(gateway), .sin_family = AF_INET };

\t\t\tgateway.sin_addr.s_addr = htonl((ip & 0xffffff00) | 1);
\t\t\terror = rtrequest(RTM_ADD, (struct sockaddr *)&dst, (struct sockaddr *)&gateway, (struct sockaddr *)&mask,
\t\t\t    RTF_UP | RTF_GATEWAY | RTF_STATIC, NULL);
\t\t\tprintf("vayu-usbnet: default route via %u.%u.%u.1: %d\\n", (ip >> 24) & 0xff, (ip >> 16) & 0xff,
\t\t\t    (ip >> 8) & 0xff, error);
\t\t} else {
\t\t\tprintf("vayu-usbnet: vayu_en2_isolate=1: no default route via en2 (10.11.0.0/24 stays local)\\n");
\t\t}
\t}""",
    ),
    # ------------------------------------------------------------------
    # 2. bsd/dev/vayu_pas.c -- R46-02 P0-5 extended firmware lookup dirs
    # ------------------------------------------------------------------
    Hunk(
        "bsd/dev/vayu_pas.c",
        "F46_13_IPA_PAS_INC",
        "#include <sys/vayu_fw_part.h>\n",
        "#include <sys/vayu_fw_part.h>\n"
        "#include <sys/vayu_i27_f46_13_logic.h> /* F46_13_IPA_PAS_INC */\n",
    ),
    Hunk(
        "bsd/dev/vayu_pas.c",
        "F46_13_IPA_PAS_DIRS",
        """static const uint8_t *
root_file(const struct vayu_rproc *rp, const char *name, uint64_t *size)
{
\tstatic const char *const dirs[] = { "/fw", "/private/bootstrap/fw", "/redwood/fw" };
\tchar path[128];
\tvfs_context_t context = vfs_context_kernel();
\tvnode_t vnode = NULLVP;
\tstruct vnode_attr attributes;
\tuint8_t *data;
\tint left = 0, error;

\tif (rootvnode == NULLVP) {
\t\treturn NULL;
\t}
\tfor (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
\t\tsnprintf(path, sizeof(path), "%s/%s", dirs[i], name);
\t\tif (vnode_lookup(path, 0, &vnode, context) == 0) {
\t\t\tbreak;
\t\t}
\t\tvnode = NULLVP;
\t}""",
        """static const uint8_t *
root_file(const struct vayu_rproc *rp, const char *name, uint64_t *size)
{
\t/* F46_13_IPA_PAS_DIRS: opt-in vayu_ipa_fw_f46=1 extends lookup to /private/var/hakios/fw & /private/bootstrap/share/fw */
\tchar path[128];
\tvfs_context_t context = vfs_context_kernel();
\tvnode_t vnode = NULLVP;
\tstruct vnode_attr attributes;
\tuint8_t *data;
\tuint32_t f46_fw = 0, ndirs;
\tint left = 0, error;

\tif (rootvnode == NULLVP) {
\t\treturn NULL;
\t}
\t(void)PE_parse_boot_argn("vayu_ipa_fw_f46", &f46_fw, sizeof(f46_fw));
\tndirs = vayu_f46_13_ipa_fw_dir_count(f46_fw != 0);
\tfor (uint32_t i = 0; i < ndirs; i++) {
\t\tconst char *dir = vayu_f46_13_ipa_fw_dir_at(i, f46_fw != 0);
\t\tif (dir == NULL) {
\t\t\tbreak;
\t\t}
\t\tsnprintf(path, sizeof(path), "%s/%s", dir, name);
\t\tif (vnode_lookup(path, 0, &vnode, context) == 0) {
\t\t\tbreak;
\t\t}
\t\tvnode = NULLVP;
\t}""",
    ),
    # ------------------------------------------------------------------
    # 3. bsd/dev/vayu_ipa.c -- R46-02 P0-5 firmware probe + bounded wait
    # ------------------------------------------------------------------
    Hunk(
        "bsd/dev/vayu_ipa.c",
        "F46_13_IPA_FW_INC",
        "#include <sys/vayu_pas.h>\n",
        "#include <sys/vayu_pas.h>\n"
        "#include <sys/vayu_fw_part.h>\n"
        "#include <sys/vayu_i27_f46_13_logic.h> /* F46_13_IPA_FW_INC */\n",
    ),
    Hunk(
        "bsd/dev/vayu_ipa.c",
        "F46_13_IPA_FW_PROBE",
        """static bool
ipa_fw_probe(const char *name, char *found, size_t found_size)
{
\tstatic const char *const dirs[] = { "/fw", "/private/bootstrap/fw", "/redwood/fw" };
\tchar path[96];
\tvfs_context_t context = vfs_context_kernel();
\tvnode_t vnode = NULLVP;

\tif (rootvnode == NULLVP) {
\t\treturn false;
\t}
\tfor (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
\t\tsnprintf(path, sizeof(path), "%s/%s", dirs[i], name);
\t\tif (vnode_lookup(path, 0, &vnode, context) == 0) {
\t\t\tvnode_put(vnode);
\t\t\tif (found != NULL && found_size != 0) {
\t\t\t\tstrlcpy(found, path, found_size);
\t\t\t}
\t\t\treturn true;
\t\t}
\t}
\treturn false;
}""",
        """static bool
ipa_fw_probe(const char *name, char *found, size_t found_size)
{
\t/* F46_13_IPA_FW_PROBE: opt-in vayu_ipa_fw_f46=1 adds extended dirs + fw_part probe (default 0 -> legacy) */
\tchar path[96];
\tvfs_context_t context = vfs_context_kernel();
\tvnode_t vnode = NULLVP;
\tuint32_t f46_fw = 0, ndirs;

\t(void)PE_parse_boot_argn("vayu_ipa_fw_f46", &f46_fw, sizeof(f46_fw));
\tndirs = vayu_f46_13_ipa_fw_dir_count(f46_fw != 0);
\tif (rootvnode != NULLVP) {
\t\tfor (uint32_t i = 0; i < ndirs; i++) {
\t\t\tconst char *dir = vayu_f46_13_ipa_fw_dir_at(i, f46_fw != 0);
\t\t\tif (dir == NULL) {
\t\t\t\tbreak;
\t\t\t}
\t\t\tsnprintf(path, sizeof(path), "%s/%s", dir, name);
\t\t\tif (vnode_lookup(path, 0, &vnode, context) == 0) {
\t\t\t\tvnode_put(vnode);
\t\t\t\tif (found != NULL && found_size != 0) {
\t\t\t\t\tstrlcpy(found, path, found_size);
\t\t\t\t}
\t\t\t\treturn true;
\t\t\t}
\t\t}
\t}
\tif (f46_fw != 0 && vayu_fw_part_on()) {
\t\tuint64_t fw_sz = 0;
\t\tuint8_t *fw_buf = vayu_fw_part_file(name, &fw_sz);
\t\tif (fw_buf != NULL) {
\t\t\tkfree_data(fw_buf, (vm_size_t)fw_sz);
\t\t\tif (found != NULL && found_size != 0) {
\t\t\t\tsnprintf(found, found_size, "fw_part:%s", name);
\t\t\t}
\t\t\treturn true;
\t\t}
\t}
\treturn false;
}""",
    ),
    Hunk(
        "bsd/dev/vayu_ipa.c",
        "F46_13_IPA_FW_WAIT",
        """\t{
\t\tchar fw_path[96] = { 0 };

\t\tif (ipa_fw_probe("ipa_fws.mdt", fw_path, sizeof(fw_path))) {
\t\t\tif (strncmp(fw_path, "/fw/", 4) == 0) {
\t\t\t\tsay("vayu-ipa: firmware probe: ipa_fws.mdt found at %s\\n", fw_path);
\t\t\t} else {
\t\t\t\tsay("vayu-ipa: firmware probe: ipa_fws.mdt found at %s (fallback dir; vayu_pas_load "
\t\t\t\t    "checks /fw unless multi-dir lookup is enabled)\\n", fw_path);
\t\t\t}
\t\t} else {
\t\t\tsay("vayu-ipa: firmware probe: ipa_fws.mdt not found in /fw, /private/bootstrap/fw, or /redwood/fw\\n");
\t\t}
\t}""",
        """\t{
\t\t/* F46_13_IPA_FW_WAIT: opt-in vayu_ipa_fw_f46=1 waits up to vayu_ipa_fw_wait_ms (default 5000 ms) for staging */
\t\tchar fw_path[96] = { 0 };
\t\tuint32_t f46_fw = 0, wait_arg = 0, wait_budget = 0, waited_ms = 0;
\t\tbool has_wait_arg = false, fw_found = false;

\t\t(void)PE_parse_boot_argn("vayu_ipa_fw_f46", &f46_fw, sizeof(f46_fw));
\t\thas_wait_arg = PE_parse_boot_argn("vayu_ipa_fw_wait_ms", &wait_arg, sizeof(wait_arg));
\t\twait_budget = vayu_f46_13_ipa_fw_wait_ms(f46_fw != 0, has_wait_arg, wait_arg);
\t\tfw_found = ipa_fw_probe("ipa_fws.mdt", fw_path, sizeof(fw_path));
\t\twhile (!fw_found && waited_ms < wait_budget) {
\t\t\tdelay_for_interval(VAYU_F46_13_IPA_FW_POLL_MS, NSEC_PER_MSEC);
\t\t\twaited_ms += VAYU_F46_13_IPA_FW_POLL_MS;
\t\t\tfw_found = ipa_fw_probe("ipa_fws.mdt", fw_path, sizeof(fw_path));
\t\t}
\t\tif (fw_found) {
\t\t\tif (strncmp(fw_path, "/fw/", 4) == 0 || f46_fw != 0) {
\t\t\t\tsay("vayu-ipa: firmware probe: ipa_fws.mdt found at %s (waited %u ms)\\n", fw_path, waited_ms);
\t\t\t} else {
\t\t\t\tsay("vayu-ipa: firmware probe: ipa_fws.mdt found at %s (fallback dir; vayu_pas_load "
\t\t\t\t    "checks /fw unless multi-dir lookup is enabled)\\n", fw_path);
\t\t\t}
\t\t} else if (f46_fw != 0) {
\t\t\tsay("vayu-ipa: firmware probe: ipa_fws.mdt not found after %u ms (dirs: /fw, /private/bootstrap/fw, "
\t\t\t    "/redwood/fw, /private/var/hakios/fw, /private/bootstrap/share/fw, fw_part)\\n", waited_ms);
\t\t} else {
\t\t\tsay("vayu-ipa: firmware probe: ipa_fws.mdt not found in /fw, /private/bootstrap/fw, or /redwood/fw\\n");
\t\t}
\t}""",
    ),
    # ------------------------------------------------------------------
    # 4. bsd/dev/vayu_ipa_qmi.c -- R46-02 P0-5 S1 SMP2P wait budget
    # ------------------------------------------------------------------
    Hunk(
        "bsd/dev/vayu_ipa_qmi.c",
        "F46_13_IPA_QMI_INC",
        "#include <sys/vayu_pas.h>\n",
        "#include <sys/vayu_pas.h>\n"
        "#include <sys/vayu_i27_f46_13_logic.h> /* F46_13_IPA_QMI_INC */\n",
    ),
    Hunk(
        "bsd/dev/vayu_ipa_qmi.c",
        "F46_13_IPA_QMI_SMP2P_WAIT",
        """\tuint64_t waited = 0;

\tfor (;;) {
\t\tvayu_ipa_smp2p_read(&ours_found, &ours, &theirs_found, &theirs);
\t\tif ((ours_found && (mainline || (ours & 3) == 3)) || ipa_stop || waited >= 5000) break;
\t\tdelay_for_interval(100, NSEC_PER_MSEC);
\t\twaited += 100;
\t}""",
        """\t/* F46_13_IPA_QMI_SMP2P_WAIT: opt-in vayu_ipa_fw_f46=1 raises S1 SMP2P wait 5000 -> 15000 ms (default 0 -> 5000 ms) */
\tuint32_t f46_fw = 0;
\tuint64_t waited = 0, limit_ms;

\t(void)PE_parse_boot_argn("vayu_ipa_fw_f46", &f46_fw, sizeof(f46_fw));
\tlimit_ms = vayu_f46_13_ipa_qmi_smp2p_wait_ms(f46_fw != 0);
\tfor (;;) {
\t\tvayu_ipa_smp2p_read(&ours_found, &ours, &theirs_found, &theirs);
\t\tif ((ours_found && (mainline || (ours & 3) == 3)) || ipa_stop || waited >= limit_ms) break;
\t\tdelay_for_interval(100, NSEC_PER_MSEC);
\t\twaited += 100;
\t}""",
    ),
    # ------------------------------------------------------------------
    # 5. bsd/dev/vayu_venus.c -- R46-02 P1-6 say() log dedup ONLY
    #    (strictly orthogonal to F46-08 SESSION_OPEN / HFI!)
    # ------------------------------------------------------------------
    Hunk(
        "bsd/dev/vayu_venus.c",
        "F46_13_VENUS_SAY_INC",
        "#include <sys/vayu_loader.h>            /* loader_log_putc(), loader_log_line(), loader_quiesce_register() */\n",
        "#include <sys/vayu_loader.h>            /* loader_log_putc(), loader_log_line(), loader_quiesce_register() */\n"
        "#include <sys/vayu_i27_f46_13_logic.h>  /* F46_13_VENUS_SAY_INC */\n",
    ),
    Hunk(
        "bsd/dev/vayu_venus.c",
        "F46_13_VENUS_SAY_DEDUP",
        """static int
say(const char *format, ...)
{
\tchar line[400];
\tva_list list;
\tint length;

\tva_start(list, format);
\tlength = vsnprintf(line, sizeof(line), format, list);
\tva_end(list);
\tfor (const char *c = line; *c != 0; c++) {
\t\tloader_log_putc(*c);
\t}
\tif (!g_leaving) {
\t\tprintf("%s", line);
\t}
\treturn length;
}""",
        """/* F46_13_VENUS_SAY_DEDUP: opt-in vayu_venus_log_dedup=1 avoids doubling every line in loader_log via printf->sweet_log_append */
static int g_venus_log_dedup = -1;

static bool
vayu_venus_log_dedup_on(void)
{
\tif (g_venus_log_dedup < 0) {
\t\tuint32_t v = 0;
\t\tg_venus_log_dedup = (PE_parse_boot_argn("vayu_venus_log_dedup", &v, sizeof(v)) && v != 0) ? 1 : 0;
\t}
\treturn g_venus_log_dedup != 0;
}

static int
say(const char *format, ...)
{
\tchar line[400];
\tva_list list;
\tint length;
\tenum vayu_f46_13_venus_log_sink sink;

\tva_start(list, format);
\tlength = vsnprintf(line, sizeof(line), format, list);
\tva_end(list);
\tsink = vayu_f46_13_venus_log_sink_pick(g_leaving, vayu_venus_log_dedup_on());
\tif (sink == VAYU_VENUS_LOG_LOADER_ONLY) {
\t\tloader_log_line(line);
\t} else if (sink == VAYU_VENUS_LOG_PRINTF_ONLY) {
\t\tprintf("%s", line);
\t} else {
\t\tfor (const char *c = line; *c != 0; c++) {
\t\t\tloader_log_putc(*c);
\t\t}
\t\tprintf("%s", line);
\t}
\treturn length;
}""",
    ),
]


def run_patcher(tree: str, apply: bool) -> int:
    hdr_dst = os.path.join(tree, "bsd/sys/vayu_i27_f46_13_logic.h")
    if not os.path.isfile(LOGIC_HEADER):
        print(f"ERROR: missing logic header: {LOGIC_HEADER}", file=sys.stderr)
        return 2

    with open(LOGIC_HEADER, "r", encoding="utf-8") as fh:
        hdr_src = fh.read()
    check_brace_balance(hdr_src, "vayu_i27_f46_13_logic.h")

    if apply:
        os.makedirs(os.path.dirname(hdr_dst), exist_ok=True)
        if not os.path.isfile(hdr_dst) or open(hdr_dst, "r", encoding="utf-8").read() != hdr_src:
            with open(hdr_dst, "w", encoding="utf-8") as fh:
                fh.write(hdr_src)
            print(f"[APPLY] installed {hdr_dst}")
        else:
            print(f"[IDEMP] {hdr_dst} already up to date")
    else:
        state = "ALREADY_INSTALLED" if os.path.isfile(hdr_dst) else "WOULD_INSTALL"
        print(f"[CHECK] {hdr_dst}: {state}")

    files = {}
    for h in HUNKS:
        full = os.path.join(tree, h.rel_path)
        if not os.path.isfile(full):
            print(f"ERROR: target file missing: {full}", file=sys.stderr)
            return 1
        if h.rel_path not in files:
            with open(full, "r", encoding="utf-8") as fh:
                files[h.rel_path] = fh.read()

    changed_files = set()
    for h in HUNKS:
        src = files[h.rel_path]
        if h.tag in src:
            print(f"[IDEMP] {h.rel_path}: {h.tag} already applied")
            continue
        cnt = src.count(h.anchor)
        if cnt != 1:
            print(f"ERROR: {h.rel_path}: {h.tag} anchor matched {cnt} times (expected 1)", file=sys.stderr)
            return 1
        updated = src.replace(h.anchor, h.replacement, 1)
        check_brace_balance(updated, f"{h.rel_path} after {h.tag}")
        files[h.rel_path] = updated
        changed_files.add(h.rel_path)
        mode = "APPLY" if apply else "CHECK"
        print(f"[{mode}] {h.rel_path}: {h.tag} OK (anchor=1, braces=OK)")

    if apply:
        for rel in sorted(changed_files):
            full = os.path.join(tree, rel)
            with open(full, "w", encoding="utf-8") as fh:
                fh.write(files[rel])
        print(f"[DONE] Applied {len(changed_files)} modified file(s) in {tree}")
    else:
        print(f"[DONE] Read-only check passed for all {len(HUNKS)} hunks across {len(files)} files (0 mutations)")
    return 0


def run_self_test() -> int:
    with tempfile.TemporaryDirectory(prefix="f46_13_selftest_") as td:
        os.makedirs(os.path.join(td, "bsd/dev"), exist_ok=True)
        os.makedirs(os.path.join(td, "bsd/sys"), exist_ok=True)

        # Build synthetic minimal files containing each exact anchor inside balanced functions
        fixtures = {
            "bsd/dev/vayu_usbnet_ecm.c": (
                "#include <sys/vayu_loader.h>\n"
                "static void f(uint32_t ip) {\n"
                + HUNKS[1].anchor
                + "\n}\n"
            ),
            "bsd/dev/vayu_pas.c": (
                "#include <sys/vayu_fw_part.h>\n"
                + HUNKS[3].anchor
                + "\n\treturn NULL;\n}\n"
            ),
            "bsd/dev/vayu_ipa.c": (
                "#include <sys/vayu_pas.h>\n"
                + HUNKS[5].anchor
                + "\nstatic void ipa_prepare_once(void) {\n"
                + HUNKS[6].anchor
                + "\n}\n"
            ),
            "bsd/dev/vayu_ipa_qmi.c": (
                "#include <sys/vayu_pas.h>\n"
                "static void stage_smp2p(void) {\n"
                + HUNKS[8].anchor
                + "\n}\n"
            ),
            "bsd/dev/vayu_venus.c": (
                "#include <sys/vayu_loader.h>            /* loader_log_putc(), loader_log_line(), loader_quiesce_register() */\n"
                + HUNKS[10].anchor
                + "\n"
            ),
        }
        for rel, content in fixtures.items():
            with open(os.path.join(td, rel), "w", encoding="utf-8") as fh:
                fh.write(content)

        # Verify no hunk tag is a substring of any other hunk tag
        for i, h1 in enumerate(HUNKS):
            for j, h2 in enumerate(HUNKS):
                if i != j and h1.tag in h2.tag:
                    raise RuntimeError(f"Tag collision: {h1.tag!r} in {h2.tag!r}")

        # Pass 0: read-only check
        assert run_patcher(td, apply=False) == 0
        # Pass 1: apply
        assert run_patcher(td, apply=True) == 0
        snap1 = {rel: open(os.path.join(td, rel), "r", encoding="utf-8").read() for rel in fixtures}
        for h in HUNKS:
            assert h.tag in snap1[h.rel_path], f"Pass 1 missed tag {h.tag} in {h.rel_path}"
        # Pass 2: 2-pass idempotency
        assert run_patcher(td, apply=True) == 0
        snap2 = {rel: open(os.path.join(td, rel), "r", encoding="utf-8").read() for rel in fixtures}
        assert snap1 == snap2, "2-pass idempotency FAILED!"
        for rel, txt in snap2.items():
            check_brace_balance(txt, rel)
    print("[SELF-TEST PASS] 2-pass idempotency + brace balance verified across all 5 files / 11 hunks")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Track F46-13 vayu-shared opt-in kernel patcher")
    ap.add_argument("--vayu-shared", help="Path to vayu-shared XNU tree")
    ap.add_argument("--check", action="store_true", help="Read-only anchor & brace check (zero mutations)")
    ap.add_argument("--apply", action="store_true", help="Apply patches idempotently")
    ap.add_argument("--self-test", action="store_true", help="Run synthetic 2-pass idempotency self-test")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()
    if not args.vayu_shared:
        ap.error("--vayu-shared is required unless --self-test is passed")
    if args.apply and args.check:
        ap.error("choose either --check or --apply")
    if not args.apply and not args.check:
        args.check = True
    return run_patcher(os.path.abspath(args.vayu_shared), apply=args.apply)


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""
apply_f44_07_mac_net_sweetd.py -- Brace-checked, 2-pass idempotent patcher for Round F44-07:
  1. Kernel `mac-f12/tree/bsd/dev/vayu_wifi_awdl.c` (+ `bsd/sys/vayu_mac13_net_sweetd_f44_logic.h`):
     - Fixes discarded return value of `HakiosWLANAWDLStart("awdl0", awdl.mac)` at line 897,
       records `awdl.hb.iokit_published`, and logs clear `iokit=ok|FAILED` status.
     - Adds opt-in periodic AWDL PSF/MIF presence heartbeat `thread_call` timer strictly gated
       behind `vayu_mac_airdrop=1` (default 0 = off), with generation-counter race protection,
       bounded exponential backoff on WMI TX errors, and clean quiesce/cancel on interface down,
       delete, reset, or radio stop (`vayu_awdl_stop`).
     - Fixes `awdl.ops` tear-down synchronization with `awdl_mgmt_lock` in `vayu_awdl_stop()` /
       `vayu_awdl_set_scan_ops()`.
  2. Userland `f10-mac/ul/userland/src/macos_root.h`:
     - Adds opt-in `sweetd` (`sweetd=1`) and `wifi-up` (`macos_wifi_native=1`) LaunchDaemons
       overlays to `macos_subsystem_jobs()` (both `optional=1`, zero mounts when off).
     - Adds `in_image("/redwood/share/macos-jobs/...")` lookup fallback so overlays staged in
       `resident` (`md0`) `/redwood/share/macos-jobs/` work without modifying `sda35`.
  3. Userland `f10-mac/ul/userland/build-macos.sh`:
     - Builds macOS 13.4 `arm64` `obj-macos/sweetd` and `obj-macos/vayu-wifi-up`, verifies
       `LC_BUILD_VERSION` (`platform macos`, `minos 13.4`) and `LC_CODE_SIGNATURE`.
     - Stages `/redwood/bin/{sweetd,vayu-wifi-up}`, `/Library/HakiOS/bin/vayu-wifi-up`, and
       `macos-jobs/{sweetd,wifi,wifi-up}/LaunchDaemons/*.plist` with `plistlib` validation.

Usage:
  python3 apply_f44_07_mac_net_sweetd.py --kernel-tree /path/to/mac-f12/tree [--check]
  python3 apply_f44_07_mac_net_sweetd.py --userland-tree /path/to/f10-mac/ul/userland [--check]
  python3 apply_f44_07_mac_net_sweetd.py --awdl-file /path/to/vayu_wifi_awdl.c [--check]
"""

import argparse
import pathlib
import shutil
import sys

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
MARKER = "/* F44_07_MAC13_NET_SWEETD */"
SH_MARKER = "# F44_07_MAC13_NET_SWEETD"


def strip_c_comments_and_strings(src: str) -> str:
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


def verify_brace_delta(before: str, after: str, label: str) -> None:
    b = strip_c_comments_and_strings(before)
    a = strip_c_comments_and_strings(after)
    for op, cl in [("{", "}"), ("(", ")")]:
        db = b.count(op) - b.count(cl)
        da = a.count(op) - a.count(cl)
        if db != da:
            raise RuntimeError(
                f"[BRACE CHECK FAILED] {label}: delta({op}/{cl}) changed from {db} to {da}"
            )


def replace_once(src: str, target: str, replacement: str, label: str) -> str:
    cnt = src.count(target)
    if cnt != 1:
        raise RuntimeError(f"[ANCHOR ERROR] {label}: expected 1 match, found {cnt}")
    return src.replace(target, replacement, 1)


# ============================================================================
# 1. Patch mac-f12/tree/bsd/dev/vayu_wifi_awdl.c
# ============================================================================

AWDL_INC_TARGET = """#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/kalloc.h>"""

AWDL_INC_REPL = """#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/kalloc.h>
#include <kern/thread_call.h>
#include <sys/vayu_mac13_net_sweetd_f44_logic.h> /* F44_07_MAC13_NET_SWEETD */"""

AWDL_STRUCT_TARGET = """\tconst struct vayu_scan_ops *ops;
\tint (*log)(const char *fmt, ...) __printflike(1, 2);
\tstruct awdl_peer peers[VAYU_AWDL_MAX_PEERS];"""

AWDL_STRUCT_REPL = """\tconst struct vayu_scan_ops *ops;
\tbool     ops_ready;
\tbool     airdrop_hb_enabled;
\tthread_call_t hb_call;
\tvayu_awdl_hb_state_t hb;
\tint (*log)(const char *fmt, ...) __printflike(1, 2);
\tstruct awdl_peer peers[VAYU_AWDL_MAX_PEERS];"""

AWDL_FWD_TARGET = """static uint64_t
awdl_now_ms(void)"""

AWDL_FWD_REPL = """static void awdl_hb_start(void);
static void awdl_hb_stop(void);

static uint64_t
awdl_now_ms(void)"""

AWDL_ENABLED_TARGET = """\t\tif (PE_parse_boot_argn("vayu_wifi_awdl", &v, sizeof(v))) {
\t\t\ten = (v != 0) ? (int)v : 0;
\t\t}
\t\tawdl.boot_checked = en;"""

AWDL_ENABLED_REPL = """\t\tif (PE_parse_boot_argn("vayu_wifi_awdl", &v, sizeof(v))) {
\t\t\ten = (v != 0) ? (int)v : 0;
\t\t}
\t\tawdl.airdrop_hb_enabled = (ad != 0 && en != 0);
\t\tawdl.boot_checked = en;"""

AWDL_RESET_TARGET = """void
vayu_awdl_reset(int (*log)(const char *fmt, ...))
{
\tlck_mtx_lock(&awdl_lock);
\tawdl.log = log;
\tawdl.on = vayu_awdl_enabled();
\tawdl.up = false;"""

AWDL_RESET_REPL = """void
vayu_awdl_reset(int (*log)(const char *fmt, ...))
{
\tawdl_hb_stop();
\tlck_mtx_lock(&awdl_lock);
\tawdl.log = log;
\tawdl.on = vayu_awdl_enabled();
\tvayu_awdl_hb_init(&awdl.hb, awdl.airdrop_hb_enabled, VAYU_AWDL_HB_DEFAULT_PERIOD_MS);
\tawdl.up = false;"""

AWDL_IOCTL_TARGET = """static errno_t
awdl_ifnet_ioctl(ifnet_t ifp, unsigned long cmd, void *data)
{
\tswitch (cmd) {
\tcase SIOCSIFADDR:
\tcase SIOCSIFFLAGS:
\t\tif ((ifnet_flags(ifp) & IFF_UP) != 0) {
\t\t\tifnet_set_flags(ifp, IFF_RUNNING, IFF_RUNNING);
\t\t\tawdl.up = true;
\t\t} else {
\t\t\tifnet_set_flags(ifp, 0, IFF_RUNNING);
\t\t\tawdl.up = false;
\t\t}
\t\treturn 0;"""

AWDL_IOCTL_REPL = """/* Opt-in periodic AWDL PSF/MIF presence heartbeat timer (vayu_mac_airdrop=1). */
static void
awdl_hb_cb(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
\tuint8_t frame[320];
\tuint32_t flen = 0, gen = 0, next_ms = VAYU_AWDL_HB_DEFAULT_PERIOD_MS;
\tuint16_t freq = 2437;
\tuint64_t now = awdl_now_ms();
\tbool did_tx = false, tx_ok = false, rearm = false, log_trans = false;
\tvayu_awdl_hb_action_t act;
\tuint8_t subtype = AWDL_SUBTYPE_PSF;
\tthread_call_t tc = NULL;

\tlck_mtx_lock(&awdl_lock);
\tawdl_run_election_locked(now);
\tact = vayu_awdl_hb_decide(&awdl.hb, awdl.on, awdl.up, awdl.attached,
\t    awdl.ops_ready, awdl.sync_enabled, awdl.is_master, now,
\t    &awdl.last_psf_ms, &awdl.tick_count, &gen);
\tfreq = awdl.freq;
\tlck_mtx_unlock(&awdl_lock);

\tif (act == VAYU_AWDL_HB_ACT_STOP) {
\t\treturn;
\t}
\tif (act == VAYU_AWDL_HB_ACT_TX_PSF || act == VAYU_AWDL_HB_ACT_TX_MIF) {
\t\tsubtype = (act == VAYU_AWDL_HB_ACT_TX_MIF) ? AWDL_SUBTYPE_MIF : AWDL_SUBTYPE_PSF;
\t\tflen = awdl_build_action_frame(frame, sizeof(frame), subtype);
\t\tif (flen != 0) {
\t\t\tdid_tx = true;
\t\t\ttx_ok = (awdl_mgmt_tx(frame, flen, freq) == 0);
\t\t}
\t}

\tlck_mtx_lock(&awdl_lock);
\tif (did_tx && tx_ok) {
\t\tif (subtype == AWDL_SUBTYPE_MIF) {
\t\t\tawdl.mif_tx++;
\t\t} else {
\t\t\tawdl.psf_tx++;
\t\t}
\t}
\trearm = vayu_awdl_hb_finish_tx(&awdl.hb, gen, did_tx, tx_ok,
\t    awdl.on, awdl.up, awdl.attached, awdl.ops_ready, &next_ms, &log_trans);
\ttc = awdl.hb_call;
\tlck_mtx_unlock(&awdl_lock);

\tif (log_trans && awdl.log != NULL) {
\t\tawdl.log("vayu-wifi: awdl0: heartbeat %s (next=%u ms, psf_tx=%u, mif_tx=%u, err=%u)\\n",
\t\t    tx_ok ? "tx recovered" : "tx backoff", next_ms, awdl.psf_tx, awdl.mif_tx, awdl.mgmt_tx_err);
\t}
\tif (rearm && tc != NULL) {
\t\tuint64_t deadline = 0;
\t\tclock_interval_to_deadline(next_ms, NSEC_PER_MSEC, &deadline);
\t\tthread_call_enter_delayed(tc, deadline);
\t}
}

static void
awdl_hb_start(void)
{
\tuint32_t delay_ms = VAYU_AWDL_HB_DEFAULT_PERIOD_MS;
\tbool should_arm;
\tthread_call_t tc;

\tlck_mtx_lock(&awdl_lock);
\tif (!awdl.airdrop_hb_enabled) {
\t\tlck_mtx_unlock(&awdl_lock);
\t\treturn;
\t}
\ttc = awdl.hb_call;
\tlck_mtx_unlock(&awdl_lock);

\tif (tc == NULL) {
\t\tthread_call_t fresh = thread_call_allocate(awdl_hb_cb, NULL);
\t\tlck_mtx_lock(&awdl_lock);
\t\tif (awdl.hb_call == NULL) {
\t\t\tawdl.hb_call = fresh;
\t\t\tfresh = NULL;
\t\t}
\t\ttc = awdl.hb_call;
\t\tlck_mtx_unlock(&awdl_lock);
\t\tif (fresh != NULL) {
\t\t\tthread_call_free(fresh);
\t\t}
\t}
\tif (tc == NULL) {
\t\treturn;
\t}

\tlck_mtx_lock(&awdl_lock);
\tshould_arm = vayu_awdl_hb_start(&awdl.hb, awdl.on, awdl.up, awdl.attached,
\t    awdl.ops_ready, NULL, &delay_ms);
\tlck_mtx_unlock(&awdl_lock);

\tif (should_arm) {
\t\tuint64_t deadline = 0;
\t\tclock_interval_to_deadline(delay_ms, NSEC_PER_MSEC, &deadline);
\t\tthread_call_enter_delayed(tc, deadline);
\t\tif (awdl.log != NULL) {
\t\t\tawdl.log("vayu-wifi: awdl0: AirDrop presence heartbeat started (period=%u ms)\\n",
\t\t\t    delay_ms);
\t\t}
\t}
}

static void
awdl_hb_stop(void)
{
\tthread_call_t tc;
\tbool was_running;

\tlck_mtx_lock(&awdl_lock);
\twas_running = awdl.hb.running;
\tvayu_awdl_hb_stop(&awdl.hb);
\ttc = awdl.hb_call;
\tlck_mtx_unlock(&awdl_lock);

\tif (tc != NULL) {
\t\t(void)thread_call_cancel(tc);
\t}
\tif (was_running && awdl.log != NULL) {
\t\tawdl.log("vayu-wifi: awdl0: AirDrop presence heartbeat stopped\\n");
\t}
}

static errno_t
awdl_ifnet_ioctl(ifnet_t ifp, unsigned long cmd, void *data)
{
\tswitch (cmd) {
\tcase SIOCSIFADDR:
\tcase SIOCSIFFLAGS:
\t\tif ((ifnet_flags(ifp) & IFF_UP) != 0) {
\t\t\tifnet_set_flags(ifp, IFF_RUNNING, IFF_RUNNING);
\t\t\tlck_mtx_lock(&awdl_lock);
\t\t\tawdl.up = true;
\t\t\tlck_mtx_unlock(&awdl_lock);
\t\t\tawdl_hb_start();
\t\t} else {
\t\t\tifnet_set_flags(ifp, 0, IFF_RUNNING);
\t\t\tlck_mtx_lock(&awdl_lock);
\t\t\tawdl.up = false;
\t\t\tlck_mtx_unlock(&awdl_lock);
\t\t\tawdl_hb_stop();
\t\t}
\t\treturn 0;"""

AWDL_START_TARGET = """\t(void)HakiosWLANAWDLStart("awdl0", awdl.mac);
\tif (awdl.log != NULL) {
\t\tawdl.log("vayu-wifi: awdl0: attached (MTU %u, MAC xx:xx:xx:xx:%02x:%02x, social ch %u)\\n",
\t\t    VAYU_AWDL_MTU, awdl.mac[4], awdl.mac[5], awdl.chan);
\t}"""

AWDL_START_REPL = """\t{
\t\tbool iokit_ok = HakiosWLANAWDLStart("awdl0", awdl.mac);
\t\tlck_mtx_lock(&awdl_lock);
\t\tawdl.hb.iokit_published = iokit_ok;
\t\tlck_mtx_unlock(&awdl_lock);
\t\tif (awdl.log != NULL) {
\t\t\tawdl.log("vayu-wifi: awdl0: attached (MTU %u, MAC xx:xx:xx:xx:%02x:%02x, social ch %u, "
\t\t\t    "iokit=%s, airdrop_hb=%s)\\n",
\t\t\t    VAYU_AWDL_MTU, awdl.mac[4], awdl.mac[5], awdl.chan,
\t\t\t    vayu_awdl_iokit_status_str(iokit_ok),
\t\t\t    awdl.airdrop_hb_enabled ? "on" : "off");
\t\t}
\t}
\tawdl_hb_start();"""

AWDL_DELETE_TARGET = """\tlck_mtx_lock(&awdl_lock);
\tifp = awdl.ifp;
\tawdl.ifp = NULL;
\tawdl.attached = false;
\tawdl.up = false;
\tlck_mtx_unlock(&awdl_lock);

\tHakiosWLANAWDLStop();"""

AWDL_DELETE_REPL = """\tawdl_hb_stop();
\tlck_mtx_lock(&awdl_lock);
\tifp = awdl.ifp;
\tawdl.ifp = NULL;
\tawdl.attached = false;
\tawdl.up = false;
\tawdl.hb.iokit_published = false;
\tlck_mtx_unlock(&awdl_lock);

\tHakiosWLANAWDLStop();"""

AWDL_SETOPS_TARGET = """\tlck_mtx_lock(&awdl_lock);
\tawdl.ops = ops;
\tif (ops != NULL) {
\t\tawdl.log = ops->log;
\t\tawdl_derive_mac(ops->mac);
\t\tmemcpy(awdl.master_addr, awdl.mac, 6);
\t}
\tlck_mtx_unlock(&awdl_lock);"""

AWDL_SETOPS_REPL = """\tlck_mtx_lock(&awdl_mgmt_lock);
\tawdl.ops = ops;
\tlck_mtx_unlock(&awdl_mgmt_lock);
\tlck_mtx_lock(&awdl_lock);
\tawdl.ops_ready = (ops != NULL);
\tif (ops != NULL) {
\t\tawdl.log = ops->log;
\t\tawdl_derive_mac(ops->mac);
\t\tmemcpy(awdl.master_addr, awdl.mac, 6);
\t}
\tlck_mtx_unlock(&awdl_lock);"""

AWDL_STOP_TARGET = """void
vayu_awdl_stop(const struct vayu_scan_ops *ops)
{
\t(void)ops;
\tif (!awdl.on) return;
\tlck_mtx_lock(&awdl_lock);
\tawdl.up = false;
\tawdl.ops = NULL;
\tlck_mtx_unlock(&awdl_lock);
}"""

AWDL_STOP_REPL = """void
vayu_awdl_stop(const struct vayu_scan_ops *ops)
{
\t(void)ops;
\tif (!awdl.on) return;
\tawdl_hb_stop();
\tlck_mtx_lock(&awdl_lock);
\tawdl.up = false;
\tawdl.ops_ready = false;
\tlck_mtx_unlock(&awdl_lock);
\tlck_mtx_lock(&awdl_mgmt_lock);
\tawdl.ops = NULL;
\tlck_mtx_unlock(&awdl_mgmt_lock);
}"""

AWDL_SYSCTL_TARGET = """\tchar buf[192];
\tstruct vayu_awdl_status st;
\tint err;

\t(void)oidp; (void)arg1; (void)arg2;
\tif (req->newptr == USER_ADDR_NULL) {
\t\tvayu_awdl_get_status(&st);
\t\tsnprintf(buf, sizeof(buf),
\t\t    "on=%u up=%u ch=%u role=%s peers=%u psf_tx=%u mif_tx=%u af_rx=%u tx=%u rx=%u drop=%u err=%u mac=..%02x:%02x",
\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, st.chan,
\t\t    st.is_master ? "master" : "slave",
\t\t    st.peer_count, st.psf_tx, st.mif_tx, st.af_rx,
\t\t    st.data_tx, st.data_rx, st.data_drop, st.mgmt_tx_err,
\t\t    st.mac[4], st.mac[5]);
\t\treturn SYSCTL_OUT(req, buf, strlen(buf) + 1);
\t}"""

AWDL_SYSCTL_REPL = """\tchar buf[256];
\tstruct vayu_awdl_status st;
\tint err;

\t(void)oidp; (void)arg1; (void)arg2;
\tif (req->newptr == USER_ADDR_NULL) {
\t\tbool iokit_ok, hb_run;
\t\tuint32_t hb_ticks;
\t\tvayu_awdl_get_status(&st);
\t\tlck_mtx_lock(&awdl_lock);
\t\tiokit_ok = awdl.hb.iokit_published;
\t\thb_run = awdl.hb.running;
\t\thb_ticks = awdl.hb.hb_ticks;
\t\tlck_mtx_unlock(&awdl_lock);
\t\tsnprintf(buf, sizeof(buf),
\t\t    "on=%u up=%u ch=%u role=%s peers=%u psf_tx=%u mif_tx=%u af_rx=%u tx=%u rx=%u drop=%u err=%u iokit=%u hb=%u hbt=%u mac=..%02x:%02x",
\t\t    st.enabled ? 1 : 0, st.up ? 1 : 0, st.chan,
\t\t    st.is_master ? "master" : "slave",
\t\t    st.peer_count, st.psf_tx, st.mif_tx, st.af_rx,
\t\t    st.data_tx, st.data_rx, st.data_drop, st.mgmt_tx_err,
\t\t    iokit_ok ? 1U : 0U, hb_run ? 1U : 0U, hb_ticks,
\t\t    st.mac[4], st.mac[5]);
\t\treturn SYSCTL_OUT(req, buf, strlen(buf) + 1);
\t}"""

AWDL_SYSCTL_UPDOWN_TARGET = """\tif (strncmp(buf, "up", 2) == 0) {
\t\terr = vayu_awdl_iface_create();
\t\tif (err == 0) {
\t\t\tlck_mtx_lock(&awdl_lock);
\t\t\tawdl.up = true;
\t\t\tawdl.sync_enabled = 1;
\t\t\tlck_mtx_unlock(&awdl_lock);
\t\t}
\t\treturn err;
\t}
\tif (strncmp(buf, "down", 4) == 0) {
\t\tlck_mtx_lock(&awdl_lock);
\t\tawdl.up = false;
\t\tlck_mtx_unlock(&awdl_lock);
\t\treturn 0;
\t}"""

AWDL_SYSCTL_UPDOWN_REPL = """\tif (strncmp(buf, "up", 2) == 0) {
\t\terr = vayu_awdl_iface_create();
\t\tif (err == 0) {
\t\t\tlck_mtx_lock(&awdl_lock);
\t\t\tawdl.up = true;
\t\t\tawdl.sync_enabled = 1;
\t\t\tlck_mtx_unlock(&awdl_lock);
\t\t\tawdl_hb_start();
\t\t}
\t\treturn err;
\t}
\tif (strncmp(buf, "down", 4) == 0) {
\t\tlck_mtx_lock(&awdl_lock);
\t\tawdl.up = false;
\t\tlck_mtx_unlock(&awdl_lock);
\t\tawdl_hb_stop();
\t\treturn 0;
\t}"""


def patch_awdl_source(src: str) -> tuple[str, bool]:
    if MARKER in src:
        return src, False
    out = src
    for target, repl, label in [
        (AWDL_INC_TARGET, AWDL_INC_REPL, "awdl includes"),
        (AWDL_STRUCT_TARGET, AWDL_STRUCT_REPL, "awdl struct fields"),
        (AWDL_FWD_TARGET, AWDL_FWD_REPL, "awdl hb forward decls"),
        (AWDL_ENABLED_TARGET, AWDL_ENABLED_REPL, "awdl boot_arg airdrop_hb_enabled"),
        (AWDL_RESET_TARGET, AWDL_RESET_REPL, "awdl_reset hb init"),
        (AWDL_IOCTL_TARGET, AWDL_IOCTL_REPL, "awdl heartbeat timer + ioctl hooks"),
        (AWDL_START_TARGET, AWDL_START_REPL, "HakiosWLANAWDLStart return check"),
        (AWDL_DELETE_TARGET, AWDL_DELETE_REPL, "awdl_iface_delete hb stop"),
        (AWDL_SETOPS_TARGET, AWDL_SETOPS_REPL, "awdl_set_scan_ops lock sync"),
        (AWDL_STOP_TARGET, AWDL_STOP_REPL, "awdl_stop quiesce + lock sync"),
        (AWDL_SYSCTL_TARGET, AWDL_SYSCTL_REPL, "awdl_ctl sysctl status fields"),
        (AWDL_SYSCTL_UPDOWN_TARGET, AWDL_SYSCTL_UPDOWN_REPL, "awdl_ctl up/down hb hooks"),
    ]:
        out = replace_once(out, target, repl, label)
    verify_brace_delta(src, out, "vayu_wifi_awdl.c")
    return out, True


# ============================================================================
# 2. Patch f10-mac/ul/userland/src/macos_root.h
# ============================================================================

MACOS_ROOT_SUBSYS_TARGET = """\t\t{ "cam",  "macos_cam_enable",  "camera/CMIO",      1, 0 },
\t\t{ "bio",  "macos_bio",         "TouchID/biometry", 0, 0 },
\t\t{ "wifi", "macos_wifi_native", "Wi-Fi/airportd",   0, 0 },
\t};"""

MACOS_ROOT_SUBSYS_REPL = """\t\t{ "cam",     "macos_cam_enable",  "camera/CMIO",               1, 0 },
\t\t{ "bio",     "macos_bio",         "TouchID/biometry",          0, 0 },
\t\t{ "wifi",    "macos_wifi_native", "Wi-Fi/airportd",            0, 0 },
\t\t/* F44_07_MAC13_NET_SWEETD */
\t\t{ "wifi-up", "macos_wifi_native", "Wi-Fi bringup (vayu-wifi-up)", 0, 1 },
\t\t{ "sweetd",  "sweetd",            "remote command runner (sweetd)", 0, 1 },
\t};"""

MACOS_ROOT_INIMG_TARGET = """\t\tif (!found) {
\t\t\tstrcpy(from, in_image(join("/share/macos-jobs/", subsystems[s].subsys, "/LaunchDaemons")));
\t\t\tif (stat(from, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR) {
\t\t\t\tfound = 1;
\t\t\t}
\t\t}"""

MACOS_ROOT_INIMG_REPL = """\t\tif (!found) {
\t\t\tstrcpy(from, in_image(join("/share/macos-jobs/", subsystems[s].subsys, "/LaunchDaemons")));
\t\t\tif (stat(from, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR) {
\t\t\t\tfound = 1;
\t\t\t}
\t\t}
\t\tif (!found) {
\t\t\tstrcpy(from, in_image(join("/redwood/share/macos-jobs/", subsystems[s].subsys, "/LaunchDaemons")));
\t\t\tif (stat(from, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR) {
\t\t\t\tfound = 1;
\t\t\t}
\t\t}"""


def patch_macos_root_h(src: str) -> tuple[str, bool]:
    if MARKER in src:
        return src, False
    out = src
    out = replace_once(out, MACOS_ROOT_SUBSYS_TARGET, MACOS_ROOT_SUBSYS_REPL, "macos_root.h subsystems")
    out = replace_once(out, MACOS_ROOT_INIMG_TARGET, MACOS_ROOT_INIMG_REPL, "macos_root.h in_image redwood fallback")
    verify_brace_delta(src, out, "macos_root.h")
    return out, True


# ============================================================================
# 3. Patch f10-mac/ul/userland/build-macos.sh
# ============================================================================

BM_BUILD_TARGET = """$MDYN -Wall -Wextra -Wno-unused-parameter -Wl,-adhoc_codesign -o $O/wifi_ctl_macos src/wifi_ctl_macos.c"""

BM_BUILD_REPL = """$MDYN -Wall -Wextra -Wno-unused-parameter -Wl,-adhoc_codesign -o $O/wifi_ctl_macos src/wifi_ctl_macos.c
# F44_07_MAC13_NET_SWEETD
$MDYN -Wall -Wextra -Wno-unused-parameter -Wl,-adhoc_codesign -o $O/sweetd src/sweetd.c
$MDYN -std=c11 -Wall -Wextra -Wno-unused-parameter -Isrc -Wl,-adhoc_codesign -o $O/vayu-wifi-up src/vayu_wifi_up_mac13.c"""

BM_VERIFY_TARGET = """    $O/biometrickitd $O/vayu-touchid $O/vayu_periph_check $O/wifi_ctl_macos $O/macos_appcompat_check \\
    $O/macos_safari_check; do"""

BM_VERIFY_REPL = """    $O/biometrickitd $O/vayu-touchid $O/vayu_periph_check $O/wifi_ctl_macos $O/macos_appcompat_check \\
    $O/macos_safari_check $O/sweetd $O/vayu-wifi-up; do"""

BM_MKDIR_TARGET = """\t"$O/root$PREFIX/share/macos-jobs/wifi/LaunchDaemons" \\
\t"$O/root$PREFIX/share/macos-jobs/bt/115200/LaunchDaemons" \\"""

BM_MKDIR_REPL = """\t"$O/root$PREFIX/share/macos-jobs/wifi/LaunchDaemons" \\
\t"$O/root$PREFIX/share/macos-jobs/wifi-up/LaunchDaemons" \\
\t"$O/root$PREFIX/share/macos-jobs/sweetd/LaunchDaemons" \\
\t"$O/root$PREFIX/share/macos-jobs/bt/115200/LaunchDaemons" \\"""

BM_CP_REDWOOD_TARGET = """\t$O/macos_safari_check \\
\t"$O/root$PREFIX/bin/" """.rstrip()

BM_CP_REDWOOD_REPL = """\t$O/macos_safari_check $O/sweetd $O/vayu-wifi-up \\
\t"$O/root$PREFIX/bin/" """.rstrip()

BM_CP_HLIB_TARGET = """\t$O/vayu_periph_check $O/macos_appcompat_check $O/macos_safari_check \\
\t$O/root/Library/HakiOS/bin/"""

BM_CP_HLIB_REPL = """\t$O/vayu_periph_check $O/macos_appcompat_check $O/macos_safari_check $O/vayu-wifi-up \\
\t$O/root/Library/HakiOS/bin/"""

BM_PLIST_TARGET = """cp com.apple.airportd.plist "$JOBS_BASE/wifi/LaunchDaemons/" """.rstrip()

BM_PLIST_REPL = """cp com.apple.airportd.plist "$JOBS_BASE/wifi/LaunchDaemons/"
cp com.hakios.wifi-native.macos.plist "$JOBS_BASE/wifi-up/LaunchDaemons/com.hakios.wifi-native.plist"
cp com.hakios.sweetd.macos.plist "$JOBS_BASE/sweetd/LaunchDaemons/com.hakios.sweetd.plist" """.rstrip()

BM_EXPECT_TARGET = """    "wifi": {
        "com.apple.airportd": ("com.apple.airportd", "com.apple.private.corewifi-xpc"),
    },
}"""

BM_EXPECT_REPL = """    "wifi": {
        "com.apple.airportd": ("com.apple.airportd", "com.apple.private.corewifi-xpc"),
    },
    "wifi-up": {
        "com.hakios.wifi-native": (),
    },
    "sweetd": {
        "com.hakios.sweetd": (),
    },
}"""


def patch_build_macos_sh(src: str) -> tuple[str, bool]:
    if SH_MARKER in src:
        return src, False
    out = src
    for target, repl, label in [
        (BM_BUILD_TARGET, BM_BUILD_REPL, "build-macos.sh compile sweetd+vayu-wifi-up"),
        (BM_VERIFY_TARGET, BM_VERIFY_REPL, "build-macos.sh Mach-O verify loop"),
        (BM_MKDIR_TARGET, BM_MKDIR_REPL, "build-macos.sh mkdir macos-jobs"),
        (BM_CP_REDWOOD_TARGET, BM_CP_REDWOOD_REPL, "build-macos.sh stage redwood/bin"),
        (BM_CP_HLIB_TARGET, BM_CP_HLIB_REPL, "build-macos.sh stage Library/HakiOS/bin"),
        (BM_PLIST_TARGET, BM_PLIST_REPL, "build-macos.sh stage plists"),
        (BM_EXPECT_TARGET, BM_EXPECT_REPL, "build-macos.sh plist validator"),
    ]:
        out = replace_once(out, target, repl, label)
    return out, True


def apply_file(path: pathlib.Path, fn, check: bool, label: str) -> bool:
    orig = path.read_text(encoding="utf-8")
    patched, changed = fn(orig)
    # 2-pass idempotency self-check in memory before writing
    patched2, changed2 = fn(patched)
    if changed2 or patched2 != patched:
        raise RuntimeError(f"[IDEMPOTENCY FAILED] {label}: second pass modified output")
    if not changed:
        print(f"[OK] {label}: already patched (idempotent)")
        return False
    if check:
        print(f"[CHECK] {label}: would patch cleanly (+{len(patched) - len(orig)} B, 2-pass verified)")
        return True
    path.write_text(patched, encoding="utf-8")
    print(f"[PATCHED] {label}: +{len(patched) - len(orig)} B (2-pass & brace verified)")
    return True


def sync_asset(src: pathlib.Path, dst: pathlib.Path, check: bool, label: str) -> None:
    if dst.exists() and dst.read_bytes() == src.read_bytes():
        print(f"[OK] {label}: already up to date")
        return
    if check:
        print(f"[CHECK] {label}: would copy {src.name} -> {dst}")
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    print(f"[COPIED] {label}: {src.name} -> {dst}")


def main() -> int:
    ap = argparse.ArgumentParser(description="F44-07 macOS 13.4 sweetd + Wi-Fi en0 + AirDrop awdl0 patcher")
    ap.add_argument("--kernel-tree", type=pathlib.Path, help="Path to mac-f12/tree")
    ap.add_argument("--userland-tree", type=pathlib.Path, help="Path to f10-mac/ul/userland")
    ap.add_argument("--awdl-file", type=pathlib.Path, help="Direct path to vayu_wifi_awdl.c")
    ap.add_argument("--macos-root-file", type=pathlib.Path, help="Direct path to macos_root.h")
    ap.add_argument("--build-macos-file", type=pathlib.Path, help="Direct path to build-macos.sh")
    ap.add_argument("--check", action="store_true", help="Dry-run verification without modifying files")
    args = ap.parse_args()

    if not any([args.kernel_tree, args.userland_tree, args.awdl_file, args.macos_root_file, args.build_macos_file]):
        ap.error("Provide at least one target (--kernel-tree, --userland-tree, or direct file flags)")

    logic_h = SCRIPT_DIR / "vayu_mac13_net_sweetd_f44_logic.h"
    wifi_up_c = SCRIPT_DIR / "vayu_wifi_up_mac13.c"
    sweetd_plist = SCRIPT_DIR / "com.hakios.sweetd.macos.plist"
    wifi_plist = SCRIPT_DIR / "com.hakios.wifi-native.macos.plist"

    if args.kernel_tree:
        sync_asset(logic_h, args.kernel_tree / "bsd/sys/vayu_mac13_net_sweetd_f44_logic.h", args.check, "kernel logic header")
        apply_file(args.kernel_tree / "bsd/dev/vayu_wifi_awdl.c", patch_awdl_source, args.check, "bsd/dev/vayu_wifi_awdl.c")

    if args.awdl_file:
        apply_file(args.awdl_file, patch_awdl_source, args.check, str(args.awdl_file))

    if args.userland_tree:
        sync_asset(logic_h, args.userland_tree / "src/vayu_mac13_net_sweetd_f44_logic.h", args.check, "userland logic header")
        sync_asset(wifi_up_c, args.userland_tree / "src/vayu_wifi_up_mac13.c", args.check, "src/vayu_wifi_up_mac13.c")
        sync_asset(sweetd_plist, args.userland_tree / "com.hakios.sweetd.macos.plist", args.check, "com.hakios.sweetd.macos.plist")
        sync_asset(wifi_plist, args.userland_tree / "com.hakios.wifi-native.macos.plist", args.check, "com.hakios.wifi-native.macos.plist")
        apply_file(args.userland_tree / "src/macos_root.h", patch_macos_root_h, args.check, "src/macos_root.h")
        apply_file(args.userland_tree / "build-macos.sh", patch_build_macos_sh, args.check, "build-macos.sh")

    if args.macos_root_file:
        apply_file(args.macos_root_file, patch_macos_root_h, args.check, str(args.macos_root_file))

    if args.build_macos_file:
        apply_file(args.build_macos_file, patch_build_macos_sh, args.check, str(args.build_macos_file))

    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""
apply_f47_05_i16_nfcd_cam.py -- 2-pass idempotent, brace-checked patcher for Track F47-05:
  - Part A: iOS 16.5 com.apple.nfcd zero-respawn fix (inject_nfcrestore.m)
  - Part B: i16 Camera flash pre-capture settle (vayu_cam_flash_settle=1, def 0)
            + real EXIF Orientation (IFD0 0x0112) & Flash (Exif IFD 0x9209)
            (camera_device.c, camera_isp.h, camera_isp.c)

Hard safety invariants:
  - PN553 Download Mode remains 100% IMPOSSIBLE (SetDownloadRequest(1) always refused).
  - All new behaviors are opt-in behind boot-args (vayu_nfc_nodl_loop=1, vayu_cam_flash_settle=1),
    except real EXIF metadata which defaults to Orientation=1 / Flash=0x0010 when unset.
  - Idempotent: re-running on already-patched files is a clean no-op with identical bytes.
  - Brace-balance checked (ignoring C/ObjC strings, char literals, and // /* */ comments).
"""
import argparse
import os
import shutil
import sys

MARKER = "F47_05_I16_NFCD_CAM"
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
DEFAULT_LOGIC_HDR = os.path.join(SCRIPT_DIR, "vayu_i16_f47_05_logic.h")


def check_c_brace_balance(text: str, label: str) -> None:
    """Verify balanced {}, (), [] ignoring C/ObjC comments and string/char literals."""
    stack = []
    pairs = {"{": "}", "(": ")", "[": "]"}
    closing = {"}": "{", ")": "(", "]": "["}
    i = 0
    n = len(text)
    line = 1
    in_line_cmt = False
    in_blk_cmt = False
    in_str = False
    in_chr = False
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "\n":
            line += 1
            in_line_cmt = False
            i += 1
            continue
        if in_line_cmt:
            i += 1
            continue
        if in_blk_cmt:
            if c == "*" and nxt == "/":
                in_blk_cmt = False
                i += 2
            else:
                i += 1
            continue
        if in_str:
            if c == "\\" and i + 1 < n:
                if nxt == "\n":
                    line += 1
                i += 2
                continue
            if c == '"':
                in_str = False
            i += 1
            continue
        if in_chr:
            if c == "\\" and i + 1 < n:
                i += 2
                continue
            if c == "'":
                in_chr = False
            i += 1
            continue
        if c == "/" and nxt == "/":
            in_line_cmt = True
            i += 2
            continue
        if c == "/" and nxt == "*":
            in_blk_cmt = True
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
        if c in pairs:
            stack.append((c, line))
        elif c in closing:
            if not stack or stack[-1][0] != closing[c]:
                got = stack[-1] if stack else ("<empty>", 0)
                raise ValueError(
                    f"{label}:{line}: unbalanced '{c}' (top of stack: {got[0]} at line {got[1]})"
                )
            stack.pop()
        i += 1
    if in_blk_cmt:
        raise ValueError(f"{label}: unterminated /* comment")
    if in_str:
        raise ValueError(f"{label}: unterminated string literal")
    if stack:
        top = stack[-1]
        raise ValueError(f"{label}: unclosed '{top[0]}' opened at line {top[1]}")


def replace_once(src: str, old: str, new: str, label: str, desc: str) -> str:
    cnt = src.count(old)
    if cnt != 1:
        raise ValueError(f"{label}: expected 1 match for [{desc}], found {cnt}")
    return src.replace(old, new, 1)


# ---------------------------------------------------------------------------
# Patch 1: inject_nfcrestore.m
# ---------------------------------------------------------------------------

NFCRESTORE_HDR_OLD = '#include "vayu_i16_f46_15_logic.h" /* F46_15_I16_FIXES */'
NFCRESTORE_HDR_NEW = (
    '#include <pthread.h>\n'
    '#include "vayu_i16_f46_15_logic.h" /* F46_15_I16_FIXES */\n'
    '#include "vayu_i16_f47_05_logic.h" /* F47_05_I16_NFCD_CAM */'
)

NFCRESTORE_BODY_OLD = '''static struct vayu_f46_15_nfcd_gate nf_dl_gate;
static uint32_t nf_nodl_loop;
static volatile sig_atomic_t nf_sigterm_seen;

static uint64_t
nf_now_us(void)
{
\tstatic mach_timebase_info_data_t tb;
\tif (tb.denom == 0) {
\t\t(void)mach_timebase_info(&tb);
\t}
\tuint64_t t = mach_absolute_time();
\tif (tb.denom == 0) {
\t\treturn t / 1000ULL;
\t}
\treturn (t * (uint64_t)tb.numer) / ((uint64_t)tb.denom * 1000ULL);
}

static uint32_t
nf_bootarg_u32(const char *key)
{
\tchar buf[4096];
\tsize_t len = sizeof(buf) - 1;
\tsize_t klen = strlen(key);
\tif (sysctlbyname("kern.bootargs", buf, &len, NULL, 0) != 0) {
\t\treturn 0u;
\t}
\tbuf[len] = '\\0';
\tconst char *p = buf;
\twhile ((p = strstr(p, key)) != NULL) {
\t\tif (p != buf && p[-1] != ' ' && p[-1] != '\\t') {
\t\t\tp += klen;
\t\t\tcontinue;
\t\t}
\t\tif (p[klen] == '=') {
\t\t\treturn (uint32_t)strtoul(p + klen + 1, NULL, 0);
\t\t}
\t\tp += klen;
\t}
\treturn 0u;
}

static void
nf_on_sigterm(int sig)
{
\t(void)sig;
\tnf_sigterm_seen = 1;
}

static kern_return_t
nf_interpose_ioconnect_scalar(mach_port_t connection, uint32_t selector,
    const uint64_t *input, uint32_t inputCnt, uint64_t *output, uint32_t *outputCnt)
{
\tkern_return_t kr = IOConnectCallScalarMethod(connection, selector, input, inputCnt, output, outputCnt);
\tif (nf_nodl_loop != 0u && selector == 1u && input != NULL && inputCnt >= 1u &&
\t    input[0] != 0ULL && kr == kIOReturnNotPermitted) {
\t\tvayu_f46_15_nfcd_note_dl_refused(&nf_dl_gate, nf_now_us());
\t}
\treturn kr;
}

static void
nf_interpose_exit(int status)
{
\tif (vayu_f46_15_nfcd_should_park_exit(&nf_dl_gate, status, nf_now_us(), nf_nodl_loop)) {
\t\tfprintf(stderr, "libnfcrestore: vayu_nfc_nodl_loop=%u: parking nfcd after SetDownloadRequest(1) refusal "
\t\t    "(preventing 10s launchd exit(%d) crash-loop; SIGTERM exits cleanly)\\n",
\t\t    nf_nodl_loop, status);
\t\tfflush(stderr);
\t\tsignal(SIGTERM, nf_on_sigterm);
\t\tsignal(SIGINT, nf_on_sigterm);
\t\twhile (!nf_sigterm_seen) {
\t\t\tsleep(3600);
\t\t}
\t\t_exit(0);
\t}
\texit(status);
}

__attribute__((used, section("__DATA,__interpose")))
static const struct {
\tconst void *replacement;
\tconst void *replacee;
} nf_f46_15_interpose[] = {
\t{ (const void *)nf_interpose_ioconnect_scalar, (const void *)IOConnectCallScalarMethod },
\t{ (const void *)nf_interpose_exit, (const void *)exit },
};

__attribute__((constructor))
static void
nf_restore_shim_init(void)
{
\tvayu_f46_15_nfcd_gate_init(&nf_dl_gate);
\tnf_nodl_loop = nf_bootarg_u32("vayu_nfc_nodl_loop");
\tif (nf_nodl_loop != 0u) {
\t\tfprintf(stderr, "libnfcrestore: f46-15: vayu_nfc_nodl_loop=%u active (park on DL refusal exit)\\n",
\t\t    nf_nodl_loop);
\t}
\tnf_replace("NFDriverWrapper", "_attemptNFCCRecovery", (IMP)nf_skip_attempt,
\t    "no restore attempt");
\tnf_replace("NFDriverWrapper", "nextRetryTime", (IMP)nf_slow_retry,
\t    "retry delay 86400 s");
\t{
\t\tClass cls = objc_getClass("NFRestoreService");
\t\tMethod m = cls != Nil ? class_getClassMethod(cls, sel_registerName("restoreNFCC:")) : NULL;
\t\tif (m != NULL && method_getTypeEncoding(m)[0] == '@') {
\t\t\tmethod_setImplementation(m, (IMP)nf_skip_restore_service);
\t\t\tfprintf(stderr, "libnfcrestore: +[NFRestoreService restoreNFCC:] replaced: no firmware restore\\n");
\t\t}
\t}
}'''

NFCRESTORE_BODY_NEW = '''/* F47_05_I16_NFCD_CAM: zero-respawn park across dyld-shared-cache direct exit(1) */
static struct vayu_f47_05_nfcd_state nf_f47_state;
static pthread_mutex_t nf_f47_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t nf_nodl_loop;
static volatile sig_atomic_t nf_sigterm_seen;
static volatile int nf_park_logged;

typedef unsigned long long (*nf_open_session_imp_t)(id, SEL, id, id *);
static nf_open_session_imp_t nf_orig_open_session;

static uint64_t
nf_now_us(void)
{
\tstatic mach_timebase_info_data_t tb;
\tif (tb.denom == 0) {
\t\t(void)mach_timebase_info(&tb);
\t}
\tuint64_t t = mach_absolute_time();
\tif (tb.denom == 0) {
\t\treturn t / 1000ULL;
\t}
\treturn (t * (uint64_t)tb.numer) / ((uint64_t)tb.denom * 1000ULL);
}

static uint32_t
nf_bootarg_u32(const char *key)
{
\tchar buf[4096];
\tsize_t len = sizeof(buf) - 1;
\tif (sysctlbyname("kern.bootargs", buf, &len, NULL, 0) != 0) {
\t\treturn 0u;
\t}
\tbuf[len] = '\\0';
\treturn vayu_f47_05_parse_bootarg_u32(buf, key, 0u);
}

static void
nf_on_sigterm(int sig)
{
\t(void)sig;
\tnf_sigterm_seen = 1;
}

static void
nf_park_forever(const char *via, int status, enum vayu_f47_05_nfcd_park_reason reason,
    uint32_t open_depth, uint32_t open_failures, uint32_t dl_refusals)
{
\tif (__sync_bool_compare_and_swap(&nf_park_logged, 0, 1)) {
\t\tfprintf(stderr, "libnfcrestore: f47-05: vayu_nfc_nodl_loop=%u: parking nfcd via %s "
\t\t    "(status=%d, reason=%s, open_depth=%u, open_fail=%u, dl_ref=%u; "
\t\t    "0 respawns, PN553 DL blocked, SIGTERM exits 0)\\n",
\t\t    nf_nodl_loop, via, status, vayu_f47_05_nfcd_park_reason_str(reason),
\t\t    open_depth, open_failures, dl_refusals);
\t\tfflush(stderr);
\t}
\t/* nfcd's main() sets SIG_IGN for SIGTERM/SIGINT; re-arm so launchd shutdown exits 0. */
\tsignal(SIGTERM, nf_on_sigterm);
\tsignal(SIGINT, nf_on_sigterm);
\twhile (!nf_sigterm_seen) {
\t\tsleep(3600);
\t}
\t_exit(0);
}

static unsigned long long
nf_wrap_open_session(id self, SEL _cmd, id session, id *error_out)
{
\tuint64_t t_enter = nf_now_us();
\tpthread_mutex_lock(&nf_f47_lock);
\tvayu_f47_05_nfcd_on_open_enter(&nf_f47_state, t_enter);
\tpthread_mutex_unlock(&nf_f47_lock);

\tunsigned long long rc = nf_orig_open_session != NULL
\t    ? nf_orig_open_session(self, _cmd, session, error_out) : 2ULL;

\tuint64_t t_exit = nf_now_us();
\tpthread_mutex_lock(&nf_f47_lock);
\tvayu_f47_05_nfcd_on_open_exit(&nf_f47_state, (uint64_t)rc, t_exit);
\tpthread_mutex_unlock(&nf_f47_lock);
\treturn rc;
}

static kern_return_t
nf_interpose_ioconnect_scalar(mach_port_t connection, uint32_t selector,
    const uint64_t *input, uint32_t inputCnt, uint64_t *output, uint32_t *outputCnt)
{
\tkern_return_t kr = IOConnectCallScalarMethod(connection, selector, input, inputCnt, output, outputCnt);
\tif (nf_nodl_loop != 0u && vayu_f47_05_nfcd_is_dl_refusal(selector, input, inputCnt, (int32_t)kr)) {
\t\tuint64_t now = nf_now_us();
\t\tpthread_mutex_lock(&nf_f47_lock);
\t\tvayu_f47_05_nfcd_note_dl_refusal(&nf_f47_state, now);
\t\tpthread_mutex_unlock(&nf_f47_lock);
\t}
\treturn kr;
}

static kern_return_t
nf_interpose_ioconnect_method(mach_port_t connection, uint32_t selector,
    const uint64_t *input, uint32_t inputCnt, const void *inputStruct, size_t inputStructCnt,
    uint64_t *output, uint32_t *outputCnt, void *outputStruct, size_t *outputStructCnt)
{
\tkern_return_t kr = IOConnectCallMethod(connection, selector, input, inputCnt,
\t    inputStruct, inputStructCnt, output, outputCnt, outputStruct, outputStructCnt);
\tif (nf_nodl_loop != 0u && vayu_f47_05_nfcd_is_dl_refusal(selector, input, inputCnt, (int32_t)kr)) {
\t\tuint64_t now = nf_now_us();
\t\tpthread_mutex_lock(&nf_f47_lock);
\t\tvayu_f47_05_nfcd_note_dl_refusal(&nf_f47_state, now);
\t\tpthread_mutex_unlock(&nf_f47_lock);
\t}
\treturn kr;
}

static void
nf_interpose_exit(int status)
{
\tif (status == 0) {
\t\tpthread_mutex_lock(&nf_f47_lock);
\t\tvayu_f47_05_nfcd_note_clean_exit(&nf_f47_state);
\t\tpthread_mutex_unlock(&nf_f47_lock);
\t\texit(0);
\t}
\tuint64_t now = nf_now_us();
\tpthread_mutex_lock(&nf_f47_lock);
\tenum vayu_f47_05_nfcd_park_reason reason = vayu_f47_05_nfcd_eval_park_exit(
\t    &nf_f47_state, status, now, nf_nodl_loop, nf_sigterm_seen != 0);
\tuint32_t od = nf_f47_state.open_depth;
\tuint32_t of = nf_f47_state.open_failures;
\tuint32_t dr = nf_f47_state.dl_refusals;
\tpthread_mutex_unlock(&nf_f47_lock);
\tif (reason != VAYU_F47_05_NFCD_PARK_NONE) {
\t\tnf_park_forever("exit", status, reason, od, of, dr);
\t}
\texit(status);
}

static void
nf_interpose__exit(int status)
{
\tif (status == 0) {
\t\tpthread_mutex_lock(&nf_f47_lock);
\t\tvayu_f47_05_nfcd_note_clean_exit(&nf_f47_state);
\t\tpthread_mutex_unlock(&nf_f47_lock);
\t\t_exit(0);
\t}
\tuint64_t now = nf_now_us();
\tpthread_mutex_lock(&nf_f47_lock);
\tenum vayu_f47_05_nfcd_park_reason reason = vayu_f47_05_nfcd_eval_park_exit(
\t    &nf_f47_state, status, now, nf_nodl_loop, nf_sigterm_seen != 0);
\tuint32_t od = nf_f47_state.open_depth;
\tuint32_t of = nf_f47_state.open_failures;
\tuint32_t dr = nf_f47_state.dl_refusals;
\tpthread_mutex_unlock(&nf_f47_lock);
\tif (reason != VAYU_F47_05_NFCD_PARK_NONE) {
\t\tnf_park_forever("_exit", status, reason, od, of, dr);
\t}
\t_exit(status);
}

/*
 * Catch-all for intra-dyld-shared-cache direct calls to libsystem_c!_exit(1)
 * (libNFC_HAL!_phOsalNfc_RaiseExceptionWithDescription @ 0x1f51faa70 and
 * libPN548_API @ 0x1f13f1bf0), which bypass __DATA,__interpose via direct
 * __TEXT branch islands but always run atexit() handlers via __cxa_finalize.
 */
static void
nf_on_atexit_park(void)
{
\tuint64_t now = nf_now_us();
\tpthread_mutex_lock(&nf_f47_lock);
\tenum vayu_f47_05_nfcd_park_reason reason = vayu_f47_05_nfcd_eval_park_atexit(
\t    &nf_f47_state, now, nf_nodl_loop, nf_sigterm_seen != 0);
\tuint32_t od = nf_f47_state.open_depth;
\tuint32_t of = nf_f47_state.open_failures;
\tuint32_t dr = nf_f47_state.dl_refusals;
\tpthread_mutex_unlock(&nf_f47_lock);
\tif (reason != VAYU_F47_05_NFCD_PARK_NONE) {
\t\tnf_park_forever("atexit", 1, reason, od, of, dr);
\t}
}

__attribute__((used, section("__DATA,__interpose")))
static const struct {
\tconst void *replacement;
\tconst void *replacee;
} nf_f47_05_interpose[] = {
\t{ (const void *)nf_interpose_ioconnect_scalar, (const void *)IOConnectCallScalarMethod },
\t{ (const void *)nf_interpose_ioconnect_method, (const void *)IOConnectCallMethod },
\t{ (const void *)nf_interpose_exit, (const void *)exit },
\t{ (const void *)nf_interpose__exit, (const void *)_exit },
};

__attribute__((constructor))
static void
nf_restore_shim_init(void)
{
\tvayu_f47_05_nfcd_state_init(&nf_f47_state);
\tnf_nodl_loop = nf_bootarg_u32("vayu_nfc_nodl_loop");
\tif (nf_nodl_loop != 0u) {
\t\t(void)atexit(nf_on_atexit_park);
\t\tClass dcls = objc_getClass("NFDriverWrapper");
\t\tMethod om = dcls != Nil ? nf_own_method(dcls, sel_registerName("openSession:error:")) : NULL;
\t\tif (om != NULL && method_getTypeEncoding(om) != NULL &&
\t\t    (method_getTypeEncoding(om)[0] == 'Q' || method_getTypeEncoding(om)[0] == 'I')) {
\t\t\tnf_orig_open_session = (nf_open_session_imp_t)method_setImplementation(om, (IMP)nf_wrap_open_session);
\t\t\tfprintf(stderr, "libnfcrestore: f47-05: -[NFDriverWrapper openSession:error:] wrapped\\n");
\t\t}
\t\tfprintf(stderr, "libnfcrestore: f47-05: vayu_nfc_nodl_loop=%u active "
\t\t    "(atexit + openSession + IOConnect/exit/_exit park; PN553 DL blocked=%d)\\n",
\t\t    nf_nodl_loop, vayu_f47_05_nfcd_pn553_dl_allowed() ? 0 : 1);
\t}
\tnf_replace("NFDriverWrapper", "_attemptNFCCRecovery", (IMP)nf_skip_attempt,
\t    "no restore attempt");
\tnf_replace("NFDriverWrapper", "nextRetryTime", (IMP)nf_slow_retry,
\t    "retry delay 86400 s");
\t{
\t\tClass cls = objc_getClass("NFRestoreService");
\t\tMethod m = cls != Nil ? class_getClassMethod(cls, sel_registerName("restoreNFCC:")) : NULL;
\t\tif (m != NULL && method_getTypeEncoding(m)[0] == '@') {
\t\t\tmethod_setImplementation(m, (IMP)nf_skip_restore_service);
\t\t\tfprintf(stderr, "libnfcrestore: +[NFRestoreService restoreNFCC:] replaced: no firmware restore\\n");
\t\t}
\t}
}'''


def patch_inject_nfcrestore(src: str, label: str) -> tuple[str, bool]:
    if MARKER in src:
        return src, False
    out = replace_once(src, NFCRESTORE_HDR_OLD, NFCRESTORE_HDR_NEW, label, "f47-05 header include")
    out = replace_once(out, NFCRESTORE_BODY_OLD, NFCRESTORE_BODY_NEW, label, "f47-05 nfcd zero-respawn body")
    return out, True


# ---------------------------------------------------------------------------
# Patch 2: camera_isp.h
# ---------------------------------------------------------------------------

CAM_ISP_H_OLD = '''\tfloat           lux_index;      /* the scene's, as the tuning measures it (camera_device.c: lux_index()) */
\tfloat           cct;            /* the light's colour temperature (camera_device.c: colour_temperature()) */
};'''

CAM_ISP_H_NEW = '''\tfloat           lux_index;      /* the scene's, as the tuning measures it (camera_device.c: lux_index()) */
\tfloat           cct;            /* the light's colour temperature (camera_device.c: colour_temperature()) */
\tuint16_t        orientation;    /* F47_05_I16_NFCD_CAM: EXIF IFD0 0x0112 (1/3/6/8; 0 -> 1) */
\tbool            flash_fired;    /* F47_05_I16_NFCD_CAM: EXIF IFD 0x9209 (0x0019 fired / 0x0010 off) */
};'''


def patch_camera_isp_h(src: str, label: str) -> tuple[str, bool]:
    if MARKER in src:
        return src, False
    out = replace_once(src, CAM_ISP_H_OLD, CAM_ISP_H_NEW, label, "struct isp_exif fields")
    return out, True


# ---------------------------------------------------------------------------
# Patch 3: camera_isp.c
# ---------------------------------------------------------------------------

CAM_ISP_C_INC_OLD = '#include "camera_isp.h"'
CAM_ISP_C_INC_NEW = (
    '#include "camera_isp.h"\n'
    '#include "vayu_i16_f47_05_logic.h" /* F47_05_I16_NFCD_CAM */'
)

CAM_ISP_C_ARR_OLD = '\tstruct exif_entry ifd0[5], exif[12];'
CAM_ISP_C_ARR_NEW = '\tstruct exif_entry ifd0[5], exif[13]; /* F47_05_I16_NFCD_CAM: +0x9209 Flash */'

CAM_ISP_C_OFF_OLD = '\tdata_at = exif_at + 2 + 12 * 12 + 4;'
CAM_ISP_C_OFF_NEW = '\tdata_at = exif_at + 2 + 13 * 12 + 4; /* F47_05_I16_NFCD_CAM: 13 Exif IFD entries */'

CAM_ISP_C_TAGS_OLD = '''\tifd0[n0++] = (struct exif_entry){ 0x0112, EXIF_SHORT, 1, 1 };
\tifd0[n0++] = (struct exif_entry){ 0x0131, EXIF_ASCII, (uint32_t)software_len, (uint32_t)software_at };
\tifd0[n0++] = (struct exif_entry){ 0x8769, EXIF_LONG, 1, (uint32_t)exif_at };
\texif_ifd(blob, ifd0, n0, 0);

\texif[n1++] = (struct exif_entry){ 0x829A, EXIF_RATIONAL, 1, (uint32_t)exposure_at };
\texif[n1++] = (struct exif_entry){ 0x829D, EXIF_RATIONAL, 1, (uint32_t)fnumber_at };
\texif[n1++] = (struct exif_entry){ 0x8822, EXIF_SHORT, 1, 2 };                    /* (normal program) */
\texif[n1++] = (struct exif_entry){ 0x8827, EXIF_SHORT, 1, iso };
\texif[n1++] = (struct exif_entry){ 0x9000, EXIF_UNDEFINED, 4, 0x30333230u };      /* ("0230") */
\texif[n1++] = (struct exif_entry){ 0x920A, EXIF_RATIONAL, 1, (uint32_t)focal_at };'''

CAM_ISP_C_TAGS_NEW = '''\tifd0[n0++] = (struct exif_entry){ 0x0112, EXIF_SHORT, 1,
\t    vayu_f47_05_exif_orientation_sanitize(info != NULL ? info->orientation : 0u) }; /* F47_05_I16_NFCD_CAM */
\tifd0[n0++] = (struct exif_entry){ 0x0131, EXIF_ASCII, (uint32_t)software_len, (uint32_t)software_at };
\tifd0[n0++] = (struct exif_entry){ 0x8769, EXIF_LONG, 1, (uint32_t)exif_at };
\texif_ifd(blob, ifd0, n0, 0);

\texif[n1++] = (struct exif_entry){ 0x829A, EXIF_RATIONAL, 1, (uint32_t)exposure_at };
\texif[n1++] = (struct exif_entry){ 0x829D, EXIF_RATIONAL, 1, (uint32_t)fnumber_at };
\texif[n1++] = (struct exif_entry){ 0x8822, EXIF_SHORT, 1, 2 };                    /* (normal program) */
\texif[n1++] = (struct exif_entry){ 0x8827, EXIF_SHORT, 1, iso };
\texif[n1++] = (struct exif_entry){ 0x9000, EXIF_UNDEFINED, 4, 0x30333230u };      /* ("0230") */
\texif[n1++] = (struct exif_entry){ 0x9209, EXIF_SHORT, 1,
\t    vayu_f47_05_exif_flash_tag(info != NULL && info->flash_fired) };             /* F47_05_I16_NFCD_CAM */
\texif[n1++] = (struct exif_entry){ 0x920A, EXIF_RATIONAL, 1, (uint32_t)focal_at };'''


def patch_camera_isp_c(src: str, label: str) -> tuple[str, bool]:
    if MARKER in src:
        return src, False
    out = replace_once(src, CAM_ISP_C_INC_OLD, CAM_ISP_C_INC_NEW, label, "f47-05 header include")
    out = replace_once(out, CAM_ISP_C_ARR_OLD, CAM_ISP_C_ARR_NEW, label, "exif[13] array size")
    out = replace_once(out, CAM_ISP_C_OFF_OLD, CAM_ISP_C_OFF_NEW, label, "data_at offset for 13 entries")
    out = replace_once(out, CAM_ISP_C_TAGS_OLD, CAM_ISP_C_TAGS_NEW, label, "IFD0 0x0112 + Exif 0x9209 tags")
    return out, True


# ---------------------------------------------------------------------------
# Patch 4: camera_device.c
# ---------------------------------------------------------------------------

CAM_DEV_INC_OLD = '#include "vayu_cam_05x_f46_logic.h" /* f46_09_camdev_hdr */'
CAM_DEV_INC_NEW = (
    '#include "vayu_cam_05x_f46_logic.h" /* f46_09_camdev_hdr */\n'
    '#include "vayu_i16_f47_05_logic.h" /* F47_05_I16_NFCD_CAM */'
)

CAM_DEV_STREAM_OLD = '''\tbool            flash_active;   /* true while PM8150L still flash LED is pulsed ON */
\tuint64_t        flash_off_at;   /* ms deadline to force flash OFF */
\tdouble          last_green_mean; /* latest st.mean[1] for Auto flash (< 35.0) */
};'''

CAM_DEV_STREAM_NEW = '''\tbool            flash_active;   /* true while PM8150L still flash LED is pulsed ON */
\tuint64_t        flash_off_at;   /* ms deadline to force flash OFF */
\tdouble          last_green_mean; /* latest st.mean[1] for Auto flash (< 35.0) */
\tbool            cam_flash_settle;    /* F47_05_I16_NFCD_CAM: vayu_cam_flash_settle=1 (default 0) */
\tuint64_t        flash_armed_at;      /* ms timestamp when flash LED was armed ON */
\tuint32_t        flash_settle_frames; /* frames skipped since flash_armed_at */
\tint             device_orientation;  /* last stream DeviceOrientation (1..4, 0=unset) */
};'''

CAM_DEV_COPY_PROP_OLD = '''\t} else if (key_is(key, "ColorSpace") || key_is(key, "DeviceOrientation")) {
\t\tvalue = number_i(0);'''

CAM_DEV_COPY_PROP_NEW = '''\t} else if (key_is(key, "ColorSpace")) {
\t\tvalue = number_i(0);
\t} else if (key_is(key, "DeviceOrientation")) { /* F47_05_I16_NFCD_CAM */
\t\tint orient = 0;
\t\tpthread_mutex_lock(&s->lock);
\t\torient = s->device_orientation;
\t\tpthread_mutex_unlock(&s->lock);
\t\tvalue = number_i(orient);'''

CAM_DEV_CAPTURE_OLD = '''\t\t\tbool lit = false;
\t\t\tif (fire_flash) {
\t\t\t\tlit = torch_flash_set(dst, VAYU_F43_FLASH_PERMILLE_DEFAULT, VAYU_F43_FLASH_HOLD_CAP_MS);
\t\t\t}
\t\t\tpthread_mutex_lock(&dst->lock);
\t\t\tif (lit) {
\t\t\t\tdst->flash_active = true;
\t\t\t\tdst->flash_off_at = now_ms() + VAYU_F43_FLASH_HOLD_CAP_MS;
\t\t\t}
\t\t\tdst->stills_wanted++;
\t\t\tdst->stills_asked_at = now_ms();
\t\t\tdst->af_check = true;
\t\t\tpthread_mutex_unlock(&dst->lock);'''

CAM_DEV_CAPTURE_NEW = '''\t\t\tint f47_src_orient = 0; /* F47_05_I16_NFCD_CAM */
\t\t\tif (dst != s) {
\t\t\t\tpthread_mutex_lock(&s->lock);
\t\t\t\tf47_src_orient = s->device_orientation;
\t\t\t\tpthread_mutex_unlock(&s->lock);
\t\t\t}
\t\t\tbool lit = false;
\t\t\tif (fire_flash) {
\t\t\t\tlit = torch_flash_set(dst, VAYU_F43_FLASH_PERMILLE_DEFAULT, VAYU_F43_FLASH_HOLD_CAP_MS);
\t\t\t}
\t\t\tpthread_mutex_lock(&dst->lock);
\t\t\tif (dst != s && f47_src_orient != 0) {
\t\t\t\tdst->device_orientation = f47_src_orient;
\t\t\t}
\t\t\tif (lit) {
\t\t\t\tuint64_t f47_arm_ms = now_ms();
\t\t\t\tdst->flash_active = true;
\t\t\t\tdst->flash_off_at = f47_arm_ms + VAYU_F43_FLASH_HOLD_CAP_MS;
\t\t\t\tdst->flash_armed_at = f47_arm_ms;
\t\t\t\tdst->flash_settle_frames = 0u;
\t\t\t}
\t\t\tdst->stills_wanted++;
\t\t\tdst->stills_asked_at = now_ms();
\t\t\tdst->af_check = true;
\t\t\tpthread_mutex_unlock(&dst->lock);'''

CAM_DEV_SET_PROP_OLD = '''\tif (key_is(key, "FlashMode")) { /* f43_01_set_flash_mode */
\t\tif (s->cam_flash) {
\t\t\tint64_t raw_fm = 0;
\t\t\tif (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
\t\t\t\tCFNumberGetValue(value, kCFNumberSInt64Type, &raw_fm);
\t\t\t}
\t\t\tint clamped = vayu_f43_clamp_flash_mode((int)raw_fm);
\t\t\tpthread_mutex_lock(&s->lock);
\t\t\ts->flash_mode = clamped;
\t\t\tpthread_mutex_unlock(&s->lock);
\t\t\tsay("vayu_cam_flash: stream FlashMode=%d (sensor %u)", clamped,
\t\t\t    s->camera != NULL ? s->camera->sensor : 0u);
\t\t}
\t\treturn 0;
\t}'''

CAM_DEV_SET_PROP_NEW = '''\tif (key_is(key, "FlashMode")) { /* f43_01_set_flash_mode */
\t\tif (s->cam_flash) {
\t\t\tint64_t raw_fm = 0;
\t\t\tif (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
\t\t\t\tCFNumberGetValue(value, kCFNumberSInt64Type, &raw_fm);
\t\t\t}
\t\t\tint clamped = vayu_f43_clamp_flash_mode((int)raw_fm);
\t\t\tpthread_mutex_lock(&s->lock);
\t\t\ts->flash_mode = clamped;
\t\t\tpthread_mutex_unlock(&s->lock);
\t\t\tsay("vayu_cam_flash: stream FlashMode=%d (sensor %u)", clamped,
\t\t\t    s->camera != NULL ? s->camera->sensor : 0u);
\t\t}
\t\treturn 0;
\t}
\tif (key_is(key, "DeviceOrientation")) { /* F47_05_I16_NFCD_CAM */
\t\tint64_t raw_orient = 0;
\t\tif (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
\t\t\tCFNumberGetValue(value, kCFNumberSInt64Type, &raw_orient);
\t\t}
\t\tpthread_mutex_lock(&s->lock);
\t\ts->device_orientation = (int)raw_orient;
\t\tpthread_mutex_unlock(&s->lock);
\t\treturn 0;
\t}'''

CAM_DEV_STILL_JOB_OLD = '''\tuint32_t        big, slow;
\tvoid            *handler;
};'''

CAM_DEV_STILL_JOB_NEW = '''\tuint32_t        big, slow;
\tvoid            *handler;
\tint             device_orientation; /* F47_05_I16_NFCD_CAM */
\tbool            flash_fired;        /* F47_05_I16_NFCD_CAM */
};'''

CAM_DEV_EXIF_INFO_OLD = '''\t\tinfo.lux_index = j->lux;
\t\tinfo.cct = j->cct;
\t\tif (isp_exif_app1(&j->isp, &j->f, &j->st, &info, j->stack, &exif)) {'''

CAM_DEV_EXIF_INFO_NEW = '''\t\tinfo.lux_index = j->lux;
\t\tinfo.cct = j->cct;
\t\tinfo.orientation = vayu_f47_05_device_orient_to_exif(j->device_orientation); /* F47_05_I16_NFCD_CAM */
\t\tinfo.flash_fired = j->flash_fired;
\t\tif (isp_exif_app1(&j->isp, &j->f, &j->st, &info, j->stack, &exif)) {'''

CAM_DEV_STILL_CAP_OLD = '''\tj->lux = lux;
\tj->cct = cct;
\tj->stack = stack;'''

CAM_DEV_STILL_CAP_NEW = '''\tj->lux = lux;
\tj->cct = cct;
\tj->device_orientation = s->device_orientation; /* F47_05_I16_NFCD_CAM */
\tj->flash_fired = s->flash_active;
\tj->stack = stack;'''

CAM_DEV_LOAD_FAST_OLD = '''\t{ /* f43_01_load_fast_flash */
\t\tstruct vayu_cam_f43_cfg f43c;
\t\tvayu_cam_f43_cfg_parse(arguments, &f43c);
\t\ts->cam_flash = f43c.cam_flash;
\t}'''

CAM_DEV_LOAD_FAST_NEW = '''\t{ /* f43_01_load_fast_flash */
\t\tstruct vayu_cam_f43_cfg f43c;
\t\tvayu_cam_f43_cfg_parse(arguments, &f43c);
\t\ts->cam_flash = f43c.cam_flash;
\t\ts->cam_flash_settle = vayu_f47_05_cam_flash_settle_enabled(arguments); /* F47_05_I16_NFCD_CAM */
\t}'''

CAM_DEV_WORKER_GATE_OLD = '''\t\t\t\tif (still && (s->stills_wanted == 0 || (!f41_due && ((stills_frame && !settled) || af_wait ||
\t\t\t\t    (!stills_frame && s->still_ok && !s->recording && !s->iris_movie && s->still_wait_ms > 0 &&
\t\t\t\t     now_ms() - s->stills_asked_at < (uint64_t)s->still_wait_ms))))) {
\t\t\t\t\tcontinue;
\t\t\t\t}'''

CAM_DEV_WORKER_GATE_NEW = '''\t\t\t\tif (still && (s->stills_wanted == 0 || (!f41_due && ((stills_frame && !settled) || af_wait ||
\t\t\t\t    (!stills_frame && s->still_ok && !s->recording && !s->iris_movie && s->still_wait_ms > 0 &&
\t\t\t\t     now_ms() - s->stills_asked_at < (uint64_t)s->still_wait_ms))))) {
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t\tif (still && !f41_due && s->stills_wanted != 0 && s->flash_active &&
\t\t\t\t    vayu_f47_05_flash_settle_should_skip(s->cam_flash_settle, s->flash_active,
\t\t\t\t    s->flash_armed_at, now_ms(), &s->flash_settle_frames)) { /* F47_05_I16_NFCD_CAM */
\t\t\t\t\tcontinue;
\t\t\t\t}'''

CAM_DEV_FLASH_OFF_OLD = '''\t\tif (s->flash_active && (s->stills_wanted == 0 ||
\t\t    vayu_f43_flash_deadline_expired(s->flash_active, now_ms(), s->flash_off_at))) {
\t\t\ts->flash_active = false;
\t\t\ts->flash_off_at = 0;
\t\t\tf43_flash_off_now = true;
\t\t}'''

CAM_DEV_FLASH_OFF_NEW = '''\t\tif (s->flash_active && (s->stills_wanted == 0 ||
\t\t    vayu_f43_flash_deadline_expired(s->flash_active, now_ms(), s->flash_off_at))) {
\t\t\ts->flash_active = false;
\t\t\ts->flash_off_at = 0;
\t\t\ts->flash_armed_at = 0; /* F47_05_I16_NFCD_CAM */
\t\t\ts->flash_settle_frames = 0u;
\t\t\tf43_flash_off_now = true;
\t\t}'''

CAM_DEV_FLASH_EXIT_OLD = '''\tif (s->flash_active) { /* f43_01_worker_exit_flash_off */
\t\t(void)torch_flash_set(s, 0, 0);
\t\ts->flash_active = false;
\t\ts->flash_off_at = 0;
\t}'''

CAM_DEV_FLASH_EXIT_NEW = '''\tif (s->flash_active) { /* f43_01_worker_exit_flash_off */
\t\t(void)torch_flash_set(s, 0, 0);
\t\ts->flash_active = false;
\t\ts->flash_off_at = 0;
\t\ts->flash_armed_at = 0; /* F47_05_I16_NFCD_CAM */
\t\ts->flash_settle_frames = 0u;
\t}'''

CAM_DEV_STREAM_CREATE_OLD = '''\t\tif (sysctlbyname("kern.bootargs", f43_ba, &f43_sz, NULL, 0) == 0) {
\t\t\tvayu_cam_f43_cfg_parse(f43_ba, &f43c);
\t\t}
\t\ts->cam_flash = f43c.cam_flash;'''

CAM_DEV_STREAM_CREATE_NEW = '''\t\tif (sysctlbyname("kern.bootargs", f43_ba, &f43_sz, NULL, 0) == 0) {
\t\t\tvayu_cam_f43_cfg_parse(f43_ba, &f43c);
\t\t}
\t\ts->cam_flash = f43c.cam_flash;
\t\ts->cam_flash_settle = vayu_f47_05_cam_flash_settle_enabled(f43_ba); /* F47_05_I16_NFCD_CAM */'''


def patch_camera_device_c(src: str, label: str) -> tuple[str, bool]:
    if MARKER in src:
        return src, False
    out = replace_once(src, CAM_DEV_INC_OLD, CAM_DEV_INC_NEW, label, "f47-05 header include")
    out = replace_once(out, CAM_DEV_STREAM_OLD, CAM_DEV_STREAM_NEW, label, "struct stream fields")
    out = replace_once(out, CAM_DEV_COPY_PROP_OLD, CAM_DEV_COPY_PROP_NEW, label, "copy DeviceOrientation")
    out = replace_once(out, CAM_DEV_CAPTURE_OLD, CAM_DEV_CAPTURE_NEW, label, "StillImageCaptureNow flash arm")
    out = replace_once(out, CAM_DEV_SET_PROP_OLD, CAM_DEV_SET_PROP_NEW, label, "set DeviceOrientation")
    out = replace_once(out, CAM_DEV_STILL_JOB_OLD, CAM_DEV_STILL_JOB_NEW, label, "struct still_job fields")
    out = replace_once(out, CAM_DEV_EXIF_INFO_OLD, CAM_DEV_EXIF_INFO_NEW, label, "still_job_render EXIF fields")
    out = replace_once(out, CAM_DEV_STILL_CAP_OLD, CAM_DEV_STILL_CAP_NEW, label, "still_capture snapshot")
    out = replace_once(out, CAM_DEV_LOAD_FAST_OLD, CAM_DEV_LOAD_FAST_NEW, label, "load_fast flash_settle parse")
    out = replace_once(out, CAM_DEV_WORKER_GATE_OLD, CAM_DEV_WORKER_GATE_NEW, label, "worker flash settle gate")
    out = replace_once(out, CAM_DEV_FLASH_OFF_OLD, CAM_DEV_FLASH_OFF_NEW, label, "worker flash off reset")
    out = replace_once(out, CAM_DEV_FLASH_EXIT_OLD, CAM_DEV_FLASH_EXIT_NEW, label, "worker exit flash off reset")
    out = replace_once(out, CAM_DEV_STREAM_CREATE_OLD, CAM_DEV_STREAM_CREATE_NEW, label, "stream_create flash_settle parse")
    return out, True


def apply_one(path: str, patcher, dry_run: bool, check_only: bool) -> str:
    with open(path, "r", encoding="utf-8") as f:
        before = f.read()
    check_c_brace_balance(before, f"{path} (before)")
    after, changed = patcher(before, path)
    check_c_brace_balance(after, f"{path} (after)")
    if check_only:
        return "ALREADY_APPLIED" if not changed else "WOULD_PATCH"
    if changed and not dry_run:
        with open(path, "w", encoding="utf-8") as f:
            f.write(after)
    return "PATCHED" if changed else "ALREADY_APPLIED"


def sync_header(src_hdr: str, dst_dir: str, dry_run: bool, check_only: bool) -> str:
    dst_hdr = os.path.join(dst_dir, "vayu_i16_f47_05_logic.h")
    with open(src_hdr, "r", encoding="utf-8") as f:
        want = f.read()
    check_c_brace_balance(want, src_hdr)
    if os.path.exists(dst_hdr):
        with open(dst_hdr, "r", encoding="utf-8") as f:
            cur = f.read()
        if cur == want:
            return "ALREADY_UP_TO_DATE"
    if check_only:
        return "WOULD_COPY"
    if not dry_run:
        shutil.copyfile(src_hdr, dst_hdr)
    return "COPIED"


def main() -> int:
    ap = argparse.ArgumentParser(description="Apply Track F47-05 patches (nfcd zero-respawn + camera flash settle & EXIF)")
    ap.add_argument("--src-dir", help="Path to userland/src containing inject_nfcrestore.m, camera_device.c, camera_isp.{h,c}")
    ap.add_argument("--nfcrestore", help="Override path to inject_nfcrestore.m")
    ap.add_argument("--camera-device", help="Override path to camera_device.c")
    ap.add_argument("--camera-isp", help="Override path to camera_isp.c")
    ap.add_argument("--camera-isp-h", help="Override path to camera_isp.h")
    ap.add_argument("--logic-header", default=DEFAULT_LOGIC_HDR, help="Path to vayu_i16_f47_05_logic.h")
    ap.add_argument("--dry-run", action="store_true", help="Validate anchors and brace balance without writing")
    ap.add_argument("--check", action="store_true", help="Report patch status without modifying files")
    args = ap.parse_args()

    if not args.src_dir and not (args.nfcrestore and args.camera_device and args.camera_isp):
        ap.error("Provide --src-dir or explicit --nfcrestore, --camera-device, and --camera-isp")

    nfcrestore = args.nfcrestore or os.path.join(args.src_dir, "inject_nfcrestore.m")
    cam_dev = args.camera_device or os.path.join(args.src_dir, "camera_device.c")
    cam_isp_c = args.camera_isp or os.path.join(args.src_dir, "camera_isp.c")
    cam_isp_h = args.camera_isp_h or os.path.join(os.path.dirname(os.path.abspath(cam_isp_c)), "camera_isp.h")

    for p in (args.logic_header, nfcrestore, cam_dev, cam_isp_c, cam_isp_h):
        if not os.path.isfile(p):
            print(f"ERROR: missing file: {p}", file=sys.stderr)
            return 2

    hdr_dirs = sorted({
        os.path.dirname(os.path.abspath(nfcrestore)),
        os.path.dirname(os.path.abspath(cam_dev)),
        os.path.dirname(os.path.abspath(cam_isp_c)),
    })
    for d in hdr_dirs:
        st = sync_header(args.logic_header, d, args.dry_run, args.check)
        print(f"  [hdr]  {os.path.join(d, 'vayu_i16_f47_05_logic.h')}: {st}")

    targets = [
        (nfcrestore, patch_inject_nfcrestore),
        (cam_isp_h, patch_camera_isp_h),
        (cam_isp_c, patch_camera_isp_c),
        (cam_dev, patch_camera_device_c),
    ]
    for path, fn in targets:
        st = apply_one(path, fn, args.dry_run, args.check)
        print(f"  [src]  {path}: {st}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())

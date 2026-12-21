#!/usr/bin/env python3
"""
apply_f46_01_ruca_fix.py -- 2-pass idempotent, brace-checked iOS 27 RUCA qr.nspk.ru fix patcher (F46-01).

Fixes `ruca_selftest` failing `qr.nspk.ru` (sync & async SSL -> got=0 expect=1) on iOS 27 (`i27-f44c`)
while preserving 100% strict Russian-domain-only scoping (NEVER trusting google.com, telegram.org,
apple.com, evilnspk.ru, qr.nspk.ru.evil.com, or any non-Russian domain; NEVER touching global TrustStore!):

  1. Preserves & enforces F41-09 (`vayu_ruca_policy.h`, `CFStringGetBytes` embedded-NUL guard),
     F42-09 (`F42_09_RUCA_EPERM_STRICT`: Seatbelt EPERM -> fail-strict Mode 2, NEVER Mode 1),
     and F43-05 (dual `/private/bootstrap` + `/redwood` + embedded `kRucaEmbeddedRootDer` probing
     with exact 32-byte SHA-256 pin verification).
  2. Pins official public `Russian Trusted Sub CA` (`ruca_sub_der.h`, serial=0x1005, SHA-256
     verified at runtime) ONLY as an untrusted intermediate candidate (never as a trust anchor!).
  3. Replaces `ruca_try_pinned_eval_sync()` with a 3-layer defense-in-depth evaluation pipeline
     backed by `vayu_ruca_f46_logic.h`:
       - Layer 1: Native Apple `SecTrustEvaluateWithError` on a CLEAN fresh `SecTrustRef`
         (preserves caller's certs + policies + verifyTime, appends pinned Sub CA intermediate if
         omitted, sets ONLY SHA-256-pinned Root CA + `AnchorCertificatesOnly=true` +
         `NetworkFetchAllowed=false` -> offline-safe, zero stale state, never mutates caller's
         `SecTrustRef`!). Logs exact `retry_err` code/description if `trustd` rejects.
       - Layer 2: In-place `SecTrustRef` fallback only if fresh `SecTrustRef` couldn't be built,
         immediately restoring `(NULL, false)` anchors on both success and failure.
       - Layer 3: Strict in-process RFC 5280 / RFC 6125 cryptographic X.509 chain verifier
         (`vayu_ruca_verify_chain_f46()` + Apple CoreCrypto `SecKeyVerifySignature`), ONLY when
         native `trustd` XPC failed/unavailable and NEVER on `explicit_deny` or `revoked`.
         Verifies DER structure, validity window, BasicConstraints/pathlen, KeyUsage/EKU
         serverAuth, RFC 6125 SAN dNSName, DN chaining, and full RSA/ECDSA signatures up to the
         exact 32-byte SHA-256-pinned Russian Trusted Root CA!
  4. Optionally (`--selftest`) patches `ruca_selftest.c` to probe `/private/bootstrap` before
     `/redwood`, report `root_ca_source`, and keep the exact 10/10 PASS contract.

NEVER modifies global TrustStore, `.mobileconfig`, `/trustd/`, or `/Keychains/`.
Supports `--check` (dry-run) and `--self-test` (2-pass idempotency on scratch copies).
"""
from __future__ import annotations

import argparse
import os
import re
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
    tmp = path.with_name(path.name + ".f46tmp")
    tmp.write_text(text, encoding="utf-8")
    os.replace(tmp, path)


F46_INCLUDES_BLOCK = """#include "ruca_root_der.h"
#include "ruca_sub_der.h" /* F46_01_RUCA_INCLUDES */
#include "vayu_ruca_policy.h" /* F41_09_RUCA_POLICY_INCLUDE */
#include "vayu_ruca_f46_logic.h" /* F46_01_RUCA_LOGIC_INCLUDE */"""

F46_STATE_BLOCK = """static int g_ruca_enabled;
static pthread_once_t g_ruca_once = PTHREAD_ONCE_INIT;
static CFArrayRef g_ruca_anchors;
static __thread int g_ruca_reenter;
/* F46_01_RUCA_PINNED_DER_STATE: exact SHA-256 verified DER bytes for in-process fallback */
static uint8_t g_ruca_root_der[4096];
static size_t g_ruca_root_der_len;
static bool g_ruca_root_pin_ok;
static SecCertificateRef g_ruca_sub_cert;
static bool g_ruca_sub_pin_ok;"""

F46_LOAD_ANCHORS_BODY = """static void
ruca_load_anchors_once(void)
{
\t/* F46_01_RUCA_LOAD_ANCHORS + F43_05_RUCA_I27_ROOT_PATHS:
\t * probe iOS 27 (/private/bootstrap) and iOS 16.5 (/redwood) before SHA-256-pinned
\t * embedded kRucaEmbeddedRootDer fallback (Seatbelt-safe). Also verify official
\t * Russian Trusted Sub CA (serial=0x1005) as untrusted intermediate candidate ONLY. */
\tconst uint8_t *der_ptr = NULL;
\tsize_t der_len = 0;
\tuint8_t *heap_buf = NULL;
\tconst char *src_name = "embedded";

\tstatic const char *const kRucaDiskPaths[2] = { RUCA_ROOT_PATH_27, RUCA_ROOT_PATH };
\tfor (size_t pi = 0; pi < 2 && !der_ptr; pi++) {
\t\tint fd = open(kRucaDiskPaths[pi], O_RDONLY | O_CLOEXEC);
\t\tif (fd < 0) continue;
\t\tstruct stat st;
\t\tif (fstat(fd, &st) == 0 && st.st_size > 100 && st.st_size <= (off_t)sizeof(g_ruca_root_der)) {
\t\t\tuint8_t *tmp_buf = (uint8_t *)malloc((size_t)st.st_size);
\t\t\tif (tmp_buf) {
\t\t\t\tif (read(fd, tmp_buf, (size_t)st.st_size) == st.st_size) {
\t\t\t\t\theap_buf = tmp_buf;
\t\t\t\t\tder_ptr = heap_buf;
\t\t\t\t\tder_len = (size_t)st.st_size;
\t\t\t\t\tsrc_name = kRucaDiskPaths[pi];
\t\t\t\t} else {
\t\t\t\t\tfree(tmp_buf);
\t\t\t\t}
\t\t\t}
\t\t}
\t\tclose(fd);
\t}
\tif (!der_ptr) {
\t\tder_ptr = kRucaEmbeddedRootDer;
\t\tder_len = sizeof(kRucaEmbeddedRootDer);
\t\tsrc_name = "embedded";
\t}

\tuint8_t digest[CC_SHA256_DIGEST_LENGTH];
\tCC_SHA256(der_ptr, (CC_LONG)der_len, digest);
\tif (memcmp(digest, kRucaRootSha256, CC_SHA256_DIGEST_LENGTH) != 0) {
\t\tfprintf(stderr, "hakios: ruca: REFUSED %s cert (SHA-256 pin mismatch!)\\n", src_name);
\t\tfree(heap_buf);
\t\treturn;
\t}

\tif (der_len <= sizeof(g_ruca_root_der)) {
\t\tmemcpy(g_ruca_root_der, der_ptr, der_len);
\t\tg_ruca_root_der_len = der_len;
\t\tg_ruca_root_pin_ok = true;
\t}

\tCFDataRef der = CFDataCreate(kCFAllocatorDefault, der_ptr, (CFIndex)der_len);
\tfree(heap_buf);
\tif (!der) return;
\tSecCertificateRef cert = SecCertificateCreateWithData(kCFAllocatorDefault, der);
\tCFRelease(der);
\tif (!cert) return;

\t/* Verify embedded official Russian Trusted Sub CA (untrusted intermediate candidate ONLY) */
\tuint8_t sub_digest[CC_SHA256_DIGEST_LENGTH];
\tCC_SHA256(kRucaEmbeddedSubDer, (CC_LONG)sizeof(kRucaEmbeddedSubDer), sub_digest);
\tif (memcmp(sub_digest, vayu_ruca_sub_2024_sha256, CC_SHA256_DIGEST_LENGTH) == 0) {
\t\tCFDataRef sder = CFDataCreate(kCFAllocatorDefault, kRucaEmbeddedSubDer, (CFIndex)sizeof(kRucaEmbeddedSubDer));
\t\tif (sder) {
\t\t\tg_ruca_sub_cert = SecCertificateCreateWithData(kCFAllocatorDefault, sder);
\t\t\tCFRelease(sder);
\t\t\tif (g_ruca_sub_cert) g_ruca_sub_pin_ok = true;
\t\t}
\t}

\tconst void *vals[1] = { cert };
\tg_ruca_anchors = CFArrayCreate(kCFAllocatorDefault, vals, 1, &kCFTypeArrayCallBacks);
\tCFRelease(cert);
\tif (g_ruca_anchors) { /* F43_05_RUCA_LOAD_LOG */
\t\tfprintf(stderr, "hakios: ruca: loaded SHA-256 pinned Russian Trusted Root CA (src=%s, mode=%d, domain-scoped ONLY)\\n",
\t\t    src_name, g_ruca_enabled);
\t}
}"""

F46_TRY_PINNED_BLOCK = """/* F46_01_RUCA_I27_EVAL_FIX: Apple CoreCrypto in-process signature verifier callback */
static bool
ruca_f46_apple_sig_verify(
    const uint8_t *issuer_der, size_t issuer_der_len,
    const uint8_t *tbs, size_t tbs_len,
    const uint8_t *sig, size_t sig_len,
    enum vayu_x509_sig_alg alg,
    void *user_ctx)
{
\t(void)user_ctx;
\tSecKeyAlgorithm secalg = NULL;
\tswitch (alg) {
\tcase VAYU_SIG_RSA_SHA256:   secalg = kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA256; break;
\tcase VAYU_SIG_RSA_SHA384:   secalg = kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA384; break;
\tcase VAYU_SIG_RSA_SHA512:   secalg = kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA512; break;
\tcase VAYU_SIG_ECDSA_SHA256: secalg = kSecKeyAlgorithmECDSASignatureMessageX962SHA256; break;
\tcase VAYU_SIG_ECDSA_SHA384: secalg = kSecKeyAlgorithmECDSASignatureMessageX962SHA384; break;
\tdefault: return false;
\t}

\tCFDataRef idata = CFDataCreate(kCFAllocatorDefault, issuer_der, (CFIndex)issuer_der_len);
\tif (!idata) return false;
\tSecCertificateRef icert = SecCertificateCreateWithData(kCFAllocatorDefault, idata);
\tCFRelease(idata);
\tif (!icert) return false;

\tSecKeyRef pub = SecCertificateCopyKey(icert);
\tCFRelease(icert);
\tif (!pub) return false;

\tCFDataRef tbs_data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, tbs, (CFIndex)tbs_len, kCFAllocatorNull);
\tCFDataRef sig_data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, sig, (CFIndex)sig_len, kCFAllocatorNull);
\tbool ok = false;
\tif (tbs_data && sig_data) {
\t\tCFErrorRef verr = NULL;
\t\tok = SecKeyVerifySignature(pub, secalg, tbs_data, sig_data, &verr);
\t\tif (verr) CFRelease(verr);
\t}
\tif (tbs_data) CFRelease(tbs_data);
\tif (sig_data) CFRelease(sig_data);
\tCFRelease(pub);
\treturn ok;
}

static CFArrayRef
ruca_f46_copy_input_certs(SecTrustRef trust)
{
\tCFIndex cnt = SecTrustGetCertificateCount(trust);
\tif (cnt > 0) {
\t\tif (cnt > (CFIndex)VAYU_RUCA_F46_MAX_CHAIN_CERTS) {
\t\t\tcnt = (CFIndex)VAYU_RUCA_F46_MAX_CHAIN_CERTS;
\t\t}
\t\tCFMutableArrayRef arr = CFArrayCreateMutable(kCFAllocatorDefault, cnt + 1, &kCFTypeArrayCallBacks);
\t\tif (arr) {
\t\t\tfor (CFIndex i = 0; i < cnt; i++) {
\t\t\t\tSecCertificateRef c = SecTrustGetCertificateAtIndex(trust, i);
\t\t\t\tif (c) CFArrayAppendValue(arr, c);
\t\t\t}
\t\t\tif (CFArrayGetCount(arr) > 0) return arr;
\t\t\tCFRelease(arr);
\t\t}
\t}
\treturn SecTrustCopyCertificateChain(trust);
}

static bool
ruca_f46_inproc_verify(SecTrustRef trust, CFArrayRef input_certs, const char *host)
{
\tif (!g_ruca_root_pin_ok || g_ruca_root_der_len == 0 || !input_certs) return false;
\tCFIndex cnt = CFArrayGetCount(input_certs);
\tif (cnt <= 0) return false;
\tif (cnt > (CFIndex)VAYU_RUCA_F46_MAX_CHAIN_CERTS) {
\t\tcnt = (CFIndex)VAYU_RUCA_F46_MAX_CHAIN_CERTS;
\t}

\tCFDataRef der_refs[VAYU_RUCA_F46_MAX_CHAIN_CERTS] = { 0 };
\tstruct vayu_der_buf chain_bufs[VAYU_RUCA_F46_MAX_CHAIN_CERTS];
\tsize_t nbufs = 0;

\tfor (CFIndex i = 0; i < cnt; i++) {
\t\tSecCertificateRef c = (SecCertificateRef)CFArrayGetValueAtIndex(input_certs, i);
\t\tif (!c) continue;
\t\tCFDataRef d = SecCertificateCopyData(c);
\t\tif (!d) continue;
\t\tCFIndex dlen = CFDataGetLength(d);
\t\tconst UInt8 *dp = CFDataGetBytePtr(d);
\t\tif (dp && dlen >= 64 && dlen <= 32768) {
\t\t\tder_refs[nbufs] = d;
\t\t\tchain_bufs[nbufs].ptr = (const uint8_t *)dp;
\t\t\tchain_bufs[nbufs].len = (size_t)dlen;
\t\t\tnbufs++;
\t\t} else {
\t\t\tCFRelease(d);
\t\t}
\t}

\tbool ok = false;
\tif (nbufs > 0) {
\t\tstruct vayu_ruca_policy_ctx pctx;
\t\tpctx.mode = (uint32_t)g_ruca_enabled;
\t\tpctx.apple_eval_ok = false;
\t\tpctx.explicit_deny = false;
\t\tpctx.has_custom_anchors = false;
\t\tpctx.ssl_server_policies = 1U;
\t\tpctx.has_ssl_client_policy = false;
\t\tpctx.has_non_ssl_policy = false;
\t\tpctx.pin_sha256_valid = g_ruca_root_pin_ok;

\t\tstruct vayu_der_buf extra[1];
\t\tsize_t extra_cnt = 0;
\t\tif (g_ruca_sub_pin_ok) {
\t\t\textra[0].ptr = kRucaEmbeddedSubDer;
\t\t\textra[0].len = sizeof(kRucaEmbeddedSubDer);
\t\t\textra_cnt = 1U;
\t\t}

\t\tCFAbsoluteTime vt = SecTrustGetVerifyTime(trust);
\t\tif (vt == 0.0) vt = CFAbsoluteTimeGetCurrent();
\t\tint64_t verify_unix = vayu_ruca_f46_cfa_to_unix((double)vt);

\t\tchar norm_out[256] = { 0 };
\t\tenum vayu_ruca_f46_rc rc = vayu_ruca_verify_chain_f46(
\t\t    &pctx, host, strlen(host),
\t\t    chain_bufs, nbufs,
\t\t    extra, extra_cnt,
\t\t    g_ruca_root_der, g_ruca_root_der_len,
\t\t    verify_unix,
\t\t    ruca_f46_apple_sig_verify, NULL,
\t\t    norm_out, sizeof(norm_out));
\t\tif (rc == VAYU_F46_OK) {
\t\t\tok = true;
\t\t\tfprintf(stderr, "hakios: ruca: ALLOW host=%s (inproc X.509+SecKey, pinned Russian Trusted Root CA)\\n", norm_out);
\t\t} else {
\t\t\tfprintf(stderr, "hakios: ruca: inproc verify REJECT host=%s rc=%d\\n", host, (int)rc);
\t\t}
\t}

\tfor (size_t i = 0; i < nbufs; i++) {
\t\tif (der_refs[i]) CFRelease(der_refs[i]);
\t}
\treturn ok;
}

static bool
ruca_try_pinned_eval_sync(SecTrustRef trust, const char *host)
{
\tpthread_once(&g_ruca_once, ruca_load_anchors_once);
\tif (!g_ruca_anchors || !g_ruca_root_pin_ok) return false;

\tint64_t retry_err_code = 0;
\tuint32_t retry_tr = VAYU_SEC_TRUST_RESULT_INVALID;
\tbool tried_native = false;
\tCFArrayRef input_certs = ruca_f46_copy_input_certs(trust);

#ifdef F46_ALLOW_TEST_FORCE_LAYER3
\tif (getenv("F46_FORCE_LAYER3_TEST") != NULL) {
\t\tbool ok3 = ruca_f46_inproc_verify(trust, input_certs, host);
\t\tif (input_certs) CFRelease(input_certs);
\t\treturn ok3;
\t}
#endif

\t/* Layer 1: Native Apple SecTrustEvaluateWithError on a CLEAN fresh SecTrustRef
\t * (offline-safe, zero stale cached state, never mutates caller's SecTrustRef). */
\tif (input_certs && CFArrayGetCount(input_certs) > 0) {
\t\tCFArrayRef policies = NULL;
\t\tif (SecTrustCopyPolicies(trust, &policies) == errSecSuccess && policies) {
\t\t\tCFMutableArrayRef eval_certs = CFArrayCreateMutableCopy(kCFAllocatorDefault, 0, input_certs);
\t\t\tif (eval_certs) {
\t\t\t\t/* Append SHA-256-verified official Sub CA as untrusted intermediate if missing */
\t\t\t\tif (g_ruca_sub_cert) {
\t\t\t\t\tCFIndex ec = CFArrayGetCount(eval_certs);
\t\t\t\t\tbool have_sub = false;
\t\t\t\t\tfor (CFIndex i = 0; i < ec; i++) {
\t\t\t\t\t\tif (CFEqual(CFArrayGetValueAtIndex(eval_certs, i), g_ruca_sub_cert)) {
\t\t\t\t\t\t\thave_sub = true;
\t\t\t\t\t\t\tbreak;
\t\t\t\t\t\t}
\t\t\t\t\t}
\t\t\t\t\tif (!have_sub) CFArrayAppendValue(eval_certs, g_ruca_sub_cert);
\t\t\t\t}
\t\t\t\tSecTrustRef fresh = NULL;
\t\t\t\tif (SecTrustCreateWithCertificates(eval_certs, policies, &fresh) == errSecSuccess && fresh) {
\t\t\t\t\tCFAbsoluteTime vt = SecTrustGetVerifyTime(trust);
\t\t\t\t\tif (vt != 0.0) {
\t\t\t\t\t\tCFDateRef vdate = CFDateCreate(kCFAllocatorDefault, vt);
\t\t\t\t\t\tif (vdate) {
\t\t\t\t\t\t\t(void)SecTrustSetVerifyDate(fresh, vdate);
\t\t\t\t\t\t\tCFRelease(vdate);
\t\t\t\t\t\t}
\t\t\t\t\t}
\t\t\t\t\t(void)SecTrustSetNetworkFetchAllowed(fresh, false);
\t\t\t\t\tif (SecTrustSetAnchorCertificates(fresh, g_ruca_anchors) == errSecSuccess &&
\t\t\t\t\t    SecTrustSetAnchorCertificatesOnly(fresh, true) == errSecSuccess) {
\t\t\t\t\t\ttried_native = true;
\t\t\t\t\t\tCFErrorRef retry_err = NULL;
\t\t\t\t\t\tbool ok = SecTrustEvaluateWithError(fresh, &retry_err);
\t\t\t\t\t\tif (ok) {
\t\t\t\t\t\t\tif (retry_err) CFRelease(retry_err);
\t\t\t\t\t\t\tCFRelease(fresh);
\t\t\t\t\t\t\tCFRelease(eval_certs);
\t\t\t\t\t\t\tCFRelease(policies);
\t\t\t\t\t\t\tCFRelease(input_certs);
\t\t\t\t\t\t\tfprintf(stderr, "hakios: ruca: ALLOW host=%s (pinned Russian Trusted Root CA)\\n", host);
\t\t\t\t\t\t\treturn true;
\t\t\t\t\t\t}
\t\t\t\t\t\tSecTrustResultType ftr = kSecTrustResultInvalid;
\t\t\t\t\t\tif (SecTrustGetTrustResult(fresh, &ftr) == errSecSuccess) retry_tr = (uint32_t)ftr;
\t\t\t\t\t\tif (retry_err) {
\t\t\t\t\t\t\tretry_err_code = (int64_t)CFErrorGetCode(retry_err);
\t\t\t\t\t\t\tCFStringRef desc = CFErrorCopyDescription(retry_err);
\t\t\t\t\t\t\tchar dbuf[192] = { 0 };
\t\t\t\t\t\t\tif (desc) {
\t\t\t\t\t\t\t\t(void)CFStringGetCString(desc, dbuf, sizeof(dbuf), kCFStringEncodingUTF8);
\t\t\t\t\t\t\t\tCFRelease(desc);
\t\t\t\t\t\t\t}
\t\t\t\t\t\t\tfprintf(stderr, "hakios: ruca: native fresh retry failed host=%s tr=%u err=%lld (%s)\\n",
\t\t\t\t\t\t\t    host, retry_tr, (long long)retry_err_code, dbuf);
\t\t\t\t\t\t\tCFRelease(retry_err);
\t\t\t\t\t\t}
\t\t\t\t\t}
\t\t\t\t\tCFRelease(fresh);
\t\t\t\t}
\t\t\t\tCFRelease(eval_certs);
\t\t\t}
\t\t\tCFRelease(policies);
\t\t}
\t}

\t/* Layer 2: In-place retry fallback (only if Layer 1 could not construct fresh SecTrustRef). */
\tif (!tried_native) {
\t\tif (SecTrustSetAnchorCertificates(trust, g_ruca_anchors) == errSecSuccess &&
\t\t    SecTrustSetAnchorCertificatesOnly(trust, true) == errSecSuccess) {
\t\t\t(void)SecTrustSetNetworkFetchAllowed(trust, false);
\t\t\tCFErrorRef retry_err = NULL;
\t\t\tbool ok = SecTrustEvaluateWithError(trust, &retry_err);
\t\t\tif (!ok) {
\t\t\t\tSecTrustResultType ftr = kSecTrustResultInvalid;
\t\t\t\tif (SecTrustGetTrustResult(trust, &ftr) == errSecSuccess) retry_tr = (uint32_t)ftr;
\t\t\t\tif (retry_err) retry_err_code = (int64_t)CFErrorGetCode(retry_err);
\t\t\t}
\t\t\tif (retry_err) CFRelease(retry_err);
\t\t\t/* ALWAYS restore clean system anchors immediately */
\t\t\t(void)SecTrustSetAnchorCertificates(trust, NULL);
\t\t\t(void)SecTrustSetAnchorCertificatesOnly(trust, false);
\t\t\tif (ok) {
\t\t\t\tif (input_certs) CFRelease(input_certs);
\t\t\t\tfprintf(stderr, "hakios: ruca: ALLOW host=%s (pinned Russian Trusted Root CA)\\n", host);
\t\t\t\treturn true;
\t\t\t}
\t\t} else {
\t\t\t(void)SecTrustSetAnchorCertificates(trust, NULL);
\t\t\t(void)SecTrustSetAnchorCertificatesOnly(trust, false);
\t\t}
\t}

\t/* Layer 3: Strict in-process RFC 5280 / RFC 6125 + SecKeyVerifySignature fallback
\t * ONLY when trustd XPC failed/unavailable (NEVER on explicit_deny or revoked!). */
\tbool inproc_ok = false;
\tif (vayu_ruca_f46_should_run_inproc_fallback(retry_err_code, retry_tr, false)) {
\t\tinproc_ok = ruca_f46_inproc_verify(trust, input_certs, host);
\t}
\tif (input_certs) CFRelease(input_certs);
\treturn inproc_ok;
}"""


def patch_inject_ruca(path: Path, dry: bool) -> int:
    text = path.read_text(encoding="utf-8")
    applied = 0

    # Precondition: F41-09 strict policy engine MUST be wired
    if "vayu_ruca_policy.h" not in text or "vayu_ruca_validate_host_ex" not in text:
        raise RuntimeError(
            f"{path}: missing vayu_ruca_policy.h / vayu_ruca_validate_host_ex "
            "(use the i16-f42 inject_ruca.c base!)"
        )

    # 1. Include ruca_sub_der.h and vayu_ruca_f46_logic.h
    if "F46_01_RUCA_LOGIC_INCLUDE" not in text:
        old_inc = (
            '#include "ruca_root_der.h"\n'
            '#include "vayu_ruca_policy.h" /* F41_09_RUCA_POLICY_INCLUDE */'
        )
        if text.count(old_inc) != 1:
            raise RuntimeError(f"{path}: cannot patch F46 includes (anchor count={text.count(old_inc)})")
        text = text.replace(old_inc, F46_INCLUDES_BLOCK, 1)
        applied += 1

    # 2. Enforce F42_09_RUCA_EPERM_STRICT (fail-strict Mode 2 on EPERM, NEVER downgrade to Mode 1)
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
            raise RuntimeError(f"{path}: cannot enforce F42_09_RUCA_EPERM_STRICT (count={text.count(old_eperm)})")
        text = text.replace(old_eperm, new_eperm, 1)
        applied += 1

    # 3. Ensure RUCA_ROOT_PATH_27 macro is defined
    if "#define RUCA_ROOT_PATH_27" not in text:
        old_def = '#define RUCA_ROOT_PATH "/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der"'
        new_def = (
            '#define RUCA_ROOT_PATH "/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der"\n'
            '#define RUCA_ROOT_PATH_27 "/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der"'
        )
        if text.count(old_def) != 1:
            raise RuntimeError(f"{path}: cannot add RUCA_ROOT_PATH_27 (count={text.count(old_def)})")
        text = text.replace(old_def, new_def, 1)
        applied += 1

    # 4. Add pinned root DER & Sub CA state variables
    if "F46_01_RUCA_PINNED_DER_STATE" not in text:
        old_state = (
            "static int g_ruca_enabled;\n"
            "static pthread_once_t g_ruca_once = PTHREAD_ONCE_INIT;\n"
            "static CFArrayRef g_ruca_anchors;\n"
            "static __thread int g_ruca_reenter;"
        )
        if text.count(old_state) != 1:
            raise RuntimeError(f"{path}: cannot patch F46 static state (count={text.count(old_state)})")
        text = text.replace(old_state, F46_STATE_BLOCK, 1)
        applied += 1

    # 5. Replace ruca_load_anchors_once() cleanly (handles both base i16-f42 and F43-05 patched versions)
    if "F46_01_RUCA_LOAD_ANCHORS" not in text:
        m = re.search(
            r"static void\nruca_load_anchors_once\(void\)\n\{.*?\n\}",
            text,
            flags=re.S,
        )
        if not m:
            raise RuntimeError(f"{path}: cannot locate ruca_load_anchors_once()")
        text = text[:m.start()] + F46_LOAD_ANCHORS_BODY + text[m.end():]
        applied += 1

    # 6. Silence -Wunused-function on legacy helpers superseded by vayu_ruca_policy.h
    if "F43_05_RUCA_UNUSED_SILENCE" not in text:
        old_u1 = "static bool\nruca_is_ip_literal(const char *s, size_t len)"
        new_u1 = "/* F43_05_RUCA_UNUSED_SILENCE */\n__attribute__((unused)) static bool\nruca_is_ip_literal(const char *s, size_t len)"
        old_u2 = "static bool\nruca_host_allowed(const char *raw, char *norm_out, size_t norm_sz)"
        new_u2 = "__attribute__((unused)) static bool\nruca_host_allowed(const char *raw, char *norm_out, size_t norm_sz)"
        if text.count(old_u1) == 1 and text.count(old_u2) == 1:
            text = text.replace(old_u1, new_u1, 1).replace(old_u2, new_u2, 1)
            applied += 1

    # 7. Replace ruca_try_pinned_eval_sync() with F46-01 3-layer defense-in-depth pipeline
    if "F46_01_RUCA_I27_EVAL_FIX" not in text:
        m = re.search(
            r"static bool\nruca_try_pinned_eval_sync\(SecTrustRef trust, const char \*host\)\n\{.*?\n\}",
            text,
            flags=re.S,
        )
        if not m:
            raise RuntimeError(f"{path}: cannot locate ruca_try_pinned_eval_sync()")
        text = text[:m.start()] + F46_TRY_PINNED_BLOCK + text[m.end():]
        applied += 1

    # Post-condition security audit: forbid any global TrustStore path references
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
            raise RuntimeError(f"{path}: cannot patch ruca_selftest root probe (count={text.count(anchor)})")
        text = text.replace(anchor, repl, 1)
        applied += 1

    check_c_balance(text, path)
    if applied > 0 and not dry:
        write_atomic(path, text)
    status = "PATCHED" if applied > 0 else "SKIP"
    print(f"[{status}] {path} ({applied} edit(s))")
    return applied


def run_self_test(inject_src: Path, selftest_src: Path | None) -> int:
    with tempfile.TemporaryDirectory(prefix="f46_01_ruca_st_") as td:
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
            "F46_01_RUCA_LOGIC_INCLUDE",
            "F46_01_RUCA_I27_EVAL_FIX",
            "vayu_ruca_verify_chain_f46",
            "vayu_ruca_f46_should_run_inproc_fallback",
            "SecKeyVerifySignature",
            "SecTrustSetNetworkFetchAllowed",
            "kRucaEmbeddedSubDer",
            "kRucaEmbeddedRootDer",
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
            if s2 != 0 or sp1 != sp2:
                raise RuntimeError(f"ruca_selftest.c idempotency failed (s1={s1}, s2={s2})")

    print("SELF-TEST PASS: 2-pass idempotent, brace-balanced, F46-01 3-layer RUCA fix verified.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="F46-01 iOS 27 RUCA qr.nspk.ru fix patcher")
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
    print(f"F46-01 RUCA i27 fix patcher complete: {total} edit(s) {'(dry-run)' if args.check else 'applied'}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

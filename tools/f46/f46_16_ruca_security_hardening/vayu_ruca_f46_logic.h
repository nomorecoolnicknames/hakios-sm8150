/*
 * vayu_ruca_f46_logic.h -- Hardened v3 Freestanding C11 X.509 v3 DER Parser,
 * RFC 6125 SAN Hostname Matcher, Dual-Pass Revocation/Deny Gate, and
 * Cryptographic Chain Verification State Machine for Domain-Scoped Russian
 * Trusted Root CA (Track F46-16, superseding F46-01).
 *
 * SECURITY CONTRACT ("серты минцифры пусть ТОЛЬКО на российские сервисы работают"):
 *   1. ALWAYS runs vayu_ruca_should_try_fallback() (vayu_ruca_policy.h) FIRST:
 *      - Mode 0 (off) -> REJECT.
 *      - Mode 2 (vayu_ruca_scoped=2, fail-strict default on Seatbelt EPERM) ->
 *        ONLY explicit Russian gov/bank/NSPK/Mir allowlist (*.nspk.ru,
 *        *.gosuslugi.ru, *.sberbank.ru, ...). ALWAYS REJECTS google.com,
 *        telegram.org, apple.com, evilnspk.ru, qr.nspk.ru.evil.com, google.ru,
 *        random.ru, 1.1.1.1, BasicX509, clientAuth, custom-pin, explicit-deny!
 *      - Mode 1 (vayu_ruca_scoped=1) -> allowed RU TLDs minus global-brand
 *        anti-MITM denylist.
 *   2. NEVER weakens cryptography: verifies strict X.509 v3 DER structure,
 *      NotBefore <= verifyTime <= NotAfter, BasicConstraints (leaf CA=false,
 *      issuers CA=true + pathLenConstraint), strict KeyUsage (root & issuers
 *      MUST carry KeyUsage + keyCertSign; leaf !keyCertSign, !cRLSign, and if
 *      present MUST assert digitalSignature or keyEncipherment), strict EKU
 *      (leaf MUST explicitly assert id-kp-serverAuth and MUST NOT carry
 *      anyExtendedKeyUsage; intermediate CA with EKU MUST permit serverAuth),
 *      RFC 6125 SAN dNSName match, exact Issuer->Subject DER DN chaining,
 *      unrecognized critical extension fail-closed rejection, AND cryptographic
 *      signature verification (RSA-SHA256/384/512 or ECDSA-SHA256/384 via
 *      callback -- Apple SecKeyVerifySignature on iOS 16.5/27, OpenSSL
 *      EVP_DigestVerify on host) terminating strictly at the 32-byte
 *      SHA-256-pinned Russian Trusted Root CA!
 *   3. NEVER overrides explicit kSecTrustResultDeny, errSecTrustSettingDeny
 *      (-67654), errSecCertificateRevoked (-67820), errSecCertificateSuspended
 *      (-67821), CSSMERR_TP_CERT_REVOKED (-2147409652), or invalid/incomplete
 *      revocation responses from EITHER Pass-1 (online trustd) OR Layer-1
 *      (offline fresh SecTrustRef)!
 *   4. NEVER touches global TrustStore, .mobileconfig, /trustd/, or /Keychains/.
 *
 * Pure C11 freestanding header: zero libc/heap/CoreFoundation dependencies.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _VAYU_RUCA_F46_LOGIC_H_
#define _VAYU_RUCA_F46_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vayu_ruca_policy.h"

#define VAYU_RUCA_F46_LOGIC_VERSION 3U

/* Apple CFAbsoluteTime epoch (2001-01-01T00:00:00Z) offset from Unix epoch (1970-01-01T00:00:00Z) */
#define VAYU_RUCA_CFA_TO_UNIX_OFFSET  978307200LL

/* Maximum chain depth (leaf -> up to 3 intermediates -> pinned root) */
#define VAYU_RUCA_F46_MAX_CHAIN_CERTS 8U
#define VAYU_RUCA_F46_MAX_INTERM_HOPS 3U

/* Official Russian Trusted Sub CA (serial=0x1005, 2024-07-15 .. 2029-07-19) SHA-256 pin.
 * Used ONLY as an untrusted intermediate candidate (its signature MUST still verify
 * against the SHA-256-pinned Russian Trusted Root CA). */
static const uint8_t vayu_ruca_sub_2024_sha256[32] = {
	0x21, 0x55, 0x78, 0x50, 0x36, 0xc9, 0x00, 0xdb,
	0xb5, 0xf1, 0xbb, 0x2a, 0x15, 0x69, 0xc8, 0x0c,
	0x55, 0x59, 0x5b, 0xd6, 0xbf, 0x94, 0x86, 0x7a,
	0x29, 0xbb, 0xdd, 0xbc, 0x7d, 0x88, 0xa3, 0xf2
};

/* Apple Security.framework trust result constants (SecTrust.h) */
#define VAYU_SEC_TRUST_RESULT_INVALID      0U
#define VAYU_SEC_TRUST_RESULT_PROCEED      1U
#define VAYU_SEC_TRUST_RESULT_DENY         3U
#define VAYU_SEC_TRUST_RESULT_UNSPECIFIED  4U
#define VAYU_SEC_TRUST_RESULT_RECOVERABLE  5U
#define VAYU_SEC_TRUST_RESULT_FATAL        6U
#define VAYU_SEC_TRUST_RESULT_OTHER_ERROR  7U

/*
 * Apple Security.framework revocation & explicit-deny error codes.
 * Verified verbatim against real Xcode iPhoneOS27.2.sdk/.../Security.framework/Headers/SecBase.h
 * and MacOSX27.2.sdk/.../Security.framework/Headers/cssmerr.h (and _Static_assert checked at
 * compile time in inject_ruca.c):
 *   SecBase.h:439  errSecOCSPBadResponse                = -67630
 *   SecBase.h:444  errSecIncompleteCertRevocationCheck  = -67635
 *   SecBase.h:446  errSecOCSPNotTrustedToAnchor         = -67637
 *   SecBase.h:448  errSecOCSPSignatureError             = -67639
 *   SecBase.h:455  errSecOCSPResponseNonceMismatch      = -67646
 *   SecBase.h:463  errSecTrustSettingDeny               = -67654
 *   SecBase.h:629  errSecCertificateRevoked             = -67820
 *   SecBase.h:630  errSecCertificateSuspended           = -67821
 *   SecBase.h:836  errSSLPeerCertRevoked                = -9827
 *   SecBase.h:883  errSSLBadCertificateStatusResponse   = -9862
 *   cssmerr.h:427  CSSMERR_TP_CERT_REVOKED              = -2147409652
 *   cssmerr.h:428  CSSMERR_TP_CERT_SUSPENDED            = -2147409651
 *
 * NOTE: -67653 is errSecResourceSignBadExtKeyUsage (SecBase.h:462), NOT revoked!
 */
#define VAYU_ERR_SEC_CERT_REVOKED               (-67820LL)
#define VAYU_ERR_SEC_CERT_SUSPENDED             (-67821LL)
#define VAYU_ERR_SEC_TRUST_SETTING_DENY         (-67654LL)
#define VAYU_ERR_SEC_INCOMPLETE_REVOCATION      (-67635LL)
#define VAYU_ERR_SEC_OCSP_BAD_RESPONSE          (-67630LL)
#define VAYU_ERR_SEC_OCSP_NOT_TRUSTED           (-67637LL)
#define VAYU_ERR_SEC_OCSP_SIG_ERROR             (-67639LL)
#define VAYU_ERR_SEC_OCSP_NONCE_MISMATCH        (-67646LL)
#define VAYU_ERR_SSL_PEER_CERT_REVOKED          (-9827LL)
#define VAYU_ERR_SSL_BAD_CERT_STATUS_RESPONSE   (-9862LL)
#define VAYU_CSSMERR_TP_CERT_REVOKED            (-2147409652LL)
#define VAYU_CSSMERR_TP_CERT_SUSPENDED          (-2147409651LL)

enum vayu_x509_sig_alg {
	VAYU_SIG_UNSUPPORTED = 0,
	VAYU_SIG_RSA_SHA256  = 1,
	VAYU_SIG_RSA_SHA384  = 2,
	VAYU_SIG_RSA_SHA512  = 3,
	VAYU_SIG_ECDSA_SHA256 = 4,
	VAYU_SIG_ECDSA_SHA384 = 5,
};

enum vayu_ruca_f46_rc {
	VAYU_F46_OK = 0,
	VAYU_F46_ERR_POLICY = 1,
	VAYU_F46_ERR_ARGS = 2,
	VAYU_F46_ERR_ROOT_PIN = 3,
	VAYU_F46_ERR_ROOT_PARSE = 4,
	VAYU_F46_ERR_ROOT_INVALID_CA = 5,
	VAYU_F46_ERR_ROOT_EXPIRED = 6,
	VAYU_F46_ERR_LEAF_PARSE = 7,
	VAYU_F46_ERR_LEAF_IS_CA = 8,
	VAYU_F46_ERR_LEAF_EXPIRED = 9,
	VAYU_F46_ERR_LEAF_EKU = 10,
	VAYU_F46_ERR_LEAF_KEY_USAGE = 11,
	VAYU_F46_ERR_HOST_MISMATCH = 12,
	VAYU_F46_ERR_SIG_ALG = 13,
	VAYU_F46_ERR_NO_ISSUER = 14,
	VAYU_F46_ERR_SIG_VERIFY = 15,
	VAYU_F46_ERR_PATHLEN = 16,
	VAYU_F46_ERR_DEPTH = 17,
};

struct vayu_der_tlv {
	uint8_t        tag;
	const uint8_t *tlv_ptr;
	size_t         tlv_len;
	const uint8_t *val_ptr;
	size_t         val_len;
};

struct vayu_x509_cert {
	const uint8_t         *der_ptr;
	size_t                 der_len;
	const uint8_t         *tbs_ptr;
	size_t                 tbs_len;
	const uint8_t         *sig_ptr;
	size_t                 sig_len;
	enum vayu_x509_sig_alg sig_alg;
	uint32_t               version; /* 0=v1, 1=v2, 2=v3 */
	const uint8_t         *issuer_ptr;
	size_t                 issuer_len;
	const uint8_t         *subject_ptr;
	size_t                 subject_len;
	int64_t                not_before_unix;
	int64_t                not_after_unix;
	bool                   has_basic_constraints;
	bool                   is_ca;
	bool                   has_pathlen;
	uint32_t               pathlen;
	bool                   has_key_usage;
	bool                   ku_digital_signature;
	bool                   ku_key_encipherment;
	bool                   ku_key_cert_sign;
	bool                   ku_crl_sign;
	bool                   has_eku;
	bool                   eku_server_auth; /* STRICT: id-kp-serverAuth (1.3.6.1.5.5.7.3.1) ONLY */
	bool                   eku_any;         /* id-kp-anyExtendedKeyUsage (2.5.29.37.0) */
	bool                   has_san;
	const uint8_t         *san_ptr; /* inner bytes of SAN SEQUENCE */
	size_t                 san_len;
};

struct vayu_der_buf {
	const uint8_t *ptr;
	size_t         len;
};

/*
 * Cryptographic signature verification callback.
 * Implementations MUST verify `sig[0..sig_len)` over `tbs[0..tbs_len)` using the
 * public key extracted from `issuer_der[0..issuer_der_len)` and `alg`.
 */
typedef bool (*vayu_ruca_sig_verify_fn)(
    const uint8_t *issuer_der, size_t issuer_der_len,
    const uint8_t *tbs, size_t tbs_len,
    const uint8_t *sig, size_t sig_len,
    enum vayu_x509_sig_alg alg,
    void *user_ctx);

/* =========================================================================
 * Helper utilities (freestanding, zero libc dependencies)
 * ========================================================================= */

static inline bool
vayu_u8_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (a[i] != b[i]) return false;
	}
	return true;
}

static inline int64_t
vayu_ruca_f46_cfa_to_unix(double cfa_time)
{
	/* Reject NaN or wildly out-of-range dates */
	if (!(cfa_time >= -62135596800.0 && cfa_time <= 253402300799.0)) {
		return 0;
	}
	return (int64_t)cfa_time + VAYU_RUCA_CFA_TO_UNIX_OFFSET;
}

/*
 * Return true iff `err_code` indicates certificate revocation, suspension,
 * explicit user/system trust-setting deny, or a hard/invalid revocation check
 * failure that MUST NEVER be bypassed by offline retry or Layer 3 in-process
 * verification.
 */
static inline bool
vayu_ruca_f46_is_hard_block_err(int64_t err_code)
{
	switch (err_code) {
	case VAYU_ERR_SEC_CERT_REVOKED:
	case VAYU_ERR_SEC_CERT_SUSPENDED:
	case VAYU_ERR_SEC_TRUST_SETTING_DENY:
	case VAYU_ERR_SEC_INCOMPLETE_REVOCATION:
	case VAYU_ERR_SEC_OCSP_BAD_RESPONSE:
	case VAYU_ERR_SEC_OCSP_NOT_TRUSTED:
	case VAYU_ERR_SEC_OCSP_SIG_ERROR:
	case VAYU_ERR_SEC_OCSP_NONCE_MISMATCH:
	case VAYU_ERR_SSL_PEER_CERT_REVOKED:
	case VAYU_ERR_SSL_BAD_CERT_STATUS_RESPONSE:
	case VAYU_CSSMERR_TP_CERT_REVOKED:
	case VAYU_CSSMERR_TP_CERT_SUSPENDED:
		return true;
	default:
		return false;
	}
}

/*
 * Pass-1 gate: check native Apple trustd evaluation result BEFORE attempting
 * ANY pinned Russian CA fallback (Layer 1, Layer 2, or Layer 3).
 * If Pass-1 reported kSecTrustResultDeny, revocation, suspension, explicit
 * trust-setting deny, or invalid revocation response, NEVER retry offline!
 */
static inline bool
vayu_ruca_f46_pass1_allows_retry(int64_t orig_err_code, uint32_t orig_trust_result)
{
	if (orig_trust_result == VAYU_SEC_TRUST_RESULT_DENY) return false;
	if (vayu_ruca_f46_is_hard_block_err(orig_err_code)) return false;
	return true;
}

/*
 * Dual-pass gate for Layer 3 in-process cryptographic verification after native
 * trustd retry failed: checks BOTH Pass-1 (orig_err_code, orig_trust_result)
 * AND Layer-1 (retry_err_code, retry_trust_result) plus explicit_deny.
 * NEVER bypasses explicit kSecTrustResultDeny, errSecTrustSettingDeny (-67654),
 * errSecCertificateRevoked (-67820), or invalid revocation responses!
 */
static inline bool
vayu_ruca_f46_should_run_inproc_fallback(
    int64_t orig_err_code, uint32_t orig_trust_result,
    int64_t retry_err_code, uint32_t retry_trust_result,
    bool explicit_deny)
{
	if (explicit_deny) return false;
	if (!vayu_ruca_f46_pass1_allows_retry(orig_err_code, orig_trust_result)) return false;
	if (retry_trust_result == VAYU_SEC_TRUST_RESULT_DENY) return false;
	if (vayu_ruca_f46_is_hard_block_err(retry_err_code)) return false;
	return true;
}

/* =========================================================================
 * Strict ASN.1 DER TLV Parser
 * ========================================================================= */

static inline bool
vayu_der_read_tlv(const uint8_t *buf, size_t buf_len, size_t *pos,
    struct vayu_der_tlv *out)
{
	if (buf == NULL || pos == NULL || out == NULL || *pos >= buf_len) {
		return false;
	}
	size_t start = *pos;
	size_t cur = start;
	uint8_t tag = buf[cur++];
	/* Reject high-tag-number multi-byte tags (unused in X.509 v3 cert structure) */
	if ((tag & 0x1fU) == 0x1fU) {
		return false;
	}
	if (cur >= buf_len) return false;

	uint8_t lb = buf[cur++];
	size_t vlen = 0;
	if (lb < 0x80U) {
		vlen = (size_t)lb;
	} else {
		uint8_t nbytes = (uint8_t)(lb & 0x7fU);
		/* Reject BER indefinite length (0x80) and > 4-byte lengths */
		if (nbytes == 0U || nbytes > 4U || (size_t)nbytes > buf_len - cur) {
			return false;
		}
		/* Strict DER minimal length encoding: no leading 0x00 byte */
		if (buf[cur] == 0x00U) {
			return false;
		}
		for (uint8_t i = 0; i < nbytes; i++) {
			vlen = (vlen << 8) | (size_t)buf[cur++];
		}
		/* Strict DER minimal length: must not use long form for < 128 */
		if (vlen < 0x80U) {
			return false;
		}
	}

	if (vlen > buf_len - cur) {
		return false;
	}

	out->tag = tag;
	out->tlv_ptr = buf + start;
	out->tlv_len = (cur - start) + vlen;
	out->val_ptr = buf + cur;
	out->val_len = vlen;
	*pos = cur + vlen;
	return true;
}

/* =========================================================================
 * Strict ASN.1 UTCTime / GeneralizedTime -> Unix Epoch Seconds
 * ========================================================================= */

static inline bool
vayu_parse_2digits(const uint8_t *p, uint32_t *out)
{
	if (p[0] < (uint8_t)'0' || p[0] > (uint8_t)'9' ||
	    p[1] < (uint8_t)'0' || p[1] > (uint8_t)'9') {
		return false;
	}
	*out = (uint32_t)(p[0] - (uint8_t)'0') * 10U + (uint32_t)(p[1] - (uint8_t)'0');
	return true;
}

static inline bool
vayu_is_leap_year(uint32_t y)
{
	return ((y % 4U == 0U) && (y % 100U != 0U)) || (y % 400U == 0U);
}

static inline uint32_t
vayu_days_in_month(uint32_t y, uint32_t m)
{
	static const uint8_t kDim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	if (m < 1U || m > 12U) return 0U;
	if (m == 2U && vayu_is_leap_year(y)) return 29U;
	return (uint32_t)kDim[m - 1U];
}

/* Howard Hinnant's exact civil-date to days-since-1970-01-01 algorithm */
static inline int64_t
vayu_days_from_civil(int64_t y, uint32_t m, uint32_t d)
{
	y -= (m <= 2U) ? 1 : 0;
	int64_t era = (y >= 0 ? y : y - 399) / 400;
	uint32_t yoe = (uint32_t)(y - era * 400);
	uint32_t doy = (153U * (m + (m > 2U ? (uint32_t)-3 : 9U)) + 2U) / 5U + d - 1U;
	uint32_t doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
	return era * 146097LL + (int64_t)doe - 719468LL;
}

static inline bool
vayu_x509_parse_time(const struct vayu_der_tlv *tlv, int64_t *unix_out)
{
	if (tlv == NULL || unix_out == NULL || tlv->val_ptr == NULL) return false;
	const uint8_t *p = tlv->val_ptr;
	uint32_t year = 0, mon = 0, day = 0, hr = 0, mn = 0, sc = 0;

	if (tlv->tag == 0x17U) { /* UTCTime: YYMMDDHHMMSSZ */
		if (tlv->val_len != 13U || p[12] != (uint8_t)'Z') return false;
		uint32_t yy = 0;
		if (!vayu_parse_2digits(p + 0, &yy) ||
		    !vayu_parse_2digits(p + 2, &mon) ||
		    !vayu_parse_2digits(p + 4, &day) ||
		    !vayu_parse_2digits(p + 6, &hr) ||
		    !vayu_parse_2digits(p + 8, &mn) ||
		    !vayu_parse_2digits(p + 10, &sc)) {
			return false;
		}
		/* RFC 5280 §4.1.2.5.1 pivot */
		year = (yy >= 50U) ? (1900U + yy) : (2000U + yy);
	} else if (tlv->tag == 0x18U) { /* GeneralizedTime: YYYYMMDDHHMMSSZ */
		if (tlv->val_len != 15U || p[14] != (uint8_t)'Z') return false;
		uint32_t hi = 0, lo = 0;
		if (!vayu_parse_2digits(p + 0, &hi) ||
		    !vayu_parse_2digits(p + 2, &lo) ||
		    !vayu_parse_2digits(p + 4, &mon) ||
		    !vayu_parse_2digits(p + 6, &day) ||
		    !vayu_parse_2digits(p + 8, &hr) ||
		    !vayu_parse_2digits(p + 10, &mn) ||
		    !vayu_parse_2digits(p + 12, &sc)) {
			return false;
		}
		year = hi * 100U + lo;
		if (year < 1970U || year > 2999U) return false;
	} else {
		return false;
	}

	if (mon < 1U || mon > 12U) return false;
	uint32_t dim = vayu_days_in_month(year, mon);
	if (day < 1U || day > dim) return false;
	if (hr > 23U || mn > 59U || sc > 59U) return false;

	int64_t days = vayu_days_from_civil((int64_t)year, mon, day);
	*unix_out = days * 86400LL + (int64_t)hr * 3600LL + (int64_t)mn * 60LL + (int64_t)sc;
	return true;
}

/* =========================================================================
 * Signature Algorithm OID Matching (Strong Algorithms Only: SHA-256/384/512)
 * ========================================================================= */

static inline enum vayu_x509_sig_alg
vayu_x509_parse_sig_alg(const struct vayu_der_tlv *alg_seq)
{
	static const uint8_t kOidRsaSha256[9]   = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b };
	static const uint8_t kOidRsaSha384[9]   = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0c };
	static const uint8_t kOidRsaSha512[9]   = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0d };
	static const uint8_t kOidEcdsaSha256[8] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02 };
	static const uint8_t kOidEcdsaSha384[8] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x03 };

	if (alg_seq == NULL || alg_seq->tag != 0x30U) return VAYU_SIG_UNSUPPORTED;
	size_t pos = 0;
	struct vayu_der_tlv oid;
	if (!vayu_der_read_tlv(alg_seq->val_ptr, alg_seq->val_len, &pos, &oid) || oid.tag != 0x06U) {
		return VAYU_SIG_UNSUPPORTED;
	}
	if (oid.val_len == sizeof(kOidRsaSha256) && vayu_u8_eq(oid.val_ptr, kOidRsaSha256, sizeof(kOidRsaSha256))) {
		return VAYU_SIG_RSA_SHA256;
	}
	if (oid.val_len == sizeof(kOidRsaSha384) && vayu_u8_eq(oid.val_ptr, kOidRsaSha384, sizeof(kOidRsaSha384))) {
		return VAYU_SIG_RSA_SHA384;
	}
	if (oid.val_len == sizeof(kOidRsaSha512) && vayu_u8_eq(oid.val_ptr, kOidRsaSha512, sizeof(kOidRsaSha512))) {
		return VAYU_SIG_RSA_SHA512;
	}
	if (oid.val_len == sizeof(kOidEcdsaSha256) && vayu_u8_eq(oid.val_ptr, kOidEcdsaSha256, sizeof(kOidEcdsaSha256))) {
		return VAYU_SIG_ECDSA_SHA256;
	}
	if (oid.val_len == sizeof(kOidEcdsaSha384) && vayu_u8_eq(oid.val_ptr, kOidEcdsaSha384, sizeof(kOidEcdsaSha384))) {
		return VAYU_SIG_ECDSA_SHA384;
	}
	return VAYU_SIG_UNSUPPORTED;
}

/* =========================================================================
 * X.509 v3 Extensions Parser
 * ========================================================================= */

static inline bool
vayu_x509_parse_extensions(const uint8_t *exts_val, size_t exts_len,
    struct vayu_x509_cert *cert)
{
	/* Extension OIDs (DER value bytes) */
	static const uint8_t kOidBasicConstraints[3] = { 0x55, 0x1d, 0x13 }; /* 2.5.29.19 */
	static const uint8_t kOidKeyUsage[3]         = { 0x55, 0x1d, 0x0f }; /* 2.5.29.15 */
	static const uint8_t kOidExtKeyUsage[3]      = { 0x55, 0x1d, 0x25 }; /* 2.5.29.37 */
	static const uint8_t kOidSan[3]              = { 0x55, 0x1d, 0x11 }; /* 2.5.29.17 */
	static const uint8_t kOidCertPolicies[3]     = { 0x55, 0x1d, 0x20 }; /* 2.5.29.32 */
	/* EKU purpose OIDs */
	static const uint8_t kOidEkuServerAuth[8]    = { 0x2b, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01 };
	static const uint8_t kOidEkuAny[4]           = { 0x55, 0x1d, 0x25, 0x00 };

	size_t outer_pos = 0;
	struct vayu_der_tlv seq;
	if (!vayu_der_read_tlv(exts_val, exts_len, &outer_pos, &seq) ||
	    seq.tag != 0x30U || outer_pos != exts_len) {
		return false;
	}

	size_t pos = 0;
	while (pos < seq.val_len) {
		struct vayu_der_tlv ext;
		if (!vayu_der_read_tlv(seq.val_ptr, seq.val_len, &pos, &ext) || ext.tag != 0x30U) {
			return false;
		}
		size_t epos = 0;
		struct vayu_der_tlv oid, nxt, oct;
		if (!vayu_der_read_tlv(ext.val_ptr, ext.val_len, &epos, &oid) || oid.tag != 0x06U) {
			return false;
		}
		bool critical = false;
		if (!vayu_der_read_tlv(ext.val_ptr, ext.val_len, &epos, &nxt)) {
			return false;
		}
		if (nxt.tag == 0x01U) { /* BOOLEAN critical */
			if (nxt.val_len != 1U || (nxt.val_ptr[0] != 0x00U && nxt.val_ptr[0] != 0xffU)) {
				return false;
			}
			critical = (nxt.val_ptr[0] == 0xffU);
			if (!vayu_der_read_tlv(ext.val_ptr, ext.val_len, &epos, &oct)) {
				return false;
			}
		} else {
			oct = nxt;
		}
		if (oct.tag != 0x04U || epos != ext.val_len) {
			return false;
		}

		if (oid.val_len == 3U && vayu_u8_eq(oid.val_ptr, kOidBasicConstraints, 3U)) {
			if (cert->has_basic_constraints) return false; /* duplicate extension */
			cert->has_basic_constraints = true;
			size_t bpos = 0;
			struct vayu_der_tlv bseq;
			if (!vayu_der_read_tlv(oct.val_ptr, oct.val_len, &bpos, &bseq) ||
			    bseq.tag != 0x30U || bpos != oct.val_len) {
				return false;
			}
			size_t ipos = 0;
			if (ipos < bseq.val_len) {
				struct vayu_der_tlv f;
				if (!vayu_der_read_tlv(bseq.val_ptr, bseq.val_len, &ipos, &f)) return false;
				if (f.tag == 0x01U) {
					if (f.val_len != 1U || (f.val_ptr[0] != 0x00U && f.val_ptr[0] != 0xffU)) {
						return false;
					}
					cert->is_ca = (f.val_ptr[0] == 0xffU);
					if (ipos < bseq.val_len) {
						if (!vayu_der_read_tlv(bseq.val_ptr, bseq.val_len, &ipos, &f)) return false;
						if (f.tag != 0x02U) return false;
						/* Non-negative pathLenConstraint INTEGER */
						if (f.val_len == 0U || f.val_len > 4U || (f.val_ptr[0] & 0x80U) != 0U) {
							return false;
						}
						uint32_t pl = 0;
						for (size_t k = 0; k < f.val_len; k++) pl = (pl << 8) | f.val_ptr[k];
						cert->has_pathlen = true;
						cert->pathlen = pl;
					}
				} else if (f.tag == 0x02U) {
					/* CA omitted (default FALSE), pathLenConstraint present (real qr.nspk.ru leaf!) */
					cert->is_ca = false;
					if (f.val_len == 0U || f.val_len > 4U || (f.val_ptr[0] & 0x80U) != 0U) {
						return false;
					}
					uint32_t pl = 0;
					for (size_t k = 0; k < f.val_len; k++) pl = (pl << 8) | f.val_ptr[k];
					cert->has_pathlen = true;
					cert->pathlen = pl;
				} else {
					return false;
				}
				if (ipos != bseq.val_len) return false;
			}
		} else if (oid.val_len == 3U && vayu_u8_eq(oid.val_ptr, kOidKeyUsage, 3U)) {
			if (cert->has_key_usage) return false; /* duplicate extension */
			cert->has_key_usage = true;
			size_t kpos = 0;
			struct vayu_der_tlv bs;
			if (!vayu_der_read_tlv(oct.val_ptr, oct.val_len, &kpos, &bs) ||
			    bs.tag != 0x03U || kpos != oct.val_len || bs.val_len < 2U || bs.val_ptr[0] > 7U) {
				return false;
			}
			uint8_t unused = bs.val_ptr[0];
			uint8_t b0 = bs.val_ptr[1];
			/* Mask unused trailing bits if single-octet BIT STRING */
			if (bs.val_len == 2U) {
				b0 = (uint8_t)(b0 & (uint8_t)(0xffU << unused));
			}
			cert->ku_digital_signature = ((b0 & 0x80U) != 0U);
			cert->ku_key_encipherment  = ((b0 & 0x20U) != 0U);
			cert->ku_key_cert_sign     = ((b0 & 0x04U) != 0U);
			cert->ku_crl_sign          = ((b0 & 0x02U) != 0U);
		} else if (oid.val_len == 3U && vayu_u8_eq(oid.val_ptr, kOidExtKeyUsage, 3U)) {
			if (cert->has_eku) return false; /* duplicate extension */
			cert->has_eku = true;
			size_t kpos = 0;
			struct vayu_der_tlv eseq;
			if (!vayu_der_read_tlv(oct.val_ptr, oct.val_len, &kpos, &eseq) ||
			    eseq.tag != 0x30U || kpos != oct.val_len) {
				return false;
			}
			size_t ipos = 0;
			while (ipos < eseq.val_len) {
				struct vayu_der_tlv kp;
				if (!vayu_der_read_tlv(eseq.val_ptr, eseq.val_len, &ipos, &kp) || kp.tag != 0x06U) {
					return false;
				}
				if (kp.val_len == sizeof(kOidEkuServerAuth) &&
				    vayu_u8_eq(kp.val_ptr, kOidEkuServerAuth, sizeof(kOidEkuServerAuth))) {
					cert->eku_server_auth = true;
				} else if (kp.val_len == sizeof(kOidEkuAny) &&
				    vayu_u8_eq(kp.val_ptr, kOidEkuAny, sizeof(kOidEkuAny))) {
					cert->eku_any = true;
				}
			}
		} else if (oid.val_len == 3U && vayu_u8_eq(oid.val_ptr, kOidSan, 3U)) {
			if (cert->has_san) return false; /* duplicate extension */
			size_t spos = 0;
			struct vayu_der_tlv gseq;
			if (!vayu_der_read_tlv(oct.val_ptr, oct.val_len, &spos, &gseq) ||
			    gseq.tag != 0x30U || spos != oct.val_len) {
				return false;
			}
			cert->has_san = true;
			cert->san_ptr = gseq.val_ptr;
			cert->san_len = gseq.val_len;
		} else if (oid.val_len == 3U && vayu_u8_eq(oid.val_ptr, kOidCertPolicies, 3U)) {
			/* CertificatePolicies allowed even if marked critical */
		} else if (critical) {
			/* RFC 5280 §4.2: fail closed on any unrecognized critical extension (e.g. NameConstraints) */
			return false;
		}
	}
	return true;
}

/* =========================================================================
 * X.509 v3 Certificate DER Parser
 * ========================================================================= */

static inline bool
vayu_x509_parse_cert(const uint8_t *der, size_t der_len, struct vayu_x509_cert *out)
{
	if (der == NULL || der_len < 64U || der_len > 32768U || out == NULL) {
		return false;
	}
	/* Zero-init output struct without libc memset */
	uint8_t *zb = (uint8_t *)out;
	for (size_t i = 0; i < sizeof(*out); i++) zb[i] = 0U;

	out->der_ptr = der;
	out->der_len = der_len;

	size_t top_pos = 0;
	struct vayu_der_tlv cert_seq;
	if (!vayu_der_read_tlv(der, der_len, &top_pos, &cert_seq) ||
	    cert_seq.tag != 0x30U || top_pos != der_len) {
		return false; /* reject trailing garbage */
	}

	size_t cpos = 0;
	struct vayu_der_tlv tbs_tlv, outer_alg_tlv, sig_tlv;
	if (!vayu_der_read_tlv(cert_seq.val_ptr, cert_seq.val_len, &cpos, &tbs_tlv) ||
	    tbs_tlv.tag != 0x30U) {
		return false;
	}
	if (!vayu_der_read_tlv(cert_seq.val_ptr, cert_seq.val_len, &cpos, &outer_alg_tlv) ||
	    outer_alg_tlv.tag != 0x30U) {
		return false;
	}
	if (!vayu_der_read_tlv(cert_seq.val_ptr, cert_seq.val_len, &cpos, &sig_tlv) ||
	    sig_tlv.tag != 0x03U || cpos != cert_seq.val_len) {
		return false;
	}
	/* BIT STRING signature must have 0 unused bits and non-empty payload */
	if (sig_tlv.val_len < 16U || sig_tlv.val_ptr[0] != 0x00U) {
		return false;
	}

	out->tbs_ptr = tbs_tlv.tlv_ptr;
	out->tbs_len = tbs_tlv.tlv_len;
	out->sig_ptr = sig_tlv.val_ptr + 1U;
	out->sig_len = sig_tlv.val_len - 1U;
	out->sig_alg = vayu_x509_parse_sig_alg(&outer_alg_tlv);

	/* Parse TBSCertificate */
	size_t tpos = 0;
	struct vayu_der_tlv field;
	if (!vayu_der_read_tlv(tbs_tlv.val_ptr, tbs_tlv.val_len, &tpos, &field)) {
		return false;
	}
	if (field.tag == 0xa0U) { /* [0] EXPLICIT version */
		size_t vpos = 0;
		struct vayu_der_tlv vint;
		if (!vayu_der_read_tlv(field.val_ptr, field.val_len, &vpos, &vint) ||
		    vint.tag != 0x02U || vint.val_len != 1U || vpos != field.val_len) {
			return false;
		}
		out->version = vint.val_ptr[0];
		if (!vayu_der_read_tlv(tbs_tlv.val_ptr, tbs_tlv.val_len, &tpos, &field)) {
			return false;
		}
	} else {
		out->version = 0U; /* v1 default */
	}

	/* serialNumber (INTEGER) */
	if (field.tag != 0x02U || field.val_len == 0U) return false;

	/* signature (AlgorithmIdentifier) - MUST match outer signatureAlgorithm */
	struct vayu_der_tlv inner_alg_tlv;
	if (!vayu_der_read_tlv(tbs_tlv.val_ptr, tbs_tlv.val_len, &tpos, &inner_alg_tlv) ||
	    inner_alg_tlv.tag != 0x30U) {
		return false;
	}
	if (vayu_x509_parse_sig_alg(&inner_alg_tlv) != out->sig_alg) {
		return false; /* RFC 5280 §4.1.1.2 algorithm mismatch */
	}

	/* issuer (Name SEQUENCE) */
	struct vayu_der_tlv issuer_tlv;
	if (!vayu_der_read_tlv(tbs_tlv.val_ptr, tbs_tlv.val_len, &tpos, &issuer_tlv) ||
	    issuer_tlv.tag != 0x30U || issuer_tlv.val_len == 0U) {
		return false;
	}
	out->issuer_ptr = issuer_tlv.tlv_ptr;
	out->issuer_len = issuer_tlv.tlv_len;

	/* validity (SEQUENCE { notBefore Time, notAfter Time }) */
	struct vayu_der_tlv validity_tlv;
	if (!vayu_der_read_tlv(tbs_tlv.val_ptr, tbs_tlv.val_len, &tpos, &validity_tlv) ||
	    validity_tlv.tag != 0x30U) {
		return false;
	}
	{
		size_t vpos = 0;
		struct vayu_der_tlv nb_tlv, na_tlv;
		if (!vayu_der_read_tlv(validity_tlv.val_ptr, validity_tlv.val_len, &vpos, &nb_tlv) ||
		    !vayu_der_read_tlv(validity_tlv.val_ptr, validity_tlv.val_len, &vpos, &na_tlv) ||
		    vpos != validity_tlv.val_len) {
			return false;
		}
		if (!vayu_x509_parse_time(&nb_tlv, &out->not_before_unix) ||
		    !vayu_x509_parse_time(&na_tlv, &out->not_after_unix) ||
		    out->not_before_unix > out->not_after_unix) {
			return false;
		}
	}

	/* subject (Name SEQUENCE) */
	struct vayu_der_tlv subject_tlv;
	if (!vayu_der_read_tlv(tbs_tlv.val_ptr, tbs_tlv.val_len, &tpos, &subject_tlv) ||
	    subject_tlv.tag != 0x30U) {
		return false;
	}
	out->subject_ptr = subject_tlv.tlv_ptr;
	out->subject_len = subject_tlv.tlv_len;

	/* subjectPublicKeyInfo (SEQUENCE) */
	struct vayu_der_tlv spki_tlv;
	if (!vayu_der_read_tlv(tbs_tlv.val_ptr, tbs_tlv.val_len, &tpos, &spki_tlv) ||
	    spki_tlv.tag != 0x30U || spki_tlv.val_len == 0U) {
		return false;
	}

	/* Optional v2/v3 fields: [1] issuerUniqueID, [2] subjectUniqueID, [3] extensions */
	bool saw_exts = false;
	while (tpos < tbs_tlv.val_len) {
		struct vayu_der_tlv opt;
		if (!vayu_der_read_tlv(tbs_tlv.val_ptr, tbs_tlv.val_len, &tpos, &opt)) {
			return false;
		}
		if (opt.tag == 0x81U || opt.tag == 0x82U) {
			if (out->version < 1U) return false;
		} else if (opt.tag == 0xa3U) {
			if (out->version < 2U || saw_exts) return false;
			saw_exts = true;
			if (!vayu_x509_parse_extensions(opt.val_ptr, opt.val_len, out)) {
				return false;
			}
		} else {
			return false;
		}
	}
	return true;
}

/* =========================================================================
 * Strict RFC 6125 SAN dNSName Hostname Matcher
 * ========================================================================= */

static inline bool
vayu_x509_dnsname_matches(const uint8_t *pat, size_t pat_len,
    const char *norm_host, size_t host_len)
{
	if (pat == NULL || pat_len == 0U || pat_len > VAYU_RUCA_MAX_HOST_LEN ||
	    norm_host == NULL || host_len == 0U) {
		return false;
	}
	/* Reject embedded NUL and strip at most one trailing dot */
	for (size_t i = 0; i < pat_len; i++) {
		if (pat[i] == 0x00U) return false;
	}
	if (pat[pat_len - 1U] == (uint8_t)'.') {
		pat_len--;
		if (pat_len == 0U) return false;
	}

	char lp[VAYU_RUCA_MAX_HOST_LEN + 1U];
	size_t star_count = 0;
	for (size_t i = 0; i < pat_len; i++) {
		uint8_t c = pat[i];
		if (c >= (uint8_t)'A' && c <= (uint8_t)'Z') {
			c = (uint8_t)(c - (uint8_t)'A' + (uint8_t)'a');
		}
		if (c == (uint8_t)'*') {
			star_count++;
		} else if (!((c >= (uint8_t)'a' && c <= (uint8_t)'z') ||
		             (c >= (uint8_t)'0' && c <= (uint8_t)'9') ||
		             c == (uint8_t)'-' || c == (uint8_t)'.')) {
			return false;
		}
		lp[i] = (char)c;
	}
	lp[pat_len] = '\0';

	if (star_count == 0U) {
		/* Exact normalized DNS match */
		return (pat_len == host_len) && vayu_ruca_mem_eq(lp, norm_host, host_len);
	}

	/* Strict RFC 6125 single leftmost label wildcard: "*.<domain>" */
	if (star_count != 1U || pat_len < 4U || lp[0] != '*' || lp[1] != '.') {
		return false;
	}
	const char *suffix = lp + 2U;
	size_t suffix_len = pat_len - 2U;
	/* Reject TLD-level wildcards such as "*.ru": suffix must contain at least one '.'
	 * with non-empty labels around it. */
	bool has_dot = false;
	if (suffix[0] == '.' || suffix[suffix_len - 1U] == '.') return false;
	for (size_t i = 0; i < suffix_len; i++) {
		if (suffix[i] == '.') {
			if (i > 0U && suffix[i - 1U] == '.') return false;
			has_dot = true;
		}
	}
	if (!has_dot) return false;

	/* Host must have exactly ONE label before ".<suffix>" */
	size_t first_dot = 0;
	while (first_dot < host_len && norm_host[first_dot] != '.') {
		first_dot++;
	}
	if (first_dot == 0U || first_dot >= host_len) return false;
	size_t rem_len = host_len - (first_dot + 1U);
	if (rem_len != suffix_len) return false;
	return vayu_ruca_mem_eq(norm_host + first_dot + 1U, suffix, suffix_len);
}

static inline bool
vayu_x509_hostname_matches_san(const struct vayu_x509_cert *leaf,
    const char *norm_host, size_t host_len)
{
	if (leaf == NULL || !leaf->has_san || leaf->san_ptr == NULL || leaf->san_len == 0U) {
		return false;
	}
	size_t pos = 0;
	while (pos < leaf->san_len) {
		struct vayu_der_tlv gn;
		if (!vayu_der_read_tlv(leaf->san_ptr, leaf->san_len, &pos, &gn)) {
			return false;
		}
		if (gn.tag == 0x82U) { /* [2] IMPLICIT IA5String dNSName */
			if (vayu_x509_dnsname_matches(gn.val_ptr, gn.val_len, norm_host, host_len)) {
				return true;
			}
		}
	}
	return false;
}

/* =========================================================================
 * Complete Strict Cryptographic Chain Verifier (Layer 3)
 * ========================================================================= */

static inline bool
vayu_x509_dn_eq(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen)
{
	return alen > 0U && alen == blen && vayu_u8_eq(a, b, alen);
}

static inline bool
vayu_x509_is_valid_ca_at(const struct vayu_x509_cert *ca, int64_t verify_unix)
{
	if (ca->version < 2U) return false;
	if (!ca->has_basic_constraints || !ca->is_ca) return false;
	/* RFC 5280 §4.2.1.3 / F46-16 strictness: CA MUST carry KeyUsage with keyCertSign */
	if (!ca->has_key_usage || !ca->ku_key_cert_sign) return false;
	/* If an intermediate CA restricts EKU, it MUST permit TLS serverAuth */
	if (ca->has_eku && !ca->eku_server_auth && !ca->eku_any) return false;
	if (ca->subject_len == 0U) return false;
	if (verify_unix < ca->not_before_unix || verify_unix > ca->not_after_unix) return false;
	return true;
}

/*
 * Verify `chain[0..chain_count)` (with optional `extra_interms[0..extra_count)`)
 * strictly against the SHA-256-pinned `root_der` for `raw_host[0..raw_host_len)`
 * at `verify_unix` seconds since 1970-01-01T00:00:00Z.
 *
 * Returns VAYU_F46_OK ONLY if EVERY policy gate, RFC 5280 constraint, RFC 6125
 * SAN check, and cryptographic signature up to the pinned Russian Trusted Root CA
 * succeeds!
 */
static inline enum vayu_ruca_f46_rc
vayu_ruca_verify_chain_f46(
    const struct vayu_ruca_policy_ctx *policy_ctx,
    const char *raw_host, size_t raw_host_len,
    const struct vayu_der_buf *chain, size_t chain_count,
    const struct vayu_der_buf *extra_interms, size_t extra_count,
    const uint8_t *root_der, size_t root_der_len,
    int64_t verify_unix,
    vayu_ruca_sig_verify_fn sig_verify_cb,
    void *sig_user_ctx,
    char *norm_host_out, size_t norm_host_sz)
{
	char norm_host[256];
	enum vayu_ruca_reject_reason pr = vayu_ruca_should_try_fallback(
	    policy_ctx, raw_host, raw_host_len, norm_host, sizeof(norm_host));
	if (pr != VAYU_RUCA_OK) {
		return VAYU_F46_ERR_POLICY;
	}
	if (chain == NULL || chain_count == 0U ||
	    root_der == NULL || root_der_len < 64U ||
	    sig_verify_cb == NULL || verify_unix <= 0) {
		return VAYU_F46_ERR_ARGS;
	}
	if (!policy_ctx->pin_sha256_valid) {
		return VAYU_F46_ERR_ROOT_PIN;
	}

	/* Parse & validate pinned Root CA (strict: KeyUsage + keyCertSign REQUIRED) */
	struct vayu_x509_cert root;
	if (!vayu_x509_parse_cert(root_der, root_der_len, &root)) {
		return VAYU_F46_ERR_ROOT_PARSE;
	}
	if (root.version < 2U || !root.has_basic_constraints || !root.is_ca ||
	    !root.has_key_usage || !root.ku_key_cert_sign || root.subject_len == 0U) {
		return VAYU_F46_ERR_ROOT_INVALID_CA;
	}
	if (verify_unix < root.not_before_unix || verify_unix > root.not_after_unix) {
		return VAYU_F46_ERR_ROOT_EXPIRED;
	}

	/* Parse & validate Leaf certificate (chain[0]) */
	struct vayu_x509_cert leaf;
	if (!vayu_x509_parse_cert(chain[0].ptr, chain[0].len, &leaf)) {
		return VAYU_F46_ERR_LEAF_PARSE;
	}
	if (leaf.sig_alg == VAYU_SIG_UNSUPPORTED) {
		return VAYU_F46_ERR_SIG_ALG;
	}
	if (leaf.is_ca) {
		return VAYU_F46_ERR_LEAF_IS_CA;
	}
	if (leaf.has_key_usage) {
		if (leaf.ku_key_cert_sign || leaf.ku_crl_sign) {
			return VAYU_F46_ERR_LEAF_KEY_USAGE;
		}
		if (!leaf.ku_digital_signature && !leaf.ku_key_encipherment) {
			return VAYU_F46_ERR_LEAF_KEY_USAGE;
		}
	}
	/* Strict TLS server leaf EKU (Apple HT210176 / CA/B Forum BR §7.1.2.7.10):
	 * MUST carry EKU with explicit id-kp-serverAuth, and MUST NOT assert anyExtendedKeyUsage. */
	if (!leaf.has_eku || !leaf.eku_server_auth || leaf.eku_any) {
		return VAYU_F46_ERR_LEAF_EKU;
	}
	if (verify_unix < leaf.not_before_unix || verify_unix > leaf.not_after_unix) {
		return VAYU_F46_ERR_LEAF_EXPIRED;
	}
	size_t norm_len = vayu_ruca_cstr_len(norm_host);
	if (!vayu_x509_hostname_matches_san(&leaf, norm_host, norm_len)) {
		return VAYU_F46_ERR_HOST_MISMATCH;
	}

	/* Build bounded untrusted intermediate pool (chain[1..] + extra_interms) */
	struct vayu_der_buf pool[VAYU_RUCA_F46_MAX_CHAIN_CERTS];
	size_t pool_cnt = 0;
	for (size_t i = 1U; i < chain_count && pool_cnt < VAYU_RUCA_F46_MAX_CHAIN_CERTS; i++) {
		if (chain[i].ptr != NULL && chain[i].len >= 64U) {
			pool[pool_cnt++] = chain[i];
		}
	}
	for (size_t i = 0U; extra_interms != NULL && i < extra_count &&
	     pool_cnt < VAYU_RUCA_F46_MAX_CHAIN_CERTS; i++) {
		if (extra_interms[i].ptr != NULL && extra_interms[i].len >= 64U) {
			pool[pool_cnt++] = extra_interms[i];
		}
	}

	/* Walk cryptographically verified chain from leaf up to pinned Root CA */
	struct vayu_x509_cert cur = leaf;
	uint32_t used_mask = 0U;
	uint32_t interm_count = 0U;

	for (uint32_t hop = 0U; hop <= VAYU_RUCA_F46_MAX_INTERM_HOPS; hop++) {
		if (cur.sig_alg == VAYU_SIG_UNSUPPORTED) {
			return VAYU_F46_ERR_SIG_ALG;
		}

		/* Check if `cur` is directly issued & signed by the SHA-256-pinned Root CA */
		bool saw_root_sig_fail = false;
		if (vayu_x509_dn_eq(cur.issuer_ptr, cur.issuer_len, root.subject_ptr, root.subject_len)) {
			if (root.has_pathlen && interm_count > root.pathlen) {
				return VAYU_F46_ERR_PATHLEN;
			}
			if (sig_verify_cb(root.der_ptr, root.der_len,
			        cur.tbs_ptr, cur.tbs_len,
			        cur.sig_ptr, cur.sig_len,
			        cur.sig_alg, sig_user_ctx)) {
				if (norm_host_out != NULL && norm_host_sz > norm_len) {
					for (size_t k = 0; k <= norm_len; k++) norm_host_out[k] = norm_host[k];
				}
				return VAYU_F46_OK;
			}
			saw_root_sig_fail = true;
		}

		if (hop == VAYU_RUCA_F46_MAX_INTERM_HOPS) {
			return saw_root_sig_fail ? VAYU_F46_ERR_SIG_VERIFY : VAYU_F46_ERR_DEPTH;
		}

		/* Search intermediate pool for a valid CA that cryptographically signed `cur` */
		bool found_issuer = false;
		bool saw_dn_match = false;
		bool saw_pathlen_err = false;
		struct vayu_x509_cert next_ca;

		for (size_t i = 0; i < pool_cnt; i++) {
			if ((used_mask & (1U << i)) != 0U) continue;
			struct vayu_x509_cert cand;
			if (!vayu_x509_parse_cert(pool[i].ptr, pool[i].len, &cand)) continue;
			if (!vayu_x509_dn_eq(cur.issuer_ptr, cur.issuer_len, cand.subject_ptr, cand.subject_len)) {
				continue;
			}
			saw_dn_match = true;
			if (!vayu_x509_is_valid_ca_at(&cand, verify_unix)) continue;
			if (cand.has_pathlen && interm_count > cand.pathlen) {
				saw_pathlen_err = true;
				continue;
			}
			if (sig_verify_cb(cand.der_ptr, cand.der_len,
			        cur.tbs_ptr, cur.tbs_len,
			        cur.sig_ptr, cur.sig_len,
			        cur.sig_alg, sig_user_ctx)) {
				used_mask |= (1U << i);
				next_ca = cand;
				found_issuer = true;
				break;
			}
		}

		if (!found_issuer) {
			if (saw_pathlen_err) return VAYU_F46_ERR_PATHLEN;
			if (saw_dn_match || saw_root_sig_fail) return VAYU_F46_ERR_SIG_VERIFY;
			return VAYU_F46_ERR_NO_ISSUER;
		}
		cur = next_ca;
		interm_count++;
	}

	return VAYU_F46_ERR_DEPTH;
}

#endif /* _VAYU_RUCA_F46_LOGIC_H_ */

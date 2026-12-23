/*
 * test_f46_16.c -- Host C11 ASan + UBSan security regression suite for Track F46-16
 * (Hardened RUCA v3: P0 revocation/deny fix + dual-pass gate + P2 RFC 5280 strictness
 * + O_CLOEXEC/short-read verification + strict Russian-domain-only scoping).
 *
 * Build with real OpenSSL RSA-2048/RSA-4096 SHA-256 verification:
 *   gcc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -DF46_USE_OPENSSL -I. -I../../f41-work/f41_09_airdrop_hotspot_nfc_ir \
 *       -I../../f38-work/ctx/i16_ul/mnt/rb3/hakios-spill/i16-f12/ul/userland/src \
 *       test_f46_16.c -lcrypto -o test_f46_16
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef F46_USE_OPENSSL
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/sha.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#endif

#include "vayu_ruca_policy.h"
#include "vayu_ruca_f46_logic.h"
#include "ruca_root_der.h"
#include "ruca_sub_der.h"
#include "f46_test_nspk_leaf_der.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
	} \
} while (0)

static struct vayu_ruca_policy_ctx
make_ssl_ctx(uint32_t mode)
{
	struct vayu_ruca_policy_ctx c;
	memset(&c, 0, sizeof(c));
	c.mode = mode;
	c.apple_eval_ok = false;
	c.explicit_deny = false;
	c.has_custom_anchors = false;
	c.ssl_server_policies = 1U;
	c.has_ssl_client_policy = false;
	c.has_non_ssl_policy = false;
	c.pin_sha256_valid = true;
	return c;
}

#ifdef F46_USE_OPENSSL
static bool
openssl_sig_verify_cb(
    const uint8_t *issuer_der, size_t issuer_der_len,
    const uint8_t *tbs, size_t tbs_len,
    const uint8_t *sig, size_t sig_len,
    enum vayu_x509_sig_alg alg,
    void *user_ctx)
{
	(void)user_ctx;
	const EVP_MD *md = NULL;
	switch (alg) {
	case VAYU_SIG_RSA_SHA256:   md = EVP_sha256(); break;
	case VAYU_SIG_RSA_SHA384:   md = EVP_sha384(); break;
	case VAYU_SIG_RSA_SHA512:   md = EVP_sha512(); break;
	case VAYU_SIG_ECDSA_SHA256: md = EVP_sha256(); break;
	case VAYU_SIG_ECDSA_SHA384: md = EVP_sha384(); break;
	default: return false;
	}

	const unsigned char *p = (const unsigned char *)issuer_der;
	X509 *xc = d2i_X509(NULL, &p, (long)issuer_der_len);
	if (!xc) return false;
	EVP_PKEY *pkey = X509_get0_pubkey(xc);
	bool ok = false;
	if (pkey) {
		EVP_MD_CTX *mctx = EVP_MD_CTX_new();
		if (mctx) {
			if (EVP_DigestVerifyInit(mctx, NULL, md, NULL, pkey) == 1 &&
			    EVP_DigestVerify(mctx, sig, sig_len, tbs, tbs_len) == 1) {
				ok = true;
			}
			EVP_MD_CTX_free(mctx);
		}
	}
	X509_free(xc);
	return ok;
}
#else
static bool
mock_sig_verify_cb(
    const uint8_t *issuer_der, size_t issuer_der_len,
    const uint8_t *tbs, size_t tbs_len,
    const uint8_t *sig, size_t sig_len,
    enum vayu_x509_sig_alg alg,
    void *user_ctx)
{
	(void)issuer_der; (void)issuer_der_len;
	(void)tbs; (void)tbs_len;
	(void)sig; (void)sig_len;
	(void)alg;
	bool *allow = (bool *)user_ctx;
	return allow ? *allow : true;
}
#endif

static void
test_domain_scoping_matrix(void)
{
	char norm[256];

	/* Mode 2 (strict Russian gov/bank/NSPK/Mir ONLY): MUST ALLOW */
	static const char *const kAllowMode2[] = {
		"qr.nspk.ru",
		"QR.NSPK.RU",
		"qr.nspk.ru.",
		"sub.nspk.ru",
		"www.qr.nspk.ru",
		"web.qr.nspk.ru",
		"nspk.ru",
		"sberbank.ru",
		"online.sberbank.ru",
		"gosuslugi.ru",
		"esia.gosuslugi.ru",
		"nalog.ru",
		"lkfl2.nalog.ru",
		"vtb.ru",
		"tbank.ru",
		"alfabank.ru",
		"mirpayonline.ru",
		"xn--c1aaceme9acfqh.xn--p1ai",
	};
	for (size_t i = 0; i < sizeof(kAllowMode2) / sizeof(kAllowMode2[0]); i++) {
		enum vayu_ruca_reject_reason r = vayu_ruca_validate_host_ex(
		    kAllowMode2[i], strlen(kAllowMode2[i]), VAYU_RUCA_MODE_STRICT_RU, norm, sizeof(norm));
		CHECK(r == VAYU_RUCA_OK, kAllowMode2[i]);
	}

	/* MUST 100% REJECT in BOTH Mode 2 AND Mode 1 */
	static const char *const kRejectAlways[] = {
		"google.com",
		"www.google.com",
		"telegram.org",
		"web.telegram.org",
		"apple.com",
		"icloud.com",
		"qr.nspk.ru.evil.com",
		"nspk.ru.evil.com",
		"sberbank.ru.attacker.org",
		"google.ru",
		"mail.google.ru",
		"apple.ru",
		"icloud.ru",
		"telegram.ru",
		"github.ru",
		"youtube.ru",
		"whatsapp.ru",
		"signal.ru",
		"proton.ru",
		"cloudflare.ru",
		"openai.ru",
		"anthropic.ru",
		"1.1.1.1",
		"8.8.8.8",
		"127.0.0.1",
		"::1",
		"2001:db8::1",
		"*.nspk.ru",
		"*.ru",
		"ru",
		".ru",
		".qr.nspk.ru",
		"qr.nspk.ru..",
		"qr..nspk.ru",
		"-qr.nspk.ru",
		"qr-.nspk.ru",
		"qr.nspk.ru:443",
		"qr.nspk.ru/pay",
		"user@qr.nspk.ru",
		"",
	};
	for (size_t i = 0; i < sizeof(kRejectAlways) / sizeof(kRejectAlways[0]); i++) {
		enum vayu_ruca_reject_reason r2 = vayu_ruca_validate_host_ex(
		    kRejectAlways[i], strlen(kRejectAlways[i]), VAYU_RUCA_MODE_STRICT_RU, norm, sizeof(norm));
		enum vayu_ruca_reject_reason r1 = vayu_ruca_validate_host_ex(
		    kRejectAlways[i], strlen(kRejectAlways[i]), VAYU_RUCA_MODE_RU_TLD, norm, sizeof(norm));
		CHECK(r2 != VAYU_RUCA_OK, "Mode 2 MUST REJECT forbidden host");
		CHECK(r1 != VAYU_RUCA_OK, "Mode 1 MUST REJECT forbidden host");
	}

	/* Mode 2 MUST ALSO REJECT lookalike / unlisted .ru domains */
	static const char *const kRejectMode2Only[] = {
		"evilnspk.ru",
		"fakenspk.ru",
		"not-nspk.ru",
		"sberbank-phish.ru",
		"gosuslugi-fake.ru",
		"random-blog.ru",
		"b2b.cbrpay.ru",
	};
	for (size_t i = 0; i < sizeof(kRejectMode2Only) / sizeof(kRejectMode2Only[0]); i++) {
		enum vayu_ruca_reject_reason r2 = vayu_ruca_validate_host_ex(
		    kRejectMode2Only[i], strlen(kRejectMode2Only[i]), VAYU_RUCA_MODE_STRICT_RU, norm, sizeof(norm));
		CHECK(r2 == VAYU_RUCA_REJ_NOT_IN_STRICT_LIST, kRejectMode2Only[i]);
	}

	/* Embedded NUL smuggling */
	const char nul_attack[] = "qr.nspk.ru\0.google.com";
	CHECK(vayu_ruca_validate_host_ex(nul_attack, sizeof(nul_attack) - 1U,
	          VAYU_RUCA_MODE_STRICT_RU, norm, sizeof(norm)) == VAYU_RUCA_REJ_EMBEDDED_NUL,
	      "Embedded NUL smuggling MUST REJECT");

	/* Mode 0 (off) rejects even qr.nspk.ru */
	CHECK(vayu_ruca_validate_host_ex("qr.nspk.ru", 10U, VAYU_RUCA_MODE_OFF, norm, sizeof(norm)) == VAYU_RUCA_REJ_DISABLED,
	      "Mode 0 MUST REJECT qr.nspk.ru");
}

static void
test_real_cert_der_parsing(void)
{
#ifdef F46_USE_OPENSSL
	uint8_t digest[SHA256_DIGEST_LENGTH];
	SHA256(kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer), digest);
	CHECK(memcmp(digest, vayu_ruca_root_sha256, 32) == 0, "Root CA DER matches exact SHA-256 pin");
	SHA256(kRucaEmbeddedSubDer, sizeof(kRucaEmbeddedSubDer), digest);
	CHECK(memcmp(digest, vayu_ruca_sub_2024_sha256, 32) == 0, "Sub CA DER matches exact SHA-256 pin");
#endif

	struct vayu_x509_cert root, sub, leaf;
	CHECK(vayu_x509_parse_cert(kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer), &root), "parse Root CA DER");
	CHECK(root.version == 2U, "Root CA is X.509 v3");
	CHECK(root.sig_alg == VAYU_SIG_RSA_SHA256, "Root CA sig_alg RSA-SHA256");
	CHECK(root.has_basic_constraints && root.is_ca, "Root CA BasicConstraints CA:TRUE");
	CHECK(root.has_pathlen && root.pathlen == 4U, "Root CA pathlen=4");
	CHECK(root.has_key_usage && root.ku_key_cert_sign, "Root CA keyCertSign");
	CHECK(root.not_before_unix == 1646168655LL, "Root CA notBefore == 2022-03-01 21:04:15Z");
	CHECK(root.not_after_unix == 1961528655LL, "Root CA notAfter == 2032-02-27 21:04:15Z");

	CHECK(vayu_x509_parse_cert(kRucaEmbeddedSubDer, sizeof(kRucaEmbeddedSubDer), &sub), "parse Sub CA DER");
	CHECK(sub.version == 2U, "Sub CA is X.509 v3");
	CHECK(sub.sig_alg == VAYU_SIG_RSA_SHA256, "Sub CA sig_alg RSA-SHA256");
	CHECK(sub.has_basic_constraints && sub.is_ca, "Sub CA BasicConstraints CA:TRUE");
	CHECK(sub.has_pathlen && sub.pathlen == 0U, "Sub CA pathlen=0");
	CHECK(sub.has_key_usage && sub.ku_key_cert_sign, "Sub CA keyCertSign");
	CHECK(sub.not_before_unix == 1721047841LL, "Sub CA notBefore == 2024-07-15 12:50:41Z");
	CHECK(sub.not_after_unix == 1879159841LL, "Sub CA notAfter == 2029-07-19 12:50:41Z");
	CHECK(vayu_x509_dn_eq(sub.issuer_ptr, sub.issuer_len, root.subject_ptr, root.subject_len),
	      "Sub CA issuer DN == Root CA subject DN");

	CHECK(vayu_x509_parse_cert(kTestNspkLeafDer, sizeof(kTestNspkLeafDer), &leaf), "parse qr.nspk.ru leaf DER");
	CHECK(leaf.version == 2U, "Leaf is X.509 v3");
	CHECK(leaf.sig_alg == VAYU_SIG_RSA_SHA256, "Leaf sig_alg RSA-SHA256");
	CHECK(leaf.has_basic_constraints && !leaf.is_ca, "Leaf BasicConstraints CA:FALSE (tolerates pathlen:0 quirk)");
	CHECK(leaf.has_key_usage && leaf.ku_digital_signature && !leaf.ku_key_cert_sign && !leaf.ku_crl_sign, "Leaf KeyUsage");
	CHECK(leaf.has_eku && leaf.eku_server_auth && !leaf.eku_any, "Leaf EKU strict serverAuth, !anyEKU");
	CHECK(leaf.has_san, "Leaf has SAN");
	CHECK(leaf.not_before_unix == 1781270912LL, "Leaf notBefore == 2026-06-12 13:28:32Z");
	CHECK(leaf.not_after_unix == 1812806912LL, "Leaf notAfter == 2027-06-12 13:28:32Z");
	CHECK(vayu_x509_dn_eq(leaf.issuer_ptr, leaf.issuer_len, sub.subject_ptr, sub.subject_len),
	      "Leaf issuer DN == Sub CA subject DN");

	CHECK(vayu_x509_hostname_matches_san(&leaf, "qr.nspk.ru", 10U), "Leaf SAN matches qr.nspk.ru");
	CHECK(vayu_x509_hostname_matches_san(&leaf, "sub.nspk.ru", 11U), "Leaf SAN matches sub.nspk.ru");
	CHECK(vayu_x509_hostname_matches_san(&leaf, "www.qr.nspk.ru", 14U), "Leaf SAN matches www.qr.nspk.ru");
	CHECK(!vayu_x509_hostname_matches_san(&leaf, "google.com", 10U), "Leaf SAN rejects google.com");
	CHECK(!vayu_x509_hostname_matches_san(&leaf, "evilnspk.ru", 11U), "Leaf SAN rejects evilnspk.ru");
	CHECK(!vayu_x509_hostname_matches_san(&leaf, "sberbank.ru", 11U), "Leaf SAN rejects sberbank.ru");
}

static void
test_rfc6125_wildcards(void)
{
	CHECK(vayu_x509_dnsname_matches((const uint8_t *)"*.nspk.ru", 9U, "qr.nspk.ru", 10U),
	      "*.nspk.ru matches qr.nspk.ru");
	CHECK(vayu_x509_dnsname_matches((const uint8_t *)"*.NSPK.RU", 9U, "qr.nspk.ru", 10U),
	      "*.NSPK.RU matches qr.nspk.ru (case-insensitive)");
	CHECK(!vayu_x509_dnsname_matches((const uint8_t *)"*.nspk.ru", 9U, "nspk.ru", 7U),
	      "*.nspk.ru MUST NOT match bare nspk.ru");
	CHECK(!vayu_x509_dnsname_matches((const uint8_t *)"*.nspk.ru", 9U, "a.b.nspk.ru", 11U),
	      "*.nspk.ru MUST NOT match multi-label a.b.nspk.ru");
	CHECK(!vayu_x509_dnsname_matches((const uint8_t *)"*.ru", 4U, "nspk.ru", 7U),
	      "*.ru TLD wildcard MUST REJECT");
	CHECK(!vayu_x509_dnsname_matches((const uint8_t *)"q*.nspk.ru", 10U, "qr.nspk.ru", 10U),
	      "partial wildcard q*.nspk.ru MUST REJECT");
	CHECK(!vayu_x509_dnsname_matches((const uint8_t *)"*.*.nspk.ru", 11U, "a.b.nspk.ru", 11U),
	      "double wildcard MUST REJECT");
	const uint8_t nul_pat[] = "qr.nspk.ru\0x";
	CHECK(!vayu_x509_dnsname_matches(nul_pat, sizeof(nul_pat) - 1U, "qr.nspk.ru", 10U),
	      "SAN dNSName with embedded NUL MUST REJECT");
}

static void
test_full_chain_verification(void)
{
	/* Exact verifyDate from ruca_selftest.c: 819072000.0 -> 2026-12-16 00:00:00Z */
	const int64_t verify_unix = vayu_ruca_f46_cfa_to_unix(819072000.0);
	CHECK(verify_unix == 1797379200LL, "CFAbsoluteTime 819072000.0 == 2026-12-16 00:00:00Z");

	struct vayu_der_buf full_chain[2] = {
		{ kTestNspkLeafDer, sizeof(kTestNspkLeafDer) },
		{ kRucaEmbeddedSubDer, sizeof(kRucaEmbeddedSubDer) },
	};
	struct vayu_der_buf leaf_only[1] = {
		{ kTestNspkLeafDer, sizeof(kTestNspkLeafDer) },
	};
	struct vayu_der_buf extra_sub[1] = {
		{ kRucaEmbeddedSubDer, sizeof(kRucaEmbeddedSubDer) },
	};
	struct vayu_der_buf sub_as_leaf[1] = {
		{ kRucaEmbeddedSubDer, sizeof(kRucaEmbeddedSubDer) },
	};

	struct vayu_ruca_policy_ctx ctx2 = make_ssl_ctx(VAYU_RUCA_MODE_STRICT_RU);
	struct vayu_ruca_policy_ctx ctx1 = make_ssl_ctx(VAYU_RUCA_MODE_RU_TLD);
	char norm[256] = { 0 };
#ifdef F46_USE_OPENSSL
	vayu_ruca_sig_verify_fn cb = openssl_sig_verify_cb;
	void *cb_ctx = NULL;
#else
	bool mock_allow = true;
	vayu_ruca_sig_verify_fn cb = mock_sig_verify_cb;
	void *cb_ctx = &mock_allow;
#endif

	/* 1. Positive: qr.nspk.ru full chain {leaf, sub} -> PASS */
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U,
	          full_chain, 2U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          verify_unix, cb, cb_ctx, norm, sizeof(norm)) == VAYU_F46_OK,
	      "qr.nspk.ru full chain Mode 2 PASS");
	CHECK(strcmp(norm, "qr.nspk.ru") == 0, "normalized host == qr.nspk.ru");

	/* 2. Positive: qr.nspk.ru leaf-only + pinned Sub CA intermediate candidate -> PASS */
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "QR.NSPK.RU.", 11U,
	          leaf_only, 1U, extra_sub, 1U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          verify_unix, cb, cb_ctx, norm, sizeof(norm)) == VAYU_F46_OK,
	      "QR.NSPK.RU. leaf-only + extra pinned Sub CA PASS");

	/* 3. Positive: other SAN entries on nspk.ru -> PASS */
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "sub.nspk.ru", 11U,
	          full_chain, 2U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_OK,
	      "sub.nspk.ru PASS");
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "www.qr.nspk.ru", 14U,
	          full_chain, 2U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_OK,
	      "www.qr.nspk.ru PASS");

	/* 4. Negative: MANDATORY non-Russian / evil domains -> 100% REJECT */
	static const char *const kMustReject[] = {
		"google.com",
		"telegram.org",
		"apple.com",
		"evilnspk.ru",
		"qr.nspk.ru.evil.com",
		"google.ru",
		"apple.ru",
		"telegram.ru",
		"1.1.1.1",
	};
	for (size_t i = 0; i < sizeof(kMustReject) / sizeof(kMustReject[0]); i++) {
		enum vayu_ruca_f46_rc rc = vayu_ruca_verify_chain_f46(
		    &ctx2, kMustReject[i], strlen(kMustReject[i]),
		    full_chain, 2U, extra_sub, 1U,
		    kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
		    verify_unix, cb, cb_ctx, NULL, 0U);
		CHECK(rc == VAYU_F46_ERR_POLICY, kMustReject[i]);
	}

	/* 5. Negative: allowlisted RU bank (sberbank.ru) presented with qr.nspk.ru cert -> HOST MISMATCH */
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "sberbank.ru", 11U,
	          full_chain, 2U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_HOST_MISMATCH,
	      "sberbank.ru with qr.nspk.ru cert MUST REJECT");

	/* 6. Mode 2 vs Mode 1 boundary on b2b.cbrpay.ru (present in leaf SAN, NOT in Mode 2 strict list) */
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "b2b.cbrpay.ru", 13U,
	          full_chain, 2U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_POLICY,
	      "b2b.cbrpay.ru Mode 2 MUST REJECT");
	CHECK(vayu_ruca_verify_chain_f46(&ctx1, "b2b.cbrpay.ru", 13U,
	          full_chain, 2U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_OK,
	      "b2b.cbrpay.ru Mode 1 PASS");

	/* 7. Negative: missing intermediate without extra_sub -> NO_ISSUER */
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U,
	          leaf_only, 1U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_NO_ISSUER,
	      "leaf-only without Sub CA MUST REJECT");

	/* 8. Negative: Sub CA presented as leaf -> LEAF_IS_CA */
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U,
	          sub_as_leaf, 1U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_LEAF_IS_CA,
	      "CA cert presented as leaf MUST REJECT");

	/* 9. Negative: Validity window enforcement (notBefore / notAfter) */
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U,
	          full_chain, 2U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          1781270911LL, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_LEAF_EXPIRED,
	      "1s before leaf notBefore MUST REJECT");
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U,
	          full_chain, 2U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          1812806913LL, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_LEAF_EXPIRED,
	      "1s after leaf notAfter MUST REJECT");
	CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U,
	          full_chain, 2U, NULL, 0U,
	          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
	          1961528656LL, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_ROOT_EXPIRED,
	      "1s after root notAfter MUST REJECT");

	/* 10. Negative: policy gates (custom pin, explicit deny, BasicX509, clientAuth, multi-SSL, unpinned root) */
	{
		struct vayu_ruca_policy_ctx bad;

		bad = make_ssl_ctx(VAYU_RUCA_MODE_STRICT_RU);
		bad.has_custom_anchors = true;
		CHECK(vayu_ruca_verify_chain_f46(&bad, "qr.nspk.ru", 10U, full_chain, 2U, NULL, 0U,
		          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer), verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_POLICY,
		      "custom caller anchor pin MUST REJECT");

		bad = make_ssl_ctx(VAYU_RUCA_MODE_STRICT_RU);
		bad.explicit_deny = true;
		CHECK(vayu_ruca_verify_chain_f46(&bad, "qr.nspk.ru", 10U, full_chain, 2U, NULL, 0U,
		          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer), verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_POLICY,
		      "explicit kSecTrustResultDeny MUST REJECT");

		bad = make_ssl_ctx(VAYU_RUCA_MODE_STRICT_RU);
		bad.has_non_ssl_policy = true;
		CHECK(vayu_ruca_verify_chain_f46(&bad, "qr.nspk.ru", 10U, full_chain, 2U, NULL, 0U,
		          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer), verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_POLICY,
		      "BasicX509 / non-SSL policy MUST REJECT");

		bad = make_ssl_ctx(VAYU_RUCA_MODE_STRICT_RU);
		bad.has_ssl_client_policy = true;
		CHECK(vayu_ruca_verify_chain_f46(&bad, "qr.nspk.ru", 10U, full_chain, 2U, NULL, 0U,
		          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer), verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_POLICY,
		      "SSL clientAuth policy MUST REJECT");

		bad = make_ssl_ctx(VAYU_RUCA_MODE_STRICT_RU);
		bad.ssl_server_policies = 2U;
		CHECK(vayu_ruca_verify_chain_f46(&bad, "qr.nspk.ru", 10U, full_chain, 2U, NULL, 0U,
		          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer), verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_POLICY,
		      "multiple SSL policies MUST REJECT");

		bad = make_ssl_ctx(VAYU_RUCA_MODE_STRICT_RU);
		bad.pin_sha256_valid = false;
		CHECK(vayu_ruca_verify_chain_f46(&bad, "qr.nspk.ru", 10U, full_chain, 2U, NULL, 0U,
		          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer), verify_unix, cb, cb_ctx, NULL, 0U) == VAYU_F46_ERR_POLICY,
		      "unpinned root MUST REJECT");
	}

#ifdef F46_USE_OPENSSL
	/* 11. REAL Cryptographic Tamper Tests (OpenSSL RSA-2048 & RSA-4096 SHA-256 verification!) */
	{
		uint8_t bad_leaf[sizeof(kTestNspkLeafDer)];
		memcpy(bad_leaf, kTestNspkLeafDer, sizeof(bad_leaf));
		bad_leaf[sizeof(bad_leaf) - 1U] ^= 0x01U;
		struct vayu_der_buf tchain1[2] = {
			{ bad_leaf, sizeof(bad_leaf) },
			{ kRucaEmbeddedSubDer, sizeof(kRucaEmbeddedSubDer) },
		};
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, tchain1, 2U, NULL, 0U,
		          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
		          verify_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_ERR_SIG_VERIFY,
		      "tampered leaf RSA-2048 signature MUST REJECT");

		memcpy(bad_leaf, kTestNspkLeafDer, sizeof(bad_leaf));
		bad_leaf[20] ^= 0x01U;
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, tchain1, 2U, NULL, 0U,
		          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
		          verify_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_ERR_SIG_VERIFY,
		      "tampered leaf TBS MUST REJECT");

		uint8_t bad_sub[sizeof(kRucaEmbeddedSubDer)];
		memcpy(bad_sub, kRucaEmbeddedSubDer, sizeof(bad_sub));
		bad_sub[sizeof(bad_sub) - 1U] ^= 0x01U;
		struct vayu_der_buf tchain2[2] = {
			{ kTestNspkLeafDer, sizeof(kTestNspkLeafDer) },
			{ bad_sub, sizeof(bad_sub) },
		};
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, tchain2, 2U, NULL, 0U,
		          kRucaEmbeddedRootDer, sizeof(kRucaEmbeddedRootDer),
		          verify_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_ERR_SIG_VERIFY,
		      "tampered Sub CA RSA-4096 signature MUST REJECT");
	}
#endif
}

static void
test_f46_16_p0_revocation_and_dual_pass_gate(void)
{
	/* Verify exact Apple SecBase.h constants (R46-06 P0 regression!) */
	CHECK(VAYU_ERR_SEC_CERT_REVOKED == -67820LL, "errSecCertificateRevoked MUST be -67820 (SecBase.h:629)");
	CHECK(VAYU_ERR_SEC_CERT_SUSPENDED == -67821LL, "errSecCertificateSuspended MUST be -67821 (SecBase.h:630)");
	CHECK(VAYU_ERR_SEC_TRUST_SETTING_DENY == -67654LL, "errSecTrustSettingDeny MUST be -67654 (SecBase.h:463)");
	CHECK(VAYU_ERR_SEC_INCOMPLETE_REVOCATION == -67635LL, "errSecIncompleteCertRevocationCheck MUST be -67635");
	CHECK(VAYU_ERR_SEC_OCSP_BAD_RESPONSE == -67630LL, "errSecOCSPBadResponse MUST be -67630");
	CHECK(VAYU_CSSMERR_TP_CERT_REVOKED == -2147409652LL, "CSSMERR_TP_CERT_REVOKED == -2147409652");

	/* Regression proof: old buggy -67653 (errSecResourceSignBadExtKeyUsage) is NOT treated as revoked */
	CHECK(!vayu_ruca_f46_is_hard_block_err(-67653LL), "-67653 (errSecResourceSignBadExtKeyUsage) is NOT revoked");

	/* Every hard-block revocation/deny error MUST block Pass-1 retry AND Layer-3 from BOTH Pass-1 and Layer-1 */
	static const int64_t kHardBlocks[] = {
		VAYU_ERR_SEC_CERT_REVOKED,
		VAYU_ERR_SEC_CERT_SUSPENDED,
		VAYU_ERR_SEC_TRUST_SETTING_DENY,
		VAYU_ERR_SEC_INCOMPLETE_REVOCATION,
		VAYU_ERR_SEC_OCSP_BAD_RESPONSE,
		VAYU_ERR_SEC_OCSP_NOT_TRUSTED,
		VAYU_ERR_SEC_OCSP_SIG_ERROR,
		VAYU_ERR_SEC_OCSP_NONCE_MISMATCH,
		VAYU_ERR_SSL_PEER_CERT_REVOKED,
		VAYU_ERR_SSL_BAD_CERT_STATUS_RESPONSE,
		VAYU_CSSMERR_TP_CERT_REVOKED,
		VAYU_CSSMERR_TP_CERT_SUSPENDED,
	};
	for (size_t i = 0; i < sizeof(kHardBlocks) / sizeof(kHardBlocks[0]); i++) {
		int64_t e = kHardBlocks[i];
		CHECK(vayu_ruca_f46_is_hard_block_err(e), "hard-block error recognized");
		CHECK(!vayu_ruca_f46_pass1_allows_retry(e, VAYU_SEC_TRUST_RESULT_RECOVERABLE),
		      "Pass-1 hard-block error blocks offline retry");
		/* Pass-1 revoked/deny + clean offline Layer-1 MUST STILL BLOCK Layer 3 (R46-06 P0 #2!) */
		CHECK(!vayu_ruca_f46_should_run_inproc_fallback(
		          e, VAYU_SEC_TRUST_RESULT_RECOVERABLE,
		          0LL, VAYU_SEC_TRUST_RESULT_OTHER_ERROR, false),
		      "Pass-1 revoked/deny blocks Layer 3 even if offline Layer-1 saw no revocation");
		/* Clean Pass-1 (-67843 errSecNotTrusted) + Layer-1 revoked/deny MUST BLOCK Layer 3 */
		CHECK(!vayu_ruca_f46_should_run_inproc_fallback(
		          -67843LL, VAYU_SEC_TRUST_RESULT_RECOVERABLE,
		          e, VAYU_SEC_TRUST_RESULT_FATAL, false),
		      "Layer-1 revoked/deny blocks Layer 3");
	}

	/* kSecTrustResultDeny in EITHER Pass-1 OR Layer-1 MUST ALWAYS BLOCK */
	CHECK(!vayu_ruca_f46_pass1_allows_retry(-67843LL, VAYU_SEC_TRUST_RESULT_DENY),
	      "Pass-1 kSecTrustResultDeny blocks retry");
	CHECK(!vayu_ruca_f46_should_run_inproc_fallback(
	          -67843LL, VAYU_SEC_TRUST_RESULT_DENY,
	          -25291LL, VAYU_SEC_TRUST_RESULT_OTHER_ERROR, false),
	      "Pass-1 kSecTrustResultDeny blocks Layer 3");
	CHECK(!vayu_ruca_f46_should_run_inproc_fallback(
	          -67843LL, VAYU_SEC_TRUST_RESULT_RECOVERABLE,
	          0LL, VAYU_SEC_TRUST_RESULT_DENY, false),
	      "Layer-1 kSecTrustResultDeny blocks Layer 3");
	CHECK(!vayu_ruca_f46_should_run_inproc_fallback(
	          -67843LL, VAYU_SEC_TRUST_RESULT_RECOVERABLE,
	          -25291LL, VAYU_SEC_TRUST_RESULT_OTHER_ERROR, true),
	      "explicit_deny=true blocks Layer 3");

	/* Benign Pass-1 untrusted root (-67843) + trustd XPC failure (-25291 / -26276) ALLOWS Layer 3 */
	CHECK(vayu_ruca_f46_pass1_allows_retry(-67843LL, VAYU_SEC_TRUST_RESULT_RECOVERABLE),
	      "Pass-1 errSecNotTrusted allows retry");
	CHECK(vayu_ruca_f46_should_run_inproc_fallback(
	          -67843LL, VAYU_SEC_TRUST_RESULT_RECOVERABLE,
	          -25291LL, VAYU_SEC_TRUST_RESULT_OTHER_ERROR, false),
	      "trustd XPC unavailable allows Layer 3");
	CHECK(vayu_ruca_f46_should_run_inproc_fallback(
	          -26276LL, VAYU_SEC_TRUST_RESULT_INVALID,
	          -26276LL, VAYU_SEC_TRUST_RESULT_INVALID, false),
	      "trustd internal error allows Layer 3");
}

#ifdef F46_USE_OPENSSL
/* Helper to generate real RSA-2048 signed X.509 v3 DER certificates for P2 strictness tests */
static void
add_ext(X509 *cert, X509 *issuer, int nid, const char *val)
{
	X509V3_CTX ctx;
	X509V3_set_ctx_nodb(&ctx);
	X509V3_set_ctx(&ctx, issuer, cert, NULL, NULL, 0);
	X509_EXTENSION *ex = X509V3_EXT_conf_nid(NULL, &ctx, nid, (char *)val);
	if (ex) {
		X509_add_ext(cert, ex, -1);
		X509_EXTENSION_free(ex);
	}
}

static uint8_t *
make_test_cert_der(
    EVP_PKEY *subj_key, EVP_PKEY *issuer_key,
    X509 *issuer_cert,
    const char *cn, long serial,
    const char *bc, const char *ku, const char *eku, const char *san,
    size_t *out_len, X509 **out_x509)
{
	X509 *x = X509_new();
	X509_set_version(x, 2L);
	ASN1_INTEGER_set(X509_get_serialNumber(x), serial);
	X509_gmtime_adj(X509_getm_notBefore(x), -86400L);
	X509_gmtime_adj(X509_getm_notAfter(x), 86400L * 365L);
	X509_NAME *name = X509_get_subject_name(x);
	X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char *)cn, -1, -1, 0);
	X509_set_issuer_name(x, issuer_cert ? X509_get_subject_name(issuer_cert) : name);
	X509_set_pubkey(x, subj_key);

	X509 *ctx_issuer = issuer_cert ? issuer_cert : x;
	if (bc)  add_ext(x, ctx_issuer, NID_basic_constraints, bc);
	if (ku)  add_ext(x, ctx_issuer, NID_key_usage, ku);
	if (eku) add_ext(x, ctx_issuer, NID_ext_key_usage, eku);
	if (san) add_ext(x, ctx_issuer, NID_subject_alt_name, san);

	X509_sign(x, issuer_key, EVP_sha256());

	int len = i2d_X509(x, NULL);
	uint8_t *der = (uint8_t *)malloc((size_t)len);
	unsigned char *p = der;
	i2d_X509(x, &p);
	*out_len = (size_t)len;
	if (out_x509) {
		*out_x509 = x;
	} else {
		X509_free(x);
	}
	return der;
}

static EVP_PKEY *
gen_rsa2048(void)
{
	EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, NULL);
	EVP_PKEY *pkey = NULL;
	if (kctx && EVP_PKEY_keygen_init(kctx) > 0 &&
	    EVP_PKEY_CTX_set_rsa_keygen_bits(kctx, 2048) > 0) {
		(void)EVP_PKEY_keygen(kctx, &pkey);
	}
	EVP_PKEY_CTX_free(kctx);
	return pkey;
}

static void
test_f46_16_p2_rfc5280_strictness(void)
{
	EVP_PKEY *k_root = gen_rsa2048();
	EVP_PKEY *k_sub  = gen_rsa2048();
	EVP_PKEY *k_leaf = gen_rsa2048();
	CHECK(k_root && k_sub && k_leaf, "generated synthetic RSA-2048 keys");
	if (!k_root || !k_sub || !k_leaf) return;

	const int64_t now_unix = (int64_t)time(NULL);
	struct vayu_ruca_policy_ctx ctx2 = make_ssl_ctx(VAYU_RUCA_MODE_STRICT_RU);

	X509 *x_root = NULL, *x_sub = NULL;
	size_t root_len = 0, sub_len = 0;
	uint8_t *root_der = make_test_cert_der(
	    k_root, k_root, NULL, "Test MinCifry Root", 1,
	    "critical,CA:TRUE,pathlen:2", "critical,keyCertSign,cRLSign", NULL, NULL,
	    &root_len, &x_root);
	uint8_t *sub_der = make_test_cert_der(
	    k_sub, k_root, x_root, "Test MinCifry Sub", 2,
	    "critical,CA:TRUE,pathlen:0", "critical,digitalSignature,keyCertSign,cRLSign", NULL, NULL,
	    &sub_len, &x_sub);

	/* 1. Compliant leaf (KU=digitalSignature, EKU=serverAuth) -> OK */
	{
		size_t llen = 0;
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_sub, x_sub, "qr.nspk.ru", 10,
		    "CA:FALSE", "digitalSignature", "serverAuth", "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[2] = { { lder, llen }, { sub_der, sub_len } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 2U, NULL, 0U,
		          root_der, root_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_OK,
		      "P2 baseline compliant synthetic chain PASS");
		free(lder);
	}

	/* 2. Leaf with keyEncipherment (no digitalSignature) + serverAuth -> OK */
	{
		size_t llen = 0;
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_sub, x_sub, "qr.nspk.ru", 11,
		    "CA:FALSE", "keyEncipherment", "serverAuth", "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[2] = { { lder, llen }, { sub_der, sub_len } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 2U, NULL, 0U,
		          root_der, root_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_OK,
		      "P2 leaf KU=keyEncipherment PASS");
		free(lder);
	}

	/* 3. Leaf with anyExtendedKeyUsage ONLY -> REJECT (VAYU_F46_ERR_LEAF_EKU) */
	{
		size_t llen = 0;
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_sub, x_sub, "qr.nspk.ru", 12,
		    "CA:FALSE", "digitalSignature", "2.5.29.37.0", "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[2] = { { lder, llen }, { sub_der, sub_len } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 2U, NULL, 0U,
		          root_der, root_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_ERR_LEAF_EKU,
		      "P2 leaf with anyExtendedKeyUsage ONLY MUST REJECT");
		free(lder);
	}

	/* 4. Leaf with serverAuth + anyExtendedKeyUsage -> REJECT (unsafe anyEKU on leaf!) */
	{
		size_t llen = 0;
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_sub, x_sub, "qr.nspk.ru", 13,
		    "CA:FALSE", "digitalSignature", "serverAuth,2.5.29.37.0", "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[2] = { { lder, llen }, { sub_der, sub_len } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 2U, NULL, 0U,
		          root_der, root_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_ERR_LEAF_EKU,
		      "P2 leaf with serverAuth + anyExtendedKeyUsage MUST REJECT");
		free(lder);
	}

	/* 5. Leaf with NO EKU extension -> REJECT (strict Apple HT210176 serverAuth required) */
	{
		size_t llen = 0;
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_sub, x_sub, "qr.nspk.ru", 14,
		    "CA:FALSE", "digitalSignature", NULL, "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[2] = { { lder, llen }, { sub_der, sub_len } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 2U, NULL, 0U,
		          root_der, root_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_ERR_LEAF_EKU,
		      "P2 leaf missing EKU MUST REJECT");
		free(lder);
	}

	/* 6. Leaf with KU=keyAgreement only (no digitalSignature/keyEncipherment) -> REJECT */
	{
		size_t llen = 0;
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_sub, x_sub, "qr.nspk.ru", 15,
		    "CA:FALSE", "keyAgreement", "serverAuth", "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[2] = { { lder, llen }, { sub_der, sub_len } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 2U, NULL, 0U,
		          root_der, root_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_ERR_LEAF_KEY_USAGE,
		      "P2 leaf KU=keyAgreement without digitalSignature/keyEncipherment MUST REJECT");
		free(lder);
	}

	/* 7. Leaf with KU=digitalSignature,cRLSign -> REJECT */
	{
		size_t llen = 0;
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_sub, x_sub, "qr.nspk.ru", 16,
		    "CA:FALSE", "digitalSignature,cRLSign", "serverAuth", "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[2] = { { lder, llen }, { sub_der, sub_len } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 2U, NULL, 0U,
		          root_der, root_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_ERR_LEAF_KEY_USAGE,
		      "P2 leaf with cRLSign MUST REJECT");
		free(lder);
	}

	/* 8. Intermediate CA WITHOUT KeyUsage -> MUST REJECT (R46-06 P2!) */
	{
		X509 *x_sub_noku = NULL;
		size_t sub_noku_len = 0, llen = 0;
		uint8_t *sub_noku_der = make_test_cert_der(
		    k_sub, k_root, x_root, "Sub No KU", 20,
		    "critical,CA:TRUE,pathlen:0", NULL, NULL, NULL,
		    &sub_noku_len, &x_sub_noku);
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_sub, x_sub_noku, "qr.nspk.ru", 21,
		    "CA:FALSE", "digitalSignature", "serverAuth", "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[2] = { { lder, llen }, { sub_noku_der, sub_noku_len } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 2U, NULL, 0U,
		          root_der, root_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) != VAYU_F46_OK,
		      "P2 intermediate CA without KeyUsage MUST REJECT");
		free(lder);
		free(sub_noku_der);
		X509_free(x_sub_noku);
	}

	/* 9. Intermediate CA with EKU restricted to emailProtection -> MUST REJECT */
	{
		X509 *x_sub_email = NULL;
		size_t sub_em_len = 0, llen = 0;
		uint8_t *sub_em_der = make_test_cert_der(
		    k_sub, k_root, x_root, "Sub Email Only", 22,
		    "critical,CA:TRUE,pathlen:0", "critical,keyCertSign", "emailProtection", NULL,
		    &sub_em_len, &x_sub_email);
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_sub, x_sub_email, "qr.nspk.ru", 23,
		    "CA:FALSE", "digitalSignature", "serverAuth", "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[2] = { { lder, llen }, { sub_em_der, sub_em_len } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 2U, NULL, 0U,
		          root_der, root_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) != VAYU_F46_OK,
		      "P2 intermediate CA with emailProtection-only EKU MUST REJECT");
		free(lder);
		free(sub_em_der);
		X509_free(x_sub_email);
	}

	/* 10. Root CA WITHOUT KeyUsage -> VAYU_F46_ERR_ROOT_INVALID_CA */
	{
		size_t rn_len = 0, llen = 0;
		X509 *x_rn = NULL;
		uint8_t *rn_der = make_test_cert_der(
		    k_root, k_root, NULL, "Root No KU", 30,
		    "critical,CA:TRUE", NULL, NULL, NULL, &rn_len, &x_rn);
		uint8_t *lder = make_test_cert_der(
		    k_leaf, k_root, x_rn, "qr.nspk.ru", 31,
		    "CA:FALSE", "digitalSignature", "serverAuth", "DNS:qr.nspk.ru", &llen, NULL);
		struct vayu_der_buf ch[1] = { { lder, llen } };
		CHECK(vayu_ruca_verify_chain_f46(&ctx2, "qr.nspk.ru", 10U, ch, 1U, NULL, 0U,
		          rn_der, rn_len, now_unix, openssl_sig_verify_cb, NULL, NULL, 0U) == VAYU_F46_ERR_ROOT_INVALID_CA,
		      "P2 root CA without KeyUsage MUST REJECT");
		free(lder);
		free(rn_der);
		X509_free(x_rn);
	}

	free(root_der);
	free(sub_der);
	X509_free(x_root);
	X509_free(x_sub);
	EVP_PKEY_free(k_root);
	EVP_PKEY_free(k_sub);
	EVP_PKEY_free(k_leaf);
}
#endif

static bool
test_read_full_exact(int fd, uint8_t *buf, size_t want)
{
	size_t got = 0;
	while (got < want) {
		ssize_t r = read(fd, buf + got, want - got);
		if (r < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (r == 0) return false;
		got += (size_t)r;
	}
	uint8_t extra = 0;
	for (;;) {
		ssize_t r = read(fd, &extra, 1);
		if (r < 0 && errno == EINTR) continue;
		if (r != 0) return false;
		break;
	}
	return true;
}

static void
test_cloexec_and_short_read_loop(void)
{
	/* Verify O_CLOEXEC sets FD_CLOEXEC */
	int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
	CHECK(fd >= 0, "open /dev/null with O_CLOEXEC");
	if (fd >= 0) {
		int flags = fcntl(fd, F_GETFD);
		CHECK(flags >= 0 && (flags & FD_CLOEXEC) != 0, "FD_CLOEXEC bit is set");
		struct stat st;
		CHECK(fstat(fd, &st) == 0 && !S_ISREG(st.st_mode), "/dev/null is rejected by S_ISREG");
		close(fd);
	}

	/* Verify short-read loop reassembles multi-chunk reads and catches trailing byte / early EOF */
	int pfd[2] = { -1, -1 };
	bool p1_ok = (pipe(pfd) == 0);
	CHECK(p1_ok, "create pipe for short-read test");
	if (p1_ok) {
		const uint8_t payload[64] = {
			0x30, 0x82, 0x01, 0x02, 0xaa, 0xbb, 0xcc, 0xdd,
			0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88
		};
		CHECK(write(pfd[1], payload, 13) == 13, "write chunk 1");
		CHECK(write(pfd[1], payload + 13, 17) == 17, "write chunk 2");
		CHECK(write(pfd[1], payload + 30, 34) == 34, "write chunk 3");
		close(pfd[1]);
		uint8_t out[64];
		memset(out, 0, sizeof(out));
		CHECK(test_read_full_exact(pfd[0], out, sizeof(payload)), "short-read loop succeeds on exact size");
		CHECK(memcmp(out, payload, sizeof(payload)) == 0, "short-read loop reassembled exact bytes");
		close(pfd[0]);
	}

	/* Verify early EOF fails */
	int pfd2[2];
	if (pipe(pfd2) == 0) {
		const uint8_t short_data[10] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
		CHECK(write(pfd2[1], short_data, sizeof(short_data)) == 10, "write short payload");
		close(pfd2[1]);
		uint8_t out[16];
		CHECK(!test_read_full_exact(pfd2[0], out, 16), "short-read loop rejects early EOF");
		close(pfd2[0]);
	}

	/* Verify unexpected trailing byte fails */
	int pfd3[2];
	if (pipe(pfd3) == 0) {
		const uint8_t extra_data[17] = { 0 };
		CHECK(write(pfd3[1], extra_data, sizeof(extra_data)) == 17, "write oversize payload");
		close(pfd3[1]);
		uint8_t out[16];
		CHECK(!test_read_full_exact(pfd3[0], out, 16), "short-read loop rejects trailing byte past fstat size");
		close(pfd3[0]);
	}
}

static void
test_der_fuzz_and_bootarg(void)
{
	/* Strict DER length rejection */
	struct vayu_der_tlv tlv;
	size_t pos = 0;
	const uint8_t indef[4] = { 0x30, 0x80, 0x00, 0x00 };
	CHECK(!vayu_der_read_tlv(indef, sizeof(indef), &pos, &tlv), "BER indefinite length rejected");

	pos = 0;
	const uint8_t nonmin[4] = { 0x30, 0x81, 0x01, 0x00 };
	CHECK(!vayu_der_read_tlv(nonmin, sizeof(nonmin), &pos, &tlv), "non-minimal long length rejected");

	pos = 0;
	const uint8_t lead0[5] = { 0x30, 0x82, 0x00, 0x80, 0x00 };
	CHECK(!vayu_der_read_tlv(lead0, sizeof(lead0), &pos, &tlv), "leading zero DER length rejected");

	/* Truncated / trailing garbage cert rejected */
	struct vayu_x509_cert parsed;
	CHECK(!vayu_x509_parse_cert(kTestNspkLeafDer, sizeof(kTestNspkLeafDer) - 1U, &parsed),
	      "truncated cert rejected");
	uint8_t trailing[sizeof(kTestNspkLeafDer) + 1U];
	memcpy(trailing, kTestNspkLeafDer, sizeof(kTestNspkLeafDer));
	trailing[sizeof(kTestNspkLeafDer)] = 0x00U;
	CHECK(!vayu_x509_parse_cert(trailing, sizeof(trailing), &parsed),
	      "trailing garbage cert rejected");

	/* Deterministic mutation fuzzing (500 cases) under ASan + UBSan: must never crash/UB */
	uint32_t rng = 0x4616cafeU;
	uint8_t mut[sizeof(kTestNspkLeafDer)];
	for (int iter = 0; iter < 500; iter++) {
		memcpy(mut, kTestNspkLeafDer, sizeof(mut));
		rng = rng * 1664525U + 1013904223U;
		size_t cut = (size_t)(rng % sizeof(mut));
		if ((iter & 3) == 0) {
			(void)vayu_x509_parse_cert(mut, cut, &parsed);
		} else {
			for (int k = 0; k < 4; k++) {
				rng = rng * 1664525U + 1013904223U;
				size_t idx = (size_t)(rng % sizeof(mut));
				mut[idx] ^= (uint8_t)(rng >> 24);
			}
			(void)vayu_x509_parse_cert(mut, sizeof(mut), &parsed);
		}
		g_pass++;
	}

	/* Boot-arg last-wins parser checks */
	CHECK(vayu_ruca_parse_bootarg("vayu_ruca_scoped=2", "vayu_ruca_scoped") == 2U, "bootarg=2");
	CHECK(vayu_ruca_parse_bootarg("vayu_ruca_scoped=2 vayu_ruca_scoped=0", "vayu_ruca_scoped") == 0U,
	      "last-wins bootarg=0 disables RUCA");
	CHECK(vayu_ruca_parse_bootarg("foo_vayu_ruca_scoped=2", "vayu_ruca_scoped") == 0U,
	      "token boundary enforced");
}

int
main(void)
{
	test_domain_scoping_matrix();
	test_real_cert_der_parsing();
	test_rfc6125_wildcards();
	test_full_chain_verification();
	test_f46_16_p0_revocation_and_dual_pass_gate();
#ifdef F46_USE_OPENSSL
	test_f46_16_p2_rfc5280_strictness();
#endif
	test_cloexec_and_short_read_loop();
	test_der_fuzz_and_bootarg();

	printf("TEST_F46_16: %d PASS, %d FAIL\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

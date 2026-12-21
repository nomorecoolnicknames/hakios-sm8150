/*
 * test_f43_07.c -- Comprehensive ASan + UBSan C11 host test suite for F43-07
 * (iOS 27 SweetKeyStore kHK* + Goodix GF3626 Touch ID state machine).
 *
 * Build & run:
 *   gcc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -o test_f43_07 test_f43_07.c && ./test_f43_07
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_sweetkeystore_f43_logic.h"

static unsigned g_pass = 0;
static unsigned g_fail = 0;

#define CHECK(desc, cond) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [line %d]: %s\n", __LINE__, (desc)); \
	} \
} while (0)

/* Minimal DER SET parser to verify exact ASN.1 output of vayu_sks_encode_device_state_der */
static bool
der_find_uint(const uint8_t *der, size_t len, const char *want_key, uint64_t *out_val)
{
	if (len < 2u || der[0] != 0x31u) {
		return false;
	}
	size_t i = 2u;
	size_t body_len = der[1];
	if ((der[1] & 0x80u) != 0u) {
		unsigned nbytes = der[1] & 0x7fu;
		if (nbytes == 0u || nbytes > 2u || 2u + nbytes > len) {
			return false;
		}
		body_len = 0u;
		for (unsigned b = 0u; b < nbytes; b++) {
			body_len = (body_len << 8) | der[2u + b];
		}
		i = 2u + nbytes;
	}
	if (i + body_len != len) {
		return false;
	}
	size_t wklen = strlen(want_key);
	while (i + 2u <= len) {
		if (der[i] != 0x30u || (der[i + 1u] & 0x80u) != 0u) {
			return false;
		}
		size_t seq_end = i + 2u + der[i + 1u];
		if (seq_end > len) {
			return false;
		}
		size_t k = i + 2u;
		if (k + 2u > seq_end || der[k] != 0x0cu) {
			return false;
		}
		size_t klen = der[k + 1u];
		size_t v = k + 2u + klen;
		if (v + 2u > seq_end || der[v] != 0x02u) {
			return false;
		}
		size_t vlen = der[v + 1u];
		if (v + 2u + vlen != seq_end || vlen == 0u || vlen > 9u) {
			return false;
		}
		if (klen == wklen && memcmp(der + k + 2u, want_key, wklen) == 0) {
			uint64_t val = 0u;
			for (size_t b = 0u; b < vlen; b++) {
				val = (val << 8) | der[v + 2u + b];
			}
			*out_val = val;
			return true;
		}
		i = seq_end;
	}
	return false;
}

static size_t
build_change_secret_req(uint8_t *buf, size_t cap,
    const char *old_s, const char *new_s, const uint8_t *blob, uint32_t blob_len)
{
	struct vayu_sks_hk_change_secret h;
	uint32_t olen = old_s ? (uint32_t)strlen(old_s) : 0u;
	uint32_t nlen = new_s ? (uint32_t)strlen(new_s) : 0u;
	size_t total = sizeof(h) + olen + nlen + blob_len;
	if (total > cap) {
		return 0u;
	}
	h.magic = VAYU_SKS_HK_CHANGE_MAGIC;
	h.old_length = olen;
	h.new_length = nlen;
	h.blob_length = blob_len;
	memcpy(buf, &h, sizeof(h));
	size_t off = sizeof(h);
	if (olen > 0u) {
		memcpy(buf + off, old_s, olen);
		off += olen;
	}
	if (nlen > 0u) {
		memcpy(buf + off, new_s, nlen);
		off += nlen;
	}
	if (blob_len > 0u && blob != NULL) {
		memcpy(buf + off, blob, blob_len);
		off += blob_len;
	}
	return off;
}

static void
test_sha256_vector(void)
{
	/* Standard NIST FIPS 180-4 vector: SHA-256("abc") */
	static const uint8_t expect_abc[32] = {
		0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
		0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
		0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
		0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
	};
	uint8_t digest[32];
	vayu_sks_sha256_two((const uint8_t *)"ab", 2u, (const uint8_t *)"c", 1u, digest);
	CHECK("SHA-256('abc') NIST vector matches", memcmp(digest, expect_abc, 32u) == 0);
	CHECK("ct_equal true on identical digests", vayu_sks_ct_equal(digest, expect_abc, 32u));
	digest[31] ^= 0x01u;
	CHECK("ct_equal false on 1-bit flip", !vayu_sks_ct_equal(digest, expect_abc, 32u));
}

static void
test_bio27_off_invariance(void)
{
	struct vayu_sks_state st;
	vayu_sks_init(&st);

	/* vayu_bio27=0, sweetspeed=0x400000 (default i27 daily boot) */
	struct vayu_sks_config cfg = vayu_sks_resolve_config(
	    0u, 1u, 1u, 1u, false, 0u, VAYU_SKS_SPEED_AKS_NOPASSCODE);
	CHECK("vayu_bio27=0 disables bio27", !cfg.bio27_enabled);
	CHECK("sweetspeed&0x400000 preserved when bio27=0", cfg.nopasscode_contract);

	uint64_t out[7] = { 0 };
	uint32_t cnt = 0u;
	CHECK("kHKStatus returns Unsupported when vayu_bio27=0",
	    vayu_sks_hk_status(&st, &cfg, 1000u, out, 7u, &cnt) == VAYU_SKS_RET_UNSUPPORTED);

	bool changed = true, first = true;
	CHECK("kHKBioUnlock (root) returns Unsupported when vayu_bio27=0",
	    vayu_sks_hk_bio_unlock(&st, &cfg, 0u, 1000u, &changed, &first) == VAYU_SKS_RET_UNSUPPORTED);
	CHECK("kHKBioUnlock (non-root) returns Unsupported when vayu_bio27=0",
	    vayu_sks_hk_bio_unlock(&st, &cfg, 501u, 1000u, &changed, &first) == VAYU_SKS_RET_UNSUPPORTED);
	CHECK("kHKBioUnlock no-op leaves changed=false", !changed && !first);

	uint8_t req[64];
	size_t rlen = build_change_secret_req(req, sizeof(req), "", "123456", NULL, 0u);
	CHECK("kHKChangeSecret returns Unsupported when vayu_bio27=0",
	    vayu_sks_hk_change_secret(&st, &cfg, 0u, req, rlen, NULL, 1000u, &changed, &first) == VAYU_SKS_RET_UNSUPPORTED);

	uint8_t blob[32];
	uint32_t blen = 0u;
	CHECK("kHKCopyBlob returns Unsupported when vayu_bio27=0",
	    vayu_sks_hk_copy_blob(&st, &cfg, blob, sizeof(blob), &blen) == VAYU_SKS_RET_UNSUPPORTED);

	/* Existing sweetspeed&0x400000 contract values */
	CHECK("sweetspeed&0x400000 ss == 0x6", vayu_sks_state_flags(&st, &cfg, 1000u) == 0x6u);
	CHECK("sweetspeed&0x400000 sls == 3 (Disabled)", vayu_sks_lock_state(&st, &cfg) == 3u);
	CHECK("sweetspeed&0x400000 sls_ext == 3 (Disabled)", vayu_sks_lock_state_extended(&st, &cfg, 1000u) == 3u);
	CHECK("sweetspeed&0x400000 lock_device is no-op OK",
	    vayu_sks_lock_device(&st, &changed) == VAYU_SKS_RET_OK && !changed && !st.locked);

	/* Legacy without sweetspeed&0x400000 */
	struct vayu_sks_config cfg_legacy = vayu_sks_resolve_config(0u, 0u, 0u, 0u, false, 0u, 0u);
	CHECK("legacy (no 0x400000) ss == 0x4", vayu_sks_state_flags(&st, &cfg_legacy, 1000u) == 0x4u);
	CHECK("legacy (no 0x400000) sls == 0", vayu_sks_lock_state(&st, &cfg_legacy) == 0u);
}

static void
test_non_root_rejection_and_nopasscode_f42_09_guard(void)
{
	struct vayu_sks_state st;
	vayu_sks_init(&st);

	/* Scenario 1: vayu_bio27=1, vayu_bio_unlock_f41=0, vayu_passcode=0, sweetspeed=0x400000 */
	struct vayu_sks_config cfg_no_f41 = vayu_sks_resolve_config(
	    1u, 0u, 0u, 0u, false, 0u, VAYU_SKS_SPEED_AKS_NOPASSCODE);
	bool changed = false, first = false;

	CHECK("non-root (uid 501) rejected EPERM FIRST even without f41",
	    vayu_sks_hk_bio_unlock(&st, &cfg_no_f41, 501u, 1000u, &changed, &first) == VAYU_SKS_RET_NOT_PRIVILEGED);
	CHECK("non-root (uid 1) rejected EPERM",
	    vayu_sks_hk_bio_unlock(&st, &cfg_no_f41, 1u, 1000u, &changed, &first) == VAYU_SKS_RET_NOT_PRIVILEGED);
	CHECK("non-root (uid 65534) rejected EPERM",
	    vayu_sks_hk_bio_unlock(&st, &cfg_no_f41, 65534u, 1000u, &changed, &first) == VAYU_SKS_RET_NOT_PRIVILEGED);
	CHECK("root kHKBioUnlock without f41/bio_unlock in no-passcode mode returns Unsupported",
	    vayu_sks_hk_bio_unlock(&st, &cfg_no_f41, 0u, 1000u, &changed, &first) == VAYU_SKS_RET_UNSUPPORTED);

	/* Scenario 2: F42-09 guard -- vayu_bio27=1 vayu_bio_unlock_f41=1 vayu_passcode=0 sweetspeed=0x400000 */
	struct vayu_sks_config cfg_f41 = vayu_sks_resolve_config(
	    1u, 1u, 0u, 0u, false, 0u, VAYU_SKS_SPEED_AKS_NOPASSCODE);
	CHECK("non-root (uid 501) still rejected EPERM with f41=1",
	    vayu_sks_hk_bio_unlock(&st, &cfg_f41, 501u, 1000u, &changed, &first) == VAYU_SKS_RET_NOT_PRIVILEGED);
	CHECK("F42-09: root kHKBioUnlock succeeds in no-passcode mode with vayu_bio_unlock_f41=1",
	    vayu_sks_hk_bio_unlock(&st, &cfg_f41, 0u, 1000u, &changed, &first) == VAYU_SKS_RET_OK);
	CHECK("notify_state updated on root bio unlock", st.notify_state);
	CHECK("sweetspeed&0x400000 contract STILL intact (ss=0x6, sls=3)",
	    vayu_sks_state_flags(&st, &cfg_f41, 1000u) == 0x6u &&
	    vayu_sks_lock_state(&st, &cfg_f41) == 3u &&
	    vayu_sks_lock_state_extended(&st, &cfg_f41, 1000u) == 3u);

	/* Verify kHKStatus 5-scalar and 7-scalar ABI */
	uint64_t out5[5] = { 99, 99, 99, 99, 99 };
	uint32_t cnt = 0u;
	CHECK("kHKStatus rejects cap < 5 with BadArgument",
	    vayu_sks_hk_status(&st, &cfg_f41, 1000u, out5, 4u, &cnt) == VAYU_SKS_RET_BAD_ARGUMENT);
	CHECK("kHKStatus 5-scalar ABI succeeds",
	    vayu_sks_hk_status(&st, &cfg_f41, 1000u, out5, 5u, &cnt) == VAYU_SKS_RET_OK && cnt == 5u);
	CHECK("kHKStatus 5-scalar values match no-passcode contract",
	    out5[0] == 0u && out5[1] == 3u && out5[2] == 0u && out5[3] == 0u && out5[4] == 0u);

	uint64_t out7[7] = { 0 };
	CHECK("kHKStatus 7-scalar extended ABI succeeds",
	    vayu_sks_hk_status(&st, &cfg_f41, 1000u, out7, 7u, &cnt) == VAYU_SKS_RET_OK && cnt == 7u);
	CHECK("kHKStatus 7-scalar reports READY + wire lockout 0x208",
	    out7[5] == VAYU_SKS_BIO_STATE_READY && out7[6] == VAYU_SKS_WIRE_LOCKOUT_NONE);
}

static void
test_root_bio_unlock_and_nil_passcode_promotion(void)
{
	struct vayu_sks_state st;
	vayu_sks_init(&st);

	struct vayu_sks_config cfg = vayu_sks_resolve_config(
	    1u, 1u, 0u, 1u, false, 0u, VAYU_SKS_SPEED_AKS_NOPASSCODE);

	const uint8_t sample_blob[8] = { 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04 };
	const uint8_t salt[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
	uint8_t req[128];
	size_t rlen = build_change_secret_req(req, sizeof(req), "", "246810", sample_blob, sizeof(sample_blob));
	CHECK("changeSecret request built", rlen > 0u);

	bool changed = false, first = false;
	CHECK("non-root kHKChangeSecret rejected EPERM",
	    vayu_sks_hk_change_secret(&st, &cfg, 501u, req, rlen, salt, 10ULL * VAYU_SKS_NSEC_PER_SEC, &changed, &first)
	    == VAYU_SKS_RET_NOT_PRIVILEGED);
	CHECK("root kHKChangeSecret sets passcode & blob",
	    vayu_sks_hk_change_secret(&st, &cfg, 0u, req, rlen, salt, 10ULL * VAYU_SKS_NSEC_PER_SEC, &changed, &first)
	    == VAYU_SKS_RET_OK && changed && st.has_passcode && !st.locked && st.generation == 1u);

	uint8_t got_blob[16];
	uint32_t got_len = 0u;
	CHECK("kHKCopyBlob rejects small buffer with NoSpace",
	    vayu_sks_hk_copy_blob(&st, &cfg, got_blob, 4u, &got_len) == VAYU_SKS_RET_NO_SPACE);
	CHECK("kHKCopyBlob returns exact stored blob",
	    vayu_sks_hk_copy_blob(&st, &cfg, got_blob, sizeof(got_blob), &got_len) == VAYU_SKS_RET_OK &&
	    got_len == sizeof(sample_blob) && memcmp(got_blob, sample_blob, sizeof(sample_blob)) == 0);

	/* Lock device */
	uint64_t t0 = 100ULL * VAYU_SKS_NSEC_PER_SEC;
	CHECK("kAKSLockDevice transitions unlocked -> locked",
	    vayu_sks_lock_device(&st, &changed) == VAYU_SKS_RET_OK && changed && st.locked);
	CHECK("locked state flags == 0x5 (Locked | UnlockedOnce)",
	    vayu_sks_state_flags(&st, &cfg, t0) == 0x5u);
	CHECK("locked sls == 1, sls_ext == 1",
	    vayu_sks_lock_state(&st, &cfg) == 1u && vayu_sks_lock_state_extended(&st, &cfg, t0) == 1u);

	/* Nil-passcode while locked MUST fail and MUST NOT count as failed attempt */
	CHECK("nil-passcode unlock while locked rejected (WrongPasscode)",
	    vayu_sks_try_passcode(&st, &cfg, NULL, 0u, true, t0, &changed, &first) == VAYU_SKS_RET_NOT_READABLE);
	CHECK("nil-passcode rejection does not increment failedAttempts", st.failed_attempts == 0u && st.locked);

	/* Non-root bio unlock while locked MUST fail with EPERM */
	CHECK("non-root kHKBioUnlock while locked rejected EPERM",
	    vayu_sks_hk_bio_unlock(&st, &cfg, 501u, t0, &changed, &first) == VAYU_SKS_RET_NOT_PRIVILEGED && st.locked);

	/* Root bio unlock transitions locked -> BioUnlocked (sls_ext=7) for 15s */
	CHECK("root kHKBioUnlock succeeds and sets changed=true",
	    vayu_sks_hk_bio_unlock(&st, &cfg, 0u, t0, &changed, &first) == VAYU_SKS_RET_OK && changed && !st.locked);
	CHECK("basic lockState is 0 while extended lockState is 7 (BioUnlocked)",
	    vayu_sks_lock_state(&st, &cfg) == 0u &&
	    vayu_sks_lock_state_extended(&st, &cfg, t0 + 1000u) == VAYU_SKS_LOCK_BIO_UNLOCKED);

	/* Verify DER encoding splits selector 17 (sls=0) vs selector 35 (sls=7) */
	uint8_t der17[192], der35[192];
	size_t d17 = vayu_sks_encode_device_state_der(&st, &cfg, false, t0 + 1000u, der17, sizeof(der17));
	size_t d35 = vayu_sks_encode_device_state_der(&st, &cfg, true, t0 + 1000u, der35, sizeof(der35));
	uint64_t v_sls17 = 99u, v_sls35 = 99u, v_ss35 = 99u, v_sgs35 = 99u;
	CHECK("DER selector 17 encodes sls=0",
	    d17 > 0u && der_find_uint(der17, d17, "sls", &v_sls17) && v_sls17 == 0u);
	CHECK("DER selector 35 encodes sls=7 (BioUnlocked), ss=0x4, sgs=1",
	    d35 > 0u &&
	    der_find_uint(der35, d35, "sls", &v_sls35) && v_sls35 == 7u &&
	    der_find_uint(der35, d35, "ss", &v_ss35) && v_ss35 == 4u &&
	    der_find_uint(der35, d35, "sgs", &v_sgs35) && v_sgs35 == 1u);

	/* Extended kHKStatus reports BIO_UNLOCKED(2) + wire lockout 0x208 */
	uint64_t st7[7] = { 0 };
	uint32_t cnt = 0u;
	CHECK("kHKStatus during BioUnlocked reports BIO_UNLOCKED + 0x208",
	    vayu_sks_hk_status(&st, &cfg, t0 + 1000u, st7, 7u, &cnt) == VAYU_SKS_RET_OK &&
	    cnt == 7u && st7[0] == 1u && st7[1] == 0u &&
	    st7[5] == VAYU_SKS_BIO_STATE_BIO_UNLOCKED && st7[6] == VAYU_SKS_WIRE_LOCKOUT_NONE);

	/* Verify-only (unlock=false) with nil-passcode must fail and keep BioUnlocked active */
	CHECK("verify-only nil-passcode rejected during BioUnlocked",
	    vayu_sks_try_passcode(&st, &cfg, NULL, 0u, false, t0 + 2000u, &changed, &first) == VAYU_SKS_RET_NOT_READABLE);
	CHECK("BioUnlocked still active after verify-only nil attempt",
	    vayu_sks_lock_state_extended(&st, &cfg, t0 + 2000u) == VAYU_SKS_LOCK_BIO_UNLOCKED);

	/* Nil-passcode unlock confirmation promotes BioUnlocked(7) -> Unlocked(0) */
	CHECK("nil-passcode unlock promotes BioUnlocked(7) -> Unlocked(0)",
	    vayu_sks_try_passcode(&st, &cfg, NULL, 0u, true, t0 + 3000u, &changed, &first) == VAYU_SKS_RET_OK &&
	    changed && !st.bio_unlocked);
	CHECK("sls_ext is 0 after nil-passcode promotion",
	    vayu_sks_lock_state_extended(&st, &cfg, t0 + 4000u) == 0u);
	CHECK("second nil-passcode unlock rejected (one-shot promotion)",
	    vayu_sks_try_passcode(&st, &cfg, NULL, 0u, true, t0 + 5000u, &changed, &first) == VAYU_SKS_RET_NOT_READABLE);

	/* 15s TTL expiration test */
	uint64_t t1 = 200ULL * VAYU_SKS_NSEC_PER_SEC;
	CHECK("re-lock succeeds", vayu_sks_lock_device(&st, &changed) == VAYU_SKS_RET_OK && st.locked);
	CHECK("root kHKBioUnlock re-arms BioUnlocked(7)",
	    vayu_sks_hk_bio_unlock(&st, &cfg, 0u, t1, &changed, &first) == VAYU_SKS_RET_OK);
	CHECK("BioUnlocked active at t1 + 14.999s",
	    vayu_sks_lock_state_extended(&st, &cfg, t1 + VAYU_SKS_BIO_UNLOCK_TTL_NS - 1u) == 7u);
	CHECK("BioUnlocked expires at t1 + 15.000s",
	    vayu_sks_lock_state_extended(&st, &cfg, t1 + VAYU_SKS_BIO_UNLOCK_TTL_NS) == 0u);
	CHECK("nil-passcode rejected after 15s TTL expiry",
	    vayu_sks_try_passcode(&st, &cfg, NULL, 0u, true, t1 + VAYU_SKS_BIO_UNLOCK_TTL_NS, &changed, &first)
	    == VAYU_SKS_RET_NOT_READABLE);

	/* Lock immediately clears BioUnlocked */
	uint64_t t2 = 300ULL * VAYU_SKS_NSEC_PER_SEC;
	CHECK("lock + bio unlock arms BioUnlocked",
	    vayu_sks_lock_device(&st, &changed) == VAYU_SKS_RET_OK &&
	    vayu_sks_hk_bio_unlock(&st, &cfg, 0u, t2, &changed, &first) == VAYU_SKS_RET_OK &&
	    vayu_sks_lock_state_extended(&st, &cfg, t2 + 1000u) == 7u);
	CHECK("kAKSLockDevice clears BioUnlocked immediately",
	    vayu_sks_lock_device(&st, &changed) == VAYU_SKS_RET_OK &&
	    !st.bio_unlocked && st.locked && vayu_sks_lock_state_extended(&st, &cfg, t2 + 2000u) == 1u);
}

static void
test_lockout_0x208_bfu_and_backoff_contract(void)
{
	struct vayu_sks_state st;
	vayu_sks_init(&st);

	/* Strict F42-09 BFU override: vayu_bio_unlock_f41=1 with explicit vayu_bio_bfu_ok=0 */
	struct vayu_sks_config cfg_strict_bfu = vayu_sks_resolve_config(
	    1u, 1u, 0u, 1u, true, 0u, VAYU_SKS_SPEED_AKS_NOPASSCODE);
	CHECK("F42-09: explicit vayu_bio_bfu_ok=0 wins over vayu_bio_unlock_f41=1",
	    !cfg_strict_bfu.bio_bfu_ok);

	const uint8_t salt[16] = { 9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6 };
	uint8_t req[128];
	size_t rlen = build_change_secret_req(req, sizeof(req), "", "654321", NULL, 0u);
	bool changed = false, first = false;
	CHECK("setup passcode",
	    vayu_sks_hk_change_secret(&st, &cfg_strict_bfu, 0u, req, rlen, salt, 1ULL * VAYU_SKS_NSEC_PER_SEC, &changed, &first)
	    == VAYU_SKS_RET_OK);

	/* Simulate reboot into BFU */
	vayu_sks_apply_boot_bfu(&st, &cfg_strict_bfu);
	uint64_t t = 50ULL * VAYU_SKS_NSEC_PER_SEC;
	CHECK("strict BFU: unlocked_once is false, locked is true", !st.unlocked_once && st.locked);
	CHECK("strict BFU: ss == 0x1 (Locked, UnlockedOnce clear)", vayu_sks_state_flags(&st, &cfg_strict_bfu, t) == 0x1u);
	CHECK("strict BFU: wire lockout == 0x210 (AfterReboot)",
	    vayu_sks_wire_lockout_state(&st, &cfg_strict_bfu, t) == VAYU_SKS_WIRE_LOCKOUT_AFTER_REBOOT);
	CHECK("strict BFU: root kHKBioUnlock blocked with kAKSBlocked",
	    vayu_sks_hk_bio_unlock(&st, &cfg_strict_bfu, 0u, t, &changed, &first) == VAYU_SKS_RET_NOT_PERMITTED);

	/* Unlock with real passcode -> clears BFU, wire lockout becomes 0x208 */
	CHECK("real passcode unlock clears BFU and emits first=true",
	    vayu_sks_try_passcode(&st, &cfg_strict_bfu, (const uint8_t *)"654321", 6u, true, t, &changed, &first)
	    == VAYU_SKS_RET_OK && changed && first && st.unlocked_once && !st.locked);
	CHECK("post-AFU wire lockout == 0x208 (None, never 0)",
	    vayu_sks_wire_lockout_state(&st, &cfg_strict_bfu, t) == VAYU_SKS_WIRE_LOCKOUT_NONE);

	/* 5 wrong passcode attempts -> 60s lockout delay -> wire lockout 0x204 */
	CHECK("lock device for backoff test", vayu_sks_lock_device(&st, &changed) == VAYU_SKS_RET_OK);
	for (unsigned i = 1u; i <= 5u; i++) {
		int32_t r = vayu_sks_try_passcode(&st, &cfg_strict_bfu, (const uint8_t *)"000000", 6u, true, t, &changed, &first);
		CHECK("wrong passcode attempt rejected", r == VAYU_SKS_RET_NOT_READABLE);
	}
	CHECK("5th wrong attempt triggers 60s backoff",
	    st.failed_attempts == 5u && vayu_sks_seconds_blocked(&st, t) == 60u);
	CHECK("backoff wire lockout == 0x204 (BioLockout)",
	    vayu_sks_wire_lockout_state(&st, &cfg_strict_bfu, t) == VAYU_SKS_WIRE_LOCKOUT_BIO_LOCKOUT);
	CHECK("backoff bio_state == BLOCKED(4)",
	    vayu_sks_bio_state(&st, &cfg_strict_bfu, t) == VAYU_SKS_BIO_STATE_BLOCKED);
	CHECK("root kHKBioUnlock refused during backoff delay",
	    vayu_sks_hk_bio_unlock(&st, &cfg_strict_bfu, 0u, t + 10ULL * VAYU_SKS_NSEC_PER_SEC, &changed, &first)
	    == VAYU_SKS_RET_NOT_PERMITTED);
	CHECK("even right passcode refused during backoff delay",
	    vayu_sks_try_passcode(&st, &cfg_strict_bfu, (const uint8_t *)"654321", 6u, true, t + 10ULL * VAYU_SKS_NSEC_PER_SEC, &changed, &first)
	    == VAYU_SKS_RET_NOT_PERMITTED);

	/* DER encodes sb=50 at t + 10s, sfa=5 */
	uint8_t der[192];
	size_t dlen = vayu_sks_encode_device_state_der(&st, &cfg_strict_bfu, true, t + 10ULL * VAYU_SKS_NSEC_PER_SEC, der, sizeof(der));
	uint64_t v_sb = 0u, v_sfa = 0u;
	CHECK("DER encodes sb=50 and sfa=5 during backoff",
	    dlen > 0u && der_find_uint(der, dlen, "sb", &v_sb) && v_sb == 50u &&
	    der_find_uint(der, dlen, "sfa", &v_sfa) && v_sfa == 5u);

	/* After 60s expires -> wire lockout returns to 0x208 and root kHKBioUnlock succeeds & clears failed_attempts */
	uint64_t t_after = t + 60ULL * VAYU_SKS_NSEC_PER_SEC;
	CHECK("after 60s delay expires, wire lockout == 0x208",
	    vayu_sks_wire_lockout_state(&st, &cfg_strict_bfu, t_after) == VAYU_SKS_WIRE_LOCKOUT_NONE);
	CHECK("after 60s delay expires, root kHKBioUnlock unlocks & resets failedAttempts",
	    vayu_sks_hk_bio_unlock(&st, &cfg_strict_bfu, 0u, t_after, &changed, &first) == VAYU_SKS_RET_OK &&
	    !st.locked && st.failed_attempts == 0u && vayu_sks_lock_state_extended(&st, &cfg_strict_bfu, t_after) == 7u);

	/* Check multi-byte DER integer encoding (> 127, e.g. sb = 3600) */
	st.blocked_until_ns = t_after + 3600ULL * VAYU_SKS_NSEC_PER_SEC;
	dlen = vayu_sks_encode_device_state_der(&st, &cfg_strict_bfu, false, t_after, der, sizeof(der));
	v_sb = 0u;
	CHECK("DER encodes multi-byte sb=3600 accurately",
	    dlen > 0u && der_find_uint(der, dlen, "sb", &v_sb) && v_sb == 3600u);

	/* Check default f41 BFU policy (no vayu_bio_bfu_ok=0 override) */
	struct vayu_sks_config cfg_f41_bfu = vayu_sks_resolve_config(
	    1u, 1u, 0u, 1u, false, 0u, VAYU_SKS_SPEED_AKS_NOPASSCODE);
	st.blocked_until_ns = 0u;
	vayu_sks_apply_boot_bfu(&st, &cfg_f41_bfu);
	CHECK("default f41 without bfu_ok=0 allows bio after reboot (wire 0x208)",
	    st.unlocked_once && st.locked &&
	    vayu_sks_wire_lockout_state(&st, &cfg_f41_bfu, t_after) == VAYU_SKS_WIRE_LOCKOUT_NONE &&
	    vayu_sks_hk_bio_unlock(&st, &cfg_f41_bfu, 0u, t_after, &changed, &first) == VAYU_SKS_RET_OK);
}

static void
test_vayu_bio27_hw_alias(void)
{
	CHECK("vayu27=0 always resolves fp_level=0",
	    vayu_bio27_resolve_fp_level(false, 3u, 1u) == 0u);
	CHECK("vayu27=1 with neither fp_real nor bio27_hw (vayu_bio27=1 alone) -> 0 (no QSEECOM/SPI)",
	    vayu_bio27_resolve_fp_level(true, 0u, 0u) == 0u);
	CHECK("vayu27=1 with vayu_bio27_hw=1 -> safe read-only level 1 (no QSEECOM)",
	    vayu_bio27_resolve_fp_level(true, 0u, 1u) == 1u);
	CHECK("vayu27=1 with explicit vayu_fp_real=2 -> 2",
	    vayu_bio27_resolve_fp_level(true, 2u, 0u) == 2u);
	CHECK("vayu27=1 with explicit vayu_fp_real=3 + bio27_hw=1 -> 3 (explicit wins)",
	    vayu_bio27_resolve_fp_level(true, 3u, 1u) == 3u);
}

int
main(void)
{
	test_sha256_vector();
	test_bio27_off_invariance();
	test_non_root_rejection_and_nopasscode_f42_09_guard();
	test_root_bio_unlock_and_nil_passcode_promotion();
	test_lockout_0x208_bfu_and_backoff_contract();
	test_vayu_bio27_hw_alias();

	printf("F43-07 host tests: %u PASS, %u FAIL\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}

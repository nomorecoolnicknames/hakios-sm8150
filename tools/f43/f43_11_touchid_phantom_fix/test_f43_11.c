/*
 * test_f43_11.c -- Host C11 ASan + UBSan verification suite for Round F43-11:
 *   Touch ID phantom wrong-finger ("Повторите ввод") root-cause eradication.
 *
 * Build & run:
 *   gcc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -o test_f43_11 test_f43_11.c && ./test_f43_11
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_fp_f43_logic.h"

static unsigned g_pass = 0U;
static unsigned g_fail = 0U;

#define EXPECT_TRUE(expr) do { \
	if (expr) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); \
	} \
} while (0)

#define EXPECT_EQ_U32(actual, expected) do { \
	uint32_t _a = (uint32_t)(actual); \
	uint32_t _e = (uint32_t)(expected); \
	if (_a == _e) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s == %u (expected %u)\n", \
		    __FILE__, __LINE__, #actual, _a, _e); \
	} \
} while (0)

#define EXPECT_EQ_I32(actual, expected) do { \
	int32_t _a = (int32_t)(actual); \
	int32_t _e = (int32_t)(expected); \
	if (_a == _e) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s == %d (expected %d)\n", \
		    __FILE__, __LINE__, #actual, _a, _e); \
	} \
} while (0)

/* Mirror exact VAYU_FP_TA_* enum values from bsd/sys/vayu_fp.h */
enum test_vayu_fp_ta_op {
	T_GET_USER_ID = 0,
	T_PRE_ENROLL = 1,
	T_ENROLL = 2,
	T_POST_ENROLL = 3,
	T_AUTHENTICATE = 4,
	T_CANCEL = 5,
	T_CANCEL_OPERATION = 6,
	T_GET_AUTH_ID = 7,
	T_GET_LAST_IDENTIFY_ID = 8,
	T_GET_ID_LIST = 9,
	T_GET_AUTHENTICATOR_VERSION = 10,
	T_SAVE = 11,
	T_REMOVE = 12,
	T_SET_ACTIVE_GROUP = 13,
	T_ENUMERATE = 14,
	T_OP_COUNT = 32
};

static const struct vayu_fp_f43_gf_cmd_slot k_gf_slots[] = {
	{ T_PRE_ENROLL,       VAYU_FP_F43_GF_CMD_PRE_ENROLL,       VAYU_FP_F43_LEG_CMD_PRE_ENROLL },
	{ T_ENROLL,           VAYU_FP_F43_GF_CMD_ENROLL,           VAYU_FP_F43_LEG_CMD_ENROLL },
	{ T_POST_ENROLL,      VAYU_FP_F43_GF_CMD_POST_ENROLL,      VAYU_FP_F43_LEG_CMD_POST_ENROLL },
	{ T_CANCEL,           VAYU_FP_F43_GF_CMD_CANCEL,           VAYU_FP_F43_LEG_CMD_CANCEL },
	{ T_CANCEL_OPERATION, VAYU_FP_F43_GF_CMD_CANCEL,           VAYU_FP_F43_LEG_CMD_CANCEL },
	{ T_AUTHENTICATE,     VAYU_FP_F43_GF_CMD_AUTHENTICATE,     VAYU_FP_F43_LEG_CMD_AUTHENTICATE },
	{ T_GET_AUTH_ID,      VAYU_FP_F43_GF_CMD_GET_AUTH_ID,      VAYU_FP_F43_LEG_CMD_GET_AUTH_ID },
	{ T_SAVE,             VAYU_FP_F43_GF_CMD_SAVE,             VAYU_FP_F43_LEG_CMD_SAVE },
	{ T_REMOVE,           VAYU_FP_F43_GF_CMD_REMOVE,           VAYU_FP_F43_LEG_CMD_REMOVE },
	{ T_SET_ACTIVE_GROUP, VAYU_FP_F43_GF_CMD_SET_ACTIVE_GROUP, VAYU_FP_F43_LEG_CMD_SET_ACTIVE_GROUP },
	{ T_ENUMERATE,        VAYU_FP_F43_GF_CMD_ENUMERATE,        VAYU_FP_F43_LEG_CMD_ENUMERATE },
	{ T_GET_ID_LIST,      VAYU_FP_F43_GF_CMD_ENUMERATE,        VAYU_FP_F43_LEG_CMD_ENUMERATE },
};

/* Exact Darwin/XNU errno numbers (bsd/sys/errno.h) for cross-OS proof */
static const struct vayu_fp_f43_errno_map k_darwin_errnos = {
	.e_noent    = 2,
	.e_again    = 35,
	.e_canceled = 89,
	.e_io       = 5,
	.e_timedout = 60,
	.e_busy     = 16,
	.e_inval    = 22,
	.e_notconn  = 57,
	.e_acces    = 13,
	.e_notty    = 25,
	.e_perm     = 1,
	.e_nosys    = 78,
	.e_nodev    = 19,
	.e_badf     = 9,
	.e_nxio     = 6,
};

/* ---- Test 1: Default-OFF invariance when no umbrella is set ---- */
static void
test_ta_defaults_off_by_default(void)
{
	struct vayu_fp_f43_ta_inputs in;
	struct vayu_fp_f43_ta_cfg cfg;

	memset(&in, 0, sizeof(in));
	vayu_fp_f43_resolve_ta_cfg(&in, &cfg);
	EXPECT_TRUE(!cfg.umbrella_armed);
	EXPECT_TRUE(!cfg.ta_load);
	EXPECT_TRUE(!cfg.ta_scm);
	EXPECT_TRUE(!cfg.ta_region);
	EXPECT_TRUE(!cfg.ta_start_enabled);
	EXPECT_TRUE(!cfg.ta_start_cmnlib);
	EXPECT_TRUE(!cfg.ta_gf_real_enabled);
	EXPECT_EQ_U32(cfg.ta_gpfile_mode, 0U);
	EXPECT_EQ_U32(cfg.ta_gf_min_tpl, 0U);
	EXPECT_TRUE(!cfg.ta_gf_raw_errno);
	EXPECT_TRUE(!cfg.ta_no_assign);

	/* vayu_fp_gf_real=1 alone (without vayu_bio=1) must NOT arm umbrella */
	memset(&in, 0, sizeof(in));
	in.has_gf_real = true;
	in.gf_real_arg = 1U;
	in.vayu_fp_gf_real_arg = 1U;
	vayu_fp_f43_resolve_ta_cfg(&in, &cfg);
	EXPECT_TRUE(!cfg.umbrella_armed);
	EXPECT_TRUE(cfg.ta_gf_real_enabled);
	EXPECT_TRUE(!cfg.ta_scm);
	EXPECT_TRUE(!cfg.ta_no_assign);

	/* vayu_bio=1 alone (without vayu_fp_gf_real=1) must NOT arm umbrella */
	memset(&in, 0, sizeof(in));
	in.vayu_bio = 1U;
	vayu_fp_f43_resolve_ta_cfg(&in, &cfg);
	EXPECT_TRUE(!cfg.umbrella_armed);
	EXPECT_TRUE(!cfg.ta_scm);
	EXPECT_TRUE(!cfg.ta_no_assign);
}

/* ---- Test 2: Exact i16-f42 failure scenario fixed (vayu_bio_unlock_f41=1 without vayu_f20=1) ---- */
static void
test_ta_umbrella_triggers(void)
{
	struct vayu_fp_f43_ta_inputs in;
	struct vayu_fp_f43_ta_cfg cfg;

	/* Trigger A: vayu_bio_unlock_f41=1 WITHOUT vayu_f20=1 and WITHOUT vayu_fp_ta_no_assign=1 */
	memset(&in, 0, sizeof(in));
	in.vayu_bio_unlock_f41 = 1U;
	vayu_fp_f43_resolve_ta_cfg(&in, &cfg);
	EXPECT_TRUE(cfg.umbrella_armed);
	EXPECT_TRUE(!cfg.ta_load);
	EXPECT_TRUE(cfg.ta_scm);
	EXPECT_TRUE(cfg.ta_region);
	EXPECT_TRUE(cfg.ta_start_enabled);
	EXPECT_TRUE(cfg.ta_start_cmnlib);
	EXPECT_TRUE(cfg.ta_gf_real_enabled);
	EXPECT_EQ_U32(cfg.ta_gpfile_mode, 2U);
	EXPECT_EQ_U32(cfg.ta_gf_min_tpl, 12U);
	EXPECT_TRUE(cfg.ta_gf_raw_errno);
	EXPECT_TRUE(cfg.ta_no_assign);
	EXPECT_TRUE(vayu_fp_f43_resolve_no_assign(0U, 1U, 0U, 0U, 0U, false, 0U));

	/* Trigger B: vayu_f43=1 alone */
	memset(&in, 0, sizeof(in));
	in.vayu_f43 = 1U;
	vayu_fp_f43_resolve_ta_cfg(&in, &cfg);
	EXPECT_TRUE(cfg.umbrella_armed);
	EXPECT_TRUE(cfg.ta_scm && cfg.ta_region && cfg.ta_start_enabled &&
	            cfg.ta_start_cmnlib && cfg.ta_gf_real_enabled &&
	            cfg.ta_gf_raw_errno && cfg.ta_no_assign);
	EXPECT_EQ_U32(cfg.ta_gpfile_mode, 2U);

	/* Trigger C: vayu_fp_gf_real=1 && vayu_bio=1 (without vayu_f20/f41/f43) */
	memset(&in, 0, sizeof(in));
	in.has_gf_real = true;
	in.gf_real_arg = 1U;
	in.vayu_fp_gf_real_arg = 1U;
	in.vayu_bio = 1U;
	vayu_fp_f43_resolve_ta_cfg(&in, &cfg);
	EXPECT_TRUE(cfg.umbrella_armed);
	EXPECT_TRUE(cfg.ta_scm && cfg.ta_region && cfg.ta_start_enabled &&
	            cfg.ta_start_cmnlib && cfg.ta_gf_real_enabled &&
	            cfg.ta_gf_raw_errno && cfg.ta_no_assign);
	EXPECT_EQ_U32(cfg.ta_gpfile_mode, 2U);
	EXPECT_TRUE(vayu_fp_f43_resolve_no_assign(0U, 0U, 0U, 1U, 1U, false, 0U));

	/* Trigger D: vayu_f20=1 + vayu_f37=1 bumps ta_gf_min_tpl to 18 */
	memset(&in, 0, sizeof(in));
	in.vayu_f20 = 1U;
	in.vayu_f37 = 1U;
	vayu_fp_f43_resolve_ta_cfg(&in, &cfg);
	EXPECT_TRUE(cfg.umbrella_armed);
	EXPECT_EQ_U32(cfg.ta_gf_min_tpl, 18U);
}

/* ---- Test 3: Explicit =0 overrides ALWAYS win over EVERY umbrella ---- */
static void
test_ta_explicit_zero_overrides(void)
{
	struct vayu_fp_f43_ta_inputs in;
	struct vayu_fp_f43_ta_cfg cfg;

	memset(&in, 0, sizeof(in));
	in.vayu_f20 = 1U;
	in.vayu_bio_unlock_f41 = 1U;
	in.vayu_f43 = 1U;
	in.vayu_bio = 1U;
	in.vayu_f37 = 1U;

	in.has_ta_scm = true;          in.ta_scm_arg = 0U;
	in.has_ta_region = true;       in.ta_region_arg = 0U;
	in.has_ta_start = true;        in.ta_start_arg = 0U;
	in.has_ta_cmnlib = true;       in.ta_cmnlib_arg = 0U;
	in.has_gf_real = true;         in.gf_real_arg = 0U;
	in.has_gpfile = true;          in.gpfile_arg = 0U;
	in.has_min_tpl = true;         in.min_tpl_arg = 8U;
	in.has_gf_raw_errno = true;    in.gf_raw_errno_arg = 0U;
	in.has_no_assign = true;       in.no_assign_arg = 0U;

	vayu_fp_f43_resolve_ta_cfg(&in, &cfg);
	EXPECT_TRUE(cfg.umbrella_armed);
	EXPECT_TRUE(!cfg.ta_scm);
	EXPECT_TRUE(!cfg.ta_region);
	EXPECT_TRUE(!cfg.ta_start_enabled);
	EXPECT_TRUE(!cfg.ta_start_cmnlib);
	EXPECT_TRUE(!cfg.ta_gf_real_enabled);
	EXPECT_EQ_U32(cfg.ta_gpfile_mode, 0U);
	EXPECT_EQ_U32(cfg.ta_gf_min_tpl, 8U);
	EXPECT_TRUE(!cfg.ta_gf_raw_errno);
	EXPECT_TRUE(!cfg.ta_no_assign);

	/* Standalone ta_no_assign_allowed() explicit =0 override */
	EXPECT_TRUE(!vayu_fp_f43_resolve_no_assign(1U, 1U, 1U, 1U, 1U, true, 0U));
	/* Standalone explicit =1 wins even when no umbrella is set */
	EXPECT_TRUE(vayu_fp_f43_resolve_no_assign(0U, 0U, 0U, 0U, 0U, true, 1U));
}

/* ---- Test 4: GF_CMD table arming (APP_LOOKUP direct path, loader path, & override preservation) ---- */
static void
test_gf_cmd_table_arming(void)
{
	uint32_t codes[T_OP_COUNT];
	uint32_t armed;

	/* Direct APP_LOOKUP path with gf_real=true arms exact 1006..1015 */
	memset(codes, 0, sizeof(codes));
	armed = vayu_fp_f43_arm_gf_codes(codes, T_OP_COUNT, true,
	    k_gf_slots, sizeof(k_gf_slots) / sizeof(k_gf_slots[0]));
	EXPECT_EQ_U32(armed, 12U);
	EXPECT_EQ_U32(codes[T_PRE_ENROLL], 1006U);
	EXPECT_EQ_U32(codes[T_ENROLL], 1007U);
	EXPECT_EQ_U32(codes[T_POST_ENROLL], 1008U);
	EXPECT_EQ_U32(codes[T_CANCEL], 1009U);
	EXPECT_EQ_U32(codes[T_CANCEL_OPERATION], 1009U);
	EXPECT_EQ_U32(codes[T_AUTHENTICATE], 1010U);
	EXPECT_EQ_U32(codes[T_GET_AUTH_ID], 1011U);
	EXPECT_EQ_U32(codes[T_SAVE], 1012U);
	EXPECT_EQ_U32(codes[T_REMOVE], 1013U);
	EXPECT_EQ_U32(codes[T_SET_ACTIVE_GROUP], 1014U);
	EXPECT_EQ_U32(codes[T_ENUMERATE], 1015U);
	EXPECT_EQ_U32(codes[T_GET_ID_LIST], 1015U);

	/* Second call (e.g., from fp_bio_ta_ready()) is idempotent (0 newly armed) */
	armed = vayu_fp_f43_arm_gf_codes(codes, T_OP_COUNT, true,
	    k_gf_slots, sizeof(k_gf_slots) / sizeof(k_gf_slots[0]));
	EXPECT_EQ_U32(armed, 0U);

	/* Non-zero vayu_fp_ta_codes / VAYU_FP_IOC_TA_MAP overrides are PRESERVED in gf_real=true */
	memset(codes, 0, sizeof(codes));
	codes[T_AUTHENTICATE] = 0x2001U;
	codes[T_ENUMERATE] = 0x2002U;
	armed = vayu_fp_f43_arm_gf_codes(codes, T_OP_COUNT, true,
	    k_gf_slots, sizeof(k_gf_slots) / sizeof(k_gf_slots[0]));
	EXPECT_EQ_U32(armed, 10U);
	EXPECT_EQ_U32(codes[T_AUTHENTICATE], 0x2001U);
	EXPECT_EQ_U32(codes[T_ENUMERATE], 0x2002U);
	EXPECT_EQ_U32(codes[T_PRE_ENROLL], 1006U);
	EXPECT_EQ_U32(codes[T_GET_ID_LIST], 1015U);

	/* Legacy gf_real=false arms 1007..1016 while preserving overrides */
	memset(codes, 0, sizeof(codes));
	codes[T_ENROLL] = 0x3333U;
	armed = vayu_fp_f43_arm_gf_codes(codes, T_OP_COUNT, false,
	    k_gf_slots, sizeof(k_gf_slots) / sizeof(k_gf_slots[0]));
	EXPECT_EQ_U32(armed, 11U);
	EXPECT_EQ_U32(codes[T_PRE_ENROLL], 1007U);
	EXPECT_EQ_U32(codes[T_ENROLL], 0x3333U);
	EXPECT_EQ_U32(codes[T_AUTHENTICATE], 1011U);
	EXPECT_EQ_U32(codes[T_ENUMERATE], 1016U);
	EXPECT_EQ_U32(codes[T_GET_ID_LIST], 1016U);
}

/* ---- Test 5: !fp.ta_ready returns ENOTCONN instead of legacy EINVAL ---- */
static void
test_bio_route_enotconn_guard(void)
{
	EXPECT_EQ_I32(vayu_fp_f43_route_bio_op(true, false), VAYU_FP_F43_ROUTE_ENOTCONN);
	EXPECT_EQ_I32(vayu_fp_f43_route_bio_op(true, true), VAYU_FP_F43_ROUTE_GF_REAL);
	EXPECT_EQ_I32(vayu_fp_f43_route_bio_op(false, false), VAYU_FP_F43_ROUTE_LEGACY);
	EXPECT_EQ_I32(vayu_fp_f43_route_bio_op(false, true), VAYU_FP_F43_ROUTE_LEGACY);
}

/* ---- Test 6: vayu_biod simulated match loop (NEVER NO_MATCH on fatal; 4x retry on transient) ---- */
struct sim_match_result {
	uint32_t retries;
	uint32_t finger_on_events;
	uint32_t no_match_events;
	bool     aborted_fatal;
	int32_t  final_rc;
};

static struct sim_match_result
simulate_biod_match_loop(const int32_t *rcs, size_t count, bool extend_enroll, bool sleep_fix)
{
	struct sim_match_result res;
	uint32_t faults = 0U;

	memset(&res, 0, sizeof(res));
	for (size_t i = 0U; i < count; i++) {
		int32_t rc = rcs[i];
		enum vayu_fp_f43_auth_action act = vayu_fp_f43_classify_auth_rc(rc);

		if (act == VAYU_FP_F43_AUTH_FATAL) {
			res.aborted_fatal = true;
			res.final_rc = rc;
			break;
		}
		if (!extend_enroll && act == VAYU_FP_F43_AUTH_TRANSIENT) {
			if (vayu_fp_f43_should_silent_retry(act, extend_enroll, sleep_fix, faults)) {
				faults++;
				res.retries++;
				continue;
			}
			rc = -ENOENT;
			act = VAYU_FP_F43_AUTH_NO_MATCH;
		}
		if (act == VAYU_FP_F43_AUTH_NO_MATCH) {
			res.finger_on_events++;
			res.no_match_events++;
			res.final_rc = rc;
			faults = 0U;
			break;
		}
		if (act == VAYU_FP_F43_AUTH_WAIT_AGAIN) {
			continue;
		}
		if (act == VAYU_FP_F43_AUTH_CANCELED) {
			res.final_rc = rc;
			break;
		}
	}
	return res;
}

static void
test_biod_fatal_vs_transient(void)
{
	/* Every fatal / driver-down / TA-unarmed errno MUST abort immediately with 0 NO_MATCH, 0 FINGER_ON */
	const int32_t fatal_rcs[] = {
		-EINVAL, -ENOTCONN, -EACCES, -ENOTTY, -EPERM, -ENOSYS,
		-ENODEV, -EBADF, -ENXIO, -EFAULT, -ENOMEM, (-2147483647 - 1)
	};
	for (size_t i = 0U; i < sizeof(fatal_rcs) / sizeof(fatal_rcs[0]); i++) {
		int32_t seq[8];
		for (size_t k = 0U; k < 8U; k++) {
			seq[k] = fatal_rcs[i];
		}
		EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc(fatal_rcs[i]), VAYU_FP_F43_AUTH_FATAL);

		/* Normal lock-screen match */
		struct sim_match_result r = simulate_biod_match_loop(seq, 8U, false, true);
		EXPECT_TRUE(r.aborted_fatal);
		EXPECT_EQ_U32(r.retries, 0U);
		EXPECT_EQ_U32(r.finger_on_events, 0U);
		EXPECT_EQ_U32(r.no_match_events, 0U);
		EXPECT_EQ_I32(r.final_rc, fatal_rcs[i]);

		/* Extend enroll mode must ALSO abort cleanly without phantom NO_MATCH */
		struct sim_match_result re = simulate_biod_match_loop(seq, 8U, true, true);
		EXPECT_TRUE(re.aborted_fatal);
		EXPECT_EQ_U32(re.finger_on_events, 0U);
		EXPECT_EQ_U32(re.no_match_events, 0U);
	}

	/* Verify exact Darwin/XNU errno numbers (ENOTCONN=57, EAGAIN=35, ECANCELED=89, ETIMEDOUT=60, ENOSYS=78) */
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-57, &k_darwin_errnos), VAYU_FP_F43_AUTH_FATAL);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-22, &k_darwin_errnos), VAYU_FP_F43_AUTH_FATAL);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-78, &k_darwin_errnos), VAYU_FP_F43_AUTH_FATAL);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-19, &k_darwin_errnos), VAYU_FP_F43_AUTH_FATAL);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-1, &k_darwin_errnos),  VAYU_FP_F43_AUTH_FATAL);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-35, &k_darwin_errnos), VAYU_FP_F43_AUTH_WAIT_AGAIN);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-89, &k_darwin_errnos), VAYU_FP_F43_AUTH_CANCELED);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-2, &k_darwin_errnos),  VAYU_FP_F43_AUTH_NO_MATCH);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-5, &k_darwin_errnos),  VAYU_FP_F43_AUTH_TRANSIENT);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-60, &k_darwin_errnos), VAYU_FP_F43_AUTH_TRANSIENT);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(-16, &k_darwin_errnos), VAYU_FP_F43_AUTH_TRANSIENT);
	EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc_ex(1094, &k_darwin_errnos), VAYU_FP_F43_AUTH_TRANSIENT);

	/* Real transient errors (-EIO, -EBUSY, -ETIMEDOUT, +1094) retry silently 4x, then NO_MATCH on 5th */
	const int32_t transient_rcs[] = { -EIO, -EBUSY, -ETIMEDOUT, 1094 };
	for (size_t i = 0U; i < sizeof(transient_rcs) / sizeof(transient_rcs[0]); i++) {
		int32_t seq5[5];
		for (size_t k = 0U; k < 5U; k++) {
			seq5[k] = transient_rcs[i];
		}
		EXPECT_EQ_I32(vayu_fp_f43_classify_auth_rc(transient_rcs[i]), VAYU_FP_F43_AUTH_TRANSIENT);
		struct sim_match_result r = simulate_biod_match_loop(seq5, 5U, false, true);
		EXPECT_TRUE(!r.aborted_fatal);
		EXPECT_EQ_U32(r.retries, 4U);
		EXPECT_EQ_U32(r.finger_on_events, 1U);
		EXPECT_EQ_U32(r.no_match_events, 1U);
		EXPECT_EQ_I32(r.final_rc, -ENOENT);
	}

	/* Genuine wrong finger (-ENOENT) emits NO_MATCH immediately (0 retries) */
	{
		const int32_t seq1[] = { -ENOENT };
		struct sim_match_result r = simulate_biod_match_loop(seq1, 1U, false, true);
		EXPECT_TRUE(!r.aborted_fatal);
		EXPECT_EQ_U32(r.retries, 0U);
		EXPECT_EQ_U32(r.finger_on_events, 1U);
		EXPECT_EQ_U32(r.no_match_events, 1U);
	}

	/* Timeout (-EAGAIN) waits silently without NO_MATCH or abort */
	{
		const int32_t seq3[] = { -EAGAIN, -EAGAIN, -ECANCELED };
		struct sim_match_result r = simulate_biod_match_loop(seq3, 3U, false, true);
		EXPECT_TRUE(!r.aborted_fatal);
		EXPECT_EQ_U32(r.retries, 0U);
		EXPECT_EQ_U32(r.finger_on_events, 0U);
		EXPECT_EQ_U32(r.no_match_events, 0U);
	}
}

int
main(void)
{
	test_ta_defaults_off_by_default();
	test_ta_umbrella_triggers();
	test_ta_explicit_zero_overrides();
	test_gf_cmd_table_arming();
	test_bio_route_enotconn_guard();
	test_biod_fatal_vs_transient();

	printf("test_f43_11: %u PASS, %u FAIL\n", g_pass, g_fail);
	return g_fail == 0U ? 0 : 1;
}

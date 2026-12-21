/*
 * test_f46_03.c -- Comprehensive host C11 ASan+UBSan unit & E2E simulation suite
 *   for Track F46-03: Full Goodix GF3626 Touch ID ('P'-group 120B ABI + gfvayu TA +
 *   all 7 F45-01 anti-phantom-air / real-match invariants + vayu_biod) on iOS 27
 *   (XNU-12377 vayu-shared).
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_fp_f46_logic.h"

static uint32_t g_pass = 0;
static uint32_t g_fail = 0;

#define CHECK(cond, msg)                                                           \
	do {                                                                           \
		if (cond) {                                                                \
			g_pass++;                                                              \
		} else {                                                                   \
			g_fail++;                                                              \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));      \
		}                                                                          \
	} while (0)

/* Darwin/XNU errno values (from XNU bsd/sys/errno.h) */
static const struct vayu_fp_f46_errno_map kDarwinErrno = {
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

/* ============================================================================
 * 1. Exact 'P'-Group Binary ABI Sizes, Offsets & Ioctl Encodings
 * ============================================================================ */
static void
test_p_group_abi(void)
{
	CHECK(sizeof(struct vayu_fp_info) == 120u, "sizeof(struct vayu_fp_info) == 120");
	CHECK(sizeof(struct vayu_fp_identity) == 48u, "sizeof(struct vayu_fp_identity) == 48");
	CHECK(sizeof(struct vayu_fp_ids) == 1552u, "sizeof(struct vayu_fp_ids) == 1552");
	CHECK(sizeof(struct vayu_fp_enroll) == 80u, "sizeof(struct vayu_fp_enroll) == 80");
	CHECK(sizeof(struct vayu_fp_auth) == 36u, "sizeof(struct vayu_fp_auth) == 36");
	CHECK(sizeof(struct vayu_fp_cancel) == 16u, "sizeof(struct vayu_fp_cancel) == 16");
	CHECK(sizeof(struct vayu_fp_remove) == 24u, "sizeof(struct vayu_fp_remove) == 24");
	CHECK(sizeof(struct vayu_fp_bio_capture) == 4128u, "sizeof(struct vayu_fp_bio_capture) == 4128");
	CHECK(sizeof(struct vayu_fp_detect) == 24u, "sizeof(struct vayu_fp_detect) == 24");

	/* Exact field offsets of 120-byte struct vayu_fp_info */
	CHECK(offsetof(struct vayu_fp_info, magic) == 0u, "info.magic @ 0");
	CHECK(offsetof(struct vayu_fp_info, version) == 4u, "info.version @ 4");
	CHECK(offsetof(struct vayu_fp_info, level) == 8u, "info.level @ 8");
	CHECK(offsetof(struct vayu_fp_info, ready) == 12u, "info.ready @ 12");
	CHECK(offsetof(struct vayu_fp_info, flags) == 16u, "info.flags @ 16");
	CHECK(offsetof(struct vayu_fp_info, max_fingers) == 20u, "info.max_fingers @ 20");
	CHECK(offsetof(struct vayu_fp_info, enrolled) == 24u, "info.enrolled @ 24");
	CHECK(offsetof(struct vayu_fp_info, sample_bytes) == 28u, "info.sample_bytes @ 28");
	CHECK(offsetof(struct vayu_fp_info, transfers) == 32u, "info.transfers @ 32");
	CHECK(offsetof(struct vayu_fp_info, faults) == 40u, "info.faults @ 40");
	CHECK(offsetof(struct vayu_fp_info, chip_id) == 48u, "info.chip_id @ 48");
	CHECK(offsetof(struct vayu_fp_info, ta_version) == 52u, "info.ta_version @ 52");
	CHECK(offsetof(struct vayu_fp_info, detail) == 56u, "info.detail @ 56");

	/* Exact ioctl numbers matching i16 vayu_fp.h / vayu_biod.c */
	CHECK(VAYU_FP_IOC_BIO_INFO == 0xc0785001u, "VAYU_FP_IOC_BIO_INFO == 0xc0785001");
	CHECK(VAYU_FP_IOC_BIO_IDS == 0xc6105002u, "VAYU_FP_IOC_BIO_IDS == 0xc6105002");
	CHECK(VAYU_FP_IOC_BIO_ENROLL == 0xc0505003u, "VAYU_FP_IOC_BIO_ENROLL == 0xc0505003");
	CHECK(VAYU_FP_IOC_BIO_AUTH == 0xc0245004u, "VAYU_FP_IOC_BIO_AUTH == 0xc0245004");
	CHECK(VAYU_FP_IOC_BIO_CANCEL == 0xc0105005u, "VAYU_FP_IOC_BIO_CANCEL == 0xc0105005");
	CHECK(VAYU_FP_IOC_BIO_REMOVE == 0xc0185006u, "VAYU_FP_IOC_BIO_REMOVE == 0xc0185006");
	CHECK(VAYU_FP_IOC_BIO_CAPTURE == 0xd0205007u, "VAYU_FP_IOC_BIO_CAPTURE == 0xd0205007");
	CHECK(VAYU_FP_IOC_BIO_DETECT == 0xc0185008u, "VAYU_FP_IOC_BIO_DETECT == 0xc0185008");
	CHECK(VAYU_FP_BIO_CMD_GROUP(VAYU_FP_IOC_BIO_INFO) == 'P', "cmd group is 'P'");
	CHECK(VAYU_FP_BIO_CMD_GROUP(0xc0884601u) == 'F', "legacy 'F' group distinguished");
}

/* ============================================================================
 * 2. Default-OFF Invariance & Explicit `=0` Override Precedence
 * ============================================================================ */
static void
test_boot_arg_resolution(void)
{
	struct vayu_fp_f46_boot_inputs in;
	struct vayu_fp_f46_cfg cfg;

	/* Default OFF */
	memset(&in, 0, sizeof(in));
	vayu_fp_f46_resolve_cfg(&in, &cfg);
	CHECK(!cfg.bio_ta_enabled, "default OFF: bio_ta_enabled == false");
	CHECK(!cfg.f45_enabled, "default OFF: f45_enabled == false");
	CHECK(!cfg.tz_only, "default OFF: tz_only == false");
	CHECK(!cfg.bio_sleep_fix, "default OFF: bio_sleep_fix == false");
	CHECK(!cfg.fdt_auto_recal, "default OFF: fdt_auto_recal == false");
	CHECK(cfg.lift_low_samples == 2u && cfg.edge_high_samples == 2u, "default 2-sample debounce");

	/* Explicit target pair: vayu_fp_bio_ta=1 vayu_fp_f45=1 */
	memset(&in, 0, sizeof(in));
	in.has_fp_bio_ta = true;
	in.fp_bio_ta = 1u;
	in.has_fp_f45 = true;
	in.fp_f45 = 1u;
	vayu_fp_f46_resolve_cfg(&in, &cfg);
	CHECK(cfg.bio_ta_enabled, "vayu_fp_bio_ta=1 enables bio_ta");
	CHECK(cfg.f45_enabled, "vayu_fp_f45=1 enables f45");
	CHECK(cfg.tz_only, "bio_ta=1 defaults tz_only=true to avoid SE3 XPU conflict");
	CHECK(cfg.fdt_auto_recal, "f45=1 enables fdt_auto_recal");
	CHECK(cfg.bio_sleep_fix, "f45=1 enables bio_sleep_fix");

	/* Umbrella vayu_f46=1 overridden by explicit =0 flags */
	memset(&in, 0, sizeof(in));
	in.has_f46 = true;
	in.f46 = 1u;
	in.has_fp_bio_ta = true;
	in.fp_bio_ta = 0u;
	in.has_fp_f45 = true;
	in.fp_f45 = 0u;
	in.has_bio_sleep_fix = true;
	in.bio_sleep_fix = 0u;
	in.has_fdt_recal = true;
	in.fdt_recal = 0u;
	in.has_fp_tz_only = true;
	in.fp_tz_only = 0u;
	vayu_fp_f46_resolve_cfg(&in, &cfg);
	CHECK(!cfg.bio_ta_enabled, "explicit vayu_fp_bio_ta=0 overrides vayu_f46=1");
	CHECK(!cfg.f45_enabled, "explicit vayu_fp_f45=0 overrides vayu_f46=1");
	CHECK(!cfg.bio_sleep_fix, "explicit vayu_bio_sleep_fix=0 overrides umbrella");
	CHECK(!cfg.fdt_auto_recal, "explicit vayu_fp_fdt_recal=0 overrides umbrella");
	CHECK(!cfg.tz_only, "explicit vayu_fp_tz_only=0 overrides bio_ta default");

	/* vayu_bio27=1 alone arms sleep_fix but NOT bio_ta or f45 */
	memset(&in, 0, sizeof(in));
	in.has_bio27 = true;
	in.bio27 = 1u;
	vayu_fp_f46_resolve_cfg(&in, &cfg);
	CHECK(!cfg.bio_ta_enabled && !cfg.f45_enabled, "vayu_bio27=1 alone does not touch TA/f45");
	CHECK(cfg.bio_sleep_fix, "vayu_bio27=1 arms bio_sleep_fix");
}

/* ============================================================================
 * 3. 120-byte `struct vayu_fp_info` Truth Table
 * ============================================================================ */
static void
test_bio_info_builder(void)
{
	struct vayu_fp_f46_info_inputs in;
	struct vayu_fp_info info;

	/* TA down, SE silent, tz_only=true, IRQ unmapped */
	memset(&in, 0, sizeof(in));
	memset(&info, 0, sizeof(info));
	in.level = 2u;
	in.tz_only = true;
	vayu_fp_f46_bio_info_fill(&in, &info);
	CHECK(info.magic == VAYU_FP_MAGIC && info.version == VAYU_FP_VERSION, "info magic/version set");
	CHECK(info.ready == 0u, "not ready when IRQ unmapped and TA down");
	CHECK((info.flags & (VAYU_FP_F_TA | VAYU_FP_F_CAPTURE)) == 0u, "TA/CAPTURE clear when TA down");

	/* Full gfvayu app 0x3 up + tz_only + GPIO 120 mapped + gf_real */
	memset(&in, 0, sizeof(in));
	memset(&info, 0, sizeof(info));
	in.level = 2u;
	in.tz_only = true;
	in.irq_pin_mapped = true;
	in.ta_ready = true;
	in.gf_real_enabled = true;
	in.gf_sensor_ready = true;
	in.enrolled = 3u;
	in.ta_version = 0x1000000u;
	vayu_fp_f46_bio_info_fill(&in, &info);
	CHECK(info.ready == 1u, "ready=1 when tz_only + GPIO 120 + gfvayu TA up");
	CHECK((info.flags & VAYU_FP_F_READY) != 0u, "F_READY set");
	CHECK((info.flags & VAYU_FP_F_DETECT) != 0u, "F_DETECT set when GPIO 120 mapped");
	CHECK((info.flags & VAYU_FP_F_TA) != 0u, "F_TA set");
	CHECK((info.flags & VAYU_FP_F_CAPTURE) != 0u, "F_CAPTURE set");
	CHECK((info.flags & VAYU_FP_F_SECURE) != 0u, "F_SECURE set");
	CHECK((info.flags & VAYU_FP_F_POWERED) == 0u, "F_POWERED stays clear");
	CHECK(info.enrolled == 3u && info.max_fingers == 32u, "enrolled & max_fingers match");

	/* Enrolled clamped to max_fingers */
	in.enrolled = 999u;
	vayu_fp_f46_bio_info_fill(&in, &info);
	CHECK(info.enrolled == VAYU_FP_MAX_FINGERS, "enrolled clamped to VAYU_FP_MAX_FINGERS");
}

/* ============================================================================
 * 4. All-0x00 / All-0xFF SPI / DMA / SFS Bus-Garbage Rejection
 * ============================================================================ */
static void
test_bus_garbage_rejection(void)
{
	uint8_t zeros[64];
	uint8_t ffs[64];
	uint8_t valid[64];

	memset(zeros, 0x00, sizeof(zeros));
	memset(ffs, 0xff, sizeof(ffs));
	memset(valid, 0x00, sizeof(valid));
	valid[17] = 0x5au;

	CHECK(vayu_fp_f46_buf_is_bus_garbage(NULL, 16u), "NULL buf rejected");
	CHECK(vayu_fp_f46_buf_is_bus_garbage(zeros, 0u), "0-len buf rejected");
	CHECK(vayu_fp_f46_buf_is_bus_garbage(zeros, sizeof(zeros)), "all-0x00 rejected");
	CHECK(vayu_fp_f46_buf_is_bus_garbage(ffs, sizeof(ffs)), "all-0xFF rejected");
	CHECK(!vayu_fp_f46_buf_is_bus_garbage(valid, sizeof(valid)), "valid payload accepted");

	CHECK(!vayu_fp_f46_chip_id_valid(0x00000000u), "chip_id 0x00000000 rejected");
	CHECK(!vayu_fp_f46_chip_id_valid(0xffffffffu), "chip_id 0xffffffff rejected");
	CHECK(vayu_fp_f46_chip_id_valid(0x36260100u), "real Goodix chip_id accepted");

	CHECK(!vayu_fp_f46_finger_id_valid(0x00000000u), "fid 0 rejected");
	CHECK(!vayu_fp_f46_finger_id_valid(0xffffffffu), "fid 0xffffffff rejected");
	CHECK(vayu_fp_f46_finger_id_valid(0x12345678u), "real fid accepted");

	CHECK(!vayu_fp_f46_sfs_blob_valid(zeros, sizeof(zeros), 4u), "all-0x00 SFS blob rejected");
	CHECK(!vayu_fp_f46_sfs_blob_valid(ffs, sizeof(ffs), 4u), "all-0xFF SFS blob rejected");
	CHECK(!vayu_fp_f46_sfs_blob_valid(valid, 3u, 4u), "truncated SFS blob rejected");
	CHECK(vayu_fp_f46_sfs_blob_valid(valid, sizeof(valid), 4u), "valid SFS blob accepted");
}

/* ============================================================================
 * 5. GPIO 120 2-Sample Rising-Edge Debounce, Mandatory Lift Gate & Stuck-HIGH
 * ============================================================================ */
static void
test_irq_debounce_and_lift_gate(void)
{
	struct vayu_fp_f46_irq_sm sm;
	uint32_t captures = 0u;
	uint32_t drains = 0u;
	uint32_t faults = 0u;

	/* 5a. 10,000 idle-air LOW samples -> ZERO captures */
	vayu_fp_f46_irq_init(&sm, 2u, 2u, 2u, 5u);
	for (uint32_t i = 0u; i < 10000u; i++) {
		if (vayu_fp_f46_irq_sample(&sm, 0) == VAYU_FP_F46_ACT_CAPTURE) {
			captures++;
		}
	}
	CHECK(captures == 0u && sm.state == VAYU_FP_F46_IRQ_ARMED, "10,000 idle-air ticks: 0 captures, ARMED");

	/* 5b. 1,000 single-sample EMI spikes -> ZERO captures */
	for (uint32_t i = 0u; i < 1000u; i++) {
		CHECK(vayu_fp_f46_irq_sample(&sm, 1) == VAYU_FP_F46_ACT_NONE, "single EMI HIGH debounced");
		CHECK(vayu_fp_f46_irq_sample(&sm, 0) == VAYU_FP_F46_ACT_NONE, "EMI spike drops back to ARMED");
	}
	CHECK(sm.state == VAYU_FP_F46_IRQ_ARMED, "still ARMED after 1,000 EMI spikes");

	/* 5c. Power-button lock press (starts HIGH) -> drains, waits for lift, 0 false captures */
	vayu_fp_f46_irq_init(&sm, 2u, 2u, 2u, 5u);
	CHECK(vayu_fp_f46_irq_sample(&sm, 1) == VAYU_FP_F46_ACT_DRAIN, "power-button residual HIGH drains");
	CHECK(vayu_fp_f46_irq_sample(&sm, 1) == VAYU_FP_F46_ACT_NONE, "waiting between drains");
	/* Finger lifts */
	CHECK(vayu_fp_f46_irq_sample(&sm, 0) == VAYU_FP_F46_ACT_NONE, "lift sample 1");
	CHECK(vayu_fp_f46_irq_sample(&sm, 0) == VAYU_FP_F46_ACT_NONE && sm.state == VAYU_FP_F46_IRQ_ARMED,
	    "lift sample 2 arms sensor");
	/* Real finger arrives (2 sustained HIGH samples) */
	CHECK(vayu_fp_f46_irq_sample(&sm, 1) == VAYU_FP_F46_ACT_NONE, "rising sample 1 debouncing");
	CHECK(vayu_fp_f46_irq_sample(&sm, 1) == VAYU_FP_F46_ACT_CAPTURE, "rising sample 2 triggers CAPTURE");
	/* Sustained finger stays latched (never re-fires without require_lift) */
	for (uint32_t i = 0u; i < 50u; i++) {
		CHECK(vayu_fp_f46_irq_sample(&sm, 1) == VAYU_FP_F46_ACT_NONE, "TRIGGERED stays latched");
	}
	/* Mandatory lift gate after handling */
	vayu_fp_f46_irq_require_lift(&sm);
	CHECK(sm.state == VAYU_FP_F46_IRQ_WAIT_LIFT, "require_lift enters WAIT_LIFT");
	CHECK(vayu_fp_f46_irq_sample(&sm, 1) == VAYU_FP_F46_ACT_DRAIN, "still-held finger cannot re-trigger");

	/* 5d. 500-sample stuck-HIGH fault -> bounded drains, FAULT_BACKOFF, 0 false captures, then recovery */
	vayu_fp_f46_irq_init(&sm, 2u, 2u, 2u, 5u);
	captures = drains = faults = 0u;
	for (uint32_t i = 0u; i < 500u; i++) {
		enum vayu_fp_f46_irq_action a = vayu_fp_f46_irq_sample(&sm, 1);
		if (a == VAYU_FP_F46_ACT_CAPTURE) captures++;
		if (a == VAYU_FP_F46_ACT_DRAIN) drains++;
		if (a == VAYU_FP_F46_ACT_FAULT_BACKOFF) faults++;
	}
	CHECK(captures == 0u, "500 stuck-HIGH samples: 0 false captures");
	CHECK(drains == 2u, "bounded max_pre_drains == 2");
	CHECK(faults > 0u && sm.state == VAYU_FP_F46_IRQ_STUCK_HIGH, "entered STUCK_HIGH fault");
	/* Line recovers to LOW */
	CHECK(vayu_fp_f46_irq_sample(&sm, 0) == VAYU_FP_F46_ACT_NONE, "recovery LOW sample 1");
	CHECK(vayu_fp_f46_irq_sample(&sm, 0) == VAYU_FP_F46_ACT_NONE && sm.state == VAYU_FP_F46_IRQ_ARMED,
	    "recovered cleanly to ARMED");
}

/* ============================================================================
 * 6. `GF_CMD_IRQ` Multi-Step Accumulator (fid preservation + anti-poison + garbage)
 * ============================================================================ */
static void
test_gf_irq_accumulator(void)
{
	struct vayu_fp_f46_gf_irq_acc acc;
	uint32_t irq_out = 0u, fid_out = 0u;
	int32_t rc_out = -1;
	enum vayu_fp_f46_gf_outcome out;

	/* 6a. Regression: pass 0 has irq=0x80, fid=0; pass 3 matches fid=0x7a11b201; pass 4 CLEAR_IRQ clears irq=0, fid=0 */
	vayu_fp_f46_gf_acc_init(&acc);
	vayu_fp_f46_gf_acc_feed(&acc, 0x80u, 1u, 1u, 0u, 0u, 0u, 0);
	vayu_fp_f46_gf_acc_feed(&acc, 0x80u, 1u, 1u, 0u, 0u, 0u, 1094); /* intermediate noise rc */
	vayu_fp_f46_gf_acc_feed(&acc, 0x80u, 1u, 1u, 0u, 0x7a11b201u, 0u, 0);
	vayu_fp_f46_gf_acc_feed(&acc, 0x00u, 1u, 1u, 0u, 0u, 0u, 0); /* CLEAR_IRQ pass */
	out = vayu_fp_f46_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
	CHECK(out == VAYU_FP_F46_GF_MATCH, "multi-step match preserved across pass 0 & CLEAR_IRQ");
	CHECK(fid_out == 0x7a11b201u, "real fid preserved (not overwritten to 0)");
	CHECK(rc_out == 0, "intermediate ta_rc did not poison final match");
	CHECK((irq_out & VAYU_FP_F46_GF_IRQ_IMAGE) != 0u, "IMAGE bit preserved");

	/* 6b. Genuine mismatch (1064) */
	vayu_fp_f46_gf_acc_init(&acc);
	vayu_fp_f46_gf_acc_feed(&acc, 0x80u, 1u, 1u, 0u, 0u, 0u, 0);
	vayu_fp_f46_gf_acc_feed(&acc, 0x00u, 1u, 1u, 0u, 0u, 0u, VAYU_FP_F46_GF_ERR_NOT_MATCH);
	out = vayu_fp_f46_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
	CHECK(out == VAYU_FP_F46_GF_MISMATCH && rc_out == 1064 && fid_out == 0u, "genuine 1064 mismatch");

	/* 6c. Quality codes 1094..1099 & 1062 -> QUALITY_RETRY (never MISMATCH) */
	int32_t qcodes[] = { 1062, 1094, 1095, 1096, 1097, 1098, 1099 };
	for (size_t i = 0u; i < sizeof(qcodes) / sizeof(qcodes[0]); i++) {
		vayu_fp_f46_gf_acc_init(&acc);
		vayu_fp_f46_gf_acc_feed(&acc, 0x80u, 1u, 1u, 0u, 0u, 0u, qcodes[i]);
		out = vayu_fp_f46_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
		CHECK(out == VAYU_FP_F46_GF_QUALITY_RETRY, "quality code classified as QUALITY_RETRY");
	}

	/* 6d. Non-image IRQs (RESET 0x01, FDT_UP 0x04, NAV 0x08, UPDATE_BASE 0x10) -> NON_IMAGE */
	uint32_t non_img[] = {
		VAYU_FP_F46_GF_IRQ_RESET, VAYU_FP_F46_GF_IRQ_FDT_UP,
		VAYU_FP_F46_GF_IRQ_NAV, VAYU_FP_F46_GF_IRQ_UPDATE_BASE, 0u
	};
	for (size_t i = 0u; i < sizeof(non_img) / sizeof(non_img[0]); i++) {
		vayu_fp_f46_gf_acc_init(&acc);
		vayu_fp_f46_gf_acc_feed(&acc, non_img[i], 0u, 0u, 0u, 0u, 0u, 0);
		out = vayu_fp_f46_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
		CHECK(out == VAYU_FP_F46_GF_NON_IMAGE, "non-image IRQ never becomes mismatch");
	}

	/* 6e. All-0xFF DMA garbage -> GARBAGE */
	vayu_fp_f46_gf_acc_init(&acc);
	vayu_fp_f46_gf_acc_feed(&acc, 0xffffffffu, 0u, 0u, 0u, 0xffffffffu, 0u, 0);
	out = vayu_fp_f46_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out);
	CHECK(out == VAYU_FP_F46_GF_GARBAGE && fid_out == 0u, "0xffffffff DMA garbage rejected");
}

/* ============================================================================
 * 7. Clean-Air FDT Drift Storm Detector & Late-Mount GPFILE Reload
 * ============================================================================ */
static void
test_fdt_drift_and_late_mount(void)
{
	struct vayu_fp_f46_fdt_guard g;

	vayu_fp_f46_fdt_init(&g);
	/* 3 rapid mismatches within 2s without clean idle -> drift storm triggers recal */
	CHECK(vayu_fp_f46_fdt_accept_mismatch(&g, 1000000ULL, false, 0u), "mismatch 1 accepted");
	CHECK(vayu_fp_f46_fdt_accept_mismatch(&g, 1300000ULL, false, 0u), "mismatch 2 accepted");
	CHECK(!vayu_fp_f46_fdt_accept_mismatch(&g, 1600000ULL, false, 0u), "mismatch 3 triggers air-drift recal");
	CHECK(g.recal_needed, "recal_needed flag set");

	vayu_fp_f46_fdt_note_recalibrated(&g);
	CHECK(!g.recal_needed && g.recal_count == 1u, "recal cleared and counted");

	/* Deliberate wrong fingers with clean idle gaps are NEVER suppressed */
	for (uint32_t i = 0u; i < 10u; i++) {
		CHECK(vayu_fp_f46_fdt_accept_mismatch(&g, 5000000ULL + (uint64_t)i * 500000ULL, true, 0u),
		    "truthful wrong finger after clean idle always accepted");
	}

	/* Late-mount GPFILE SET_ACTIVE_GROUP(0) reload */
	CHECK(!vayu_fp_f46_need_group_reload(false, true, 5u, false), "no reload if bringup not done yet");
	CHECK(!vayu_fp_f46_need_group_reload(true, false, 5u, false), "no reload if manifest not preloaded");
	CHECK(!vayu_fp_f46_need_group_reload(true, true, 0u, false), "no reload if 0 files loaded");
	CHECK(vayu_fp_f46_need_group_reload(true, true, 5u, false), "reload required after late mount");
	CHECK(!vayu_fp_f46_need_group_reload(true, true, 5u, true), "reload runs at most once");
}

/* ============================================================================
 * 8. `vayu_biod` Strict Zero-Phantom-`ENOENT` Classifier (Darwin + Linux)
 * ============================================================================ */
static void
test_biod_zero_phantom_enoent(void)
{
	uint32_t faults = 0u;

	/* Darwin errno table: ALL fatal errors -> ABORT_QUIET immediately (ZERO NO_MATCH) */
	int32_t darwin_fatals[] = {
		-kDarwinErrno.e_inval, -kDarwinErrno.e_notconn, -kDarwinErrno.e_acces,
		-kDarwinErrno.e_notty, -kDarwinErrno.e_perm, -kDarwinErrno.e_nosys,
		-kDarwinErrno.e_nodev, -kDarwinErrno.e_badf, -kDarwinErrno.e_nxio,
		-999, (-2147483647 - 1)
	};
	for (size_t i = 0u; i < sizeof(darwin_fatals) / sizeof(darwin_fatals[0]); i++) {
		faults = 0u;
		enum vayu_fp_f46_biod_action a = vayu_fp_f46_biod_classify_ex(
		    darwin_fatals[i], 0u, false, true, &faults, 6u, &kDarwinErrno);
		CHECK(a == VAYU_FP_F46_BIOD_ABORT_QUIET, "Darwin fatal errno -> ABORT_QUIET (0 phantom NO_MATCH)");
	}

	/* Transient errors (-EIO, -ETIMEDOUT, -EBUSY) retry 6x silently, then ABORT_QUIET (NEVER NO_MATCH!) */
	int32_t transients[] = { -kDarwinErrno.e_io, -kDarwinErrno.e_timedout, -kDarwinErrno.e_busy, 1094, 1099 };
	for (size_t t = 0u; t < sizeof(transients) / sizeof(transients[0]); t++) {
		faults = 0u;
		for (uint32_t r = 0u; r < 6u; r++) {
			enum vayu_fp_f46_biod_action a = vayu_fp_f46_biod_classify_ex(
			    transients[t], 0u, false, true, &faults, 6u, &kDarwinErrno);
			CHECK(a == VAYU_FP_F46_BIOD_RETRY_SILENT, "transient error retries silently within cap");
		}
		enum vayu_fp_f46_biod_action exhausted = vayu_fp_f46_biod_classify_ex(
		    transients[t], 0u, false, true, &faults, 6u, &kDarwinErrno);
		CHECK(exhausted == VAYU_FP_F46_BIOD_ABORT_QUIET,
		    "exhausted transient -> ABORT_QUIET (ZERO phantom NO_MATCH!)");
	}

	/* Sweep 600 arbitrary error codes: ONLY -ENOENT produces NO_MATCH */
	uint32_t phantom_nomatch = 0u;
	for (int32_t rc = -300; rc <= 300; rc++) {
		if (rc == -kDarwinErrno.e_noent) continue;
		faults = 0u;
		enum vayu_fp_f46_biod_action a = vayu_fp_f46_biod_classify_ex(
		    rc, 0u, false, true, &faults, 6u, &kDarwinErrno);
		if (a == VAYU_FP_F46_BIOD_NO_MATCH) phantom_nomatch++;
	}
	CHECK(phantom_nomatch == 0u, "0 phantom NO_MATCH across 600 non-ENOENT rc values");

	/* Genuine -ENOENT -> NO_MATCH */
	faults = 3u;
	CHECK(vayu_fp_f46_biod_classify_ex(-kDarwinErrno.e_noent, 0u, false, true, &faults, 6u, &kDarwinErrno) ==
	    VAYU_FP_F46_BIOD_NO_MATCH && faults == 0u, "genuine -ENOENT -> NO_MATCH");

	/* rc==0 with invalid fid (0 or 0xffffffff) -> ABORT_QUIET; valid fid -> MATCH */
	CHECK(vayu_fp_f46_biod_classify_ex(0, 0u, false, true, &faults, 6u, &kDarwinErrno) ==
	    VAYU_FP_F46_BIOD_ABORT_QUIET, "rc==0 fid==0 rejected");
	CHECK(vayu_fp_f46_biod_classify_ex(0, 0xffffffffu, false, true, &faults, 6u, &kDarwinErrno) ==
	    VAYU_FP_F46_BIOD_ABORT_QUIET, "rc==0 fid==0xffffffff rejected");
	CHECK(vayu_fp_f46_biod_classify_ex(0, 0x42u, false, true, &faults, 6u, &kDarwinErrno) ==
	    VAYU_FP_F46_BIOD_MATCH, "rc==0 valid fid -> MATCH");

	/* Host native platform macro wrapper */
	faults = 0u;
	CHECK(vayu_fp_f46_biod_classify(-EAGAIN, 0u, false, true, &faults, 6u) == VAYU_FP_F46_BIOD_WAIT_AGAIN,
	    "host -EAGAIN -> WAIT_AGAIN");
	CHECK(vayu_fp_f46_biod_classify(-ECANCELED, 0u, false, true, &faults, 6u) == VAYU_FP_F46_BIOD_CANCELED,
	    "host -ECANCELED -> CANCELED");
	CHECK(vayu_fp_f46_biod_classify(-ENOTCONN, 0u, false, true, &faults, 6u) == VAYU_FP_F46_BIOD_ABORT_QUIET,
	    "host -ENOTCONN -> ABORT_QUIET");
}

/* ============================================================================
 * 9. 100-Cycle End-to-End iOS 27 Lock Screen Touch ID Simulation
 * ============================================================================ */
static void
test_e2e_lock_screen_100_cycles(void)
{
	struct vayu_fp_f46_fdt_guard fdt;
	uint32_t false_air_events = 0u;
	uint32_t truthful_wrong = 0u;
	uint32_t real_matches = 0u;
	uint64_t now_us = 1000000ULL;

	vayu_fp_f46_fdt_init(&fdt);

	for (uint32_t cyc = 0u; cyc < 100u; cyc++) {
		struct vayu_fp_f46_irq_sm sm;
		struct vayu_fp_f46_gf_irq_acc acc;
		uint32_t irq_out = 0u, fid_out = 0u, faults = 0u;
		int32_t rc_out = 0;

		vayu_fp_f46_irq_init(&sm, 2u, 2u, 2u, 5u);

		/* Phase A: power button press to lock screen (residual HIGH) -> drained -> finger lifts -> idle air + EMI */
		(void)vayu_fp_f46_irq_sample(&sm, 1); /* residual HIGH drains */
		(void)vayu_fp_f46_irq_sample(&sm, 0); /* lift 1 */
		(void)vayu_fp_f46_irq_sample(&sm, 0); /* lift 2 -> ARMED */
		vayu_fp_f46_fdt_note_clean_idle(&fdt);
		for (uint32_t idle = 0u; idle < 20u; idle++) {
			int sample = (idle == 7u || idle == 14u) ? 1 : 0; /* single-sample EMI noise */
			if (vayu_fp_f46_irq_sample(&sm, sample) == VAYU_FP_F46_ACT_CAPTURE) {
				false_air_events++;
			}
		}

		/* Phase B: genuine wrong finger touches sensor -> 2-sample rising edge -> 1064 -> truthful NO_MATCH */
		(void)vayu_fp_f46_irq_sample(&sm, 1);
		if (vayu_fp_f46_irq_sample(&sm, 1) == VAYU_FP_F46_ACT_CAPTURE) {
			vayu_fp_f46_gf_acc_init(&acc);
			vayu_fp_f46_gf_acc_feed(&acc, 0x80u, 1u, 1u, 0u, 0u, 0u, 0);
			vayu_fp_f46_gf_acc_feed(&acc, 0x00u, 1u, 1u, 0u, 0u, 0u, VAYU_FP_F46_GF_ERR_NOT_MATCH);
			if (vayu_fp_f46_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out) == VAYU_FP_F46_GF_MISMATCH &&
			    vayu_fp_f46_fdt_accept_mismatch(&fdt, now_us, true, 0u)) {
				enum vayu_fp_f46_biod_action act = vayu_fp_f46_biod_classify_ex(
				    -kDarwinErrno.e_noent, 0u, false, true, &faults, 6u, &kDarwinErrno);
				if (act == VAYU_FP_F46_BIOD_NO_MATCH) {
					truthful_wrong++;
				}
			}
		}
		vayu_fp_f46_irq_require_lift(&sm);
		now_us += 500000ULL;

		/* Phase C: finger lifts cleanly, then enrolled finger touches -> multi-step GF_CMD_IRQ -> MATCH! */
		(void)vayu_fp_f46_irq_sample(&sm, 0);
		(void)vayu_fp_f46_irq_sample(&sm, 0);
		(void)vayu_fp_f46_irq_sample(&sm, 1);
		if (vayu_fp_f46_irq_sample(&sm, 1) == VAYU_FP_F46_ACT_CAPTURE) {
			uint32_t enrolled_fid = 0x1000u + cyc;
			vayu_fp_f46_gf_acc_init(&acc);
			vayu_fp_f46_gf_acc_feed(&acc, 0x80u, 1u, 1u, 0u, 0u, 0u, 0);
			vayu_fp_f46_gf_acc_feed(&acc, 0x80u, 1u, 1u, 0u, enrolled_fid, 0u, 0);
			vayu_fp_f46_gf_acc_feed(&acc, 0x00u, 1u, 1u, 0u, 0u, 0u, 0);
			if (vayu_fp_f46_gf_acc_finalize(&acc, &irq_out, &fid_out, &rc_out) == VAYU_FP_F46_GF_MATCH) {
				enum vayu_fp_f46_biod_action act = vayu_fp_f46_biod_classify_ex(
				    0, fid_out, false, true, &faults, 6u, &kDarwinErrno);
				if (act == VAYU_FP_F46_BIOD_MATCH && fid_out == enrolled_fid) {
					real_matches++;
				}
			}
		}
		now_us += 1000000ULL;
	}

	CHECK(false_air_events == 0u, "E2E 100 cycles: 0 false air/EMI/lock-button triggers");
	CHECK(truthful_wrong == 100u, "E2E 100 cycles: 100/100 truthful wrong-finger detections");
	CHECK(real_matches == 100u, "E2E 100 cycles: 100/100 real enrolled-finger matches");
}

int
main(void)
{
	test_p_group_abi();
	test_boot_arg_resolution();
	test_bio_info_builder();
	test_bus_garbage_rejection();
	test_irq_debounce_and_lift_gate();
	test_gf_irq_accumulator();
	test_fdt_drift_and_late_mount();
	test_biod_zero_phantom_enoent();
	test_e2e_lock_screen_100_cycles();

	printf("test_f46_03: %u PASS, %u FAIL\n", g_pass, g_fail);
	return g_fail == 0u ? 0 : 1;
}

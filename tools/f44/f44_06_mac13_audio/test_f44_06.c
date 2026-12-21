/*
 * test_f44_06.c — C11 ASan+UBSan host test suite for F44-06 macOS 13.4 Audio fixes.
 *
 * Covers:
 *   - Opt-in boot-arg flag resolution (default 0, master switch, individual overrides)
 *   - A1: Speaker device matching ("Built-in Speakers" / "HakiosBuiltInSpeakers" + legacy "Vayu Speaker")
 *   - A2: Refcounted mic ownership (gMicActiveClients + per-client fMicWanted, diagnostic client close
 *         does NOT kill active capture, multi-client refcount, idempotency, saturation, kernel refcount)
 *   - A3: Playback drop accounting (full, partial, full ring, over-report clamp, no-sink with/without rec)
 *   - A4: Balanced stereo L/R DVC (55/52 default, 52/46 12 dB skew fixed to 52/52, 55/46 fixed to 55/52,
 *         explicit mute ear=0 respected, EAR_DVC_TOP=52 hardware ceiling never exceeded, ear_at_ceiling log)
 *   - A5: Opt-in amp+tlmm auto-enable under macos_audio_full=1 + macos_audio_f44=1, explicit =0 always wins,
 *         legacy default (f44=0) never implies amp/tlmm
 *   - A7: CoreAudio HAL element validation (0, 1, 2 for volume/mute controls & stereo channel names; >=3 rejected)
 *   - A8: Jack state transition (attach >=1, unplug ==0, sysctl error <0 clears stale jack_present & jack_routed)
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vayu_mac13_audio_f44_logic.h"

static int tests_run = 0;
static int tests_passed = 0;

#define RUN_TEST(fn)                                                \
	do {                                                        \
		tests_run++;                                        \
		fn();                                               \
		tests_passed++;                                     \
		printf("  [PASS] %s\n", #fn);                       \
	} while (0)

/* ---- Opt-in boot-arg flags ---- */

static void
test_f44_flags_default_off(void)
{
	struct vayu_mac13_f44_flags_in in = { 0 };
	struct vayu_mac13_f44_flags f = vayu_mac13_resolve_f44_flags(&in);

	assert(!f.f44_master);
	assert(!f.mic_refcount);
	assert(!f.drop_acct);
	assert(!f.amp_auto);

	f = vayu_mac13_resolve_f44_flags(NULL);
	assert(!f.f44_master && !f.mic_refcount && !f.drop_acct && !f.amp_auto);
}

static void
test_f44_flags_master_and_overrides(void)
{
	struct vayu_mac13_f44_flags_in in = { 0 };
	struct vayu_mac13_f44_flags f;

	/* Master=1 implies all 3 */
	in.f44_master_explicit = true;
	in.f44_master_arg = 1u;
	f = vayu_mac13_resolve_f44_flags(&in);
	assert(f.f44_master && f.mic_refcount && f.drop_acct && f.amp_auto);

	/* Explicit =0 disables individual sub-feature even when master=1 */
	in.amp_auto_explicit = true;
	in.amp_auto_arg = 0u;
	f = vayu_mac13_resolve_f44_flags(&in);
	assert(f.f44_master && f.mic_refcount && f.drop_acct && !f.amp_auto);

	/* Master=0 with individual =1 enables only that sub-feature */
	memset(&in, 0, sizeof(in));
	in.drop_acct_explicit = true;
	in.drop_acct_arg = 1u;
	f = vayu_mac13_resolve_f44_flags(&in);
	assert(!f.f44_master && !f.mic_refcount && f.drop_acct && !f.amp_auto);
}

/* ---- A2: Refcounted microphone ownership ---- */

static void
test_a2_diag_client_close_does_not_kill_active_mic(void)
{
	struct vayu_mac13_mic_refcount rc = { 0 };
	struct vayu_mac13_mic_client coreaudio = { false };
	struct vayu_mac13_mic_client maudio_diag = { false };

	/* CoreAudio starts capture */
	assert(vayu_mac13_mic_client_set(&rc, &coreaudio, true) == VAYU_MAC13_MIC_START);
	assert(rc.active_clients == 1u);
	assert(coreaudio.mic_wanted);

	/* Diagnostic client opens HakiosAudioUserClient, queries STATUS, and closes without MIC_OPEN */
	assert(vayu_mac13_mic_client_close(&rc, &maudio_diag) == VAYU_MAC13_MIC_NOOP);
	assert(rc.active_clients == 1u);
	assert(!maudio_diag.mic_wanted);
	assert(coreaudio.mic_wanted);

	/* CoreAudio stops capture */
	assert(vayu_mac13_mic_client_close(&rc, &coreaudio) == VAYU_MAC13_MIC_STOP);
	assert(rc.active_clients == 0u);
	assert(!coreaudio.mic_wanted);
}

static void
test_a2_two_capture_clients_and_idempotency(void)
{
	struct vayu_mac13_mic_refcount rc = { 0 };
	struct vayu_mac13_mic_client c1 = { false };
	struct vayu_mac13_mic_client c2 = { false };

	assert(vayu_mac13_mic_client_set(&rc, &c1, true) == VAYU_MAC13_MIC_START);
	/* Duplicate MIC_OPEN(1) from same client must not double-increment */
	assert(vayu_mac13_mic_client_set(&rc, &c1, true) == VAYU_MAC13_MIC_NOOP);
	assert(rc.active_clients == 1u);

	/* Second client also requests mic */
	assert(vayu_mac13_mic_client_set(&rc, &c2, true) == VAYU_MAC13_MIC_NOOP);
	assert(rc.active_clients == 2u);

	/* First client closes -> refcount drops 2 -> 1, capture stays alive */
	assert(vayu_mac13_mic_client_close(&rc, &c1) == VAYU_MAC13_MIC_NOOP);
	assert(rc.active_clients == 1u);
	/* Double close on c1 is safe no-op */
	assert(vayu_mac13_mic_client_close(&rc, &c1) == VAYU_MAC13_MIC_NOOP);
	assert(rc.active_clients == 1u);

	/* Second client closes -> refcount drops 1 -> 0, stop capture */
	assert(vayu_mac13_mic_client_close(&rc, &c2) == VAYU_MAC13_MIC_STOP);
	assert(rc.active_clients == 0u);

	/* NULL safety */
	assert(vayu_mac13_mic_client_set(NULL, &c1, true) == VAYU_MAC13_MIC_NOOP);
	assert(vayu_mac13_mic_client_set(&rc, NULL, true) == VAYU_MAC13_MIC_NOOP);
}

static void
test_a2_kernel_refcount_shared_dev_and_uc(void)
{
	uint32_t kref = 0u;

	/* /dev/hakios-mic open -> 0 -> 1 */
	assert(vayu_mac13_mic_kernel_refcount_step(&kref, true) == true);
	assert(kref == 1u);
	/* HakiosAudioUserClient starts -> 1 -> 2 */
	assert(vayu_mac13_mic_kernel_refcount_step(&kref, true) == false);
	assert(kref == 2u);
	/* /dev/hakios-mic closes -> 2 -> 1 (keep running!) */
	assert(vayu_mac13_mic_kernel_refcount_step(&kref, false) == false);
	assert(kref == 1u);
	/* UserClient closes -> 1 -> 0 (stop!) */
	assert(vayu_mac13_mic_kernel_refcount_step(&kref, false) == true);
	assert(kref == 0u);
	/* Underflow guard */
	assert(vayu_mac13_mic_kernel_refcount_step(&kref, false) == false);
	assert(kref == 0u);
	assert(vayu_mac13_mic_kernel_refcount_step(NULL, true) == false);
}

/* ---- A3: Accurate playback drop accounting ---- */

static void
test_a3_drop_accounting_cases(void)
{
	struct vayu_mac13_write_accounting a;

	/* Full accept */
	a = vayu_mac13_audio_account_write(256u, true, false, 256u);
	assert(a.requested == 256u && a.taken == 256u && a.lost == 0u);

	/* Partial accept (ring pressure) */
	a = vayu_mac13_audio_account_write(256u, true, false, 180u);
	assert(a.requested == 256u && a.taken == 180u && a.lost == 76u);

	/* Completely full sink */
	a = vayu_mac13_audio_account_write(256u, true, false, 0u);
	assert(a.requested == 256u && a.taken == 0u && a.lost == 256u);

	/* Buggy sink over-reporting (> requested): must clamp to avoid uint32 underflow */
	a = vayu_mac13_audio_account_write(128u, true, false, 512u);
	assert(a.requested == 128u && a.taken == 128u && a.lost == 0u);

	/* No sink, no recorder: all dropped */
	a = vayu_mac13_audio_account_write(256u, false, false, 0u);
	assert(a.requested == 256u && a.taken == 0u && a.lost == 256u);

	/* No sink, active recorder: accepted by recorder */
	a = vayu_mac13_audio_account_write(256u, false, true, 0u);
	assert(a.requested == 256u && a.taken == 256u && a.lost == 0u);
}

/* ---- A4 & A5: Amp auto-enable, balanced stereo L/R, ceiling log ---- */

static void
test_a4_a5_legacy_default_unchanged(void)
{
	struct vayu_mac13_boot_cfg cfg = { 0 };
	struct vayu_mac13_resolved_cfg r;

	/* macos_audio_full=1 WITHOUT macos_audio_f44=1: never implies amp/tlmm */
	cfg.macos_full = true;
	cfg.f44_amp_auto = false;
	cfg.dvc_explicit = true;
	cfg.dvc_arg = 52u;
	cfg.ear_dvc_explicit = true;
	cfg.ear_dvc_arg = 46u;

	r = vayu_mac13_audio_resolve_boot_cfg(&cfg);
	assert(r.amp_enabled == 0u);
	assert(r.xnu_tlmm == 0u);
	assert(!r.amp_auto_implied);
	assert(r.ear_enabled);
	assert(r.dvc_index == 52u && r.dvc_db == -6);
	assert(r.ear_dvc_index == 46u && r.ear_dvc_db == -18);
	assert(!r.ear_at_ceiling); /* fixes misleading "which is its own ceiling" log! */
	assert(r.lr_imbalance_db == 12);
	assert(!r.lr_balance_corrected);
}

static void
test_a5_macos_full_f44_implies_amp_and_tlmm(void)
{
	struct vayu_mac13_boot_cfg cfg = { 0 };
	struct vayu_mac13_resolved_cfg r;

	cfg.macos_full = true;
	cfg.f44_amp_auto = true;
	r = vayu_mac13_audio_resolve_boot_cfg(&cfg);

	assert(r.amp_enabled == 1u);
	assert(r.xnu_tlmm == 1u);
	assert(r.amp_auto_implied);
	assert(r.ear_enabled);
	assert(r.dvc_index == 55u && r.dvc_db == 0);
	assert(r.ear_dvc_index == 52u && r.ear_dvc_db == -6);
	assert(r.ear_at_ceiling);
	assert(r.lr_imbalance_db == 6);
	assert(!r.lr_balance_corrected);
}

static void
test_a5_explicit_zero_overrides_auto_enable(void)
{
	struct vayu_mac13_boot_cfg cfg = { 0 };
	struct vayu_mac13_resolved_cfg r;

	/* Explicit vayu_audio_amp=0 wins; tlmm still implied 1 */
	cfg.macos_full = true;
	cfg.f44_amp_auto = true;
	cfg.amp_explicit = true;
	cfg.amp_arg = 0u;
	r = vayu_mac13_audio_resolve_boot_cfg(&cfg);
	assert(r.amp_enabled == 0u);
	assert(r.xnu_tlmm == 1u);
	assert(r.amp_auto_implied);

	/* Explicit vayu_audio_amp=0 AND vayu_audio_xnu_tlmm=0: both stay 0 */
	cfg.tlmm_explicit = true;
	cfg.tlmm_arg = 0u;
	r = vayu_mac13_audio_resolve_boot_cfg(&cfg);
	assert(r.amp_enabled == 0u);
	assert(r.xnu_tlmm == 0u);
	assert(!r.amp_auto_implied);

	/* macos_audio_full=0 with f44_amp_auto=1: never implies amp/tlmm */
	memset(&cfg, 0, sizeof(cfg));
	cfg.macos_full = false;
	cfg.f44_amp_auto = true;
	r = vayu_mac13_audio_resolve_boot_cfg(&cfg);
	assert(r.amp_enabled == 0u && r.xnu_tlmm == 0u && !r.amp_auto_implied);
}

static void
test_a4_lr_balance_eliminates_12db_imbalance_safely(void)
{
	struct vayu_mac13_boot_cfg cfg = { 0 };
	struct vayu_mac13_resolved_cfg r;

	/* mac13-f43 repro: dvc=52 (-6 dB), ear_dvc=46 (-18 dB) -> 12 dB skew -> fixed to 52/52 (0 dB!) */
	cfg.macos_full = true;
	cfg.f44_amp_auto = true;
	cfg.dvc_explicit = true;
	cfg.dvc_arg = 52u;
	cfg.ear_dvc_explicit = true;
	cfg.ear_dvc_arg = 46u;
	r = vayu_mac13_audio_resolve_boot_cfg(&cfg);
	assert(r.dvc_index == 52u && r.ear_dvc_index == 52u);
	assert(r.lr_imbalance_db == 0);
	assert(r.ear_at_ceiling);
	assert(r.lr_balance_corrected);
	assert(r.ear_dvc_before == 46u);

	/* Full dvc=55 (0 dB), ear_dvc=46 (-18 dB) -> capped safely at EAR_DVC_TOP=52 (-6 dB) */
	cfg.dvc_arg = 55u;
	r = vayu_mac13_audio_resolve_boot_cfg(&cfg);
	assert(r.dvc_index == 55u && r.ear_dvc_index == 52u);
	assert(r.lr_imbalance_db == 6);
	assert(r.ear_at_ceiling);
	assert(r.lr_balance_corrected);

	/* Hardware ceiling never exceeded even if caller requests ear_dvc=99, dvc=99 */
	cfg.dvc_arg = 99u;
	cfg.dvc_max_explicit = true;
	cfg.dvc_max_arg = 99u;
	cfg.ear_dvc_arg = 99u;
	r = vayu_mac13_audio_resolve_boot_cfg(&cfg);
	assert(r.dvc_index == VAYU_MAC13_DVC_TOP);
	assert(r.dvc_most == VAYU_MAC13_DVC_TOP);
	assert(r.ear_dvc_index == VAYU_MAC13_EAR_DVC_TOP);
	assert(!r.lr_balance_corrected);

	/* Explicit earpiece mute (ear_dvc=0) is respected and NOT overridden */
	cfg.dvc_arg = 52u;
	cfg.ear_dvc_arg = 0u;
	r = vayu_mac13_audio_resolve_boot_cfg(&cfg);
	assert(r.ear_dvc_index == 0u);
	assert(!r.ear_at_ceiling);
	assert(!r.lr_balance_corrected);
}

/* ---- A7: CoreAudio HAL element validation ---- */

static void
test_a7_hal_elements_0_1_2(void)
{
	/* Element 0 (Main) always allowed */
	assert(vayu_mac13_hal_element_allowed(0u, false, false, false, false));
	assert(vayu_mac13_hal_element_allowed(0u, true, false, false, false));
	assert(vayu_mac13_hal_element_allowed(0u, false, true, false, false));

	/* Elements 1 (Left) and 2 (Right) allowed for volume and mute controls */
	assert(vayu_mac13_hal_element_allowed(1u, true, false, false, false));
	assert(vayu_mac13_hal_element_allowed(2u, true, false, false, false));
	assert(vayu_mac13_hal_element_allowed(1u, false, true, false, false));
	assert(vayu_mac13_hal_element_allowed(2u, false, true, false, false));

	/* Elements 1 & 2 allowed for stereo output device ElementName queries only */
	assert(vayu_mac13_hal_element_allowed(1u, false, false, true, true));
	assert(vayu_mac13_hal_element_allowed(2u, false, false, true, true));
	assert(!vayu_mac13_hal_element_allowed(1u, false, false, true, false));
	assert(!vayu_mac13_hal_element_allowed(1u, false, false, false, true));

	/* Element >= 3 always rejected */
	assert(!vayu_mac13_hal_element_allowed(3u, true, true, true, true));
	assert(!vayu_mac13_hal_element_allowed(99u, true, true, true, true));
	assert(!vayu_mac13_hal_element_allowed(UINT32_MAX, true, true, true, true));
}

/* ---- A8: Jack transition clears stale state on < 0 error ---- */

static void
test_a8_jack_clears_stale_on_error(void)
{
	/* Plugged in: state 1 or 2 -> ATTACH */
	assert(vayu_mac13_jack_transition(1, false) == VAYU_MAC13_JACK_ATTACH);
	assert(vayu_mac13_jack_transition(2, false) == VAYU_MAC13_JACK_ATTACH);
	assert(vayu_mac13_jack_transition(1, true) == VAYU_MAC13_JACK_UNCHANGED);

	/* Unplugged: state 0 -> DETACH */
	assert(vayu_mac13_jack_transition(0, true) == VAYU_MAC13_JACK_DETACH);
	assert(vayu_mac13_jack_transition(0, false) == VAYU_MAC13_JACK_UNCHANGED);

	/* Sysctl failure: state -1 (or any < 0) MUST clear stale jack_present! */
	assert(vayu_mac13_jack_transition(-1, true) == VAYU_MAC13_JACK_DETACH);
	assert(vayu_mac13_jack_transition(-5, true) == VAYU_MAC13_JACK_DETACH);
	assert(vayu_mac13_jack_transition(-1, false) == VAYU_MAC13_JACK_UNCHANGED);

	/* Route active requires jack_state >= 1 AND route == 1 */
	assert(vayu_mac13_jack_route_active(1, 1) == true);
	assert(vayu_mac13_jack_route_active(0, 1) == false);
	assert(vayu_mac13_jack_route_active(-1, 1) == false);
	assert(vayu_mac13_jack_route_active(1, 0) == false);
}

/* ---- A1: Speaker device matching ---- */

static void
test_a1_speaker_device_matching(void)
{
	assert(vayu_mac13_audio_is_speaker_device("Built-in Speakers", NULL));
	assert(vayu_mac13_audio_is_speaker_device("Vayu Speaker", NULL));
	assert(vayu_mac13_audio_is_speaker_device(NULL, "HakiosBuiltInSpeakers"));
	assert(vayu_mac13_audio_is_speaker_device(NULL, "com.hakios.maudio.speaker"));
	assert(vayu_mac13_audio_is_speaker_device("Unknown", "HakiosBuiltInSpeakers"));

	assert(!vayu_mac13_audio_is_speaker_device("Headphones", "HakiosHeadphones"));
	assert(!vayu_mac13_audio_is_speaker_device("Microphone", "HakiosMicrophone"));
	assert(!vayu_mac13_audio_is_speaker_device(NULL, NULL));
	assert(!vayu_mac13_audio_is_speaker_device("", ""));
}

int
main(void)
{
	printf("Running F44-06 macOS 13.4 Audio test suite...\n");
	RUN_TEST(test_f44_flags_default_off);
	RUN_TEST(test_f44_flags_master_and_overrides);
	RUN_TEST(test_a2_diag_client_close_does_not_kill_active_mic);
	RUN_TEST(test_a2_two_capture_clients_and_idempotency);
	RUN_TEST(test_a2_kernel_refcount_shared_dev_and_uc);
	RUN_TEST(test_a3_drop_accounting_cases);
	RUN_TEST(test_a4_a5_legacy_default_unchanged);
	RUN_TEST(test_a5_macos_full_f44_implies_amp_and_tlmm);
	RUN_TEST(test_a5_explicit_zero_overrides_auto_enable);
	RUN_TEST(test_a4_lr_balance_eliminates_12db_imbalance_safely);
	RUN_TEST(test_a7_hal_elements_0_1_2);
	RUN_TEST(test_a8_jack_clears_stale_on_error);
	RUN_TEST(test_a1_speaker_device_matching);
	printf("SUMMARY: %d/%d tests passed.\n", tests_passed, tests_run);
	return (tests_passed == tests_run) ? 0 : 1;
}

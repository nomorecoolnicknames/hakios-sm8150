/*
 * test_f46_04.c -- Host C11 ASan+UBSan unit test suite for F46-04
 * (macOS 13.4 long-run Wi-Fi en0 & awdl0 persistence, opt-in `vayu_wifi_persist=1`).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "vayu_mac13_wifi_persist_f46_logic.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(expr) do { \
	if (expr) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
	} \
} while (0)

static void
test_modem_listen_legacy_vs_persist(void)
{
	/* Legacy (persist=0, modem_keep=0): stops at listen_s=3600 (the exact 1-hour bug!). */
	CHECK(vayu_f46_modem_listen_should_continue(false, false, false, 1U, 3600U) == true);
	CHECK(vayu_f46_modem_listen_should_continue(false, false, false, 3600U, 3600U) == true);
	CHECK(vayu_f46_modem_listen_should_continue(false, false, false, 3601U, 3600U) == false);
	CHECK(vayu_f46_modem_listen_should_continue(false, false, false, 24660U, 3600U) == false);

	/* Opt-in vayu_wifi_persist=1: stays up at 1h, 6h51m (24660s), 24h (86400s), 7d (604800s). */
	CHECK(vayu_f46_modem_listen_should_continue(true, false, false, 3600U, 3600U) == true);
	CHECK(vayu_f46_modem_listen_should_continue(true, false, false, 3601U, 3600U) == true);
	CHECK(vayu_f46_modem_listen_should_continue(true, false, false, 24660U, 3600U) == true);
	CHECK(vayu_f46_modem_listen_should_continue(true, false, false, 86401U, 86400U) == true);
	CHECK(vayu_f46_modem_listen_should_continue(true, false, false, 604800U, 20U) == true);

	/* Opt-in vayu_modem_keep=1 alone also persists. */
	CHECK(vayu_f46_modem_listen_should_continue(false, true, false, 24660U, 3600U) == true);

	/* Quiesced (reboot/shutdown) ALWAYS terminates immediately, regardless of persist/keep. */
	CHECK(vayu_f46_modem_listen_should_continue(false, false, true, 1U, 3600U) == false);
	CHECK(vayu_f46_modem_listen_should_continue(true, false, true, 1U, 3600U) == false);
	CHECK(vayu_f46_modem_listen_should_continue(false, true, true, 1U, 3600U) == false);
	CHECK(vayu_f46_modem_listen_should_continue(true, true, true, 24660U, 3600U) == false);
}

static void
test_modem_heartbeat_log(void)
{
	CHECK(vayu_f46_modem_should_log_heartbeat(false, false, 3600U) == false);
	CHECK(vayu_f46_modem_should_log_heartbeat(true, false, 0U) == false);
	CHECK(vayu_f46_modem_should_log_heartbeat(true, false, 3599U) == false);
	CHECK(vayu_f46_modem_should_log_heartbeat(true, false, 3600U) == true);
	CHECK(vayu_f46_modem_should_log_heartbeat(true, false, 21600U) == true);
	CHECK(vayu_f46_modem_should_log_heartbeat(false, true, 7200U) == true);
	CHECK(vayu_f46_modem_should_log_heartbeat(true, false, 24660U) == false);
}

static void
test_modem_fw_wait(void)
{
	/* Legacy default-off with no fw_wait arg: 0 s (exact legacy behavior). */
	CHECK(vayu_f46_modem_effective_fw_wait_s(false, 0U) == 0U);
	CHECK(vayu_f46_modem_effective_fw_wait_s(false, 30U) == 30U);
	CHECK(vayu_f46_modem_effective_fw_wait_s(false, 9999U) == 600U);

	/* Persist mode: auto-defaults to 30 s when omitted, honors explicit values up to 600 s. */
	CHECK(vayu_f46_modem_effective_fw_wait_s(true, 0U) == 30U);
	CHECK(vayu_f46_modem_effective_fw_wait_s(true, 15U) == 15U);
	CHECK(vayu_f46_modem_effective_fw_wait_s(true, 45U) == 45U);
	CHECK(vayu_f46_modem_effective_fw_wait_s(true, 600U) == 600U);
	CHECK(vayu_f46_modem_effective_fw_wait_s(true, 1200U) == 600U);
}

static void
test_modem_keep_wifi_and_mpss_teardown(void)
{
	/* Healthy exit never claims keep_wifi; FATAL + keep_wifi=1 keeps Wi-Fi unless quiesced. */
	CHECK(vayu_f46_modem_should_keep_wifi(false, false, true, false) == false);
	CHECK(vayu_f46_modem_should_keep_wifi(true, false, true, false) == false);
	CHECK(vayu_f46_modem_should_keep_wifi(false, true, false, false) == false);
	CHECK(vayu_f46_modem_should_keep_wifi(false, true, true, false) == true);
	CHECK(vayu_f46_modem_should_keep_wifi(true, true, true, false) == true);
	CHECK(vayu_f46_modem_should_keep_wifi(true, true, true, true) == false);

	/* MPSS/GLINK teardown guard: legacy always tears down; persist preserves when Wi-Fi left running. */
	CHECK(vayu_f46_modem_should_teardown_mpss(false, true, false) == true);
	CHECK(vayu_f46_modem_should_teardown_mpss(false, false, false) == true);
	CHECK(vayu_f46_modem_should_teardown_mpss(true, false, false) == true);
	CHECK(vayu_f46_modem_should_teardown_mpss(true, true, false) == false);
	/* Reboot (quiesced) always tears down MPSS/GLINK. */
	CHECK(vayu_f46_modem_should_teardown_mpss(true, true, true) == true);
}

static void
test_wifi_recover_legacy_exact(void)
{
	vayu_f46_recover_state_t st;
	uint32_t backoff = 999U;

	CHECK(vayu_f46_recover_effective_reattach(false, 0U) == 0U);
	CHECK(vayu_f46_recover_effective_reattach(false, 2U) == 2U);
	CHECK(vayu_f46_recover_effective_reattach(false, 9U) == 3U);

	vayu_f46_recover_init(&st, false, 1U);
	CHECK(vayu_f46_recover_decide(&st, 10000ULL, false, false, &backoff) == false);
	CHECK(backoff == 0U);
	CHECK(vayu_f46_recover_decide(&st, 10000ULL, true, true, &backoff) == false);
	/* First PFR allowed, zero backoff. */
	CHECK(vayu_f46_recover_decide(&st, 10000ULL, false, true, &backoff) == true);
	CHECK(backoff == 0U);
	vayu_f46_recover_commit(&st);
	/* Second PFR blocked even 2 hours later under legacy mode. */
	vayu_f46_recover_note_ready(&st, 12000ULL);
	CHECK(vayu_f46_recover_decide(&st, 7200000ULL, false, true, &backoff) == false);
	CHECK(st.total_runs == 1U);

	/* base_max == 0 disables recovery completely in legacy mode. */
	vayu_f46_recover_init(&st, false, 0U);
	CHECK(vayu_f46_recover_decide(&st, 10000ULL, false, true, &backoff) == false);
}

static void
test_wifi_recover_persist_rolling_and_backoff(void)
{
	vayu_f46_recover_state_t st;
	uint32_t backoff = 0U;

	CHECK(vayu_f46_recover_effective_reattach(true, 0U) == 3U);
	CHECK(vayu_f46_recover_effective_reattach(true, 1U) == 3U);
	CHECK(vayu_f46_recover_effective_reattach(true, 3U) == 3U);
	CHECK(vayu_f46_recover_effective_reattach(true, 99U) == 3U);

	vayu_f46_recover_init(&st, true, 1U);

	/* Simulate 20 sporadic PFRs spaced 30 minutes apart across 10 hours: ALL must recover! */
	uint64_t t = 90000ULL;
	for (unsigned i = 0; i < 20U; i++) {
		vayu_f46_recover_note_ready(&st, t);
		t += 1800000ULL; /* +30 min healthy */
		CHECK(vayu_f46_recover_decide(&st, t, false, true, &backoff) == true);
		CHECK(backoff == 1000U); /* window reset -> 1s base backoff */
		CHECK(st.window_runs == 0U);
		vayu_f46_recover_commit(&st);
		t += 5000ULL;
	}
	CHECK(st.total_runs == 20U);

	/* Now simulate rapid crash-loop (unhealthy < 5 min): bounded at 8 with exponential backoff. */
	vayu_f46_recover_init(&st, true, 1U);
	const uint32_t expected_backoff[8] = {
		1000U, 2000U, 4000U, 8000U, 15000U, 15000U, 15000U, 15000U
	};
	uint64_t ct = 100000ULL;
	for (unsigned i = 0; i < 8U; i++) {
		vayu_f46_recover_note_ready(&st, ct);
		ct += 10000ULL; /* only 10s before crash (< 5 min) */
		CHECK(vayu_f46_recover_decide(&st, ct, false, true, &backoff) == true);
		CHECK(backoff == expected_backoff[i]);
		vayu_f46_recover_commit(&st);
	}
	/* 9th consecutive fast crash must be refused to prevent infinite crash loop. */
	vayu_f46_recover_note_ready(&st, ct);
	ct += 10000ULL;
	CHECK(vayu_f46_recover_decide(&st, ct, false, true, &backoff) == false);

	/* Stopping always blocks recovery even if budget remains. */
	vayu_f46_recover_init(&st, true, 1U);
	CHECK(vayu_f46_recover_decide(&st, 500000ULL, true, true, &backoff) == false);

	/* Null safety. */
	vayu_f46_recover_init(NULL, true, 1U);
	vayu_f46_recover_note_ready(NULL, 100ULL);
	vayu_f46_recover_commit(NULL);
	CHECK(vayu_f46_recover_decide(NULL, 100ULL, false, true, &backoff) == false);
	CHECK(backoff == 0U);
}

static void
test_awdl_persist_guards(void)
{
	/* Delete guard: legacy always allows delete; persist blocks unless radio is stopping. */
	CHECK(vayu_f46_awdl_should_allow_delete(false, false) == true);
	CHECK(vayu_f46_awdl_should_allow_delete(false, true) == true);
	CHECK(vayu_f46_awdl_should_allow_delete(true, false) == false);
	CHECK(vayu_f46_awdl_should_allow_delete(true, true) == true);

	/* Post-recovery re-arm: only when persist=1, already attached, and currently down. */
	CHECK(vayu_f46_awdl_reattach_needs_rearm(false, true, false) == false);
	CHECK(vayu_f46_awdl_reattach_needs_rearm(true, false, false) == false);
	CHECK(vayu_f46_awdl_reattach_needs_rearm(true, true, true) == false);
	CHECK(vayu_f46_awdl_reattach_needs_rearm(true, true, false) == true);
}

static void
test_full_6h51m_simulation(void)
{
	/* Simulate the exact mac13-f44b 6h51m (24,660s) timeline with vayu_modem_listen=3600. */
	const uint32_t listen_s = 3600U;
	const uint32_t target_s = 6U * 3600U + 51U * 60U; /* 24660 s */
	uint32_t legacy_alive_s = 0U;
	uint32_t persist_alive_s = 0U;
	uint32_t heartbeats = 0U;

	for (uint32_t s = 1U; s <= target_s; s++) {
		if (vayu_f46_modem_listen_should_continue(false, false, false, s, listen_s)) {
			legacy_alive_s = s;
		}
		if (vayu_f46_modem_listen_should_continue(true, false, false, s, listen_s)) {
			persist_alive_s = s;
			if (vayu_f46_modem_should_log_heartbeat(true, false, s)) {
				heartbeats++;
			}
		}
	}
	/* Legacy dies at exactly 3600s (1 hour); persist survives the full 24660s (6h51m) with 6 heartbeats. */
	CHECK(legacy_alive_s == 3600U);
	CHECK(persist_alive_s == target_s);
	CHECK(heartbeats == 6U);
}

int
main(void)
{
	test_modem_listen_legacy_vs_persist();
	test_modem_heartbeat_log();
	test_modem_fw_wait();
	test_modem_keep_wifi_and_mpss_teardown();
	test_wifi_recover_legacy_exact();
	test_wifi_recover_persist_rolling_and_backoff();
	test_awdl_persist_guards();
	test_full_6h51m_simulation();

	printf("test_f46_04: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

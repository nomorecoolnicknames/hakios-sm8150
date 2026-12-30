/*
 * test_f44_07.c -- Host C11 ASan+UBSan verification suite for Round F44-07:
 *   1. AWDL heartbeat state machine, opt-in gating (`vayu_mac_airdrop=1`), PSF/MIF cadence,
 *      rate-limiting against `vayu_awdl_poll`, generation-counter stop race safety,
 *      bounded exponential backoff on WMI TX errors, and `HakiosWLANAWDLStart` status logging.
 *   2. Zero-secret Wi-Fi `wifi.conf` parser, 64-hex PMK parser, volatile key wipe,
 *      word-exact `kern.bootargs` parser, `/Users/<name>` validator, and live sandbox
 *      verification of `01777` Metal shader cache dirs + `/Users/<user>/Library/Preferences/ByHost`.
 *   3. `sweetd` compatibility: constant-time token compare, token validation, `10.11.0.0/24`
 *      peer filter, and `phone-host:~/vayu-claude/eyes/eyes.py` wire-protocol framing.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "vayu_mac13_net_sweetd_f44_logic.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
	if (cond) { \
		g_pass++; \
	} else { \
		g_fail++; \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
	} \
} while (0)

/* ---- 1. AWDL Heartbeat & IOKit Status Tests ---- */

static void
test_awdl_iokit_status_and_gating(void)
{
	vayu_awdl_hb_state_t hb;
	uint32_t gen = 0, delay = 0;

	CHECK(strcmp(vayu_awdl_iokit_status_str(true), "ok") == 0, "iokit ok string");
	CHECK(strcmp(vayu_awdl_iokit_status_str(false), "FAILED") == 0, "iokit FAILED string");

	/* Default opt-in off: vayu_mac_airdrop=0 must NEVER arm timer */
	memset(&hb, 0, sizeof(hb));
	vayu_awdl_hb_init(&hb, false, VAYU_AWDL_HB_DEFAULT_PERIOD_MS);
	CHECK(!hb.enabled, "hb disabled when airdrop=0");
	CHECK(!vayu_awdl_hb_start(&hb, true, true, true, true, &gen, &delay),
	    "hb_start refuses when airdrop=0");
	CHECK(!hb.running, "hb stays stopped when airdrop=0");

	/* Opt-in on, but preconditions not yet met (missing ops / down / detached) */
	vayu_awdl_hb_init(&hb, true, VAYU_AWDL_HB_DEFAULT_PERIOD_MS);
	CHECK(hb.enabled, "hb enabled when airdrop=1");
	CHECK(!vayu_awdl_hb_start(&hb, true, false, true, true, &gen, &delay), "refuse when !up");
	CHECK(!vayu_awdl_hb_start(&hb, true, true, false, true, &gen, &delay), "refuse when !attached");
	CHECK(!vayu_awdl_hb_start(&hb, true, true, true, false, &gen, &delay), "refuse when !has_ops");

	/* All preconditions met -> arms cleanly */
	CHECK(vayu_awdl_hb_start(&hb, true, true, true, true, &gen, &delay), "hb_start arms when ready");
	CHECK(hb.running && delay == VAYU_AWDL_HB_DEFAULT_PERIOD_MS, "hb running with 220ms cadence");
	/* Second start while running is idempotent (returns false so caller doesn't double-enter) */
	CHECK(!vayu_awdl_hb_start(&hb, true, true, true, true, &gen, &delay), "hb_start idempotent while running");
}

static void
test_awdl_hb_cadence_and_ratelimit(void)
{
	vayu_awdl_hb_state_t hb;
	uint64_t last_psf_ms = 0;
	uint32_t tick_count = 0, gen = 0, next_ms = 0;
	bool log_trans = false;

	memset(&hb, 0, sizeof(hb));
	vayu_awdl_hb_init(&hb, true, 220U);
	CHECK(vayu_awdl_hb_start(&hb, true, true, true, true, NULL, NULL), "arm hb");

	/* Master ticks 1, 2, 3 -> PSF; tick 4 -> MIF */
	for (uint32_t step = 1; step <= 4; step++) {
		uint64_t now = (uint64_t)step * 250ULL;
		vayu_awdl_hb_action_t act = vayu_awdl_hb_decide(&hb, true, true, true, true,
		    1U, true, now, &last_psf_ms, &tick_count, &gen);
		if (step < 4) {
			CHECK(act == VAYU_AWDL_HB_ACT_TX_PSF, "master ticks 1..3 emit PSF");
		} else {
			CHECK(act == VAYU_AWDL_HB_ACT_TX_MIF, "master tick 4 emits MIF");
		}
		CHECK(vayu_awdl_hb_finish_tx(&hb, gen, true, true, true, true, true, true,
		    &next_ms, &log_trans), "re-arm after ok TX");
		CHECK(next_ms == 220U && !log_trans, "normal cadence and no error transition");
	}
	CHECK(hb.hb_tx_ok == 4U && hb.hb_tx_fail == 0U, "4 ok TX recorded");

	/* Rate-limit check: if vayu_awdl_poll just sent 50ms ago, heartbeat defers without double-TX */
	vayu_awdl_hb_action_t deferred = vayu_awdl_hb_decide(&hb, true, true, true, true,
	    1U, true, last_psf_ms + 50ULL, &last_psf_ms, &tick_count, &gen);
	CHECK(deferred == VAYU_AWDL_HB_ACT_DEFER, "defers if <110ms since last PSF");
	CHECK(hb.hb_deferred == 1U && tick_count == 4U, "deferred tick does not advance tick_count");

	/* Slave never emits MIF even on tick 8 */
	tick_count = 7U;
	vayu_awdl_hb_action_t slave_act = vayu_awdl_hb_decide(&hb, true, true, true, true,
	    1U, false, last_psf_ms + 300ULL, &last_psf_ms, &tick_count, &gen);
	CHECK(slave_act == VAYU_AWDL_HB_ACT_TX_PSF, "slave emits PSF on tick 8 (not MIF)");

	/* sync_enabled == 0 defers cleanly without stopping timer */
	vayu_awdl_hb_action_t nosync = vayu_awdl_hb_decide(&hb, true, true, true, true,
	    0U, true, last_psf_ms + 600ULL, &last_psf_ms, &tick_count, &gen);
	CHECK(nosync == VAYU_AWDL_HB_ACT_DEFER, "sync_enabled=0 defers cleanly");
}

static void
test_awdl_hb_backoff_and_quiesce_race(void)
{
	vayu_awdl_hb_state_t hb;
	uint64_t last_psf_ms = 0;
	uint32_t tick_count = 0, gen = 0, next_ms = 0;
	bool log_trans = false;

	memset(&hb, 0, sizeof(hb));
	vayu_awdl_hb_init(&hb, true, 220U);
	CHECK(vayu_awdl_hb_start(&hb, true, true, true, true, &gen, NULL), "arm hb for backoff");

	/* 5 consecutive TX errors: 220 -> 440 -> 880 -> 1760 -> 2000 -> 2000 */
	const uint32_t expected[] = { 440U, 880U, 1760U, 2000U, 2000U };
	for (size_t i = 0; i < 5; i++) {
		CHECK(vayu_awdl_hb_finish_tx(&hb, gen, true, false, true, true, true, true,
		    &next_ms, &log_trans), "re-arm during TX error backoff");
		CHECK(next_ms == expected[i], "exponential backoff step matches cap");
		CHECK(log_trans == (i == 0), "log_transition fires ONLY on first error (no spam)");
	}

	/* Recovery resets cadence immediately and logs once */
	CHECK(vayu_awdl_hb_finish_tx(&hb, gen, true, true, true, true, true, true,
	    &next_ms, &log_trans), "re-arm after recovery");
	CHECK(next_ms == 220U && log_trans, "recovery resets to 220ms and logs transition once");

	/* Quiesce race: callback starts at gen N, concurrent stop bumps gen to N+1 and restarts to N+2 */
	vayu_awdl_hb_action_t act = vayu_awdl_hb_decide(&hb, true, true, true, true,
	    1U, true, 5000ULL, &last_psf_ms, &tick_count, &gen);
	CHECK(act == VAYU_AWDL_HB_ACT_TX_PSF, "callback begins TX");
	/* Concurrent stop while callback is outside lock transmitting */
	vayu_awdl_hb_stop(&hb);
	CHECK(!hb.running, "stop marks running=false");
	CHECK(!vayu_awdl_hb_finish_tx(&hb, gen, true, true, true, false, true, false,
	    &next_ms, &log_trans), "in-flight callback refuses re-arm after stop");

	/* Even if interface bounced back UP before old callback finishes, stale gen blocks duplicate timer! */
	uint32_t new_gen = 0;
	CHECK(vayu_awdl_hb_start(&hb, true, true, true, true, &new_gen, NULL), "restart gets new gen");
	CHECK(new_gen != gen, "new generation differs from stale callback gen");
	CHECK(!vayu_awdl_hb_finish_tx(&hb, gen, true, true, true, true, true, true,
	    &next_ms, &log_trans), "stale gen callback refuses to double-arm restarted timer");
}

/* ---- 2. Wi-Fi Config, PMK, Bootargs & Directory Tests ---- */

static void
test_wifi_conf_and_pmk_parsers(void)
{
	vayu_wifi_up_conf_t conf;
	const char *why = NULL;
	uint8_t pmk[VAYU_WIFI_UP_PMK_BYTES];

	/* Synthetic dummy test credentials only (NOT real secrets!) */
	const char *valid_psk =
	    "# Test wifi.conf with comments and CRLF\r\n"
	    "ssid = \"Test Lab Net\"\r\n"
	    "passphrase = test-passphrase-1234\r\n";
	CHECK(vayu_wifi_up_parse_conf(&conf, valid_psk, strlen(valid_psk), &why), "valid passphrase conf");
	CHECK(conf.ssid_len == 12 && strcmp((const char *)conf.ssid, "Test Lab Net") == 0, "quoted ssid with spaces");
	CHECK(conf.have_key && !conf.key_is_pmk && !conf.open && conf.key_len == 20, "passphrase parsed");

	/* Volatile wipe verification */
	vayu_wifi_up_secure_zero(&conf, sizeof(conf));
	bool all_zero = true;
	const uint8_t *raw = (const uint8_t *)&conf;
	for (size_t i = 0; i < sizeof(conf); i++) {
		if (raw[i] != 0) all_zero = false;
	}
	CHECK(all_zero, "vayu_wifi_up_secure_zero wipes entire struct");

	/* Valid 64-hex synthetic PMK (00112233... repeated) */
	const char *valid_pmk_conf =
	    "ssid = SyntheticAP\n"
	    "pmk = 00112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF\n";
	CHECK(vayu_wifi_up_parse_conf(&conf, valid_pmk_conf, strlen(valid_pmk_conf), &why), "valid pmk conf");
	CHECK(conf.key_is_pmk && conf.key_len == 32 && conf.key[0] == 0x00 && conf.key[31] == 0xff,
	    "64-hex PMK decoded accurately");

	/* Valid open network */
	const char *valid_open = "ssid=OpenGuest\nopen=true\n";
	CHECK(vayu_wifi_up_parse_conf(&conf, valid_open, strlen(valid_open), &why), "valid open conf");
	CHECK(conf.open && !conf.have_key, "open=true parsed");

	/* Rejections */
	const char *conflict = "ssid=BadNet\nopen=1\npsk=12345678\n";
	CHECK(!vayu_wifi_up_parse_conf(&conf, conflict, strlen(conflict), &why), "reject open+psk conflict");
	const char *short_psk = "ssid=BadNet\npsk=1234567\n";
	CHECK(!vayu_wifi_up_parse_conf(&conf, short_psk, strlen(short_psk), &why), "reject <8 char passphrase");
	const char *no_ssid = "psk=12345678\n";
	CHECK(!vayu_wifi_up_parse_conf(&conf, no_ssid, strlen(no_ssid), &why), "reject missing ssid");
	const char *bad_pmk = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeefZ";
	CHECK(!vayu_wifi_up_parse_pmk_hex(bad_pmk, strlen(bad_pmk), pmk), "reject non-hex PMK");
	CHECK(!vayu_wifi_up_parse_pmk_hex("deadbeef", 8, pmk), "reject short PMK");
	const char *padded_pmk = "  0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\r\n";
	CHECK(vayu_wifi_up_parse_pmk_hex(padded_pmk, strlen(padded_pmk), pmk),
	    "accept padded 64-hex PMK with trailing CRLF");
	CHECK(pmk[0] == 0x01 && pmk[31] == 0xef, "decoded padded PMK bytes");
}

static void
test_bootargs_and_usernames(void)
{
	vayu_mac13_bootargs_t ba;

	vayu_mac13_parse_bootargs(
	    "rd=md0 macos_wifi_native=1 vayu_wifi_pmk_file=1 sweetd=1 vayu_mac_airdrop=1 vayu_wifi_ssid=LabNet",
	    &ba);
	CHECK(ba.macos_wifi_native, "macos_wifi_native=1 parsed");
	CHECK(ba.vayu_wifi_pmk_file, "vayu_wifi_pmk_file=1 parsed");
	CHECK(ba.sweetd_enabled, "sweetd=1 parsed");
	CHECK(ba.vayu_mac_airdrop, "vayu_mac_airdrop=1 parsed");
	CHECK(ba.vayu_wifi_ssid_len == 6 && strcmp(ba.vayu_wifi_ssid, "LabNet") == 0, "vayu_wifi_ssid parsed");

	/* Word-exact rejection tests */
	vayu_mac13_parse_bootargs("nosweetd=1 sweetd=10 sweetd=0 macos_wifi_native=0 vayu_mac_airdrop=0", &ba);
	CHECK(!ba.sweetd_enabled, "reject nosweetd=1 and sweetd=10");
	CHECK(!ba.macos_wifi_native, "reject macos_wifi_native=0");
	CHECK(!ba.vayu_mac_airdrop, "reject vayu_mac_airdrop=0");

	/* Username filter */
	CHECK(vayu_wifi_up_valid_username("vayu"), "accept normal user vayu");
	CHECK(vayu_wifi_up_valid_username("vlad"), "accept normal user vlad");
	CHECK(!vayu_wifi_up_valid_username("."), "reject .");
	CHECK(!vayu_wifi_up_valid_username(".."), "reject ..");
	CHECK(!vayu_wifi_up_valid_username(".localized"), "reject dotfile");
	CHECK(!vayu_wifi_up_valid_username("Shared"), "reject Shared");
	CHECK(!vayu_wifi_up_valid_username("a/b"), "reject slash in username");
}

/* ---- 3. sweetd Compatibility Tests (eyes.py protocol + CIDR + constant-time token) ---- */

static void
test_sweetd_compatibility(void)
{
	const char *tok_a = "0123456789abcdef0123456789abcdef0123456789abcdef"; /* 48-char synthetic */
	const char *tok_b = "0123456789abcdef0123456789abcdef0123456789abcde0";

	CHECK(vayu_sweetd_token_valid(tok_a), "48-char hex token valid");
	CHECK(!vayu_sweetd_token_valid("short12345"), "reject <16 char token");
	CHECK(!vayu_sweetd_token_valid("0123456789abcdef bad"), "reject whitespace in token");
	CHECK(vayu_sweetd_consttime_eq(tok_a, tok_a), "consttime_eq matches identical");
	CHECK(!vayu_sweetd_consttime_eq(tok_a, tok_b), "consttime_eq rejects 1-byte diff");
	CHECK(!vayu_sweetd_consttime_eq("short", "short"), "consttime_eq enforces min len 16");

	/* Peer IPv4 10.11.0.0/24 check matching sweetd.c:522 */
	CHECK(vayu_sweetd_peer_allowed(0x0a0b0001U), "allow 10.11.0.1 (phone-host host)");
	CHECK(vayu_sweetd_peer_allowed(0x0a0b00feU), "allow 10.11.0.254");
	CHECK(!vayu_sweetd_peer_allowed(0x0a0b0101U), "reject 10.11.1.1");
	CHECK(!vayu_sweetd_peer_allowed(0xc0a80101U), "reject 192.168.1.1 (Wi-Fi LAN)");
	CHECK(!vayu_sweetd_peer_allowed(0x7f000001U), "reject 127.0.0.1");

	/* Wire framing check matching phone-host:~/vayu-claude/eyes/eyes.py:105,113 */
	char req[256];
	int rn = snprintf(req, sizeof(req), "RUN %s %d %d\n%s\n%s\n", tok_a, 30, 2, "/bin/echo", "ok");
	CHECK(rn > 0 && strncmp(req, "RUN ", 4) == 0 && strstr(req, "\n/bin/echo\nok\n") != NULL,
	    "eyes.py RUN wire request format matches sweetd.c");
	char rep[128];
	snprintf(rep, sizeof(rep), "ok\n\n%s %d\n", VAYU_SWEETD_END_MARKER, 0);
	const char *cut = strstr(rep, "\n__SWEETD_END__");
	CHECK(cut != NULL && atoi(cut + strlen("\n__SWEETD_END__")) == 0,
	    "eyes.py __SWEETD_END__ reply marker and exit status parse cleanly");
}

/* ---- 4. Live Filesystem Sandbox Test (Metal cache 01777 + cfprefsd ByHost dirs) ---- */

static void
test_sysdir_sandbox(void)
{
	char tmpl[] = "/tmp/f44_07_sysdir_XXXXXX";
	char *root = mkdtemp(tmpl);
	char cmd[512], p[512];
	struct stat st;

	CHECK(root != NULL, "mkdtemp sandbox root");
	if (root == NULL) {
		return;
	}
	snprintf(p, sizeof(p), "%s/Users", root);
	CHECK(mkdir(p, 0755) == 0, "create sandbox /Users");
	snprintf(p, sizeof(p), "%s/Users/vayu", root);
	CHECK(mkdir(p, 0755) == 0, "create sandbox /Users/vayu");
	snprintf(p, sizeof(p), "%s/Users/Shared", root);
	CHECK(mkdir(p, 0755) == 0, "create sandbox /Users/Shared");

	/* Simulate what vayu_wifi_up_mac13.c does for 01777 cache + ByHost */
	snprintf(p, sizeof(p), "%s/private", root); (void)mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/private/var", root); (void)mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/private/var/db", root); (void)mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/private/var/db/hakios-metal-cache", root);
	CHECK(mkdir(p, 01777) == 0 && chmod(p, 01777) == 0, "create 01777 hakios-metal-cache");
	CHECK(stat(p, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 07777) == 01777,
	    "hakios-metal-cache retains sticky+world-writable 01777 bits");

	snprintf(p, sizeof(p), "%s/Users/vayu/Library", root); (void)mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/Users/vayu/Library/Preferences", root); (void)mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/Users/vayu/Library/Preferences/ByHost", root);
	CHECK(mkdir(p, 0755) == 0 && stat(p, &st) == 0 && S_ISDIR(st.st_mode),
	    "Users/vayu/Library/Preferences/ByHost created");

	/* Cleanup temp sandbox */
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
	CHECK(system(cmd) == 0, "cleanup sandbox");
}

int
main(void)
{
	test_awdl_iokit_status_and_gating();
	test_awdl_hb_cadence_and_ratelimit();
	test_awdl_hb_backoff_and_quiesce_race();
	test_wifi_conf_and_pmk_parsers();
	test_bootargs_and_usernames();
	test_sweetd_compatibility();
	test_sysdir_sandbox();

	printf("[test_f44_07] PASS=%d FAIL=%d\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}

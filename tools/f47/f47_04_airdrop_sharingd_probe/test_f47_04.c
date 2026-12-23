/*
 * test_f47_04.c -- Host C11 unit tests for Track F47-04:
 *   1. vayu_airdrop_f47_plist_logic.h (pure freestanding XML plist conflict resolver)
 *   2. vayu_airdrop_probe.c pure portable helpers (CLI parsing, KAME IPv6 scope
 *      stripping, DiscoverableMode privacy allowlist, label/flags formatting)
 *
 * Designed to pass cleanly under BOTH GCC and Clang with:
 *   -std=c11 -Wall -Wextra -Werror -pedantic -O2 -fsanitize=address,undefined
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_airdrop_f47_plist_logic.h"

#define VAYU_PROBE_HOST_TEST 1
#include "vayu_airdrop_probe.c"

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [line %d]: %s\n", __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

/* Stock-like com.apple.sharingd.plist (f38 state: has nearby-idswake, missing 3 F47 idswakes) */
static const char k_sharingd_f38[] =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
"<plist version=\"1.0\">\n"
"<dict>\n"
"\t<key>EnablePressuredExit</key>\n"
"\t<false/>\n"
"\t<key>EnableTransactions</key>\n"
"\t<true/>\n"
"\t<key>Label</key>\n"
"\t<string>com.apple.sharingd</string>\n"
"\t<!-- comment mentioning <key>MachServices</key> must be ignored -->\n"
"\t<key>MachServices</key>\n"
"\t<dict>\n"
"\t\t<key>com.apple.SharingServices</key>\n"
"\t\t<true/>\n"
"\t\t<key>com.apple.private.alloy.continuity.auth-idswake</key>\n"
"\t\t<true/>\n"
"\t\t<key>com.apple.private.alloy.nearby-idswake</key>\n"
"\t\t<true/>\n"
"\t\t<key>com.apple.sharingd</key>\n"
"\t\t<true/>\n"
"\t</dict>\n"
"\t<key>Program</key>\n"
"\t<string>/usr/libexec/sharingd</string>\n"
"</dict>\n"
"</plist>\n";

/* Stock-like com.apple.rapportd.plist (claims nearby-idswake + a nested dict value test) */
static const char k_rapportd_stock[] =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<plist version=\"1.0\">\n"
"<dict>\n"
"\t<key>EnablePressuredExit</key>\n"
"\t<true/>\n"
"\t<key>Label</key>\n"
"\t<string>com.apple.rapportd</string>\n"
"\t<key>MachServices</key>\n"
"\t<dict>\n"
"\t\t<key>com.apple.CompanionLink</key>\n"
"\t\t<true/>\n"
"\t\t<key>com.apple.private.alloy.nearby-idswake</key>\n"
"\t\t<true/>\n"
"\t\t<key>com.apple.private.alloy.continuity.tethering-idswake</key>\n"
"\t\t<dict>\n"
"\t\t\t<key>ResetAtClose</key>\n"
"\t\t\t<true/>\n"
"\t\t</dict>\n"
"\t\t<key>com.apple.rapport</key>\n"
"\t\t<true/>\n"
"\t</dict>\n"
"\t<key>Program</key>\n"
"\t<string>/usr/libexec/rapportd</string>\n"
"</dict>\n"
"</plist>\n";

/* Stock-like com.apple.mDNSResponder.plist (KeepAlive stripped by mkjobs.py, EnableTransactions present) */
static const char k_mdns_mkjobs[] =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<plist version=\"1.0\">\n"
"<dict>\n"
"\t<key>EnablePressuredExit</key>\n"
"\t<true/>\n"
"\t<key>EnableTransactions</key>\n"
"\t<true/>\n"
"\t<key>Label</key>\n"
"\t<string>com.apple.mDNSResponder.reloaded</string>\n"
"\t<key>MachServices</key>\n"
"\t<dict>\n"
"\t\t<key>com.apple.dnssd.service</key>\n"
"\t\t<true/>\n"
"\t</dict>\n"
"\t<key>Sockets</key>\n"
"\t<dict>\n"
"\t\t<key>Listeners</key>\n"
"\t\t<dict>\n"
"\t\t\t<key>EnableTransactions</key>\n"
"\t\t\t<true/>\n"
"\t\t\t<key>SockPathName</key>\n"
"\t\t\t<string>/var/run/mDNSResponder</string>\n"
"\t\t</dict>\n"
"\t</dict>\n"
"</dict>\n"
"</plist>\n";

/* Minimal plist with self-closing <dict/> MachServices */
static const char k_sharingd_empty_ms[] =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<plist version=\"1.0\">\n"
"<dict>\n"
"\t<key>Label</key>\n"
"\t<string>com.apple.sharingd</string>\n"
"\t<key>MachServices</key>\n"
"\t<dict/>\n"
"</dict>\n"
"</plist>\n";

/* Minimal plist with NO MachServices key at all */
static const char k_sharingd_no_ms[] =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<plist version=\"1.0\">\n"
"<dict>\n"
"\t<key>Label</key>\n"
"\t<string>com.apple.sharingd</string>\n"
"</dict>\n"
"</plist>\n";

static void
test_sharingd_and_rapportd_conflict_resolution(void)
{
	char sh_out[8192], sh_out2[8192], rp_out[8192], rp_out2[8192], scratch[8192];
	struct vayu_f47_resolve_stats st;
	struct vayu_f47_pair_audit au;
	char label[64];

	/* Label extraction */
	CHECK(vayu_f47_plist_get_label(k_sharingd_f38, strlen(k_sharingd_f38), label, sizeof(label)),
	    "get_label sharingd succeeds");
	CHECK(strcmp(label, "com.apple.sharingd") == 0, "label equals com.apple.sharingd");

	/* Pre-fix pair audit MUST report 3 missing on sharingd and 2 conflicts on rapportd */
	CHECK(!vayu_f47_plist_audit_pair(k_sharingd_f38, strlen(k_sharingd_f38),
	    k_rapportd_stock, strlen(k_rapportd_stock), &au), "pre-fix pair audit not clean");
	CHECK(au.sharingd_owned == 1U, "pre-fix sharingd owns 1/4 idswake");
	CHECK(au.sharingd_missing == 3U, "pre-fix sharingd missing 3/4 idswake");
	CHECK(au.rapportd_conflicts == 2U, "pre-fix rapportd has 2 conflicts");

	/* Pass 1: sanitize sharingd -> adds exact 3 missing idswakes */
	size_t sh_len = vayu_f47_plist_sanitize_airdrop_daemon(
	    k_sharingd_f38, strlen(k_sharingd_f38), sh_out, sizeof(sh_out),
	    scratch, sizeof(scratch), &st);
	CHECK(sh_len > 0U, "sharingd pass1 succeeded");
	CHECK(st.changed && !st.error && !st.rejected_binary, "sharingd pass1 changed cleanly");
	CHECK(st.added == 3U && st.removed == 0U, "sharingd pass1 added exactly 3 idswake services");
	CHECK(vayu_f47_plist_has_mach_service(sh_out, sh_len, "com.apple.private.alloy.nearby-idswake"),
	    "sharingd owns nearby-idswake");
	CHECK(vayu_f47_plist_has_mach_service(sh_out, sh_len, "com.apple.private.alloy.continuity.encryption-idswake"),
	    "sharingd owns continuity.encryption-idswake");
	CHECK(vayu_f47_plist_has_mach_service(sh_out, sh_len, "com.apple.private.alloy.continuity.tethering-idswake"),
	    "sharingd owns continuity.tethering-idswake");
	CHECK(vayu_f47_plist_has_mach_service(sh_out, sh_len, "com.apple.private.alloy.sharing.paireddevice-idswake"),
	    "sharingd owns sharing.paireddevice-idswake");
	CHECK(vayu_f47_plist_has_mach_service(sh_out, sh_len, "com.apple.SharingServices"),
	    "sharingd preserves existing SharingServices");

	/* Pass 2: sharingd strict idempotency */
	size_t sh_len2 = vayu_f47_plist_sanitize_airdrop_daemon(
	    sh_out, sh_len, sh_out2, sizeof(sh_out2), scratch, sizeof(scratch), &st);
	CHECK(sh_len2 == sh_len && !st.changed && st.added == 0U && st.removed == 0U,
	    "sharingd pass2 is strictly idempotent");
	CHECK(memcmp(sh_out, sh_out2, sh_len) == 0, "sharingd pass2 byte-identical");

	/* Pass 1: sanitize rapportd -> strips both conflicting idswake entries (bool + nested dict) */
	size_t rp_len = vayu_f47_plist_sanitize_airdrop_daemon(
	    k_rapportd_stock, strlen(k_rapportd_stock), rp_out, sizeof(rp_out),
	    scratch, sizeof(scratch), &st);
	CHECK(rp_len > 0U && st.changed && st.added == 0U && st.removed == 2U,
	    "rapportd pass1 removed 2 conflicting idswakes");
	CHECK(!vayu_f47_plist_has_mach_service(rp_out, rp_len, "com.apple.private.alloy.nearby-idswake"),
	    "rapportd no longer owns nearby-idswake");
	CHECK(!vayu_f47_plist_has_mach_service(rp_out, rp_len, "com.apple.private.alloy.continuity.tethering-idswake"),
	    "rapportd no longer owns nested-dict tethering-idswake");
	CHECK(vayu_f47_plist_has_mach_service(rp_out, rp_len, "com.apple.CompanionLink"),
	    "rapportd preserves CompanionLink");
	CHECK(vayu_f47_plist_has_mach_service(rp_out, rp_len, "com.apple.rapport"),
	    "rapportd preserves rapport");
	CHECK(strstr(rp_out, "ResetAtClose") == NULL, "nested dict body cleanly removed");

	/* Pass 2: rapportd strict idempotency */
	size_t rp_len2 = vayu_f47_plist_sanitize_airdrop_daemon(
	    rp_out, rp_len, rp_out2, sizeof(rp_out2), scratch, sizeof(scratch), &st);
	CHECK(rp_len2 == rp_len && !st.changed && st.removed == 0U,
	    "rapportd pass2 is strictly idempotent");
	CHECK(memcmp(rp_out, rp_out2, rp_len) == 0, "rapportd pass2 byte-identical");

	/* Post-fix pair audit MUST pass 4/4 owned, 0 missing, 0 conflicts */
	CHECK(vayu_f47_plist_audit_pair(sh_out, sh_len, rp_out, rp_len, &au),
	    "post-fix pair audit is CLEAN");
	CHECK(au.sharingd_owned == 4U && au.sharingd_missing == 0U && au.rapportd_conflicts == 0U,
	    "post-fix audit counters exact (4/0/0)");
}

static void
test_edge_cases_and_mdns(void)
{
	char out[8192], out2[8192], scratch[8192];
	struct vayu_f47_resolve_stats st;

	/* 1. Self-closing <dict/> MachServices expansion */
	size_t n1 = vayu_f47_plist_sanitize_airdrop_daemon(
	    k_sharingd_empty_ms, strlen(k_sharingd_empty_ms), out, sizeof(out),
	    scratch, sizeof(scratch), &st);
	CHECK(n1 > 0U && st.added == 4U && st.changed, "self-closing <dict/> expands to 4 idswakes");
	CHECK(vayu_f47_plist_has_mach_service(out, n1, "com.apple.private.alloy.sharing.paireddevice-idswake"),
	    "expanded self-closing dict contains paireddevice-idswake");

	/* 2. Missing MachServices creation */
	size_t n2 = vayu_f47_plist_sanitize_airdrop_daemon(
	    k_sharingd_no_ms, strlen(k_sharingd_no_ms), out, sizeof(out),
	    scratch, sizeof(scratch), &st);
	CHECK(n2 > 0U && st.added == 4U && st.changed, "missing MachServices created with all 4 idswakes");
	CHECK(vayu_f47_plist_has_mach_service(out, n2, "com.apple.private.alloy.continuity.encryption-idswake"),
	    "created MachServices contains continuity.encryption-idswake");

	/* 3. Binary plist rejection */
	static const char bplist_fake[32] = "bplist00\x00\x01\x02\x03<dict></dict>";
	size_t nb = vayu_f47_plist_sanitize_airdrop_daemon(
	    bplist_fake, sizeof(bplist_fake), out, sizeof(out),
	    scratch, sizeof(scratch), &st);
	CHECK(nb == 0U && st.rejected_binary, "bplist00 cleanly rejected");

	/* 4. Buffer overflow / small cap safety */
	char tiny[32];
	size_t nt = vayu_f47_plist_sanitize_airdrop_daemon(
	    k_sharingd_f38, strlen(k_sharingd_f38), tiny, sizeof(tiny),
	    scratch, sizeof(scratch), &st);
	CHECK(nt == 0U && st.error, "tiny output buffer rejected without overflow");

	/* 5. Truncated / malformed XML rejection */
	static const char bad_xml[] = "<plist><dict><key>Label</key><string>com.apple.sharingd";
	size_t nm = vayu_f47_plist_sanitize_airdrop_daemon(
	    bad_xml, strlen(bad_xml), out, sizeof(out), scratch, sizeof(scratch), &st);
	CHECK(nm == 0U && st.error, "truncated XML rejected safely");

	/* 6. Unclosed comment rejection */
	static const char bad_cmt[] = "<plist><dict><!-- unclosed <key>Label</key></dict></plist>";
	size_t nc = vayu_f47_plist_sanitize_airdrop_daemon(
	    bad_cmt, strlen(bad_cmt), out, sizeof(out), scratch, sizeof(scratch), &st);
	CHECK(nc == 0U && st.error, "unclosed XML comment rejected safely");

	/* 7. mDNSResponder sanitization preserves nested dict key with same name */
	size_t m1 = vayu_f47_plist_sanitize_mdns(
	    k_mdns_mkjobs, strlen(k_mdns_mkjobs), out, sizeof(out),
	    scratch, sizeof(scratch), &st);
	CHECK(m1 > 0U && st.changed && st.added == 3U && st.removed == 1U,
	    "mDNSResponder pass1 sets 3 root keys and removes root EnableTransactions");
	CHECK(strstr(out, "<key>KeepAlive</key>\n\t<true/>") != NULL, "KeepAlive=<true/> inserted");
	CHECK(strstr(out, "<key>EnablePressuredExit</key>\n\t<false/>") != NULL, "EnablePressuredExit=<false/> set");
	CHECK(strstr(out, "<key>ThrottleInterval</key>\n\t<integer>2</integer>") != NULL, "ThrottleInterval=2 inserted");
	/* Nested EnableTransactions inside Sockets/Listeners must NOT be touched! */
	CHECK(strstr(out, "\t\t\t<key>EnableTransactions</key>") != NULL,
	    "nested EnableTransactions inside Sockets preserved");

	/* mDNSResponder pass 2 strict idempotency */
	size_t m2 = vayu_f47_plist_sanitize_mdns(
	    out, m1, out2, sizeof(out2), scratch, sizeof(scratch), &st);
	CHECK(m2 == m1 && !st.changed && memcmp(out, out2, m1) == 0,
	    "mDNSResponder pass2 strictly idempotent");
}

static void
test_probe_portable_helpers(void)
{
	struct vayu_probe_opts opts;

	/* Default args */
	char *argv0[] = { "vayu_airdrop_probe" };
	CHECK(vayu_probe_parse_args(1, argv0, &opts) == 0, "default args parse ok");
	CHECK(opts.timeout_sec == 10 && !opts.set_everyone && !opts.include_companion && !opts.include_airplay,
	    "default opts: timeout=10 read-only");

	/* Full opt-in flags */
	char *argv1[] = { "vayu_airdrop_probe", "--timeout", "25", "--all", "--set-everyone", "--iface", "awdl0" };
	CHECK(vayu_probe_parse_args(7, argv1, &opts) == 0, "full args parse ok");
	CHECK(opts.timeout_sec == 25 && opts.include_companion && opts.include_airplay &&
	      opts.set_everyone && strcmp(opts.iface_filter, "awdl0") == 0,
	    "full opts parsed accurately");

	/* --timeout=N form */
	char *argv2[] = { "vayu_airdrop_probe", "--timeout=5", "--no-browse" };
	CHECK(vayu_probe_parse_args(3, argv2, &opts) == 0 && opts.timeout_sec == 5 && opts.no_browse,
	    "--timeout=5 --no-browse ok");

	/* Invalid timeout bounds & unknown flags */
	char *argv_bad1[] = { "vayu_airdrop_probe", "--timeout", "0" };
	CHECK(vayu_probe_parse_args(3, argv_bad1, &opts) == -1, "timeout=0 rejected");
	char *argv_bad2[] = { "vayu_airdrop_probe", "--timeout", "999" };
	CHECK(vayu_probe_parse_args(3, argv_bad2, &opts) == -1, "timeout=999 rejected");
	char *argv_bad3[] = { "vayu_airdrop_probe", "--bogus" };
	CHECK(vayu_probe_parse_args(2, argv_bad3, &opts) == -1, "unknown flag rejected");

	/* DiscoverableMode privacy allowlist */
	CHECK(strcmp(vayu_probe_sanitize_discoverable_mode(NULL), "<unset>") == 0, "NULL mode -> <unset>");
	CHECK(strcmp(vayu_probe_sanitize_discoverable_mode(""), "<unset>") == 0, "empty mode -> <unset>");
	CHECK(strcmp(vayu_probe_sanitize_discoverable_mode("Everyone"), "Everyone") == 0, "Everyone allowed");
	CHECK(strcmp(vayu_probe_sanitize_discoverable_mode("Contacts Only"), "Contacts Only") == 0, "Contacts Only allowed");
	CHECK(strcmp(vayu_probe_sanitize_discoverable_mode("Off"), "Off") == 0, "Off allowed");
	CHECK(strcmp(vayu_probe_sanitize_discoverable_mode("secret@apple.com"), "<other-redacted>") == 0,
	    "unexpected string strictly redacted");

	/* KAME embedded scope ID clearing */
	uint8_t ll[16] = { 0xfe, 0x80, 0x00, 0x09, 0, 0, 0, 0, 0x12, 0x34, 0, 0, 0, 0, 0, 0x01 };
	vayu_probe_clear_kame_scope(ll);
	CHECK(ll[0] == 0xfe && ll[1] == 0x80 && ll[2] == 0x00 && ll[3] == 0x00 && ll[8] == 0x12 && ll[15] == 0x01,
	    "fe80 KAME scope bytes [2..3] cleared");

	uint8_t glob[16] = { 0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01 };
	vayu_probe_clear_kame_scope(glob);
	CHECK(glob[2] == 0x0d && glob[3] == 0xb8, "global IPv6 bytes [2..3] untouched");

	/* Label control-char sanitization */
	char sbuf[32];
	vayu_probe_sanitize_label("a1b2c3\n\x01ok", sbuf, sizeof(sbuf));
	CHECK(strcmp(sbuf, "a1b2c3??ok") == 0, "control chars sanitized to ?");

	/* Interface flags formatting */
	char fbuf[64];
	vayu_probe_format_ifflags(0x8843U, 0x1U, 0x40U, 0x2U, 0x8000U, 0x10U, fbuf, sizeof(fbuf));
	CHECK(strcmp(fbuf, "UP,RUNNING,BROADCAST,MULTICAST") == 0, "interface flags formatted cleanly");
}

int
main(void)
{
	test_sharingd_and_rapportd_conflict_resolution();
	test_edge_cases_and_mdns();
	test_probe_portable_helpers();
	printf("test_f47_04: %d checks, %d failures\n", g_checks, g_fails);
	return g_fails == 0 ? 0 : 1;
}

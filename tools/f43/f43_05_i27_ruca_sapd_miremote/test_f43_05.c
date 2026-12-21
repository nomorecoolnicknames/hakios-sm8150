/*
 * test_f43_05.c -- Host C11 ASan+UBSan verification suite for Round f43 (F43-05):
 *   1. Strict Russian-only MinCifry RUCA v2 allow/reject matrix (Mode 0, 1, 2 + policy gate)
 *   2. Seatbelt EPERM -> Mode 2 fail-strict invariant & global TrustStore forbid audit
 *   3. Exact token-boundary last-wins bootarg parser (vayu_ruca_scoped, sapd=2/0, vayu_sapd27, vayu_i27_f38)
 *   4. kern.exec_inject merge (veim_merge_ruca_only + vp43_plan_ruca_exec_inject):
 *        - preserves libprefs27, libwall27, libhakios-replay, libvayu-preboot
 *        - targets ONLY MobileSafari, SafariViewService, com.apple.WebKit.Networking,
 *          nsurlsessiond, Sileo, ruca_selftest
 *        - NEVER touches trustd, securityd, launchd, SpringBoard, backboardd
 *        - 2-pass idempotency, partial group completion, 4095 B exact-fit & 4096 B overflow guard
 *   5. Deterministic randomized stress fuzzing under ASan + UBSan
 *
 * Build & run:
 *   cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -I. -I/home/vlad/brawl2/f41-work/f41_09_airdrop_hotspot_nfc_ir \
 *      test_f43_05.c -o test_f43_05 && ./test_f43_05
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vayu_ruca_policy.h"
#include "vayu_exec_inject_merge.f43.h"
#include "vayu_preboot_f43_logic.h"

static unsigned g_pass = 0;
static unsigned g_fail = 0;

#define CHECK(cond, msg, ...) do {                                          \
    if (cond) {                                                             \
        g_pass++;                                                           \
    } else {                                                                \
        g_fail++;                                                           \
        fprintf(stderr, "FAIL [%s:%d]: " msg "\n", __FILE__, __LINE__,      \
                ##__VA_ARGS__);                                             \
    }                                                                       \
} while (0)

/* ------------------------------------------------------------------------- */
/* 1. RUCA Allow / Reject Matrix (Mode 0, 1, 2 + Full Policy Gate)           */
/* ------------------------------------------------------------------------- */
static void
test_ruca_matrix(void)
{
    char norm[256];

    /* Mode 2 (vayu_ruca_scoped=2): explicit Russian services ONLY */
    static const char *const mode2_allow[] = {
        "qr.nspk.ru",
        "nspk.ru",
        "sberbank.ru",
        "online.sberbank.ru",
        "sber.ru",
        "gosuslugi.ru",
        "esia.gosuslugi.ru",
        "gosuslugi.xn--p1ai",
        "nalog.ru",
        "lkfl2.nalog.ru",
        "mos.ru",
        "cbr.ru",
        "vtb.ru",
        "alfabank.ru",
        "tbank.ru",
        "tinkoff.ru",
        "gazprombank.ru",
        "mirpayonline.ru",
        "pochta.ru",
        "rzd.ru",
        "yandex.ru",
        "vk.ru",
        "mail.ru",
        "ozon.ru",
        "wildberries.ru",
        "QR.NSPK.RU.",
        "ONLINE.SBERBANK.RU"
    };
    for (size_t i = 0; i < sizeof(mode2_allow) / sizeof(mode2_allow[0]); i++) {
        bool ok = vayu_ruca_host_allowed(mode2_allow[i], VAYU_RUCA_MODE_STRICT_RU, norm, sizeof(norm));
        CHECK(ok, "Mode 2 MUST ALLOW '%s'", mode2_allow[i]);
        /* Mode 0 MUST reject even allowed Russian services */
        bool m0 = vayu_ruca_host_allowed(mode2_allow[i], VAYU_RUCA_MODE_OFF, norm, sizeof(norm));
        CHECK(!m0, "Mode 0 MUST REJECT '%s'", mode2_allow[i]);
    }

    /* Mode 2 MUST REJECT non-allowlisted .ru sites, global brands on .ru, foreign TLDs, IPs, attacks */
    static const char *const mode2_reject[] = {
        /* Global domains */
        "google.com",
        "apple.com",
        "icloud.com",
        "telegram.org",
        "github.com",
        "openai.com",
        "cloudflare.com",
        "wikipedia.org",
        /* Global brands on .ru (anti-MITM denylist) */
        "google.ru",
        "mail.google.ru",
        "apple.ru",
        "icloud.ru",
        "telegram.ru",
        "github.ru",
        "youtube.ru",
        "microsoft.ru",
        "amazon.ru",
        "cloudflare.ru",
        "openai.ru",
        "claude.ru",
        "paypal.ru",
        /* Arbitrary unallowlisted .ru domains (rejected in strict Mode 2!) */
        "random-blog.ru",
        "evil.ru",
        "example.ru",
        "fakesberbank.ru",
        "not-nspk.ru",
        "nspk-phish.ru",
        /* Suffix/smuggling attacks */
        "qr.nspk.ru.evil.com",
        "sberbank.ru.attacker.org",
        "gosuslugi.ru.com",
        /* IP literals & malformed DNS */
        "1.1.1.1",
        "192.168.1.1",
        "127.0.0.1",
        "::1",
        "2001:db8::1",
        "[::1]",
        "localhost",
        "",
        ".",
        ".ru",
        "..ru",
        "qr.nspk.ru..",
        "-sberbank.ru",
        "sberbank-.ru",
        "*.sberbank.ru",
        "sberbank.ru:443",
        "sberbank.ru/path",
        "user@sberbank.ru",
        "sberbank .ru",
        "qr..nspk.ru"
    };
    for (size_t i = 0; i < sizeof(mode2_reject) / sizeof(mode2_reject[0]); i++) {
        bool ok = vayu_ruca_host_allowed(mode2_reject[i], VAYU_RUCA_MODE_STRICT_RU, norm, sizeof(norm));
        CHECK(!ok, "Mode 2 MUST REJECT '%s'", mode2_reject[i]);
    }

    /* Mode 1 allows domestic RU TLDs but STILL blocks global-brand .ru denylist & foreign TLDs */
    CHECK(vayu_ruca_host_allowed("custom-domestic.ru", VAYU_RUCA_MODE_RU_TLD, norm, sizeof(norm)),
          "Mode 1 allows custom-domestic.ru");
    CHECK(vayu_ruca_host_allowed("portal.moscow", VAYU_RUCA_MODE_RU_TLD, norm, sizeof(norm)),
          "Mode 1 allows portal.moscow");
    CHECK(vayu_ruca_host_allowed("site.xn--p1ai", VAYU_RUCA_MODE_RU_TLD, norm, sizeof(norm)),
          "Mode 1 allows site.xn--p1ai");
    CHECK(vayu_ruca_validate_host_ex("google.ru", 9, VAYU_RUCA_MODE_RU_TLD, norm, sizeof(norm))
          == VAYU_RUCA_REJ_GLOBAL_BRAND_DENY, "Mode 1 denies google.ru");
    CHECK(vayu_ruca_validate_host_ex("apple.ru", 8, VAYU_RUCA_MODE_RU_TLD, norm, sizeof(norm))
          == VAYU_RUCA_REJ_GLOBAL_BRAND_DENY, "Mode 1 denies apple.ru");
    CHECK(vayu_ruca_validate_host_ex("telegram.ru", 11, VAYU_RUCA_MODE_RU_TLD, norm, sizeof(norm))
          == VAYU_RUCA_REJ_GLOBAL_BRAND_DENY, "Mode 1 denies telegram.ru");
    CHECK(vayu_ruca_validate_host_ex("google.com", 10, VAYU_RUCA_MODE_RU_TLD, norm, sizeof(norm))
          == VAYU_RUCA_REJ_NOT_RU_TLD, "Mode 1 denies google.com");

    /* Embedded NUL smuggling */
    const char nul_host[] = "sberbank.ru\0.google.com";
    CHECK(vayu_ruca_validate_host_ex(nul_host, sizeof(nul_host) - 1u, VAYU_RUCA_MODE_STRICT_RU, norm, sizeof(norm))
          == VAYU_RUCA_REJ_EMBEDDED_NUL, "Embedded NUL must be rejected");

    /* 64-byte label and >253-byte hostname rejection */
    char long_lbl[80];
    memset(long_lbl, 'a', 64);
    memcpy(long_lbl + 64, ".nspk.ru", 9);
    CHECK(vayu_ruca_validate_host_ex(long_lbl, 72, VAYU_RUCA_MODE_STRICT_RU, norm, sizeof(norm))
          == VAYU_RUCA_REJ_BAD_LABEL, "64-char DNS label must be rejected");

    char too_long[270];
    memset(too_long, 'a', 250);
    too_long[50] = '.';
    too_long[101] = '.';
    too_long[152] = '.';
    too_long[203] = '.';
    memcpy(too_long + 250, ".nspk.ru", 9);
    CHECK(vayu_ruca_validate_host_ex(too_long, 258, VAYU_RUCA_MODE_STRICT_RU, norm, sizeof(norm))
          == VAYU_RUCA_REJ_TOO_LONG, ">253-char hostname must be rejected");

    /* Full SecTrust fallback policy decision gate */
    struct vayu_ruca_policy_ctx base = {
        .mode                  = VAYU_RUCA_MODE_STRICT_RU,
        .apple_eval_ok         = false,
        .explicit_deny         = false,
        .has_custom_anchors    = false,
        .ssl_server_policies   = 1u,
        .has_ssl_client_policy = false,
        .has_non_ssl_policy    = false,
        .pin_sha256_valid      = true
    };
    CHECK(vayu_ruca_should_try_fallback(&base, "qr.nspk.ru", 10, norm, sizeof(norm)) == VAYU_RUCA_OK,
          "Eligible qr.nspk.ru must pass gate");
    CHECK(strcmp(norm, "qr.nspk.ru") == 0, "Normalized host matches");

    struct vayu_ruca_policy_ctx c;
    c = base; c.apple_eval_ok = true;
    CHECK(vayu_ruca_should_try_fallback(&c, "qr.nspk.ru", 10, norm, sizeof(norm)) == VAYU_RUCA_REJ_DISABLED,
          "Apple-trusted connection must NOT trigger RUCA");
    c = base; c.explicit_deny = true;
    CHECK(vayu_ruca_should_try_fallback(&c, "qr.nspk.ru", 10, norm, sizeof(norm)) == VAYU_RUCA_REJ_EXPLICIT_DENY,
          "Explicit deny must reject");
    c = base; c.has_custom_anchors = true;
    CHECK(vayu_ruca_should_try_fallback(&c, "qr.nspk.ru", 10, norm, sizeof(norm)) == VAYU_RUCA_REJ_CUSTOM_ANCHOR,
          "Custom caller pin must never be overridden");
    c = base; c.has_non_ssl_policy = true;
    CHECK(vayu_ruca_should_try_fallback(&c, "qr.nspk.ru", 10, norm, sizeof(norm)) == VAYU_RUCA_REJ_BAD_POLICY,
          "BasicX509/CodeSigning/SMIME must reject");
    c = base; c.has_ssl_client_policy = true;
    CHECK(vayu_ruca_should_try_fallback(&c, "qr.nspk.ru", 10, norm, sizeof(norm)) == VAYU_RUCA_REJ_BAD_POLICY,
          "SSL client auth policy must reject");
    c = base; c.ssl_server_policies = 0;
    CHECK(vayu_ruca_should_try_fallback(&c, "qr.nspk.ru", 10, norm, sizeof(norm)) == VAYU_RUCA_REJ_NO_SSL_SERVER,
          "Zero SSL server policies must reject");
    c = base; c.ssl_server_policies = 2;
    CHECK(vayu_ruca_should_try_fallback(&c, "qr.nspk.ru", 10, norm, sizeof(norm)) == VAYU_RUCA_REJ_MULTI_SSL_POLICY,
          "Multiple SSL server policies must reject");
    c = base; c.pin_sha256_valid = false;
    CHECK(vayu_ruca_should_try_fallback(&c, "qr.nspk.ru", 10, norm, sizeof(norm)) == VAYU_RUCA_REJ_DISABLED,
          "Bad SHA-256 pin must fail closed");
}

/* ------------------------------------------------------------------------- */
/* 2. Seatbelt EPERM -> Mode 2 & Global TrustStore Prohibition               */
/* ------------------------------------------------------------------------- */
static void
test_eperm_and_truststore_guard(void)
{
    uint32_t m_eperm = vp43_ruca_eperm_fallback_mode(EPERM, EPERM);
    CHECK(m_eperm == VP43_RUCA_MODE_STRICT_RU && m_eperm == 2u,
          "EPERM MUST fail-strict to Mode 2 (got %u)", m_eperm);
    CHECK(vp43_ruca_eperm_fallback_mode(ENOENT, EPERM) == VP43_RUCA_MODE_OFF,
          "ENOENT must return Mode 0");
    CHECK(vp43_ruca_eperm_fallback_mode(EINVAL, EPERM) == VP43_RUCA_MODE_OFF,
          "EINVAL must return Mode 0");
    CHECK(vp43_ruca_eperm_fallback_mode(0, EPERM) == VP43_RUCA_MODE_OFF,
          "errno=0 must return Mode 0");

    /* Verify that under EPERM fallback mode (Mode 2), ONLY explicit Russian services pass */
    char norm[256];
    CHECK(vayu_ruca_host_allowed("qr.nspk.ru", m_eperm, norm, sizeof(norm)),
          "EPERM fallback allows qr.nspk.ru");
    CHECK(vayu_ruca_host_allowed("gosuslugi.ru", m_eperm, norm, sizeof(norm)),
          "EPERM fallback allows gosuslugi.ru");
    CHECK(!vayu_ruca_host_allowed("random-non-bank.ru", m_eperm, norm, sizeof(norm)),
          "EPERM fallback MUST NOT downgrade to Mode 1 (rejects random-non-bank.ru)");
    CHECK(!vayu_ruca_host_allowed("google.ru", m_eperm, norm, sizeof(norm)),
          "EPERM fallback rejects google.ru");
    CHECK(!vayu_ruca_host_allowed("apple.com", m_eperm, norm, sizeof(norm)),
          "EPERM fallback rejects apple.com");

    /* Global TrustStore prohibition audit */
    CHECK(vp43_path_is_forbidden_global_trust("/var/mobile/ruca.mobileconfig"), "flags .mobileconfig");
    CHECK(vp43_path_is_forbidden_global_trust("/private/var/Keychains/TrustStore.sqlite3"), "flags TrustStore.sqlite3");
    CHECK(vp43_path_is_forbidden_global_trust("/private/var/protected/trustd/private/TrustStore.sqlite3"), "flags /trustd/");
    CHECK(vp43_path_is_forbidden_global_trust("/private/var/Keychains/keychain-2.db"), "flags /Keychains/");
    CHECK(!vp43_path_is_forbidden_global_trust("/private/bootstrap/etc/certs/ru-scoped/russian_trusted_root_ca.der"),
          "allows scoped i27 DER path");
    CHECK(!vp43_path_is_forbidden_global_trust("/redwood/etc/certs/ru-scoped/russian_trusted_root_ca.der"),
          "allows scoped i16 DER path");
}

/* ------------------------------------------------------------------------- */
/* 3. Token-Boundary Last-Wins Bootarg Parser (RUCA + sapd=2 + replay_dirs)  */
/* ------------------------------------------------------------------------- */
static void
test_bootarg_parsers(void)
{
    /* vayu_ruca_scoped */
    CHECK(vp43_ruca_mode(NULL) == 0u, "NULL -> 0");
    CHECK(vp43_ruca_mode("") == 0u, "empty -> 0");
    CHECK(vp43_ruca_mode("vayu_preboot=1") == 0u, "absent -> 0");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=0") == 0u, "=0 -> 0");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=1") == 1u, "=1 -> 1");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=2") == 2u, "=2 -> 2");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=2 vayu_ruca_scoped=0") == 0u, "2 then 0 -> 0 (last wins)");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=0 vayu_ruca_scoped=2") == 2u, "0 then 2 -> 2 (last wins)");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=1 vayu_ruca_scoped=2") == 2u, "1 then 2 -> 2");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=2 vayu_ruca_scoped=1") == 1u, "2 then 1 -> 1");
    CHECK(vp43_ruca_mode("foo_vayu_ruca_scoped=2") == 0u, "prefix mismatch rejected");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=20") == 0u, "20 rejected");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=2x") == 0u, "2x rejected");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=3") == 0u, "3 rejected (strictly 1 or 2)");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=2 vayu_ruca_scoped=bad") == 0u, "later malformed fails closed");
    CHECK(vp43_ruca_mode("\tvayu_preboot=1\tvayu_ruca_scoped=2\n") == 2u, "tab/newline delimiters work");
    CHECK(vp43_ruca_mode("vayu_ruca_scoped=99999999999999999999") == 0u, "u32 overflow rejected");

    /* sapd=2 vs sapd=0 vs vayu_sapd27=1 vs vayu_i27_f38=1 */
    enum vp43_sapd_trigger trig = VP43_SAPD_OFF;

    CHECK(!vp43_sapd_should_spawn(NULL, &trig) && trig == VP43_SAPD_OFF, "NULL -> sapd off");
    CHECK(!vp43_sapd_should_spawn("", &trig) && trig == VP43_SAPD_OFF, "empty -> sapd off");
    CHECK(!vp43_sapd_should_spawn("vayu_preboot=1 sweetd=1", &trig), "unrelated -> sapd off");

    CHECK(vp43_sapd_should_spawn("sapd=2", &trig) && trig == VP43_SAPD_TRIGGER_SAPD2, "sapd=2 -> ON");
    CHECK(vp43_sapd_should_spawn("vayu_sapd27=1", &trig) && trig == VP43_SAPD_TRIGGER_SAPD27, "vayu_sapd27=1 -> ON");
    CHECK(vp43_sapd_should_spawn("vayu_i27_f38=1", &trig) && trig == VP43_SAPD_TRIGGER_F38, "vayu_i27_f38=1 -> ON");

    /* Last-wins precedence tests */
    CHECK(!vp43_sapd_should_spawn("sapd=2 sapd=0", &trig) && trig == VP43_SAPD_OFF,
          "sapd=2 sapd=0 -> OFF (sapd=0 wins)");
    CHECK(vp43_sapd_should_spawn("sapd=0 sapd=2", &trig) && trig == VP43_SAPD_TRIGGER_SAPD2,
          "sapd=0 sapd=2 -> ON (sapd=2 wins)");
    CHECK(!vp43_sapd_should_spawn("vayu_sapd27=1 sapd=0", &trig),
          "vayu_sapd27=1 sapd=0 -> OFF (sapd=0 wins)");
    CHECK(!vp43_sapd_should_spawn("vayu_i27_f38=1 sapd=0", &trig),
          "vayu_i27_f38=1 sapd=0 -> OFF (sapd=0 wins)");
    CHECK(!vp43_sapd_should_spawn("vayu_i27_f38=1 vayu_sapd27=0", &trig),
          "vayu_i27_f38=1 vayu_sapd27=0 -> OFF");
    CHECK(!vp43_sapd_should_spawn("sapd=2 vayu_sapd27=0", &trig),
          "sapd=2 vayu_sapd27=0 -> OFF");
    CHECK(!vp43_sapd_should_spawn("sapd=2 vayu_i27_f38=0", &trig),
          "sapd=2 vayu_i27_f38=0 -> OFF");
    CHECK(vp43_sapd_should_spawn("sapd=0 vayu_sapd27=1", &trig) && trig == VP43_SAPD_TRIGGER_SAPD27,
          "sapd=0 vayu_sapd27=1 -> ON");
    CHECK(vp43_sapd_should_spawn("vayu_sapd27=0 sapd=2", &trig) && trig == VP43_SAPD_TRIGGER_SAPD2,
          "vayu_sapd27=0 sapd=2 -> ON");
    CHECK(!vp43_sapd_should_spawn("sapd=1", &trig), "sapd=1 alone -> OFF");
    CHECK(!vp43_sapd_should_spawn("sapd=2 sapd=1", &trig), "sapd=2 sapd=1 -> OFF");

    /* Token-boundary anti-substring checks */
    CHECK(!vp43_sapd_should_spawn("foo_sapd=2", &trig), "foo_sapd=2 rejected");
    CHECK(!vp43_sapd_should_spawn("sapd=20", &trig), "sapd=20 rejected");
    CHECK(!vp43_sapd_should_spawn("sapd=2a", &trig), "sapd=2a rejected");
    CHECK(!vp43_sapd_should_spawn("my_vayu_sapd27=1", &trig), "my_vayu_sapd27=1 rejected");
    CHECK(!vp43_sapd_should_spawn("vayu_sapd27=11", &trig), "vayu_sapd27=11 rejected");
    CHECK(!vp43_sapd_should_spawn("x_vayu_i27_f38=1", &trig), "x_vayu_i27_f38=1 rejected");
    CHECK(vp43_sapd_should_spawn("foo_sapd=0 sapd=2 bar_sapd=0", &trig),
          "bogus sapd=0 neighbors do not cancel real sapd=2");

    /* Long (~3.9 KB) realistic iOS 27 cmdline with sapd=2 near the tail */
    char long_ba[4096];
    memset(long_ba, 'x', 3850);
    for (size_t i = 20; i < 3850; i += 25) long_ba[i] = ' ';
    memcpy(long_ba + 3850, " sapd=2 vayu_ruca_scoped=2", 27);
    CHECK(vp43_sapd_should_spawn(long_ba, &trig) && trig == VP43_SAPD_TRIGGER_SAPD2,
          "3.9 KB cmdline sapd=2 parsed cleanly");
    CHECK(vp43_ruca_mode(long_ba) == 2u, "3.9 KB cmdline vayu_ruca_scoped=2 parsed cleanly");

    /* replay_dirs last-wins */
    CHECK(!vp43_replay_dirs_enabled(""), "replay_dirs default off");
    CHECK(vp43_replay_dirs_enabled("vayu_i27_f38=1"), "f38 enables replay_dirs");
    CHECK(!vp43_replay_dirs_enabled("vayu_i27_f38=1 vayu_replay_dirs=0"), "replay_dirs=0 overrides f38");
    CHECK(vp43_replay_dirs_enabled("vayu_replay_dirs=0 vayu_replay_dirs=1"), "replay_dirs=1 after =0 wins");
    CHECK(!vp43_replay_dirs_enabled("not_vayu_replay_dirs=1"), "substring replay_dirs rejected");
}

/* ------------------------------------------------------------------------- */
/* 4. kern.exec_inject Merge, Target Safety & 4095 B Overflow Guard          */
/* ------------------------------------------------------------------------- */
static void
test_exec_inject_merge(void)
{
    const char *existing =
        "/private/bootstrap/lib/libvayu-preboot.dylib,keybagd,backboardd,SpringBoard;"
        "/private/bootstrap/lib/libprefs27.dylib Preferences;"
        "/private/bootstrap/lib/libwall27.dylib SpringBoard;"
        "/private/bootstrap/lib/libhakios-replay.dylib replayd videocodecd ReplayKitAngel "
        "vayu_screenrec VTEncoderXPCService VTDecoderXPCService mediaplaybackd";

    char out[4096];
    char out2[4096];
    size_t len = 0, len2 = 0;
    int changed = 0, changed2 = 0;
    uint32_t mode = 0;

    /* Opt-in OFF: must NOT merge */
    CHECK(vp43_plan_ruca_exec_inject("vayu_preboot=1", existing, true, out, sizeof(out), &len, &changed, &mode)
          == VP43_RUCA_SKIP_OFF && mode == 0u && changed == 0 && out[0] == '\0',
          "RUCA absent -> SKIP_OFF");
    CHECK(vp43_plan_ruca_exec_inject("vayu_ruca_scoped=2 vayu_ruca_scoped=0", existing, true,
                                     out, sizeof(out), &len, &changed, &mode) == VP43_RUCA_SKIP_OFF,
          "RUCA=2 then =0 -> SKIP_OFF");

    /* Dylib absent -> SKIP_ABSENT */
    CHECK(vp43_plan_ruca_exec_inject("vayu_ruca_scoped=2", existing, false, out, sizeof(out), &len, &changed, &mode)
          == VP43_RUCA_SKIP_ABSENT && mode == 2u && out[0] == '\0',
          "Missing dylib -> SKIP_ABSENT");

    /* Mode 2 ON + dylib present -> MERGED */
    enum vp43_ruca_plan_rc prc = vp43_plan_ruca_exec_inject(
        "vayu_preboot=1 vayu_ruca_scoped=2", existing, true, out, sizeof(out), &len, &changed, &mode);
    CHECK(prc == VP43_RUCA_MERGED && mode == 2u && changed == 1 && len > 0 && len <= VEIM_CAP_PATCHED_4K,
          "Mode 2 merge succeeds (rc=%d, len=%zu)", (int)prc, len);
    CHECK(veim_is_valid_output(out, VEIM_CAP_PATCHED_4K), "Merged output is canonical & valid");
    CHECK(veim_ruca_config_is_safe(out), "Merged RUCA config passes safety audit");

    /* Existing libraries MUST all be preserved */
    CHECK(veim_would_inject(out, "libvayu-preboot.dylib", "keybagd"), "preserves libvayu-preboot -> keybagd");
    CHECK(veim_would_inject(out, "libvayu-preboot.dylib", "backboardd"), "preserves libvayu-preboot -> backboardd");
    CHECK(veim_would_inject(out, "libvayu-preboot.dylib", "SpringBoard"), "preserves libvayu-preboot -> SpringBoard");
    CHECK(veim_would_inject(out, "libprefs27.dylib", "Preferences"), "preserves libprefs27 -> Preferences");
    CHECK(veim_would_inject(out, "libwall27.dylib", "SpringBoard"), "preserves libwall27 -> SpringBoard");
    CHECK(veim_would_inject(out, "libhakios-replay.dylib", "replayd"), "preserves libhakios-replay -> replayd");
    CHECK(veim_would_inject(out, "libhakios-replay.dylib", "mediaplaybackd"), "preserves libhakios-replay -> mediaplaybackd");

    /* ALL 6 strictly allowed RUCA targets MUST be present */
    for (size_t i = 0; i < VEIM_RUCA_TARGET_COUNT; i++) {
        CHECK(veim_would_inject(out, VEIM_BASE_RUCA, VEIM_RUCA_TARGETS[i]),
              "RUCA injects into allowed target '%s'", VEIM_RUCA_TARGETS[i]);
    }

    /* Security/system-critical daemons MUST NEVER receive libhakios.ruca.dylib */
    static const char *const never_ruca[] = {
        "trustd", "securityd", "securityd_system", "launchd",
        "SpringBoard", "backboardd", "keybagd", "installd",
        "Preferences", "replayd", "bluetoothd", "sharingd", "*"
    };
    for (size_t i = 0; i < sizeof(never_ruca) / sizeof(never_ruca[0]); i++) {
        CHECK(!veim_would_inject(out, VEIM_BASE_RUCA, never_ruca[i]),
              "RUCA MUST NEVER inject into '%s'", never_ruca[i]);
    }

    /* 2-pass idempotency */
    prc = vp43_plan_ruca_exec_inject("vayu_ruca_scoped=2", out, true, out2, sizeof(out2), &len2, &changed2, &mode);
    CHECK(prc == VP43_RUCA_UNCHANGED && changed2 == 0 && len2 == len && strcmp(out, out2) == 0,
          "2nd pass is strictly idempotent & byte-identical");

    /* Partial existing RUCA group completes missing targets in-place without duplication */
    const char *partial =
        "/private/bootstrap/lib/libprefs27.dylib Preferences; "
        "/private/bootstrap/lib/libhakios.ruca.dylib MobileSafari ruca_selftest";
    prc = vp43_plan_ruca_exec_inject("vayu_ruca_scoped=1", partial, true, out, sizeof(out), &len, &changed, &mode);
    CHECK(prc == VP43_RUCA_MERGED && mode == 1u && changed == 1, "Partial RUCA group completed");
    for (size_t i = 0; i < VEIM_RUCA_TARGET_COUNT; i++) {
        CHECK(veim_would_inject(out, VEIM_BASE_RUCA, VEIM_RUCA_TARGETS[i]),
              "Partial completion has '%s'", VEIM_RUCA_TARGETS[i]);
    }
    /* Ensure libhakios.ruca.dylib appears exactly once */
    const char *first_occ = strstr(out, VEIM_BASE_RUCA);
    CHECK(first_occ != NULL && strstr(first_occ + 1, VEIM_BASE_RUCA) == NULL,
          "Partial completion does not duplicate libhakios.ruca.dylib group");

    /* Reject poisoned existing config that injects RUCA into trustd / securityd / launchd */
    static const char *const poisoned[] = {
        "/private/bootstrap/lib/libhakios.ruca.dylib trustd MobileSafari",
        "/private/bootstrap/lib/libhakios.ruca.dylib securityd",
        "/private/bootstrap/lib/libhakios.ruca.dylib launchd",
        "/private/bootstrap/lib/libhakios.ruca.dylib SpringBoard",
        "/private/bootstrap/lib/libhakios.ruca.dylib backboardd",
        "/private/bootstrap/lib/libhakios.ruca.dylib *"
    };
    for (size_t i = 0; i < sizeof(poisoned) / sizeof(poisoned[0]); i++) {
        CHECK(!veim_ruca_config_is_safe(poisoned[i]), "veim_ruca_config_is_safe rejects poisoned[%zu]", i);
        prc = vp43_plan_ruca_exec_inject("vayu_ruca_scoped=2", poisoned[i], true, out, sizeof(out), &len, &changed, &mode);
        CHECK(prc == VP43_RUCA_ERR_UNSAFE && out[0] == '\0',
              "vp43_plan_ruca_exec_inject refuses poisoned[%zu] with ERR_UNSAFE", i);
    }

    /* 4095 B exact boundary vs 4096 B overflow guard */
    char empty_ruca[4096];
    size_t ruca_group_len = 0;
    CHECK(veim_merge_ruca_only("", empty_ruca, sizeof(empty_ruca), VEIM_CAP_PATCHED_4K, &ruca_group_len, &changed)
          == VEIM_OK && ruca_group_len > 0, "Measure exact RUCA group length");

    /* Construct an existing string of length (4095 - 2 - ruca_group_len) -> EXACT 4095 B fit! */
    size_t exact_prefix_len = VEIM_CAP_PATCHED_4K - 2u - ruca_group_len;
    char *exact_existing = (char *)malloc(exact_prefix_len + 16u);
    CHECK(exact_existing != NULL, "malloc exact_existing");
    if (exact_existing != NULL) {
        const char *pfx = "/lib/a.dylib ";
        size_t plen = strlen(pfx);
        memcpy(exact_existing, pfx, plen);
        memset(exact_existing + plen, 'p', exact_prefix_len - plen);
        exact_existing[exact_prefix_len] = '\0';

        prc = vp43_plan_ruca_exec_inject("vayu_ruca_scoped=2", exact_existing, true,
                                         out, sizeof(out), &len, &changed, &mode);
        CHECK(prc == VP43_RUCA_MERGED && len == VEIM_CAP_PATCHED_4K && strlen(out) == VEIM_CAP_PATCHED_4K,
              "Exact 4095 B fit succeeds (rc=%d, len=%zu)", (int)prc, len);

        /* Add 1 single byte -> 4096 B required -> MUST fail with OVERFLOW and empty out! */
        exact_existing[exact_prefix_len] = 'q';
        exact_existing[exact_prefix_len + 1u] = '\0';
        prc = vp43_plan_ruca_exec_inject("vayu_ruca_scoped=2", exact_existing, true,
                                         out, sizeof(out), &len, &changed, &mode);
        CHECK(prc == VP43_RUCA_ERR_OVERFLOW && out[0] == '\0' && len == 0u,
              "4096 B (1 byte over cap) fails cleanly with VP43_RUCA_ERR_OVERFLOW (rc=%d)", (int)prc);
        free(exact_existing);
    }

    /* Invalid parameter guards (aliasing, tiny buffer) */
    CHECK(veim_merge_ruca_only(out, out, sizeof(out), VEIM_CAP_PATCHED_4K, &len, &changed) == VEIM_ERR_INVALID,
          "Aliased existing==out rejected");
    CHECK(veim_merge_ruca_only("", out, 1, 1, &len, &changed) == VEIM_ERR_INVALID,
          "Tiny out_cap rejected");
}

/* ------------------------------------------------------------------------- */
/* 5. Deterministic Randomized Stress Test (ASan + UBSan)                    */
/* ------------------------------------------------------------------------- */
static uint32_t
xorshift32(uint32_t *st)
{
    uint32_t x = *st;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return x;
}

static void
test_stress_fuzz(void)
{
    static const char *const tokens[] = {
        "vayu_preboot=1", "sapd=2", "sapd=0", "sapd=1", "sapd=20", "foo_sapd=2",
        "vayu_sapd27=1", "vayu_sapd27=0", "vayu_i27_f38=1", "vayu_i27_f38=0",
        "vayu_replay_dirs=1", "vayu_replay_dirs=0",
        "vayu_ruca_scoped=2", "vayu_ruca_scoped=1", "vayu_ruca_scoped=0",
        "vayu_ruca_scoped=3", "vayu_ruca_scoped=2x", "x_vayu_ruca_scoped=2",
        "sweetd=1", "vayu_pacemu=1", "nbdroot_rw=1"
    };
    const size_t ntok = sizeof(tokens) / sizeof(tokens[0]);
    uint32_t rng = 0xF4305001u;
    char ba[1024];

    for (unsigned iter = 0; iter < 500; iter++) {
        size_t pos = 0;
        unsigned count = 1u + (xorshift32(&rng) % 12u);
        uint32_t expect_ruca = 0u;
        bool expect_sapd = false;
        bool expect_rdirs = false;

        for (unsigned k = 0; k < count; k++) {
            const char *t = tokens[xorshift32(&rng) % ntok];
            size_t tl = strlen(t);
            if (pos + tl + 2u >= sizeof(ba)) break;
            if (pos > 0) ba[pos++] = (xorshift32(&rng) & 1u) ? ' ' : '\t';
            memcpy(ba + pos, t, tl);
            pos += tl;

            /* Track exact oracle expectations */
            if (strcmp(t, "vayu_ruca_scoped=2") == 0) expect_ruca = 2u;
            else if (strcmp(t, "vayu_ruca_scoped=1") == 0) expect_ruca = 1u;
            else if (strcmp(t, "vayu_ruca_scoped=0") == 0 ||
                     strcmp(t, "vayu_ruca_scoped=3") == 0 ||
                     strcmp(t, "vayu_ruca_scoped=2x") == 0) expect_ruca = 0u;

            if (strcmp(t, "sapd=2") == 0 || strcmp(t, "vayu_sapd27=1") == 0 ||
                strcmp(t, "vayu_i27_f38=1") == 0) expect_sapd = true;
            else if (strcmp(t, "sapd=0") == 0 || strcmp(t, "sapd=1") == 0 ||
                     strcmp(t, "sapd=20") == 0 ||
                     strcmp(t, "vayu_sapd27=0") == 0 || strcmp(t, "vayu_i27_f38=0") == 0)
                expect_sapd = false;

            if (strcmp(t, "vayu_i27_f38=1") == 0 || strcmp(t, "vayu_replay_dirs=1") == 0)
                expect_rdirs = true;
            else if (strcmp(t, "vayu_i27_f38=0") == 0 || strcmp(t, "vayu_replay_dirs=0") == 0)
                expect_rdirs = false;
        }
        ba[pos] = '\0';

        CHECK(vp43_ruca_mode(ba) == expect_ruca, "fuzz[%u] ruca mismatch for '%s'", iter, ba);
        CHECK(vp43_sapd_should_spawn(ba, NULL) == expect_sapd, "fuzz[%u] sapd mismatch for '%s'", iter, ba);
        CHECK(vp43_replay_dirs_enabled(ba) == expect_rdirs, "fuzz[%u] rdirs mismatch for '%s'", iter, ba);
    }
}

int
main(void)
{
    test_ruca_matrix();
    test_eperm_and_truststore_guard();
    test_bootarg_parsers();
    test_exec_inject_merge();
    test_stress_fuzz();

    printf("F43-05 HOST TESTS: %u PASS, %u FAIL\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

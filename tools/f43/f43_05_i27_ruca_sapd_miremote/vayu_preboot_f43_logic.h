/*
 * vayu_preboot_f43_logic.h -- Pure C11 freestanding boot-arg, RUCA exec_inject,
 * and sapd=2 decision logic for vayu_preboot.f43.c (Round f43, F43-05).
 *
 * Guarantees:
 *   - Freestanding C11 (<stdbool.h>, <stddef.h>, <stdint.h> only; zero malloc/libc).
 *   - Exact whitespace token-boundary last-wins boot-arg parser:
 *       * never matches substring prefixes/suffixes (e.g. "foo_sapd=2", "sapd=20",
 *         "my_vayu_ruca_scoped=2", "vayu_ruca_scoped=21")
 *       * later token always wins ("sapd=2 sapd=0" -> OFF; "sapd=0 sapd=2" -> ON;
 *         "vayu_i27_f38=1 sapd=0" -> OFF; "vayu_ruca_scoped=2 vayu_ruca_scoped=0" -> OFF)
 *   - Strictly opt-in RUCA kern.exec_inject merge ONLY for vayu_ruca_scoped=1 or 2,
 *     only when libhakios.ruca.dylib is present on disk, respecting 4095 B cap,
 *     preserving existing libprefs27 / libwall27 / libhakios-replay / libvayu-preboot,
 *     and asserting NEVER trustd / securityd / launchd / SpringBoard / backboardd.
 *   - Fail-strict Seatbelt EPERM policy: EPERM -> Mode 2 (explicit Russian services ONLY).
 *   - Zero global TrustStore / .mobileconfig / /trustd/ / /Keychains/ writes.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef VAYU_PREBOOT_F43_LOGIC_H
#define VAYU_PREBOOT_F43_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vayu_exec_inject_merge.f43.h"

#define VP43_SAPD_BIN_PATH      "/private/bootstrap/bin/sapd"
#define VP43_SAPD_MARKER_PATH   "/tmp/.vayu_sapd27_started"
#define VP43_SAPD_LOG_PATH      "/private/var/tmp/sapd.log"

#define VP43_RUCA_MODE_OFF       0u
#define VP43_RUCA_MODE_RU_TLD    1u
#define VP43_RUCA_MODE_STRICT_RU 2u

enum vp43_sapd_trigger {
    VP43_SAPD_OFF            = 0,
    VP43_SAPD_TRIGGER_SAPD2  = 1, /* sapd=2 */
    VP43_SAPD_TRIGGER_SAPD27 = 2, /* vayu_sapd27=1 */
    VP43_SAPD_TRIGGER_F38    = 3  /* vayu_i27_f38=1 */
};

enum vp43_ruca_plan_rc {
    VP43_RUCA_MERGED       =  1, /* merged string changed and ready for sysctlbyname write */
    VP43_RUCA_UNCHANGED    =  0, /* already present and canonical */
    VP43_RUCA_SKIP_OFF     = -1, /* vayu_ruca_scoped is 0 / absent / invalid */
    VP43_RUCA_SKIP_ABSENT  = -2, /* /private/bootstrap/lib/libhakios.ruca.dylib missing */
    VP43_RUCA_ERR_OVERFLOW = -3, /* exceeds 4095 B kern.exec_inject cap */
    VP43_RUCA_ERR_UNSAFE   = -4, /* forbidden target detected for RUCA */
    VP43_RUCA_ERR_INVALID  = -5  /* invalid arguments / output */
};

static inline bool
vp43_is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static inline size_t
vp43_strlen(const char *s)
{
    size_t n = 0;
    if (s == NULL) return 0;
    while (s[n] != '\0') n++;
    return n;
}

static inline bool
vp43_memeq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

static inline bool
vp43_parse_u32_slice(const char *s, size_t len, uint32_t *out)
{
    uint64_t acc = 0u;

    if (s == NULL || len == 0u || len > 10u || out == NULL) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        acc = acc * 10u + (uint64_t)(s[i] - '0');
        if (acc > 0xFFFFFFFFu) {
            return false;
        }
    }
    *out = (uint32_t)acc;
    return true;
}

/*
 * Check if whitespace-delimited token `[tok, tok + tok_len)` matches `<key>=<value>`.
 * If matched, sets `*val_ptr` and `*val_len` to the `<value>` slice and returns true.
 */
static inline bool
vp43_token_match_kv(const char *tok, size_t tok_len, const char *key,
    const char **val_ptr, size_t *val_len)
{
    size_t klen = vp43_strlen(key);
    if (klen == 0u || tok_len <= klen + 1u) {
        return false;
    }
    if (!vp43_memeq(tok, key, klen) || tok[klen] != '=') {
        return false;
    }
    *val_ptr = tok + klen + 1u;
    *val_len = tok_len - (klen + 1u);
    return true;
}

/*
 * Generic exact token-boundary last-wins unsigned integer bootarg lookup.
 * Returns true if at least one `<key>=<uint>` token matched, writing the last
 * valid value to `*val_out` (and byte offset to `*pos_out` if non-NULL).
 * If a later `<key>=<garbage>` token appears, `*found` stays false/reset when
 * `fail_closed_on_malformed` is true.
 */
static inline bool
vp43_bootarg_get_u32(const char *bootargs, const char *key, uint32_t *val_out,
    size_t *pos_out, bool fail_closed_on_malformed)
{
    const char *p;
    bool found = false;
    uint32_t last_val = 0u;
    size_t last_pos = 0u;

    if (bootargs == NULL || key == NULL || key[0] == '\0') {
        return false;
    }
    p = bootargs;
    while (*p != '\0') {
        while (vp43_is_ws(*p)) p++;
        if (*p == '\0') break;
        const char *tok = p;
        while (*p != '\0' && !vp43_is_ws(*p)) p++;
        size_t tlen = (size_t)(p - tok);

        const char *vp = NULL;
        size_t vlen = 0u;
        if (vp43_token_match_kv(tok, tlen, key, &vp, &vlen)) {
            uint32_t parsed = 0u;
            if (vp43_parse_u32_slice(vp, vlen, &parsed)) {
                found = true;
                last_val = parsed;
                last_pos = (size_t)(tok - bootargs);
            } else if (fail_closed_on_malformed) {
                found = false;
                last_val = 0u;
                last_pos = 0u;
            }
        }
    }
    if (found) {
        if (val_out != NULL) *val_out = last_val;
        if (pos_out != NULL) *pos_out = last_pos;
    }
    return found;
}

/*
 * Parse `vayu_ruca_scoped` strictly with token-boundary last-wins semantics.
 * Returns:
 *   VP43_RUCA_MODE_STRICT_RU (2) -- explicit Russian services ONLY
 *   VP43_RUCA_MODE_RU_TLD    (1) -- allowed Russian TLDs minus global-brand denylist
 *   VP43_RUCA_MODE_OFF       (0) -- absent, =0, or any non-1/2/malformed value (fail-closed)
 */
static inline uint32_t
vp43_ruca_mode(const char *bootargs)
{
    uint32_t v = 0u;
    if (!vp43_bootarg_get_u32(bootargs, "vayu_ruca_scoped", &v, NULL, true)) {
        return VP43_RUCA_MODE_OFF;
    }
    if (v == VP43_RUCA_MODE_RU_TLD || v == VP43_RUCA_MODE_STRICT_RU) {
        return v;
    }
    return VP43_RUCA_MODE_OFF;
}

static inline const char *
vp43_ruca_mode_str(uint32_t mode)
{
    if (mode == VP43_RUCA_MODE_STRICT_RU) return "2-strict-RU";
    if (mode == VP43_RUCA_MODE_RU_TLD)    return "1-RU-TLD";
    return "0-off";
}

/*
 * Seatbelt EPERM fallback contract (F42-09 / F43-05):
 * Inside a Seatbelt sandbox where sysctlbyname("kern.bootargs") returns EPERM,
 * NEVER downgrade strict Mode 2 to broad TLD Mode 1 -> fail-strict to Mode 2.
 */
static inline uint32_t
vp43_ruca_eperm_fallback_mode(int sysctl_errno, int eperm_val)
{
    return (sysctl_errno == eperm_val) ? VP43_RUCA_MODE_STRICT_RU : VP43_RUCA_MODE_OFF;
}

/*
 * Exact token-boundary last-wins decision for preboot ReplayKit + DCIM/100APPLE dirs:
 * Accepts `vayu_i27_f38=1` or `vayu_replay_dirs=1`; `vayu_replay_dirs=0` or
 * `vayu_i27_f38=0` wins if appearing later on the command line.
 */
static inline bool
vp43_replay_dirs_enabled(const char *bootargs)
{
    const char *p;
    bool enabled = false;

    if (bootargs == NULL) return false;
    p = bootargs;
    while (*p != '\0') {
        while (vp43_is_ws(*p)) p++;
        if (*p == '\0') break;
        const char *tok = p;
        while (*p != '\0' && !vp43_is_ws(*p)) p++;
        size_t tlen = (size_t)(p - tok);

        const char *vp = NULL;
        size_t vlen = 0u;
        uint32_t v = 0u;

        if (vp43_token_match_kv(tok, tlen, "vayu_i27_f38", &vp, &vlen)) {
            if (vp43_parse_u32_slice(vp, vlen, &v)) {
                if (v == 1u) enabled = true;
                else if (v == 0u) enabled = false;
            }
        } else if (vp43_token_match_kv(tok, tlen, "vayu_replay_dirs", &vp, &vlen)) {
            if (vp43_parse_u32_slice(vp, vlen, &v)) {
                if (v == 1u) enabled = true;
                else if (v == 0u) enabled = false;
            }
        }
    }
    return enabled;
}

/*
 * Exact token-boundary last-wins decision for preboot `sapd serve` launcher:
 *   - Enables on `sapd=2` OR `vayu_sapd27=1` OR `vayu_i27_f38=1`
 *   - Disables if `sapd=0` (or non-2 `sapd=<n>`) OR `vayu_sapd27=0` OR `vayu_i27_f38=0`
 *     appears later on the command line!
 *   - Malformed / substring tokens (e.g. `foo_sapd=2`, `sapd=20`, `sapd=2x`,
 *     `my_vayu_sapd27=1`) are strictly ignored.
 */
static inline bool
vp43_sapd_should_spawn(const char *bootargs, enum vp43_sapd_trigger *trigger_out)
{
    const char *p;
    bool enabled = false;
    enum vp43_sapd_trigger trig = VP43_SAPD_OFF;

    if (trigger_out != NULL) *trigger_out = VP43_SAPD_OFF;
    if (bootargs == NULL) return false;

    p = bootargs;
    while (*p != '\0') {
        while (vp43_is_ws(*p)) p++;
        if (*p == '\0') break;
        const char *tok = p;
        while (*p != '\0' && !vp43_is_ws(*p)) p++;
        size_t tlen = (size_t)(p - tok);

        const char *vp = NULL;
        size_t vlen = 0u;
        uint32_t v = 0u;

        if (vp43_token_match_kv(tok, tlen, "sapd", &vp, &vlen)) {
            if (vp43_parse_u32_slice(vp, vlen, &v)) {
                if (v == 2u) {
                    enabled = true;
                    trig = VP43_SAPD_TRIGGER_SAPD2;
                } else {
                    /* sapd=0 (or sapd=1 etc.) disables preboot sapd=2 if appearing later */
                    enabled = false;
                    trig = VP43_SAPD_OFF;
                }
            }
        } else if (vp43_token_match_kv(tok, tlen, "vayu_sapd27", &vp, &vlen)) {
            if (vp43_parse_u32_slice(vp, vlen, &v)) {
                if (v == 1u) {
                    enabled = true;
                    trig = VP43_SAPD_TRIGGER_SAPD27;
                } else {
                    enabled = false;
                    trig = VP43_SAPD_OFF;
                }
            }
        } else if (vp43_token_match_kv(tok, tlen, "vayu_i27_f38", &vp, &vlen)) {
            if (vp43_parse_u32_slice(vp, vlen, &v)) {
                if (v == 1u) {
                    enabled = true;
                    trig = VP43_SAPD_TRIGGER_F38;
                } else {
                    enabled = false;
                    trig = VP43_SAPD_OFF;
                }
            }
        }
    }

    if (trigger_out != NULL) *trigger_out = trig;
    return enabled;
}

static inline const char *
vp43_sapd_trigger_str(enum vp43_sapd_trigger trig)
{
    switch (trig) {
    case VP43_SAPD_TRIGGER_SAPD2:  return "sapd=2";
    case VP43_SAPD_TRIGGER_SAPD27: return "vayu_sapd27=1";
    case VP43_SAPD_TRIGGER_F38:    return "vayu_i27_f38=1";
    default:                       return "off";
    }
}

/*
 * Plan the opt-in kern.exec_inject update for libhakios.ruca.dylib.
 * Preserves all existing entries, strictly respects VEIM_CAP_PATCHED_4K (4095 B),
 * and asserts that RUCA never targets trustd/securityd/launchd/SpringBoard/backboardd.
 */
static inline enum vp43_ruca_plan_rc
vp43_plan_ruca_exec_inject(const char *bootargs, const char *cur_exec_inject,
    bool dylib_present, char *out, size_t out_cap, size_t *out_len,
    int *out_changed, uint32_t *out_mode)
{
    uint32_t mode = vp43_ruca_mode(bootargs);
    size_t len = 0u;
    int changed = 0;

    if (out_mode != NULL) *out_mode = mode;
    if (out_len != NULL) *out_len = 0u;
    if (out_changed != NULL) *out_changed = 0;
    if (out == NULL || out_cap < 2u) {
        return VP43_RUCA_ERR_INVALID;
    }
    out[0] = '\0';

    if (mode == VP43_RUCA_MODE_OFF) {
        return VP43_RUCA_SKIP_OFF;
    }
    if (!dylib_present) {
        return VP43_RUCA_SKIP_ABSENT;
    }

    size_t max_len = (out_cap - 1u < VEIM_CAP_PATCHED_4K) ? (out_cap - 1u) : VEIM_CAP_PATCHED_4K;
    int rc = veim_merge_ruca_only(cur_exec_inject, out, out_cap, max_len, &len, &changed);
    if (rc == VEIM_ERR_OVERFLOW) {
        out[0] = '\0';
        return VP43_RUCA_ERR_OVERFLOW;
    }
    if (rc != VEIM_OK || !veim_is_valid_output(out, VEIM_CAP_PATCHED_4K)) {
        out[0] = '\0';
        return VP43_RUCA_ERR_INVALID;
    }
    if (!veim_ruca_config_is_safe(out)) {
        out[0] = '\0';
        return VP43_RUCA_ERR_UNSAFE;
    }

    if (out_len != NULL) *out_len = len;
    if (out_changed != NULL) *out_changed = changed;
    return changed ? VP43_RUCA_MERGED : VP43_RUCA_UNCHANGED;
}

/*
 * Audit helper: returns true if `path` touches any forbidden global-trust location
 * (.mobileconfig, TrustStore.sqlite3, /trustd/, /Keychains/).
 */
static inline bool
vp43_contains_substr(const char *hay, const char *needle)
{
    if (hay == NULL || needle == NULL || needle[0] == '\0') return false;
    size_t hlen = vp43_strlen(hay);
    size_t nlen = vp43_strlen(needle);
    if (nlen > hlen) return false;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        if (vp43_memeq(hay + i, needle, nlen)) return true;
    }
    return false;
}

static inline bool
vp43_path_is_forbidden_global_trust(const char *path)
{
    if (path == NULL) return false;
    return vp43_contains_substr(path, ".mobileconfig") ||
           vp43_contains_substr(path, "TrustStore.sqlite3") ||
           vp43_contains_substr(path, "/trustd/") ||
           vp43_contains_substr(path, "/Keychains/");
}

#endif /* VAYU_PREBOOT_F43_LOGIC_H */

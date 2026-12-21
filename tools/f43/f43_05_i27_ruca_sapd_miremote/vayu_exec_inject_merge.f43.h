/*
 * vayu_exec_inject_merge.f43.h -- Pure C11 freestanding kern.exec_inject merger (Round f43, F43-05).
 *
 * Based on Round f40 N02 vayu_exec_inject_merge.h, extended for Round f43 with:
 *   - VEIM_LIB_RUCA ("/private/bootstrap/lib/libhakios.ruca.dylib")
 *   - VEIM_RUCA_TARGETS strictly limited to 6 browser/networking/selftest processes:
 *       MobileSafari, SafariViewService, com.apple.WebKit.Networking,
 *       nsurlsessiond, Sileo, ruca_selftest
 *     (NEVER trustd, securityd, launchd, SpringBoard, backboardd, keybagd, installd!)
 *   - veim_merge_ruca_only() preserving all existing entries (libprefs27, libwall27,
 *     libhakios-replay, libvayu-preboot, etc.) strictly within 4095 B cap.
 *   - veim_ruca_config_is_safe() hard safety verifier for RUCA injection targets.
 *
 * Syntax matches XNU-12377 bsd/kern/kern_exec.c (sweet_exec_inject_init / sweet_exec_inject_env):
 *   - Groups separated by ';'
 *   - Within each group: "<library> <proc1> <proc2> ..." separated by ASCII spaces ' '
 *   - Commas ',' (from boot-arg sweetinject=...) are normalized to spaces ' '.
 *
 * Guarantees:
 *   - Freestanding C11 (only <stdbool.h>, <stddef.h>, <stdint.h>; zero malloc, zero libc).
 *   - Strictly idempotent: running a 2nd pass on the output produces byte-identical output
 *     with *out_changed == 0.
 *   - Strictly enforces max buffer cap (VEIM_CAP_STOCK_512 = 511 on stock 512 B kernel,
 *     VEIM_CAP_PATCHED_4K = 4095 on patched 4 KB kernel) with ZERO truncation corruption:
 *     on overflow, sets out[0] = '\0' and returns VEIM_ERR_OVERFLOW.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef VAYU_EXEC_INJECT_MERGE_H
#define VAYU_EXEC_INJECT_MERGE_H

#define VAYU_EXEC_INJECT_MERGE_F43 1

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VEIM_CAP_STOCK_512      511u   /* stock XNU sweet_exec_inject[512] max strlen */
#define VEIM_CAP_PATCHED_4K     4095u  /* patched XNU sweet_exec_inject[4096] max strlen */

#define VEIM_LIB_PREFS27        "/private/bootstrap/lib/libprefs27.dylib"
#define VEIM_BASE_PREFS27       "libprefs27.dylib"

#define VEIM_LIB_REPLAY         "/private/bootstrap/lib/libhakios-replay.dylib"
#define VEIM_BASE_REPLAY        "libhakios-replay.dylib"

/* F43-05: Opt-in domain-scoped Russian CA interpose (NEVER global TrustStore) */
#define VEIM_LIB_RUCA           "/private/bootstrap/lib/libhakios.ruca.dylib"
#define VEIM_BASE_RUCA          "libhakios.ruca.dylib"

#define VEIM_MAX_RULES          4u
#define VEIM_MAX_RULE_TARGETS   16u

enum veim_rc {
    VEIM_OK           =  0,
    VEIM_ERR_INVALID  = -1,
    VEIM_ERR_OVERFLOW = -2
};

struct veim_rule {
    const char        *lib;
    const char        *basename;
    const char *const *targets;
    size_t             ntargets;
};

static const char *const VEIM_PREFS27_TARGETS[1] = {
    "Preferences"
};

static const char *const VEIM_REPLAY_TARGETS[7] = {
    "replayd",
    "videocodecd",
    "ReplayKitAngel",
    "vayu_screenrec",
    "VTEncoderXPCService",
    "VTDecoderXPCService",
    "mediaplaybackd"
};

/*
 * Strictly limited RUCA injection targets on iOS 27:
 * NEVER trustd, securityd, launchd, SpringBoard, backboardd!
 */
#define VEIM_RUCA_TARGET_COUNT 6u
static const char *const VEIM_RUCA_TARGETS[VEIM_RUCA_TARGET_COUNT] = {
    "MobileSafari",
    "SafariViewService",
    "com.apple.WebKit.Networking",
    "nsurlsessiond",
    "Sileo",
    "ruca_selftest"
};

#define VEIM_RUCA_FORBIDDEN_COUNT 9u
static const char *const VEIM_RUCA_FORBIDDEN_TARGETS[VEIM_RUCA_FORBIDDEN_COUNT] = {
    "trustd",
    "securityd",
    "securityd_system",
    "launchd",
    "SpringBoard",
    "backboardd",
    "keybagd",
    "installd",
    "*"
};

static inline size_t
veim_strlen(const char *s)
{
    size_t n = 0;
    if (s == NULL) return 0;
    while (s[n] != '\0') n++;
    return n;
}

static inline bool
veim_memeq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

static inline bool
veim_is_tok_sep(char c)
{
    return c == ' ' || c == ',' || c == '\t' || c == '\r' || c == '\n';
}

/* Match library token against rule->lib (exact) or trailing "/<rule->basename>" / exact basename. */
static inline bool
veim_lib_matches(const char *tok, size_t tok_len, const struct veim_rule *rule)
{
    size_t llen, blen;

    if (tok == NULL || tok_len == 0 || rule == NULL || rule->lib == NULL) {
        return false;
    }
    llen = veim_strlen(rule->lib);
    if (tok_len == llen && veim_memeq(tok, rule->lib, llen)) {
        return true;
    }
    if (rule->basename != NULL && rule->basename[0] != '\0') {
        blen = veim_strlen(rule->basename);
        if (tok_len == blen && veim_memeq(tok, rule->basename, blen)) {
            return true;
        }
        if (tok_len > blen && tok[tok_len - blen - 1u] == '/' &&
            veim_memeq(tok + (tok_len - blen), rule->basename, blen)) {
            return true;
        }
    }
    return false;
}

struct veim_writer {
    char  *buf;
    size_t max_len;
    size_t pos;
    bool   overflow;
};

static inline void
veim_emit_bytes(struct veim_writer *w, const char *src, size_t len)
{
    if (w->overflow || len == 0) return;
    if (len > w->max_len - w->pos) {
        w->overflow = true;
        return;
    }
    for (size_t i = 0; i < len; i++) {
        w->buf[w->pos++] = src[i];
    }
}

static inline void
veim_emit_cstr(struct veim_writer *w, const char *s)
{
    if (s != NULL) {
        veim_emit_bytes(w, s, veim_strlen(s));
    }
}

/*
 * Core idempotent merger for a list of rules.
 *
 * Parameters:
 *   existing    - current kern.exec_inject value (may be NULL or empty; must NOT alias `out`)
 *   rules       - array of rules to ensure (nrules <= VEIM_MAX_RULES)
 *   nrules      - number of rules
 *   out         - destination buffer (NUL-terminated on success; set to "" on overflow)
 *   out_cap     - total byte capacity of `out` (must be >= max_len + 1)
 *   max_len     - maximum allowed string length excluding NUL (e.g. 511 or 4095)
 *   out_len     - optional: receives final strlen(out) on VEIM_OK (0 on error)
 *   out_changed - optional: receives 1 if `out` differs from `existing`, 0 if unchanged
 */
static inline int
veim_merge_rules(const char *existing, const struct veim_rule *rules, size_t nrules,
    char *out, size_t out_cap, size_t max_len, size_t *out_len, int *out_changed)
{
    uint32_t seen[VEIM_MAX_RULES];
    int first_grp[VEIM_MAX_RULES];
    struct veim_writer w;

    if (out_len != NULL) *out_len = 0;
    if (out_changed != NULL) *out_changed = 0;
    if (out == NULL || out_cap < 2u || max_len == 0 || max_len >= out_cap ||
        (rules == NULL && nrules > 0) || nrules > VEIM_MAX_RULES ||
        (existing != NULL && existing == out)) {
        if (out != NULL && out_cap > 0) out[0] = '\0';
        return VEIM_ERR_INVALID;
    }
    out[0] = '\0';

    for (size_t r = 0; r < nrules; r++) {
        if (rules[r].lib == NULL || rules[r].lib[0] == '\0' ||
            rules[r].ntargets > VEIM_MAX_RULE_TARGETS ||
            (rules[r].targets == NULL && rules[r].ntargets > 0)) {
            return VEIM_ERR_INVALID;
        }
        seen[r] = 0u;
        first_grp[r] = -1;
    }

    /* Pass 1: inspect existing groups to discover already-present libraries and targets. */
    if (existing != NULL) {
        const char *p = existing;
        int grp_idx = 0;

        while (*p != '\0') {
            while (*p == ';' || veim_is_tok_sep(*p)) p++;
            if (*p == '\0') break;

            const char *g_end = p;
            while (*g_end != '\0' && *g_end != ';') g_end++;

            /* First token in group is the library path */
            const char *t0 = p;
            while (t0 < g_end && veim_is_tok_sep(*t0)) t0++;
            const char *t0_end = t0;
            while (t0_end < g_end && !veim_is_tok_sep(*t0_end)) t0_end++;

            if (t0_end > t0) {
                size_t lib_len = (size_t)(t0_end - t0);
                uint32_t match_mask = 0u;

                for (size_t r = 0; r < nrules; r++) {
                    if (veim_lib_matches(t0, lib_len, &rules[r])) {
                        match_mask |= (1u << r);
                        if (first_grp[r] < 0) {
                            first_grp[r] = grp_idx;
                        }
                    }
                }

                if (match_mask != 0u) {
                    const char *tp = t0_end;
                    while (tp < g_end) {
                        while (tp < g_end && veim_is_tok_sep(*tp)) tp++;
                        const char *te = tp;
                        while (te < g_end && !veim_is_tok_sep(*te)) te++;
                        if (te > tp) {
                            size_t tlen = (size_t)(te - tp);
                            for (size_t r = 0; r < nrules; r++) {
                                if (!(match_mask & (1u << r))) continue;
                                for (size_t t = 0; t < rules[r].ntargets; t++) {
                                    size_t want_len = veim_strlen(rules[r].targets[t]);
                                    if (tlen == want_len && veim_memeq(tp, rules[r].targets[t], want_len)) {
                                        seen[r] |= (1u << t);
                                    }
                                }
                            }
                        }
                        tp = te;
                    }
                }
                grp_idx++;
            }
            p = (*g_end == ';') ? (g_end + 1) : g_end;
        }
    }

    /* Pass 2: emit canonical existing groups + any missing targets/groups strictly within max_len. */
    w.buf = out;
    w.max_len = max_len;
    w.pos = 0;
    w.overflow = false;

    if (existing != NULL) {
        const char *p = existing;
        int grp_idx = 0;

        while (*p != '\0' && !w.overflow) {
            while (*p == ';' || veim_is_tok_sep(*p)) p++;
            if (*p == '\0') break;

            const char *g_end = p;
            while (*g_end != '\0' && *g_end != ';') g_end++;

            const char *t0 = p;
            while (t0 < g_end && veim_is_tok_sep(*t0)) t0++;
            const char *t0_end = t0;
            while (t0_end < g_end && !veim_is_tok_sep(*t0_end)) t0_end++;

            if (t0_end > t0) {
                if (w.pos > 0) {
                    veim_emit_bytes(&w, "; ", 2u);
                }
                veim_emit_bytes(&w, t0, (size_t)(t0_end - t0));

                const char *tp = t0_end;
                while (tp < g_end && !w.overflow) {
                    while (tp < g_end && veim_is_tok_sep(*tp)) tp++;
                    const char *te = tp;
                    while (te < g_end && !veim_is_tok_sep(*te)) te++;
                    if (te > tp) {
                        veim_emit_bytes(&w, " ", 1u);
                        veim_emit_bytes(&w, tp, (size_t)(te - tp));
                    }
                    tp = te;
                }

                /* Append any missing targets belonging to rules anchored at this group */
                for (size_t r = 0; r < nrules && !w.overflow; r++) {
                    if (first_grp[r] != grp_idx) continue;
                    for (size_t t = 0; t < rules[r].ntargets && !w.overflow; t++) {
                        if (!(seen[r] & (1u << t))) {
                            veim_emit_bytes(&w, " ", 1u);
                            veim_emit_cstr(&w, rules[r].targets[t]);
                            seen[r] |= (1u << t);
                        }
                    }
                }
                grp_idx++;
            }
            p = (*g_end == ';') ? (g_end + 1) : g_end;
        }
    }

    /* Emit brand-new groups for any rule whose library was absent from `existing` */
    for (size_t r = 0; r < nrules && !w.overflow; r++) {
        uint32_t all_mask = (rules[r].ntargets == 0) ? 0u : ((1u << rules[r].ntargets) - 1u);
        if ((seen[r] & all_mask) == all_mask) {
            continue;
        }
        if (w.pos > 0) {
            veim_emit_bytes(&w, "; ", 2u);
        }
        veim_emit_cstr(&w, rules[r].lib);
        for (size_t t = 0; t < rules[r].ntargets && !w.overflow; t++) {
            if (!(seen[r] & (1u << t))) {
                veim_emit_bytes(&w, " ", 1u);
                veim_emit_cstr(&w, rules[r].targets[t]);
                seen[r] |= (1u << t);
            }
        }
    }

    if (w.overflow) {
        out[0] = '\0';
        return VEIM_ERR_OVERFLOW;
    }

    out[w.pos] = '\0';
    if (out_len != NULL) *out_len = w.pos;
    if (out_changed != NULL) {
        if (existing == NULL) {
            *out_changed = (w.pos > 0) ? 1 : 0;
        } else {
            size_t elen = veim_strlen(existing);
            *out_changed = (elen != w.pos || !veim_memeq(existing, out, w.pos)) ? 1 : 0;
        }
    }
    return VEIM_OK;
}

/*
 * Default Round f40 merge:
 *   1. /private/bootstrap/lib/libprefs27.dylib Preferences
 *   2. /private/bootstrap/lib/libhakios-replay.dylib replayd videocodecd ReplayKitAngel
 *      vayu_screenrec VTEncoderXPCService VTDecoderXPCService mediaplaybackd
 */
static inline int
veim_merge_default(const char *existing, char *out, size_t out_cap, size_t max_len,
    size_t *out_len, int *out_changed)
{
    const struct veim_rule rules[2] = {
        { VEIM_LIB_PREFS27, VEIM_BASE_PREFS27, VEIM_PREFS27_TARGETS, 1u },
        { VEIM_LIB_REPLAY,  VEIM_BASE_REPLAY,  VEIM_REPLAY_TARGETS,  7u }
    };
    return veim_merge_rules(existing, rules, 2u, out, out_cap, max_len, out_len, out_changed);
}

/*
 * Opt-in Round f43 RUCA merge:
 *   Appends /private/bootstrap/lib/libhakios.ruca.dylib strictly for:
 *     MobileSafari, SafariViewService, com.apple.WebKit.Networking,
 *     nsurlsessiond, Sileo, ruca_selftest
 *   Preserves all existing groups (libprefs27, libwall27, libhakios-replay,
 *   libvayu-preboot, etc.) intact and enforces strict max_len cap (4095 B).
 */
static inline int
veim_merge_ruca_only(const char *existing, char *out, size_t out_cap, size_t max_len,
    size_t *out_len, int *out_changed)
{
    const struct veim_rule rules[1] = {
        { VEIM_LIB_RUCA, VEIM_BASE_RUCA, VEIM_RUCA_TARGETS, VEIM_RUCA_TARGET_COUNT }
    };
    return veim_merge_rules(existing, rules, 1u, out, out_cap, max_len, out_len, out_changed);
}

/*
 * Minimal fallback merge (Preferences About shim only) for stock 512 B kernels when
 * existing + full replay list exceeds 511 B. Still enforces strict cap with zero truncation.
 */
static inline int
veim_merge_prefs_only(const char *existing, char *out, size_t out_cap, size_t max_len,
    size_t *out_len, int *out_changed)
{
    const struct veim_rule rules[1] = {
        { VEIM_LIB_PREFS27, VEIM_BASE_PREFS27, VEIM_PREFS27_TARGETS, 1u }
    };
    return veim_merge_rules(existing, rules, 1u, out, out_cap, max_len, out_len, out_changed);
}

/*
 * Validate that a merged kern.exec_inject string is clean:
 *   - non-NULL, length <= max_len
 *   - zero commas (all spaces canonicalized for kern_exec.c:6955)
 *   - no leading/trailing ';' or double ";;"
 */
static inline bool
veim_is_valid_output(const char *s, size_t max_len)
{
    size_t len;

    if (s == NULL) return false;
    len = veim_strlen(s);
    if (len > max_len) return false;
    if (len == 0) return true;
    if (s[0] == ';' || s[len - 1u] == ';') return false;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == ',' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n') return false;
        if (s[i] == ';' && i + 1u < len && s[i + 1u] == ';') return false;
    }
    return true;
}

/*
 * Check whether `proc` would receive `lib_basename` under kern_exec.c's exact matching rules
 * (space-separated tokens inside ';'-delimited groups).
 */
static inline bool
veim_would_inject(const char *conf, const char *lib_basename, const char *proc)
{
    const char *p;
    size_t plen, blen;

    if (conf == NULL || lib_basename == NULL || proc == NULL) return false;
    plen = veim_strlen(proc);
    blen = veim_strlen(lib_basename);
    if (plen == 0 || blen == 0) return false;

    p = conf;
    while (*p != '\0') {
        const char *lib;
        size_t lib_len;
        bool lib_ok = false;

        while (*p == ' ' || *p == ';') p++;
        if (*p == '\0') break;
        lib = p;
        while (*p != '\0' && *p != ' ' && *p != ';') p++;
        lib_len = (size_t)(p - lib);
        if ((lib_len == blen && veim_memeq(lib, lib_basename, blen)) ||
            (lib_len > blen && lib[lib_len - blen - 1u] == '/' &&
             veim_memeq(lib + (lib_len - blen), lib_basename, blen))) {
            lib_ok = true;
        }
        while (*p == ' ') {
            const char *word = ++p;
            while (*p != '\0' && *p != ' ' && *p != ';') p++;
            if (lib_ok && (size_t)(p - word) == plen && veim_memeq(word, proc, plen)) {
                return true;
            }
        }
    }
    return false;
}

/*
 * Verify that `conf` NEVER injects libhakios.ruca.dylib into security/system-critical
 * daemons (trustd, securityd, launchd, SpringBoard, backboardd, keybagd, installd, or wildcard '*').
 */
static inline bool
veim_ruca_config_is_safe(const char *conf)
{
    if (conf == NULL) return true;
    for (size_t i = 0; i < VEIM_RUCA_FORBIDDEN_COUNT; i++) {
        if (veim_would_inject(conf, VEIM_BASE_RUCA, VEIM_RUCA_FORBIDDEN_TARGETS[i])) {
            return false;
        }
    }
    return true;
}

#endif /* VAYU_EXEC_INJECT_MERGE_H */

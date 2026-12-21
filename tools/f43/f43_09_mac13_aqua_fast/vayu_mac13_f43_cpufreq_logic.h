/*
 * vayu_mac13_f43_cpufreq_logic.h -- Pure C11/C++17 host-testable cpufreq busy-floor,
 * SM8150 OSM ladder direction, thermal/SDP safety cap, and mac13-f43 cmdline logic (Round F43-09).
 *
 * Mirrors bsd/dev/vayu_cpufreq.c in build:/mnt/rb3/hakios-spill/mac-f12/tree:
 *   - SM8150 OSM hardware LUT rows are ascending in frequency (row 0 = slowest 300 MHz,
 *     max row = fastest), though build_ladder() never assumes hardware row order.
 *   - build_ladder() constructs d->ladder_khz[0..steps-1] in STRICTLY DESCENDING order:
 *       step 0             == FASTEST (top->khz)
 *       step (d->steps-1)  == SLOWEST (e.g. 300/710/825 MHz)
 *   - Therefore, in governor_prop_sample(), smaller step index == FASTER clock!
 *     Clamping a floor MUST use min(want, floor_step), i.e. `if (bf < want) want = bf;`.
 *   - Opt-in cpufreq_busy_floor=N (MHz, default 0 = off): when busy_floor_khz != 0 and
 *     most >= 50 (GOVERNOR_BUSY_TOP), clamps want = min(want, ladder_step_for(d, busy_floor_khz))
 *     EVEN WHEN hakios_display_frames() == 0, preventing cold WindowServer shader compilation
 *     from getting stuck at idle clocks before the first Aqua frame is presented.
 *   - Thermal throttle, SDP hold, and screen-off hold remain enforced unconditionally via
 *     wanted_row() comparing d->ladder_khz[step] < d->khz[effective_level(domain)].
 *
 * Zero floats, zero external dependencies, C11 and C++17 clean under -Wall -Wextra -Werror.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef VAYU_MAC13_F43_CPUFREQ_LOGIC_H
#define VAYU_MAC13_F43_CPUFREQ_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAYU_F43_OSM_DOMAINS           3u
#define VAYU_F43_OSM_ROWS              40u
#define VAYU_F43_OSM_SINGLE_CORE       1u
#define VAYU_F43_GOVERNOR_BUSY_TOP     50u
#define VAYU_F43_GOVERNOR_SATURATED    90u
#define VAYU_F43_GOVERNOR_SMOOTH_OLD   7u
#define VAYU_F43_BUSY_FLOOR_MIN_MHZ    300u
#define VAYU_F43_BUSY_FLOOR_MAX_MHZ    3000u
#define VAYU_F43_CMDLINE_LOADER_PREFIX 355u
#define VAYU_F43_CMDLINE_HARD_CAP      4095u
#define VAYU_F43_CMDLINE_SAFE_CAP      3950u

struct vayu_f43_osm_row {
    uint32_t index;
    uint32_t khz;
    uint32_t volt;
    uint32_t cores;
};

struct vayu_f43_domain {
    uint32_t row[3];                  /* thermal levels: 0=top, 1=~3/4, 2=slowest */
    uint32_t khz[3];
    bool managed;
    uint32_t steps;                   /* descending frequency ladder: 0=fastest, steps-1=slowest */
    uint32_t ladder_row[VAYU_F43_OSM_ROWS];
    uint32_t ladder_khz[VAYU_F43_OSM_ROWS];
};

struct vayu_f43_gov_cfg {
    bool prop;
    uint32_t head;                    /* default 125 */
    uint32_t up;                      /* default 1 */
    uint32_t down;                    /* default 3 */
    uint32_t dwell_ms;                /* default 300 */
    uint32_t boost_pct;               /* default 100 */
    bool boost_fix;                   /* cpufreq_touch_boost_fix=1 */
    uint32_t touch_boost_ms;          /* e.g. 1200 */
    uint32_t ui_floor;                /* cpufreq_ui_floor=1 */
    uint32_t ui_floor_ms;             /* default 200 */
    uint32_t busy_floor_khz;          /* cpufreq_busy_floor (MHz -> kHz, default 0) */
};

struct vayu_f43_gov_sample_in {
    uint32_t now_step;                /* current ladder step (0=fastest, steps-1=slowest) */
    uint32_t prev_share_x10;          /* previous smoothed share * 10 */
    uint32_t most_pct;                /* busiest core share in this domain [0..100] */
    uint64_t now_ns;
    bool touch_boost_active;
    bool display_off;
    uint32_t display_frames;          /* hakios_display_frames() */
    uint64_t ui_floor_until_ns;
    uint64_t pressure_until_ns;
};

struct vayu_f43_gov_sample_out {
    uint32_t share_x10;
    uint32_t share_pct;
    uint32_t raw_want_step;           /* before busy_floor clamp */
    uint32_t want_step;               /* final step after all clamps */
    uint32_t want_row;                /* hardware OSM row for want_step */
    uint32_t want_khz;                /* frequency for want_step */
    bool ui_floor_applied;
    bool busy_floor_applied;
    uint64_t ui_floor_until_ns;
};

/* Parse cpufreq_busy_floor (MHz, default 0 = disabled) into kHz with safe [300..3000] MHz clamping. */
static inline uint32_t
vayu_f43_parse_busy_floor_khz(uint32_t boot_arg_mhz)
{
    if (boot_arg_mhz == 0u) {
        return 0u;
    }
    if (boot_arg_mhz < VAYU_F43_BUSY_FLOOR_MIN_MHZ) {
        boot_arg_mhz = VAYU_F43_BUSY_FLOOR_MIN_MHZ;
    } else if (boot_arg_mhz > VAYU_F43_BUSY_FLOOR_MAX_MHZ) {
        boot_arg_mhz = VAYU_F43_BUSY_FLOOR_MAX_MHZ;
    }
    return boot_arg_mhz * 1000u;
}

/* Mirrors build_ladder() + thermal_rows() in bsd/dev/vayu_cpufreq.c:201-269. */
static inline bool
vayu_f43_build_domain(const struct vayu_f43_osm_row *table, uint32_t rows, bool turbo,
    struct vayu_f43_domain *d)
{
    struct vayu_f43_osm_row top = { 0, 0, 0, 0 };
    struct vayu_f43_osm_row mid = { 0, 0, 0, 0 };
    struct vayu_f43_osm_row low = { 0, UINT32_MAX, 0, 0 };
    uint32_t n = 0;

    if (table == NULL || d == NULL || rows == 0u) {
        return false;
    }
    if (rows > VAYU_F43_OSM_ROWS) {
        rows = VAYU_F43_OSM_ROWS;
    }
    memset(d, 0, sizeof(*d));

    for (uint32_t i = 0; i < rows; i++) {
        if (table[i].cores == VAYU_F43_OSM_SINGLE_CORE && !turbo) {
            continue;
        }
        if (table[i].khz > top.khz) {
            top = table[i];
        }
    }
    if (top.khz <= 300000u) {
        return false;
    }

    for (uint32_t i = 0; i < rows; i++) {
        if (table[i].cores == VAYU_F43_OSM_SINGLE_CORE && !turbo) {
            continue;
        }
        if (table[i].khz <= (top.khz / 4u) * 3u && table[i].khz > mid.khz) {
            mid = table[i];
        }
        if (table[i].khz < low.khz) {
            low = table[i];
        }
    }
    if (low.khz == UINT32_MAX) {
        low = top;
    }
    if (mid.khz == 0u) {
        mid = low;
    }
    d->row[0] = top.index;
    d->khz[0] = top.khz;
    d->row[1] = mid.index;
    d->khz[1] = mid.khz;
    d->row[2] = low.index;
    d->khz[2] = low.khz;

    for (uint32_t i = 0; i < rows; i++) {
        const struct vayu_f43_osm_row r = table[i];
        uint32_t at = 0;

        if ((r.cores == VAYU_F43_OSM_SINGLE_CORE && !turbo && r.index != top.index) || r.khz > top.khz) {
            continue;
        }
        for (at = 0; at < n && d->ladder_khz[at] > r.khz; at++) {
        }
        if (at < n && d->ladder_khz[at] == r.khz) {
            continue;
        }
        for (uint32_t j = n; j > at; j--) {
            d->ladder_khz[j] = d->ladder_khz[j - 1u];
            d->ladder_row[j] = d->ladder_row[j - 1u];
        }
        d->ladder_khz[at] = r.khz;
        d->ladder_row[at] = r.index;
        n++;
    }
    d->steps = (n != 0u && d->ladder_khz[0] == top.khz) ? n : 0u;
    d->managed = (d->steps >= 2u);
    return d->managed;
}

/*
 * Exact replica of ladder_step_for() in bsd/dev/vayu_cpufreq.c:982-991.
 * Returns the slowest ladder step (largest index) whose frequency >= khz,
 * or 0 (the fastest step) if even step 1 is below khz.
 */
static inline uint32_t
vayu_f43_ladder_step_for(const struct vayu_f43_domain *d, uint64_t khz)
{
    uint32_t step = 0u;

    if (d == NULL || d->steps == 0u) {
        return 0u;
    }
    for (uint32_t i = 1u; i < d->steps && d->ladder_khz[i] >= khz; i++) {
        step = i;
    }
    return step;
}

/*
 * Exact model of governor_prop_sample() want-step calculation in bsd/dev/vayu_cpufreq.c:998-1055
 * with F43-09 opt-in cpufreq_busy_floor clamp (runs even when hakios_display_frames() == 0).
 */
static inline bool
vayu_f43_prop_sample_want(const struct vayu_f43_domain *d, const struct vayu_f43_gov_cfg *cfg,
    const struct vayu_f43_gov_sample_in *in, struct vayu_f43_gov_sample_out *out)
{
    uint32_t now, want, share, share_x10;
    uint64_t target_khz;

    if (d == NULL || cfg == NULL || in == NULL || out == NULL || !d->managed || d->steps < 2u) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->ui_floor_until_ns = in->ui_floor_until_ns;

    if (in->most_pct * 10u > in->prev_share_x10) {
        share_x10 = in->most_pct * 10u;
    } else {
        share_x10 = (in->prev_share_x10 * VAYU_F43_GOVERNOR_SMOOTH_OLD +
            in->most_pct * 10u * (10u - VAYU_F43_GOVERNOR_SMOOTH_OLD)) / 10u;
    }
    share = (share_x10 + 5u) / 10u;
    now = (in->now_step < d->steps) ? in->now_step : (d->steps - 1u);

    if (share >= VAYU_F43_GOVERNOR_SATURATED) {
        target_khz = 2ULL * (uint64_t)d->ladder_khz[now];
    } else {
        target_khz = (uint64_t)d->ladder_khz[now] * (uint64_t)share / 100ULL * (uint64_t)cfg->head / 100ULL;
    }
    want = vayu_f43_ladder_step_for(d, target_khz);

    if (in->touch_boost_active) {
        uint64_t most_khz = (uint64_t)d->ladder_khz[0] * (uint64_t)cfg->boost_pct / 100ULL;
        uint32_t fl = d->steps - 1u;

        for (uint32_t i = 0; i < d->steps; i++) {
            if (d->ladder_khz[i] <= most_khz) {
                fl = i;
                break;
            }
        }
        if (fl < want) {
            want = fl;
        }
    }
    if (in->pressure_until_ns != 0u && in->now_ns < in->pressure_until_ns) {
        uint32_t pressure = vayu_f43_ladder_step_for(d, d->khz[1]);
        if (pressure < want) {
            want = pressure;
        }
    }
    if (cfg->ui_floor != 0u && !in->display_off) {
        bool active = (in->display_frames != 0u);
        if (active) {
            out->ui_floor_until_ns = in->now_ns + (uint64_t)cfg->ui_floor_ms * 1000000ULL;
        }
        if (active || (out->ui_floor_until_ns != 0u && in->now_ns < out->ui_floor_until_ns)) {
            uint32_t fl = vayu_f43_ladder_step_for(d, d->khz[1]);
            if (fl < want) {
                want = fl;
                out->ui_floor_applied = true;
            }
        }
    }

    out->raw_want_step = want;

    /* F43-09 busy floor: clamps want = min(want, ladder_step_for(d, busy_floor_khz)) even when display_frames == 0. */
    if (cfg->busy_floor_khz != 0u && in->most_pct >= VAYU_F43_GOVERNOR_BUSY_TOP) {
        uint32_t bf = vayu_f43_ladder_step_for(d, cfg->busy_floor_khz);
        if (bf < want) {
            want = bf;
            out->busy_floor_applied = true;
        }
    }

    out->share_x10 = share_x10;
    out->share_pct = share;
    out->want_step = want;
    out->want_row = d->ladder_row[want];
    out->want_khz = d->ladder_khz[want];
    return true;
}

/*
 * Mirrors effective_level() + wanted_row() in bsd/dev/vayu_cpufreq.c:875-930.
 * Guarantees thermal throttle, SDP hold, and screen_hold ALWAYS cap the final row.
 */
static inline uint32_t
vayu_f43_wanted_row(const struct vayu_f43_domain *d, bool gov_prop_on, uint32_t gov_step,
    uint32_t thermal_level, bool sdp_hold, bool screen_hold, uint32_t *khz_out)
{
    uint32_t level = thermal_level;
    uint32_t row, k;

    if (sdp_hold || screen_hold) {
        level = 2u;
    }
    if (level > 2u) {
        level = 2u;
    }
    row = d->row[level];
    k = d->khz[level];
    if (gov_prop_on && d->steps != 0u) {
        uint32_t step = (gov_step < d->steps) ? gov_step : (d->steps - 1u);
        if (d->ladder_khz[step] < k) {
            row = d->ladder_row[step];
            k = d->ladder_khz[step];
        }
    }
    if (khz_out != NULL) {
        *khz_out = k;
    }
    return row;
}

/* Touch boost hold conversion: verifies cpufreq_touch_boost_fix=1 fixes the 52x 19.2MHz vs ns bug. */
static inline uint64_t
vayu_f43_touch_boost_hold_ticks(uint32_t touch_boost_ms, bool boost_fix)
{
    if (boost_fix) {
        /* 19.2 MHz mach_absolute_time ticks: ms * 19200 */
        return (uint64_t)touch_boost_ms * 19200ULL;
    }
    /* Legacy bug: nanoseconds compared directly against 19.2 MHz ticks (~52.08x too long). */
    return (uint64_t)touch_boost_ms * 1000000ULL;
}

struct vayu_f43_cmdline_report {
    size_t payload_len;
    size_t total_with_prefix;
    uint32_t token_count;
    uint32_t duplicate_keys;
    bool under_hard_cap;
    bool under_safe_cap;
    bool has_touch_boost_fix;
    bool has_busy_floor_1500;
    bool has_metal_cc_220;
    bool has_union_eof_fix;
    bool has_mac_f42;
    bool has_forbidden_io_flag;       /* metal_trace / metal_log_file / metal_tex_stats */
    bool has_secret_or_dualsense;
};

static inline bool
vayu_f43_tok_eq(const char *tok, size_t len, const char *lit)
{
    size_t n = strlen(lit);
    return len == n && memcmp(tok, lit, n) == 0;
}

static inline bool
vayu_f43_key_eq(const char *tok, size_t key_len, const char *lit)
{
    size_t n = strlen(lit);
    return key_len == n && memcmp(tok, lit, n) == 0;
}

/* Validates mac13_f43_cmdline.txt length, required flags, removed I/O slowdown flags, duplicates, and hygiene. */
static inline bool
vayu_f43_validate_cmdline(const char *line, struct vayu_f43_cmdline_report *rep)
{
    const char *keys[256];
    size_t key_lens[256];
    uint32_t nkeys = 0u;
    const char *p = line;

    if (line == NULL || rep == NULL) {
        return false;
    }
    memset(rep, 0, sizeof(*rep));

    /* Trim trailing CR/LF/spaces for payload length check. */
    size_t raw_len = strlen(line);
    while (raw_len > 0u && (line[raw_len - 1u] == '\n' || line[raw_len - 1u] == '\r' || line[raw_len - 1u] == ' ')) {
        raw_len--;
    }
    rep->payload_len = raw_len;
    rep->total_with_prefix = raw_len + VAYU_F43_CMDLINE_LOADER_PREFIX;
    rep->under_hard_cap = (rep->total_with_prefix <= VAYU_F43_CMDLINE_HARD_CAP);
    rep->under_safe_cap = (rep->total_with_prefix <= VAYU_F43_CMDLINE_SAFE_CAP);

    const char *end = line + raw_len;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t')) {
            p++;
        }
        if (p >= end) {
            break;
        }
        const char *tok = p;
        while (p < end && *p != ' ' && *p != '\t') {
            p++;
        }
        size_t tlen = (size_t)(p - tok);
        const char *eq = (const char *)memchr(tok, '=', tlen);
        size_t klen = (eq != NULL) ? (size_t)(eq - tok) : tlen;

        rep->token_count++;
        for (uint32_t i = 0; i < nkeys; i++) {
            if (key_lens[i] == klen && memcmp(keys[i], tok, klen) == 0) {
                rep->duplicate_keys++;
                break;
            }
        }
        if (nkeys < 256u) {
            keys[nkeys] = tok;
            key_lens[nkeys] = klen;
            nkeys++;
        }

        if (vayu_f43_tok_eq(tok, tlen, "cpufreq_touch_boost_fix=1")) {
            rep->has_touch_boost_fix = true;
        } else if (vayu_f43_tok_eq(tok, tlen, "cpufreq_busy_floor=1500")) {
            rep->has_busy_floor_1500 = true;
        } else if (vayu_f43_tok_eq(tok, tlen, "metal_cc=220")) {
            rep->has_metal_cc_220 = true;
        } else if (vayu_f43_tok_eq(tok, tlen, "vayu_union_eof_fix=1")) {
            rep->has_union_eof_fix = true;
        } else if (vayu_f43_tok_eq(tok, tlen, "vayu_mac_f42=1")) {
            rep->has_mac_f42 = true;
        }

        if (vayu_f43_key_eq(tok, klen, "metal_trace") ||
            vayu_f43_key_eq(tok, klen, "metal_log_file") ||
            vayu_f43_key_eq(tok, klen, "metal_tex_stats")) {
            rep->has_forbidden_io_flag = true;
        }
        if (vayu_f43_key_eq(tok, klen, "wifi_psk") ||
            vayu_f43_key_eq(tok, klen, "wifi_pmk") ||
            vayu_f43_key_eq(tok, klen, "dualsense") ||
            vayu_f43_key_eq(tok, klen, "vayu_dualsense")) {
            rep->has_secret_or_dualsense = true;
        }
    }

    return rep->under_hard_cap &&
           rep->under_safe_cap &&
           rep->duplicate_keys == 0u &&
           rep->has_touch_boost_fix &&
           rep->has_busy_floor_1500 &&
           rep->has_metal_cc_220 &&
           rep->has_union_eof_fix &&
           rep->has_mac_f42 &&
           !rep->has_forbidden_io_flag &&
           !rep->has_secret_or_dualsense;
}

#ifdef __cplusplus
}
#endif

#endif /* VAYU_MAC13_F43_CPUFREQ_LOGIC_H */

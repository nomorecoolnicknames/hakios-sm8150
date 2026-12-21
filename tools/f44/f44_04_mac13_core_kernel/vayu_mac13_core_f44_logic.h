/*
 * vayu_mac13_core_f44_logic.h
 *
 * Pure C11 freestanding logic header for Round F44-04 (macOS 13.4 Core Kernel Fixes):
 *   1. SDP Hold CPU Unlock policy (vayu_cpufreq.c)
 *   2. IOBluetoothHCIUserClient 'BluT' 30s Heartbeat state machine (vayu.bt.dt.cpp)
 *   3. HakiosBattery deci-Kelvin temperature, TimeRemaining/AvgTimeToFull/AvgTimeToEmpty,
 *      and BatteryData health calculations (hakios.battery.cpp)
 *
 * Strictly opt-in behind boot-args (legacy behavior preserved by default).
 * Zero OS/libc dependencies; safe for both XNU kernel and host C11 ASan/UBSan tests.
 */
#ifndef VAYU_MAC13_CORE_F44_LOGIC_H
#define VAYU_MAC13_CORE_F44_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. SDP Hold CPU Unlock Policy (bsd/dev/vayu_cpufreq.c)
 * ============================================================================ */

#define VAYU_SDP_BELOW_DEFAULT          50u
#define VAYU_SDP_BELOW_MAX              95u
#define VAYU_SDP_HYST_PCT               5u
#define VAYU_SDP_ICL_STEP_MA            50u
#define VAYU_SDP_ICL_LIFT_MIN_MA        900u
#define VAYU_SDP_VBAT_LIFT_MV           3600u
#define VAYU_SDP_VBAT_EMERG_MV          3500u
#define VAYU_SDP_VBAT_MIN_VALID_MV      2500u
#define VAYU_SDP_VBAT_MAX_VALID_MV      5000u

typedef enum {
	VAYU_SDP_REASON_DISABLED = 0,
	VAYU_SDP_REASON_UNPLUGGED_OR_NON_SDP,
	VAYU_SDP_REASON_EMERG_LOW_VBAT,
	VAYU_SDP_REASON_ICL_LIFT,
	VAYU_SDP_REASON_LEGACY_HOLD,
	VAYU_SDP_REASON_LEGACY_RELEASE,
	VAYU_SDP_REASON_UNCHANGED,
} vayu_sdp_reason_t;

typedef struct {
	bool     sdp_on;        /* vayu_sdp_slow (default true) */
	uint32_t sdp_below;     /* vayu_sdp_below (default 50, clamped 0..95) */
	bool     sdp_icl_lift;  /* vayu_sdp_icl_lift (default false; opt-in F44) */
	bool     held;          /* current thermal.sdp_hold state */
	bool     plugged;       /* PM8150B USBIN_INT_RT_STS (0x213, 0x10) bit 4 */
	bool     sdp;           /* PM8150B APSD_RESULT_STATUS (0x213, 0x08) bit 0 */
	uint32_t percent;       /* monotonic SOC 0..100 */
	bool     icl_valid;     /* true if USBIN_ICL_CFG (0x213, 0x70) read OK */
	uint32_t icl_ma;        /* decoded ICL in mA (raw * 50) */
	bool     vbat_valid;    /* true if FG VBAT (0x241, 0xa0/a1) read OK & sane */
	uint32_t vbat_mv;       /* decoded battery voltage in mV */
} vayu_sdp_input_t;

typedef struct {
	bool              next_hold;
	vayu_sdp_reason_t reason;
} vayu_sdp_result_t;

static inline uint32_t
vayu_sdp_clamp_below(uint32_t below)
{
	return below > VAYU_SDP_BELOW_MAX ? VAYU_SDP_BELOW_MAX : below;
}

static inline uint32_t
vayu_sdp_decode_icl_ma(uint8_t raw_icl_cfg)
{
	return (uint32_t)raw_icl_cfg * VAYU_SDP_ICL_STEP_MA;
}

static inline bool
vayu_sdp_decode_vbat_mv(uint16_t raw_fg_vbat, uint32_t *out_mv)
{
	uint32_t mv = (uint32_t)(((uint64_t)raw_fg_vbat * 122070ULL) / 1000000ULL);
	if (mv > VAYU_SDP_VBAT_MIN_VALID_MV && mv < VAYU_SDP_VBAT_MAX_VALID_MV) {
		if (out_mv != NULL) {
			*out_mv = mv;
		}
		return true;
	}
	if (out_mv != NULL) {
		*out_mv = 0u;
	}
	return false;
}

static inline vayu_sdp_result_t
vayu_sdp_hold_eval(const vayu_sdp_input_t *in)
{
	vayu_sdp_result_t r;
	uint32_t below;

	r.next_hold = false;
	r.reason = VAYU_SDP_REASON_DISABLED;
	if (in == NULL || !in->sdp_on) {
		return r;
	}

	below = vayu_sdp_clamp_below(in->sdp_below);

	if (!in->plugged || !in->sdp) {
		r.next_hold = false;
		r.reason = VAYU_SDP_REASON_UNPLUGGED_OR_NON_SDP;
		return r;
	}

	/*
	 * Opt-in F44 ICL lift mode (vayu_sdp_icl_lift=1, default 0):
	 *   1. Emergency low-battery guard (vbat < 3500 mV) ALWAYS forces hold = true
	 *      to protect the cell from brownout even if ICL is raised or SOC >= sdp_below.
	 *   2. When vayu_chg_enable=1 has raised USBIN ICL >= 900 mA AND vbat >= 3600 mV,
	 *      lift SDP hold (hold = false) so cpufreq_busy_floor=1500 can run >= 1500 MHz.
	 *   3. In the 3500..3599 mV hysteresis band with ICL >= 900 mA, preserve prior hold
	 *      state unless SOC has risen above sdp_below + 5 (no chatter on transient load sag).
	 */
	if (in->sdp_icl_lift) {
		if (in->vbat_valid && in->vbat_mv < VAYU_SDP_VBAT_EMERG_MV) {
			r.next_hold = true;
			r.reason = VAYU_SDP_REASON_EMERG_LOW_VBAT;
			return r;
		}
		if (in->icl_valid && in->icl_ma >= VAYU_SDP_ICL_LIFT_MIN_MA &&
		    in->vbat_valid && in->vbat_mv >= VAYU_SDP_VBAT_LIFT_MV) {
			r.next_hold = false;
			r.reason = VAYU_SDP_REASON_ICL_LIFT;
			return r;
		}
		if (in->icl_valid && in->icl_ma >= VAYU_SDP_ICL_LIFT_MIN_MA &&
		    in->vbat_valid && !in->held) {
			/* vbat is in [3500, 3599] mV hysteresis band while already lifted: stay lifted */
			r.next_hold = false;
			r.reason = VAYU_SDP_REASON_UNCHANGED;
			return r;
		}
	}

	/* Legacy SOC threshold with 5% release hysteresis (preserved verbatim when sdp_icl_lift=0) */
	if (!in->held && in->percent < below) {
		r.next_hold = true;
		r.reason = VAYU_SDP_REASON_LEGACY_HOLD;
	} else if (in->held && in->percent >= below + VAYU_SDP_HYST_PCT) {
		r.next_hold = false;
		r.reason = VAYU_SDP_REASON_LEGACY_RELEASE;
	} else {
		r.next_hold = in->held;
		r.reason = VAYU_SDP_REASON_UNCHANGED;
	}
	return r;
}

/*
 * Mirrors effective_level() in bsd/dev/vayu_cpufreq.c:876-884.
 * Thermal throttle (thermal_level from vayu_thermal_hot) and screen_hold ALWAYS apply.
 */
static inline uint32_t
vayu_sdp_effective_level(uint32_t thermal_level, uint32_t gov_level,
    bool sdp_hold, bool screen_hold)
{
	uint32_t level = thermal_level;

	if (sdp_hold || screen_hold) {
		level = 2u;
	}
	return gov_level > level ? gov_level : level;
}

/* ============================================================================
 * 2. Bluetooth 'BluT' Heartbeat State Machine (iokit/Kernel/vayu.bt.dt.cpp)
 * ============================================================================ */

#define VAYU_BT_NOTIFY_SLOTS            4u
#define VAYU_BT_NOTIFY_TYPE_BLUT        0x426c7554u  /* 'BluT' */
#define VAYU_BT_HB_PERIOD_DEFAULT_MS    30000u
#define VAYU_BT_HB_PERIOD_MIN_MS        1000u
#define VAYU_BT_HB_PERIOD_MAX_MS        60000u
#define VAYU_BT_HB_MAX_CONSEC_ERRS      8u

#define VAYU_BT_HB_MODE_OFF             0u
#define VAYU_BT_HB_MODE_DATAQUEUE       1u  /* mach_msg_header_t, msgh_id = 0 (IODataQueue style) */
#define VAYU_BT_HB_MODE_BLUT_ID         2u  /* mach_msg_header_t, msgh_id = 'BluT' (0x426c7554) */
#define VAYU_BT_HB_MODE_OSNOTIFY        3u  /* OSNotificationHeader64, msgh_id = 53 */

typedef enum {
	VAYU_BT_SEND_OK = 0,
	VAYU_BT_SEND_TIMED_OUT,      /* queue full: non-fatal, notification already queued */
	VAYU_BT_SEND_INVALID_DEST,   /* dead Mach port: stop immediately */
	VAYU_BT_SEND_OTHER_ERR,      /* bounded retry up to VAYU_BT_HB_MAX_CONSEC_ERRS */
} vayu_bt_send_status_t;

typedef struct {
	uint32_t mode;
	uint32_t period_ms;
	bool     closing;
	bool     timer_armed;
	bool     used[VAYU_BT_NOTIFY_SLOTS];
	uint32_t types[VAYU_BT_NOTIFY_SLOTS];
	uint64_t ports[VAYU_BT_NOTIFY_SLOTS];     /* opaque non-zero handle representing mach_port_t */
	uint64_t refcons[VAYU_BT_NOTIFY_SLOTS];
	uint32_t sent_count;
	uint32_t consec_errs;
	uint32_t total_errs;
	uint32_t ports_acquired;
	uint32_t ports_released;
} vayu_bt_hb_state_t;

typedef struct {
	bool     should_send;
	bool     should_rearm;
	uint64_t target_port;
	uint64_t target_refcon;
	uint32_t msgh_id;
	uint32_t period_ms;
} vayu_bt_hb_tick_plan_t;

static inline uint32_t
vayu_bt_hb_clamp_period_ms(uint32_t ms)
{
	if (ms == 0u) {
		return VAYU_BT_HB_PERIOD_DEFAULT_MS;
	}
	if (ms < VAYU_BT_HB_PERIOD_MIN_MS) {
		return VAYU_BT_HB_PERIOD_MIN_MS;
	}
	if (ms > VAYU_BT_HB_PERIOD_MAX_MS) {
		return VAYU_BT_HB_PERIOD_MAX_MS;
	}
	return ms;
}

static inline uint32_t
vayu_bt_hb_msgh_id_for_mode(uint32_t mode)
{
	switch (mode) {
	case VAYU_BT_HB_MODE_BLUT_ID:  return VAYU_BT_NOTIFY_TYPE_BLUT;
	case VAYU_BT_HB_MODE_OSNOTIFY: return 53u; /* kOSNotificationMessageID */
	case VAYU_BT_HB_MODE_DATAQUEUE:
	default:                       return 0u;
	}
}

static inline void
vayu_bt_hb_init(vayu_bt_hb_state_t *st, uint32_t mode, uint32_t period_ms)
{
	if (st == NULL) {
		return;
	}
	st->mode = mode;
	st->period_ms = vayu_bt_hb_clamp_period_ms(period_ms);
	st->closing = false;
	st->timer_armed = false;
	for (uint32_t i = 0u; i < VAYU_BT_NOTIFY_SLOTS; i++) {
		st->used[i] = false;
		st->types[i] = 0u;
		st->ports[i] = 0u;
		st->refcons[i] = 0u;
	}
	st->sent_count = 0u;
	st->consec_errs = 0u;
	st->total_errs = 0u;
	st->ports_acquired = 0u;
	st->ports_released = 0u;
}

/*
 * Register or replace a notification port. Returns the old port handle that the
 * caller must release via releaseNotificationPort() outside the lock (0 if none).
 */
static inline uint64_t
vayu_bt_hb_register(vayu_bt_hb_state_t *st, uint64_t port, uint32_t type,
    uint64_t refcon, uint32_t *out_slot, bool *out_arm, bool *out_cancel)
{
	uint32_t slot = VAYU_BT_NOTIFY_SLOTS;
	uint64_t old_port = 0u;

	if (out_slot != NULL) {
		*out_slot = 0u;
	}
	if (out_arm != NULL) {
		*out_arm = false;
	}
	if (out_cancel != NULL) {
		*out_cancel = false;
	}
	if (st == NULL) {
		return 0u;
	}

	if (port != 0u) {
		st->ports_acquired++;
	}

	for (uint32_t i = 0u; i < VAYU_BT_NOTIFY_SLOTS; i++) {
		if (st->used[i] && st->types[i] == type) {
			slot = i;
			break;
		}
	}
	if (slot == VAYU_BT_NOTIFY_SLOTS) {
		for (uint32_t i = 0u; i < VAYU_BT_NOTIFY_SLOTS; i++) {
			if (!st->used[i]) {
				slot = i;
				break;
			}
		}
	}
	if (slot == VAYU_BT_NOTIFY_SLOTS) {
		slot = VAYU_BT_NOTIFY_SLOTS - 1u;
	}

	old_port = st->ports[slot];
	if (old_port != 0u) {
		st->ports_released++;
	}
	st->used[slot] = (port != 0u);
	st->types[slot] = type;
	st->ports[slot] = port;
	st->refcons[slot] = refcon;
	if (out_slot != NULL) {
		*out_slot = slot;
	}

	if (st->mode != VAYU_BT_HB_MODE_OFF && !st->closing && type == VAYU_BT_NOTIFY_TYPE_BLUT) {
		st->consec_errs = 0u;
		if (port != 0u) {
			st->timer_armed = true;
			if (out_arm != NULL) {
				*out_arm = true;
			}
		} else {
			st->timer_armed = false;
			if (out_cancel != NULL) {
				*out_cancel = true;
			}
		}
	}
	return old_port;
}

static inline vayu_bt_hb_tick_plan_t
vayu_bt_hb_prepare_tick(const vayu_bt_hb_state_t *st)
{
	vayu_bt_hb_tick_plan_t p;

	p.should_send = false;
	p.should_rearm = false;
	p.target_port = 0u;
	p.target_refcon = 0u;
	p.msgh_id = 0u;
	p.period_ms = VAYU_BT_HB_PERIOD_DEFAULT_MS;

	if (st == NULL || st->mode == VAYU_BT_HB_MODE_OFF || st->closing) {
		return p;
	}
	for (uint32_t i = 0u; i < VAYU_BT_NOTIFY_SLOTS; i++) {
		if (st->used[i] && st->types[i] == VAYU_BT_NOTIFY_TYPE_BLUT && st->ports[i] != 0u) {
			p.should_send = true;
			p.target_port = st->ports[i];
			p.target_refcon = st->refcons[i];
			p.msgh_id = vayu_bt_hb_msgh_id_for_mode(st->mode);
			p.period_ms = st->period_ms;
			return p;
		}
	}
	return p;
}

static inline bool
vayu_bt_hb_finish_tick(vayu_bt_hb_state_t *st, vayu_bt_send_status_t status)
{
	if (st == NULL || st->closing || st->mode == VAYU_BT_HB_MODE_OFF) {
		if (st != NULL) {
			st->timer_armed = false;
		}
		return false;
	}
	switch (status) {
	case VAYU_BT_SEND_OK:
	case VAYU_BT_SEND_TIMED_OUT:
		st->sent_count++;
		st->consec_errs = 0u;
		st->timer_armed = true;
		return true;
	case VAYU_BT_SEND_INVALID_DEST:
		st->total_errs++;
		st->consec_errs++;
		st->timer_armed = false;
		return false;
	case VAYU_BT_SEND_OTHER_ERR:
	default:
		st->total_errs++;
		st->consec_errs++;
		if (st->consec_errs >= VAYU_BT_HB_MAX_CONSEC_ERRS) {
			st->timer_armed = false;
			return false;
		}
		st->timer_armed = true;
		return true;
	}
}

/*
 * Idempotent teardown called from stop() / clientClose() / free().
 * Returns count of ports released during this call (exact 1:1 balance guaranteed).
 */
static inline uint32_t
vayu_bt_hb_teardown(vayu_bt_hb_state_t *st, bool release_ports)
{
	uint32_t released_now = 0u;

	if (st == NULL) {
		return 0u;
	}
	st->closing = true;
	st->timer_armed = false;
	if (release_ports) {
		for (uint32_t i = 0u; i < VAYU_BT_NOTIFY_SLOTS; i++) {
			if (st->ports[i] != 0u) {
				st->ports[i] = 0u;
				st->ports_released++;
				released_now++;
			}
			st->used[i] = false;
			st->types[i] = 0u;
			st->refcons[i] = 0u;
		}
	}
	return released_now;
}

/* ============================================================================
 * 3. Battery Temperature (deci-K), TimeRemaining & Health (hakios.battery.cpp)
 * ============================================================================ */

#define VAYU_BATT_TEMP_KELVIN_OFFSET_DK 2731
#define VAYU_BATT_TEMP_FALLBACK_DK      2981  /* 25.0 C = 298.1 K */
#define VAYU_BATT_TEMP_MIN_CENTIC       (-4000)
#define VAYU_BATT_TEMP_MAX_CENTIC       10000
#define VAYU_BATT_TIME_UNKNOWN          (-1)
#define VAYU_BATT_AVG_TIME_NA           65535u
#define VAYU_BATT_TIME_MAX_MIN          14400 /* 10 days cap */
#define VAYU_BATT_MIN_CURRENT_UA        10000 /* 10 mA deadband */
#define VAYU_BATT_DESIGN_DEFAULT_MAH    5160u

typedef struct {
	int32_t  time_remaining_min;   /* setTimeRemaining(): -1 unknown, 0 full, 1..14400 min */
	uint32_t avg_time_to_full;     /* AvgTimeToFull: 0..14400 min, or 65535 N/A */
	uint32_t avg_time_to_empty;    /* AvgTimeToEmpty: 0..14400 min, or 65535 N/A */
} vayu_batt_times_t;

/*
 * Convert centi-Celsius (e.g. 3300 = 33.00 C) to AppleSmartBattery deci-Kelvin:
 *   deciK = (centiC / 10) + 2731  (e.g. 3300 -> 3061 = 306.1 K).
 * Out-of-range / sentinel values (e.g. -27300) fall back to 2981 (25.0 C).
 */
static inline int32_t
vayu_batt_temp_centic_to_dk(int32_t temp_centic)
{
	if (temp_centic < VAYU_BATT_TEMP_MIN_CENTIC || temp_centic > VAYU_BATT_TEMP_MAX_CENTIC) {
		return VAYU_BATT_TEMP_FALLBACK_DK;
	}
	return (temp_centic / 10) + VAYU_BATT_TEMP_KELVIN_OFFSET_DK;
}

static inline vayu_batt_times_t
vayu_batt_calc_times(int32_t percent, bool external, int32_t status,
    int32_t current_ua, int32_t charge_uah, int32_t full_uah, int32_t design_uah)
{
	vayu_batt_times_t out;
	int64_t design_u, full_u, cur_u;
	bool fully_charged;
	bool charging;

	out.time_remaining_min = VAYU_BATT_TIME_UNKNOWN;
	out.avg_time_to_full = VAYU_BATT_AVG_TIME_NA;
	out.avg_time_to_empty = VAYU_BATT_AVG_TIME_NA;

	if (percent < 0) {
		percent = 0;
	} else if (percent > 100) {
		percent = 100;
	}

	fully_charged = external && (status == 4 || percent >= 100);
	charging = external && (status == 1);

	if (fully_charged) {
		out.time_remaining_min = 0;
		out.avg_time_to_full = 0u;
		out.avg_time_to_empty = VAYU_BATT_AVG_TIME_NA;
		return out;
	}

	design_u = design_uah > 0 ? (int64_t)design_uah : (int64_t)VAYU_BATT_DESIGN_DEFAULT_MAH * 1000LL;
	full_u = full_uah > 0 ? (int64_t)full_uah : design_u;
	cur_u = charge_uah > 0 ? (int64_t)charge_uah : (full_u * (int64_t)percent) / 100LL;
	if (cur_u < 0) {
		cur_u = 0;
	} else if (cur_u > full_u) {
		cur_u = full_u;
	}

	if (charging) {
		if (current_ua >= VAYU_BATT_MIN_CURRENT_UA) {
			int64_t rem_u = full_u - cur_u;
			int64_t cur64 = (int64_t)current_ua;
			int64_t mins = (rem_u > 0) ? ((rem_u * 60LL + cur64 / 2LL) / cur64) : 0LL;
			if (rem_u > 0 && mins < 1LL) {
				mins = 1LL;
			}
			if (mins > VAYU_BATT_TIME_MAX_MIN) {
				mins = VAYU_BATT_TIME_MAX_MIN;
			}
			out.time_remaining_min = (int32_t)mins;
			out.avg_time_to_full = (uint32_t)mins;
			out.avg_time_to_empty = VAYU_BATT_AVG_TIME_NA;
		}
		return out;
	}

	/* Discharging (or plugged in with net drain while not in charge phase) */
	if (!external && current_ua <= -VAYU_BATT_MIN_CURRENT_UA) {
		int64_t drain_u = -(int64_t)current_ua;
		int64_t mins = (cur_u > 0) ? ((cur_u * 60LL + drain_u / 2LL) / drain_u) : 0LL;
		if (cur_u > 0 && mins < 1LL) {
			mins = 1LL;
		}
		if (mins > VAYU_BATT_TIME_MAX_MIN) {
			mins = VAYU_BATT_TIME_MAX_MIN;
		}
		out.time_remaining_min = (int32_t)mins;
		out.avg_time_to_empty = (uint32_t)mins;
		out.avg_time_to_full = VAYU_BATT_AVG_TIME_NA;
	}
	return out;
}

static inline const char *
vayu_batt_health_condition(uint32_t full_mah, uint32_t design_mah, uint32_t perm_failure)
{
	if (perm_failure != 0u) {
		return "Permanent Failure";
	}
	if (design_mah > 0u && full_mah > 0u && (uint64_t)full_mah * 100ULL < (uint64_t)design_mah * 80ULL) {
		return "Check Battery";
	}
	return "Normal";
}

#ifdef __cplusplus
}
#endif

#endif /* VAYU_MAC13_CORE_F44_LOGIC_H */

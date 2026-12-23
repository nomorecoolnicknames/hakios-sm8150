/*
 * vayu_mac13_f46_14_logic.h -- Freestanding C11 logic header for F46-14
 *
 * Covers pure, host-testable policy & validation logic for POCO X3 Pro (vayu, SM8150, mac-f12):
 *   1. R46-03 P0-2: bluetoothd libbt_mac_kc.f46.dylib non-interactive lazy init,
 *      BT_HCI_TRANSPORT rewrite, fallback OSStatus classification, and Mach-O/codesign audit.
 *   2. R46-03 P0-5: mac-f12 config/Makefile BCM2837 kextsymboltool (-sect + temp output) policy.
 *   3. R46-05 P0-2: vayu_en2_isolate=1 (default 0) USB CDC-ECM en2 default-route suppression.
 *   4. R46-05 P0-4: vayu_chg_sdp_cap=1 (default 0) PM8150B SMB5 APSD SDP 500 mA cap policy.
 *   5. R46-05 P1-1: vayu_cpufreq.c touch_boost_ms parse-before-governor_power_init & screen_off hold.
 *   6. R46-03 P1-5: vayu-wifi-up desktoppicture.db & launchpad/db ownership repair predicates.
 *
 * Strictly freestanding: uses only <stdbool.h>, <stddef.h>, <stdint.h>.
 * Zero secrets, zero DualSense/gamepad logic, zero blind PMIC writes.
 */
#ifndef VAYU_MAC13_F46_14_LOGIC_H
#define VAYU_MAC13_F46_14_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Tiny freestanding string helpers ---- */

static inline bool
vayu_f46_14_streq(const char *a, const char *b)
{
	if (a == NULL || b == NULL) {
		return false;
	}
	while (*a != '\0' && *b != '\0') {
		if (*a != *b) {
			return false;
		}
		a++;
		b++;
	}
	return *a == *b;
}

static inline bool
vayu_f46_14_contains(const char *haystack, const char *needle)
{
	if (haystack == NULL || needle == NULL) {
		return false;
	}
	if (*needle == '\0') {
		return true;
	}
	for (const char *h = haystack; *h != '\0'; h++) {
		const char *p = h;
		const char *q = needle;
		while (*p != '\0' && *q != '\0' && *p == *q) {
			p++;
			q++;
		}
		if (*q == '\0') {
			return true;
		}
	}
	return false;
}

/* ============================================================================
 * 1. R46-03 P0-2: bluetoothd libbt_mac_kc.f46.dylib logic & Mach-O invariants
 * ============================================================================ */

enum {
	VAYU_F46_14_KC_ERR_OK                   = 0,
	VAYU_F46_14_KC_ERR_IO                   = -36,
	VAYU_F46_14_KC_ERR_PARAM                = -50,
	VAYU_F46_14_KC_ERR_USER_CANCELED        = -128,
	VAYU_F46_14_KC_ERR_NOT_AVAILABLE        = -25291,
	VAYU_F46_14_KC_ERR_AUTH_FAILED          = -25293,
	VAYU_F46_14_KC_ERR_NO_SUCH_KEYCHAIN     = -25294,
	VAYU_F46_14_KC_ERR_INVALID_KEYCHAIN     = -25295,
	VAYU_F46_14_KC_ERR_ITEM_NOT_FOUND       = -25300,
	VAYU_F46_14_KC_ERR_NO_DEFAULT_KEYCHAIN  = -25307,
	VAYU_F46_14_KC_ERR_INTERACTION_NOT_ALW  = -25308,
	VAYU_F46_14_KC_ERR_MISSING_ENTITLEMENT  = -34018
};

/*
 * Exact R46-03 P0-2 invariant:
 * Calling SecKeychainSetUserInteractionAllowed(false) inside __attribute__((constructor))
 * of a DYLD_INSERT_LIBRARIES dylib that does not link Foundation.framework triggers:
 *   Security!SecKeychainSetUserInteractionAllowed -> countLegacyAPI ->
 *   __countLegacyAPI_block_invoke -> +[NSString stringWithCString:encoding:] ->
 *   -[NSString initWithBytes:length:encoding:]: unrecognized selector sent to instance
 * BEFORE Foundation's static initializer runs, aborting bluetoothd at +0.1s (exit 134).
 *
 * Therefore:
 *   - in_ctor == true MUST NEVER call SecKeychainSetUserInteractionAllowed().
 *   - First SecItem* call after main() (in_ctor == false, !already_done) executes it once.
 */
static inline bool
vayu_f46_14_bt_kc_should_disable_ui(bool in_ctor, bool already_done)
{
	return !in_ctor && !already_done;
}

static inline bool
vayu_f46_14_bt_transport_needs_rewrite(const char *cur)
{
	if (cur == NULL || cur[0] == '\0') {
		return true;
	}
	return !vayu_f46_14_contains(cur, "/dev/cu.bluetooth");
}

static inline bool
vayu_f46_14_bt_kc_is_fallback_error(int32_t st)
{
	switch (st) {
	case VAYU_F46_14_KC_ERR_PARAM:
	case VAYU_F46_14_KC_ERR_NOT_AVAILABLE:
	case VAYU_F46_14_KC_ERR_MISSING_ENTITLEMENT:
	case VAYU_F46_14_KC_ERR_NO_SUCH_KEYCHAIN:
	case VAYU_F46_14_KC_ERR_INVALID_KEYCHAIN:
	case VAYU_F46_14_KC_ERR_NO_DEFAULT_KEYCHAIN:
	case VAYU_F46_14_KC_ERR_INTERACTION_NOT_ALW:
	case VAYU_F46_14_KC_ERR_AUTH_FAILED:
	case VAYU_F46_14_KC_ERR_USER_CANCELED:
	case VAYU_F46_14_KC_ERR_IO:
		return true;
	default:
		return false;
	}
}

static inline bool
vayu_f46_14_bt_kc_key_is_control(const char *key)
{
	if (key == NULL || key[0] == '\0') {
		return true;
	}
	if (key[1] == '_' && (key[0] == 'r' || key[0] == 'm' || key[0] == 'u')) {
		return true;
	}
	if (vayu_f46_14_streq(key, "v_Ref") ||
	    vayu_f46_14_streq(key, "v_PRef") ||
	    vayu_f46_14_streq(key, "nleg") ||
	    vayu_f46_14_streq(key, "musr") ||
	    vayu_f46_14_streq(key, "accc")) {
		return true;
	}
	return false;
}

static inline bool
vayu_f46_14_bt_kc_key_ignored_for_match(const char *key)
{
	if (vayu_f46_14_bt_kc_key_is_control(key)) {
		return true;
	}
	if (vayu_f46_14_streq(key, "v_Data") ||
	    vayu_f46_14_streq(key, "tomb") ||
	    vayu_f46_14_streq(key, "vwht") ||
	    vayu_f46_14_streq(key, "pdmn") ||
	    vayu_f46_14_streq(key, "agrp") ||
	    vayu_f46_14_streq(key, "sync") ||
	    vayu_f46_14_streq(key, "cdat") ||
	    vayu_f46_14_streq(key, "mdat")) {
		return true;
	}
	return false;
}

struct vayu_f46_14_macho_audit {
	bool     is_arm64;
	bool     is_dylib;
	bool     has_chained_fixups;
	bool     has_exports_trie;
	bool     has_legacy_dyld_info;
	bool     has_la_symbol_ptr;
	bool     has_init_offsets;
	bool     has_code_signature;
	bool     ctor_calls_sec_kc_ui;
	uint32_t cs_page_size;
	uint64_t file_size;
	uint16_t minos_major;
	uint16_t minos_minor;
};

static inline bool
vayu_f46_14_macho_audit_ok(const struct vayu_f46_14_macho_audit *m)
{
	if (m == NULL) {
		return false;
	}
	if (!m->is_arm64 || !m->is_dylib) {
		return false;
	}
	if (!m->has_chained_fixups || !m->has_exports_trie) {
		return false;
	}
	if (m->has_legacy_dyld_info || m->has_la_symbol_ptr) {
		return false;
	}
	if (!m->has_init_offsets || !m->has_code_signature) {
		return false;
	}
	if (m->ctor_calls_sec_kc_ui) {
		return false;
	}
	if (m->cs_page_size != 4096U) {
		return false;
	}
	if (m->file_size == 0U || (m->file_size % 16U) != 0U) {
		return false;
	}
	if (m->minos_major != 13U || m->minos_minor > 4U) {
		return false;
	}
	return true;
}

/* ============================================================================
 * 2. R46-03 P0-5: mac-f12 config/Makefile Private.symbolset BCM2837 fix
 * ============================================================================ */

static inline bool
vayu_f46_14_symbolset_use_sect(const char *machine_config)
{
	return vayu_f46_14_streq(machine_config, "BCM2837");
}

static inline const char *
vayu_f46_14_check_exports_output_path(const char *machine_config)
{
	if (vayu_f46_14_symbolset_use_sect(machine_config)) {
		return "$(TARGET)/check_all_exports.tmp";
	}
	return "/dev/null";
}

/*
 * Models kextsymboltool exit behavior:
 *   - Duplicate exported symbols ALWAYS fail (even with -sect).
 *   - Missing import symbols fail ONLY when require_imports is true (non-BCM2837).
 */
static inline bool
vayu_f46_14_kextsymbol_should_fail(bool require_imports,
                                   uint32_t num_removed_syms,
                                   uint32_t num_duplicate_syms)
{
	if (num_duplicate_syms > 0U) {
		return true;
	}
	return require_imports && (num_removed_syms > 0U);
}

/* ============================================================================
 * 3. R46-05 P0-2: vayu_en2_isolate=1 (default 0) in vayu_usbnet_ecm.c
 * ============================================================================ */

static inline bool
vayu_f46_14_en2_install_default_route(uint32_t vayu_en2_isolate_arg)
{
	return vayu_en2_isolate_arg == 0U;
}

static inline uint32_t
vayu_f46_14_en2_gateway_ipv4(uint32_t en2_ip_host_order)
{
	return (en2_ip_host_order & 0xffffff00U) | 1U;
}

/* ============================================================================
 * 4. R46-05 P0-4: vayu_chg_sdp_cap=1 (default 0) in hakios.battery.c
 * ============================================================================ */

#define VAYU_F46_14_CHG_APSD_SDP         (1U << 0)
#define VAYU_F46_14_CHG_APSD_HIGH_POWER  ((1U << 2) | (1U << 3) | (1U << 5) | (1U << 6))
#define VAYU_F46_14_CHG_STEP_MA          50U
#define VAYU_F46_14_CHG_MA_MIN           100U
#define VAYU_F46_14_CHG_MA_MAX           1500U
#define VAYU_F46_14_CHG_MA_DEFAULT       900U

/*
 * Read-gated SDP cap (ZERO new PMIC writes; prevents raising 0x21370 above UEFI 500 mA
 * when opt-in vayu_chg_sdp_cap=1 and APSD reports PC USB 2.0 SDP (0x1) or unsettled (0x0)
 * without any high-power bit: CDP=0x4, DCP=0x8, QC2=0x20, QC3=0x40).
 */
static inline bool
vayu_f46_14_chg_is_sdp_capped(bool sdp_cap_opt_in, uint8_t apsd)
{
	if (!sdp_cap_opt_in) {
		return false;
	}
	bool is_sdp_or_unsettled = ((apsd & VAYU_F46_14_CHG_APSD_SDP) != 0U) || (apsd == 0U);
	bool has_high_power = (apsd & VAYU_F46_14_CHG_APSD_HIGH_POWER) != 0U;
	return is_sdp_or_unsettled && !has_high_power;
}

static inline uint32_t
vayu_f46_14_chg_clamp_ma(uint32_t req_ma)
{
	uint32_t v = (req_ma == 0U) ? VAYU_F46_14_CHG_MA_DEFAULT : req_ma;
	if (v < VAYU_F46_14_CHG_MA_MIN) {
		v = VAYU_F46_14_CHG_MA_MIN;
	}
	if (v > VAYU_F46_14_CHG_MA_MAX) {
		v = VAYU_F46_14_CHG_MA_MAX;
	}
	return ((v + (VAYU_F46_14_CHG_STEP_MA / 2U)) / VAYU_F46_14_CHG_STEP_MA) *
	    VAYU_F46_14_CHG_STEP_MA;
}

/* ============================================================================
 * 5. R46-05 P1-1: vayu_cpufreq.c parse-order & screen_off hold
 * ============================================================================ */

struct vayu_f46_14_cpufreq_init_out {
	uint32_t touch_boost_ms;
	uint32_t logged_boost_fix_ms;
	bool     boost_fix_enabled;
	bool     screen_off_enabled;
	uint32_t screen_off_ms;
};

static inline struct vayu_f46_14_cpufreq_init_out
vayu_f46_14_cpufreq_init_resolve(uint32_t raw_boost_ms,
                                 uint32_t raw_boost_fix,
                                 uint32_t raw_screen_off,
                                 uint32_t raw_screen_off_ms)
{
	struct vayu_f46_14_cpufreq_init_out out;
	/* Parse & clamp touch_boost_ms BEFORE governor_power_init() logs it */
	out.touch_boost_ms = (raw_boost_ms > 5000U) ? 5000U : raw_boost_ms;
	out.boost_fix_enabled = (raw_boost_fix != 0U);
	out.logged_boost_fix_ms = out.boost_fix_enabled ? out.touch_boost_ms : 0U;
	out.screen_off_enabled = (raw_screen_off != 0U);
	out.screen_off_ms = (raw_screen_off_ms > 600000U) ? 600000U : raw_screen_off_ms;
	return out;
}

static inline bool
vayu_f46_14_cpufreq_screen_hold_active(bool screen_off_enabled,
                                       bool display_off,
                                       uint64_t now_ns,
                                       uint64_t display_off_at_ns,
                                       uint32_t screen_off_ms)
{
	if (!screen_off_enabled || !display_off) {
		return false;
	}
	if (now_ns < display_off_at_ns) {
		return false;
	}
	uint64_t threshold_ns = (uint64_t)screen_off_ms * 1000000ULL;
	return (now_ns - display_off_at_ns) >= threshold_ns;
}

/* ============================================================================
 * 6. R46-03 P1-5: desktoppicture.db & launchpad/db ownership repair
 * ============================================================================ */

static inline bool
vayu_f46_14_owner_needs_repair(bool set_owner,
                               uint32_t cur_uid,
                               uint32_t cur_gid,
                               uint32_t want_uid,
                               uint32_t want_gid)
{
	return set_owner && (cur_uid != want_uid || cur_gid != want_gid);
}

static inline bool
vayu_f46_14_is_dock_db_filename(const char *name)
{
	return vayu_f46_14_streq(name, "desktoppicture.db") ||
	    vayu_f46_14_streq(name, "desktoppicture.db-wal") ||
	    vayu_f46_14_streq(name, "desktoppicture.db-shm") ||
	    vayu_f46_14_streq(name, "desktoppicture.db-journal");
}

static inline bool
vayu_f46_14_is_launchpad_db_filename(const char *name)
{
	return vayu_f46_14_streq(name, "db") ||
	    vayu_f46_14_streq(name, "db-wal") ||
	    vayu_f46_14_streq(name, "db-shm") ||
	    vayu_f46_14_streq(name, "db-journal");
}

/*
 * Only repair user-owned /private/var/folders/<bucket>/<hash>/0 trees (uid >= 500),
 * never touching system/root buckets (e.g. zz, uid 0, daemon uids < 500).
 */
static inline bool
vayu_f46_14_is_desktop_user_uid(uint32_t uid)
{
	return uid >= 500U && uid < 65534U;
}

static inline bool
vayu_f46_14_valid_var_folder_bucket(const char *name)
{
	if (name == NULL || name[0] == '\0') {
		return false;
	}
	if (vayu_f46_14_streq(name, "zz") || vayu_f46_14_streq(name, ".") ||
	    vayu_f46_14_streq(name, "..")) {
		return false;
	}
	size_t n = 0;
	for (const char *p = name; *p != '\0'; p++, n++) {
		bool ok = (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9');
		if (!ok || n >= 2U) {
			return false;
		}
	}
	return n >= 1U && n <= 2U;
}

#ifdef __cplusplus
}
#endif

#endif /* VAYU_MAC13_F46_14_LOGIC_H */

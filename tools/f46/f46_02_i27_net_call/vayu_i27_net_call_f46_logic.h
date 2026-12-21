/*
 * vayu_i27_net_call_f46_logic.h — Pure C11 logic & invariants for HakiOS iOS 27 (vayu / SM8150)
 * Track F46-02:
 *   1. iOS 27 userland net_test (SCDynamicStore pdp_ip0 + PrimaryRank="First" + fail-closed
 *      Wi-Fi STA check + active stale Wi-Fi configd scrub + RFC1918 DNS guard).
 *   2. iOS 27 umbrella boot-arg resolution for net_test, ctshimd, apphangd, and
 *      vayu_launchd_merge (strictly opt-in, default OFF = 0, explicit =0 ALWAYS wins).
 *   3. Declarative iOS 27 LaunchDaemon registration & MachServices conflict specification for:
 *        - com.hakios.net_test  (/private/bootstrap/bin/net_test cell-net)
 *        - com.hakios.ctshimd   (/private/bootstrap/bin/ctshimd)
 *        - com.hakios.apphangd  (/private/bootstrap/bin/apphangd)
 *
 * Freestanding / XNU kernel / Objective-C userland / host test safe:
 *   - zero dynamic allocations, zero external I/O, zero secrets.
 */
#ifndef _VAYU_I27_NET_CALL_F46_LOGIC_H_
#define _VAYU_I27_NET_CALL_F46_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 0. Freestanding ASCII & Token-Bounded Boot-Arg Parser
 * ============================================================================ */

static inline bool
vayu_f46_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static inline size_t
vayu_f46_strlen(const char *s)
{
	size_t n = 0U;

	if (s == NULL) {
		return 0U;
	}
	while (s[n] != '\0') {
		n++;
	}
	return n;
}

static inline bool
vayu_f46_streq(const char *a, const char *b)
{
	size_t i = 0U;

	if (a == NULL || b == NULL) {
		return false;
	}
	while (a[i] != '\0' && b[i] != '\0') {
		if (a[i] != b[i]) {
			return false;
		}
		i++;
	}
	return a[i] == b[i];
}

/*
 * Finds the LAST token-bounded occurrence of "<key>=<u32>" in bootargs.
 * Returns true and stores the parsed value in *out_val if present and numeric;
 * never matches substrings like "my_<key>=1" or "<key>_extra=1".
 */
static inline bool
vayu_f46_bootarg_u32(const char *bootargs, const char *key, uint32_t *out_val)
{
	size_t blen, klen;
	bool found = false;
	uint32_t last_val = 0U;

	if (bootargs == NULL || key == NULL || key[0] == '\0') {
		return false;
	}
	blen = vayu_f46_strlen(bootargs);
	klen = vayu_f46_strlen(key);
	if (klen + 2U > blen) {
		return false;
	}
	for (size_t i = 0U; i + klen + 1U < blen; i++) {
		if (i > 0U && !vayu_f46_is_space(bootargs[i - 1U])) {
			continue;
		}
		bool match = true;
		for (size_t j = 0U; j < klen; j++) {
			if (bootargs[i + j] != key[j]) {
				match = false;
				break;
			}
		}
		if (!match || bootargs[i + klen] != '=') {
			continue;
		}
		size_t p = i + klen + 1U;
		uint32_t v = 0U;
		size_t digits = 0U;
		bool bad = false;
		while (p < blen && !vayu_f46_is_space(bootargs[p])) {
			char c = bootargs[p];
			if (c < '0' || c > '9') {
				bad = true;
				break;
			}
			if (v > 429496729U || (v == 429496729U && (uint32_t)(c - '0') > 5U)) {
				bad = true;
				break;
			}
			v = v * 10U + (uint32_t)(c - '0');
			digits++;
			p++;
		}
		if (!bad && digits > 0U) {
			found = true;
			last_val = v;
		}
	}
	if (found && out_val != NULL) {
		*out_val = last_val;
	}
	return found;
}

static inline bool
vayu_f46_bootarg_eq1(const char *bootargs, const char *key)
{
	uint32_t v = 0U;

	return vayu_f46_bootarg_u32(bootargs, key, &v) && v == 1U;
}

static inline bool
vayu_f46_bootarg_nonzero(const char *bootargs, const char *key)
{
	uint32_t v = 0U;

	return vayu_f46_bootarg_u32(bootargs, key, &v) && v != 0U;
}

/*
 * Explicit boot-arg always wins over umbrella implication (including explicit =0).
 */
static inline bool
vayu_f46_resolve_bool(const char *bootargs, const char *key, bool umbrella_implied)
{
	uint32_t v = 0U;

	if (vayu_f46_bootarg_u32(bootargs, key, &v)) {
		return v != 0U;
	}
	return umbrella_implied;
}

/* ============================================================================
 * 1. iOS 27 Umbrella Config Resolution (net_test, ctshimd, apphangd)
 * ============================================================================ */

struct vayu_f46_net_test_cfg {
	bool cell_configd;
	bool cell_failover;
	bool lte_fix;
	bool selftest;
	bool ntp_en;
	bool i27_umbrella_active;
};

/*
 * Resolves net_test cell-net configuration for both iOS 16.5 and iOS 27:
 *   - Default OFF (all false) when no cellular boot-args are passed.
 *   - On iOS 27: vayu_cell27=1 + (vayu_cell27_data=1 || vayu_cell27_outdoor=1)
 *     implies cell_configd=true and cell_failover=true without needing extra
 *     cmdline bytes, while explicit vayu_cell_configd=0 / vayu_cell_failover=0
 *     ALWAYS disables the respective feature.
 */
static inline struct vayu_f46_net_test_cfg
vayu_f46_resolve_net_test_cfg(const char *bootargs)
{
	struct vayu_f46_net_test_cfg c = { 0 };
	bool cell27;
	bool cell27_data;
	bool cell27_outdoor;
	bool i27_f43;
	bool i27_f38;
	bool f38;
	bool umbrella;

	if (bootargs == NULL) {
		return c;
	}
	cell27 = vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27");
	cell27_data = vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27_data");
	cell27_outdoor = vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27_outdoor");
	i27_f43 = vayu_f46_bootarg_nonzero(bootargs, "vayu_i27_f43");
	i27_f38 = vayu_f46_bootarg_nonzero(bootargs, "vayu_i27_f38");
	f38 = vayu_f46_bootarg_nonzero(bootargs, "vayu_f38");

	umbrella = cell27 && (cell27_data || cell27_outdoor);
	c.i27_umbrella_active = umbrella;
	c.cell_configd = vayu_f46_resolve_bool(bootargs, "vayu_cell_configd", umbrella);
	c.cell_failover = vayu_f46_resolve_bool(bootargs, "vayu_cell_failover", umbrella);
	c.lte_fix = vayu_f46_resolve_bool(bootargs, "vayu_lte_fix",
	    f38 || i27_f38 || i27_f43 || c.cell_failover);
	c.selftest = vayu_f46_bootarg_eq1(bootargs, "vayu_cell_selftest");
	c.ntp_en = vayu_f46_bootarg_eq1(bootargs, "vayu_cell_ntp");
	return c;
}

struct vayu_f46_ctshim_cfg {
	bool hotspot_fix;
	bool voice_f41;
};

static inline struct vayu_f46_ctshim_cfg
vayu_f46_resolve_ctshim_cfg(const char *bootargs)
{
	struct vayu_f46_ctshim_cfg c = { 0 };
	bool f38, f39, f41, hs, cell27, cell27_data, cell27_outdoor, i27_f43;

	if (bootargs == NULL) {
		return c;
	}
	f38 = vayu_f46_bootarg_nonzero(bootargs, "vayu_f38");
	f39 = vayu_f46_bootarg_nonzero(bootargs, "vayu_f39_net");
	f41 = vayu_f46_bootarg_nonzero(bootargs, "vayu_f41_conn");
	hs = vayu_f46_bootarg_nonzero(bootargs, "vayu_hotspot");
	cell27 = vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27");
	cell27_data = vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27_data");
	cell27_outdoor = vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27_outdoor");
	i27_f43 = vayu_f46_bootarg_nonzero(bootargs, "vayu_i27_f43");

	c.hotspot_fix = vayu_f46_resolve_bool(bootargs, "vayu_hotspot_fix",
	    f38 || f39 || f41 || i27_f43 || (cell27 && (cell27_data || cell27_outdoor)) || hs);
	c.voice_f41 = vayu_f46_resolve_bool(bootargs, "vayu_voice_f41",
	    i27_f43 || (cell27 && cell27_outdoor));
	return c;
}

struct vayu_f46_apphang_cfg {
	bool calls_fix;
	bool voice_f41;
};

static inline struct vayu_f46_apphang_cfg
vayu_f46_resolve_apphang_cfg(const char *bootargs)
{
	struct vayu_f46_apphang_cfg c = { 0 };
	bool f38, cell27, cell27_outdoor, i27_f43;

	if (bootargs == NULL) {
		return c;
	}
	f38 = vayu_f46_bootarg_nonzero(bootargs, "vayu_f38");
	cell27 = vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27");
	cell27_outdoor = vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27_outdoor");
	i27_f43 = vayu_f46_bootarg_nonzero(bootargs, "vayu_i27_f43");

	c.voice_f41 = vayu_f46_resolve_bool(bootargs, "vayu_voice_f41",
	    i27_f43 || (cell27 && cell27_outdoor));
	c.calls_fix = vayu_f46_resolve_bool(bootargs, "vayu_calls_fix",
	    f38 || c.voice_f41 || i27_f43 || (cell27 && cell27_outdoor));
	return c;
}

/* ============================================================================
 * 2. Fail-CLOSED Wi-Fi STA Link Evaluation for iOS 27 (kern.vayu_wifi_sta +
 *    ENOENT-only kernel SIOCGIFFLAGS(en0) fallback)
 * ============================================================================ */

#define VAYU_F46_IFF_UP_BIT       0x0001U
#define VAYU_F46_IFF_RUNNING_BIT  0x0040U

enum vayu_f46_wifi_sta_source {
	VAYU_F46_WIFI_SRC_SYSCTL_UP        = 1,
	VAYU_F46_WIFI_SRC_SYSCTL_DOWN      = 2,
	VAYU_F46_WIFI_SRC_SYSCTL_ERR_CLOSE = 3,
	VAYU_F46_WIFI_SRC_IF_RUNNING_UP    = 4,
	VAYU_F46_WIFI_SRC_IF_RUNNING_DOWN  = 5,
	VAYU_F46_WIFI_SRC_IF_ERR_CLOSE     = 6,
};

/*
 * Evaluates kernel Wi-Fi STA link state with strict FAIL-CLOSED semantics:
 *   1. If sysctlbyname("kern.vayu_wifi_sta") succeeded (sysctl_rc == 0):
 *      uses ONLY the parsed sysctl result (sysctl_state4_ok). Never falls back
 *      to interface flags when the sysctl is present!
 *   2. If sysctlbyname failed with ENOENT (sysctl_enoent == true — iOS 27
 *      vayu-shared kernels that have not yet exported kern.vayu_wifi_sta):
 *      checks kernel SIOCGIFFLAGS("en0"). Because F45-09 W2 syncs IFF_RUNNING
 *      with n->up in hakios.net.c, (IFF_UP | IFF_RUNNING) is kernel-authoritative.
 *      If SIOCGIFFLAGS fails or either flag is clear -> returns false (fail-CLOSED).
 *   3. Any other sysctl error (EPERM, EACCES, EFAULT, etc.) -> ALWAYS returns
 *      false (fail-CLOSED) even if en0 flags look up.
 */
static inline bool
vayu_f46_i27_wifi_sta_linked(int sysctl_rc, bool sysctl_enoent, bool sysctl_state4_ok,
    bool ifflags_ok, uint32_t en0_ifflags, enum vayu_f46_wifi_sta_source *out_src)
{
	if (sysctl_rc == 0) {
		if (sysctl_state4_ok) {
			if (out_src != NULL) {
				*out_src = VAYU_F46_WIFI_SRC_SYSCTL_UP;
			}
			return true;
		}
		if (out_src != NULL) {
			*out_src = VAYU_F46_WIFI_SRC_SYSCTL_DOWN;
		}
		return false;
	}
	if (!sysctl_enoent) {
		if (out_src != NULL) {
			*out_src = VAYU_F46_WIFI_SRC_SYSCTL_ERR_CLOSE;
		}
		return false;
	}
	if (!ifflags_ok) {
		if (out_src != NULL) {
			*out_src = VAYU_F46_WIFI_SRC_IF_ERR_CLOSE;
		}
		return false;
	}
	if ((en0_ifflags & (VAYU_F46_IFF_UP_BIT | VAYU_F46_IFF_RUNNING_BIT)) ==
	    (VAYU_F46_IFF_UP_BIT | VAYU_F46_IFF_RUNNING_BIT)) {
		if (out_src != NULL) {
			*out_src = VAYU_F46_WIFI_SRC_IF_RUNNING_UP;
		}
		return true;
	}
	if (out_src != NULL) {
		*out_src = VAYU_F46_WIFI_SRC_IF_RUNNING_DOWN;
	}
	return false;
}

/* ============================================================================
 * 3. iOS 27 LaunchDaemon Registration & MachServices Conflict Policy
 * ============================================================================ */

#define VAYU_F46_KEY_NET_TEST    "/System/Library/LaunchDaemons/com.hakios.net_test.plist"
#define VAYU_F46_KEY_CTSHIMD     "/System/Library/LaunchDaemons/com.hakios.ctshimd.plist"
#define VAYU_F46_KEY_APPHANGD    "/System/Library/LaunchDaemons/com.hakios.apphangd.plist"

#define VAYU_F46_LABEL_NET_TEST  "com.hakios.net_test"
#define VAYU_F46_LABEL_CTSHIMD   "com.hakios.ctshimd"
#define VAYU_F46_LABEL_APPHANGD  "com.hakios.apphangd"

#define VAYU_F46_BIN_NET_TEST    "/private/bootstrap/bin/net_test"
#define VAYU_F46_BIN_CTSHIMD     "/private/bootstrap/bin/ctshimd"
#define VAYU_F46_BIN_APPHANGD    "/private/bootstrap/bin/apphangd"

#define VAYU_F46_CONFLICT_COMMCENTER_KEY   "/System/Library/LaunchDaemons/com.apple.CommCenter.plist"
#define VAYU_F46_CONFLICT_COMMCENTER_LBL   "com.apple.CommCenter"
#define VAYU_F46_CONFLICT_CALLSERVICES_KEY "/System/Library/LaunchDaemons/com.apple.telephonyutilities.callservicesd.plist"
#define VAYU_F46_CONFLICT_CALLSERVICES_LBL "com.apple.telephonyutilities.callservicesd"

#define VAYU_F46_CTSHIMD_MACH_COUNT   2U
#define VAYU_F46_APPHANGD_MACH_COUNT 10U

static const char *const VAYU_F46_CTSHIMD_MACH_SERVICES[VAYU_F46_CTSHIMD_MACH_COUNT] = {
	"com.apple.commcenter.coretelephony.xpc",
	"com.apple.commcenter.xpc",
};

/*
 * Exact 10 TelephonyUtilities services matching apphangd.m:kNoServiceNames.
 * Deliberately excludes identityservicesd.* (owned by com.apple.identityservicesd)
 * and voip/voip.push so there is zero duplicate MachService ownership or error-only
 * client reconnect storm.
 */
static const char *const VAYU_F46_APPHANGD_MACH_SERVICES[VAYU_F46_APPHANGD_MACH_COUNT] = {
	"com.apple.telephonyutilities.callservicesdaemon.callcapabilities",
	"com.apple.telephonyutilities.callservicesdaemon.callstatecontroller",
	"com.apple.telephonyutilities.callservicesdaemon.callprovidermanager",
	"com.apple.telephonyutilities.callservicesdaemon.conversationmanager",
	"com.apple.telephonyutilities.callservicesdaemon.callhistorymanager",
	"com.apple.telephonyutilities.callservicesdaemon.callhistorycontroller",
	"com.apple.telephonyutilities.callservicesdaemon.momentscontroller",
	"com.apple.telephonyutilities.callservicesdaemon.reportingcontroller",
	"com.apple.telephonyutilities.callservicesdaemon.usernotificationprovider",
	"com.apple.telephonyutilities.callservicesdaemon.neighborhood-activities",
};

/*
 * Opt-in gate for vayu_launchd_merge cellular/voice daemon registration:
 *   - Default OFF (false) when no cellular/voice boot-args are set.
 *   - Enabled when vayu_cell27_daemons=1 OR (vayu_cell27=1 && any of
 *     vayu_cell27_data=1, vayu_cell27_outdoor=1, vayu_i27_f43=1,
 *     vayu_cell_configd=1, vayu_sms_real=1, vayu_voice_real=1).
 *   - Explicit vayu_cell27_daemons=0 ALWAYS disables registration.
 */
static inline bool
vayu_f46_launchd_daemons_enabled(const char *bootargs)
{
	bool cell27;
	bool any_cell_feature;

	if (bootargs == NULL) {
		return false;
	}
	cell27 = vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27");
	any_cell_feature =
	    vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27_data") ||
	    vayu_f46_bootarg_nonzero(bootargs, "vayu_cell27_outdoor") ||
	    vayu_f46_bootarg_nonzero(bootargs, "vayu_i27_f43") ||
	    vayu_f46_bootarg_nonzero(bootargs, "vayu_cell_configd") ||
	    vayu_f46_bootarg_nonzero(bootargs, "vayu_sms_real") ||
	    vayu_f46_bootarg_nonzero(bootargs, "vayu_voice_real");
	return vayu_f46_resolve_bool(bootargs, "vayu_cell27_daemons",
	    cell27 && any_cell_feature);
}

/*
 * Returns true if service_name is claimed by either com.hakios.ctshimd or
 * com.hakios.apphangd (used to detect and prevent duplicate MachServices ownership).
 */
static inline bool
vayu_f46_is_claimed_mach_service(const char *service_name)
{
	if (service_name == NULL || service_name[0] == '\0') {
		return false;
	}
	for (size_t i = 0U; i < VAYU_F46_CTSHIMD_MACH_COUNT; i++) {
		if (vayu_f46_streq(service_name, VAYU_F46_CTSHIMD_MACH_SERVICES[i])) {
			return true;
		}
	}
	for (size_t i = 0U; i < VAYU_F46_APPHANGD_MACH_COUNT; i++) {
		if (vayu_f46_streq(service_name, VAYU_F46_APPHANGD_MACH_SERVICES[i])) {
			return true;
		}
	}
	return false;
}

/*
 * Self-validates F46-02 MachService table invariants:
 *   - No NULL/empty entries
 *   - Zero duplicates within ctshimd, within apphangd, or across ctshimd/apphangd
 *   - Zero identityservicesd.* claims in apphangd
 * Returns 0 on pass, nonzero bitmask on error.
 */
static inline unsigned
vayu_f46_validate_mach_tables(void)
{
	unsigned err = 0U;

	for (size_t i = 0U; i < VAYU_F46_CTSHIMD_MACH_COUNT; i++) {
		if (VAYU_F46_CTSHIMD_MACH_SERVICES[i] == NULL ||
		    VAYU_F46_CTSHIMD_MACH_SERVICES[i][0] == '\0') {
			err |= (1U << 0);
		}
		for (size_t j = i + 1U; j < VAYU_F46_CTSHIMD_MACH_COUNT; j++) {
			if (vayu_f46_streq(VAYU_F46_CTSHIMD_MACH_SERVICES[i],
			    VAYU_F46_CTSHIMD_MACH_SERVICES[j])) {
				err |= (1U << 1);
			}
		}
	}
	for (size_t i = 0U; i < VAYU_F46_APPHANGD_MACH_COUNT; i++) {
		const char *s = VAYU_F46_APPHANGD_MACH_SERVICES[i];
		if (s == NULL || s[0] == '\0') {
			err |= (1U << 2);
			continue;
		}
		for (size_t j = i + 1U; j < VAYU_F46_APPHANGD_MACH_COUNT; j++) {
			if (vayu_f46_streq(s, VAYU_F46_APPHANGD_MACH_SERVICES[j])) {
				err |= (1U << 3);
			}
		}
		for (size_t k = 0U; k < VAYU_F46_CTSHIMD_MACH_COUNT; k++) {
			if (vayu_f46_streq(s, VAYU_F46_CTSHIMD_MACH_SERVICES[k])) {
				err |= (1U << 4);
			}
		}
		/* apphangd must never claim identityservicesd.* on iOS 27 */
		if (vayu_f46_strlen(s) >= 27U &&
		    s[0] == 'c' && s[10] == 'i' && s[11] == 'd' && s[12] == 'e') {
			err |= (1U << 5);
		}
	}
	return err;
}

#ifdef __cplusplus
}
#endif

#endif /* _VAYU_I27_NET_CALL_F46_LOGIC_H_ */

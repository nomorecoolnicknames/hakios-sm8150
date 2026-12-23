/*
 * vayu_i27_miremote_ls_f46_logic.h -- Pure freestanding C11 validation & state-machine logic
 * for Round f46 (Track F46-10):
 *   1. iOS 27 MiRemote.app bundle layout, Info.plist, /dev/vayu-ir, and arm64e PAC=0 validation.
 *   2. Bounded, non-stalling LaunchServices (lsd) registration FSM for uid 501 (mobile).
 *   3. LaunchDaemon plist safety validation (com.hakios.lsreg27.plist: no crash-loop, 0 MachServices).
 *   4. iOS 27 Settings -> General -> About (libprefs27.f46) policy resolver fixing the F42
 *      vayu_cell27=1 SEID/Postponement XPC stall bug and Liquid Glass visual polish flags.
 *
 * Strictly freestanding C11: depends ONLY on <stdbool.h>, <stddef.h>, <stdint.h> (zero libc,
 * zero ObjC, zero Apple SDK headers). Compiles cleanly with:
 *   gcc/clang -std=c11 -ffreestanding -O2 -Wall -Wextra -Werror -Wshadow -Wconversion
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef VAYU_I27_MIREMOTE_LS_F46_LOGIC_H
#define VAYU_I27_MIREMOTE_LS_F46_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * Canonical constants
 * ========================================================================= */

#define VMLS_BUNDLE_ID              "com.hakios.miremote"
#define VMLS_APP_DIR                "/Applications/MiRemote.app"
#define VMLS_EXEC_NAME              "MiRemote"
#define VMLS_APP_EXEC_PATH          "/Applications/MiRemote.app/MiRemote"
#define VMLS_APP_INFO_PLIST         "/Applications/MiRemote.app/Info.plist"
#define VMLS_APP_CODE_RESOURCES     "/Applications/MiRemote.app/_CodeSignature/CodeResources"
#define VMLS_APP_ICON_2X            "AppIcon60x60@2x.png"
#define VMLS_APP_ICON_3X            "AppIcon60x60@3x.png"
#define VMLS_CATEGORY_PREFIX        "public.app-category."
#define VMLS_CATEGORY_UTILITIES     "public.app-category.utilities"
#define VMLS_PACKAGE_TYPE_APPL      "APPL"
#define VMLS_IR_DEV_PATH            "/dev/vayu-ir"
#define VMLS_PREBOOT_DONE_PATH      "/tmp/.vayu_preboot.done"

#define VMLS_LSREG_BIN_PATH         "/private/bootstrap/bin/vayu_lsreg"
#define VMLS_LSREG_LABEL            "com.hakios.lsreg27"
#define VMLS_LSREG_PLIST_KEY        "/System/Library/LaunchDaemons/com.hakios.lsreg27.plist"
#define VMLS_LSREG_LOG_PATH         "/private/var/tmp/vayu-lsreg27.log"
#define VMLS_LSREG_COMM             "vayu_lsreg"

#define VMLS_MOBILE_UID             501u
#define VMLS_MOBILE_GID             501u

/* Bounded retry & boot-stall prevention limits */
#define VMLS_INIT_SETTLE_SEC        12u
#define VMLS_PREBOOT_WAIT_MAX_SEC   15u
#define VMLS_MAX_ATTEMPTS           6u
#define VMLS_BACKOFF_MIN_SEC        5u
#define VMLS_BACKOFF_MAX_SEC        15u
#define VMLS_TOTAL_BUDGET_SEC       90u
#define VMLS_MAX_FSM_STEPS          128u

/* Icon geometry bounds (60pt @2x = 120x120, @3x = 180x180) */
#define VMLS_ICON_2X_PX             120u
#define VMLS_ICON_3X_PX             180u
#define VMLS_ICON_MIN_BYTES         128u
#define VMLS_EXEC_MIN_BYTES         4096u

/* =========================================================================
 * Freestanding string helpers (no <string.h> / <stdlib.h> required)
 * ========================================================================= */

static inline bool
vmls_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static inline size_t
vmls_strlen(const char *s)
{
	size_t n = 0u;
	if (s == NULL) return 0u;
	while (s[n] != '\0') n++;
	return n;
}

static inline int
vmls_strcmp(const char *a, const char *b)
{
	size_t i = 0u;
	if (a == NULL && b == NULL) return 0;
	if (a == NULL) return -1;
	if (b == NULL) return 1;
	while (a[i] != '\0' && a[i] == b[i]) i++;
	return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
}

static inline bool
vmls_starts_with(const char *s, const char *prefix)
{
	size_t i = 0u;
	if (s == NULL || prefix == NULL) return false;
	while (prefix[i] != '\0') {
		if (s[i] != prefix[i]) return false;
		i++;
	}
	return true;
}

static inline bool
vmls_contains(const char *hay, const char *needle)
{
	size_t hlen, nlen, i, j;
	if (hay == NULL || needle == NULL) return false;
	nlen = vmls_strlen(needle);
	if (nlen == 0u) return true;
	hlen = vmls_strlen(hay);
	if (nlen > hlen) return false;
	for (i = 0u; i + nlen <= hlen; i++) {
		for (j = 0u; j < nlen && hay[i + j] == needle[j]; j++) {
		}
		if (j == nlen) return true;
	}
	return false;
}

static inline bool
vmls_parse_signed_int(const char *s, size_t len, int32_t *out)
{
	size_t i = 0u;
	bool neg = false;
	uint64_t acc = 0u;
	if (s == NULL || len == 0u || out == NULL) return false;
	if (s[0] == '-') {
		neg = true;
		i = 1u;
	} else if (s[0] == '+') {
		i = 1u;
	}
	if (i >= len) return false;
	for (; i < len; i++) {
		if (s[i] < '0' || s[i] > '9') return false;
		acc = acc * 10u + (uint64_t)(s[i] - '0');
		if (acc > 0x7fffffffULL) return false;
	}
	*out = neg ? -(int32_t)acc : (int32_t)acc;
	return true;
}

/* =========================================================================
 * Strict whitespace token-boundary last-wins boot-arg parser
 * ========================================================================= */

static inline bool
vmls_bootarg_get_int(const char *bootargs, const char *key, int32_t *out_val)
{
	size_t klen;
	const char *p;
	bool found = false;
	int32_t last = 0;

	if (out_val != NULL) *out_val = 0;
	if (bootargs == NULL || key == NULL) return false;
	klen = vmls_strlen(key);
	if (klen == 0u) return false;

	p = bootargs;
	while (*p != '\0') {
		const char *tok;
		size_t tlen;
		while (*p != '\0' && vmls_is_space(*p)) p++;
		if (*p == '\0') break;
		tok = p;
		while (*p != '\0' && !vmls_is_space(*p)) p++;
		tlen = (size_t)(p - tok);

		if (tlen > klen + 1u && tok[klen] == '=') {
			bool match = true;
			size_t i;
			for (i = 0u; i < klen; i++) {
				if (tok[i] != key[i]) {
					match = false;
					break;
				}
			}
			if (match) {
				int32_t v = 0;
				if (vmls_parse_signed_int(tok + klen + 1u, tlen - klen - 1u, &v)) {
					last = v;
					found = true;
				}
			}
		}
	}
	if (found && out_val != NULL) *out_val = last;
	return found;
}

/*
 * Opt-in gate for com.hakios.lsreg27 daemon:
 *   - Explicit vayu_lsreg27=0 ALWAYS disables (highest precedence).
 *   - Explicit vayu_lsreg27=1 ALWAYS enables.
 *   - Umbrella vayu_i27_f46=1 enables (unless vayu_lsreg27=0).
 *   - Automatic daily pairing: vayu_preboot=1 AND (vayu_ir27=1 OR vayu_ir=1).
 *   - Otherwise OFF (default 0).
 */
static inline bool
vmls_lsreg_enabled(const char *bootargs)
{
	int32_t v = 0;
	int32_t pb = 0, ir27 = 0, ir = 0;

	if (bootargs == NULL || bootargs[0] == '\0') return false;
	if (vmls_bootarg_get_int(bootargs, "vayu_lsreg27", &v)) {
		return v != 0;
	}
	if (vmls_bootarg_get_int(bootargs, "vayu_i27_f46", &v) && v != 0) {
		return true;
	}
	if (vmls_bootarg_get_int(bootargs, "vayu_preboot", &pb) && pb != 0) {
		if ((vmls_bootarg_get_int(bootargs, "vayu_ir27", &ir27) && ir27 != 0) ||
		    (vmls_bootarg_get_int(bootargs, "vayu_ir", &ir) && ir != 0)) {
			return true;
		}
	}
	return false;
}

/* =========================================================================
 * MiRemote.app bundle layout, Info.plist, /dev/vayu-ir & arm64e PAC=0 validator
 * ========================================================================= */

typedef uint32_t vmls_bundle_err_t;

enum vmls_bundle_err_bits {
	VMLS_OK                     = 0u,
	VMLS_ERR_NULL_DESC          = (1u << 0),
	VMLS_ERR_BUNDLE_ID          = (1u << 1),
	VMLS_ERR_EXECUTABLE_KEY     = (1u << 2),
	VMLS_ERR_ICON_FILES_KEY     = (1u << 3),
	VMLS_ERR_CATEGORY_KEY       = (1u << 4),
	VMLS_ERR_PACKAGE_TYPE       = (1u << 5),
	VMLS_ERR_REQUIRES_IOS       = (1u << 6),
	VMLS_ERR_IR_DEV_PATH        = (1u << 7),
	VMLS_ERR_NOT_ARM64E         = (1u << 8),
	VMLS_ERR_PAC_RET_NONZERO    = (1u << 9),
	VMLS_ERR_PAC_CALL_NONZERO   = (1u << 10),
	VMLS_ERR_CODESIGN_INVALID   = (1u << 11),
	VMLS_ERR_CODE_RESOURCES     = (1u << 12),
	VMLS_ERR_EXEC_PERM_OR_SIZE  = (1u << 13),
	VMLS_ERR_ICONS_MISSING      = (1u << 14),
	VMLS_ERR_APP_DIR_PATH       = (1u << 15)
};

struct vmls_bundle_desc {
	const char *app_dir;
	const char *cf_bundle_identifier;
	const char *cf_bundle_executable;
	const char *cf_bundle_package_type;
	const char *ls_app_category_type;
	const char *ir_dev_path;
	const char *const *icon_files;
	size_t      icon_files_count;
	bool        ls_requires_iphone_os;
	bool        has_icon_2x_png;
	uint32_t    icon_2x_width;
	uint32_t    icon_2x_height;
	uint32_t    icon_2x_bytes;
	bool        has_icon_3x_png;
	uint32_t    icon_3x_width;
	uint32_t    icon_3x_height;
	uint32_t    icon_3x_bytes;
	bool        is_arm64e;
	uint32_t    pac_ret_count;
	uint32_t    pac_call_count;
	bool        codesign_ok;
	bool        has_code_resources;
	uint32_t    exec_mode;
	uint32_t    exec_bytes;
};

static inline bool
vmls_name_is_safe_single_component(const char *s)
{
	size_t i;
	if (s == NULL || s[0] == '\0') return false;
	if (vmls_strcmp(s, ".") == 0 || vmls_strcmp(s, "..") == 0) return false;
	for (i = 0u; s[i] != '\0'; i++) {
		char c = s[i];
		if (c == '/' || c == '\\' || (unsigned char)c < 0x20u) return false;
	}
	return true;
}

static inline bool
vmls_validate_ir_dev_path(const char *path)
{
	if (path == NULL) return false;
	if (vmls_contains(path, "..")) return false;
	return vmls_strcmp(path, VMLS_IR_DEV_PATH) == 0;
}

static inline bool
vmls_validate_icon_files_list(const char *const *files, size_t count)
{
	size_t i;
	bool matched = false;
	if (files == NULL || count == 0u || count > 32u) return false;
	for (i = 0u; i < count; i++) {
		const char *f = files[i];
		if (!vmls_name_is_safe_single_component(f)) return false;
		if (vmls_starts_with(f, "AppIcon60x60")) {
			matched = true;
		}
	}
	return matched;
}

static inline bool
vmls_validate_category_type(const char *cat)
{
	size_t len;
	if (cat == NULL) return false;
	if (!vmls_starts_with(cat, VMLS_CATEGORY_PREFIX)) return false;
	len = vmls_strlen(cat);
	return len > vmls_strlen(VMLS_CATEGORY_PREFIX) && len <= 96u;
}

static inline vmls_bundle_err_t
vmls_validate_bundle(const struct vmls_bundle_desc *d)
{
	vmls_bundle_err_t err = VMLS_OK;

	if (d == NULL) return VMLS_ERR_NULL_DESC;

	if (d->app_dir == NULL || vmls_strcmp(d->app_dir, VMLS_APP_DIR) != 0) {
		err |= VMLS_ERR_APP_DIR_PATH;
	}
	if (d->cf_bundle_identifier == NULL ||
	    vmls_strcmp(d->cf_bundle_identifier, VMLS_BUNDLE_ID) != 0) {
		err |= VMLS_ERR_BUNDLE_ID;
	}
	if (d->cf_bundle_executable == NULL ||
	    !vmls_name_is_safe_single_component(d->cf_bundle_executable) ||
	    vmls_strcmp(d->cf_bundle_executable, VMLS_EXEC_NAME) != 0) {
		err |= VMLS_ERR_EXECUTABLE_KEY;
	}
	if (!vmls_validate_icon_files_list(d->icon_files, d->icon_files_count)) {
		err |= VMLS_ERR_ICON_FILES_KEY;
	}
	if (!vmls_validate_category_type(d->ls_app_category_type)) {
		err |= VMLS_ERR_CATEGORY_KEY;
	}
	if (d->cf_bundle_package_type == NULL ||
	    vmls_strcmp(d->cf_bundle_package_type, VMLS_PACKAGE_TYPE_APPL) != 0) {
		err |= VMLS_ERR_PACKAGE_TYPE;
	}
	if (!d->ls_requires_iphone_os) {
		err |= VMLS_ERR_REQUIRES_IOS;
	}
	if (!vmls_validate_ir_dev_path(d->ir_dev_path)) {
		err |= VMLS_ERR_IR_DEV_PATH;
	}
	if (!d->is_arm64e) {
		err |= VMLS_ERR_NOT_ARM64E;
	}
	if (d->pac_ret_count != 0u) {
		err |= VMLS_ERR_PAC_RET_NONZERO;
	}
	if (d->pac_call_count != 0u) {
		err |= VMLS_ERR_PAC_CALL_NONZERO;
	}
	if (!d->codesign_ok) {
		err |= VMLS_ERR_CODESIGN_INVALID;
	}
	if (!d->has_code_resources) {
		err |= VMLS_ERR_CODE_RESOURCES;
	}
	if ((d->exec_mode & 0111u) != 0111u || d->exec_bytes < VMLS_EXEC_MIN_BYTES) {
		err |= VMLS_ERR_EXEC_PERM_OR_SIZE;
	}
	if (!d->has_icon_2x_png ||
	    d->icon_2x_width != VMLS_ICON_2X_PX ||
	    d->icon_2x_height != VMLS_ICON_2X_PX ||
	    d->icon_2x_bytes < VMLS_ICON_MIN_BYTES ||
	    !d->has_icon_3x_png ||
	    d->icon_3x_width != VMLS_ICON_3X_PX ||
	    d->icon_3x_height != VMLS_ICON_3X_PX ||
	    d->icon_3x_bytes < VMLS_ICON_MIN_BYTES) {
		err |= VMLS_ERR_ICONS_MISSING;
	}
	return err;
}

/* =========================================================================
 * Bounded, non-stalling LaunchServices (lsd) registration state machine
 * ========================================================================= */

enum vmls_ls_state {
	VMLS_ST_INIT            = 0,
	VMLS_ST_WAIT_PREBOOT    = 1,
	VMLS_ST_SETTLE          = 2,
	VMLS_ST_CHECK_INSTALLED = 3,
	VMLS_ST_REG_DICT        = 4,
	VMLS_ST_REG_URL         = 5,
	VMLS_ST_MI_STATE        = 6,
	VMLS_ST_REBUILD_LS      = 7,
	VMLS_ST_BACKOFF         = 8,
	VMLS_ST_DONE_OK         = 9,
	VMLS_ST_DONE_FAILED     = 10
};

enum vmls_ls_action {
	VMLS_ACT_NONE               = 0,
	VMLS_ACT_SLEEP              = 1,
	VMLS_ACT_CHECK_INSTALLED    = 2,
	VMLS_ACT_CALL_REG_DICT      = 3,
	VMLS_ACT_CALL_REG_URL       = 4,
	VMLS_ACT_CALL_MI_UPDATE     = 5,
	VMLS_ACT_CALL_REBUILD_SYNC  = 6,
	VMLS_ACT_FINISH_OK          = 7,
	VMLS_ACT_FINISH_FAIL        = 8
};

enum vmls_ls_fail_reason {
	VMLS_FAIL_NONE              = 0,
	VMLS_FAIL_BAD_UID           = 1,
	VMLS_FAIL_BUNDLE_MISSING    = 2,
	VMLS_FAIL_BUDGET_EXCEEDED   = 3,
	VMLS_FAIL_MAX_RETRIES       = 4,
	VMLS_FAIL_STEP_LIMIT        = 5
};

struct vmls_ls_fsm {
	enum vmls_ls_state       state;
	enum vmls_ls_fail_reason fail_reason;
	uint32_t                 attempt;          /* 1..VMLS_MAX_ATTEMPTS */
	uint32_t                 elapsed_sec;      /* monotonic total wall seconds */
	uint32_t                 preboot_wait_sec; /* time spent waiting for preboot */
	uint32_t                 steps;            /* hard loop guard */
	uint32_t                 tier_tried_mask;  /* bitmask of registration tiers attempted */
	bool                     registered_ok;
	bool                     used_fast_path;
};

struct vmls_ls_obs {
	uint32_t effective_uid;
	bool     preboot_done;
	bool     bundle_present;
	bool     lsd_workspace_ready;
	bool     app_installed;
	bool     last_call_ok;
};

struct vmls_ls_decision {
	enum vmls_ls_action action;
	uint32_t            sleep_sec;
	enum vmls_ls_state  next_state;
};

static inline uint32_t
vmls_backoff_for_attempt(uint32_t attempt)
{
	static const uint32_t schedule[VMLS_MAX_ATTEMPTS] = { 5u, 8u, 10u, 12u, 15u, 15u };
	if (attempt == 0u) return VMLS_BACKOFF_MIN_SEC;
	if (attempt > VMLS_MAX_ATTEMPTS) return VMLS_BACKOFF_MAX_SEC;
	return schedule[attempt - 1u];
}

static inline void
vmls_ls_fsm_init(struct vmls_ls_fsm *f)
{
	if (f == NULL) return;
	f->state = VMLS_ST_INIT;
	f->fail_reason = VMLS_FAIL_NONE;
	f->attempt = 0u;
	f->elapsed_sec = 0u;
	f->preboot_wait_sec = 0u;
	f->steps = 0u;
	f->tier_tried_mask = 0u;
	f->registered_ok = false;
	f->used_fast_path = false;
}

static inline bool
vmls_ls_fsm_is_terminal(const struct vmls_ls_fsm *f)
{
	if (f == NULL) return true;
	return f->state == VMLS_ST_DONE_OK || f->state == VMLS_ST_DONE_FAILED;
}

static inline uint32_t
vmls_clamp_sleep(uint32_t elapsed, uint32_t want)
{
	if (elapsed >= VMLS_TOTAL_BUDGET_SEC) return 0u;
	uint32_t rem = VMLS_TOTAL_BUDGET_SEC - elapsed;
	return want <= rem ? want : rem;
}

static inline struct vmls_ls_decision
vmls_ls_fsm_step(struct vmls_ls_fsm *f, const struct vmls_ls_obs *obs)
{
	struct vmls_ls_decision d;
	d.action = VMLS_ACT_FINISH_FAIL;
	d.sleep_sec = 0u;
	d.next_state = VMLS_ST_DONE_FAILED;

	if (f == NULL || obs == NULL) return d;

	if (f->state == VMLS_ST_DONE_OK) {
		d.action = VMLS_ACT_FINISH_OK;
		d.next_state = VMLS_ST_DONE_OK;
		return d;
	}
	if (f->state == VMLS_ST_DONE_FAILED) {
		d.action = VMLS_ACT_FINISH_FAIL;
		d.next_state = VMLS_ST_DONE_FAILED;
		return d;
	}

	if (f->steps >= VMLS_MAX_FSM_STEPS) {
		f->state = VMLS_ST_DONE_FAILED;
		f->fail_reason = VMLS_FAIL_STEP_LIMIT;
		return d;
	}
	f->steps++;

	/* Enforce uid=501 (mobile) so LaunchServices updates SpringBoard's user-session DB */
	if (obs->effective_uid != VMLS_MOBILE_UID) {
		f->state = VMLS_ST_DONE_FAILED;
		f->fail_reason = VMLS_FAIL_BAD_UID;
		return d;
	}

	switch (f->state) {
	case VMLS_ST_INIT:
		if (!obs->preboot_done && !obs->bundle_present) {
			f->state = VMLS_ST_WAIT_PREBOOT;
			d.sleep_sec = vmls_clamp_sleep(f->elapsed_sec, 1u);
			if (d.sleep_sec == 0u) {
				f->state = VMLS_ST_DONE_FAILED;
				f->fail_reason = VMLS_FAIL_BUDGET_EXCEEDED;
				return d;
			}
			f->elapsed_sec += d.sleep_sec;
			f->preboot_wait_sec += d.sleep_sec;
			d.action = VMLS_ACT_SLEEP;
			d.next_state = VMLS_ST_WAIT_PREBOOT;
			return d;
		}
		if (!obs->bundle_present) {
			f->state = VMLS_ST_DONE_FAILED;
			f->fail_reason = VMLS_FAIL_BUNDLE_MISSING;
			return d;
		}
		if (obs->lsd_workspace_ready) {
			f->state = VMLS_ST_CHECK_INSTALLED;
			d.action = VMLS_ACT_CHECK_INSTALLED;
			d.next_state = VMLS_ST_CHECK_INSTALLED;
			return d;
		}
		f->state = VMLS_ST_SETTLE;
		d.sleep_sec = vmls_clamp_sleep(f->elapsed_sec, VMLS_INIT_SETTLE_SEC);
		f->elapsed_sec += d.sleep_sec;
		d.action = VMLS_ACT_SLEEP;
		d.next_state = VMLS_ST_SETTLE;
		return d;

	case VMLS_ST_WAIT_PREBOOT:
		if (obs->bundle_present) {
			if (obs->lsd_workspace_ready) {
				f->state = VMLS_ST_CHECK_INSTALLED;
				d.action = VMLS_ACT_CHECK_INSTALLED;
				d.next_state = VMLS_ST_CHECK_INSTALLED;
				return d;
			}
			f->state = VMLS_ST_SETTLE;
			d.sleep_sec = vmls_clamp_sleep(f->elapsed_sec, VMLS_INIT_SETTLE_SEC);
			f->elapsed_sec += d.sleep_sec;
			d.action = VMLS_ACT_SLEEP;
			d.next_state = VMLS_ST_SETTLE;
			return d;
		}
		if (obs->preboot_done || f->preboot_wait_sec >= VMLS_PREBOOT_WAIT_MAX_SEC) {
			f->state = VMLS_ST_DONE_FAILED;
			f->fail_reason = VMLS_FAIL_BUNDLE_MISSING;
			return d;
		}
		d.sleep_sec = vmls_clamp_sleep(f->elapsed_sec, 1u);
		if (d.sleep_sec == 0u) {
			f->state = VMLS_ST_DONE_FAILED;
			f->fail_reason = VMLS_FAIL_BUDGET_EXCEEDED;
			return d;
		}
		f->elapsed_sec += d.sleep_sec;
		f->preboot_wait_sec += d.sleep_sec;
		d.action = VMLS_ACT_SLEEP;
		d.next_state = VMLS_ST_WAIT_PREBOOT;
		return d;

	case VMLS_ST_SETTLE:
		if (!obs->bundle_present) {
			f->state = VMLS_ST_DONE_FAILED;
			f->fail_reason = VMLS_FAIL_BUNDLE_MISSING;
			return d;
		}
		f->state = VMLS_ST_CHECK_INSTALLED;
		d.action = VMLS_ACT_CHECK_INSTALLED;
		d.next_state = VMLS_ST_CHECK_INSTALLED;
		return d;

	case VMLS_ST_CHECK_INSTALLED:
		if (obs->app_installed) {
			f->registered_ok = true;
			if (f->attempt == 0u) f->used_fast_path = true;
			f->state = VMLS_ST_DONE_OK;
			d.action = VMLS_ACT_FINISH_OK;
			d.next_state = VMLS_ST_DONE_OK;
			return d;
		}
		if (!obs->bundle_present) {
			f->state = VMLS_ST_DONE_FAILED;
			f->fail_reason = VMLS_FAIL_BUNDLE_MISSING;
			return d;
		}
		if (f->attempt >= VMLS_MAX_ATTEMPTS) {
			f->state = VMLS_ST_DONE_FAILED;
			f->fail_reason = VMLS_FAIL_MAX_RETRIES;
			return d;
		}
		if (f->elapsed_sec >= VMLS_TOTAL_BUDGET_SEC) {
			f->state = VMLS_ST_DONE_FAILED;
			f->fail_reason = VMLS_FAIL_BUDGET_EXCEEDED;
			return d;
		}
		f->attempt++;
		if (!obs->lsd_workspace_ready) {
			/* lsd not up yet: backoff cleanly without hammering */
			f->state = VMLS_ST_BACKOFF;
			d.sleep_sec = vmls_clamp_sleep(f->elapsed_sec, vmls_backoff_for_attempt(f->attempt));
			if (d.sleep_sec == 0u) {
				f->state = VMLS_ST_DONE_FAILED;
				f->fail_reason = VMLS_FAIL_BUDGET_EXCEEDED;
				return d;
			}
			f->elapsed_sec += d.sleep_sec;
			d.action = VMLS_ACT_SLEEP;
			d.next_state = VMLS_ST_BACKOFF;
			return d;
		}
		/* Tier 1: registerApplicationDictionary: (Procursus/uicache System app path) */
		f->tier_tried_mask |= (1u << 0);
		f->state = VMLS_ST_REG_DICT;
		d.action = VMLS_ACT_CALL_REG_DICT;
		d.next_state = VMLS_ST_REG_DICT;
		return d;

	case VMLS_ST_REG_DICT:
		if (obs->app_installed) {
			f->registered_ok = true;
			f->state = VMLS_ST_DONE_OK;
			d.action = VMLS_ACT_FINISH_OK;
			d.next_state = VMLS_ST_DONE_OK;
			return d;
		}
		/* Tier 2: registerApplication:(NSURL *) */
		f->tier_tried_mask |= (1u << 1);
		f->state = VMLS_ST_REG_URL;
		d.action = VMLS_ACT_CALL_REG_URL;
		d.next_state = VMLS_ST_REG_URL;
		return d;

	case VMLS_ST_REG_URL:
		if (obs->app_installed) {
			f->registered_ok = true;
			f->state = VMLS_ST_DONE_OK;
			d.action = VMLS_ACT_FINISH_OK;
			d.next_state = VMLS_ST_DONE_OK;
			return d;
		}
		/* Tier 3: MobileInstallationUpdateSystemAppState(bid, 1) */
		f->tier_tried_mask |= (1u << 2);
		f->state = VMLS_ST_MI_STATE;
		d.action = VMLS_ACT_CALL_MI_UPDATE;
		d.next_state = VMLS_ST_MI_STATE;
		return d;

	case VMLS_ST_MI_STATE:
		if (obs->app_installed) {
			f->registered_ok = true;
			f->state = VMLS_ST_DONE_OK;
			d.action = VMLS_ACT_FINISH_OK;
			d.next_state = VMLS_ST_DONE_OK;
			return d;
		}
		/* Tier 4: _LSPrivateRebuildApplicationDatabasesForSystemApps + Sync */
		f->tier_tried_mask |= (1u << 3);
		f->state = VMLS_ST_REBUILD_LS;
		d.action = VMLS_ACT_CALL_REBUILD_SYNC;
		d.next_state = VMLS_ST_REBUILD_LS;
		return d;

	case VMLS_ST_REBUILD_LS:
		if (obs->app_installed) {
			f->registered_ok = true;
			f->state = VMLS_ST_DONE_OK;
			d.action = VMLS_ACT_FINISH_OK;
			d.next_state = VMLS_ST_DONE_OK;
			return d;
		}
		if (f->attempt >= VMLS_MAX_ATTEMPTS) {
			f->state = VMLS_ST_DONE_FAILED;
			f->fail_reason = VMLS_FAIL_MAX_RETRIES;
			return d;
		}
		d.sleep_sec = vmls_clamp_sleep(f->elapsed_sec, vmls_backoff_for_attempt(f->attempt));
		if (d.sleep_sec == 0u) {
			f->state = VMLS_ST_DONE_FAILED;
			f->fail_reason = VMLS_FAIL_BUDGET_EXCEEDED;
			return d;
		}
		f->elapsed_sec += d.sleep_sec;
		f->state = VMLS_ST_BACKOFF;
		d.action = VMLS_ACT_SLEEP;
		d.next_state = VMLS_ST_BACKOFF;
		return d;

	case VMLS_ST_BACKOFF:
		f->state = VMLS_ST_CHECK_INSTALLED;
		d.action = VMLS_ACT_CHECK_INSTALLED;
		d.next_state = VMLS_ST_CHECK_INSTALLED;
		return d;

	default:
		f->state = VMLS_ST_DONE_FAILED;
		f->fail_reason = VMLS_FAIL_STEP_LIMIT;
		return d;
	}
}

/* =========================================================================
 * LaunchDaemon plist safety validator (com.hakios.lsreg27.plist)
 * ========================================================================= */

struct vmls_daemon_cfg {
	const char *label;
	const char *program;
	const char *user_name;
	bool        run_at_load;
	bool        keep_alive;
	bool        abandon_process_group;
	uint32_t    mach_service_count;
	uint32_t    throttle_interval;
};

static inline bool
vmls_validate_lsreg_daemon_cfg(const struct vmls_daemon_cfg *c)
{
	if (c == NULL) return false;
	if (vmls_strcmp(c->label, VMLS_LSREG_LABEL) != 0) return false;
	if (vmls_strcmp(c->program, VMLS_LSREG_BIN_PATH) != 0) return false;
	if (vmls_strcmp(c->user_name, "root") != 0 &&
	    vmls_strcmp(c->user_name, "mobile") != 0) {
		return false;
	}
	if (!c->run_at_load) return false;
	/* One-shot bounded helper MUST NOT set KeepAlive=true (prevents launchd CPU loop) */
	if (c->keep_alive) return false;
	if (!c->abandon_process_group) return false;
	/* Claims zero MachServices -> 0 conflict with Apple lsd/installd */
	if (c->mach_service_count != 0u) return false;
	if (c->throttle_interval < 10u) return false;
	return true;
}

/* =========================================================================
 * iOS 27 Settings -> General -> About (libprefs27.f46) policy resolver
 * ========================================================================= */

struct vmls_about_f46_policy {
	bool on;
	bool about_fix;
	bool native_push;
	bool mg_patch;             /* strictly FALSE by default */
	bool cell27;
	bool failed_open;
	/* F46-10 fixes over F42-05 (where vayu_cell27=1 disabled SEID/Postponement/SIM guards!): */
	bool skip_seid;            /* ALWAYS true when about_fix (vayu has NO Apple SecureElement) */
	bool skip_postponement;    /* true when about_fix unless vayu_about27_allow_postpone=1 */
	bool guard_empty_sim;      /* true when about_fix (only intercepts count==0 / len<=1) */
	bool mg_force_no_se;       /* SecureElement ALWAYS false regardless of vayu_cell27 */
	bool large_title_never;    /* prevents iOS 27 Liquid Glass nav bar clipping Section 0 */
	bool clean_overlay_bg;     /* hides blank EXHost subviews + sets systemGroupedBackgroundColor */
};

static inline struct vmls_about_f46_policy
vmls_resolve_about_f46_policy(int sysctl_rc, const char *bootargs)
{
	struct vmls_about_f46_policy p;
	int32_t v = 0;

	p.on = false;
	p.about_fix = false;
	p.native_push = false;
	p.mg_patch = false;
	p.cell27 = false;
	p.failed_open = false;
	p.skip_seid = false;
	p.skip_postponement = false;
	p.guard_empty_sim = false;
	p.mg_force_no_se = true;
	p.large_title_never = false;
	p.clean_overlay_bg = false;

	if (sysctl_rc != 0) {
		/* Fail-open inside sandboxed Preferences.app; mg_patch stays strictly false */
		p.on = true;
		p.about_fix = true;
		p.native_push = true;
		p.mg_patch = false;
		p.failed_open = true;
		p.skip_seid = true;
		p.skip_postponement = true;
		p.guard_empty_sim = true;
		p.mg_force_no_se = true;
		p.large_title_never = true;
		p.clean_overlay_bg = true;
		return p;
	}

	if (bootargs == NULL) return p;

	if (vmls_bootarg_get_int(bootargs, "vayu_cell27", &v) && v != 0) {
		p.cell27 = true;
	}

	if (vmls_bootarg_get_int(bootargs, "vayu_prefs27_f46", &v)) {
		p.on = (v != 0);
	} else if (vmls_bootarg_get_int(bootargs, "vayu_prefs27_f42", &v)) {
		p.on = (v != 0);
	} else if (vmls_bootarg_get_int(bootargs, "vayu_prefs27_f41", &v)) {
		p.on = (v != 0);
	} else if (vmls_bootarg_get_int(bootargs, "vayu_prefs27_f40", &v)) {
		p.on = (v != 0);
	} else if (vmls_bootarg_get_int(bootargs, "vayu_prefs27_f39", &v)) {
		p.on = (v != 0);
	} else if (vmls_bootarg_get_int(bootargs, "vayu_prefs27", &v)) {
		p.on = (v != 0);
	} else if (vmls_bootarg_get_int(bootargs, "nbdroot_launchd_merge", &v)) {
		p.on = (v != 0);
	} else if (vmls_bootarg_get_int(bootargs, "vayu_i27_f46", &v)) {
		p.on = (v != 0);
	}

	if (!p.on) return p;

	if (vmls_bootarg_get_int(bootargs, "vayu_about27_fix", &v)) {
		p.about_fix = (v != 0);
	} else {
		p.about_fix = true;
	}

	if (!p.about_fix) {
		p.native_push = false;
	} else if (vmls_bootarg_get_int(bootargs, "vayu_about27_native_push", &v)) {
		p.native_push = (v != 0);
	} else {
		p.native_push = true;
	}

	/* Strictly opt-in: default FALSE */
	if (vmls_bootarg_get_int(bootargs, "vayu_about27_mg_patch", &v) && v != 0) {
		p.mg_patch = true;
	}

	if (p.about_fix) {
		bool allow_postpone = (vmls_bootarg_get_int(bootargs, "vayu_about27_allow_postpone", &v) && v != 0);
		p.skip_seid = true; /* POCO X3 Pro has NO Apple SecureElement even when vayu_cell27=1 */
		p.skip_postponement = !allow_postpone;
		p.guard_empty_sim = true;
		p.large_title_never = true;
		p.clean_overlay_bg = true;
	}
	return p;
}

#endif /* VAYU_I27_MIREMOTE_LS_F46_LOGIC_H */

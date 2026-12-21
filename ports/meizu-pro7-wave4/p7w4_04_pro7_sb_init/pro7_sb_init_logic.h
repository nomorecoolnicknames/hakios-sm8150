/*
 * pro7_sb_init_logic.h — Meizu PRO 7 (MT6757CD, 8x Cortex-A53 ARMv8.0-A)
 * Pure Freestanding C11 Stage-3+ SpringBoard Bootstrapper & Watchdog Logic.
 *
 * ZERO heap allocations (no malloc/calloc/realloc/free).
 * ZERO libc runtime dependencies (uses only <stdbool.h>, <stddef.h>, <stdint.h>).
 *
 * Responsibilities:
 *   1. Parse XNU kern.bootargs for PRO 7 SpringBoard & hardware flags.
 *   2. Infer or validate the active bring-up stage (Stage 1..5).
 *   3. Filter /redwood/etc/inject.conf into sysctl kern.exec_inject wire format:
 *        - STRICT vayu_ruca_scoped=2 guard for libhakios.ruca.dylib (NEVER 0/1/other)
 *        - libmeizu_rear_inject.dylib ONLY when meizu_rear_amoled=1
 *        - libpro7_a53_boost.dylib ONLY when pro7_a53_fast_blur=1
 *        - libpro7_sb_bridge.dylib ALWAYS in SpringBoard stages (Stage 3..5)
 *        - libpro7_vcodec_vt.dylib ONLY when meizu_vdec=1 || meizu_venc=1
 *   4. Audit & emit pro7_launchd_calm disabled.plist / disabled.501.plist
 *      (guaranteeing com.apple.mediaremoted stays alive so SpringBoard never
 *      spins at ~220% CPU in MediaRemote XPC).
 *   5. Plan osmesa_ext=1 eMMC xnusys symlinks (libOSMesa.8.dylib, HakiosMetal,
 *      libredwoodair.dylib).
 *   6. Plan ordered pre-launchd bootstrap steps & core PRO 7 daemon spawns
 *      (sweetd, meizu_rear_iosd, pro7_camera_isp_daemon, mtk_at_ctshim_adapter),
 *      with guaranteed graceful fallback to sweetd + interactive rescue shell
 *      whenever xnusys is not mounted or Stage 1/2 is active (NEVER kernel-panics).
 */

#ifndef PRO7_SB_INIT_LOGIC_H
#define PRO7_SB_INIT_LOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Canonical PRO 7 iOS 16.5 paths & constants
 * -------------------------------------------------------------------------- */

#define PRO7_PATH_LAUNCHD           "/sbin/launchd"
#define PRO7_PATH_SPRINGBOARD       "/System/Library/CoreServices/SpringBoard.app/SpringBoard"
#define PRO7_PATH_BACKBOARDD        "/usr/libexec/backboardd"
#define PRO7_PATH_MEDIAREMOTED      "/System/Library/PrivateFrameworks/MediaRemote.framework/Support/mediaremoted"

#define PRO7_PATH_INJECT_CONF       "/redwood/etc/inject.conf"
#define PRO7_PATH_DISABLED_SRC      "/redwood/etc/disabled.plist"
#define PRO7_PATH_DISABLED_501_SRC  "/redwood/etc/disabled.501.plist"
#define PRO7_PATH_LAUNCHD_DB_DIR    "/private/var/db/com.apple.xpc.launchd"
#define PRO7_PATH_DISABLED_DST      "/private/var/db/com.apple.xpc.launchd/disabled.plist"
#define PRO7_PATH_DISABLED_501_DST  "/private/var/db/com.apple.xpc.launchd/disabled.501.plist"

#define PRO7_PATH_EMMC_OSMESA       "/usr/lib/redwood/libOSMesa.8.dylib"
#define PRO7_PATH_RAM_OSMESA        "/redwood/lib/libOSMesa.8.dylib"
#define PRO7_PATH_EMMC_METAL        "/usr/lib/redwood/HakiosMetal"
#define PRO7_PATH_RAM_METAL         "/redwood/lib/HakiosMetal"
#define PRO7_PATH_RAM_AIR_LINK      "/redwood/lib/libredwoodair.dylib"
#define PRO7_REL_OSMESA_TARGET      "libOSMesa.8.dylib"

#define PRO7_DEV_REAR_FB            "/dev/meizu-rear-fb"
#define PRO7_DEV_CAMERA             "/dev/hakios-camera"
#define PRO7_DEV_MTK_AT             "/dev/mtk-at"

#define PRO7_BIN_SWEETD             "/redwood/bin/sweetd"
#define PRO7_BIN_REAR_IOSD          "/redwood/bin/meizu_rear_iosd"
#define PRO7_BIN_CAMERA_ISP         "/redwood/bin/pro7_camera_isp_daemon"
#define PRO7_BIN_AT_CTSHIM          "/redwood/bin/mtk_at_ctshim_adapter"
#define PRO7_BIN_PANFROST_PREWARM   "/redwood/bin/pro7_panfrost_sb_prewarm"
#define PRO7_BIN_RESCUE_SH          "/redwood/bin/sh"
#define PRO7_BIN_FALLBACK_SH        "/bin/sh"

#define PRO7_DYLIB_RUCA             "/redwood/lib/libhakios.ruca.dylib"
#define PRO7_DYLIB_REAR_INJECT      "/redwood/lib/libmeizu_rear_inject.dylib"
#define PRO7_DYLIB_A53_BOOST        "/redwood/lib/libpro7_a53_boost.dylib"
#define PRO7_DYLIB_SB_BRIDGE        "/redwood/lib/libpro7_sb_bridge.dylib"
#define PRO7_DYLIB_VCODEC_VT        "/redwood/lib/libpro7_vcodec_vt.dylib"
#define PRO7_DYLIB_HAKIOS_GL        "/redwood/lib/libhakios.gl.dylib"

#define PRO7_MAX_BOOTARG_STR        64u
#define PRO7_MAX_INJECT_RULES       32u
#define PRO7_MAX_INJECT_OUT         4096u
#define PRO7_MAX_PATH_LEN           160u
#define PRO7_MAX_TARGET_LEN         192u
#define PRO7_MAX_SYMLINKS           4u
#define PRO7_MAX_DAEMONS            6u
#define PRO7_MAX_PLAN_STEPS         16u
#define PRO7_MAX_VNODES_CAP         32768
#define PRO7_DEFAULT_EMMC_COW_MB    64

/* --------------------------------------------------------------------------
 * Freestanding string & parsing helpers (zero libc dependency)
 * -------------------------------------------------------------------------- */

static inline size_t
pro7_strlen(const char *s)
{
	size_t n = 0;

	if (s == NULL) {
		return 0;
	}
	while (s[n] != '\0') {
		n++;
	}
	return n;
}

static inline bool
pro7_streq(const char *a, const char *b)
{
	size_t i = 0;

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

static inline bool
pro7_strneq(const char *a, const char *b, size_t n)
{
	size_t i;

	if (a == NULL || b == NULL) {
		return false;
	}
	for (i = 0; i < n; i++) {
		if (a[i] != b[i]) {
			return false;
		}
		if (a[i] == '\0') {
			return true;
		}
	}
	return true;
}

static inline bool
pro7_starts_with(const char *s, const char *prefix)
{
	size_t plen;

	if (s == NULL || prefix == NULL) {
		return false;
	}
	plen = pro7_strlen(prefix);
	return pro7_strneq(s, prefix, plen);
}

static inline bool
pro7_ends_with(const char *s, const char *suffix)
{
	size_t slen, xlen;

	if (s == NULL || suffix == NULL) {
		return false;
	}
	slen = pro7_strlen(s);
	xlen = pro7_strlen(suffix);
	if (xlen > slen) {
		return false;
	}
	return pro7_streq(s + (slen - xlen), suffix);
}

static inline const char *
pro7_basename(const char *path)
{
	const char *last = path;
	const char *p;

	if (path == NULL) {
		return "";
	}
	for (p = path; *p != '\0'; p++) {
		if (*p == '/') {
			last = p + 1;
		}
	}
	return last;
}

static inline bool
pro7_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline size_t
pro7_strlcpy(char *dst, const char *src, size_t cap)
{
	size_t i = 0;

	if (dst == NULL || cap == 0) {
		return pro7_strlen(src);
	}
	if (src == NULL) {
		dst[0] = '\0';
		return 0;
	}
	while (src[i] != '\0' && i + 1u < cap) {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
	while (src[i] != '\0') {
		i++;
	}
	return i;
}

static inline bool
pro7_buf_append(char *dst, size_t cap, size_t *pos, const char *src)
{
	size_t len;
	size_t i;

	if (dst == NULL || pos == NULL || src == NULL || cap == 0) {
		return false;
	}
	len = pro7_strlen(src);
	if (*pos >= cap || len > (cap - 1u - *pos)) {
		return false;
	}
	for (i = 0; i < len; i++) {
		dst[*pos + i] = src[i];
	}
	*pos += len;
	dst[*pos] = '\0';
	return true;
}

static inline bool
pro7_buf_append_n(char *dst, size_t cap, size_t *pos, const char *src, size_t len)
{
	size_t i;

	if (dst == NULL || pos == NULL || src == NULL || cap == 0) {
		return false;
	}
	if (*pos >= cap || len > (cap - 1u - *pos)) {
		return false;
	}
	for (i = 0; i < len; i++) {
		dst[*pos + i] = src[i];
	}
	*pos += len;
	dst[*pos] = '\0';
	return true;
}

static inline bool
pro7_buf_append_ch(char *dst, size_t cap, size_t *pos, char ch)
{
	if (dst == NULL || pos == NULL || cap == 0) {
		return false;
	}
	if (*pos + 1u >= cap) {
		return false;
	}
	dst[*pos] = ch;
	*pos += 1u;
	dst[*pos] = '\0';
	return true;
}

static inline const char *
pro7_strstr_n(const char *hay, size_t hay_len, const char *needle)
{
	size_t nlen;
	size_t i, j;

	if (hay == NULL || needle == NULL) {
		return NULL;
	}
	nlen = pro7_strlen(needle);
	if (nlen == 0) {
		return hay;
	}
	if (nlen > hay_len) {
		return NULL;
	}
	for (i = 0; i + nlen <= hay_len; i++) {
		bool match = true;
		for (j = 0; j < nlen; j++) {
			if (hay[i + j] != needle[j]) {
				match = false;
				break;
			}
		}
		if (match) {
			return hay + i;
		}
	}
	return NULL;
}

/* Overflow-safe decimal integer parser (returns false on non-numeric or overflow). */
static inline bool
pro7_parse_i32_n(const char *s, size_t len, int32_t *out)
{
	bool neg = false;
	size_t i = 0;
	uint64_t acc = 0;
	uint64_t limit;

	if (s == NULL || out == NULL || len == 0) {
		return false;
	}
	if (s[0] == '-') {
		neg = true;
		i = 1;
	} else if (s[0] == '+') {
		i = 1;
	}
	if (i >= len) {
		return false;
	}
	limit = neg ? 2147483648ULL : 2147483647ULL;
	for (; i < len; i++) {
		char c = s[i];
		uint64_t digit;

		if (c < '0' || c > '9') {
			return false;
		}
		digit = (uint64_t)(c - '0');
		if (acc > (limit - digit) / 10ULL) {
			return false;
		}
		acc = acc * 10ULL + digit;
	}
	if (neg) {
		if (acc == 2147483648ULL) {
			*out = (int32_t)(-2147483647 - 1);
		} else {
			*out = -(int32_t)acc;
		}
	} else {
		*out = (int32_t)acc;
	}
	return true;
}

/* --------------------------------------------------------------------------
 * 1. Boot stages & kern.bootargs parser
 * -------------------------------------------------------------------------- */

typedef enum {
	PRO7_STAGE_1_HELLO = 1,
	PRO7_STAGE_2_USB_EMMC = 2,
	PRO7_STAGE_3_OSMESA_SB = 3,
	PRO7_STAGE_4_MALI_PANFROST = 4,
	PRO7_STAGE_5_FULL_DAILY = 5
} pro7_boot_stage_t;

typedef struct {
	/* Primary PRO 7 SpringBoard flags */
	int32_t emmc_root;
	int32_t osmesa_ext;
	int32_t meizu_fb;
	int32_t meizu_mali;
	int32_t meizu_rear_amoled;
	int32_t meizu_cam;
	int32_t meizu_ccci;
	int32_t meizu_vdec;
	int32_t meizu_venc;
	int32_t vayu_ruca_scoped;
	int32_t pro7_a53_fast_blur;
	int32_t pro7_sb_stage;

	/* Auxiliary PRO 7 bring-up & safety flags */
	int32_t meizu_usb;
	int32_t meizu_audio;
	int32_t meizu_emmc_ro;
	int32_t meizu_emmc_cow_mb;
	int32_t sweetd;
	int32_t pro7_prewarm;       /* default 1 when Mali active; 0 disables */
	int32_t pro7_rescue;        /* explicit 1 forces rescue fallback */
	int32_t jetsam_mem_mb;
	bool verbose;               /* -v */
	bool has_root_apfs;
	char root_apfs[PRO7_MAX_BOOTARG_STR];

	/* Derived stage metadata */
	pro7_boot_stage_t effective_stage;
	bool stage_explicit;
	uint32_t parsed_token_count;
} pro7_bootargs_t;

static inline bool
pro7_stage_is_springboard(pro7_boot_stage_t stage)
{
	return stage >= PRO7_STAGE_3_OSMESA_SB;
}

static inline const char *
pro7_stage_name(pro7_boot_stage_t stage)
{
	switch (stage) {
	case PRO7_STAGE_1_HELLO:         return "stage1_hello";
	case PRO7_STAGE_2_USB_EMMC:      return "stage2_usb_emmc";
	case PRO7_STAGE_3_OSMESA_SB:     return "stage3_osmesa_sb";
	case PRO7_STAGE_4_MALI_PANFROST: return "stage4_mali_panfrost";
	case PRO7_STAGE_5_FULL_DAILY:    return "stage5_full_daily";
	default:                         return "unknown";
	}
}

static inline void
pro7_bootargs_init_defaults(pro7_bootargs_t *out)
{
	size_t i;

	if (out == NULL) {
		return;
	}
	out->emmc_root = 0;
	out->osmesa_ext = 0;
	out->meizu_fb = 0;
	out->meizu_mali = 0;
	out->meizu_rear_amoled = 0;
	out->meizu_cam = 0;
	out->meizu_ccci = 0;
	out->meizu_vdec = 0;
	out->meizu_venc = 0;
	out->vayu_ruca_scoped = 0;
	out->pro7_a53_fast_blur = 0;
	out->pro7_sb_stage = 0;

	out->meizu_usb = 0;
	out->meizu_audio = 0;
	out->meizu_emmc_ro = 1;
	out->meizu_emmc_cow_mb = PRO7_DEFAULT_EMMC_COW_MB;
	out->sweetd = 0;
	out->pro7_prewarm = 1;
	out->pro7_rescue = 0;
	out->jetsam_mem_mb = 4096;
	out->verbose = false;
	out->has_root_apfs = false;
	for (i = 0; i < sizeof(out->root_apfs); i++) {
		out->root_apfs[i] = '\0';
	}
	out->effective_stage = PRO7_STAGE_1_HELLO;
	out->stage_explicit = false;
	out->parsed_token_count = 0;
}

static inline bool
pro7_key_eq_n(const char *key, size_t klen, const char *lit)
{
	return pro7_strlen(lit) == klen && pro7_strneq(key, lit, klen);
}

static inline pro7_boot_stage_t
pro7_infer_stage(const pro7_bootargs_t *b)
{
	if (b == NULL) {
		return PRO7_STAGE_1_HELLO;
	}
	if (b->pro7_sb_stage >= (int32_t)PRO7_STAGE_1_HELLO &&
	    b->pro7_sb_stage <= (int32_t)PRO7_STAGE_5_FULL_DAILY) {
		return (pro7_boot_stage_t)b->pro7_sb_stage;
	}
	if (b->emmc_root >= 1 && b->meizu_fb >= 1 && b->meizu_mali >= 1 &&
	    (b->meizu_rear_amoled >= 1 || b->meizu_audio >= 1 ||
	     b->meizu_cam >= 1 || b->meizu_ccci >= 1 ||
	     b->meizu_vdec >= 1 || b->meizu_venc >= 1)) {
		return PRO7_STAGE_5_FULL_DAILY;
	}
	if (b->emmc_root >= 1 && b->meizu_fb >= 1 && b->meizu_mali >= 1) {
		return PRO7_STAGE_4_MALI_PANFROST;
	}
	if (b->emmc_root >= 1 && b->meizu_fb >= 1) {
		return PRO7_STAGE_3_OSMESA_SB;
	}
	if (b->emmc_root >= 1 || b->meizu_usb >= 1) {
		return PRO7_STAGE_2_USB_EMMC;
	}
	return PRO7_STAGE_1_HELLO;
}

/*
 * Parse a kern.bootargs string into pro7_bootargs_t.
 * Last occurrence wins (matching XNU PE_parse_boot_argn).
 * Invalid numeric values for a known integer key are safely ignored.
 */
static inline void
pro7_parse_bootargs(const char *bootargs, pro7_bootargs_t *out)
{
	const char *p;

	if (out == NULL) {
		return;
	}
	pro7_bootargs_init_defaults(out);
	if (bootargs == NULL) {
		return;
	}

	p = bootargs;
	while (*p != '\0') {
		const char *tok_start;
		const char *tok_end;
		const char *eq = NULL;
		const char *scan;

		while (*p != '\0' && pro7_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		tok_start = p;
		while (*p != '\0' && !pro7_is_space(*p)) {
			p++;
		}
		tok_end = p;
		out->parsed_token_count++;

		if ((size_t)(tok_end - tok_start) == 2u &&
		    tok_start[0] == '-' && tok_start[1] == 'v') {
			out->verbose = true;
			continue;
		}

		for (scan = tok_start; scan < tok_end; scan++) {
			if (*scan == '=') {
				eq = scan;
				break;
			}
		}
		if (eq == NULL || eq == tok_start) {
			continue;
		}

		{
			const char *key = tok_start;
			size_t klen = (size_t)(eq - tok_start);
			const char *val = eq + 1;
			size_t vlen = (size_t)(tok_end - val);
			int32_t ival = 0;

			if (pro7_key_eq_n(key, klen, "root_apfs")) {
				size_t copy_n = vlen < (PRO7_MAX_BOOTARG_STR - 1u)
				    ? vlen : (PRO7_MAX_BOOTARG_STR - 1u);
				size_t ci;
				for (ci = 0; ci < copy_n; ci++) {
					out->root_apfs[ci] = val[ci];
				}
				out->root_apfs[copy_n] = '\0';
				out->has_root_apfs = (copy_n > 0);
				continue;
			}

			if (!pro7_parse_i32_n(val, vlen, &ival)) {
				continue;
			}

			if (pro7_key_eq_n(key, klen, "emmc_root")) {
				out->emmc_root = ival;
			} else if (pro7_key_eq_n(key, klen, "osmesa_ext")) {
				out->osmesa_ext = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_fb")) {
				out->meizu_fb = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_mali")) {
				out->meizu_mali = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_rear_amoled")) {
				out->meizu_rear_amoled = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_cam")) {
				out->meizu_cam = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_ccci")) {
				out->meizu_ccci = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_vdec")) {
				out->meizu_vdec = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_venc")) {
				out->meizu_venc = ival;
			} else if (pro7_key_eq_n(key, klen, "vayu_ruca_scoped")) {
				out->vayu_ruca_scoped = ival;
			} else if (pro7_key_eq_n(key, klen, "pro7_a53_fast_blur")) {
				out->pro7_a53_fast_blur = ival;
			} else if (pro7_key_eq_n(key, klen, "pro7_sb_stage")) {
				out->pro7_sb_stage = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_usb")) {
				out->meizu_usb = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_audio")) {
				out->meizu_audio = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_emmc_ro")) {
				out->meizu_emmc_ro = ival;
			} else if (pro7_key_eq_n(key, klen, "meizu_emmc_cow_mb")) {
				out->meizu_emmc_cow_mb = ival;
			} else if (pro7_key_eq_n(key, klen, "sweetd")) {
				out->sweetd = ival;
			} else if (pro7_key_eq_n(key, klen, "pro7_prewarm")) {
				out->pro7_prewarm = ival;
			} else if (pro7_key_eq_n(key, klen, "pro7_rescue")) {
				out->pro7_rescue = ival;
			} else if (pro7_key_eq_n(key, klen, "jetsam_mem_mb")) {
				out->jetsam_mem_mb = ival;
			}
		}
	}

	out->stage_explicit = (out->pro7_sb_stage >= (int32_t)PRO7_STAGE_1_HELLO &&
	    out->pro7_sb_stage <= (int32_t)PRO7_STAGE_5_FULL_DAILY);
	out->effective_stage = pro7_infer_stage(out);
}

/* --------------------------------------------------------------------------
 * 2. Conditional /redwood/etc/inject.conf filter -> sysctl kern.exec_inject
 * -------------------------------------------------------------------------- */

typedef enum {
	PRO7_INJECT_ALLOW = 0,
	PRO7_INJECT_SYNTHESIZED,
	PRO7_INJECT_DROP_RUCA_NOT_2,
	PRO7_INJECT_DROP_RUCA_WILDCARD,
	PRO7_INJECT_DROP_REAR_DISABLED,
	PRO7_INJECT_DROP_BLUR_DISABLED,
	PRO7_INJECT_DROP_VCODEC_DISABLED,
	PRO7_INJECT_DROP_NOT_SB_STAGE,
	PRO7_INJECT_DROP_MISSING_FILE,
	PRO7_INJECT_DROP_INVALID
} pro7_inject_decision_t;

typedef struct {
	char library[PRO7_MAX_PATH_LEN];
	char targets[PRO7_MAX_TARGET_LEN];
	pro7_inject_decision_t decision;
} pro7_inject_rule_log_t;

typedef bool (*pro7_file_exists_fn)(const char *path, void *ctx);

typedef struct {
	pro7_file_exists_fn file_exists;   /* optional; NULL skips existence check */
	void *file_exists_ctx;
	bool synthesize_sb_bridge;         /* ensure libpro7_sb_bridge.dylib in Stage 3+ */
	bool synthesize_vcodec_vt;         /* ensure libpro7_vcodec_vt.dylib when vdec||venc */
	bool drop_gl_if_no_osmesa;         /* drop libhakios.gl.dylib if OSMesa unavailable */
	bool osmesa_available;             /* true if libOSMesa.8.dylib is resolvable */
} pro7_inject_filter_opts_t;

typedef struct {
	char sysctl_value[PRO7_MAX_INJECT_OUT];
	size_t sysctl_len;
	uint32_t total_seen;
	uint32_t allowed_count;
	uint32_t dropped_count;
	uint32_t synthesized_count;
	bool ruca_injected;
	bool rear_injected;
	bool a53_boost_injected;
	bool sb_bridge_injected;
	bool vcodec_vt_injected;
	bool truncated;
	uint32_t log_count;
	pro7_inject_rule_log_t logs[PRO7_MAX_INJECT_RULES];
} pro7_inject_plan_t;

static inline const char *
pro7_inject_decision_name(pro7_inject_decision_t d)
{
	switch (d) {
	case PRO7_INJECT_ALLOW:                return "allow";
	case PRO7_INJECT_SYNTHESIZED:          return "synthesized";
	case PRO7_INJECT_DROP_RUCA_NOT_2:      return "drop:vayu_ruca_scoped!=2";
	case PRO7_INJECT_DROP_RUCA_WILDCARD:   return "drop:ruca_wildcard_forbidden";
	case PRO7_INJECT_DROP_REAR_DISABLED:   return "drop:meizu_rear_amoled!=1";
	case PRO7_INJECT_DROP_BLUR_DISABLED:   return "drop:pro7_a53_fast_blur!=1";
	case PRO7_INJECT_DROP_VCODEC_DISABLED: return "drop:meizu_vdec==0&&meizu_venc==0";
	case PRO7_INJECT_DROP_NOT_SB_STAGE:    return "drop:non_springboard_stage";
	case PRO7_INJECT_DROP_MISSING_FILE:    return "drop:dylib_missing";
	case PRO7_INJECT_DROP_INVALID:         return "drop:invalid_rule";
	default:                               return "unknown";
	}
}

static inline void
pro7_inject_filter_opts_default(pro7_inject_filter_opts_t *opts)
{
	if (opts == NULL) {
		return;
	}
	opts->file_exists = NULL;
	opts->file_exists_ctx = NULL;
	opts->synthesize_sb_bridge = true;
	opts->synthesize_vcodec_vt = true;
	opts->drop_gl_if_no_osmesa = false;
	opts->osmesa_available = true;
}

static inline bool
pro7_targets_have_wildcard(const char *targets)
{
	const char *p = targets;

	if (p == NULL) {
		return false;
	}
	while (*p != '\0') {
		const char *start;
		size_t len;

		while (*p != '\0' && pro7_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		start = p;
		while (*p != '\0' && !pro7_is_space(*p)) {
			p++;
		}
		len = (size_t)(p - start);
		if (len == 1u && start[0] == '*') {
			return true;
		}
		if (len == 4u && pro7_strneq(start, "@all", 4u)) {
			return true;
		}
	}
	return false;
}

static inline bool
pro7_inject_text_safe(const char *s)
{
	size_t i;

	if (s == NULL || s[0] == '\0') {
		return false;
	}
	for (i = 0; s[i] != '\0'; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c < 0x20u || c == 0x7fu || c == ';') {
			return false;
		}
	}
	return true;
}

static inline void
pro7_inject_record_log(pro7_inject_plan_t *plan,
    const char *lib, const char *targets, pro7_inject_decision_t decision)
{
	pro7_inject_rule_log_t *entry;

	if (plan == NULL || plan->log_count >= PRO7_MAX_INJECT_RULES) {
		return;
	}
	entry = &plan->logs[plan->log_count++];
	pro7_strlcpy(entry->library, lib != NULL ? lib : "", sizeof(entry->library));
	pro7_strlcpy(entry->targets, targets != NULL ? targets : "", sizeof(entry->targets));
	entry->decision = decision;
}

static inline bool
pro7_inject_append_rule(pro7_inject_plan_t *plan,
    const char *lib, const char *targets)
{
	size_t saved = plan->sysctl_len;

	if (plan->sysctl_len > 0) {
		if (!pro7_buf_append_ch(plan->sysctl_value, sizeof(plan->sysctl_value),
		    &plan->sysctl_len, ';')) {
			plan->sysctl_len = saved;
			plan->sysctl_value[saved] = '\0';
			plan->truncated = true;
			return false;
		}
	}
	if (!pro7_buf_append(plan->sysctl_value, sizeof(plan->sysctl_value),
	    &plan->sysctl_len, lib) ||
	    !pro7_buf_append_ch(plan->sysctl_value, sizeof(plan->sysctl_value),
	    &plan->sysctl_len, ' ') ||
	    !pro7_buf_append(plan->sysctl_value, sizeof(plan->sysctl_value),
	    &plan->sysctl_len, targets)) {
		plan->sysctl_len = saved;
		plan->sysctl_value[saved] = '\0';
		plan->truncated = true;
		return false;
	}
	return true;
}

static inline pro7_inject_decision_t
pro7_inject_evaluate_rule(const pro7_bootargs_t *args,
    const pro7_inject_filter_opts_t *opts,
    const char *lib, const char *targets)
{
	const char *base;
	bool sb_stage;

	if (args == NULL || !pro7_inject_text_safe(lib) || !pro7_inject_text_safe(targets)) {
		return PRO7_INJECT_DROP_INVALID;
	}
	if (lib[0] != '/') {
		return PRO7_INJECT_DROP_INVALID;
	}

	base = pro7_basename(lib);
	sb_stage = pro7_stage_is_springboard(args->effective_stage);

	/* 1. STRICT vayu_ruca_scoped=2 guard (NEVER inject unless == 2) */
	if (pro7_streq(base, "libhakios.ruca.dylib")) {
		if (args->vayu_ruca_scoped != 2) {
			return PRO7_INJECT_DROP_RUCA_NOT_2;
		}
		if (pro7_targets_have_wildcard(targets)) {
			return PRO7_INJECT_DROP_RUCA_WILDCARD;
		}
		if (!sb_stage) {
			return PRO7_INJECT_DROP_NOT_SB_STAGE;
		}
	} else if (pro7_streq(base, "libmeizu_rear_inject.dylib")) {
		/* 2. Rear AMOLED overlay injection ONLY when meizu_rear_amoled=1 */
		if (args->meizu_rear_amoled != 1) {
			return PRO7_INJECT_DROP_REAR_DISABLED;
		}
		if (!sb_stage) {
			return PRO7_INJECT_DROP_NOT_SB_STAGE;
		}
	} else if (pro7_streq(base, "libpro7_a53_boost.dylib")) {
		/* 3. A53 fast blur boost ONLY when pro7_a53_fast_blur=1 */
		if (args->pro7_a53_fast_blur != 1) {
			return PRO7_INJECT_DROP_BLUR_DISABLED;
		}
		if (!sb_stage) {
			return PRO7_INJECT_DROP_NOT_SB_STAGE;
		}
	} else if (pro7_streq(base, "libpro7_sb_bridge.dylib")) {
		/* 4. PRO 7 SpringBoard bridge ALWAYS in SpringBoard stages (Stage 3+) */
		if (!sb_stage) {
			return PRO7_INJECT_DROP_NOT_SB_STAGE;
		}
	} else if (pro7_streq(base, "libpro7_vcodec_vt.dylib")) {
		/* 5. VideoToolbox VDEC/VENC bridge ONLY when meizu_vdec=1 || meizu_venc=1 */
		if (args->meizu_vdec != 1 && args->meizu_venc != 1) {
			return PRO7_INJECT_DROP_VCODEC_DISABLED;
		}
		if (!sb_stage) {
			return PRO7_INJECT_DROP_NOT_SB_STAGE;
		}
	} else {
		/* Standard HakiOS injection libs are only active in SpringBoard stages */
		if (!sb_stage) {
			return PRO7_INJECT_DROP_NOT_SB_STAGE;
		}
		if (pro7_streq(base, "libhakios.gl.dylib") &&
		    opts != NULL && opts->drop_gl_if_no_osmesa && !opts->osmesa_available) {
			return PRO7_INJECT_DROP_MISSING_FILE;
		}
	}

	if (opts != NULL && opts->file_exists != NULL) {
		if (!opts->file_exists(lib, opts->file_exists_ctx)) {
			return PRO7_INJECT_DROP_MISSING_FILE;
		}
	}

	return PRO7_INJECT_ALLOW;
}

static inline void
pro7_inject_mark_flags(pro7_inject_plan_t *plan, const char *lib)
{
	const char *base = pro7_basename(lib);

	if (pro7_streq(base, "libhakios.ruca.dylib")) {
		plan->ruca_injected = true;
	} else if (pro7_streq(base, "libmeizu_rear_inject.dylib")) {
		plan->rear_injected = true;
	} else if (pro7_streq(base, "libpro7_a53_boost.dylib")) {
		plan->a53_boost_injected = true;
	} else if (pro7_streq(base, "libpro7_sb_bridge.dylib")) {
		plan->sb_bridge_injected = true;
	} else if (pro7_streq(base, "libpro7_vcodec_vt.dylib")) {
		plan->vcodec_vt_injected = true;
	}
}

/*
 * Filter /redwood/etc/inject.conf contents into XNU sysctl kern.exec_inject format.
 * Pure freestanding, zero heap.
 */
static inline void
pro7_filter_inject_conf(const char *conf_text,
    const pro7_bootargs_t *args,
    const pro7_inject_filter_opts_t *opts_in,
    pro7_inject_plan_t *plan)
{
	pro7_inject_filter_opts_t def_opts;
	const pro7_inject_filter_opts_t *opts;
	const char *p;
	bool saw_sb_bridge = false;
	bool saw_vcodec_vt = false;

	if (plan == NULL) {
		return;
	}
	plan->sysctl_value[0] = '\0';
	plan->sysctl_len = 0;
	plan->total_seen = 0;
	plan->allowed_count = 0;
	plan->dropped_count = 0;
	plan->synthesized_count = 0;
	plan->ruca_injected = false;
	plan->rear_injected = false;
	plan->a53_boost_injected = false;
	plan->sb_bridge_injected = false;
	plan->vcodec_vt_injected = false;
	plan->truncated = false;
	plan->log_count = 0;

	if (args == NULL) {
		return;
	}
	if (opts_in != NULL) {
		opts = opts_in;
	} else {
		pro7_inject_filter_opts_default(&def_opts);
		opts = &def_opts;
	}

	p = conf_text != NULL ? conf_text : "";
	while (*p != '\0') {
		char lib[PRO7_MAX_PATH_LEN];
		char targets[PRO7_MAX_TARGET_LEN];
		size_t lpos = 0;
		size_t tpos = 0;
		const char *line_end = p;
		const char *cur;
		bool lib_overflow = false;
		bool tgt_overflow = false;

		while (*line_end != '\0' && *line_end != '\n') {
			line_end++;
		}

		cur = p;
		while (cur < line_end && (*cur == ' ' || *cur == '\t' || *cur == '\r')) {
			cur++;
		}
		if (cur < line_end && *cur != '#') {
			const char *tok_s;

			/* First token: library path */
			tok_s = cur;
			while (cur < line_end && !pro7_is_space(*cur)) {
				cur++;
			}
			lib[0] = '\0';
			if (!pro7_buf_append_n(lib, sizeof(lib), &lpos, tok_s, (size_t)(cur - tok_s))) {
				lib_overflow = true;
			}

			/* Remaining tokens on line: normalized single-space target list */
			targets[0] = '\0';
			while (cur < line_end) {
				while (cur < line_end && pro7_is_space(*cur)) {
					cur++;
				}
				if (cur >= line_end || *cur == '#') {
					break;
				}
				tok_s = cur;
				while (cur < line_end && !pro7_is_space(*cur)) {
					cur++;
				}
				if (tpos > 0) {
					if (!pro7_buf_append_ch(targets, sizeof(targets), &tpos, ' ')) {
						tgt_overflow = true;
						break;
					}
				}
				if (!pro7_buf_append_n(targets, sizeof(targets), &tpos, tok_s, (size_t)(cur - tok_s))) {
					tgt_overflow = true;
					break;
				}
			}

			plan->total_seen++;
			if (pro7_streq(pro7_basename(lib), "libpro7_sb_bridge.dylib")) {
				saw_sb_bridge = true;
			}
			if (pro7_streq(pro7_basename(lib), "libpro7_vcodec_vt.dylib")) {
				saw_vcodec_vt = true;
			}

			if (lib_overflow || tgt_overflow || tpos == 0) {
				plan->dropped_count++;
				pro7_inject_record_log(plan, lib, targets, PRO7_INJECT_DROP_INVALID);
			} else {
				pro7_inject_decision_t dec = pro7_inject_evaluate_rule(args, opts, lib, targets);
				if (dec == PRO7_INJECT_ALLOW) {
					if (pro7_inject_append_rule(plan, lib, targets)) {
						plan->allowed_count++;
						pro7_inject_mark_flags(plan, lib);
						pro7_inject_record_log(plan, lib, targets, PRO7_INJECT_ALLOW);
					} else {
						plan->dropped_count++;
						pro7_inject_record_log(plan, lib, targets, PRO7_INJECT_DROP_INVALID);
					}
				} else {
					plan->dropped_count++;
					pro7_inject_record_log(plan, lib, targets, dec);
				}
			}
		}

		p = (*line_end == '\n') ? (line_end + 1) : line_end;
	}

	/* Auto-synthesize libpro7_sb_bridge.dylib in SpringBoard stages if absent from inject.conf */
	if (opts->synthesize_sb_bridge && !saw_sb_bridge &&
	    pro7_stage_is_springboard(args->effective_stage)) {
		const char *sb_targets = "SpringBoard backboardd";
		pro7_inject_decision_t dec = pro7_inject_evaluate_rule(
		    args, opts, PRO7_DYLIB_SB_BRIDGE, sb_targets);
		if (dec == PRO7_INJECT_ALLOW) {
			if (pro7_inject_append_rule(plan, PRO7_DYLIB_SB_BRIDGE, sb_targets)) {
				plan->allowed_count++;
				plan->synthesized_count++;
				plan->sb_bridge_injected = true;
				pro7_inject_record_log(plan, PRO7_DYLIB_SB_BRIDGE, sb_targets,
				    PRO7_INJECT_SYNTHESIZED);
			}
		} else {
			plan->dropped_count++;
			pro7_inject_record_log(plan, PRO7_DYLIB_SB_BRIDGE, sb_targets, dec);
		}
	}

	/* Auto-synthesize libpro7_vcodec_vt.dylib when meizu_vdec=1 || meizu_venc=1 if absent */
	if (opts->synthesize_vcodec_vt && !saw_vcodec_vt &&
	    pro7_stage_is_springboard(args->effective_stage) &&
	    (args->meizu_vdec == 1 || args->meizu_venc == 1)) {
		const char *vc_targets = "mediaserverd SpringBoard Camera";
		pro7_inject_decision_t dec = pro7_inject_evaluate_rule(
		    args, opts, PRO7_DYLIB_VCODEC_VT, vc_targets);
		if (dec == PRO7_INJECT_ALLOW) {
			if (pro7_inject_append_rule(plan, PRO7_DYLIB_VCODEC_VT, vc_targets)) {
				plan->allowed_count++;
				plan->synthesized_count++;
				plan->vcodec_vt_injected = true;
				pro7_inject_record_log(plan, PRO7_DYLIB_VCODEC_VT, vc_targets,
				    PRO7_INJECT_SYNTHESIZED);
			}
		} else {
			plan->dropped_count++;
			pro7_inject_record_log(plan, PRO7_DYLIB_VCODEC_VT, vc_targets, dec);
		}
	}
}

/* --------------------------------------------------------------------------
 * 3. pro7_launchd_calm disabled.plist auditor & built-in safe generator
 * -------------------------------------------------------------------------- */

static const char *const PRO7_CALM_DISABLED_LABELS[] = {
	"com.apple.IOMFB_FDR_Loader",
	"com.apple.OTACrashCopier",
	"com.apple.OTATaskingAgent",
	"com.apple.ReportCrash",
	"com.apple.ReportCrash.Root",
	"com.apple.ReportCrashService",
	"com.apple.accessibility.axassetsd",
	"com.apple.aned",
	"com.apple.aonsensed",
	"com.apple.assistantd",
	"com.apple.audioaccessoryd",
	"com.apple.awdd",
	"com.apple.biomeagent",
	"com.apple.biomed",
	"com.apple.cloudd",
	"com.apple.coreduetd",
	"com.apple.corespotlightd",
	"com.apple.deviceaccessd",
	"com.apple.duetexpertd",
	"com.apple.fileindexerd",
	"com.apple.fitcored",
	"com.apple.homed",
	"com.apple.icloudmailagent",
	"com.apple.intelligenceplatformd",
	"com.apple.linkd",
	"com.apple.mediaanalysisd",
	"com.apple.mobile.softwareupdated",
	"com.apple.modelmanagerd",
	"com.apple.nanoprefsyncd",
	"com.apple.nanoregistryd",
	"com.apple.osanalytics.osanalyticshelper",
	"com.apple.osanalytics.osanalyticshelper.agent",
	"com.apple.pairedsyncd",
	"com.apple.parsec-fbf",
	"com.apple.photoanalysisd",
	"com.apple.prngseedd",
	"com.apple.proactived",
	"com.apple.proactiveeventtrackerd",
	"com.apple.routined",
	"com.apple.searchd",
	"com.apple.siriknowledged",
	"com.apple.softwareupdateservicesd",
	"com.apple.spotlightknowledged",
	"com.apple.suggestd",
	"com.apple.symptomsd",
	"com.apple.terminusd",
	"com.apple.tipsd",
	"com.apple.triald",
	"com.apple.watchdogd"
};

#define PRO7_CALM_DISABLED_COUNT \
	(sizeof(PRO7_CALM_DISABLED_LABELS) / sizeof(PRO7_CALM_DISABLED_LABELS[0]))

/* Must NEVER be disabled (mediaremoted alive prevents 220% SpringBoard CPU spin!) */
static const char *const PRO7_CALM_UNDISABLE_LABELS[] = {
	"com.apple.MobileInternetSharing",
	"com.apple.SpringBoard",
	"com.apple.akd",
	"com.apple.backboardd",
	"com.apple.bluetoothd",
	"com.apple.bootpd",
	"com.apple.fairplayd.H2",
	"com.apple.mDNSResponder",
	"com.apple.mDNSResponder.reloaded",
	"com.apple.mediaremoted",
	"com.apple.mediaserverd",
	"com.apple.mobileactivationd",
	"com.apple.rapportd",
	"com.apple.replayd",
	"com.apple.sapd",
	"com.apple.sharingd"
};

#define PRO7_CALM_UNDISABLE_COUNT \
	(sizeof(PRO7_CALM_UNDISABLE_LABELS) / sizeof(PRO7_CALM_UNDISABLE_LABELS[0]))

typedef enum {
	PRO7_PLIST_VAL_ABSENT = 0,
	PRO7_PLIST_VAL_TRUE = 1,
	PRO7_PLIST_VAL_FALSE = 2
} pro7_plist_bool_t;

typedef struct {
	bool xml_plausible;
	bool mediaremoted_disabled;
	bool springboard_disabled;
	bool backboardd_disabled;
	bool mediaserverd_disabled;
	uint32_t protected_disabled_count;
	uint32_t disabled_hogs_present;
	bool safe_to_install;
} pro7_calm_audit_t;

/* Lookup <key>LABEL</key> followed by whitespace and <true/> or <false/>. */
static inline pro7_plist_bool_t
pro7_plist_lookup_bool(const char *xml, size_t xml_len, const char *label)
{
	char key_tag[128];
	size_t kpos = 0;
	const char *hit;
	const char *p;
	const char *end;

	if (xml == NULL || label == NULL || xml_len == 0) {
		return PRO7_PLIST_VAL_ABSENT;
	}
	key_tag[0] = '\0';
	if (!pro7_buf_append(key_tag, sizeof(key_tag), &kpos, "<key>") ||
	    !pro7_buf_append(key_tag, sizeof(key_tag), &kpos, label) ||
	    !pro7_buf_append(key_tag, sizeof(key_tag), &kpos, "</key>")) {
		return PRO7_PLIST_VAL_ABSENT;
	}

	hit = pro7_strstr_n(xml, xml_len, key_tag);
	if (hit == NULL) {
		return PRO7_PLIST_VAL_ABSENT;
	}
	p = hit + kpos;
	end = xml + xml_len;
	while (p < end && pro7_is_space(*p)) {
		p++;
	}
	if ((size_t)(end - p) >= 7u && pro7_strneq(p, "<true/>", 7u)) {
		return PRO7_PLIST_VAL_TRUE;
	}
	if ((size_t)(end - p) >= 8u && pro7_strneq(p, "<false/>", 8u)) {
		return PRO7_PLIST_VAL_FALSE;
	}
	return PRO7_PLIST_VAL_ABSENT;
}

static inline void
pro7_calm_audit_disabled_plist(const char *xml, size_t xml_len, pro7_calm_audit_t *out)
{
	size_t i;

	if (out == NULL) {
		return;
	}
	out->xml_plausible = false;
	out->mediaremoted_disabled = false;
	out->springboard_disabled = false;
	out->backboardd_disabled = false;
	out->mediaserverd_disabled = false;
	out->protected_disabled_count = 0;
	out->disabled_hogs_present = 0;
	out->safe_to_install = false;

	if (xml == NULL || xml_len < 32u) {
		return;
	}
	if (pro7_strstr_n(xml, xml_len, "<plist") == NULL ||
	    pro7_strstr_n(xml, xml_len, "<dict>") == NULL ||
	    pro7_strstr_n(xml, xml_len, "</dict>") == NULL) {
		return;
	}
	out->xml_plausible = true;

	for (i = 0; i < PRO7_CALM_UNDISABLE_COUNT; i++) {
		const char *lbl = PRO7_CALM_UNDISABLE_LABELS[i];
		if (pro7_plist_lookup_bool(xml, xml_len, lbl) == PRO7_PLIST_VAL_TRUE) {
			out->protected_disabled_count++;
			if (pro7_streq(lbl, "com.apple.mediaremoted")) {
				out->mediaremoted_disabled = true;
			} else if (pro7_streq(lbl, "com.apple.SpringBoard")) {
				out->springboard_disabled = true;
			} else if (pro7_streq(lbl, "com.apple.backboardd")) {
				out->backboardd_disabled = true;
			} else if (pro7_streq(lbl, "com.apple.mediaserverd")) {
				out->mediaserverd_disabled = true;
			}
		}
	}

	for (i = 0; i < PRO7_CALM_DISABLED_COUNT; i++) {
		if (pro7_plist_lookup_bool(xml, xml_len, PRO7_CALM_DISABLED_LABELS[i]) == PRO7_PLIST_VAL_TRUE) {
			out->disabled_hogs_present++;
		}
	}

	/*
	 * Must keep all protected labels (especially com.apple.mediaremoted) enabled,
	 * and disable at least the core A53 background hogs.
	 */
	out->safe_to_install = out->xml_plausible &&
	    out->protected_disabled_count == 0 &&
	    !out->mediaremoted_disabled &&
	    out->disabled_hogs_present >= 10u;
}

/*
 * Emit a guaranteed-safe pro7_launchd_calm disabled.plist XML document into out.
 * All 49 A53 hogs -> <true/>; all 16 undisable services (including mediaremoted) -> <false/>.
 */
static inline bool
pro7_calm_emit_disabled_plist(char *out, size_t cap, size_t *out_len)
{
	size_t pos = 0;
	size_t i;

	if (out == NULL || cap < 256u) {
		return false;
	}
	out[0] = '\0';
	if (!pro7_buf_append(out, cap, &pos,
	    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
	    "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
	    "<plist version=\"1.0\">\n"
	    "<dict>\n")) {
		return false;
	}
	for (i = 0; i < PRO7_CALM_DISABLED_COUNT; i++) {
		if (!pro7_buf_append(out, cap, &pos, "\t<key>") ||
		    !pro7_buf_append(out, cap, &pos, PRO7_CALM_DISABLED_LABELS[i]) ||
		    !pro7_buf_append(out, cap, &pos, "</key>\n\t<true/>\n")) {
			return false;
		}
	}
	for (i = 0; i < PRO7_CALM_UNDISABLE_COUNT; i++) {
		if (!pro7_buf_append(out, cap, &pos, "\t<key>") ||
		    !pro7_buf_append(out, cap, &pos, PRO7_CALM_UNDISABLE_LABELS[i]) ||
		    !pro7_buf_append(out, cap, &pos, "</key>\n\t<false/>\n")) {
			return false;
		}
	}
	if (!pro7_buf_append(out, cap, &pos, "</dict>\n</plist>\n")) {
		return false;
	}
	if (out_len != NULL) {
		*out_len = pos;
	}
	return true;
}

/* --------------------------------------------------------------------------
 * 4. osmesa_ext=1 symlink planner, daemon planner, & pre-launchd boot plan
 * -------------------------------------------------------------------------- */

typedef enum {
	PRO7_SYMLINK_SKIP = 0,
	PRO7_SYMLINK_ALREADY_OK,
	PRO7_SYMLINK_CREATE,
	PRO7_SYMLINK_MISSING_TARGET
} pro7_symlink_action_t;

typedef struct {
	const char *link_path;
	const char *target_path;
	bool required;
	pro7_symlink_action_t action;
} pro7_symlink_entry_t;

typedef struct {
	uint32_t count;
	bool osmesa_ready;
	bool metal_ready;
	pro7_symlink_entry_t entries[PRO7_MAX_SYMLINKS];
} pro7_osmesa_plan_t;

typedef struct {
	const char *name;
	const char *binary;
	const char *arg1;
	const char *arg2;
	const char *arg3;
	const char *gated_device;
	bool enabled;
	const char *skip_reason;
} pro7_daemon_entry_t;

typedef struct {
	uint32_t count;
	uint32_t enabled_count;
	pro7_daemon_entry_t entries[PRO7_MAX_DAEMONS];
} pro7_daemon_plan_t;

typedef enum {
	PRO7_STEP_MOUNT_VAR_RAMFS = 1,
	PRO7_STEP_MOUNT_XNUSYS,
	PRO7_STEP_VERIFY_OSMESA_SYMLINKS,
	PRO7_STEP_INSTALL_DISABLED_PLISTS,
	PRO7_STEP_PROGRAM_EXEC_INJECT,
	PRO7_STEP_CONFIGURE_VNODES,
	PRO7_STEP_VERIFY_CORE_BINARIES,
	PRO7_STEP_SPAWN_CORE_DAEMONS,
	PRO7_STEP_PANFROST_PREWARM,
	PRO7_STEP_EXEC_LAUNCHD,
	PRO7_STEP_RESCUE_SPAWN_SWEETD,
	PRO7_STEP_RESCUE_SHELL_WATCHDOG
} pro7_step_kind_t;

typedef struct {
	pro7_step_kind_t kind;
	bool critical;
	const char *description;
} pro7_step_t;

typedef enum {
	PRO7_HANDOFF_LAUNCHD = 0,
	PRO7_HANDOFF_STAGE1_HELLO_RESCUE,
	PRO7_HANDOFF_STAGE2_USB_EMMC_RESCUE,
	PRO7_HANDOFF_FALLBACK_NO_XNUSYS,
	PRO7_HANDOFF_FALLBACK_MISSING_CORE_BIN,
	PRO7_HANDOFF_FALLBACK_EXPLICIT_RESCUE
} pro7_handoff_mode_t;

/*
 * Environment probe snapshot supplied by live pro7_sb_init.c or unit tests.
 * Zero side effects: the planner inspects only this struct + pro7_bootargs_t.
 */
typedef struct {
	bool xnusys_mounted;          /* true if eMMC xnusys rootfs is mounted/available */
	bool xnusys_can_mount;        /* true if mount("apfs", ...) can be attempted */
	bool var_mounted;             /* true if /private/var is already writable */

	/* osmesa_ext=1 & Metal targets */
	bool emmc_osmesa_exists;      /* /usr/lib/redwood/libOSMesa.8.dylib */
	bool ram_osmesa_exists;       /* /redwood/lib/libOSMesa.8.dylib */
	bool emmc_metal_exists;       /* /usr/lib/redwood/HakiosMetal */
	bool ram_metal_exists;        /* /redwood/lib/HakiosMetal */
	bool ram_air_link_exists;     /* /redwood/lib/libredwoodair.dylib */

	/* Core iOS binaries */
	bool bin_launchd_exists;
	bool bin_springboard_exists;
	bool bin_backboardd_exists;
	bool bin_mediaremoted_exists;

	/* Device nodes */
	bool dev_rear_fb_exists;      /* /dev/meizu-rear-fb */
	bool dev_camera_exists;       /* /dev/hakios-camera */
	bool dev_mtk_at_exists;       /* /dev/mtk-at */

	/* PRO 7 daemon & prewarm binaries */
	bool bin_sweetd_exists;
	bool bin_rear_iosd_exists;
	bool bin_camera_isp_exists;
	bool bin_at_ctshim_exists;
	bool bin_panfrost_prewarm_exists;
	bool bin_rescue_sh_exists;

	/* Config files */
	bool disabled_plist_exists;
	bool inject_conf_exists;
} pro7_env_probe_t;

typedef struct {
	pro7_boot_stage_t stage;
	pro7_handoff_mode_t handoff;
	bool will_exec_launchd;
	bool fallback_to_rescue;
	bool mediaremoted_warning;
	bool degraded_no_osmesa;
	const char *handoff_reason;

	pro7_osmesa_plan_t osmesa;
	pro7_daemon_plan_t daemons;

	uint32_t step_count;
	pro7_step_t steps[PRO7_MAX_PLAN_STEPS];
} pro7_bootstrap_plan_t;

static inline const char *
pro7_step_name(pro7_step_kind_t kind)
{
	switch (kind) {
	case PRO7_STEP_MOUNT_VAR_RAMFS:         return "mount_var_ramfs";
	case PRO7_STEP_MOUNT_XNUSYS:            return "mount_xnusys";
	case PRO7_STEP_VERIFY_OSMESA_SYMLINKS:  return "verify_osmesa_symlinks";
	case PRO7_STEP_INSTALL_DISABLED_PLISTS: return "install_disabled_plists";
	case PRO7_STEP_PROGRAM_EXEC_INJECT:     return "program_exec_inject";
	case PRO7_STEP_CONFIGURE_VNODES:        return "configure_vnodes";
	case PRO7_STEP_VERIFY_CORE_BINARIES:    return "verify_core_binaries";
	case PRO7_STEP_SPAWN_CORE_DAEMONS:      return "spawn_core_daemons";
	case PRO7_STEP_PANFROST_PREWARM:        return "panfrost_sb_prewarm";
	case PRO7_STEP_EXEC_LAUNCHD:            return "exec_launchd";
	case PRO7_STEP_RESCUE_SPAWN_SWEETD:     return "rescue_spawn_sweetd";
	case PRO7_STEP_RESCUE_SHELL_WATCHDOG:   return "rescue_shell_watchdog";
	default:                                return "unknown";
	}
}

static inline const char *
pro7_handoff_name(pro7_handoff_mode_t m)
{
	switch (m) {
	case PRO7_HANDOFF_LAUNCHD:                  return "execve(/sbin/launchd)";
	case PRO7_HANDOFF_STAGE1_HELLO_RESCUE:      return "stage1_hello_rescue";
	case PRO7_HANDOFF_STAGE2_USB_EMMC_RESCUE:   return "stage2_usb_emmc_rescue";
	case PRO7_HANDOFF_FALLBACK_NO_XNUSYS:       return "rescue_fallback_no_xnusys";
	case PRO7_HANDOFF_FALLBACK_MISSING_CORE_BIN:return "rescue_fallback_missing_core_bin";
	case PRO7_HANDOFF_FALLBACK_EXPLICIT_RESCUE: return "rescue_fallback_explicit";
	default:                                    return "unknown";
	}
}

static inline int32_t
pro7_maxvnodes_for_memsize(uint64_t memsize_bytes)
{
	uint64_t v = (memsize_bytes / 65536ULL) + 1024ULL;

	if (v > (uint64_t)PRO7_MAX_VNODES_CAP) {
		return PRO7_MAX_VNODES_CAP;
	}
	return (int32_t)v;
}

static inline void
pro7_plan_osmesa_symlinks(const pro7_bootargs_t *args,
    const pro7_env_probe_t *env,
    pro7_osmesa_plan_t *out)
{
	bool want_osmesa;
	bool want_metal;
	pro7_symlink_entry_t *e;

	if (out == NULL) {
		return;
	}
	out->count = 0;
	out->osmesa_ready = false;
	out->metal_ready = false;

	if (args == NULL || env == NULL) {
		return;
	}
	want_osmesa = (args->osmesa_ext == 1) && pro7_stage_is_springboard(args->effective_stage);
	want_metal = want_osmesa && (args->meizu_mali >= 1);

	/* 1. /redwood/lib/libOSMesa.8.dylib -> /usr/lib/redwood/libOSMesa.8.dylib */
	e = &out->entries[out->count++];
	e->link_path = PRO7_PATH_RAM_OSMESA;
	e->target_path = PRO7_PATH_EMMC_OSMESA;
	e->required = want_osmesa;
	if (!want_osmesa) {
		e->action = PRO7_SYMLINK_SKIP;
		out->osmesa_ready = env->ram_osmesa_exists;
	} else if (env->ram_osmesa_exists) {
		e->action = PRO7_SYMLINK_ALREADY_OK;
		out->osmesa_ready = true;
	} else if (env->emmc_osmesa_exists) {
		e->action = PRO7_SYMLINK_CREATE;
		out->osmesa_ready = true;
	} else {
		e->action = PRO7_SYMLINK_MISSING_TARGET;
		out->osmesa_ready = false;
	}

	/* 2. /redwood/lib/HakiosMetal -> /usr/lib/redwood/HakiosMetal */
	e = &out->entries[out->count++];
	e->link_path = PRO7_PATH_RAM_METAL;
	e->target_path = PRO7_PATH_EMMC_METAL;
	e->required = want_metal;
	if (!want_osmesa) {
		e->action = PRO7_SYMLINK_SKIP;
		out->metal_ready = env->ram_metal_exists;
	} else if (env->ram_metal_exists) {
		e->action = PRO7_SYMLINK_ALREADY_OK;
		out->metal_ready = true;
	} else if (env->emmc_metal_exists) {
		e->action = PRO7_SYMLINK_CREATE;
		out->metal_ready = true;
	} else {
		e->action = want_metal ? PRO7_SYMLINK_MISSING_TARGET : PRO7_SYMLINK_SKIP;
		out->metal_ready = false;
	}

	/* 3. /redwood/lib/libredwoodair.dylib -> libOSMesa.8.dylib (Mali AIR compiler alias) */
	e = &out->entries[out->count++];
	e->link_path = PRO7_PATH_RAM_AIR_LINK;
	e->target_path = PRO7_REL_OSMESA_TARGET;
	e->required = want_metal;
	if (!want_metal) {
		e->action = PRO7_SYMLINK_SKIP;
	} else if (env->ram_air_link_exists) {
		e->action = PRO7_SYMLINK_ALREADY_OK;
	} else if (out->osmesa_ready) {
		e->action = PRO7_SYMLINK_CREATE;
	} else {
		e->action = PRO7_SYMLINK_MISSING_TARGET;
	}
}

static inline void
pro7_plan_daemons(const pro7_bootargs_t *args,
    const pro7_env_probe_t *env,
    pro7_daemon_plan_t *out)
{
	pro7_daemon_entry_t *d;

	if (out == NULL) {
		return;
	}
	out->count = 0;
	out->enabled_count = 0;

	if (args == NULL || env == NULL) {
		return;
	}

	/* 1. sweetd (HakiOS remote control / SSH daemon; active in Stage 2+ or when sweetd=1) */
	d = &out->entries[out->count++];
	d->name = "sweetd";
	d->binary = PRO7_BIN_SWEETD;
	d->arg1 = NULL;
	d->arg2 = NULL;
	d->arg3 = NULL;
	d->gated_device = NULL;
	if (!env->bin_sweetd_exists) {
		d->enabled = false;
		d->skip_reason = "binary_missing";
	} else if (args->effective_stage >= PRO7_STAGE_2_USB_EMMC || args->sweetd >= 1) {
		d->enabled = true;
		d->skip_reason = NULL;
		out->enabled_count++;
	} else {
		d->enabled = false;
		d->skip_reason = "stage1_minimal";
	}

	/* 2. meizu_rear_iosd (ONLY if /dev/meizu-rear-fb present AND meizu_rear_amoled=1) */
	d = &out->entries[out->count++];
	d->name = "meizu_rear_iosd";
	d->binary = PRO7_BIN_REAR_IOSD;
	d->arg1 = "--device";
	d->arg2 = PRO7_DEV_REAR_FB;
	d->arg3 = "--standby";
	d->gated_device = PRO7_DEV_REAR_FB;
	if (args->meizu_rear_amoled != 1) {
		d->enabled = false;
		d->skip_reason = "bootarg_meizu_rear_amoled_off";
	} else if (!env->dev_rear_fb_exists) {
		d->enabled = false;
		d->skip_reason = "device_missing";
	} else if (!env->bin_rear_iosd_exists) {
		d->enabled = false;
		d->skip_reason = "binary_missing";
	} else {
		d->enabled = true;
		d->skip_reason = NULL;
		out->enabled_count++;
	}

	/* 3. pro7_camera_isp_daemon (ONLY if /dev/hakios-camera present AND meizu_cam>=1) */
	d = &out->entries[out->count++];
	d->name = "pro7_camera_isp_daemon";
	d->binary = PRO7_BIN_CAMERA_ISP;
	d->arg1 = NULL;
	d->arg2 = NULL;
	d->arg3 = NULL;
	d->gated_device = PRO7_DEV_CAMERA;
	if (args->meizu_cam < 1) {
		d->enabled = false;
		d->skip_reason = "bootarg_meizu_cam_off";
	} else if (!env->dev_camera_exists) {
		d->enabled = false;
		d->skip_reason = "device_missing";
	} else if (!env->bin_camera_isp_exists) {
		d->enabled = false;
		d->skip_reason = "binary_missing";
	} else {
		d->enabled = true;
		d->skip_reason = NULL;
		out->enabled_count++;
	}

	/* 4. mtk_at_ctshim_adapter (ONLY if /dev/mtk-at present AND meizu_ccci>=1) */
	d = &out->entries[out->count++];
	d->name = "mtk_at_ctshim_adapter";
	d->binary = PRO7_BIN_AT_CTSHIM;
	d->arg1 = NULL;
	d->arg2 = NULL;
	d->arg3 = NULL;
	d->gated_device = PRO7_DEV_MTK_AT;
	if (args->meizu_ccci < 1) {
		d->enabled = false;
		d->skip_reason = "bootarg_meizu_ccci_off";
	} else if (!env->dev_mtk_at_exists) {
		d->enabled = false;
		d->skip_reason = "device_missing";
	} else if (!env->bin_at_ctshim_exists) {
		d->enabled = false;
		d->skip_reason = "binary_missing";
	} else {
		d->enabled = true;
		d->skip_reason = NULL;
		out->enabled_count++;
	}
}

static inline void
pro7_plan_push_step(pro7_bootstrap_plan_t *plan,
    pro7_step_kind_t kind, bool critical, const char *desc)
{
	pro7_step_t *s;

	if (plan == NULL || plan->step_count >= PRO7_MAX_PLAN_STEPS) {
		return;
	}
	s = &plan->steps[plan->step_count++];
	s->kind = kind;
	s->critical = critical;
	s->description = desc;
}

/*
 * Build the complete ordered pre-launchd bootstrap plan.
 *
 * Guarantees:
 *   - Stage 1 (hello) & Stage 2 (usb+emmc) NEVER exec /sbin/launchd and NEVER panic.
 *   - Stage 3..5 with unmounted xnusys (and no mount capability) NEVER exec /sbin/launchd:
 *     always fall back cleanly to sweetd + interactive rescue shell/watchdog.
 *   - Stage 3..5 with missing launchd, SpringBoard, or backboardd NEVER exec /sbin/launchd:
 *     always fall back cleanly to rescue shell/watchdog.
 */
static inline void
pro7_build_bootstrap_plan(const pro7_bootargs_t *args,
    const pro7_env_probe_t *env,
    pro7_bootstrap_plan_t *plan)
{
	bool xnusys_available;
	bool core_bins_ready;

	if (plan == NULL) {
		return;
	}
	plan->stage = PRO7_STAGE_1_HELLO;
	plan->handoff = PRO7_HANDOFF_STAGE1_HELLO_RESCUE;
	plan->will_exec_launchd = false;
	plan->fallback_to_rescue = true;
	plan->mediaremoted_warning = false;
	plan->degraded_no_osmesa = false;
	plan->handoff_reason = "uninitialized";
	plan->step_count = 0;
	plan->osmesa.count = 0;
	plan->osmesa.osmesa_ready = false;
	plan->osmesa.metal_ready = false;
	plan->daemons.count = 0;
	plan->daemons.enabled_count = 0;

	if (args == NULL || env == NULL) {
		pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SHELL_WATCHDOG, true,
		    "Invalid inputs; enter PID-1 rescue shell watchdog");
		return;
	}

	plan->stage = args->effective_stage;
	pro7_plan_osmesa_symlinks(args, env, &plan->osmesa);
	pro7_plan_daemons(args, env, &plan->daemons);

	/* Step 1: Always ensure writable /private/var ramfs */
	if (!env->var_mounted) {
		pro7_plan_push_step(plan, PRO7_STEP_MOUNT_VAR_RAMFS, true,
		    "Mount ramfs on /private/var and create launchd/log/run dirs");
	}

	/* Explicit rescue override always takes precedence */
	if (args->pro7_rescue >= 1) {
		plan->handoff = PRO7_HANDOFF_FALLBACK_EXPLICIT_RESCUE;
		plan->will_exec_launchd = false;
		plan->fallback_to_rescue = true;
		plan->handoff_reason = "pro7_rescue=1 requested interactive rescue mode";
		if (env->bin_sweetd_exists) {
			pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SPAWN_SWEETD, false,
			    "Spawn /redwood/bin/sweetd for SSH rescue access");
		}
		pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SHELL_WATCHDOG, true,
		    "Run interactive rescue shell + PID-1 zombie-reaper watchdog");
		return;
	}

	/* Stage 1: bare-metal XNU hello / serial / ramoops sanity (ZERO eMMC/FB/launchd) */
	if (plan->stage == PRO7_STAGE_1_HELLO) {
		plan->handoff = PRO7_HANDOFF_STAGE1_HELLO_RESCUE;
		plan->will_exec_launchd = false;
		plan->fallback_to_rescue = true;
		plan->handoff_reason = "Stage 1 bare-metal sanity mode (no eMMC/SpringBoard handoff)";
		if (args->sweetd >= 1 && env->bin_sweetd_exists) {
			pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SPAWN_SWEETD, false,
			    "Spawn /redwood/bin/sweetd (opt-in sweetd=1)");
		}
		pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SHELL_WATCHDOG, true,
		    "Stay alive in Stage-1 rescue shell / PID-1 watchdog (never kernel-panic)");
		return;
	}

	/* Stage 2+: mount eMMC xnusys if requested and not yet mounted */
	if (args->emmc_root >= 1 && !env->xnusys_mounted && env->xnusys_can_mount) {
		pro7_plan_push_step(plan, PRO7_STEP_MOUNT_XNUSYS, true,
		    "Mount eMMC xnusys rootfs read-only with DRAM COW overlay");
	}

	xnusys_available = env->xnusys_mounted || (args->emmc_root >= 1 && env->xnusys_can_mount);

	/* Stage 2: RO eMMC xnusys + MTU3 USB gadget + sweetd (no SpringBoard handoff) */
	if (plan->stage == PRO7_STAGE_2_USB_EMMC) {
		plan->handoff = PRO7_HANDOFF_STAGE2_USB_EMMC_RESCUE;
		plan->will_exec_launchd = false;
		plan->fallback_to_rescue = true;
		plan->handoff_reason = xnusys_available
		    ? "Stage 2 USB/eMMC bring-up mode (sweetd + rescue shell, no SpringBoard)"
		    : "Stage 2 USB bring-up mode (xnusys not mounted; safe sweetd + rescue shell)";
		pro7_plan_push_step(plan, PRO7_STEP_CONFIGURE_VNODES, false,
		    "Tune kern.maxvnodes for 4 GB LPDDR4X");
		if (env->bin_sweetd_exists) {
			pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SPAWN_SWEETD, false,
			    "Spawn /redwood/bin/sweetd for USB SSH diagnostics");
		}
		pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SHELL_WATCHDOG, true,
		    "Stay alive in Stage-2 rescue shell / PID-1 watchdog (never kernel-panic)");
		return;
	}

	/* Stage 3..5: SpringBoard handoff requires xnusys mounted */
	if (!xnusys_available) {
		plan->handoff = PRO7_HANDOFF_FALLBACK_NO_XNUSYS;
		plan->will_exec_launchd = false;
		plan->fallback_to_rescue = true;
		plan->handoff_reason = "eMMC xnusys not mounted; refusing launchd exec -> safe rescue fallback";
		if (env->bin_sweetd_exists) {
			pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SPAWN_SWEETD, false,
			    "Spawn /redwood/bin/sweetd for remote rescue");
		}
		pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SHELL_WATCHDOG, true,
		    "Run interactive rescue shell + PID-1 watchdog (xnusys unavailable)");
		return;
	}

	/* Step 3: Verify / create osmesa_ext=1 symlinks */
	if (args->osmesa_ext == 1) {
		pro7_plan_push_step(plan, PRO7_STEP_VERIFY_OSMESA_SYMLINKS, false,
		    "Verify/create osmesa_ext=1 symlinks (libOSMesa.8.dylib & HakiosMetal)");
		if (!plan->osmesa.osmesa_ready) {
			plan->degraded_no_osmesa = true;
		}
	}

	/* Step 4: Install pro7_launchd_calm disabled.plist & disabled.501.plist */
	pro7_plan_push_step(plan, PRO7_STEP_INSTALL_DISABLED_PLISTS, true,
	    "Install audited pro7_launchd_calm disabled.plist & disabled.501.plist (mediaremoted alive)");

	/* Step 5: Filter /redwood/etc/inject.conf & program sysctl kern.exec_inject */
	pro7_plan_push_step(plan, PRO7_STEP_PROGRAM_EXEC_INJECT, true,
	    "Filter /redwood/etc/inject.conf (strict vayu_ruca_scoped=2) -> sysctl kern.exec_inject");

	/* Step 6: Tune kern.maxvnodes for 4 GB LPDDR4X */
	pro7_plan_push_step(plan, PRO7_STEP_CONFIGURE_VNODES, false,
	    "Program sysctl kern.maxvnodes (up to 32768 for 4 GB LPDDR4X)");

	/* Step 7: Verify SpringBoard / backboardd / mediaremoted / launchd binaries */
	pro7_plan_push_step(plan, PRO7_STEP_VERIFY_CORE_BINARIES, true,
	    "Verify /sbin/launchd, SpringBoard, backboardd, and mediaremoted binaries exist");

	if (!env->bin_mediaremoted_exists) {
		plan->mediaremoted_warning = true;
	}

	core_bins_ready = env->bin_launchd_exists &&
	    env->bin_springboard_exists &&
	    env->bin_backboardd_exists &&
	    env->bin_mediaremoted_exists;

	if (!core_bins_ready) {
		plan->handoff = PRO7_HANDOFF_FALLBACK_MISSING_CORE_BIN;
		plan->will_exec_launchd = false;
		plan->fallback_to_rescue = true;
		if (!env->bin_launchd_exists) {
			plan->handoff_reason = "Missing /sbin/launchd; safe rescue fallback";
		} else if (!env->bin_springboard_exists) {
			plan->handoff_reason = "Missing SpringBoard binary; safe rescue fallback";
		} else if (!env->bin_backboardd_exists) {
			plan->handoff_reason = "Missing backboardd binary; safe rescue fallback";
		} else {
			plan->handoff_reason = "Missing mediaremoted binary (would cause 220% SpringBoard CPU spin); safe rescue fallback";
		}
		if (env->bin_sweetd_exists) {
			pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SPAWN_SWEETD, false,
			    "Spawn /redwood/bin/sweetd for remote diagnosis");
		}
		pro7_plan_push_step(plan, PRO7_STEP_RESCUE_SHELL_WATCHDOG, true,
		    "Run interactive rescue shell + PID-1 watchdog (core iOS binary missing)");
		return;
	}

	/* Step 8: Spawn core PRO 7 daemons */
	pro7_plan_push_step(plan, PRO7_STEP_SPAWN_CORE_DAEMONS, false,
	    "Spawn enabled PRO 7 daemons (sweetd, rear_iosd, camera_isp, at_ctshim)");

	/* Step 9: Optional Panfrost Midgard v5 shader/surface prewarm (Stage 4/5) */
	if (args->meizu_mali >= 1 && args->pro7_prewarm >= 1 && env->bin_panfrost_prewarm_exists) {
		pro7_plan_push_step(plan, PRO7_STEP_PANFROST_PREWARM, false,
		    "Run optional /redwood/bin/pro7_panfrost_sb_prewarm (Mali-T880 Midgard v5)");
	}

	/* Step 10: Final PID 1 handoff to /sbin/launchd -> backboardd -> SpringBoard */
	plan->handoff = PRO7_HANDOFF_LAUNCHD;
	plan->will_exec_launchd = true;
	plan->fallback_to_rescue = false;
	plan->handoff_reason = "All PRO 7 Stage-3+ preconditions verified; handing off PID 1 to /sbin/launchd";
	pro7_plan_push_step(plan, PRO7_STEP_EXEC_LAUNCHD, true,
	    "execve(\"/sbin/launchd\") -> backboardd -> SpringBoard");
}

#ifdef __cplusplus
}
#endif

#endif /* PRO7_SB_INIT_LOGIC_H */

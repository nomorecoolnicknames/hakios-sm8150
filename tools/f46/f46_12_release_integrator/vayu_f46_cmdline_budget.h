/*
 * vayu_f46_cmdline_budget.h — Pure freestanding C11 cmdline, HKBOOT01/ANDROID!
 * header, UFS slot geometry, and safety verifier for HakiOS `f46` 3-OS release
 * on POCO X3 Pro (`vayu`, SM8150 / Snapdragon 860, device `11cc4e72`).
 *
 * Covers all 3 Tri-Boot operating systems:
 *   - iOS 16.5  (`i16-f46`,  `boot` / `sde49`,  ANDROID! v1 <= 128 MiB)
 *   - iOS 27    (`i27-f46`,  `sda34@6275072`,   HKBOOT01 <= 16,384 x 4K)
 *   - macOS 13.4(`mac13-f46`,`sda35@3670016`,   HKBOOT01 <= 16,383 x 4K;
 *               strictly BEFORE `HKLAYOUT` @ `sda35@3686399`!)
 *
 * Freestanding guarantees:
 *   - Zero libc stdio / stdlib / string / heap dependencies
 *   - Compiles cleanly with `-std=c11 -ffreestanding -Wall -Wextra -Werror -Wpedantic`
 *     under both GCC and Clang, and as C++17.
 *   - Zero secrets, zero DualSense/gamepad code (only negative hygiene rejection).
 */

#ifndef _VAYU_F46_CMDLINE_BUDGET_H_
#define _VAYU_F46_CMDLINE_BUDGET_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Exact Hardware, Partition, Slot & Cmdline Constants
 *    (Verified against f12-xnuloader29/{hkboot.h,loader.c} & pack_probe_verify.py)
 * ============================================================================ */

#define VAYU_F46_CMDLINE_BUF_BYTES         4096U  /* loader.c: FULL_CMD_LEN */
#define VAYU_F46_CMDLINE_HARD_MAX          4095U  /* FULL_CMD_LEN - 1 (NUL at [4095]) */
#define VAYU_F46_CMDLINE_SAFE_MAX          3950U  /* Release safety ceiling */
#define VAYU_F46_BOOTARGS_8796_MAX         607U   /* XNU-8796 boot_args.CommandLine */
#define VAYU_F46_BOOTARGS_12377_MAX        1023U  /* XNU-12377 boot_args.commandLine */

/* Android boot image (boot / sde49) */
#define VAYU_F46_ANDROID_MAGIC_LO          0x444E41U /* checked via exact 8 bytes */
#define VAYU_F46_BOOT_PAGE_MIN             2048U
#define VAYU_F46_BOOT_PART_MAX_BYTES       (128U * 1024U * 1024U) /* 134,217,728 B */
#define VAYU_F46_ANDROID_HDR_CMD_OFF       64U
#define VAYU_F46_ANDROID_HDR_CMD_LEN       512U
#define VAYU_F46_ANDROID_HDR_EXTRA_OFF     608U
#define VAYU_F46_ANDROID_HDR_EXTRA_LEN     1024U
#define VAYU_F46_ANDROID_HDR_MIN_BYTES     1648U

/* HKBOOT01 slot geometry (f12-xnuloader29/hkboot.h) */
#define VAYU_F46_HKBOOT_MAGIC              0x3130544F4F424B48ULL /* "HKBOOT01" LE */
#define VAYU_F46_HKBOOT_VERSION            1U
#define VAYU_F46_HKBOOT_HEADER_BYTES       512U
#define VAYU_F46_HKBOOT_BLOCK_BYTES        4096U
#define VAYU_F46_HKBOOT_PAYLOAD_MAX        0x04000000U /* 64 MiB PAYLOAD_MAX_SIZE */
#define VAYU_F46_HKBOOT_FLAG_XNU12377      (1U << 0)
#define VAYU_F46_HKBOOT_FLAG_MACOS_UFS     (1U << 1)

/* iOS 27 slot: sda34 (6,291,456 blocks total; header at 6,275,072 -> 16,384 total blks) */
#define VAYU_F46_IOS27_SLOT_LBA            6275072ULL
#define VAYU_F46_IOS27_MAX_PAYLOAD_BLOCKS  16383U
#define VAYU_F46_IOS27_MAX_TOTAL_BLOCKS    16384U
#define VAYU_F46_IOS27_MAX_SLOT_BYTES      (VAYU_F46_IOS27_MAX_TOTAL_BLOCKS * VAYU_F46_HKBOOT_BLOCK_BYTES)

/* macOS 13.4 slot: sda35 (header at 3,670,016; HKLAYOUT at 3,686,399 -> STRICTLY < 3,686,399!) */
#define VAYU_F46_MACOS_SLOT_LBA            3670016ULL
#define VAYU_F46_MACOS_LAYOUT_LBA          3686399ULL
#define VAYU_F46_MACOS_MAX_PAYLOAD_BLOCKS  16382U
#define VAYU_F46_MACOS_MAX_TOTAL_BLOCKS    16383U
#define VAYU_F46_MACOS_MAX_SLOT_BYTES      (VAYU_F46_MACOS_MAX_TOTAL_BLOCKS * VAYU_F46_HKBOOT_BLOCK_BYTES)

/* Exact loader.c:5955-6140 dynamic boot-arg prefix component byte sizes (vayu, UART=0) */
#define VAYU_F46_PFX_DEBUG_BYTES           10U  /* "debug=0x8 " */
#define VAYU_F46_PFX_CPUS1_BYTES           7U   /* "cpus=1 " */
#define VAYU_F46_PFX_RD_MD0_BYTES          7U   /* "rd=md0 " */
#define VAYU_F46_PFX_HV_WDT_BYTES          13U  /* "hv_wdt_pet=1 " */
#define VAYU_F46_PFX_UFS_SHARED_BYTES      33U  /* "ufs_shared_pa=0x" + 16 hex + " " */
#define VAYU_F46_PFX_UFS_DARWIN_BYTES      108U /* first(36) + blocks(37) + write_first(35) */
#define VAYU_F46_PFX_UFS_VAR_BYTES         67U  /* var_first(33) + var_blocks(34) */
#define VAYU_F46_PFX_UFS_STAGE_BYTES       105U /* stage_first(35) + stage_blocks(36) + stage_head(34) */
#define VAYU_F46_PFX_UFS_TRIES_BYTES       35U  /* "ufs_tries_block=0x" + 16 hex + " " */
#define VAYU_F46_PFX_UFS_MACOS_BYTES       192U /* first(35)+blocks(36)+sys(40)+data_first(40)+data_blocks(41) */
#define VAYU_F46_PFX_BATTERY_BYTES         37U  /* "battery_shared_pa=0x" + 16 hex + " " */
#define VAYU_F46_PFX_FB_SPARE_BYTES        66U  /* fb_spare_pa(31) + fb_spare_frames(35) */

#define VAYU_F46_MAX_TRACKED_TOKENS        384U

enum vayu_f46_os_kind {
	VAYU_F46_OS_UNKNOWN = 0,
	VAYU_F46_OS_I16     = 1,
	VAYU_F46_OS_I27     = 2,
	VAYU_F46_OS_MAC13   = 3
};

/* Failure bitmask returned by cmdline / header / slot audits */
enum vayu_f46_err_bits {
	VAYU_F46_OK                      = 0U,
	VAYU_F46_ERR_NULL_INPUT          = (1U << 0),
	VAYU_F46_ERR_EMPTY_CMDLINE       = (1U << 1),
	VAYU_F46_ERR_NUL_TRUNCATED       = (1U << 2),
	VAYU_F46_ERR_BAD_CHAR            = (1U << 3),
	VAYU_F46_ERR_DUPLICATE_KEY       = (1U << 4),
	VAYU_F46_ERR_OVER_SAFE_3950      = (1U << 5),
	VAYU_F46_ERR_OVER_HARD_4095      = (1U << 6),
	VAYU_F46_ERR_MISSING_OS_MARKER   = (1U << 7),
	VAYU_F46_ERR_CROSS_OS_CONTAM     = (1U << 8),
	VAYU_F46_ERR_MISSING_USB_STABLE  = (1U << 9),
	VAYU_F46_ERR_BAD_RUCA_POLICY     = (1U << 10),
	VAYU_F46_ERR_FORBIDDEN_GAMEPAD   = (1U << 11),
	VAYU_F46_ERR_SECRET_LEAK         = (1U << 12),
	VAYU_F46_ERR_TOKEN_OVERFLOW      = (1U << 13),
	VAYU_F46_ERR_BAD_MAGIC           = (1U << 14),
	VAYU_F46_ERR_BAD_VERSION         = (1U << 15),
	VAYU_F46_ERR_BAD_CRC32           = (1U << 16),
	VAYU_F46_ERR_BAD_SIZE_ALIGN      = (1U << 17),
	VAYU_F46_ERR_SLOT_OVERFLOW       = (1U << 18),
	VAYU_F46_ERR_LAYOUT_COLLISION    = (1U << 19),
	VAYU_F46_ERR_BAD_PART_NAME       = (1U << 20),
	VAYU_F46_ERR_ANDROID_HDR_CMDLINE = (1U << 21)
};

/* ============================================================================
 * 2. Minimal Freestanding Helpers (Zero Libc)
 * ============================================================================ */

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

static inline size_t
vayu_f46_strnlen(const char *s, size_t max_len)
{
	size_t n = 0U;
	if (s == NULL) {
		return 0U;
	}
	while (n < max_len && s[n] != '\0') {
		n++;
	}
	return n;
}

static inline bool
vayu_f46_is_ws(char c)
{
	return (c == ' ' || c == '\t' || c == '\r' || c == '\n');
}

static inline char
vayu_f46_tolower(char c)
{
	if (c >= 'A' && c <= 'Z') {
		return (char)(c + ('a' - 'A'));
	}
	return c;
}

static inline bool
vayu_f46_is_hex(char c)
{
	return ((c >= '0' && c <= '9') ||
	        (c >= 'a' && c <= 'f') ||
	        (c >= 'A' && c <= 'F'));
}

static inline bool
vayu_f46_is_digit(char c)
{
	return (c >= '0' && c <= '9');
}

static inline bool
vayu_f46_mem_eq(const char *a, const char *b, size_t n)
{
	for (size_t i = 0U; i < n; i++) {
		if (a[i] != b[i]) {
			return false;
		}
	}
	return true;
}

static inline bool
vayu_f46_str_eq_n(const char *buf, size_t len, const char *lit)
{
	size_t llen = vayu_f46_strlen(lit);
	if (len != llen) {
		return false;
	}
	return vayu_f46_mem_eq(buf, lit, len);
}

static inline bool
vayu_f46_contains_ci(const char *hay, size_t hay_len, const char *needle)
{
	size_t nlen = vayu_f46_strlen(needle);
	if (nlen == 0U || hay_len < nlen) {
		return false;
	}
	for (size_t i = 0U; i + nlen <= hay_len; i++) {
		bool ok = true;
		for (size_t j = 0U; j < nlen; j++) {
			if (vayu_f46_tolower(hay[i + j]) != vayu_f46_tolower(needle[j])) {
				ok = false;
				break;
			}
		}
		if (ok) {
			return true;
		}
	}
	return false;
}

static inline bool
vayu_f46_starts_with_ci(const char *hay, size_t hay_len, const char *prefix)
{
	size_t plen = vayu_f46_strlen(prefix);
	if (hay_len < plen) {
		return false;
	}
	for (size_t i = 0U; i < plen; i++) {
		if (vayu_f46_tolower(hay[i]) != vayu_f46_tolower(prefix[i])) {
			return false;
		}
	}
	return true;
}

static inline uint32_t
vayu_f46_rd_le32(const uint8_t *p)
{
	return ((uint32_t)p[0]) |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static inline uint64_t
vayu_f46_rd_le64(const uint8_t *p)
{
	return ((uint64_t)vayu_f46_rd_le32(p)) |
	       (((uint64_t)vayu_f46_rd_le32(p + 4)) << 32);
}

static inline uint32_t
vayu_f46_crc32_ieee(const uint8_t *data, size_t len)
{
	uint32_t crc = 0xFFFFFFFFU;
	for (size_t i = 0U; i < len; i++) {
		crc ^= (uint32_t)data[i];
		for (unsigned b = 0U; b < 8U; b++) {
			uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
			crc = (crc >> 1) ^ (0xEDB88320U & mask);
		}
	}
	return ~crc;
}

/* ============================================================================
 * 3. Token-Bounded Boot-Arg Parser & F46 Opt-In Matrix
 * ============================================================================ */

static inline bool
vayu_f46_find_token(const char *cmdline, const char *key,
    const char **val_out, size_t *val_len_out, bool *has_eq_out)
{
	if (cmdline == NULL || key == NULL) {
		return false;
	}
	size_t klen = vayu_f46_strlen(key);
	if (klen == 0U) {
		return false;
	}
	bool found = false;
	const char *p = cmdline;
	while (*p != '\0') {
		while (*p != '\0' && vayu_f46_is_ws(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		const char *tok = p;
		while (*p != '\0' && !vayu_f46_is_ws(*p)) {
			p++;
		}
		size_t tlen = (size_t)(p - tok);
		if (tlen == klen && vayu_f46_mem_eq(tok, key, klen)) {
			/* Bare token match; first occurrence wins (XNU PE_parse_boot_argn semantics) */
			if (!found) {
				found = true;
				if (val_out != NULL) {
					*val_out = tok + tlen;
				}
				if (val_len_out != NULL) {
					*val_len_out = 0U;
				}
				if (has_eq_out != NULL) {
					*has_eq_out = false;
				}
			}
		} else if (tlen > klen && vayu_f46_mem_eq(tok, key, klen) && tok[klen] == '=') {
			if (!found) {
				found = true;
				if (val_out != NULL) {
					*val_out = tok + klen + 1U;
				}
				if (val_len_out != NULL) {
					*val_len_out = tlen - klen - 1U;
				}
				if (has_eq_out != NULL) {
					*has_eq_out = true;
				}
			}
		}
	}
	return found;
}

static inline bool
vayu_f46_parse_u32_val(const char *val, size_t vlen, uint32_t *out)
{
	if (val == NULL || vlen == 0U || out == NULL) {
		return false;
	}
	uint64_t acc = 0ULL;
	size_t i = 0U;
	uint32_t base = 10U;
	if (vlen > 2U && val[0] == '0' && (val[1] == 'x' || val[1] == 'X')) {
		base = 16U;
		i = 2U;
	}
	for (; i < vlen; i++) {
		char c = val[i];
		uint32_t d = 0U;
		if (c >= '0' && c <= '9') {
			d = (uint32_t)(c - '0');
		} else if (base == 16U && c >= 'a' && c <= 'f') {
			d = (uint32_t)(10 + (c - 'a'));
		} else if (base == 16U && c >= 'A' && c <= 'F') {
			d = (uint32_t)(10 + (c - 'A'));
		} else {
			return false;
		}
		acc = acc * (uint64_t)base + (uint64_t)d;
		if (acc > 0xFFFFFFFFULL) {
			return false;
		}
	}
	*out = (uint32_t)acc;
	return true;
}

static inline bool
vayu_f46_get_u32(const char *cmdline, const char *key, uint32_t *out)
{
	const char *v = NULL;
	size_t vlen = 0U;
	bool has_eq = false;
	if (!vayu_f46_find_token(cmdline, key, &v, &vlen, &has_eq) || !has_eq) {
		return false;
	}
	return vayu_f46_parse_u32_val(v, vlen, out);
}

/* F46 unified opt-in boot-arg resolution (default OFF, explicit =0 ALWAYS wins) */
struct vayu_f46_feature_flags {
	bool usb_stable;
	uint32_t ruca_scoped_mode;
	bool has_ruca_scoped;
	bool fp_bio_ta;
	bool fp_f45;
	bool wifi_persist;
	bool venus_enabled;
	uint32_t venus_pwr;
	bool en2_isolate;
	bool cell27_outdoor;
	bool fluency27;
};

static inline struct vayu_f46_feature_flags
vayu_f46_resolve_features(enum vayu_f46_os_kind os_kind, const char *cmdline)
{
	struct vayu_f46_feature_flags f;
	f.usb_stable = false;
	f.ruca_scoped_mode = 0U;
	f.has_ruca_scoped = false;
	f.fp_bio_ta = false;
	f.fp_f45 = false;
	f.wifi_persist = false;
	f.venus_enabled = false;
	f.venus_pwr = 0U;
	f.en2_isolate = false;
	f.cell27_outdoor = false;
	f.fluency27 = false;

	if (cmdline == NULL) {
		return f;
	}
	uint32_t v = 0U;
	if (vayu_f46_get_u32(cmdline, "vayu_usb_stable", &v)) {
		f.usb_stable = (v != 0U);
	}
	if (vayu_f46_get_u32(cmdline, "vayu_ruca_scoped", &v)) {
		f.has_ruca_scoped = true;
		f.ruca_scoped_mode = v;
	}
	if (vayu_f46_get_u32(cmdline, "vayu_fp_bio_ta", &v)) {
		f.fp_bio_ta = (v != 0U);
	}
	if (vayu_f46_get_u32(cmdline, "vayu_fp_f45", &v)) {
		f.fp_f45 = (v != 0U);
	}
	if (vayu_f46_get_u32(cmdline, "vayu_wifi_persist", &v)) {
		f.wifi_persist = (v != 0U);
	}
	if (os_kind == VAYU_F46_OS_I27) {
		if (vayu_f46_get_u32(cmdline, "vayu_venus27", &v)) {
			f.venus_enabled = (v != 0U);
		}
	} else {
		if (vayu_f46_get_u32(cmdline, "vayu_venus", &v)) {
			f.venus_enabled = (v != 0U);
		}
	}
	if (vayu_f46_get_u32(cmdline, "vayu_venus_pwr", &v)) {
		f.venus_pwr = v;
	}
	if (vayu_f46_get_u32(cmdline, "vayu_en2_isolate", &v)) {
		f.en2_isolate = (v != 0U);
	}
	if (vayu_f46_get_u32(cmdline, "vayu_cell27_outdoor", &v)) {
		f.cell27_outdoor = (v != 0U);
	}
	if (vayu_f46_get_u32(cmdline, "vayu_fluency27", &v)) {
		f.fluency27 = (v != 0U);
	}
	return f;
}

/* ============================================================================
 * 4. Exact loader.c:5955-6140 Dynamic Prefix Calculator
 * ============================================================================ */

struct vayu_f46_prefix_opts {
	bool has_ramdisk;
	bool wdt_armed;
	bool has_darwin_layout;
	bool has_stage_blocks;
	bool has_tries_block;
	bool has_macos_layout;
};

static inline uint32_t
vayu_f46_calc_loader_prefix(const char *cmdline, const struct vayu_f46_prefix_opts *opts)
{
	if (cmdline == NULL || opts == NULL) {
		return 0U;
	}
	uint32_t total = VAYU_F46_PFX_DEBUG_BYTES; /* "debug=0x8 " always on vayu (UART=0) */

	bool has_cpus = vayu_f46_find_token(cmdline, "cpus", NULL, NULL, NULL) ||
	                vayu_f46_find_token(cmdline, "cpumask", NULL, NULL, NULL);
	if (!has_cpus) {
		total += VAYU_F46_PFX_CPUS1_BYTES;
	}

	bool has_rd = vayu_f46_find_token(cmdline, "rd", NULL, NULL, NULL);
	if (opts->has_ramdisk && !has_rd) {
		total += VAYU_F46_PFX_RD_MD0_BYTES;
	}

	if (opts->wdt_armed) {
		total += VAYU_F46_PFX_HV_WDT_BYTES;
	}

	uint32_t ufs_val = 0U;
	uint32_t macos_ufs = 0U;
	bool has_ufs = (vayu_f46_get_u32(cmdline, "ufs", &ufs_val) && ufs_val != 0U);
	bool has_mac_ufs = (vayu_f46_get_u32(cmdline, "macos_ufs", &macos_ufs) && macos_ufs == 1U);
	bool block_enabled = has_ufs || has_mac_ufs;
	if (block_enabled) {
		total += VAYU_F46_PFX_UFS_SHARED_BYTES;
		total += VAYU_F46_PFX_UFS_DARWIN_BYTES;
		if (opts->has_darwin_layout) {
			total += VAYU_F46_PFX_UFS_VAR_BYTES;
			if (opts->has_stage_blocks) {
				total += VAYU_F46_PFX_UFS_STAGE_BYTES;
			}
			if (opts->has_tries_block) {
				total += VAYU_F46_PFX_UFS_TRIES_BYTES;
			}
		}
		if (has_mac_ufs && opts->has_macos_layout) {
			total += VAYU_F46_PFX_UFS_MACOS_BYTES;
		}
	}

	uint32_t batt_val = 0U;
	if (vayu_f46_get_u32(cmdline, "battery", &batt_val) && batt_val == 1U) {
		total += VAYU_F46_PFX_BATTERY_BYTES;
	}

	uint32_t fb_spare = 0U;
	if (vayu_f46_get_u32(cmdline, "fb_spare", &fb_spare) && fb_spare >= 1U && fb_spare <= 3U) {
		total += VAYU_F46_PFX_FB_SPARE_BYTES;
	}

	return total;
}

/* ============================================================================
 * 5. Hygiene Scanners (Forbidden Gamepad Tokens & Secret Leak Detection)
 * ============================================================================ */

static inline bool
vayu_f46_token_is_forbidden_gamepad(const char *tok, size_t tlen)
{
	/* Strictly reject any DualSense / DualShock / gamepad boot-arg or VID */
	static const char *const k_deny[] = {
		"dualsense",
		"dualshock",
		"gamepad",
		"hid_ds",
		"054c",
		"0ce6",
		"vayu_ds_",
		"vayu_gc_"
	};
	for (size_t i = 0U; i < sizeof(k_deny) / sizeof(k_deny[0]); i++) {
		if (vayu_f46_contains_ci(tok, tlen, k_deny[i])) {
			return true;
		}
	}
	return false;
}

static inline bool
vayu_f46_token_is_secret_leak(const char *tok, size_t tlen)
{
	/* 1. Explicit credential/token prefixes anywhere in token */
	static const char *const k_secret_prefixes[] = {
		"glpat-",
		"ghp_",
		"gho_",
		"github_pat_",
		"sk-ant-",
		"sk-proj-",
		"akia",
		"eyjhb" /* JWT header base64 */
	};
	for (size_t i = 0U; i < sizeof(k_secret_prefixes) / sizeof(k_secret_prefixes[0]); i++) {
		if (vayu_f46_contains_ci(tok, tlen, k_secret_prefixes[i])) {
			return true;
		}
	}

	/* Split key=val if present */
	size_t eq = tlen;
	for (size_t i = 0U; i < tlen; i++) {
		if (tok[i] == '=') {
			eq = i;
			break;
		}
	}
	if (eq < tlen) {
		const char *key = tok;
		size_t klen = eq;
		const char *val = tok + eq + 1U;
		size_t vlen = tlen - eq - 1U;

		/* 2. Sensitive key names carrying inline values (except boolean/file switches like vayu_wifi_pmk_file=1) */
		bool is_pmk_file_switch = vayu_f46_str_eq_n(key, klen, "vayu_wifi_pmk_file");
		if (!is_pmk_file_switch && vlen > 0U) {
			static const char *const k_secret_keys[] = {
				"wifi_psk", "wifi_pass", "wifi_pmk", "passphrase", "password",
				"psk", "pmk", "imsi", "iccid", "imei", "phone_num", "msisdn",
				"api_key", "secret", "auth_token", "sweetd_token", "gitlab_token"
			};
			for (size_t i = 0U; i < sizeof(k_secret_keys) / sizeof(k_secret_keys[0]); i++) {
				if (vayu_f46_contains_ci(key, klen, k_secret_keys[i])) {
					return true;
				}
			}
		}

		/* 3. Any 64-hex-char value (WPA2 PMK / raw 256-bit key) */
		if (vlen == 64U) {
			bool all_hex = true;
			for (size_t i = 0U; i < vlen; i++) {
				if (!vayu_f46_is_hex(val[i])) {
					all_hex = false;
					break;
				}
			}
			if (all_hex) {
				return true;
			}
		}

		/* 4. 15-digit IMEI / IMSI or 19-20-digit ICCID or +79... phone number in value */
		if (vlen >= 11U && vlen <= 20U) {
			if (val[0] == '+' && vlen >= 11U) {
				bool rest_digits = true;
				for (size_t i = 1U; i < vlen; i++) {
					if (!vayu_f46_is_digit(val[i])) {
						rest_digits = false;
						break;
					}
				}
				if (rest_digits) {
					return true;
				}
			}
			bool all_digits = true;
			for (size_t i = 0U; i < vlen; i++) {
				if (!vayu_f46_is_digit(val[i])) {
					all_digits = false;
					break;
				}
			}
			if (all_digits && (vlen == 15U || vlen == 19U || vlen == 20U)) {
				return true;
			}
		}
	}
	return false;
}

/* ============================================================================
 * 6. Full Cmdline Budget & Safety Auditor
 * ============================================================================ */

struct vayu_f46_cmdline_audit {
	uint32_t err_mask;
	size_t   payload_len;
	uint32_t word_count;
	uint32_t loader_prefix_typical; /* var + darwin (+ macos_layout on mac13) + battery */
	uint32_t loader_prefix_worst;   /* typical + stage_blocks */
	size_t   live_len_typical;
	size_t   live_len_worst;
	bool     fits_safe_3950_typical;
	bool     fits_safe_3950_worst;
	bool     fits_hard_4095_worst;
	struct vayu_f46_feature_flags features;
};

static inline uint32_t
vayu_f46_audit_cmdline(enum vayu_f46_os_kind os_kind, const char *raw_buf,
    size_t raw_buf_len, bool has_ramdisk, struct vayu_f46_cmdline_audit *out)
{
	struct vayu_f46_cmdline_audit rep;
	rep.err_mask = VAYU_F46_OK;
	rep.payload_len = 0U;
	rep.word_count = 0U;
	rep.loader_prefix_typical = 0U;
	rep.loader_prefix_worst = 0U;
	rep.live_len_typical = 0U;
	rep.live_len_worst = 0U;
	rep.fits_safe_3950_typical = false;
	rep.fits_safe_3950_worst = false;
	rep.fits_hard_4095_worst = false;

	if (raw_buf == NULL || raw_buf_len == 0U) {
		rep.err_mask |= VAYU_F46_ERR_NULL_INPUT;
		rep.features = vayu_f46_resolve_features(os_kind, NULL);
		if (out != NULL) {
			*out = rep;
		}
		return rep.err_mask;
	}

	/* 1. Verify NUL termination inside raw_buf_len (zero truncation) */
	size_t slen = vayu_f46_strnlen(raw_buf, raw_buf_len);
	if (slen == raw_buf_len) {
		rep.err_mask |= VAYU_F46_ERR_NUL_TRUNCATED;
		rep.features = vayu_f46_resolve_features(os_kind, NULL);
		if (out != NULL) {
			*out = rep;
		}
		return rep.err_mask;
	}
	rep.payload_len = slen;

	/* Trim trailing whitespace for effective length check, reject control/non-ASCII */
	for (size_t i = 0U; i < slen; i++) {
		unsigned char ch = (unsigned char)raw_buf[i];
		if (ch < 0x20U || ch >= 0x7FU) {
			if (ch != '\n' && ch != '\r' && ch != '\t') {
				rep.err_mask |= VAYU_F46_ERR_BAD_CHAR;
			}
		}
	}

	/* 2. Tokenize, detect duplicate keys, scan for forbidden gamepad tokens & secrets */
	const char *tok_starts[VAYU_F46_MAX_TRACKED_TOKENS];
	size_t tok_key_lens[VAYU_F46_MAX_TRACKED_TOKENS];
	uint32_t ntok = 0U;

	const char *p = raw_buf;
	while (*p != '\0') {
		while (*p != '\0' && vayu_f46_is_ws(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		const char *tok = p;
		while (*p != '\0' && !vayu_f46_is_ws(*p)) {
			p++;
		}
		size_t tlen = (size_t)(p - tok);
		size_t klen = tlen;
		for (size_t i = 0U; i < tlen; i++) {
			if (tok[i] == '=') {
				klen = i;
				break;
			}
		}

		if (vayu_f46_token_is_forbidden_gamepad(tok, tlen)) {
			rep.err_mask |= VAYU_F46_ERR_FORBIDDEN_GAMEPAD;
		}
		if (vayu_f46_token_is_secret_leak(tok, tlen)) {
			rep.err_mask |= VAYU_F46_ERR_SECRET_LEAK;
		}

		/* Duplicate key check */
		for (uint32_t j = 0U; j < ntok; j++) {
			if (tok_key_lens[j] == klen && vayu_f46_mem_eq(tok_starts[j], tok, klen)) {
				rep.err_mask |= VAYU_F46_ERR_DUPLICATE_KEY;
				break;
			}
		}
		if (ntok < VAYU_F46_MAX_TRACKED_TOKENS) {
			tok_starts[ntok] = tok;
			tok_key_lens[ntok] = klen;
			ntok++;
		} else {
			rep.err_mask |= VAYU_F46_ERR_TOKEN_OVERFLOW;
		}
	}
	rep.word_count = ntok;
	if (ntok == 0U) {
		rep.err_mask |= VAYU_F46_ERR_EMPTY_CMDLINE;
	}

	/* 3. Compute exact loader.c typical and worst-case prefixes */
	struct vayu_f46_prefix_opts p_typ;
	p_typ.has_ramdisk = has_ramdisk;
	p_typ.wdt_armed = true;
	p_typ.has_darwin_layout = true;
	p_typ.has_stage_blocks = false;
	p_typ.has_tries_block = false;
	p_typ.has_macos_layout = (os_kind == VAYU_F46_OS_MAC13);

	struct vayu_f46_prefix_opts p_worst = p_typ;
	p_worst.has_stage_blocks = true;

	rep.loader_prefix_typical = vayu_f46_calc_loader_prefix(raw_buf, &p_typ);
	rep.loader_prefix_worst = vayu_f46_calc_loader_prefix(raw_buf, &p_worst);
	rep.live_len_typical = slen + (size_t)rep.loader_prefix_typical;
	rep.live_len_worst = slen + (size_t)rep.loader_prefix_worst;
	rep.fits_safe_3950_typical = (rep.live_len_typical <= VAYU_F46_CMDLINE_SAFE_MAX);
	rep.fits_safe_3950_worst = (rep.live_len_worst <= VAYU_F46_CMDLINE_SAFE_MAX);
	rep.fits_hard_4095_worst = (rep.live_len_worst <= VAYU_F46_CMDLINE_HARD_MAX);

	if (!rep.fits_safe_3950_worst) {
		rep.err_mask |= VAYU_F46_ERR_OVER_SAFE_3950;
	}
	if (!rep.fits_hard_4095_worst) {
		rep.err_mask |= VAYU_F46_ERR_OVER_HARD_4095;
	}

	/* 4. OS identity & cross-OS contamination guards */
	uint32_t v = 0U;
	bool has_xnu12377 = vayu_f46_get_u32(raw_buf, "xnu", &v) && (v == 12377U);
	bool has_vayu27   = vayu_f46_get_u32(raw_buf, "vayu27", &v) && (v == 1U);
	bool has_ufs2     = vayu_f46_get_u32(raw_buf, "ufs", &v) && (v == 2U);
	bool has_mac_ufs  = vayu_f46_get_u32(raw_buf, "macos_ufs", &v) && (v == 1U);
	bool has_mac_abi  = vayu_f46_find_token(raw_buf, "macos_abi", NULL, NULL, NULL);

	const char *rv = NULL;
	size_t rvlen = 0U;
	bool req = false;
	bool has_root_darwin = vayu_f46_find_token(raw_buf, "root_apfs", &rv, &rvlen, &req) &&
	                       req && vayu_f46_str_eq_n(rv, rvlen, "ufs_darwin");
	bool has_ufsroot_i27 = vayu_f46_find_token(raw_buf, "ufsroot", &rv, &rvlen, &req) &&
	                       req && vayu_f46_str_eq_n(rv, rvlen, "ios27");
	bool has_mac_root    = vayu_f46_find_token(raw_buf, "macos_root", &rv, &rvlen, &req) &&
	                       req && vayu_f46_str_eq_n(rv, rvlen, "ufs_macos_sys");

	if (os_kind == VAYU_F46_OS_I16) {
		if (!has_ufs2 || !has_root_darwin) {
			rep.err_mask |= VAYU_F46_ERR_MISSING_OS_MARKER;
		}
		if (has_xnu12377 || has_vayu27 || has_mac_ufs || has_mac_abi || has_ufsroot_i27) {
			rep.err_mask |= VAYU_F46_ERR_CROSS_OS_CONTAM;
		}
	} else if (os_kind == VAYU_F46_OS_I27) {
		if (!has_xnu12377 || !has_vayu27 || !has_ufsroot_i27) {
			rep.err_mask |= VAYU_F46_ERR_MISSING_OS_MARKER;
		}
		if (has_root_darwin || has_mac_ufs || has_mac_abi || has_mac_root) {
			rep.err_mask |= VAYU_F46_ERR_CROSS_OS_CONTAM;
		}
	} else if (os_kind == VAYU_F46_OS_MAC13) {
		if (!has_mac_ufs || !has_mac_abi || !has_mac_root) {
			rep.err_mask |= VAYU_F46_ERR_MISSING_OS_MARKER;
		}
		if (has_xnu12377 || has_vayu27 || has_root_darwin || has_ufsroot_i27) {
			rep.err_mask |= VAYU_F46_ERR_CROSS_OS_CONTAM;
		}
	}

	/* 5. Required safety flags */
	rep.features = vayu_f46_resolve_features(os_kind, raw_buf);
	if (!rep.features.usb_stable) {
		rep.err_mask |= VAYU_F46_ERR_MISSING_USB_STABLE;
	}
	if (os_kind == VAYU_F46_OS_I16 || os_kind == VAYU_F46_OS_I27) {
		/* Strict Russian-domain-only MinCifry scoping MUST be mode=2 on both iOSes */
		if (!rep.features.has_ruca_scoped || rep.features.ruca_scoped_mode != 2U) {
			rep.err_mask |= VAYU_F46_ERR_BAD_RUCA_POLICY;
		}
	}

	if (out != NULL) {
		*out = rep;
	}
	return rep.err_mask;
}

/* ============================================================================
 * 7. Binary ANDROID! Boot Image & HKBOOT01 Slot Geometry Verifiers
 * ============================================================================ */

struct vayu_f46_slot_report {
	uint32_t err_mask;
	uint32_t os_kind;
	uint32_t payload_size;
	uint64_t payload_blocks;
	uint64_t total_blocks;
	uint64_t start_lba;
	uint64_t last_lba_inclusive;
	uint32_t flags;
};

static inline uint32_t
vayu_f46_validate_slot_bounds(enum vayu_f46_os_kind os_kind, uint64_t file_bytes,
    uint64_t payload_blocks, bool is_hkboot_slot, struct vayu_f46_slot_report *out)
{
	struct vayu_f46_slot_report r;
	r.err_mask = VAYU_F46_OK;
	r.os_kind = (uint32_t)os_kind;
	r.payload_size = 0U;
	r.payload_blocks = payload_blocks;
	r.total_blocks = 0ULL;
	r.start_lba = 0ULL;
	r.last_lba_inclusive = 0ULL;
	r.flags = 0U;

	if (file_bytes == 0ULL) {
		r.err_mask |= VAYU_F46_ERR_BAD_SIZE_ALIGN;
		if (out != NULL) {
			*out = r;
		}
		return r.err_mask;
	}

	if (!is_hkboot_slot) {
		/* Raw Android boot image (boot / sde49, max 128 MiB, 2048 B aligned) */
		if ((file_bytes % VAYU_F46_BOOT_PAGE_MIN) != 0ULL) {
			r.err_mask |= VAYU_F46_ERR_BAD_SIZE_ALIGN;
		}
		if (file_bytes > (uint64_t)VAYU_F46_BOOT_PART_MAX_BYTES) {
			r.err_mask |= VAYU_F46_ERR_SLOT_OVERFLOW;
		}
		r.total_blocks = file_bytes / VAYU_F46_BOOT_PAGE_MIN;
		if (out != NULL) {
			*out = r;
		}
		return r.err_mask;
	}

	/* HKBOOT01 slot: 1 header block (4096 B) + payload_blocks * 4096 B */
	if ((file_bytes % VAYU_F46_HKBOOT_BLOCK_BYTES) != 0ULL) {
		r.err_mask |= VAYU_F46_ERR_BAD_SIZE_ALIGN;
	}
	uint64_t file_blocks = file_bytes / VAYU_F46_HKBOOT_BLOCK_BYTES;
	uint64_t needed_blocks = 1ULL + payload_blocks;
	r.total_blocks = file_blocks;
	if (payload_blocks == 0ULL || file_blocks < needed_blocks || file_blocks != needed_blocks) {
		r.err_mask |= VAYU_F46_ERR_BAD_SIZE_ALIGN;
	}

	if (os_kind == VAYU_F46_OS_I27) {
		r.start_lba = VAYU_F46_IOS27_SLOT_LBA;
		r.last_lba_inclusive = (file_blocks > 0ULL) ? (r.start_lba + file_blocks - 1ULL) : r.start_lba;
		if (payload_blocks > (uint64_t)VAYU_F46_IOS27_MAX_PAYLOAD_BLOCKS ||
		    file_blocks > (uint64_t)VAYU_F46_IOS27_MAX_TOTAL_BLOCKS ||
		    file_bytes > (uint64_t)VAYU_F46_IOS27_MAX_SLOT_BYTES) {
			r.err_mask |= VAYU_F46_ERR_SLOT_OVERFLOW;
		}
	} else if (os_kind == VAYU_F46_OS_MAC13) {
		r.start_lba = VAYU_F46_MACOS_SLOT_LBA;
		r.last_lba_inclusive = (file_blocks > 0ULL) ? (r.start_lba + file_blocks - 1ULL) : r.start_lba;
		if (payload_blocks > (uint64_t)VAYU_F46_MACOS_MAX_PAYLOAD_BLOCKS ||
		    file_blocks > (uint64_t)VAYU_F46_MACOS_MAX_TOTAL_BLOCKS ||
		    file_bytes > (uint64_t)VAYU_F46_MACOS_MAX_SLOT_BYTES) {
			r.err_mask |= VAYU_F46_ERR_SLOT_OVERFLOW;
		}
		/* Absolute iron invariant: macOS slot MUST end strictly BEFORE sda35@3686399! */
		if (r.last_lba_inclusive >= VAYU_F46_MACOS_LAYOUT_LBA) {
			r.err_mask |= VAYU_F46_ERR_LAYOUT_COLLISION;
		}
	} else {
		r.err_mask |= VAYU_F46_ERR_BAD_PART_NAME;
	}

	if (out != NULL) {
		*out = r;
	}
	return r.err_mask;
}

static inline uint32_t
vayu_f46_verify_hkboot_header(const uint8_t *hdr_block, size_t block_len,
    uint64_t total_file_bytes, enum vayu_f46_os_kind expected_os,
    struct vayu_f46_slot_report *out)
{
	struct vayu_f46_slot_report rep;
	rep.err_mask = VAYU_F46_OK;
	rep.os_kind = 0U;
	rep.payload_size = 0U;
	rep.payload_blocks = 0ULL;
	rep.total_blocks = 0ULL;
	rep.start_lba = 0ULL;
	rep.last_lba_inclusive = 0ULL;
	rep.flags = 0U;

	if (hdr_block == NULL || block_len < VAYU_F46_HKBOOT_HEADER_BYTES) {
		rep.err_mask |= VAYU_F46_ERR_NULL_INPUT;
		if (out != NULL) {
			*out = rep;
		}
		return rep.err_mask;
	}

	uint64_t magic = vayu_f46_rd_le64(hdr_block + 0U);
	if (magic != VAYU_F46_HKBOOT_MAGIC) {
		rep.err_mask |= VAYU_F46_ERR_BAD_MAGIC;
		if (out != NULL) {
			*out = rep;
		}
		return rep.err_mask;
	}

	/* Verify IEEE CRC-32 with header_crc32 field [20..23] zeroed */
	uint8_t copy[VAYU_F46_HKBOOT_HEADER_BYTES];
	for (size_t i = 0U; i < VAYU_F46_HKBOOT_HEADER_BYTES; i++) {
		copy[i] = hdr_block[i];
	}
	copy[20] = 0U;
	copy[21] = 0U;
	copy[22] = 0U;
	copy[23] = 0U;
	uint32_t stored_crc = vayu_f46_rd_le32(hdr_block + 20U);
	uint32_t calc_crc = vayu_f46_crc32_ieee(copy, VAYU_F46_HKBOOT_HEADER_BYTES);
	if (stored_crc != calc_crc) {
		rep.err_mask |= VAYU_F46_ERR_BAD_CRC32;
	}

	uint32_t version = vayu_f46_rd_le32(hdr_block + 8U);
	if (version != VAYU_F46_HKBOOT_VERSION) {
		rep.err_mask |= VAYU_F46_ERR_BAD_VERSION;
	}

	uint32_t os_kind = vayu_f46_rd_le32(hdr_block + 12U);
	uint32_t payload_size = vayu_f46_rd_le32(hdr_block + 16U);
	uint64_t payload_blocks = vayu_f46_rd_le64(hdr_block + 24U);
	uint32_t flags = vayu_f46_rd_le32(hdr_block + 112U);

	rep.os_kind = os_kind;
	rep.payload_size = payload_size;
	rep.payload_blocks = payload_blocks;
	rep.flags = flags;

	if (expected_os != VAYU_F46_OS_UNKNOWN && os_kind != (uint32_t)expected_os) {
		rep.err_mask |= VAYU_F46_ERR_CROSS_OS_CONTAM;
	}

	/* Check NUL termination of label[32]@64, part_name[16]@96, extra_cmdline[256]@120 */
	size_t label_len = vayu_f46_strnlen((const char *)(hdr_block + 64U), 32U);
	size_t part_len = vayu_f46_strnlen((const char *)(hdr_block + 96U), 16U);
	size_t extra_len = vayu_f46_strnlen((const char *)(hdr_block + 120U), 256U);
	if (label_len == 32U || part_len == 16U || extra_len == 256U) {
		rep.err_mask |= VAYU_F46_ERR_NUL_TRUNCATED;
	}

	enum vayu_f46_os_kind eff_os = (expected_os != VAYU_F46_OS_UNKNOWN)
	    ? expected_os : (enum vayu_f46_os_kind)os_kind;
	if (eff_os == VAYU_F46_OS_I27) {
		if (!vayu_f46_str_eq_n((const char *)(hdr_block + 96U), part_len, "ios27")) {
			rep.err_mask |= VAYU_F46_ERR_BAD_PART_NAME;
		}
		if ((flags & VAYU_F46_HKBOOT_FLAG_XNU12377) == 0U ||
		    (flags & VAYU_F46_HKBOOT_FLAG_MACOS_UFS) != 0U) {
			rep.err_mask |= VAYU_F46_ERR_CROSS_OS_CONTAM;
		}
	} else if (eff_os == VAYU_F46_OS_MAC13) {
		if (!vayu_f46_str_eq_n((const char *)(hdr_block + 96U), part_len, "macos")) {
			rep.err_mask |= VAYU_F46_ERR_BAD_PART_NAME;
		}
		if ((flags & VAYU_F46_HKBOOT_FLAG_MACOS_UFS) == 0U ||
		    (flags & VAYU_F46_HKBOOT_FLAG_XNU12377) != 0U) {
			rep.err_mask |= VAYU_F46_ERR_CROSS_OS_CONTAM;
		}
	}

	if (payload_size == 0U || payload_size > VAYU_F46_HKBOOT_PAYLOAD_MAX) {
		rep.err_mask |= VAYU_F46_ERR_SLOT_OVERFLOW;
	}
	uint64_t expected_blocks = ((uint64_t)payload_size + VAYU_F46_HKBOOT_BLOCK_BYTES - 1ULL) /
	                           VAYU_F46_HKBOOT_BLOCK_BYTES;
	if (payload_blocks != expected_blocks) {
		rep.err_mask |= VAYU_F46_ERR_BAD_SIZE_ALIGN;
	}

	struct vayu_f46_slot_report bounds;
	uint32_t b_err = vayu_f46_validate_slot_bounds(eff_os, total_file_bytes, payload_blocks, true, &bounds);
	rep.err_mask |= b_err;
	rep.total_blocks = bounds.total_blocks;
	rep.start_lba = bounds.start_lba;
	rep.last_lba_inclusive = bounds.last_lba_inclusive;

	if (out != NULL) {
		*out = rep;
	}
	return rep.err_mask;
}

static inline uint32_t
vayu_f46_verify_android_header(const uint8_t *hdr, size_t hdr_len, uint64_t total_file_bytes)
{
	uint32_t err = VAYU_F46_OK;
	if (hdr == NULL || hdr_len < VAYU_F46_ANDROID_HDR_MIN_BYTES) {
		return VAYU_F46_ERR_NULL_INPUT;
	}
	static const uint8_t k_magic[8] = { 'A', 'N', 'D', 'R', 'O', 'I', 'D', '!' };
	for (size_t i = 0U; i < 8U; i++) {
		if (hdr[i] != k_magic[i]) {
			return VAYU_F46_ERR_BAD_MAGIC;
		}
	}
	uint32_t kernel_size = vayu_f46_rd_le32(hdr + 8U);
	uint32_t page_size   = vayu_f46_rd_le32(hdr + 36U);
	uint32_t hdr_ver     = vayu_f46_rd_le32(hdr + 40U);

	if (hdr_ver > 2U) {
		err |= VAYU_F46_ERR_BAD_VERSION;
	}
	if (page_size != 2048U && page_size != 4096U && page_size != 16384U) {
		err |= VAYU_F46_ERR_BAD_SIZE_ALIGN;
	}
	if (kernel_size == 0U || (uint64_t)page_size + (uint64_t)kernel_size > total_file_bytes) {
		err |= VAYU_F46_ERR_BAD_SIZE_ALIGN;
	}

	/* Header cmdline & extra_cmdline must be NUL-terminated AND empty (xnuloader ignores them) */
	size_t c1 = vayu_f46_strnlen((const char *)(hdr + VAYU_F46_ANDROID_HDR_CMD_OFF),
	                             VAYU_F46_ANDROID_HDR_CMD_LEN);
	size_t c2 = vayu_f46_strnlen((const char *)(hdr + VAYU_F46_ANDROID_HDR_EXTRA_OFF),
	                             VAYU_F46_ANDROID_HDR_EXTRA_LEN);
	if (c1 == VAYU_F46_ANDROID_HDR_CMD_LEN || c2 == VAYU_F46_ANDROID_HDR_EXTRA_LEN) {
		err |= VAYU_F46_ERR_NUL_TRUNCATED;
	}
	if (c1 > 0U || c2 > 0U) {
		err |= VAYU_F46_ERR_ANDROID_HDR_CMDLINE;
	}

	err |= vayu_f46_validate_slot_bounds(VAYU_F46_OS_I16, total_file_bytes, 0ULL, false, NULL);
	return err;
}

#ifdef __cplusplus
}
#endif

#endif /* _VAYU_F46_CMDLINE_BUDGET_H_ */

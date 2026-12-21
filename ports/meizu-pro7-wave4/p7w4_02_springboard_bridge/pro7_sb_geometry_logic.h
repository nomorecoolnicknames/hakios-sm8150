/*
 * pro7_sb_geometry_logic.h — Pure freestanding C11 logic for Meizu PRO 7 (MT6757CD)
 *   1080x1920 16:9 SpringBoard Geometry, MobileGestalt iPhone10,2 Profile,
 *   Touch Coordinate Scaling, Procedural Apple-Aesthetic Wallpaper Generator,
 *   SpringBoard Bring-Up Milestone Tracker, and mBack Gesture Router.
 *
 * ZERO libc headers (<stdbool.h>, <stddef.h>, <stdint.h> only).
 * ZERO heap allocations. ZERO floating-point library dependencies.
 * Compiles cleanly under GCC & Clang with:
 *   -std=c11 -Wall -Wextra -Wpedantic -Werror
 * and ARMv8.0-A iOS 16.5 (-mcpu=apple-a7 -mno-outline-atomics: 0 traps, 0 hints).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _PRO7_SB_GEOMETRY_LOGIC_H_
#define _PRO7_SB_GEOMETRY_LOGIC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Hardware & Display Constants (Meizu PRO 7 Standard M1792L / MT6757CD)
 * ============================================================================ */

#define PRO7_PHYS_WIDTH               1080U
#define PRO7_PHYS_HEIGHT              1920U
#define PRO7_PHYS_STRIDE_ALIGN_PX     32U
#define PRO7_PHYS_STRIDE_BYTES        4352U   /* align32(1080) * 4 = 1088 * 4 */
#define PRO7_PHYS_FRAME_BYTES         8355840U
#define PRO7_PHYS_REFRESH_HZ          60U
#define PRO7_PHYS_PANEL_DPI           423U

#define PRO7_FAST_FB_WIDTH            540U    /* fbscale=2 fbfit=3 */
#define PRO7_FAST_FB_HEIGHT           960U

/* iPhone 8 Plus (iPhone10,2 / D21AP) — exact 16:9 + physical Home/mBack match */
#define PRO7_IP8P_NATIVE_PT_W         360U    /* 360x640 @3x = 1080x1920 (1.00x) */
#define PRO7_IP8P_NATIVE_PT_H         640U
#define PRO7_IP8P_LOGICAL_PT_W        414U    /* 414x736 @3x = 1242x2208 -> 1.15x */
#define PRO7_IP8P_LOGICAL_PT_H        736U
#define PRO7_IP8P_RENDER_PX_W         1242U
#define PRO7_IP8P_RENDER_PX_H         2208U
#define PRO7_IP8P_DOWNSAMPLE_X1000    1150U   /* 1242/1080 = 2208/1920 = 1.150 */
#define PRO7_IP8P_UI_SCALE            3U
#define PRO7_IP8P_ARTWORK_SUBTYPE     1920U
#define PRO7_IP8P_HOME_BUTTON_TYPE    1U      /* Physical TouchID / mBack */
#define PRO7_IP8P_SCREEN_CLASS        9U
#define PRO7_IP8P_MG_DPI              401U
#define PRO7_IP8P_TOP_INSET_PT        20U
#define PRO7_IP8P_BOTTOM_INSET_PT     0U
#define PRO7_IP8P_CORNER_RADIUS_PT    0U
#define PRO7_IP8P_DOCK_HEIGHT_PT      96U
#define PRO7_IP8P_KB_HEIGHT_PT        226U
#define PRO7_IP8P_REACHABILITY_PT     260U

/* Optional pro7_notch_mode=1 (iPhone10,3 / D22AP swipe home-bar on 16:9) */
#define PRO7_NOTCH_PT_W               360U    /* Aspect-preserving 16:9 @3x = 1080x1920 */
#define PRO7_NOTCH_PT_H               640U
#define PRO7_NOTCH_DOWNSAMPLE_X1000   1000U
#define PRO7_NOTCH_UI_SCALE           3U
#define PRO7_NOTCH_ARTWORK_SUBTYPE    2436U
#define PRO7_NOTCH_HOME_BUTTON_TYPE   2U      /* Swipe home-bar */
#define PRO7_NOTCH_SCREEN_CLASS       15U
#define PRO7_NOTCH_MG_DPI             458U
#define PRO7_NOTCH_TOP_INSET_PT       44U
#define PRO7_NOTCH_BOTTOM_INSET_PT    34U
#define PRO7_NOTCH_CORNER_RADIUS_PT   16U
#define PRO7_NOTCH_DOCK_HEIGHT_PT     96U
#define PRO7_NOTCH_KB_HEIGHT_PT       250U    /* 216 + 34 home bar inset */
#define PRO7_NOTCH_REACHABILITY_PT    240U

/* Touch digitizer normalized axis range */
#define PRO7_TOUCH_RAW_MAX            65535U

/* Wallpaper view tag & quality thresholds */
#define PRO7_SB_WP_VIEW_TAG           0x50375750L /* 'P7WP' */
#define PRO7_WP_MIN_AVG_LUMA          20U
#define PRO7_WP_MIN_NONBLACK_PCT      90U
#define PRO7_WP_MIN_LUMA_SPREAD       30U
#define PRO7_WP_MAX_TOP_CLOCK_LUMA    145U

/* About hardware string */
#define PRO7_ABOUT_HW_TITLE           "Meizu PRO 7 (MT6757CD / Mali-T880 MP2)"
#define PRO7_SB_READY_LOG_PATH        "/var/log/pro7_sb_ready.log"

/* Darwin notification names */
#define PRO7_NOTIFY_MBACK_TAP          "com.meizu.mback.tap"
#define PRO7_NOTIFY_MBACK_DOUBLE_TAP   "com.meizu.mback.double_tap"
#define PRO7_NOTIFY_MBACK_CLICK        "com.meizu.mback.click"
#define PRO7_NOTIFY_MBACK_DOUBLE_CLICK "com.meizu.mback.double_click"
#define PRO7_NOTIFY_MBACK_LONG_PRESS   "com.meizu.mback.long_press"
#define PRO7_NOTIFY_REAR_WAKE          "com.meizu.rear.handoff.wake"
#define PRO7_NOTIFY_REAR_SLEEP         "com.meizu.rear.handoff.sleep"
#define PRO7_NOTIFY_REAR_NOTIF_DISMISS "com.meizu.rear.notif.dismiss"
#define PRO7_NOTIFY_BACKBOARD_READY    "com.meizu.pro7.backboard.ready"
#define PRO7_NOTIFY_WP_REFRESH         "com.meizu.pro7.wallpaper.refresh"

/* ============================================================================
 * 2. Freestanding String, Memory & Boot-Arg Helpers (Zero libc)
 * ============================================================================ */

static inline size_t
pro7_sb_strlen(const char *s)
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
pro7_sb_streq(const char *a, const char *b)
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

static inline bool
pro7_sb_strstr_has(const char *haystack, const char *needle)
{
	size_t i, j;
	if (haystack == NULL || needle == NULL || needle[0] == '\0') {
		return false;
	}
	for (i = 0U; haystack[i] != '\0'; i++) {
		j = 0U;
		while (needle[j] != '\0' && haystack[i + j] == needle[j]) {
			j++;
		}
		if (needle[j] == '\0') {
			return true;
		}
	}
	return false;
}

static inline void
pro7_sb_memzero(void *dst, size_t len)
{
	uint8_t *p = (uint8_t *)dst;
	size_t i;
	if (p == NULL) {
		return;
	}
	for (i = 0U; i < len; i++) {
		p[i] = 0U;
	}
}

static inline size_t
pro7_sb_strlcpy(char *dst, const char *src, size_t cap)
{
	size_t i = 0U;
	size_t slen = pro7_sb_strlen(src);
	if (dst == NULL || cap == 0U) {
		return slen;
	}
	if (src == NULL) {
		dst[0] = '\0';
		return 0U;
	}
	while (i + 1U < cap && src[i] != '\0') {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
	return slen;
}

static inline bool
pro7_sb_is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/*
 * Parse unsigned 32-bit boot-arg value (`key=123` or `key=0x1a`) with strict
 * token boundaries. Returns true if key was found with a valid integer value.
 */
static inline bool
pro7_sb_parse_bootarg_u32(const char *bootargs, const char *key, uint32_t *out_val)
{
	size_t klen;
	const char *p;

	if (bootargs == NULL || key == NULL || key[0] == '\0' || out_val == NULL) {
		return false;
	}
	klen = pro7_sb_strlen(key);
	p = bootargs;

	while (*p != '\0') {
		while (*p != '\0' && pro7_sb_is_space(*p)) {
			p++;
		}
		if (*p == '\0') {
			break;
		}
		const char *tok = p;
		while (*p != '\0' && !pro7_sb_is_space(*p)) {
			p++;
		}
		size_t tlen = (size_t)(p - tok);
		if (tlen > klen + 1U && tok[klen] == '=') {
			size_t i;
			bool match = true;
			for (i = 0U; i < klen; i++) {
				if (tok[i] != key[i]) {
					match = false;
					break;
				}
			}
			if (match) {
				const char *v = tok + klen + 1U;
				size_t vlen = tlen - (klen + 1U);
				uint64_t acc = 0ULL;
				if (vlen > 2U && v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
					size_t j;
					for (j = 2U; j < vlen; j++) {
						char c = v[j];
						uint32_t d;
						if (c >= '0' && c <= '9') {
							d = (uint32_t)(c - '0');
						} else if (c >= 'a' && c <= 'f') {
							d = (uint32_t)(c - 'a' + 10);
						} else if (c >= 'A' && c <= 'F') {
							d = (uint32_t)(c - 'A' + 10);
						} else {
							return false;
						}
						acc = (acc << 4) | (uint64_t)d;
						if (acc > 0xFFFFFFFFULL) {
							return false;
						}
					}
					*out_val = (uint32_t)acc;
					return true;
				} else {
					size_t j;
					for (j = 0U; j < vlen; j++) {
						char c = v[j];
						if (c < '0' || c > '9') {
							return false;
						}
						acc = acc * 10ULL + (uint64_t)(c - '0');
						if (acc > 0xFFFFFFFFULL) {
							return false;
						}
					}
					*out_val = (uint32_t)acc;
					return true;
				}
			}
		}
	}
	return false;
}

/* ============================================================================
 * 3. Process Classification & Opt-In Configuration
 * ============================================================================ */

typedef enum {
	PRO7_SB_PROC_IGNORE      = 0,
	PRO7_SB_PROC_SPRINGBOARD = 1,
	PRO7_SB_PROC_BACKBOARDD  = 2,
	PRO7_SB_PROC_PREFERENCES = 3,
	PRO7_SB_PROC_POSTERBOARD = 4
} pro7_sb_proc_t;

static inline pro7_sb_proc_t
pro7_sb_classify_process(const char *progname)
{
	if (progname == NULL || progname[0] == '\0') {
		return PRO7_SB_PROC_IGNORE;
	}
	if (pro7_sb_streq(progname, "SpringBoard")) {
		return PRO7_SB_PROC_SPRINGBOARD;
	}
	if (pro7_sb_streq(progname, "backboardd")) {
		return PRO7_SB_PROC_BACKBOARDD;
	}
	if (pro7_sb_streq(progname, "Preferences")) {
		return PRO7_SB_PROC_PREFERENCES;
	}
	if (pro7_sb_streq(progname, "PosterBoard")) {
		return PRO7_SB_PROC_POSTERBOARD;
	}
	return PRO7_SB_PROC_IGNORE;
}

typedef struct {
	bool     enabled;             /* pro7_sb_bridge=1 (strictly opt-in, default false) */
	bool     notch_mode;          /* pro7_notch_mode=1 -> iPhone10,3 swipe home-bar */
	bool     use_plus_logical;    /* pro7_plus_logical=1 -> 414x736 (1.15x) vs 360x640 (1.00x) */
	bool     mg_adapt_en;         /* pro7_mg_adapt=1 (inherits enabled unless =0) */
	bool     wp_fallback_en;      /* pro7_wp_fallback=1 (inherits enabled unless =0) */
	bool     wp_force_overlay;    /* pro7_wp_force=1 (default false) */
	bool     mback_bridge_en;     /* pro7_mback_bridge=1 (inherits enabled unless =0) */
	bool     mback_long_lock;     /* pro7_mback_long_lock=1 -> LongPress locks instead of Siri */
	bool     about_hw_en;         /* pro7_about_hw=1 (inherits enabled unless =0) */
	bool     rear_amoled_en;      /* meizu_rear_amoled=1 */
	uint32_t fb_w;                /* Physical panel width (default 1080) */
	uint32_t fb_h;                /* Physical panel height (default 1920) */
	uint32_t fbscale;             /* 1 (native) or 2 (540x960 fast mode) */
	uint32_t fbfit;               /* 0..3 (3 = integer fit) */
} pro7_sb_config_t;

static inline void
pro7_sb_parse_config(const char *bootargs, pro7_sb_config_t *cfg)
{
	uint32_t v = 0U;

	if (cfg == NULL) {
		return;
	}
	pro7_sb_memzero(cfg, sizeof(*cfg));

	cfg->fb_w    = PRO7_PHYS_WIDTH;
	cfg->fb_h    = PRO7_PHYS_HEIGHT;
	cfg->fbscale = 1U;
	cfg->fbfit   = 0U;

	if (bootargs == NULL) {
		return;
	}

	/* Master gate: strictly opt-in (default OFF) */
	if (pro7_sb_parse_bootarg_u32(bootargs, "pro7_sb_bridge", &v)) {
		cfg->enabled = (v != 0U);
	}

	if (pro7_sb_parse_bootarg_u32(bootargs, "pro7_notch_mode", &v)) {
		cfg->notch_mode = (v != 0U);
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "pro7_plus_logical", &v)) {
		cfg->use_plus_logical = (v != 0U);
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "pro7_mg_adapt", &v)) {
		cfg->mg_adapt_en = (v != 0U);
	} else {
		cfg->mg_adapt_en = cfg->enabled;
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "pro7_wp_fallback", &v)) {
		cfg->wp_fallback_en = (v != 0U);
	} else {
		cfg->wp_fallback_en = cfg->enabled;
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "pro7_wp_force", &v)) {
		cfg->wp_force_overlay = (v != 0U);
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "pro7_mback_bridge", &v)) {
		cfg->mback_bridge_en = (v != 0U);
	} else {
		cfg->mback_bridge_en = cfg->enabled;
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "pro7_mback_long_lock", &v)) {
		cfg->mback_long_lock = (v != 0U);
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "pro7_about_hw", &v)) {
		cfg->about_hw_en = (v != 0U);
	} else {
		cfg->about_hw_en = cfg->enabled;
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "meizu_rear_amoled", &v)) {
		cfg->rear_amoled_en = (v != 0U);
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "fb_w", &v) && v >= 240U && v <= 2160U) {
		cfg->fb_w = v;
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "fb_h", &v) && v >= 320U && v <= 3840U) {
		cfg->fb_h = v;
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "fbscale", &v) && (v == 1U || v == 2U || v == 3U)) {
		cfg->fbscale = v;
	}
	if (pro7_sb_parse_bootarg_u32(bootargs, "fbfit", &v) && v <= 3U) {
		cfg->fbfit = v;
	}
}

/* ============================================================================
 * 4. 1080x1920 16:9 Display & MobileGestalt Geometry Calculator
 * ============================================================================ */

typedef enum {
	PRO7_PROFILE_IPHONE10_2 = 0, /* iPhone 8 Plus (16:9, physical mBack) */
	PRO7_PROFILE_IPHONE10_3 = 1  /* iPhone X opt-in (swipe home-bar) */
} pro7_device_profile_t;

typedef struct {
	pro7_device_profile_t profile;
	const char *product_type;       /* "iPhone10,2" or "iPhone10,3" */
	const char *hw_model;           /* "D21AP" or "D22AP" */
	const char *marketing_name;     /* "iPhone 8 Plus" or "iPhone X" */

	/* Physical panel & active framebuffer dimensions */
	uint32_t phys_width;            /* 1080 */
	uint32_t phys_height;           /* 1920 */
	uint32_t phys_stride_bytes;     /* 4352 (32px aligned BGRX8888) */
	uint32_t fb_width;              /* 540 (fbscale=2 fbfit=3) or 1080 */
	uint32_t fb_height;             /* 960 (fbscale=2 fbfit=3) or 1920 */
	uint32_t fb_scale_div;          /* 2 when fast mode, 1 when native */
	bool     fast_mode_active;      /* true when fbscale=2 && fbfit=3 */

	/* UIKit logical & native point geometry */
	uint32_t ui_scale;              /* 3 */
	uint32_t native_pt_width;       /* 360 (1:1 @3x on 1080x1920) */
	uint32_t native_pt_height;      /* 640 */
	uint32_t logical_pt_width;      /* 414 (iPhone10,2 downsampled 1.15x) or 360 */
	uint32_t logical_pt_height;     /* 736 (iPhone10,2 downsampled 1.15x) or 640 */
	uint32_t active_pt_width;       /* Selected UIKit screen bounds width */
	uint32_t active_pt_height;      /* Selected UIKit screen bounds height */
	uint32_t render_px_width;       /* 1242 (Plus) or 1080 (native) */
	uint32_t render_px_height;      /* 2208 (Plus) or 1920 (native) */
	uint32_t downsample_x1000;      /* 1150 (1.15x) or 1000 (1.00x) */

	/* MobileGestalt & Safe-Area metrics */
	uint32_t artwork_subtype;       /* 1920 (iPhone10,2) or 2436 (notch) */
	uint32_t home_button_type;      /* 1 (physical mBack) or 2 (swipe bar) */
	uint32_t screen_class;          /* 9 (Plus) or 15 (X) */
	uint32_t panel_dpi;             /* 423 */
	uint32_t mg_dpi;                /* 401 or 458 */
	uint32_t top_inset_pt;          /* 20 or 44 */
	uint32_t bottom_inset_pt;       /* 0 or 34 */
	uint32_t usable_pt_height;      /* active_pt_height - top - bottom */
	uint32_t corner_radius_pt;      /* 0 or 16 */
	uint32_t dock_height_pt;        /* 96 */
	uint32_t keyboard_height_pt;    /* 226 or 250 */
	uint32_t reachability_offset_pt;
	uint32_t refresh_hz;            /* 60 */
	bool     has_notch;
	bool     uses_home_bar;
	bool     supports_reachability;
	bool     aspect_is_16_9;
} pro7_sb_geometry_t;

static inline uint32_t
pro7_sb_align_up(uint32_t val, uint32_t align)
{
	if (align == 0U) {
		return val;
	}
	return ((val + align - 1U) / align) * align;
}

static inline void
pro7_sb_compute_geometry(const pro7_sb_config_t *cfg, pro7_sb_geometry_t *g)
{
	uint32_t pw = PRO7_PHYS_WIDTH;
	uint32_t ph = PRO7_PHYS_HEIGHT;
	uint32_t fbscale = 1U;
	uint32_t fbfit = 0U;
	bool notch = false;
	bool use_plus = false;

	if (g == NULL) {
		return;
	}
	pro7_sb_memzero(g, sizeof(*g));

	if (cfg != NULL) {
		if (cfg->fb_w >= 240U && cfg->fb_w <= 2160U) {
			pw = cfg->fb_w;
		}
		if (cfg->fb_h >= 320U && cfg->fb_h <= 3840U) {
			ph = cfg->fb_h;
		}
		fbscale = (cfg->fbscale == 2U || cfg->fbscale == 3U) ? cfg->fbscale : 1U;
		fbfit   = cfg->fbfit;
		notch   = cfg->notch_mode;
		use_plus = cfg->use_plus_logical;
	}

	g->phys_width        = pw;
	g->phys_height       = ph;
	g->phys_stride_bytes = pro7_sb_align_up(pw, PRO7_PHYS_STRIDE_ALIGN_PX) * 4U;
	g->refresh_hz        = PRO7_PHYS_REFRESH_HZ;
	g->panel_dpi         = PRO7_PHYS_PANEL_DPI;
	g->aspect_is_16_9    = ((uint64_t)pw * 16ULL == (uint64_t)ph * 9ULL);

	/* fbscale=2 fbfit=3 fast framebuffer mode (540x960) */
	if (fbscale == 2U && fbfit == 3U) {
		g->fb_scale_div     = 2U;
		g->fb_width         = pw / 2U;
		g->fb_height        = ph / 2U;
		g->fast_mode_active = true;
	} else if (fbscale == 2U) {
		g->fb_scale_div     = 2U;
		g->fb_width         = pw / 2U;
		g->fb_height        = ph / 2U;
		g->fast_mode_active = false;
	} else {
		g->fb_scale_div     = 1U;
		g->fb_width         = pw;
		g->fb_height        = ph;
		g->fast_mode_active = false;
	}

	g->native_pt_width  = pw / PRO7_IP8P_UI_SCALE;
	g->native_pt_height = ph / PRO7_IP8P_UI_SCALE;

	if (!notch) {
		g->profile                = PRO7_PROFILE_IPHONE10_2;
		g->product_type           = "iPhone10,2";
		g->hw_model               = "D21AP";
		g->marketing_name         = "iPhone 8 Plus";
		g->ui_scale               = PRO7_IP8P_UI_SCALE;
		g->logical_pt_width       = PRO7_IP8P_LOGICAL_PT_W;
		g->logical_pt_height      = PRO7_IP8P_LOGICAL_PT_H;
		g->artwork_subtype        = PRO7_IP8P_ARTWORK_SUBTYPE;
		g->home_button_type       = PRO7_IP8P_HOME_BUTTON_TYPE;
		g->screen_class           = PRO7_IP8P_SCREEN_CLASS;
		g->mg_dpi                 = PRO7_IP8P_MG_DPI;
		g->top_inset_pt           = PRO7_IP8P_TOP_INSET_PT;
		g->bottom_inset_pt        = PRO7_IP8P_BOTTOM_INSET_PT;
		g->corner_radius_pt       = PRO7_IP8P_CORNER_RADIUS_PT;
		g->dock_height_pt         = PRO7_IP8P_DOCK_HEIGHT_PT;
		g->keyboard_height_pt     = PRO7_IP8P_KB_HEIGHT_PT;
		g->reachability_offset_pt = PRO7_IP8P_REACHABILITY_PT;
		g->has_notch              = false;
		g->uses_home_bar          = false;
		g->supports_reachability  = true;

		if (use_plus) {
			g->active_pt_width  = PRO7_IP8P_LOGICAL_PT_W;
			g->active_pt_height = PRO7_IP8P_LOGICAL_PT_H;
			g->render_px_width  = PRO7_IP8P_RENDER_PX_W;
			g->render_px_height = PRO7_IP8P_RENDER_PX_H;
			g->downsample_x1000 = PRO7_IP8P_DOWNSAMPLE_X1000;
		} else {
			g->active_pt_width  = g->native_pt_width;
			g->active_pt_height = g->native_pt_height;
			g->render_px_width  = pw;
			g->render_px_height = ph;
			g->downsample_x1000 = 1000U;
		}
	} else {
		g->profile                = PRO7_PROFILE_IPHONE10_3;
		g->product_type           = "iPhone10,3";
		g->hw_model               = "D22AP";
		g->marketing_name         = "iPhone X";
		g->ui_scale               = PRO7_NOTCH_UI_SCALE;
		g->logical_pt_width       = PRO7_NOTCH_PT_W;
		g->logical_pt_height      = PRO7_NOTCH_PT_H;
		g->active_pt_width        = g->native_pt_width;
		g->active_pt_height       = g->native_pt_height;
		g->render_px_width        = pw;
		g->render_px_height       = ph;
		g->downsample_x1000       = PRO7_NOTCH_DOWNSAMPLE_X1000;
		g->artwork_subtype        = PRO7_NOTCH_ARTWORK_SUBTYPE;
		g->home_button_type       = PRO7_NOTCH_HOME_BUTTON_TYPE;
		g->screen_class           = PRO7_NOTCH_SCREEN_CLASS;
		g->mg_dpi                 = PRO7_NOTCH_MG_DPI;
		g->top_inset_pt           = PRO7_NOTCH_TOP_INSET_PT;
		g->bottom_inset_pt        = PRO7_NOTCH_BOTTOM_INSET_PT;
		g->corner_radius_pt       = PRO7_NOTCH_CORNER_RADIUS_PT;
		g->dock_height_pt         = PRO7_NOTCH_DOCK_HEIGHT_PT;
		g->keyboard_height_pt     = PRO7_NOTCH_KB_HEIGHT_PT;
		g->reachability_offset_pt = PRO7_NOTCH_REACHABILITY_PT;
		g->has_notch              = true;
		g->uses_home_bar          = true;
		g->supports_reachability  = true;
	}

	if (g->active_pt_height > (g->top_inset_pt + g->bottom_inset_pt)) {
		g->usable_pt_height = g->active_pt_height - g->top_inset_pt - g->bottom_inset_pt;
	} else {
		g->usable_pt_height = 0U;
	}
}

/*
 * Check if a reported UIScreen height looks like vayu's 20:9 geometry
 * (e.g. 800pt = 2400px @3x, or 812/844/896pt) that would crop PRO 7's 16:9 dock/keyboard.
 */
static inline bool
pro7_sb_bounds_needs_16_9_clamp(uint32_t reported_pt_w, uint32_t reported_pt_h,
    const pro7_sb_geometry_t *g)
{
	if (g == NULL || reported_pt_w == 0U || reported_pt_h == 0U) {
		return false;
	}
	/* Portrait check: 20:9 has aspect ratio h/w > 1.85 (16:9 is 1.778) */
	if (reported_pt_h > reported_pt_w) {
		if (reported_pt_h > g->active_pt_height) {
			return true;
		}
		if ((uint64_t)reported_pt_h * 100ULL > (uint64_t)reported_pt_w * 185ULL) {
			return true;
		}
	}
	return false;
}

/* ============================================================================
 * 5. Touch Coordinate Scaler (touch_raw_0_65535 -> FB pixels & UIKit points)
 * ============================================================================ */

typedef enum {
	PRO7_ROT_0   = 0, /* Portrait */
	PRO7_ROT_90  = 1, /* Landscape Left */
	PRO7_ROT_180 = 2, /* Portrait Upside-Down */
	PRO7_ROT_270 = 3  /* Landscape Right */
} pro7_rotation_t;

typedef struct {
	uint32_t phys_x;           /* [0, phys_width - 1] */
	uint32_t phys_y;           /* [0, phys_height - 1] */
	uint32_t fb_x;             /* [0, fb_width - 1] (540x960 in fast mode) */
	uint32_t fb_y;             /* [0, fb_height - 1] */
	uint32_t uikit_pt_x;       /* [0, target_pt_w - 1] */
	uint32_t uikit_pt_y;       /* [0, target_pt_h - 1] */
	uint32_t uikit_pt_x_x100;  /* Fixed-point UIKit X * 100, < target_pt_w * 100 */
	uint32_t uikit_pt_y_x100;  /* Fixed-point UIKit Y * 100, < target_pt_h * 100 */
	bool     clamped_input;    /* true if raw_x or raw_y exceeded 65535 */
} pro7_touch_mapped_t;

static inline uint32_t
pro7_scale_axis_u32(uint32_t raw, uint32_t raw_max, uint32_t out_limit)
{
	uint64_t num;
	uint32_t res;

	if (out_limit == 0U || raw_max == 0U) {
		return 0U;
	}
	if (raw >= raw_max) {
		return out_limit - 1U;
	}
	num = (uint64_t)raw * (uint64_t)(out_limit - 1U) + (uint64_t)(raw_max / 2U);
	res = (uint32_t)(num / (uint64_t)raw_max);
	if (res >= out_limit) {
		res = out_limit - 1U;
	}
	return res;
}

static inline void
pro7_sb_map_touch_raw(const pro7_sb_geometry_t *g, uint32_t raw_x, uint32_t raw_y,
    pro7_rotation_t rot, pro7_touch_mapped_t *out)
{
	uint32_t rx = raw_x;
	uint32_t ry = raw_y;
	uint32_t rot_x, rot_y;
	uint32_t pt_w, pt_h;

	if (out == NULL) {
		return;
	}
	pro7_sb_memzero(out, sizeof(*out));
	if (g == NULL || g->phys_width == 0U || g->phys_height == 0U ||
	    g->fb_width == 0U || g->fb_height == 0U ||
	    g->active_pt_width == 0U || g->active_pt_height == 0U) {
		return;
	}

	if (rx > PRO7_TOUCH_RAW_MAX) {
		rx = PRO7_TOUCH_RAW_MAX;
		out->clamped_input = true;
	}
	if (ry > PRO7_TOUCH_RAW_MAX) {
		ry = PRO7_TOUCH_RAW_MAX;
		out->clamped_input = true;
	}

	switch (rot) {
	case PRO7_ROT_90:
		rot_x = ry;
		rot_y = PRO7_TOUCH_RAW_MAX - rx;
		pt_w  = g->active_pt_height;
		pt_h  = g->active_pt_width;
		break;
	case PRO7_ROT_180:
		rot_x = PRO7_TOUCH_RAW_MAX - rx;
		rot_y = PRO7_TOUCH_RAW_MAX - ry;
		pt_w  = g->active_pt_width;
		pt_h  = g->active_pt_height;
		break;
	case PRO7_ROT_270:
		rot_x = PRO7_TOUCH_RAW_MAX - ry;
		rot_y = rx;
		pt_w  = g->active_pt_height;
		pt_h  = g->active_pt_width;
		break;
	case PRO7_ROT_0:
	default:
		rot_x = rx;
		rot_y = ry;
		pt_w  = g->active_pt_width;
		pt_h  = g->active_pt_height;
		break;
	}

	out->phys_x = pro7_scale_axis_u32(rx, PRO7_TOUCH_RAW_MAX, g->phys_width);
	out->phys_y = pro7_scale_axis_u32(ry, PRO7_TOUCH_RAW_MAX, g->phys_height);
	out->fb_x   = pro7_scale_axis_u32(rx, PRO7_TOUCH_RAW_MAX, g->fb_width);
	out->fb_y   = pro7_scale_axis_u32(ry, PRO7_TOUCH_RAW_MAX, g->fb_height);

	out->uikit_pt_x_x100 = pro7_scale_axis_u32(rot_x, PRO7_TOUCH_RAW_MAX, pt_w * 100U);
	out->uikit_pt_y_x100 = pro7_scale_axis_u32(rot_y, PRO7_TOUCH_RAW_MAX, pt_h * 100U);
	out->uikit_pt_x      = out->uikit_pt_x_x100 / 100U;
	out->uikit_pt_y      = out->uikit_pt_y_x100 / 100U;
	if (out->uikit_pt_x >= pt_w) {
		out->uikit_pt_x = pt_w - 1U;
	}
	if (out->uikit_pt_y >= pt_h) {
		out->uikit_pt_y = pt_h - 1U;
	}
}

/*
 * Map a framebuffer pixel coordinate (e.g. 540x960 in fbscale=2 fbfit=3)
 * directly to UIKit points [0, active_pt_w - 1] x [0, active_pt_h - 1].
 */
static inline void
pro7_sb_map_fb_to_uikit_pt(const pro7_sb_geometry_t *g, uint32_t fb_x, uint32_t fb_y,
    uint32_t *out_pt_x, uint32_t *out_pt_y)
{
	if (out_pt_x != NULL) {
		*out_pt_x = 0U;
	}
	if (out_pt_y != NULL) {
		*out_pt_y = 0U;
	}
	if (g == NULL || g->fb_width <= 1U || g->fb_height <= 1U ||
	    g->active_pt_width == 0U || g->active_pt_height == 0U) {
		return;
	}
	if (out_pt_x != NULL) {
		*out_pt_x = pro7_scale_axis_u32(fb_x, g->fb_width - 1U, g->active_pt_width);
	}
	if (out_pt_y != NULL) {
		*out_pt_y = pro7_scale_axis_u32(fb_y, g->fb_height - 1U, g->active_pt_height);
	}
}

/* ============================================================================
 * 6. MobileGestalt Override Table (Zero Recursion, Profile-Aware)
 * ============================================================================ */

typedef enum {
	PRO7_MG_NONE   = 0,
	PRO7_MG_STRING = 1,
	PRO7_MG_INT    = 2,
	PRO7_MG_BOOL   = 3,
	PRO7_MG_FLOAT_X1000 = 4
} pro7_mg_kind_t;

typedef struct {
	pro7_mg_kind_t kind;
	const char    *str_val;
	int64_t        int_val;
	bool           bool_val;
} pro7_mg_override_t;

static inline bool
pro7_sb_mg_lookup(const pro7_sb_geometry_t *g, const char *key, pro7_mg_override_t *out)
{
	if (g == NULL || key == NULL || out == NULL) {
		return false;
	}
	pro7_sb_memzero(out, sizeof(*out));

	if (pro7_sb_streq(key, "ProductType")) {
		out->kind = PRO7_MG_STRING;
		out->str_val = g->product_type;
		return true;
	}
	if (pro7_sb_streq(key, "HWModelStr")) {
		out->kind = PRO7_MG_STRING;
		out->str_val = g->hw_model;
		return true;
	}
	if (pro7_sb_streq(key, "MarketingProductName")) {
		out->kind = PRO7_MG_STRING;
		out->str_val = g->marketing_name;
		return true;
	}
	if (pro7_sb_streq(key, "ArtworkDeviceSubType")) {
		out->kind = PRO7_MG_INT;
		out->int_val = (int64_t)g->artwork_subtype;
		return true;
	}
	if (pro7_sb_streq(key, "HomeButtonType")) {
		out->kind = PRO7_MG_INT;
		out->int_val = (int64_t)g->home_button_type;
		return true;
	}
	if (pro7_sb_streq(key, "main-screen-width")) {
		out->kind = PRO7_MG_INT;
		out->int_val = (int64_t)g->phys_width;
		return true;
	}
	if (pro7_sb_streq(key, "main-screen-height")) {
		out->kind = PRO7_MG_INT;
		out->int_val = (int64_t)g->phys_height;
		return true;
	}
	if (pro7_sb_streq(key, "main-screen-scale")) {
		out->kind = PRO7_MG_FLOAT_X1000;
		out->int_val = (int64_t)(g->ui_scale * 1000U);
		return true;
	}
	if (pro7_sb_streq(key, "main-screen-pitch")) {
		out->kind = PRO7_MG_INT;
		out->int_val = (int64_t)g->mg_dpi;
		return true;
	}
	if (pro7_sb_streq(key, "main-screen-class")) {
		out->kind = PRO7_MG_INT;
		out->int_val = (int64_t)g->screen_class;
		return true;
	}
	if (pro7_sb_streq(key, "DeviceCornerRadius")) {
		out->kind = PRO7_MG_INT;
		out->int_val = (int64_t)g->corner_radius_pt;
		return true;
	}
	if (pro7_sb_streq(key, "DeviceHasHomeButton")) {
		out->kind = PRO7_MG_BOOL;
		out->bool_val = !g->uses_home_bar;
		return true;
	}
	if (pro7_sb_streq(key, "DeviceSupportsReachability")) {
		out->kind = PRO7_MG_BOOL;
		out->bool_val = g->supports_reachability;
		return true;
	}
	if (pro7_sb_streq(key, "DeviceSupportsDynamicIsland")) {
		out->kind = PRO7_MG_BOOL;
		out->bool_val = false;
		return true;
	}
	if (pro7_sb_streq(key, "DeviceSupportsFaceID")) {
		/* Always false: PRO 7 has mBack/Goodix, no Pearl/FaceID hardware */
		out->kind = PRO7_MG_BOOL;
		out->bool_val = false;
		return true;
	}
	return false;
}

/* ============================================================================
 * 7. ARMv8.0-A Safe Prologue Decoder & 16-Byte Branch Encoder (Zero PAC/Hints)
 * ============================================================================ */

#define PRO7_MG_LDR_X16_PC8     0x58000050U /* ldr x16, #8 */
#define PRO7_MG_BR_X16          0xD61F0200U /* br x16 */
#define PRO7_MG_PATCH_WORDS     4U
#define PRO7_MG_PATCH_BYTES     16U

typedef struct {
	uint32_t saved[PRO7_MG_PATCH_WORDS];
	bool     valid;
} pro7_mg_prologue_t;

static inline bool
pro7_mg_insn_is_branch_or_ret(uint32_t w)
{
	return (w & 0xFFFFFC1FU) == 0xD65F0000U || /* ret [xN] */
	       (w & 0xFFFFFC1FU) == 0xD61F0000U || /* br xN */
	       (w & 0xFC000000U) == 0x14000000U;   /* b imm26 */
}

static inline bool
pro7_mg_decode_prologue(const uint32_t *code, pro7_mg_prologue_t *out)
{
	uint32_t i;
	bool ok_first;

	if (code == NULL || out == NULL) {
		return false;
	}
	pro7_sb_memzero(out, sizeof(*out));

	/* Refuse if already patched */
	if (code[0] == PRO7_MG_LDR_X16_PC8 && code[1] == PRO7_MG_BR_X16) {
		return false;
	}

	/* Accept standard compiler prologues (stp x29,x30,[sp,#imm]!, sub sp,sp,#imm, nop, PACIASP/PACIBSP/BTI) */
	ok_first = ((code[0] & 0xFFC07FFFU) == 0xA9807BFDU) || /* stp fp, lr, [sp, #imm]! */
	           ((code[0] & 0xFFC003FFU) == 0xD10003FFU && ((code[0] >> 10) & 0xFFFU) != 0U) || /* sub sp */
	           (code[0] == 0xD503201FU) || /* nop */
	           (code[0] == 0xD503237FU) || /* pacibsp */
	           (code[0] == 0xD503233FU) || /* paciasp */
	           (code[0] == 0xD503245FU);   /* bti c */
	if (!ok_first) {
		return false;
	}
	for (i = 1U; i < PRO7_MG_PATCH_WORDS; i++) {
		if (pro7_mg_insn_is_branch_or_ret(code[i])) {
			return false;
		}
	}
	for (i = 0U; i < PRO7_MG_PATCH_WORDS; i++) {
		out->saved[i] = code[i];
	}
	out->valid = true;
	return true;
}

static inline void
pro7_mg_encode_abs_branch(uint64_t target_addr, uint32_t words[PRO7_MG_PATCH_WORDS])
{
	words[0] = PRO7_MG_LDR_X16_PC8;
	words[1] = PRO7_MG_BR_X16;
	words[2] = (uint32_t)(target_addr & 0xFFFFFFFFULL);
	words[3] = (uint32_t)((target_addr >> 32) & 0xFFFFFFFFULL);
}

/* ============================================================================
 * 8. Procedural Apple-Aesthetic Gradient Wallpaper Generator (Zero libc/libm)
 * ============================================================================ */

typedef enum {
	PRO7_WP_FMT_RGBA8888 = 0, /* 4 Bpp: R, G, B, 255 (CoreGraphics CGImage) */
	PRO7_WP_FMT_BGRA8888 = 1, /* 4 Bpp: B, G, R, 255 (PRO 7 BGRX8888 FB) */
	PRO7_WP_FMT_RGB888   = 2  /* 3 Bpp: R, G, B (PPM P6) */
} pro7_wp_fmt_t;

typedef struct {
	uint32_t width;
	uint32_t height;
	uint32_t avg_luma;
	uint32_t min_luma;
	uint32_t max_luma;
	uint32_t top_clock_avg_luma;
	uint32_t mid_avg_luma;
	uint32_t bot_dock_avg_luma;
	uint32_t nonblack_pct;
	uint32_t nonopaque_pixels;
	uint32_t chroma_spread;
	bool     is_valid_nonblack;
} pro7_wp_stats_t;

static inline uint32_t
pro7_wp_bpp(pro7_wp_fmt_t fmt)
{
	return (fmt == PRO7_WP_FMT_RGB888) ? 3U : 4U;
}

/*
 * Fast integer sine approximation: angle in [0, 255] -> [-127, +127].
 * Pure parabolic wave (zero LUT RAM overhead, continuous, smooth C1 derivative).
 */
static inline int32_t
pro7_wp_sin256(uint32_t angle)
{
	uint32_t a = angle & 255U;
	int32_t sign = 1;
	int32_t x, y;

	if (a >= 128U) {
		a -= 128U;
		sign = -1;
	}
	/* a in [0, 127]: parabola 4 * a * (128 - a) / 128 in [0, 128] */
	x = (int32_t)a;
	y = (x * (128 - x)) / 32; /* max = 64*64/32 = 128 */
	if (y > 127) {
		y = 127;
	}
	return sign * y;
}

static inline uint8_t
pro7_wp_clamp_u8(int32_t v)
{
	if (v < 0) {
		return 0U;
	}
	if (v > 255) {
		return 255U;
	}
	return (uint8_t)v;
}

/*
 * Compute a single pixel of the Meizu PRO 7 "iOS 16 Silk Aurora" procedural
 * wallpaper (deep midnight sapphire top for crisp Lock Screen clock, cobalt/cyan
 * and warm magenta-violet aurora ribbons in the center, rich indigo bottom for
 * Home Screen icons & frosted Dock) with 4x4 ordered Bayer dithering.
 */
static inline void
pro7_wp_eval_pixel(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
    uint8_t *out_r, uint8_t *out_g, uint8_t *out_b)
{
	static const int8_t bayer4[16] = {
		-8,  0, -6,  2,
		 4, -4,  6, -2,
		-5,  3, -7,  1,
		 7, -1,  5, -3
	};
	uint32_t nx, ny; /* Normalized 0..1024 */
	int32_t w1, w2, ribbon1, ribbon2;
	int32_t r, g, b;
	int32_t dither;

	nx = (w > 1U) ? (uint32_t)(((uint64_t)x * 1024ULL) / (uint64_t)(w - 1U)) : 512U;
	ny = (h > 1U) ? (uint32_t)(((uint64_t)y * 1024ULL) / (uint64_t)(h - 1U)) : 512U;

	/* Base vertical midnight-sapphire -> deep-cobalt -> twilight-plum gradient */
	if (ny < 512U) {
		/* Top half: (18, 28, 72) -> (28, 86, 176) */
		r = 18 + (int32_t)((10U * ny) / 512U);
		g = 28 + (int32_t)((58U * ny) / 512U);
		b = 72 + (int32_t)((104U * ny) / 512U);
	} else {
		/* Bottom half: (28, 86, 176) -> (54, 34, 118) */
		uint32_t t = ny - 512U;
		r = 28 + (int32_t)((26U * t) / 512U);
		g = 86 - (int32_t)((52U * t) / 512U);
		b = 176 - (int32_t)((58U * t) / 512U);
	}

	/* Sweeping diagonal silk wave 1 (luminous cyan-aqua ribbon across mid-screen) */
	w1 = pro7_wp_sin256((nx * 190U) / 1024U + (ny * 96U) / 1024U + 28U);
	{
		int32_t center1 = 440 + (w1 * 130) / 128;
		int32_t dist1 = (int32_t)ny - center1;
		if (dist1 < 0) {
			dist1 = -dist1;
		}
		if (dist1 < 260) {
			ribbon1 = (260 - dist1);
			ribbon1 = (ribbon1 * ribbon1) / 260; /* 0..260 smooth bell */
			r += (ribbon1 * 28) / 260;
			g += (ribbon1 * 124) / 260;
			b += (ribbon1 * 92) / 260;
		}
	}

	/* Sweeping counter-diagonal silk wave 2 (warm violet-coral accent ribbon) */
	w2 = pro7_wp_sin256(((1024U - nx) * 210U) / 1024U + (ny * 112U) / 1024U + 92U);
	{
		int32_t center2 = 620 + (w2 * 145) / 128;
		int32_t dist2 = (int32_t)ny - center2;
		if (dist2 < 0) {
			dist2 = -dist2;
		}
		if (dist2 < 240) {
			ribbon2 = (240 - dist2);
			ribbon2 = (ribbon2 * ribbon2) / 240; /* 0..240 smooth bell */
			r += (ribbon2 * 138) / 240;
			g += (ribbon2 * 44) / 240;
			b += (ribbon2 * 76) / 240;
		}
	}

	/* Subtle horizontal sheen for richness on 16:9 AMOLED */
	{
		int32_t hx = (int32_t)nx - 512;
		if (hx < 0) {
			hx = -hx;
		}
		int32_t glow = (512 - hx) / 24; /* 0..21 */
		r += glow / 2;
		g += glow;
		b += glow;
	}

	/* Keep top clock region (y < 16%) gracefully darkened for crisp white typography */
	if (ny < 164U) {
		int32_t dim = (int32_t)(164U - ny); /* 0..164 */
		r = (r * (328 - dim)) / 328;
		g = (g * (328 - dim)) / 328;
		b = (b * (328 - dim)) / 328;
	}

	/* 4x4 ordered Bayer dithering (+/- 1..2 LSB) to prevent OLED banding */
	dither = (int32_t)bayer4[((y & 3U) << 2) | (x & 3U)] / 4;
	*out_r = pro7_wp_clamp_u8(r + dither);
	*out_g = pro7_wp_clamp_u8(g + dither);
	*out_b = pro7_wp_clamp_u8(b + dither);
}

static inline bool
pro7_wp_generate_buffer(uint8_t *dst, size_t dst_cap, uint32_t w, uint32_t h,
    size_t stride_bytes, pro7_wp_fmt_t fmt)
{
	uint32_t bpp = pro7_wp_bpp(fmt);
	uint32_t x, y;

	if (dst == NULL || w == 0U || h == 0U) {
		return false;
	}
	if (stride_bytes < (size_t)w * (size_t)bpp) {
		return false;
	}
	if ((uint64_t)stride_bytes * (uint64_t)h > (uint64_t)dst_cap) {
		return false;
	}

	for (y = 0U; y < h; y++) {
		uint8_t *row = dst + (size_t)y * stride_bytes;
		for (x = 0U; x < w; x++) {
			uint8_t r, g, b;
			pro7_wp_eval_pixel(x, y, w, h, &r, &g, &b);
			if (fmt == PRO7_WP_FMT_RGBA8888) {
				row[x * 4U + 0U] = r;
				row[x * 4U + 1U] = g;
				row[x * 4U + 2U] = b;
				row[x * 4U + 3U] = 255U;
			} else if (fmt == PRO7_WP_FMT_BGRA8888) {
				row[x * 4U + 0U] = b;
				row[x * 4U + 1U] = g;
				row[x * 4U + 2U] = r;
				row[x * 4U + 3U] = 255U;
			} else {
				row[x * 3U + 0U] = r;
				row[x * 3U + 1U] = g;
				row[x * 3U + 2U] = b;
			}
		}
	}
	return true;
}

static inline size_t
pro7_wp_u32_to_dec(uint32_t val, char *out, size_t cap)
{
	char tmp[16];
	size_t n = 0U, i;
	if (out == NULL || cap == 0U) {
		return 0U;
	}
	if (val == 0U) {
		if (cap > 1U) {
			out[0] = '0';
			out[1] = '\0';
			return 1U;
		}
		return 0U;
	}
	while (val > 0U && n < sizeof(tmp)) {
		tmp[n++] = (char)('0' + (val % 10U));
		val /= 10U;
	}
	if (n + 1U > cap) {
		return 0U;
	}
	for (i = 0U; i < n; i++) {
		out[i] = tmp[n - 1U - i];
	}
	out[n] = '\0';
	return n;
}

/*
 * Emit a binary PPM (P6) header ("P6\n<w> <h>\n255\n") with zero libc.
 * Returns byte length written (0 on error/insufficient capacity).
 */
static inline size_t
pro7_wp_write_ppm_header(char *dst, size_t cap, uint32_t w, uint32_t h)
{
	char wbuf[16], hbuf[16];
	size_t wl, hl, pos = 0U, i;

	if (dst == NULL || w == 0U || h == 0U) {
		return 0U;
	}
	wl = pro7_wp_u32_to_dec(w, wbuf, sizeof(wbuf));
	hl = pro7_wp_u32_to_dec(h, hbuf, sizeof(hbuf));
	if (wl == 0U || hl == 0U || (3U + wl + 1U + hl + 5U + 1U) > cap) {
		return 0U;
	}
	dst[pos++] = 'P';
	dst[pos++] = '6';
	dst[pos++] = '\n';
	for (i = 0U; i < wl; i++) {
		dst[pos++] = wbuf[i];
	}
	dst[pos++] = ' ';
	for (i = 0U; i < hl; i++) {
		dst[pos++] = hbuf[i];
	}
	dst[pos++] = '\n';
	dst[pos++] = '2';
	dst[pos++] = '5';
	dst[pos++] = '5';
	dst[pos++] = '\n';
	dst[pos]   = '\0';
	return pos;
}

static inline bool
pro7_wp_analyze_buffer(const uint8_t *buf, uint32_t w, uint32_t h,
    size_t stride_bytes, pro7_wp_fmt_t fmt, pro7_wp_stats_t *out)
{
	uint32_t bpp = pro7_wp_bpp(fmt);
	uint32_t step_x, step_y;
	uint32_t x, y;
	uint64_t total_samples = 0ULL;
	uint64_t nonblack_samples = 0ULL;
	uint64_t sum_luma = 0ULL;
	uint64_t top_sum = 0ULL, top_cnt = 0ULL;
	uint64_t mid_sum = 0ULL, mid_cnt = 0ULL;
	uint64_t bot_sum = 0ULL, bot_cnt = 0ULL;
	uint32_t min_l = 255U, max_l = 0U;
	uint32_t max_chroma = 0U;
	uint32_t nonopaque = 0U;

	if (buf == NULL || out == NULL || w == 0U || h == 0U ||
	    stride_bytes < (size_t)w * (size_t)bpp) {
		return false;
	}
	pro7_sb_memzero(out, sizeof(*out));
	out->width  = w;
	out->height = h;

	step_x = (w >= 64U) ? (w / 32U) : 1U;
	step_y = (h >= 64U) ? (h / 32U) : 1U;

	for (y = 0U; y < h; y += step_y) {
		const uint8_t *row = buf + (size_t)y * stride_bytes;
		for (x = 0U; x < w; x += step_x) {
			uint8_t r, g, b, a = 255U;
			uint32_t luma, cmin, cmax, spread;

			if (fmt == PRO7_WP_FMT_RGBA8888) {
				r = row[x * 4U + 0U];
				g = row[x * 4U + 1U];
				b = row[x * 4U + 2U];
				a = row[x * 4U + 3U];
			} else if (fmt == PRO7_WP_FMT_BGRA8888) {
				b = row[x * 4U + 0U];
				g = row[x * 4U + 1U];
				r = row[x * 4U + 2U];
				a = row[x * 4U + 3U];
			} else {
				r = row[x * 3U + 0U];
				g = row[x * 3U + 1U];
				b = row[x * 3U + 2U];
			}

			if (a != 255U) {
				nonopaque++;
			}

			/* Rec.601 integer luma: (77*R + 150*G + 29*B) >> 8 */
			luma = ((uint32_t)r * 77U + (uint32_t)g * 150U + (uint32_t)b * 29U) >> 8;
			sum_luma += (uint64_t)luma;
			total_samples++;
			if (luma >= 12U) {
				nonblack_samples++;
			}
			if (luma < min_l) {
				min_l = luma;
			}
			if (luma > max_l) {
				max_l = luma;
			}

			cmin = r < g ? (r < b ? r : b) : (g < b ? g : b);
			cmax = r > g ? (r > b ? r : b) : (g > b ? g : b);
			spread = cmax - cmin;
			if (spread > max_chroma) {
				max_chroma = spread;
			}

			if (y * 5U < h) {
				top_sum += (uint64_t)luma;
				top_cnt++;
			} else if (y * 4U >= h * 3U) {
				bot_sum += (uint64_t)luma;
				bot_cnt++;
			} else {
				mid_sum += (uint64_t)luma;
				mid_cnt++;
			}
		}
	}

	if (total_samples == 0ULL) {
		return false;
	}
	out->avg_luma           = (uint32_t)(sum_luma / total_samples);
	out->min_luma           = min_l;
	out->max_luma           = max_l;
	out->top_clock_avg_luma = (top_cnt > 0ULL) ? (uint32_t)(top_sum / top_cnt) : out->avg_luma;
	out->mid_avg_luma       = (mid_cnt > 0ULL) ? (uint32_t)(mid_sum / mid_cnt) : out->avg_luma;
	out->bot_dock_avg_luma  = (bot_cnt > 0ULL) ? (uint32_t)(bot_sum / bot_cnt) : out->avg_luma;
	out->nonblack_pct       = (uint32_t)((nonblack_samples * 100ULL) / total_samples);
	out->nonopaque_pixels   = nonopaque;
	out->chroma_spread      = max_chroma;
	out->is_valid_nonblack  =
	    (out->avg_luma >= PRO7_WP_MIN_AVG_LUMA) &&
	    (out->nonblack_pct >= PRO7_WP_MIN_NONBLACK_PCT) &&
	    ((out->max_luma - out->min_luma) >= PRO7_WP_MIN_LUMA_SPREAD) &&
	    (out->top_clock_avg_luma <= PRO7_WP_MAX_TOP_CLOCK_LUMA) &&
	    (out->nonopaque_pixels == 0U);
	return true;
}

/*
 * Wallpaper window matcher: strictly matches SpringBoard wallpaper windows
 * and NEVER touches CoverSheet, HomeScreen, StatusBar, Keyboard, or Alerts.
 */
static inline bool
pro7_sb_window_is_wallpaper(const char *cls_name)
{
	if (cls_name == NULL || cls_name[0] == '\0') {
		return false;
	}
	if (pro7_sb_strstr_has(cls_name, "CoverSheet") ||
	    pro7_sb_strstr_has(cls_name, "HomeScreen") ||
	    pro7_sb_strstr_has(cls_name, "StatusBar") ||
	    pro7_sb_strstr_has(cls_name, "Keyboard") ||
	    pro7_sb_strstr_has(cls_name, "TextEffects") ||
	    pro7_sb_strstr_has(cls_name, "ControlCenter") ||
	    pro7_sb_strstr_has(cls_name, "Notification") ||
	    pro7_sb_strstr_has(cls_name, "Alert") ||
	    pro7_sb_strstr_has(cls_name, "Switcher")) {
		return false;
	}
	if (pro7_sb_strstr_has(cls_name, "WallpaperWindow") ||
	    pro7_sb_strstr_has(cls_name, "PosterWindow") ||
	    (pro7_sb_strstr_has(cls_name, "Wallpaper") && pro7_sb_strstr_has(cls_name, "Window"))) {
		return true;
	}
	return false;
}

typedef enum {
	PRO7_WP_PLACE_SKIP                = 0,
	PRO7_WP_PLACE_FRONT_OF_EMPTY_HOST = 1,
	PRO7_WP_PLACE_BEHIND_LIVE_POSTER  = 2
} pro7_wp_placement_t;

static inline pro7_wp_placement_t
pro7_sb_decide_wp_placement(bool wp_enabled, uint32_t poster_configs, bool force_overlay)
{
	if (!wp_enabled) {
		return PRO7_WP_PLACE_SKIP;
	}
	if (force_overlay || poster_configs == 0U) {
		return PRO7_WP_PLACE_FRONT_OF_EMPTY_HOST;
	}
	return PRO7_WP_PLACE_BEHIND_LIVE_POSTER;
}

/* ============================================================================
 * 9. SpringBoard Bring-Up Milestone Tracker
 *    INIT -> BACKBOARD_READY -> FB_ATTACHED -> WALLPAPER_OK -> SB_READY -> FIRST_FRAME
 * ============================================================================ */

typedef enum {
	PRO7_SB_MS_INIT            = 0,
	PRO7_SB_MS_BACKBOARD_READY = 1,
	PRO7_SB_MS_FB_ATTACHED     = 2,
	PRO7_SB_MS_WALLPAPER_OK    = 3,
	PRO7_SB_MS_SB_READY        = 4,
	PRO7_SB_MS_FIRST_FRAME     = 5,
	PRO7_SB_MS_COUNT           = 6
} pro7_sb_milestone_t;

typedef struct {
	pro7_sb_milestone_t current;
	uint32_t            reached_mask;
	uint64_t            timestamps_ms[PRO7_SB_MS_COUNT];
	uint32_t            transitions;
	uint32_t            out_of_order_rejected;
	uint32_t            duplicate_ignored;
	bool                initialized;
} pro7_sb_milestones_t;

static inline const char *
pro7_sb_milestone_name(pro7_sb_milestone_t s)
{
	switch (s) {
	case PRO7_SB_MS_INIT:            return "INIT";
	case PRO7_SB_MS_BACKBOARD_READY: return "BACKBOARD_READY";
	case PRO7_SB_MS_FB_ATTACHED:     return "FB_ATTACHED";
	case PRO7_SB_MS_WALLPAPER_OK:    return "WALLPAPER_OK";
	case PRO7_SB_MS_SB_READY:        return "SB_READY";
	case PRO7_SB_MS_FIRST_FRAME:     return "FIRST_FRAME";
	default:                         return "UNKNOWN";
	}
}

static inline void
pro7_sb_milestones_init(pro7_sb_milestones_t *m, uint64_t now_ms)
{
	if (m == NULL) {
		return;
	}
	pro7_sb_memzero(m, sizeof(*m));
	m->current           = PRO7_SB_MS_INIT;
	m->reached_mask      = (1U << PRO7_SB_MS_INIT);
	m->timestamps_ms[0]  = now_ms;
	m->initialized       = true;
}

/*
 * Strict sequential transition: only accepts `next == current + 1`.
 * Rejects backward jumps and skipped stages; ignores duplicate `next == current`.
 */
static inline bool
pro7_sb_milestones_step(pro7_sb_milestones_t *m, pro7_sb_milestone_t next, uint64_t now_ms)
{
	if (m == NULL || !m->initialized || next >= PRO7_SB_MS_COUNT) {
		return false;
	}
	if (next == m->current) {
		m->duplicate_ignored++;
		return false;
	}
	if ((uint32_t)next != (uint32_t)m->current + 1U) {
		m->out_of_order_rejected++;
		return false;
	}
	/* Enforce non-decreasing timestamp */
	if (now_ms < m->timestamps_ms[m->current]) {
		now_ms = m->timestamps_ms[m->current];
	}
	m->current = next;
	m->reached_mask |= (1U << (uint32_t)next);
	m->timestamps_ms[next] = now_ms;
	m->transitions++;
	return true;
}

/*
 * Asynchronous milestone latch: marks `stage` reached and advances `current`
 * through any contiguous reached prefix (ideal for multi-process SpringBoard
 * + backboardd + Wallpaper bring-up where events can race by a few ms).
 */
static inline bool
pro7_sb_milestones_reach(pro7_sb_milestones_t *m, pro7_sb_milestone_t stage, uint64_t now_ms)
{
	uint32_t bit;
	bool advanced = false;

	if (m == NULL || !m->initialized || stage >= PRO7_SB_MS_COUNT) {
		return false;
	}
	bit = (1U << (uint32_t)stage);
	if ((m->reached_mask & bit) != 0U) {
		m->duplicate_ignored++;
		return false;
	}
	m->reached_mask |= bit;
	m->timestamps_ms[stage] = now_ms;

	while ((uint32_t)m->current + 1U < (uint32_t)PRO7_SB_MS_COUNT &&
	       (m->reached_mask & (1U << ((uint32_t)m->current + 1U))) != 0U) {
		m->current = (pro7_sb_milestone_t)((uint32_t)m->current + 1U);
		m->transitions++;
		advanced = true;
	}
	return advanced;
}

static inline bool
pro7_sb_milestones_complete(const pro7_sb_milestones_t *m)
{
	const uint32_t all_mask = (1U << PRO7_SB_MS_COUNT) - 1U;
	return (m != NULL && m->initialized &&
	        m->current == PRO7_SB_MS_FIRST_FRAME &&
	        (m->reached_mask & all_mask) == all_mask);
}

static inline uint64_t
pro7_sb_milestones_total_ms(const pro7_sb_milestones_t *m)
{
	if (m == NULL || !m->initialized) {
		return 0ULL;
	}
	if (m->timestamps_ms[m->current] >= m->timestamps_ms[PRO7_SB_MS_INIT]) {
		return m->timestamps_ms[m->current] - m->timestamps_ms[PRO7_SB_MS_INIT];
	}
	return 0ULL;
}

/* ============================================================================
 * 10. mBack Gesture Router & Rear AMOLED Handoff Coordinator
 *     TAP -> Back, DOUBLE_TAP -> Reachability, CLICK -> Home,
 *     DOUBLE_CLICK -> AppSwitcher, LONG_PRESS -> Siri/Lock
 * ============================================================================ */

typedef enum {
	PRO7_MBACK_NONE         = 0,
	PRO7_MBACK_TAP          = 1,
	PRO7_MBACK_DOUBLE_TAP   = 2,
	PRO7_MBACK_CLICK        = 3,
	PRO7_MBACK_DOUBLE_CLICK = 4,
	PRO7_MBACK_LONG_PRESS   = 5
} pro7_mback_gesture_t;

typedef enum {
	PRO7_SB_ACT_NONE                = 0,
	PRO7_SB_ACT_NAV_BACK            = 1,
	PRO7_SB_ACT_TOGGLE_REACHABILITY = 2,
	PRO7_SB_ACT_HOME_BUTTON         = 3,
	PRO7_SB_ACT_WAKE_LOCKSCREEN     = 4,
	PRO7_SB_ACT_TOGGLE_APP_SWITCHER = 5,
	PRO7_SB_ACT_DISMISS_SWITCHER    = 6,
	PRO7_SB_ACT_ACTIVATE_SIRI       = 7,
	PRO7_SB_ACT_LOCK_SCREEN         = 8
} pro7_sb_action_t;

typedef struct {
	bool     screen_locked;
	bool     switcher_open;
	bool     reachability_active;
	bool     siri_active;
	bool     in_foreground_app;
	bool     rear_amoled_enabled;
	bool     long_press_locks;
	uint32_t debounce_ms;
	uint64_t last_gesture_ms;
	pro7_mback_gesture_t last_gesture;
	uint32_t routed_count;
	uint32_t debounced_count;
} pro7_mback_router_t;

typedef struct {
	pro7_sb_action_t action;
	bool             notify_rear_wake;
	bool             notify_rear_sleep;
	bool             debounced;
	const char      *selector_hint;
} pro7_mback_decision_t;

static inline pro7_mback_gesture_t
pro7_mback_gesture_from_notify(const char *notify_name)
{
	if (notify_name == NULL) {
		return PRO7_MBACK_NONE;
	}
	if (pro7_sb_streq(notify_name, PRO7_NOTIFY_MBACK_TAP)) {
		return PRO7_MBACK_TAP;
	}
	if (pro7_sb_streq(notify_name, PRO7_NOTIFY_MBACK_DOUBLE_TAP)) {
		return PRO7_MBACK_DOUBLE_TAP;
	}
	if (pro7_sb_streq(notify_name, PRO7_NOTIFY_MBACK_CLICK)) {
		return PRO7_MBACK_CLICK;
	}
	if (pro7_sb_streq(notify_name, PRO7_NOTIFY_MBACK_DOUBLE_CLICK)) {
		return PRO7_MBACK_DOUBLE_CLICK;
	}
	if (pro7_sb_streq(notify_name, PRO7_NOTIFY_MBACK_LONG_PRESS)) {
		return PRO7_MBACK_LONG_PRESS;
	}
	return PRO7_MBACK_NONE;
}

static inline const char *
pro7_sb_action_name(pro7_sb_action_t act)
{
	switch (act) {
	case PRO7_SB_ACT_NONE:                return "NONE";
	case PRO7_SB_ACT_NAV_BACK:            return "NAV_BACK";
	case PRO7_SB_ACT_TOGGLE_REACHABILITY: return "TOGGLE_REACHABILITY";
	case PRO7_SB_ACT_HOME_BUTTON:         return "HOME_BUTTON";
	case PRO7_SB_ACT_WAKE_LOCKSCREEN:     return "WAKE_LOCKSCREEN";
	case PRO7_SB_ACT_TOGGLE_APP_SWITCHER: return "TOGGLE_APP_SWITCHER";
	case PRO7_SB_ACT_DISMISS_SWITCHER:    return "DISMISS_SWITCHER";
	case PRO7_SB_ACT_ACTIVATE_SIRI:       return "ACTIVATE_SIRI";
	case PRO7_SB_ACT_LOCK_SCREEN:         return "LOCK_SCREEN";
	default:                              return "UNKNOWN";
	}
}

static inline void
pro7_mback_router_init(pro7_mback_router_t *r, bool rear_amoled_en, bool long_press_locks)
{
	if (r == NULL) {
		return;
	}
	pro7_sb_memzero(r, sizeof(*r));
	r->rear_amoled_enabled = rear_amoled_en;
	r->long_press_locks    = long_press_locks;
	r->debounce_ms         = 60U;
}

static inline void
pro7_mback_route(pro7_mback_router_t *r, pro7_mback_gesture_t g, uint64_t now_ms,
    pro7_mback_decision_t *out)
{
	if (out == NULL) {
		return;
	}
	pro7_sb_memzero(out, sizeof(*out));
	if (r == NULL || g == PRO7_MBACK_NONE) {
		return;
	}

	/* Suppress duplicate identical Darwin notification bursts inside debounce window */
	if (r->routed_count > 0U && g == r->last_gesture &&
	    now_ms >= r->last_gesture_ms &&
	    (now_ms - r->last_gesture_ms) < (uint64_t)r->debounce_ms) {
		r->debounced_count++;
		out->debounced = true;
		out->action    = PRO7_SB_ACT_NONE;
		return;
	}

	r->last_gesture    = g;
	r->last_gesture_ms = now_ms;
	r->routed_count++;

	switch (g) {
	case PRO7_MBACK_TAP:
		if (r->screen_locked) {
			out->action = PRO7_SB_ACT_NONE;
		} else if (r->switcher_open) {
			r->switcher_open = false;
			out->action = PRO7_SB_ACT_DISMISS_SWITCHER;
			out->selector_hint = "SBMainSwitcherViewController:_dismissSwitcherNoninteractively";
		} else if (r->in_foreground_app) {
			out->action = PRO7_SB_ACT_NAV_BACK;
			out->selector_hint = "SBUIController:pro7NavigateBack";
		} else {
			out->action = PRO7_SB_ACT_NONE;
		}
		break;

	case PRO7_MBACK_DOUBLE_TAP:
		if (r->screen_locked) {
			out->action = PRO7_SB_ACT_NONE;
		} else {
			r->reachability_active = !r->reachability_active;
			out->action = PRO7_SB_ACT_TOGGLE_REACHABILITY;
			out->selector_hint = "SBReachabilityManager:toggleReachability";
		}
		break;

	case PRO7_MBACK_CLICK:
		r->reachability_active = false;
		r->siri_active = false;
		if (r->screen_locked) {
			r->screen_locked = false;
			out->action = PRO7_SB_ACT_WAKE_LOCKSCREEN;
			out->selector_hint = "SBLockScreenManager:unlockUIFromSource:withOptions:";
			if (r->rear_amoled_enabled) {
				out->notify_rear_sleep = true;
			}
		} else if (r->switcher_open) {
			r->switcher_open = false;
			out->action = PRO7_SB_ACT_DISMISS_SWITCHER;
			out->selector_hint = "SBUIController:handleHomeButtonSinglePressUp";
		} else {
			r->in_foreground_app = false;
			out->action = PRO7_SB_ACT_HOME_BUTTON;
			out->selector_hint = "SBUIController:handleHomeButtonSinglePressUp";
		}
		break;

	case PRO7_MBACK_DOUBLE_CLICK:
		r->reachability_active = false;
		if (r->screen_locked) {
			r->screen_locked = false;
			out->action = PRO7_SB_ACT_WAKE_LOCKSCREEN;
			out->selector_hint = "SBLockScreenManager:unlockUIFromSource:withOptions:";
			if (r->rear_amoled_enabled) {
				out->notify_rear_sleep = true;
			}
		} else {
			r->switcher_open = !r->switcher_open;
			out->action = PRO7_SB_ACT_TOGGLE_APP_SWITCHER;
			out->selector_hint = "SBUIController:handleHomeButtonDoublePressDown";
		}
		break;

	case PRO7_MBACK_LONG_PRESS:
		r->reachability_active = false;
		if (r->long_press_locks) {
			r->screen_locked = true;
			r->switcher_open = false;
			r->siri_active   = false;
			out->action = PRO7_SB_ACT_LOCK_SCREEN;
			out->selector_hint = "SBLockScreenManager:lockUIFromSource:withOptions:";
			if (r->rear_amoled_enabled) {
				out->notify_rear_wake = true;
			}
		} else {
			r->siri_active = true;
			out->action = PRO7_SB_ACT_ACTIVATE_SIRI;
			out->selector_hint = "SBUIController:handleHomeButtonLongPress";
		}
		break;

	case PRO7_MBACK_NONE:
	default:
		out->action = PRO7_SB_ACT_NONE;
		break;
	}
}

#ifdef __cplusplus
}
#endif

#endif /* _PRO7_SB_GEOMETRY_LOGIC_H_ */

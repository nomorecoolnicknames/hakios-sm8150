/*
 * test_p7w4_02_sb_bridge.c — Host C11 ASan/UBSan test suite for Meizu PRO 7
 *   1080x1920 16:9 SpringBoard Geometry, MobileGestalt iPhone10,2 Profile,
 *   Touch Scaling, Procedural Wallpaper, Milestones & mBack Router.
 *
 * Build & run (GCC & Clang, ASan + UBSan):
 *   gcc   -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined \
 *         test_p7w4_02_sb_bridge.c -o test_gcc   && setarch $(uname -m) -R ./test_gcc
 *   clang -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined \
 *         test_p7w4_02_sb_bridge.c -o test_clang && setarch $(uname -m) -R ./test_clang
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "pro7_sb_geometry_logic.h"

static uint32_t g_pass = 0U;
static uint32_t g_fail = 0U;

#define CHECK(cond, msg)                                                        \
	do {                                                                        \
		if (cond) {                                                             \
			g_pass++;                                                           \
		} else {                                                                \
			g_fail++;                                                           \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));   \
		}                                                                       \
	} while (0)

static void
test_bootargs_and_process_classifier(void)
{
	uint32_t v = 0U;
	pro7_sb_config_t cfg;

	/* Boot-arg token boundary & hex parsing */
	CHECK(!pro7_sb_parse_bootarg_u32(NULL, "pro7_sb_bridge", &v), "null bootargs rejected");
	CHECK(!pro7_sb_parse_bootarg_u32("pro7_sb_bridge=1", NULL, &v), "null key rejected");
	CHECK(!pro7_sb_parse_bootarg_u32("my_pro7_sb_bridge=1", "pro7_sb_bridge", &v), "prefix mismatch rejected");
	CHECK(!pro7_sb_parse_bootarg_u32("pro7_sb_bridge_extra=1", "pro7_sb_bridge", &v), "suffix mismatch rejected");
	CHECK(pro7_sb_parse_bootarg_u32("serial=3 pro7_sb_bridge=1 fbscale=2", "pro7_sb_bridge", &v) && v == 1U, "exact key=1");
	CHECK(pro7_sb_parse_bootarg_u32("foo=0x1A bar=7", "foo", &v) && v == 0x1AU, "hex bootarg parsed");
	CHECK(!pro7_sb_parse_bootarg_u32("foo=abc", "foo", &v), "non-numeric value rejected");
	CHECK(!pro7_sb_parse_bootarg_u32("foo=99999999999999", "foo", &v), "overflow value rejected");

	/* Default OFF (strictly opt-in) */
	pro7_sb_parse_config("serial=3 -v meizu_soc=6757 fbscale=2 fbfit=3", &cfg);
	CHECK(!cfg.enabled, "bridge default OFF when pro7_sb_bridge omitted");
	CHECK(!cfg.notch_mode, "notch_mode default OFF");
	CHECK(!cfg.mg_adapt_en, "mg_adapt inherits OFF");
	CHECK(!cfg.wp_fallback_en, "wp_fallback inherits OFF");
	CHECK(!cfg.mback_bridge_en, "mback_bridge inherits OFF");
	CHECK(!cfg.about_hw_en, "about_hw inherits OFF");
	CHECK(cfg.fb_w == 1080U && cfg.fb_h == 1920U, "default panel 1080x1920");
	CHECK(cfg.fbscale == 2U && cfg.fbfit == 3U, "fbscale=2 fbfit=3 parsed");

	/* Enabled with independent sub-knob overrides */
	pro7_sb_parse_config(
	    "pro7_sb_bridge=1 pro7_notch_mode=1 pro7_wp_fallback=0 pro7_mback_long_lock=1 meizu_rear_amoled=1",
	    &cfg);
	CHECK(cfg.enabled, "bridge ON when pro7_sb_bridge=1");
	CHECK(cfg.notch_mode, "notch_mode ON");
	CHECK(cfg.mg_adapt_en, "mg_adapt inherited ON");
	CHECK(!cfg.wp_fallback_en, "wp_fallback explicitly disabled");
	CHECK(cfg.mback_bridge_en, "mback_bridge inherited ON");
	CHECK(cfg.mback_long_lock, "mback_long_lock ON");
	CHECK(cfg.about_hw_en, "about_hw inherited ON");
	CHECK(cfg.rear_amoled_en, "rear_amoled ON");

	/* Explicit master kill switch */
	pro7_sb_parse_config("pro7_sb_bridge=0 pro7_notch_mode=1", &cfg);
	CHECK(!cfg.enabled, "pro7_sb_bridge=0 disables bridge");

	/* Process classifier */
	CHECK(pro7_sb_classify_process("SpringBoard") == PRO7_SB_PROC_SPRINGBOARD, "classify SpringBoard");
	CHECK(pro7_sb_classify_process("backboardd") == PRO7_SB_PROC_BACKBOARDD, "classify backboardd");
	CHECK(pro7_sb_classify_process("Preferences") == PRO7_SB_PROC_PREFERENCES, "classify Preferences");
	CHECK(pro7_sb_classify_process("PosterBoard") == PRO7_SB_PROC_POSTERBOARD, "classify PosterBoard");
	CHECK(pro7_sb_classify_process("launchd") == PRO7_SB_PROC_IGNORE, "ignore launchd");
	CHECK(pro7_sb_classify_process("MobileSafari") == PRO7_SB_PROC_IGNORE, "ignore MobileSafari");
	CHECK(pro7_sb_classify_process(NULL) == PRO7_SB_PROC_IGNORE, "ignore NULL progname");
}

static void
test_geometry_iphone10_2_and_notch(void)
{
	pro7_sb_config_t cfg;
	pro7_sb_geometry_t g;

	/* 1. Default iPhone10,2 (iPhone 8 Plus) native 360x640 @3x + fbscale=2 fbfit=3 */
	pro7_sb_parse_config("pro7_sb_bridge=1 fb_w=1080 fb_h=1920 fbscale=2 fbfit=3", &cfg);
	pro7_sb_compute_geometry(&cfg, &g);

	CHECK(g.profile == PRO7_PROFILE_IPHONE10_2, "default profile is iPhone10,2");
	CHECK(strcmp(g.product_type, "iPhone10,2") == 0, "product_type iPhone10,2");
	CHECK(strcmp(g.hw_model, "D21AP") == 0, "hw_model D21AP");
	CHECK(strcmp(g.marketing_name, "iPhone 8 Plus") == 0, "marketing_name iPhone 8 Plus");
	CHECK(g.phys_width == 1080U && g.phys_height == 1920U, "phys 1080x1920");
	CHECK(g.phys_stride_bytes == 4352U, "32px-aligned stride is 4352B");
	CHECK(g.aspect_is_16_9, "1080x1920 is exact 16:9");
	CHECK(g.fast_mode_active, "fbscale=2 fbfit=3 activates fast mode");
	CHECK(g.fb_width == 540U && g.fb_height == 960U && g.fb_scale_div == 2U, "fast fb is 540x960");
	CHECK(g.ui_scale == 3U, "ui_scale is 3x");
	CHECK(g.native_pt_width == 360U && g.native_pt_height == 640U, "native points 360x640");
	CHECK(g.logical_pt_width == 414U && g.logical_pt_height == 736U, "canonical Plus points 414x736");
	CHECK(g.active_pt_width == 360U && g.active_pt_height == 640U, "default active 360x640 (1.00x)");
	CHECK(g.downsample_x1000 == 1000U, "native downsample 1.000x");
	CHECK(g.artwork_subtype == 1920U, "ArtworkDeviceSubType=1920");
	CHECK(g.home_button_type == 1U, "HomeButtonType=1 (physical mBack)");
	CHECK(g.screen_class == 9U, "screen_class=9 (5.5\" Plus)");
	CHECK(g.top_inset_pt == 20U && g.bottom_inset_pt == 0U, "insets 20pt top / 0pt bottom");
	CHECK(g.corner_radius_pt == 0U, "flat 0pt corners");
	CHECK(!g.has_notch && !g.uses_home_bar && g.supports_reachability, "no notch, no home bar, reachability ON");
	CHECK(g.usable_pt_height == 620U, "usable height 620pt");
	CHECK(g.dock_height_pt + g.keyboard_height_pt < g.usable_pt_height, "dock + keyboard fit cleanly");

	/* 2. Canonical iPhone 8 Plus downsampled 1.15x mode (pro7_plus_logical=1) */
	pro7_sb_parse_config("pro7_sb_bridge=1 pro7_plus_logical=1 fbscale=1", &cfg);
	pro7_sb_compute_geometry(&cfg, &g);

	CHECK(g.profile == PRO7_PROFILE_IPHONE10_2, "Plus logical still iPhone10,2");
	CHECK(g.fb_width == 1080U && g.fb_height == 1920U && !g.fast_mode_active, "native fb 1080x1920");
	CHECK(g.active_pt_width == 414U && g.active_pt_height == 736U, "active logical 414x736");
	CHECK(g.render_px_width == 1242U && g.render_px_height == 2208U, "render canvas 1242x2208");
	CHECK(g.downsample_x1000 == 1150U, "1.15x downsample ratio");
	CHECK(g.usable_pt_height == 716U, "usable height 716pt");

	/* 3. Optional pro7_notch_mode=1 (iPhone10,3 swipe home-bar on 16:9) */
	pro7_sb_parse_config("pro7_sb_bridge=1 pro7_notch_mode=1 fbscale=2 fbfit=3", &cfg);
	pro7_sb_compute_geometry(&cfg, &g);

	CHECK(g.profile == PRO7_PROFILE_IPHONE10_3, "notch mode selects iPhone10,3");
	CHECK(strcmp(g.product_type, "iPhone10,3") == 0, "product_type iPhone10,3");
	CHECK(strcmp(g.hw_model, "D22AP") == 0, "hw_model D22AP");
	CHECK(g.artwork_subtype == 2436U, "ArtworkDeviceSubType=2436");
	CHECK(g.home_button_type == 2U, "HomeButtonType=2 (swipe home bar)");
	CHECK(g.top_inset_pt == 44U && g.bottom_inset_pt == 34U, "notch insets 44/34pt");
	CHECK(g.corner_radius_pt == 16U, "notch corner radius 16pt");
	CHECK(g.has_notch && g.uses_home_bar, "notch & home-bar active");
	CHECK(g.active_pt_width == 360U && g.active_pt_height == 640U, "notch mode preserves 16:9 (no crop)");
	CHECK(g.usable_pt_height == 562U, "notch usable height 562pt");
	CHECK(g.dock_height_pt + g.keyboard_height_pt < g.usable_pt_height, "notch dock+keyboard fit");

	/* 4. vayu 20:9 bounds clamp detector */
	CHECK(pro7_sb_bounds_needs_16_9_clamp(360U, 800U, &g), "detects vayu 360x800 (1080x2400 @3x) 20:9");
	CHECK(pro7_sb_bounds_needs_16_9_clamp(390U, 844U, &g), "detects 390x844 tall screen");
	CHECK(pro7_sb_bounds_needs_16_9_clamp(414U, 896U, &g), "detects 414x896 tall screen");
	CHECK(!pro7_sb_bounds_needs_16_9_clamp(360U, 640U, &g), "accepts exact 360x640 16:9");
}

static void
test_touch_coordinate_scaling(void)
{
	pro7_sb_config_t cfg;
	pro7_sb_geometry_t g;
	pro7_touch_mapped_t m;
	uint32_t oob_count = 0U;
	uint32_t nonmono_count = 0U;
	uint32_t prev_fb_x = 0U, prev_pt_x = 0U;
	uint32_t rx, ry;

	/* fbscale=2 fbfit=3 (540x960) + 360x640 UIKit points */
	pro7_sb_parse_config("pro7_sb_bridge=1 fbscale=2 fbfit=3", &cfg);
	pro7_sb_compute_geometry(&cfg, &g);

	/* Origin (0,0) */
	pro7_sb_map_touch_raw(&g, 0U, 0U, PRO7_ROT_0, &m);
	CHECK(m.phys_x == 0U && m.phys_y == 0U, "origin phys (0,0)");
	CHECK(m.fb_x == 0U && m.fb_y == 0U, "origin fb (0,0)");
	CHECK(m.uikit_pt_x == 0U && m.uikit_pt_y == 0U && !m.clamped_input, "origin uikit (0,0)");

	/* Max corner (65535, 65535) */
	pro7_sb_map_touch_raw(&g, 65535U, 65535U, PRO7_ROT_0, &m);
	CHECK(m.phys_x == 1079U && m.phys_y == 1919U, "max phys (1079,1919)");
	CHECK(m.fb_x == 539U && m.fb_y == 959U, "max fb (539,959)");
	CHECK(m.uikit_pt_x == 359U && m.uikit_pt_y == 639U && !m.clamped_input, "max uikit (359,639)");

	/* Center (32768, 32768) */
	pro7_sb_map_touch_raw(&g, 32768U, 32768U, PRO7_ROT_0, &m);
	CHECK(m.phys_x >= 539U && m.phys_x <= 540U, "center phys_x ~540");
	CHECK(m.phys_y >= 959U && m.phys_y <= 960U, "center phys_y ~960");
	CHECK(m.fb_x >= 269U && m.fb_x <= 270U, "center fb_x ~270");
	CHECK(m.fb_y >= 479U && m.fb_y <= 480U, "center fb_y ~480");
	CHECK(m.uikit_pt_x >= 179U && m.uikit_pt_x <= 180U, "center uikit_x ~180");
	CHECK(m.uikit_pt_y >= 319U && m.uikit_pt_y <= 320U, "center uikit_y ~320");

	/* Out-of-range raw inputs clamped with ZERO OOB */
	pro7_sb_map_touch_raw(&g, 70000U, 0xFFFFFFFFU, PRO7_ROT_0, &m);
	CHECK(m.clamped_input, "excess raw input flags clamped_input");
	CHECK(m.phys_x == 1079U && m.phys_y == 1919U, "clamped phys inside bounds");
	CHECK(m.fb_x == 539U && m.fb_y == 959U, "clamped fb inside bounds");
	CHECK(m.uikit_pt_x == 359U && m.uikit_pt_y == 639U, "clamped uikit inside bounds");

	/* Landscape rotations (90, 180, 270) */
	pro7_sb_map_touch_raw(&g, 0U, 0U, PRO7_ROT_90, &m);
	CHECK(m.uikit_pt_x == 0U && m.uikit_pt_y == 359U, "rot90 origin maps to (0, 359)");
	pro7_sb_map_touch_raw(&g, 65535U, 65535U, PRO7_ROT_90, &m);
	CHECK(m.uikit_pt_x == 639U && m.uikit_pt_y == 0U, "rot90 max maps to (639, 0)");

	pro7_sb_map_touch_raw(&g, 0U, 0U, PRO7_ROT_180, &m);
	CHECK(m.uikit_pt_x == 359U && m.uikit_pt_y == 639U, "rot180 origin maps to (359, 639)");

	pro7_sb_map_touch_raw(&g, 0U, 0U, PRO7_ROT_270, &m);
	CHECK(m.uikit_pt_x == 639U && m.uikit_pt_y == 0U, "rot270 origin maps to (639, 0)");

	/* Dense grid sweep: 0 OOB & strict monotonicity */
	for (rx = 0U; rx <= 65535U; rx += 257U) {
		pro7_sb_map_touch_raw(&g, rx, rx, PRO7_ROT_0, &m);
		if (m.phys_x >= g.phys_width || m.phys_y >= g.phys_height ||
		    m.fb_x >= g.fb_width || m.fb_y >= g.fb_height ||
		    m.uikit_pt_x >= g.active_pt_width || m.uikit_pt_y >= g.active_pt_height) {
			oob_count++;
		}
		if (m.fb_x < prev_fb_x || m.uikit_pt_x < prev_pt_x) {
			nonmono_count++;
		}
		prev_fb_x = m.fb_x;
		prev_pt_x = m.uikit_pt_x;
	}
	CHECK(oob_count == 0U, "dense touch sweep has 0 out-of-bounds");
	CHECK(nonmono_count == 0U, "dense touch sweep is monotonically non-decreasing");

	/* Direct fb (540x960) -> UIKit points mapping */
	{
		uint32_t px = 0U, py = 0U;
		pro7_sb_map_fb_to_uikit_pt(&g, 0U, 0U, &px, &py);
		CHECK(px == 0U && py == 0U, "fb (0,0) -> uikit (0,0)");
		pro7_sb_map_fb_to_uikit_pt(&g, 539U, 959U, &px, &py);
		CHECK(px == 359U && py == 639U, "fb (539,959) -> uikit (359,639)");
		pro7_sb_map_fb_to_uikit_pt(&g, 9999U, 9999U, &px, &py);
		CHECK(px == 359U && py == 639U, "fb overflow clamped to (359,639)");
	}

	/* Canonical 414x736 touch mapping sweep */
	pro7_sb_parse_config("pro7_sb_bridge=1 pro7_plus_logical=1 fbscale=2 fbfit=3", &cfg);
	pro7_sb_compute_geometry(&cfg, &g);
	oob_count = 0U;
	for (ry = 0U; ry <= 65535U; ry += 513U) {
		pro7_sb_map_touch_raw(&g, 65535U - ry, ry, PRO7_ROT_0, &m);
		if (m.uikit_pt_x >= 414U || m.uikit_pt_y >= 736U ||
		    m.fb_x >= 540U || m.fb_y >= 960U) {
			oob_count++;
		}
	}
	CHECK(oob_count == 0U, "414x736 Plus logical touch sweep has 0 OOB");
	pro7_sb_map_touch_raw(&g, 65535U, 65535U, PRO7_ROT_0, &m);
	CHECK(m.uikit_pt_x == 413U && m.uikit_pt_y == 735U, "414x736 max maps to (413,735)");
}

static void
test_mobilegestalt_and_prologue_decoder(void)
{
	pro7_sb_config_t cfg;
	pro7_sb_geometry_t g;
	pro7_mg_override_t ov;
	pro7_mg_prologue_t pro;
	uint32_t words[4];

	/* iPhone10,2 MobileGestalt overrides */
	pro7_sb_parse_config("pro7_sb_bridge=1", &cfg);
	pro7_sb_compute_geometry(&cfg, &g);

	CHECK(pro7_sb_mg_lookup(&g, "ProductType", &ov) && ov.kind == PRO7_MG_STRING &&
	      strcmp(ov.str_val, "iPhone10,2") == 0, "MG ProductType = iPhone10,2");
	CHECK(pro7_sb_mg_lookup(&g, "HWModelStr", &ov) && strcmp(ov.str_val, "D21AP") == 0, "MG HWModelStr = D21AP");
	CHECK(pro7_sb_mg_lookup(&g, "ArtworkDeviceSubType", &ov) && ov.kind == PRO7_MG_INT &&
	      ov.int_val == 1920, "MG ArtworkDeviceSubType = 1920");
	CHECK(pro7_sb_mg_lookup(&g, "HomeButtonType", &ov) && ov.int_val == 1, "MG HomeButtonType = 1");
	CHECK(pro7_sb_mg_lookup(&g, "main-screen-width", &ov) && ov.int_val == 1080, "MG width = 1080");
	CHECK(pro7_sb_mg_lookup(&g, "main-screen-height", &ov) && ov.int_val == 1920, "MG height = 1920");
	CHECK(pro7_sb_mg_lookup(&g, "main-screen-scale", &ov) && ov.kind == PRO7_MG_FLOAT_X1000 &&
	      ov.int_val == 3000, "MG scale = 3.000");
	CHECK(pro7_sb_mg_lookup(&g, "main-screen-class", &ov) && ov.int_val == 9, "MG screen-class = 9");
	CHECK(pro7_sb_mg_lookup(&g, "DeviceCornerRadius", &ov) && ov.int_val == 0, "MG corner radius = 0");
	CHECK(pro7_sb_mg_lookup(&g, "DeviceHasHomeButton", &ov) && ov.bool_val, "MG HasHomeButton = true");
	CHECK(pro7_sb_mg_lookup(&g, "DeviceSupportsReachability", &ov) && ov.bool_val, "MG Reachability = true");
	CHECK(pro7_sb_mg_lookup(&g, "DeviceSupportsDynamicIsland", &ov) && !ov.bool_val, "MG DynamicIsland = false");
	CHECK(pro7_sb_mg_lookup(&g, "DeviceSupportsFaceID", &ov) && !ov.bool_val, "MG FaceID = false");
	CHECK(!pro7_sb_mg_lookup(&g, "UniqueDeviceID", &ov), "MG unknown key passes through");

	/* Notch mode overrides */
	pro7_sb_parse_config("pro7_sb_bridge=1 pro7_notch_mode=1", &cfg);
	pro7_sb_compute_geometry(&cfg, &g);
	CHECK(pro7_sb_mg_lookup(&g, "ProductType", &ov) && strcmp(ov.str_val, "iPhone10,3") == 0, "notch MG iPhone10,3");
	CHECK(pro7_sb_mg_lookup(&g, "HomeButtonType", &ov) && ov.int_val == 2, "notch MG HomeButtonType = 2");
	CHECK(pro7_sb_mg_lookup(&g, "DeviceHasHomeButton", &ov) && !ov.bool_val, "notch MG HasHomeButton = false");
	CHECK(pro7_sb_mg_lookup(&g, "DeviceSupportsFaceID", &ov) && !ov.bool_val, "notch MG FaceID still false (no Pearl)");

	/* ARMv8.0-A prologue decoder & branch encoder */
	{
		uint32_t valid_stp[4]   = { 0xA9BE7BFDU, 0x910003FDU, 0xAA0003F3U, 0xAA0103F4U };
		uint32_t valid_sub[4]   = { 0xD10083FFU, 0xA9017BFDU, 0x910043FDU, 0xAA0003E8U };
		uint32_t bad_ret[4]     = { 0xA9BE7BFDU, 0xD65F03C0U, 0xD503201FU, 0xD503201FU };
		uint32_t bad_unknown[4] = { 0x00000000U, 0xD503201FU, 0xD503201FU, 0xD503201FU };
		uint32_t patched[4];

		CHECK(pro7_mg_decode_prologue(valid_stp, &pro) && pro.valid, "decodes stp fp,lr prologue");
		CHECK(pro.saved[0] == valid_stp[0] && pro.saved[3] == valid_stp[3], "saves all 4 words");
		CHECK(pro7_mg_decode_prologue(valid_sub, &pro) && pro.valid, "decodes sub sp prologue");
		CHECK(!pro7_mg_decode_prologue(bad_ret, &pro), "rejects function ending inside 16 bytes");
		CHECK(!pro7_mg_decode_prologue(bad_unknown, &pro), "rejects unknown first instruction");

		pro7_mg_encode_abs_branch(0x000000018004ABCDULL, words);
		CHECK(words[0] == PRO7_MG_LDR_X16_PC8, "word0 is ldr x16, #8");
		CHECK(words[1] == PRO7_MG_BR_X16, "word1 is br x16");
		CHECK(words[2] == 0x8004ABCDU && words[3] == 0x00000001U, "64-bit target encoded LE");
		memcpy(patched, words, sizeof(patched));
		CHECK(!pro7_mg_decode_prologue(patched, &pro), "refuses already-patched function");
	}
}

static void
test_procedural_wallpaper(void)
{
	const uint32_t fw = PRO7_FAST_FB_WIDTH;
	const uint32_t fh = PRO7_FAST_FB_HEIGHT;
	size_t rgba_sz = (size_t)fw * (size_t)fh * 4U;
	size_t rgb_sz  = (size_t)fw * (size_t)fh * 3U;
	uint8_t *rgba = (uint8_t *)malloc(rgba_sz);
	uint8_t *bgra = (uint8_t *)malloc(rgba_sz);
	uint8_t *rgb  = (uint8_t *)malloc(rgb_sz);
	uint8_t *black = (uint8_t *)calloc(rgba_sz, 1U);
	pro7_wp_stats_t st_rgba, st_bgra, st_rgb, st_blk;
	char ppm_hdr[64];
	size_t hlen;

	CHECK(rgba != NULL && bgra != NULL && rgb != NULL && black != NULL, "test wallpaper buffers allocated");

	/* Generate 540x960 fast-mode in RGBA8888, BGRA8888, RGB888 */
	CHECK(pro7_wp_generate_buffer(rgba, rgba_sz, fw, fh, (size_t)fw * 4U, PRO7_WP_FMT_RGBA8888),
	      "generate 540x960 RGBA8888");
	CHECK(pro7_wp_generate_buffer(bgra, rgba_sz, fw, fh, (size_t)fw * 4U, PRO7_WP_FMT_BGRA8888),
	      "generate 540x960 BGRA8888");
	CHECK(pro7_wp_generate_buffer(rgb, rgb_sz, fw, fh, (size_t)fw * 3U, PRO7_WP_FMT_RGB888),
	      "generate 540x960 RGB888");

	/* Reject undersized buffer */
	CHECK(!pro7_wp_generate_buffer(rgba, rgba_sz - 1U, fw, fh, (size_t)fw * 4U, PRO7_WP_FMT_RGBA8888),
	      "rejects undersized destination buffer");

	/* Analyze all three formats */
	CHECK(pro7_wp_analyze_buffer(rgba, fw, fh, (size_t)fw * 4U, PRO7_WP_FMT_RGBA8888, &st_rgba), "analyze RGBA");
	CHECK(pro7_wp_analyze_buffer(bgra, fw, fh, (size_t)fw * 4U, PRO7_WP_FMT_BGRA8888, &st_bgra), "analyze BGRA");
	CHECK(pro7_wp_analyze_buffer(rgb,  fw, fh, (size_t)fw * 3U, PRO7_WP_FMT_RGB888,   &st_rgb),  "analyze RGB");

	CHECK(st_rgba.is_valid_nonblack, "540x960 RGBA passes non-black & aesthetic checks");
	CHECK(st_bgra.is_valid_nonblack, "540x960 BGRA passes non-black & aesthetic checks");
	CHECK(st_rgb.is_valid_nonblack,  "540x960 RGB passes non-black & aesthetic checks");
	CHECK(st_rgba.avg_luma == st_bgra.avg_luma && st_rgba.avg_luma == st_rgb.avg_luma,
	      "all 3 formats produce identical luma");
	CHECK(st_rgba.avg_luma >= PRO7_WP_MIN_AVG_LUMA, "avg_luma >= 20");
	CHECK(st_rgba.nonblack_pct >= 95U, "nonblack_pct >= 95%");
	CHECK((st_rgba.max_luma - st_rgba.min_luma) >= PRO7_WP_MIN_LUMA_SPREAD, "rich gradient luma spread >= 30");
	CHECK(st_rgba.top_clock_avg_luma <= PRO7_WP_MAX_TOP_CLOCK_LUMA, "top clock area stays readable for white text");
	CHECK(st_rgba.mid_avg_luma > st_rgba.top_clock_avg_luma, "center aurora brighter than top clock backdrop");
	CHECK(st_rgba.chroma_spread >= 40U, "vibrant color chroma spread >= 40");
	CHECK(st_rgba.nonopaque_pixels == 0U && st_bgra.nonopaque_pixels == 0U, "100% opaque alpha=255");

	/* Exact channel correspondence RGBA <-> BGRA <-> RGB */
	{
		size_t px = ((size_t)(fh / 2U) * (size_t)fw + (size_t)(fw / 2U));
		CHECK(rgba[px * 4U + 0U] == bgra[px * 4U + 2U], "RGBA.R == BGRA.R");
		CHECK(rgba[px * 4U + 1U] == bgra[px * 4U + 1U], "RGBA.G == BGRA.G");
		CHECK(rgba[px * 4U + 2U] == bgra[px * 4U + 0U], "RGBA.B == BGRA.B");
		CHECK(rgba[px * 4U + 3U] == 255U && bgra[px * 4U + 3U] == 255U, "alpha == 255");
		CHECK(rgba[px * 4U + 0U] == rgb[px * 3U + 0U] &&
		      rgba[px * 4U + 1U] == rgb[px * 3U + 1U] &&
		      rgba[px * 4U + 2U] == rgb[px * 3U + 2U], "RGBA matches RGB888");
	}

	/* Solid black image MUST fail non-black validator */
	CHECK(pro7_wp_analyze_buffer(black, fw, fh, (size_t)fw * 4U, PRO7_WP_FMT_RGBA8888, &st_blk), "analyze black");
	CHECK(!st_blk.is_valid_nonblack && st_blk.avg_luma == 0U && st_blk.nonblack_pct == 0U,
	      "solid black buffer strictly rejected");

	/* Full 1080x1920 PRO 7 native BGRX stride=4352 generation */
	{
		size_t full_sz = (size_t)PRO7_PHYS_STRIDE_BYTES * (size_t)PRO7_PHYS_HEIGHT;
		uint8_t *full_fb = (uint8_t *)malloc(full_sz);
		pro7_wp_stats_t st_full;
		CHECK(full_fb != NULL, "full 1080x1920 stride-4352 buffer allocated");
		CHECK(pro7_wp_generate_buffer(full_fb, full_sz, PRO7_PHYS_WIDTH, PRO7_PHYS_HEIGHT,
		      PRO7_PHYS_STRIDE_BYTES, PRO7_WP_FMT_BGRA8888),
		      "generate full 1080x1920 BGRA stride=4352");
		CHECK(pro7_wp_analyze_buffer(full_fb, PRO7_PHYS_WIDTH, PRO7_PHYS_HEIGHT,
		      PRO7_PHYS_STRIDE_BYTES, PRO7_WP_FMT_BGRA8888, &st_full),
		      "analyze full 1080x1920 BGRA");
		CHECK(st_full.is_valid_nonblack && st_full.nonblack_pct >= 95U,
		      "full 1080x1920 wallpaper valid non-black");
		free(full_fb);
	}

	/* Freestanding PPM header tests */
	hlen = pro7_wp_write_ppm_header(ppm_hdr, sizeof(ppm_hdr), 540U, 960U);
	CHECK(hlen == strlen("P6\n540 960\n255\n") && strcmp(ppm_hdr, "P6\n540 960\n255\n") == 0,
	      "PPM header 540x960 exact");
	hlen = pro7_wp_write_ppm_header(ppm_hdr, sizeof(ppm_hdr), 1080U, 1920U);
	CHECK(strcmp(ppm_hdr, "P6\n1080 1920\n255\n") == 0, "PPM header 1080x1920 exact");
	CHECK(pro7_wp_write_ppm_header(ppm_hdr, 8U, 1080U, 1920U) == 0U, "PPM rejects tiny buffer");

	/* Wallpaper window matcher & placement policy */
	CHECK(pro7_sb_window_is_wallpaper("SBWallpaperWindow"), "matches SBWallpaperWindow");
	CHECK(pro7_sb_window_is_wallpaper("PBUIWallpaperWindow"), "matches PBUIWallpaperWindow");
	CHECK(pro7_sb_window_is_wallpaper("SBPosterWindow"), "matches SBPosterWindow");
	CHECK(!pro7_sb_window_is_wallpaper("SBCoverSheetWindow"), "excludes SBCoverSheetWindow");
	CHECK(!pro7_sb_window_is_wallpaper("SBHomeScreenWindow"), "excludes SBHomeScreenWindow");
	CHECK(!pro7_sb_window_is_wallpaper("UIStatusBarWindow"), "excludes UIStatusBarWindow");
	CHECK(!pro7_sb_window_is_wallpaper("UITextEffectsWindow"), "excludes UITextEffectsWindow");
	CHECK(!pro7_sb_window_is_wallpaper("SBControlCenterWindow"), "excludes SBControlCenterWindow");
	CHECK(pro7_sb_decide_wp_placement(false, 0U, false) == PRO7_WP_PLACE_SKIP, "disabled -> SKIP");
	CHECK(pro7_sb_decide_wp_placement(true, 0U, false) == PRO7_WP_PLACE_FRONT_OF_EMPTY_HOST, "0 configs -> FRONT");
	CHECK(pro7_sb_decide_wp_placement(true, 2U, false) == PRO7_WP_PLACE_BEHIND_LIVE_POSTER, "2 configs -> BEHIND");
	CHECK(pro7_sb_decide_wp_placement(true, 2U, true) == PRO7_WP_PLACE_FRONT_OF_EMPTY_HOST, "force -> FRONT");

	free(rgba);
	free(bgra);
	free(rgb);
	free(black);
}

static void
test_milestones(void)
{
	pro7_sb_milestones_t m;

	/* Strict sequential progression */
	pro7_sb_milestones_init(&m, 1000ULL);
	CHECK(m.current == PRO7_SB_MS_INIT && m.reached_mask == 0x01U, "starts at INIT");
	CHECK(!pro7_sb_milestones_complete(&m), "not complete at INIT");
	CHECK(strcmp(pro7_sb_milestone_name(PRO7_SB_MS_INIT), "INIT") == 0, "name INIT");
	CHECK(strcmp(pro7_sb_milestone_name(PRO7_SB_MS_FIRST_FRAME), "FIRST_FRAME") == 0, "name FIRST_FRAME");

	/* Reject skip & duplicate */
	CHECK(!pro7_sb_milestones_step(&m, PRO7_SB_MS_FB_ATTACHED, 1100ULL), "skipping BACKBOARD_READY rejected");
	CHECK(m.out_of_order_rejected == 1U, "out_of_order_rejected incremented");
	CHECK(!pro7_sb_milestones_step(&m, PRO7_SB_MS_INIT, 1100ULL), "duplicate INIT ignored");
	CHECK(m.duplicate_ignored == 1U, "duplicate_ignored incremented");

	/* Walk full chain */
	CHECK(pro7_sb_milestones_step(&m, PRO7_SB_MS_BACKBOARD_READY, 1200ULL), "step -> BACKBOARD_READY");
	CHECK(!pro7_sb_milestones_step(&m, PRO7_SB_MS_INIT, 1250ULL), "backward regression rejected");
	CHECK(m.out_of_order_rejected == 2U, "backward regression counted");
	CHECK(pro7_sb_milestones_step(&m, PRO7_SB_MS_FB_ATTACHED, 1450ULL), "step -> FB_ATTACHED");
	CHECK(pro7_sb_milestones_step(&m, PRO7_SB_MS_WALLPAPER_OK, 1600ULL), "step -> WALLPAPER_OK");
	CHECK(pro7_sb_milestones_step(&m, PRO7_SB_MS_SB_READY, 2100ULL), "step -> SB_READY");
	CHECK(!pro7_sb_milestones_complete(&m), "not yet complete at SB_READY");
	CHECK(pro7_sb_milestones_step(&m, PRO7_SB_MS_FIRST_FRAME, 2250ULL), "step -> FIRST_FRAME");
	CHECK(pro7_sb_milestones_complete(&m), "complete at FIRST_FRAME");
	CHECK(m.transitions == 5U, "5 transitions recorded");
	CHECK(pro7_sb_milestones_total_ms(&m) == 1250ULL, "total bringup elapsed 1250ms");

	/* Async multi-process latch ordering */
	pro7_sb_milestones_init(&m, 500ULL);
	CHECK(!pro7_sb_milestones_reach(&m, PRO7_SB_MS_WALLPAPER_OK, 700ULL), "WALLPAPER_OK latched early, waits for prefix");
	CHECK(m.current == PRO7_SB_MS_INIT, "current stays INIT until BACKBOARD_READY");
	CHECK(pro7_sb_milestones_reach(&m, PRO7_SB_MS_BACKBOARD_READY, 750ULL), "BACKBOARD_READY advances current");
	CHECK(m.current == PRO7_SB_MS_BACKBOARD_READY, "current now BACKBOARD_READY");
	CHECK(pro7_sb_milestones_reach(&m, PRO7_SB_MS_FB_ATTACHED, 800ULL), "FB_ATTACHED cascades through WALLPAPER_OK");
	CHECK(m.current == PRO7_SB_MS_WALLPAPER_OK, "cascaded to WALLPAPER_OK");
	CHECK(!pro7_sb_milestones_reach(&m, PRO7_SB_MS_WALLPAPER_OK, 810ULL), "duplicate reach ignored");
	CHECK(pro7_sb_milestones_reach(&m, PRO7_SB_MS_SB_READY, 900ULL), "reach SB_READY");
	CHECK(pro7_sb_milestones_reach(&m, PRO7_SB_MS_FIRST_FRAME, 950ULL), "reach FIRST_FRAME");
	CHECK(pro7_sb_milestones_complete(&m), "async latch reaches complete FIRST_FRAME");
}

static void
test_mback_gesture_router(void)
{
	pro7_mback_router_t r;
	pro7_mback_decision_t d;

	/* Darwin notification name mapping */
	CHECK(pro7_mback_gesture_from_notify(PRO7_NOTIFY_MBACK_TAP) == PRO7_MBACK_TAP, "notify -> TAP");
	CHECK(pro7_mback_gesture_from_notify(PRO7_NOTIFY_MBACK_DOUBLE_TAP) == PRO7_MBACK_DOUBLE_TAP, "notify -> DOUBLE_TAP");
	CHECK(pro7_mback_gesture_from_notify(PRO7_NOTIFY_MBACK_CLICK) == PRO7_MBACK_CLICK, "notify -> CLICK");
	CHECK(pro7_mback_gesture_from_notify(PRO7_NOTIFY_MBACK_DOUBLE_CLICK) == PRO7_MBACK_DOUBLE_CLICK, "notify -> DOUBLE_CLICK");
	CHECK(pro7_mback_gesture_from_notify(PRO7_NOTIFY_MBACK_LONG_PRESS) == PRO7_MBACK_LONG_PRESS, "notify -> LONG_PRESS");
	CHECK(pro7_mback_gesture_from_notify("com.meizu.other") == PRO7_MBACK_NONE, "unknown notify -> NONE");

	/* Unlocked foreground app scenario (rear AMOLED ON, long press = Siri) */
	pro7_mback_router_init(&r, true, false);
	r.in_foreground_app = true;

	/* TAP -> Back */
	pro7_mback_route(&r, PRO7_MBACK_TAP, 1000ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_NAV_BACK && !d.debounced, "TAP in app -> NAV_BACK");

	/* Duplicate TAP inside 60ms debounce window suppressed */
	pro7_mback_route(&r, PRO7_MBACK_TAP, 1030ULL, &d);
	CHECK(d.debounced && d.action == PRO7_SB_ACT_NONE && r.debounced_count == 1U, "duplicate TAP debounced");

	/* Different gesture (DOUBLE_TAP) inside 60ms is NOT suppressed */
	pro7_mback_route(&r, PRO7_MBACK_DOUBLE_TAP, 1040ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_TOGGLE_REACHABILITY && r.reachability_active, "DOUBLE_TAP -> Reachability ON");

	/* Second DOUBLE_TAP after debounce toggles Reachability OFF */
	pro7_mback_route(&r, PRO7_MBACK_DOUBLE_TAP, 1200ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_TOGGLE_REACHABILITY && !r.reachability_active, "DOUBLE_TAP -> Reachability OFF");

	/* CLICK -> Home */
	pro7_mback_route(&r, PRO7_MBACK_CLICK, 1400ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_HOME_BUTTON && !r.in_foreground_app, "CLICK -> HOME_BUTTON");

	/* TAP on Home screen (not in app) -> NONE */
	pro7_mback_route(&r, PRO7_MBACK_TAP, 1600ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_NONE, "TAP on Home screen -> NONE");

	/* DOUBLE_CLICK -> App Switcher open, then TAP dismisses switcher */
	pro7_mback_route(&r, PRO7_MBACK_DOUBLE_CLICK, 1800ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_TOGGLE_APP_SWITCHER && r.switcher_open, "DOUBLE_CLICK -> AppSwitcher open");
	pro7_mback_route(&r, PRO7_MBACK_TAP, 2000ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_DISMISS_SWITCHER && !r.switcher_open, "TAP while switcher open -> dismiss");

	/* LONG_PRESS (default) -> Siri */
	pro7_mback_route(&r, PRO7_MBACK_LONG_PRESS, 2300ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_ACTIVATE_SIRI && r.siri_active && !d.notify_rear_wake, "LONG_PRESS -> Siri");

	/* LONG_PRESS (lock mode) + Rear AMOLED handoff */
	r.long_press_locks = true;
	pro7_mback_route(&r, PRO7_MBACK_LONG_PRESS, 2600ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_LOCK_SCREEN && r.screen_locked, "LONG_PRESS(lock) -> LOCK_SCREEN");
	CHECK(d.notify_rear_wake && !d.notify_rear_sleep, "lock notifies Rear AMOLED StandBy wake");

	/* Locked screen: TAP & DOUBLE_TAP ignored, CLICK wakes & sleeps Rear AMOLED */
	pro7_mback_route(&r, PRO7_MBACK_TAP, 2800ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_NONE, "TAP while locked ignored");
	pro7_mback_route(&r, PRO7_MBACK_DOUBLE_TAP, 2900ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_NONE, "DOUBLE_TAP while locked ignored");
	pro7_mback_route(&r, PRO7_MBACK_CLICK, 3100ULL, &d);
	CHECK(d.action == PRO7_SB_ACT_WAKE_LOCKSCREEN && !r.screen_locked, "CLICK while locked -> WAKE_LOCKSCREEN");
	CHECK(d.notify_rear_sleep && !d.notify_rear_wake, "wake notifies Rear AMOLED sleep");
	CHECK(strcmp(pro7_sb_action_name(d.action), "WAKE_LOCKSCREEN") == 0, "action name WAKE_LOCKSCREEN");
}

int
main(void)
{
	test_bootargs_and_process_classifier();
	test_geometry_iphone10_2_and_notch();
	test_touch_coordinate_scaling();
	test_mobilegestalt_and_prologue_decoder();
	test_procedural_wallpaper();
	test_milestones();
	test_mback_gesture_router();

	printf("test_p7w4_02_sb_bridge: %u PASS, %u FAIL\n", g_pass, g_fail);
	return (g_fail == 0U) ? 0 : 1;
}
